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

#include "base/files/file_util.h"

#include <QTemporaryDir>

#include <gtest/gtest.h>

TEST(FileUtil, FileWithinTheLimitIsRead)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    const QString file_path = temp_dir.path() + "/file";
    ASSERT_TRUE(writeFile(file_path, QByteArray(16, 'a')));

    QByteArray buffer;
    EXPECT_TRUE(readFile(file_path, &buffer, 16));
    EXPECT_EQ(buffer, QByteArray(16, 'a'));

    std::string string_buffer;
    EXPECT_TRUE(readFile(file_path, &string_buffer, 16));
    EXPECT_EQ(string_buffer, std::string(16, 'a'));
}

TEST(FileUtil, FileOverTheLimitIsNotRead)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    const QString file_path = temp_dir.path() + "/file";
    ASSERT_TRUE(writeFile(file_path, QByteArray(17, 'a')));

    QByteArray buffer("old");
    EXPECT_FALSE(readFile(file_path, &buffer, 16));
    EXPECT_TRUE(buffer.isEmpty());

    std::string string_buffer("old");
    EXPECT_FALSE(readFile(file_path, &string_buffer, 16));
    EXPECT_TRUE(string_buffer.empty());
}

TEST(FileUtil, FileIsReadWithoutALimit)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    const QString file_path = temp_dir.path() + "/file";
    ASSERT_TRUE(writeFile(file_path, QByteArray(1024, 'a')));

    QByteArray buffer;
    EXPECT_TRUE(readFile(file_path, &buffer));
    EXPECT_EQ(buffer.size(), 1024);
}
