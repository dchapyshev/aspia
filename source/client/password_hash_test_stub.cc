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

#include "base/crypto/password_hash.h"

#include "base/crypto/generic_hash.h"
#include "base/crypto/secure_string.h"

//--------------------------------------------------------------------------------------------------
// static
// The linker takes this definition instead of the one from aspia_base, because the client tests
// spent most of their time in Argon2. The real one is checked by aspia_base_tests.
QByteArray PasswordHash::hash(Type /* type */, const SecureString& password, const QByteArray& salt)
{
    GenericHash hash(GenericHash::SHA256);
    hash.addData(salt);
    hash.addData(password.toUtf8());
    return hash.result();
}
