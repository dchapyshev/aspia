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

#include "host/android/permissions_widget.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QJniEnvironment>
#include <QJniObject>
#include <QStackedWidget>
#include <QVariant>
#include <QVBoxLayout>

#include "base/logging.h"
#include "common/android/button.h"
#include "common/android/card.h"
#include "common/android/label.h"
#include "common/android/scroll_area.h"

namespace {

constexpr int kContentMargin = 16;
constexpr int kCardSpacing = 16;
constexpr int kButtonSpacing = 8;

const char kInputServiceClass[] = "org/aspia/host/InputService";
const char kMenuClass[] = "org/aspia/host/FloatingMenu";
const char kActivityClass[] = "org/aspia/host/HostActivity";

} // namespace

//--------------------------------------------------------------------------------------------------
PermissionsWidget::PermissionsWidget(QWidget* parent)
    : QWidget(parent),
      stack_(new QStackedWidget(this)),
      list_page_(new ScrollArea(this)),
      consent_page_(createConsentPage())
{
    LOG(INFO) << "Ctor";

    QWidget* content = new QWidget(list_page_);

    QVBoxLayout* layout = new QVBoxLayout(content);
    layout->setContentsMargins(kContentMargin, kContentMargin, kContentMargin, kContentMargin);
    layout->setSpacing(kCardSpacing);

    Label* intro = new Label(
        tr("The following permissions are required for the app to work. Grant them in the system "
           "settings."),
        Label::Role::BODY, content);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    const struct
    {
        Permission permission;
        QString name;
    } permissions[] =
    {
        // The names the settings of Android use, so the user finds them there.
        { Permission::ACCESSIBILITY, tr("Accessibility service") },
        { Permission::OVERLAY, tr("Display over other apps") },
        { Permission::NOTIFICATIONS, tr("Notifications") }
    };

    for (const auto& item : permissions)
    {
        Card* card = new Card(content);

        Label* name = new Label(item.name, Label::Role::BODY, card);
        name->setWordWrap(true);

        Row row;
        row.permission = item.permission;
        row.open_button = new Button(tr("Open"), Button::Role::FILLED, card);
        row.granted_label = new Label(tr("Granted"), Label::Role::CAPTION, card);

        const Permission permission = item.permission;
        connect(row.open_button, &Button::clicked, this, [this, permission]()
        {
            onOpenClicked(permission);
        });

        QHBoxLayout* card_row = new QHBoxLayout();
        card_row->setContentsMargins(0, 0, 0, 0);
        card_row->addWidget(name, 1);
        card_row->addWidget(row.open_button);
        card_row->addWidget(row.granted_label);

        card->contentLayout()->addLayout(card_row);

        if (item.permission == Permission::ACCESSIBILITY)
        {
            row.restart_label = new Label(
                tr("The service is turned on, but Android has stopped it. Turn it off and on again."),
                Label::Role::CAPTION, card);
            row.restart_label->setWordWrap(true);
            row.restart_label->hide();
            card->contentLayout()->addWidget(row.restart_label);
        }
        layout->addWidget(card);

        rows_.append(row);
    }

    layout->addStretch();
    list_page_->setWidget(content);

    stack_->addWidget(list_page_);
    stack_->addWidget(consent_page_);

    QVBoxLayout* outer_layout = new QVBoxLayout(this);
    outer_layout->setContentsMargins(0, 0, 0, 0);
    outer_layout->addWidget(stack_);
}

//--------------------------------------------------------------------------------------------------
PermissionsWidget::~PermissionsWidget()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
bool PermissionsWidget::refresh()
{
    bool all_granted = true;

    for (const Row& row : std::as_const(rows_))
    {
        const bool granted = isGranted(row.permission);

        row.open_button->setVisible(!granted);
        row.granted_label->setVisible(granted);

        if (row.restart_label)
            row.restart_label->setVisible(!granted && isAccessibilityEnabled());

        if (!granted)
            all_granted = false;
    }

    return all_granted;
}

//--------------------------------------------------------------------------------------------------
void PermissionsWidget::goBack()
{
    stack_->setCurrentWidget(list_page_);
    emit sig_titleChanged(QString(), false);
}

//--------------------------------------------------------------------------------------------------
QWidget* PermissionsWidget::createConsentPage()
{
    QWidget* page = new QWidget(this);
    ScrollArea* scroll_area = new ScrollArea(page);
    QWidget* content = new QWidget(scroll_area);

    QVBoxLayout* content_layout = new QVBoxLayout(content);
    content_layout->setContentsMargins(
        kContentMargin, kContentMargin, kContentMargin, kContentMargin);
    content_layout->setSpacing(kCardSpacing);

    const QString paragraphs[] =
    {
        tr("Aspia Host uses the AccessibilityService API of Android so that the user you allow to "
           "connect can control this device. During a session, the application performs the taps, "
           "gestures, key presses and text input sent by that user."),
        tr("The service is also used to show the menu of Aspia Host over other applications."),
        tr("The service is not used to collect or store the contents of other applications. You can "
           "turn it off at any time in the settings of Android.")
    };

    for (const QString& paragraph : paragraphs)
    {
        Label* label = new Label(paragraph, Label::Role::BODY, content);
        label->setWordWrap(true);
        content_layout->addWidget(label);
    }

    content_layout->addStretch();
    scroll_area->setWidget(content);

    Button* decline_button = new Button(tr("Decline"), Button::Role::TEXT, page);
    Button* agree_button = new Button(tr("Agree"), Button::Role::FILLED, page);

    connect(decline_button, &Button::clicked, this, [this]()
    {
        LOG(INFO) << "[ACTION] Accessibility service declined by user";
        goBack();
    });

    connect(agree_button, &Button::clicked, this, [this]()
    {
        LOG(INFO) << "[ACTION] Accessibility service accepted by user";
        goBack();
        openSettings(Permission::ACCESSIBILITY);
    });

    // The buttons stay on the screen however long the text is.
    QHBoxLayout* button_layout = new QHBoxLayout();
    button_layout->setContentsMargins(
        kContentMargin, kButtonSpacing, kContentMargin, kContentMargin);
    button_layout->setSpacing(kButtonSpacing);
    button_layout->addStretch();
    button_layout->addWidget(decline_button);
    button_layout->addWidget(agree_button);

    QVBoxLayout* page_layout = new QVBoxLayout(page);
    page_layout->setContentsMargins(0, 0, 0, 0);
    page_layout->setSpacing(0);
    page_layout->addWidget(scroll_area, 1);
    page_layout->addLayout(button_layout);

    return page;
}

//--------------------------------------------------------------------------------------------------
void PermissionsWidget::onOpenClicked(Permission permission)
{
    // Google Play requires a separate disclosure with an explicit consent before the user is asked
    // to turn on the accessibility service.
    if (permission == Permission::ACCESSIBILITY)
    {
        stack_->setCurrentWidget(consent_page_);
        emit sig_titleChanged(tr("Accessibility service"), true);
        return;
    }

    openSettings(permission);
}

//--------------------------------------------------------------------------------------------------
// static
bool PermissionsWidget::isGranted(Permission permission)
{
    // Without a context nothing can be checked, and the app must not be locked for good.
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid())
        return true;

    switch (permission)
    {
        case Permission::ACCESSIBILITY:
            // Enabled in the settings is not enough, the system may have stopped the service.
            return QJniObject::callStaticMethod<jboolean>(
                kInputServiceClass, "isBound", "(Landroid/content/Context;)Z", context.object());

        case Permission::OVERLAY:
            return QJniObject::callStaticMethod<jboolean>(
                kMenuClass, "canDraw", "(Landroid/content/Context;)Z", context.object());

        case Permission::NOTIFICATIONS:
            return QJniObject::callStaticMethod<jboolean>(
                kActivityClass, "areNotificationsEnabled", "(Landroid/content/Context;)Z",
                context.object());
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
// static
bool PermissionsWidget::isAccessibilityEnabled()
{
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid())
        return false;

    return QJniObject::callStaticMethod<jboolean>(
        kInputServiceClass, "isEnabled", "(Landroid/content/Context;)Z", context.object());
}

//--------------------------------------------------------------------------------------------------
// static
void PermissionsWidget::openSettings(Permission permission)
{
    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([permission]() -> QVariant
    {
        QJniObject context = QNativeInterface::QAndroidApplication::context();
        if (!context.isValid())
            return QVariant();

        switch (permission)
        {
            case Permission::ACCESSIBILITY:
                QJniObject::callStaticMethod<void>(kInputServiceClass, "openSettings",
                    "(Landroid/content/Context;)V", context.object());
                break;

            case Permission::OVERLAY:
                QJniObject::callStaticMethod<void>(kMenuClass, "openPermissionSettings",
                    "(Landroid/content/Context;)V", context.object());
                break;

            case Permission::NOTIFICATIONS:
                QJniObject::callStaticMethod<void>(kActivityClass, "openNotificationSettings",
                    "(Landroid/content/Context;)V", context.object());
                break;
        }

        // A device without the settings screen throws; clear the pending exception so later JNI is
        // safe.
        QJniEnvironment().checkAndClearExceptions();
        return QVariant();
    });
}
