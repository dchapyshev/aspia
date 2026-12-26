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

#ifndef CLIENT_DESKTOP_TERMINAL_TERMINAL_WIDGET_H
#define CLIENT_DESKTOP_TERMINAL_TERMINAL_WIDGET_H

#include <QAbstractNativeEventFilter>
#include <QColor>
#include <QFont>
#include <QWidget>

#include <deque>
#include <vector>

#include "base/time_types.h"

// VTermScreenCellAttrs declares a bit-field named |small|. On Windows <rpcndr.h> (pulled in by COM
// headers elsewhere in the same moc translation unit) defines |small| as a macro, which breaks that
// declaration. Neutralize the macro around the vterm.h include.
#if defined(Q_OS_WINDOWS)
#pragma push_macro("small")
#undef small
#endif // defined(Q_OS_WINDOWS)
#include <vterm.h>
#if defined(Q_OS_WINDOWS)
#pragma pop_macro("small")
#endif // defined(Q_OS_WINDOWS)

class QMouseEvent;
class QPainter;
class QScrollBar;
class QShowEvent;
class QTimer;
class QWheelEvent;

// Terminal emulator widget. The terminal state machine is driven by libvterm and the visible screen
// is rendered with QPainter. Right after start it shows a local login prompt (user name and password
// entered directly in the terminal); the collected credentials are reported via sig_credentials. Once
// connected, keyboard input is reported via sig_input and the host shell output is fed via
// writeOutput().
class TerminalWidget final
    : public QWidget,
      public QAbstractNativeEventFilter
{
    Q_OBJECT

public:
    explicit TerminalWidget(QWidget* parent = nullptr);
    ~TerminalWidget() final;

    // Completes the login prompt with the given credentials as if they were typed in it.
    void login(const QString& user_name, const QString& password);

    // Turns the widget into a read-only view of output with a fixed grid, without the login prompt.
    void startView(int columns, int rows);

    bool hasLoginPrompt() const { return mode_ == Mode::LOGIN_USER || mode_ == Mode::LOGIN_PASSWORD; }
    bool loginPending() const { return mode_ == Mode::AUTHENTICATING; }
    void resetLogin();

    // New lines of |text| are sent as Enter.
    void sendText(const QString& text);

    // |key| is a Qt::Key of a key without text or a character.
    void sendKey(int key, Qt::KeyboardModifiers modifiers);

    QSize gridSize() const { return QSize(columns_, rows_); }
    QPoint cursorPosition() const { return QPoint(cursor_col_, cursor_row_); }

    // The last |history| lines of the scrollback followed by the lines of the screen.
    QStringList lines(int history) const;

public slots:
    void writeOutput(const QByteArray& data);
    void onResult(int result_code);

signals:
    void sig_credentials(const QString& user_name, const QString& password);
    void sig_input(const QByteArray& data);
    void sig_resize(int columns, int rows);

protected:
    // QWidget implementation.
    bool event(QEvent* event) final;
    void showEvent(QShowEvent* event) final;
    void paintEvent(QPaintEvent* event) final;
    void keyPressEvent(QKeyEvent* event) final;
    void resizeEvent(QResizeEvent* event) final;
    void focusInEvent(QFocusEvent* event) final;
    void focusOutEvent(QFocusEvent* event) final;
    void wheelEvent(QWheelEvent* event) final;
    void mousePressEvent(QMouseEvent* event) final;
    void mouseReleaseEvent(QMouseEvent* event) final;
    void mouseMoveEvent(QMouseEvent* event) final;
    void mouseDoubleClickEvent(QMouseEvent* event) final;
    bool focusNextPrevChild(bool next) final;

    // QAbstractNativeEventFilter implementation.
    bool nativeEventFilter(const QByteArray& event_type, void* message, qintptr* result) final;

private:
    enum class Mode
    {
        LOGIN_USER,
        LOGIN_PASSWORD,
        AUTHENTICATING,
        CONNECTED,
        VIEW
    };
    Q_ENUM(Mode)

    // A position in the combined (scrollback + live screen) line stream.
    struct Position
    {
        int line = 0;
        int column = 0;
    };

    void startLoginPrompt();
    void handleLoginKey(QKeyEvent* event);
    void finishLogin();
    void writeLocal(const QString& text);
    void flushInput();
    void drawCell(QPainter& painter, int column, int row, const VTermScreenCell& cell, bool selected) const;
    void updateScrollbar();
    void setScrollOffset(int offset);
    void finishResize();
    bool mouseReportingActive() const;
    void cellAt(const QPoint& position, int* row, int* column) const;
    Position positionAt(const QPoint& position) const;
    bool cellAtLine(int line, int column, VTermScreenCell* cell) const;
    bool isSelected(int line, int column) const;
    QString lineText(int line, int from, int to) const;
    QString selectedText() const;
    void selectWordAt(const Position& position);
    void selectLineAt(int line);
    void clearSelection();
    void copySelection();
    void paste();
    void showContextMenu(const QPoint& global_position);
    QColor toColor(const VTermColor& color, const QColor& fallback) const;

    // libvterm screen callbacks.
    static int onDamage(VTermRect rect, void* user);
    static int onMoveCursor(VTermPos pos, VTermPos old_pos, int visible, void* user);
    static int onSetTermProp(VTermProp prop, VTermValue* value, void* user);
    static int onBell(void* user);
    static int onPushLine(int cols, const VTermScreenCell* cells, void* user);
    static int onPopLine(int cols, VTermScreenCell* cells, void* user);
    static void onOutput(const char* bytes, size_t length, void* user);

    VTerm* vterm_ = nullptr;
    VTermScreen* screen_ = nullptr;

    QFont font_;
    int char_width_ = 0;
    int line_height_ = 0;
    int ascent_ = 0;

    int columns_ = 80;
    int rows_ = 24;
    bool resizing_ = false;
    bool in_size_move_ = false;
    QTimer* resize_timer_ = nullptr;

    int cursor_row_ = 0;
    int cursor_col_ = 0;
    bool cursor_visible_ = true;
    int cursor_shape_ = VTERM_PROP_CURSORSHAPE_BLOCK;
    bool cursor_blink_ = false;
    bool blink_visible_ = true;
    QTimer* blink_timer_ = nullptr;
    int mouse_mode_ = 0; // VTERM_PROP_MOUSE_NONE
    bool alt_screen_ = false;
    bool suppress_scrollback_ = false;
    bool bell_flash_ = false;
    QTimer* bell_timer_ = nullptr;

    Mode mode_ = Mode::LOGIN_USER;
    QString login_user_;
    QString login_password_;

    QByteArray pending_input_;

    std::deque<std::vector<VTermScreenCell>> scrollback_;
    int scroll_offset_ = 0;
    QScrollBar* scrollbar_ = nullptr;

    bool selecting_ = false;
    bool has_selection_ = false;
    Position selection_anchor_;
    Position selection_point_;
    TimePoint last_double_click_time_;

    QColor default_fg_;
    QColor default_bg_;
    QColor selection_fg_;
    QColor selection_bg_;

    Q_DISABLE_COPY_MOVE(TerminalWidget)
};

#endif // CLIENT_DESKTOP_TERMINAL_TERMINAL_WIDGET_H
