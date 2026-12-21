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

#include "base/core_application.h"

#include "base/logging.h"
#include "base/session_id.h"

namespace {

volatile auto g_powerEventType = qRegisterMetaType<CoreApplication::PowerEvent>();

} // namespace

#if defined(Q_OS_WINDOWS)
#include <qt_windows.h>
#include <wtsapi32.h>
#include "base/threading/thread.h"
#include "base/win/message_window.h"
#endif // defined(Q_OS_WINDOWS)

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include <QSocketNotifier>
#include "base/linux/libsystemd.h"
#endif // defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)

#if defined(Q_OS_MACOS)
#include <SystemConfiguration/SystemConfiguration.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <dispatch/dispatch.h>
#include "base/mac/scoped_cftyperef.h"
#endif // defined(Q_OS_MACOS)

#if defined(Q_OS_MACOS)
// This class sends signals when the console session or the sleep mode of this computer changes.
class EventMonitor
{
public:
    EventMonitor();
    ~EventMonitor();

private:
    static void sessionStoreCallback(SCDynamicStoreRef store, CFArrayRef changed_keys, void* info);
    static void powerCallback(
        void* refcon, io_service_t service, natural_t message_type, void* message_arg);

    dispatch_queue_t queue_ = nullptr;

    // SCDynamicStore monitors fast user switching and the login screen in the console session.
    ScopedCFTypeRef<SCDynamicStoreRef> session_store_;
    SessionId last_active_session_ = kInvalidSessionId;

    // IOKit monitors the sleep mode.
    io_connect_t power_root_port_ = MACH_PORT_NULL;
    IONotificationPortRef power_notify_port_ = nullptr;
    io_object_t power_notifier_ = IO_OBJECT_NULL;

    Q_DISABLE_COPY_MOVE(EventMonitor)
};

//--------------------------------------------------------------------------------------------------
EventMonitor::EventMonitor()
    : last_active_session_(activeConsoleSessionId())
{
    queue_ = dispatch_queue_create("org.aspia.event-monitor", DISPATCH_QUEUE_SERIAL);

    SCDynamicStoreContext context = {};
    context.info = this;

    session_store_.reset(
        SCDynamicStoreCreate(nullptr, CFSTR("org.aspia.host"), sessionStoreCallback, &context));
    if (session_store_)
    {
        ScopedCFTypeRef<CFStringRef> key(SCDynamicStoreKeyCreateConsoleUser(nullptr));
        const void* values[] = { key.get() };
        ScopedCFTypeRef<CFArrayRef> keys(CFArrayCreate(nullptr, values, 1, &kCFTypeArrayCallBacks));

        SCDynamicStoreSetNotificationKeys(session_store_.get(), keys.get(), nullptr);
        SCDynamicStoreSetDispatchQueue(session_store_.get(), queue_);
    }
    else
    {
        LOG(ERROR) << "SCDynamicStoreCreate failed";
    }

    power_root_port_ =
        IORegisterForSystemPower(this, &power_notify_port_, powerCallback, &power_notifier_);
    if (power_root_port_ != MACH_PORT_NULL)
        IONotificationPortSetDispatchQueue(power_notify_port_, queue_);
    else
        LOG(ERROR) << "IORegisterForSystemPower failed";
}

//--------------------------------------------------------------------------------------------------
EventMonitor::~EventMonitor()
{
    // This destructor disconnects the two notification sources and waits until the dispatch queue
    // is empty. The callbacks are completed while |this| is available, and no subsequent callback
    // can start. Thus, the destructor cannot release a notification source during a callback.
    if (session_store_)
        SCDynamicStoreSetDispatchQueue(session_store_.get(), nullptr);

    if (power_notify_port_)
        IONotificationPortSetDispatchQueue(power_notify_port_, nullptr);

    if (queue_)
    {
        dispatch_sync_f(queue_, nullptr, [](void* /* context */) {});
        dispatch_release(queue_);
    }

    if (power_notify_port_)
    {
        IODeregisterForSystemPower(&power_notifier_);
        IOServiceClose(power_root_port_);
        IONotificationPortDestroy(power_notify_port_);
    }
}

//--------------------------------------------------------------------------------------------------
// static
void EventMonitor::sessionStoreCallback(
    SCDynamicStoreRef /* store */, CFArrayRef /* changed_keys */, void* info)
{
    EventMonitor* self = static_cast<EventMonitor*>(info);

    // This function operates in the serial dispatch queue. If the application stops during a
    // notification, it is possible that there is no application instance.
    CoreApplication* application = CoreApplication::instance();
    if (!application)
        return;

    SessionId active = activeConsoleSessionId();
    if (active == self->last_active_session_)
        return;

    LOG(INFO) << "Active console session changed:" << self->last_active_session_ << "->" << active;
    self->last_active_session_ = active;

    emit application->sig_sessionEvent(0, static_cast<quint32>(active));
}

//--------------------------------------------------------------------------------------------------
// static
void EventMonitor::powerCallback(
    void* refcon, io_service_t /* service */, natural_t message_type, void* message_arg)
{
    EventMonitor* self = static_cast<EventMonitor*>(refcon);

    // If the application stops during a notification, it is possible that there is no application
    // instance. But this function calls IOAllowPowerChange(), because the operating system waits.
    CoreApplication* application = CoreApplication::instance();

    switch (message_type)
    {
        case kIOMessageCanSystemSleep:
            // This function does not prevent idle sleep. IOAllowPowerChange() is mandatory. Without
            // it, the operating system waits for 30 seconds before the sleep mode starts.
            IOAllowPowerChange(self->power_root_port_, reinterpret_cast<long>(message_arg));
            break;

        case kIOMessageSystemWillSleep:
            if (application)
                emit application->sig_powerEvent(CoreApplication::PowerEvent::SUSPEND);
            // Without IOAllowPowerChange(), the sleep mode starts only after the timeout.
            IOAllowPowerChange(self->power_root_port_, reinterpret_cast<long>(message_arg));
            break;

        // Only kIOMessageSystemHasPoweredOn shows that the operating system operates again. When
        // the operating system sends kIOMessageSystemWillPowerOn, the sleep mode is not completed.
        case kIOMessageSystemHasPoweredOn:
            if (application)
                emit application->sig_powerEvent(CoreApplication::PowerEvent::RESUME);
            break;

        default:
            break;
    }
}
#endif // defined(Q_OS_MACOS)

//--------------------------------------------------------------------------------------------------
CoreApplication::CoreApplication(int& argc, char* argv[])
    : QCoreApplication(argc, argv),
      worker_manager_(new WorkerManager())
{
#if defined(Q_OS_WINDOWS)
    ui_thread_ = std::make_unique<Thread>(Thread::QtDispatcher);

    auto on_window_message =
        [this](UINT message, WPARAM wparam, LPARAM lparam, LRESULT& result) -> bool
    {
        switch (message)
        {
            case WM_WTSSESSION_CHANGE:
            {
                if (!is_service_) // The service sends these signals.
                {
                    quint32 event = static_cast<quint32>(wparam);
                    quint32 session_id = static_cast<quint32>(lparam);

                    LOG(INFO) << "WM_WTSSESSION_CHANGE received (event:" << sessionStatusToString(event)
                              << "session id:" << session_id << ")";
                    emit sig_sessionEvent(event, session_id);
                }

                result = TRUE;
                return true;
            }

            case WM_POWERBROADCAST:
            {
                if (!is_service_) // The service sends these signals.
                {
                    quint32 event = static_cast<quint32>(wparam);
                    LOG(INFO) << "WM_POWERBROADCAST received (event:" << event << ")";

                    if (event == PBT_APMSUSPEND)
                        emit sig_powerEvent(PowerEvent::SUSPEND);
                    else if (event == PBT_APMRESUMEAUTOMATIC)
                        emit sig_powerEvent(PowerEvent::RESUME);
                }

                result = TRUE;
                return true;
            }

            case WM_QUERYENDSESSION:
            {
                LOG(INFO) << "WM_QUERYENDSESSION received";
                emit sig_queryEndSession();

                result = TRUE;
                return true;
            }

            case WM_ENDSESSION:
            {
                LOG(INFO) << "WM_ENDSESSION received";
                result = FALSE;
                return true;
            }

            default:
                break;
        }

        return false;
    };

    is_service_ = currentProcessSessionId() == 0;

    connect(ui_thread_.get(), &Thread::sig_beforeRunning, this, [this, on_window_message]()
    {
        LOG(INFO) << "UI thread starting";

        message_window_ = std::make_unique<MessageWindow>();
        if (!message_window_->create(on_window_message))
        {
            LOG(ERROR) << "Couldn't create window";
            return;
        }

        if (!is_service_)
        {
            LOG(INFO) << "CoreApplication mode detected";

            if (!WTSRegisterSessionNotification(message_window_->hwnd(), NOTIFY_FOR_ALL_SESSIONS))
                PLOG(ERROR) << "WTSRegisterSessionNotification failed";
        }
        else
        {
            LOG(INFO) << "Service mode detected";
        }
    },
    Qt::DirectConnection);

    connect(ui_thread_.get(), &Thread::sig_afterRunning, this, [this]()
    {
        LOG(INFO) << "UI thread stopping";

        if (message_window_ && !is_service_)
        {
            if (!WTSUnRegisterSessionNotification(message_window_->hwnd()))
                PLOG(ERROR) << "WTSUnRegisterSessionNotification failed";
        }

        message_window_.reset();
    },
    Qt::DirectConnection);

    ui_thread_->start();
#endif // defined(Q_OS_WINDOWS)

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    // With logind, the application monitors the active session of the local seat and sends a signal
    // when the active session changes. Thus, the service can monitor the console session (for
    // example, user switching and the login screen).
    if (LibSystemd::loginMonitorNew("session", &login_monitor_) >= 0 && login_monitor_)
    {
        last_active_session_ = activeConsoleSessionId();

        session_notifier_ = new QSocketNotifier(
            LibSystemd::loginMonitorGetFd(login_monitor_), QSocketNotifier::Read, this);

        connect(session_notifier_, &QSocketNotifier::activated, this, [this]()
        {
            LibSystemd::loginMonitorFlush(login_monitor_);

            SessionId active = activeConsoleSessionId();
            if (active == last_active_session_)
                return;

            LOG(INFO) << "Active console session changed:" << last_active_session_ << "->" << active;
            last_active_session_ = active;
            emit sig_sessionEvent(0, static_cast<quint32>(active));
        });
    }
    else
    {
        LOG(ERROR) << "sd_login_monitor_new failed";
    }
#endif // defined(Q_OS_LINUX)

#if defined(Q_OS_MACOS)
    event_monitor_ = std::make_unique<EventMonitor>();
#endif // defined(Q_OS_MACOS)
}

//--------------------------------------------------------------------------------------------------
CoreApplication::~CoreApplication()
{
    LOG(INFO) << "Dtor";

#if defined(Q_OS_WINDOWS)
    if (ui_thread_)
        ui_thread_->stop();
#endif // defined(Q_OS_WINDOWS)

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    if (session_notifier_)
        session_notifier_->setEnabled(false);

    if (login_monitor_)
        login_monitor_ = LibSystemd::loginMonitorUnref(login_monitor_);
#endif // defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)

#if defined(Q_OS_MACOS)
    event_monitor_.reset();
#endif // defined(Q_OS_MACOS)
}

//--------------------------------------------------------------------------------------------------
int CoreApplication::exec(Loop loop)
{
    std::unique_ptr<WorkerManager> safe_deleter(worker_manager_);
    worker_manager_->start();

#if defined(Q_OS_MACOS)
    if (loop == Loop::APPKIT)
        return execAppKitLoop();
#else
    Q_UNUSED(loop)
#endif // defined(Q_OS_MACOS)

    return QCoreApplication::exec();
}

//--------------------------------------------------------------------------------------------------
// static
void CoreApplication::quit()
{
#if defined(Q_OS_MACOS)
    CoreApplication* application = instance();
    if (application && application->appkit_loop_)
        stopAppKitLoop();
#endif // defined(Q_OS_MACOS)

    QCoreApplication::quit();
}

//--------------------------------------------------------------------------------------------------
// static
CoreApplication* CoreApplication::instance()
{
    return qobject_cast<CoreApplication*>(QCoreApplication::instance());
}

//--------------------------------------------------------------------------------------------------
qint64 CoreApplication::addWorker(std::unique_ptr<Worker> worker)
{
    return worker_manager_->add(std::move(worker));
}
