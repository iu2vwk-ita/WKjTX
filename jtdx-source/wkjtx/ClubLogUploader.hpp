#ifndef WKJTX_CLUBLOG_UPLOADER_HPP
#define WKJTX_CLUBLOG_UPLOADER_HPP

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QString>

class QNetworkAccessManager;

namespace wkjtx {

class ClubLogUploader : public QObject
{
  Q_OBJECT

public:
  explicit ClubLogUploader (QObject * parent = nullptr);
  ~ClubLogUploader () override;

  void uploadAdif (int id, QString const & adifRecord, QString const & email,
                   QString const & password, QString const & logCallsign,
                   QString const & apiKey, bool automatic);

signals:
  void uploaded (int id);
  void uploadFailed (int id, QString error);

private:
  QNetworkAccessManager * nam_;
  QElapsedTimer clock_;
  qint64 nextRequestAt_ {0};
  QSet<QByteArray> rejectedCredentials_;
  QSet<QByteArray> pausedAutomatic_;
};

} // namespace wkjtx

#endif // WKJTX_CLUBLOG_UPLOADER_HPP
