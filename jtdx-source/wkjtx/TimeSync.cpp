#include "TimeSync.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QHostInfo>
#include <QSettings>
#include <QStringList>
#include <QTimer>
#include <QUdpSocket>

#ifdef Q_OS_WIN
# include <windows.h>
# include <shellapi.h>
#endif

namespace wkjtx {

namespace {

#ifdef Q_OS_WIN
enum ClockSyncResult
{
  ClockChanged = 0,
  ClockAlreadyClose,
  ClockNotElevated,
  ClockNtpUnavailable,
  ClockOffsetTooLarge,
  ClockWriteFailed
};

bool applyClockOffset (qint64 offsetMs)
{
  // SetSystemTime enables the process's Windows clock privilege while it writes.
  FILETIME current {};
  GetSystemTimeAsFileTime (&current);
  ULARGE_INTEGER time {};
  time.LowPart = current.dwLowDateTime;
  time.HighPart = current.dwHighDateTime;
  time.QuadPart = static_cast<quint64> (static_cast<qint64> (time.QuadPart) + offsetMs * 10000);
  FILETIME const target {time.LowPart, time.HighPart};
  SYSTEMTIME utc {};
  return FileTimeToSystemTime (&target, &utc) && SetSystemTime (&utc);
}
#endif

quint64 unixMsToNtp64 (qint64 unixMs)
{
  qint64 secs = unixMs / 1000;
  qint64 ms   = unixMs % 1000;
  if (ms < 0) { ms += 1000; --secs; }
  quint32 ntpSecs = static_cast<quint32> (secs + SntpClient::NTP_EPOCH_OFFSET_SEC);
  quint32 ntpFrac = static_cast<quint32> ((static_cast<quint64> (ms) << 32) / 1000ULL);
  return (static_cast<quint64> (ntpSecs) << 32) | ntpFrac;
}

qint64 ntp64ToUnixMs (quint64 ntp)
{
  quint32 ntpSecs = static_cast<quint32> (ntp >> 32);
  quint32 ntpFrac = static_cast<quint32> (ntp & 0xFFFFFFFFu);
  qint64 unixSec = static_cast<qint64> (ntpSecs) - SntpClient::NTP_EPOCH_OFFSET_SEC;
  qint64 ms      = (static_cast<qint64> (ntpFrac) * 1000LL) >> 32;
  return unixSec * 1000LL + ms;
}

void writeBigEndian64 (QByteArray & pkt, int offset, quint64 v)
{
  for (int i = 0; i < 8; ++i) {
    pkt[offset + i] = static_cast<char> ((v >> (56 - 8 * i)) & 0xFFu);
  }
}

quint64 readBigEndian64 (QByteArray const& pkt, int offset)
{
  quint64 v = 0;
  for (int i = 0; i < 8; ++i) {
    v = (v << 8) | static_cast<quint8> (pkt.at (offset + i));
  }
  return v;
}

} // anon

// ── SntpClient ─────────────────────────────────────────────────────────────

constexpr int SntpClient::TIMEOUT_MS;
constexpr qint64 SntpClient::NTP_EPOCH_OFFSET_SEC;

SntpClient::SntpClient (QObject * parent)
  : QObject {parent}
{}

void SntpClient::query (QString const& host, quint16 port)
{
  if (in_flight_) return;
  in_flight_ = true;
  port_      = port;

  // Async DNS lookup; Qt invokes our lambda on resolution.
  lookup_id_ = QHostInfo::lookupHost (host, this, [this] (QHostInfo const& info) {
    lookup_id_ = -1;
    if (info.error () != QHostInfo::NoError || info.addresses ().isEmpty ()) {
      emit finished (0, false, tr ("DNS lookup failed: %1").arg (info.errorString ()));
      in_flight_ = false;
      return;
    }
    // Prefer IPv4 if available — some NTP pool members don't respond on v6.
    QHostAddress picked = info.addresses ().first ();
    for (QHostAddress const& a : info.addresses ()) {
      if (a.protocol () == QAbstractSocket::IPv4Protocol) {
        picked = a;
        break;
      }
    }
    server_ = picked;
    sendPacket ();
  });
}

void SntpClient::cancel ()
{
  if (lookup_id_ >= 0) {
    QHostInfo::abortHostLookup (lookup_id_);
    lookup_id_ = -1;
  }
  cleanup ();
}

void SntpClient::cleanup ()
{
  if (socket_) {
    socket_->close ();
    socket_->deleteLater ();
    socket_ = nullptr;
  }
  if (timeout_) {
    timeout_->stop ();
    timeout_->deleteLater ();
    timeout_ = nullptr;
  }
  in_flight_ = false;
}

void SntpClient::sendPacket ()
{
  socket_ = new QUdpSocket (this);
  QHostAddress const local {server_.protocol () == QAbstractSocket::IPv6Protocol
      ? QHostAddress::AnyIPv6 : QHostAddress::AnyIPv4};
  if (!socket_->bind (local, 0)) {
    QString const error = socket_->errorString ();
    cleanup ();
    emit finished (0, false, tr ("Could not open the NTP socket: %1").arg (error));
    return;
  }
  connect (socket_, &QUdpSocket::readyRead, this, &SntpClient::onReadyRead);

  timeout_ = new QTimer (this);
  timeout_->setSingleShot (true);
  connect (timeout_, &QTimer::timeout, this, &SntpClient::onTimeout);
  timeout_->start (TIMEOUT_MS);

  QByteArray pkt (48, '\0');
  pkt[0] = static_cast<char> (0x1B);   // LI=0, VN=3, Mode=3 (client)

  t1_unix_ms_ = QDateTime::currentMSecsSinceEpoch ();
  round_trip_.start ();
  writeBigEndian64 (pkt, 40, unixMsToNtp64 (t1_unix_ms_));

  qint64 written = socket_->writeDatagram (pkt, server_, port_);
  if (written != pkt.size ()) {
    emit finished (0, false, tr ("Failed to send NTP request."));
    cleanup ();
    return;
  }
}

void SntpClient::onReadyRead ()
{
  if (!socket_) return;
  while (socket_->hasPendingDatagrams ()) {
    QByteArray pkt;
    pkt.resize (static_cast<int> (socket_->pendingDatagramSize ()));
    QHostAddress sender;
    quint16 senderPort = 0;
    if (socket_->readDatagram (pkt.data (), pkt.size (), &sender, &senderPort) < 48
        || sender != server_ || senderPort != port_
        || readBigEndian64 (pkt, 24) != unixMsToNtp64 (t1_unix_ms_)) continue;

    qint64 t4 = QDateTime::currentMSecsSinceEpoch ();
    quint64 const serverReceive = readBigEndian64 (pkt, 32);
    quint64 const serverTransmit = readBigEndian64 (pkt, 40);
    quint8 const liVnMode = static_cast<quint8> (pkt.at (0));
    int const leap = liVnMode >> 6;
    int const version = (liVnMode >> 3) & 0x07;
    int const mode = liVnMode & 0x07;
    quint8 const stratum = static_cast<quint8> (pkt.at (1));
    if (leap == 3 || (version != 3 && version != 4) || mode != 4
        || stratum < 1 || stratum > 15 || serverReceive == 0 || serverTransmit == 0) {
      emit finished (0, false, tr ("Malformed NTP response."));
      cleanup ();
      return;
    }

    qint64 const elapsed = round_trip_.elapsed ();
    qint64 const receiveMs = ntp64ToUnixMs (serverReceive);
    qint64 const sendMs = ntp64ToUnixMs (serverTransmit);
    if (elapsed > 1500 || qAbs (t4 - t1_unix_ms_ - elapsed) > 100
        || sendMs < receiveMs || sendMs - receiveMs > elapsed + 2) {
      cleanup ();
      emit finished (0, false, tr ("NTP timing was inconsistent or too slow."));
      return;
    }
    qint64 const offsetMs = ((receiveMs - t1_unix_ms_) + (sendMs - t4)) / 2;
    emit finished (offsetMs, true, QString ());
    cleanup ();
    return;
  }
}

void SntpClient::onTimeout ()
{
  emit finished (0, false, tr ("NTP request timed out."));
  cleanup ();
}


// ── TimeSyncManager ────────────────────────────────────────────────────────

TimeSyncManager::TimeSyncManager (QObject * parent)
  : QObject {parent}
  , client_ {new SntpClient (this)}
  , refresh_ {new QTimer (this)}
{
  connect (client_, &SntpClient::finished, this, &TimeSyncManager::onFinished);
  connect (refresh_, &QTimer::timeout, this, &TimeSyncManager::queryNow);
}

void TimeSyncManager::startAutoRefresh (int intervalMs)
{
  if (intervalMs < 30000) intervalMs = 30000;
  refresh_->start (intervalMs);
  queryNow ();
}

void TimeSyncManager::queryNow ()
{
  client_->query (QStringLiteral ("pool.ntp.org"));
}

void TimeSyncManager::queryAfterClockChange ()
{
  client_->cancel ();
  queryNow ();
}

void TimeSyncManager::onFinished (qint64 offsetMs, bool ok, QString const& err)
{
  last_offset_ms_ = ok ? offsetMs : 0;
  last_ok_        = ok;
  last_error_     = err;
  emit offsetUpdated (last_offset_ms_, last_ok_, last_error_);
}

namespace {

#ifdef Q_OS_WIN
// Launch PowerShell elevated with a single -Command string. Returns
// true if ShellExecute handed off to the OS (UAC consent path); false
// on UAC refusal or launch failure.
bool runElevatedPowerShell (QString const& psCommand)
{
  QString const args = QStringLiteral (
      "-NoProfile -ExecutionPolicy Bypass -Command \"%1\"").arg (psCommand);
  std::wstring const wArgs = args.toStdWString ();
  HINSTANCE rc = ShellExecuteW (nullptr,
                                L"runas",
                                L"powershell.exe",
                                wArgs.c_str (),
                                nullptr,
                                SW_HIDE);
  return reinterpret_cast<INT_PTR> (rc) > 32;
}
#endif

QString const AUTO_SYNC_KEY = QStringLiteral ("timesync/auto_enabled");

} // anon

#ifdef Q_OS_WIN
bool TimeSyncManager::hasAdministratorAccess ()
{
  HANDLE token = nullptr;
  if (!OpenProcessToken (GetCurrentProcess (), TOKEN_QUERY, &token)) return false;
  TOKEN_ELEVATION elevation {};
  DWORD bytes = 0;
  bool const elevated = GetTokenInformation (token, TokenElevation, &elevation, sizeof (elevation), &bytes)
      && elevation.TokenIsElevated != 0;
  CloseHandle (token);
  return elevated;
}

int TimeSyncManager::runClockSyncHelper ()
{
  // This entry point runs before the main window, configuration and radio start.
  if (!hasAdministratorAccess ()) return ClockNotElevated;
  SntpClient client;
  QStringList const servers {QStringLiteral ("pool.ntp.org"),
                             QStringLiteral ("time.windows.com"),
                             QStringLiteral ("time.cloudflare.com")};
  int next = 0;
  auto tryNext = [&] {
    if (next == servers.size ()) {
      QCoreApplication::exit (ClockNtpUnavailable);
      return;
    }
    client.query (servers.at (next++));
  };
  connect (&client, &SntpClient::finished, &client, [&] (qint64 offset, bool ok, QString const&) {
    if (!ok) {
      QTimer::singleShot (0, &client, tryNext);
      return;
    }
    if (offset < -86400000 || offset > 86400000) {
      QCoreApplication::exit (ClockOffsetTooLarge);
    } else if (offset >= -10 && offset <= 10) {
      QCoreApplication::exit (ClockAlreadyClose);
    } else {
      QCoreApplication::exit (applyClockOffset (offset) ? ClockChanged : ClockWriteFailed);
    }
  });
  QTimer::singleShot (0, &client, tryNext);
  QTimer::singleShot (15000, &client, [] { QCoreApplication::exit (ClockNtpUnavailable); });
  return QCoreApplication::exec ();
}

void TimeSyncManager::startSystemClockSync (quintptr ownerWindow)
{
  auto const executable = QDir::toNativeSeparators (QCoreApplication::applicationFilePath ()).toStdWString ();
  auto const workingDir = QDir::toNativeSeparators (QCoreApplication::applicationDirPath ()).toStdWString ();
  SHELLEXECUTEINFOW request {};
  request.cbSize = sizeof (request);
  request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  request.hwnd = reinterpret_cast<HWND> (ownerWindow);
  request.lpVerb = L"runas";
  request.lpFile = executable.c_str ();
  request.lpDirectory = workingDir.c_str ();
  request.lpParameters = L"--sync-system-clock";
  request.nShow = SW_HIDE;
  if (!ShellExecuteExW (&request) || !request.hProcess) {
    DWORD const error = GetLastError ();
    if (request.hProcess) CloseHandle (request.hProcess);
    emit systemClockSyncFinished (false, error == ERROR_CANCELLED
        ? tr ("Administrator permission was declined. The clock was not changed.")
        : tr ("Could not start the administrator clock helper (Windows error %1).").arg (error));
    return;
  }

  clock_process_ = request.hProcess;
  auto * poll = new QTimer {this};
  connect (poll, &QTimer::timeout, this, [this, poll] {
    DWORD const wait = WaitForSingleObject (clock_process_, 0);
    if (wait == WAIT_TIMEOUT) return;
    poll->stop ();
    poll->deleteLater ();
    DWORD result = ~DWORD {0};
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess (clock_process_, &result);
    CloseHandle (clock_process_);
    clock_process_ = nullptr;

    switch (result) {
      case ClockChanged:
        emit systemClockSyncFinished (true, tr ("Windows clock synchronized."));
        break;
      case ClockAlreadyClose:
        emit systemClockSyncFinished (true, tr ("Clock checked. The offset was within 10 ms."));
        break;
      case ClockNotElevated:
        emit systemClockSyncFinished (false, tr ("The clock helper did not receive administrator permission."));
        break;
      case ClockNtpUnavailable:
        emit systemClockSyncFinished (false, tr ("No usable NTP reply. The clock was not changed."));
        break;
      case ClockOffsetTooLarge:
        emit systemClockSyncFinished (false, tr ("The NTP difference exceeds one day. Check the Windows date and time first."));
        break;
      case ClockWriteFailed:
        emit systemClockSyncFinished (false, tr ("Windows refused to set the system clock."));
        break;
      default:
        emit systemClockSyncFinished (false, tr ("The administrator clock helper exited unexpectedly."));
        break;
    }
  });
  poll->start (200);
}
#endif

TimeSyncManager::~TimeSyncManager ()
{
#ifdef Q_OS_WIN
  if (clock_process_) CloseHandle (clock_process_);
#endif
}

bool TimeSyncManager::enableAutoSync10Min ()
{
#ifdef Q_OS_WIN
  // Reconfigure Windows Time Service to sync against pool.ntp.org
  // every 600 seconds. SpecialPollInterval is the registry key
  // w32time reads for the "0x8" special-interval flag on the peer.
  //
  // Commands are chained with ';' so one UAC prompt covers the lot.
  QString const psCmd = QStringLiteral (
      "Set-ItemProperty -Path 'HKLM:\\SYSTEM\\CurrentControlSet\\Services\\w32time\\TimeProviders\\NtpClient' -Name SpecialPollInterval -Value 600 -Type DWord;"
      " w32tm /config /manualpeerlist:'pool.ntp.org,0x8' /syncfromflags:manual /reliable:yes /update;"
      " Start-Service w32time -ErrorAction SilentlyContinue;"
      " Restart-Service w32time;"
      " w32tm /resync /force"
  );
  bool launched = runElevatedPowerShell (psCmd);
  if (launched) {
    QSettings s;
    s.setValue (AUTO_SYNC_KEY, true);
    s.sync ();
  }
  return launched;
#else
  return false;
#endif
}

bool TimeSyncManager::restoreDefaultSync ()
{
#ifdef Q_OS_WIN
  // Put w32time back to the Windows-default 7-day poll against
  // time.windows.com. Non-domain-joined machines see this as the
  // out-of-box configuration.
  QString const psCmd = QStringLiteral (
      "Set-ItemProperty -Path 'HKLM:\\SYSTEM\\CurrentControlSet\\Services\\w32time\\TimeProviders\\NtpClient' -Name SpecialPollInterval -Value 604800 -Type DWord;"
      " w32tm /config /manualpeerlist:'time.windows.com,0x9' /syncfromflags:manual /update;"
      " Restart-Service w32time"
  );
  bool launched = runElevatedPowerShell (psCmd);
  if (launched) {
    QSettings s;
    s.setValue (AUTO_SYNC_KEY, false);
    s.sync ();
  }
  return launched;
#else
  return false;
#endif
}

bool TimeSyncManager::autoSyncEnabled ()
{
  QSettings s;
  return s.value (AUTO_SYNC_KEY, false).toBool ();
}

} // namespace wkjtx
