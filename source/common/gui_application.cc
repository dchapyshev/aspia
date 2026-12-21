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

#include "common/gui_application.h"

#include <QAbstractNativeEventFilter>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QIcon>
#include <QImage>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QOperatingSystemVersion>
#include <QLockFile>
#include <QPainter>
#include <QStyleFactory>
#include <QStyleHints>
#include <QStyleOption>
#include <QSvgRenderer>
#include <QToolBar>
#include <QTranslator>

#include "base/build_config.h"
#include "base/logging.h"

#if defined(Q_OS_WINDOWS)
#include <qt_windows.h>
#include <wtsapi32.h>
#include "base/session_id.h"
#include "base/win/message_window.h"
#endif // defined(Q_OS_WINDOWS)

#if defined(Q_OS_UNIX)
#include <unistd.h>
#endif // defined(Q_OS_UNIX)

namespace {

const int kDefaultSmallIconSize = 24;
const int kMinSmallIconSize = 16;
const int kMaxSmallIconSize = 48;

const int kMaxPendingConnections = 25;
const MilliSeconds kConnectTimeout{ 1000 };
const MilliSeconds kDisconnectTimeout{ 1000 };
const MilliSeconds kReconnectInterval{ 500 };

#if defined(Q_OS_MACOS)
const int kLineEditTextPadding = 4;
const int kPushButtonBezelHeight = 32;
const int kPushButtonBezelVisibleHeight = 24;
const int kPushButtonIconMargin = 4;
#endif // defined(Q_OS_MACOS)

const int kReconnectTryCount = 3;
const MilliSeconds kReadTimeout{ 1500 };
const MilliSeconds kWriteTimeout{ 1500 };
const int kMaxMessageSize = 1024 * 1024 * 1;

const char kOkMessage[] = "OK";

const QString kTranslationsDir = ":/tr/";

// Qt takes the layout direction from the translation of this string: "RTL" in the right-to-left
// languages.
[[maybe_unused]] const char* const kLayoutDirection =
    QT_TRANSLATE_NOOP("QGuiApplication", "QT_LAYOUT_DIRECTION");

// Qt translates the standard context menus of the text widgets with these strings. Qt's own
// translations are not shipped, so the strings are translated in our files.
[[maybe_unused]] const char* const kContextMenuStrings[] =
{
    QT_TRANSLATE_NOOP("QLineEdit", "&Undo"),
    QT_TRANSLATE_NOOP("QLineEdit", "&Redo"),
    QT_TRANSLATE_NOOP("QLineEdit", "Cu&t"),
    QT_TRANSLATE_NOOP("QLineEdit", "&Copy"),
    QT_TRANSLATE_NOOP("QLineEdit", "&Paste"),
    QT_TRANSLATE_NOOP("QLineEdit", "Delete"),
    QT_TRANSLATE_NOOP("QLineEdit", "Select All"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "&Undo"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "&Redo"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "Cu&t"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "&Copy"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "Copy &Link Location"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "&Paste"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "Delete"),
    QT_TRANSLATE_NOOP("QWidgetTextControl", "Select All"),
    QT_TRANSLATE_NOOP("QAbstractSpinBox", "&Select All"),
    QT_TRANSLATE_NOOP("QAbstractSpinBox", "&Step up"),
    QT_TRANSLATE_NOOP("QAbstractSpinBox", "Step &down")
};

// Qt translates the buttons of its own dialogs with these strings.
[[maybe_unused]] const char* const kDialogButtonStrings[] =
{
    QT_TRANSLATE_NOOP("QPlatformTheme", "OK"),
    QT_TRANSLATE_NOOP("QPlatformTheme", "Cancel"),
    QT_TRANSLATE_NOOP("QGnomeTheme", "&OK"),
    QT_TRANSLATE_NOOP("QGnomeTheme", "&Cancel")
};

class CustomStyle final : public QProxyStyle
{
public:
    explicit CustomStyle(QStyle* base_style, int small_icon_size)
        : QProxyStyle(base_style),
          small_icon_size_(small_icon_size)
    {
        // Nothing
    }

    int pixelMetric(
        PixelMetric metric, const QStyleOption* option, const QWidget* widget) const final
    {
        // The icon of an action inside a line edit has to fit the text field, so it keeps the size
        // of the base style. Qt derives this metric from the small icon size, which would make the
        // icon as large as the ones in toolbars.
        if (metric == QStyle::PM_LineEditIconSize)
            return QProxyStyle::pixelMetric(QStyle::PM_SmallIconSize, option, widget);

        if (metric == QStyle::PM_SmallIconSize || metric == QStyle::PM_TabBarIconSize)
            return small_icon_size_;

        return QProxyStyle::pixelMetric(metric, option, widget);
    }

    QSize sizeFromContents(
        ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget) const final
    {
#if defined(Q_OS_MACOS)
        QSize result = QProxyStyle::sizeFromContents(type, option, size, widget);

        if (type == QStyle::CT_LineEdit)
            result.rwidth() += 2 * kLineEditTextPadding;
        else if (type == QStyle::CT_ToolButton && hasRoundedBezel(option, widget))
            result.setHeight(qMax(result.height(), kPushButtonBezelVisibleHeight));
        else if (type == QStyle::CT_PushButton && isIconOnlyButton(option))
            result.setWidth(roundedBezelHeight(static_cast<const QStyleOptionButton*>(option)->iconSize));

        return result;
#else
        if (type == QStyle::CT_ComboBox)
        {
            const QSize contents(size.width(), qMax(size.height(), small_icon_size_ + 2));
            return QProxyStyle::sizeFromContents(type, option, contents, widget);
        }

        QSize result = QProxyStyle::sizeFromContents(type, option, size, widget);
        bool as_tall_as_combo = false;

        if (type == QStyle::CT_LineEdit)
        {
            const QStyleOptionFrame* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
            as_tall_as_combo = frame && frame->lineWidth > 0;
        }
        else if (type == QStyle::CT_SpinBox)
        {
            const QStyleOptionSpinBox* spin_box =
                qstyleoption_cast<const QStyleOptionSpinBox*>(option);
            as_tall_as_combo = spin_box && spin_box->frame;
        }

        if (as_tall_as_combo)
        {
            QStyleOptionComboBox combo;
            combo.state = option->state;
            combo.direction = option->direction;
            combo.fontMetrics = option->fontMetrics;

            const QSize combo_size = sizeFromContents(
                QStyle::CT_ComboBox, &combo, QSize(0, option->fontMetrics.height() + 2), widget);

            result.setHeight(qMax(result.height(), combo_size.height()));
        }

        if (type == QStyle::CT_PushButton && isIconOnlyButton(option))
            result.setWidth(result.height());

        return result;
#endif // defined(Q_OS_MACOS)
    }

#if defined(Q_OS_MACOS)
    void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter,
                     const QWidget* widget) const final
    {
        if (element == QStyle::CE_PushButtonBevel)
        {
            const QStyleOptionButton* button = qstyleoption_cast<const QStyleOptionButton*>(option);
            if (button && button->rect.height() != kPushButtonBezelHeight &&
                !(button->features & (QStyleOptionButton::Flat | QStyleOptionButton::CommandLinkButton)))
            {
                const QSize icon_size = button->icon.isNull() ? QSize() : button->iconSize;

                drawRoundedBezel(*button, roundedBezelHeight(icon_size), painter);
                return;
            }
        }

        const QStyleOptionMenuItem* menu_item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        int margin = 0;

        // The style puts the text of a menu item at the top of the item and the icon in the middle
        // of it, and that shows as soon as the icon is taller than the text. Drawing into a rect
        // narrowed by the same amount at the top and at the bottom leaves the icon where it was and
        // moves the text to the middle.
        if (element == QStyle::CE_MenuItem && menu_item &&
            menu_item->menuItemType != QStyleOptionMenuItem::Separator)
        {
            margin = (menu_item->rect.height() - menu_item->fontMetrics.height()) / 2;
        }

        if (margin <= 0)
        {
            QProxyStyle::drawControl(element, option, painter, widget);
            return;
        }

        // The narrowed rect is not filled to the edges of the item.
        if (menu_item->state & QStyle::State_Selected)
            painter->fillRect(menu_item->rect, menu_item->palette.highlight());

        QStyleOptionMenuItem centered(*menu_item);
        centered.rect.adjust(0, margin, 0, -margin);

        QProxyStyle::drawControl(element, &centered, painter, widget);
    }

    void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* painter,
                            const QWidget* widget) const final
    {
        const QStyleOptionToolButton* tool_button =
            qstyleoption_cast<const QStyleOptionToolButton*>(option);

        if (control != QStyle::CC_ToolButton || !tool_button ||
            !(tool_button->subControls & QStyle::SC_ToolButton) || !hasRoundedBezel(option, widget))
        {
            QProxyStyle::drawComplexControl(control, option, painter, widget);
            return;
        }

        QStyleOptionButton bezel;
        bezel.QStyleOption::operator=(*tool_button);

        if (!(bezel.state & (QStyle::State_Sunken | QStyle::State_On)))
            bezel.state |= QStyle::State_Raised;

        const QStyle::State raised = QStyle::State_Sunken | QStyle::State_On |
            ((bezel.state & QStyle::State_Enabled) ? QStyle::State_MouseOver : QStyle::State_None);

        if (!(bezel.state & QStyle::State_AutoRaise) || (tool_button->state & raised))
            drawRoundedBezel(bezel, roundedBezelHeight(tool_button->iconSize), painter);

        QStyleOptionToolButton contents(*tool_button);
        contents.subControls &= ~QStyle::SubControls(QStyle::SC_ToolButton);

        QProxyStyle::drawComplexControl(control, &contents, painter, widget);
    }

    QRect subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const final
    {
        QRect rect = QProxyStyle::subElementRect(element, option, widget);

        // The style cuts more from the bottom of a combo box than from its top, so in a row the box
        // sits below the middle of the other controls.
        if (element == QStyle::SE_ComboBoxLayoutItem)
        {
            const int inset = (rect.top() - option->rect.top() + option->rect.bottom() - rect.bottom()) / 2;
            rect.setTop(option->rect.top() + inset);
            rect.setBottom(option->rect.bottom() - inset);
        }
        else if (element == QStyle::SE_LineEditContents &&
                 !(widget && qobject_cast<const QAbstractSpinBox*>(widget->parentWidget())))
        {
            rect.adjust(kLineEditTextPadding, 0, -kLineEditTextPadding, 0);
        }

        return rect;
    }

    QRect subControlRect(
        ComplexControl control, const QStyleOptionComplex* option, SubControl sub, const QWidget* widget) const final
    {
        QRect rect = QProxyStyle::subControlRect(control, option, sub, widget);

        // The style keeps the text of a combo box away from the bottom of the bezel for a shadow the
        // bezel no longer has, so the text sits above the middle of it. The bezel is centered in the
        // widget.
        if (control == QStyle::CC_ComboBox && sub == QStyle::SC_ComboBoxEditField)
        {
            const QStyleOptionComboBox* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
            if (combo && !combo->editable)
                rect.translate(0, option->rect.center().y() - rect.center().y());
        }

        return rect;
    }
#endif // defined(Q_OS_MACOS)

private:
#if defined(Q_OS_MACOS)
    static int roundedBezelHeight(const QSize& icon_size)
    {
        return qMax(kPushButtonBezelVisibleHeight, icon_size.height() + 2 * kPushButtonIconMargin);
    }

    void drawRoundedBezel(const QStyleOptionButton& option, int height, QPainter* painter) const
    {
        const qreal ratio = painter->device()->devicePixelRatioF();
        const QSize size(option.rect.width(), kPushButtonBezelHeight);

        QImage image(size * ratio, QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(ratio);
        image.fill(Qt::transparent);

        QStyleOptionButton bezel(option);
        bezel.rect = QRect(QPoint(0, 0), size);

        QPainter image_painter(&image);
        QProxyStyle::drawControl(QStyle::CE_PushButtonBevel, &bezel, &image_painter, nullptr);
        image_painter.end();

        const int column = image.width() / 2;
        int top = 0;
        int bottom = image.height();

        while (top < bottom && qAlpha(image.pixel(column, top)) == 0)
            ++top;
        while (bottom > top && qAlpha(image.pixel(column, bottom - 1)) == 0)
            --bottom;

        if (top == bottom)
            return;

        const int cap = (bottom - top) / 2 - 1;
        const qreal cap_height = cap / ratio;
        const qreal natural_height = (bottom - top) / ratio;
        const qreal bezel_height = qMax(natural_height, qreal(qMin(height, option.rect.height())));
        const qreal bezel_top =
            qRound((option.rect.top() + (option.rect.height() - bezel_height) / 2) * ratio) / ratio;

        auto drawRows = [&](qreal target_top, qreal target_height, int source_top, int source_height)
        {
            painter->drawImage(
                QRectF(option.rect.left(), target_top, option.rect.width(), target_height), image,
                QRectF(0, source_top, image.width(), source_height));
        };

        drawRows(bezel_top, cap_height, top, cap);
        drawRows(bezel_top + cap_height, bezel_height - 2 * cap_height, top + cap, bottom - top - 2 * cap);
        drawRows(bezel_top + bezel_height - cap_height, cap_height, bottom - cap, cap);
    }

    static bool hasRoundedBezel(const QStyleOption* option, const QWidget* widget)
    {
        if (!option)
            return false;

        for (const QWidget* parent = widget; parent; parent = parent->parentWidget())
        {
            if (qobject_cast<const QToolBar*>(parent))
                return false;
        }

        return true;
    }
#endif // defined(Q_OS_MACOS)

    static bool isIconOnlyButton(const QStyleOption* option)
    {
        const QStyleOptionButton* button = qstyleoption_cast<const QStyleOptionButton*>(option);

        return button && button->text.isEmpty() && !button->icon.isNull() &&
            !(button->features & QStyleOptionButton::HasMenu);
    }

    const int small_icon_size_;
};

} // namespace

//--------------------------------------------------------------------------------------------------
GuiApplication::GuiApplication(int& argc, char* argv[])
    : QApplication(argc, argv),
      worker_manager_(new WorkerManager())
{
    LOG(INFO) << "Ctor";

#if defined(Q_OS_WINDOWS)
    DWORD id = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &id))
        PLOG(ERROR) << "ProcessIdToSessionId failed";

    QString session_id = QString::number(id);
#else
    QString session_id = QString::number(getuid());
#endif

    QString temp_path = QDir::tempPath();

    if (temp_path.endsWith('\\') || temp_path.endsWith('/'))
        temp_path = temp_path.left(temp_path.length() - 1);

    if (temp_path.endsWith(session_id))
        temp_path = temp_path.left(temp_path.length() - session_id.length());

    QByteArray app_path = QApplication::applicationFilePath().toLower().toUtf8();
    QByteArray app_path_hash = QCryptographicHash::hash(app_path, QCryptographicHash::Md5);

    instance_name_ = QString::fromLatin1(app_path_hash.toHex()) + session_id;
    lock_dir_path_ = temp_path;
    setInstanceKey(QString());

    const QStringList qm_file_list =
        QDir(kTranslationsDir).entryList(QStringList("*.qm"), QDir::Files);

    for (const auto& qm_file : qm_file_list)
    {
        QString locale_name = qm_file.chopped(3); // Remove file extension (*.qm).

        if (locale_name.right(2).isUpper())
        {
            // xx_XX (language / country).
            locale_name = locale_name.right(5);
        }
        else
        {
            // xx (language only).
            locale_name = locale_name.right(2);
        }

        LOG(TRACE) << "Added:" << qm_file << locale_name;

        if (locale_list_.contains(locale_name))
            locale_list_[locale_name].emplace_back(qm_file);
        else
            locale_list_.insert(locale_name, QStringList(qm_file));
    }

    small_icon_size_ = kDefaultSmallIconSize;

    if (qEnvironmentVariableIsSet("ASPIA_SMALL_ICON_SIZE"))
        small_icon_size_ = qEnvironmentVariableIntValue("ASPIA_SMALL_ICON_SIZE");

    if (small_icon_size_ < kMinSmallIconSize)
        small_icon_size_ = kMinSmallIconSize;
    else if (small_icon_size_ > kMaxSmallIconSize)
        small_icon_size_ = kMaxSmallIconSize;

    setStyle(new CustomStyle(nullptr, small_icon_size_));

#if defined(Q_OS_ANDROID)
    // Pin the default font now, before any theme is applied. Switching the base style / color scheme
    // (setTheme()) otherwise makes Qt re-derive a different base size from the style; widgets created
    // afterwards capture that inflated size and scale it again (Controls::scaledFont), so on restart
    // with a non-default theme every font grows. Setting the font explicitly stops the re-derivation.
    setFont(font());
#endif

#if defined(Q_OS_WINDOWS)
    message_window_ = std::make_unique<MessageWindow>();
    bool created = message_window_->create([this](
        UINT message, WPARAM wparam, LPARAM lparam, LRESULT& result)
    {
        switch (message)
        {
            case WM_WTSSESSION_CHANGE:
            {
                quint32 event = static_cast<quint32>(wparam);
                quint32 session_id = static_cast<quint32>(lparam);
                LOG(INFO) << "WM_WTSSESSION_CHANGE received (event:" << sessionStatusToString(event)
                          << "session id:" << session_id << ")";
                emit sig_sessionEvent(event, session_id);
            }
            break;

            case WM_POWERBROADCAST:
            {
                quint32 event = static_cast<quint32>(wparam);
                LOG(INFO) << "WM_POWERBROADCAST received (event:" << event << ")";
                emit sig_powerEvent(event);
            }
            break;

            default:
                break;
        }

        return false;
    });

    if (created)
    {
        if (!WTSRegisterSessionNotification(message_window_->hwnd(), NOTIFY_FOR_ALL_SESSIONS))
            PLOG(ERROR) << "WTSRegisterSessionNotification failed";
    }
    else
    {
        LOG(ERROR) << "Unable to create messaging window";
    }
#endif // defined(Q_OS_WINDOWS)
}

//--------------------------------------------------------------------------------------------------
GuiApplication::~GuiApplication()
{
    LOG(INFO) << "Dtor";

#if defined(Q_OS_WINDOWS)
    if (message_window_)
    {
        if (!WTSUnRegisterSessionNotification(message_window_->hwnd()))
            PLOG(ERROR) << "WTSUnRegisterSessionNotification failed";
        message_window_.reset();
    }
#endif // defined(Q_OS_WINDOWS)

    lock_file_.reset();
    removeTranslators();
}

//--------------------------------------------------------------------------------------------------
int GuiApplication::exec()
{
    std::unique_ptr<WorkerManager> safe_deleter(worker_manager_);
    worker_manager_->start();
    return QApplication::exec();
}

//--------------------------------------------------------------------------------------------------
// static
GuiApplication* GuiApplication::instance()
{
    return qobject_cast<GuiApplication*>(QCoreApplication::instance());
}

//--------------------------------------------------------------------------------------------------
qint64 GuiApplication::addWorker(std::unique_ptr<Worker> worker)
{
    return worker_manager_->add(std::move(worker));
}

//--------------------------------------------------------------------------------------------------
bool GuiApplication::isRunning()
{
    if (!lock_file_->tryLock())
    {
        LOG(INFO) << "Application already running";
        return true;
    }

    server_ = new QLocalServer(this);

    server_->setSocketOptions(QLocalServer::UserAccessOption);
    server_->setMaxPendingConnections(kMaxPendingConnections);

    if (!server_->listen(server_name_))
    {
        LOG(ERROR) << "IPC server is not running on channel"
                   << server_->serverName() << ":" << server_->errorString();
    }
    else
    {
        connect(server_, &QLocalServer::newConnection, this, &GuiApplication::onNewConnection);
    }

    return false;
}

//--------------------------------------------------------------------------------------------------
void GuiApplication::setInstanceKey(const QString& key)
{
    if (server_)
        server_->close();

    server_name_ = instance_name_ + key;
    lock_file_ = std::make_unique<QLockFile>(lock_dir_path_ + '/' + server_name_ + ".lock");
}

//--------------------------------------------------------------------------------------------------
bool GuiApplication::hasInstance(const QString& key) const
{
    QLockFile lock_file(lock_dir_path_ + '/' + instance_name_ + key + ".lock");
    if (!lock_file.tryLock())
        return true;

    lock_file.unlock();
    return false;
}

//--------------------------------------------------------------------------------------------------
GuiApplication::LocaleList GuiApplication::localeList() const
{
    LocaleList list;

    auto add_locale = [&](const QString& locale_code)
    {
        QLocale locale(locale_code);
        QString name;

        if (locale_code.length() == 2)
        {
            name = QLocale::languageToString(locale.language());
        }
        else
        {
            name = QLocale::languageToString(locale.language())
                + " (" + QLocale::territoryToString(locale.territory()) + ")";
        }

        list.emplace_back(locale_code, name);
    };

    add_locale("en");

    for (auto it = locale_list_.cbegin(), it_end = locale_list_.cend(); it != it_end; ++it)
        add_locale(it.key());

    std::sort(list.begin(), list.end(), [](const Locale& a, const Locale& b)
    {
        return QString::compare(a.second, b.second, Qt::CaseInsensitive) < 0;
    });

    return list;
}

//--------------------------------------------------------------------------------------------------
void GuiApplication::setLocale(const QString& locale)
{
    removeTranslators();

    LOG(INFO) << "Install translators for:" << locale;
    locale_ = locale;

    auto file_list = locale_list_.constFind(locale);
    if (file_list == locale_list_.constEnd())
        return;

    for (const auto& file : file_list.value())
    {
        std::unique_ptr<QTranslator> translator = std::make_unique<QTranslator>();

        if (translator->load(file, kTranslationsDir))
        {
            if (QCoreApplication::installTranslator(translator.get()))
                translator_list_.emplace_back(translator.release());
        }
    }
}

//--------------------------------------------------------------------------------------------------
QString GuiApplication::resolveLocale(const QString& locale) const
{
    if (locale_list_.contains(locale))
        return locale;

    qsizetype separator = locale.indexOf('-');
    if (separator < 0)
        separator = locale.indexOf('_');

    if (separator > 0)
    {
        QString language = locale.left(separator);
        if (locale_list_.contains(language))
            return language;
    }

    return kDefaultLocale;
}

//--------------------------------------------------------------------------------------------------
// static
QByteArray GuiApplication::svgByteArray(const QString &svg_file_path)
{
    GuiApplication* application = GuiApplication::instance();
    if (!application)
    {
        LOG(ERROR) << "Invalid application instance";
        return QByteArray();
    }

    QFile file(svg_file_path);
    if (!file.open(QIODevice::ReadOnly))
    {
        LOG(ERROR) << "Unable to open svg file:" << svg_file_path << "(" << file.errorString() << ")";
        return QByteArray();
    }

    QByteArray buffer = file.readAll();
    if (buffer.isEmpty())
    {
        LOG(ERROR) << "Empty svg file:" << svg_file_path;
        return QByteArray();
    }

    return buffer;
}

//--------------------------------------------------------------------------------------------------
// static
QPixmap GuiApplication::svgPixmap(const QString& svg_file_path, const QSize& size)
{
    QByteArray buffer = svgByteArray(svg_file_path);
    if (buffer.isEmpty())
    {
        LOG(ERROR) << "Empty svg file:" << svg_file_path;
        return QPixmap();
    }

    QSvgRenderer renderer(buffer);

    // Rasterize at device resolution and tag the pixmap with the ratio, so |size| is treated as a
    // logical size and the icon stays crisp on high-dpi screens.
    const qreal dpr = qApp->devicePixelRatio();

    QPixmap pixmap(size * dpr);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    renderer.render(&painter);
    painter.end();

    pixmap.setDevicePixelRatio(dpr);
    return pixmap;
}

//--------------------------------------------------------------------------------------------------
// static
QIcon GuiApplication::svgIcon(const QString& svg_file_path, const QSize& size)
{
    return QIcon(svgPixmap(svg_file_path, size));
}

//--------------------------------------------------------------------------------------------------
// static
QImage GuiApplication::svgImage(const QString& svg_file_path, const QSize& size)
{
    QByteArray buffer = svgByteArray(svg_file_path);
    if (buffer.isEmpty())
    {
        LOG(ERROR) << "Empty svg file:" << svg_file_path;
        return QImage();
    }

    QSvgRenderer renderer(buffer);

    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    QPainter painter(&image);
    renderer.render(&painter);

    return image;
}

//--------------------------------------------------------------------------------------------------
QStringList GuiApplication::availableThemes() const
{
    return { "auto", "light", "dark" };
}

//--------------------------------------------------------------------------------------------------
void GuiApplication::setTheme(const QString& theme_id)
{
    // Determine if the effective theme is dark.
    bool is_dark = false;
    if (theme_id == "dark")
        is_dark = true;
    else if (theme_id == "auto")
        is_dark = (styleHints()->colorScheme() == Qt::ColorScheme::Dark);

    // Reset palette before changing style to avoid stale shadow/border colors.
    setPalette(QPalette());

    // Change the base style inside the existing proxy (no setStyle() call to avoid crashes).
    static_cast<CustomStyle*>(style())->setBaseStyle(createBaseStyle(is_dark));

    if (theme_id == "auto")
    {
        styleHints()->setColorScheme(Qt::ColorScheme::Unknown);
        setPalette(QPalette());
    }
    else
    {
        styleHints()->setColorScheme(is_dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);

        // Native styles (windows11, macos) handle dark/light mode via colorScheme.
        // Non-native styles (Fusion) require a custom palette for dark mode.
        if (!is_native_style_ && is_dark)
            setPalette(createDarkPalette());
        else
            setPalette(QPalette());
    }

    emit sig_themeChanged();
}

//--------------------------------------------------------------------------------------------------
// static
QString GuiApplication::themeName(const QString& theme_id)
{
    if (theme_id == "dark")
        return tr("Dark");
    else if (theme_id == "light")
        return tr("Light");
    return tr("Auto");
}

//--------------------------------------------------------------------------------------------------
void GuiApplication::sendMessage(const QByteArray& message)
{
    if (server_)
    {
        LOG(ERROR) << "Attempt to send a message from the first instance of the application";
        return;
    }

    QLocalSocket socket;

    for (int i = 0; i < kReconnectTryCount; ++i)
    {
        socket.connectToServer(server_name_);
        if (socket.waitForConnected(static_cast<int>(kConnectTimeout.count())))
            break;

        if (i == kReconnectTryCount - 1)
            break;
        QThread::sleep(kReconnectInterval);
    }

    if (socket.state() != QLocalSocket::LocalSocketState::ConnectedState)
    {
        LOG(ERROR) << "Could not connect to server";
        return;
    }

    QDataStream stream(&socket);
    stream.writeBytes(message.constData(), static_cast<uint>(message.size()));

    if (!socket.waitForBytesWritten(static_cast<int>(kWriteTimeout.count())))
    {
        LOG(ERROR) << "Timeout when sending a message";
        return;
    }

    if (!socket.waitForReadyRead(static_cast<int>(kReadTimeout.count())))
    {
        LOG(ERROR) << "Timeout when reading a message";
        return;
    }

    if (socket.read(strlen(kOkMessage)) != kOkMessage)
    {
        LOG(ERROR) << "Unknown status code";
        return;
    }
}

//--------------------------------------------------------------------------------------------------
bool GuiApplication::event(QEvent* event)
{
    if (event->type() == QEvent::ApplicationPaletteChange)
        emit sig_themeChanged();

    return QApplication::event(event);
}

//--------------------------------------------------------------------------------------------------
void GuiApplication::onNewConnection()
{
    DCHECK(server_);

    std::unique_ptr<QLocalSocket> socket(server_->nextPendingConnection());
    if (!socket)
    {
        LOG(ERROR) << "Invalid socket";
        return;
    }

    while (true)
    {
        if (socket->state() == QLocalSocket::UnconnectedState)
            return;
        if (socket->bytesAvailable() >= static_cast<int>(sizeof(quint32)))
            break;
        if (!socket->waitForReadyRead(static_cast<int>(kReadTimeout.count())))
        {
            LOG(ERROR) << "Timed out waiting for the message header";
            return;
        }
    }

    QDataStream stream(socket.get());
    quint32 remaining;

    stream >> remaining;

    if (!remaining || remaining > kMaxMessageSize)
    {
        LOG(ERROR) << "Message has an incorrect size:" << remaining;
        return;
    }

    QByteArray message;
    message.resize(static_cast<int>(remaining));

    char* buffer = message.data();

    do
    {
        int read_bytes = stream.readRawData(buffer, static_cast<int>(remaining));
        if (read_bytes < 0)
        {
            LOG(ERROR) << "Could not read message";
            return;
        }

        buffer += read_bytes;
        remaining -= static_cast<quint32>(read_bytes);
    }
    while (remaining && socket->waitForReadyRead(static_cast<int>(kReadTimeout.count())));

    if (remaining)
    {
        LOG(ERROR) << "Incomplete message:" << remaining << "byte(s) not received";
        return;
    }

    socket->write(kOkMessage, strlen(kOkMessage));
    socket->waitForBytesWritten(static_cast<int>(kWriteTimeout.count()));
    socket->waitForDisconnected(static_cast<int>(kDisconnectTimeout.count()));

    emit sig_messageReceived(message);
}

//--------------------------------------------------------------------------------------------------
void GuiApplication::removeTranslators()
{
    LOG(INFO) << "Cleanup translators";

    for (auto it = translator_list_.begin(), it_end = translator_list_.end(); it != it_end; ++it)
    {
        QCoreApplication::removeTranslator(*it);
        delete *it;
    }

    translator_list_.clear();
}

//--------------------------------------------------------------------------------------------------
QStyle* GuiApplication::createBaseStyle(bool is_dark)
{
    QStyle* base_style = nullptr;
    is_native_style_ = false;

#if defined(Q_OS_WINDOWS)
    if (QOperatingSystemVersion::current() >= QOperatingSystemVersion::Windows11)
    {
        base_style = QStyleFactory::create("windows11");
        if (base_style)
            is_native_style_ = true;
    }
    else
    {
        // On Windows 7/8/10 use windowsvista for light theme, Fusion for dark theme.
        if (!is_dark)
        {
            base_style = QStyleFactory::create("windowsvista");
            if (base_style)
                is_native_style_ = true;
        }
    }
#elif defined(Q_OS_MACOS)
    base_style = QStyleFactory::create("macos");
    if (base_style)
        is_native_style_ = true;
#endif

    if (!base_style)
        base_style = QStyleFactory::create("Fusion");

    return base_style;
}

//--------------------------------------------------------------------------------------------------
// static
QPalette GuiApplication::createDarkPalette()
{
    QPalette palette;

    // Window and base colors.
    palette.setColor(QPalette::Window, QColor(53, 53, 53));
    palette.setColor(QPalette::WindowText, Qt::white);
    palette.setColor(QPalette::Base, QColor(35, 35, 35));
    palette.setColor(QPalette::AlternateBase, QColor(53, 53, 53));
    palette.setColor(QPalette::Button, QColor(53, 53, 53));
    palette.setColor(QPalette::ButtonText, Qt::white);

    // Text colors.
    palette.setColor(QPalette::Text, Qt::white);
    palette.setColor(QPalette::BrightText, Qt::red);
    palette.setColor(QPalette::PlaceholderText, QColor(127, 127, 127));

    // Tooltip colors.
    palette.setColor(QPalette::ToolTipBase, QColor(53, 53, 53));
    palette.setColor(QPalette::ToolTipText, Qt::white);

    // Link colors.
    palette.setColor(QPalette::Link, QColor(42, 130, 218));
    palette.setColor(QPalette::LinkVisited, QColor(128, 90, 220));

    // Selection and accent colors.
    palette.setColor(QPalette::Highlight, QColor(42, 130, 218));
    palette.setColor(QPalette::HighlightedText, Qt::black);
    palette.setColor(QPalette::Accent, QColor(42, 130, 218));

    // 3D border colors (used by Fusion and classic styles).
    palette.setColor(QPalette::Light, QColor(80, 80, 80));
    palette.setColor(QPalette::Midlight, QColor(67, 67, 67));
    palette.setColor(QPalette::Mid, QColor(42, 42, 42));
    palette.setColor(QPalette::Dark, QColor(30, 30, 30));
    palette.setColor(QPalette::Shadow, QColor(20, 20, 20));

    // Disabled state.
    palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(127, 127, 127));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(127, 127, 127));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(127, 127, 127));
    palette.setColor(QPalette::Disabled, QPalette::Base, QColor(42, 42, 42));
    palette.setColor(QPalette::Disabled, QPalette::Button, QColor(42, 42, 42));
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(80, 80, 80));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, QColor(127, 127, 127));
    palette.setColor(QPalette::Disabled, QPalette::Link, QColor(127, 127, 127));
    palette.setColor(QPalette::Disabled, QPalette::PlaceholderText, QColor(80, 80, 80));

    return palette;
}
