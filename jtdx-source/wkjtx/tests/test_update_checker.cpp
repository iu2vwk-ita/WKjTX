// GitHub release comparison and request coalescing with a fake network reply.

#include <QtTest>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <cstring>

#include "UpdateChecker.hpp"

using wkjtx::UpdateChecker;
using wkjtx::compareVersions;

namespace {

class StubReply : public QNetworkReply
{
public:
  StubReply (QNetworkRequest const & request, QObject * parent)
    : QNetworkReply {parent}
  {
    setRequest (request);
    setUrl (request.url ());
    open (QIODevice::ReadOnly | QIODevice::Unbuffered);
  }

  void complete (QByteArray const & payload)
  {
    data_ = payload;
    setFinished (true);
    emit finished ();
  }

  void abort () override
  {
    setError (QNetworkReply::OperationCanceledError, QStringLiteral ("Request aborted"));
    complete ({});
  }

  qint64 bytesAvailable () const override
  {
    return data_.size () - offset_ + QNetworkReply::bytesAvailable ();
  }

protected:
  qint64 readData (char * data, qint64 maxSize) override
  {
    qint64 const count = qMin (maxSize, data_.size () - offset_);
    if (count == 0) return -1;
    std::memcpy (data, data_.constData () + offset_, count);
    offset_ += count;
    return count;
  }

private:
  QByteArray data_;
  qint64 offset_ {0};
};

class StubNetwork : public QNetworkAccessManager
{
public:
  int requestCount {0};
  StubReply * reply {nullptr};

protected:
  QNetworkReply * createRequest (Operation, QNetworkRequest const & request,
                                 QIODevice *) override
  {
    ++requestCount;
    reply = new StubReply {request, this};
    return reply;
  }
};

} // namespace

class TestUpdateChecker : public QObject
{
  Q_OBJECT

private slots:
  void newer_patch_is_newer ()
  {
    QVERIFY (compareVersions ("1.3.0", "1.3.1") < 0);
    QVERIFY (compareVersions ("1.3.1", "1.3.0") > 0);
  }

  void newer_minor_and_major ()
  {
    QVERIFY (compareVersions ("1.3.9", "1.4.0") < 0);
    QVERIFY (compareVersions ("1.9.9", "2.0.0") < 0);
  }

  void leading_v_is_ignored ()
  {
    QCOMPARE (compareVersions ("1.3.0", "v1.3.0"), 0);
    QVERIFY (compareVersions ("1.3.0", "v1.4.0") < 0);
  }

  void missing_fields_count_as_zero ()
  {
    QCOMPARE (compareVersions ("1.4", "1.4.0"), 0);
    QVERIFY (compareVersions ("1.4", "1.4.1") < 0);
  }

  void release_candidate_sorts_before_release ()
  {
    QVERIFY (compareVersions ("1.4.0-rc1", "1.4.0") < 0);
    QVERIFY (compareVersions ("1.4.0", "1.4.0-rc1") > 0);
    QVERIFY (compareVersions ("1.4.0-rc1", "1.4.0-rc2") < 0);
  }

  void double_digit_fields_compare_numerically ()
  {
    // The bug this guards: string comparison puts "10" before "9".
    QVERIFY (compareVersions ("1.9.0", "1.10.0") < 0);
    QVERIFY (compareVersions ("1.3.9", "1.3.10") < 0);
  }

  void release_candidates_sort_numerically ()
  {
    QVERIFY (compareVersions ("1.5.0-rc2", "1.5.0-rc10") < 0);
    QVERIFY (compareVersions ("1.5.0-beta.2", "1.5.0-beta.10") < 0);
  }

  void build_metadata_does_not_change_version ()
  {
    QCOMPARE (compareVersions ("1.5.0+portable", "v1.5.0+installer"), 0);
    QVERIFY (compareVersions ("1.5.0", "v1.5.1+win64") < 0);
  }

  void manual_check_shares_automatic_request ()
  {
    StubNetwork network;
    UpdateChecker checker {QStringLiteral ("1.5.0"), nullptr, &network};
    QSignalSpy available {&checker, &UpdateChecker::updateAvailable};
    QSignalSpy current {&checker, &UpdateChecker::upToDate};

    checker.check (false);
    checker.check (true);
    QCOMPARE (network.requestCount, 1);
    network.reply->complete (R"({"tag_name":"v1.5.1"})");
    QCOMPARE (available.size (), 1);
    QCOMPARE (available.takeFirst ().at (3).toBool (), true);

    checker.check (false);
    QCOMPARE (network.requestCount, 2);
    network.reply->complete (R"({"tag_name":"v1.5.0"})");
    QCOMPARE (current.size (), 1);
    QCOMPARE (current.takeFirst ().at (1).toBool (), false);
  }

  void malformed_release_tag_is_reported ()
  {
    StubNetwork network;
    UpdateChecker checker {QStringLiteral ("1.5.0"), nullptr, &network};
    QSignalSpy failed {&checker, &UpdateChecker::checkFailed};
    QSignalSpy current {&checker, &UpdateChecker::upToDate};

    checker.check (true);
    network.reply->complete (R"({"tag_name":"v1.5.release"})");
    QCOMPARE (failed.size (), 1);
    QCOMPARE (failed.takeFirst ().at (1).toBool (), true);
    QCOMPARE (current.size (), 0);
  }

  void release_url_stays_on_github ()
  {
    StubNetwork network;
    UpdateChecker checker {QStringLiteral ("1.5.0"), nullptr, &network};
    QSignalSpy available {&checker, &UpdateChecker::updateAvailable};

    checker.check (true);
    network.reply->complete ("{\"tag_name\":\"v1.5.1\",\"html_url\":\"file:///C:/update.exe\"}");
    QCOMPARE (available.size (), 1);
    QCOMPARE (available.takeFirst ().at (1).toString (),
              QStringLiteral ("https://github.com/iu2vwk-ita/WKjTX/releases"));
  }
};

QTEST_GUILESS_MAIN (TestUpdateChecker)
#include "test_update_checker.moc"
