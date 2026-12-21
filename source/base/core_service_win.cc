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

#include "base/core_service.h"

#include <QThread>

#include "base/core_application.h"
#include "base/logging.h"
#include "base/session_id.h"
#include "base/win/scoped_com_initializer.h"
#include "base/win/security_helpers.h"

#include <sddl.h>

namespace {

// This macro puts three SDDL strings (the ACE type, the permissions, and the SID) together to make
// an ACE definition in the SDDL format.
#define SDDL_ACE(type, permissions, sid) L"(" type L";;" permissions L";;;" sid L")"

// This is the SDDL text of the COM_RIGHTS_EXECUTE and COM_RIGHTS_EXECUTE_LOCAL permission bits. The
// SDDL definition that follows uses this text.
#define SDDL_COM_EXECUTE_LOCAL L"0x3"

// This security descriptor lets the local processes of the SYSTEM and LocalService accounts call
// the COM methods of the service.
const wchar_t kComProcessSd[] =
    SDDL_OWNER L":" SDDL_LOCAL_SYSTEM
    SDDL_GROUP L":" SDDL_LOCAL_SYSTEM
    SDDL_DACL L":"
    SDDL_ACE(SDDL_ACCESS_ALLOWED, SDDL_COM_EXECUTE_LOCAL, SDDL_LOCAL_SYSTEM)
    SDDL_ACE(SDDL_ACCESS_ALLOWED, SDDL_COM_EXECUTE_LOCAL, SDDL_LOCAL_SERVICE);

// In the full SDDL text, this label follows kComProcessSd. With the label, only callers with an
// integrity level that is not less than SDDL_ML_MEDIUM can call the COM methods of the service.
const wchar_t kComProcessMandatoryLabel[] =
    SDDL_SACL L":"
    SDDL_ACE(SDDL_MANDATORY_LABEL, SDDL_NO_EXECUTE_UP, SDDL_ML_MEDIUM);

//--------------------------------------------------------------------------------------------------
QString powerEventToString(quint32 event)
{
    const char* name;

    switch (event)
    {
        case PBT_APMPOWERSTATUSCHANGE:
            name = "PBT_APMPOWERSTATUSCHANGE";
            break;
        case PBT_APMRESUMEAUTOMATIC:
            name = "PBT_APMRESUMEAUTOMATIC";
            break;
        case PBT_APMRESUMESUSPEND:
            name = "PBT_APMRESUMESUSPEND";
            break;
        case PBT_APMSUSPEND:
            name = "PBT_APMSUSPEND";
            break;
        case PBT_POWERSETTINGCHANGE:
            name = "PBT_POWERSETTINGCHANGE";
            break;
        default:
            name = "UNKNOWN";
            break;
    }

    return QString("%1 (%2)").arg(name).arg(static_cast<int>(event));
}

//--------------------------------------------------------------------------------------------------
QString serviceStateToString(DWORD state)
{
    switch (state)
    {
        case SERVICE_CONTINUE_PENDING:
            return "SERVICE_CONTINUE_PENDING";
        case SERVICE_PAUSE_PENDING:
            return "SERVICE_PAUSE_PENDING";
        case SERVICE_PAUSED:
            return "SERVICE_PAUSED";
        case SERVICE_RUNNING:
            return "SERVICE_RUNNING";
        case SERVICE_START_PENDING:
            return "SERVICE_START_PENDING";
        case SERVICE_STOP_PENDING:
            return "SERVICE_STOP_PENDING";
        case SERVICE_STOPPED:
            return "SERVICE_STOPPED";
        default:
            return "Unknown State (" + QString::number(state) + ")";
    }
}

class ServiceThread final : public QThread
{
public:
    ServiceThread(CoreService* service);
    ~ServiceThread();

    void setStatus(DWORD status);

    static ServiceThread* self;

    enum class State
    {
        NOT_STARTED,
        ERROR_OCCURRED,
        SERVICE_MAIN_CALLED,
        MESSAGE_LOOP_CREATED,
        SERVICE_STARTED,
        RUNNING_AS_CONSOLE,
        RUNNING_AS_SERVICE
    };

    std::condition_variable startup_condition;
    std::mutex startup_lock;
    State startup_state = State::NOT_STARTED;

protected:
    // QThread implementation.
    void run() final;

private:
    static void WINAPI serviceMain(DWORD argc, LPWSTR* argv);
    static DWORD WINAPI serviceControlHandler(
        DWORD control_code, DWORD event_type, LPVOID event_data, LPVOID context);

    CoreService* service_;

    SERVICE_STATUS_HANDLE status_handle_ = nullptr;
    SERVICE_STATUS status_;

    Q_DISABLE_COPY_MOVE(ServiceThread)
};

//================================================================================================
// ServiceThread implementation.
//================================================================================================

//--------------------------------------------------------------------------------------------------
ServiceThread* ServiceThread::self = nullptr;

//--------------------------------------------------------------------------------------------------
ServiceThread::ServiceThread(CoreService* service)
    : service_(service)
{
    LOG(INFO) << "Ctor";

    DCHECK(!self);
    self = this;

    memset(&status_, 0, sizeof(status_));
}

//--------------------------------------------------------------------------------------------------
ServiceThread::~ServiceThread()
{
    LOG(INFO) << "Dtor";

    setStatus(SERVICE_STOPPED);
    wait();

    DCHECK(self);
    self = nullptr;
}

//--------------------------------------------------------------------------------------------------
void ServiceThread::setStatus(DWORD status)
{
    LOG(INFO) << "CoreService status changed:" << serviceStateToString(status);

    status_.dwServiceType = SERVICE_WIN32;
    status_.dwControlsAccepted = 0;
    status_.dwCurrentState = status;
    status_.dwWin32ExitCode = NO_ERROR;
    status_.dwServiceSpecificExitCode = NO_ERROR;
    status_.dwWaitHint = 0;

    if (status == SERVICE_RUNNING)
    {
        status_.dwControlsAccepted =
            SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE |
            SERVICE_ACCEPT_POWEREVENT;
    }

    if (status != SERVICE_RUNNING && status != SERVICE_STOPPED)
        ++status_.dwCheckPoint;
    else
        status_.dwCheckPoint = 0;

    if (!SetServiceStatus(status_handle_, &status_))
    {
        PLOG(ERROR) << "SetServiceStatus failed";
        return;
    }
}

//--------------------------------------------------------------------------------------------------
void ServiceThread::run()
{
    SERVICE_TABLE_ENTRYW service_table[2];

    service_table[0].lpServiceName = const_cast<wchar_t*>(qUtf16Printable(service_->name()));
    service_table[0].lpServiceProc = ServiceThread::serviceMain;
    service_table[1].lpServiceName = nullptr;
    service_table[1].lpServiceProc = nullptr;

    if (!StartServiceCtrlDispatcherW(service_table))
    {
        std::scoped_lock lock(self->startup_lock);

        DWORD error_code = GetLastError();
        if (error_code == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT)
        {
            self->startup_state = State::RUNNING_AS_CONSOLE;
        }
        else
        {
            LOG(ERROR) << "StartServiceCtrlDispatcherW failed:" << SystemError::toString(error_code);
            self->startup_state = State::ERROR_OCCURRED;
        }

        self->startup_condition.notify_all();
    }
    else
    {
        LOG(INFO) << "Service control dispatcher finished";
    }
}

//--------------------------------------------------------------------------------------------------
// static
void WINAPI ServiceThread::serviceMain(DWORD /* argc */, LPWSTR* /* argv */)
{
    if (!self)
        return;

    // This notification lets the main thread continue CoreService::exec().
    {
        std::scoped_lock lock(self->startup_lock);
        self->startup_state = State::SERVICE_MAIN_CALLED;
        self->startup_condition.notify_all();
    }

    // The main thread can change MESSAGE_LOOP_CREATED to SERVICE_STARTED before this thread
    // continues. Thus, this thread waits until |startup_state| is not SERVICE_MAIN_CALLED.
    {
        std::unique_lock lock(self->startup_lock);

        while (self->startup_state == State::SERVICE_MAIN_CALLED)
            self->startup_condition.wait(lock);
    }

    self->status_handle_ = RegisterServiceCtrlHandlerExW(
        qUtf16Printable(self->service_->name()), serviceControlHandler, nullptr);

    if (!self->status_handle_)
    {
        PLOG(ERROR) << "RegisterServiceCtrlHandlerExW failed";
        return;
    }

    self->setStatus(SERVICE_START_PENDING);

    // This thread waits until onStart() is completed in CoreService::exec().
    {
        std::unique_lock lock(self->startup_lock);

        while (self->startup_state != State::SERVICE_STARTED)
            self->startup_condition.wait(lock);

        self->startup_state = State::RUNNING_AS_SERVICE;
    }

    self->setStatus(SERVICE_RUNNING);
}

//--------------------------------------------------------------------------------------------------
// static
DWORD WINAPI ServiceThread::serviceControlHandler(
    DWORD control_code, DWORD event_type, LPVOID event_data, LPVOID /* context */)
{
    switch (control_code)
    {
        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;

        case SERVICE_CONTROL_SESSIONCHANGE:
        {
            if (!self)
                return NO_ERROR;

            quint32 session_id =
                reinterpret_cast<WTSSESSION_NOTIFICATION*>(event_data)->dwSessionId;

            LOG(INFO) << "User session event (event:" << sessionStatusToString(event_type)
                      << "session id:" << session_id << ")";
            emit self->service_->sig_sessionEvent(event_type, session_id);
        }
        return NO_ERROR;

        case SERVICE_CONTROL_POWEREVENT:
        {
            if (!self)
                return NO_ERROR;

            LOG(INFO) << "Power event detected:" << powerEventToString(event_type);

            if (event_type == PBT_APMSUSPEND)
                emit self->service_->sig_powerEvent(CoreApplication::PowerEvent::SUSPEND);
            else if (event_type == PBT_APMRESUMEAUTOMATIC)
                emit self->service_->sig_powerEvent(CoreApplication::PowerEvent::RESUME);
        }
        return NO_ERROR;

        case SERVICE_CONTROL_SHUTDOWN:
        case SERVICE_CONTROL_STOP:
        {
            if (!self)
                return NO_ERROR;

            if (control_code == SERVICE_CONTROL_STOP)
                self->setStatus(SERVICE_STOP_PENDING);

            QMetaObject::invokeMethod(
                QCoreApplication::instance(), &QCoreApplication::quit, Qt::QueuedConnection);
        }
        return NO_ERROR;

        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

} // namespace

//--------------------------------------------------------------------------------------------------
CoreService::CoreService(const QString& name, QObject* parent)
    : QObject(parent),
      name_(name)
{
    LOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
CoreService::~CoreService()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
int CoreService::exec(CoreApplication& application)
{
    LOG(INFO) << "Begin";

    ScopedCOMInitializer com_initializer;
    CHECK(com_initializer.isSucceeded());

    initializeComSecurity(kComProcessSd, kComProcessMandatoryLabel, false);

    std::unique_ptr<ServiceThread> service_thread = std::make_unique<ServiceThread>(this);

    // This thread waits until ServiceThread::serviceMain() starts.
    {
        std::unique_lock lock(service_thread->startup_lock);
        service_thread->startup_state = ServiceThread::State::NOT_STARTED;

        service_thread->start();

        while (service_thread->startup_state == ServiceThread::State::NOT_STARTED)
            service_thread->startup_condition.wait(lock);

        if (service_thread->startup_state == ServiceThread::State::ERROR_OCCURRED)
            return 1;
    }

    // This notification lets ServiceThread::serviceMain() complete the registration of the service.
    {
        std::scoped_lock lock(service_thread->startup_lock);
        service_thread->startup_state = ServiceThread::State::MESSAGE_LOOP_CREATED;
        service_thread->startup_condition.notify_all();
    }

    connect(this, &CoreService::sig_powerEvent, &application, &CoreApplication::sig_powerEvent);
    connect(this, &CoreService::sig_sessionEvent, &application, &CoreApplication::sig_sessionEvent);

    onStart();

    {
        std::scoped_lock lock(service_thread->startup_lock);
        service_thread->startup_state = ServiceThread::State::SERVICE_STARTED;
        service_thread->startup_condition.notify_all();
    }

    int ret = application.exec();
    onStop();

    service_thread.reset();

    LOG(INFO) << "End";
    return ret;
}
