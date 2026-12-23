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

#include "client/file_transfer.h"

#include "base/location.h"
#include "base/logging.h"
#include "client/file_transfer_queue_builder.h"

namespace {

volatile auto g_errorType = qRegisterMetaType<FileTransfer::Error::Type>();
volatile auto g_actionType = qRegisterMetaType<FileTransfer::Error::Action>();

struct ActionsMap
{
    FileTransfer::Error::Type type;
    quint32 available_actions;
    FileTransfer::Error::Action default_action;
} static const kActions[] =
{
    {
        FileTransfer::Error::Type::CREATE_DIRECTORY,
        FileTransfer::Error::ACTION_ABORT | FileTransfer::Error::ACTION_SKIP |
            FileTransfer::Error::ACTION_SKIP_ALL,
        FileTransfer::Error::ACTION_ASK
    },
    {
        FileTransfer::Error::Type::CREATE_FILE,
        FileTransfer::Error::ACTION_ABORT | FileTransfer::Error::ACTION_SKIP |
            FileTransfer::Error::ACTION_SKIP_ALL,
        FileTransfer::Error::ACTION_ASK
    },
    {
        FileTransfer::Error::Type::OPEN_FILE,
        FileTransfer::Error::ACTION_ABORT | FileTransfer::Error::ACTION_SKIP |
            FileTransfer::Error::ACTION_SKIP_ALL,
        FileTransfer::Error::ACTION_ASK
    },
    {
        FileTransfer::Error::Type::ALREADY_EXISTS,
        FileTransfer::Error::ACTION_ABORT | FileTransfer::Error::ACTION_SKIP |
            FileTransfer::Error::ACTION_SKIP_ALL | FileTransfer::Error::ACTION_REPLACE |
            FileTransfer::Error::ACTION_REPLACE_ALL,
        FileTransfer::Error::ACTION_ASK
    },
    {
        FileTransfer::Error::Type::WRITE_FILE,
        FileTransfer::Error::ACTION_ABORT | FileTransfer::Error::ACTION_SKIP |
            FileTransfer::Error::ACTION_SKIP_ALL,
        FileTransfer::Error::ACTION_ASK
    },
    {
        FileTransfer::Error::Type::READ_FILE,
        FileTransfer::Error::ACTION_ABORT | FileTransfer::Error::ACTION_SKIP |
            FileTransfer::Error::ACTION_SKIP_ALL,
        FileTransfer::Error::ACTION_ASK
    },
    {
        FileTransfer::Error::Type::OTHER,
        FileTransfer::Error::ACTION_ABORT,
        FileTransfer::Error::ACTION_ASK
    }
};

//--------------------------------------------------------------------------------------------------
qint64 calculateSpeed(qint64 last_speed, MilliSeconds duration, qint64 bytes)
{
    static const double kAlpha = 0.9;
    const qint64 ms = duration.count();
    if (ms <= 0)
        return last_speed;
    return qint64((kAlpha * ((1000.0 / double(ms)) * double(bytes))) + ((1.0 - kAlpha) * double(last_speed)));
}

//--------------------------------------------------------------------------------------------------
int calculatePercentage(qint64 transfered_size, qint64 full_size)
{
    if (!full_size)
        return 0;
    return static_cast<int>(transfered_size * 100 / full_size);
}

} // namespace

//--------------------------------------------------------------------------------------------------
FileTransfer::FileTransfer(Type type,
                           const QString& source_path,
                           const QString& target_path,
                           const QList<Item>& items,
                           QObject* parent)
    : QObject(parent),
      type_(type),
      source_path_(source_path),
      target_path_(target_path),
      items_(items),
      cancel_timer_(new QTimer(this)),
      speed_update_timer_(new QTimer(this))
{
    LOG(INFO) << "Ctor";

    connect(speed_update_timer_, &QTimer::timeout, this, &FileTransfer::doUpdateSpeed);

    cancel_timer_->setSingleShot(true);
    connect(cancel_timer_, &QTimer::timeout, this, [this]()
    {
        onFinished(FROM_HERE);
    });
}

//--------------------------------------------------------------------------------------------------
FileTransfer::~FileTransfer()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::start()
{
    LOG(INFO) << "File transfer start";

    FileTaskFactory* task_factory_local =
        new FileTaskFactory(FileTask::Target::LOCAL, this);

    connect(task_factory_local, &FileTaskFactory::sig_taskDone,
            this, &FileTransfer::onTaskDone);

    FileTaskFactory* task_factory_remote =
        new FileTaskFactory(FileTask::Target::REMOTE, this);

    connect(task_factory_remote, &FileTaskFactory::sig_taskDone,
            this, &FileTransfer::onTaskDone);

    if (type_ == Type::DOWNLOADER)
    {
        task_factory_source_ = std::move(task_factory_remote);
        task_factory_target_ = std::move(task_factory_local);
    }
    else
    {
        DCHECK_EQ(type_, Type::UPLOADER);

        task_factory_source_ = std::move(task_factory_local);
        task_factory_target_ = std::move(task_factory_remote);
    }

    // Asynchronously start UI.
    emit sig_started();

    queue_builder_ = new FileTransferQueueBuilder(task_factory_source_->target(), this);

    connect(queue_builder_, &FileTransferQueueBuilder::sig_doTask, this, &FileTransfer::sig_doTask);
    connect(queue_builder_, &FileTransferQueueBuilder::sig_finished,
            this, [this](proto::file_transfer::ErrorCode error_code)
    {
        if (error_code == proto::file_transfer::ERROR_CODE_SUCCESS)
        {
            tasks_ = queue_builder_->takeQueue();
            total_size_ = queue_builder_->totalSize();

            if (tasks_.empty())
            {
                onFinished(FROM_HERE);
            }
            else
            {
                doFrontTask(false);
            }
        }
        else
        {
            onError(Error::Type::QUEUE, proto::file_transfer::ERROR_CODE_UNKNOWN);
        }

        queue_builder_.reset();
    });

    speed_update_timer_->start(MilliSeconds(1000));

    // Start building a list of objects for transfer.
    queue_builder_->start(source_path_, target_path_, items_);
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::stop()
{
    LOG(INFO) << "File transfer stop";

    if (queue_builder_)
    {
        queue_builder_.reset();
        onFinished(FROM_HERE);
    }
    else
    {
        is_canceled_ = true;
        cancel_timer_->start(Seconds(5));
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::setActionForErrorType(Error::Type error_type, Error::Action action)
{
    LOG(INFO) << "Set action for error" << static_cast<int>(error_type) << ":"
              << static_cast<int>(action);
    actions_[error_type] = action;
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::setAction(Error::Type error_type, Error::Action action)
{
    LOG(INFO) << "Set action for error" << static_cast<int>(error_type) << ":"
              << static_cast<int>(action);

    switch (action)
    {
        case Error::ACTION_ABORT:
            onFinished(FROM_HERE);
            break;

        case Error::ACTION_REPLACE:
        case Error::ACTION_REPLACE_ALL:
        {
            if (action == Error::ACTION_REPLACE_ALL)
                setActionForErrorType(error_type, action);

            doFrontTask(true);
        }
        break;

        case Error::ACTION_SKIP:
        case Error::ACTION_SKIP_ALL:
        {
            if (action == Error::ACTION_SKIP_ALL)
                setActionForErrorType(error_type, action);

            doNextTask();
        }
        break;

        default:
            NOTREACHED();
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::onTaskDone(const FileTask& task)
{
    if (type_ == Type::DOWNLOADER)
    {
        if (task.target() == FileTask::Target::LOCAL)
        {
            targetReply(task.request(), task.reply());
        }
        else
        {
            DCHECK_EQ(task.target(), FileTask::Target::REMOTE);

            sourceReply(task.request(), task.reply());
        }
    }
    else
    {
        DCHECK_EQ(type_, Type::UPLOADER);

        if (task.target() == FileTask::Target::LOCAL)
        {
            sourceReply(task.request(), task.reply());
        }
        else
        {
            DCHECK_EQ(task.target(), FileTask::Target::REMOTE);

            targetReply(task.request(), task.reply());
        }
    }
}

//--------------------------------------------------------------------------------------------------
FileTransfer::Task& FileTransfer::frontTask()
{
    return tasks_.front();
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::targetReply(
    const proto::file_transfer::Request& request, const proto::file_transfer::Reply& reply)
{
    if (tasks_.empty())
        return;

    if (request.has_create_directory_request())
    {
        if (reply.error_code() == proto::file_transfer::ERROR_CODE_SUCCESS ||
            reply.error_code() == proto::file_transfer::ERROR_CODE_PATH_ALREADY_EXISTS)
        {
            doNextTask();
            return;
        }

        onError(Error::Type::CREATE_DIRECTORY, reply.error_code(), frontTask().targetPath());
    }
    else if (request.has_upload_request())
    {
        if (reply.error_code() != proto::file_transfer::ERROR_CODE_SUCCESS)
        {
            Error::Type error_type = Error::Type::CREATE_FILE;

            if (reply.error_code() == proto::file_transfer::ERROR_CODE_PATH_ALREADY_EXISTS)
                error_type = Error::Type::ALREADY_EXISTS;

            onError(error_type, reply.error_code(), frontTask().targetPath());
            return;
        }

        emit sig_doTask(task_factory_source_->packetRequest(proto::file_transfer::PacketRequest::NO_FLAGS));
    }
    else if (request.has_packet())
    {
        if (reply.error_code() != proto::file_transfer::ERROR_CODE_SUCCESS)
        {
            onError(Error::Type::WRITE_FILE, reply.error_code(), frontTask().targetPath());
            return;
        }

        const qint64 full_task_size = frontTask().size();
        if (full_task_size && total_size_)
        {
            const qint64 packet_size = std::min(static_cast<qint64>(request.packet().data().size()),
                                                full_task_size - task_transfered_size_);

            task_transfered_size_ += packet_size;
            total_transfered_size_ += packet_size;
            bytes_per_time_ += packet_size;

            if (calculatePercentage(task_transfered_size_, full_task_size) != task_percentage_ ||
                calculatePercentage(total_transfered_size_, total_size_) != total_percentage_)
            {
                sendMetrics();
            }
        }

        if (request.packet().flags() & proto::file_transfer::Packet::LAST_PACKET)
        {
            doNextTask();
            return;
        }

        quint32 flags = proto::file_transfer::PacketRequest::NO_FLAGS;
        if (is_canceled_)
            flags = proto::file_transfer::PacketRequest::CANCEL;

        emit sig_doTask(task_factory_source_->packetRequest(flags));
    }
    else
    {
        onError(Error::Type::OTHER, proto::file_transfer::ERROR_CODE_UNKNOWN);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::sourceReply(
    const proto::file_transfer::Request& request, const proto::file_transfer::Reply& reply)
{
    if (tasks_.empty())
    {
        LOG(INFO) << "No more tasks";
        return;
    }

    if (request.has_download_request())
    {
        Task& front_task = frontTask();

        if (reply.error_code() != proto::file_transfer::ERROR_CODE_SUCCESS)
        {
            onError(Error::Type::OPEN_FILE, reply.error_code(), front_task.sourcePath());
            return;
        }

        emit sig_doTask(task_factory_target_->upload(front_task.targetPath(), front_task.overwrite()));
    }
    else if (request.has_packet_request())
    {
        if (reply.error_code() != proto::file_transfer::ERROR_CODE_SUCCESS)
        {
            onError(Error::Type::READ_FILE, reply.error_code(), frontTask().sourcePath());
            return;
        }

        emit sig_doTask(task_factory_target_->packet(reply.packet()));
    }
    else
    {
        onError(Error::Type::OTHER, proto::file_transfer::ERROR_CODE_UNKNOWN);
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::doFrontTask(bool overwrite)
{
    task_transfered_size_ = 0;

    Task& front_task = frontTask();
    front_task.setOverwrite(overwrite);

    emit sig_currentItemChanged(front_task.sourcePath(), front_task.targetPath());
    sendMetrics();

    if (front_task.isDirectory())
    {
        emit sig_doTask(task_factory_target_->createDirectory(front_task.targetPath()));
    }
    else
    {
        emit sig_doTask(task_factory_source_->download(front_task.sourcePath()));
    }
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::doNextTask()
{
    if (is_canceled_)
    {
        while (!tasks_.empty())
            tasks_.pop_front();
    }

    if (!tasks_.empty())
    {
        total_transfered_size_ += frontTask().size() - task_transfered_size_;

        // Delete the task only after confirmation of its successful execution.
        tasks_.pop_front();
    }

    if (tasks_.empty())
    {
        if (cancel_timer_->isActive())
            cancel_timer_->stop();

        onFinished(FROM_HERE);
        return;
    }

    doFrontTask(false);
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::doUpdateSpeed()
{
    TimePoint current_time = Clock::now();
    MilliSeconds duration = DurationCast<MilliSeconds>(current_time - begin_time_);

    speed_ = calculateSpeed(speed_, duration, bytes_per_time_);

    begin_time_ = current_time;
    bytes_per_time_ = 0;

    sendMetrics();
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::onError(Error::Type type, proto::file_transfer::ErrorCode code, const QString& path)
{
    auto default_action = actions_.find(type);
    if (default_action != actions_.end())
    {
        setAction(type, default_action.value());
        return;
    }

    emit sig_errorOccurred(Error(type, code, path));
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::onFinished(const Location& location)
{
    LOG(INFO) << "File transfer finished (from" << location << ")";
    speed_update_timer_->stop();
    emit sig_finished();
}

//--------------------------------------------------------------------------------------------------
void FileTransfer::sendMetrics()
{
    if (tasks_.empty())
        return;

    const qint64 full_task_size = frontTask().size();

    total_percentage_ = calculatePercentage(total_transfered_size_, total_size_);
    task_percentage_ = calculatePercentage(task_transfered_size_, full_task_size);

    Metrics metrics;
    metrics.total_size = total_size_;
    metrics.total_transfered_size = total_transfered_size_;
    metrics.total_percentage = total_percentage_;
    metrics.item_size = full_task_size;
    metrics.item_transfered_size = task_transfered_size_;
    metrics.item_percentage = task_percentage_;
    metrics.speed = speed_;

    emit sig_metrics(metrics);
}

//--------------------------------------------------------------------------------------------------
quint32 FileTransfer::Error::availableActions() const
{
    for (size_t i = 0; i < sizeof(kActions) / sizeof(kActions[0]); ++i)
    {
        if (kActions[i].type == type_)
            return kActions[i].available_actions;
    }

    return 0;
}

//--------------------------------------------------------------------------------------------------
FileTransfer::Error::Action FileTransfer::Error::defaultAction() const
{
    for (size_t i = 0; i < sizeof(kActions) / sizeof(kActions[0]); ++i)
    {
        if (kActions[i].type == type_)
            return kActions[i].default_action;
    }

    return Action::ACTION_ABORT;
}

//--------------------------------------------------------------------------------------------------
FileTransfer::Task::Task(QString&& source_path, QString&& target_path,
                         bool is_directory, qint64 size)
    : source_path_(std::move(source_path)),
      target_path_(std::move(target_path)),
      is_directory_(is_directory),
      size_(size)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
FileTransfer::Task::Task(Task&& other) noexcept
    : source_path_(std::move(other.source_path_)),
      target_path_(std::move(other.target_path_)),
      is_directory_(other.is_directory_),
      size_(other.size_)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
FileTransfer::Task& FileTransfer::Task::operator=(Task&& other) noexcept
{
    source_path_ = std::move(other.source_path_);
    target_path_ = std::move(other.target_path_);
    is_directory_ = other.is_directory_;
    size_ = other.size_;
    return *this;
}
