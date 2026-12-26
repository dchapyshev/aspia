#
# Aspia Project
# Copyright (C) 2016-2026 Dmitry Chapyshev <dmitry@aspia.ru>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program. If not, see <https://www.gnu.org/licenses/>.
#

collect_sources(SOURCE_HOST_WORKERS
    audio_worker.cc
    audio_worker.h
    desktop_ipc_worker.cc
    desktop_ipc_worker.h
    input_worker.cc
    input_worker.h
    screen_worker.cc
    screen_worker.h
    service_worker.cc
    service_worker.h
    sys_info_worker.cc
    sys_info_worker.h
    task_mgr_worker.cc
    task_mgr_worker.h
    tools_worker.cc
    tools_worker.h
    update_worker.cc
    update_worker.h
    user_ipc_worker.cc
    user_ipc_worker.h)

collect_sources(SOURCE_HOST_WORKERS_TESTS
    user_ipc_worker_unittest.cc)

if (WIN32)
    collect_sources(SOURCE_HOST_WORKERS_TESTS
        portable_desktop_worker_unittest.cc)

    collect_sources(SOURCE_HOST_WORKERS
        portable_desktop_worker.cc
        portable_desktop_worker.h
        portable_file_worker.cc
        portable_file_worker.h
        portable_service_worker.cc
        portable_service_worker.h
        portable_user_worker.cc
        portable_user_worker.h
        tools_worker_win.cc)
endif()

if (LINUX)
    collect_sources(SOURCE_HOST_WORKERS
        tools_worker_linux.cc)
endif()

if (APPLE)
    collect_sources(SOURCE_HOST_WORKERS
        tools_worker_mac.mm)
endif()
