#include <QtTest>

#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>

#include "UploadQueue.hpp"
#include "UrlForm.hpp"

class TestUploadQueue : public QObject
{
    Q_OBJECT

private slots:
    void clubLogHasItsOwnQueue ();
    void mixedQueueMigratesSafely ();
    void legacyVersionCanReuseAnId ();
    void corruptedQueueIsNotOverwritten ();
    void formEncodingPreservesRawValues ();
};

void TestUploadQueue::clubLogHasItsOwnQueue ()
{
    QTemporaryDir dir;
    QVERIFY (dir.isValid ());
    auto const path = dir.filePath ("upload_queue.json");
    int qrzId, clubId;
    {
        wkjtx::UploadQueue queue {path};
        wkjtx::QueuedUpload entry;
        entry.adifRecord = "<CALL:5>AA1AA<EOR>";
        qrzId = queue.enqueue (entry);
        QVERIFY (qrzId > 0);
        entry.service = wkjtx::UploadService::ClubLog;
        entry.clubLogCallsign = "BB2BB";
        entry.clubLogAccount = "hashed-account";
        clubId = queue.enqueue (entry);
        QVERIFY (clubId > qrzId);
        QVERIFY (queue.markFailed (clubId, "failed"));
    }

    QFile oldQueue {path};
    QVERIFY (oldQueue.open (QIODevice::ReadOnly));
    auto const shared = oldQueue.readAll ();
    QVERIFY (shared.contains ("qrz"));
    QVERIFY (!shared.contains ("clublog"));
    oldQueue.close ();

    wkjtx::UploadQueue restarted {path};
    auto const club = restarted.forService (wkjtx::UploadService::ClubLog);
    QCOMPARE (club.size (), 1);
    QCOMPARE (club.first ().id, clubId);
    QCOMPARE (club.first ().clubLogCallsign, QStringLiteral ("BB2BB"));
    QCOMPARE (club.first ().clubLogAccount, QStringLiteral ("hashed-account"));
    QCOMPARE (club.first ().attempts, 1);
    restarted.clearFlushable ();
    QCOMPARE (restarted.size (), 1);
    QCOMPARE (restarted.all ().first ().id, clubId);
}

void TestUploadQueue::mixedQueueMigratesSafely ()
{
    QTemporaryDir dir;
    QVERIFY (dir.isValid ());
    auto const path = dir.filePath ("upload_queue.json");
    auto const sidecar = dir.filePath ("upload_queue.clublog.json");
    QFile shared {path};
    QVERIFY (shared.open (QIODevice::WriteOnly));
    auto const mixed = QByteArrayLiteral (
        R"({"nextId":3,"entries":[{"id":1,"service":"qrz"},{"id":2,"service":"clublog","adif":"<CALL:5>AA1AA<EOR>"}]})");
    QCOMPARE (shared.write (mixed), qint64 (mixed.size ()));
    shared.close ();

    // Simulate interruption between the migration's two atomic writes.
    QFile partiallyMigrated {sidecar};
    QVERIFY (partiallyMigrated.open (QIODevice::WriteOnly));
    auto const sidecarBytes = QByteArrayLiteral (
        R"({"nextId":3,"entries":[{"id":2,"service":"clublog","adif":"<CALL:5>AA1AA<EOR>"}]})");
    QCOMPARE (partiallyMigrated.write (sidecarBytes), qint64 (sidecarBytes.size ()));
    partiallyMigrated.close ();

    {
        wkjtx::UploadQueue queue {path};
        QCOMPARE (queue.size (), 2);
        auto const club = queue.forService (wkjtx::UploadService::ClubLog);
        QCOMPARE (club.size (), 1);
        QCOMPARE (club.first ().id, 2);
        QCOMPARE (club.first ().adifRecord, QStringLiteral ("<CALL:5>AA1AA<EOR>"));
        QVERIFY (club.first ().clubLogCallsign.isEmpty ());
        QVERIFY (club.first ().clubLogAccount.isEmpty ());
    }

    QVERIFY (shared.open (QIODevice::ReadOnly));
    QVERIFY (!shared.readAll ().contains ("clublog"));
    shared.close ();
    wkjtx::UploadQueue restarted {path};
    QCOMPARE (restarted.size (), 2);
}

void TestUploadQueue::legacyVersionCanReuseAnId ()
{
    QTemporaryDir dir;
    QVERIFY (dir.isValid ());
    auto const path = dir.filePath ("upload_queue.json");
    {
        wkjtx::UploadQueue queue {path};
        wkjtx::QueuedUpload entry;
        entry.service = wkjtx::UploadService::ClubLog;
        QCOMPARE (queue.enqueue (entry), 1);
    }

    QFile legacy {path};
    QVERIFY (legacy.open (QIODevice::WriteOnly));
    auto const record = QByteArrayLiteral (R"({"nextId":2,"entries":[{"id":1,"service":"qrz"}]})");
    QCOMPARE (legacy.write (record), qint64 (record.size ()));
    legacy.close ();

    wkjtx::UploadQueue queue {path};
    QCOMPARE (queue.size (), 2);
    auto const club = queue.forService (wkjtx::UploadService::ClubLog);
    QCOMPARE (club.size (), 1);
    QVERIFY (club.first ().id > 1);
    QVERIFY (queue.markSuccess (club.first ().id));
    QCOMPARE (queue.size (), 1);
    QCOMPARE (queue.all ().first ().id, 1);
    QCOMPARE (queue.all ().first ().service, wkjtx::UploadService::Qrz);
}

void TestUploadQueue::corruptedQueueIsNotOverwritten ()
{
    QTemporaryDir dir;
    QVERIFY (dir.isValid ());
    auto const path = dir.filePath ("upload_queue.json");
    QFile file {path};
    QVERIFY (file.open (QIODevice::WriteOnly));
    QCOMPARE (file.write ("invalid json"), qint64 (12));
    file.close ();

    wkjtx::UploadQueue queue {path};
    QCOMPARE (queue.enqueue (wkjtx::QueuedUpload {}), 0);
    QVERIFY (file.open (QIODevice::ReadOnly));
    QCOMPARE (file.readAll (), QByteArray ("invalid json"));
}

void TestUploadQueue::formEncodingPreservesRawValues ()
{
    auto const form = wkjtx::urlEncodedForm ({
        {"email", QStringLiteral ("operator+radio@example.org")},
        {"password", QStringLiteral ("pass%41+word")},
        {"adif", QStringLiteral ("<RST_SENT:3>+05&<EOR>")}});
    QCOMPARE (form, QByteArray ("email=operator%2Bradio%40example.org"
        "&password=pass%2541%2Bword&adif=%3CRST_SENT%3A3%3E%2B05%26%3CEOR%3E"));
}

QTEST_GUILESS_MAIN (TestUploadQueue)
#include "test_upload_queue.moc"
