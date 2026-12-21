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

#include <QDir>
#include <QFileInfo>
#include <QProcess>

#include <AppKit/AppKit.h>

#include "base/logging.h"
#include "base/process_util.h"

namespace {

int g_appkit_exit_code = 0;

//--------------------------------------------------------------------------------------------------
void startNewInstance()
{
    QString bundle = QDir(QCoreApplication::applicationDirPath() + "/../..").canonicalPath();

    LOG(INFO) << "Start new instance:" << bundle;

    // "-n" is necessary. Without "-n", "open" uses this process, because this process is an
    // instance of the application. Thus, no window opens.
    if (!QProcess::startDetached("open", QStringList() << "-n" << bundle))
        LOG(ERROR) << "Unable to start new instance";
}

} // namespace

//--------------------------------------------------------------------------------------------------
@interface AspiaApplicationDelegate : NSObject <NSApplicationDelegate>
@end

@implementation AspiaApplicationDelegate

- (BOOL)applicationShouldHandleReopen:(NSApplication*)application hasVisibleWindows:(BOOL)has_windows
{
    Q_UNUSED(application)
    Q_UNUSED(has_windows)

    LOG(INFO) << "Reopen requested";
    startNewInstance();
    return YES;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)application
{
    Q_UNUSED(application)

    NSAppleEventDescriptor* event = [[NSAppleEventManager sharedAppleEventManager] currentAppleEvent];
    const OSType reason = [[event attributeDescriptorForKeyword:kAEQuitReason] enumCodeValue];
    const pid_t sender = [[event attributeDescriptorForKeyword:keySenderPIDAttr] int32Value];
    const QString sender_path = sender > 0 ? ProcessUtil::filePath(static_cast<quint32>(sender)) : QString();

    LOG(INFO) << "Quit requested (reason:" << QString::number(reason, 16) << "sender:" << sender_path << ")";

    // At the end of the session, loginwindow can stop this process. For a new privacy permission,
    // the operating system sends the same |reason| as loginwindow and starts the application again.
    if (QFileInfo(sender_path).fileName() == "loginwindow")
        return NSTerminateNow;

    // launchd starts this process again only if the exit code shows an error.
    g_appkit_exit_code = 1;
    CoreApplication::quit();
    return NSTerminateCancel;
}

@end

//--------------------------------------------------------------------------------------------------
int CoreApplication::execAppKitLoop()
{
    LOG(INFO) << "Run the loop of AppKit";

    appkit_loop_ = true;

    [NSApplication sharedApplication];

    // NSApplication does not keep its delegate, and this delegate is necessary until the process
    // stops.
    [NSApp setDelegate:[[AspiaApplicationDelegate alloc] init]];

    [NSApp run];

    LOG(INFO) << "The loop of AppKit finished";
    return g_appkit_exit_code;
}

//--------------------------------------------------------------------------------------------------
// static
void CoreApplication::stopAppKitLoop()
{
    LOG(INFO) << "Stop the loop of AppKit";

    // The AppKit loop stops only after the next event, but it is possible that there are no events.
    // Thus, this function sends one event.
    [NSApp stop:nil];
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                        location:NSZeroPoint
                                   modifierFlags:0
                                       timestamp:0
                                    windowNumber:0
                                         context:nil
                                         subtype:0
                                           data1:0
                                           data2:0]
             atStart:YES];
}
