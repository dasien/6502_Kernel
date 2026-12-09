/**
 * @file VIC.cpp
 * @brief Video chip implementation: cell planes, soft font, scroll, sprites.
 */

#include "VIC.h"
#include "host/LatencyProbe.h"
#include "Cp437Font.h"

#include <algorithm>

namespace Computer
{
    VIC::VIC() : cursor_x_(0), cursor_y_(0), dirty_flag_(false)
    {
        font_ram_.resize(kFontRamSize);
        sprpat_ram_.resize(kSprPatRamSize);   // zero: no images until a program loads them
        seedPalette();
        seedFontRam();
        clearScreen();
        bands_.assign(1, Band{0, splitState()});
        completed_ = bands_;
    }

    VIC::SplitState VIC::splitState() const
    {
        SplitState s;
        s.palette = palette_;
        s.fine_y = fine_y_;
        s.fine_active = fine_active_;
        s.font_set = font_set_;
        s.font_ram_active = font_ram_active_;
        return s;
    }

    void VIC::setClock(std::function<uint64_t()> clock, const uint64_t cycles_per_frame)
    {
        clock_ = std::move(clock);
        cycles_per_frame_ = cycles_per_frame;
        frame_start_ = clock_ ? clock_() : 0;
        rasterArm();
    }

    uint16_t VIC::rasterLine() const
    {
        if (!clock_ || !cycles_per_frame_) return 0;
        const uint64_t now = clock_();
        if (now < frame_start_) return 0;       // a frame not begun yet is at its top
        const uint64_t elapsed = now - frame_start_;
        const uint64_t line = elapsed * kLinesPerFrame / cycles_per_frame_;
        // A frame the machine has not yet ended sits on its last line rather than
        // wrapping into a line 0 that has not begun.
        return static_cast<uint16_t>(line < kLinesPerFrame ? line : kLinesPerFrame - 1);
    }

    /* A split-capable setting just changed. On a visible line it starts a band there,
     * holding the settings from now on; a second change on the same line just updates
     * that band. In the blanking lines there is nothing left of this frame to split,
     * so the change simply becomes the next frame's starting state. */
    void VIC::recordSplit()
    {
        if (!clock_ || !cycles_per_frame_ || bands_.empty()) return;
        const uint16_t line = rasterLine();
        if (line >= kVisibleLines) return;
        if (bands_.back().line == line || bands_.size() >= kMaxBands)
            bands_.back().state = splitState();
        else
            bands_.push_back(Band{line, splitState()});
    }

    /* When will the beam reach the compare line? Line n begins on the first cycle whose
     * elapsed time maps to n, which is ceil(n * cycles_per_frame / lines). A compare
     * already behind the beam -- or on its current line -- waits for the next frame,
     * which is what a program setting up its next split wants; endFrame() arms it
     * again then. Line 0 is taken at the frame boundary itself, in endFrame(). */
    void VIC::rasterArm()
    {
        raster_due_ = kNoRasterEvent;
        if (!raster_enabled_ || !clock_ || !cycles_per_frame_ || raster_compare_ == 0) return;
        if (raster_compare_ <= rasterLine()) return;
        raster_due_ = frame_start_ +
            (static_cast<uint64_t>(raster_compare_) * cycles_per_frame_ + kLinesPerFrame - 1) /
            kLinesPerFrame;
    }

    /* The machine has reached the cycle rasterArm() worked out -- or passed it, since it
     * looks between instructions and an instruction can span a line boundary. */
    void VIC::pollRaster()
    {
        if (!clock_ || clock_() < raster_due_) return;
        raster_due_ = kNoRasterEvent;               // once a frame
        raster_pending_ = true;
        rasterNotify();
    }

    void VIC::selectBand(const int index) const
    {
        view_ = (index >= 0 && static_cast<size_t>(index) < completed_.size())
              ? &completed_[static_cast<size_t>(index)].state : nullptr;
    }

    // Every set starts as a copy of the CP437 ROM, so a program that redefines a
    // handful of glyphs keeps readable text everywhere else -- and cannot leave the
    // shell with an unreadable font however badly it exits.
    // The machine's built-in colours: the standard sixteen, eight base plus their
    // bright halves. Every attribute names slots in here, so this is what the
    // display means by "red" until something loads a palette over it.
    void VIC::seedPalette()
    {
        // Slot 2 is pure green rather than CGA's (0,170,0), and deliberately so.
        // The renderer used to special-case the default attribute and paint it in
        // Qt::green, while palette index 2 was the darker CGA green -- so the machine
        // had two greens, and which one you got depended on whether your background
        // happened to be black. Everything anyone has actually looked at came out of
        // the first path, so that is the one preserved here. Folding them the other
        // way would quietly darken the boot prompt and every game that draws with the
        // default attribute.
        static constexpr uint8_t kCga[kPaletteBytes] = {
              0,   0,   0,   // 0  black
            170,   0,   0,   // 1  red
              0, 255,   0,   // 2  green -- see below
            170,  85,   0,   // 3  yellow / brown
              0,   0, 170,   // 4  blue
            170,   0, 170,   // 5  magenta
              0, 170, 170,   // 6  cyan
            170, 170, 170,   // 7  white
             85,  85,  85,   // 8  bright black (grey)
            255,  85,  85,   // 9  bright red
             85, 255,  85,   // 10 bright green
            255, 255,  85,   // 11 bright yellow
             85,  85, 255,   // 12 bright blue
            255,  85, 255,   // 13 bright magenta
             85, 255, 255,   // 14 bright cyan
            255, 255, 255,   // 15 bright white
        };
        std::copy(std::begin(kCga), std::end(kCga), palette_.begin());
    }

    void VIC::paletteColor(const uint8_t slot, uint8_t &r, uint8_t &g, uint8_t &b) const
    {
        if (view_)
        {
            const size_t base = static_cast<size_t>(slot % kPaletteSlots) * 3;
            r = view_->palette[base];
            g = view_->palette[base + 1];
            b = view_->palette[base + 2];
            return;
        }
        const size_t base = static_cast<size_t>(slot % kPaletteSlots) * 3;
        r = palette_[base];
        g = palette_[base + 1];
        b = palette_[base + 2];
    }

    void VIC::seedFontRam()
    {
        for (uint8_t set = 0; set < kFontSets; ++set)
        {
            std::copy_n(kCp437Font, kFontSize,
                        font_ram_.begin() + static_cast<size_t>(set) * kFontSize);
        }
    }

    const uint8_t *VIC::glyphRows(const uint8_t glyph) const
    {
        const bool ram = view_ ? view_->font_ram_active : font_ram_active_;
        const uint8_t set = view_ ? view_->font_set : font_set_;
        if (!ram)
        {
            return &kCp437Font[static_cast<size_t>(glyph) * kGlyphBytes];
        }
        return &font_ram_[static_cast<size_t>(set) * kFontSize +
                          static_cast<size_t>(glyph) * kGlyphBytes];
    }

    // ---------------------------------------------------------------------
    // Register port ($FE2D-$FE36) -- the real interface to the planes.
    // ---------------------------------------------------------------------

    // The original port block, then the soft-font port, the sprite registers, the
    // palette, the frame counter and the sprite pattern port, all above the RTC
    // because $FE38 (the SID) sits immediately after the first block.
    bool VIC::isVideoRegAddress(const uint16_t address)
    {
        return (address >= kRegFirst && address <= kRegLast) ||
               (address >= kRegFontFirst && address <= kRegFontLast) ||
               (address >= kRegSpriteFirst && address <= kRegSpriteLast) ||
               (address >= kRegPaletteFirst && address <= kRegPaletteLast) ||
               address == kRegFrame ||
               (address >= kRegSprPatFirst && address <= kRegSprPatLast) ||
               (address >= kRegRasterFirst && address <= kRegRasterLast);
    }

    void VIC::endFrame()
    {
        endFrame(clock_ ? clock_() : 0);
    }

    void VIC::endFrame(const uint64_t at)
    {
        // Hand the finished frame's bands to the renderer and start the next frame
        // from the settings as they stand -- which is what line 0 will show.
        completed_.swap(bands_);
        color_snapshot_ = snapshot_taken_ ? color_pending_ : color_buffer_;
        snapshot_taken_ = false;
        bands_.assign(1, Band{0, splitState()});
        frame_start_ = at;

        // The raster starts again at 0. A compare of 0 is reached right here; any other
        // is an event later in this frame.
        if (raster_enabled_ && raster_compare_ == 0)
        {
            raster_pending_ = true;
            rasterNotify();
        }
        rasterArm();

        frame_++;   // wrapping is the contract; callers compare for change
        presented_last_frame_ = presented_this_frame_;
        if (presented_this_frame_) frames_unpresented_ = 0;
        else if (frames_unpresented_ < 255) frames_unpresented_++;
        presented_this_frame_ = false;
        Host::LatencyProbe::get().frame();
    }

    const VIC::Sprite &VIC::sprite(const uint8_t index) const
    {
        return sprites_[index < kSpriteCount ? index : 0];
    }

    uint8_t VIC::spritePixel(const Sprite &sp, const uint16_t x, const uint16_t y) const
    {
        const uint16_t sx = x / kSprPatDim, sy = y / kSprPatDim;
        if (sx >= sp.w || sy >= sp.h) return 0;
        const uint8_t slot = static_cast<uint8_t>(sp.glyph + sy * sp.w + sx);
        const uint16_t px = x % kSprPatDim, py = y % kSprPatDim;
        const uint8_t pair = sprpat_ram_[static_cast<size_t>(slot) * kSprPatBytes +
                                         py * kSprPatRowBytes + px / 2];
        return (px & 1) ? (pair & 0x0F) : (pair >> 4);
    }

    void VIC::advanceIndex() const
    {
        ++cell_index_;
        if (cell_index_ >= kScreenSize)
        {
            cell_index_ = 0;
        }
    }

    uint8_t VIC::read(const uint16_t address) const
    {
        switch (address)
        {
        case kRegChar:
        {
            const uint8_t value = screen_buffer_[cell()];
            advanceIndex();
            return value;
        }
        case kRegColor:
        {
            const uint8_t value = color_buffer_[cell()];
            advanceIndex();
            return value;
        }
        case kRegFrame:
            return frame_;
        case kRegStatus:
            return 0x00; // synchronous command engine: always ready
        case kRegAddrLo:
            return static_cast<uint8_t>(cell_index_ & 0xFF);
        case kRegAddrHi:
            return static_cast<uint8_t>((cell_index_ >> 8) & 0xFF);
        case kRegFontData:
        {
            const uint8_t value = font_ram_[font_index_ % kFontRamSize];
            font_index_ = (font_index_ + 1) % kFontRamSize;
            return value;
        }
        case kRegPaletteIdx:
            return palette_index_;
        case kRegPaletteData:
        {
            // Readable so a program can save the palette it is about to replace,
            // the same way the font port reads back.
            const uint8_t value = palette_[palette_index_ % kPaletteBytes];
            palette_index_ = static_cast<uint8_t>((palette_index_ + 1) % kPaletteBytes);
            return value;
        }
        case kRegRasterLo:
        {
            const uint16_t line = rasterLine();
            raster_hi_latch_ = static_cast<uint8_t>(((line >> 8) & 0x01) |
                                                    (line >= kVisibleLines ? kRasterBlanking : 0));
            return static_cast<uint8_t>(line & 0xFF);
        }
        case kRegRasterHi:
            return raster_hi_latch_;
        case kRegRasterCtl:
            return static_cast<uint8_t>((raster_pending_ ? kRasterPending : 0) |
                                        (raster_enabled_ ? kRasterEnable : 0));
        case kRegSprPatLo:
            return static_cast<uint8_t>(sprpat_index_ & 0xFF);
        case kRegSprPatHi:
            return static_cast<uint8_t>(sprpat_index_ >> 8);
        case kRegSprPatData:
        {
            const uint8_t value = sprpat_ram_[sprpat_index_];
            sprpat_index_ = static_cast<uint16_t>((sprpat_index_ + 1) % kSprPatRamSize);
            return value;
        }
        case kRegFontLo:
            return static_cast<uint8_t>(font_index_ & 0xFF);
        case kRegFontHi:
            return static_cast<uint8_t>((font_index_ >> 8) & 0xFF);
        default:
            if (address >= kRegSpriteFirst && address <= kRegSpriteLast)
            {
                const uint8_t i = static_cast<uint8_t>((address - kRegSpriteFirst) / kSpriteStride);
                const Sprite &sp = sprites_[i];
                switch ((address - kRegSpriteFirst) % kSpriteStride)
                {
                case kSprXLo:  return static_cast<uint8_t>(sp.x & 0xFF);
                case kSprXHi:  return static_cast<uint8_t>(((sp.x >> 8) & 0x03) |
                                   ((sp.w - 1) << kSprSizeShift) |
                                   (sp.magx ? kSprMagX : 0));
                case kSprYLo:  return static_cast<uint8_t>(sp.y & 0xFF);
                case kSprYHi:  return static_cast<uint8_t>(((sp.y >> 8) & 0x03) |
                                                           ((sp.h - 1) << kSprSizeShift) |
                                                           (sp.magy ? kSprMagY : 0) |
                                                           (sp.bitmap ? kSprBitmap : 0) |
                                                           (sp.enabled ? kSprEnable : 0));
                case kSprGlyph: return sp.glyph;
                default:        return sp.attr;
                }
            }
            return 0x00; // write-only registers read as 0
        }
    }

    void VIC::write(const uint16_t address, const uint8_t value)
    {
        if (!snapshot_taken_ && clock_ && rasterLine() >= kVisibleLines)
        {
            color_pending_ = color_buffer_;
            snapshot_taken_ = true;
        }
        switch (address)
        {
        case kRegAddrLo:
            // Partial update: set the low byte only, and do NOT wrap yet. The
            // still-stale high byte can push this intermediate value past the
            // screen size; wrapping it here would corrupt the address before the
            // high byte arrives. The wrap happens once the high byte is written.
            cell_index_ = (cell_index_ & 0xFF00) | value;
            break;
        case kRegAddrHi:
            cell_index_ = (cell_index_ & 0x00FF) | (static_cast<uint16_t>(value) << 8);
            if (cell_index_ >= kScreenSize) cell_index_ %= kScreenSize;
            break;
        case kRegChar:
        {
            // Full 8-bit CP437 code point. Reverse/bright/color all live in the
            // attribute plane (VREG_ATTR latch), so the whole byte is the glyph.
            screen_buffer_[cell()] = value;
            color_buffer_[cell()] = attr_latch_;
            advanceIndex();
            dirty_flag_ = true;
            break;
        }
        case kRegColor:
            color_buffer_[cell()] = value;
            advanceIndex();
            dirty_flag_ = true;
            break;
        case kRegAttr:
            attr_latch_ = value;
            break;
        case kRegCmdParam:
            cmd_param_ = value;
            break;
        case kRegScrollBot:
            scroll_bot_ = (value < kScreenHeight) ? value : (kScreenHeight - 1);
            break;
        case kRegFrame:
            // Any value presents; the counter itself is not writable.
            present_pending_ = true;
            presented_this_frame_ = true;
            break;
        // Font index: unlike the cell index this wraps on each byte, because it has
        // no equivalent of the low/high ordering hazard -- the data port is the only
        // thing that consumes it.
        case kRegPaletteIdx:
            palette_index_ = static_cast<uint8_t>(value % kPaletteBytes);
            break;
        case kRegPaletteData:
            palette_[palette_index_ % kPaletteBytes] = value;
            palette_index_ = static_cast<uint8_t>((palette_index_ + 1) % kPaletteBytes);
            dirty_flag_ = true;
            // A split takes the colour when its slot is COMPLETE -- on the blue byte,
            // as a VGA DAC commits a colour. Its three writes routinely straddle a line,
            // and splitting on each would draw a stripe of half-changed colour: new red
            // over old green and blue, for no reason a program could want.
            if (palette_index_ % 3 == 0) recordSplit();
            break;
        case kRegRasterLo:
            raster_compare_ = static_cast<uint16_t>((raster_compare_ & 0x100) | value);
            rasterArm();
            break;
        case kRegRasterHi:
            raster_compare_ = static_cast<uint16_t>((raster_compare_ & 0x0FF) |
                                                    ((value & 0x01) << 8));
            rasterArm();
            break;
        case kRegRasterCtl:
            if (value & kRasterAck) raster_pending_ = false;
            raster_enabled_ = (value & kRasterEnable) != 0;
            // Enabling does not look back: a compare already behind the beam waits
            // for the next frame.
            rasterArm();
            rasterNotify();
            break;
        // The pattern index wraps as the font index does, and for the same reason.
        case kRegSprPatLo:
            sprpat_index_ = static_cast<uint16_t>((sprpat_index_ & 0xFF00u) | value);
            break;
        case kRegSprPatHi:
            sprpat_index_ = static_cast<uint16_t>(
                ((sprpat_index_ & 0x00FFu) | (static_cast<uint32_t>(value) << 8)) %
                kSprPatRamSize);
            break;
        case kRegSprPatData:
            sprpat_ram_[sprpat_index_] = value;
            sprpat_index_ = static_cast<uint16_t>((sprpat_index_ + 1) % kSprPatRamSize);
            dirty_flag_ = true;
            break;
        case kRegFontLo:
            font_index_ = (font_index_ & 0xFF00u) | value;
            break;
        case kRegFontHi:
            font_index_ = ((font_index_ & 0x00FFu) |
                           (static_cast<uint32_t>(value) << 8)) % kFontRamSize;
            break;
        case kRegFontData:
            font_ram_[font_index_ % kFontRamSize] = value;
            font_index_ = (font_index_ + 1) % kFontRamSize;
            dirty_flag_ = true;
            break;
        case kRegCmd:
            switch (value)
            {
            case kCmdClear: cmdClear(); break;
            case kCmdScrollUp: cmdScrollUp(); break;
            case kCmdScrollDown: cmdScrollDown(); break;
            case kCmdFillRow: cmdFillRow(); break;
            case kCmdRowSize: cmdRowSize(); break;
            case kCmdRowsNormal: row_double_ = 0; dirty_flag_ = true; break;
            case kCmdScrollTop:
                scroll_top_ = (cmd_param_ < kScreenHeight) ? cmd_param_ : (kScreenHeight - 1);
                break;
            case kCmdFineY:
                // Clamped rather than ignored: unlike a font set, an out-of-range
                // offset has an obvious right answer (the furthest the region can
                // slide), and a game computing it from a tick counter is the normal
                // way to get one.
                fine_y_ = (cmd_param_ < 32) ? cmd_param_ : 31;
                fine_active_ = true;
                dirty_flag_ = true;
                recordSplit();
                break;
            case kCmdFontRom: font_ram_active_ = false; dirty_flag_ = true; recordSplit(); break;
            case kCmdFontRam: font_ram_active_ = true;  dirty_flag_ = true; recordSplit(); break;
            case kCmdFontReset: seedFontRam(); dirty_flag_ = true; break;
            case kCmdPaletteReset: seedPalette(); dirty_flag_ = true; recordSplit(); break;
            case kCmdFontSet:
                // Out-of-range is ignored rather than clamped: a wild value is a bug,
                // and silently rendering someone else's set hides it worse than
                // leaving the display alone does.
                if (cmd_param_ < kFontSets)
                {
                    font_set_ = cmd_param_;
                    dirty_flag_ = true;
                    recordSplit();
                }
                break;
            default: break;
            }
            break;
        case kRegCursorLo:
            cursor_index_ = (cursor_index_ & 0xFF00) | value;
            dirty_flag_ = true;
            break;
        case kRegCursorHi:
            cursor_hidden_ = (value & kCursorHiddenBit) != 0;
            cursor_index_ = (cursor_index_ & 0x00FF) |
                            (static_cast<uint16_t>(value & ~kCursorHiddenBit) << 8);
            dirty_flag_ = true;
            break;
        default:
            // The sprite block is a run of six-byte records rather than named
            // registers, so it is decoded here rather than as switch cases.
            if (address >= kRegSpriteFirst && address <= kRegSpriteLast)
            {
                const uint8_t i = static_cast<uint8_t>((address - kRegSpriteFirst) / kSpriteStride);
                Sprite &sp = sprites_[i];
                const uint16_t old_x = sp.x, old_y = sp.y;
                switch ((address - kRegSpriteFirst) % kSpriteStride)
                {
                case kSprXLo: sp.x = static_cast<uint16_t>((sp.x & 0x0300) | value); break;
                case kSprXHi:
                    sp.x = static_cast<uint16_t>((sp.x & 0x00FF) |
                              (static_cast<uint16_t>(value & 0x03) << 8));
                    sp.w = static_cast<uint8_t>(((value & kSprSizeMask) >> kSprSizeShift) + 1);
                    sp.magx = (value & kSprMagX) != 0;
                    break;
                case kSprYLo: sp.y = static_cast<uint16_t>((sp.y & 0x0300) | value); break;
                case kSprYHi:
                    sp.y = static_cast<uint16_t>((sp.y & 0x00FF) |
                              (static_cast<uint16_t>(value & 0x03) << 8));
                    sp.h = static_cast<uint8_t>(((value & kSprSizeMask) >> kSprSizeShift) + 1);
                    sp.magy = (value & kSprMagY) != 0;
                    sp.bitmap = (value & kSprBitmap) != 0;
                    sp.enabled = (value & kSprEnable) != 0;
                    break;
                case kSprGlyph: sp.glyph = value; break;
                default:        sp.attr = value; break;
                }
                // Sprite 0 is the player in both action games, so a change in its
                // position is the moment a key press becomes visible motion.
                if (i == 0 && (sp.x != old_x || sp.y != old_y))
                    Host::LatencyProbe::get().playerMoved();
                dirty_flag_ = true;
            }
            break;
        }
    }

    void VIC::cmdClear()
    {
        screen_buffer_.fill(cmd_param_);
        color_buffer_.fill(attr_latch_);
        scroll_top_ = 0;                   // a clear also resets the scroll region
        scroll_bot_ = kScreenHeight - 1;
        row_double_ = 0;                   // ...and puts every row back to 8x16, so a
                                           // program cannot strand the shell at 16x32
        font_ram_active_ = false;          // ...and back to the ROM font, set 0, for
        font_set_ = 0;                     // exactly the same reason
        fine_y_ = 0;                       // ...and fine scrolling off, so the shell
        fine_active_ = false;              // never loses a row to a staging row
        for (Sprite &sp : sprites_)        // ...and every sprite off and back to one
        {                                  // cell, so nothing is left stranded over
            sp.enabled = false;            // the shell's screen at any size
            sp.w = 1;
            sp.h = 1;
            sp.magx = false;
            sp.magy = false;
            sp.bitmap = false;             // back to glyphs; pattern RAM is kept
        }
        raster_enabled_ = false;           // ...and the raster interrupt off, so a
        raster_pending_ = false;           // program that quits cannot leave it
        raster_due_ = kNoRasterEvent;      // calling into memory it no longer owns
        rasterNotify();
        dirty_flag_ = true;
        recordSplit();                     // it resets the font and fine scroll
    }

    // Flag one row double or normal. The row comes in the low bits of the command
    // parameter and bit 7 says which way, so setting up a playfield is one write pair
    // per row and needs no register of its own.
    void VIC::cmdRowSize()
    {
        const uint8_t row = cmd_param_ & kRowSizeMask;
        if (row >= kScreenHeight) return;
        const uint32_t bit = 1u << row;
        if (cmd_param_ & kRowSizeDouble) row_double_ |= bit;
        else                             row_double_ &= ~bit;
        dirty_flag_ = true;
    }

    bool VIC::isRowDouble(const uint16_t row) const
    {
        // The bottom row has no row beneath it to grow into, so it stays 8x16 whatever
        // the flag says -- the alternative is a half-drawn glyph hanging off the screen.
        if (row + 1 >= kScreenHeight) return false;
        return (row_double_ >> row) & 1u;
    }

    // Scroll/blank only rows scroll_top_..scroll_bot_ (default: the whole screen),
    // so an app can pin header rows above the region and footer rows (e.g. an
    // input/status line) below it. That pair is what ANSI's DECSTBM asks for.
    void VIC::cmdScrollUp()
    {
        if (scroll_top_ > scroll_bot_) return;      // empty region: nothing to shift
        const uint16_t regionStart = static_cast<uint16_t>(scroll_top_) * kScreenWidth;
        const uint16_t regionEnd = (static_cast<uint16_t>(scroll_bot_) + 1) * kScreenWidth;
        for (uint16_t i = regionStart; i + kScreenWidth < regionEnd; ++i)
        {
            screen_buffer_[i] = screen_buffer_[i + kScreenWidth];
            color_buffer_[i] = color_buffer_[i + kScreenWidth];
        }
        for (uint16_t i = regionEnd - kScreenWidth; i < regionEnd; ++i)
        {
            screen_buffer_[i] = cmd_param_;
            color_buffer_[i] = attr_latch_;
        }
        shiftRowFlags(true);
        dirty_flag_ = true;
    }

    void VIC::cmdScrollDown()
    {
        if (scroll_top_ > scroll_bot_) return;
        const uint16_t regionStart = static_cast<uint16_t>(scroll_top_) * kScreenWidth;
        const uint16_t regionEnd = (static_cast<uint16_t>(scroll_bot_) + 1) * kScreenWidth;
        for (uint16_t i = regionEnd; i-- > regionStart + kScreenWidth;)
        {
            screen_buffer_[i] = screen_buffer_[i - kScreenWidth];
            color_buffer_[i] = color_buffer_[i - kScreenWidth];
        }
        for (uint16_t i = regionStart; i < regionStart + kScreenWidth; ++i)
        {
            screen_buffer_[i] = cmd_param_;
            color_buffer_[i] = attr_latch_;
        }
        shiftRowFlags(false);
        dirty_flag_ = true;
    }

    // A row's size travels with its contents. Scrolling text past a double row and
    // leaving the flag behind would resize whatever line happened to land there.
    void VIC::shiftRowFlags(const bool up)
    {
        if (scroll_top_ > scroll_bot_) return;
        const uint32_t below = (scroll_bot_ + 1 >= 32) ? 0xFFFFFFFFu
                                                       : ((1u << (scroll_bot_ + 1)) - 1u);
        const uint32_t region = below & ~((1u << scroll_top_) - 1u);
        const uint32_t inside = row_double_ & region;
        const uint32_t moved = up ? ((inside >> 1) & region) : ((inside << 1) & region);
        row_double_ = (row_double_ & ~region) | moved;
    }

    void VIC::cmdFillRow()
    {
        const uint16_t row_start = (cell() / kScreenWidth) * kScreenWidth;
        for (uint16_t x = 0; x < kScreenWidth; ++x)
        {
            screen_buffer_[row_start + x] = cmd_param_;
            color_buffer_[row_start + x] = attr_latch_;
        }
        dirty_flag_ = true;
    }

    // ---------------------------------------------------------------------
    // Display buffer access (host renderer).
    // ---------------------------------------------------------------------

    const std::array<uint8_t, VIC::kScreenSize> &VIC::getScreenBuffer() const
    {
        return screen_buffer_;
    }

    const std::array<uint8_t, VIC::kScreenSize> &VIC::getColorBuffer() const
    {
        return color_buffer_;
    }

    uint8_t VIC::getCharacterAt(const uint16_t x, const uint16_t y) const
    {
        if (x >= kScreenWidth || y >= kScreenHeight)
        {
            return 0x00;
        }
        return screen_buffer_[coordinatesToOffset(x, y)];
    }

    uint8_t VIC::getColorAt(const uint16_t x, const uint16_t y) const
    {
        if (x >= kScreenWidth || y >= kScreenHeight)
        {
            return kDefaultAttr;
        }
        return color_buffer_[coordinatesToOffset(x, y)];
    }

    uint8_t VIC::getFrameColorAt(const uint16_t x, const uint16_t y) const
    {
        if (x >= kScreenWidth || y >= kScreenHeight)
        {
            return kDefaultAttr;
        }
        return color_snapshot_[coordinatesToOffset(x, y)];
    }

    void VIC::setCharacterAt(const uint16_t x, const uint16_t y, const uint8_t character)
    {
        if (x >= kScreenWidth || y >= kScreenHeight)
        {
            return;
        }
        screen_buffer_[coordinatesToOffset(x, y)] = character;
        dirty_flag_ = true;
    }

    void VIC::getCursorCell(uint16_t &index, bool &hidden) const
    {
        index = cursor_index_;
        hidden = cursor_hidden_;
    }

    // ---------------------------------------------------------------------
    // Screen operations.
    // ---------------------------------------------------------------------

    void VIC::clearScreen(const uint8_t fill_char)
    {
        screen_buffer_.fill(fill_char);
        color_buffer_.fill(kDefaultAttr);
        cursor_x_ = 0;
        cursor_y_ = 0;
        cell_index_ = 0;
        dirty_flag_ = true;
    }

    void VIC::scrollUp()
    {
        cmdScrollUp();
    }

    void VIC::setCursorPosition(const uint16_t x, const uint16_t y)
    {
        if (x < kScreenWidth && y < kScreenHeight)
        {
            cursor_x_ = x;
            cursor_y_ = y;
        }
    }

    void VIC::getCursorPosition(uint16_t &x, uint16_t &y) const
    {
        x = cursor_x_;
        y = cursor_y_;
    }

    bool VIC::isDirty() const
    {
        return dirty_flag_;
    }

    void VIC::clearDirty()
    {
        dirty_flag_ = false;
    }

    uint16_t VIC::coordinatesToOffset(const uint16_t x, const uint16_t y) const
    {
        return y * kScreenWidth + x;
    }

    void VIC::offsetToCoordinates(const uint16_t offset, uint16_t &x, uint16_t &y) const
    {
        y = offset / kScreenWidth;
        x = offset % kScreenWidth;
    }
} // namespace Computer
