#include "UpdateChecker.hpp"

#include <QJsonDocument>
#include <QTimer>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>
#include <QVector>

namespace wkjtx {

namespace {

constexpr char kLatestReleaseUrl[] =
    "https://api.github.com/repos/iu2vwk-ita/WKjTX/releases/latest";

// Overall timeout. Qt5's QNetworkRequest has no per-request deadline
// before 5.15, so the reply is aborted by hand.
constexpr int kTimeoutMs = 15000;

struct ParsedVersion
{
  QVector<int> numbers;
  QStringList preRelease;
};

bool parseVersion (QString const & raw, ParsedVersion & version)
{
  static QRegularExpression const pattern {
      QStringLiteral (R"(\A[vV]?([0-9]+(?:\.[0-9]+)*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?\z)")};
  auto const match = pattern.match (raw.trimmed ());
  if (!match.hasMatch ()) return false;

  for (QString const & part : match.captured (1).split ('.')) {
    bool ok = false;
    int const number = part.toInt (&ok);
    if (!ok) return false;
    version.numbers.append (number);
  }

  QString const preRelease = match.captured (2);
  if (preRelease.isEmpty ()) return true;
  // The build system uses "rc10". Compare it like "rc.10".
  static QRegularExpression const rcPattern {
      QStringLiteral (R"(\Arc([0-9]+)\z)"), QRegularExpression::CaseInsensitiveOption};
  auto const rc = rcPattern.match (preRelease);
  version.preRelease = rc.hasMatch ()
      ? QStringList {QStringLiteral ("rc"), rc.captured (1)}
      : preRelease.split ('.');
  return true;
}

int compareIdentifier (QString const & a, QString const & b)
{
  static QRegularExpression const digits {QStringLiteral (R"(\A0*([0-9]+)\z)")};
  auto const numberA = digits.match (a);
  auto const numberB = digits.match (b);
  if (numberA.hasMatch () != numberB.hasMatch ()) return numberA.hasMatch () ? -1 : 1;
  if (!numberA.hasMatch ()) return QString::compare (a, b, Qt::CaseInsensitive);

  QString const x = numberA.captured (1);
  QString const y = numberB.captured (1);
  if (x.size () != y.size ()) return x.size () < y.size () ? -1 : 1;
  return QString::compare (x, y);
}

} // namespace

int compareVersions (QString const & a, QString const & b, bool * valid)
{
  ParsedVersion va, vb;
  bool const parsed = parseVersion (a, va) && parseVersion (b, vb);
  if (valid) *valid = parsed;
  if (!parsed) return 0;

  int const n = qMax (va.numbers.size (), vb.numbers.size ());
  for (int i = 0; i < n; ++i) {
    // A missing field counts as 0 so "1.4" == "1.4.0".
    int const x = i < va.numbers.size () ? va.numbers[i] : 0;
    int const y = i < vb.numbers.size () ? vb.numbers[i] : 0;
    if (x != y) return x < y ? -1 : 1;
  }

  // Same numbers: a release beats its own release candidates.
  bool const preA = !va.preRelease.isEmpty ();
  bool const preB = !vb.preRelease.isEmpty ();
  if (preA != preB) return preA ? -1 : 1;
  if (!preA) return 0;
  int const shared = qMin (va.preRelease.size (), vb.preRelease.size ());
  for (int i = 0; i < shared; ++i) {
    int const order = compareIdentifier (va.preRelease[i], vb.preRelease[i]);
    if (order != 0) return order;
  }
  return va.preRelease.size () - vb.preRelease.size ();
}

UpdateChecker::UpdateChecker (QString const & currentVersion, QObject * parent,
                              QNetworkAccessManager * networkManager)
  : QObject {parent}
  , currentVersion_ {currentVersion}
  , nam_ {networkManager ? networkManager : new QNetworkAccessManager {this}}
{}

UpdateChecker::~UpdateChecker () = default;

void UpdateChecker::check (bool userInitiated)
{
  if (userInitiated) userInitiated_ = true;
  if (inFlight_) return;

  QNetworkRequest req {QUrl {QString::fromLatin1 (kLatestReleaseUrl)}};
  req.setRawHeader ("Accept", "application/vnd.github+json");
  req.setHeader (QNetworkRequest::UserAgentHeader,
                 QStringLiteral ("WKjTX (+https://github.com/iu2vwk-ita/WKjTX)"));
#if QT_VERSION >= QT_VERSION_CHECK(5, 6, 0)
  req.setAttribute (QNetworkRequest::FollowRedirectsAttribute, true);
#endif

  inFlight_ = true;
  QNetworkReply * reply = nam_->get (req);

  // Hard deadline — abort() makes finished() fire with OperationCanceledError.
  QTimer * timeout = new QTimer {reply};
  timeout->setSingleShot (true);
  connect (timeout, &QTimer::timeout, reply, &QNetworkReply::abort);
  timeout->start (kTimeoutMs);

  connect (reply, &QNetworkReply::finished, this,
           [this, reply] {
    reply->deleteLater ();
    bool const userInitiated = userInitiated_;
    inFlight_ = false;
    userInitiated_ = false;

    if (reply->error () != QNetworkReply::NoError) {
      emit checkFailed (reply->errorString (), userInitiated);
      return;
    }

    QJsonParseError err {};
    QJsonDocument const doc =
        QJsonDocument::fromJson (reply->readAll (), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject ()) {
      emit checkFailed (tr ("unreadable reply from GitHub"), userInitiated);
      return;
    }

    QJsonObject const o = doc.object ();
    QString const tag = o.value (QStringLiteral ("tag_name")).toString ();
    if (tag.isEmpty ()) {
      emit checkFailed (tr ("no release tag in reply"), userInitiated);
      return;
    }

    bool valid = false;
    int const order = compareVersions (currentVersion_, tag, &valid);
    if (!valid) {
      emit checkFailed (tr ("invalid version number in update check"), userInitiated);
      return;
    }

    QString url = o.value (QStringLiteral ("html_url")).toString ();
    QUrl const releaseUrl {url};
    if (releaseUrl.scheme () != QStringLiteral ("https")
        || releaseUrl.host () != QStringLiteral ("github.com")
        || !releaseUrl.path ().startsWith (QStringLiteral ("/iu2vwk-ita/WKjTX/releases/"),
                                            Qt::CaseInsensitive)) {
      url = QStringLiteral ("https://github.com/iu2vwk-ita/WKjTX/releases");
    }
    QString const notes = o.value (QStringLiteral ("body")).toString ();

    if (order < 0) {
      emit updateAvailable (tag, url, notes, userInitiated);
    } else {
      emit upToDate (currentVersion_, userInitiated);
    }
  });
}

} // namespace wkjtx
