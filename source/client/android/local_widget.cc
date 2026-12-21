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

#include "client/android/local_widget.h"

#include <QFileDialog>
#include <QHeaderView>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#include "base/auto_qpointer.h"
#include "base/logging.h"
#include "base/crypto/data_cryptor.h"
#include "client/config.h"
#include "client/android/local_group_editor.h"
#include "client/android/local_host_editor.h"
#include "client/android/password_dialog.h"
#include "client/android/search_widget.h"
#include "client/online_checker/online_checker.h"
#include "client/router/router_controller.h"
#include "client/storage/backup.h"
#include "client/storage/local_group_store.h"
#include "client/storage/local_host_store.h"
#include "client/storage/router_store.h"
#include "common/gui_application.h"
#include "common/android/bottom_sheet.h"
#include "common/android/icon_button.h"
#include "common/android/menu.h"
#include "common/android/message_dialog.h"
#include "common/android/tree_widget.h"
#include "proto/peer.h"

namespace {

constexpr int kPageTree = 0;
constexpr int kPageHosts = 1;
constexpr int kPageHostEditor = 2;
constexpr int kPageGroupEditor = 3;
constexpr int kPageSearch = 4;

// Item data roles. A host row (an ungrouped host shown at the root) carries kHostIdRole; a group
// row carries kGroupIdRole.
constexpr int kGroupIdRole = Qt::UserRole;
constexpr int kHostIdRole = Qt::UserRole + 1;

} // namespace

//--------------------------------------------------------------------------------------------------
LocalWidget::LocalWidget(QWidget* parent)
    : QWidget(parent),
      stack_(new QStackedWidget(this)),
      tree_(new TreeWidget(this)),
      tree_host_(new TreeWidget(this)),
      group_editor_(new LocalGroupEditor(this)),
      host_editor_(new LocalHostEditor(this)),
      search_page_(new SearchWidget(this)),
      button_search_(new IconButton(":/img/material/search.svg", this)),
      button_refresh_(new IconButton(":/img/material/refresh.svg", this)),
      button_overflow_(new IconButton(":/img/material/more_vert.svg", this)),
      online_checker_(new OnlineChecker(this))
{
    // The action buttons live in the app bar; AppBar::setActions() reparents and shows the ones it
    // receives. Hidden by default so they do not linger in this widget.
    button_search_->hide();
    button_refresh_->hide();
    button_overflow_->hide();

    // Two columns: the entry name and, for ungrouped hosts shown at the root, its address.
    tree_->setColumnCount(2);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);

    // Tree page: the group accordion.
    QWidget* tree_page = new QWidget(stack_);
    QVBoxLayout* tree_layout = new QVBoxLayout(tree_page);
    tree_layout->setContentsMargins(0, 0, 0, 0);
    tree_layout->setSpacing(0);
    tree_layout->addWidget(tree_);

    // Hosts page: the two-column host list. Its title and back button live in the app bar.
    QWidget* host_page = new QWidget(stack_);
    QVBoxLayout* host_layout = new QVBoxLayout(host_page);
    host_layout->setContentsMargins(0, 0, 0, 0);
    host_layout->setSpacing(0);

    tree_host_->setRootIsDecorated(false);
    tree_host_->setColumnCount(2);
    tree_host_->header()->setStretchLastSection(false);
    tree_host_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_host_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);

    host_layout->addWidget(tree_host_, 1);

    stack_->addWidget(tree_page);
    stack_->addWidget(host_page);
    stack_->addWidget(host_editor_);
    stack_->addWidget(group_editor_);
    stack_->addWidget(search_page_);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(stack_);

    connect(tree_, &QTreeWidget::itemClicked, this, &LocalWidget::onItemActivated);

    // A tap on a host opens the session-type chooser. The group tree is routed through
    // onItemActivated (it must also open groups); the host list has only hosts.
    connect(tree_host_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int)
    {
        if (item && item->data(0, kHostIdRole).isValid())
            showSessionMenu(item->data(0, kHostIdRole).toLongLong());
    });

    connect(button_search_, &IconButton::clicked, this, &LocalWidget::showSearch);
    connect(button_refresh_, &IconButton::clicked, this, &LocalWidget::onRefreshClicked);
    connect(search_page_, &SearchWidget::sig_activated, this, [this](const QVariant& data)
    {
        showSessionMenu(data.toLongLong());
    });
    connect(button_overflow_, &IconButton::clicked, this, &LocalWidget::onShowMenu);
    connect(host_editor_, &LocalHostEditor::sig_accepted, this, &LocalWidget::returnFromEditor);
    connect(group_editor_, &LocalGroupEditor::sig_accepted, this, &LocalWidget::returnFromEditor);

    // A long press opens the row for editing: an ungrouped host in the tree, a group in the tree,
    // or a host inside an opened group.
    connect(tree_, &TreeWidget::sig_itemLongPressed, this, [this](QTreeWidgetItem* item)
    {
        if (item->data(0, kHostIdRole).isValid())
            editHost(item->data(0, kHostIdRole).toLongLong());
        else
            editGroup(item->data(0, kGroupIdRole).toLongLong());
    });
    connect(tree_host_, &TreeWidget::sig_itemLongPressed, this, [this](QTreeWidgetItem* item)
    {
        editHost(item->data(0, kHostIdRole).toLongLong());
    });

    connect(online_checker_, &OnlineChecker::sig_checkerResult,
            this, &LocalWidget::onOnlineCheckerResult);

    RouterController* controller = RouterController::instance();
    connect(controller, &RouterController::sig_localGroupsChanged, this, &LocalWidget::onLocalRecordsChanged);
    connect(controller, &RouterController::sig_localHostsChanged, this, &LocalWidget::onLocalRecordsChanged);

    reload();
}

//--------------------------------------------------------------------------------------------------
LocalWidget::~LocalWidget() = default;

//--------------------------------------------------------------------------------------------------
QList<QWidget*> LocalWidget::appBarActions() const
{
    // The editor and search screens have their own forms; no browsing actions there.
    if (isEditorPage() || isSearchPage())
        return {};

    return { button_search_, button_refresh_, button_overflow_ };
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::reload()
{
    // Host and group names are decrypted with the master-password-derived key, so the tree is empty
    // until the cryptor is unlocked.
    if (!DataCryptor::instance().isValid())
        return;

    showTree();

    const int scroll_position = tree_->verticalScrollBar()->value();

    QSet<qint64> collapsed_groups;
    for (QTreeWidgetItemIterator it(tree_, QTreeWidgetItemIterator::HasChildren); *it; ++it)
    {
        if (!(*it)->isExpanded())
            collapsed_groups.insert((*it)->data(0, kGroupIdRole).toLongLong());
    }

    tree_->clear();
    tree_outdated_ = false;

    // Top-level groups, then the ungrouped hosts (group_id 0) shown directly at the root.
    populateGroups(0, nullptr, collapsed_groups);

    OnlineChecker::HostList hosts;
    const QIcon icon = GuiApplication::svgIcon(":/img/computer.svg");
    const QIcon unread_icon = GuiApplication::svgIcon(":/img/computer-unknown.svg");
    QList<LocalHostConfig> root_hosts;
    const Database::ReadResult result = LocalHostStore().list(0, &root_hosts);
    if (result != Database::ReadResult::OK)
        LOG(ERROR) << "Unable to read the ungrouped hosts:" << result;

    for (const LocalHostConfig& host : std::as_const(root_hosts))
    {
        QTreeWidgetItem* item = new QTreeWidgetItem(tree_, { host.name(), host.address() });
        item->setData(0, kHostIdRole, host.id());

        if (!host.isValid())
        {
            item->setIcon(0, unread_icon);
            continue;
        }

        item->setIcon(0, icon);
        hosts.append(host);
    }

    // The range of the scroll bar is known once the rows are laid out.
    tree_->doItemsLayout();
    tree_->verticalScrollBar()->setValue(scroll_position);

    online_checker_->start(hosts);
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::goBack()
{
    if (isEditorPage())
    {
        returnFromEditor();
    }
    else if (isSearchPage())
    {
        returnToTree();
        emit sig_searchModeChanged(false);
    }
    else
    {
        returnToTree();
    }
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::searchQuery(const QString& query)
{
    if (query.isEmpty())
    {
        search_page_->setResults({}, QString());
        return;
    }

    QList<SearchWidget::Result> results;
    QList<LocalHostConfig> matches;
    const Database::ReadResult read_result = LocalHostStore().search(query, &matches);
    if (read_result != Database::ReadResult::OK)
        LOG(ERROR) << "Unable to search the hosts:" << read_result;

    for (const LocalHostConfig& host : std::as_const(matches))
    {
        SearchWidget::Result result;
        result.title = host.name();
        result.subtitle = host.address();
        result.icon_file_path = host.isValid() ? ":/img/computer.svg" : ":/img/computer-unknown.svg";
        result.data = host.id();
        results.append(result);
    }

    search_page_->setResults(results, query);
}

//--------------------------------------------------------------------------------------------------
bool LocalWidget::isEditorPage() const
{
    const int page = stack_->currentIndex();
    return page == kPageHostEditor || page == kPageGroupEditor;
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onItemActivated(QTreeWidgetItem* item, int /* column */)
{
    if (!item)
        return;

    // A tap on a host row opens the session-type chooser; on a group row it opens the host list.
    if (item->data(0, kHostIdRole).isValid())
    {
        showSessionMenu(item->data(0, kHostIdRole).toLongLong());
        return;
    }

    showHosts(item->data(0, kGroupIdRole).toLongLong(), item->text(0));
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onShowMenu()
{
    enum { kAddGroup, kAddHost, kImport, kExport, kChangeDatabase };

    Menu* menu = new Menu(this);
    menu->addItem(tr("Add Group"), ":/img/material/create_new_folder.svg");
    menu->addItem(tr("Add Host"), ":/img/material/add_2.svg");
    menu->addItem(tr("Restore from Backup"), ":/img/material/download.svg");
    menu->addItem(tr("Create Backup"), ":/img/material/upload.svg");
    menu->addItem(tr("Change Database"), ":/img/material/lock.svg");

    connect(menu, &Menu::sig_triggered, this, [this](int index)
    {
        switch (index)
        {
            case kImport: onImport(); break;
            case kExport: onExport(); break;
            case kAddGroup: onAddGroup(); break;
            case kAddHost: onAddHost(); break;
            case kChangeDatabase: emit sig_changeDatabaseRequested(); break;
            default: break;
        }
    });

    // Anchor the menu to the button; it drops from the button's near edge per layout direction.
    menu->popup(QRect(button_overflow_->mapToGlobal(QPoint(0, 0)), button_overflow_->size()));
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onImport()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Restore from Backup"), QString(), tr("Aspia Backup (*.aspia-backup)"));
    if (path.isEmpty())
        return;

    RouterConfig router;
    const bool sync_enabled =
        RouterStore().find(&router) == Database::FindResult::FOUND && router.isSyncEnabled();

    const QString text = sync_enabled ?
        tr("Everything stored now is deleted and replaced with what the backup holds. The synchronized data "
           "on the router and on the other devices of the account saved in the backup will be replaced as "
           "well.") :
        tr("Everything stored now is deleted and replaced with what the backup holds.");

    if (!MessageDialog::confirm(this, tr("Restore from Backup"), text, tr("Restore")))
        return;

    // A backup made here opens with the key the data is already open with. One made elsewhere
    // takes the master password of that installation.
    SecureString password;
    Backup::Report report;
    Backup::Result result = Backup::importFromFile(Database::instance(), path, password, &report);

    if (result == Backup::Result::WRONG_PASSWORD)
    {
        AutoQPointer<PasswordDialog> dialog(new PasswordDialog(PasswordDialog::Mode::ENTER, this));
        if (dialog->exec() != QDialog::Accepted)
            return;

        password = dialog->password();
        result = Backup::importFromFile(Database::instance(), path, password, &report);
    }

    QString message;

    switch (result)
    {
        case Backup::Result::SUCCESS:
            break;

        case Backup::Result::WRONG_PASSWORD:
            message = tr("Invalid password.");
            break;

        case Backup::Result::UNSUPPORTED_VERSION:
            message = tr("Unsupported file format version.");
            break;

        case Backup::Result::NOTHING_IMPORTED:
            message = tr("The backup carries no data, so nothing was changed.");
            break;

        default:
            message = tr("Failed to restore from the backup.");
            break;
    }

    if (!message.isEmpty())
    {
        MessageDialog::info(this, tr("Restore from Backup"), message);
        return;
    }

    QStringList lines;

    if (report.router)
        lines.append(tr("Router imported"));

    lines << tr("Router hosts imported: %1").arg(report.router_hosts)
          << tr("Personal groups imported: %1").arg(report.local_groups)
          << tr("Personal hosts imported: %1").arg(report.local_hosts)
          << tr("Credentials imported: %1").arg(report.credentials)
          << tr("Profiles imported: %1").arg(report.profiles);

    // The router is reloaded before the message, whose event loop lets a session of the replaced
    // router write its old record over the imported one.
    RouterController::instance()->reload();

    MessageDialog::info(this, tr("Restore from Backup"), lines.join('\n'));

    reload();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onExport()
{
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Create Backup"), "aspia_backup.aspia-backup",
        tr("Aspia Backup (*.aspia-backup)"));
    if (path.isEmpty())
        return;

    Backup::Report report;
    QString message;

    switch (Backup::exportToFile(Database::instance(), path, &report))
    {
        case Backup::Result::SUCCESS:
            break;

        case Backup::Result::FILE_ERROR:
            message = tr("Unable to write the file.");
            break;

        case Backup::Result::UNREADABLE_RECORD:
            message = tr("Some records of the database are damaged. Fix or delete them and try again.");
            break;

        default:
            message = tr("Failed to create the backup.");
            break;
    }

    if (!message.isEmpty())
    {
        MessageDialog::info(this, tr("Create Backup"), message);
        return;
    }

    MessageDialog::info(this, tr("Create Backup"),
        tr("The file is written to %1. To open it elsewhere the master password of this "
           "installation is needed.").arg(path));
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onAddGroup()
{
    // current_group_id_ holds the target: the open group on the host page, or the root on the tree.
    group_editor_->prepareForAdd(current_group_id_);
    stack_->setCurrentIndex(kPageGroupEditor);
    emit sig_titleChanged(tr("Add Group"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onAddHost()
{
    // current_group_id_ holds the target: the open group on the host page, or the root on the tree.
    host_editor_->prepareForAdd(current_group_id_);
    stack_->setCurrentIndex(kPageHostEditor);
    emit sig_titleChanged(tr("Add Host"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onOnlineCheckerResult(qint64 entry_id, OnlineStatus status)
{
    const char* icon_path = ":/img/computer.svg";

    switch (status)
    {
        case OnlineStatus::ONLINE:
            icon_path = ":/img/computer-online.svg";
            break;

        case OnlineStatus::OFFLINE:
            icon_path = ":/img/computer-offline.svg";
            break;

        case OnlineStatus::SKIPPED:
            icon_path = ":/img/computer-unknown.svg";
            break;

        default:
            break;
    }

    const QIcon icon = GuiApplication::svgIcon(icon_path);

    // The host may be shown in the root tree (ungrouped) or in an opened group's list.
    for (TreeWidget* tree : { tree_, tree_host_ })
    {
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
        {
            QTreeWidgetItem* item = tree->topLevelItem(i);
            const QVariant host_id = item->data(0, kHostIdRole);
            if (host_id.isValid() && host_id.toLongLong() == entry_id)
                item->setIcon(0, icon);
        }
    }
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onRefreshClicked()
{
    // Recheck the hosts visible on the current page: the open group's list, or the ungrouped hosts
    // at the root. invalidate() drops their cached status so start() issues a fresh probe.
    const qint64 group_id = (stack_->currentIndex() == kPageHosts) ? current_group_id_ : 0;

    QList<qint64> entry_ids;
    OnlineChecker::HostList hosts;
    QList<LocalHostConfig> group_hosts;
    const Database::ReadResult result = LocalHostStore().list(group_id, &group_hosts);
    if (result != Database::ReadResult::OK)
        LOG(ERROR) << "Unable to read the hosts of group" << group_id << ":" << result;

    for (const LocalHostConfig& host : std::as_const(group_hosts))
    {
        entry_ids.append(host.id());
        hosts.append(host);
    }

    online_checker_->invalidate(entry_ids);

    // Reset the probed hosts to the neutral icon before starting, so it is visible that the statuses
    // are being refreshed instead of leaving the stale online/offline marks during the recheck.
    const QIcon neutral_icon = GuiApplication::svgIcon(":/img/computer.svg");
    for (TreeWidget* tree : { tree_, tree_host_ })
    {
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
        {
            QTreeWidgetItem* item = tree->topLevelItem(i);
            const QVariant host_id = item->data(0, kHostIdRole);
            if (host_id.isValid() && entry_ids.contains(host_id.toLongLong()))
                item->setIcon(0, neutral_icon);
        }
    }

    online_checker_->start(hosts);
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::onLocalRecordsChanged()
{
    const int page = stack_->currentIndex();

    if (page == kPageTree)
    {
        reload();
        return;
    }

    tree_outdated_ = true;

    if (page != kPageHosts)
        return;

    LocalGroupConfig group;
    if (LocalGroupStore().find(current_group_id_, &group) != Database::FindResult::FOUND)
    {
        LOG(INFO) << "Group" << current_group_id_ << "is not shown any more";
        reload();
        return;
    }

    const int scroll_position = tree_host_->verticalScrollBar()->value();

    showHosts(current_group_id_, group.name());

    // The range of the scroll bar is known once the rows are laid out.
    tree_host_->doItemsLayout();
    tree_host_->verticalScrollBar()->setValue(scroll_position);
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::populateGroups(qint64 parent_id, QTreeWidgetItem* parent, const QSet<qint64>& collapsed_groups)
{
    const QIcon icon = GuiApplication::svgIcon(":/img/folder.svg");

    QList<LocalGroupConfig> groups;
    if (!LocalGroupStore().list(parent_id, &groups))
        LOG(ERROR) << "Unable to read the groups of group" << parent_id;

    for (const LocalGroupConfig& group : std::as_const(groups))
    {
        QTreeWidgetItem* item = parent ? new QTreeWidgetItem(parent, { group.name() })
                                       : new QTreeWidgetItem(tree_, { group.name() });
        item->setIcon(0, icon);
        item->setData(0, kGroupIdRole, group.id());
        // A group row has no trailing address; spanning it across both columns keeps the accordion
        // chevron at the row edge instead of the column boundary.
        item->setFirstColumnSpanned(true);
        item->setExpanded(!collapsed_groups.contains(group.id()));

        populateGroups(group.id(), item, collapsed_groups);
    }
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::showTree()
{
    // A new host added from the tree goes to the root (ungrouped).
    current_group_id_ = 0;

    stack_->setCurrentIndex(kPageTree);
    emit sig_titleChanged(QString(), false);
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::returnToTree()
{
    if (tree_outdated_)
        reload();
    else
        showTree();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::showHosts(qint64 group_id, const QString& title)
{
    // A new host added from this page goes to the open group.
    current_group_id_ = group_id;

    tree_host_->clear();

    OnlineChecker::HostList hosts;
    const QIcon icon = GuiApplication::svgIcon(":/img/computer.svg");
    const QIcon unread_icon = GuiApplication::svgIcon(":/img/computer-unknown.svg");

    QList<LocalHostConfig> group_hosts;
    const Database::ReadResult result = LocalHostStore().list(group_id, &group_hosts);
    if (result != Database::ReadResult::OK)
        LOG(ERROR) << "Unable to read the hosts of group" << group_id << ":" << result;

    for (const LocalHostConfig& host : std::as_const(group_hosts))
    {
        QTreeWidgetItem* item = new QTreeWidgetItem(tree_host_, { host.name(), host.address() });
        item->setData(0, kHostIdRole, host.id());

        // A record that did not open has no address to reach it by, so there is nothing to
        // check and the mark stays on the row.
        if (!host.isValid())
        {
            item->setIcon(0, unread_icon);
            continue;
        }

        item->setIcon(0, icon);
        hosts.append(host);
    }

    online_checker_->start(hosts);

    stack_->setCurrentIndex(kPageHosts);
    emit sig_titleChanged(title, true);
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::showSessionMenu(qint64 host_id)
{
    static const struct
    {
        proto::peer::SessionType type;
        const char* name;
        const char* icon;
    } kSessions[] =
    {
        { proto::peer::SESSION_TYPE_DESKTOP,       QT_TRANSLATE_NOOP("LocalWidget", "Desktop"),
          ":/img/workstation.svg" },
        { proto::peer::SESSION_TYPE_FILE_TRANSFER, QT_TRANSLATE_NOOP("LocalWidget", "File Transfer"),
          ":/img/file-explorer.svg" },
        { proto::peer::SESSION_TYPE_CHAT,          QT_TRANSLATE_NOOP("LocalWidget", "Chat"),
          ":/img/chat.svg" },
    };

    BottomSheet* sheet = new BottomSheet(this);
    for (const auto& session : kSessions)
        sheet->addItem(tr(session.name), session.icon, false, false);

    connect(sheet, &BottomSheet::sig_triggered, this, [this, host_id](int index)
    {
        emit sig_connectHost(host_id, kSessions[index].type);
    });

    sheet->showSheet();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::editGroup(qint64 group_id)
{
    if (!group_editor_->prepareForEdit(group_id))
        return;

    stack_->setCurrentIndex(kPageGroupEditor);
    emit sig_titleChanged(tr("Edit Group"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::editHost(qint64 host_id)
{
    if (!host_editor_->prepareForEdit(host_id))
        return;

    stack_->setCurrentIndex(kPageHostEditor);
    emit sig_titleChanged(tr("Edit Host"), true);
    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::returnFromEditor()
{
    // Return to where the editor was opened from, refreshing so a newly saved host shows up. The
    // page is switched first so appBarActions() reflects the destination when the actions update.
    LocalGroupConfig group;
    const bool group_shown = current_group_id_ != 0 &&
        LocalGroupStore().find(current_group_id_, &group) == Database::FindResult::FOUND;

    if (group_shown)
    {
        // A group may have been added to the open one, and the tree does not hold it yet.
        tree_outdated_ = true;
        showHosts(current_group_id_, group.name());
    }
    else
    {
        reload();
    }

    emit sig_appBarActionsChanged();
}

//--------------------------------------------------------------------------------------------------
void LocalWidget::showSearch()
{
    search_page_->reset();
    stack_->setCurrentIndex(kPageSearch);
    emit sig_searchModeChanged(true);
}

//--------------------------------------------------------------------------------------------------
bool LocalWidget::isSearchPage() const
{
    return stack_->currentIndex() == kPageSearch;
}
