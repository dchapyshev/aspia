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

#ifndef CLIENT_ANDROID_UNLOCK_WIDGET_H
#define CLIENT_ANDROID_UNLOCK_WIDGET_H

#include <QWidget>

#include "client/storage/database.h"

class AppBar;
class Button;
class Card;
class IconButton;
class Label;
class LineEdit;

class UnlockWidget final : public QWidget
{
    Q_OBJECT

public:
    enum class BiometricPrompt
    {
        AUTOMATIC,
        ON_REQUEST
    };
    Q_ENUM(BiometricPrompt)

    explicit UnlockWidget(QWidget* parent);
    ~UnlockWidget() final;

    void lock(BiometricPrompt biometric_prompt);
    void setDatabaseChoiceEnabled(bool enabled);

    // Returns to the list from the creation or the renaming of a database. Returns false when there
    // is nothing to return from.
    bool goBack();

signals:
    void sig_unlocked();

protected:
    // QObject implementation.
    bool eventFilter(QObject* watched, QEvent* event) final;

    // QWidget implementation.
    void showEvent(QShowEvent* event) final;

private slots:
    void onAccept();
    void onCreate();
    void tryBiometricUnlock();

private:
    enum class Mode
    {
        UNLOCK,
        SET_PASSWORD,
        CREATE,
        RENAME
    };
    Q_ENUM(Mode)

    void adjustGeometry();
    void setMode(Mode mode);
    void reload();
    void showMenu(const QString& id, QWidget* anchor);
    void open(const QString& id);
    void remove(const QString& id);
    bool isNameAccepted(const QString& name, const QString& own_id);
    bool isPasswordAccepted();
    void unlock();
    void setPassword();
    void create();
    void rename();
    void finishUnlock();
    void showError(const QString& message);
    bool isBiometricAvailable() const;

    // Discards a broken or invalidated biometric enrollment and reports the reason to the user.
    void dropBiometric(const QString& message);

    AppBar* app_bar_ = nullptr;
    IconButton* button_create_ = nullptr;
    Label* label_text_ = nullptr;
    Card* card_database_ = nullptr;
    QWidget* list_database_ = nullptr;
    Label* label_error_ = nullptr;
    LineEdit* edit_name_ = nullptr;
    LineEdit* edit_password_ = nullptr;
    LineEdit* edit_confirm_ = nullptr;
    Button* button_biometric_ = nullptr;

    Mode mode_ = Mode::UNLOCK;
    QList<Database::Info> databases_;
    QString rename_id_;

    Q_DISABLE_COPY_MOVE(UnlockWidget)
};

#endif // CLIENT_ANDROID_UNLOCK_WIDGET_H
