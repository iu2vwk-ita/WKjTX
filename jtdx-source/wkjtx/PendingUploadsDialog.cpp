#include "PendingUploadsDialog.hpp"

#include <QFileDialog>
#include <QInputDialog>
#include <QSaveFile>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include "UploadQueue.hpp"
#include "UploadDispatcher.hpp"

namespace wkjtx {

namespace {

QString serviceLabel (UploadService s)
{
    switch (s) {
    case UploadService::Qrz:     return QStringLiteral ("qrz.com");
    case UploadService::Eqsl:    return QStringLiteral ("eQSL");
    case UploadService::ClubLog: return QStringLiteral ("Club Log");
    }
    return QStringLiteral ("qrz.com");
}

} // namespace

PendingUploadsDialog::PendingUploadsDialog (UploadQueue * queue,
                                            UploadDispatcher * dispatcher,
                                            QWidget * parent)
    : QDialog {parent}
    , queue_ {queue}
    , dispatcher_ {dispatcher}
    , table_ {new QTableWidget {this}}
    , status_ {new QLabel {this}}
{
    setWindowTitle (tr ("Pending QSO uploads"));
    resize (820, 420);

    table_->setColumnCount (8);
    table_->setHorizontalHeaderLabels (QStringList ()
        << tr ("Service")
        << tr ("Callsign")
        << tr ("Band")
        << tr ("Mode")
        << tr ("QSO date")
        << tr ("Destination")
        << tr ("Attempts")
        << tr ("Last error"));
    table_->horizontalHeader ()->setSectionResizeMode (QHeaderView::Interactive);
    table_->horizontalHeader ()->setStretchLastSection (true);
    table_->setSelectionBehavior (QAbstractItemView::SelectRows);
    table_->setSelectionMode     (QAbstractItemView::ExtendedSelection);
    table_->setEditTriggers      (QAbstractItemView::NoEditTriggers);
    table_->verticalHeader ()->setVisible (false);

    auto * retrySel    = new QPushButton {tr ("&Retry selected"), this};
    auto * retryAll    = new QPushButton {tr ("Retry &all QRZ / eQSL"), this};
    auto * exportClub  = new QPushButton {tr ("&Export Club Log ADIF..."), this};
    auto * removeSel   = new QPushButton {tr ("Re&move selected"),this};
    auto * closeBtn    = new QPushButton {tr ("&Close"),          this};

    auto * buttons = new QHBoxLayout;
    buttons->addWidget (retrySel);
    buttons->addWidget (retryAll);
    buttons->addWidget (exportClub);
    buttons->addWidget (removeSel);
    buttons->addStretch (1);
    buttons->addWidget (closeBtn);

    auto * layout = new QVBoxLayout {this};
    layout->addWidget (status_);
    layout->addWidget (table_, 1);
    layout->addLayout (buttons);

    connect (retrySel,  &QPushButton::clicked, this, &PendingUploadsDialog::onRetrySelected);
    connect (retryAll,  &QPushButton::clicked, this, &PendingUploadsDialog::onRetryAll);
    connect (exportClub, &QPushButton::clicked, this, &PendingUploadsDialog::onExportClubLog);
    connect (removeSel, &QPushButton::clicked, this, &PendingUploadsDialog::onRemoveSelected);
    connect (closeBtn,  &QPushButton::clicked, this, &QDialog::accept);

    if (queue_) {
        connect (queue_, &UploadQueue::changed,
                 this,   &PendingUploadsDialog::refresh);
    }
    if (dispatcher_) {
        connect (dispatcher_, &UploadDispatcher::serviceSucceeded,
                 this,        [this] (UploadService, QString) { refresh (); });
        connect (dispatcher_, &UploadDispatcher::serviceFailed,
                 this,        [this] (UploadService, QString, QString) { refresh (); });
    }

    refresh ();
}

PendingUploadsDialog::~PendingUploadsDialog () = default;

void PendingUploadsDialog::refresh ()
{
    if (!queue_) return;
    auto const entries = queue_->all ();
    table_->setRowCount (entries.size ());
    for (int r = 0; r < entries.size (); ++r) {
        auto const & e = entries[r];
        auto * idItem = new QTableWidgetItem (serviceLabel (e.service));
        // Stash the queue id on the service column so button handlers
        // can recover it from the selected row.
        idItem->setData (Qt::UserRole, e.id);
        table_->setItem (r, 0, idItem);
        table_->setItem (r, 1, new QTableWidgetItem (e.callsign));
        table_->setItem (r, 2, new QTableWidgetItem (e.band));
        table_->setItem (r, 3, new QTableWidgetItem (e.mode));
        table_->setItem (r, 4, new QTableWidgetItem (e.qsoDate.toString (Qt::ISODate)));
        auto const destination = e.service == UploadService::ClubLog && e.clubLogCallsign.isEmpty ()
            ? tr ("Unknown") : e.clubLogCallsign;
        table_->setItem (r, 5, new QTableWidgetItem (destination));
        table_->setItem (r, 6, new QTableWidgetItem (QString::number (e.attempts)));
        table_->setItem (r, 7, new QTableWidgetItem (e.lastError));
    }
    auto text = tr ("%n QSO in queue.", "", entries.size ());
    if (!queue_->forService (UploadService::ClubLog).isEmpty ()) {
        text += QStringLiteral (" ") + tr ("Retry Club Log one QSO at a time, or export ADIF for a batch upload.");
    }
    status_->setText (text);
}

QVector<QueuedUpload> PendingUploadsDialog::selectedEntries () const
{
    QVector<QueuedUpload> selected;
    if (!queue_) return selected;
    auto const entries = queue_->all ();
    for (auto const & index : table_->selectionModel ()->selectedRows ()) {
        auto const * item = table_->item (index.row (), 0);
        if (!item) continue;
        int const id = item->data (Qt::UserRole).toInt ();
        for (auto const & entry : entries) {
            if (entry.id != id) continue;
            selected.append (entry);
            break;
        }
    }
    return selected;
}

void PendingUploadsDialog::onRetrySelected ()
{
    if (!dispatcher_) return;
    auto const entries = selectedEntries ();
    int clubCount = 0;
    for (auto const & entry : entries) {
        if (entry.service == UploadService::ClubLog) ++clubCount;
    }
    if (clubCount > 1) {
        QMessageBox::information (this, tr ("Club Log uploads"),
            tr ("Select one Club Log QSO to retry. Export ADIF to upload several QSOs together."));
        return;
    }
    for (auto const & entry : entries) dispatcher_->retry (entry.id);
}

void PendingUploadsDialog::onRetryAll ()
{
    if (!dispatcher_) return;
    dispatcher_->flushPending ();
}

void PendingUploadsDialog::onExportClubLog ()
{
    if (!queue_) return;
    QVector<QueuedUpload> entries;
    for (auto const & entry : selectedEntries ()) {
        if (entry.service == UploadService::ClubLog) entries.append (entry);
    }
    if (entries.isEmpty ()) entries = queue_->forService (UploadService::ClubLog);
    if (entries.isEmpty ()) return;

    QStringList destinations;
    auto const unknown = tr ("Unknown destination");
    for (auto const & entry : entries) {
        auto const label = entry.clubLogCallsign.isEmpty () ? unknown : entry.clubLogCallsign;
        if (!destinations.contains (label)) destinations.append (label);
    }

    QString destination = destinations.first ();
    if (destinations.size () > 1) {
        bool ok = false;
        destination = QInputDialog::getItem (this, tr ("Export Club Log ADIF"),
            tr ("Choose the destination log"), destinations, 0, false, &ok);
        if (!ok) return;
    }

    QByteArray data {"WKjTX Club Log pending uploads\n<PROGRAMID:5>WKjTX<EOH>\n"};
    int count = 0;
    for (auto const & entry : entries) {
        auto const label = entry.clubLogCallsign.isEmpty () ? unknown : entry.clubLogCallsign;
        if (label != destination) continue;
        data += entry.adifRecord.toUtf8 () + '\n';
        ++count;
    }
    if (destination == unknown && count != 1) {
        QMessageBox::information (this, tr ("Export Club Log ADIF"),
            tr ("Select one entry with an unknown destination and verify its intended log before uploading it."));
        return;
    }

    QString const suffix = destination == unknown ? QStringLiteral ("unknown")
        : QString {destination}.replace (QLatin1Char ('/'), QLatin1Char ('_'));
    auto const path = QFileDialog::getSaveFileName (this, tr ("Export Club Log ADIF"),
        QStringLiteral ("wkjtx-clublog-%1.adi").arg (suffix), tr ("ADIF files (*.adi);;All files (*)"));
    if (path.isEmpty ()) return;

    QSaveFile file {path};
    if (!file.open (QIODevice::WriteOnly) || file.write (data) != data.size () || !file.commit ()) {
        QMessageBox::warning (this, tr ("Export Club Log ADIF"), file.errorString ());
        return;
    }
    QMessageBox::information (this, tr ("Export Club Log ADIF"),
        tr ("Upload the saved file to the correct log on Club Log. Remove the exported rows from the queue after verifying the upload."));
}

void PendingUploadsDialog::onRemoveSelected ()
{
    if (!queue_) return;
    auto const entries = selectedEntries ();
    if (entries.isEmpty ()) return;
    if (QMessageBox::question (this,
                               tr ("Remove queued uploads"),
                               tr ("Remove %n selected queued upload(s)?", "", entries.size ()))
        != QMessageBox::Yes) {
        return;
    }
    for (auto const & entry : entries) {
        if (!queue_->remove (entry.id)) {
            QMessageBox::warning (this, tr ("Remove queued uploads"),
                tr ("A selected upload could not be removed. Check the pending queue."));
            return;
        }
    }
}

} // namespace wkjtx
