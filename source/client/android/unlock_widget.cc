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

#include "client/android/unlock_widget.h"

#include <QFileInfo>
#include <QHBoxLayout>
#include <QPainter>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <QWindow>

#include "base/logging.h"
#include "client/application.h"
#include "client/android/biometric_gate.h"
#include "client/storage/instance_settings.h"
#include "client/storage/master_password.h"
#include "client/storage/settings_store.h"
#include "client/storage/unlock_store.h"
#include "client/storage/user_settings.h"
#include "common/android/app_bar.h"
#include "common/android/button.h"
#include "common/android/card.h"
#include "common/android/controls.h"
#include "common/android/icon_button.h"
#include "common/android/label.h"
#include "common/android/line_edit.h"
#include "common/android/menu.h"
#include "common/android/message_dialog.h"
#include "common/android/scroll_area.h"

namespace {

constexpr int kFormMargin = 16;
constexpr int kFormSpacing = 8;
constexpr int kMaxNameLength = 64;
constexpr int kRowHeight = 48;
constexpr int kRowPadding = 8;
constexpr int kRowIconSize = 24;
constexpr int kRowIconSpacing = 12;
constexpr int kRowCornerRadius = 8;
constexpr double kDisabledOpacity = 0.38;
constexpr double kStateLayerOpacity = 0.12;

//--------------------------------------------------------------------------------------------------
QString selectedDatabaseId()
{
    return QFileInfo(Database::filePath()).completeBaseName();
}

// A row of the list of databases with an icon, a text and a menu button. A checked row is highlighted.
class ListRow final : public QAbstractButton
{
public:
    ListRow(const QString& icon_file_path, const QString& text);

    IconButton* menuButton() const { return button_menu_; }

    // QAbstractButton implementation.
    QSize sizeHint() const final;

protected:
    // QAbstractButton implementation.
    void paintEvent(QPaintEvent* event) final;
    void nextCheckState() final;

private:
    QString icon_file_path_;
    IconButton* button_menu_ = nullptr;

    Q_DISABLE_COPY_MOVE(ListRow)
};

//--------------------------------------------------------------------------------------------------
ListRow::ListRow(const QString& icon_file_path, const QString& text)
    : icon_file_path_(icon_file_path),
      button_menu_(new IconButton(":/img/material/more_vert.svg", this))
{
    setText(text);
    setCheckable(true);
    setFont(Controls::scaledFont(font(), Controls::kFontScale));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    QHBoxLayout* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addStretch();
    layout->addWidget(button_menu_);
}

//--------------------------------------------------------------------------------------------------
QSize ListRow::sizeHint() const
{
    const int text_width = QFontMetrics(font()).horizontalAdvance(text());
    const int button_width = button_menu_->sizeHint().width();
    return QSize(kRowPadding + kRowIconSize + kRowIconSpacing + text_width + button_width, kRowHeight);
}

//--------------------------------------------------------------------------------------------------
void ListRow::paintEvent(QPaintEvent* /* event */)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    if (!isEnabled())
        painter.setOpacity(kDisabledOpacity);

    const QColor accent = Controls::accentColor();

    if (isDown() || isChecked())
    {
        QColor layer = accent;
        layer.setAlphaF(kStateLayerOpacity);

        painter.setPen(Qt::NoPen);
        painter.setBrush(layer);
        painter.drawRoundedRect(rect(), kRowCornerRadius, kRowCornerRadius);
    }

    const int center_y = rect().center().y();
    const QSize icon_size(kRowIconSize, kRowIconSize);
    const int text_left = kRowPadding + kRowIconSize + kRowIconSpacing;

    QRect icon_rect(QPoint(kRowPadding, center_y - kRowIconSize / 2), icon_size);
    QRect text_rect(text_left, 0, width() - text_left - button_menu_->width(), center_y * 2);

    icon_rect = QStyle::visualRect(layoutDirection(), rect(), icon_rect);
    text_rect = QStyle::visualRect(layoutDirection(), rect(), text_rect);

    painter.drawPixmap(icon_rect.topLeft(), GuiApplication::svgPixmap(icon_file_path_, icon_size));

    painter.setPen(isChecked() ? accent : palette().color(QPalette::WindowText));
    painter.drawText(text_rect, Qt::AlignVCenter | Qt::AlignLeading,
                     painter.fontMetrics().elidedText(text(), Qt::ElideRight, text_rect.width()));
}

//--------------------------------------------------------------------------------------------------
void ListRow::nextCheckState()
{
    // Nothing
}

} // namespace

//--------------------------------------------------------------------------------------------------
UnlockWidget::UnlockWidget(QWidget* parent)
    : QWidget(parent),
      app_bar_(new AppBar(this)),
      button_create_(new IconButton(":/img/material/add_2.svg", this)),
      label_text_(new Label(QString(), Label::Role::BODY)),
      card_database_(new Card(Card::Role::OUTLINED)),
      label_error_(new Label(QString(), Label::Role::CAPTION)),
      edit_name_(new LineEdit()),
      edit_password_(new LineEdit()),
      edit_confirm_(new LineEdit()),
      button_biometric_(new Button(tr("Unlock with biometrics"), Button::Role::TEXT))
{
    setAutoFillBackground(true);
    hide();

    button_create_->hide();

    label_text_->setWordWrap(true);

    // A fixed hex keeps the error color readable on both light and dark cards and survives the
    // palette reset that the caption role applies on theme changes.
    label_error_->setStyleSheet(QString("color: %1;").arg(Controls::errorColor().name()));
    label_error_->setWordWrap(true);
    label_error_->setVisible(false);

    edit_name_->setLabel(tr("Name"));
    edit_name_->setMaxLength(kMaxNameLength);
    edit_password_->setLabel(tr("Password"));
    edit_password_->setEchoMode(QLineEdit::Password);
    edit_confirm_->setLabel(tr("Confirm Password"));
    edit_confirm_->setEchoMode(QLineEdit::Password);

    Button* accept = new Button(tr("OK"), Button::Role::FILLED);

    QWidget* form = new QWidget();
    QVBoxLayout* form_layout = new QVBoxLayout(form);
    form_layout->setContentsMargins(kFormMargin, kFormMargin, kFormMargin, kFormMargin);
    form_layout->setSpacing(kFormSpacing);
    form_layout->addWidget(label_text_);
    form_layout->addWidget(card_database_);
    form_layout->addWidget(label_error_);
    form_layout->addWidget(edit_name_);
    form_layout->addWidget(edit_password_);
    form_layout->addWidget(edit_confirm_);
    form_layout->addWidget(accept);
    form_layout->addWidget(button_biometric_);
    form_layout->addStretch();

    ScrollArea* scroll = new ScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setWidget(form);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(app_bar_);
    layout->addWidget(scroll, 1);

    connect(app_bar_, &AppBar::sig_backClicked, this, [this]() { goBack(); });
    connect(button_create_, &IconButton::clicked, this, &UnlockWidget::onCreate);
    connect(edit_name_, &LineEdit::returnPressed, this, &UnlockWidget::onAccept);
    connect(edit_password_, &LineEdit::returnPressed, this, &UnlockWidget::onAccept);
    connect(edit_confirm_, &LineEdit::returnPressed, this, &UnlockWidget::onAccept);
    connect(accept, &Button::clicked, this, &UnlockWidget::onAccept);
    connect(button_biometric_, &Button::clicked, this, &UnlockWidget::tryBiometricUnlock);

    parent->installEventFilter(this);
}

//--------------------------------------------------------------------------------------------------
UnlockWidget::~UnlockWidget() = default;

//--------------------------------------------------------------------------------------------------
void UnlockWidget::lock(BiometricPrompt biometric_prompt)
{
    reload();
    setMode(MasterPassword::isSet() ? Mode::UNLOCK : Mode::SET_PASSWORD);

    show();
    raise();

    // The biometric prompt comes by itself unless it waits for the button; the password entry stays
    // as the fallback if the user dismisses it.
    if (biometric_prompt == BiometricPrompt::AUTOMATIC && mode_ == Mode::UNLOCK && isBiometricAvailable())
    {
        QTimer::singleShot(MilliSeconds(0), this, &UnlockWidget::tryBiometricUnlock);
    }
    else
    {
        // Typing can start right away. With the biometric prompt the focus stays away so the
        // keyboard does not pop under the system sheet.
        edit_password_->setFocus();
    }
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::setDatabaseChoiceEnabled(bool enabled)
{
    card_database_->setEnabled(enabled);
    button_create_->setEnabled(enabled);
}

//--------------------------------------------------------------------------------------------------
bool UnlockWidget::goBack()
{
    if (mode_ != Mode::CREATE && mode_ != Mode::RENAME)
        return false;

    setMode(MasterPassword::isSet() ? Mode::UNLOCK : Mode::SET_PASSWORD);
    edit_password_->setFocus();
    return true;
}

//--------------------------------------------------------------------------------------------------
bool UnlockWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget() && !isHidden() &&
        (event->type() == QEvent::Resize || event->type() == QEvent::ContentsRectChange))
    {
        adjustGeometry();
    }

    return QWidget::eventFilter(watched, event);
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    adjustGeometry();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::onAccept()
{
    switch (mode_)
    {
        case Mode::UNLOCK:
            unlock();
            break;

        case Mode::SET_PASSWORD:
            setPassword();
            break;

        case Mode::CREATE:
            create();
            break;

        case Mode::RENAME:
            rename();
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::onCreate()
{
    setMode(Mode::CREATE);
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::tryBiometricUnlock()
{
    std::optional<BiometricGate::Blob> blob = BiometricGate::unpack(UnlockStore().biometricBlob());
    if (!blob.has_value())
        return;

    BiometricGate::Prompt prompt;
    prompt.title = tr("Unlock");
    prompt.negative_text = tr("Use password");

    // unlock() spins a nested event loop while the system prompt is shown; without this the screen
    // stays clickable and onAccept() could be re-entered in the middle of the prompt.
    setEnabled(false);
    BiometricGate::UnlockResult result = BiometricGate::unlock(*blob, prompt);
    setEnabled(true);

    switch (result.result)
    {
        case BiometricGate::Result::SUCCESS:
            if (MasterPassword::unlockWithKey(result.key))
            {
                finishUnlock();
                return;
            }
            // The blob decrypted but did not match the stored verifier; the enrollment is broken.
            dropBiometric(tr("Biometric unlock failed. Enter the master password."));
            break;

        case BiometricGate::Result::KEY_INVALIDATED:
            dropBiometric(tr("Biometrics changed. Enter the master password to continue."));
            break;

        case BiometricGate::Result::FAILED:
            showError(tr("Biometric unlock failed. Enter the master password."));
            break;

        case BiometricGate::Result::CANCELED:
            // The user chose to enter the password instead; stay silent.
            break;
    }

    // Every path past the switch falls back to manual entry.
    edit_password_->setFocus();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::adjustGeometry()
{
    QWidget* parent = parentWidget();

    QMargins margins;
    if (!parent->testAttribute(Qt::WA_ContentsMarginsRespectsSafeArea) && parent->windowHandle())
        margins = parent->windowHandle()->safeAreaMargins();

    setGeometry(parent->contentsRect());
    setContentsMargins(margins);
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::setMode(Mode mode)
{
    mode_ = mode;

    switch (mode_)
    {
        case Mode::UNLOCK:
            app_bar_->setTitle(tr("Unlock"));
            break;

        case Mode::SET_PASSWORD:
        {
            const QString name = SettingsStore().name();

            app_bar_->setTitle(tr("Set Master Password"));
            label_text_->setText(tr("Set a master password required to unlock the application."));
            edit_name_->setText(name.isEmpty() ? tr("Database #1") : name);
        }
        break;

        case Mode::CREATE:
            app_bar_->setTitle(tr("Create Database"));
            label_text_->setText(tr("Enter the name and the master password of the new database."));
            edit_name_->clear();
            break;

        case Mode::RENAME:
            app_bar_->setTitle(tr("Rename Database"));
            label_text_->setText(tr("Enter the new name of the database."));
            edit_name_->clear();
            for (const Database::Info& info : std::as_const(databases_))
            {
                if (info.id == rename_id_)
                    edit_name_->setText(info.name);
            }
            break;
    }

    const bool editing = mode_ == Mode::CREATE || mode_ == Mode::RENAME;

    app_bar_->setBackVisible(editing);
    app_bar_->setActions(mode_ == Mode::UNLOCK ? QList<QWidget*>{ button_create_ } : QList<QWidget*>());
    label_text_->setVisible(mode_ != Mode::UNLOCK);
    card_database_->setVisible(!editing);
    edit_name_->setVisible(mode_ != Mode::UNLOCK);
    edit_password_->setVisible(mode_ != Mode::RENAME);
    edit_confirm_->setVisible(mode_ == Mode::SET_PASSWORD || mode_ == Mode::CREATE);
    button_biometric_->setVisible(mode_ == Mode::UNLOCK && isBiometricAvailable());
    label_error_->setVisible(false);
    edit_password_->clear();
    edit_confirm_->clear();

    if (editing)
        edit_name_->setFocus();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::reload()
{
    const QString open_id = selectedDatabaseId();

    databases_ = Database::list();

    if (list_database_)
    {
        list_database_->hide();
        list_database_->deleteLater();
    }

    list_database_ = new QWidget();

    QVBoxLayout* list_layout = new QVBoxLayout(list_database_);
    list_layout->setContentsMargins(0, 0, 0, 0);
    list_layout->setSpacing(0);

    for (const Database::Info& info : std::as_const(databases_))
    {
        const QString id = info.id;

        ListRow* database = new ListRow(":/img/database.svg", info.name.isEmpty() ? tr("Unnamed database") : info.name);
        database->setChecked(id == open_id);
        connect(database, &ListRow::clicked, this, [this, id]() { open(id); });

        IconButton* button_menu = database->menuButton();
        connect(button_menu, &IconButton::clicked, this, [this, id, button_menu]() { showMenu(id, button_menu); });

        list_layout->addWidget(database);
    }

    card_database_->contentLayout()->insertWidget(0, list_database_);
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::showMenu(const QString& id, QWidget* anchor)
{
    enum { kRename, kDelete };

    Menu* menu = new Menu(this);
    menu->addItem(tr("Rename"), ":/img/material/edit.svg");
    menu->addItem(tr("Delete"), ":/img/material/delete.svg");

    connect(menu, &Menu::sig_triggered, this, [this, id](int index)
    {
        switch (index)
        {
            case kRename:
                rename_id_ = id;
                setMode(Mode::RENAME);
                break;

            case kDelete:
                remove(id);
                break;

            default:
                break;
        }
    });

    menu->popup(QRect(anchor->mapToGlobal(QPoint(0, 0)), anchor->size()));
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::open(const QString& id)
{
    if (id == selectedDatabaseId())
        return;

    UserSettings().setLastDatabase(id);
    Application::restart();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::remove(const QString& id)
{
    QString name;
    for (const Database::Info& info : std::as_const(databases_))
    {
        if (info.id == id)
            name = info.name;
    }

    const QString question =
        tr("The database \"%1\" with all its records and settings will be deleted.\nDelete the database?")
            .arg(name.isEmpty() ? tr("Unnamed database") : name);

    if (!MessageDialog::importantConfirm(this, tr("Delete Database"), question, tr("Delete"), Seconds(10)))
        return;

    const bool is_open = id == selectedDatabaseId();

    if (!Database::remove(id))
    {
        LOG(ERROR) << "Unable to delete the database";

        if (is_open)
            Database::select(id);

        showError(tr("Unable to delete the database."));
        return;
    }

    InstanceSettings::remove(id);

    LOG(INFO) << "Database deleted by user";

    if (is_open)
    {
        Application::restart();
        return;
    }

    reload();
}

//--------------------------------------------------------------------------------------------------
bool UnlockWidget::isNameAccepted(const QString& name, const QString& own_id)
{
    if (name.isEmpty())
    {
        showError(tr("Name cannot be empty."));
        edit_name_->setFocus();
        return false;
    }

    if (name.length() > kMaxNameLength)
    {
        showError(tr("Too long name. The maximum length of the name is %n characters.", "", kMaxNameLength));
        edit_name_->setFocus();
        return false;
    }

    for (const Database::Info& info : std::as_const(databases_))
    {
        if (info.id != own_id && info.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            showError(tr("A database with this name already exists."));
            edit_name_->setFocus();
            return false;
        }
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool UnlockWidget::isPasswordAccepted()
{
    if (edit_password_->text().length() < MasterPassword::kMinPasswordLength)
    {
        showError(tr("The password can not be shorter than %n characters.",
                     "", MasterPassword::kMinPasswordLength));
        edit_password_->setFocus();
        return false;
    }

    if (edit_password_->text() != edit_confirm_->text())
    {
        showError(tr("The entered passwords do not match."));
        edit_confirm_->setFocus();
        edit_confirm_->selectAll();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::unlock()
{
    switch (MasterPassword::unlock(SecureString(edit_password_->text())))
    {
        case MasterPassword::Result::SUCCESS:
            break;

        case MasterPassword::Result::INVALID_PASSWORD:
            showError(tr("Invalid master password."));
            edit_password_->setFocus();
            edit_password_->selectAll();
            return;

        default:
            showError(tr("Unable to unlock the database."));
            return;
    }

    finishUnlock();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::setPassword()
{
    const QString name = edit_name_->text().trimmed();
    if (!isNameAccepted(name, selectedDatabaseId()) || !isPasswordAccepted())
        return;

    if (MasterPassword::setNew(SecureString(edit_password_->text())) != MasterPassword::Result::SUCCESS)
    {
        showError(tr("Unable to set master password."));
        return;
    }

    // The master key changed, so any biometric enrollment bound to the old key no longer works.
    UnlockStore().clearBiometricUnlock();

    if (!SettingsStore().setName(name))
        LOG(ERROR) << "Unable to write the name of the database";

    finishUnlock();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::create()
{
    const QString name = edit_name_->text().trimmed();
    if (!isNameAccepted(name, QString()) || !isPasswordAccepted())
        return;

    const QString open_id = selectedDatabaseId();
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);

    if (!Database::create(id))
    {
        LOG(ERROR) << "Unable to create the database";
        showError(tr("Unable to create the database."));
        return;
    }

    Database::select(id);

    if (MasterPassword::setNewLocked(SecureString(edit_password_->text())) != MasterPassword::Result::SUCCESS ||
        !SettingsStore().setName(name))
    {
        LOG(ERROR) << "Unable to create the database";
        Database::remove(id);
        Database::select(open_id);
        showError(tr("Unable to create the database."));
        return;
    }

    Database::select(open_id);

    LOG(INFO) << "Database created by user";
    UserSettings().setLastDatabase(id);
    Application::restart();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::rename()
{
    const QString id = rename_id_;
    const QString name = edit_name_->text().trimmed();
    if (!isNameAccepted(name, id))
        return;

    const QString open_id = selectedDatabaseId();

    if (id != open_id)
        Database::select(id);

    const bool renamed = SettingsStore().setName(name);

    if (id != open_id)
        Database::select(open_id);

    if (!renamed)
    {
        LOG(ERROR) << "Unable to rename the database";
        showError(tr("Unable to rename the database."));
        return;
    }

    LOG(INFO) << "Database renamed by user";
    reload();
    goBack();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::finishUnlock()
{
    edit_password_->clear();
    edit_confirm_->clear();
    QGuiApplication::inputMethod()->hide();
    hide();

    emit sig_unlocked();
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::showError(const QString& message)
{
    label_error_->setText(message);
    label_error_->setVisible(true);
}

//--------------------------------------------------------------------------------------------------
bool UnlockWidget::isBiometricAvailable() const
{
    return UnlockStore().isBiometricUnlockEnabled() &&
        BiometricGate::status() == BiometricGate::Status::AVAILABLE;
}

//--------------------------------------------------------------------------------------------------
void UnlockWidget::dropBiometric(const QString& message)
{
    UnlockStore().clearBiometricUnlock();
    button_biometric_->hide();

    showError(message);
}
