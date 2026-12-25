//
// Aspia Project
// Copyright (C) 2016-2026 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "client/desktop/management/router_updates_widget.h"

#include <QDateTime>
#include <QInputDialog>
#include <QLocale>
#include <QMenu>
#include <QSplitter>
#include <QTimer>

#include "base/auto_qpointer.h"
#include "base/build_config.h"
#include "base/update/update_channel.h"
#include "client/desktop/management/ui_router_updates_widget.h"
#include "client/router/router_controller.h"
#include "common/gui_application.h"
#include "common/desktop/msg_box.h"
#include "common/desktop/router_error.h"

namespace {

const char kSplitterKey[] = "splitter";
const char kColumnsKey[] = "columns";
const char kHostsColumnsKey[] = "hosts_columns";

enum Column
{
    COLUMN_VERSION = 0,
    COLUMN_READY_CHANNELS = 1,
    COLUMN_APPROVED_CHANNELS = 2
};

enum HostColumn
{
    HOST_COLUMN_HOST_ID = 0,
    HOST_COLUMN_COMPUTER_NAME = 1,
    HOST_COLUMN_VERSION = 2,
    HOST_COLUMN_TARGET_VERSION = 3,
    HOST_COLUMN_START_TIME = 4,
    HOST_COLUMN_STATUS = 5
};

const int kReadyChannelsRole = Qt::UserRole;
const int kApprovedChannelsRole = Qt::UserRole + 1;

//--------------------------------------------------------------------------------------------------
QVersionNumber approvedVersion(const QTreeWidget* tree, const QString& channel)
{
    QVersionNumber approved_version;

    for (int i = 0; i < tree->topLevelItemCount(); ++i)
    {
        const QTreeWidgetItem* item = tree->topLevelItem(i);
        const QVersionNumber version = QVersionNumber::fromString(item->text(COLUMN_VERSION));

        if (version > approved_version &&
            item->data(COLUMN_APPROVED_CHANNELS, kApprovedChannelsRole).toStringList().contains(channel))
        {
            approved_version = version;
        }
    }

    return approved_version;
}

//--------------------------------------------------------------------------------------------------
QStringList approvedChannels(const QTreeWidgetItem* item)
{
    if (!item)
        return QStringList();

    return item->data(COLUMN_APPROVED_CHANNELS, kApprovedChannelsRole).toStringList();
}

//--------------------------------------------------------------------------------------------------
QStringList approvableChannels(const QTreeWidgetItem* item)
{
    QStringList channels;
    if (!item)
        return channels;

    const QStringList approved_channels = approvedChannels(item);
    const QStringList ready_channels = item->data(COLUMN_READY_CHANNELS, kReadyChannelsRole).toStringList();

    for (const QString& channel : ready_channels)
    {
        if (UpdateChannel::isValid(channel) && !approved_channels.contains(channel))
            channels.emplaceBack(channel);
    }

    return channels;
}

//--------------------------------------------------------------------------------------------------
QStringList approvalChoices(const QTreeWidgetItem* item)
{
    const QStringList approved_channels = approvedChannels(item);
    const QStringList approvable_channels = approvableChannels(item);

    // Revoking the version for a channel leaves it approved for the next less stable one.
    QStringList narrowed_channels;
    for (const QString& approved_channel : approved_channels)
        narrowed_channels.emplaceBack(UpdateChannel::nextLessStable(approved_channel));

    QStringList all_choices = { QString() };
    for (auto it = kUpdateChannels.crbegin(); it != kUpdateChannels.crend(); ++it)
        all_choices.emplaceBack(*it);

    QStringList choices;
    for (const QString& choice : std::as_const(all_choices))
    {
        if (choice == approved_channels.value(0) || approvable_channels.contains(choice) ||
            narrowed_channels.contains(choice))
        {
            choices.emplaceBack(choice);
        }
    }

    return choices;
}

} // namespace

//--------------------------------------------------------------------------------------------------
RouterUpdatesWidget::RouterUpdatesWidget(QWidget* parent)
    : ContentWidget(Type::ROUTER_UPDATES, parent),
      ui(std::make_unique<Ui::RouterUpdatesWidget>())
{
    LOG(TRACE) << "Ctor";
    ui->setupUi(this);

    QHeaderView* header = ui->tree_versions->header();
    header->resizeSection(COLUMN_VERSION, 150);
    header->resizeSection(COLUMN_READY_CHANNELS, 200);

    QHeaderView* hosts_header = ui->tree_hosts->header();
    hosts_header->resizeSection(HOST_COLUMN_HOST_ID, 150);
    hosts_header->resizeSection(HOST_COLUMN_COMPUTER_NAME, 200);
    hosts_header->resizeSection(HOST_COLUMN_VERSION, 100);
    hosts_header->resizeSection(HOST_COLUMN_TARGET_VERSION, 100);
    hosts_header->resizeSection(HOST_COLUMN_START_TIME, 150);

    connect(ui->tree_versions, &QTreeWidget::currentItemChanged, this, &RouterUpdatesWidget::sig_currentChanged);

    ui->tree_versions->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->tree_versions, &QWidget::customContextMenuRequested, this, &RouterUpdatesWidget::onContextMenu);

    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header, &QHeaderView::customContextMenuRequested, this, &RouterUpdatesWidget::onHeaderContextMenu);

    progress_timer_ = new QTimer(this);
    progress_timer_->setSingleShot(true);
    progress_timer_->setInterval(Seconds(5));
    connect(progress_timer_, &QTimer::timeout, this, &RouterUpdatesWidget::fetchProgress);

    connect(RouterController::instance(), &RouterController::sig_updatesChanged, this, [this]()
    {
        if (shown_)
            fetchState();
    });
}

//--------------------------------------------------------------------------------------------------
RouterUpdatesWidget::~RouterUpdatesWidget()
{
    LOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::showRouter()
{
    shown_ = true;
    ui->tree_versions->clear();
    ui->tree_hosts->clear();
    showStatus(":/img/reload.svg", tr("Waiting for data from the router..."));
    fetchState();
}

//--------------------------------------------------------------------------------------------------
bool RouterUpdatesWidget::canChangeApproval() const
{
    return approvalChoices(ui->tree_versions->currentItem()).size() > 1;
}

//--------------------------------------------------------------------------------------------------
QVariantMap RouterUpdatesWidget::saveState()
{
    QVariantMap state;
    state.insert(kSplitterKey, ui->splitter->saveState());
    state.insert(kColumnsKey, ui->tree_versions->header()->saveState());
    state.insert(kHostsColumnsKey, ui->tree_hosts->header()->saveState());
    return state;
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::restoreState(const QVariantMap& state)
{
    const QByteArray splitter_state = state.value(kSplitterKey).toByteArray();
    const QByteArray columns_state = state.value(kColumnsKey).toByteArray();
    const QByteArray hosts_columns_state = state.value(kHostsColumnsKey).toByteArray();

    if (!splitter_state.isEmpty())
        ui->splitter->restoreState(splitter_state);

    if (!columns_state.isEmpty())
        ui->tree_versions->header()->restoreState(columns_state);

    if (!hosts_columns_state.isEmpty())
        ui->tree_hosts->header()->restoreState(hosts_columns_state);
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::reload()
{
    fetchState();
    fetchProgress();
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::onChangeApproval()
{
    const QTreeWidgetItem* item = ui->tree_versions->currentItem();
    if (!item)
        return;

    const QString version = item->text(COLUMN_VERSION);
    const QStringList approved_channels = approvedChannels(item);
    const QStringList approvable_channels = approvableChannels(item);
    const QString current_choice = approved_channels.value(0);
    const QStringList choices = approvalChoices(item);
    if (choices.size() <= 1)
        return;

    QStringList approval_names;
    for (const QString& choice : choices)
        approval_names.emplaceBack(approvalName(choice));

    AutoQPointer<QInputDialog> dialog(new QInputDialog(this));
    dialog->setWindowTitle(tr("Select Channels"));
    dialog->setLabelText(tr("Install version %1 on the hosts of the channels:").arg(version.toHtmlEscaped()));
    dialog->setComboBoxItems(approval_names);
    dialog->setComboBoxEditable(false);
    dialog->setTextValue(approvalName(current_choice));

    connect(RouterController::instance(), &RouterController::sig_statusChanged, dialog.get(),
            [dialog = dialog.get()](RouterStatus status)
    {
        if (status != RouterStatus::ONLINE)
            dialog->reject();
    });

    if (dialog->exec() != QDialog::Accepted)
        return;

    const qsizetype index = approval_names.indexOf(dialog->textValue());
    if (index < 0)
        return;

    const QString choice = choices.at(index);
    if (choice == current_choice)
        return;

    QString revoked_channel;
    for (const QString& approved_channel : approved_channels)
    {
        if (UpdateChannel::nextLessStable(approved_channel) == choice)
            revoked_channel = approved_channel;
    }

    if (!revoked_channel.isEmpty())
    {
        const QStringList covered_channels = UpdateChannel::sameAndMoreStable(revoked_channel);
        QStringList revoked_channels;

        for (const QString& covered_channel : covered_channels)
        {
            if (approved_channels.contains(covered_channel))
                revoked_channels.emplaceBack(covered_channel);
        }

        if (MsgBox::question(this, tr("Version %1 will no longer be installed on the hosts of the channels: %2. "
                                      "The hosts already updated or being updated to it stay on it. The other "
                                      "hosts get the newest version that stays approved for their channel, if "
                                      "there is one. Continue?")
                             .arg(version, channelNames(revoked_channels))) != MsgBox::Yes)
        {
            return;
        }

        RouterSession* session = RouterController::session();
        if (!session)
            return;

        LOG(INFO) << "[ACTION] Revoke version" << version << "for channel" << revoked_channel;
        session->revokeUpdate(
            version, revoked_channel, { this, &RouterUpdatesWidget::onUpdateResultReceived });
        return;
    }

    // The hosts of a channel with a newer version approved are not given this one.
    const QStringList covered_channels = UpdateChannel::sameAndLessStable(choice);
    const QVersionNumber version_number = QVersionNumber::fromString(version);
    QStringList new_channels;
    QStringList updated_channels;

    for (const QString& covered_channel : covered_channels)
    {
        if (!approvable_channels.contains(covered_channel))
            continue;

        new_channels.emplaceBack(covered_channel);
        if (version_number > approvedVersion(ui->tree_versions, covered_channel))
            updated_channels.emplaceBack(covered_channel);
    }

    const QString question = updated_channels.isEmpty() ?
        tr("Version %1 will be approved for the channels: %2. A newer version is already approved for them, "
           "and the hosts will get it. Continue?").arg(version, channelNames(new_channels)) :
        tr("Version %1 will be installed on the hosts of the channels: %2. Continue?")
           .arg(version, channelNames(updated_channels));

    if (MsgBox::question(this, question) != MsgBox::Yes)
        return;

    RouterSession* session = RouterController::session();
    if (!session)
        return;

    LOG(INFO) << "[ACTION] Approve version" << version << "for channel" << choice;
    session->approveUpdate(version, choice, { this, &RouterUpdatesWidget::onUpdateResultReceived });
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::onCheckUpdates()
{
    RouterSession* session = RouterController::session();
    if (!session)
        return;

    LOG(INFO) << "[ACTION] Check for updates";
    session->checkUpdates({ this, &RouterUpdatesWidget::onUpdateResultReceived });
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::showEvent(QShowEvent* event)
{
    ContentWidget::showEvent(event);
    fetchProgress();
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::hideEvent(QHideEvent* event)
{
    progress_timer_->stop();
    ContentWidget::hideEvent(event);
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::onUpdateStateReceived(const proto::router::UpdateState& state)
{
    if (state.error_code() != proto::router::kErrorOk)
    {
        LOG(ERROR) << "Unable to get the update state:" << state.error_code();

        if (state.error_code() != proto::router::kErrorLostConnection &&
            ui->tree_versions->topLevelItemCount() == 0 && !load_error_shown_)
        {
            load_error_shown_ = true;
            MsgBox::warning(this, tr("Failed to get list of updates."));
        }
        return;
    }

    load_error_shown_ = false;

    // The list is replaced whole, so the version the user was on has to be found again.
    const QTreeWidgetItem* current = ui->tree_versions->currentItem();
    const QString current_version = current ? current->text(COLUMN_VERSION) : QString();

    ui->tree_versions->clear();

    for (const proto::router::UpdateVersionState& version_state : state.version())
    {
        const QString version = QString::fromStdString(version_state.version());
        QStringList approved_channels;
        for (const std::string& channel : version_state.approved_channel())
            approved_channels.emplaceBack(QString::fromStdString(channel));

        QStringList ready_channels;
        for (const std::string& channel : version_state.ready_channel())
            ready_channels.append(QString::fromStdString(channel));

        QTreeWidgetItem* item = new QTreeWidgetItem(ui->tree_versions);
        item->setIcon(COLUMN_VERSION, QIcon(":/img/update.svg"));
        item->setText(COLUMN_VERSION, version);
        item->setText(COLUMN_READY_CHANNELS, channelNames(ready_channels));
        item->setData(COLUMN_READY_CHANNELS, kReadyChannelsRole, ready_channels);
        item->setText(COLUMN_APPROVED_CHANNELS,
            approved_channels.isEmpty() ? tr("No channels") : channelNames(approved_channels));
        item->setData(COLUMN_APPROVED_CHANNELS, kApprovedChannelsRole, approved_channels);

        if (version == current_version)
            ui->tree_versions->setCurrentItem(item);
    }

    emit sig_currentChanged();
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::onUpdateProgressReceived(const proto::router::UpdateProgress& progress)
{
    if (isVisible())
        progress_timer_->start();

    if (progress.error_code() != proto::router::kErrorOk)
    {
        LOG(ERROR) << "Unable to get the progress of the updates:" << progress.error_code();
        return;
    }

    showDownloadStatus(progress.download());

    const QTreeWidgetItem* current = ui->tree_hosts->currentItem();
    const QString current_host_id = current ? current->text(HOST_COLUMN_HOST_ID) : QString();

    ui->tree_hosts->clear();

    for (const proto::router::UpdatingHost& host : progress.host())
    {
        const QString host_id = QString::number(host.host_id());

        QTreeWidgetItem* item = new QTreeWidgetItem(ui->tree_hosts);
        item->setIcon(HOST_COLUMN_HOST_ID, QIcon(":/img/update.svg"));
        item->setText(HOST_COLUMN_HOST_ID, host_id);
        item->setText(HOST_COLUMN_COMPUTER_NAME, QString::fromStdString(host.computer_name()));
        item->setText(HOST_COLUMN_VERSION, QString::fromStdString(host.host_version()));
        item->setText(HOST_COLUMN_TARGET_VERSION, QString::fromStdString(host.target_version()));
        item->setText(HOST_COLUMN_START_TIME, QLocale::system().toString(
            QDateTime::fromSecsSinceEpoch(host.start_time()), QLocale::ShortFormat));
        item->setText(HOST_COLUMN_STATUS, hostStatus(host));

        if (host_id == current_host_id)
            ui->tree_hosts->setCurrentItem(item);
    }
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::onUpdateResultReceived(const proto::router::UpdateResult& result)
{
    if (result.error_code() != proto::router::kErrorOk)
    {
        LOG(ERROR) << "Update request" << result.command_name() << "failed:" << result.error_code();
        MsgBox::warning(this, routerErrorText(result.error_code()));
    }

    reload();
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::onContextMenu(const QPoint& pos)
{
    QTreeWidgetItem* item = ui->tree_versions->itemAt(pos);
    if (!item)
        return;

    ui->tree_versions->setCurrentItem(item);
    emit sig_contextMenu(ui->tree_versions->viewport()->mapToGlobal(pos));
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::onHeaderContextMenu(const QPoint& pos)
{
    QPointer<QHeaderView> header = ui->tree_versions->header();
    AutoQPointer<QMenu> menu(new QMenu(this));

    // The version column is always shown.
    for (int i = COLUMN_READY_CHANNELS; i < header->count(); ++i)
    {
        ColumnAction* action = new ColumnAction(ui->tree_versions->headerItem()->text(i), i, menu);
        action->setChecked(!header->isSectionHidden(i));
        menu->addAction(action);
    }

    ColumnAction* action = dynamic_cast<ColumnAction*>(menu->exec(header->viewport()->mapToGlobal(pos)));
    if (!action || !header)
        return;

    header->setSectionHidden(action->columnIndex(), !action->isChecked());
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::fetchState()
{
    RouterSession* session = RouterController::session();
    if (!session || session->config().sessionType() != proto::router::SESSION_TYPE_ADMIN)
        return;

    session->requestUpdateState({ this, &RouterUpdatesWidget::onUpdateStateReceived });
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::fetchProgress()
{
    progress_timer_->stop();

    RouterSession* session = RouterController::session();
    if (!session || session->config().sessionType() != proto::router::SESSION_TYPE_ADMIN)
        return;

    session->requestUpdateProgress({ this, &RouterUpdatesWidget::onUpdateProgressReceived });
}

//--------------------------------------------------------------------------------------------------
QString RouterUpdatesWidget::channelName(const QString& channel) const
{
    if (channel == kStableUpdateChannel)
        return tr("Stable");

    if (channel == kBetaUpdateChannel)
        return tr("Beta");

    if (channel == kAlphaUpdateChannel)
        return tr("Alpha");

    return channel;
}

//--------------------------------------------------------------------------------------------------
QString RouterUpdatesWidget::channelNames(const QStringList& channels) const
{
    QStringList names;
    for (const QString& channel : channels)
        names.append(channelName(channel));

    return names.join(", ");
}

//--------------------------------------------------------------------------------------------------
QString RouterUpdatesWidget::approvalName(const QString& channel) const
{
    if (channel == kStableUpdateChannel)
        return tr("All channels");

    if (channel == kBetaUpdateChannel)
        return tr("Beta and Alpha");

    if (channel == kAlphaUpdateChannel)
        return tr("Alpha only");

    return tr("No channels");
}

//--------------------------------------------------------------------------------------------------
QString RouterUpdatesWidget::hostStatus(const proto::router::UpdatingHost& host) const
{
    switch (host.state())
    {
        case proto::router::UpdatingHost::STATE_COMMAND_SENT:
            return tr("Command sent");

        case proto::router::UpdatingHost::STATE_DOWNLOADING:
            return tr("Downloading (%1%)").arg(host.progress());

        case proto::router::UpdatingHost::STATE_FAILED:
            return tr("Update failed");

        case proto::router::UpdatingHost::STATE_INSTALLING:
            return tr("Installing");

        default:
            return QString();
    }
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::showDownloadStatus(const proto::router::UpdateDownload& download)
{
    const QString finish_time = QLocale::system().toString(
        QDateTime::fromSecsSinceEpoch(download.finish_time()), QLocale::ShortFormat);

    switch (download.state())
    {
        case proto::router::UpdateDownload::STATE_CHECKING:
            showStatus(":/img/reload.svg", tr("Checking for updates..."));
            break;

        case proto::router::UpdateDownload::STATE_DOWNLOADING:
            showStatus(":/img/reload.svg", tr("Downloading %1 (%2 of %3, %4%)")
                .arg(QString::fromStdString(download.file_name()))
                .arg(download.file_number()).arg(download.file_count()).arg(download.progress()));
            break;

        case proto::router::UpdateDownload::STATE_FINISHED:
            showStatus(":/img/done.svg", tr("Last check: %1").arg(finish_time));
            break;

        case proto::router::UpdateDownload::STATE_FAILED:
            showStatus(":/img/close.svg", tr("Last check failed: %1").arg(finish_time));
            break;

        default:
            showStatus(":/img/info.svg", tr("Updates have not been checked yet"));
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void RouterUpdatesWidget::showStatus(const QString& icon_path, const QString& text)
{
    ui->label_status_icon->setPixmap(GuiApplication::svgPixmap(icon_path, QSize(24, 24)));
    ui->label_status->setText(text);
}
