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

include(FindPackageHandleStandardArgs)

set(DAV1D_ROOT_DIR ${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET})

find_library(DAV1D_LIBRARY_RELEASE NAMES dav1d PATHS "${DAV1D_ROOT_DIR}/lib" NO_DEFAULT_PATH)
find_library(DAV1D_LIBRARY_DEBUG NAMES dav1d PATHS "${DAV1D_ROOT_DIR}/debug/lib" NO_DEFAULT_PATH)
find_path(DAV1D_INCLUDE_DIR "dav1d/dav1d.h" PATHS "${DAV1D_ROOT_DIR}/include" NO_DEFAULT_PATH)

find_package_handle_standard_args(dav1d REQUIRED_VARS
    DAV1D_LIBRARY_RELEASE DAV1D_LIBRARY_DEBUG DAV1D_INCLUDE_DIR)

if (dav1d_FOUND AND NOT TARGET dav1d::dav1d)
    add_library(dav1d::dav1d UNKNOWN IMPORTED)
    set_target_properties(dav1d::dav1d PROPERTIES
        IMPORTED_CONFIGURATIONS "RELEASE;DEBUG"
        IMPORTED_LOCATION "${DAV1D_LIBRARY_RELEASE}"
        IMPORTED_LOCATION_DEBUG "${DAV1D_LIBRARY_DEBUG}"
        INTERFACE_INCLUDE_DIRECTORIES "${DAV1D_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "Threads::Threads;${CMAKE_DL_LIBS}")
endif()
