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

#include <QFile>
#include <QRect>
#include <QSize>
#include <QString>
#include <QThread>
#include <QXmlStreamReader>

#include <gtest/gtest.h>
#include <libyuv/compare.h>
#include <libyuv/convert.h>
#include <libyuv/scale_argb.h>

#if defined(Q_OS_WINDOWS)
#include <qt_windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <timeapi.h>
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")
#else
#include <sys/resource.h>
#endif // defined(Q_OS_WINDOWS)

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "base/time_types.h"
#include "base/codec/video_decoder.h"
#include "base/codec/video_encoder.h"
#include "base/desktop/frame_aligned.h"
#include "proto/desktop_video.h"

namespace {

const proto::video::Encoding kEncoding = proto::video::ENCODING_AV1;

const QSize kScreenSize(1920, 1080);

// At this scale the screen is 3840x2160 and the display scale of Windows is 200 percent. The windows
// have the same positions, and their dimensions in pixels are 2 times larger.
const int kScale4k = 2;

const int kFrameRate = 24;
const int kFramesPerScenario = 240;

// One bandwidth inside each tier of VideoEncoderAom::setBandwidth().
const qint64 kBandwidths[] = { 256 * 1024, 768 * 1024, 1536 * 1024, 4096 * 1024 };

// The rate curve of a test has one point for each of these qualities of VideoEncoder::setQuality().
// The quantizer does not change at a quality. The frame rate is that of kCurveBandwidth.
const quint32 kCurveQualities[] = { 1, 3, 5, 7, 9 };
const qint64 kCurveBandwidth = 4096 * 1024;

// This environment variable gives the XML report of GoogleTest that is the reference.
const char kReferenceVariable[] = "ASPIA_BENCHMARK_REFERENCE";

const int kTitleHeight = 32;
const int kTextMargin = 8;
const int kCellWidth = 9;
const int kCellHeight = 18;
const int kGlyphCount = 64;

// One pixel of an LCD has 3 subpixels in a row. A glyph also has 3 samples for each pixel in a
// column.
const int kSubpixels = 3;

// The default filter of FreeType for the subpixels of an LCD (default_weights in ftlcdfil.c).
const int kLcdFilter[] = { 0x08, 0x4D, 0x56, 0x4D, 0x08 };

// A stem of a glyph is one pixel wide.
const double kStrokeHalfWidth = 0.5;

// The lines are as in the source files of this project. Empty lines are 17 percent of all lines.
// Lines with one character are 18 percent. Comments are 14 percent of the other lines, and the
// median of these lines is 41 characters.
const int kEmptyLinePercent = 17;
const int kOneGlyphLinePercent = 18;
const int kCommentLinePercent = 14;
const int kIndentColumns = 4;
const int kIndentLevels[] = { 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 4 };
const int kMinLineColumns = 8;
const int kLineColumnsRange = 46;
const int kMaxWordColumns = 12;
const quint32 kDragWindowSeed = 5;
const quint32 kDialogSeed = 7;
const quint32 kDocumentSeed = 9;

// ScreenWorker does not capture while the channel holds this part of the bandwidth.
const double kBacklogBudget = 0.25;

// The default of Windows for one notch of the mouse wheel.
const int kWheelScrollLines = 3;

// Chromium scrolls 100 pixels for 3 lines (ui/events/blink/web_input_event_builders_win.cc).
const int kBrowserNotchPixels = 100;

// The animation of a wheel scroll in Chromium (cc/animation/scroll_offset_animation_curve.cc). The
// duration is in frames of 60 Hz and decreases while the distance increases.
const double kBezierX1 = 0.42;
const double kBezierX2 = 0.58;
const double kMinAnimationFrames = 6.0;
const double kMaxAnimationFrames = 12.0;
const double kAnimationRampStartPixels = 120.0;
const double kAnimationRampEndPixels = 480.0;
const double kDisplayFrameMs = 1000.0 / 60.0;

// The default settings of Windows for the caret and for a key that the user holds. The sources are
// GetCaretBlinkTime(), SPI_GETCARETWIDTH and SPI_GETKEYBOARDSPEED.
const int kCaretBlinkMs = 530;
const int kCaretWidth = 1;
const int kKeyRepeatMs = 33;

// The table of numbers has the squares of the integers from kTableFirstNumber. Each square has 11
// digits, and its width with the space is kTableNumberColumns characters.
const int kTableFirstNumber = 100000;
const int kTableNumberColumns = 12;

// The numbers in one row of the table that scrolls horizontally.
const int kTableRowNumbers = 200;

// The time of a video is in these parts of a second. A frame of a video with 24, 25, 30 or 60
// frames in a second starts at a full number of these parts.
const int kVideoTimeUnits = 600;

// The video is a sequence of shots. Each shot shows a picture of |kVideoPictureSize| pixels, which
// must be a power of 2. The camera moves across the picture, and shapes move in front of the
// picture.
const int kVideoPictureSize = 1024;
const int kVideoShotUnits = kVideoTimeUnits * 5 / 2;
const quint32 kVideoSeed = 21;

// The shapes that move: their number and the limits of their radius in pixels. The limits of the
// speed are in pixels in one second. The dimensions change this number of percent. The noise of
// the camera adds or subtracts one level in one pixel of |kVideoNoiseDivisor|. With these numbers
// the difference between two frames is near that of a video from a camera in the hand of an
// operator.
const int kVideoShapes = 3;
const int kMinVideoShapeRadius = 40;
const int kMaxVideoShapeRadius = 110;
const int kMaxVideoShapeSpeedX = 90;
const int kMaxVideoShapeSpeedY = 40;
const int kVideoShapeScalePercent = 8;
const int kVideoNoiseDivisor = 3;

// The angle of the turn of the camera in the hand of the operator, in parts of 1000 of a radian. A
// shape turns not more than |kMaxVideoShapeTurn| degrees in one second.
const int kVideoRollAngle = 16;
const int kMaxVideoShapeTurn = 40;

// The disks of a picture. A disk with a radius 2 times larger occurs 8 times less frequently. With
// these numbers the sharpness, the contrast and the spectrum of a picture are near those of a
// video from a camera.
const int kVideoDiskCount = 20000;
const double kMinVideoDiskRadius = 3.0;
const double kMaxVideoDiskRadius = 400.0;

// The video that fills the screen. Its objects are kFullVideoScale times larger than the objects of
// the video in the window. In a pan the camera moves kVideoPan pixels in one second. libaom finds a
// scroll, not a video, if the picture moves along only one axis.
const QSize kFullVideoSize(1920, 1080);
const int kFullVideoScale = 2;
const QPoint kVideoPan(950, 530);

// An activity of the user starts at |kActivityStartMs| and continues for |kActivityMs|. Then the
// encoder has |kSettleMs| for the top-off.
const int kActivityStartMs = 100;
const int kActivityMs = 4000;
const int kSettleMs = 3000;

// The user goes through all the windows this number of times. While the user does not see a window,
// this percent of its lines changes.
const int kWindowVisits = 3;
const int kChangedLinePercent = 5;

const quint32 kDesktopColor = 0xFF2D5A88;
const quint32 kTaskbarColor = 0xFF1E1E1E;
const quint32 kTitleColor = 0xFFDDDDDD;
const quint32 kWindowColor = 0xFFFFFFFF;

// The colors of the default light theme of VS Code (light_vs.json, light_plus.json and
// light_modern.json in theme-defaults). A type of word that is more frequent in a source file has
// more entries in the table.
const quint32 kTextColor = 0xFF3B3B3B;
const quint32 kVariableColor = 0xFF001080;
const quint32 kFunctionColor = 0xFF795E26;
const quint32 kTypeColor = 0xFF267F99;
const quint32 kKeywordColor = 0xFF0000FF;
const quint32 kControlColor = 0xFFAF00DB;
const quint32 kStringColor = 0xFFA31515;
const quint32 kNumberColor = 0xFF098658;
const quint32 kCommentColor = 0xFF008000;
const quint32 kWordColors[] =
{
    kVariableColor, kVariableColor, kVariableColor, kVariableColor, kVariableColor, kVariableColor,
    kVariableColor, kTextColor, kTextColor, kTextColor, kTextColor, kFunctionColor, kFunctionColor,
    kTypeColor, kTypeColor, kKeywordColor, kKeywordColor, kControlColor, kStringColor, kNumberColor
};

const QRect kTaskbarRect(0, 1040, 1920, 40);
const QRect kEditorRect(60, 40, 1100, 960);
const QRect kDialogRect(260, 240, 700, 500);
const QRect kDragArea(1200, 40, 700, 540);
const QSize kDragWindowSize(360, 240);
const QRect kVideoRect(1240, 620, 640, 360);
const QPoint kVideoWindowPos(1240, 588);
const QPoint kVideoWindowTarget(100, 60);
const QRect kMaximizedRect(0, 0, 1920, 1040);

// Generator with a fixed seed, so every run encodes exactly the same frames.
class PseudoRandom
{
public:
    explicit PseudoRandom(quint32 seed)
        : state_(seed)
    {
        // Nothing
    }

    quint32 next()
    {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_;
    }

    int range(int min, int max)
    {
        return min + static_cast<int>(next() % static_cast<quint32>(max - min + 1));
    }

private:
    quint32 state_;
};

struct WindowStep
{
    quint32 window_seed;
    int edit_count;
    bool has_dialog;

    bool operator==(const WindowStep& other) const = default;
};

// Synthetic desktop with a text editor, a window that is dragged around and a video player.
class Screen
{
public:
    explicit Screen(int scale);

    Frame* frame() const { return frame_.get(); }
    int scale() const { return scale_; }

    void typeChar();
    bool showCaret(bool is_shown);
    void scrollEditor();
    bool scrollEditorTo(int offset);
    void switchEditorPage();
    void dragWindow();
    bool moveDragWindowTo(const QPoint& pos);
    void playVideo();
    bool showVideoFrame(int index, int frame_rate);
    bool showFullVideoFrame(int index, int frame_rate, const QPoint& pan);
    bool showVideoWindow(const QPoint& pos, int index, int frame_rate);
    void showWindow(const WindowStep& step);
    void showDocument(int document, int offset, int visit, bool has_dialog);
    bool showTablePage(int page);
    bool scrollTableTo(int offset);

private:
    quint32* pixels(int x, int y) const;
    void fillRect(const QRect& rect, quint32 color);
    void createGlyph(int index, PseudoRandom* random);
    void drawGlyph(const QPoint& pos, int index, quint32 color = kTextColor);
    void drawTextLine(const QRect& rect, PseudoRandom* random);
    void drawDocument(int document, int offset, int visit);
    void drawWindow(const QRect& rect, quint32 seed);
    void drawNumber(const QPoint& pos, int number);
    void drawVideo();
    void drawVideoFrame(Frame* frame, const QRect& rect, int scale, const QPoint& pan);

    const int scale_;
    const int cell_width_;
    const int cell_height_;
    std::unique_ptr<Frame> frame_;
    QRect clip_;
    PseudoRandom random_;

    // The part of each subpixel that the glyph covers.
    quint8 glyphs_[kGlyphCount][kCellHeight * kScale4k][kCellWidth * kScale4k][kSubpixels];
    int type_line_ = 0;
    int type_column_ = 0;
    int type_word_left_ = 0;
    bool is_caret_shown_ = false;
    int scroll_offset_ = -1;
    QRect drag_rect_;
    QPoint drag_step_;
    int video_position_ = 0;
    bool is_full_video_ = false;
    std::unique_ptr<Frame> full_video_;
    std::unique_ptr<Frame> background_;
    QRect video_window_;
    int table_page_ = -1;
    int table_offset_ = -1;

    Q_DISABLE_COPY_MOVE(Screen)
};

struct Scenario
{
    const char* name;
    void (Screen::*step)();
};

const Scenario kScenarios[] =
{
    { "typing", &Screen::typeChar },
    { "scrolling", &Screen::scrollEditor },
    { "page_switch", &Screen::switchEditorPage },
    { "window_drag", &Screen::dragWindow },
    { "video", &Screen::playVideo }
};

struct CpuUsage
{
    MicroSeconds user_time { 0 };
    MicroSeconds kernel_time { 0 };
    quint64 cycles = 0;

    CpuUsage operator-(const CpuUsage& other) const
    {
        return { user_time - other.user_time, kernel_time - other.kernel_time, cycles - other.cycles };
    }

    CpuUsage& operator+=(const CpuUsage& other)
    {
        user_time += other.user_time;
        kernel_time += other.kernel_time;
        cycles += other.cycles;
        return *this;
    }
};

struct RunResult
{
    const char* scenario = nullptr;
    size_t key_frame_bytes = 0;
    MicroSeconds key_frame_time { 0 };
    CpuUsage key_frame_cpu;
    size_t delta_bytes = 0;
    std::vector<MicroSeconds> delta_times;
    CpuUsage delta_cpu;
    std::vector<double> psnr;
};

struct Totals
{
    double bytes = 0;
    double time_ms = 0;
    double cpu_ms = 0;
    double cycles = 0;
    double psnr = 0;

    Totals& operator+=(const Totals& other)
    {
        bytes += other.bytes;
        time_ms += other.time_ms;
        cpu_ms += other.cpu_ms;
        cycles += other.cycles;
        psnr += other.psnr;
        return *this;
    }
};

struct SessionStartResult
{
    size_t first_key_frame_bytes = 0;
    double first_key_frame_psnr = 0;
    size_t second_key_frame_bytes = 0;
    double second_key_frame_psnr = 0;
    size_t second_after_key_frame_bytes = 0;
    double typed_frame_psnr = 0;
    double last_frame_psnr = 0;
    size_t pause_bytes = 0;
    size_t bytes = 0;
};

// A group of |notches| of the mouse wheel with |notch_ms| between them. The next group starts
// |gap_ms| after the last notch.
struct WheelPattern
{
    const char* name;
    int notches;
    int notch_ms;
    int gap_ms;
};

// Position of a page that the mouse wheel scrolls. Without |smooth| one notch moves the page
// immediately, as a text editor does. With |smooth| the page moves as a page in Chromium.
class ScrollModel
{
public:
    explicit ScrollModel(bool smooth)
        : smooth_(smooth)
    {
        // Nothing
    }

    void addNotch(double time_ms, int scale);
    int position(double time_ms) const;
    bool isMoving(double time_ms) const { return time_ms < start_ms_ + duration_ms_; }

private:
    double value(double time_ms) const;
    double velocity(double time_ms) const;

    bool smooth_;
    double initial_ = 0;
    double target_ = 0;
    double start_ms_ = 0;
    double duration_ms_ = 0;

    // The slope of the curve at its start. A new notch keeps the velocity of the page.
    double slope_ = 0;
};

// An activity of the user. The frame rate of the capture does not change the activity.
class Activity
{
public:
    virtual ~Activity() = default;

    // Changes |screen| to its condition at |time_ms|. Gives true if the picture changed.
    virtual bool update(Screen* screen, int time_ms) = 0;

    virtual int durationMs() const { return kActivityMs; }

    // Gives true if the picture does not change after |time_ms|.
    virtual bool isFinished(int time_ms) const { return time_ms >= kActivityStartMs + durationMs(); }
};

// The mouse wheel scrolls the editor, or the window that |scroll_to| scrolls.
class ScrollActivity final : public Activity
{
public:
    using ScrollTo = bool (Screen::*)(int offset);

    ScrollActivity(bool smooth, const WheelPattern& pattern, ScrollTo scroll_to = &Screen::scrollEditorTo);

    bool update(Screen* screen, int time_ms) final;
    bool isFinished(int time_ms) const final;

private:
    const ScrollTo scroll_to_;
    ScrollModel model_;
    std::vector<double> notches_;
    size_t next_notch_ = 0;
};

// The user types a character each |key_ms|. The caret blinks while the user does not type. If
// |key_ms| is 0, there is only the caret.
class TypingActivity final : public Activity
{
public:
    explicit TypingActivity(int key_ms)
        : key_ms_(key_ms)
    {
        // Nothing
    }

    bool update(Screen* screen, int time_ms) final;

private:
    const int key_ms_;
    int next_key_ms_ = kActivityStartMs;
    int last_key_ms_ = 0;
};

// The user moves a window between two points and back. One move continues for |move_ms|, then the
// window does not move for |pause_ms|.
class DragActivity final : public Activity
{
public:
    DragActivity(int move_ms, int pause_ms)
        : move_ms_(move_ms),
          pause_ms_(pause_ms)
    {
        // Nothing
    }

    bool update(Screen* screen, int time_ms) final;

private:
    const int move_ms_;
    const int pause_ms_;
};

// A player shows a video that has |frame_rate| frames in a second.
class VideoActivity final : public Activity
{
public:
    explicit VideoActivity(int frame_rate)
        : frame_rate_(frame_rate)
    {
        // Nothing
    }

    bool update(Screen* screen, int time_ms) final;

private:
    const int frame_rate_;
};

// A player fills the screen with a video that has |frame_rate| frames in a second.
class FullVideoActivity final : public Activity
{
public:
    FullVideoActivity(int frame_rate, const QPoint& pan)
        : frame_rate_(frame_rate),
          pan_(pan)
    {
        // Nothing
    }

    bool update(Screen* screen, int time_ms) final;

private:
    const int frame_rate_;
    const QPoint pan_;
};

// The user moves the window of a player as DragActivity does. The video does not stop.
class VideoDragActivity final : public Activity
{
public:
    VideoDragActivity(int move_ms, int pause_ms)
        : move_ms_(move_ms),
          pause_ms_(pause_ms)
    {
        // Nothing
    }

    bool update(Screen* screen, int time_ms) final;

private:
    const int move_ms_;
    const int pause_ms_;
};

// The user holds a key that shows the subsequent page of a table of numbers.
class PageDownActivity final : public Activity
{
public:
    bool update(Screen* screen, int time_ms) final;
};

struct WheelNotch
{
    int time_ms;
    int direction;
};

// What the user does in one window. A dialog is open from |dialog_from_ms| to |dialog_to_ms|.
struct WindowHabit
{
    const char* name;
    int visit_ms;
    bool smooth;
    std::vector<WheelNotch> notches;
    int dialog_from_ms;
    int dialog_to_ms;
};

// The user goes through |windows| windows and then starts again with the first one. Each window has
// the scroll position that the user left.
class WindowCycleActivity final : public Activity
{
public:
    WindowCycleActivity(int windows, const WindowHabit& habit)
        : habit_(habit),
          offsets_(static_cast<size_t>(windows), 0)
    {
        // Nothing
    }

    int durationMs() const final { return static_cast<int>(offsets_.size()) * kWindowVisits * habit_.visit_ms; }
    bool update(Screen* screen, int time_ms) final;

private:
    const WindowHabit& habit_;
    std::vector<int> offsets_;
    int step_ = -1;
    int start_offset_ = 0;
    size_t next_notch_ = 0;
    ScrollModel model_ { true };
    bool has_dialog_ = false;
};

struct ActivityResult
{
    double duration_ms = 0;
    int changed_frames = 0;
    int top_off_frames = 0;
    int skipped_ticks = 0;
    double bytes = 0;
    double encode_ms = 0;
    double max_encode_ms = 0;
    CpuUsage cpu;
    double changed_psnr = 0;
    double min_changed_psnr = 100;
    double sharp_ms = 0;
    double last_psnr = 0;
};

struct WindowSwitchResult
{
    int count = 0;
    double first_frame_bytes = 0;
    double first_frame_psnr = 0;
    double first_frame_ms = 0;
    double sharp_ms = 0;
    double bytes = 0;
    double cycles = 0;
    double all_steps_bytes = 0;
};

struct RatePoint
{
    double bytes;
    double psnr;
};

using RateCurve = std::vector<RatePoint>;

//--------------------------------------------------------------------------------------------------
QRect scaledRect(const QRect& rect, int scale)
{
    return QRect(rect.topLeft() * scale, rect.size() * scale);
}

//--------------------------------------------------------------------------------------------------
QRect textArea(const QRect& window, int scale)
{
    const int margin = kTextMargin * scale;
    const int cell_height = kCellHeight * scale;
    const QRect body = window.adjusted(margin, kTitleHeight * scale + margin, -margin, -margin);
    return QRect(body.left(), body.top(), body.width(), body.height() / cell_height * cell_height);
}

//--------------------------------------------------------------------------------------------------
Screen::Screen(int scale)
    : scale_(scale),
      cell_width_(kCellWidth * scale),
      cell_height_(kCellHeight * scale),
      frame_(FrameAligned::create(kScreenSize * scale, 32)),
      clip_(QPoint(0, 0), kScreenSize * scale),
      random_(1),
      drag_rect_(scaledRect(QRect(kDragArea.topLeft() + QPoint(20, 20), kDragWindowSize), scale)),
      drag_step_(QPoint(14, 9) * scale)
{
    PseudoRandom glyph_random(2);
    for (int i = 0; i < kGlyphCount; ++i)
        createGlyph(i, &glyph_random);

    fillRect(QRect(QPoint(0, 0), frame_->size()), kDesktopColor);
    fillRect(scaledRect(kTaskbarRect, scale_), kTaskbarColor);
    drawWindow(scaledRect(kEditorRect, scale_), 4);
    drawWindow(drag_rect_, kDragWindowSeed);
    drawWindow(scaledRect(kVideoRect.adjusted(0, -kTitleHeight, 0, 0), scale_), 6);
    drawVideo();

    type_line_ = textArea(scaledRect(kEditorRect, scale_), scale_).height() / cell_height_ / 2;
    *frame_->updatedRegion() += QRect(QPoint(0, 0), frame_->size());
}

//--------------------------------------------------------------------------------------------------
void Screen::typeChar()
{
    showCaret(false);

    const QRect text_area = textArea(scaledRect(kEditorRect, scale_), scale_);
    const int top = text_area.top() + type_line_ * cell_height_;

    if (type_column_ == 0)
    {
        const QRect line_rect(text_area.left(), top, text_area.width(), cell_height_);
        fillRect(line_rect, kWindowColor);
        *frame_->updatedRegion() += line_rect;
    }

    const QPoint pos(text_area.left() + type_column_ * cell_width_, top);
    if (type_word_left_ == 0)
    {
        type_word_left_ = random_.range(2, 9);
    }
    else
    {
        --type_word_left_;
        drawGlyph(pos, random_.range(0, kGlyphCount - 1));
    }

    *frame_->updatedRegion() += QRect(pos, QSize(cell_width_, cell_height_));

    if (++type_column_ == text_area.width() / cell_width_)
    {
        type_column_ = 0;
        type_line_ = (type_line_ + 1) % (text_area.height() / cell_height_);
    }
}

//--------------------------------------------------------------------------------------------------
// Shows or hides the caret at the position of the next character. Gives false if the caret is in
// this condition.
bool Screen::showCaret(bool is_shown)
{
    if (is_shown == is_caret_shown_)
        return false;

    is_caret_shown_ = is_shown;

    const QRect text_area = textArea(scaledRect(kEditorRect, scale_), scale_);
    const QRect caret(text_area.left() + type_column_ * cell_width_, text_area.top() + type_line_ * cell_height_,
                      kCaretWidth * scale_, cell_height_);

    fillRect(caret, is_shown ? kTextColor : kWindowColor);
    *frame_->updatedRegion() += caret;
    return true;
}

//--------------------------------------------------------------------------------------------------
void Screen::scrollEditor()
{
    const QRect text_area = textArea(scaledRect(kEditorRect, scale_), scale_);
    const size_t row_size = static_cast<size_t>(text_area.width()) * sizeof(quint32);

    for (int y = text_area.top(); y + cell_height_ <= text_area.bottom(); ++y)
        memcpy(pixels(text_area.left(), y), pixels(text_area.left(), y + cell_height_), row_size);

    drawTextLine(QRect(text_area.left(), text_area.bottom() + 1 - cell_height_, text_area.width(), cell_height_),
                 &random_);
    *frame_->updatedRegion() += text_area;
}

//--------------------------------------------------------------------------------------------------
// Shows the document of the editor from the pixel row |offset|. A line of the document depends only
// on its number. Gives false if the editor shows this position.
bool Screen::scrollEditorTo(int offset)
{
    if (offset == scroll_offset_)
        return false;

    scroll_offset_ = offset;

    drawDocument(0, offset, 0);

    // The capturer gives the full area of the window that scrolls.
    *frame_->updatedRegion() += textArea(scaledRect(kEditorRect, scale_), scale_);
    return true;
}

//--------------------------------------------------------------------------------------------------
void Screen::switchEditorPage()
{
    const QRect text_area = textArea(scaledRect(kEditorRect, scale_), scale_);

    for (int top = text_area.top(); top < text_area.bottom(); top += cell_height_)
        drawTextLine(QRect(text_area.left(), top, text_area.width(), cell_height_), &random_);

    *frame_->updatedRegion() += text_area;
}

//--------------------------------------------------------------------------------------------------
void Screen::dragWindow()
{
    const QRect drag_area = scaledRect(kDragArea, scale_);
    const QRect old_rect = drag_rect_;
    const QRect next_rect = old_rect.translated(drag_step_);

    if (next_rect.left() < drag_area.left() || next_rect.right() > drag_area.right())
        drag_step_.setX(-drag_step_.x());
    if (next_rect.top() < drag_area.top() || next_rect.bottom() > drag_area.bottom())
        drag_step_.setY(-drag_step_.y());

    drag_rect_ = old_rect.translated(drag_step_);

    fillRect(old_rect, kDesktopColor);
    drawWindow(drag_rect_, kDragWindowSeed);

    *frame_->updatedRegion() += old_rect;
    *frame_->updatedRegion() += drag_rect_;
}

//--------------------------------------------------------------------------------------------------
// Gives false if the window is at |pos|.
bool Screen::moveDragWindowTo(const QPoint& pos)
{
    if (pos == drag_rect_.topLeft())
        return false;

    const QRect old_rect = drag_rect_;
    drag_rect_.moveTo(pos);

    fillRect(old_rect, kDesktopColor);
    drawWindow(drag_rect_, kDragWindowSeed);

    *frame_->updatedRegion() += old_rect;
    *frame_->updatedRegion() += drag_rect_;
    return true;
}

//--------------------------------------------------------------------------------------------------
void Screen::playVideo()
{
    video_position_ += kVideoTimeUnits / kFrameRate;
    drawVideo();
    *frame_->updatedRegion() += scaledRect(kVideoRect, scale_);
}

//--------------------------------------------------------------------------------------------------
// Shows the frame |index| of a video that has |frame_rate| frames in a second. Gives false if the
// player shows this frame.
bool Screen::showVideoFrame(int index, int frame_rate)
{
    const int position = index * kVideoTimeUnits / frame_rate;
    if (position == video_position_)
        return false;

    video_position_ = position;
    drawVideo();
    *frame_->updatedRegion() += scaledRect(kVideoRect, scale_);
    return true;
}

//--------------------------------------------------------------------------------------------------
// Fills the screen with the frame |index| of a video. Gives false if the player shows this frame.
bool Screen::showFullVideoFrame(int index, int frame_rate, const QPoint& pan)
{
    const int position = index * kVideoTimeUnits / frame_rate;
    if (is_full_video_ && position == video_position_)
        return false;

    is_full_video_ = true;
    video_position_ = position;

    const QRect video_rect(QPoint(0, 0), kFullVideoSize);

    if (frame_->size() == kFullVideoSize)
    {
        drawVideoFrame(frame_.get(), video_rect, kFullVideoScale, pan);
    }
    else
    {
        if (!full_video_)
            full_video_ = FrameAligned::create(kFullVideoSize, 32);

        drawVideoFrame(full_video_.get(), video_rect, kFullVideoScale, pan);
        libyuv::ARGBScale(full_video_->frameData(), full_video_->stride(),
                          kFullVideoSize.width(), kFullVideoSize.height(),
                          frame_->frameData(), frame_->stride(),
                          frame_->size().width(), frame_->size().height(),
                          libyuv::kFilterBilinear);
    }

    *frame_->updatedRegion() += QRect(QPoint(0, 0), frame_->size());
    return true;
}

//--------------------------------------------------------------------------------------------------
// Shows the window of the player at |pos| with the frame |index| of the video. Gives false if
// nothing changed.
bool Screen::showVideoWindow(const QPoint& pos, int index, int frame_rate)
{
    const int title_height = kTitleHeight * scale_;
    const size_t row_size = static_cast<size_t>(frame_->size().width()) * sizeof(quint32);

    if (!background_)
    {
        video_window_ = scaledRect(kVideoRect.adjusted(0, -kTitleHeight, 0, 0), scale_);
        fillRect(video_window_, kDesktopColor);

        background_ = FrameAligned::create(frame_->size(), 32);
        for (int y = 0; y < frame_->size().height(); ++y)
            memcpy(background_->frameDataAtPos(0, y), pixels(0, y), row_size);

        video_position_ = -1;
    }

    const int position = index * kVideoTimeUnits / frame_rate;
    const QRect old_window = video_window_;
    if (pos == old_window.topLeft() && position == video_position_)
        return false;

    video_position_ = position;
    video_window_.moveTo(pos);

    const QRect video_rect = video_window_.adjusted(0, title_height, 0, 0);

    if (video_window_ != old_window)
    {
        for (int y = old_window.top(); y <= old_window.bottom(); ++y)
        {
            memcpy(pixels(old_window.left(), y), background_->frameDataAtPos(old_window.left(), y),
                   static_cast<size_t>(old_window.width()) * sizeof(quint32));
        }

        *frame_->updatedRegion() += old_window;
        *frame_->updatedRegion() += video_window_;
    }

    fillRect(QRect(video_window_.left(), video_window_.top(), video_window_.width(), title_height), kTitleColor);
    drawVideoFrame(frame_.get(), video_rect, scale_, QPoint());
    *frame_->updatedRegion() += video_rect;
    return true;
}

//--------------------------------------------------------------------------------------------------
void Screen::showWindow(const WindowStep& step)
{
    drawWindow(scaledRect(kEditorRect, scale_), step.window_seed);

    const QPoint text_pos = textArea(scaledRect(kEditorRect, scale_), scale_).topLeft();
    for (int i = 0; i < step.edit_count; ++i)
        drawGlyph(text_pos + QPoint(i * cell_width_, i * cell_height_), i % kGlyphCount);

    if (step.has_dialog)
        drawWindow(scaledRect(kDialogRect, scale_), kDialogSeed);

    *frame_->updatedRegion() += scaledRect(kEditorRect, scale_);
}

//--------------------------------------------------------------------------------------------------
// Shows the window with the number |document| from the pixel row |offset|.
void Screen::showDocument(int document, int offset, int visit, bool has_dialog)
{
    drawDocument(document, offset, visit);

    if (has_dialog)
        drawWindow(scaledRect(kDialogRect, scale_), kDialogSeed);

    *frame_->updatedRegion() += scaledRect(kEditorRect, scale_);
}

//--------------------------------------------------------------------------------------------------
// Gives false if the window shows this page.
bool Screen::showTablePage(int page)
{
    if (page == table_page_)
        return false;

    table_page_ = page;

    const QRect window = scaledRect(kMaximizedRect, scale_);
    const QRect text_area = textArea(window, scale_);
    const int title_height = kTitleHeight * scale_;
    const int rows = text_area.height() / cell_height_;
    const int numbers_in_row = text_area.width() / cell_width_ / kTableNumberColumns;

    fillRect(QRect(window.left(), window.top(), window.width(), title_height), kTitleColor);
    fillRect(window.adjusted(0, title_height, 0, 0), kWindowColor);

    for (int row = 0; row < rows; ++row)
    {
        for (int i = 0; i < numbers_in_row; ++i)
        {
            drawNumber(QPoint(text_area.left() + i * kTableNumberColumns * cell_width_,
                              text_area.top() + row * cell_height_),
                       kTableFirstNumber + (page * rows + row) * numbers_in_row + i);
        }
    }

    *frame_->updatedRegion() += text_area;
    return true;
}

//--------------------------------------------------------------------------------------------------
// Shows a wide table of numbers from the pixel column |offset|. Gives false if the window shows it.
bool Screen::scrollTableTo(int offset)
{
    if (offset == table_offset_)
        return false;

    const QRect window = scaledRect(kMaximizedRect, scale_);
    const QRect text_area = textArea(window, scale_);
    const int title_height = kTitleHeight * scale_;
    const int number_width = kTableNumberColumns * cell_width_;

    if (table_offset_ < 0)
    {
        fillRect(QRect(window.left(), window.top(), window.width(), title_height), kTitleColor);
        fillRect(window.adjusted(0, title_height, 0, 0), kWindowColor);
        *frame_->updatedRegion() += window;
    }

    table_offset_ = offset;
    clip_ = text_area;
    fillRect(text_area, kWindowColor);

    for (int row = 0; row < text_area.height() / cell_height_; ++row)
    {
        for (int i = offset / number_width; i * number_width - offset < text_area.width(); ++i)
        {
            drawNumber(QPoint(text_area.left() + i * number_width - offset, text_area.top() + row * cell_height_),
                       kTableFirstNumber + row * kTableRowNumbers + i);
        }
    }

    clip_ = QRect(QPoint(0, 0), frame_->size());
    *frame_->updatedRegion() += text_area;
    return true;
}

//--------------------------------------------------------------------------------------------------
quint32* Screen::pixels(int x, int y) const
{
    return reinterpret_cast<quint32*>(frame_->frameDataAtPos(x, y));
}

//--------------------------------------------------------------------------------------------------
void Screen::fillRect(const QRect& rect, quint32 color)
{
    const QRect clipped = rect & clip_;

    for (int y = clipped.top(); y <= clipped.bottom(); ++y)
        std::fill_n(pixels(clipped.left(), y), clipped.width(), color);
}

//--------------------------------------------------------------------------------------------------
// Makes a glyph from strokes, as a font with antialiasing for an LCD draws a letter. The strokes
// are not the strokes of a real letter, but the stems, the bars and the edges are the same.
void Screen::createGlyph(int index, PseudoRandom* random)
{
    struct Stroke
    {
        double x1;
        double y1;
        double x2;
        double y2;
    };

    // The positions are in pixels of the cell at the scale 1.
    const double kLeft = 1.5;
    const double kCenter = 4.5;
    const double kRight = 7.5;

    // A horizontal stroke is in the middle of a pixel row, because the font does not have
    // antialiasing between the rows.
    const double kAscender = 3.5;
    const double kXHeight = 7.5;
    const double kMiddle = 10.5;
    const double kBaseline = 13.5;
    const double kDescender = 16.5;

    // Most glyphs are small letters. Some have an ascender or a descender, and some are capital
    // letters or digits.
    const int kind = random->range(0, 11);
    const double top = (kind >= 9) ? kAscender : kXHeight;
    const double left_top = (kind >= 6 && kind != 8) ? kAscender : kXHeight;
    const double right_bottom = (kind == 8) ? kDescender : kBaseline;

    const Stroke letter_strokes[] =
    {
        { kLeft, left_top, kLeft, kBaseline },
        { kRight, top, kRight, right_bottom },
        { kCenter, top, kCenter, kBaseline },
        { kLeft, top, kRight, top },
        { kLeft, kMiddle, kRight, kMiddle },
        { kLeft, kBaseline, kRight, kBaseline },
        { kLeft, top, kRight, kBaseline },
        { kRight, top, kLeft, kBaseline },
        { kLeft, top + 2.0, kCenter, top },
        { kCenter, top, kRight, top + 2.0 }
    };
    const Stroke punctuation_strokes[] =
    {
        { kCenter, kBaseline - 0.5, kCenter, kBaseline },
        { kCenter, kAscender, kCenter, kDescender },
        { kLeft, kMiddle, kRight, kMiddle },
        { kRight, kAscender, kLeft, kBaseline }
    };

    std::vector<Stroke> strokes;

    if (kind == 11)
    {
        strokes.emplace_back(punctuation_strokes[random->range(0, 3)]);
    }
    else
    {
        const int count = random->range(2, 4);

        for (int i = 0; i < count; ++i)
        {
            const int stroke = random->range(0, 8);
            strokes.emplace_back(letter_strokes[stroke]);

            // The two last strokes together are an arch.
            if (stroke == 8)
                strokes.emplace_back(letter_strokes[9]);
        }
    }

    const int sample_columns = cell_width_ * kSubpixels;
    std::vector<int> coverage(static_cast<size_t>(cell_height_ * sample_columns));

    for (int sample_row = 0; sample_row < cell_height_ * kSubpixels; ++sample_row)
    {
        for (int sample_column = 0; sample_column < sample_columns; ++sample_column)
        {
            const double x = (sample_column + 0.5) / (kSubpixels * scale_);
            const double y = (sample_row + 0.5) / (kSubpixels * scale_);

            for (const Stroke& stroke : strokes)
            {
                const double dx = stroke.x2 - stroke.x1;
                const double dy = stroke.y2 - stroke.y1;
                const double position =
                    std::clamp(((x - stroke.x1) * dx + (y - stroke.y1) * dy) / (dx * dx + dy * dy), 0.0, 1.0);

                if (std::hypot(x - stroke.x1 - position * dx, y - stroke.y1 - position * dy) <= kStrokeHalfWidth)
                {
                    ++coverage[static_cast<size_t>(sample_row / kSubpixels * sample_columns + sample_column)];
                    break;
                }
            }
        }
    }

    for (int row = 0; row < cell_height_; ++row)
    {
        for (int column = 0; column < sample_columns; ++column)
        {
            int sum = 0;

            for (int i = 0; i < static_cast<int>(std::size(kLcdFilter)); ++i)
            {
                const int source = column + i - static_cast<int>(std::size(kLcdFilter)) / 2;
                if (source >= 0 && source < sample_columns)
                    sum += kLcdFilter[i] * coverage[static_cast<size_t>(row * sample_columns + source)];
            }

            // The sum of the filter is 256, and the coverage is not more than |kSubpixels|.
            glyphs_[index][row][column / kSubpixels][column % kSubpixels] =
                static_cast<quint8>(sum * 255 / (256 * kSubpixels));
        }
    }
}

//--------------------------------------------------------------------------------------------------
void Screen::drawGlyph(const QPoint& pos, int index, quint32 color)
{
    fillRect(QRect(pos, QSize(cell_width_, cell_height_)), kWindowColor);

    for (int row = 0; row < cell_height_; ++row)
    {
        const int y = pos.y() + row;
        if (y < clip_.top() || y > clip_.bottom())
            continue;

        quint32* line = pixels(pos.x(), y);

        for (int column = 0; column < cell_width_; ++column)
        {
            const int x = pos.x() + column;
            if (x < clip_.left() || x > clip_.right())
                continue;

            // The subpixels of a pixel are red, green and blue from left to right.
            quint32 pixel = 0xFF000000;

            for (int i = 0; i < kSubpixels; ++i)
            {
                const int shift = 16 - 8 * i;
                const int from = static_cast<int>((kWindowColor >> shift) & 0xFF);
                const int to = static_cast<int>((color >> shift) & 0xFF);

                pixel |= static_cast<quint32>(from + (to - from) * glyphs_[index][row][column][i] / 255) << shift;
            }

            line[column] = pixel;
        }
    }
}

//--------------------------------------------------------------------------------------------------
// Draws a line of a source file: an indent and words of different colors.
void Screen::drawTextLine(const QRect& rect, PseudoRandom* random)
{
    fillRect(rect, kWindowColor);

    const int line_type = random->range(0, 99);
    if (line_type < kEmptyLinePercent)
        return;

    const int level = kIndentLevels[random->range(0, static_cast<int>(std::size(kIndentLevels)) - 1)];
    const int first_column = level * kIndentColumns;

    // A brace.
    if (line_type < kEmptyLinePercent + kOneGlyphLinePercent)
    {
        drawGlyph(QPoint(rect.left() + first_column * cell_width_, rect.top()), random->range(0, kGlyphCount - 1));
        return;
    }

    // A half of the lines is long.
    const int columns = kMinLineColumns + random->range(0, kLineColumnsRange) +
                        random->range(0, kLineColumnsRange) * random->range(0, 1);
    const int last_column = std::min(rect.width() / cell_width_, first_column + columns);
    const bool is_comment = random->range(0, 99) < kCommentLinePercent;

    quint32 color = kCommentColor;
    int word_left = 0;

    for (int column = first_column; column < last_column; ++column)
    {
        if (word_left == 0)
        {
            word_left = random->range(2, kMaxWordColumns);

            if (!is_comment)
                color = kWordColors[random->range(0, static_cast<int>(std::size(kWordColors)) - 1)];

            // The space before the word.
            if (column != first_column)
                continue;
        }

        --word_left;
        drawGlyph(QPoint(rect.left() + column * cell_width_, rect.top()), random->range(0, kGlyphCount - 1), color);
    }
}

//--------------------------------------------------------------------------------------------------
void Screen::drawDocument(int document, int offset, int visit)
{
    const QRect text_area = textArea(scaledRect(kEditorRect, scale_), scale_);
    clip_ = text_area;

    for (int line = offset / cell_height_; line * cell_height_ - offset < text_area.height(); ++line)
    {
        const quint32 line_seed = static_cast<quint32>(line) * 2654435761u + static_cast<quint32>(document) * 40503001u;

        // This is the last visit before which the line changed.
        int changed_visit = visit;
        while (changed_visit > 0 &&
               ((line_seed + static_cast<quint32>(changed_visit) * 1299709u) >> 8) % 100 >= kChangedLinePercent)
        {
            --changed_visit;
        }

        PseudoRandom line_random((kDocumentSeed + line_seed + static_cast<quint32>(changed_visit) * 97531u) | 1);
        drawTextLine(QRect(text_area.left(), text_area.top() + line * cell_height_ - offset,
                           text_area.width(), cell_height_),
                     &line_random);
    }

    clip_ = QRect(QPoint(0, 0), frame_->size());
}

//--------------------------------------------------------------------------------------------------
void Screen::drawWindow(const QRect& rect, quint32 seed)
{
    const int title_height = kTitleHeight * scale_;

    fillRect(QRect(rect.left(), rect.top(), rect.width(), title_height), kTitleColor);
    fillRect(rect.adjusted(0, title_height, 0, 0), kWindowColor);

    const QRect text_area = textArea(rect, scale_);
    PseudoRandom random(seed);

    for (int top = text_area.top(); top < text_area.bottom(); top += cell_height_)
        drawTextLine(QRect(text_area.left(), top, text_area.width(), cell_height_), &random);
}

//--------------------------------------------------------------------------------------------------
// Draws the square of |number|.
void Screen::drawNumber(const QPoint& pos, int number)
{
    const std::string digits = std::to_string(static_cast<quint64>(number) * static_cast<quint64>(number));

    for (size_t i = 0; i < digits.size(); ++i)
        drawGlyph(pos + QPoint(static_cast<int>(i) * cell_width_, 0), digits[i] - '0');
}

//--------------------------------------------------------------------------------------------------
// Makes a picture of the "dead leaves" model: disks of random colors, and each disk hides parts of
// the disks before this disk. Such a picture has flat areas, edges and details of all dimensions, as
// a photograph has. The picture continues at its opposite edge.
std::vector<quint8> createVideoPicture(quint32 seed, int scale)
{
    const int size = kVideoPictureSize * scale;
    const double max_radius = kMaxVideoDiskRadius * scale;
    const int mask = size - 1;
    const double min_term = 1.0 / (kMinVideoDiskRadius * kMinVideoDiskRadius);
    const double max_term = 1.0 / (max_radius * max_radius);

    std::vector<quint8> picture(static_cast<size_t>(size * size * 3), 128);
    PseudoRandom random(seed);

    for (int i = 0; i < kVideoDiskCount * scale * scale; ++i)
    {
        const double part = random.next() / 4294967296.0;
        const double radius = 1.0 / std::sqrt(min_term - part * (min_term - max_term));
        const int center_x = random.range(0, mask);
        const int center_y = random.range(0, mask);

        // The color of a disk is near the color that the picture has at the center of the disk. A
        // large disk changes the color more than a small disk, thus the picture has large areas of
        // one tone with small details.
        const int luma_range = std::min(110, 12 + static_cast<int>(radius));
        const int chroma_range = std::min(27, 4 + static_cast<int>(radius * 0.3));
        const int luma = random.range(-luma_range, luma_range);
        const int red = luma + random.range(-chroma_range, chroma_range);
        const int green = luma + random.range(-chroma_range / 2, chroma_range / 2);
        const int blue = luma + random.range(-chroma_range, chroma_range);
        const int change[] = { red, green, blue };
        const quint8* center = &picture[static_cast<size_t>((center_y * size + center_x) * 3)];
        int color[3];

        for (int channel = 0; channel < 3; ++channel)
            color[channel] = std::clamp(center[channel] + change[channel], 16, 235);

        // The light changes across the disk.
        const int shade_x = random.range(-24, 24);
        const int shade_y = random.range(-24, 24);
        const int reach = static_cast<int>(radius) + 1;

        for (int dy = -reach; dy <= reach; ++dy)
        {
            quint8* line = &picture[static_cast<size_t>(((center_y + dy) & mask) * size * 3)];

            for (int dx = -reach; dx <= reach; ++dx)
            {
                // The edge of the disk has antialiasing.
                const int cover =
                    static_cast<int>(std::clamp(radius - std::hypot(dx, dy) + 0.5, 0.0, 1.0) * 256.0);
                if (cover == 0)
                    continue;

                const int shade = static_cast<int>((dx * shade_x + dy * shade_y) / radius);
                quint8* pixel = line + ((center_x + dx) & mask) * 3;

                for (int channel = 0; channel < 3; ++channel)
                {
                    const int to = std::clamp(color[channel] + shade, 0, 255);
                    pixel[channel] = static_cast<quint8>(pixel[channel] + (to - pixel[channel]) * cover / 256);
                }
            }
        }
    }

    return picture;
}

//--------------------------------------------------------------------------------------------------
// This function makes each picture one time for each scale.
const std::vector<quint8>& videoPicture(int index, int scale)
{
    static std::map<std::pair<int, int>, std::vector<quint8>> pictures;

    std::vector<quint8>& picture = pictures[{ index, scale }];
    if (picture.empty())
        picture = createVideoPicture(kVideoSeed + static_cast<quint32>(index), scale);

    return picture;
}

//--------------------------------------------------------------------------------------------------
// Gives the color of |picture| at a position between its pixels.
void sampleVideoPicture(const std::vector<quint8>& picture, int size, double x, double y, int* color)
{
    const int mask = size - 1;
    const double floor_x = std::floor(x);
    const double floor_y = std::floor(y);
    const int weight_x = static_cast<int>((x - floor_x) * 256.0);
    const int weight_y = static_cast<int>((y - floor_y) * 256.0);
    const int left = (static_cast<int>(floor_x) & mask) * 3;
    const int right = ((static_cast<int>(floor_x) + 1) & mask) * 3;
    const quint8* top = &picture[static_cast<size_t>((static_cast<int>(floor_y) & mask) * size * 3)];
    const quint8* bottom = &picture[static_cast<size_t>(((static_cast<int>(floor_y) + 1) & mask) * size * 3)];

    for (int i = 0; i < 3; ++i)
    {
        const int top_color = top[left + i] * (256 - weight_x) + top[right + i] * weight_x;
        const int bottom_color = bottom[left + i] * (256 - weight_x) + bottom[right + i] * weight_x;

        color[i] = (top_color * (256 - weight_y) + bottom_color * weight_y) >> 16;
    }
}

//--------------------------------------------------------------------------------------------------
// The position of a point that moves between 0 and |range| and back.
double bounce(double position, double range)
{
    const double remainder = std::fmod(std::abs(position), 2.0 * range);
    return (remainder <= range) ? remainder : 2.0 * range - remainder;
}

//--------------------------------------------------------------------------------------------------
void Screen::drawVideo()
{
    drawVideoFrame(frame_.get(), scaledRect(kVideoRect, scale_), scale_, QPoint());
}

//--------------------------------------------------------------------------------------------------
// Draws the frame of the video at |video_position_|. The picture depends only on the time, thus
// the frame rate of the video does not change the speed of the motion. In the even shots the camera
// moves in the hand of an operator. In the odd shots the camera does not move.
void Screen::drawVideoFrame(Frame* frame, const QRect& rect, int scale, const QPoint& pan)
{
    const int width = rect.width();
    const int height = rect.height();
    const int picture_size = kVideoPictureSize * scale;
    const int shot = video_position_ / kVideoShotUnits;
    const double seconds = static_cast<double>(video_position_ % kVideoShotUnits) / kVideoTimeUnits;
    const double turn = 2.0 * std::numbers::pi * seconds;
    const bool is_camera_moving = shot % 2 == 0 || !pan.isNull();

    PseudoRandom random(kVideoSeed + 2 + static_cast<quint32>(shot));

    double left = random.range(0, picture_size - 1);
    double top = random.range(0, picture_size - 1);
    const int pan_x = random.range(-24, 24) * scale + pan.x();
    const int pan_y = random.range(-8, 8) * scale + pan.y();
    const int zoom_change = random.range(-20, 20);
    double zoom = 1.0;

    if (is_camera_moving)
    {
        // The pan is in pixels in one second. The zoom changes not more than 2 percent in one
        // second. The hand moves the camera some pixels and back.
        left += pan_x * seconds + 2.0 * scale * std::sin(turn * 0.9);
        top += pan_y * seconds + 1.5 * scale * std::sin(turn * 1.3);
        zoom += zoom_change / 1000.0 * seconds;
    }

    // The camera also turns in the hand, thus the motion of the picture is not only a shift.
    const double roll = is_camera_moving ? kVideoRollAngle / 1000.0 * std::sin(turn * 0.7) : 0.0;
    const double step_x = std::cos(roll) * zoom;
    const double step_y = std::sin(roll) * zoom;

    const std::vector<quint8>& picture = videoPicture(shot % 2, scale);
    const int mask = picture_size - 1;

    // The positions in the picture are fixed point numbers with 16 bits after the point. The
    // offset keeps the positions positive.
    const double offset = picture_size * 16.0;
    const qint64 fixed_step_x = std::llround(step_x * 65536.0);
    const qint64 fixed_step_y = std::llround(step_y * 65536.0);

    for (int y = 0; y < height; ++y)
    {
        const int dy = y - height / 2;
        qint64 picture_x = std::llround((left + offset - width / 2 * step_x - dy * step_y) * 65536.0);
        qint64 picture_y = std::llround((top + offset - width / 2 * step_y + dy * step_x) * 65536.0);

        quint32* line = reinterpret_cast<quint32*>(frame->frameDataAtPos(rect.left(), rect.top() + y));

        for (int x = 0; x < width; ++x)
        {
            const int weight_x = static_cast<int>((picture_x >> 8) & 0xFF);
            const int weight_y = static_cast<int>((picture_y >> 8) & 0xFF);
            const int left_offset = (static_cast<int>(picture_x >> 16) & mask) * 3;
            const int right_offset = ((static_cast<int>(picture_x >> 16) + 1) & mask) * 3;
            const int row = static_cast<int>(picture_y >> 16);
            const quint8* top_line = &picture[static_cast<size_t>((row & mask) * picture_size * 3)];
            const quint8* bottom_line = &picture[static_cast<size_t>(((row + 1) & mask) * picture_size * 3)];
            quint32 pixel = 0xFF000000;

            for (int i = 0; i < 3; ++i)
            {
                const int top_color =
                    top_line[left_offset + i] * (256 - weight_x) + top_line[right_offset + i] * weight_x;
                const int bottom_color =
                    bottom_line[left_offset + i] * (256 - weight_x) + bottom_line[right_offset + i] * weight_x;

                pixel |= static_cast<quint32>((top_color * (256 - weight_y) + bottom_color * weight_y) >> 16)
                         << (16 - 8 * i);
            }

            line[x] = pixel;
            picture_x += fixed_step_x;
            picture_y += fixed_step_y;
        }
    }

    // The shapes have the texture of the other picture.
    const std::vector<quint8>& shape_picture = videoPicture((shot + 1) % 2, scale);

    for (int shape = 0; shape < kVideoShapes; ++shape)
    {
        const int start_x = random.range(0, width);
        const int start_y = random.range(0, height);
        const int speed_x = random.range(-kMaxVideoShapeSpeedX, kMaxVideoShapeSpeedX) * scale;
        const int speed_y = random.range(-kMaxVideoShapeSpeedY, kMaxVideoShapeSpeedY) * scale;
        const int picture_x = random.range(0, picture_size - 1);
        const int picture_y = random.range(0, picture_size - 1);
        const double angle =
            random.range(-kMaxVideoShapeTurn, kMaxVideoShapeTurn) * seconds * std::numbers::pi / 180.0;
        const double angle_cos = std::cos(angle);
        const double angle_sin = std::sin(angle);

        // The dimensions change as the dimensions of a person that walks.
        const double shape_scale = 1.0 + kVideoShapeScalePercent / 100.0 * std::sin(turn * 1.7 + shape);
        const double radius_x = random.range(kMinVideoShapeRadius, kMaxVideoShapeRadius) * scale * shape_scale;
        const double radius_y = random.range(kMinVideoShapeRadius, kMaxVideoShapeRadius) * scale / shape_scale;
        const double center_x = bounce(start_x + speed_x * seconds, width);
        const double center_y = bounce(start_y + speed_y * seconds, height);

        const int first_row = std::max(0, static_cast<int>(center_y - radius_y) - 1);
        const int last_row = std::min(height - 1, static_cast<int>(center_y + radius_y) + 1);
        const int first_column = std::max(0, static_cast<int>(center_x - radius_x) - 1);
        const int last_column = std::min(width - 1, static_cast<int>(center_x + radius_x) + 1);

        for (int y = first_row; y <= last_row; ++y)
        {
            quint32* line = reinterpret_cast<quint32*>(frame->frameDataAtPos(rect.left(), rect.top() + y));

            for (int x = first_column; x <= last_column; ++x)
            {
                const double distance = std::hypot((x - center_x) / radius_x, (y - center_y) / radius_y);

                // The edge of the shape is soft for 2 pixels.
                const int cover = static_cast<int>(
                    std::clamp((1.0 - distance) * std::min(radius_x, radius_y) / 2.0 + 0.5, 0.0, 1.0) * 256.0);
                if (cover == 0)
                    continue;

                int color[3];
                const double dx = x - center_x;
                const double dy = y - center_y;
                sampleVideoPicture(shape_picture, picture_size, picture_x + dx * angle_cos - dy * angle_sin,
                                   picture_y + dx * angle_sin + dy * angle_cos, color);

                quint32 pixel = 0xFF000000;

                for (int i = 0; i < 3; ++i)
                {
                    const int shift = 16 - 8 * i;
                    const int from = static_cast<int>((line[x] >> shift) & 0xFF);

                    pixel |= static_cast<quint32>(from + (color[i] - from) * cover / 256) << shift;
                }

                line[x] = pixel;
            }
        }
    }

    // The noise of the camera. The noise of a frame depends only on the time of the frame.
    quint32 noise = (static_cast<quint32>(video_position_) + 1) * 2654435761u | 1;

    for (int y = 0; y < height; ++y)
    {
        quint32* line = reinterpret_cast<quint32*>(frame->frameDataAtPos(rect.left(), rect.top() + y));

        for (int x = 0; x < width; ++x)
        {
            noise ^= noise << 13;
            noise ^= noise >> 17;
            noise ^= noise << 5;

            if ((noise >> 8) % static_cast<quint32>(kVideoNoiseDivisor) != 0)
                continue;

            const int change = (noise & 1) ? 1 : -1;
            quint32 pixel = 0xFF000000;

            for (int i = 0; i < 3; ++i)
            {
                const int shift = 16 - 8 * i;
                pixel |= static_cast<quint32>(std::clamp(static_cast<int>((line[x] >> shift) & 0xFF) + change, 0, 255))
                         << shift;
            }

            line[x] = pixel;
        }
    }
}

#if defined(Q_OS_WINDOWS)
//--------------------------------------------------------------------------------------------------
MicroSeconds fileTimeToMicroSeconds(const FILETIME& time)
{
    ULARGE_INTEGER value;
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return MicroSeconds(static_cast<qint64>(value.QuadPart / 10));
}
#else
//--------------------------------------------------------------------------------------------------
MicroSeconds timeValToMicroSeconds(const timeval& time)
{
    return Seconds(time.tv_sec) + MicroSeconds(time.tv_usec);
}
#endif // defined(Q_OS_WINDOWS)

//--------------------------------------------------------------------------------------------------
// Counts all threads of the process, because libaom encodes in threads of its own.
CpuUsage processCpuUsage()
{
    CpuUsage usage;

#if defined(Q_OS_WINDOWS)
    FILETIME creation_time;
    FILETIME exit_time;
    FILETIME kernel_time;
    FILETIME user_time;

    if (GetProcessTimes(GetCurrentProcess(), &creation_time, &exit_time, &kernel_time, &user_time))
    {
        usage.user_time = fileTimeToMicroSeconds(user_time);
        usage.kernel_time = fileTimeToMicroSeconds(kernel_time);
    }

    ULONG64 cycles = 0;
    if (QueryProcessCycleTime(GetCurrentProcess(), &cycles))
        usage.cycles = cycles;
#else
    rusage resource_usage;
    if (getrusage(RUSAGE_SELF, &resource_usage) == 0)
    {
        usage.user_time = timeValToMicroSeconds(resource_usage.ru_utime);
        usage.kernel_time = timeValToMicroSeconds(resource_usage.ru_stime);
    }
#endif // defined(Q_OS_WINDOWS)

    return usage;
}

//--------------------------------------------------------------------------------------------------
double framePsnr(const Frame& frame, const VideoDecoder::YuvView& decoded, std::vector<quint8>* buffer)
{
    const int width = frame.size().width();
    const int height = frame.size().height();
    const int uv_width = (width + 1) / 2;
    const int uv_height = (height + 1) / 2;

    buffer->resize(static_cast<size_t>(width * height + 2 * uv_width * uv_height));
    quint8* y_data = buffer->data();
    quint8* u_data = y_data + width * height;
    quint8* v_data = u_data + uv_width * uv_height;

    libyuv::ARGBToI420(frame.frameData(), frame.stride(),
                       y_data, width,
                       u_data, uv_width,
                       v_data, uv_width,
                       width, height);

    return libyuv::I420Psnr(y_data, width,
                            u_data, uv_width,
                            v_data, uv_width,
                            decoded.planeData(0), decoded.planeStride(0),
                            decoded.planeData(1), decoded.planeStride(1),
                            decoded.planeData(2), decoded.planeStride(2),
                            width, height);
}

//--------------------------------------------------------------------------------------------------
// PSNR of |rect| only. The coordinates, the width and the height of |rect| must be even numbers.
double areaPsnr(const Frame& frame, const VideoDecoder::YuvView& decoded, const QRect& rect,
                std::vector<quint8>* buffer)
{
    const int width = rect.width();
    const int height = rect.height();
    const int uv_width = width / 2;
    const int uv_height = height / 2;

    buffer->resize(static_cast<size_t>(width * height + 2 * uv_width * uv_height));
    quint8* y_data = buffer->data();
    quint8* u_data = y_data + width * height;
    quint8* v_data = u_data + uv_width * uv_height;

    libyuv::ARGBToI420(frame.frameDataAtPos(rect.topLeft()), frame.stride(),
                       y_data, width,
                       u_data, uv_width,
                       v_data, uv_width,
                       width, height);

    const int y_offset = rect.top() * decoded.planeStride(0) + rect.left();
    const int u_offset = rect.top() / 2 * decoded.planeStride(1) + rect.left() / 2;
    const int v_offset = rect.top() / 2 * decoded.planeStride(2) + rect.left() / 2;

    return libyuv::I420Psnr(y_data, width,
                            u_data, uv_width,
                            v_data, uv_width,
                            decoded.planeData(0) + y_offset, decoded.planeStride(0),
                            decoded.planeData(1) + u_offset, decoded.planeStride(1),
                            decoded.planeData(2) + v_offset, decoded.planeStride(2),
                            width, height);
}

//--------------------------------------------------------------------------------------------------
// The frame rate that ScreenWorker sets for the bandwidth (frameRateLimit() with the default
// limits).
int captureFrameRate(qint64 bandwidth)
{
    if (bandwidth < 70 * 1024)
        return 10;
    if (bandwidth < 150 * 1024)
        return 14;
    if (bandwidth < 300 * 1024)
        return 16;
    if (bandwidth < 500 * 1024)
        return 18;
    if (bandwidth < 1024 * 1024)
        return 20;
    if (bandwidth < 2048 * 1024)
        return 24;
    return 30;
}

//--------------------------------------------------------------------------------------------------
// A point of the cubic Bezier curve with the control values 0, |p1|, |p2| and 1.
double bezier(double p1, double p2, double s)
{
    const double r = 1.0 - s;
    return 3.0 * r * r * s * p1 + 3.0 * r * s * s * p2 + s * s * s;
}

//--------------------------------------------------------------------------------------------------
double bezierDerivative(double p1, double p2, double s)
{
    const double r = 1.0 - s;
    return 3.0 * r * r * p1 + 6.0 * r * s * (p2 - p1) + 3.0 * s * s * (1.0 - p2);
}

//--------------------------------------------------------------------------------------------------
// The parameter of the timing curve at the part |x| of its duration.
double bezierParameter(double x)
{
    double low = 0;
    double high = 1;

    for (int i = 0; i < 40; ++i)
    {
        const double middle = (low + high) / 2.0;
        if (bezier(kBezierX1, kBezierX2, middle) < x)
            low = middle;
        else
            high = middle;
    }

    return (low + high) / 2.0;
}

//--------------------------------------------------------------------------------------------------
void ScrollModel::addNotch(double time_ms, int scale)
{
    if (!smooth_)
    {
        target_ += kWheelScrollLines * kCellHeight * scale;
        return;
    }

    const double current = value(time_ms);

    // Chromium scales the distance of a notch, but Chromium does not scale the limits of the
    // duration.
    const double new_target = target_ + kBrowserNotchPixels * scale;
    const double delta = new_target - current;

    const double frames_per_pixel =
        (kMinAnimationFrames - kMaxAnimationFrames) / (kAnimationRampEndPixels - kAnimationRampStartPixels);
    const double frames = kMaxAnimationFrames + (delta - kAnimationRampStartPixels) * frames_per_pixel;

    double duration_ms = std::clamp(frames, kMinAnimationFrames, kMaxAnimationFrames) * kDisplayFrameMs;
    double slope = 0;

    if (isMoving(time_ms))
    {
        const double current_velocity = velocity(time_ms);

        // The time to the new target at the current velocity, with a factor for the end of the
        // curve.
        if (current_velocity > 0.00001)
            duration_ms = std::min(duration_ms, delta / current_velocity * 2.5);

        slope = std::clamp(current_velocity * duration_ms / delta, -1000.0, 1000.0);
    }

    initial_ = current;
    target_ = new_target;
    start_ms_ = time_ms;
    duration_ms_ = duration_ms;
    slope_ = slope;
}

//--------------------------------------------------------------------------------------------------
int ScrollModel::position(double time_ms) const
{
    // The display shows a new position of the animation 60 times in one second. Chromium scrolls
    // to full pixels.
    return static_cast<int>(std::lround(value(std::floor(time_ms / kDisplayFrameMs) * kDisplayFrameMs)));
}

//--------------------------------------------------------------------------------------------------
double ScrollModel::value(double time_ms) const
{
    if (!isMoving(time_ms))
        return target_;
    if (time_ms <= start_ms_)
        return initial_;

    const double parameter = bezierParameter((time_ms - start_ms_) / duration_ms_);
    return initial_ + bezier(kBezierX1 * slope_, 1.0, parameter) * (target_ - initial_);
}

//--------------------------------------------------------------------------------------------------
// Pixels in one millisecond.
double ScrollModel::velocity(double time_ms) const
{
    const double parameter = bezierParameter((time_ms - start_ms_) / duration_ms_);
    const double slope = bezierDerivative(kBezierX1 * slope_, 1.0, parameter) /
                         bezierDerivative(kBezierX1, kBezierX2, parameter);

    return slope * (target_ - initial_) / duration_ms_;
}

//--------------------------------------------------------------------------------------------------
std::vector<double> wheelNotches(const WheelPattern& pattern)
{
    const double end_ms = kActivityStartMs + kActivityMs;
    std::vector<double> notches;

    for (double group_ms = kActivityStartMs; group_ms < end_ms;
         group_ms += (pattern.notches - 1) * pattern.notch_ms + pattern.gap_ms)
    {
        for (int i = 0; i < pattern.notches; ++i)
        {
            const double notch_ms = group_ms + i * pattern.notch_ms;
            if (notch_ms < end_ms)
                notches.emplace_back(notch_ms);
        }
    }

    return notches;
}

//--------------------------------------------------------------------------------------------------
ScrollActivity::ScrollActivity(bool smooth, const WheelPattern& pattern, ScrollTo scroll_to)
    : scroll_to_(scroll_to),
      model_(smooth),
      notches_(wheelNotches(pattern))
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
bool ScrollActivity::update(Screen* screen, int time_ms)
{
    while (next_notch_ < notches_.size() && notches_[next_notch_] <= time_ms)
        model_.addNotch(notches_[next_notch_++], screen->scale());

    return (screen->*scroll_to_)(model_.position(time_ms));
}

//--------------------------------------------------------------------------------------------------
bool ScrollActivity::isFinished(int time_ms) const
{
    return next_notch_ == notches_.size() && !model_.isMoving(time_ms);
}

//--------------------------------------------------------------------------------------------------
bool TypingActivity::update(Screen* screen, int time_ms)
{
    const int end_ms = kActivityStartMs + kActivityMs;
    bool is_typed = false;

    while (key_ms_ > 0 && next_key_ms_ <= time_ms && next_key_ms_ < end_ms)
    {
        screen->typeChar();
        last_key_ms_ = next_key_ms_;
        next_key_ms_ += key_ms_;
        is_typed = true;
    }

    // A key starts the blink again. The caret stays on the screen after the end of the activity.
    const bool is_caret_shown = time_ms >= end_ms || (time_ms - last_key_ms_) / kCaretBlinkMs % 2 == 0;
    const bool is_caret_changed = screen->showCaret(is_caret_shown);

    return is_typed || is_caret_changed;
}

//--------------------------------------------------------------------------------------------------
// Gives the position of a window that the user moves from |first| to |second| and back.
QPoint dragPosition(int time_ms, int move_ms, int pause_ms, const QPoint& first, const QPoint& second)
{
    // The display shows a new position of the window 60 times in one second.
    const double display_ms = std::floor(std::min(time_ms, kActivityStartMs + kActivityMs) / kDisplayFrameMs) *
                              kDisplayFrameMs;
    const double active_ms = std::max(0.0, display_ms - kActivityStartMs);
    const int move = static_cast<int>(active_ms) / (move_ms + pause_ms);
    const double part = std::min(1.0, std::fmod(active_ms, move_ms + pause_ms) / move_ms);

    // A hand moves with the minimum jerk: slowly at the start and at the end of a move.
    const double path = part * part * part * (10.0 - 15.0 * part + 6.0 * part * part);
    const QPoint from = (move % 2 == 0) ? first : second;
    const QPoint to = (move % 2 == 0) ? second : first;

    return QPoint(static_cast<int>(std::lround(from.x() + path * (to.x() - from.x()))),
                  static_cast<int>(std::lround(from.y() + path * (to.y() - from.y()))));
}

//--------------------------------------------------------------------------------------------------
bool DragActivity::update(Screen* screen, int time_ms)
{
    const QPoint first = (kDragArea.topLeft() + QPoint(20, 20)) * screen->scale();
    const QPoint margin(20 + kDragWindowSize.width(), 20 + kDragWindowSize.height());
    const QPoint second = (kDragArea.bottomRight() - margin) * screen->scale();

    return screen->moveDragWindowTo(dragPosition(time_ms, move_ms_, pause_ms_, first, second));
}

//--------------------------------------------------------------------------------------------------
bool VideoActivity::update(Screen* screen, int time_ms)
{
    const int active_ms = std::clamp(time_ms - kActivityStartMs, 0, kActivityMs);
    return screen->showVideoFrame(active_ms * frame_rate_ / 1000, frame_rate_);
}

//--------------------------------------------------------------------------------------------------
bool FullVideoActivity::update(Screen* screen, int time_ms)
{
    const int active_ms = std::clamp(time_ms - kActivityStartMs, 0, kActivityMs);
    return screen->showFullVideoFrame(active_ms * frame_rate_ / 1000, frame_rate_, pan_);
}

//--------------------------------------------------------------------------------------------------
bool VideoDragActivity::update(Screen* screen, int time_ms)
{
    static const int kVideoFrameRate = 30;

    const int active_ms = std::clamp(time_ms - kActivityStartMs, 0, kActivityMs);
    const QPoint pos = dragPosition(time_ms, move_ms_, pause_ms_, kVideoWindowPos * screen->scale(),
                                    kVideoWindowTarget * screen->scale());

    return screen->showVideoWindow(pos, active_ms * kVideoFrameRate / 1000, kVideoFrameRate);
}

//--------------------------------------------------------------------------------------------------
bool PageDownActivity::update(Screen* screen, int time_ms)
{
    const int active_ms = std::clamp(time_ms - kActivityStartMs, 0, kActivityMs);
    return screen->showTablePage(active_ms / kKeyRepeatMs);
}

//--------------------------------------------------------------------------------------------------
bool WindowCycleActivity::update(Screen* screen, int time_ms)
{
    const int active_ms = std::clamp(time_ms - kActivityStartMs, 0, durationMs() - 1);
    const int step = active_ms / habit_.visit_ms;
    const int visit_ms = active_ms % habit_.visit_ms;
    const int windows = static_cast<int>(offsets_.size());
    const bool is_new_window = step != step_;

    int& offset = offsets_[static_cast<size_t>(step % windows)];
    const int old_offset = offset;

    if (is_new_window)
    {
        step_ = step;
        start_offset_ = offset;
        next_notch_ = 0;
        model_ = ScrollModel(true);
    }

    for (; next_notch_ < habit_.notches.size() && habit_.notches[next_notch_].time_ms <= visit_ms; ++next_notch_)
    {
        const WheelNotch& notch = habit_.notches[next_notch_];

        if (habit_.smooth)
            model_.addNotch(notch.time_ms, screen->scale());
        else
            offset += notch.direction * kWheelScrollLines * kCellHeight * screen->scale();
    }

    if (habit_.smooth)
        offset = start_offset_ + model_.position(visit_ms);

    const bool has_dialog = visit_ms >= habit_.dialog_from_ms && visit_ms < habit_.dialog_to_ms;
    if (!is_new_window && offset == old_offset && has_dialog == has_dialog_)
        return false;

    has_dialog_ = has_dialog;
    screen->showDocument(step % windows, offset, step / windows, has_dialog);
    return true;
}

//--------------------------------------------------------------------------------------------------
void runScenario(qint64 bandwidth, const Scenario& scenario, RunResult* result, quint32 quality = 0)
{
    std::unique_ptr<VideoEncoder> encoder = VideoEncoder::create(kEncoding);
    ASSERT_NE(encoder, nullptr);

    std::unique_ptr<VideoDecoder> decoder = VideoDecoder::create(kEncoding);
    ASSERT_NE(decoder, nullptr);

    encoder->setQuality(quality);
    encoder->setBandwidth(bandwidth);
    encoder->setFrameRate(kFrameRate);

    result->scenario = scenario.name;

    Screen screen(1);
    std::vector<quint8> reference;

    for (int i = 0; i <= kFramesPerScenario; ++i)
    {
        if (i != 0)
            (screen.*scenario.step)();

        proto::video::Packet packet;

        const CpuUsage cpu_before = processCpuUsage();
        const TimePoint start_time = Clock::now();
        const VideoEncoder::Result encode_result = encoder->encode(screen.frame(), &packet);
        const MicroSeconds encode_time = DurationCast<MicroSeconds>(Clock::now() - start_time);
        const CpuUsage cpu = processCpuUsage() - cpu_before;

        ASSERT_EQ(encode_result, VideoEncoder::Result::SUCCESS);

        if (i == 0)
        {
            ASSERT_TRUE(packet.flags() & proto::video::PACKET_FLAG_IS_KEY_FRAME);
            result->key_frame_bytes = packet.data().size();
            result->key_frame_time = encode_time;
            result->key_frame_cpu = cpu;
        }
        else
        {
            result->delta_bytes += packet.data().size();
            result->delta_times.push_back(encode_time);
            result->delta_cpu += cpu;
        }

        ASSERT_EQ(decoder->decode(packet), VideoDecoder::Result::SUCCESS);
        result->psnr.push_back(framePsnr(*screen.frame(), decoder->frame(), &reference));

        encoder->setEncodeBuffer(std::move(*packet.mutable_data()));
        *screen.frame()->updatedRegion() = Region();
    }
}

//--------------------------------------------------------------------------------------------------
double toMilliSeconds(MicroSeconds time)
{
    return static_cast<double>(time.count()) / 1000.0;
}

//--------------------------------------------------------------------------------------------------
double cpuMilliSeconds(const CpuUsage& usage)
{
    return toMilliSeconds(usage.user_time + usage.kernel_time);
}

//--------------------------------------------------------------------------------------------------
Totals totals(const RunResult& result)
{
    Totals totals;
    totals.bytes = static_cast<double>(result.key_frame_bytes + result.delta_bytes);
    totals.time_ms = toMilliSeconds(result.key_frame_time);
    totals.cpu_ms = cpuMilliSeconds(result.key_frame_cpu) + cpuMilliSeconds(result.delta_cpu);
    totals.cycles = static_cast<double>(result.key_frame_cpu.cycles + result.delta_cpu.cycles);

    for (MicroSeconds time : result.delta_times)
        totals.time_ms += toMilliSeconds(time);

    for (double psnr : result.psnr)
        totals.psnr += psnr;
    totals.psnr /= static_cast<double>(result.psnr.size());

    return totals;
}

//--------------------------------------------------------------------------------------------------
void printValue(double value, int precision)
{
    std::cout << std::setw(8) << std::fixed << std::setprecision(precision) << value;
}

//--------------------------------------------------------------------------------------------------
// Cycles are counted only on Windows.
void printCycles(double cycles, int precision)
{
    if (cycles > 0)
        printValue(cycles / 1000000.0, precision);
    else
        std::cout << std::setw(8) << "-";
}

//--------------------------------------------------------------------------------------------------
void printRatio(double base, double value)
{
    if (base > 0)
        std::cout << std::setw(7) << std::fixed << std::setprecision(2) << value / base << "x";
    else
        std::cout << std::setw(8) << "-";
}

//--------------------------------------------------------------------------------------------------
void printRun(const RunResult& result)
{
    std::vector<MicroSeconds> times = result.delta_times;
    std::sort(times.begin(), times.end());

    MicroSeconds delta_time(0);
    for (MicroSeconds time : times)
        delta_time += time;

    const double frames = static_cast<double>(times.size());
    const double cpu_ms = cpuMilliSeconds(result.delta_cpu);
    const double kernel_ms = toMilliSeconds(result.delta_cpu.kernel_time);

    std::cout << std::left << std::setw(13) << result.scenario << std::right;

    printValue(static_cast<double>(result.key_frame_bytes) / 1024.0, 1);
    printValue(toMilliSeconds(result.key_frame_time), 2);
    printCycles(static_cast<double>(result.key_frame_cpu.cycles), 1);
    printValue(static_cast<double>(result.delta_bytes) / frames, 0);
    printValue(static_cast<double>(result.delta_bytes) * 8.0 * kFrameRate / frames / 1000.0, 0);
    printValue(toMilliSeconds(delta_time) / frames, 2);
    printValue(toMilliSeconds(times[std::min(times.size() - 1, times.size() * 95 / 100)]), 2);
    printValue(toMilliSeconds(times.back()), 2);
    printValue(cpu_ms / frames, 2);
    printValue(cpu_ms / toMilliSeconds(delta_time), 2);
    printValue(cpu_ms > 0 ? kernel_ms * 100.0 / cpu_ms : 0, 0);
    printCycles(static_cast<double>(result.delta_cpu.cycles) / frames, 2);
    printValue(totals(result).psnr, 2);
    printValue(*std::min_element(result.psnr.begin(), result.psnr.end()), 2);
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void printHeader(const std::vector<const char*>& columns)
{
    std::cout << std::left << std::setw(13) << "scenario" << std::right;
    for (const char* column : columns)
        std::cout << std::setw(8) << column;
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void printTotals(const char* name, const Totals& totals)
{
    std::cout << std::left << std::setw(13) << name << std::right;

    printValue(totals.bytes / 1024.0, 0);
    printValue(totals.time_ms, 1);
    printValue(totals.cpu_ms, 1);
    printCycles(totals.cycles, 0);
    printValue(totals.psnr, 2);
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
// |results| holds one entry per scenario.
void printTotalsTable(const std::vector<Totals>& results)
{
    printHeader({ "KB", "ms", "CPU ms", "Mc", "PSNR" });

    Totals total;

    for (size_t i = 0; i < results.size(); ++i)
    {
        printTotals(kScenarios[i].name, results[i]);
        total += results[i];
    }

    total.psnr /= static_cast<double>(results.size());

    printTotals("total", total);
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
// A key has the name of the test and the name of the curve.
const std::map<std::string, std::string>& referenceCurves()
{
    static const std::map<std::string, std::string> curves = []
    {
        std::map<std::string, std::string> result;

        if (!qEnvironmentVariableIsSet(kReferenceVariable))
            return result;

        QFile file(qEnvironmentVariable(kReferenceVariable));
        if (!file.open(QIODevice::ReadOnly))
            return result;

        QXmlStreamReader xml(&file);
        std::string test;

        while (!xml.atEnd())
        {
            if (xml.readNext() != QXmlStreamReader::StartElement)
                continue;

            const std::string name = xml.attributes().value(QLatin1String("name")).toString().toStdString();

            if (xml.name() == QLatin1String("testcase"))
                test = name;
            else if (xml.name() == QLatin1String("property"))
                result[test + "/" + name] = xml.attributes().value(QLatin1String("value")).toString().toStdString();
        }

        return result;
    }();

    return curves;
}

//--------------------------------------------------------------------------------------------------
// |curve| has the points in the sequence of their PSNR, and |psnr| is in the range of the curve.
double logBytes(const RateCurve& curve, double psnr)
{
    for (size_t i = 1; i < curve.size(); ++i)
    {
        const RatePoint& low = curve[i - 1];
        const RatePoint& high = curve[i];

        if (psnr > high.psnr)
            continue;

        if (high.psnr <= low.psnr)
            return std::log(high.bytes);

        return std::log(low.bytes) +
               (std::log(high.bytes) - std::log(low.bytes)) * (psnr - low.psnr) / (high.psnr - low.psnr);
    }

    return std::log(curve.back().bytes);
}

//--------------------------------------------------------------------------------------------------
// The Bjontegaard delta rate with a linear interpolation between the points. The result compares
// the number of bytes of |test| with the number of bytes of |base| at equal PSNR.
std::optional<double> bdRate(RateCurve base, RateCurve test)
{
    const auto by_psnr = [](const RatePoint& a, const RatePoint& b) { return a.psnr < b.psnr; };
    std::sort(base.begin(), base.end(), by_psnr);
    std::sort(test.begin(), test.end(), by_psnr);

    const double low_psnr = std::max(base.front().psnr, test.front().psnr);
    const double high_psnr = std::min(base.back().psnr, test.back().psnr);
    if (high_psnr <= low_psnr)
        return std::nullopt;

    const int kSteps = 1000;
    double sum = 0;

    for (int i = 0; i <= kSteps; ++i)
    {
        const double psnr = low_psnr + (high_psnr - low_psnr) * i / kSteps;
        sum += logBytes(test, psnr) - logBytes(base, psnr);
    }

    return std::exp(sum / (kSteps + 1)) - 1.0;
}

//--------------------------------------------------------------------------------------------------
void printCurveName(const std::string& name)
{
    std::cout << std::left << std::setw(21) << name << std::right;
}

//--------------------------------------------------------------------------------------------------
void printCurveHeader()
{
    std::cout << "=== Rate curves: a constant quantizer for each of the qualities";
    for (quint32 quality : kCurveQualities)
        std::cout << " " << quality;
    std::cout << " of the encoder ===" << std::endl
              << "KB: the frames in kilobytes. dB: the PSNR of the frames. The channel has no limit. BD-rate: the"
              << std::endl
              << "number of bytes against the reference at equal PSNR. The environment variable "
              << kReferenceVariable << std::endl
              << "gives the XML report of GoogleTest that is the reference." << std::endl << std::endl;

    printCurveName("scenario");
    for (size_t i = 0; i < std::size(kCurveQualities); ++i)
        std::cout << std::setw(8) << "KB" << std::setw(8) << "dB";
    std::cout << std::setw(8) << "BD-rate" << std::endl;
}

//--------------------------------------------------------------------------------------------------
// Prints |curve| and its BD-rate against the reference. The report of GoogleTest gets |curve|.
void printCurve(const std::string& name, const RateCurve& curve)
{
    std::ostringstream points;
    points << std::setprecision(std::numeric_limits<double>::max_digits10);

    printCurveName(name);

    for (const RatePoint& point : curve)
    {
        const double kilobytes = point.bytes / 1024.0;

        printValue(kilobytes, kilobytes < 1000.0 ? 1 : 0);
        printValue(point.psnr, 2);
        points << point.bytes << " " << point.psnr << " ";
    }

    ::testing::Test::RecordProperty(name, points.str());

    const std::string test = ::testing::UnitTest::GetInstance()->current_test_info()->name();
    const auto reference = referenceCurves().find(test + "/" + name);
    RateCurve base;

    if (reference != referenceCurves().cend())
    {
        std::istringstream stream(reference->second);
        RatePoint point { 0, 0 };

        while (stream >> point.bytes >> point.psnr)
            base.emplace_back(point);
    }

    std::optional<double> rate;
    if (!base.empty() && !curve.empty())
        rate = bdRate(base, curve);

    if (rate)
        std::cout << std::setw(7) << std::showpos << std::setprecision(1) << *rate * 100.0 << std::noshowpos << "%";
    else
        std::cout << std::setw(8) << "-";

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
// Typing for 5 s with a second key frame asked for at |second_key_frame|, then 2 s without changes.
// |start_bandwidth| is what the encoder has for the first frame. With |growing| the estimate of the
// bandwidth starts at 32 KB/s and grows by a fifth every second, the way a session starts.
// Otherwise it stays at |start_bandwidth|.
void runKeyFrames(int scale, qint64 start_bandwidth, bool growing, int second_key_frame, SessionStartResult* result,
                  quint32 quality = 0)
{
    const qint64 kFirstBandwidth = 32 * 1024;
    const int kTypingFrames = 5 * kFrameRate;
    const int kFrameCount = kTypingFrames + 2 * kFrameRate;

    std::unique_ptr<VideoEncoder> encoder = VideoEncoder::create(kEncoding);
    ASSERT_NE(encoder, nullptr);

    std::unique_ptr<VideoDecoder> decoder = VideoDecoder::create(kEncoding);
    ASSERT_NE(decoder, nullptr);

    encoder->setFrameRate(kFrameRate);
    encoder->setQuality(quality);
    encoder->setBandwidth(start_bandwidth);

    Screen screen(scale);
    std::vector<quint8> reference;
    qint64 bandwidth = kFirstBandwidth;

    for (int i = 0; i < kFrameCount; ++i)
    {
        if (i != 0 && i < kTypingFrames)
            screen.typeChar();

        if (growing && i == 1 && start_bandwidth != kFirstBandwidth)
        {
            encoder->setBandwidth(bandwidth);
        }
        else if (growing && i != 0 && i % kFrameRate == 0)
        {
            bandwidth = bandwidth * 6 / 5;
            encoder->setBandwidth(bandwidth);
        }

        if (i == second_key_frame)
            encoder->setKeyFrameRequired(true);

        proto::video::Packet packet;
        ASSERT_EQ(encoder->encode(screen.frame(), &packet), VideoEncoder::Result::SUCCESS);
        ASSERT_EQ(decoder->decode(packet), VideoDecoder::Result::SUCCESS);

        const double psnr = framePsnr(*screen.frame(), decoder->frame(), &reference);
        const size_t bytes = packet.data().size();

        if (i == 0)
        {
            result->first_key_frame_bytes = bytes;
            result->first_key_frame_psnr = psnr;
        }
        else if (i == second_key_frame)
        {
            result->second_key_frame_bytes = bytes;
            result->second_key_frame_psnr = psnr;
        }

        if (i >= second_key_frame && i < second_key_frame + kFrameRate)
            result->second_after_key_frame_bytes += bytes;

        if (i == kTypingFrames - 1)
            result->typed_frame_psnr = psnr;
        else if (i >= kTypingFrames)
            result->pause_bytes += bytes;

        result->bytes += bytes;
        result->last_frame_psnr = psnr;

        encoder->setEncodeBuffer(std::move(*packet.mutable_data()));
        *screen.frame()->updatedRegion() = Region();
    }
}

//--------------------------------------------------------------------------------------------------
void runKeyFramesCurve(int scale, const char* name, int second_key_frame)
{
    RateCurve curve;

    for (quint32 quality : kCurveQualities)
    {
        SessionStartResult result;
        ASSERT_NO_FATAL_FAILURE(runKeyFrames(scale, kCurveBandwidth, false, second_key_frame, &result, quality));

        curve.emplace_back(RatePoint { static_cast<double>(result.bytes), result.typed_frame_psnr });
    }

    printCurveHeader();
    printCurve(name, curve);
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
// Only the steps that show a known picture again go into |result|.
void runWindowSwitch(int scale, qint64 bandwidth, const std::vector<WindowStep>& steps, WindowSwitchResult* result,
                     quint32 quality = 0)
{
    const double kSharpPsnr = 40;
    const double kFrameMs = 1000.0 / kFrameRate;
    const int kMaxFramesPerStep = 5 * kFrameRate;

    std::unique_ptr<VideoEncoder> encoder = VideoEncoder::create(kEncoding);
    ASSERT_NE(encoder, nullptr);

    std::unique_ptr<VideoDecoder> decoder = VideoDecoder::create(kEncoding);
    ASSERT_NE(decoder, nullptr);

    encoder->setFrameRate(kFrameRate);
    encoder->setQuality(quality);
    encoder->setBandwidth(bandwidth);

    Screen screen(scale);
    std::vector<quint8> reference;

    for (auto step = steps.cbegin(); step != steps.cend(); ++step)
    {
        const bool is_known = std::find(steps.cbegin(), step, *step) != step;

        WindowSwitchResult current;
        double now_ms = 0;
        bool is_sharp = false;

        screen.showWindow(*step);

        for (int i = 0; i < kMaxFramesPerStep && (i == 0 || encoder->isTopOffRequired()); ++i)
        {
            proto::video::Packet packet;

            const CpuUsage cpu_before = processCpuUsage();
            const TimePoint start_time = Clock::now();
            const VideoEncoder::Result encode_result = encoder->encode(screen.frame(), &packet);
            const double encode_ms = toMilliSeconds(DurationCast<MicroSeconds>(Clock::now() - start_time));
            current.cycles += static_cast<double>((processCpuUsage() - cpu_before).cycles);

            if (encode_result == VideoEncoder::Result::SKIPPED)
            {
                now_ms += kFrameMs;
                continue;
            }

            ASSERT_EQ(encode_result, VideoEncoder::Result::SUCCESS);
            ASSERT_EQ(decoder->decode(packet), VideoDecoder::Result::SUCCESS);

            const double psnr = framePsnr(*screen.frame(), decoder->frame(), &reference);
            const double bytes = static_cast<double>(packet.data().size());
            const double frame_ms = encode_ms + bytes * 1000.0 / static_cast<double>(bandwidth);

            if (i == 0)
            {
                current.first_frame_bytes = bytes;
                current.first_frame_psnr = psnr;
                current.first_frame_ms = encode_ms;
            }

            if (!is_sharp)
            {
                is_sharp = psnr >= kSharpPsnr;
                current.sharp_ms = now_ms + frame_ms;
            }

            now_ms += std::max(frame_ms, kFrameMs);
            current.bytes += bytes;

            encoder->setEncodeBuffer(std::move(*packet.mutable_data()));
            *screen.frame()->updatedRegion() = Region();
        }

        result->all_steps_bytes += current.bytes;

        if (!is_known)
            continue;

        ++result->count;
        result->first_frame_bytes += current.first_frame_bytes;
        result->first_frame_psnr += current.first_frame_psnr;
        result->first_frame_ms += current.first_frame_ms;
        result->sharp_ms += current.sharp_ms;
        result->bytes += current.bytes;
        result->cycles += current.cycles;
    }
}

//--------------------------------------------------------------------------------------------------
// Encodes |activity|. The loop does what ScreenWorker does. The loop captures at the frame rate of
// the bandwidth. The loop does not capture while the channel has a backlog. The loop encodes only a
// change of the screen or the top-off. The PSNR is of |area|. The coordinates, the width and the
// height of |area| must be even numbers.
void runActivity(int scale, qint64 bandwidth, Activity* activity, const QRect& area, ActivityResult* result,
                 quint32 quality = 0)
{
    const int frame_rate = captureFrameRate(bandwidth);
    const int tick_ms = 1000 / frame_rate;
    const double tick_bytes = static_cast<double>(bandwidth) * tick_ms / 1000.0;

    // At a constant quantizer the channel has no limit. Thus two encoders encode the same frames.
    const double backlog_limit =
        (quality != 0) ? std::numeric_limits<double>::max() : static_cast<double>(bandwidth) * kBacklogBudget;

    std::unique_ptr<VideoEncoder> encoder = VideoEncoder::create(kEncoding);
    ASSERT_NE(encoder, nullptr);

    std::unique_ptr<VideoDecoder> decoder = VideoDecoder::create(kEncoding);
    ASSERT_NE(decoder, nullptr);

    encoder->setFrameRate(frame_rate);
    encoder->setQuality(quality);
    encoder->setBandwidth(bandwidth);

    Screen screen(scale);
    activity->update(&screen, 0);

    // The key frame and its top-off are not in the result.
    for (int i = 0; i < 5 * frame_rate && (i == 0 || encoder->isTopOffRequired()); ++i)
    {
        proto::video::Packet packet;
        const VideoEncoder::Result encode_result = encoder->encode(screen.frame(), &packet);
        if (encode_result == VideoEncoder::Result::SKIPPED)
            continue;

        ASSERT_EQ(encode_result, VideoEncoder::Result::SUCCESS);
        ASSERT_EQ(decoder->decode(packet), VideoDecoder::Result::SUCCESS);

        encoder->setEncodeBuffer(std::move(*packet.mutable_data()));
        *screen.frame()->updatedRegion() = Region();
    }

    std::vector<quint8> reference;
    double backlog = 0;
    int last_change_ms = 0;

    const int end_ms = kActivityStartMs + activity->durationMs() + kSettleMs;

    result->duration_ms = activity->durationMs();

    for (int time_ms = tick_ms; time_ms < end_ms; time_ms += tick_ms)
    {
        backlog = std::max(0.0, backlog - tick_bytes);
        if (backlog > backlog_limit)
        {
            ++result->skipped_ticks;
            continue;
        }

        const bool is_changed = activity->update(&screen, time_ms);
        if (!is_changed && !encoder->isTopOffRequired())
        {
            if (activity->isFinished(time_ms))
                break;
            continue;
        }

        proto::video::Packet packet;

        const CpuUsage cpu_before = processCpuUsage();
        const TimePoint start_time = Clock::now();
        const VideoEncoder::Result encode_result = encoder->encode(screen.frame(), &packet);
        const double encode_ms = toMilliSeconds(DurationCast<MicroSeconds>(Clock::now() - start_time));
        result->cpu += processCpuUsage() - cpu_before;

        if (encode_result == VideoEncoder::Result::SKIPPED)
            continue;

        ASSERT_EQ(encode_result, VideoEncoder::Result::SUCCESS);
        ASSERT_EQ(decoder->decode(packet), VideoDecoder::Result::SUCCESS);

        const double psnr = areaPsnr(*screen.frame(), decoder->frame(), area, &reference);
        const double bytes = static_cast<double>(packet.data().size());

        if (is_changed)
        {
            ++result->changed_frames;
            result->changed_psnr += psnr;
            result->min_changed_psnr = std::min(result->min_changed_psnr, psnr);
            last_change_ms = time_ms;
        }
        else
        {
            ++result->top_off_frames;
        }

        backlog += bytes;
        result->bytes += bytes;
        result->encode_ms += encode_ms;
        result->max_encode_ms = std::max(result->max_encode_ms, encode_ms);
        result->sharp_ms = time_ms - last_change_ms;
        result->last_psnr = psnr;

        encoder->setEncodeBuffer(std::move(*packet.mutable_data()));
        *screen.frame()->updatedRegion() = Region();
    }
}

//--------------------------------------------------------------------------------------------------
void runActivityCurve(int scale, const std::string& name, const QRect& area,
                      const std::function<std::unique_ptr<Activity>()>& create)
{
    RateCurve curve;

    for (quint32 quality : kCurveQualities)
    {
        const std::unique_ptr<Activity> activity = create();
        ActivityResult result;
        ASSERT_NO_FATAL_FAILURE(runActivity(scale, kCurveBandwidth, activity.get(), area, &result, quality));
        ASSERT_GT(result.changed_frames, 0);

        curve.emplace_back(RatePoint { result.bytes, result.changed_psnr / result.changed_frames });
    }

    printCurve(name, curve);
}

//--------------------------------------------------------------------------------------------------
void printActivityTitle(const char* activity, int scale)
{
    const QSize screen_size = kScreenSize * scale;

    std::cout << std::endl
              << "=== " << activity << ": " << screen_size.width() << "x" << screen_size.height() << ", "
              << kActivityMs / 1000 << " s of the activity, " << QThread::idealThreadCount()
              << " logical CPUs ===" << std::endl
              << "The capture and the encoding are as in ScreenWorker. change: encoded frames with a change of"
              << std::endl
              << "the screen. top-off: encoded frames without a change. skipped: captures that the backlog of"
              << std::endl
              << "the channel stopped. KB/s, Mc/s: for one second of the activity, with the top-off after it."
              << std::endl
              << "Mc: millions of CPU cycles of the process. dB: PSNR of the area of the activity in the frames"
              << std::endl
              << "with a change. sharp: ms from the last change to the end of the top-off." << std::endl;
}

//--------------------------------------------------------------------------------------------------
void printActivityHeader(qint64 bandwidth, const char* name)
{
    std::cout << "=== Bandwidth " << bandwidth / 1024 << " KB/s, " << captureFrameRate(bandwidth) << " fps";
    if (name)
        std::cout << ", " << name;
    std::cout << " ===" << std::endl << std::endl;

    printHeader({ "change", "top-off", "skipped", "KB/s", "Mc/s", "avg ms", "max ms", "dB", "min dB", "sharp",
                  "end dB" });
}

//--------------------------------------------------------------------------------------------------
void printActivity(const char* name, const ActivityResult& result)
{
    const double seconds = result.duration_ms / 1000.0;
    const int frames = result.changed_frames + result.top_off_frames;

    std::cout << std::left << std::setw(13) << name << std::right;

    printValue(result.changed_frames, 0);
    printValue(result.top_off_frames, 0);
    printValue(result.skipped_ticks, 0);
    printValue(result.bytes / 1024.0 / seconds, 1);
    printCycles(static_cast<double>(result.cpu.cycles) / seconds, 1);
    printValue(result.encode_ms / frames, 2);
    printValue(result.max_encode_ms, 2);
    printValue(result.changed_psnr / result.changed_frames, 2);
    printValue(result.min_changed_psnr, 2);
    printValue(result.sharp_ms, 0);
    printValue(result.last_psnr, 2);
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
// Encodes |kFramesPerScenario| frames after the key frame and its top-off. With |block| one 16x16
// block in the middle of the screen changes in every frame, otherwise nothing changes.
void runFrameCost(const QSize& size, bool block, double* cycles, double* time_ms, double* bytes)
{
    std::unique_ptr<VideoEncoder> encoder = VideoEncoder::create(kEncoding);
    ASSERT_NE(encoder, nullptr);

    encoder->setBandwidth(768 * 1024);
    encoder->setFrameRate(kFrameRate);

    std::unique_ptr<Frame> frame = FrameAligned::create(size, 32);
    PseudoRandom random(7);
    for (int y = 0; y < size.height(); ++y)
    {
        quint32* row = reinterpret_cast<quint32*>(frame->frameDataAtPos(0, y));
        for (int x = 0; x < size.width(); ++x)
        {
            const quint32 value = 0xA0 + (random.next() >> 27);
            row[x] = 0xFF000000 | (value << 16) | (value << 8) | value;
        }
    }

    *frame->updatedRegion() += QRect(QPoint(0, 0), size);

    proto::video::Packet key_packet;
    ASSERT_EQ(encoder->encode(frame.get(), &key_packet), VideoEncoder::Result::SUCCESS);
    encoder->setEncodeBuffer(std::move(*key_packet.mutable_data()));
    *frame->updatedRegion() = Region();

    VideoEncoder::Result encode_result = VideoEncoder::Result::SKIPPED;

    while (encode_result == VideoEncoder::Result::SKIPPED || encoder->isTopOffRequired())
    {
        proto::video::Packet packet;
        encode_result = encoder->encode(frame.get(), &packet);
        if (encode_result == VideoEncoder::Result::SKIPPED)
            continue;

        ASSERT_EQ(encode_result, VideoEncoder::Result::SUCCESS);
        encoder->setEncodeBuffer(std::move(*packet.mutable_data()));
    }

    const QRect block_rect(QPoint((size.width() / 2) & ~15, (size.height() / 2) & ~15), QSize(16, 16));
    MicroSeconds total_time(0);
    size_t total_bytes = 0;

    const CpuUsage cpu_before = processCpuUsage();

    for (int i = 0; i < kFramesPerScenario; ++i)
    {
        if (block)
        {
            for (int y = block_rect.top(); y <= block_rect.bottom(); ++y)
            {
                quint32* row = reinterpret_cast<quint32*>(frame->frameDataAtPos(block_rect.left(), y));
                for (int x = 0; x < block_rect.width(); ++x)
                    row[x] ^= 0x00FFFFFF;
            }

            *frame->updatedRegion() += block_rect;
        }

        proto::video::Packet packet;

        const TimePoint start_time = Clock::now();
        ASSERT_EQ(encoder->encode(frame.get(), &packet), VideoEncoder::Result::SUCCESS);
        total_time += DurationCast<MicroSeconds>(Clock::now() - start_time);

        total_bytes += packet.data().size();
        encoder->setEncodeBuffer(std::move(*packet.mutable_data()));
        *frame->updatedRegion() = Region();
    }

    const CpuUsage cpu = processCpuUsage() - cpu_before;

    *cycles = static_cast<double>(cpu.cycles) / kFramesPerScenario;
    *time_ms = toMilliSeconds(total_time) / kFramesPerScenario;
    *bytes = static_cast<double>(total_bytes) / kFramesPerScenario;
}

//--------------------------------------------------------------------------------------------------
void encodeScenario(qint64 bandwidth, const Scenario& scenario, std::vector<proto::video::Packet>* packets)
{
    std::unique_ptr<VideoEncoder> encoder = VideoEncoder::create(kEncoding);
    ASSERT_NE(encoder, nullptr);

    encoder->setBandwidth(bandwidth);
    encoder->setFrameRate(kFrameRate);

    Screen screen(1);

    for (int i = 0; i <= kFramesPerScenario; ++i)
    {
        if (i != 0)
            (screen.*scenario.step)();

        proto::video::Packet packet;
        ASSERT_EQ(encoder->encode(screen.frame(), &packet), VideoEncoder::Result::SUCCESS);
        packets->push_back(std::move(packet));

        *screen.frame()->updatedRegion() = Region();
    }
}

//--------------------------------------------------------------------------------------------------
// Decodes |packets| with a new decoder several times and keeps the fastest pass.
void decodeScenario(const std::vector<proto::video::Packet>& packets, RunResult* result)
{
    const int kPasses = 3;
    double best_time_ms = 0;

    for (int pass = 0; pass < kPasses; ++pass)
    {
        std::unique_ptr<VideoDecoder> decoder = VideoDecoder::create(kEncoding);
        ASSERT_NE(decoder, nullptr);

        RunResult run;
        run.scenario = result->scenario;

        for (size_t i = 0; i < packets.size(); ++i)
        {
            const CpuUsage cpu_before = processCpuUsage();
            const TimePoint start_time = Clock::now();
            const VideoDecoder::Result decode_result = decoder->decode(packets[i]);
            const MicroSeconds decode_time = DurationCast<MicroSeconds>(Clock::now() - start_time);
            const CpuUsage cpu = processCpuUsage() - cpu_before;

            ASSERT_EQ(decode_result, VideoDecoder::Result::SUCCESS);

            if (i == 0)
            {
                run.key_frame_bytes = packets[i].data().size();
                run.key_frame_time = decode_time;
                run.key_frame_cpu = cpu;
            }
            else
            {
                run.delta_bytes += packets[i].data().size();
                run.delta_times.push_back(decode_time);
                run.delta_cpu += cpu;
            }
        }

        double time_ms = toMilliSeconds(run.key_frame_time);
        for (MicroSeconds time : run.delta_times)
            time_ms += toMilliSeconds(time);

        if (pass == 0 || time_ms < best_time_ms)
        {
            best_time_ms = time_ms;
            *result = std::move(run);
        }
    }
}

//--------------------------------------------------------------------------------------------------
void printDecodeRun(const RunResult& result)
{
    std::vector<MicroSeconds> times = result.delta_times;
    std::sort(times.begin(), times.end());

    MicroSeconds delta_time(0);
    for (MicroSeconds time : times)
        delta_time += time;

    const double frames = static_cast<double>(times.size());
    const double cpu_ms = cpuMilliSeconds(result.delta_cpu);

    std::cout << std::left << std::setw(13) << result.scenario << std::right;

    printValue(static_cast<double>(result.key_frame_bytes) / 1024.0, 1);
    printValue(toMilliSeconds(result.key_frame_time), 2);
    printCycles(static_cast<double>(result.key_frame_cpu.cycles), 1);
    printValue(static_cast<double>(result.delta_bytes) / frames, 0);
    printValue(toMilliSeconds(delta_time) / frames, 3);
    printValue(toMilliSeconds(times[std::min(times.size() - 1, times.size() * 95 / 100)]), 2);
    printValue(toMilliSeconds(times.back()), 2);
    printValue(cpu_ms / frames, 3);
    printValue(cpu_ms / toMilliSeconds(delta_time), 2);
    printCycles(static_cast<double>(result.delta_cpu.cycles) / frames, 2);
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void printDecodeTotals(const char* name, const Totals& totals)
{
    std::cout << std::left << std::setw(13) << name << std::right;

    printValue(totals.time_ms, 1);
    printValue(totals.cpu_ms, 1);
    printCycles(totals.cycles, 0);
    std::cout << std::endl;
}

#if defined(Q_OS_WINDOWS)
//--------------------------------------------------------------------------------------------------
// Samples the instruction pointers of the other threads of the process that spent cycles since the
// previous pass. A thread is suspended only while its context is read, and nothing is allocated then:
// a suspended thread may hold the heap lock.
class Sampler
{
public:
    Sampler() { samples_.reserve(kMaxSamples); }
    ~Sampler() { stop(); }

    void start()
    {
        timeBeginPeriod(1);
        thread_ = std::thread(&Sampler::run, this);
    }

    void stop()
    {
        if (!thread_.joinable())
            return;

        stopping_ = true;
        thread_.join();
        timeEndPeriod(1);
    }

    // Prints the functions with the most samples.
    void print(size_t count) const;

private:
    struct Target
    {
        DWORD id;
        HANDLE handle;
        ULONG64 cycles;
    };

    void run();
    void updateTargets(std::vector<Target>* targets) const;

    static const size_t kMaxSamples = 1 << 22;

    std::vector<DWORD64> samples_;
    std::atomic<bool> stopping_ { false };
    std::thread thread_;
};

//--------------------------------------------------------------------------------------------------
void Sampler::updateTargets(std::vector<Target>* targets) const
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return;

    THREADENTRY32 entry;
    entry.dwSize = sizeof(entry);

    for (BOOL ok = Thread32First(snapshot, &entry); ok; ok = Thread32Next(snapshot, &entry))
    {
        if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId())
            continue;

        const bool known = std::any_of(targets->begin(), targets->end(),
                                       [&](const Target& target) { return target.id == entry.th32ThreadID; });
        if (known)
            continue;

        HANDLE handle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                   entry.th32ThreadID);
        if (handle)
            targets->push_back({ entry.th32ThreadID, handle, 0 });
    }

    CloseHandle(snapshot);
}

//--------------------------------------------------------------------------------------------------
void Sampler::run()
{
    std::vector<Target> targets;

    for (int pass = 0; !stopping_; ++pass)
    {
        if (pass % 20 == 0)
            updateTargets(&targets);

        for (Target& target : targets)
        {
            ULONG64 cycles = 0;
            if (!QueryThreadCycleTime(target.handle, &cycles) || cycles == target.cycles)
                continue;
            target.cycles = cycles;

            if (SuspendThread(target.handle) == static_cast<DWORD>(-1))
                continue;

            CONTEXT context;
            memset(&context, 0, sizeof(context));
            context.ContextFlags = CONTEXT_CONTROL;

            if (GetThreadContext(target.handle, &context) && samples_.size() < kMaxSamples)
            {
                DWORD64 address = 0;
#if defined(Q_PROCESSOR_X86_64)
                address = context.Rip;
#elif defined(Q_PROCESSOR_ARM_64)
                address = context.Pc;
#endif
                samples_.push_back(address);
            }

            ResumeThread(target.handle);
        }

        Sleep(1);
    }

    for (const Target& target : targets)
        CloseHandle(target.handle);
}

//--------------------------------------------------------------------------------------------------
void Sampler::print(size_t count) const
{
    HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);

    std::unordered_map<DWORD64, std::string> names;
    std::map<std::string, size_t> counts;
    std::vector<char> buffer(sizeof(SYMBOL_INFO) + MAX_SYM_NAME);

    for (DWORD64 address : samples_)
    {
        auto name = names.find(address);
        if (name == names.end())
        {
            std::fill(buffer.begin(), buffer.end(), 0);
            SYMBOL_INFO* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer.data());
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = MAX_SYM_NAME;

            DWORD64 displacement = 0;
            name = names.emplace(address, SymFromAddr(process, address, &displacement, symbol) ? symbol->Name : "?")
                       .first;
        }

        ++counts[name->second];
    }

    SymCleanup(process);

    std::vector<std::pair<std::string, size_t>> sorted(counts.begin(), counts.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

    const double total = static_cast<double>(samples_.size());
    double sum = 0;

    std::cout << "samples: " << samples_.size() << std::endl;
    for (size_t i = 0; i < std::min(count, sorted.size()); ++i)
    {
        sum += static_cast<double>(sorted[i].second);
        std::cout << std::setw(7) << std::fixed << std::setprecision(1)
                  << static_cast<double>(sorted[i].second) * 100.0 / total << "%" << std::setw(7)
                  << sum * 100.0 / total << "%  " << sorted[i].first << std::endl;
    }
}
#endif // defined(Q_OS_WINDOWS)

//--------------------------------------------------------------------------------------------------
void runSessionStartBenchmark(int scale)
{
    const QSize screen_size = kScreenSize * scale;
    const qint64 start_bandwidths[] = { 0, 32 * 1024 };

    std::cout << std::endl
              << "=== Session start: " << screen_size.width() << "x" << screen_size.height() << ", " << kFrameRate
              << " fps, typing for 5 s and a pause of 2 s, the bandwidth starts at 32 KB/s and grows by a fifth"
              << " every second ===" << std::endl
              << "start: the bandwidth the encoder has for the first key frame (0 is unknown). The second key frame"
              << std::endl
              << "is requested 0.6 s after the first one. type dB: the end of typing, last dB: the end of the pause."
              << std::endl
              << "idle KB: what goes out in the pause. PSNR (dB) of the whole screen." << std::endl << std::endl;

    std::cout << std::left << std::setw(13) << "start KB/s" << std::right;
    for (const char* column : { "key1 KB", "key1 dB", "key2 KB", "key2 dB", "type dB", "last dB", "idle KB",
                                "all KB" })
        std::cout << std::setw(8) << column;
    std::cout << std::endl;

    const int kRequestedKeyFrame = 14;

    for (qint64 start_bandwidth : start_bandwidths)
    {
        SessionStartResult result;
        ASSERT_NO_FATAL_FAILURE(runKeyFrames(scale, start_bandwidth, true, kRequestedKeyFrame, &result));

        std::cout << std::left << std::setw(13) << start_bandwidth / 1024 << std::right;

        printValue(static_cast<double>(result.first_key_frame_bytes) / 1024.0, 1);
        printValue(result.first_key_frame_psnr, 2);
        printValue(static_cast<double>(result.second_key_frame_bytes) / 1024.0, 1);
        printValue(result.second_key_frame_psnr, 2);
        printValue(result.typed_frame_psnr, 2);
        printValue(result.last_frame_psnr, 2);
        printValue(static_cast<double>(result.pause_bytes) / 1024.0, 0);
        printValue(static_cast<double>(result.bytes) / 1024.0, 0);
        std::cout << std::endl;
    }

    std::cout << std::endl;
    ASSERT_NO_FATAL_FAILURE(runKeyFramesCurve(scale, "session start", kRequestedKeyFrame));
}

//--------------------------------------------------------------------------------------------------
void runKeyFrameRequestBenchmark(int scale)
{
    const QSize screen_size = kScreenSize * scale;
    const int kRequestedKeyFrame = 3 * kFrameRate;

    std::cout << std::endl
              << "=== Requested key frame: " << screen_size.width() << "x" << screen_size.height() << ", "
              << kFrameRate << " fps, typing for 5 s and a pause of 2 s on a steady bandwidth, a key frame is"
              << " requested at 3 s ==="
              << std::endl
              << "key2 budget: the size of the requested key frame in frame budgets (bandwidth / fps). key2 ms: the"
              << std::endl
              << "time to send it. 1s KB: what goes out in the second from it. type dB: the end of typing, last dB:"
              << std::endl
              << "the end of the pause. PSNR (dB) of the whole screen." << std::endl << std::endl;

    std::cout << std::left << std::setw(13) << "bw KB/s" << std::right;
    for (const char* column :
         { "key1 KB", "key1 dB", "key2 KB", "key2 dB", "budget", "key2 ms", "1s KB", "type dB", "last dB" })
        std::cout << std::setw(8) << column;
    std::cout << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        SessionStartResult result;
        ASSERT_NO_FATAL_FAILURE(runKeyFrames(scale, bandwidth, false, kRequestedKeyFrame, &result));

        const double key_frame_bytes = static_cast<double>(result.second_key_frame_bytes);

        std::cout << std::left << std::setw(13) << bandwidth / 1024 << std::right;

        printValue(static_cast<double>(result.first_key_frame_bytes) / 1024.0, 1);
        printValue(result.first_key_frame_psnr, 2);
        printValue(key_frame_bytes / 1024.0, 1);
        printValue(result.second_key_frame_psnr, 2);
        printValue(key_frame_bytes * kFrameRate / static_cast<double>(bandwidth), 1);
        printValue(key_frame_bytes * 1000.0 / static_cast<double>(bandwidth), 0);
        printValue(static_cast<double>(result.second_after_key_frame_bytes) / 1024.0, 1);
        printValue(result.typed_frame_psnr, 2);
        printValue(result.last_frame_psnr, 2);
        std::cout << std::endl;
    }

    std::cout << std::endl;
    ASSERT_NO_FATAL_FAILURE(runKeyFramesCurve(scale, "key frame request", kRequestedKeyFrame));
}

//--------------------------------------------------------------------------------------------------
void runWindowSwitchBenchmark(int scale)
{
    const QSize screen_size = kScreenSize * scale;
    std::vector<WindowStep> switch_steps;
    std::vector<WindowStep> dialog_steps;
    for (int i = 0; i < 4; ++i)
    {
        switch_steps.emplace_back(WindowStep { 11, 0, false });
        switch_steps.emplace_back(WindowStep { 12, 0, false });
        dialog_steps.emplace_back(WindowStep { 11, 0, false });
        dialog_steps.emplace_back(WindowStep { 11, 0, true });
    }

    std::vector<WindowStep> edit_steps;
    for (int i = 0; i <= 30; ++i)
    {
        if (i % 10 == 0)
        {
            edit_steps.emplace_back(WindowStep { 11, 0, false });
            edit_steps.emplace_back(WindowStep { 12, 0, false });
        }

        edit_steps.emplace_back(WindowStep { 13, i, false });
    }

    const std::pair<const char*, const std::vector<WindowStep>&> scenarios[] =
    {
        { "switch", switch_steps },
        { "dialog", dialog_steps },
        { "after_edits", edit_steps }
    };

    std::cout << std::endl
              << "=== Window switch: " << screen_size.width() << "x" << screen_size.height() << ", " << kFrameRate
              << " fps, the average of the steps that show a known picture again ===" << std::endl
              << "switch: two windows in turn. dialog: a dialog opens and closes. after_edits: two windows after ten"
              << std::endl
              << "small edits in the third one. KB, dB, ms: the first frame. 40dB ms: the time until 40 dB with the"
              << std::endl
              << "encoding and the channel. all KB, Mc: up to the end of the top-off. PSNR (dB) of the whole screen."
              << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        std::cout << "=== Bandwidth " << bandwidth / 1024 << " KB/s ===" << std::endl << std::endl;
        printHeader({ "KB", "dB", "ms", "40dB ms", "all KB", "Mc" });

        for (const auto& [name, steps] : scenarios)
        {
            WindowSwitchResult result;
            ASSERT_NO_FATAL_FAILURE(runWindowSwitch(scale, bandwidth, steps, &result));
            ASSERT_GT(result.count, 0);

            std::cout << std::left << std::setw(13) << name << std::right;

            printValue(result.first_frame_bytes / 1024.0 / result.count, 1);
            printValue(result.first_frame_psnr / result.count, 2);
            printValue(result.first_frame_ms / result.count, 2);
            printValue(result.sharp_ms / result.count, 0);
            printValue(result.bytes / 1024.0 / result.count, 1);
            printCycles(result.cycles / result.count, 0);
            std::cout << std::endl;
        }

        std::cout << std::endl;
    }

    printCurveHeader();

    for (const auto& [name, steps] : scenarios)
    {
        RateCurve curve;

        for (quint32 quality : kCurveQualities)
        {
            WindowSwitchResult result;
            ASSERT_NO_FATAL_FAILURE(runWindowSwitch(scale, kCurveBandwidth, steps, &result, quality));
            ASSERT_GT(result.count, 0);

            // The steps that show a known picture have almost no bytes at a constant quantizer.
            curve.emplace_back(RatePoint { result.all_steps_bytes, result.first_frame_psnr / result.count });
        }

        printCurve(name, curve);
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runScrollBenchmark(int scale)
{
    const QRect text_area = textArea(scaledRect(kEditorRect, scale), scale);

    // One notch at an interval, and groups of notches as one move of a finger makes them.
    const WheelPattern patterns[] =
    {
        { "500 ms", 1, 0, 500 },
        { "250 ms", 1, 0, 250 },
        { "150 ms", 1, 0, 150 },
        { "100 ms", 1, 0, 100 },
        { "50 ms", 1, 0, 50 },
        { "25 ms", 1, 0, 25 },
        { "4x50+400", 4, 50, 400 }
    };

    printActivityTitle("Scroll", scale);
    std::cout << "scenario: the time between the notches of the mouse wheel. 4x50+400: 4 notches with 50 ms between"
              << std::endl
              << "them, then 400 ms. editor: one notch moves the text by " << kWheelScrollLines
              << " lines immediately. browser: one notch" << std::endl
              << "moves the text by " << kBrowserNotchPixels * scale << " pixels with the animation of Chromium."
              << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        for (bool smooth : { false, true })
        {
            printActivityHeader(bandwidth, smooth ? "browser" : "editor");

            for (const WheelPattern& pattern : patterns)
            {
                ScrollActivity activity(smooth, pattern);
                ActivityResult result;
                ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, text_area, &result));
                ASSERT_GT(result.changed_frames, 0);

                printActivity(pattern.name, result);
            }

            std::cout << std::endl;
        }
    }

    printCurveHeader();

    for (bool smooth : { false, true })
    {
        for (const WheelPattern& pattern : patterns)
        {
            const std::string name = std::string(smooth ? "browser " : "editor ") + pattern.name;
            ASSERT_NO_FATAL_FAILURE(runActivityCurve(
                scale, name, text_area, [&] { return std::make_unique<ScrollActivity>(smooth, pattern); }));
        }
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runTypingBenchmark(int scale)
{
    const QRect text_area = textArea(scaledRect(kEditorRect, scale), scale);

    const std::pair<const char*, int> patterns[] =
    {
        { "300 ms", 300 },
        { "150 ms", 150 },
        { "75 ms", 75 },
        { "key repeat", kKeyRepeatMs },
        { "caret only", 0 }
    };

    printActivityTitle("Typing", scale);
    std::cout << "scenario: the time between the characters. key repeat: the user holds a key. caret only: the user"
              << std::endl
              << "does not type. The caret blinks each " << kCaretBlinkMs << " ms while the user does not type."
              << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        printActivityHeader(bandwidth, nullptr);

        for (const auto& [name, key_ms] : patterns)
        {
            TypingActivity activity(key_ms);
            ActivityResult result;
            ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, text_area, &result));
            ASSERT_GT(result.changed_frames, 0);

            printActivity(name, result);
        }

        std::cout << std::endl;
    }

    printCurveHeader();

    for (const auto& pattern : patterns)
    {
        ASSERT_NO_FATAL_FAILURE(runActivityCurve(
            scale, pattern.first, text_area, [&] { return std::make_unique<TypingActivity>(pattern.second); }));
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runWindowDragBenchmark(int scale)
{
    const int kPauseMs = 300;
    const std::pair<const char*, int> patterns[] =
    {
        { "2000 ms", 2000 },
        { "800 ms", 800 },
        { "400 ms", 400 },
        { "200 ms", 200 }
    };

    printActivityTitle("Window drag", scale);
    std::cout << "scenario: the time of one move of a window of " << kDragWindowSize.width() * scale << "x"
              << kDragWindowSize.height() * scale << " pixels across "
              << (kDragArea.width() - kDragWindowSize.width() - 40) * scale << "x"
              << (kDragArea.height() - kDragWindowSize.height() - 40) * scale << " pixels." << std::endl
              << "The window does not move for " << kPauseMs << " ms between the moves." << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        printActivityHeader(bandwidth, nullptr);

        for (const auto& [name, move_ms] : patterns)
        {
            DragActivity activity(move_ms, kPauseMs);
            ActivityResult result;
            ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, scaledRect(kDragArea, scale), &result));
            ASSERT_GT(result.changed_frames, 0);

            printActivity(name, result);
        }

        std::cout << std::endl;
    }

    printCurveHeader();

    for (const auto& pattern : patterns)
    {
        ASSERT_NO_FATAL_FAILURE(runActivityCurve(scale, pattern.first, scaledRect(kDragArea, scale), [&]
        {
            return std::make_unique<DragActivity>(pattern.second, kPauseMs);
        }));
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runVideoBenchmark(int scale)
{
    const std::pair<const char*, int> patterns[] =
    {
        { "24 fps", 24 },
        { "25 fps", 25 },
        { "30 fps", 30 },
        { "60 fps", 60 }
    };

    printActivityTitle("Video", scale);
    std::cout << "scenario: the frame rate of a video in a player of " << kVideoRect.width() * scale << "x"
              << kVideoRect.height() * scale << " pixels." << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        printActivityHeader(bandwidth, nullptr);

        for (const auto& [name, frame_rate] : patterns)
        {
            VideoActivity activity(frame_rate);
            ActivityResult result;
            ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, scaledRect(kVideoRect, scale), &result));
            ASSERT_GT(result.changed_frames, 0);

            printActivity(name, result);
        }

        std::cout << std::endl;
    }

    printCurveHeader();

    for (const auto& pattern : patterns)
    {
        ASSERT_NO_FATAL_FAILURE(runActivityCurve(scale, pattern.first, scaledRect(kVideoRect, scale), [&]
        {
            return std::make_unique<VideoActivity>(pattern.second);
        }));
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runWindowCycleBenchmark(int scale)
{
    const QSize screen_size = kScreenSize * scale;
    const QRect text_area = textArea(scaledRect(kEditorRect, scale), scale);
    const WindowHabit habits[] =
    {
        { "quick", 1000, false, { { 300, 1 }, { 450, 1 }, { 600, 1 } }, 0, 0 },
        { "reading", 4000, false, { { 500, 1 }, { 650, 1 }, { 800, 1 }, { 2000, 1 }, { 2150, 1 }, { 3000, 1 } }, 0, 0 },
        { "smooth", 4000, true, { { 500, 1 }, { 650, 1 }, { 800, 1 }, { 2000, 1 }, { 3000, 1 } }, 0, 0 },
        { "back", 4000, false, { { 500, 1 }, { 700, 1 }, { 900, 1 }, { 2000, -1 }, { 2200, -1 }, { 2400, -1 } }, 0, 0 },
        { "dialog", 4000, false, { { 500, 1 }, { 650, 1 }, { 3000, 1 } }, 1500, 2300 }
    };

    std::cout << std::endl
              << "=== Window cycle: " << screen_size.width() << "x" << screen_size.height() << ", "
              << QThread::idealThreadCount() << " logical CPUs ===" << std::endl
              << "The user goes through the windows " << kWindowVisits << " times and scrolls each window. "
              << kChangedLinePercent << " percent of the lines" << std::endl
              << "change while the user does not see the window. The columns are as in the other activities."
              << std::endl
              << "quick: 3 notches in 1 s. reading: 6 notches with pauses in 4 s. smooth: the animation of Chromium."
              << std::endl
              << "back: 3 notches down and 3 up. dialog: a dialog opens and closes." << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        for (int windows : { 1, 2, 4, 7 })
        {
            const std::string name = "windows: " + std::to_string(windows);
            printActivityHeader(bandwidth, name.c_str());

            for (const WindowHabit& habit : habits)
            {
                WindowCycleActivity activity(windows, habit);
                ActivityResult result;
                ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, text_area, &result));
                ASSERT_GT(result.changed_frames, 0);

                printActivity(habit.name, result);
            }

            std::cout << std::endl;
        }
    }

    printCurveHeader();

    for (int windows : { 1, 2, 4, 7 })
    {
        for (const WindowHabit& habit : habits)
        {
            const std::string name = "windows: " + std::to_string(windows) + " " + habit.name;
            ASSERT_NO_FATAL_FAILURE(runActivityCurve(
                scale, name, text_area, [&] { return std::make_unique<WindowCycleActivity>(windows, habit); }));
        }
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runPageDownBenchmark(int scale)
{
    const QRect window = scaledRect(kMaximizedRect, scale);

    printActivityTitle("Page Down", scale);
    std::cout << "scenario: a window of " << window.width() << "x" << window.height() << " pixels shows a table of"
              << " numbers. The user holds the Page Down key." << std::endl
              << "The window shows a new page each " << kKeyRepeatMs << " ms." << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        printActivityHeader(bandwidth, nullptr);

        PageDownActivity activity;
        ActivityResult result;
        ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, textArea(window, scale), &result));
        ASSERT_GT(result.changed_frames, 0);

        printActivity("page down", result);
        std::cout << std::endl;
    }

    printCurveHeader();
    ASSERT_NO_FATAL_FAILURE(runActivityCurve(
        scale, "page down", textArea(window, scale), [] { return std::make_unique<PageDownActivity>(); }));
    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runFullVideoBenchmark(int scale)
{
    struct Pattern
    {
        const char* name;
        int frame_rate;
        QPoint pan;
    };

    const Pattern patterns[] =
    {
        { "hand 24 fps", 24, QPoint() },
        { "pan 24 fps", 24, kVideoPan },
        { "pan 60 fps", 60, kVideoPan }
    };
    const QRect screen_rect(QPoint(0, 0), kScreenSize * scale);

    printActivityTitle("Full screen video", scale);
    std::cout << "scenario: the frame rate of a video of " << kFullVideoSize.width() << "x" << kFullVideoSize.height()
              << " pixels that fills the screen." << std::endl
              << "hand: the camera is in the hand of an operator. pan: the camera moves " << kVideoPan.x()
              << "x" << kVideoPan.y() << " pixels in one second." << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        printActivityHeader(bandwidth, nullptr);

        for (const Pattern& pattern : patterns)
        {
            FullVideoActivity activity(pattern.frame_rate, pattern.pan);
            ActivityResult result;
            ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, screen_rect, &result));
            ASSERT_GT(result.changed_frames, 0);

            printActivity(pattern.name, result);
        }

        std::cout << std::endl;
    }

    printCurveHeader();

    for (const Pattern& pattern : patterns)
    {
        ASSERT_NO_FATAL_FAILURE(runActivityCurve(scale, pattern.name, screen_rect, [&]
        {
            return std::make_unique<FullVideoActivity>(pattern.frame_rate, pattern.pan);
        }));
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runHorizontalScrollBenchmark(int scale)
{
    const QRect window = scaledRect(kMaximizedRect, scale);
    const QRect text_area = textArea(window, scale);
    const WheelPattern patterns[] =
    {
        { "500 ms", 1, 0, 500 },
        { "150 ms", 1, 0, 150 },
        { "50 ms", 1, 0, 50 },
        { "4x50+400", 4, 50, 400 }
    };

    printActivityTitle("Horizontal scroll", scale);
    std::cout << "scenario: the time between the notches of the mouse wheel. 4x50+400: 4 notches with 50 ms between"
              << std::endl
              << "them, then 400 ms. One notch moves a table of numbers in a window of " << window.width() << "x"
              << window.height() << " pixels" << std::endl
              << "by " << kBrowserNotchPixels * scale << " pixels with the animation of Chromium."
              << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        printActivityHeader(bandwidth, nullptr);

        for (const WheelPattern& pattern : patterns)
        {
            ScrollActivity activity(true, pattern, &Screen::scrollTableTo);
            ActivityResult result;
            ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, text_area, &result));
            ASSERT_GT(result.changed_frames, 0);

            printActivity(pattern.name, result);
        }

        std::cout << std::endl;
    }

    printCurveHeader();

    for (const WheelPattern& pattern : patterns)
    {
        ASSERT_NO_FATAL_FAILURE(runActivityCurve(scale, pattern.name, text_area, [&]
        {
            return std::make_unique<ScrollActivity>(true, pattern, &Screen::scrollTableTo);
        }));
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
void runVideoDragBenchmark(int scale)
{
    const int kPauseMs = 300;
    const std::pair<const char*, int> patterns[] =
    {
        { "2000 ms", 2000 },
        { "800 ms", 800 },
        { "400 ms", 400 }
    };
    const QRect area = scaledRect(
        QRect(kVideoWindowTarget, QSize(kVideoRect.right() + 1 - kVideoWindowTarget.x(),
                                        kVideoRect.bottom() + 1 - kVideoWindowTarget.y())), scale);

    printActivityTitle("Video drag", scale);
    std::cout << "scenario: the time of one move of a player with a video of " << kVideoRect.width() * scale << "x"
              << kVideoRect.height() * scale << " pixels across the editor." << std::endl
              << "The window does not move for " << kPauseMs << " ms between the moves. The video does not stop."
              << std::endl << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        printActivityHeader(bandwidth, nullptr);

        for (const auto& [name, move_ms] : patterns)
        {
            VideoDragActivity activity(move_ms, kPauseMs);
            ActivityResult result;
            ASSERT_NO_FATAL_FAILURE(runActivity(scale, bandwidth, &activity, area, &result));
            ASSERT_GT(result.changed_frames, 0);

            printActivity(name, result);
        }

        std::cout << std::endl;
    }

    printCurveHeader();

    for (const auto& pattern : patterns)
    {
        ASSERT_NO_FATAL_FAILURE(runActivityCurve(scale, pattern.first, area, [&]
        {
            return std::make_unique<VideoDragActivity>(pattern.second, kPauseMs);
        }));
    }

    std::cout << std::endl;
}

} // namespace

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_ScreenContentBenchmark)
{
    std::vector<Totals> all_bandwidths(std::size(kScenarios));

    std::cout << std::endl
              << "=== Screen content: " << kScreenSize.width() << "x" << kScreenSize.height() << ", "
              << kFrameRate << " fps, " << kFramesPerScenario << " delta frames per scenario, "
              << QThread::idealThreadCount() << " logical CPUs ===" << std::endl
              << "key: the first frame of a scenario. Other columns are per delta frame. Mc: millions of CPU"
              << std::endl
              << "cycles of the process. cores: CPU time / encoding time. PSNR (dB) is over all frames."
              << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        std::vector<RunResult> results;

        for (const Scenario& scenario : kScenarios)
        {
            RunResult result;
            ASSERT_NO_FATAL_FAILURE(runScenario(bandwidth, scenario, &result));
            results.push_back(std::move(result));
        }

        std::cout << std::endl << "=== Bandwidth " << bandwidth / 1024 << " KB/s ===" << std::endl << std::endl;

        printHeader({ "key KB", "key ms", "key Mc", "B/frame", "kbit/s", "avg ms", "p95 ms", "max ms", "CPU ms",
                      "cores", "kern %", "Mc", "PSNR", "PSNRmin" });

        std::vector<Totals> scenario_totals;

        for (size_t i = 0; i < results.size(); ++i)
        {
            printRun(results[i]);

            scenario_totals.push_back(totals(results[i]));
            all_bandwidths[i] += scenario_totals[i];
        }

        std::cout << std::endl;
        printTotalsTable(scenario_totals);
    }

    for (Totals& total : all_bandwidths)
        total.psnr /= static_cast<double>(std::size(kBandwidths));

    std::cout << "=== Over all bandwidths ===" << std::endl << std::endl;
    printTotalsTable(all_bandwidths);

    printCurveHeader();

    for (const Scenario& scenario : kScenarios)
    {
        RateCurve curve;

        for (quint32 quality : kCurveQualities)
        {
            RunResult result;
            ASSERT_NO_FATAL_FAILURE(runScenario(kCurveBandwidth, scenario, &result, quality));

            // The key frame is not in the curve.
            const double psnr = std::accumulate(result.psnr.cbegin() + 1, result.psnr.cend(), 0.0);
            curve.emplace_back(RatePoint { static_cast<double>(result.delta_bytes), psnr / kFramesPerScenario });
        }

        printCurve(scenario.name, curve);
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_SessionStartBenchmark)
{
    runSessionStartBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_SessionStart4kBenchmark)
{
    runSessionStartBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_KeyFrameRequestBenchmark)
{
    runKeyFrameRequestBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_KeyFrameRequest4kBenchmark)
{
    runKeyFrameRequestBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_WindowSwitchBenchmark)
{
    runWindowSwitchBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_WindowSwitch4kBenchmark)
{
    runWindowSwitchBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_ScrollBenchmark)
{
    runScrollBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_Scroll4kBenchmark)
{
    runScrollBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_TypingBenchmark)
{
    runTypingBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_Typing4kBenchmark)
{
    runTypingBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_WindowDragBenchmark)
{
    runWindowDragBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_WindowDrag4kBenchmark)
{
    runWindowDragBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_VideoBenchmark)
{
    runVideoBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_Video4kBenchmark)
{
    runVideoBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_WindowCycleBenchmark)
{
    runWindowCycleBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_WindowCycle4kBenchmark)
{
    runWindowCycleBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_PageDownBenchmark)
{
    runPageDownBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_PageDown4kBenchmark)
{
    runPageDownBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_FullVideoBenchmark)
{
    runFullVideoBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_FullVideo4kBenchmark)
{
    runFullVideoBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_HorizontalScrollBenchmark)
{
    runHorizontalScrollBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_HorizontalScroll4kBenchmark)
{
    runHorizontalScrollBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_VideoDragBenchmark)
{
    runVideoDragBenchmark(1);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_VideoDrag4kBenchmark)
{
    runVideoDragBenchmark(kScale4k);
}

//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_FrameCostBenchmark)
{
    const QSize sizes[] = { QSize(1280, 720), QSize(1920, 1080), QSize(2560, 1440), QSize(3840, 2160) };

    std::cout << std::endl
              << "=== Frame cost: " << kFramesPerScenario
              << " frames after the key frame and its top-off at 768 KB/s ===" << std::endl
              << "empty: nothing changes. block: one 16x16 block changes. Mc: millions of CPU cycles of the process"
              << std::endl
              << "per frame." << std::endl << std::endl;

    std::cout << std::left << std::setw(13) << "size" << std::right;
    for (const char* column : { "mode", "Mc", "ms", "B/frame" })
        std::cout << std::setw(8) << column;
    std::cout << std::endl;

    for (const QSize& size : sizes)
    {
        const QString name = QString("%1x%2").arg(size.width()).arg(size.height());

        for (bool block : { false, true })
        {
            double cycles = 0;
            double time_ms = 0;
            double bytes = 0;
            ASSERT_NO_FATAL_FAILURE(runFrameCost(size, block, &cycles, &time_ms, &bytes));

            std::cout << std::left << std::setw(13) << name.toStdString() << std::right << std::setw(8)
                      << (block ? "block" : "empty");
            printCycles(cycles, 2);
            printValue(time_ms, 3);
            printValue(bytes, 0);
            std::cout << std::endl;
        }
    }

    std::cout << std::endl;
}

//--------------------------------------------------------------------------------------------------
TEST(VideoDecoderTest, DISABLED_DecodeBenchmark)
{
    std::cout << std::endl
              << "=== Decoding: " << kScreenSize.width() << "x" << kScreenSize.height() << ", " << kFrameRate
              << " fps, " << kFramesPerScenario << " delta frames per scenario, " << QThread::idealThreadCount()
              << " logical CPUs ===" << std::endl
              << "The streams of the encoder benchmark, each decoded 3 times, the fastest pass is shown. key: the"
              << std::endl
              << "first frame. Other columns are per delta frame. Mc: millions of CPU cycles of the process."
              << std::endl
              << "cores: CPU time / decoding time. The last table sums all frames of a scenario." << std::endl;

    for (qint64 bandwidth : kBandwidths)
    {
        std::vector<RunResult> results;

        for (const Scenario& scenario : kScenarios)
        {
            std::vector<proto::video::Packet> packets;
            ASSERT_NO_FATAL_FAILURE(encodeScenario(bandwidth, scenario, &packets));

            RunResult result;
            result.scenario = scenario.name;
            ASSERT_NO_FATAL_FAILURE(decodeScenario(packets, &result));
            results.push_back(std::move(result));
        }

        std::cout << std::endl << "=== Bandwidth " << bandwidth / 1024 << " KB/s ===" << std::endl << std::endl;

        printHeader({ "key KB", "key ms", "key Mc", "B/frame", "avg ms", "p95 ms", "max ms", "CPU ms", "cores", "Mc" });

        for (const RunResult& result : results)
            printDecodeRun(result);

        std::cout << std::endl;
        printHeader({ "ms", "CPU ms", "Mc" });

        Totals total;

        for (const RunResult& result : results)
        {
            const Totals run = totals(result);

            printDecodeTotals(result.scenario, run);
            total += run;
        }

        printDecodeTotals("total", total);
    }

    std::cout << std::endl;
}

#if defined(Q_OS_WINDOWS)
//--------------------------------------------------------------------------------------------------
TEST(VideoEncoderTest, DISABLED_ProfileBenchmark)
{
    const qint64 bandwidth = 4096 * 1024;
    const int kRepeats = 3;

    std::cout << std::endl
              << "=== Profile: " << kScreenSize.width() << "x" << kScreenSize.height() << ", "
              << bandwidth / 1024 << " KB/s, each scenario encoded " << kRepeats << " times ===" << std::endl
              << "Samples of the instruction pointer of all threads of the process that run. Columns: the share"
              << std::endl
              << "of the function and the running sum." << std::endl;

    for (const Scenario& scenario : kScenarios)
    {
        Sampler sampler;
        sampler.start();

        for (int i = 0; i < kRepeats; ++i)
        {
            std::vector<proto::video::Packet> packets;
            ASSERT_NO_FATAL_FAILURE(encodeScenario(bandwidth, scenario, &packets));
        }

        sampler.stop();

        std::cout << std::endl << "=== " << scenario.name << " ===" << std::endl;
        sampler.print(30);
    }

    std::cout << std::endl;
}
#endif // defined(Q_OS_WINDOWS)
