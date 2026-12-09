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

#ifndef ROUTER_STORAGE_UPDATE_STORAGE_H
#define ROUTER_STORAGE_UPDATE_STORAGE_H

#include <QVersionNumber>

#include "base/sql/sql_database.h"

// The state of the update system of the router.
class UpdateStorage
{
public:
    UpdateStorage() = default;
    ~UpdateStorage() = default;

    struct Approval
    {
        QVersionNumber version;
        QString channel;
    };

    static QString filePath();

    bool open(const QString& file_path);
    void close();
    bool isValid() const;

    std::optional<QList<Approval>> approvals() const;
    bool setApprovals(const QList<Approval>& approvals);

private:
    mutable SqlDatabase db_;

    Q_DISABLE_COPY_MOVE(UpdateStorage)
};

#endif // ROUTER_STORAGE_UPDATE_STORAGE_H
