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

collect_sources(SOURCE_CLIENT_CORE_DESKTOP_DESKTOP
    desktop_window.cc
    desktop_window.h
    desktop_toolbar.cc
    desktop_toolbar.h
    desktop_toolbar.ui
    desktop_widget.cc
    desktop_widget.h
    keyboard_hook.cc
    keyboard_hook.h
    script_output_dialog.cc
    script_output_dialog.h
    script_output_dialog.ui
    select_screen_action.h
    statistics_dialog.cc
    statistics_dialog.h
    statistics_dialog.ui
    task_manager_settings.cc
    task_manager_settings.h
    task_manager_window.cc
    task_manager_window.h
    task_manager_window.ui)

if (WIN32)
    collect_sources(SOURCE_CLIENT_CORE_DESKTOP_DESKTOP
        keyboard_hook_win.cc
        keyboard_hook_win.h)
endif()

if (LINUX)
    collect_sources(SOURCE_CLIENT_CORE_DESKTOP_DESKTOP
        keyboard_hook_linux.cc
        keyboard_hook_linux.h)
endif()

if (APPLE)
    collect_sources(SOURCE_CLIENT_CORE_DESKTOP_DESKTOP
        keyboard_hook_mac.cc
        keyboard_hook_mac.h)
endif()
