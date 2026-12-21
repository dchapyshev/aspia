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

#ifndef COMMON_GUI_APPLICATION_H
#define COMMON_GUI_APPLICATION_H

#include <QApplication>
#include <QHash>
#include <QList>
#include <QPalette>
#include <QProxyStyle>
#include <QStringList>

#include <utility>

#include "base/scoped_qpointer.h"
#include "base/threading/worker.h"

class QLocalServer;
class QLockFile;
class QTranslator;

#if defined(Q_OS_WINDOWS)
class MessageWindow;
#endif // defined(Q_OS_WINDOWS)

class GuiApplication : public QApplication
{
    Q_OBJECT

public:
    GuiApplication(int& argc, char* argv[]);
    virtual ~GuiApplication() override;

    int exec();

    static GuiApplication* instance();

    template <typename T>
    static T* findWorker()
    {
        GuiApplication* application = instance();
        if (!application || !application->worker_manager_)
            return nullptr;

        return application->worker_manager_->find<T>();
    }

    qint64 addWorker(std::unique_ptr<Worker> worker);

    bool isRunning();

    void setInstanceKey(const QString& key);
    bool hasInstance(const QString& key) const;

    using Locale = std::pair<QString, QString>;
    using LocaleList = QList<Locale>;

    LocaleList localeList() const;
    QString locale() const { return locale_; }
    void setLocale(const QString& locale);
    QString resolveLocale(const QString& locale) const;

    QStringList availableThemes() const;
    void setTheme(const QString& theme_id);
    static QString themeName(const QString& theme_id);

    static QByteArray svgByteArray(const QString& svg_file_path);
    static QPixmap svgPixmap(const QString& svg_file_path, const QSize& size = QSize(24, 24));
    static QIcon svgIcon(const QString& svg_file_path, const QSize& size = QSize(24, 24));
    static QImage svgImage(const QString& svg_file_path, const QSize& size);

public slots:
    void sendMessage(const QByteArray& message);

signals:
    void sig_messageReceived(const QByteArray& message);
    void sig_themeChanged();
    void sig_sessionEvent(quint32 event, quint32 session_id);
    void sig_powerEvent(quint32 event);

protected:
    // QApplication implementation.
    bool event(QEvent* event) override;

private slots:
    void onNewConnection();

private:
    void removeTranslators();
    QStyle* createBaseStyle(bool is_dark);
    static QPalette createDarkPalette();

    QString instance_name_;
    QString lock_dir_path_;
    QString server_name_;

    std::unique_ptr<QLockFile> lock_file_;
    QLocalServer* server_ = nullptr;

    ScopedQPointer<WorkerManager> worker_manager_;

    QString locale_;
    QHash<QString, QStringList> locale_list_;
    QList<QTranslator*> translator_list_;

    bool is_native_style_ = false;
    int small_icon_size_ = 20;

#if defined(Q_OS_WINDOWS)
    std::unique_ptr<MessageWindow> message_window_;
#endif // defined(Q_OS_WINDOWS)

    Q_DISABLE_COPY_MOVE(GuiApplication)
};

#endif // COMMON_GUI_APPLICATION_H
