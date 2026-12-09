/**
 * @file DisplayWidget.cpp
 * @brief Display widget implementation: glyph blitting, sprites, input.
 */

#include "DisplayWidget.h"
#include "Cp437Font.h"
#include "computer/PIA.h"   // kKey* bit definitions for the live key-state port
#include "computer/Mouse.h"
#include "host/LatencyProbe.h"
#include <QImage>
#include <QPainter>
#include <QFontMetrics>
#include <QResizeEvent>
#include <QKeyEvent>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QClipboard>
#include <QWheelEvent>
#include <algorithm>
#include <cstdio>

// CP437 -> Unicode for the high half (0x80-0xFF), so selected box-drawing,
// accented, and symbol glyphs copy to the clipboard faithfully. 0x20-0x7E are
// plain ASCII; control codes copy as spaces.
static const unsigned short kCp437ToUnicode[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0,
};

DisplayWidget::DisplayWidget(Computer::VIC* video_chip, Computer::Memory* memory, QWidget* parent)
    : QWidget(parent)
    , video_chip_(video_chip)
    , memory_(memory)
    , refresh_timer_(new QTimer(this))
    , char_width_(8)    // 80 cols × 8px = 640 (classic VGA 80×25 text geometry)
    , char_height_(16)  // 25 rows × 16px = 400
    , refresh_rate_hz_(60)
    , needs_full_redraw_(true)
    , has_focus_(false)
    , show_cursor_(false)
    , cursor_timer_(new QTimer(this))
    , has_selection_(false)
    , selecting_(false)
    , sel_anchor_cell_(0)
    , sel_cursor_cell_(0)
{
    // Glyphs render from the embedded CP437 character ROM (no QFont).
    calculateCharacterSize();

    // Set initial widget size based on character dimensions
    const int widget_width = Computer::VIC::kScreenWidth * char_width_;
    const int widget_height = Computer::VIC::kScreenHeight * char_height_;
    setFixedSize(widget_width, widget_height);

    // Setup refresh timer
    connect(refresh_timer_, &QTimer::timeout, this, &DisplayWidget::refreshDisplay);
    setRefreshRate(refresh_rate_hz_);
    
    // Setup cursor blink timer (~500ms). The cursor is only painted while the
    // widget has focus (see blinkCursor / paintEvent).
    connect(cursor_timer_, &QTimer::timeout, this, &DisplayWidget::blinkCursor);
    cursor_timer_->start(500);
    
    // Widget properties
    // paintEvent fills the whole widget from palette slot 0, so Qt never needs
    // a background of its own.
    setAutoFillBackground(false);
    
    // Enable keyboard input
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_KeyCompression, false);
}

void DisplayWidget::setCharacterSize(const int width, const int height)
{
    char_width_ = width;
    char_height_ = height;

    const int widget_width = Computer::VIC::kScreenWidth * char_width_;
    const int widget_height = Computer::VIC::kScreenHeight * char_height_;
    setFixedSize(widget_width, widget_height);
    
    needs_full_redraw_ = true;
    update();
}

void DisplayWidget::setScale(int factor)
{
    if (factor < 1) factor = 1;
    // Native cell is 8x16 (classic VGA 80x25). Zoom multiplies both; the glyph
    // blit nearest-neighbor scales into the cell, so integer factors stay crisp.
    setCharacterSize(8 * factor, 16 * factor);
}

void DisplayWidget::setMouse(Computer::Mouse* mouse)
{
    if (mouse_)
        mouse_->setSourceAttached(false);
    mouse_ = mouse;
    if (mouse_)
        mouse_->setSourceAttached(true);
    setMouseTracking(mouse_ != nullptr);
    syncCaptureCursor();
}

void DisplayWidget::setFont(const QFont& font)
{
    character_font_ = font;
    calculateCharacterSize();
    needs_full_redraw_ = true;
    update();
}

void DisplayWidget::setRefreshRate(const int hz)
{
    refresh_rate_hz_ = hz;
    if (refresh_timer_->isActive())
    {
        refresh_timer_->setInterval(1000 / refresh_rate_hz_);
    }
}

void DisplayWidget::startRefresh() const
{
    refresh_timer_->start(1000 / refresh_rate_hz_);
}

void DisplayWidget::stopRefresh() const
{
    refresh_timer_->stop();
}

/* One band of the frame: widget rows top..bot, already clipped by the caller when the
 * frame is split. Everything that reads a split-capable setting -- colours, glyph
 * shapes, the fine offset -- is drawn here, so a band is complete on its own. Rows that
 * fall wholly outside the band are skipped; the clip would discard them anyway, but a
 * split screen draws the plane once per band and this keeps that near one frame's work.
 */
void DisplayWidget::paintBand(QPainter& painter, const int top, const int bot,
                              const bool use_snapshot)
{
    // The letterbox around the grid follows slot 0, so it matches whatever
    // the machine currently calls background.
    painter.fillRect(0, top, width(), bot - top, paletteSlot(0));

    /* Glyphs are blitted from the CP437 character ROM (see drawCharacterAt); no QFont
     * is involved.
     *
     * A row flagged double renders at 16x32: forty cells, each covering two columns
     * and two rows of the screen. The row beneath it is what it grows into, so that
     * row is skipped rather than drawn -- whatever is in its buffer is hidden, exactly
     * as on a VT100 double-height line. */
    /* Fine scroll slides the scroll region down by a pixel count. Its TOP row is a
     * hidden staging row: the clip starts one row in, so at offset 0 that row is
     * entirely above the visible area and slides into view as the offset grows. The
     * bottom row's overhang is clipped off at the far edge, which is what a row
     * leaving the playfield should look like.
     *
     * The offset goes into each cell's destination rect and the clip is scoped to
     * this loop -- deliberately NOT a painter.translate() or a frame-wide clip, both
     * of which a later sprite pass would inherit, and sprites are precisely the
     * things that must NOT move with the region. The region clip is INTERSECTED with
     * the band's, so neither widens the other. */
    const bool fine = video_chip_->fineActive();
    const int fine_y = fine ? video_chip_->fineY() : 0;
    const int fine_px = fine_y * char_height_ / 16;
    uint8_t region_top = 0, region_bot = 0;
    video_chip_->getScrollRegion(region_top, region_bot);
    const int clip_top = (region_top + 1) * char_height_;
    const int clip_bot = (region_bot + 1) * char_height_;

    for (int y = 0; y < Computer::VIC::kScreenHeight; ++y)
    {
        const bool dbl = video_chip_->isRowDouble(y);
        const int cols = dbl ? Computer::VIC::kScreenWidth / 2
                             : Computer::VIC::kScreenWidth;
        const bool shifted = fine && y >= region_top && y <= region_bot;
        const int row_top = y * char_height_ + (shifted ? fine_px : 0);
        const int row_bot = row_top + (dbl ? 2 : 1) * char_height_;
        if (row_bot <= top || row_top >= bot)
        {
            if (dbl) ++y;
            continue;
        }
        if (shifted)
        {
            painter.save();
            painter.setClipRect(0, clip_top, width(), clip_bot - clip_top, Qt::IntersectClip);
        }
        for (int x = 0; x < cols; ++x)
        {
            const uint8_t character = video_chip_->getCharacterAt(x, y);
            const uint8_t attr = use_snapshot ? video_chip_->getFrameColorAt(x, y)
                                              : video_chip_->getColorAt(x, y);
            drawCharacterAt(painter, x, y, character, attr, dbl ? 2 : 1,
                            shifted ? fine_y : 0);
        }
        if (shifted) painter.restore();
        if (dbl) ++y;                       // the covered row draws nothing of its own
    }

    drawSprites(painter);

    // Draw cursor if widget has focus
    if (has_focus_ && show_cursor_)
    {
        drawCursor(painter, use_snapshot);
    }
}

void DisplayWidget::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)

    // Bracket the whole paint for the latency probe. A guard rather than two
    // calls, so the end is recorded whichever return this takes.
    struct PaintSpan
    {
        PaintSpan() { Host::LatencyProbe::get().paintBegin(); }
        ~PaintSpan() { Host::LatencyProbe::get().paintEnd(); }
    } const paint_span;
    
    if (!video_chip_)
    {
        return;
    }
    
    QPainter painter(this);

    /* The frame is drawn in BANDS when the program split it: a palette, fine-scroll or
     * font change made partway down the last frame applies from its line on, so each
     * band is drawn clipped to its own lines with the chip answering for that band's
     * settings (VIC::selectBand). One band -- no split -- is drawn from the live state
     * exactly as before, which is what every program that never touches the raster
     * gets. Lines are nominal pixel rows, 400 of them, scaled by the zoom. */
    const auto &bands = video_chip_->frameBands();
    if (!video_chip_->drawInBands())
    {
        paintBand(painter, 0, height(), false);
    }
    else
    {
        for (size_t i = 0; i < bands.size(); ++i)
        {
            const int top = bands[i].line * char_height_ / 16;
            const int bot = (i + 1 < bands.size())
                          ? bands[i + 1].line * char_height_ / 16 : height();
            if (bot <= top) continue;
            video_chip_->selectBand(static_cast<int>(i));
            painter.save();
            painter.setClipRect(0, top, width(), bot - top);
            paintBand(painter, top, bot, true);
            painter.restore();
        }
        video_chip_->selectBand(-1);
    }

    // Overlay the text selection (translucent, so the glyphs show through). Once, over
    // every band: it is the host's, not the chip's.
    if (has_selection_)
    {
        for (int y = 0; y < Computer::VIC::kScreenHeight; ++y)
            for (int x = 0; x < Computer::VIC::kScreenWidth; ++x)
                if (cellSelected(x, y))
                    painter.fillRect(x * char_width_, y * char_height_,
                                     char_width_, char_height_, QColor(120, 160, 255, 96));
    }

    needs_full_redraw_ = false;
}

void DisplayWidget::resizeEvent(QResizeEvent* event)
{
    Q_UNUSED(event)
    needs_full_redraw_ = true;
}

void DisplayWidget::refreshDisplay()
{
    syncCaptureCursor();
    if (video_chip_ && (video_chip_->isDirty() || needs_full_redraw_))
    {
        update();
        video_chip_->clearDirty();
    }
}

void DisplayWidget::setupFont()
{
    // Period-appropriate 1980s computer font for authentic 6502 system feel
    // Try period-appropriate fonts in order of preference
    QStringList period_fonts = {
        "Monaco",           // Classic 80s Mac terminal font
        "Menlo",            // Modern Monaco variant
        "Liberation Mono",  // Classic terminal style
        "DejaVu Sans Mono", // Clean 80s terminal feel
        "IBM Plex Mono",    // Based on IBM computer fonts
        "Consolas",         // Microsoft's terminal font
        "Courier New"       // Final fallback
    };

    // Try each font until we find one that's available
    bool font_found = false;
    QString selected_font = "none";
    for (const QString& font_name : period_fonts) {
        character_font_ = QFont(font_name, 14);
        QFontInfo font_info(character_font_);
        if (font_info.exactMatch()) {
            font_found = true;
            selected_font = font_name;
            printf("DisplayWidget: Using period-appropriate font: %s\n", font_name.toStdString().c_str());
            break;
        } else {
            printf("DisplayWidget: Font not available: %s (actual: %s)\n",
                   font_name.toStdString().c_str(),
                   font_info.family().toStdString().c_str());
        }
    }

    // Final fallback to system monospace if none found
    if (!font_found) {
        character_font_ = QFont("monospace", 14);
        character_font_.setStyleHint(QFont::TypeWriter);
        QFontInfo fallback_info(character_font_);
        selected_font = fallback_info.family();
        printf("DisplayWidget: Using system fallback font: %s\n", selected_font.toStdString().c_str());
    }

    character_font_.setFixedPitch(true);
    character_font_.setStyleHint(QFont::TypeWriter);
    character_font_.setPixelSize(14); // Sized for the 8x16px character cells (80x25)
    character_font_.setWeight(QFont::Normal); // Keep normal weight for authentic feel
}

void DisplayWidget::calculateCharacterSize()
{
    // Keep the explicitly set 8x16 pixel grid - don't let font metrics override it.
    // This maintains the intended 640x400 display (80 cols × 8px = 640,
    // 25 rows × 16px = 400 -- classic VGA 80x25 text geometry).
    // char_width_ and char_height_ are set in the constructor - don't change them.
}


void DisplayWidget::resolveCellColors(const uint8_t glyph, const uint8_t attr,
                                      QColor& fg, QColor& bg) const
{
    Q_UNUSED(glyph) // the glyph is a full 8-bit CP437 code point now; all
                    // styling (reverse/bright/color) lives in the attribute.

    // Both indices are looked up in the VIC's palette, which is chip state a
    // program can load over -- so a theme, or a game asserting its own colours,
    // needs nothing here. There is deliberately no special case for the default
    // attribute: it is an ordinary pair of slots like any other, and treating it
    // as special is what made "the default" and "green on black" indistinguishable.
    //
    // The bright bit widens only the foreground, so there are sixteen foreground
    // colours and eight background ones. That is the CGA text model, copied.
    const int fg_index = (attr & Computer::VIC::kAttrFgMask) +
                         ((attr & Computer::VIC::kAttrBright) ? 8 : 0);
    const int bg_index = (attr & Computer::VIC::kAttrBgMask) >> Computer::VIC::kAttrBgShift;

    fg = paletteSlot(static_cast<uint8_t>(fg_index & 0x0F));
    bg = paletteSlot(static_cast<uint8_t>(bg_index & 0x07));

    if ((attr & Computer::VIC::kAttrReverse) != 0)
    {
        const QColor tmp = fg;
        fg = bg;
        bg = tmp;
    }
}

// One palette slot as a QColor. Asked of the chip per cell rather than cached,
// so a palette write shows up on the next repaint with nothing to invalidate.
QColor DisplayWidget::paletteSlot(const uint8_t slot) const
{
    uint8_t r = 0, g = 0, b = 0;
    video_chip_->paletteColor(slot, r, g, b);
    return {r, g, b};
}

// Blit one glyph into a cell: each scanline byte's bits select fg (1) or bg (0).
// The shape comes from the VIC rather than straight out of kCp437Font, because the
// chip's font is RAM that a program can redefine and switch between sets. The glyph is built at its native 8x16 and drawn into a
// (char_width_ x scale) by (char_height_ x scale) rect -- at 1x1 that's 1:1; zooming
// the window, or a double-size row, has QPainter nearest-neighbor scale it
// (SmoothPixmapTransform is off), so the pixels stay crisp and square.
void DisplayWidget::blitGlyph(QPainter& painter, const int x, const int y,
                              const uint8_t glyph, const QColor& fg, const QColor& bg,
                              const int scale, const int y_offset)
{
    const QRgb fg_rgb = fg.rgb();
    const QRgb bg_rgb = bg.rgb();
    const uint8_t* rows = video_chip_->glyphRows(glyph);

    QImage img(8, 16, QImage::Format_RGB32);
    for (int r = 0; r < 16; ++r)
    {
        const uint8_t bits = rows[r];
        QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(r));
        for (int c = 0; c < 8; ++c)
            line[c] = (bits & (0x80 >> c)) ? fg_rgb : bg_rgb;
    }
    // y_offset is in NOMINAL pixels (an 8x16 cell), so it scales with the zoom just
    // like the cell rect does -- otherwise a zoomed window slides by the wrong amount.
    painter.drawImage(QRect(x * char_width_ * scale,
                            y * char_height_ + y_offset * char_height_ / 16,
                            char_width_ * scale, char_height_ * scale), img);
}

void DisplayWidget::drawCharacterAt(QPainter& painter, const int x, const int y,
                                    const uint8_t glyph, const uint8_t attr,
                                    const int scale, const int y_offset)
{
    QColor fg, bg;
    resolveCellColors(glyph, attr, fg, bg);
    blitGlyph(painter, x, y, glyph, fg, bg, scale, y_offset);
}

// One pattern pixel is one nominal pixel, like a glyph's, so a 16x16 slot covers
// two cells across and one down, and the zoom scales it the same way. The chip
// decodes the pixels (VIC::spritePixel); all this does is look them up in the palette.
void DisplayWidget::drawBitmapSprite(QPainter& painter, const Computer::VIC::Sprite& sp)
{
    QRgb colour[16];
    colour[0] = 0;                       // transparent, whatever slot 0 holds
    for (uint8_t i = 1; i < 16; ++i)
    {
        uint8_t r, g, b;
        video_chip_->paletteColor(i, r, g, b);
        colour[i] = qRgb(r, g, b);
    }

    const int w = sp.w * Computer::VIC::kSprPatDim;
    const int h = sp.h * Computer::VIC::kSprPatDim;
    QImage img(w, h, QImage::Format_ARGB32);
    for (int y = 0; y < h; ++y)
    {
        QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < w; ++x)
        {
            line[x] = colour[video_chip_->spritePixel(sp, static_cast<uint16_t>(x),
                                                      static_cast<uint16_t>(y))];
        }
    }

    const int mx = sp.magx ? 2 : 1;
    const int my = sp.magy ? 2 : 1;
    painter.drawImage(QRect(sp.x * char_width_ / 8, sp.y * char_height_ / 16,
                            w * mx * char_width_ / 8, h * my * char_height_ / 16), img);
}

// Sprites sit above the character planes at pixel positions, with the glyph's
// background bits transparent so the terrain shows through. No clip and no fine
// offset: a sprite must NOT move with the scroll region, which is what makes it the
// right home for a screen-fixed object like a player's craft.
void DisplayWidget::drawSprites(QPainter& painter)
{
    for (uint8_t i = 0; i < Computer::VIC::kSpriteCount; ++i)
    {
        const Computer::VIC::Sprite& sp = video_chip_->sprite(i);
        if (!sp.enabled)
        {
            continue;
        }

        if (sp.bitmap)
        {
            drawBitmapSprite(painter, sp);
            continue;
        }

        QColor fg, bg;
        resolveCellColors(sp.glyph, sp.attr, fg, bg);
        const QRgb fg_rgb = fg.rgb();

        /* Two independent ways to be bigger, and they are not the same thing.
           SIZE composes CONSECUTIVE glyph codes, row-major from the base: a 2x2 at
           code g is g,g+1 across the top and g+2,g+3 across the bottom, so it buys
           real detail but needs artwork spread over four patterns. MAGNIFY stretches
           one pattern, buying no detail but reproducing exactly what a double-size
           row does to a character. Codes wrap at 255. */
        const int mx = sp.magx ? 2 : 1;
        const int my = sp.magy ? 2 : 1;
        for (int cy = 0; cy < sp.h; ++cy)
        {
            for (int cx = 0; cx < sp.w; ++cx)
            {
                const uint8_t code =
                    static_cast<uint8_t>(sp.glyph + cy * sp.w + cx);
                const uint8_t* rows = video_chip_->glyphRows(code);

                QImage img(8, 16, QImage::Format_ARGB32);
                img.fill(Qt::transparent);
                for (int r = 0; r < 16; ++r)
                {
                    const uint8_t bits = rows[r];
                    QRgb* line = reinterpret_cast<QRgb*>(img.scanLine(r));
                    for (int c = 0; c < 8; ++c)
                    {
                        if (bits & (0x80 >> c))
                        {
                            line[c] = fg_rgb | 0xFF000000u;
                        }
                    }
                }

                // Positions are nominal pixels on an 8x16 grid; scale to the zoom.
                painter.drawImage(QRect(sp.x * char_width_ / 8 + cx * char_width_ * mx,
                                        sp.y * char_height_ / 16 + cy * char_height_ * my,
                                        char_width_ * mx, char_height_ * my), img);
            }
        }
    }
}

void DisplayWidget::drawCursor(QPainter& painter, const bool use_snapshot)
{
    // The VIC owns the hardware cursor: the kernel pushes its cell to VREG_CURSOR
    // on every PRINT_CHAR, and full-screen programs (the editor) can hide it. The
    // cell is a linear 0..1999 index; bit15 of the high byte means hidden.
    uint16_t cursor_index = 0;
    bool hidden = false;
    video_chip_->getCursorCell(cursor_index, hidden);
    if (hidden || cursor_index >= Computer::VIC::kScreenSize)
    {
        return;
    }

    const int cursor_x = cursor_index % Computer::VIC::kScreenWidth;
    const int cursor_y = cursor_index / Computer::VIC::kScreenWidth;

    // Block cursor: re-blit the cell's glyph with foreground/background swapped
    // (inverse video). Blink toggles it, so the character under it stays
    // readable. Colors come from the cell's own attribute.
    const uint8_t glyph = video_chip_->getCharacterAt(cursor_x, cursor_y);
    const uint8_t attr = use_snapshot ? video_chip_->getFrameColorAt(cursor_x, cursor_y)
                                      : video_chip_->getColorAt(cursor_x, cursor_y);
    QColor fg, bg;
    resolveCellColors(glyph, attr, fg, bg);
    blitGlyph(painter, cursor_x, cursor_y, glyph, bg, fg); // swapped = inverse
}

uint8_t DisplayWidget::controlKeyBit(const int qt_key)
{
    switch (qt_key)
    {
        case Qt::Key_Up:    return Computer::PIA::kKeyUp;
        case Qt::Key_Down:  return Computer::PIA::kKeyDown;
        case Qt::Key_Left:  return Computer::PIA::kKeyLeft;
        case Qt::Key_Right: return Computer::PIA::kKeyRight;
        case Qt::Key_Space: return Computer::PIA::kKeyFire;
        case Qt::Key_Shift: return Computer::PIA::kKeyButton2;
        default:            return 0;
    }
}

void DisplayWidget::updateKeyState(const uint8_t bit, const bool down)
{
    const uint8_t updated = down ? static_cast<uint8_t>(key_state_ | bit)
                                 : static_cast<uint8_t>(key_state_ & ~bit);
    if (updated == key_state_)
    {
        return; // auto-repeat re-press of a key already down: nothing to report
    }
    key_state_ = updated;
    Host::LatencyProbe::get().keyChanged(key_state_);
    emit keyStateChanged(key_state_);
}

void DisplayWidget::keyPressEvent(QKeyEvent* event)
{
    if (!event)
    {
        return;
    }

    // Track live key state BEFORE the branches below. Each of them returns early,
    // and an arrow emits three bytes (an ANSI escape sequence), so a hook placed
    // further down would either be skipped or count one press three times.
    // Shift is deliberately included even though qtKeyToAscii() maps it to nothing:
    // as a modifier it produces no keystroke, which makes it a clean game button.
    if (const uint8_t bit = controlKeyBit(event->key()))
    {
        updateKeyState(bit, true);
    }

    // Navigation keys are sent as ANSI escape sequences (ESC [ X), which a
    // full-screen program decodes; this keeps them distinct from the single
    // control bytes. Each byte is delivered as a separate keypress.
    const char* seq = nullptr;
    switch (event->key())
    {
        case Qt::Key_Up:       seq = "\x1b[A"; break;
        case Qt::Key_Down:     seq = "\x1b[B"; break;
        case Qt::Key_Right:    seq = "\x1b[C"; break;
        case Qt::Key_Left:     seq = "\x1b[D"; break;
        case Qt::Key_Home:     seq = "\x1b[H"; break;
        case Qt::Key_End:      seq = "\x1b[F"; break;
        case Qt::Key_PageUp:   seq = "\x1b[5~"; break;
        case Qt::Key_PageDown: seq = "\x1b[6~"; break;
        default: break;
    }
    if (seq)
    {
        for (const char* p = seq; *p; ++p) emit keyPressed(static_cast<uint8_t>(*p));
        QWidget::keyPressEvent(event);
        return;
    }

    // Ctrl+letter -> control byte 0x01..0x1A (for editor commands).
    if ((event->modifiers() & Qt::ControlModifier) &&
        event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z)
    {
        emit keyPressed(static_cast<uint8_t>(event->key() - Qt::Key_A + 1));
        QWidget::keyPressEvent(event);
        return;
    }

    const uint8_t ascii_code = qtKeyToAscii(event);
    if (ascii_code != 0)
    {
        emit keyPressed(ascii_code);
    }

    QWidget::keyPressEvent(event);
}

void DisplayWidget::focusInEvent(QFocusEvent* event)
{
    has_focus_ = true;
    show_cursor_ = true; // show immediately on focus; blink toggles it thereafter
    update();
    QWidget::focusInEvent(event);
}

void DisplayWidget::focusOutEvent(QFocusEvent* event)
{
    has_focus_ = false;
    show_cursor_ = false;
    // Release everything: once focus is gone we stop receiving key-up events, so a
    // key held while alt-tabbing away would otherwise stay down forever and the
    // ship would keep drifting with nobody touching the keyboard.
    if (key_state_ != 0)
    {
        key_state_ = 0;
        emit keyStateChanged(key_state_);
    }
    update();
    QWidget::focusOutEvent(event);
}

void DisplayWidget::keyReleaseEvent(QKeyEvent* event)
{
    if (!event)
    {
        return;
    }

    // Ignore synthetic releases generated by auto-repeat. Several platforms send
    // release/press pairs while a key is held down; acting on those would clear
    // the bit for a key the user is still holding, which is exactly the stutter
    // this register exists to remove.
    if (!event->isAutoRepeat())
    {
        if (const uint8_t bit = controlKeyBit(event->key()))
        {
            updateKeyState(bit, false);
        }
    }

    QWidget::keyReleaseEvent(event);
}

// ---- text selection + clipboard copy --------------------------------------

// Map a pixel position to a clamped cell index (row * width + col).
int DisplayWidget::cellIndexAt(const QPoint& pos) const
{
    int x = pos.x() / char_width_;
    int y = pos.y() / char_height_;
    x = std::clamp(x, 0, Computer::VIC::kScreenWidth - 1);
    y = std::clamp(y, 0, Computer::VIC::kScreenHeight - 1);
    return y * Computer::VIC::kScreenWidth + x;
}

// A cell is selected if its linear index lies within the anchor..cursor span
// (reading order), i.e. a terminal-style linear selection that wraps rows.
bool DisplayWidget::cellSelected(int x, int y) const
{
    if (!has_selection_) return false;
    const int idx = y * Computer::VIC::kScreenWidth + x;
    const int lo = std::min(sel_anchor_cell_, sel_cursor_cell_);
    const int hi = std::max(sel_anchor_cell_, sel_cursor_cell_);
    return idx >= lo && idx <= hi;
}

// Build the selected text: each row's selected columns, trailing spaces trimmed,
// rows joined by '\n'. CP437 high glyphs map to Unicode; controls become spaces.
QString DisplayWidget::selectionText() const
{
    if (!has_selection_ || !video_chip_) return QString();
    const int W = Computer::VIC::kScreenWidth;
    const int lo = std::min(sel_anchor_cell_, sel_cursor_cell_);
    const int hi = std::max(sel_anchor_cell_, sel_cursor_cell_);
    const int r0 = lo / W, r1 = hi / W;
    QString out;
    for (int r = r0; r <= r1; ++r)
    {
        const int c0 = (r == r0) ? (lo % W) : 0;
        const int c1 = (r == r1) ? (hi % W) : (W - 1);
        QString row;
        for (int c = c0; c <= c1; ++c)
        {
            const uint8_t g = video_chip_->getCharacterAt(c, r);
            if (g >= 0x20 && g < 0x7F)      row.append(QChar(g));
            else if (g >= 0x80)             row.append(QChar(kCp437ToUnicode[g - 0x80]));
            else                            row.append(QChar(' '));
        }
        while (row.endsWith(' ')) row.chop(1);   // trim trailing spaces
        if (r != r0) out.append('\n');
        out.append(row);
    }
    return out;
}

// The guest owns the pointer while MOUSE_CTL capture is set: its sprite is the
// cursor, so the host's is hidden and left-drag no longer selects text.
void DisplayWidget::syncCaptureCursor()
{
    const bool captured = mouse_ && mouse_->captured();
    if (captured == cursor_hidden_) return;
    cursor_hidden_ = captured;
    if (captured)
    {
        setCursor(Qt::BlankCursor);
        if (has_selection_ || selecting_)
        {
            has_selection_ = false;
            selecting_ = false;
            update();
        }
    }
    else
    {
        unsetCursor();
    }
}

// Widget pixels -> nominal 640x400 pixels. The cell is (8*zoom) x (16*zoom), so
// the zoom is char_width_/8; the device clamps to the grid.
void DisplayWidget::feedMouse(const QMouseEvent* event)
{
    if (!mouse_) return;
    const int zoom = std::max(1, char_width_ / 8);
    const QPoint pos = event->position().toPoint();
    mouse_->setPosition(pos.x() / zoom, pos.y() / zoom);
    uint8_t buttons = 0;
    if (event->buttons() & Qt::LeftButton)   buttons |= Computer::Mouse::kButtonLeft;
    if (event->buttons() & Qt::RightButton)  buttons |= Computer::Mouse::kButtonRight;
    if (event->buttons() & Qt::MiddleButton) buttons |= Computer::Mouse::kButtonMiddle;
    mouse_->setButtons(buttons);
}

void DisplayWidget::wheelEvent(QWheelEvent* event)
{
    if (!mouse_) { QWidget::wheelEvent(event); return; }
    wheel_remainder_ += event->angleDelta().y();
    const int steps = wheel_remainder_ / 120;       // one notch is 120 units
    wheel_remainder_ -= steps * 120;
    if (steps != 0) mouse_->addWheel(steps);
    event->accept();
}

void DisplayWidget::mousePressEvent(QMouseEvent* event)
{
    feedMouse(event);
    syncCaptureCursor();
    if (cursor_hidden_) { event->accept(); return; }
    if (event->button() != Qt::LeftButton) { QWidget::mousePressEvent(event); return; }
    selecting_ = true;
    has_selection_ = true;
    sel_anchor_cell_ = sel_cursor_cell_ = cellIndexAt(event->pos());
    update();
}

void DisplayWidget::mouseMoveEvent(QMouseEvent* event)
{
    feedMouse(event);
    if (!selecting_) { QWidget::mouseMoveEvent(event); return; }
    sel_cursor_cell_ = cellIndexAt(event->pos());
    update();
}

void DisplayWidget::mouseReleaseEvent(QMouseEvent* event)
{
    feedMouse(event);
    if (!selecting_) { QWidget::mouseReleaseEvent(event); return; }
    selecting_ = false;
    sel_cursor_cell_ = cellIndexAt(event->pos());
    if (sel_anchor_cell_ == sel_cursor_cell_)
    {
        has_selection_ = false;              // a plain click clears any selection
    }
    else
    {
        const QString text = selectionText();
        if (!text.isEmpty()) QGuiApplication::clipboard()->setText(text);
    }
    update();
}

void DisplayWidget::blinkCursor()
{
    if (has_focus_)
    {
        show_cursor_ = !show_cursor_;
        // Mark, do not paint. Painting here would be a second, unsynchronised
        // route to the screen -- exactly the thing the frame boundary exists to
        // remove. The next boundary picks it up, at most 16 ms later.
        needs_full_redraw_ = true;
    }
}

uint8_t DisplayWidget::qtKeyToAscii(QKeyEvent* event) const
{
    const int key = event->key();
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const QString text = event->text();
    
    // Filter out modifier keys that should be ignored
    switch (key)
    {
        case Qt::Key_Shift:
        case Qt::Key_Control:
        case Qt::Key_Alt:
        case Qt::Key_Meta:
        case Qt::Key_AltGr:
        case Qt::Key_CapsLock:
        case Qt::Key_NumLock:
        case Qt::Key_ScrollLock:
            return 0; // Ignore modifier keys
        default:
            break;
    }
    
    // Handle special keys
    switch (key)
    {
        case Qt::Key_Return:
        case Qt::Key_Enter:
            return 0x0D; // Carriage Return
        case Qt::Key_Backspace:
            return 0x08; // Backspace
        case Qt::Key_Tab:
            return 0x09; // Tab
        case Qt::Key_Escape:
            return 0x1B; // Escape
        case Qt::Key_Space:
            return 0x20; // Space
        case Qt::Key_Delete:
            return 0x7F; // Delete
        // Cursor/navigation keys are intentionally not mapped: nothing in the
        // system uses them yet, and the old 0x11-0x14 codes collided with the
        // Ctrl-Q/R/S/T control bytes. A future full-screen editor will define a
        // deliberate scheme (likely ESC sequences) when it needs them.
        default:
            break;
    }
    
    // Handle printable characters from text() first (handles shift modifiers automatically)
    if (!text.isEmpty() && text.length() == 1)
    {
        QChar ch = text.at(0);
        if (ch.unicode() > 0 && ch.unicode() <= 0x7F) // Valid ASCII range
        {
            return static_cast<uint8_t>(ch.unicode());
        }
    }
    
    // Fallback for keys that don't produce text but should be handled
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
    {
        auto ascii = static_cast<uint8_t>(key);
        if (!(modifiers & Qt::ShiftModifier))
        {
            ascii += 32; // Convert to lowercase
        }
        return ascii;
    }
    
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
    {
        return static_cast<uint8_t>(key);
    }
    
    return 0; // Unknown key
}