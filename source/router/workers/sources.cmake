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

collect_sources(SOURCE_ROUTER_WORKERS
    client_worker.cc
    client_worker.h
    email_worker.cc
    email_worker.h
    host_worker.cc
    host_worker.h
    relay_worker.cc
    relay_worker.h
    stun_worker.cc
    stun_worker.h
    update_worker.cc
    update_worker.h)

collect_sources(SOURCE_ROUTER_WORKERS_TESTS
    client_worker_unittest.cc
    host_worker_unittest.cc
    relay_worker_unittest.cc)
