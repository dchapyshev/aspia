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

list(APPEND SOURCE_BASE
    aligned_memory.cc
    aligned_memory.h
    auto_qpointer.h
    bitset.h
    bucket_pool.h
    build_config.cc
    build_config.h
    core_application.cc
    core_application.h
    cpuid_util.cc
    cpuid_util.h
    crash_handler.cc
    crash_handler.h
    debug.cc
    debug.h
    drive_smart.cc
    drive_smart.h
    edid.cc
    edid.h
    event_enumerator.cc
    event_enumerator.h
    gui_application.cc
    gui_application.h
    ini_file.cc
    ini_file.h
    location.cc
    location.h
    logging.cc
    logging.h
    logging_file.cc
    logging_file.h
    numeric_utils.h
    os_account.cc
    os_account.h
    physical_drive_reader.cc
    physical_drive_reader.h
    power_controller.cc
    power_controller.h
    power_save_blocker.cc
    power_save_blocker.h
    process_util.cc
    process_util.h
    scoped_clear_last_error.cc
    scoped_clear_last_error.h
    scoped_qpointer.h
    security_log.cc
    security_log.h
    serialization.cc
    serialization.h
    service_controller.cc
    service_controller.h
    session_id.cc
    session_id.h
    shared_pointer.h
    smbios.h
    smbios_parser.cc
    smbios_parser.h
    string_util.cc
    string_util.h
    sys_info.cc
    sys_info.h
    system_error.cc
    system_error.h
    time_types.h
    version_constants.cc
    version_constants.h)

if (WIN32)
    list(APPEND SOURCE_BASE
        core_service.h
        core_service_win.cc
        event_enumerator_win.cc
        event_enumerator_win.h
        physical_drive_reader_win.cc
        physical_drive_reader_win.h
        service_controller_win.cc
        service_controller_win.h
        sys_info_win.cc)
endif()

if (LINUX)
    list(APPEND SOURCE_BASE
        core_service.h
        core_service_posix.cc
        event_enumerator_linux.cc
        event_enumerator_linux.h
        physical_drive_reader_linux.cc
        physical_drive_reader_linux.h
        scoped_fd.h
        service_controller_systemd.cc
        service_controller_systemd.h
        sys_info_linux.cc)
endif()

if (APPLE)
    list(APPEND SOURCE_BASE
        core_application_mac.mm
        core_service.h
        core_service_posix.cc
        event_enumerator_mac.h
        event_enumerator_mac.mm
        physical_drive_reader_mac.h
        physical_drive_reader_mac.mm
        scoped_fd.h
        service_controller_launchd.cc
        service_controller_launchd.h
        sys_info_mac.mm)
endif()

if (ANDROID)
    list(APPEND SOURCE_BASE
        sys_info_android.cc)
endif()

list(APPEND SOURCE_BASE_TESTS
    aligned_memory_unittest.cc
    bitset_unittest.cc
    bucket_pool_unittest.cc
    drive_smart_unittest.cc
    edid_unittest.cc
    ini_file_unittest.cc
    numeric_utils_unittest.cc
    os_account_unittest.cc
    scoped_clear_last_error_unittest.cc
    serialization_unittest.cc
    shared_pointer_unittest.cc
    smbios_parser_unittest.cc
    string_util_unittest.cc
    tests_main.cc)

include(codec/sources.cmake)
include(crypto/sources.cmake)
include(desktop/sources.cmake)
include(files/sources.cmake)
include(ipc/sources.cmake)
include(net/sources.cmake)
include(peer/sources.cmake)
include(sql/sources.cmake)
include(threading/sources.cmake)

if (NOT ANDROID)
    include(update/sources.cmake)
endif()

if (WIN32)
    include(win/sources.cmake)
endif()

if (LINUX)
    include(linux/sources.cmake)
endif()

if (APPLE)
    include(mac/sources.cmake)
endif()

source_group("" FILES ${SOURCE_BASE} ${SOURCE_BASE_TESTS})
source_group(codec FILES ${SOURCE_BASE_CODEC} ${SOURCE_BASE_CODEC_TESTS})
source_group(crypto FILES ${SOURCE_BASE_CRYPTO} ${SOURCE_BASE_CRYPTO_TESTS})
source_group(desktop FILES ${SOURCE_BASE_DESKTOP} ${SOURCE_BASE_DESKTOP_TESTS})
source_group(files FILES ${SOURCE_BASE_FILES} ${SOURCE_BASE_FILES_TESTS})
source_group(ipc FILES ${SOURCE_BASE_IPC})
source_group(net FILES ${SOURCE_BASE_NET} ${SOURCE_BASE_NET_TESTS})
source_group(peer FILES ${SOURCE_BASE_PEER} ${SOURCE_BASE_PEER_TESTS})
source_group(sql FILES ${SOURCE_BASE_SQL} ${SOURCE_BASE_SQL_TESTS})
source_group(threading FILES ${SOURCE_BASE_THREADING} ${SOURCE_BASE_THREADING_TESTS})
source_group(update FILES ${SOURCE_BASE_UPDATE} ${SOURCE_BASE_UPDATE_TESTS})

if (WIN32)
    source_group(win FILES ${SOURCE_BASE_WIN} ${SOURCE_BASE_WIN_TESTS})
endif()

if (LINUX)
    source_group(linux FILES ${SOURCE_BASE_LINUX})
endif()

if (APPLE)
    source_group(mac FILES ${SOURCE_BASE_MAC})
endif()

add_library(aspia_base STATIC
    ${SOURCE_BASE}
    ${SOURCE_BASE_CODEC}
    ${SOURCE_BASE_CRYPTO}
    ${SOURCE_BASE_DESKTOP}
    ${SOURCE_BASE_FILES}
    ${SOURCE_BASE_IPC}
    ${SOURCE_BASE_LINUX}
    ${SOURCE_BASE_MAC}
    ${SOURCE_BASE_NET}
    ${SOURCE_BASE_PEER}
    ${SOURCE_BASE_SQL}
    ${SOURCE_BASE_THREADING}
    ${SOURCE_BASE_UPDATE}
    ${SOURCE_BASE_WIN})

set_property(TARGET aspia_base PROPERTY AUTOMOC ON)
set_property(TARGET aspia_base PROPERTY AUTOUIC ON)
set_property(TARGET aspia_base PROPERTY AUTORCC ON)
qt_import_plugins(aspia_base INCLUDE "" EXCLUDE "" INCLUDE_BY_TYPE "" EXCLUDE_BY_TYPE imageformats)

if (WIN32)
    set(BASE_PLATFORM_LIBS pdh wevtapi)
endif()

if (LINUX)
    set(BASE_PLATFORM_LIBS stdc++fs ${CMAKE_DL_LIBS})

    # Xlib and the extensions (DAMAGE/SHM/XFIXES/RANDR/XTEST) are linked directly from the static vcpkg
    # ports (base/linux/libx11.cc etc. call them straight, no more dlopen). The same static archives back
    # Qt's xcb platform plugin, so the linker pulls one copy and there is no duplicate-libX11 state.
    find_package(X11 REQUIRED)
    list(APPEND BASE_PLATFORM_LIBS
        X11::X11 X11::Xext X11::Xdamage X11::Xfixes X11::Xi X11::Xrandr X11::Xtst)
endif()

if (ANDROID)
    set(BASE_PLATFORM_LIBS log oboe::oboe)
endif()

if (APPLE)
    set(BASE_PLATFORM_LIBS
        ${FOUNDATION_LIB} ${SCREENCAPTUREKIT_LIB} ${COREMEDIA_LIB} ${SYSTEMCONFIGURATION_LIB}
        ${IOKIT_LIB} ${CARBON_LIB} ${APPLICATIONSERVICES_LIB} ${APPKIT_LIB} ${OSLOG_LIB}
        ${METAL_LIB} ${SECURITY_LIB} cups)
endif()

target_link_libraries(aspia_base PRIVATE aspia_proto
    ${THIRD_PARTY_LIBS} ${BASE_PLATFORM_LIBS} ${QT_COMMON_LIBS} ${QT_PLATFORM_LIBS})

if (WIN32)
    set(BASE_TESTS_PLATFORM_LIBS avrt crypt32 dbghelp iphlpapi ws2_32)
endif()

if (LINUX)
    set(BASE_TESTS_PLATFORM_LIBS stdc++fs)
endif()

if (APPLE)
    set(BASE_TESTS_PLATFORM_LIBS ${FOUNDATION_LIB})
endif()

add_executable(aspia_base_tests
    ${SOURCE_BASE_TESTS}
    ${SOURCE_BASE_CODEC_TESTS}
    ${SOURCE_BASE_CRYPTO_TESTS}
    ${SOURCE_BASE_DESKTOP_TESTS}
    ${SOURCE_BASE_FILES_TESTS}
    ${SOURCE_BASE_NET_TESTS}
    ${SOURCE_BASE_PEER_TESTS}
    ${SOURCE_BASE_SQL_TESTS}
    ${SOURCE_BASE_THREADING_TESTS}
    ${SOURCE_BASE_UPDATE_TESTS}
    ${SOURCE_BASE_WIN_TESTS})
target_link_libraries(aspia_base_tests PRIVATE
    aspia_base
    aspia_proto
    GTest::gtest
    Qt6::Test
    ${BASE_TESTS_PLATFORM_LIBS}
    ${THIRD_PARTY_LIBS}
    ${QT_COMMON_LIBS}
    ${QT_PLATFORM_LIBS})
set_property(TARGET aspia_base_tests PROPERTY AUTOMOC ON)
set_property(TARGET aspia_base_tests PROPERTY AUTOUIC ON)
set_property(TARGET aspia_base_tests PROPERTY AUTORCC ON)
qt_import_plugins(aspia_base_tests INCLUDE "" EXCLUDE "" INCLUDE_BY_TYPE "" EXCLUDE_BY_TYPE imageformats)

add_test(NAME aspia_base_tests COMMAND aspia_base_tests)
