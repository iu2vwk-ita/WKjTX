#include "UploadDispatcher.hpp"

#include <algorithm>

#include <QCryptographicHash>
#include <QTimer>

#include "../Configuration.hpp"
#include "../eqsl.h"
#include "ClubLogUploader.hpp"
#include "QrzUploader.hpp"

namespace wkjtx {

namespace {

constexpr int kFlushStepIntervalMs = 250;

QString clubLogAccount (QString const & email)
{
    return QString::fromLatin1 (QCryptographicHash::hash (
        email.trimmed ().toCaseFolded ().toUtf8 (), QCryptographicHash::Sha256).toHex ());
}

} // namespace

UploadDispatcher::UploadDispatcher (Configuration * cfg, UploadQueue * queue,
                                    QrzUploader * qrz, EQSL * eqsl,
                                    ClubLogUploader * clublog, QObject * parent)
    : QObject {parent}
    , cfg_ {cfg}
    , queue_ {queue}
    , qrz_ {qrz}
    , eqsl_ {eqsl}
    , clublog_ {clublog}
    , dispatchTimer_ {new QTimer {this}}
{
    dispatchTimer_->setSingleShot (true);
    connect (dispatchTimer_, &QTimer::timeout, this, &UploadDispatcher::startNext);
    if (qrz_) {
        connect (qrz_, &QrzUploader::uploaded, this, [this] (QString const &) {
            complete (UploadService::Qrz, active_.id);
        });
        connect (qrz_, &QrzUploader::uploadFailed, this, [this] (QString const &, QString const & error) {
            complete (UploadService::Qrz, active_.id, error);
        });
    }
    if (eqsl_) {
        connect (eqsl_, &EQSL::uploaded, this, [this] (QString const &) {
            complete (UploadService::Eqsl, active_.id);
        });
        connect (eqsl_, &EQSL::uploadFailed, this, [this] (QString const &, QString const & error) {
            complete (UploadService::Eqsl, active_.id, error);
        });
    }
    if (clublog_) {
        connect (clublog_, &ClubLogUploader::uploaded, this, [this] (int id) {
            complete (UploadService::ClubLog, id);
        });
        connect (clublog_, &ClubLogUploader::uploadFailed, this, [this] (int id, QString const & error) {
            complete (UploadService::ClubLog, id, error);
        });
    }
}

UploadDispatcher::~UploadDispatcher () = default;

void UploadDispatcher::onQsoAccepted (QString const & adifRecord, QString const & callsign,
                                      QString const & band, QString const & mode,
                                      QDateTime const & qsoDate)
{
    if (!queue_ || !cfg_) return;

    QueuedUpload entry;
    entry.adifRecord = adifRecord;
    entry.callsign = callsign;
    entry.band = band;
    entry.mode = mode;
    entry.qsoDate = qsoDate;

    if (qrz_ && cfg_->send_to_qrz () && !cfg_->qrz_api_key ().isEmpty ()) {
        entry.service = UploadService::Qrz;
        enqueueFor (entry, static_cast<UploadMode> (cfg_->qrz_upload_mode ()));
    }
    if (eqsl_ && cfg_->send_to_eqsl ()) {
        entry.service = UploadService::Eqsl;
        enqueueFor (entry, static_cast<UploadMode> (cfg_->eqsl_upload_mode ()));
    }
    if (clublog_ && cfg_->send_to_clublog ()) {
        entry.service = UploadService::ClubLog;
        auto const explicitCall = cfg_->clublog_callsign ().trimmed ();
        entry.clubLogCallsign = (explicitCall.isEmpty () ? cfg_->my_callsign () : explicitCall)
            .trimmed ().toUpper ();
        auto const email = cfg_->clublog_email ().trimmed ();
        if (!email.isEmpty ()) entry.clubLogAccount = clubLogAccount (email);
        enqueueFor (entry, static_cast<UploadMode> (cfg_->clublog_upload_mode ()));
    }
}

void UploadDispatcher::enqueueFor (QueuedUpload entry, UploadMode mode)
{
    int const id = queue_->enqueue (entry);
    if (!id) {
        emit serviceFailed (entry.service, entry.callsign, tr ("Cannot save the pending upload to disk."));
    } else if (mode == UploadMode::Auto) {
        schedule (id, true);
    }
}

QueuedUpload UploadDispatcher::queuedUpload (int id) const
{
    if (queue_) {
        for (auto const & entry : queue_->all ()) {
            if (entry.id == id) return entry;
        }
    }
    return {};
}

void UploadDispatcher::retry (int id)
{
    if (queuedUpload (id).id) schedule (id, false);
}

void UploadDispatcher::schedule (int id, bool automatic)
{
    if (active_.id == id || flushIds_.contains (id)) return;
    auto const pending = std::find_if (scheduled_.begin (), scheduled_.end (),
                                     [id] (Request const & request) { return request.id == id; });
    if (pending != scheduled_.end ()) {
        // A deliberate retry may resume an automatic Club Log pause.
        pending->automatic = pending->automatic && automatic;
        return;
    }
    scheduled_.append ({id, automatic});
    if (!flushing_ && !dispatchTimer_->isActive ()) startNext ();
}

void UploadDispatcher::startNext ()
{
    if (active_.id) return;
    if (flushing_) {
        while (!flushIds_.isEmpty ()) {
            int const id = flushIds_.first ();
            auto const entry = queuedUpload (id);
            if (!entry.id) {
                flushIds_.removeFirst ();
                continue;
            }
            scheduled_.erase (std::remove_if (scheduled_.begin (), scheduled_.end (),
                [id] (Request const & request) { return request.id == id; }), scheduled_.end ());
            uploadEntry (entry, false);
            return;
        }
        flushing_ = false;
        emit allFlushed (flushOk_, flushFailed_);
        // The close dialog runs a nested event loop. Give it a chance to
        // return before starting an upload outside the flush snapshot.
        dispatchTimer_->start (0);
        return;
    }

    while (!scheduled_.isEmpty ()) {
        auto const request = scheduled_.takeFirst ();
        auto const entry = queuedUpload (request.id);
        if (!entry.id || (request.automatic && !allowsAutomatic (entry.service))) continue;
        uploadEntry (entry, request.automatic);
        return;
    }
}

bool UploadDispatcher::allowsAutomatic (UploadService service) const
{
    if (!cfg_) return false;
    switch (service) {
    case UploadService::Qrz:
        return cfg_->send_to_qrz () && cfg_->qrz_upload_mode () == static_cast<int> (UploadMode::Auto);
    case UploadService::Eqsl:
        return cfg_->send_to_eqsl () && cfg_->eqsl_upload_mode () == static_cast<int> (UploadMode::Auto);
    case UploadService::ClubLog:
        return cfg_->send_to_clublog () && cfg_->clublog_upload_mode () == static_cast<int> (UploadMode::Auto);
    }
    return false;
}

void UploadDispatcher::uploadEntry (QueuedUpload const & q, bool automatic)
{
    active_ = q;
    if (cfg_) {
        switch (q.service) {
        case UploadService::Qrz:
            if (!qrz_) break;
            qrz_->setApiKey (cfg_->qrz_api_key ());
            qrz_->setEnabled (true);
            qrz_->uploadAdif (q.adifRecord);
            return;

        case UploadService::Eqsl:
            if (!eqsl_) break;
            eqsl_->upload (cfg_->eqsl_username (), cfg_->eqsl_passwd (), cfg_->eqsl_nickname (),
                           q.callsign, q.mode, q.qsoDate, QStringLiteral ("0"), q.band, QString {});
            return;

        case UploadService::ClubLog: {
            if (!clublog_) break;
            auto const email = cfg_->clublog_email ().trimmed ();
            if (q.clubLogCallsign.isEmpty () || q.clubLogAccount.isEmpty ()) {
                complete (q.service, q.id, tr ("This entry has no verified Club Log destination. Export it as ADIF and select the correct log before uploading."));
            } else if (q.clubLogAccount != clubLogAccount (email)) {
                complete (q.service, q.id, tr ("The configured Club Log account has changed. Restore the original account or export the entry as ADIF."));
            } else {
                clublog_->uploadAdif (q.id, q.adifRecord, email, cfg_->clublog_password (),
                                     q.clubLogCallsign, cfg_->clublog_api_key ().trimmed (), automatic);
            }
            return;
        }
        }
    }
    complete (q.service, q.id, tr ("Upload service is unavailable."));
}

void UploadDispatcher::complete (UploadService service, int id, QString const & error)
{
    if (!id || active_.id != id || active_.service != service) return;
    auto const entry = active_;
    active_ = {};
    // eQSL releases its current reply after emitting its result signal.
    dispatchTimer_->start (flushing_ ? kFlushStepIntervalMs : 0);
    QString result = error;
    if (result.isEmpty ()) {
        if (!queue_->markSuccess (id) && queuedUpload (id).id) {
            result = tr ("Upload succeeded, but the queue could not be saved. Check the remote log before retrying.");
        }
    } else {
        queue_->markFailed (id, result);
    }

    if (result.isEmpty ()) emit serviceSucceeded (service, entry.callsign);
    else emit serviceFailed (service, entry.callsign, result);

    if (flushing_ && flushIds_.removeOne (id)) {
        if (result.isEmpty ()) ++flushOk_;
        else ++flushFailed_;
    }
}

int UploadDispatcher::pendingFlushCount () const
{
    if (!queue_) return 0;
    return queue_->forService (UploadService::Qrz).size () + queue_->forService (UploadService::Eqsl).size ();
}

void UploadDispatcher::flushPending ()
{
    if (flushing_ || !queue_) return;
    for (auto const & entry : queue_->all ()) {
        if (entry.service != UploadService::ClubLog) flushIds_.append (entry.id);
    }
    if (flushIds_.isEmpty ()) {
        emit allFlushed (0, 0);
        return;
    }
    flushing_ = true;
    flushOk_ = 0;
    flushFailed_ = 0;
    if (!active_.id) dispatchTimer_->start (0);
}

void UploadDispatcher::clearFlushPending ()
{
    if (queue_) queue_->clearFlushable ();
}

} // namespace wkjtx
