/**
 * @file test_gui_desk.cpp
 * @brief DESK: the launcher stub on disk, the GUI ROM in module bank 2, and the
 *        quit sequence that returns to the ] prompt (GUI slice 1).
 *
 * Each test boots the real kernel and DOS from a disk holding the real DESK.PRG,
 * types DESK at the prompt and drives the module with keystrokes, the way a user
 * would. The machine runs on instruction counts with no timer pulsed, so nothing
 * interrupts the module.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "computer/BlockDevice.h"
#include "computer/Computer6502.h"
#include "computer/CPU6502.h"
#include "computer/Cp437Font.h"
#include "computer/Memory.h"
#include "computer/Mouse.h"
#include "computer/PIA.h"
#include "computer/VIC.h"
#include "support/fat16_image.h"

namespace
{
    using Computer::Mouse;
    using Computer::VIC;
    using mfcdos_test::Fat16File;
    using mfcdos_test::Fat16ImageBuilder;

    constexpr int kBootInstructions = 400000;
    constexpr int kRunInstructions = 400000;

    constexpr uint16_t MODULE_BANK = 0xFE23;
    constexpr uint16_t PTR_FLAGS = 0x02EF;
    constexpr uint16_t GUI_RETURN = 0x02F4;
    constexpr uint8_t PTR_SHOWN = 0x01;

    // The linker's label file ("al 00B003 .GUI_IDLE"), name -> address.
    std::map<std::string, uint16_t> readLabels(const char *path)
    {
        std::map<std::string, uint16_t> out;
        std::ifstream f(path);
        std::string kind, addr, name;
        while (f >> kind >> addr >> name)
            if (kind == "al" && name.size() > 1)
                out[name.substr(1)] = static_cast<uint16_t>(std::stoul(addr, nullptr, 16));
        return out;
    }

    // The desktop pattern: an 8x8 pattern indexed by y and 7, bit 7 the leftmost pixel.
    constexpr uint8_t kDeskPattern[8] = {0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55};
    constexpr uint8_t kDeskAttr = 0x07;
    constexpr uint64_t kCyclesPerFrame =
        Computer::Computer6502::kDefaultClockHz / Computer::Computer6502::kJiffyHz;

    // The module's zero page and state page (src/kernel/gui/gui.asm).
    constexpr uint16_t MAP_X = 0x45, MAP_Y = 0x47, MAP_SET = 0x49, MAP_GLYPH = 0x4A,
                       MAP_ROW = 0x4B, MAP_BIT = 0x4C, MAP_FONT = 0x4D;
    constexpr uint16_t BAND_SET = 0x0400;

    std::vector<uint8_t> readFile(const std::string &path)
    {
        std::ifstream f(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
    }

    // The committed proportional font (programs/desk/DESK.FNT), read by the layout
    // documented in gui.asm: header, bit-offset table, strip.
    struct PropFont
    {
        std::vector<uint8_t> raw;
        bool load()
        {
            raw = readFile(DESK_FNT_PATH);
            return raw.size() > 200;
        }
        int stripBytes() const { return raw[6] | (raw[7] << 8); }
        int first() const { return raw[4]; }
        int last() const { return raw[5]; }
        int offset(int ch) const
        {
            const size_t at = 8 + 2 * size_t(ch - first());
            return raw[at] | (raw[at + 1] << 8);
        }
        int width(int ch) const { return offset(ch + 1) - offset(ch); }
        // Column c (0-based) of glyph ch in pixel row y: 1 = foreground.
        int bit(int ch, int c, int y) const
        {
            const int b = offset(ch) + c;
            const size_t strip = 8 + 2 * size_t(last() - first() + 2);
            return (raw[strip + size_t(y) * size_t(stripBytes()) + size_t(b / 8)] >> (7 - b % 8)) & 1;
        }
    };

    // One pixel of the plane out of the nine font sets (readFont's bytes).
    int planePixel(const std::vector<uint8_t> &font, int x, int y)
    {
        const int cx = x / 8, cy = y / 16, band = cy / 3;
        const int glyph = (cy % 3) * 80 + cx;
        return (font[size_t(band) * 4096 + size_t(glyph) * 16 + size_t(y % 16)] >> (7 - x % 8)) & 1;
    }

    constexpr uint16_t TXT_PTR = 0x54;
    constexpr uint16_t kStringAt = 0x7F00;    // user RAM, clear of the font at $7000
    constexpr uint8_t kBarAttr = 0x70;

    class DeskTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            deskPrg_ = readFile(DESK_PRG_PATH);
            ASSERT_FALSE(deskPrg_.empty()) << "no DESK.PRG at " << DESK_PRG_PATH;
        }

        void TearDown() override
        {
            if (!image_.empty()) std::remove(image_.c_str());
        }

        // Boot to the ] prompt from a disk that holds DESK.PRG.
        void boot(bool withFont = true)
        {
            image_ = (std::filesystem::temp_directory_path() / "mfc_desk_test.img").string();
            std::vector<Fat16File> files = {{"DESK.PRG", deskPrg_, ""}};
            if (withFont) files.push_back({"DESK.FNT", readFile(DESK_FNT_PATH), "SYSTEM"});
            const std::vector<uint8_t> img = Fat16ImageBuilder::build(files);
            std::ofstream f(image_, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char *>(img.data()),
                    static_cast<std::streamsize>(img.size()));
            f.close();
            box_.getBlockDevice()->setImagePath(image_);
            box_.power_on();
            box_.runInstructions(kBootInstructions);
            ASSERT_NE(screen().find("OPERATIONAL"), std::string::npos) << screen();
        }

        void type(const std::string &s)
        {
            for (char c : s) box_.getPia()->addKeypress(static_cast<uint8_t>(c));
            box_.runInstructions(kRunInstructions);
        }

        // From the prompt: DESK, and the module is running.
        void launch()
        {
            type("DESK\r");
            ASSERT_EQ(bank(), 2) << screen();
        }

        uint8_t bank() { return box_.getMemory()->read(MODULE_BANK); }
        uint8_t peek(uint16_t a) { return box_.getMemory()->read(a); }
        void poke(uint16_t a, uint8_t v) { box_.getMemory()->write(a, v); }

        std::string screen()
        {
            std::string out;
            for (int y = 0; y < 25; y++)
            {
                for (int x = 0; x < 80; x++)
                    out.push_back(static_cast<char>(box_.getVideoChip()->getCharacterAt(
                        static_cast<uint16_t>(x), static_cast<uint16_t>(y))));
                out.push_back('\n');
            }
            return out;
        }

        // Sprite 16 is the pointer; its Y-high register carries the enable bit.
        static constexpr uint16_t kSpr16YHi =
            VIC::kRegSpriteFirst + 16 * VIC::kSpriteStride + 3;      // $FEC8
        static constexpr uint8_t kSprEnable = 0x80;

        // Set up what a running desktop leaves in the machine, by hand: the pointer
        // shown (sprite 16 enabled) with capture claimed, the raster interrupt on, the
        // relaunch flag set, and 'A' scribbled in every one of the 16 font sets.
        void dirtyTheMachine()
        {
            box_.getMouse()->setSourceAttached(true);
            poke(Mouse::kRegControl, 0x01);                       // capture
            ASSERT_TRUE(box_.getMouse()->captured());
            poke(PTR_FLAGS, peek(PTR_FLAGS) | PTR_SHOWN);
            poke(kSpr16YHi, uint8_t(peek(kSpr16YHi) | kSprEnable));
            ASSERT_NE(peek(kSpr16YHi) & kSprEnable, 0);
            poke(VIC::kRegRasterCtl, VIC::kRasterEnable);
            ASSERT_NE(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0);
            poke(GUI_RETURN, 1);
            for (int set = 0; set < 16; ++set)
            {
                const uint16_t at = uint16_t(set * 4096 + 'A' * 16);
                poke(VIC::kRegFontLo, uint8_t(at & 0xFF));
                poke(VIC::kRegFontHi, uint8_t(at >> 8));
                for (int i = 0; i < 16; ++i) poke(VIC::kRegFontData, 0xFF);
            }
        }

        // One font set's 'A' read back through the font port.
        bool setAIsCp437(int set)
        {
            const uint16_t at = uint16_t(set * 4096 + 'A' * 16);
            poke(VIC::kRegFontLo, uint8_t(at & 0xFF));
            poke(VIC::kRegFontHi, uint8_t(at >> 8));
            for (int i = 0; i < 16; ++i)
                if (peek(VIC::kRegFontData) != Computer::kCp437Font['A' * 16 + i]) return false;
            return true;
        }

        void expectAtPrompt()
        {
            EXPECT_EQ(bank(), 0) << screen();
            const std::string s = screen();
            EXPECT_NE(s.find(']'), std::string::npos) << s;
            EXPECT_EQ(s.find("DESK"), std::string::npos) << "the screen was not cleared\n" << s;
        }

        // ---- the machine, stepped with the real frame and jiffy events -------------
        // The same event rules as Computer6502::runCycles (raster poll after every
        // instruction; the jiffy IRQ and the frame boundary every 66,666 cycles), one
        // instruction at a time so an elapsed time is the CPU's own cycle count.
        void startClock()
        {
            labels_ = readLabels(GUI_LBL_PATH);
            ASSERT_FALSE(labels_.empty()) << "no label file at " << GUI_LBL_PATH;
            idle_ = labels_.at("GUI_IDLE");
            bandIrq_ = labels_.at("GUI_BAND_IRQ");
            irqVec_ = uint16_t(peek(0xFFFE) | (peek(0xFFFF) << 8));
            auto *cpu = box_.getCpu();
            box_.getVideoChip()->endFrame(cpu->getCycles());
            nextJiffy_ = cpu->getCycles() + kCyclesPerFrame;
            frames_ = 0;
        }

        void tick()
        {
            auto *cpu = box_.getCpu();
            auto *vic = box_.getVideoChip();
            const uint16_t pc0 = cpu->reg.PC;
            const bool rti = inIrq_ && peek(pc0) == 0x40;
            const uint64_t c0 = cpu->getCycles();
            cpu->executeSingleInstruction();
            const uint64_t dc = cpu->getCycles() - c0;
            if (!inIrq_)
            {
                if (dc == 7 && cpu->reg.PC == irqVec_)
                {
                    inIrq_ = true; episode_ = 7; episodeIsBand_ = false;
                }
            }
            else
            {
                episode_ += dc;
                if (pc0 == bandIrq_) episodeIsBand_ = true;
                if (rti)
                {
                    inIrq_ = false;
                    if (episodeIsBand_) { bandCycles_ += episode_; ++bandIrqs_; }
                }
            }
            if (cpu->getCycles() >= vic->nextRasterEvent()) vic->pollRaster();
            if (cpu->getCycles() >= nextJiffy_)
            {
                const uint64_t boundary = nextJiffy_;
                nextJiffy_ += kCyclesPerFrame;
                box_.getPia()->pulseTimerIrq();
                vic->endFrame(boundary);
                ++frames_;
                if (onFrame_) onFrame_();
            }
        }

        // Step until the module is back at its idle poll (a clean main-line point).
        void runToIdle()
        {
            for (long n = 0; box_.getCpu()->reg.PC != idle_; ++n)
            {
                ASSERT_LT(n, 20'000'000L) << "never reached GUI_IDLE";
                tick();
            }
        }

        void runFrames(long n)
        {
            const long goal = frames_ + n;
            while (frames_ < goal) tick();
        }

        // JSR addr from the idle poll; the elapsed cycles to its RTS, interrupts and all.
        uint64_t call(uint16_t addr)
        {
            runToIdle();
            auto *cpu = box_.getCpu();
            const uint16_t ret = uint16_t(idle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = addr;
            const uint64_t t0 = cpu->getCycles();
            for (long n = 0; cpu->reg.PC != idle_; ++n)
            {
                if (n > 20'000'000L) { ADD_FAILURE() << "call never returned"; break; }
                tick();
            }
            return cpu->getCycles() - t0;
        }

        // As call(), with A and X set at the JSR (a menu table's address, say).
        uint64_t callAX(uint16_t addr, uint8_t a, uint8_t x)
        {
            runToIdle();
            auto *cpu = box_.getCpu();
            const uint16_t ret = uint16_t(idle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = addr;
            cpu->reg.A = a;
            cpu->reg.X = x;
            const uint64_t t0 = cpu->getCycles();
            for (long n = 0; cpu->reg.PC != idle_; ++n)
            {
                if (n > 20'000'000L) { ADD_FAILURE() << "call never returned"; break; }
                tick();
            }
            return cpu->getCycles() - t0;
        }

        // The first `sets` font sets through the font port.
        std::vector<uint8_t> readFont(int sets)
        {
            poke(VIC::kRegFontLo, 0);
            poke(VIC::kRegFontHi, 0);
            std::vector<uint8_t> out(size_t(sets) * 4096);
            for (auto &b : out) b = peek(VIC::kRegFontData);
            return out;
        }

        // Boot, launch, and run until the display is set up and the bands are running.
        void bootDesk()
        {
            boot();
            launch();
            ASSERT_NO_FATAL_FAILURE(startClock());
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
        }

        // ---- menus: the module's tables read out of its ROM image --------------------
        struct MenuItem { std::string text; int type; int target; };
        struct Menu
        {
            int top, bottom, left, right, count, orient;
            std::vector<MenuItem> items;
        };

        Menu readMenu(const std::vector<uint8_t> &rom, size_t addr)
        {
            auto word = [&](size_t a) { return rom[a - 0xB000] | (rom[a - 0xB000 + 1] << 8); };
            Menu m{};
            m.top = word(addr);
            m.bottom = word(addr + 2);
            m.left = word(addr + 4);
            m.right = word(addr + 6);
            m.count = rom[addr - 0xB000 + 8] & 0x1F;
            m.orient = rom[addr - 0xB000 + 8] & 0x80;
            for (int k = 0; k < m.count; ++k)
            {
                const size_t it = addr + 9 + 5 * size_t(k);
                MenuItem mi{};
                for (size_t t = size_t(word(it)); rom[t - 0xB000]; ++t) mi.text.push_back(char(rom[t - 0xB000]));
                mi.type = rom[it - 0xB000 + 2];
                mi.target = word(it + 3);
                m.items.push_back(mi);
            }
            return m;
        }

        // The state page's title slots (BAR_X): slot i spans cells [BAR_X[i], BAR_X[i+1]).
        static constexpr uint16_t BAR_X = 0x0472, TEST_COUNT = 0x046F, MENU_OPEN = 0x045A,
                                  MENU_HI = 0x045B, MENU_CX = 0x045C, BAR_SEL = 0x0471,
                                  EVT_FLAGS = 0x0430;
        static constexpr uint8_t kMenuAttr = 0x70, kMenuHiAttr = 0x07;

        int slotStart(int i) { return peek(uint16_t(BAR_X + i)) * 8; }
        int titleX(int i) { return (slotStart(i) + slotStart(i + 1)) / 2; }

        // Host mouse: move, let two frames poll it, press for three, release, settle.
        void moveTo(int x, int y)
        {
            box_.getMouse()->setPosition(x, y);
            runFrames(2);
        }
        void click(int x, int y)
        {
            moveTo(x, y);
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            runFrames(3);
            box_.getMouse()->setButtons(0);
            runFrames(2);
        }

        // Quit through the menu with the host mouse: File, then its Quit item.
        void quitThroughMenu()
        {
            const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
            const Menu file = readMenu(rom, labels_.at("FILE_MENU"));
            int quit = -1;
            for (int k = 0; k < file.count; ++k)
                if (file.items[size_t(k)].text == "Quit") quit = k;
            ASSERT_GE(quit, 0);
            click(titleX(0), 8);
            ASSERT_NE(peek(MENU_OPEN), 0) << "File did not drop";
            click(file.left + 16, file.top + 16 * quit + 8);
            for (int i = 0; i < 20 && bank() != 0; ++i) runFrames(1);
        }

        std::map<std::string, uint16_t> labels_;
        uint16_t idle_ = 0, bandIrq_ = 0, irqVec_ = 0;
        uint64_t nextJiffy_ = 0;
        long frames_ = 0;
        std::function<void()> onFrame_;
        bool inIrq_ = false, episodeIsBand_ = false;
        uint64_t episode_ = 0, bandCycles_ = 0, bandIrqs_ = 0;

        Computer::Computer6502 box_;
        std::vector<uint8_t> deskPrg_;
        std::string image_;
    };

    // ---- the artifacts ---------------------------------------------------------

    TEST_F(DeskTest, TheStubBodyIs21BytesAtTheProgramLoadAddress)
    {
        ASSERT_EQ(deskPrg_.size(), 2u + 21u);
        EXPECT_EQ(deskPrg_[0], 0x00);     // load address $0800, little-endian
        EXPECT_EQ(deskPrg_[1], 0x08);
    }

    TEST_F(DeskTest, TheGuiRomIs16KbWithANonzeroEntryAndAnIdentityBlock)
    {
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        ASSERT_EQ(rom.size(), 0x4000u);
        EXPECT_NE(rom[0], 0x00) << "an entry of $00 reads as an unpopulated bank";
        const uint8_t id[16] = {'M', 'F', 'C', 0x01, 'G', 'U', 'I', ' ', ' ', ' ', ' ', ' ',
                                0x00, 0x40, 0x00, 0x00};
        EXPECT_EQ(std::memcmp(&rom[0x3FF0], id, 16), 0);
    }

    // ---- launch and quit -------------------------------------------------------

    TEST_F(DeskTest, TypingDeskMapsBankTwoAndRunsTheModule)
    {
        boot();
        launch();
        // Stepped one instruction at a time, with the frame clock running (the main
        // loop waits on the frame), the CPU is in the module's window (it calls the
        // kernel for the keys and the frame wait, so not on every step).
        ASSERT_NO_FATAL_FAILURE(startClock());
        int inModule = 0;
        for (int i = 0; i < 60000; ++i)
        {
            tick();
            const uint16_t pc = box_.getCpu()->reg.PC;
            if (pc >= 0xB000 && pc < 0xF000) ++inModule;
        }
        EXPECT_GT(inModule, 0) << "the module is not what is running";
    }

    // Criteria 8 and 11: Quit (the File menu's last item) is the way out, and it leaves
    // everything as the old Q key did.
    TEST_F(DeskTest, TheQuitMenuItemQuitsThroughTheQuitSequenceToThePrompt)
    {
        {
            boot();
            box_.getMouse()->setSourceAttached(true);
            launch();
            ASSERT_NO_FATAL_FAILURE(startClock());
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
            dirtyTheMachine();
            for (int set = 0; set < 16; ++set)
                ASSERT_FALSE(setAIsCp437(set)) << "font set " << set << " not dirtied";

            ASSERT_NO_FATAL_FAILURE(quitThroughMenu());

            expectAtPrompt();
            // An end-state check: the clear on the way back to ] also turns the raster
            // off, so this holds even without DESK's own K_RASTER_IRQ call.
            EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
            // The clear does not reload font RAM, so these depend on DESK's font reset.
            for (int set = 0; set < 16; ++set)
                EXPECT_TRUE(setAIsCp437(set)) << "font set " << set << " not reset to CP437";
            EXPECT_EQ(peek(GUI_RETURN), 0);
            // Ruling 68: K_PTR_SHOW with A=0 -- hidden, capture released, PTR_SHOWN clear.
            EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0) << "PTR_SHOWN left set";
            // End state, like the raster: the clear also turns every sprite off.
            EXPECT_EQ(peek(kSpr16YHi) & kSprEnable, 0) << "pointer sprite still enabled";
            EXPECT_FALSE(box_.getMouse()->captured());
            EXPECT_EQ(peek(Mouse::kRegControl), 0x00);
            // The hardware cursor is back, and the next frame is drawn from the ROM font,
            // set 0, with no band split left.
            uint16_t cell = 0;
            bool hidden = true;
            box_.getVideoChip()->getCursorCell(cell, hidden);
            EXPECT_FALSE(hidden) << "hardware cursor still hidden";
            ASSERT_NO_FATAL_FAILURE(startClock());
            runFrames(3);
            const auto &bands = box_.getVideoChip()->frameBands();
            ASSERT_EQ(bands.size(), 1u) << "bands still split";
            EXPECT_FALSE(bands[0].state.font_ram_active) << "not the ROM font";
            EXPECT_EQ(bands[0].state.font_set, 0);
        }
    }

    // ---- the display core ------------------------------------------------------

    TEST_F(DeskTest, TheTileMapperTurnsAPixelIntoSetGlyphRowAndBit)
    {
        bootDesk();
        struct P { int x, y; };
        const P pts[] = {{0, 0}, {639, 399}, {7, 15}, {8, 16}, {5, 47}, {5, 48},
                         {639, 0}, {0, 399}, {320, 200}, {123, 321}, {600, 383}, {600, 384}};
        for (const P &p : pts)
        {
            SCOPED_TRACE("pixel " + std::to_string(p.x) + "," + std::to_string(p.y));
            poke(MAP_X, uint8_t(p.x & 0xFF)); poke(MAP_X + 1, uint8_t(p.x >> 8));
            poke(MAP_Y, uint8_t(p.y & 0xFF)); poke(MAP_Y + 1, uint8_t(p.y >> 8));
            call(labels_.at("GUI_MAP"));
            const int cx = p.x / 8, cy = p.y / 16, band = cy / 3;
            const int glyph = (cy % 3) * 80 + cx, row = p.y % 16, bit = 7 - (p.x % 8);
            EXPECT_EQ(peek(MAP_SET), band);
            EXPECT_EQ(peek(MAP_GLYPH), glyph);
            EXPECT_EQ(peek(MAP_ROW), row);
            EXPECT_EQ(peek(MAP_BIT), bit);
            EXPECT_EQ(peek(MAP_FONT) | (peek(MAP_FONT + 1) << 8), band * 4096 + glyph * 16 + row);
        }
        // The set comes from the band table, not from the band number.
        const uint8_t saved = peek(BAND_SET + 3);
        poke(BAND_SET + 3, 12);
        poke(MAP_X, 16); poke(MAP_X + 1, 0); poke(MAP_Y, 160); poke(MAP_Y + 1, 0);   // cell row 10: band 3
        call(labels_.at("GUI_MAP"));
        EXPECT_EQ(peek(MAP_SET), 12);
        EXPECT_EQ(peek(MAP_FONT + 1) >> 4, 12);
        poke(BAND_SET + 3, saved);
    }

    TEST_F(DeskTest, TheDesktopIsHiddenCursorColoursAndPatternInNineFontSets)
    {
        bootDesk();
        uint16_t cell = 0;
        bool hidden = false;
        box_.getVideoChip()->getCursorCell(cell, hidden);
        EXPECT_TRUE(hidden) << "hardware cursor still shown";

        // The cell plane: every cell holds its band's glyph code and the desktop colours.
        for (int cy = 0; cy < 25; ++cy)
            for (int cx = 0; cx < 80; ++cx)
            {
                ASSERT_EQ(box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy)),
                          (cy % 3) * 80 + cx) << "glyph at " << cx << "," << cy;
                ASSERT_EQ(box_.getVideoChip()->getColorAt(uint16_t(cx), uint16_t(cy)),
                          cy == 0 ? kBarAttr : kDeskAttr)
                    << "colour at " << cx << "," << cy;
            }

        // The font sets: every pixel of the 640x400 plane is the pattern.
        const std::vector<uint8_t> font = readFont(9);
        long wrong = 0;
        for (int y = 16; y < 400; ++y)          // below the menu bar (cell row 0)
            for (int x = 0; x < 640; ++x)
            {
                const int cx = x / 8, cy = y / 16, band = cy / 3;
                const int glyph = (cy % 3) * 80 + cx;
                const uint8_t byte = font[size_t(band) * 4096 + size_t(glyph) * 16 + size_t(y % 16)];
                const int bit = 7 - (x % 8);
                const int want = (kDeskPattern[y & 7] >> bit) & 1;
                if (((byte >> bit) & 1) != want) ++wrong;
            }
        EXPECT_EQ(wrong, 0) << "pixels that differ from the desktop pattern";
    }

    TEST_F(DeskTest, NineBandsEveryFrameOnTheirCompareLinesAndNeverPresent)
    {
        bootDesk();
        box_.getVideoChip()->takePresent();               // forget anything before DESK ran
        long checked = 0, bad = 0;
        onFrame_ = [&]
        {
            const auto &b = box_.getVideoChip()->frameBands();
            ++checked;
            bool ok = b.size() == 9;
            for (size_t k = 0; ok && k < b.size(); ++k)
                ok = b[k].line == 48 * k && b[k].state.font_set == k && b[k].state.font_ram_active;
            if (!ok) ++bad;
        };
        runFrames(90);
        onFrame_ = nullptr;
        EXPECT_GE(checked, 90);
        EXPECT_EQ(bad, 0) << "frames without 9 bands on lines 0, 48 ... 384 with sets 0-8";
        // $FECD is never written: a write would present, and a presenting frame is
        // not drawn in bands.
        EXPECT_FALSE(box_.getVideoChip()->takePresent());
        EXPECT_FALSE(box_.getVideoChip()->presentDriven());
        EXPECT_TRUE(box_.getVideoChip()->drawInBands());
    }

    TEST_F(DeskTest, TheModuleHasNoStoreToTheFrameRegister)
    {
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        ASSERT_EQ(rom.size(), 0x4000u);
        for (size_t i = 0; i + 2 < rom.size(); ++i)
            if (rom[i + 1] == 0xCD && rom[i + 2] == 0xFE)
                EXPECT_TRUE(rom[i] != 0x8D && rom[i] != 0x8E && rom[i] != 0x8C && rom[i] != 0x9C)
                    << "a store to $FECD at module offset " << i;
    }

    TEST_F(DeskTest, ThePaintOfTheWholeDesktopFitsItsBudget)
    {
        bootDesk();
        // Blank the nine sets so the paint has something to do and the check means it.
        poke(VIC::kRegFontLo, 0);
        poke(VIC::kRegFontHi, 0);
        for (int i = 0; i < 9 * 4096; ++i) poke(VIC::kRegFontData, 0x00);
        const uint64_t cycles = call(labels_.at("GUI_PAINT_DESKTOP"));
        std::printf("[ MEASURE ] full desktop paint: %llu cycles = %.2f ms at 4 MHz\n",
                    static_cast<unsigned long long>(cycles), cycles / 4000.0);
        RecordProperty("paint_cycles", std::to_string(cycles));
        EXPECT_LE(cycles, 2'000'000u) << "over the 500 ms full-screen redraw budget";
        const std::vector<uint8_t> font = readFont(9);
        for (size_t set = 0; set < 9; ++set)
            for (size_t i = 0; i < (set == 8 ? 80u : 240u) * 16; ++i)   // a band's glyphs
                ASSERT_EQ(font[set * 4096 + i], kDeskPattern[(i % 16) & 7])
                    << "set " << set << " byte " << i;
    }

    TEST_F(DeskTest, TheBandInterruptsCostUnderFivePercentOfAFrame)
    {
        bootDesk();
        bandCycles_ = bandIrqs_ = 0;
        runFrames(600);
        const double perFrame = double(bandCycles_) / 600.0;
        std::printf("[ MEASURE ] band IRQs: %llu interrupts in 600 frames, %llu cycles = "
                    "%.1f cycles a frame = %.2f%% of %llu\n",
                    static_cast<unsigned long long>(bandIrqs_),
                    static_cast<unsigned long long>(bandCycles_), perFrame,
                    100.0 * perFrame / double(kCyclesPerFrame),
                    static_cast<unsigned long long>(kCyclesPerFrame));
        RecordProperty("band_cycles_per_frame", std::to_string(perFrame));
        EXPECT_GE(bandIrqs_, 9u * 599u) << "the band handler is not running 9 times a frame";
        EXPECT_LE(perFrame, 3333.0);
    }

    // ---- the pointer -----------------------------------------------------------

    class PointerTest : public DeskTest
    {
    protected:
        static constexpr uint16_t kSprX = 0xFEC5, kSprXHi = 0xFEC6, kSprY = 0xFEC7;
        static constexpr uint16_t PTR_BTN = 0x02ED;

        void bootPointer(bool withMouse)
        {
            boot();
            if (withMouse) box_.getMouse()->setSourceAttached(true);
            launch();
            ASSERT_NO_FATAL_FAILURE(startClock());
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
        }

        int sprX() { return peek(kSprX) | ((peek(kSprXHi) & 3) << 8); }
        int sprY() { return peek(kSprY) | ((peek(kSpr16YHi) & 3) << 8); }

        // Everything the plane is made of: nine font sets, glyph and colour planes.
        std::vector<uint8_t> planes()
        {
            std::vector<uint8_t> out = readFont(9);
            for (int cy = 0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx)
                {
                    out.push_back(uint8_t(box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy))));
                    out.push_back(uint8_t(box_.getVideoChip()->getColorAt(uint16_t(cx), uint16_t(cy))));
                }
            return out;
        }
    };

    TEST_F(PointerTest, StartUploadsTheArrowAndShowsSprite16)
    {
        bootPointer(true);
        EXPECT_NE(peek(kSpr16YHi) & kSprEnable, 0) << "pointer not enabled";
        EXPECT_NE(peek(kSpr16YHi) & 0x40, 0) << "not a bitmap sprite";
        EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, PTR_SHOWN);
        EXPECT_TRUE(box_.getMouse()->captured());
        // Pixel (0,0) is the outline, the tip's hot spot; (15,15) is transparent.
        const VIC::Sprite &sp = box_.getVideoChip()->sprite(16);
        EXPECT_EQ(box_.getVideoChip()->spritePixel(sp, 0, 0), 8);
        EXPECT_EQ(box_.getVideoChip()->spritePixel(sp, 1, 2), 15);
        EXPECT_EQ(box_.getVideoChip()->spritePixel(sp, 15, 15), 0);
    }

    TEST_F(PointerTest, ItFollowsTheHostMouseWithinTwoFrames)
    {
        bootPointer(true);
        const std::vector<uint8_t> before = planes();
        struct P { int x, y; };
        for (const P p : {P{320, 200}, P{0, 0}, P{639, 399}, P{17, 301}})
        {
            SCOPED_TRACE("host " + std::to_string(p.x) + "," + std::to_string(p.y));
            box_.getMouse()->setPosition(p.x, p.y);
            runFrames(2);
            EXPECT_EQ(sprX(), p.x);
            EXPECT_EQ(sprY(), p.y);
        }
        EXPECT_EQ(peek(PTR_BTN), 0);
        box_.getMouse()->setButtons(Mouse::kButtonLeft);
        runFrames(2);
        EXPECT_EQ(peek(PTR_BTN), 1);
        box_.getMouse()->setButtons(Mouse::kButtonLeft | Mouse::kButtonRight);
        runFrames(2);
        EXPECT_EQ(peek(PTR_BTN), 3);
        box_.getMouse()->setButtons(0);
        runFrames(2);
        EXPECT_EQ(peek(PTR_BTN), 0);
        EXPECT_EQ(planes(), before) << "moving the pointer changed the font sets or planes";
    }

    TEST_F(PointerTest, WithNoHostSourceTheKeysRampTheArrowAndStopAtTheEdge)
    {
        bootPointer(false);
        ASSERT_FALSE(box_.getMouse()->captured());
        const std::vector<uint8_t> before = planes();
        auto *pia = box_.getPia();
        pia->setKeyState(Computer::PIA::kKeyRight);
        int x[61];
        x[0] = sprX();
        for (int i = 1; i <= 60; ++i) { runFrames(1); x[i] = sprX(); }
        const int start = x[10] - x[0], end = x[60] - x[50];
        EXPECT_GT(x[60], 0) << "the pointer did not move right";
        EXPECT_GT(end, start) << "no ramp: " << start << " px in the first 10 frames, " << end
                              << " in the last 10";
        EXPECT_LE(end, 10 * 8) << "faster than 8 px a frame";
        pia->setKeyState(Computer::PIA::kKeyRight);
        runFrames(120);
        EXPECT_EQ(sprX(), 639);
        runFrames(5);
        EXPECT_EQ(sprX(), 639) << "went past the edge";

        EXPECT_EQ(peek(PTR_BTN), 0);
        pia->setKeyState(Computer::PIA::kKeyFire);
        runFrames(2);
        EXPECT_EQ(peek(PTR_BTN) & 1, 1) << "Fire is not button 1";
        pia->setKeyState(0);
        runFrames(2);
        EXPECT_EQ(peek(PTR_BTN), 0);
        EXPECT_EQ(planes(), before) << "moving the pointer changed the font sets or planes";
    }

    TEST_F(PointerTest, NineBandsStillOnTheirLinesWithThePointerRunning)
    {
        bootPointer(true);
        box_.getMouse()->setPosition(100, 100);
        long checked = 0, bad = 0;
        onFrame_ = [&]
        {
            const auto &b = box_.getVideoChip()->frameBands();
            ++checked;
            bool ok = b.size() == 9;
            for (size_t k = 0; ok && k < b.size(); ++k)
                ok = b[k].line == 48 * k && b[k].state.font_set == k && b[k].state.font_ram_active;
            if (!ok) ++bad;
            box_.getMouse()->setPosition(int(checked * 7 % 640), int(checked * 5 % 400));
        };
        runFrames(600);
        onFrame_ = nullptr;
        EXPECT_GE(checked, 600);
        EXPECT_EQ(bad, 0);
    }

    TEST_F(PointerTest, BandInterruptsIncludingThePollCostUnderFivePercentOfAFrame)
    {
        bootPointer(true);
        onFrame_ = [&] { box_.getMouse()->setPosition(int(frames_ * 3 % 640), int(frames_ % 400)); };
        bandCycles_ = bandIrqs_ = 0;
        runFrames(600);
        onFrame_ = nullptr;
        const double perFrame = double(bandCycles_) / 600.0;
        std::printf("[ MEASURE ] band IRQs with K_PTR_POLL: %llu interrupts in 600 frames, "
                    "%llu cycles = %.1f cycles a frame = %.2f%% of %llu\n",
                    static_cast<unsigned long long>(bandIrqs_),
                    static_cast<unsigned long long>(bandCycles_), perFrame,
                    100.0 * perFrame / double(kCyclesPerFrame),
                    static_cast<unsigned long long>(kCyclesPerFrame));
        RecordProperty("band_poll_cycles_per_frame", std::to_string(perFrame));
        EXPECT_GE(bandIrqs_, 9u * 599u);
        EXPECT_LE(perFrame, 3333.0);
    }

    TEST_F(PointerTest, QuitHidesThePointerAndReleasesCapture)
    {
        bootPointer(true);
        ASSERT_NE(peek(kSpr16YHi) & kSprEnable, 0);
        ASSERT_TRUE(box_.getMouse()->captured());
        ASSERT_NO_FATAL_FAILURE(quitThroughMenu());
        expectAtPrompt();
        EXPECT_EQ(peek(kSpr16YHi) & kSprEnable, 0) << "sprite 16 still on";
        EXPECT_EQ(peek(Mouse::kRegControl), 0x00);
        EXPECT_FALSE(box_.getMouse()->captured());
        EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0);
    }

    // Ruling 73: the pointer is shown (PTR_SHOWN set) before the band handler exists.
    TEST_F(PointerTest, ThePointerIsShownBeforeTheBandHandlerIsInstalled)
    {
        boot();
        for (char c : std::string("DESK\r")) box_.getPia()->addKeypress(static_cast<uint8_t>(c));
        long n = 0;
        while ((peek(PTR_FLAGS) & PTR_SHOWN) == 0 && n++ < 5'000'000)
            box_.runInstructions(1);
        ASSERT_NE(peek(PTR_FLAGS) & PTR_SHOWN, 0) << "DESK never showed the pointer";
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0)
            << "the raster was already on when the pointer was shown";
        n = 0;
        while ((peek(VIC::kRegRasterCtl) & VIC::kRasterEnable) == 0 && n++ < 5'000'000)
            box_.runInstructions(1);
        EXPECT_NE(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0);
    }

    // Ruling 73: STOP at any point while DESK runs takes the clearing path.
    TEST_F(PointerTest, StopFromARunningDeskReachesAReadableMonitor)
    {
        {
            ASSERT_NO_FATAL_FAILURE(bootPointer(true));
            box_.getCpu()->requestNmi();
            runFrames(30);
            EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
            EXPECT_EQ(peek(MODULE_BANK), 4) << "not in the monitor";
            EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0);
            EXPECT_EQ(peek(kSpr16YHi) & kSprEnable, 0);
            EXPECT_FALSE(box_.getMouse()->captured());
            EXPECT_EQ(peek(GUI_RETURN), 0);
            EXPECT_EQ(std::memcmp(box_.getVideoChip()->glyphRows('A'), &Computer::kCp437Font['A' * 16], 16), 0) << "the ROM font is not showing";
            EXPECT_NE(screen().find("MFC MONITOR"), std::string::npos) << screen();
            const auto &bands = box_.getVideoChip()->frameBands();
            ASSERT_EQ(bands.size(), 1u) << "bands still split";
            EXPECT_FALSE(bands[0].state.font_ram_active);
            EXPECT_EQ(bands[0].state.font_set, 0);
        }
    }

    TEST_F(PointerTest, StopFromARunningDeskWithNoHostPointerAlsoClears)
    {
        bootPointer(false);
        box_.getCpu()->requestNmi();
        runFrames(30);
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
        EXPECT_EQ(peek(MODULE_BANK), 4);
        EXPECT_EQ(std::memcmp(box_.getVideoChip()->glyphRows('A'), &Computer::kCp437Font['A' * 16], 16), 0) << "the ROM font is not showing";
        EXPECT_NE(screen().find("MFC MONITOR"), std::string::npos) << screen();
    }

    // ---- the proportional font and the menu bar (GUI slice 2) -------------------

    TEST(PropFontFile, NarrowGlyphsAreNarrowerAndTrimmedPixelsMatchTheRomInk)
    {
        PropFont f;
        ASSERT_TRUE(f.load()) << DESK_FNT_PATH;
        ASSERT_EQ(f.raw[0], 'P');
        ASSERT_EQ(f.raw[1], 'F');
        EXPECT_EQ(f.raw[2], 16);                  // height
        EXPECT_EQ(f.first(), 0x20);
        EXPECT_EQ(f.last(), 0x7E);
        EXPECT_LT(f.width('i'), f.width('M'));
        EXPECT_GE(f.width('M'), 8);
        for (int ch = f.first(); ch <= f.last(); ++ch)
        {
            SCOPED_TRACE(std::string("glyph ") + char(ch));
            const uint8_t *rom = &Computer::kCp437Font[ch * 16];
            int lo = 8, hi = -1;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 8; ++x)
                    if (rom[y] & (0x80 >> x)) { lo = std::min(lo, x); hi = std::max(hi, x); }
            if (hi < 0) continue;                 // the space: no ink to compare
            const int ink = hi - lo + 1;
            EXPECT_EQ(f.width(ch), ink + 1);      // ink plus one pixel of spacing
            for (int y = 0; y < 16; ++y)
            {
                for (int c = 0; c < ink; ++c)
                    ASSERT_EQ(f.bit(ch, c, y), (rom[y] >> (7 - (lo + c))) & 1) << "row " << y << " col " << c;
                ASSERT_EQ(f.bit(ch, ink, y), 0) << "the spacing column has ink, row " << y;
            }
        }
    }

    TEST_F(DeskTest, WithNoFontFileDeskReturnsToThePromptCleanly)
    {
        boot(false);
        dirtyTheMachine();
        type("DESK\r");
        expectAtPrompt();
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
        for (int set = 0; set < 16; ++set)
            EXPECT_TRUE(setAIsCp437(set)) << "font set " << set << " not reset to CP437";
        EXPECT_EQ(peek(GUI_RETURN), 0);
    }

    TEST_F(DeskTest, ATextLineAtAnUnalignedXMergesIntoThePixelsAlreadyThere)
    {
        bootDesk();
        PropFont f;
        ASSERT_TRUE(f.load());
        const std::string text = "Hello, wide world: ijl|!";
        const int x0 = 13, y0 = 160;              // x not a multiple of 8; cell row 10, band 3
        for (size_t i = 0; i < text.size(); ++i) poke(uint16_t(kStringAt + i), uint8_t(text[i]));
        poke(uint16_t(kStringAt + text.size()), 0);
        poke(TXT_PTR, kStringAt & 0xFF); poke(TXT_PTR + 1, kStringAt >> 8);
        poke(MAP_X, x0); poke(MAP_X + 1, 0); poke(MAP_Y, y0); poke(MAP_Y + 1, 0);
        const std::vector<uint8_t> before = readFont(9);
        call(labels_.at("GUI_TEXT"));
        const std::vector<uint8_t> after = readFont(9);

        // Expected: a glyph's first min(width, 8) columns replace the pixels under them;
        // every other pixel of the plane is as it was.
        std::vector<uint8_t> want(size_t(640) * 400);
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 640; ++x) want[size_t(y) * 640 + size_t(x)] = uint8_t(planePixel(before, x, y));
        int pen = x0;
        for (char c : text)
        {
            const int w = f.width(c), cols = std::min(w, 8);
            for (int row = 0; row < 16; ++row)
                for (int col = 0; col < cols; ++col)
                    want[size_t(y0 + row) * 640 + size_t(pen + col)] = uint8_t(f.bit(c, col, row));
            pen += w;
        }
        long wrong = 0;
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 640; ++x)
                if (planePixel(after, x, y) != want[size_t(y) * 640 + size_t(x)]) ++wrong;
        EXPECT_EQ(wrong, 0) << "pixels differing from the expected bitmap";
        EXPECT_EQ(peek(MAP_X) | (peek(MAP_X + 1) << 8), pen) << "the pen did not advance by the widths";
        // And the text really is there: some ink in the line.
        int ink = 0;
        for (int y = y0; y < y0 + 16; ++y)
            for (int x = x0; x < pen; ++x) ink += planePixel(after, x, y) != planePixel(before, x, y);
        EXPECT_GT(ink, 100);
    }

    TEST_F(DeskTest, AFortyCharacterProportionalLineFitsItsBudget)
    {
        bootDesk();
        const std::string text = "The quick brown fox jumps over lazy dogs";   // 40 characters
        ASSERT_EQ(text.size(), 40u);
        for (size_t i = 0; i < text.size(); ++i) poke(uint16_t(kStringAt + i), uint8_t(text[i]));
        poke(uint16_t(kStringAt + 40), 0);
        poke(TXT_PTR, kStringAt & 0xFF); poke(TXT_PTR + 1, kStringAt >> 8);
        poke(MAP_X, 5); poke(MAP_X + 1, 0); poke(MAP_Y, 160); poke(MAP_Y + 1, 0);
        const uint64_t cycles = call(labels_.at("GUI_TEXT"));
        std::printf("[ MEASURE ] 40-character proportional line: %llu cycles = %.2f ms at 4 MHz\n",
                    static_cast<unsigned long long>(cycles), cycles / 4000.0);
        RecordProperty("text_line_cycles", std::to_string(cycles));
        EXPECT_LE(cycles, 200'000u) << "over the 50 ms text budget";
    }

    TEST_F(DeskTest, TheMenuBarColoursRowZeroAndDrawsTheTitles)
    {
        bootDesk();
        for (int cx = 0; cx < 80; ++cx)
        {
            EXPECT_EQ(box_.getVideoChip()->getColorAt(uint16_t(cx), 0), kBarAttr) << "bar colour, cell " << cx;
            EXPECT_EQ(box_.getVideoChip()->getCharacterAt(uint16_t(cx), 0), cx) << "bar glyph, cell " << cx;
            EXPECT_EQ(box_.getVideoChip()->getColorAt(uint16_t(cx), 1), kDeskAttr) << "row 1, cell " << cx;
        }

        // The titles come from MENU_TAB, a menu table: its items' texts, each in a slot of
        // whole cells (BAR_X), the pen one cell in. Read the table out of the ROM image.
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        const Menu bar = readMenu(rom, labels_.at("MENU_TAB"));
        PropFont f;
        ASSERT_TRUE(f.load());
        const std::vector<uint8_t> font = readFont(9);
        std::vector<int> covered(640, 0);         // columns under a drawn glyph
        std::string first;
        int titles = 0;
        for (const MenuItem &item : bar.items)
        {
            const std::string &title = item.text;
            int pen = slotStart(titles) + 8;
            EXPECT_EQ(slotStart(titles) % 8, 0);
            if (titles++ == 0) first = title;
            for (char c : title)
            {
                const int cols = std::min(f.width(c), 8);
                for (int row = 0; row < 16; ++row)
                    for (int col = 0; col < cols; ++col)
                        ASSERT_EQ(planePixel(font, pen + col, row), f.bit(c, col, row))
                            << "title " << title << " pixel " << pen + col << "," << row;
                for (int col = 0; col < f.width(c); ++col) covered[size_t(pen + col)] = 1;
                pen += f.width(c);
            }
        }
        EXPECT_EQ(first, "File");
        EXPECT_GE(titles, 1);
        // Everything in the bar that no title covers is background.
        long stray = 0;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 640; ++x)
                if (!covered[size_t(x)]) stray += planePixel(font, x, y);
        EXPECT_EQ(stray, 0);
    }

    // ---- GUI_TEXT's limits (criteria 13 and 14) ----------------------------------

    class ClipTest : public DeskTest
    {
    protected:
        void putText(const std::string &text, int x, int y)
        {
            for (size_t i = 0; i < text.size(); ++i) poke(uint16_t(kStringAt + i), uint8_t(text[i]));
            poke(uint16_t(kStringAt + text.size()), 0);
            poke(TXT_PTR, kStringAt & 0xFF); poke(TXT_PTR + 1, kStringAt >> 8);
            poke(MAP_X, uint8_t(x & 0xFF)); poke(MAP_X + 1, uint8_t(x >> 8));
            poke(MAP_Y, uint8_t(y & 0xFF)); poke(MAP_Y + 1, uint8_t(y >> 8));
            call(labels_.at("GUI_TEXT"));
        }
    };

    TEST_F(ClipTest, ATextRunningPastTheRightEdgeWritesNoCellOfTheNextRow)
    {
        bootDesk();
        const std::vector<uint8_t> before = readFont(9);
        putText("WWWWWWWWWWWWWWWWWWWW", 600, 160);      // runs from x = 600 to well past 640
        const std::vector<uint8_t> after = readFont(9);
        // The only bytes that may change are those of cells 75-79 of cell row 10 (band 3,
        // cell row 1 in the band: glyph 80 + column), 16 bytes each.
        std::vector<char> allowed(after.size(), 0);
        for (int cx = 75; cx < 80; ++cx)
            for (int r = 0; r < 16; ++r) allowed[size_t(3) * 4096 + size_t(80 + cx) * 16 + size_t(r)] = 1;
        long stray = 0, changed = 0;
        for (size_t i = 0; i < after.size(); ++i)
        {
            if (after[i] != before[i]) { ++changed; if (!allowed[i]) ++stray; }
        }
        EXPECT_GT(changed, 0) << "the text drew nothing inside the plane";
        EXPECT_EQ(stray, 0) << "bytes outside the row's last five cells changed (the next cell row?)";
        // And the first cell of the next cell row (x 0-7, y 176-191) is exactly as it was.
        for (int y = 176; y < 192; ++y)
            for (int x = 0; x < 8; ++x)
                EXPECT_EQ(planePixel(after, x, y), planePixel(before, x, y));
    }

    TEST_F(ClipTest, APenAtOrPastX640DrawsNothing)
    {
        bootDesk();
        const std::vector<uint8_t> before = readFont(9);
        for (int x : {640, 641, 700, 767, 768, 1000})
        {
            SCOPED_TRACE("x " + std::to_string(x));
            putText("Hello", x, 160);
            EXPECT_EQ(readFont(9), before);
        }
    }

    TEST_F(ClipTest, APenYThatIsNotACellRowOrIs400OrMoreDrawsNothing)
    {
        bootDesk();
        const std::vector<uint8_t> before = readFont(9);
        for (int y : {1, 8, 15, 161, 175, 399, 400, 416, 512, 1600})
        {
            SCOPED_TRACE("y " + std::to_string(y));
            putText("Hello", 40, y);
            EXPECT_EQ(readFont(9), before);
        }
        // The last cell row is still good.
        putText("Hello", 40, 384);
        EXPECT_NE(readFont(9), before) << "y 384 is the last cell row and must draw";
    }

    // ---- menus (GUI slice 2, second half) ---------------------------------------

    class MenuTest : public PointerTest
    {
    protected:
        Menu bar_{}, file_{}, edit_{};
        PropFont font_;
        static constexpr uint16_t kTable = 0x7E00, kStrings = 0x7F00;

        void bootMenu(bool withMouse = true)
        {
            ASSERT_NO_FATAL_FAILURE(bootPointer(withMouse));
            const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
            bar_ = readMenu(rom, labels_.at("MENU_TAB"));
            file_ = readMenu(rom, labels_.at("FILE_MENU"));
            edit_ = readMenu(rom, labels_.at("EDIT_MENU"));
            ASSERT_TRUE(font_.load());
        }

        int colour(int cx, int cy) { return box_.getVideoChip()->getColorAt(uint16_t(cx), uint16_t(cy)); }
        bool rectIs(int cx, int cy, int cw, int ch, int attr)
        {
            for (int y = cy; y < cy + ch; ++y)
                for (int x = cx; x < cx + cw; ++x)
                    if (colour(x, y) != attr) return false;
            return true;
        }
        int ptrY() { return peek(0x02EB) | (peek(0x02EC) << 8); }

        // Every pixel of the menu's cells: its items' text where the module sets it (a
        // cell in from the left, the first min(width, 8) columns of each glyph) and
        // background everywhere else.
        void expectMenuPixels(const Menu &m, int cx0, int cy0, int cw, int ch)
        {
            const std::vector<uint8_t> font = readFont(9);
            std::vector<uint8_t> want(size_t(cw) * 8 * size_t(ch) * 16, 0);
            const int w = cw * 8;
            for (size_t k = 0; k < m.items.size() && int(k) < ch; ++k)
            {
                int pen = 8;
                for (char c : m.items[k].text)
                {
                    const int cols = std::min(font_.width(c), 8);
                    for (int row = 0; row < 16; ++row)
                        for (int col = 0; col < cols; ++col)
                            want[(k * 16 + size_t(row)) * size_t(w) + size_t(pen + col)] = uint8_t(font_.bit(c, col, row));
                    pen += font_.width(c);
                }
            }
            long wrong = 0, ink = 0;
            for (int y = 0; y < ch * 16; ++y)
                for (int x = 0; x < w; ++x)
                {
                    const int got = planePixel(font, cx0 * 8 + x, cy0 * 16 + y);
                    ink += got;
                    if (got != want[size_t(y) * size_t(w) + size_t(x)]) ++wrong;
                }
            EXPECT_EQ(wrong, 0) << "menu pixels differ from background plus item text";
            EXPECT_GT(ink, 50) << "no item text in the menu";
        }

        // A vertical menu table in user RAM: top, bottom, left, right, then the items.
        void pokeMenu(int top, int bottom, int left, int right, const std::vector<std::string> &texts)
        {
            auto w = [&](uint16_t a, int v) { poke(a, uint8_t(v & 0xFF)); poke(uint16_t(a + 1), uint8_t(v >> 8)); };
            w(kTable, top); w(kTable + 2, bottom); w(kTable + 4, left); w(kTable + 6, right);
            poke(kTable + 8, uint8_t(0x80 | texts.size()));
            uint16_t s = kStrings;
            for (size_t k = 0; k < texts.size(); ++k)
            {
                const uint16_t it = uint16_t(kTable + 9 + 5 * k);
                w(it, s);
                poke(uint16_t(it + 2), 0);
                w(uint16_t(it + 3), 0);
                for (char c : texts[k]) poke(s++, uint8_t(c));
                poke(s++, 0);
            }
        }
    };

    TEST_F(MenuTest, TheMenuTablesAreInTheDocumentedFormatAndOnTheCellGrid)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        // The bar: a horizontal menu of titles, each dropping a menu table (SUB_MENU).
        EXPECT_EQ(bar_.orient, 0x00);
        ASSERT_EQ(bar_.count, 2);
        EXPECT_EQ(bar_.items[0].text, "File");
        EXPECT_EQ(bar_.items[0].type, 0x80);
        EXPECT_EQ(bar_.items[0].target, labels_.at("FILE_MENU"));
        EXPECT_EQ(bar_.items[1].target, labels_.at("EDIT_MENU"));
        // Drop-downs: vertical, items one cell row (16 px) tall, rectangles on the 8x16 grid.
        for (const Menu *m : {&file_, &edit_})
        {
            EXPECT_EQ(m->orient, 0x80);
            EXPECT_EQ(m->left % 8, 0);
            EXPECT_EQ((m->right + 1) % 8, 0);
            EXPECT_EQ(m->top % 16, 0);
            EXPECT_EQ((m->bottom + 1) % 16, 0);
            EXPECT_EQ(m->bottom - m->top + 1, 16 * m->count) << "items are 16 pixels tall";
            for (const MenuItem &it : m->items) EXPECT_EQ(it.type, 0x00);
        }
        // The File menu holds a test item and Quit, whose routine is the quit sequence.
        ASSERT_EQ(file_.count, 2);
        EXPECT_EQ(file_.items[0].text, "Test");
        EXPECT_EQ(file_.items[1].text, "Quit");
        EXPECT_EQ(file_.items[1].target, labels_.at("GUI_QUIT"));
        EXPECT_EQ(file_.items[0].target, labels_.at("GUI_TEST_ITEM"));
        // Each title's slot is whole cells.
        for (int i = 0; i <= bar_.count; ++i) EXPECT_EQ(slotStart(i) % 8, 0);
        EXPECT_EQ(slotStart(0), 0);
        EXPECT_EQ(slotStart(1), file_.left + 48) << "the Edit menu hangs from the Edit title";
        EXPECT_EQ(edit_.left, slotStart(1));
    }

    TEST_F(MenuTest, ClickingATitleDropsItsMenuAndOnlyThatRectangleChanges)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> before = planes();
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        const int cx0 = file_.left / 8, cy0 = file_.top / 16;
        const int cw = (file_.right + 1) / 8 - cx0, ch = (file_.bottom + 1) / 16 - cy0;
        EXPECT_TRUE(rectIs(cx0, cy0, cw, ch, kMenuAttr)) << "menu cells not in the menu colours";
        expectMenuPixels(file_, cx0, cy0, cw, ch);
        // The open title is lit: its slot's cells in row 0 are swapped, the rest of the bar not.
        for (int cx = 0; cx < 80; ++cx)
            EXPECT_EQ(colour(cx, 0), cx < slotStart(1) / 8 ? kMenuHiAttr : kBarAttr) << "bar cell " << cx;
        // Nothing else of the plane moved: colours elsewhere are the desktop's.
        for (int cy = 1; cy < 25; ++cy)
            for (int cx = 0; cx < 80; ++cx)
                if (!(cx >= cx0 && cx < cx0 + cw && cy >= cy0 && cy < cy0 + ch))
                    ASSERT_EQ(colour(cx, cy), kDeskAttr) << cx << "," << cy;
        // Glyph codes never change.
        const std::vector<uint8_t> after = planes();
        for (size_t i = 9 * 4096; i < after.size(); i += 2)
            ASSERT_EQ(after[i], before[i]) << "a glyph code changed at plane byte " << i;
    }

    TEST_F(MenuTest, HoveringHighlightsExactlyTheItemUnderThePointer)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        const int cx0 = file_.left / 8, cy0 = file_.top / 16, cw = (file_.right + 1) / 8 - cx0;
        auto check = [&](int lit)
        {
            for (int k = 0; k < file_.count; ++k)
                EXPECT_TRUE(rectIs(cx0, cy0 + k, cw, 1, k == lit ? kMenuHiAttr : kMenuAttr))
                    << "item " << k << " with item " << lit << " lit";
            // And nothing outside the menu's rows and the open title changed.
            for (int cy = file_.count + cy0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx) ASSERT_EQ(colour(cx, cy), kDeskAttr);
        };
        check(-1);
        moveTo(file_.left + 20, file_.top + 5);
        check(0);
        moveTo(file_.left + 20, file_.top + 16 + 5);
        check(1);
        moveTo(file_.left + 20, file_.top + 15);       // last pixel row of item 0
        check(0);
        moveTo(file_.left + 20, file_.top + 16);       // first pixel row of item 1
        check(1);
        moveTo(500, 300);                              // off the menu: none
        check(-1);
    }

    TEST_F(MenuTest, ClickingTheTestItemRunsItOnceAndClosesTheMenuRestoringTheDesktop)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> before = planes();
        ASSERT_EQ(peek(TEST_COUNT), 0);
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        // Hold the press for 30 frames: one press, one call.
        moveTo(file_.left + 20, file_.top + 8);
        box_.getMouse()->setButtons(Mouse::kButtonLeft);
        runFrames(30);
        box_.getMouse()->setButtons(0);
        runFrames(3);
        EXPECT_EQ(peek(TEST_COUNT), 1) << "the item's routine did not run exactly once";
        EXPECT_EQ(peek(MENU_OPEN), 0) << "menu still open";
        EXPECT_EQ(planes(), before) << "pattern and colours under the menu not restored exactly";
        EXPECT_EQ(bank(), 2);
    }

    TEST_F(MenuTest, ClickingOutsideAnOpenMenuClosesItAndRestoresTheDesktop)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> before = planes();
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        click(500, 300);
        EXPECT_EQ(peek(MENU_OPEN), 0);
        EXPECT_EQ(peek(TEST_COUNT), 0);
        EXPECT_EQ(planes(), before);
        // Clicking the open title again closes it too.
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        click(titleX(0), 8);
        EXPECT_EQ(peek(MENU_OPEN), 0);
        EXPECT_EQ(planes(), before);
        // Another title switches the drop-down.
        click(titleX(0), 8);
        click(titleX(1), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        const int cx0 = edit_.left / 8, cy0 = edit_.top / 16;
        EXPECT_TRUE(rectIs(cx0, cy0, (edit_.right + 1) / 8 - cx0, edit_.count, kMenuAttr));
        EXPECT_EQ(colour(slotStart(0) / 8, 0), kBarAttr) << "File still lit";
        EXPECT_EQ(colour(slotStart(1) / 8, 0), kMenuHiAttr);
        click(500, 300);
        EXPECT_EQ(planes(), before);
        // A press on the desktop with no menu open does nothing.
        click(300, 200);
        EXPECT_EQ(planes(), before);
    }

    TEST_F(MenuTest, ADroppedMenuOffTheCellGridIsRoundedOutwardToWholeCells)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> before = planes();
        // left 13 -> 8, right 130 -> 135, top 21 -> 16, bottom 70 -> 79: cells 1-16 by 1-4.
        pokeMenu(21, 70, 13, 130, {"One", "Two", "Three", "Four"});
        callAX(labels_.at("GUI_OPEN_MENU"), kTable & 0xFF, kTable >> 8);
        EXPECT_EQ(peek(MENU_CX), 1);
        EXPECT_EQ(peek(uint16_t(MENU_CX + 1)), 1);
        EXPECT_EQ(peek(uint16_t(MENU_CX + 2)), 16);
        EXPECT_EQ(peek(uint16_t(MENU_CX + 3)), 4);
        EXPECT_TRUE(rectIs(1, 1, 16, 4, kMenuAttr));
        for (int cy = 0; cy < 25; ++cy)
            for (int cx = 0; cx < 80; ++cx)
                if (!(cx >= 1 && cx <= 16 && cy >= 1 && cy <= 4))
                    ASSERT_EQ(colour(cx, cy), cy == 0 ? kBarAttr : kDeskAttr) << cx << "," << cy;
        Menu m{};
        m.items = {{"One", 0, 0}, {"Two", 0, 0}, {"Three", 0, 0}, {"Four", 0, 0}};
        expectMenuPixels(m, 1, 1, 16, 4);
        callAX(labels_.at("GUI_CLOSE_MENU"), 0, 0);
        EXPECT_EQ(planes(), before);
    }

    TEST_F(MenuTest, DroppingA160By112MenuFitsTheHundredMillisecondBudget)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> before = planes();
        // Seven items at 16 pixels: 112 rows of pixels by 160 across (20 cells by 7 rows).
        pokeMenu(16, 127, 0, 159, {"Item one", "Item two", "Item three", "Item four", "Item five", "Item six", "Item seven"});
        const uint64_t cycles = callAX(labels_.at("GUI_OPEN_MENU"), kTable & 0xFF, kTable >> 8);
        std::printf("[ MEASURE ] 160x112 menu drop (7 items): %llu cycles = %.2f ms at 4 MHz\n",
                    static_cast<unsigned long long>(cycles), cycles / 4000.0);
        RecordProperty("menu_drop_cycles", std::to_string(cycles));
        EXPECT_LE(cycles, 400'000u) << "over the 100 ms budget";
        EXPECT_TRUE(rectIs(0, 1, 20, 7, kMenuAttr));
        callAX(labels_.at("GUI_CLOSE_MENU"), 0, 0);
        EXPECT_EQ(planes(), before);
        // The module's own File menu, for the record.
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
    }

    TEST_F(MenuTest, TheHitTestIncludesAllFourEdgesAndTakesNineBitY)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        // A menu low on the plane: its bottom edge is y 399, which needs the ninth bit.
        pokeMenu(384, 399, 560, 639, {"Low"});
        callAX(labels_.at("GUI_OPEN_MENU"), kTable & 0xFF, kTable >> 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        const int cx = 560 / 8;
        EXPECT_TRUE(rectIs(cx, 24, 10, 1, kMenuAttr));
        moveTo(639, 399);                              // the corner pixel: inside
        EXPECT_TRUE(rectIs(cx, 24, 10, 1, kMenuHiAttr)) << "the bottom-right pixel is inside";
        moveTo(559, 399);                              // one pixel left of it: outside
        EXPECT_TRUE(rectIs(cx, 24, 10, 1, kMenuAttr));
        moveTo(560, 383);                              // one pixel above: outside
        EXPECT_TRUE(rectIs(cx, 24, 10, 1, kMenuAttr));
        moveTo(560, 384);                              // the top-left pixel: inside
        EXPECT_TRUE(rectIs(cx, 24, 10, 1, kMenuHiAttr));
        callAX(labels_.at("GUI_CLOSE_MENU"), 0, 0);
    }

    TEST_F(MenuTest, QuitWithTheMouseLandsAtThePromptWithTheMachineRestored)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        ASSERT_NO_FATAL_FAILURE(quitThroughMenu());
        expectAtPrompt();
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0);
        for (int set = 0; set < 16; ++set) EXPECT_TRUE(setAIsCp437(set)) << "set " << set;
        EXPECT_EQ(peek(kSpr16YHi) & kSprEnable, 0);
        EXPECT_EQ(peek(Mouse::kRegControl), 0x00);
        EXPECT_EQ(peek(GUI_RETURN), 0);
    }

    TEST_F(MenuTest, WithNoHostMouseHeldKeysAndFireOpenFileAndQuit)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu(false));
        ASSERT_FALSE(box_.getMouse()->captured());
        auto *pia = box_.getPia();
        pia->setKeyState(Computer::PIA::kKeyLeft | Computer::PIA::kKeyUp);
        runFrames(120);
        pia->setKeyState(0);
        runFrames(2);
        ASSERT_EQ(sprX(), 0);
        ASSERT_EQ(sprY(), 0);
        pia->setKeyState(Computer::PIA::kKeyFire);      // on the File title
        runFrames(3);
        pia->setKeyState(0);
        runFrames(3);
        ASSERT_NE(peek(MENU_OPEN), 0) << "Fire on File did not drop it";
        const int quitTop = file_.top + 16;
        pia->setKeyState(Computer::PIA::kKeyDown);
        for (int i = 0; i < 60 && ptrY() < quitTop + 4; ++i) runFrames(1);
        pia->setKeyState(0);
        runFrames(3);
        ASSERT_GE(ptrY(), quitTop);
        ASSERT_LT(ptrY(), quitTop + 16) << "the pointer overshot Quit";
        pia->setKeyState(Computer::PIA::kKeyFire);
        runFrames(3);
        pia->setKeyState(0);
        for (int i = 0; i < 20 && bank() != 0; ++i) runFrames(1);
        expectAtPrompt();
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0);
        for (int set = 0; set < 16; ++set) EXPECT_TRUE(setAIsCp437(set)) << "set " << set;
        EXPECT_EQ(peek(kSpr16YHi) & kSprEnable, 0);
        EXPECT_EQ(peek(Mouse::kRegControl), 0x00);
        EXPECT_EQ(peek(GUI_RETURN), 0);
    }

    TEST_F(MenuTest, QAndLowercaseQNoLongerQuitAndNeitherDoesALoneEsc)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        for (uint8_t key : {uint8_t('Q'), uint8_t('q'), uint8_t(0x1B)})
        {
            SCOPED_TRACE("key " + std::to_string(key));
            box_.getPia()->addKeypress(key);
            runFrames(5);
            EXPECT_EQ(bank(), 2) << "DESK quit on a key";
            EXPECT_EQ(peek(MENU_OPEN), 0);
            for (int cx = 0; cx < 80; ++cx) EXPECT_EQ(colour(cx, 0), kBarAttr);
        }
        // The module source has no Q path left.
        const std::filesystem::path src = std::filesystem::path(__FILE__).parent_path().parent_path() / "src/kernel/gui/gui.asm";
        std::ifstream f(src);
        ASSERT_TRUE(f.good()) << src;
        const std::string text((std::istreambuf_iterator<char>(f)), {});
        EXPECT_EQ(text.find("'Q'"), std::string::npos);
        EXPECT_EQ(text.find("'q'"), std::string::npos);
    }

    // DESK's main loop waits on the frame (K_WAIT_FRAME), so a key only reaches it while
    // frames advance: run the frame clock, and check the key was read (the buffer is
    // empty) as well as that DESK is still running. Without the first check a key that
    // is never read would pass for one that does not quit.
    TEST_F(DeskTest, AnotherKeyDoesNotQuit)
    {
        boot();
        launch();
        ASSERT_NO_FATAL_FAILURE(startClock());
        for (uint8_t key : {uint8_t('A'), uint8_t('x'), uint8_t('1'), uint8_t(' ')})
        {
            SCOPED_TRACE("key " + std::to_string(key));
            box_.getPia()->addKeypress(key);
            runFrames(5);
            EXPECT_FALSE(box_.getPia()->hasKeypress()) << "DESK never read the key";
            EXPECT_EQ(bank(), 2) << "DESK quit on a key";
        }
    }

    TEST_F(DeskTest, ALoneEscDoesNotQuit)
    {
        boot();
        launch();
        ASSERT_NO_FATAL_FAILURE(startClock());
        for (int i = 0; i < 2; ++i)
        {
            SCOPED_TRACE("ESC " + std::to_string(i + 1));
            box_.getPia()->addKeypress(0x1B);
            runFrames(5);
            EXPECT_FALSE(box_.getPia()->hasKeypress()) << "DESK never read the key";
            EXPECT_EQ(bank(), 2) << "DESK quit on a lone ESC";
        }
    }

    TEST_F(DeskTest, WithNoGuiRomDeskReturnsToThePrompt)
    {
        boot();
        box_.getMemory()->loadBank(2, std::vector<uint8_t>(0x4000, 0x00));   // bank 2 empty
        type("DESK\r");
        EXPECT_EQ(bank(), 0) << screen();
        EXPECT_NE(screen().find(']'), std::string::npos) << screen();
    }
}
