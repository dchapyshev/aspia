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

#ifndef CLIENT_STORAGE_MASTER_PASSWORD_H
#define CLIENT_STORAGE_MASTER_PASSWORD_H

class SecureByteArray;
class SecureString;

class MasterPassword
{
public:
    enum class Result
    {
        SUCCESS,
        INVALID_PASSWORD,
        UNREADABLE_RECORD,
        FAILED
    };

    static const int kMinPasswordLength = 6;
    static const int kSafePasswordLength = 8;

    static bool isSafePassword(const SecureString& password);
    static bool isSet();

    static Result unlock(const SecureString& password);

    // Recovers the unlock with a key derived earlier (e.g. unwrapped via biometric unlock),
    // verifying it against the stored verifier before activating the data cryptor.
    static bool unlockWithKey(const SecureByteArray& key);

    // Returns the active data cryptor key. Valid only after a successful unlock; used to wrap the
    // key for biometric unlock.
    static SecureByteArray currentKey();

    // Unlocks with the key remembered by setAutoUnlockEnabled(). A key that no longer fits the password
    // turns the automatic unlock off.
    static bool autoUnlock();
    static bool isAutoUnlockEnabled();

    // Remembers the active key for the current user of this computer, so the next start does not ask
    // for the password.
    static bool setAutoUnlockEnabled(bool enable);

    static Result setNew(const SecureString& new_password);

    // Sets the password of a database that has no encrypted records yet. The data cryptor is left
    // alone, so the database stays locked.
    static Result setNewLocked(const SecureString& new_password);

    static Result change(const SecureString& current_password, const SecureString& new_password);

private:
    MasterPassword() = delete;
    ~MasterPassword() = delete;
};

#endif // CLIENT_STORAGE_MASTER_PASSWORD_H
