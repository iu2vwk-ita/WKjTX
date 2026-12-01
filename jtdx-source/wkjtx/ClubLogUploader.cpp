#include "ClubLogUploader.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

#include "UrlForm.hpp"

namespace wkjtx {

namespace {

constexpr int kRequestTimeoutMs = 15000;
constexpr int kMinimumIntervalMs = 5000;
constexpr qint64 kRateLimitCooldownMs = 60000;

} // namespace

ClubLogUploader::ClubLogUploader (QObject * parent)
  : QObject {parent}
  , nam_ {new QNetworkAccessManager {this}}
{
  clock_.start ();
}

ClubLogUploader::~ClubLogUploader () = default;

void ClubLogUploader::uploadAdif (int id, QString const & adifRecord,
                                 QString const & email, QString const & password,
                                 QString const & logCallsign, QString const & apiKey,
                                 bool automatic)
{
  if (email.isEmpty () || password.isEmpty () || logCallsign.isEmpty () || apiKey.isEmpty ()) {
    emit uploadFailed (id, tr ("Club Log: e-mail, password, callsign and API key are required"));
    return;
  }

  QByteArray const credentials = urlEncodedForm ({
      {"email", email}, {"password", password}, {"callsign", logCallsign}, {"api", apiKey}});
  QByteArray const key = QCryptographicHash::hash (credentials, QCryptographicHash::Sha256);
  if (rejectedCredentials_.contains (key)) {
    emit uploadFailed (id, tr ("Club Log rejected these credentials. Correct them in Settings before retrying."));
    return;
  }
  if (automatic && pausedAutomatic_.contains (key)) {
    emit uploadFailed (id, tr ("Club Log automatic uploads are paused after a failure. Retry one QSO in Pending uploads."));
    return;
  }
  if (clock_.elapsed () < nextRequestAt_) {
    emit uploadFailed (id, tr ("Club Log: wait before retrying. For an arrears upload, export ADIF."));
    return;
  }

  QNetworkRequest request {QUrl {QStringLiteral ("https://clublog.org/realtime.php")}};
  request.setHeader (QNetworkRequest::ContentTypeHeader,
                     QStringLiteral ("application/x-www-form-urlencoded"));
  request.setHeader (QNetworkRequest::UserAgentHeader,
                     QStringLiteral ("WKjTX (+https://github.com/iu2vwk-ita/WKjTX)"));
#if QT_VERSION >= QT_VERSION_CHECK(5, 9, 0)
  request.setAttribute (QNetworkRequest::RedirectPolicyAttribute,
                        QNetworkRequest::ManualRedirectPolicy);
#else
  request.setAttribute (QNetworkRequest::FollowRedirectsAttribute, false);
#endif
  nextRequestAt_ = clock_.elapsed () + kMinimumIntervalMs;
  QNetworkReply * reply = nam_->post (request, credentials + '&' + urlEncodedForm ({{"adif", adifRecord}}));
  QTimer::singleShot (kRequestTimeoutMs, reply, [reply] {
    if (reply->isRunning ()) reply->abort ();
  });

  connect (reply, &QNetworkReply::finished, this, [this, reply, id, key] {
    reply->deleteLater ();
    int const status = reply->attribute (QNetworkRequest::HttpStatusCodeAttribute).toInt ();
    if (status == 200 && reply->error () == QNetworkReply::NoError) {
      pausedAutomatic_.remove (key);
      emit uploaded (id);
      return;
    }

    pausedAutomatic_.insert (key);
    if (status == 403) {
      rejectedCredentials_.insert (key);
      emit uploadFailed (id, tr ("Club Log: credentials or access rejected (HTTP 403). Correct the settings before retrying."));
    } else if (status == 429) {
      auto const retryAfter = QString::fromLatin1 (reply->rawHeader ("Retry-After")).trimmed ();
      bool validSeconds = false;
      qint64 const seconds = retryAfter.toLongLong (&validSeconds);
      qint64 const delay = validSeconds && seconds > 0 && seconds < 864000
          ? seconds * 1000
          : QDateTime::currentDateTimeUtc ().msecsTo (QDateTime::fromString (retryAfter, Qt::RFC2822Date));
      nextRequestAt_ = clock_.elapsed () + qMax (kRateLimitCooldownMs, delay);
      emit uploadFailed (id, tr ("Club Log: rate limit reached (HTTP 429). Wait before retrying."));
    } else if (reply->error () == QNetworkReply::OperationCanceledError) {
      emit uploadFailed (id, tr ("Club Log: upload timed out. Check the log before retrying."));
    } else if (status && status != 200) {
      emit uploadFailed (id, tr ("Club Log: HTTP %1. Check the Club Log account before retrying.").arg (status));
    } else {
      emit uploadFailed (id, tr ("Club Log network error: %1").arg (reply->errorString ()));
    }
  });
}

} // namespace wkjtx
