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

#include "client/file_transfer_queue_builder.h"

#include "base/logging.h"
#include "common/file_platform_util.h"
#include "common/file_task_factory.h"

namespace {

//--------------------------------------------------------------------------------------------------
QString joinPath(const QString& dir, const QString& name)
{
    if (dir.endsWith('/'))
        return dir + name;

    return dir + '/' + name;
}

} // namespace

//--------------------------------------------------------------------------------------------------
FileTransferQueueBuilder::FileTransferQueueBuilder(FileTask::Target target, QObject* parent)
    : QObject(parent),
      task_factory_(std::make_unique<FileTaskFactory>(target))
{
    LOG(INFO) << "Ctor";

    connect(task_factory_.get(), &FileTaskFactory::sig_taskDone,
            this, &FileTransferQueueBuilder::onTaskDone);
}

//--------------------------------------------------------------------------------------------------
FileTransferQueueBuilder::~FileTransferQueueBuilder()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void FileTransferQueueBuilder::start(const QString& source_path,
                                     const QString& target_path,
                                     const QList<FileTransfer::Item>& items)
{
    LOG(INFO) << "Start file transfer queue builder";

    for (const auto& item : items)
    {
        if (!addPendingTask(source_path, target_path, item.name, item.is_directory, item.size))
        {
            onAborted(proto::file_transfer::ERROR_CODE_INVALID_PATH_NAME);
            return;
        }
    }

    doPendingTasks();
}

//--------------------------------------------------------------------------------------------------
FileTransfer::TaskList FileTransferQueueBuilder::takeQueue()
{
    return std::move(tasks_);
}

//--------------------------------------------------------------------------------------------------
qint64 FileTransferQueueBuilder::totalSize() const
{
    return total_size_;
}

//--------------------------------------------------------------------------------------------------
void FileTransferQueueBuilder::onTaskDone(const FileTask& task)
{
    DCHECK(!tasks_.empty());

    const proto::file_transfer::Request& request = task.request();
    const proto::file_transfer::Reply& reply = task.reply();

    if (!request.has_file_list_request())
    {
        onAborted(proto::file_transfer::ERROR_CODE_UNKNOWN);
        return;
    }

    if (reply.error_code() != proto::file_transfer::ERROR_CODE_SUCCESS)
    {
        onAborted(reply.error_code());
        return;
    }

    // If we get a list of files, then the last task is a directory.
    const FileTransfer::Task& last_task = tasks_.back();
    DCHECK(last_task.isDirectory());

    for (int i = 0; i < reply.file_list().item_size(); ++i)
    {
        const proto::file_transfer::List::Item& item = reply.file_list().item(i);

        if (!addPendingTask(last_task.sourcePath(),
                            last_task.targetPath(),
                            QString::fromStdString(item.name()),
                            item.is_directory(),
                            static_cast<qint64>(item.size())))
        {
            onAborted(proto::file_transfer::ERROR_CODE_INVALID_PATH_NAME);
            return;
        }
    }

    doPendingTasks();
}

//--------------------------------------------------------------------------------------------------
bool FileTransferQueueBuilder::addPendingTask(const QString& source_dir,
                                              const QString& target_dir,
                                              const QString& item_name,
                                              bool is_directory,
                                              qint64 size)
{
    if (!FilePlatformUtil::isValidFileName(item_name))
    {
        LOG(ERROR) << "Rejecting item with invalid name:" << item_name;
        return false;
    }

    if (is_directory)
        size = 0;

    total_size_ += size;

    QString source_path = joinPath(source_dir, item_name);
    QString target_path = joinPath(target_dir, item_name);

    pending_tasks_.emplace_back(std::move(source_path), std::move(target_path), is_directory, size);
    return true;
}

//--------------------------------------------------------------------------------------------------
void FileTransferQueueBuilder::doPendingTasks()
{
    while (!pending_tasks_.empty())
    {
        tasks_.emplace_back(pending_tasks_.front());
        pending_tasks_.pop_front();

        if (tasks_.back().isDirectory())
        {
            emit sig_doTask(task_factory_->fileList(tasks_.back().sourcePath()));
            return;
        }
    }

    emit sig_finished(proto::file_transfer::ERROR_CODE_SUCCESS);
}

//--------------------------------------------------------------------------------------------------
void FileTransferQueueBuilder::onAborted(proto::file_transfer::ErrorCode error_code)
{
    LOG(INFO) << "Aborted:" << error_code;

    pending_tasks_.clear();
    tasks_.clear();
    total_size_ = 0;

    emit sig_finished(error_code);
}
