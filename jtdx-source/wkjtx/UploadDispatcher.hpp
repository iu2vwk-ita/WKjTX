#ifndef WKJTX_UPLOAD_DISPATCHER_HPP
#define WKJTX_UPLOAD_DISPATCHER_HPP

#include <QObject>
#include <QVector>

#include "UploadQueue.hpp"

class Configuration;
class EQSL;
class QTimer;

namespace wkjtx {

class QrzUploader;
class ClubLogUploader;

enum class UploadMode { Auto = 0, Manual = 1 };

class UploadDispatcher : public QObject
{
    Q_OBJECT

public:
    UploadDispatcher (Configuration * cfg, UploadQueue * queue, QrzUploader * qrz,
                      EQSL * eqsl, ClubLogUploader * clublog = nullptr,
                      QObject * parent = nullptr);
    ~UploadDispatcher () override;

    void onQsoAccepted (QString const & adifRecord, QString const & callsign,
                        QString const & band, QString const & mode, QDateTime const & qsoDate);
    void retry (int queueId);

    // Bulk retry is limited to QRZ and eQSL. Club Log requires a manual ADIF
    // upload for arrears and supports one-at-a-time realtime retries.
    void flushPending ();
    void clearFlushPending ();
    int pendingCount () const { return queue_ ? queue_->size () : 0; }
    int pendingFlushCount () const;

signals:
    void serviceSucceeded (UploadService s, QString callsign);
    void serviceFailed (UploadService s, QString callsign, QString error);
    void allFlushed (int successCount, int failCount);

private:
    struct Request
    {
        int id;
        bool automatic;
    };

    void enqueueFor (QueuedUpload entry, UploadMode mode);
    QueuedUpload queuedUpload (int id) const;
    void schedule (int id, bool automatic);
    void startNext ();
    bool allowsAutomatic (UploadService) const;
    void uploadEntry (QueuedUpload const & q, bool automatic);
    void complete (UploadService service, int id, QString const & error = {});

    Configuration * cfg_;
    UploadQueue * queue_;
    QrzUploader * qrz_;
    EQSL * eqsl_;
    ClubLogUploader * clublog_;
    QTimer * dispatchTimer_;

    // QRZ and eQSL report callsigns rather than ids. Keep one request active
    // so these legacy signals cannot finish another row.
    QVector<Request> scheduled_;
    QueuedUpload active_;
    bool flushing_ {false};
    QVector<int> flushIds_;
    int flushOk_ {0};
    int flushFailed_ {0};
};

} // namespace wkjtx

#endif // WKJTX_UPLOAD_DISPATCHER_HPP
