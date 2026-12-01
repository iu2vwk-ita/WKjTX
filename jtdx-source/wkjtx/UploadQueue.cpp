#include "UploadQueue.hpp"

#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSaveFile>
#include <QtGlobal>

namespace wkjtx {

namespace {

QString serviceToString (UploadService s)
{
    switch (s) {
    case UploadService::Qrz:     return QStringLiteral ("qrz");
    case UploadService::Eqsl:    return QStringLiteral ("eqsl");
    case UploadService::ClubLog: return QStringLiteral ("clublog");
    }
    return {};
}

UploadService serviceFromString (QString const & s)
{
    if (s.compare (QLatin1String ("eqsl"), Qt::CaseInsensitive) == 0)
        return UploadService::Eqsl;
    if (s.compare (QLatin1String ("clublog"), Qt::CaseInsensitive) == 0)
        return UploadService::ClubLog;
    return UploadService::Qrz;
}

QJsonObject entryToJson (QueuedUpload const & e)
{
    QJsonObject o;
    o.insert ("id",          e.id);
    o.insert ("service",     serviceToString (e.service));
    o.insert ("adif",        e.adifRecord);
    o.insert ("call",        e.callsign);
    o.insert ("band",        e.band);
    o.insert ("mode",        e.mode);
    o.insert ("qsoDate",     e.qsoDate.toString (Qt::ISODate));
    if (e.service == UploadService::ClubLog) {
        o.insert ("clubLogCallsign", e.clubLogCallsign);
        o.insert ("clubLogAccount", e.clubLogAccount);
    }
    o.insert ("attempts",    e.attempts);
    o.insert ("lastError",   e.lastError);
    o.insert ("lastAttempt", e.lastAttempt.isValid ()
                                 ? e.lastAttempt.toString (Qt::ISODate)
                                 : QString {});
    return o;
}

QueuedUpload entryFromJson (QJsonObject const & o)
{
    QueuedUpload e;
    e.id          = o.value ("id").toInt ();
    e.service     = serviceFromString (o.value ("service").toString ());
    e.adifRecord  = o.value ("adif").toString ();
    e.callsign    = o.value ("call").toString ();
    e.band        = o.value ("band").toString ();
    e.mode        = o.value ("mode").toString ();
    e.qsoDate     = QDateTime::fromString (o.value ("qsoDate").toString (),
                                           Qt::ISODate);
    e.clubLogCallsign = o.value ("clubLogCallsign").toString ();
    e.clubLogAccount = o.value ("clubLogAccount").toString ();
    e.attempts    = o.value ("attempts").toInt ();
    e.lastError   = o.value ("lastError").toString ();
    auto const la = o.value ("lastAttempt").toString ();
    if (!la.isEmpty ())
        e.lastAttempt = QDateTime::fromString (la, Qt::ISODate);
    return e;
}

bool readQueue (QString const & path, QJsonObject & root)
{
    QFile f {path};
    if (!f.exists ()) return true;
    if (f.open (QIODevice::ReadOnly)) {
        auto const doc = QJsonDocument::fromJson (f.readAll ());
        if (doc.isObject ()) {
            root = doc.object ();
            return true;
        }
    }
    qWarning ("UploadQueue: cannot read %s; keeping the existing file", qPrintable (path));
    return false;
}

bool isClubLog (QueuedUpload const & e)
{
    return e.service == UploadService::ClubLog;
}

} // namespace

UploadQueue::UploadQueue (QString const & jsonPath, QObject * parent)
    : QObject {parent}
    , path_ {jsonPath}
    , clubLogPath_ {QFileInfo {jsonPath}.dir ().filePath (
          QFileInfo {jsonPath}.completeBaseName () + QStringLiteral (".clublog.json"))}
{
    load ();
}

UploadQueue::~UploadQueue () = default;

int UploadQueue::enqueue (QueuedUpload entry)
{
    entry.id = next_id_++;
    entries_.append (entry);
    if (!save (isClubLog (entry))) {
        entries_.removeLast ();
        return 0;
    }
    emit changed ();
    return entry.id;
}

bool UploadQueue::remove (int id)
{
    for (int i = 0; i < entries_.size (); ++i) {
        if (entries_[i].id == id) {
            auto const entry = entries_.takeAt (i);
            if (!save (isClubLog (entry))) {
                entries_.insert (i, entry);
                return false;
            }
            emit changed ();
            return true;
        }
    }
    return false;
}

bool UploadQueue::markFailed (int id, QString const & error)
{
    for (auto & e : entries_) {
        if (e.id == id) {
            auto const old = e;
            e.attempts    += 1;
            e.lastError    = error;
            e.lastAttempt  = QDateTime::currentDateTimeUtc ();
            if (!save (isClubLog (e))) {
                e = old;
                return false;
            }
            emit changed ();
            return true;
        }
    }
    return false;
}

bool UploadQueue::markSuccess (int id)
{
    return remove (id);
}

QVector<QueuedUpload> UploadQueue::forService (UploadService s) const
{
    QVector<QueuedUpload> out;
    for (auto const & e : entries_)
        if (e.service == s) out.append (e);
    return out;
}

void UploadQueue::clearFlushable ()
{
    auto const old = entries_;
    entries_.erase (std::remove_if (entries_.begin (), entries_.end (),
                     [] (QueuedUpload const & e) { return !isClubLog (e); }), entries_.end ());
    if (entries_.size () == old.size ()) return;
    if (!save (false)) {
        entries_ = old;
        return;
    }
    emit changed ();
}

void UploadQueue::load ()
{
    QDir {}.mkpath (QFileInfo {path_}.absolutePath ());
    QJsonObject shared, clubLog;
    sharedWritable_ = readQueue (path_, shared);
    clubLogWritable_ = readQueue (clubLogPath_, clubLog);
    next_id_ = qMax (shared.value ("nextId").toInt (1),
                     clubLog.value ("nextId").toInt (1));

    QVector<QueuedUpload> legacyClubLog;
    QSet<int> ids;
    for (auto const & v : shared.value ("entries").toArray ()) {
        auto const object = v.toObject ();
        auto const service = object.value ("service").toString ().toLower ();
        auto const entry = entryFromJson (object);
        next_id_ = qMax (next_id_, entry.id + 1);
        if (service == QLatin1String ("clublog")) {
            legacyClubLog.append (entry);
        } else if (service == QLatin1String ("qrz") || service == QLatin1String ("eqsl")) {
            entries_.append (entry);
            ids.insert (entry.id);
        } else {
            // Never submit unknown records to another service.
            unknownEntries_.append (v);
            ids.insert (entry.id);
        }
    }

    QVector<QueuedUpload> clubEntries;
    for (auto const & v : clubLog.value ("entries").toArray ()) {
        auto entry = entryFromJson (v.toObject ());
        if (!isClubLog (entry)) continue;
        clubEntries.append (entry);
        next_id_ = qMax (next_id_, entry.id + 1);
    }
    for (auto const & entry : legacyClubLog) {
        // A previous migration may have written the sidecar before interruption.
        bool const alreadyMigrated = std::any_of (clubEntries.cbegin (), clubEntries.cend (),
            [&] (QueuedUpload const & saved) {
                return saved.id == entry.id && saved.adifRecord == entry.adifRecord;
            });
        if (!alreadyMigrated) clubEntries.append (entry);
    }

    for (auto entry : clubEntries) {
        // A downgraded version may have reused a Club Log id in the shared file.
        if (ids.contains (entry.id)) entry.id = next_id_++;
        ids.insert (entry.id);
        entries_.append (entry);
    }

    if (!legacyClubLog.isEmpty ()) {
        // Write the new destination first. Keep the mixed queue intact if
        // either save fails, and make it read-only until migration can finish.
        if (!sharedWritable_ || !save (true) || !save (false)) {
            sharedWritable_ = false;
            clubLogWritable_ = false;
        }
    }
}

bool UploadQueue::save (bool clubLog) const
{
    if (clubLog ? !clubLogWritable_ : !sharedWritable_) return false;

    QJsonObject root;
    root.insert ("nextId", next_id_);
    QJsonArray arr = clubLog ? QJsonArray {} : unknownEntries_;
    for (auto const & e : entries_) {
        if (isClubLog (e) == clubLog) arr.append (entryToJson (e));
    }
    root.insert ("entries", arr);

    auto const & path = clubLog ? clubLogPath_ : path_;
    QSaveFile f {path};
    auto const data = QJsonDocument {root}.toJson (QJsonDocument::Indented);
    if (!f.open (QIODevice::WriteOnly) || f.write (data) != data.size () || !f.commit ()) {
        qWarning ("UploadQueue: cannot write %s: %s",
                  qPrintable (path), qPrintable (f.errorString ()));
        return false;
    }
    return true;
}

} // namespace wkjtx
