#include "../../qsohistory.h"

#include <QTest>

namespace {
QString const foxCall = QStringLiteral ("W9XYZ");

void record (QsoHistory & history, QsoHistory::Status status, unsigned time, int frequency,
             QsoHistory::TxAttempt attempt = QsoHistory::TxAttempt::Normal)
{
  history.message (foxCall, status, 0, QStringLiteral ("-10"), {}, {}, {},
                   time, QStringLiteral ("-12"), frequency, QStringLiteral ("FT8"), attempt);
}

QsoHistory::Status sequence (QsoHistory & history, int & count)
{
  auto call = foxCall;
  QString grid, report, mode;
  int rx = 0, tx = 0, priority = 0;
  unsigned time = 0;
  return history.autoseq (call, grid, report, rx, tx, time, count, priority, mode);
}
}

class TestHoundQsoHistory : public QObject
{
  Q_OBJECT

private slots:
  void initial_calls_count_each_slot ()
  {
    using Attempt = QsoHistory::TxAttempt;

    QsoHistory history;
    history.init ();
    record (history, QsoHistory::SCALL, 15, 1758, Attempt::HoundStart);
    record (history, QsoHistory::SCALL, 21, 1758, Attempt::HoundRestart);
    record (history, QsoHistory::SCALL, 45, 1426, Attempt::HoundStart);
    record (history, QsoHistory::SCALL, 75, 1426, Attempt::HoundStart);

    int count = -1;
    QCOMPARE (sequence (history, count), QsoHistory::SCALL);
    QCOMPARE (count, 4);

    record (history, QsoHistory::SCALL, 105, 1426, Attempt::HoundStart);
    count = -1;
    QCOMPARE (sequence (history, count), QsoHistory::SCALL);
    QCOMPARE (count, 5);

    QCOMPARE (history.reset_count (foxCall, QsoHistory::RCQ), 1);
    count = -1;
    QCOMPARE (sequence (history, count), QsoHistory::RCQ);
    QCOMPARE (count, 1);
  }

  void fox_reply_starts_a_new_sequence ()
  {
    using Attempt = QsoHistory::TxAttempt;

    QsoHistory history;
    history.init ();
    record (history, QsoHistory::SCALL, 15, 1758, Attempt::HoundStart);
    record (history, QsoHistory::SCALL, 45, 1426, Attempt::HoundStart);
    record (history, QsoHistory::RREPORT, 60, 500);

    int count = -1;
    QCOMPARE (sequence (history, count), QsoHistory::RREPORT);
    QCOMPARE (count, 1);

    record (history, QsoHistory::SRREPORT, 75, 500, Attempt::HoundStart);
    record (history, QsoHistory::SRREPORT, 105, 800, Attempt::HoundStart);
    record (history, QsoHistory::SRREPORT, 135, 800, Attempt::HoundStart);
    count = -1;
    QCOMPARE (sequence (history, count), QsoHistory::SRREPORT);
    QCOMPARE (count, 4);
  }

  void normal_mode_counts_repeats_on_the_same_tone ()
  {
    QsoHistory history;
    history.init ();
    record (history, QsoHistory::SCALL, 15, 1758);
    record (history, QsoHistory::SCALL, 45, 1426);
    record (history, QsoHistory::SCALL, 75, 1426);

    int count = 0;
    QCOMPARE (sequence (history, count), QsoHistory::SCALL);
    QCOMPARE (count, 2);
  }
};

QTEST_APPLESS_MAIN (TestHoundQsoHistory)
#include "test_hound_qso_history.moc"
