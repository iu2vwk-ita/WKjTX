#include "HamlibUpdater.hpp"

#include <QMessageBox>

#ifdef Q_OS_WIN
#include "UpdateChecker.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVersionNumber>

#include <functional>
#include <memory>
#include <windows.h>
#include <shellapi.h>

namespace {

QString const updateObjectName = QStringLiteral ("wkjtxHamlibUpdate");
QString const releaseRoot = QStringLiteral ("https://iu2vwk.com/wkjtx/");
QString const versionPattern = QStringLiteral (R"((0|[1-9][0-9]{0,3})\.(0|[1-9][0-9]{0,3})\.(0|[1-9][0-9]{0,3}))");
qint64 constexpr maxPackageSize = 256 * 1024 * 1024;

class HamlibUpdate : public QObject
{
  Q_DECLARE_TR_FUNCTIONS (HamlibUpdate)

public:
  HamlibUpdate (QWidget * parent, QNetworkAccessManager * network)
    : QObject {parent}
    , parent_ {parent}
    , network_ {network}
    , progress_ {new QProgressDialog {tr ("Checking for WKjTX updates…"),
                                      tr ("Cancel"), 0, 0, parent}}
  {
    setObjectName (updateObjectName);
    progress_->setWindowTitle (tr ("Update Hamlib"));
    progress_->setWindowModality (Qt::NonModal);
    progress_->setAutoClose (false);
    progress_->setAutoReset (false);
    connect (progress_, &QProgressDialog::canceled, this, [this] {
      if (reply_) {
        disconnect (reply_, nullptr, this, nullptr);
        reply_->abort ();
        reply_->deleteLater ();
        reply_ = nullptr;
      }
      finish ();
      if (extractor_) extractor_->kill ();
    });
    progress_->show ();
    get ({}, 512 * 1024, 20000, false, [this] { foundRelease (); });
  }

  ~HamlibUpdate () override
  {
    if (extractor_ && extractor_->state () != QProcess::NotRunning) {
      extractor_->kill ();
      extractor_->waitForFinished (1000);
    }
  }

private:
  void get (QString const& path, qint64 limit, int timeoutMs, bool package,
            std::function<void ()> done)
  {
    QNetworkRequest request {QUrl {releaseRoot + path}};
    request.setRawHeader ("User-Agent", "WKjTX/Hamlib-Update");
    request.setAttribute (QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
#if QT_VERSION >= QT_VERSION_CHECK(5, 9, 0)
    request.setAttribute (QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
#elif QT_VERSION >= QT_VERSION_CHECK(5, 6, 0)
    request.setAttribute (QNetworkRequest::FollowRedirectsAttribute, false);
#endif
    response_.clear ();
    received_ = 0;
    readFailed_ = false;
    auto * reply = network_->get (request);
    reply_ = reply;
    reply->setReadBufferSize (256 * 1024);
    QTimer::singleShot (timeoutMs, reply, [reply] {
      if (reply->isRunning ()) reply->abort ();
    });

    auto consume = [this, reply, limit, package] {
      while (reply->bytesAvailable () && !readFailed_) {
        QByteArray const chunk = reply->read (64 * 1024);
        if (chunk.isEmpty ()) break;
        received_ += chunk.size ();
        if (received_ > limit || (package && file_.write (chunk) != chunk.size ())) {
          readFailed_ = true;
          if (reply->isRunning ()) reply->abort ();
          return;
        }
        if (package) hash_.addData (chunk);
        else response_.append (chunk);
      }
    };
    connect (reply, &QNetworkReply::readyRead, this, consume);
    connect (reply, &QNetworkReply::finished, this, [this, reply, consume, done] {
      consume ();
      reply_ = nullptr;
      reply->deleteLater ();
      if (readFailed_) {
        fail (tr ("The download exceeded its size limit or could not be written."));
      } else if (reply->error () != QNetworkReply::NoError
                 || reply->attribute (QNetworkRequest::HttpStatusCodeAttribute).toInt () != 200) {
        fail (tr ("Could not download the WKjTX update. %1").arg (reply->errorString ()));
      } else {
        done ();
      }
    });
  }

  void foundRelease ()
  {
    // The publisher lists both current Windows packages by version on its landing page.
    QRegularExpression const link {QStringLiteral ("href=\"wkjtx-(%1)-win64\\.exe\"")
                                    .arg (versionPattern)};
    QString const html = QString::fromUtf8 (response_);
    auto candidates = link.globalMatch (html);
    while (candidates.hasNext ()) {
      QString const version = candidates.next ().captured (1);
      QVersionNumber const parsed = QVersionNumber::fromString (version);
      if (parsed <= QVersionNumber::fromString (latest_)
          || !html.contains (QStringLiteral ("href=\"wkjtx-%1-win64.zip\"").arg (version))) continue;
      latest_ = version;
    }
    bool valid = false;
    int const order = wkjtx::compareVersions (QCoreApplication::applicationVersion (), latest_, &valid);
    if (!valid) {
      fail (tr ("No compatible Windows release could be identified."));
      return;
    }
    if (order >= 0) {
      finish ();
      QMessageBox::information (parent_, tr ("Update Hamlib"),
          tr ("WKjTX %1 already includes the Hamlib build from the latest published Windows release.")
              .arg (QCoreApplication::applicationVersion ()));
      return;
    }

    QDir bin {QCoreApplication::applicationDirPath ()};
    if (bin.dirName ().compare (QStringLiteral ("bin"), Qt::CaseInsensitive) != 0 || !bin.cdUp ()) {
      fail (tr ("Run WKjTX from the bin folder of its installed or portable package."));
      return;
    }
    installer_ = QFileInfo {bin.filePath (QStringLiteral ("Uninstall.exe"))}.isFile ();
    packageRoot_ = QStringLiteral ("wkjtx-%1-win64").arg (latest_);
    if (!installer_ && !bin.cdUp ()) {
      fail (tr ("Could not determine the parent folder of the portable installation."));
      return;
    }
    destination_ = bin.filePath (packageRoot_);
    if (!installer_ && QFileInfo::exists (destination_)) {
      fail (tr ("The portable destination already exists. %1").arg (QDir::toNativeSeparators (destination_)));
      return;
    }
    QString const stageRoot = installer_ ? QDir::tempPath () : bin.absolutePath ();
    stage_.reset (new QTemporaryDir {QDir {stageRoot}.filePath (QStringLiteral (".wkjtx-update-XXXXXX"))});
    if (!stage_->isValid ()) {
      fail (tr ("Could not create an update folder in %1.").arg (QDir::toNativeSeparators (stageRoot)));
      return;
    }
    packageName_ = packageRoot_ + (installer_ ? QStringLiteral (".exe") : QStringLiteral (".zip"));
    get (QStringLiteral ("SHA256SUMS-%1.txt").arg (latest_), 8192, 20000, false, [this] {
      QRegularExpression const line {QStringLiteral (R"(\A([0-9a-fA-F]{64})[ \t]+\*?%1\z)")
                                     .arg (QRegularExpression::escape (packageName_))};
      QString const checksums = QString::fromLatin1 (response_);
      for (QString const& row : checksums.split (QLatin1Char ('\n'))) {
        auto const match = line.match (row.trimmed ());
        if (!match.hasMatch ()) continue;
        if (!expected_.isEmpty ()) {
          fail (tr ("The update checksum file contains duplicate entries."));
          return;
        }
        expected_ = match.captured (1).toLatin1 ().toLower ();
      }
      if (expected_.isEmpty ()) {
        fail (tr ("The update checksum is missing."));
        return;
      }
      downloadPackage ();
    });
  }

  void downloadPackage ()
  {
    file_.setFileName (QDir {stage_->path ()}.filePath (packageName_));
    if (!file_.open (QIODevice::WriteOnly)) {
      fail (tr ("Could not create the download file. %1").arg (file_.errorString ()));
      return;
    }
    progress_->setLabelText (tr ("Downloading and verifying WKjTX %1…").arg (latest_));
    get (packageName_, maxPackageSize, 180000, true, [this] {
      bool const saved = file_.flush ();
      file_.close ();
      if (!saved || hash_.result ().toHex () != expected_) {
        fail (tr ("The downloaded file failed SHA-256 verification."));
        return;
      }
      if (installer_) {
        progress_->hide ();
        if (QMessageBox::question (
                parent_, tr ("Install WKjTX"),
                tr ("WKjTX %1 is ready. Open the Windows installer to update the program and its bundled Hamlib?")
                    .arg (latest_), QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            == QMessageBox::Yes) {
          auto const path = QDir::toNativeSeparators (file_.fileName ()).toStdWString ();
          auto const directory = QDir::toNativeSeparators (stage_->path ()).toStdWString ();
          if (reinterpret_cast<INT_PTR> (ShellExecuteW (
                  nullptr, L"runas", path.c_str (), nullptr, directory.c_str (), SW_SHOWNORMAL)) <= 32) {
            fail (tr ("Windows did not start the verified installer."));
            return;
          }
          // The elevated installer may start after this dialog has closed.
          stage_->setAutoRemove (false);
        }
        finish ();
      } else {
        extractPortable ();
      }
    });
    connect (reply_, &QNetworkReply::downloadProgress, this, [this] (qint64 received, qint64 total) {
      if (total > 0 && total <= maxPackageSize) {
        progress_->setRange (0, 100);
        progress_->setValue (int (received * 100 / total));
      }
    });
  }

  void extractPortable ()
  {
    // Use the Windows copy of tar, independent of the user's PATH.
    wchar_t systemPath[MAX_PATH] {};
    UINT const length = GetSystemDirectoryW (systemPath, MAX_PATH);
    QString const tar = length && length < MAX_PATH
        ? QDir {QString::fromWCharArray (systemPath, int (length))}.filePath (QStringLiteral ("tar.exe"))
        : QString {};
    if (!QFileInfo {tar}.isFile ()) {
      fail (tr ("Windows tar.exe is required to extract a portable update."));
      return;
    }
    progress_->setRange (0, 0);
    progress_->setLabelText (tr ("Installing the portable update…"));
    extractor_ = new QProcess {this};
    auto * process = extractor_;
    QTimer::singleShot (90000, process, [process] {
      if (process->state () != QProcess::NotRunning) process->kill ();
    });
    connect (extractor_, &QProcess::errorOccurred, this, [this] (QProcess::ProcessError error) {
      if (error == QProcess::FailedToStart) fail (tr ("Windows could not start tar.exe."));
    });
    connect (extractor_, QOverload<int, QProcess::ExitStatus>::of (&QProcess::finished), this,
             [this] (int code, QProcess::ExitStatus status) {
      if (finished_) return;
      QString const unpacked = QDir {stage_->path ()}.filePath (packageRoot_);
      QFileInfo const exe {QDir {unpacked}.filePath (QStringLiteral ("bin/wkjtx.exe"))};
      if (status != QProcess::NormalExit || code || !exe.isFile () || exe.isSymLink ()
          || !exe.canonicalFilePath ().startsWith (QDir::cleanPath (unpacked) + QLatin1Char ('/'),
                                                 Qt::CaseInsensitive)
          || QFileInfo::exists (destination_) || !QDir {}.rename (unpacked, destination_)) {
        fail (tr ("Could not install the portable update into %1.")
                  .arg (QDir::toNativeSeparators (destination_)));
        return;
      }
      progress_->hide ();
      QMessageBox::information (parent_, tr ("Update Hamlib"),
          tr ("WKjTX %1 is ready. Close this copy before starting bin\\wkjtx.exe in:\n%2")
              .arg (latest_, QDir::toNativeSeparators (destination_)));
      QDesktopServices::openUrl (QUrl::fromLocalFile (destination_));
      finish ();
    });
    extractor_->start (tar, {QStringLiteral ("-xf"), file_.fileName (),
                            QStringLiteral ("-C"), stage_->path ()});
  }

  void finish ()
  {
    if (finished_) return;
    finished_ = true;
    progress_->hide ();
    progress_->deleteLater ();
    deleteLater ();
  }

  void fail (QString const& message)
  {
    if (finished_) return;
    finish ();
    QMessageBox::warning (parent_, tr ("Update Hamlib"), message);
  }

  QWidget * parent_;
  QNetworkAccessManager * network_;
  QProgressDialog * progress_;
  QNetworkReply * reply_ {nullptr};
  QProcess * extractor_ {nullptr};
  bool finished_ {false};
  bool installer_ {false};
  bool readFailed_ {false};
  qint64 received_ {0};
  QByteArray response_;
  QByteArray expected_;
  QCryptographicHash hash_ {QCryptographicHash::Sha256};
  std::unique_ptr<QTemporaryDir> stage_;
  QFile file_;
  QString latest_;
  QString packageRoot_;
  QString packageName_;
  QString destination_;
};

} // namespace
#endif

void wkjtx::startHamlibUpdate (QWidget * parent, QNetworkAccessManager * network)
{
#ifdef Q_OS_WIN
  if (!parent->findChild<QObject *> (updateObjectName, Qt::FindDirectChildrenOnly)) {
    new HamlibUpdate {parent, network};
  }
#else
  Q_UNUSED (network);
  QMessageBox::information (parent, QObject::tr ("Update Hamlib"),
      QObject::tr ("Hamlib is bundled with WKjTX. Update the application using the package manager or installation method for your operating system."));
#endif
}
