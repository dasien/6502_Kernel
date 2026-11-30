/**
 * @file test_gui_kernel.cpp
 * @brief Kernel 4.5's GUI set ($FF48-$FF57), the STOP-key screen clear and the
 *        RESET clear of GUI_RETURN, run on the real kernel.rom.
 *
 * Every entry is reached the way a program reaches it: a JSR through the jump
 * table from a stub in user RAM, on the whole machine as Computer6502 wires it.
 * Direct calls run with runInstructions(), which pulses no timer, so nothing
 * interrupts them; the raster and STOP tests run real machine time.
 */

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "computer/Computer6502.h"
#include "computer/CPU6502.h"
#include "computer/Cp437Font.h"
#include "computer/Memory.h"
#include "computer/Mouse.h"
#include "computer/PIA.h"
#include "computer/VIC.h"

namespace
{
    using Computer::Mouse;
    using Computer::PIA;
    using Computer::VIC;

    // The jump table. The hand-assembled stubs below spell K_PRINT_MESSAGE ($FF03),
    // K_RASTER_IRQ ($FF45) and the raster compare line ($FED1/$FED2) inline.
    constexpr uint16_t K_PTR_POLL = 0xFF48;
    constexpr uint16_t K_PTR_SHOW = 0xFF4B;
    constexpr uint16_t K_CELL_FILL = 0xFF4E;
    constexpr uint16_t K_CELL_BLIT = 0xFF51;
    constexpr uint16_t K_FONT_PUT = 0xFF54;
    constexpr uint16_t K_DEC_STR = 0xFF57;

    // Page-2 state (kernel_vars.inc).
    constexpr uint16_t PTR_X = 0x02E9;
    constexpr uint16_t PTR_Y = 0x02EB;
    constexpr uint16_t PTR_BTN = 0x02ED;
    constexpr uint16_t PTR_RAMP = 0x02EE;
    constexpr uint16_t PTR_FLAGS = 0x02EF;
    constexpr uint16_t CELL_X = 0x02F0;
    constexpr uint16_t CELL_Y = 0x02F1;
    constexpr uint16_t CELL_W = 0x02F2;
    constexpr uint16_t CELL_H = 0x02F3;
    constexpr uint16_t GUI_RETURN = 0x02F4;
    constexpr uint8_t PTR_SHOWN = 0x01;

    // Zero page the entries take parameters in.
    constexpr uint16_t MON_MSG_PTR = 0x16;
    constexpr uint16_t JUMP_VECTOR = 0x18;
    // Zero page the kernel's own timer IRQ advances, whoever is running.
    constexpr uint16_t BEEP_TIMER = 0x2A;
    constexpr uint16_t JIFFY_LO = 0x31;
    constexpr uint16_t JIFFY_HI = 0x32;

    constexpr uint16_t MODULE_BANK = 0xFE23;
    constexpr uint8_t kPointerSprite = 16;

    // Where the stubs live, and where a stub leaves the registers on return.
    constexpr uint16_t kStub = 0x0800;
    constexpr uint16_t kOutA = 0x07F0;
    constexpr uint16_t kOutX = 0x07F1;
    constexpr uint16_t kOutY = 0x07F2;

    class GuiKernel : public ::testing::Test
    {
    protected:
        Computer::Computer6502 box;
        Computer::Memory *mem = nullptr;
        Computer::CPU6502 *cpu = nullptr;
        VIC *vic = nullptr;

        void SetUp() override
        {
            box.power_on();
            box.runCycles(box.clockHz() / 4);   // zero page, vectors and devices set up
            mem = box.getMemory();
            cpu = box.getCpu();
            vic = box.getVideoChip();
        }

        void poke(uint16_t a, uint8_t v) { mem->write(a, v); }
        uint8_t peek(uint16_t a) const { return mem->read(a); }
        uint16_t peek16(uint16_t a) const { return uint16_t(peek(a) | (peek(a + 1) << 8)); }
        void poke16(uint16_t a, uint16_t v)
        {
            poke(a, uint8_t(v));
            poke(uint16_t(a + 1), uint8_t(v >> 8));
        }
        void load(uint16_t at, const std::vector<uint8_t> &bytes)
        {
            for (size_t i = 0; i < bytes.size(); ++i) poke(uint16_t(at + i), bytes[i]);
        }

        // JSR entry with A/X/Y set, interrupts masked; the registers it returns land
        // at kOutA/X/Y. Runs until the stub's spin loop, without the timer.
        void call(uint16_t entry, uint8_t a = 0, uint8_t x = 0, uint8_t y = 0)
        {
            const uint16_t done = kStub + 12;
            load(kStub, {
                0x20, uint8_t(entry), uint8_t(entry >> 8),   // JSR entry
                0x8D, uint8_t(kOutA), uint8_t(kOutA >> 8),   // STA kOutA
                0x8E, uint8_t(kOutX), uint8_t(kOutX >> 8),   // STX kOutX
                0x8C, uint8_t(kOutY), uint8_t(kOutY >> 8),   // STY kOutY
                0x4C, uint8_t(done), uint8_t(done >> 8),     // done: JMP done
            });
            cpu->reg.A = a;
            cpu->reg.X = x;
            cpu->reg.Y = y;
            cpu->reg.SP = 0xFF;
            cpu->reg.P = 0x24;                                // I set, D clear
            cpu->reg.PC = kStub;
            for (int i = 0; i < 200000 && cpu->reg.PC != done; ++i) box.runInstructions(1);
            ASSERT_EQ(cpu->reg.PC, done) << "the entry never returned";
        }

        // Fill the whole screen through the port: every glyph `ch`, every colour `attr`.
        void paintScreen(uint8_t ch, uint8_t attr)
        {
            poke(VIC::kRegAddrLo, 0);
            poke(VIC::kRegAddrHi, 0);
            for (int i = 0; i < 2000; ++i) poke(VIC::kRegChar, ch);
            poke(VIC::kRegAddrLo, 0);
            poke(VIC::kRegAddrHi, 0);
            for (int i = 0; i < 2000; ++i) poke(VIC::kRegColor, attr);
        }

        std::string screenText() const
        {
            const auto &s = vic->getScreenBuffer();
            return std::string(s.begin(), s.end());
        }

        uint16_t pointerX() const { return peek16(PTR_X); }
        uint16_t pointerY() const { return peek16(PTR_Y); }
    };

    // ---- K_PTR_POLL -----------------------------------------------------------

    TEST_F(GuiKernel, PtrPollFollowsTheMouseWhileCaptured)
    {
        Mouse *mouse = box.getMouse();
        mouse->setSourceAttached(true);
        call(K_PTR_SHOW, 1);                          // claims capture
        ASSERT_TRUE(mouse->captured());

        mouse->setPosition(421, 287);
        mouse->setButtons(Mouse::kButtonLeft | Mouse::kButtonMiddle);
        call(K_PTR_POLL);
        EXPECT_EQ(pointerX(), 421);
        EXPECT_EQ(pointerY(), 287);
        EXPECT_EQ(peek(PTR_BTN), 0x05);
        EXPECT_EQ(vic->sprite(kPointerSprite).x, 421);
        EXPECT_EQ(vic->sprite(kPointerSprite).y, 287);
        EXPECT_TRUE(vic->sprite(kPointerSprite).enabled) << "a move must keep the enable bit";

        mouse->setPosition(3, 399);
        mouse->setButtons(Mouse::kButtonRight);
        call(K_PTR_POLL);
        EXPECT_EQ(pointerX(), 3);
        EXPECT_EQ(pointerY(), 399);
        EXPECT_EQ(peek(PTR_BTN), 0x02);
        EXPECT_EQ(vic->sprite(kPointerSprite).x, 3);
        EXPECT_EQ(vic->sprite(kPointerSprite).y, 399);
    }

    TEST_F(GuiKernel, PtrPollWithNoMouseRampsOnHeldKeysFromOneToEight)
    {
        PIA *pia = box.getPia();
        poke16(PTR_X, 100);
        poke16(PTR_Y, 100);
        poke(PTR_RAMP, 0);
        pia->setKeyState(PIA::kKeyRight);

        uint16_t expect = 100;
        for (int k = 1; k <= 40; ++k)
        {
            call(K_PTR_POLL);
            const int ramp = std::min(k - 1, 28);
            const int step = ramp / 4 + 1;
            expect = uint16_t(expect + step);
            ASSERT_EQ(pointerX(), expect) << "call " << k;
            if (k <= 4) EXPECT_EQ(step, 1);
        }
        EXPECT_EQ(pointerY(), 100) << "only X was held";
        // The last calls moved 8 a call.
        call(K_PTR_POLL);
        EXPECT_EQ(pointerX(), expect + 8);
        EXPECT_EQ(vic->sprite(kPointerSprite).x, pointerX());
        EXPECT_EQ(vic->sprite(kPointerSprite).y, pointerY());

        // Letting go restarts the ramp at one pixel.
        pia->setKeyState(0);
        call(K_PTR_POLL);
        const uint16_t at = pointerX();
        pia->setKeyState(PIA::kKeyLeft);
        call(K_PTR_POLL);
        EXPECT_EQ(pointerX(), at - 1);
    }

    TEST_F(GuiKernel, PtrPollClampsToTheScreen)
    {
        PIA *pia = box.getPia();
        poke16(PTR_X, 630);
        poke16(PTR_Y, 395);
        pia->setKeyState(PIA::kKeyRight | PIA::kKeyDown);
        for (int i = 0; i < 60; ++i) call(K_PTR_POLL);
        EXPECT_EQ(pointerX(), 639);
        EXPECT_EQ(pointerY(), 399);
        EXPECT_EQ(vic->sprite(kPointerSprite).x, 639);
        EXPECT_EQ(vic->sprite(kPointerSprite).y, 399);

        pia->setKeyState(0);
        call(K_PTR_POLL);
        pia->setKeyState(PIA::kKeyLeft | PIA::kKeyUp);
        for (int i = 0; i < 200; ++i) call(K_PTR_POLL);
        EXPECT_EQ(pointerX(), 0);
        EXPECT_EQ(pointerY(), 0);
        EXPECT_EQ(vic->sprite(kPointerSprite).x, 0);
        EXPECT_EQ(vic->sprite(kPointerSprite).y, 0);
    }

    TEST_F(GuiKernel, PtrPollMapsFireAndButton2)
    {
        PIA *pia = box.getPia();
        pia->setKeyState(PIA::kKeyFire);
        call(K_PTR_POLL);
        EXPECT_EQ(peek(PTR_BTN), 0x01);
        pia->setKeyState(PIA::kKeyButton2);
        call(K_PTR_POLL);
        EXPECT_EQ(peek(PTR_BTN), 0x02);
        pia->setKeyState(PIA::kKeyFire | PIA::kKeyButton2);
        call(K_PTR_POLL);
        EXPECT_EQ(peek(PTR_BTN), 0x03);
        pia->setKeyState(0);
        call(K_PTR_POLL);
        EXPECT_EQ(peek(PTR_BTN), 0x00);
    }

    // ---- K_PTR_SHOW -------------------------------------------------------------

    TEST_F(GuiKernel, PtrShowSetsAndClearsAllThreeTogether)
    {
        Mouse *mouse = box.getMouse();
        mouse->setSourceAttached(true);
        call(K_PTR_SHOW, 1, 0x5A, 0xA5);
        EXPECT_TRUE(vic->sprite(kPointerSprite).enabled);
        EXPECT_TRUE(mouse->captured());
        EXPECT_EQ(peek(Mouse::kRegControl) & 0x01, 0x01);
        EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, PTR_SHOWN);
        EXPECT_EQ(peek(kOutX), 0x5A) << "X is preserved";
        EXPECT_EQ(peek(kOutY), 0xA5) << "Y is preserved";

        call(K_PTR_SHOW, 0);
        EXPECT_FALSE(vic->sprite(kPointerSprite).enabled);
        EXPECT_FALSE(mouse->captured());
        EXPECT_EQ(peek(Mouse::kRegControl), 0x00);
        EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0);
    }

    // ---- K_CELL_FILL / K_CELL_BLIT --------------------------------------------

    TEST_F(GuiKernel, CellFillWritesOnlyTheRectangleInBothPlanes)
    {
        struct Rect { uint8_t x, y, w, h; };
        for (const Rect r : {Rect{5, 3, 10, 4}, Rect{70, 20, 10, 5}, Rect{0, 0, 1, 1}})
        {
            paintScreen('.', 0x07);
            poke(CELL_X, r.x);
            poke(CELL_Y, r.y);
            poke(CELL_W, r.w);
            poke(CELL_H, r.h);
            call(K_CELL_FILL, '#', 0x1E);
            for (uint16_t y = 0; y < 25; ++y)
                for (uint16_t x = 0; x < 80; ++x)
                {
                    const bool in = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
                    ASSERT_EQ(vic->getCharacterAt(x, y), in ? '#' : '.') << x << "," << y;
                    ASSERT_EQ(vic->getColorAt(x, y), in ? 0x1E : 0x07) << x << "," << y;
                }
            EXPECT_EQ(peek(CELL_X), r.x);
            EXPECT_EQ(peek(CELL_W), r.w);
            EXPECT_EQ(peek(CELL_H), r.h) << "the block is not changed";
        }

        paintScreen('.', 0x07);
        poke(CELL_W, 0);
        call(K_CELL_FILL, '#', 0x1E);
        EXPECT_EQ(screenText().find('#'), std::string::npos) << "width 0 writes nothing";
    }

    TEST_F(GuiKernel, CellBlitCopiesGlyphsWithXZeroAndColoursWithXOne)
    {
        const uint8_t x0 = 12, y0 = 7, w = 6, h = 3;
        std::vector<uint8_t> src(w * h);
        for (size_t i = 0; i < src.size(); ++i) src[i] = uint8_t(0x41 + i);
        load(0x0900, src);
        std::vector<uint8_t> col(w * h);
        for (size_t i = 0; i < col.size(); ++i) col[i] = uint8_t(0x10 + i);
        load(0x0A00, col);

        paintScreen('.', 0x07);
        poke(CELL_X, x0);
        poke(CELL_Y, y0);
        poke(CELL_W, w);
        poke(CELL_H, h);

        poke16(JUMP_VECTOR, 0x0900);
        call(K_CELL_BLIT, 0, 0);
        EXPECT_EQ(peek(kOutX), 0) << "X is preserved";
        EXPECT_EQ(peek16(JUMP_VECTOR), 0x0900 + w * h) << "left just past the source";
        const auto colours = vic->getColorBuffer();   // glyph pass may recolour; snapshot

        poke16(JUMP_VECTOR, 0x0A00);
        call(K_CELL_BLIT, 0, 1);
        EXPECT_EQ(peek(kOutX), 1);

        for (uint16_t y = 0; y < 25; ++y)
            for (uint16_t x = 0; x < 80; ++x)
            {
                const bool in = x >= x0 && x < x0 + w && y >= y0 && y < y0 + h;
                if (in)
                {
                    const size_t i = size_t(y - y0) * w + (x - x0);
                    ASSERT_EQ(vic->getCharacterAt(x, y), src[i]) << x << "," << y;
                    ASSERT_EQ(vic->getColorAt(x, y), col[i]) << x << "," << y;
                }
                else
                {
                    ASSERT_EQ(vic->getCharacterAt(x, y), '.') << x << "," << y;
                    ASSERT_EQ(vic->getColorAt(x, y), 0x07) << x << "," << y;
                    ASSERT_EQ(colours[y * 80 + x], 0x07);
                }
            }
    }

    // ---- K_FONT_PUT ----------------------------------------------------------

    TEST_F(GuiKernel, FontPutLandsYGlyphsAtTheByteIndex)
    {
        const uint16_t index = 2 * 4096 + 0x41 * 16;   // set 2, glyph 'A'
        const int glyphs = 3;
        std::vector<uint8_t> src(glyphs * 16);
        for (size_t i = 0; i < src.size(); ++i) src[i] = uint8_t(0xC3 ^ (i * 7));
        load(0x0C00, src);

        auto readFont = [&](uint16_t at, size_t n) {
            poke(VIC::kRegFontLo, uint8_t(at));
            poke(VIC::kRegFontHi, uint8_t(at >> 8));
            std::vector<uint8_t> out(n);
            for (auto &b : out) b = peek(VIC::kRegFontData);
            return out;
        };
        const auto before = readFont(uint16_t(index - 16), 16);
        const auto after = readFont(uint16_t(index + glyphs * 16), 16);

        poke16(JUMP_VECTOR, 0x0C00);
        call(K_FONT_PUT, uint8_t(index), uint8_t(index >> 8), glyphs);

        EXPECT_EQ(readFont(index, src.size()), src);
        EXPECT_EQ(readFont(uint16_t(index - 16), 16), before) << "the glyph below is unchanged";
        EXPECT_EQ(readFont(uint16_t(index + glyphs * 16), 16), after) << "the glyph above too";
        EXPECT_EQ(peek16(JUMP_VECTOR), 0x0C00 + glyphs * 16);

        // Y = 0 copies nothing.
        poke16(JUMP_VECTOR, 0x0C00);
        const auto untouched = readFont(0x0000, 16);
        call(K_FONT_PUT, 0, 0, 0);
        EXPECT_EQ(readFont(0x0000, 16), untouched);
    }

    // ---- K_DEC_STR -----------------------------------------------------------

    TEST_F(GuiKernel, DecStrWritesNulTerminatedDigitsWithTheLengthInY)
    {
        const struct { uint32_t v; const char *s; } cases[] = {
            {0, "0"}, {9, "9"}, {10, "10"}, {65535, "65535"}, {0xFFFFFFFFu, "4294967295"},
        };
        for (const auto &c : cases)
        {
            for (int i = 0; i < 16; ++i) poke(uint16_t(0x0D00 + i), 0xEE);
            for (int i = 0; i < 4; ++i) poke(uint16_t(0x0B00 + i), uint8_t(c.v >> (8 * i)));
            poke16(MON_MSG_PTR, 0x0D00);
            call(K_DEC_STR, 0x00, 0x0B);
            const size_t len = std::strlen(c.s);
            std::string got;
            for (size_t i = 0; i < len; ++i) got += char(peek(uint16_t(0x0D00 + i)));
            EXPECT_EQ(got, c.s);
            EXPECT_EQ(peek(uint16_t(0x0D00 + len)), 0x00) << c.s << " is NUL-terminated";
            EXPECT_EQ(peek(kOutY), len) << c.s;
            EXPECT_EQ(peek16(MON_MSG_PTR), 0x0D00) << "the destination pointer is kept";
        }
    }

    // ---- K_PTR_POLL from a raster handler -------------------------------------

    TEST_F(GuiKernel, PtrPollInARasterHandlerLeavesTheMainLineAlone)
    {
        box.getPia()->setKeyState(PIA::kKeyRight | PIA::kKeyDown);   // the busy path

        // Main line: load A/X/Y, install the handler, then check them forever.
        const uint16_t loop = 0x0814, fail = 0x0830;
        load(0x0800, {
            0xA9, 100, 0x8D, 0xD1, 0xFE,        // LDA #100 / STA RASTER_CMP_LO
            0xA9, 0x00, 0x8D, 0xD2, 0xFE,       // LDA #0   / STA RASTER_CMP_HI
            0xA9, 0x80, 0xA2, 0x08,             // LDA #<$0880 / LDX #>$0880
            0x20, 0x45, 0xFF,                   // JSR K_RASTER_IRQ
            0x58,                               // CLI
            0xEA, 0xEA,                         // (pad to loop)
        });
        load(loop, {
            0xA9, 0x11, 0xA2, 0x22, 0xA0, 0x33, // loop: LDA #$11 / LDX #$22 / LDY #$33
            // check: CMP #$11 / BNE fail / CPX #$22 / BNE fail / CPY #$33 / BNE fail
            0xC9, 0x11, 0xD0, 0x12, 0xE0, 0x22, 0xD0, 0x0E, 0xC0, 0x33, 0xD0, 0x0A,
            0xEE, 0xF8, 0x07,                   // INC $07F8 (abs: no zero page)
            0x4C, 0x1A, 0x08,                   // JMP check
        });
        load(fail, {
            0x8D, 0xF0, 0x07, 0x8E, 0xF1, 0x07, 0x8C, 0xF2, 0x07,
            0xEE, 0xFF, 0x07,                   // INC $07FF: the failure flag
            0x4C, 0x3C, 0x08,                   // JMP *
        });
        load(0x0880, {
            0x20, 0x48, 0xFF,                   // JSR K_PTR_POLL
            0xEE, 0xFA, 0x07, 0xD0, 0x03,       // INC $07FA / BNE +3
            0xEE, 0xFB, 0x07,                   // INC $07FB
            0x60,                               // RTS
        });
        poke(0x07FF, 0);
        poke16(0x07FA, 0);
        poke16(PTR_X, 0);
        poke16(PTR_Y, 0);

        cpu->reg.SP = 0xFF;
        cpu->reg.P = 0x24;
        cpu->reg.PC = 0x0800;
        box.runCycles(box.clockHz() / 60 * 2);    // installed and into the loop
        ASSERT_EQ(peek(0x07FF), 0);

        std::array<uint8_t, 256> zp{};
        for (int i = 0; i < 256; ++i) zp[i] = peek(uint16_t(i));
        const uint16_t calls0 = peek16(0x07FA);

        box.runCycles(box.clockHz() * 10);        // 600 frames
        const int calls = uint16_t(peek16(0x07FA) - calls0);
        EXPECT_GE(calls, 598);
        EXPECT_LE(calls, 602);
        EXPECT_EQ(peek(0x07FF), 0) << "the main line saw A/X/Y change: A=" << int(peek(kOutA))
                                   << " X=" << int(peek(kOutX)) << " Y=" << int(peek(kOutY));
        EXPECT_GT(pointerX(), 0) << "the handler did move the pointer";

        for (int i = 0; i < 256; ++i)
        {
            if (i == JIFFY_LO || i == JIFFY_HI || i == BEEP_TIMER) continue;   // the timer IRQ's
            EXPECT_EQ(peek(uint16_t(i)), zp[i]) << "zero page $" << std::hex << i;
        }
    }

    // ---- STOP -----------------------------------------------------------------

    class GuiStop : public GuiKernel
    {
    protected:
        // A GUI-shaped screen: a soft font in set 3 with 'A' scribbled, every cell
        // 'A', sprites on, a raster handler installed, the pointer shown, and the
        // relaunch flag set. Then spin.
        void showGui()
        {
            poke(VIC::kRegFontLo, uint8_t((3 * 4096 + 'A' * 16) & 0xFF));
            poke(VIC::kRegFontHi, uint8_t((3 * 4096 + 'A' * 16) >> 8));
            for (int i = 0; i < 16; ++i) poke(VIC::kRegFontData, 0xFF);
            poke(VIC::kRegCmdParam, 3);
            poke(VIC::kRegCmd, VIC::kCmdFontSet);
            poke(VIC::kRegCmd, VIC::kCmdFontRam);
            paintScreen('A', 0x1F);
            poke(VIC::kRegSpriteFirst + 3, 0x80);    // sprite 0 on
            ASSERT_NE(std::memcmp(vic->glyphRows('A'), &Computer::kCp437Font['A' * 16], 16), 0);

            call(K_PTR_SHOW, 1);
            poke(GUI_RETURN, 1);
            load(0x0880, {0x20, 0x48, 0xFF, 0x60});  // handler: JSR K_PTR_POLL / RTS
            load(0x0800, {
                0xA9, 100, 0x8D, 0xD1, 0xFE, 0xA9, 0x00, 0x8D, 0xD2, 0xFE,
                0xA9, 0x80, 0xA2, 0x08, 0x20, 0x45, 0xFF,   // JSR K_RASTER_IRQ
                0x58, 0x4C, 0x12, 0x08,                     // CLI / JMP *
            });
            cpu->reg.SP = 0xFF;
            cpu->reg.P = 0x24;
            cpu->reg.PC = 0x0800;
            box.runCycles(box.clockHz() / 10);
            ASSERT_NE(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster not on";
            ASSERT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, PTR_SHOWN);
        }

        void stop()
        {
            cpu->requestNmi();
            box.runCycles(box.clockHz() / 2);
        }

        void expectTextScreen()
        {
            EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
            EXPECT_EQ(std::memcmp(vic->glyphRows('A'), &Computer::kCp437Font['A' * 16], 16), 0)
                << "not the ROM font, set 0";
            for (uint8_t s = 0; s < VIC::kSpriteCount; ++s)
                EXPECT_FALSE(vic->sprite(s).enabled) << "sprite " << int(s);
            EXPECT_EQ(peek(Mouse::kRegControl), 0x00);
            EXPECT_FALSE(box.getMouse()->captured());
            EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0);
            EXPECT_EQ(peek(GUI_RETURN), 0);
            EXPECT_EQ(peek(MODULE_BANK), 4) << "not in the monitor";
            const std::string text = screenText();
            EXPECT_NE(text.find("MFC MONITOR"), std::string::npos) << "no banner";
            EXPECT_EQ(text.find("AAAAAAAAAA"), std::string::npos) << "the GUI's cells remain";
        }
    };

    TEST_F(GuiStop, StopFromAShownPointerClearsToAReadableMonitor)
    {
        box.getMouse()->setSourceAttached(true);
        showGui();
        ASSERT_TRUE(box.getMouse()->captured());
        stop();
        expectTextScreen();
    }

    // Option b: gated on PTR_SHOWN, not MOUSE_CTL. With no host pointer, capture reads
    // 0 the whole time, and STOP must still clear.
    TEST_F(GuiStop, StopClearsOnPtrShownEvenWithNoMouseAttached)
    {
        showGui();
        ASSERT_EQ(peek(Mouse::kRegControl), 0x00) << "capture should read 0 headless";
        stop();
        expectTextScreen();
    }

    TEST_F(GuiStop, StopFromAnOrdinaryProgramLeavesItsScreen)
    {
        ASSERT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0);
        ASSERT_FALSE(vic->sprite(kPointerSprite).enabled);
        const char msg[] = "ORDINARY PROGRAM OUTPUT 4711";
        for (size_t i = 0; i < sizeof msg; ++i) poke(uint16_t(0x0900 + i), uint8_t(msg[i]));
        load(0x0800, {
            0xA9, 0x00, 0xA0, 0x09,             // LDA #<$0900 / LDY #>$0900
            0x85, 0x16, 0x84, 0x17,             // STA/STY MON_MSG_PTR
            0x20, 0x03, 0xFF,                   // JSR K_PRINT_MESSAGE
            0x58, 0x4C, 0x0C, 0x08,             // CLI / JMP *
        });
        cpu->reg.SP = 0xFF;
        cpu->reg.P = 0x24;
        cpu->reg.PC = 0x0800;
        box.runCycles(box.clockHz() / 10);
        ASSERT_NE(screenText().find(msg), std::string::npos) << "the program did not print";

        stop();
        EXPECT_EQ(peek(MODULE_BANK), 4) << "not in the monitor";
        const std::string text = screenText();
        EXPECT_NE(text.find(msg), std::string::npos) << "the screen was cleared";
        EXPECT_EQ(text.find("MFC MONITOR"), std::string::npos) << "break-in has no banner";
    }

    // ---- RESET ----------------------------------------------------------------

    TEST_F(GuiKernel, ResetClearsGuiReturn)
    {
        poke(GUI_RETURN, 0xA5);
        poke(PTR_FLAGS, PTR_SHOWN);
        poke(0x02F5, 0x5A);                     // above the cleared range: a control
        box.reset();
        box.runCycles(box.clockHz() / 4);
        EXPECT_EQ(peek(GUI_RETURN), 0x00);
        EXPECT_EQ(peek(PTR_FLAGS), 0x00);
        EXPECT_EQ(peek(0x02F5), 0x5A) << "the host's reset cleared RAM; this test proves nothing";
    }
}
