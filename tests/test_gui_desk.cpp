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
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "computer/BlockDevice.h"
#include "computer/Computer6502.h"
#include "computer/CPU6502.h"
#include "computer/Cp437Font.h"
#include "computer/Memory.h"
#include "computer/Mouse.h"
#include "computer/PIA.h"
#include "computer/RTC.h"
#include "computer/VIC.h"
#include "support/fat16_image.h"

#ifdef MFC_QT_PAINT
#include <QApplication>
#include <QImage>
#include "ui/DisplayWidget.h"
#endif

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

    // DESK's directory window (slice 4, src/kernel/gui/gui.asm "The directory window"):
    // cells 2-77 by rows 2-21, its title row and body in colours of their own.
    constexpr int kWinCx = 2, kWinCy = 2, kWinCw = 76, kWinCh = 20;
    constexpr uint8_t kWinAttr = 0xF0, kWinTitleAttr = 0x1F;
    constexpr bool inWindow(int cx, int cy)
    {
        return cx >= kWinCx && cx < kWinCx + kWinCw && cy >= kWinCy && cy < kWinCy + kWinCh;
    }

    constexpr uint16_t TXT_PTR = 0x54;
    constexpr uint16_t kStringAt = 0x7F00;    // user RAM, clear of the font at $7000
    constexpr uint8_t kBarAttr = 0x70;

    // A cell's colour with DESK at rest: the bar's on row 0, the window's in its cells
    // (since slice 4 DESK starts with the directory window open), the desktop's elsewhere.
    constexpr int restColour(int cx, int cy)
    {
        return inWindow(cx, cy) ? (cy == kWinCy ? kWinTitleAttr : kWinAttr) : cy == 0 ? kBarAttr : kDeskAttr;
    }

    // The menu bar's clock (slice 7): its cells on row 0, the digits a cell in.
    constexpr int kClockCx = 74, kClockCw = 6;

    class DeskTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            // The RTC's time stands still, so the clock on DESK's bar changes only when a
            // test calls setClock, and planes() can be compared across any run.
            box_.getRtc()->setTimeProvider([this] { return now_; });
            setClock(12, 34);
            deskPrg_ = readFile(DESK_PRG_PATH);
            ASSERT_FALSE(deskPrg_.empty()) << "no DESK.PRG at " << DESK_PRG_PATH;
        }

        void TearDown() override
        {
            if (!image_.empty()) std::remove(image_.c_str());
        }

        // The time the RTC gives from its next latch on: h:m in the host's own time zone.
        void setClock(int h, int m)
        {
            std::tm t{};
            t.tm_year = 126; t.tm_mon = 5; t.tm_mday = 15;      // a day with no DST change
            t.tm_hour = h; t.tm_min = m;
            t.tm_isdst = -1;
            now_ = std::mktime(&t);
        }

        // Boot to the ] prompt from a disk that holds DESK.PRG.
        void boot(bool withFont = true) { bootFiles({}, withFont); }

        // As boot(), with `more` after DESK.PRG (root files first, in this order, then
        // the drawers, SYSTEM first: the image builder's directory order).
        void bootFiles(const std::vector<Fat16File> &more, bool withFont = true)
        {
            image_ = (std::filesystem::temp_directory_path() / "mfc_desk_test.img").string();
            std::vector<Fat16File> files = {{"DESK.PRG", deskPrg_, ""}};
            if (withFont) files.push_back({"DESK.FNT", readFile(DESK_FNT_PATH), "SYSTEM"});
            files.insert(files.end(), more.begin(), more.end());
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
            if (onTick_) onTick_();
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

        // The one way to send a key to a running DESK (after startClock). DESK waits on the
        // frame (K_WAIT_FRAME), so a key reaches it only while frames advance: queue it, run
        // the frame clock until the keyboard buffer is empty, and fail if it is still unread
        // after kKeyFrames. Without that, a key DESK never read would pass for one that does
        // nothing. Then `settle` more frames, for what the key did to happen.
        void sendKey(uint8_t key, long settle = 5)
        {
            constexpr long kKeyFrames = 5;
            auto *pia = box_.getPia();
            pia->addKeypress(key);
            for (const long end = frames_ + kKeyFrames; pia->hasKeypress() && frames_ < end;) tick();
            ASSERT_FALSE(pia->hasKeypress())
                << "key not read: $" << std::hex << int(key) << " still in the keyboard buffer";
            runFrames(settle);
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

        // As call(), with A, X and Y set at the JSR (a menu table's address in A/X, say, and
        // the column GUI_OPEN_MENU hangs it from in Y).
        uint64_t callAX(uint16_t addr, uint8_t a, uint8_t x, uint8_t y = 0)
        {
            runToIdle();
            auto *cpu = box_.getCpu();
            const uint16_t ret = uint16_t(idle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = addr;
            cpu->reg.A = a;
            cpu->reg.X = x;
            cpu->reg.Y = y;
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
        // A table holds content only. top..right are not in it: they are what the toolkit's
        // layout rules give, worked out here from the font's glyph widths (never read back
        // from the module's state).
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
            m.count = rom[addr - 0xB000] & 0x7F;
            m.orient = rom[addr - 0xB000] & 0x80;
            for (int k = 0; k < m.count; ++k)
            {
                const size_t it = addr + 1 + 5 * size_t(k);
                MenuItem mi{};
                for (size_t t = size_t(word(it)); rom[t - 0xB000]; ++t) mi.text.push_back(char(rom[t - 0xB000]));
                mi.type = rom[it - 0xB000 + 2];
                mi.target = word(it + 3);
                m.items.push_back(mi);
            }
            if (m.orient == 0) { m.right = 639; m.bottom = 15; }    // the bar: row 0, 80 cells
            return m;
        }

        // The cells a text takes in a menu: a cell, the text, a cell, rounded up to whole
        // cells. A title's slot, and (for the widest item) a drop-down's width.
        static int textCells(const std::string &text)
        {
            static const PropFont font = [] { PropFont f; f.load(); return f; }();
            int px = 0;
            for (char c : text) px += font.width(c);
            return (8 + px + 8 + 7) / 8;
        }
        // The cell column title i's slot starts at (i = the count: where the last one ends).
        static int slotCell(const std::vector<std::string> &titles, int i)
        {
            int cell = 0;
            for (int k = 0; k < i; ++k) cell += textCells(titles[size_t(k)]);
            return cell;
        }
        static std::vector<std::string> texts(const Menu &m)
        {
            std::vector<std::string> out;
            for (const MenuItem &it : m.items) out.push_back(it.text);
            return out;
        }
        // Drop-down m's rectangle, hung from cell column `cell`: row 1, a row an item, as wide
        // as its widest item, moved left to end at column 79 if it would pass it.
        static Menu placed(Menu m, int cell)
        {
            int cw = 0;
            for (const MenuItem &it : m.items) cw = std::max(cw, textCells(it.text));
            m.left = std::min(cell, 80 - cw) * 8;
            m.right = m.left + cw * 8 - 1;
            m.top = 16;
            m.bottom = m.top + 16 * int(m.items.size()) - 1;
            return m;
        }
        // Title i's drop-down out of the ROM image, placed under its title.
        Menu dropOf(const std::vector<uint8_t> &rom, const Menu &bar, int i)
        {
            return placed(readMenu(rom, size_t(bar.items[size_t(i)].target)), slotCell(texts(bar), i));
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
            const Menu file = dropOf(rom, readMenu(rom, labels_.at("MENU_TAB")), 0);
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
        std::function<void()> onTick_;       // after every instruction
        bool inIrq_ = false, episodeIsBand_ = false;
        uint64_t episode_ = 0, bandCycles_ = 0, bandIrqs_ = 0;

        std::time_t now_ = 0;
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
                          restColour(cx, cy))
                    << "colour at " << cx << "," << cy;
            }

        // The font sets: every pixel of the 640x400 plane is the pattern, but the directory
        // window's (slice 4; WindowTest checks those).
        const std::vector<uint8_t> font = readFont(9);
        long wrong = 0;
        for (int y = 16; y < 400; ++y)          // below the menu bar (cell row 0)
            for (int x = 0; x < 640; ++x)
            {
                const int cx = x / 8, cy = y / 16, band = cy / 3;
                if (inWindow(cx, cy)) continue;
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

        // Everything a refusal may not touch: the state page, the 16 font sets, the glyph and
        // colour planes. Read without running an instruction.
        std::vector<uint8_t> everything()
        {
            std::vector<uint8_t> s;
            for (uint16_t a = 0x0400; a <= 0x07FF; ++a) s.push_back(peek(a));
            const std::vector<uint8_t> font = readFont(16);
            s.insert(s.end(), font.begin(), font.end());
            const std::vector<uint8_t> cells = planes();
            s.insert(s.end(), cells.begin() + 9 * 4096, cells.end());
            return s;
        }
        static std::string where(size_t i)
        {
            char buf[64];
            if (i < 0x400) std::snprintf(buf, sizeof buf, "state page $%04X", unsigned(0x400 + i));
            else if (i < 0x400 + 0x10000) std::snprintf(buf, sizeof buf, "font byte $%04X", unsigned(i - 0x400));
            else std::snprintf(buf, sizeof buf, "plane byte %zu", i - 0x400 - 0x10000);
            return buf;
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
            EXPECT_EQ(slotStart(titles), slotCell(texts(bar), titles) * 8) << "slot " << titles;
            int pen = slotStart(titles) + 8;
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
        ASSERT_EQ(titles, 2);
        EXPECT_EQ(slotStart(titles), slotCell(texts(bar), titles) * 8) << "the end sentinel";
        // DESK's own slots, as they have always been: six cells each, from cell 0.
        EXPECT_EQ(slotStart(0), 0);
        EXPECT_EQ(slotStart(1), 6 * 8);
        EXPECT_EQ(slotStart(2), 12 * 8);
        // Everything in the bar that no title or the clock covers is background (what the
        // clock's cells hold is ClockTest's).
        for (int x = kClockCx * 8; x < (kClockCx + kClockCw) * 8; ++x) covered[size_t(x)] = 1;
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
        // User RAM clear of the font: a menu or dialog table and its strings, and a second.
        static constexpr uint16_t kTable = 0x7E00, kStrings = 0x7F00, kDrop = 0x7C00, kDropStrings = 0x7C80;
        static constexpr uint16_t BAR_TBL = 0x0482;

        void bootMenu(bool withMouse = true)
        {
            ASSERT_NO_FATAL_FAILURE(bootPointer(withMouse));
            const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
            bar_ = readMenu(rom, labels_.at("MENU_TAB"));
            file_ = dropOf(rom, bar_, 0);
            edit_ = dropOf(rom, bar_, 1);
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

        // A menu table in user RAM (vertical unless orient says otherwise): the count byte,
        // then the items, every one of `type` and `target`. Returns it as dropOf would, hung
        // from column 0.
        Menu pokeMenu(const std::vector<std::string> &texts, int orient = 0x80, int type = 0, uint16_t target = 0,
                      uint16_t table = kTable, uint16_t strings = kStrings)
        {
            auto w = [&](uint16_t a, int v) { poke(a, uint8_t(v & 0xFF)); poke(uint16_t(a + 1), uint8_t(v >> 8)); };
            poke(table, uint8_t(orient | int(texts.size())));
            Menu m{};
            m.count = int(texts.size());
            m.orient = orient;
            uint16_t s = strings;
            for (size_t k = 0; k < texts.size(); ++k)
            {
                const uint16_t it = uint16_t(table + 1 + 5 * k);
                w(it, s);
                poke(uint16_t(it + 2), uint8_t(type));
                w(uint16_t(it + 3), target);
                for (char c : texts[k]) poke(s++, uint8_t(c));
                poke(s++, 0);
                m.items.push_back({texts[k], type, target});
            }
            return placed(m, 0);
        }

        // The 160x112 menu of the 100 ms budget: seven items, the widest 144 pixels of text,
        // which with a cell each side is 20 cells.
        static std::vector<std::string> sevenItems()
        {
            return {"Item one", "Item two", "Item three", "Item four", "Item five", "Item six", "Item sevenMMMMMMMMM"};
        }

        // The bar's 640x16 pixels: each title a cell into its slot, background elsewhere.
        void expectBarPixels(const std::vector<std::string> &titles)
        {
            const std::vector<uint8_t> font = readFont(9);
            std::vector<uint8_t> want(640 * 16, 0);
            for (size_t i = 0; i < titles.size(); ++i)
            {
                int pen = slotCell(titles, int(i)) * 8 + 8;
                for (char c : titles[i])
                {
                    for (int row = 0; row < 16; ++row)
                        for (int col = 0; col < std::min(font_.width(c), 8); ++col)
                            want.at(size_t(row) * 640 + size_t(pen + col)) = uint8_t(font_.bit(c, col, row));
                    pen += font_.width(c);
                }
            }
            long wrong = 0;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 640; ++x) wrong += planePixel(font, x, y) != want[size_t(y) * 640 + size_t(x)];
            EXPECT_EQ(wrong, 0) << "the bar's pixels differ from background plus its titles";
        }
    };

    // The three tables hold content only, and say what DESK's menus have always said.
    TEST_F(MenuTest, TheMenuTablesHoldOnlyACountByteAndFiveByteItems)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const uint16_t menuTab = labels_.at("MENU_TAB"), fileMenu = labels_.at("FILE_MENU"),
                       editMenu = labels_.at("EDIT_MENU"), nop = labels_.at("GUI_NOP");
        struct Want { uint16_t at; int orient; std::vector<MenuItem> items; };
        const std::vector<Want> want = {
            {menuTab, 0x00, {{"File", 0x80, fileMenu}, {"Edit", 0x80, editMenu}}},
            {fileMenu, 0x80, {{"Test", 0, labels_.at("GUI_TEST_ITEM")}, {"Dialog", 0, labels_.at("GUI_DEMO_DIALOG")},
                              {"Quit", 0, labels_.at("GUI_QUIT")}}},
            {editMenu, 0x80, {{"Undo", 0, nop}, {"Cut", 0, nop}, {"Copy", 0, nop}, {"Paste", 0, nop}}}};
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        for (const Want &w : want)
        {
            SCOPED_TRACE(w.items[0].text);
            EXPECT_EQ(rom[w.at - 0xB000u], w.orient | int(w.items.size())) << "the count byte is not the table's first";
            const Menu m = readMenu(rom, w.at);
            ASSERT_EQ(m.items.size(), w.items.size());
            for (size_t k = 0; k < w.items.size(); ++k)
            {
                EXPECT_EQ(m.items[k].text, w.items[k].text);
                EXPECT_EQ(m.items[k].type, w.items[k].type) << w.items[k].text;
                EXPECT_EQ(m.items[k].target, w.items[k].target) << w.items[k].text;
            }
        }
        // Nothing but those bytes: each table ends where the next starts.
        EXPECT_EQ(fileMenu, menuTab + 1 + 5 * 2);
        EXPECT_EQ(editMenu, fileMenu + 1 + 5 * 3);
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
                    ASSERT_EQ(colour(cx, cy), restColour(cx, cy)) << cx << "," << cy;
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
                for (int cx = 0; cx < 80; ++cx) ASSERT_EQ(colour(cx, cy), restColour(cx, cy));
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

    TEST_F(MenuTest, DroppingA160By112MenuFitsTheHundredMillisecondBudget)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> before = planes();
        // Seven items at 16 pixels: 112 rows of pixels by 160 across (20 cells by 7 rows).
        const Menu m = pokeMenu(sevenItems());
        ASSERT_EQ(m.right, 159);
        ASSERT_EQ(m.bottom, 127);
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
        // The tallest menu, hung from column 79 so it moves left to end there: its right edge
        // is x 639 and its bottom edge y 335, which needs the ninth bit.
        const Menu m = placed(pokeMenu(std::vector<std::string>(20, "Low")), 79);
        callAX(labels_.at("GUI_OPEN_MENU"), kTable & 0xFF, kTable >> 8, 79);
        ASSERT_NE(peek(MENU_OPEN), 0);
        ASSERT_EQ(m.right, 639);
        ASSERT_EQ(m.bottom, 335);
        const int cx = m.left / 8, cw = 80 - cx;
        runFrames(1);                                  // to a frame's start: moveTo's two frames then hold two polls
        EXPECT_TRUE(rectIs(cx, 1, cw, 20, kMenuAttr));
        moveTo(639, 335);                              // the bottom-right pixel: inside
        EXPECT_TRUE(rectIs(cx, 20, cw, 1, kMenuHiAttr)) << "the bottom-right pixel is inside";
        EXPECT_TRUE(rectIs(cx, 1, cw, 19, kMenuAttr));
        moveTo(639, 336);                              // one pixel below it: outside
        EXPECT_TRUE(rectIs(cx, 1, cw, 20, kMenuAttr));
        moveTo(m.left, 335);                           // the bottom-left pixel: inside
        EXPECT_TRUE(rectIs(cx, 20, cw, 1, kMenuHiAttr));
        moveTo(m.left - 1, 335);                       // one pixel left of the menu: outside
        EXPECT_TRUE(rectIs(cx, 1, cw, 20, kMenuAttr));
        moveTo(m.left, 16);                            // the top-left pixel: inside
        EXPECT_TRUE(rectIs(cx, 1, cw, 1, kMenuHiAttr));
        moveTo(m.left, 15);                            // one pixel above it: outside
        EXPECT_TRUE(rectIs(cx, 1, cw, 20, kMenuAttr));
        callAX(labels_.at("GUI_CLOSE_MENU"), 0, 0);
    }

    // ---- the toolkit's layout (bd_6502kern-3oo) ----------------------------------

    // Every drop-down in MENU_TAB, dropped by a click on its title: left edge at its title's
    // slot, top at row 1, a cell row an item, and as wide as its widest item with a cell each
    // side, rounded up -- worked out from the font's glyph widths, not read from the module.
    TEST_F(MenuTest, EveryDropDownHangsFromItsTitleSlotAndIsAsWideAsItsWidestItem)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        ASSERT_GE(bar_.count, 1);
        const std::vector<uint8_t> closed = readFont(9);
        for (int i = 0; i < bar_.count; ++i)
        {
            SCOPED_TRACE("title " + bar_.items[size_t(i)].text);
            ASSERT_EQ(bar_.items[size_t(i)].type, 0x80) << "not a SUB_MENU";
            const Menu m = dropOf(rom, bar_, i);
            EXPECT_EQ(m.orient, 0x80);
            int widest = 0;
            for (const MenuItem &it : m.items)
            {
                int px = 0;
                for (char c : it.text) px += font_.width(c);
                widest = std::max(widest, px);
            }
            click(titleX(i), 8);
            ASSERT_NE(peek(MENU_OPEN), 0) << "the title did not drop its menu";
            // The drawn drop-down: the cells below the bar in the menu's colours.
            int minx = 80, maxx = -1, miny = 25, maxy = -1, cells = 0;
            for (int cy = 1; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx)
                    if (colour(cx, cy) == kMenuAttr)
                    {
                        minx = std::min(minx, cx); maxx = std::max(maxx, cx);
                        miny = std::min(miny, cy); maxy = std::max(maxy, cy);
                        ++cells;
                    }
            ASSERT_GE(maxx, 0) << "no menu cells drawn";
            EXPECT_EQ(cells, (maxx - minx + 1) * (maxy - miny + 1)) << "the drop-down is not a solid rectangle";
            EXPECT_EQ(minx * 8, slotStart(i)) << "left edge is not its title's slot";
            EXPECT_EQ(miny, 1) << "top is not row 1";
            EXPECT_EQ(maxy - miny + 1, m.count) << "not one cell row an item";
            EXPECT_EQ(maxx - minx + 1, (8 + widest + 8 + 7) / 8) << "width is not the widest item's";
            expectMenuPixels(m, minx, miny, maxx - minx + 1, maxy - miny + 1);
            // The bar's pixels are as they were: a drop-down never covers a bar cell.
            const std::vector<uint8_t> open = readFont(9);
            EXPECT_TRUE(std::equal(open.begin(), open.begin() + 80 * 16, closed.begin())) << "bar pixels changed";
            click(600, 380);                                   // away: closes it
            ASSERT_EQ(peek(MENU_OPEN), 0);
        }
    }

    // A drop-down that would pass column 79 moves left until it ends there, as wide as it
    // would be anywhere, and the item under the pointer is still the one that lights and
    // runs -- here at a cell left of the title's slot, inside the menu only once it moved.
    TEST_F(MenuTest, ADropDownThatWouldPassTheLastColumnMovesLeftToEndThere)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<std::string> titles(8, "MMMMMMMM");          // 10 cells each
        const int slot = slotCell(titles, 7);
        ASSERT_EQ(slot, 70);
        const std::vector<std::string> items = {"One", "A rather wide item", "Three"};
        const Menu m = placed(pokeMenu(items, 0x80, 0, labels_.at("GUI_NOP"), kDrop, kDropStrings), slot);
        poke(uint16_t(kDrop + 1 + 5 + 3), uint8_t(labels_.at("GUI_TEST_ITEM") & 0xFF));     // item 1 counts its calls
        poke(uint16_t(kDrop + 1 + 5 + 4), uint8_t(labels_.at("GUI_TEST_ITEM") >> 8));
        pokeMenu(titles, 0x00, 0x80, kDrop);
        const int cx = m.left / 8, cw = textCells(items[1]);
        ASSERT_GT(cw, 10) << "the menu fits right of its title: nothing to move";
        ASSERT_LT(cx, slot);
        callAX(labels_.at("GUI_MENUBAR"), kTable & 0xFF, kTable >> 8);
        callAX(labels_.at("GUI_BAR_CELLS"), 0, 0);
        const std::vector<uint8_t> before = planes();

        click(slot * 8 + 40, 8);
        ASSERT_NE(peek(MENU_OPEN), 0) << "the title did not drop its menu";
        int minx = 80, maxx = -1;
        for (int x = 0; x < 80; ++x)
            if (colour(x, 1) == kMenuAttr) { minx = std::min(minx, x); maxx = std::max(maxx, x); }
        EXPECT_EQ(maxx, 79) << "the last column";
        EXPECT_EQ(maxx - minx + 1, cw) << "the width changed";
        EXPECT_TRUE(rectIs(cx, 1, cw, 3, kMenuAttr));
        expectMenuPixels(m, cx, 1, cw, 3);
        for (int k = 0; k < 3; ++k)
        {
            moveTo(cx * 8 + 2, 16 * (k + 1) + 8);
            for (int j = 0; j < 3; ++j)
                EXPECT_TRUE(rectIs(cx, 1 + j, cw, 1, j == k ? kMenuHiAttr : kMenuAttr)) << "item " << j << ", pointer on " << k;
        }
        ASSERT_EQ(peek(TEST_COUNT), 0);
        click(cx * 8 + 2, 16 * 2 + 8);
        EXPECT_EQ(peek(TEST_COUNT), 1) << "the item under the pointer did not run";
        EXPECT_EQ(peek(MENU_OPEN), 0);
        EXPECT_EQ(planes(), before);
    }

    // Fifteen titles, the most BAR_X holds: all drawn, the sentinel in its last byte and the
    // table's address intact in the two bytes after it.
    TEST_F(MenuTest, ABarOfFifteenTitlesDrawsWithItsSentinelBelowTheTableAddress)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<std::string> titles = {"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O"};
        pokeMenu(titles, 0x00);
        callAX(labels_.at("GUI_MENUBAR"), kTable & 0xFF, kTable >> 8);
        EXPECT_EQ(box_.getCpu()->reg.P & 0x01, 0) << "refused";
        callAX(labels_.at("GUI_BAR_CELLS"), 0, 0);
        for (int i = 0; i <= 15; ++i) EXPECT_EQ(slotStart(i), slotCell(titles, i) * 8) << "slot " << i;
        EXPECT_EQ(peek(uint16_t(BAR_X + 15)), slotCell(titles, 15)) << "the sentinel";
        EXPECT_EQ(peek(BAR_TBL) | (peek(BAR_TBL + 1) << 8), int(kTable)) << "the bar's table address";
        expectBarPixels(titles);
        EXPECT_TRUE(rectIs(0, 0, 80, 1, kBarAttr));
    }

    // Titles whose slots total exactly 80 cells draw, and the last cell is the last title's:
    // a click on pixel 639 drops its menu.
    TEST_F(MenuTest, TitlesThatFillAllEightyCellsDrawAndTheLastCellIsTheLastTitles)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<std::string> titles(8, "MMMMMMMM");
        ASSERT_EQ(slotCell(titles, 8), 80);
        pokeMenu({"One", "Two"}, 0x80, 0, labels_.at("GUI_NOP"), kDrop, kDropStrings);
        pokeMenu(titles, 0x00, 0x80, kDrop);
        const std::vector<uint8_t> desk = planes();
        callAX(labels_.at("GUI_MENUBAR"), kTable & 0xFF, kTable >> 8);
        EXPECT_EQ(box_.getCpu()->reg.P & 0x01, 0) << "refused";
        callAX(labels_.at("GUI_BAR_CELLS"), 0, 0);
        EXPECT_EQ(peek(uint16_t(BAR_X + 8)), 80);
        expectBarPixels(titles);
        // Below the bar (glyph 80 of set 0 on) nothing changed, in pixels or colours.
        const std::vector<uint8_t> now = planes();
        EXPECT_TRUE(std::equal(now.begin() + 80 * 16, now.begin() + 9 * 4096, desk.begin() + 80 * 16));
        EXPECT_TRUE(std::equal(now.begin() + 9 * 4096 + 160, now.end(), desk.begin() + 9 * 4096 + 160));
        click(639, 8);
        ASSERT_NE(peek(MENU_OPEN), 0) << "the last cell is no title's";
        EXPECT_EQ(peek(BAR_SEL), 8);
        EXPECT_TRUE(rectIs(70, 0, 10, 1, kMenuHiAttr));
        EXPECT_TRUE(rectIs(0, 0, 70, 1, kBarAttr));
    }

    // The 160x112 drop's budget ("Slice 0 pass criteria": 100 ms, 400,000 cycles at 4 MHz),
    // measured with the call started at ten phases of the frame, so the band interrupts and
    // the frame's poll fall at a different point of the drop each time.
    TEST_F(MenuTest, A160By112DropFitsItsBudgetFromTenFramePhases)
    {
        ASSERT_NO_FATAL_FAILURE(bootMenu());
        const std::vector<uint8_t> before = planes();
        const Menu m = pokeMenu(sevenItems());
        ASSERT_EQ(m.right, 159);
        ASSERT_EQ(m.bottom, 127);
        constexpr uint16_t kSpin = 0x7D00;                    // user RAM: JMP to itself
        poke(kSpin, 0x4C); poke(kSpin + 1, kSpin & 0xFF); poke(kSpin + 2, kSpin >> 8);
        constexpr int kPhases = 10;
        auto *cpu = box_.getCpu();
        uint64_t worst = 0, best = ~uint64_t(0);
        for (int k = 0; k < kPhases; ++k)
        {
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            cpu->reg.PC = kSpin;                               // the main line, spinning
            const uint64_t frameStart = nextJiffy_;            // the next frame boundary
            const uint64_t at = frameStart + uint64_t(k) * kCyclesPerFrame / kPhases;
            for (long n = 0; cpu->getCycles() < at || inIrq_ || cpu->reg.PC != kSpin; ++n)
            {
                ASSERT_LT(n, 20'000'000L) << "never reached the phase";
                tick();
            }
            const uint64_t phase = cpu->getCycles() - frameStart;
            const uint16_t ret = uint16_t(idle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = labels_.at("GUI_OPEN_MENU");
            cpu->reg.A = kTable & 0xFF;
            cpu->reg.X = kTable >> 8;
            cpu->reg.Y = 0;                                    // hung from column 0
            const uint64_t t0 = cpu->getCycles();
            for (long n = 0; cpu->reg.PC != idle_; ++n)
            {
                ASSERT_LT(n, 20'000'000L) << "the drop never returned";
                tick();
            }
            const uint64_t cycles = cpu->getCycles() - t0;
            std::printf("[ MEASURE ] 160x112 drop, phase %d (cycle %llu of %llu): %llu cycles = %.2f ms\n", k,
                        static_cast<unsigned long long>(phase), static_cast<unsigned long long>(kCyclesPerFrame),
                        static_cast<unsigned long long>(cycles), cycles / 4000.0);
            EXPECT_TRUE(rectIs(0, 1, 20, 7, kMenuAttr)) << "phase " << k << ": the menu was not drawn";
            EXPECT_LE(cycles, 400'000u) << "phase " << k << ": over the 100 ms budget";
            worst = std::max(worst, cycles);
            best = std::min(best, cycles);
            callAX(labels_.at("GUI_CLOSE_MENU"), 0, 0);
            ASSERT_EQ(planes(), before) << "phase " << k << ": the close did not restore the desktop";
        }
        std::printf("[ MEASURE ] 160x112 drop over %d frame phases: %llu-%llu cycles = %.2f-%.2f ms (budget 100 ms)\n",
                    kPhases, static_cast<unsigned long long>(best), static_cast<unsigned long long>(worst),
                    best / 4000.0, worst / 4000.0);
        RecordProperty("menu_drop_cycles_worst", std::to_string(worst));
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
        const int quitTop = file_.top + 32;             // Quit is the third row (slice 3)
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
            ASSERT_NO_FATAL_FAILURE(sendKey(key));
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

    TEST_F(DeskTest, AnotherKeyDoesNotQuit)
    {
        boot();
        launch();
        ASSERT_NO_FATAL_FAILURE(startClock());
        for (uint8_t key : {uint8_t('A'), uint8_t('x'), uint8_t('1'), uint8_t(' ')})
        {
            SCOPED_TRACE("key " + std::to_string(key));
            ASSERT_NO_FATAL_FAILURE(sendKey(key));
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
            ASSERT_NO_FATAL_FAILURE(sendKey(0x1B));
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

    // ---- dialogs over the spare-font-set overlay (GUI slice 3) -------------------

    class DialogTest : public MenuTest
    {
    protected:
        // The module's dialog state and colours (src/kernel/gui/gui.asm).
        static constexpr uint16_t DLG_CX = 0x0492, DLG_NB = 0x0497,
                                  DLG_OPEN = 0x0498, DLG_PREV = 0x04C0, RC_X = 0x0463,
                                  DLG_RESULT = 0x04D6;
        static constexpr uint8_t kROk = 1, kRCancel = 2;
        // Why a dialog is refused, as docs/gui_os_design.md lists them (Question 3, "Dialogs").
        static constexpr int kETall = 0x20, kENoButton = 0x21, kECommand = 0x22, kENoEnd = 0x23, kEWide = 0x24,
                             kEOpen = 0x25;
        // The table's bytes: the form byte's two values and the commands.
        static constexpr int kDefPos = 0x80, kSetPos = 0x00, kOk = 1, kCancel = 2, kText = 11, kTitle = 0x20;
        static constexpr uint8_t kDlgAttr = 0x70, kDlgTitleAttr = 0x1F, kDlgButtonAttr = 0x0F;
        static constexpr int kTail = 240 * 16;          // glyph 240's first byte in a set
        static constexpr int kSpareFirst = 9;

        // A dialog table's content: the header, and its commands in order.
        struct Cmd { int op; std::string text; };
        struct Dialog
        {
            std::vector<Cmd> cmds;
            int form = 0x80, col = 0, row = 0;
        };

        // A dialog table out of the ROM image: the 3-byte header, then 3-byte commands to the
        // 0. The word of a button must be 0, and is not a string.
        Dialog readDialog(const std::vector<uint8_t> &rom, size_t addr)
        {
            auto byte = [&](size_t a) { return int(rom[a - 0xB000]); };
            Dialog d{{}, byte(addr), byte(addr + 1), byte(addr + 2)};
            size_t at = addr + 3;
            for (; byte(at) != 0; at += 3)
            {
                if (d.cmds.size() == 32) { ADD_FAILURE() << "no 0 byte ends the table"; break; }
                const int word = byte(at + 1) | (byte(at + 2) << 8);
                const bool button = byte(at) == kOk || byte(at) == kCancel;
                if (button) EXPECT_EQ(word, 0) << "a button's word";
                d.cmds.push_back({byte(at), button ? "" : romString(rom, word)});
            }
            return d;
        }
        std::string romString(const std::vector<uint8_t> &rom, int addr)
        {
            std::string out;
            for (size_t t = size_t(addr); rom[t - 0xB000]; ++t) out.push_back(char(rom[t - 0xB000]));
            return out;
        }

        // Dialog d as bytes at `table`, its strings from `strings` on, through put(address, byte).
        static void writeDialog(const Dialog &d, uint16_t table, uint16_t strings,
                                const std::function<void(uint16_t, uint8_t)> &put)
        {
            uint16_t t = table, s = strings;
            for (int b : {d.form, d.col, d.row}) put(t++, uint8_t(b));
            for (const Cmd &c : d.cmds)
            {
                const uint16_t word = c.op == kOk || c.op == kCancel ? uint16_t(0) : s;
                put(t++, uint8_t(c.op));
                put(t++, uint8_t(word & 0xFF));
                put(t++, uint8_t(word >> 8));
                if (word == 0) continue;
                for (char ch : c.text) put(s++, uint8_t(ch));
                put(s++, 0);
            }
            put(t, 0);
        }
        void pokeDialog(const Dialog &d)
        {
            writeDialog(d, kTable, kStrings, [&](uint16_t a, uint8_t v) { poke(a, v); });
        }

        // Where the layout rules put dialog d, worked out here from the font's glyph widths
        // (never read back from the module). btn: the cell column of OK and of Cancel, -1 none.
        struct Layout { int cx, cy, cw, ch, btn[2]; };
        static int textPx(const std::string &text)
        {
            static const PropFont font = [] { PropFont f; f.load(); return f; }();
            int px = 0;
            for (char c : text) px += font.width(c);
            return px;
        }
        static Layout layoutOf(const Dialog &d)
        {
            int widest = 0, lines = 0;
            std::vector<int> buttons;
            for (const Cmd &c : d.cmds)
            {
                if (c.op == kOk || c.op == kCancel) buttons.push_back(c.op - 1);
                else widest = std::max(widest, textPx(c.text));
                lines += c.op == kText;
            }
            const int group = int(buttons.size()) * 8 + (int(buttons.size()) - 1) * 2;
            widest = std::max(widest, group * 8);
            Layout l{};
            l.cw = (widest + 32 + 7) / 8;
            l.ch = 1 + 1 + lines + 1 + 1 + 1;
            l.cx = d.form == kDefPos ? (80 - l.cw) / 2 : std::min(d.col, 80 - l.cw);
            l.cy = d.form == kDefPos ? (25 - l.ch) / 2 : std::min(d.row, 25 - l.ch);
            l.btn[0] = l.btn[1] = -1;
            for (size_t k = 0; k < buttons.size(); ++k)
                l.btn[buttons[k]] = l.cx + (l.cw - group) / 2 + int(k) * 10;
            return l;
        }

        // DB_DEFAULT ($22), whose Cmd here has the button's label as its text: "OK" or "Cancel".
        static constexpr int kDefault = 0x22;
        // The button that is d's default, 0 OK or 1 Cancel: the one the last DB_DEFAULT names,
        // or with none OK, if d has it.
        static int defaultOf(const Dialog &d)
        {
            int named = -1;
            bool ok = false;
            for (const Cmd &c : d.cmds)
            {
                if (c.op == kDefault) named = c.text == "OK" ? 0 : 1;
                ok = ok || c.op == kOk;
            }
            return named >= 0 ? named : ok ? 0 : 1;
        }
        // A button is 64x16 pixels. The default's border is its outermost 2; the focus mark is
        // every other pixel of row 12, but for the first and last 8 columns.
        static bool inBorder(int x, int y) { return x < 2 || x >= 62 || y < 2 || y >= 14; }
        static bool inFocusMark(int x, int y) { return y == 12 && x >= 8 && x < 56 && x % 2 == 0; }
        // Both marks over the w-pixel wide image of dialog d at l: the focus is on button
        // `focus`, or for -1 on the default.
        static void putMarks(std::vector<uint8_t> &image, int w, const Dialog &d, const Layout &l, int focus)
        {
            const int def = defaultOf(d), on = focus < 0 ? def : focus;
            for (int b : {0, 1})
                for (int y = 0; y < 16; ++y)
                    for (int x = 0; x < 64; ++x)
                        if ((b == def && inBorder(x, y)) || (b == on && inFocusMark(x, y)))
                            image.at(size_t((l.ch - 2) * 16 + y) * size_t(w) + size_t((l.btn[b] - l.cx) * 8 + x)) = 1;
        }

        // Dialog d shows at l: its cells' colours and every pixel (background but for its
        // strings, button labels and the marks of the default and of the focus, as putMarks),
        // and outside it the colours `around` (the whole plane's, from before the open).
        void expectShown(const Dialog &d, const Layout &l, const std::vector<uint8_t> &around, int focus = -1)
        {
            const int w = l.cw * 8, h = l.ch * 16, btnRow = l.cy + l.ch - 2;
            std::vector<uint8_t> want(size_t(w) * size_t(h), 0);
            auto put = [&](const std::string &text, int px, int py)
            {
                for (char c : text)
                {
                    for (int row = 0; row < 16; ++row)
                        for (int col = 0; col < std::min(font_.width(c), 8); ++col)
                            want.at(size_t(py + row) * size_t(w) + size_t(px + col)) = uint8_t(font_.bit(c, col, row));
                    px += font_.width(c);
                }
            };
            bool title = false;
            int line = 0;
            for (const Cmd &c : d.cmds)
            {
                if (c.op == kTitle) { put(c.text, 16, 0); title = true; }
                if (c.op == kText) put(c.text, 16, (2 + line++) * 16);
            }
            if (l.btn[0] >= 0) put("OK", (l.btn[0] - l.cx) * 8 + 24, h - 32);
            if (l.btn[1] >= 0) put("Cancel", (l.btn[1] - l.cx) * 8 + 16, h - 32);
            putMarks(want, w, d, l, focus);
            for (int y = 0; y < 25; ++y)
                for (int x = 0; x < 80; ++x)
                {
                    int colourWant = around[size_t(y) * 80 + size_t(x)];
                    if (x >= l.cx && x < l.cx + l.cw && y >= l.cy && y < l.cy + l.ch)
                    {
                        colourWant = y == l.cy && title ? kDlgTitleAttr : kDlgAttr;
                        for (int b : l.btn)
                            if (b >= 0 && y == btnRow && x >= b && x < b + 8) colourWant = kDlgButtonAttr;
                    }
                    ASSERT_EQ(colour(x, y), colourWant) << "cell " << x << "," << y;
                }
            const std::vector<uint8_t> font = readFont(16);
            long wrong = 0;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    wrong += shownPixel(font, l.cx * 8 + x, l.cy * 16 + y) != want[size_t(y) * size_t(w) + size_t(x)];
            EXPECT_EQ(wrong, 0) << "dialog pixels differ from background plus its text and marks";
        }
        void expectRect(const Layout &l)
        {
            EXPECT_EQ(peek(DLG_CX), l.cx) << "column";
            EXPECT_EQ(peek(DLG_CX + 1), l.cy) << "row";
            EXPECT_EQ(peek(DLG_CX + 2), l.cw) << "width";
            EXPECT_EQ(peek(DLG_CX + 3), l.ch) << "height";
        }

        // The dialog the overlay's tests open: 320x160, centred, so cells 20-59 by rows 7-16
        // and bands 2-5. DESK's own demo dialog is sized from its one line of text and touches
        // two bands; a test of the band switch needs more.
        static Dialog bigDialog()
        {
            return {{{kTitle, "Dialog"}, {kText, std::string(36, 'M')}, {kText, ""}, {kText, ""}, {kText, ""},
                     {kText, ""}, {kOk, ""}, {kCancel, ""}}};
        }
        // It goes into the module ROM's unused space (user RAM is not touched), and the Dialog
        // item's routine, GUI_DEMO_DIALOG, is pointed at it: the two operand bytes of its
        // LDA #<table / LDX #>table. Nothing else of the ROM changes.
        static constexpr uint16_t kBig = 0xE000, kBigStrings = 0xE040, kBigEnd = 0xE0C0;
        uint16_t big() const { return kBig; }
        void installBigDialog()
        {
            std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
            ASSERT_EQ(rom.size(), 0x4000u);
            ASSERT_TRUE(std::all_of(rom.begin() + (kBig - 0xB000), rom.begin() + (kBigEnd - 0xB000),
                                    [](uint8_t b) { return b == 0; })) << "the module has grown into the test's table";
            writeDialog(bigDialog(), kBig, kBigStrings, [&](uint16_t a, uint8_t v)
            {
                ASSERT_LT(a, kBigEnd);
                rom[a - 0xB000u] = v;
            });
            const size_t item = labels_.at("GUI_DEMO_DIALOG") - 0xB000u;
            const uint16_t demo = labels_.at("DEMO_DLG");
            ASSERT_EQ(rom[item], 0xA9);
            ASSERT_EQ(rom[item + 1], demo & 0xFF);
            ASSERT_EQ(rom[item + 2], 0xA2);
            ASSERT_EQ(rom[item + 3], demo >> 8);
            rom[item + 1] = kBig & 0xFF;
            rom[item + 3] = kBig >> 8;
            box_.getMemory()->loadBank(2, rom);
        }

        // The big dialog's cells.
        int cx_ = 20, cy_ = 7, cw_ = 40, ch_ = 10;
        std::vector<int> touched() const
        {
            std::vector<int> b;
            for (int band = cy_ / 3; band <= (cy_ + ch_ - 1) / 3; ++band) b.push_back(band);
            return b;
        }

        uint16_t dlgIdle_ = 0;
        // Boot DESK; File > Dialog then opens the big dialog, or (ownDemo) DESK's own.
        void bootDialog(bool withMouse = true, bool ownDemo = false)
        {
            ASSERT_NO_FATAL_FAILURE(bootMenu(withMouse));
            dlgIdle_ = labels_.at("GUI_DLG_IDLE");
            if (!ownDemo) ASSERT_NO_FATAL_FAILURE(installBigDialog());
        }

        // Font sets [first, first + n) through the port, leaving the port's index where it
        // was: safe between any two instructions, even in the middle of a copy.
        std::vector<uint8_t> readSetsKeep(int first, int n)
        {
            const uint8_t lo = peek(VIC::kRegFontLo), hi = peek(VIC::kRegFontHi);
            const uint16_t at = uint16_t(first * 4096);
            poke(VIC::kRegFontLo, uint8_t(at & 0xFF));
            poke(VIC::kRegFontHi, uint8_t(at >> 8));
            std::vector<uint8_t> out(size_t(n) * 4096);
            for (auto &b : out) b = peek(VIC::kRegFontData);
            poke(VIC::kRegFontLo, lo);
            poke(VIC::kRegFontHi, hi);
            return out;
        }

        // The colours of a cell rectangle, row by row.
        std::vector<uint8_t> colours(int cx, int cy, int cw, int ch)
        {
            std::vector<uint8_t> out;
            for (int y = cy; y < cy + ch; ++y)
                for (int x = cx; x < cx + cw; ++x) out.push_back(uint8_t(colour(x, y)));
            return out;
        }

        // A pixel as the screen shows it: from the set BAND_SET gives the pixel's band.
        int shownPixel(const std::vector<uint8_t> &font16, int x, int y)
        {
            const int cx = x / 8, cy = y / 16, band = cy / 3;
            const int set = peek(uint16_t(BAND_SET + band));
            const int glyph = (cy % 3) * 80 + cx;
            return (font16[size_t(set) * 4096 + size_t(glyph) * 16 + size_t(y % 16)] >> (7 - x % 8)) & 1;
        }

        void runTo(uint16_t pc)
        {
            for (long n = 0; box_.getCpu()->reg.PC != pc; ++n)
            {
                ASSERT_LT(n, 40'000'000L) << "never reached $" << std::hex << pc;
                tick();
            }
        }

        // File, then its Dialog item: the dialog opens and its loop is running.
        void openFromMenu()
        {
            int item = -1;
            for (int k = 0; k < file_.count; ++k)
                if (file_.items[size_t(k)].text == "Dialog") item = k;
            ASSERT_GE(item, 0);
            click(titleX(0), 8);
            ASSERT_NE(peek(MENU_OPEN), 0) << "File did not drop";
            click(file_.left + 16, file_.top + 16 * item + 8);
            ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
            ASSERT_NE(peek(DLG_OPEN), 0);
        }

        // OK and Cancel are the 8x1-cell buttons at columns 11 and 21 of the big dialog (18
        // cells with the gap, centred in 40), on its ninth row.
        static constexpr int kOkCol = 11, kCancelCol = 21;
        int okX() const { return (cx_ + kOkCol) * 8 + 32; }
        int cancelX() const { return (cx_ + kCancelCol) * 8 + 32; }
        int okY() const { return cy_ * 16 + 128 + 8; }
        void clickOk()
        {
            click(okX(), okY());
            ASSERT_NO_FATAL_FAILURE(runToIdle());
        }
        void clickCancel()
        {
            click(cancelX(), okY());
            ASSERT_NO_FATAL_FAILURE(runToIdle());
        }

        // Inject JSR addr (A/X set, Y 0) into the main line `phase` cycles into a frame, at
        // whatever instruction it has reached there with interrupts enabled; step to the
        // return and put the registers back. Returns the cycles from the call to the
        // return, and in *switchAt the cycles from the call to the first BAND_SET change.
        uint64_t callAtPhase(uint16_t addr, uint8_t a, uint8_t x, uint64_t phase, uint64_t *switchAt = nullptr)
        {
            runToIdle();
            auto *cpu = box_.getCpu();
            uint64_t start = nextJiffy_ - kCyclesPerFrame + phase;
            if (cpu->getCycles() >= start) start += kCyclesPerFrame;
            for (long n = 0; cpu->getCycles() < start || inIrq_ || (cpu->reg.P & 0x04); ++n)
            {
                if (n > 2'000'000L) { ADD_FAILURE() << "no injection point"; return 0; }
                tick();
            }
            const auto saved = cpu->reg;
            uint8_t bandsBefore[9];
            for (int b = 0; b < 9; ++b) bandsBefore[b] = peek(uint16_t(BAND_SET + b));
            const uint16_t ret = uint16_t(saved.PC - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = addr;
            cpu->reg.A = a;
            cpu->reg.X = x;
            cpu->reg.Y = 0;
            const uint64_t t0 = cpu->getCycles();
            bool switched = false;
            for (long n = 0; !(cpu->reg.PC == saved.PC && cpu->reg.SP == saved.SP); ++n)
            {
                if (n > 20'000'000L) { ADD_FAILURE() << "call never returned"; break; }
                tick();
                if (switchAt && !switched)
                    for (int b = 0; b < 9; ++b)
                        if (peek(uint16_t(BAND_SET + b)) != bandsBefore[b])
                        {
                            switched = true;
                            *switchAt = cpu->getCycles() - t0;
                            break;
                        }
            }
            const uint64_t elapsed = cpu->getCycles() - t0;
            cpu->reg.A = saved.A;
            cpu->reg.X = saved.X;
            cpu->reg.Y = saved.Y;
            cpu->reg.P = saved.P;
            return elapsed;
        }

        uint64_t phase(int k) const { return uint64_t(k) * kCyclesPerFrame / 8 + 1000; }

        // Make what lies under the dialog non-uniform: every byte of font sets 0-8 and the
        // colour of every cell set to values that are neither the pattern nor DESK_ATTR.
        void scramble()
        {
            runToIdle();
            poke(VIC::kRegFontLo, 0);
            poke(VIC::kRegFontHi, 0);
            for (int i = 0; i < 9 * 4096; ++i) poke(VIC::kRegFontData, uint8_t((i * 37 + (i >> 7) * 11) ^ 0x5C));
            poke(VIC::kRegAddrLo, 0);
            poke(VIC::kRegAddrHi, 0);
            for (int c = 0; c < 2000; ++c)
            {
                uint8_t v = uint8_t(c * 29 + 3);
                if (v == kDeskAttr || v == kBarAttr) v ^= 0x21;
                poke(VIC::kRegColor, v);
            }
        }

        // The big dialog's colours: body, title row, OK and Cancel.
        uint8_t wantColour(int x, int y) const
        {
            if (y == cy_) return kDlgTitleAttr;
            if (y == cy_ + 8 && ((x >= cx_ + 11 && x < cx_ + 19) || (x >= cx_ + 21 && x < cx_ + 29))) return kDlgButtonAttr;
            return kDlgAttr;
        }
    };

    // The demo dialog's table holds content only, and says what the demo has always said; File >
    // Dialog opens it where the layout rules put it. (Restates the test of its rectangles.)
    TEST_F(DialogTest, TheDemoDialogTableHoldsOnlyAHeaderAndThreeByteCommands)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog(true, true));
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        const Dialog d = readDialog(rom, labels_.at("DEMO_DLG"));
        EXPECT_EQ(d.form, 0x80) << "DEF_DB_POS";
        const std::vector<Cmd> want = {{0x20, "Dialog"}, {11, "This box was drawn from a data table."}, {1, ""}, {2, ""}};
        ASSERT_EQ(d.cmds.size(), want.size());
        for (size_t k = 0; k < want.size(); ++k)
        {
            EXPECT_EQ(d.cmds[k].op, want[k].op) << "command " << k;
            EXPECT_EQ(d.cmds[k].text, want[k].text) << "command " << k;
        }
        const Layout l = layoutOf(d);
        EXPECT_EQ(l.ch, 6);
        const std::vector<uint8_t> before = planes();
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        expectRect(l);
        ASSERT_NO_FATAL_FAILURE(expectShown(d, l, around));
        click(l.btn[1] * 8 + 32, (l.cy + 4) * 16 + 8);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(peek(DLG_RESULT), kRCancel);
        EXPECT_EQ(planes(), before);
    }

    // Criteria 3, 4 and 5: File > Dialog opens the demo from the spare sets, with the
    // colours under it in the set tails; font sets 0-8 never change.
    TEST_F(DialogTest, FileDialogOpensTheDemoFromSpareSetsAndSavesColoursInTheirTails)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        // Drop File and close it once. A menu close restores the cells it covered, not the
        // desktop pattern, so the snapshot below is of the scrambled plane, and what File >
        // Dialog's own menu leaves under the dialog is the same.
        click(titleX(0), 8);
        click(titleX(0), 8);
        ASSERT_EQ(peek(MENU_OPEN), 0);
        runToIdle();
        const std::vector<uint8_t> font0 = readFont(16);
        const std::vector<uint8_t> before = planes();
        const std::vector<uint8_t> under = colours(cx_, cy_, cw_, ch_);
        ASSERT_NO_FATAL_FAILURE(openFromMenu());

        // Its cells and bands: 4 bands (2-5) on spare sets 9-12, the rest as they were.
        EXPECT_EQ(peek(DLG_CX), cx_);
        EXPECT_EQ(peek(DLG_CX + 1), cy_);
        EXPECT_EQ(peek(DLG_CX + 2), cw_);
        EXPECT_EQ(peek(DLG_CX + 3), ch_);
        const std::vector<int> bands = touched();
        ASSERT_EQ(bands.size(), 4u);
        for (int b = 0; b < 9; ++b)
        {
            const auto it = std::find(bands.begin(), bands.end(), b);
            const int want = it == bands.end() ? b : kSpareFirst + int(it - bands.begin());
            EXPECT_EQ(peek(uint16_t(BAND_SET + b)), want) << "band " << b;
        }

        const std::vector<uint8_t> font = readFont(16);
        // Sets 0-8 byte for byte, and sets 13-15 (spares it did not need) untouched.
        EXPECT_TRUE(std::equal(font.begin(), font.begin() + 9 * 4096, font0.begin())) << "sets 0-8 changed";
        EXPECT_TRUE(std::equal(font.begin() + 13 * 4096, font.end(), font0.begin() + 13 * 4096)) << "sets 13-15 changed";
        // Each copy holds its band's glyphs wherever the dialog does not cover them.
        long wrong = 0;
        for (size_t k = 0; k < bands.size(); ++k)
        {
            const int b = bands[k], set = kSpareFirst + int(k);
            for (int g = 0; g < 240; ++g)
            {
                const int cy = 3 * b + g / 80, cx = g % 80;
                if (cx >= cx_ && cx < cx_ + cw_ && cy >= cy_ && cy < cy_ + ch_) continue;
                for (int r = 0; r < 16; ++r)
                    wrong += font[size_t(set) * 4096 + size_t(g) * 16 + size_t(r)] !=
                             font0[size_t(b) * 4096 + size_t(g) * 16 + size_t(r)];
            }
        }
        EXPECT_EQ(wrong, 0) << "copy bytes outside the dialog differ from their band's";

        // Criterion 5: the pre-open colours of each band's covered cells, in order, in
        // glyphs 240-255 of that band's spare set.
        for (size_t k = 0; k < bands.size(); ++k)
        {
            const int b = bands[k], set = kSpareFirst + int(k);
            size_t n = 0;
            for (int cy = std::max(cy_, 3 * b); cy <= std::min(cy_ + ch_ - 1, 3 * b + 2); ++cy)
                for (int cx = cx_; cx < cx_ + cw_; ++cx, ++n)
                    ASSERT_EQ(font[size_t(set) * 4096 + kTail + n], under[size_t(cy - cy_) * size_t(cw_) + size_t(cx - cx_)])
                        << "band " << b << " tail byte " << n << " (cell " << cx << "," << cy << ")";
            EXPECT_GT(n, 0u);
            EXPECT_LE(n, 256u);
        }

        // Criterion 3: what shows is the dialog -- its colours, and every pixel background
        // but the title, the text, the OK and Cancel labels, set in the proportional font, and
        // OK's marks: it is the default and has the focus.
        for (int y = cy_; y < cy_ + ch_; ++y)
            for (int x = cx_; x < cx_ + cw_; ++x)
                ASSERT_EQ(colour(x, y), wantColour(x, y)) << "cell " << x << "," << y;
        const Dialog d = bigDialog();
        const int w = cw_ * 8, h = ch_ * 16;
        std::vector<uint8_t> want(size_t(w) * size_t(h), 0);
        auto put = [&](const std::string &text, int px, int py)
        {
            for (char c : text)
            {
                const int cols = std::min(font_.width(c), 8);
                for (int row = 0; row < 16; ++row)
                    for (int col = 0; col < cols; ++col)
                        if (px + col < w) want[size_t(py + row) * size_t(w) + size_t(px + col)] = uint8_t(font_.bit(c, col, row));
                px += font_.width(c);
            }
        };
        put(d.cmds[0].text, 16, 0);
        put(d.cmds[1].text, 16, 32);                       // the first text line (the rest are empty)
        put("OK", kOkCol * 8 + 24, 128);
        put("Cancel", kCancelCol * 8 + 16, 128);
        for (int y = 0; y < 16; ++y)                       // the default's border and the focus, on OK
            for (int x = 0; x < 64; ++x)
                if (inBorder(x, y) || inFocusMark(x, y)) want[size_t(128 + y) * size_t(w) + size_t(kOkCol * 8 + x)] = 1;
        long px = 0, ink = 0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const int got = shownPixel(font, cx_ * 8 + x, cy_ * 16 + y);
                ink += got;
                px += got != want[size_t(y) * size_t(w) + size_t(x)];
            }
        EXPECT_EQ(px, 0) << "dialog pixels differ from background plus its text";
        EXPECT_GT(ink, 300) << "no text in the dialog";

        // Closed: sets 0-8 still the same, and the whole plane is back.
        ASSERT_NO_FATAL_FAILURE(clickOk());
        EXPECT_EQ(peek(DLG_OPEN), 0);
        const std::vector<uint8_t> after = readFont(16);
        EXPECT_TRUE(std::equal(after.begin(), after.begin() + 9 * 4096, font0.begin())) << "sets 0-8 changed";
        EXPECT_TRUE(std::equal(after.begin() + 13 * 4096, after.end(), font0.begin() + 13 * 4096));
        EXPECT_EQ(planes(), before);
        for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b);
    }

    // bd_6502kern-417, criteria 1 and 2: DLG_COPY_BAND copies into the spare set exactly the
    // glyphs of the band that lie outside the dialog's cells -- every one of them byte for
    // byte, none of those under the dialog, and not the tail (glyphs 240-255, the saved
    // colours) -- for dialogs at the band edges, the screen edges, the 1-row last band and
    // for bands the dialog does not touch. The bounce moves a whole band at under 20 cycles
    // a byte (the indexed loops took 27), and writes no byte of the state page but its
    // 128-byte DLG_BUF and the copy's own counters.
    TEST_F(DialogTest, ABandCopyTakesOnlyTheGlyphsOutsideTheDialogThroughAnUnrolledBounce)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        const uint16_t copyBand = labels_.at("DLG_COPY_BAND");
        constexpr uint16_t kDlgSpare = 0x04B0, kDlgBuf = 0x0600, kDlgBufSize = 128;
        constexpr int kSpare = 9;
        // The bytes DLG_COPY_BAND may write in $0490-$07FF: its counters and the buffer.
        auto mayChange = [&](uint16_t a)
        {
            return (a >= 0x049F && a <= 0x04A1) || a == 0x04A5 || (a >= 0x04AC && a <= 0x04AF) ||
                   (a >= kDlgBuf && a < kDlgBuf + kDlgBufSize);
        };
        auto writeSet = [&](int set, const std::vector<uint8_t> &bytes)
        {
            poke(VIC::kRegFontLo, 0);
            poke(VIC::kRegFontHi, uint8_t(set * 16));
            for (uint8_t b : bytes) poke(VIC::kRegFontData, b);
        };
        struct Geo { int cx, cy, cw, ch; };
        const Geo geos[] = {
            {20, 7, 40, 10},      // the big dialog: bands 2-5, its rows straddling band edges
            {0, 0, 80, 1},        // a whole row at the top: an empty first run
            {0, 2, 1, 1},         // one cell, column 0, a band's last row
            {79, 3, 1, 3},        // column 79, a whole band's rows
            {1, 0, 78, 3},        // a band all but its edge columns
            {10, 4, 64, 2},       // the lower two rows of band 1
            {33, 5, 13, 1},       // one row, mid-band
            {0, 1, 7, 9},         // the left edge, down to band 3's top row
            {5, 24, 10, 1},       // the 1-row last band
            {0, 22, 80, 3},       // to the bottom right corner, full width
            {3, 22, 77, 3},       // to the right edge, into the last band
        };
        long checked = 0;
        for (const Geo &g : geos)
            for (int band = 0; band < 9; ++band)
            {
                SCOPED_TRACE("dialog " + std::to_string(g.cw) + "x" + std::to_string(g.ch) + " at " +
                             std::to_string(g.cx) + "," + std::to_string(g.cy) + ", band " + std::to_string(band));
                runToIdle();
                const std::vector<uint8_t> src = readSetsKeep(band, 1);
                std::vector<uint8_t> poison(src.size());
                for (size_t i = 0; i < src.size(); ++i) poison[i] = uint8_t(src[i] ^ 0xA5);
                writeSet(kSpare, poison);
                poke(0x0492, uint8_t(g.cx));
                poke(0x0493, uint8_t(g.cy));
                poke(0x0494, uint8_t(g.cw));
                poke(0x0495, uint8_t(g.ch));
                poke(uint16_t(kDlgSpare + band), kSpare);
                std::vector<uint8_t> ram0;
                for (uint32_t a = 0x0490; a < 0x0800; ++a) ram0.push_back(peek(uint16_t(a)));
                const uint64_t cycles = callAX(copyBand, 0, uint8_t(band));

                const std::vector<uint8_t> got = readSetsKeep(kSpare, 1);
                EXPECT_EQ(readSetsKeep(band, 1), src) << "the source set changed";
                EXPECT_EQ(peek(uint16_t(BAND_SET + band)), band) << "BAND_SET changed";
                const int glyphs = band == 8 ? 80 : 240;
                long missed = 0, overcopied = 0, copied = 0;
                for (int gl = 0; gl < 256; ++gl)
                {
                    const int cy = 3 * band + gl / 80, cx = gl % 80;
                    const bool outside = gl < glyphs &&
                        !(cx >= g.cx && cx < g.cx + g.cw && cy >= g.cy && cy < g.cy + g.ch);
                    copied += outside;
                    for (int r = 0; r < 16; ++r)
                    {
                        const size_t i = size_t(gl) * 16 + size_t(r);
                        if (outside) missed += got[i] != src[i];
                        else overcopied += got[i] != poison[i];
                    }
                }
                EXPECT_EQ(missed, 0) << "bytes of glyphs outside the dialog not copied";
                EXPECT_EQ(overcopied, 0) << "bytes under the dialog, past the band or in the tail written";
                long stray = 0;
                for (uint32_t a = 0x0490; a < 0x0800; ++a)
                    if (!mayChange(uint16_t(a))) stray += peek(uint16_t(a)) != ram0[a - 0x0490];
                EXPECT_EQ(stray, 0) << "state-page bytes outside DLG_BUF and the copy's counters written";
                ++checked;

                // A band the dialog does not touch is copied whole: the bounce's rate a byte.
                if (band == 0 && g.cy >= 3)
                {
                    EXPECT_EQ(copied, 240);
                    const double perByte = double(cycles) / (240.0 * 16.0);
                    std::printf("[ MEASURE ] whole-band copy (3,840 bytes): %llu cycles = %.2f cycles a byte\n",
                                static_cast<unsigned long long>(cycles), perByte);
                    EXPECT_LT(perByte, 20.0) << "the bounce is not unrolled (the indexed loops are 27 a byte)";
                }
            }
        EXPECT_EQ(checked, long(std::size(geos)) * 9);
    }

    // Criterion 6: nothing of the screen is saved in user RAM.
    TEST_F(DialogTest, UserRamIsUntouchedWhileTheDialogIsOpenAndAfterItCloses)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        runToIdle();
        // A pattern in every byte but the loaded font's, which the menu layout measures with.
        const std::vector<uint8_t> &fnt = font_.raw;
        auto pattern = [&fnt](uint32_t a) {
            return a >= 0x7000 && a < 0x7000 + fnt.size() ? fnt[a - 0x7000] : uint8_t(((a * 7) ^ (a >> 8)) | 0x01);
        };
        for (uint32_t a = 0x0800; a <= 0x87FF; ++a) poke(uint16_t(a), pattern(a));
        auto check = [&](const char *when)
        {
            long changed = 0;
            for (uint32_t a = 0x0800; a <= 0x87FF; ++a) changed += peek(uint16_t(a)) != pattern(a);
            EXPECT_EQ(changed, 0) << "user RAM bytes changed " << when;
        };
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        check("while the dialog is open");
        ASSERT_NO_FATAL_FAILURE(clickOk());
        EXPECT_EQ(peek(DLG_OPEN), 0) << "OK did not close it";
        check("after it closed");
    }

    // Criteria 7 and 8: no frame shows part of the dialog. Every frame from the click (and,
    // for 8 starting points in the frame, from the call) to the first frame showing it: the
    // touched bands are all on their own sets or all on their copies, on the copies only
    // once those hold their final bytes, and the colours under it agree with the bands.
    TEST_F(DialogTest, NoFrameShowsAPartlyDrawnDialog)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        const std::vector<int> bands = touched();
        const std::vector<uint8_t> coloursBefore = colours(cx_, cy_, cw_, ch_);
        std::vector<uint8_t> coloursAfter;
        for (int y = cy_; y < cy_ + ch_; ++y)
            for (int x = cx_; x < cx_ + cw_; ++x) coloursAfter.push_back(wantColour(x, y));

        struct Rec { std::vector<int> sets; size_t nbands; std::vector<uint8_t> spare, cols; };
        std::vector<Rec> recs;
        auto record = [&]
        {
            Rec r;
            const auto &fb = box_.getVideoChip()->frameBands();
            r.nbands = fb.size();
            for (size_t k = 0; k < fb.size(); ++k) r.sets.push_back(fb[k].state.font_set);
            r.spare = readSetsKeep(kSpareFirst, int(bands.size()));
            r.cols = colours(cx_, cy_, cw_, ch_);
            recs.push_back(std::move(r));
        };
        // recs[i] (i >= 1): frame i's bands, and the state at its end, which is frame i+1's start.
        auto judge = [&](const std::string &run)
        {
            SCOPED_TRACE(run);
            const std::vector<uint8_t> finalSpare = readSetsKeep(kSpareFirst, int(bands.size()));
            int whole = -1;
            for (size_t i = 1; i < recs.size(); ++i)
            {
                const Rec &r = recs[i], &start = recs[i - 1];
                ASSERT_EQ(r.nbands, 9u) << "frame " << i;
                int onCopy = 0;
                for (size_t k = 0; k < bands.size(); ++k)
                    onCopy += r.sets[size_t(bands[k])] == kSpareFirst + int(k);
                ASSERT_TRUE(onCopy == 0 || onCopy == int(bands.size()))
                    << "frame " << i << ": " << onCopy << " of " << bands.size() << " bands switched";
                if (onCopy)
                {
                    ASSERT_EQ(start.spare, finalSpare) << "frame " << i << " shows copies not final at its start";
                    ASSERT_EQ(r.spare, finalSpare) << "frame " << i << ": the copies changed while shown";
                    ASSERT_EQ(start.cols, coloursAfter) << "frame " << i << " shows the copies in the old colours";
                    if (whole < 0) whole = int(i);
                }
                else
                    ASSERT_EQ(start.cols, coloursBefore) << "frame " << i << " shows dialog colours over the old pixels";
            }
            EXPECT_GE(whole, 1) << "no frame showed the dialog";
            std::printf("[ MEASURE ] partial-frame check, %s: %zu frames, every one whole or untouched; "
                        "the first showing the dialog is frame %d\n", run.c_str(), recs.size() - 1, whole);
        };

        // From the click on File > Dialog.
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        moveTo(file_.left + 16, file_.top + 16 + 8);
        recs.clear();
        record();
        onFrame_ = record;
        box_.getMouse()->setButtons(Mouse::kButtonLeft);
        ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
        box_.getMouse()->setButtons(0);
        runFrames(2);
        onFrame_ = nullptr;
        ASSERT_NO_FATAL_FAILURE(judge("from the click"));
        ASSERT_NO_FATAL_FAILURE(clickOk());
        ASSERT_EQ(peek(DLG_OPEN), 0);

        // From 8 starting points in the frame.
        for (int k = 0; k < 8; ++k)
        {
            recs.clear();
            runToIdle();
            record();
            onFrame_ = record;
            callAtPhase(labels_.at("GUI_DLG_OPEN"), big() & 0xFF, big() >> 8, phase(k));
            runFrames(2);
            onFrame_ = nullptr;
            ASSERT_NO_FATAL_FAILURE(judge("phase " + std::to_string(k)));
            callAtPhase(labels_.at("GUI_DLG_CLOSE"), 0, 0, phase(k));
            ASSERT_EQ(peek(DLG_OPEN), 0);
        }
    }

    // Criterion 9: closing puts back every pixel and colour that was under the dialog,
    // non-uniform ones included; a close that repaints from the pattern does not.
    TEST_F(DialogTest, CloseRestoresNonUniformPixelsAndColoursAndARepaintDoesNot)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        const std::vector<uint8_t> before = planes();
        callAX(labels_.at("GUI_DLG_OPEN"), big() & 0xFF, big() >> 8);
        ASSERT_NE(peek(DLG_OPEN), 0);
        ASSERT_NE(planes(), before) << "the dialog changed nothing on screen";
        callAX(labels_.at("GUI_DLG_CLOSE"), 0, 0);
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(planes(), before) << "font bytes or colours under the dialog not restored";

        // The control: open it again, then close by repainting its cells from the desktop
        // pattern and DESK_ATTR. The same comparison must fail.
        callAX(labels_.at("GUI_DLG_OPEN"), big() & 0xFF, big() >> 8);
        ASSERT_NE(peek(DLG_OPEN), 0);
        runToIdle();
        for (int b = 0; b < 9; ++b) poke(uint16_t(BAND_SET + b), peek(uint16_t(DLG_PREV + b)));
        poke(DLG_OPEN, 0);
        auto rc = [&] { poke(RC_X, uint8_t(cx_)); poke(RC_X + 1, uint8_t(cy_)); poke(RC_X + 2, uint8_t(cw_)); poke(RC_X + 3, uint8_t(ch_)); };
        rc();
        callAX(labels_.at("GUI_RECT_PIXELS"), 1, 0);
        rc();
        callAX(labels_.at("GUI_RECT_COLOURS"), kDeskAttr, 0);
        const std::vector<uint8_t> repainted = planes();
        long differ = 0;
        for (size_t i = 0; i < repainted.size(); ++i) differ += repainted[i] != before[i];
        std::printf("[ CONTROL ] repaint-from-pattern close: %ld plane bytes differ from before the open, "
                    "so the restore check %s\n", differ, repainted == before ? "PASSES (the control is broken)" : "FAILS, as it must");
        EXPECT_NE(repainted, before) << "the control close passed the restore check";
    }

    // Criterion 10: the dialog is modal; OK closes it and the menus work again.
    TEST_F(DialogTest, TheDialogIsModalAndOkReturnsToTheMenuBar)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        const std::vector<uint8_t> closed = planes();
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        const uint8_t count = peek(TEST_COUNT);
        auto snapshot = [&]
        {
            std::vector<uint8_t> s = readFont(16);
            for (int cy = 0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx) s.push_back(uint8_t(colour(cx, cy)));
            for (int b = 0; b < 16; ++b) s.push_back(peek(uint16_t(BAND_SET + b)));
            return s;
        };
        const std::vector<uint8_t> open = snapshot();
        struct P { int x, y; const char *what; };
        for (const P p : {P{titleX(0), 8, "the File title"}, P{titleX(1), 8, "the Edit title"},
                          P{500, 350, "the desktop"}, P{cx_ * 8 + 40, cy_ * 16 + 8, "the dialog's title"},
                          P{okX() - 40, okY(), "left of OK"}, P{okX(), okY() + 16, "below OK"},
                          P{file_.left + 16, file_.top + 8, "where File's Test item would be"}})
        {
            SCOPED_TRACE(p.what);
            click(p.x, p.y);
            EXPECT_EQ(peek(MENU_OPEN), 0) << "a menu dropped";
            EXPECT_NE(peek(DLG_OPEN), 0) << "the dialog closed";
            EXPECT_EQ(peek(TEST_COUNT), count);
            EXPECT_EQ(snapshot(), open) << "font RAM, colours or BAND_SET changed";
            EXPECT_EQ(bank(), 2);
        }
        ASSERT_NO_FATAL_FAILURE(clickOk());
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(planes(), closed);
        click(titleX(0), 8);
        EXPECT_NE(peek(MENU_OPEN), 0) << "File did not drop after the dialog closed";
    }

    // ---- slice 3, second half: Cancel, the result, keys, refusals, the close ----------

    // Criteria 2 and 3: OK returns OK, Cancel returns Cancel, and each close puts every
    // font byte and colour under the dialog back; repeated open/cancel/reopen leaves the
    // screen and BAND_SET as they were.
    TEST_F(DialogTest, OkReturnsOkAndCancelReturnsCancelAndEachCloseRestoresTheScreen)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        click(titleX(0), 8);
        click(titleX(0), 8);
        ASSERT_EQ(peek(MENU_OPEN), 0);
        runToIdle();
        const std::vector<uint8_t> before = planes();
        const std::vector<uint8_t> under = colours(cx_, cy_, cw_, ch_);
        ASSERT_EQ(peek(DLG_RESULT), 0);

        auto restored = [&](const char *what)
        {
            EXPECT_EQ(peek(DLG_OPEN), 0) << what << " did not close it";
            EXPECT_EQ(planes(), before) << what << ": font bytes or colours not restored";
            EXPECT_EQ(colours(cx_, cy_, cw_, ch_), under) << what;
            for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b) << what << " band " << b;
        };

        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        ASSERT_NO_FATAL_FAILURE(clickOk());
        EXPECT_EQ(peek(DLG_RESULT), kROk);
        restored("OK");

        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        ASSERT_NO_FATAL_FAILURE(clickCancel());
        EXPECT_EQ(peek(DLG_RESULT), kRCancel);
        restored("Cancel");

        // Five rounds of open, cancel, reopen.
        for (int round = 0; round < 5; ++round)
        {
            SCOPED_TRACE("round " + std::to_string(round));
            poke(DLG_RESULT, 0);
            ASSERT_NO_FATAL_FAILURE(openFromMenu());
            ASSERT_NO_FATAL_FAILURE(clickCancel());
            EXPECT_EQ(peek(DLG_RESULT), kRCancel);
            restored("Cancel");
        }
    }

    // Criterion 4: with no host mouse, held keys steer the pointer onto Cancel and Fire
    // presses it.
    TEST_F(DialogTest, WithNoHostMouseHeldKeysAndFireCancelTheDialog)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog(false));
        ASSERT_FALSE(box_.getMouse()->captured());
        const std::vector<uint8_t> before = planes();   // every font set and colour
        auto *pia = box_.getPia();
        auto ptrXv = [&] { return peek(0x02E9) | (peek(0x02EA) << 8); };
        auto hold = [&](uint8_t keys, int frames) { pia->setKeyState(keys); runFrames(frames); pia->setKeyState(0); runFrames(2); };
        pia->setKeyState(Computer::PIA::kKeyLeft | Computer::PIA::kKeyUp);
        runFrames(120);
        pia->setKeyState(0);
        runFrames(2);
        ASSERT_EQ(ptrXv(), 0);
        ASSERT_EQ(ptrY(), 0);
        hold(Computer::PIA::kKeyFire, 3);              // on the File title
        ASSERT_NE(peek(MENU_OPEN), 0) << "Fire on File did not drop it";
        int item = -1;
        for (int k = 0; k < file_.count; ++k)
            if (file_.items[size_t(k)].text == "Dialog") item = k;
        ASSERT_GE(item, 0);
        const int itemTop = file_.top + 16 * item;
        pia->setKeyState(Computer::PIA::kKeyDown);
        for (int i = 0; i < 60 && ptrY() < itemTop + 4; ++i) runFrames(1);
        pia->setKeyState(0);
        runFrames(3);
        ASSERT_GE(ptrY(), itemTop);
        ASSERT_LT(ptrY(), itemTop + 16) << "the pointer overshot the Dialog item";
        hold(Computer::PIA::kKeyFire, 3);
        for (int i = 0; i < 80 && peek(DLG_OPEN) == 0; ++i) runFrames(1);
        ASSERT_NE(peek(DLG_OPEN), 0) << "Fire on Dialog did not open it";
        // Onto Cancel: its cells, 64 pixels wide, one cell row tall.
        const int bx = (cx_ + kCancelCol) * 8, by = cy_ * 16 + 128;
        pia->setKeyState(Computer::PIA::kKeyRight);
        for (int i = 0; i < 400 && ptrXv() < bx + 8; ++i) runFrames(1);
        pia->setKeyState(0);
        runFrames(3);
        pia->setKeyState(Computer::PIA::kKeyDown);
        for (int i = 0; i < 400 && ptrY() < by + 4; ++i) runFrames(1);
        pia->setKeyState(0);
        runFrames(3);
        ASSERT_GE(ptrXv(), bx);
        ASSERT_LT(ptrXv(), bx + 64) << "the pointer is off Cancel";
        ASSERT_GE(ptrY(), by);
        ASSERT_LT(ptrY(), by + 16) << "the pointer is off Cancel";
        ASSERT_NE(peek(DLG_OPEN), 0);
        hold(Computer::PIA::kKeyFire, 3);
        for (int i = 0; i < 40 && peek(DLG_OPEN) != 0; ++i) runFrames(1);
        runFrames(3);
        EXPECT_EQ(peek(DLG_OPEN), 0) << "Fire on Cancel did not close it";
        EXPECT_EQ(peek(DLG_RESULT), kRCancel);
        for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b) << "band " << b;
        // The pointer is a sprite, and the File menu repaints exactly what it covered, so
        // every font byte and colour is as it was before the keyboard pointer moved.
        std::vector<uint8_t> rest;
        for (int y = cy_; y < cy_ + ch_; ++y)
            for (int x = cx_; x < cx_ + cw_; ++x) rest.push_back(uint8_t(restColour(x, y)));
        EXPECT_EQ(colours(cx_, cy_, cw_, ch_), rest);
        EXPECT_EQ(planes(), before) << "font bytes or colours not restored after a keyboard-pointer Cancel";
    }

    // Criterion 5: Return is the default button. The key is read (the buffer is empty)
    // before the result is checked.
    TEST_F(DialogTest, ReturnActsAsOkAndRestoresTheScreen)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        click(titleX(0), 8);
        click(titleX(0), 8);
        runToIdle();
        const std::vector<uint8_t> before = planes();
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        ASSERT_NO_FATAL_FAILURE(sendKey(0x0D));
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_EQ(peek(DLG_OPEN), 0) << "Return did not close the dialog";
        EXPECT_EQ(peek(DLG_RESULT), kROk);
        EXPECT_EQ(planes(), before);
        for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b) << "band " << b;
    }

    // Criterion 6: a lone ESC neither closes the dialog nor sets a result.
    TEST_F(DialogTest, ALoneEscDoesNotCloseTheDialogOrSetAResult)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        const std::vector<int> bands = touched();
        for (int i = 0; i < 2; ++i)
        {
            SCOPED_TRACE("ESC " + std::to_string(i + 1));
            ASSERT_NO_FATAL_FAILURE(sendKey(0x1B));
            EXPECT_NE(peek(DLG_OPEN), 0) << "ESC closed the dialog";
            EXPECT_EQ(peek(0x049A), 0) << "ESC set a result in the loop";
            EXPECT_EQ(peek(DLG_RESULT), 0) << "ESC set a result";
            for (size_t k = 0; k < bands.size(); ++k)
                EXPECT_EQ(peek(uint16_t(BAND_SET + bands[k])), kSpareFirst + int(k)) << "band " << bands[k];
        }
        ASSERT_NO_FATAL_FAILURE(clickOk());
        EXPECT_EQ(peek(DLG_OPEN), 0);
    }

    // Criteria 7 and 8: a table whose cells would touch 8 bands is refused (as too tall: the
    // row limits keep every dialog to 7), with every font set and BAND_SET as they were; a
    // 7-band table opens; the menu bar still runs after.
    TEST_F(DialogTest, ADialogTouchingMoreThanSevenBandsIsRefusedAndTheMenusStillRun)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        // `rows` rows from row 2, the last row of its band.
        auto table = [&](int rows)
        {
            Dialog d{{}, kSetPos, 20, 2};
            for (int k = 0; k < rows - 5; ++k) d.cmds.push_back({kText, "line"});
            d.cmds.push_back({kOk, ""});
            pokeDialog(d);
        };
        auto state = [&]
        {
            std::vector<uint8_t> s = readFont(16);
            for (int cy = 0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx)
                {
                    s.push_back(uint8_t(box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy))));
                    s.push_back(uint8_t(colour(cx, cy)));
                }
            for (int b = 0; b < 16; ++b) s.push_back(peek(uint16_t(BAND_SET + b)));
            return s;
        };
        runToIdle();
        const std::vector<uint8_t> before = state();
        auto *cpu = box_.getCpu();

        table(20);                                        // rows 2-21: bands 0-7, eight of them
        callAX(labels_.at("GUI_DLG_OPEN"), kTable & 0xFF, kTable >> 8);
        EXPECT_EQ(cpu->reg.A, kETall) << "GUI_DLG_OPEN's reason code";
        EXPECT_NE(cpu->reg.P & 0x01, 0) << "carry clear on a refusal";
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(state(), before) << "a refused dialog changed fonts, planes or BAND_SET";

        callAX(labels_.at("GUI_DIALOG"), kTable & 0xFF, kTable >> 8);   // returns, no loop
        EXPECT_EQ(cpu->reg.A, kETall);
        EXPECT_NE(cpu->reg.P & 0x01, 0) << "carry clear on a refusal";
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(state(), before);

        click(titleX(0), 8);
        EXPECT_NE(peek(MENU_OPEN), 0) << "File did not drop after the refusal";
        click(titleX(0), 8);
        ASSERT_EQ(peek(MENU_OPEN), 0);
        runToIdle();
        const std::vector<uint8_t> menuClosed = state();

        // The control: seven bands (17 rows, 2-18) is the most that opens.
        table(17);
        callAX(labels_.at("GUI_DLG_OPEN"), kTable & 0xFF, kTable >> 8);
        EXPECT_EQ(cpu->reg.P & 0x01, 0) << "seven bands were refused";
        EXPECT_NE(peek(DLG_OPEN), 0);
        EXPECT_EQ(peek(0x0497), 7);
        callAX(labels_.at("GUI_DLG_CLOSE"), 0, 0);
        EXPECT_EQ(peek(DLG_OPEN), 0);
        // (Sets 9-15 keep the copies once it has opened, so compare what shows: sets 0-8,
        // the planes and BAND_SET.)
        const std::vector<uint8_t> after = state();
        EXPECT_TRUE(std::equal(after.begin(), after.begin() + 9 * 4096, menuClosed.begin()));
        EXPECT_TRUE(std::equal(after.begin() + 16 * 4096, after.end(), menuClosed.begin() + 16 * 4096));
    }

    // Criterion 9: a second dialog while one is open is refused with nothing opened or
    // saved; closing the first still restores every pixel and colour.
    TEST_F(DialogTest, ASecondDialogWhileOneIsOpenIsRefusedAndTheFirstStillRestores)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        click(titleX(0), 8);
        click(titleX(0), 8);
        runToIdle();
        const std::vector<uint8_t> before = planes();
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        auto snapshot = [&]
        {
            std::vector<uint8_t> s = readFont(16);
            for (int cy = 0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx) s.push_back(uint8_t(colour(cx, cy)));
            for (int b = 0; b < 16; ++b) s.push_back(peek(uint16_t(BAND_SET + b)));
            for (uint16_t a = 0x0490; a <= 0x04D6; ++a) s.push_back(peek(a));
            for (uint16_t a = 0x0045; a <= 0x005A; ++a) s.push_back(peek(a));   // MENU_PTR and kin
            return s;
        };
        const std::vector<uint8_t> open = snapshot();
        auto *cpu = box_.getCpu();
        // A call made from the dialog's own loop.
        auto callInLoop = [&](uint16_t addr, uint8_t a, uint8_t x)
        {
            ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
            const uint16_t ret = uint16_t(dlgIdle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = addr;
            cpu->reg.A = a;
            cpu->reg.X = x;
            for (long n = 0; cpu->reg.PC != dlgIdle_; ++n)
            {
                ASSERT_LT(n, 20'000'000L) << "call never returned";
                tick();
            }
        };
        // A different table: a small one in RAM.
        pokeDialog({{{kText, "Second"}, {kOk, ""}}, kSetPos, 1, 2});
        ASSERT_NO_FATAL_FAILURE(callInLoop(labels_.at("GUI_DLG_OPEN"), kTable & 0xFF, kTable >> 8));
        EXPECT_EQ(cpu->reg.A, kEOpen);
        EXPECT_NE(cpu->reg.P & 0x01, 0);
        EXPECT_EQ(snapshot(), open) << "the second open changed state, fonts, colours or BAND_SET";
        ASSERT_NO_FATAL_FAILURE(callInLoop(labels_.at("GUI_DIALOG"), kTable & 0xFF, kTable >> 8));
        EXPECT_EQ(cpu->reg.A, kEOpen);
        EXPECT_NE(cpu->reg.P & 0x01, 0);
        EXPECT_EQ(snapshot(), open) << "a nested GUI_DIALOG changed state";
        ASSERT_NO_FATAL_FAILURE(clickOk());
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(peek(DLG_RESULT), kROk);
        EXPECT_EQ(planes(), before) << "closing the first dialog did not restore every pixel and colour";
        for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b) << "band " << b;
    }

#ifdef MFC_QT_PAINT
    // Bead wfc criterion 3: the Qt renderer paints a banded frame's pixels (frameBands)
    // with that frame's colours (the endFrame snapshot), so opening and closing the
    // dialog never paints one state's pixels in the other's colours. The host paints at
    // arbitrary moments, so this paints the widget many times through every frame of an
    // open and of a close and requires each painted dialog rectangle to be exactly the
    // whole closed screen or exactly the whole open one.
    TEST_F(DialogTest, NoPaintedFramePairsPixelsFromOneStateWithColoursFromTheOther)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        static int argc = 1;
        static char name[] = "gui_desk_tests";
        static char *argv[] = {name, nullptr};
        qputenv("QT_QPA_PLATFORM", "offscreen");
        static QApplication qapp(argc, argv);
        DisplayWidget widget(box_.getVideoChip(), box_.getMemory());

        auto shot = [&]
        {
            return widget.grab().toImage().copy(cx_ * 8, cy_ * 16, cw_ * 8, ch_ * 16);
        };
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        runFrames(3);
        ASSERT_TRUE(box_.getVideoChip()->drawInBands());
        const QImage closed = shot();
        const int closedCol = colour(cx_ + 1, cy_ + 1);
        callAtPhase(labels_.at("GUI_DLG_OPEN"), big() & 0xFF, big() >> 8, phase(0));
        runFrames(3);
        const QImage open = shot();
        ASSERT_NE(closed, open) << "the dialog changed nothing in its rectangle";
        callAtPhase(labels_.at("GUI_DLG_CLOSE"), 0, 0, phase(0));
        runFrames(3);
        ASSERT_EQ(shot(), closed) << "closing did not restore the closed picture";

        // Paint the widget from each frame's boundary every 3000 cycles across the frame
        // while `drive` runs, and require each painted rectangle to be exactly `before`
        // or exactly `after`.
        struct Tally { int paints = 0, before = 0, after = 0, mixed = 0; };
        auto paintThrough = [&](const std::string &what, const QImage &before, const QImage &after,
                                Tally &t, const std::function<void()> &drive)
        {
            uint64_t boundary = 0;
            int step = 0, mixed = 0;
            std::string firstMixed;
            onTick_ = [&]
            {
                const uint64_t b = nextJiffy_ - kCyclesPerFrame;
                if (b != boundary) { boundary = b; step = 0; }
                if (step > 22 || box_.getCpu()->getCycles() < boundary + uint64_t(step) * 3000) return;
                ++step;
                const QImage img = shot();
                ++t.paints;
                if (img == before) ++t.before;
                else if (img == after) ++t.after;
                else
                {
                    ++t.mixed;
                    ++mixed;
                    if (firstMixed.empty())
                    {
                        auto diff = [&](const QImage &o)
                        {
                            int n = 0;
                            for (int y = 0; y < img.height(); ++y)
                                for (int x = 0; x < img.width(); ++x) n += img.pixel(x, y) != o.pixel(x, y);
                            return n;
                        };
                        auto *vic = box_.getVideoChip();
                        firstMixed = "frame " + std::to_string(frames_) + " step " + std::to_string(step)
                                   + ", differs from before in " + std::to_string(diff(before))
                                   + " px, from after in " + std::to_string(diff(after)) + " px"
                                   + "; band 2 set " + std::to_string(vic->frameBands()[2].state.font_set)
                                   + ", snapshot colour " + std::to_string(vic->getFrameColorAt(cx_ + 1, cy_ + 1))
                                   + ", live colour " + std::to_string(vic->getColorAt(cx_ + 1, cy_ + 1))
                                   + ", closed colour " + std::to_string(closedCol);
                    }
                }
            };
            drive();
            onTick_ = nullptr;
            EXPECT_EQ(mixed, 0) << what << ": a painted frame mixed the two states (" << firstMixed << ")";
        };

        // File > Dialog, then OK, with the host mouse. A first pass finds the pictures:
        // the pointer is on the Dialog item (outside the rectangle) while the dialog
        // opens, and on OK (inside it) while it closes.
        int item = -1;
        for (int k = 0; k < file_.count; ++k)
            if (file_.items[size_t(k)].text == "Dialog") item = k;
        ASSERT_GE(item, 0);
        const int itemX = file_.left + 16, itemY = file_.top + 16 * item + 8;
        auto dropFile = [&]
        {
            click(titleX(0), 8);
            ASSERT_NE(peek(MENU_OPEN), 0) << "File did not drop";
            moveTo(itemX, itemY);
        };
        auto chooseDialog = [&]
        {
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            runFrames(3);
            box_.getMouse()->setButtons(0);
            ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
            runFrames(3);
            ASSERT_NE(peek(DLG_OPEN), 0);
        };
        auto pressOk = [&]
        {
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            runFrames(3);
            box_.getMouse()->setButtons(0);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
            ASSERT_EQ(peek(DLG_OPEN), 0);
        };
        ASSERT_NO_FATAL_FAILURE(dropFile());
        const QImage menuClosed = shot();
        ASSERT_NO_FATAL_FAILURE(chooseDialog());
        const QImage menuOpen = shot();
        moveTo(okX(), okY());
        const QImage okOpen = shot();
        ASSERT_NO_FATAL_FAILURE(pressOk());
        const QImage okClosed = shot();
        ASSERT_NE(menuClosed, menuOpen);
        ASSERT_NE(okOpen, okClosed);

        Tally menuOpens, okCloses;
        ASSERT_NO_FATAL_FAILURE(dropFile());
        paintThrough("File > Dialog", menuClosed, menuOpen, menuOpens, [&] { chooseDialog(); });
        moveTo(okX(), okY());
        paintThrough("OK", okOpen, okClosed, okCloses, [&] { pressOk(); });
        EXPECT_GT(menuOpens.before, 0);
        EXPECT_GT(menuOpens.after, 0);
        EXPECT_GT(okCloses.before, 0);
        EXPECT_GT(okCloses.after, 0);
        std::printf("[ MEASURE ] File > Dialog then OK: %d paints, %d whole before, %d whole after, %d mixed\n",
                    menuOpens.paints + okCloses.paints, menuOpens.before + okCloses.before,
                    menuOpens.after + okCloses.after, menuOpens.mixed + okCloses.mixed);

        // The same open and close injected from 8 starting points in the frame, with the
        // pointer left on OK: the pictures again, taken where it now is.
        const QImage closedHere = shot();
        callAtPhase(labels_.at("GUI_DLG_OPEN"), big() & 0xFF, big() >> 8, phase(0));
        runFrames(3);
        const QImage openHere = shot();
        callAtPhase(labels_.at("GUI_DLG_CLOSE"), 0, 0, phase(0));
        runFrames(3);
        ASSERT_EQ(shot(), closedHere);
        Tally opens, closes;
        for (int k = 0; k < 8; ++k)
        {
            paintThrough("open, phase " + std::to_string(k), closedHere, openHere, opens, [&]
            {
                callAtPhase(labels_.at("GUI_DLG_OPEN"), big() & 0xFF, big() >> 8, phase(k));
                runFrames(3);
            });
            paintThrough("close, phase " + std::to_string(k), openHere, closedHere, closes, [&]
            {
                callAtPhase(labels_.at("GUI_DLG_CLOSE"), 0, 0, phase(k));
                runFrames(3);
            });
        }
        EXPECT_GT(opens.before, 0);
        EXPECT_GT(opens.after, 0);
        EXPECT_GT(closes.before, 0);
        EXPECT_GT(closes.after, 0);
        std::printf("[ MEASURE ] painted frames over 8 open and 8 close phases: %d paints, "
                    "%d whole before, %d whole after, %d mixed\n",
                    opens.paints + closes.paints, opens.before + closes.before,
                    opens.after + closes.after, opens.mixed + closes.mixed);
    }
#endif

    // Criterion 10: the partial-frame check covers closing. From the dialog open, every
    // frame across a close shows the copies and the dialog's colours, or the restored
    // bands and the old colours, never a mixture. Closed through OK and through Cancel,
    // each by a click and by a press on it from 8 starting points in the frame.
    TEST_F(DialogTest, NoFrameShowsAPartlyRestoredScreenWhenTheDialogCloses)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        const std::vector<int> bands = touched();
        const std::vector<uint8_t> coloursBefore = colours(cx_, cy_, cw_, ch_);
        std::vector<uint8_t> coloursDialog;
        for (int y = cy_; y < cy_ + ch_; ++y)
            for (int x = cx_; x < cx_ + cw_; ++x) coloursDialog.push_back(wantColour(x, y));

        struct Rec { std::vector<int> sets; size_t nbands; std::vector<uint8_t> spare, cols; };
        std::vector<Rec> recs;
        auto record = [&]
        {
            Rec r;
            const auto &fb = box_.getVideoChip()->frameBands();
            r.nbands = fb.size();
            for (size_t k = 0; k < fb.size(); ++k) r.sets.push_back(fb[k].state.font_set);
            r.spare = readSetsKeep(kSpareFirst, int(bands.size()));
            r.cols = colours(cx_, cy_, cw_, ch_);
            recs.push_back(std::move(r));
        };
        // recs[i] (i >= 1): frame i's bands, and at its end the state frame i+1 starts with.
        auto judge = [&](const std::string &run)
        {
            SCOPED_TRACE(run);
            bool restored = false;
            for (size_t i = 1; i < recs.size(); ++i)
            {
                const Rec &r = recs[i], &start = recs[i - 1];
                ASSERT_EQ(r.nbands, 9u) << "frame " << i;
                int onCopy = 0;
                for (size_t k = 0; k < bands.size(); ++k)
                    onCopy += r.sets[size_t(bands[k])] == kSpareFirst + int(k);
                ASSERT_TRUE(onCopy == 0 || onCopy == int(bands.size()))
                    << "frame " << i << ": " << onCopy << " of " << bands.size() << " bands still on the copies";
                if (onCopy)
                {
                    ASSERT_FALSE(restored) << "frame " << i << " shows the dialog again after it closed";
                    ASSERT_EQ(start.cols, coloursDialog) << "frame " << i << " shows the copies in restored colours";
                }
                else
                {
                    restored = true;
                    ASSERT_EQ(start.cols, coloursBefore) << "frame " << i << " shows restored pixels in the dialog's colours";
                }
            }
            EXPECT_TRUE(restored) << "no frame showed the closed screen";
            std::printf("[ MEASURE ] close partial-frame check, %s: %zu frames, every one whole\n", run.c_str(), recs.size() - 1);
        };

        for (int button = 0; button < 2; ++button)
        {
            ASSERT_NO_FATAL_FAILURE(openFromMenu());
            runFrames(2);
            const int x = button == 0 ? okX() : cancelX();
            moveTo(x, okY());
            recs.clear();
            record();
            onFrame_ = record;
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            box_.getMouse()->setButtons(0);
            runFrames(3);
            onFrame_ = nullptr;
            ASSERT_EQ(peek(DLG_RESULT), button == 0 ? kROk : kRCancel);
            ASSERT_NO_FATAL_FAILURE(judge(button == 0 ? "close through OK" : "close through Cancel"));
        }

        // A click's close always starts just after the loop's frame wait, at one point in
        // the frame. To start it from 8 points, a press on the button is flagged (EVT_X/Y
        // and EVT_PRESS, as the last band's IRQ records one) `phase` cycles into a frame,
        // and the dialog loop is entered there from the main line, as GUI_DIALOG enters
        // it: GUI_DLG_CLICK takes the press, and the loop closes through GUI_DLG_CLOSE
        // and returns. The dialog's own loop, interrupted, then sees DLG_DONE and returns
        // the result to GUI_DEMO_DIALOG.
        auto *cpu = box_.getCpu();
        const uint16_t evtFlags = 0x0430, evtX = 0x0432, evtY = 0x0434;
        for (int button = 0; button < 2; ++button)
            for (int k = 0; k < 8; ++k)
            {
                const std::string run = std::string(button == 0 ? "OK" : "Cancel") + " at phase " + std::to_string(k);
                SCOPED_TRACE(run);
                poke(DLG_RESULT, 0);
                ASSERT_NO_FATAL_FAILURE(openFromMenu());
                runFrames(2);
                recs.clear();
                record();
                onFrame_ = record;
                uint64_t start = nextJiffy_ - kCyclesPerFrame + phase(k);
                if (cpu->getCycles() >= start) start += kCyclesPerFrame;
                for (long n = 0; cpu->getCycles() < start || inIrq_ || (cpu->reg.P & 0x04); ++n)
                {
                    ASSERT_LT(n, 2'000'000L) << "no injection point";
                    tick();
                }
                const auto saved = cpu->reg;
                const int x = button == 0 ? okX() : cancelX();
                poke(evtX, uint8_t(x & 0xFF)); poke(uint16_t(evtX + 1), uint8_t(x >> 8));
                poke(evtY, uint8_t(okY() & 0xFF)); poke(uint16_t(evtY + 1), uint8_t(okY() >> 8));
                poke(evtFlags, uint8_t(peek(evtFlags) | 0x01));
                const uint16_t ret = uint16_t(saved.PC - 1);
                cpu->pushByte(uint8_t(ret >> 8));
                cpu->pushByte(uint8_t(ret & 0xFF));
                cpu->reg.PC = dlgIdle_;
                for (long n = 0; !(cpu->reg.PC == saved.PC && cpu->reg.SP == saved.SP); ++n)
                {
                    ASSERT_LT(n, 20'000'000L) << "the injected dialog loop never returned";
                    tick();
                }
                EXPECT_EQ(peek(DLG_OPEN), 0) << "the press did not close the dialog";
                cpu->reg.A = saved.A;
                cpu->reg.X = saved.X;
                cpu->reg.Y = saved.Y;
                cpu->reg.P = saved.P;
                runFrames(3);
                onFrame_ = nullptr;
                ASSERT_NO_FATAL_FAILURE(runToIdle());
                ASSERT_EQ(peek(DLG_RESULT), button == 0 ? kROk : kRCancel);
                ASSERT_NO_FATAL_FAILURE(judge("close through " + run));
            }
    }

    // Criterion 11: opening a 320x160 dialog (the big one: 40 cells by 10 rows) within 200 ms and closing it within 100 ms,
    // with the nine-band split running, from 8 starting points in the frame.
    TEST_F(DialogTest, OpeningAndClosingTheDemoDialogFitTheirBudgets)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        const std::vector<uint8_t> before = planes();
        const std::vector<int> bands = touched();
        uint64_t openMin = ~0ull, openMax = 0, swMin = ~0ull, swMax = 0, closeMin = ~0ull, closeMax = 0;
        const uint64_t irqs0 = bandIrqs_;
        for (int k = 0; k < 8; ++k)
        {
            SCOPED_TRACE("phase " + std::to_string(k));
            uint64_t sw = 0;
            const uint64_t open = callAtPhase(labels_.at("GUI_DLG_OPEN"), big() & 0xFF, big() >> 8, phase(k), &sw);
            ASSERT_NE(peek(DLG_OPEN), 0);
            int changed = 0;
            for (int b = 0; b < 9; ++b)
                if (peek(uint16_t(BAND_SET + b)) != b)
                {
                    ++changed;
                    EXPECT_NE(std::find(bands.begin(), bands.end(), b), bands.end()) << "band " << b;
                }
            EXPECT_EQ(changed, 4) << "BAND_SET entries switched";
            const uint64_t close = callAtPhase(labels_.at("GUI_DLG_CLOSE"), 0, 0, phase(k));
            ASSERT_EQ(peek(DLG_OPEN), 0);
            EXPECT_EQ(planes(), before);
            std::printf("[ MEASURE ] dialog, phase %d (%llu cycles into the frame): open %llu cycles "
                        "(band switch at %llu), close %llu\n", k, static_cast<unsigned long long>(phase(k)),
                        static_cast<unsigned long long>(open), static_cast<unsigned long long>(sw),
                        static_cast<unsigned long long>(close));
            openMin = std::min(openMin, open); openMax = std::max(openMax, open);
            swMin = std::min(swMin, sw); swMax = std::max(swMax, sw);
            closeMin = std::min(closeMin, close); closeMax = std::max(closeMax, close);
            EXPECT_LE(open, 800'000u) << "over the 200 ms open budget";
            // bd_6502kern-417: copying only the glyphs outside the dialog, through the unrolled
            // bounce, measures 442,317 to 500,650 cycles; d7c's whole-band copies were 717,308 to
            // 775,642. 520,000 (130 ms) fails if either saving is lost.
            EXPECT_LE(open, 520'000u) << "over the 130 ms the outside-only unrolled copy meets";
            EXPECT_LE(close, 400'000u) << "over the 100 ms close budget";
        }
        EXPECT_GE(bandIrqs_ - irqs0, 9u * 8u) << "the nine-band split was not running";
        std::printf("[ MEASURE ] 320x160 dialog open (4 bands copied), 8 phases: %llu to %llu cycles = "
                    "%.2f to %.2f ms (%.2f to %.2f frames); the band switch at %llu to %llu cycles = %.2f to %.2f ms\n",
                    static_cast<unsigned long long>(openMin), static_cast<unsigned long long>(openMax),
                    openMin / 4000.0, openMax / 4000.0, openMin / double(kCyclesPerFrame), openMax / double(kCyclesPerFrame),
                    static_cast<unsigned long long>(swMin), static_cast<unsigned long long>(swMax),
                    swMin / 4000.0, swMax / 4000.0);
        std::printf("[ MEASURE ] 320x160 dialog close (4 bands), 8 phases: %llu to %llu cycles = "
                    "%.2f to %.2f ms (%.2f to %.2f frames)\n",
                    static_cast<unsigned long long>(closeMin), static_cast<unsigned long long>(closeMax),
                    closeMin / 4000.0, closeMax / 4000.0, closeMin / double(kCyclesPerFrame), closeMax / double(kCyclesPerFrame));
        RecordProperty("dialog_open_cycles_max", std::to_string(openMax));
        RecordProperty("dialog_close_cycles_max", std::to_string(closeMax));
    }

    // ---- a drop-down saves what it covers and puts it back (bd_6502kern-7cg) ----------
    // Ruling 112, option c: on open, the covered cells' glyphs go into a spare font set (the
    // k-th band the menu touches into set 9 + k, at the glyph code they have in their own
    // band) and their colours into that set's tail; no band is switched; on close, both are
    // copied back, so a menu can drop over anything (a window, in slice 4).

    class MenuSaveTest : public DialogTest
    {
    protected:
        struct Cells { int cx, cy, cw, ch; };
        static Cells cellsOf(const Menu &m)
        {
            return {m.left / 8, m.top / 16, m.right / 8 - m.left / 8 + 1, m.bottom / 16 - m.top / 16 + 1};
        }
        static bool inside(const Cells &c, int x, int y)
        {
            return x >= c.cx && x < c.cx + c.cw && y >= c.cy && y < c.cy + c.ch;
        }

        // A pattern that is neither the desktop's grey nor anything a menu draws, and a
        // colour that is none of DESK_ATTR, the bar's, the menu's or its highlight.
        static uint8_t glyphByte(int cx, int cy, int r) { return uint8_t((cx * 53 + cy * 97 + r * 29) ^ 0xA5); }
        static uint8_t cellColour(int cx, int cy)
        {
            uint8_t v = uint8_t(cx * 13 + cy * 41 + 5);
            if (v == kDeskAttr || v == kBarAttr) v ^= 0x21;    // (kMenuAttr = kBarAttr, kMenuHiAttr = kDeskAttr)
            return v;
        }

        // Paint the pattern into cells c (but those `skip` says), through the live sets.
        void paint(const Cells &c, const std::function<bool(int, int)> &skip = nullptr)
        {
            runToIdle();
            for (int y = c.cy; y < c.cy + c.ch; ++y)
                for (int x = c.cx; x < c.cx + c.cw; ++x)
                {
                    if (skip && skip(x, y)) continue;
                    const int set = peek(uint16_t(BAND_SET + y / 3));
                    const uint16_t at = uint16_t(set * 4096 + ((y % 3) * 80 + x) * 16);
                    poke(VIC::kRegFontLo, uint8_t(at & 0xFF));
                    poke(VIC::kRegFontHi, uint8_t(at >> 8));
                    for (int r = 0; r < 16; ++r) poke(VIC::kRegFontData, glyphByte(x, y, r));
                    const uint16_t cell = uint16_t(y * 80 + x);
                    poke(VIC::kRegAddrLo, uint8_t(cell & 0xFF));
                    poke(VIC::kRegAddrHi, uint8_t(cell >> 8));
                    poke(VIC::kRegColor, cellColour(x, y));
                }
        }

        // Every painted cell's 16 glyph bytes (in font sets 0-8, readFont(9)) and colour.
        long paintedWrong(const std::vector<uint8_t> &font9, const Cells &c,
                          const std::function<bool(int, int)> &skip = nullptr)
        {
            long wrong = 0;
            for (int y = c.cy; y < c.cy + c.ch; ++y)
                for (int x = c.cx; x < c.cx + c.cw; ++x)
                {
                    if (skip && skip(x, y)) continue;
                    const size_t at = size_t(y / 3) * 4096 + size_t((y % 3) * 80 + x) * 16;
                    bool bad = colour(x, y) != cellColour(x, y);
                    for (int r = 0; r < 16; ++r) bad |= font9[at + size_t(r)] != glyphByte(x, y, r);
                    if (bad && wrong++ < 4) ADD_FAILURE() << "cell " << x << "," << y << " not as painted";
                }
            return wrong;
        }

        // Criterion 2, with the menu open: each band's covered glyphs in its spare set at the
        // same glyph codes, their colours in the set's tail in row order, BAND_SET untouched.
        void expectSaved(const Cells &c, const std::function<bool(int, int)> &skip = nullptr)
        {
            runToIdle();
            for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b) << "band " << b << " was switched";
            const std::vector<uint8_t> font = readFont(16);
            const int b0 = c.cy / 3;
            long glyphs = 0, colours = 0;
            for (int b = b0; b <= (c.cy + c.ch - 1) / 3; ++b)
            {
                const size_t set = size_t(kSpareFirst + b - b0);
                ASSERT_LE(set, 15u);
                size_t n = 0;
                for (int y = std::max(c.cy, 3 * b); y <= std::min(c.cy + c.ch - 1, 3 * b + 2); ++y)
                    for (int x = c.cx; x < c.cx + c.cw; ++x, ++n)
                    {
                        if (skip && skip(x, y)) continue;
                        const size_t g = size_t((y % 3) * 80 + x);
                        for (int r = 0; r < 16; ++r) glyphs += font[set * 4096 + g * 16 + size_t(r)] != glyphByte(x, y, r);
                        colours += font[set * 4096 + size_t(kTail) + n] != cellColour(x, y);
                    }
            }
            EXPECT_EQ(glyphs, 0) << "covered glyph bytes not in the spare sets";
            EXPECT_EQ(colours, 0) << "covered colours not in the spare sets' tails";
        }
    };

    // Criteria 1, 2 and 3: under every drop-down in MENU_TAB, a non-desktop pattern of pixels
    // and colours is saved in the spare sets while the menu is open (no band switched) and
    // is back byte for byte once a click outside closes it; nothing else of the plane moved.
    TEST_F(MenuSaveTest, EveryDropDownPutsBackThePixelsAndColoursItCovered)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        ASSERT_GE(bar_.count, 2);
        for (int i = 0; i < bar_.count; ++i)
        {
            SCOPED_TRACE("title " + bar_.items[size_t(i)].text);
            const Menu m = dropOf(rom, bar_, i);
            const Cells c = cellsOf(m);
            paint(c);
            const std::vector<uint8_t> before = planes();
            ASSERT_EQ(paintedWrong(readFont(9), c), 0) << "the pattern did not go down";
            click(titleX(i), bar_.top + 8);
            ASSERT_NE(peek(MENU_OPEN), 0) << "the title did not drop its menu";
            EXPECT_TRUE(rectIs(c.cx, c.cy, c.cw, c.ch, kMenuAttr)) << "the menu was not drawn over the pattern";
            ASSERT_NO_FATAL_FAILURE(expectSaved(c));
            click(600, 380);                                   // outside: closes it
            ASSERT_EQ(peek(MENU_OPEN), 0);
            runToIdle();
            EXPECT_EQ(paintedWrong(readFont(9), c), 0) << "covered cells not restored";
            EXPECT_EQ(planes(), before) << "the plane differs after the close";
        }
    }

    // The largest menu: twenty items, the widest 80 cells, so all of rows 1-20 in bands 0-6
    // and all seven spare sets. It opens wherever it is hung from, and its close puts every
    // pixel and colour back. So does a narrow one of twenty items.
    TEST_F(MenuSaveTest, TwentyItemsOpenAndCloseWithEveryPixelAndColourRestored)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        ASSERT_EQ(textCells(std::string(78, 'M')), 80) << "the wide case is not the widest that fits";
        paint(Cells{0, 1, 80, 24});
        const std::vector<uint8_t> before = planes();
        for (const std::string &widest : {std::string(78, 'M'), std::string("Narrow")})
        {
            SCOPED_TRACE(widest);
            std::vector<std::string> items;
            for (int k = 0; k < 20; ++k) items.push_back("Item " + std::to_string(k));
            items[11] = widest;
            const Menu m = placed(pokeMenu(items), 5);
            const Cells c = cellsOf(m);
            ASSERT_EQ(c.cw, textCells(widest));
            ASSERT_EQ(c.ch, 20);
            callAX(labels_.at("GUI_OPEN_MENU"), kTable & 0xFF, kTable >> 8, 5);
            ASSERT_EQ(box_.getCpu()->reg.P & 0x01, 0) << "refused";
            ASSERT_NE(peek(MENU_OPEN), 0);
            EXPECT_TRUE(rectIs(c.cx, 1, c.cw, 20, kMenuAttr));
            expectMenuPixels(m, c.cx, 1, c.cw, 20);
            ASSERT_NO_FATAL_FAILURE(expectSaved(c));
            callAX(labels_.at("GUI_CLOSE_MENU"), 0, 0);
            ASSERT_EQ(peek(MENU_OPEN), 0);
            EXPECT_EQ(paintedWrong(readFont(9), Cells{0, 1, 80, 24}), 0) << "covered cells not restored";
            EXPECT_EQ(planes(), before);
        }
    }

    // ---- refusals (bd_6502kern-3oo): carry set, a reason of its own in A, nothing changed ----

    class MenuRefusalTest : public MenuSaveTest
    {
    protected:
        // The reasons, as docs/gui_os_design.md lists them (Question 3, "Menus").
        static constexpr int kETitles = 0x10, kEBarWide = 0x11, kEDropSize = 0x12, kEItems = 0x13, kEOrient = 0x14;

        // Boot, and put something under the bar and the menus that no draw or save would leave.
        void bootRefusals()
        {
            ASSERT_NO_FATAL_FAILURE(bootDialog());
            scramble();
            // The menus' and the window's scratch, all free while no menu is open, to a value
            // none of them would write: WTMP, MENU_TBL, MENU_CX..MENU_N, RC_*, BAR_I, ITEM_Y,
            // ITEM_K, WIN_W.
            for (int a : {0x043E, 0x043F, 0x0458, 0x0459, 0x045C, 0x045D, 0x045E, 0x045F, 0x0460, 0x0463, 0x0464,
                          0x0465, 0x0466, 0x0467, 0x0468, 0x046A, 0x046B, 0x0470, 0x04F6, 0x04F7})
                poke(uint16_t(a), 0xE7);
            // The whole dialog block, $0490-$04D6, so that a refusal that writes a 0, or a copy
            // of BAND_SET, over what is already there is seen. Two bytes are read with no dialog
            // open: DLG_OPEN stays 0, and DLG_DRAW keeps the clear bit 7 it is tested for.
            for (int a = 0x0490; a <= DLG_RESULT; ++a)
                if (a != DLG_OPEN) poke(uint16_t(a), a == 0x0499 ? 0x67 : 0xE7);
        }

        // Call `entry` with the table at kTable; it must refuse it with exactly `code`. The
        // call runs with interrupts held, as the band handler writes the state page (BAND_IDX,
        // EVT_*); the two snapshots have only the call between them.
        void expectRefused(const char *entry, int code)
        {
            runToIdle();
            auto *cpu = box_.getCpu();
            const std::vector<uint8_t> before = everything();
            cpu->reg.P |= 0x04;
            callAX(labels_.at(entry), kTable & 0xFF, kTable >> 8);
            const int a = cpu->reg.A;
            const bool carry = (cpu->reg.P & 0x01) != 0;
            const std::vector<uint8_t> after = everything();
            cpu->reg.P &= uint8_t(~0x04);
            ASSERT_TRUE(carry) << entry << " took the table";
            EXPECT_EQ(a, code) << "the reason code";
            ASSERT_EQ(after.size(), before.size());
            const auto diff = std::mismatch(after.begin(), after.end(), before.begin());
            EXPECT_TRUE(diff.first == after.end())
                << "a refusal changed " << where(size_t(diff.first - after.begin()));
        }
    };

    // The codes: exported equates with the documented values, each its own, none a dialog's.
    TEST_F(MenuRefusalTest, TheReasonCodesAreDistinctAndNoneIsADialogResult)
    {
        const std::map<std::string, uint16_t> labels = readLabels(GUI_LBL_PATH);
        const std::map<std::string, int> want = {{"MENU_E_TITLES", kETitles}, {"MENU_E_BAR_WIDE", kEBarWide},
                                                 {"MENU_E_DROP_SIZE", kEDropSize}, {"MENU_E_ITEMS", kEItems},
                                                 {"MENU_E_ORIENT", kEOrient}};
        std::vector<int> seen = {kROk, kRCancel};
        for (const auto &w : want)
        {
            ASSERT_TRUE(labels.count(w.first)) << w.first;
            EXPECT_EQ(labels.at(w.first), w.second) << w.first;
            EXPECT_EQ(std::count(seen.begin(), seen.end(), w.second), 0) << w.first << " is not distinct";
            seen.push_back(w.second);
        }
    }

    TEST_F(MenuRefusalTest, ABarOfMoreThanFifteenTitlesIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const std::vector<std::string> titles(16, "A");
        ASSERT_LE(slotCell(titles, 16), 80) << "the width would refuse it too";
        pokeMenu(titles, 0x00);
        ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_MENUBAR", kETitles));
        // Every larger count too, those that are small in their low bits included.
        for (int count : {17, 31, 32, 33, 64, 65, 127})
        {
            SCOPED_TRACE("count " + std::to_string(count));
            poke(kTable, uint8_t(count));
            ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_MENUBAR", kETitles));
        }
    }

    TEST_F(MenuRefusalTest, ABarWhoseTitlesPassTheLastCellIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        std::vector<std::string> titles(8, "MMMMMMMM");
        titles[7] += ".";
        ASSERT_EQ(slotCell(titles, 8), 81);
        pokeMenu(titles, 0x00);
        ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_MENUBAR", kEBarWide));
        // One title too wide by itself: 257 cells, which a byte would read as 1, and one of
        // more characters than a byte counts.
        ASSERT_EQ(textCells(std::string(254, 'M') + "."), 257);
        for (const std::string &title : {std::string(254, 'M') + ".", std::string(300, '.')})
        {
            SCOPED_TRACE(std::to_string(title.size()) + " characters");
            pokeMenu({"File", title}, 0x00);
            ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_MENUBAR", kEBarWide));
        }
    }

    TEST_F(MenuRefusalTest, ADropDownWithNoItemsIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        // What follows the count byte reads as items with empty texts (each pointer is $7D7D,
        // or $7D80 or $807D across the count byte), so nothing but the count can refuse it.
        for (int i = 1; i < 512; ++i) poke(uint16_t(kTable + i), 0x7D);
        for (int a = 0x7D00; a < 0x7E00; ++a) poke(uint16_t(a), 0);
        poke(0x807D, 0);
        poke(kTable, 0x80);
        ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_OPEN_MENU", kEDropSize));
    }

    TEST_F(MenuRefusalTest, ADropDownWiderThanTheScreenIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const std::string just = std::string(78, 'M') + ".";
        ASSERT_EQ(textCells(just), 81);
        for (const std::string &item : {just, std::string(254, 'M') + ".", std::string(300, '.')})
        {
            SCOPED_TRACE(std::to_string(item.size()) + " characters");
            pokeMenu({"One", item, "Three"});
            ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_OPEN_MENU", kEDropSize));
        }
    }

    TEST_F(MenuRefusalTest, ADropDownOfMoreThanTwentyItemsIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        pokeMenu(std::vector<std::string>(21, "Item"));
        ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_OPEN_MENU", kEItems));
        for (int count : {22, 32, 33, 64, 127})
        {
            SCOPED_TRACE("count " + std::to_string(count));
            poke(kTable, uint8_t(0x80 | count));
            ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_OPEN_MENU", kEItems));
        }
    }

    TEST_F(MenuRefusalTest, ATableOfTheWrongOrientationIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        pokeMenu({"File", "Edit"}, 0x80);
        ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_MENUBAR", kEOrient));
        pokeMenu({"One", "Two"}, 0x00);
        ASSERT_NO_FATAL_FAILURE(expectRefused("GUI_OPEN_MENU", kEOrient));
    }

    // A title whose drop-down is refused: the click opens nothing and lights nothing.
    TEST_F(MenuRefusalTest, ATitleWhoseDropDownIsRefusedStaysUnlit)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        pokeMenu(std::vector<std::string>(21, "x"), 0x80, 0, labels_.at("GUI_NOP"), kDrop, kDropStrings);
        pokeMenu({"File", "Edit"}, 0x00, 0x80, kDrop);
        callAX(labels_.at("GUI_MENUBAR"), kTable & 0xFF, kTable >> 8);
        callAX(labels_.at("GUI_BAR_CELLS"), 0, 0);
        const std::vector<uint8_t> before = planes();
        click(titleX(0), 8);
        EXPECT_EQ(peek(MENU_OPEN), 0);
        EXPECT_EQ(peek(BAR_SEL), 0);
        EXPECT_EQ(planes(), before);
    }

    // ---- dialogs from content tables (bd_6502kern-rnt): the layout, the limits, the refusals ----

    class DialogTableTest : public MenuRefusalTest
    {
    protected:
        static Dialog lines(int n, const std::string &widest)
        {
            Dialog d;
            for (int k = 0; k < n; ++k) d.cmds.push_back({kText, k == 0 ? widest : "x"});
            d.cmds.push_back({kOk, ""});
            return d;
        }
        // A string that makes a dialog exactly cw cells wide.
        static std::string wide(int cw) { return std::string(size_t(cw - 4), 'M'); }

        void open()
        {
            callAX(labels_.at("GUI_DLG_OPEN"), kTable & 0xFF, kTable >> 8);
            ASSERT_EQ(box_.getCpu()->reg.P & 0x01, 0) << "refused, code " << int(box_.getCpu()->reg.A);
            ASSERT_NE(peek(DLG_OPEN), 0);
        }
        // d opens where the rules put it, looks as it should, and closes with every pixel and
        // colour back.
        void expectOpens(const Dialog &d, const Layout &l)
        {
            pokeDialog(d);
            const std::vector<uint8_t> before = planes();
            const std::vector<uint8_t> around = colours(0, 0, 80, 25);
            ASSERT_NO_FATAL_FAILURE(open());
            expectRect(l);
            ASSERT_NO_FATAL_FAILURE(expectShown(d, l, around));
            callAX(labels_.at("GUI_DLG_CLOSE"), 0, 0);
            EXPECT_EQ(peek(DLG_OPEN), 0);
            EXPECT_EQ(planes(), before) << "the close did not restore every pixel and colour";
        }
        // The table at kTable is refused by both entries with this code, carry set, nothing
        // changed, and MENU_PTR as it was.
        void expectDialogRefused(int code)
        {
            for (const char *entry : {"GUI_DLG_OPEN", "GUI_DIALOG"})
            {
                SCOPED_TRACE(entry);
                runToIdle();
                poke(0x52, 0xE7);
                poke(0x53, 0x5A);
                ASSERT_NO_FATAL_FAILURE(expectRefused(entry, code));
                EXPECT_EQ(peek(0x52) | (peek(0x53) << 8), 0x5AE7) << "MENU_PTR changed";
            }
        }

        // GUI_DIALOG on the table at kTable, to its loop; press() then clicks at a cell and
        // returns A as GUI_DIALOG returned it, or -1 if the dialog is still open.
        void start()
        {
            runToIdle();
            auto *cpu = box_.getCpu();
            const uint16_t ret = uint16_t(idle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = labels_.at("GUI_DIALOG");
            cpu->reg.A = kTable & 0xFF;
            cpu->reg.X = kTable >> 8;
            ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
        }
        int press(int x, int y)
        {
            moveTo(x, y);
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            auto *cpu = box_.getCpu();
            int result = -1;
            for (const long end = frames_ + 5; frames_ < end && result < 0;)
            {
                tick();
                if (cpu->reg.PC != idle_) continue;
                result = cpu->reg.A;
                EXPECT_EQ(cpu->reg.P & 0x01, 0) << "carry set, though a button closed it";
            }
            box_.getMouse()->setButtons(0);
            runFrames(2);
            return result;
        }
    };

    TEST_F(DialogTableTest, TheHeightIsTheRowsAndTheWidthIsTheWidestPartPlusTwoCellsEachSide)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        const std::string odd = "An odd number of pixels, i.";
        ASSERT_NE(textPx(odd) % 8, 0) << "the case rounds nothing up";
        struct Case { const char *what; Dialog d; int cw, ch; };
        const std::vector<Case> cases = {
            {"the title is widest", {{{kTitle, odd}, {kText, "Short"}, {kOk, ""}}}, (textPx(odd) + 32 + 7) / 8, 6},
            {"a text line is widest", {{{kTitle, "Title"}, {kText, "a"}, {kText, odd + odd}, {kText, "b"}, {kOk, ""}, {kCancel, ""}}},
             (textPx(odd + odd) + 32 + 7) / 8, 8},
            {"two buttons are widest", {{{kTitle, "T"}, {kText, "x"}, {kOk, ""}, {kCancel, ""}}}, 22, 6},
            {"one button is widest", {{{kTitle, "T"}, {kText, "x"}, {kCancel, ""}}}, 12, 6},
            {"no title", {{{kText, odd}, {kText, "x"}, {kOk, ""}}}, (textPx(odd) + 32 + 7) / 8, 7},
            {"a button alone", {{{kOk, ""}}}, 12, 5},
        };
        for (const Case &c : cases)
        {
            SCOPED_TRACE(c.what);
            const Layout l = layoutOf(c.d);
            ASSERT_EQ(l.cw, c.cw);
            ASSERT_EQ(l.ch, c.ch);
            ASSERT_NO_FATAL_FAILURE(expectOpens(c.d, l));
        }
    }

    TEST_F(DialogTableTest, ButtonsSitInOneCentredRowInTableOrderTwoCellsApartAndReturnTheirOwnResult)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        for (bool okFirst : {true, false})
            for (const char *text : {"x", "A line that makes the dialog wider than its buttons"})
            {
                SCOPED_TRACE(std::string(okFirst ? "OK first, " : "Cancel first, ") + text);
                const int first = okFirst ? kOk : kCancel, second = okFirst ? kCancel : kOk;
                const Dialog d{{{kText, text}, {first, ""}, {second, ""}}};
                pokeDialog(d);
                const std::vector<uint8_t> around = colours(0, 0, 80, 25);
                const Layout l = layoutOf(d);
                const int left = l.btn[first - 1], right = l.btn[second - 1], row = l.cy + l.ch - 2;
                ASSERT_EQ(right, left + 8 + 2) << "two cells apart";
                ASSERT_EQ(left - l.cx, (l.cw - 18) / 2) << "centred";
                ASSERT_NO_FATAL_FAILURE(start());
                ASSERT_NO_FATAL_FAILURE(expectShown(d, l, around));
                // The gap's edge pixels, then each button's.
                const int y = row * 16 + 8;
                for (int x : {(left + 8) * 8, (left + 10) * 8 - 1, left * 8 - 1, (right + 8) * 8})
                {
                    EXPECT_EQ(press(x, y), -1) << "a press at " << x << " closed it";
                    ASSERT_NE(peek(DLG_OPEN), 0);
                }
                EXPECT_EQ(press(left * 8, y), first == kOk ? kROk : kRCancel);
                EXPECT_EQ(peek(DLG_OPEN), 0);
                ASSERT_NO_FATAL_FAILURE(start());
                EXPECT_EQ(press((right + 8) * 8 - 1, y), second == kOk ? kROk : kRCancel);
                EXPECT_EQ(peek(DLG_OPEN), 0);
            }
    }

    TEST_F(DialogTableTest, ADialogIsCentredOrPutAtItsCellAndMovedLeftAndUpToEndOnTheScreen)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        Dialog d = lines(2, wide(21));                     // 21 cells by 7 rows
        struct Case { const char *what; int form, col, row, cx, cy; };
        for (const Case &c : {Case{"centred", kDefPos, 3, 4, 29, 9}, Case{"where it is put", kSetPos, 3, 4, 3, 4},
                              Case{"at the origin", kSetPos, 0, 0, 0, 0}, Case{"exactly to the corner", kSetPos, 59, 18, 59, 18},
                              Case{"moved left", kSetPos, 60, 4, 59, 4}, Case{"moved up", kSetPos, 3, 19, 3, 18},
                              Case{"moved both ways", kSetPos, 79, 24, 59, 18}, Case{"from far outside", kSetPos, 255, 255, 59, 18}})
        {
            SCOPED_TRACE(c.what);
            d.form = c.form;
            d.col = c.col;
            d.row = c.row;
            const Layout l = layoutOf(d);
            ASSERT_EQ(l.cw, 21);
            ASSERT_EQ(l.ch, 7);
            ASSERT_EQ(l.cx, c.cx);
            ASSERT_EQ(l.cy, c.cy);
            ASSERT_NO_FATAL_FAILURE(expectOpens(d, l));
        }
    }

    TEST_F(DialogTableTest, TheLargestDialogOfEachWidthOpensAndOneRowMoreIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        struct Size { int cw, rows; };
        for (const Size &z : {Size{40, 17}, Size{60, 12}, Size{80, 9}, Size{41, 12}, Size{61, 9}})
        {
            SCOPED_TRACE(std::to_string(z.cw) + " columns, " + std::to_string(z.rows) + " rows");
            const Dialog over = lines(z.rows + 1 - 5, wide(z.cw));
            ASSERT_EQ(layoutOf(over).cw, z.cw);
            pokeDialog(over);
            ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kETall));
            const Dialog most = lines(z.rows - 5, wide(z.cw));
            const Layout l = layoutOf(most);
            ASSERT_EQ(l.ch, z.rows);
            ASSERT_NO_FATAL_FAILURE(expectOpens(most, l));
        }
    }

    // bd_6502kern-aav: the stated largest full-width dialog, 80x9, at the bottom of the screen
    // (its worst place) writes every colour after its band switch before the frame's blanking
    // lines end, on open and on close, from 8 starting points in the frame; 80x10 at the bottom
    // is refused.
    TEST_F(DialogTableTest, TheLargestFullWidthDialogAtTheBottomWritesItsColoursInTheBlankingLines)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        // With a title and both buttons, the most colour writes its size can have.
        auto full = [](int rows)
        {
            Dialog d{{{kTitle, "Title"}, {kText, wide(80)}}, kSetPos, 0, 25 - rows};
            for (int k = 1; k < rows - 5; ++k) d.cmds.push_back({kText, "x"});
            d.cmds.push_back({kOk, ""});
            d.cmds.push_back({kCancel, ""});
            return d;
        };
        const Dialog most = full(9);
        const Layout l = layoutOf(most);
        ASSERT_EQ(l.cw, 80);
        ASSERT_EQ(l.ch, 9);
        ASSERT_EQ(l.cy + l.ch, 25) << "not at the bottom";

        // The blanking lines of a frame: from the first cycle of line 400 to the frame's end.
        const uint64_t blankStart = (kCyclesPerFrame * VIC::kVisibleLines + VIC::kLinesPerFrame - 1) / VIC::kLinesPerFrame;
        const uint64_t window = kCyclesPerFrame - blankStart;

        // Call `entry` and time each store to the colour port after its first BAND_SET change,
        // from line 400 of the frame the change was made in.
        auto measure = [&](const char *entry, int phaseNo, long wantWrites)
        {
            SCOPED_TRACE(std::string(entry) + " at phase " + std::to_string(phaseNo));
            auto *cpu = box_.getCpu();
            uint8_t bands[9];
            for (int b = 0; b < 9; ++b) bands[b] = peek(uint16_t(BAND_SET + b));
            bool switched = false;
            uint64_t from = 0, last = 0;
            long writes = 0, late = 0;
            int store = -1;             // the PC of a store to the colour port, about to run
            onTick_ = [&]
            {
                if (store >= 0 && cpu->reg.PC == store + 3)
                {
                    ++writes;
                    last = cpu->getCycles() - from;
                    late += last > window;
                }
                for (int b = 0; b < 9 && !switched; ++b)
                    if (peek(uint16_t(BAND_SET + b)) != bands[b])
                    {
                        switched = true;
                        from = nextJiffy_ - kCyclesPerFrame + blankStart;
                        EXPECT_GE(cpu->getCycles(), from) << "switched before the blanking lines";
                    }
                const uint16_t pc = cpu->reg.PC;
                store = switched && peek(pc) == 0x8D
                        && (peek(uint16_t(pc + 1)) | (peek(uint16_t(pc + 2)) << 8)) == VIC::kRegColor ? pc : -1;
            };
            callAtPhase(labels_.at(entry), kTable & 0xFF, kTable >> 8, phase(phaseNo));
            onTick_ = nullptr;
            EXPECT_TRUE(switched) << "no band was switched";
            EXPECT_EQ(writes, wantWrites) << "colour writes after the switch";
            EXPECT_EQ(late, 0) << "colour writes past the blanking lines: the last ends " << last
                               << " cycles after line 400, the window is " << window;
            return last;
        };

        pokeDialog(most);
        const std::vector<uint8_t> before = planes();
        uint64_t openMax = 0, closeMax = 0;
        for (int k = 0; k < 8; ++k)
        {
            // The body, the title row again and the two buttons; then every cell once.
            openMax = std::max(openMax, measure("GUI_DLG_OPEN", k, 80 * 9 + 80 + 2 * 8));
            ASSERT_NE(peek(DLG_OPEN), 0);
            closeMax = std::max(closeMax, measure("GUI_DLG_CLOSE", k, 80 * 9));
            ASSERT_EQ(peek(DLG_OPEN), 0);
            EXPECT_EQ(planes(), before);
        }
        std::printf("[ MEASURE ] 80x9 dialog at the bottom, 8 phases: last colour write after line 400, open %llu, "
                    "close %llu cycles; the blanking lines are %llu cycles\n",
                    static_cast<unsigned long long>(openMax), static_cast<unsigned long long>(closeMax),
                    static_cast<unsigned long long>(window));

        const Dialog over = full(10);
        ASSERT_EQ(layoutOf(over).ch, 10);
        ASSERT_EQ(layoutOf(over).cy + layoutOf(over).ch, 25) << "not at the bottom";
        pokeDialog(over);
        ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kETall));
    }

    TEST_F(DialogTableTest, ADialogWiderThanTheScreenIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        ASSERT_EQ(layoutOf(lines(1, wide(80) + ".")).cw, 81);
        // 81 cells; 259, which a byte would read as 3; more characters than a byte counts.
        for (const std::string &text : {wide(80) + ".", std::string(255, 'M'), std::string(300, '.')})
            for (int op : {kText, kTitle})
            {
                SCOPED_TRACE(std::to_string(text.size()) + " characters, command " + std::to_string(op));
                pokeDialog({{{op, text}, {kOk, ""}}});
                ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kEWide));
            }
    }

    TEST_F(DialogTableTest, AnUnknownCommandIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        for (int op : {3, 10, 12, 19, 0x21, 0x81, 0xFF})
        {
            SCOPED_TRACE("command " + std::to_string(op));
            pokeDialog({{{kText, "Text"}, {kOk, ""}, {op, "x"}, {kCancel, ""}}});
            ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kECommand));
        }
    }

    TEST_F(DialogTableTest, ATableWithNoButtonIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        pokeDialog({{{kTitle, "Title"}, {kText, "Text"}}});
        ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kENoButton));
        pokeDialog({{}});
        ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kENoButton));
    }

    // Commands to the end of the 8-bit offset and past it. Offset 2 holds a 0 (the row byte,
    // which DEF_DB_POS does not read), where a reader that wrapped would find an end and take
    // the table. The same table with a 0 at offset 255, the last it can be at, opens.
    TEST_F(DialogTableTest, ATableWithNoEndByteIsRefusedUntouchedAndDoesNotWrap)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        poke(kTable, kDefPos);
        poke(kTable + 1, 0);
        poke(kTable + 2, 0);
        for (int at = 3; at < 3 + 3 * 100; at += 3)
        {
            poke(uint16_t(kTable + at), kOk);
            poke(uint16_t(kTable + at + 1), 0);
            poke(uint16_t(kTable + at + 2), 0);
        }
        ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kENoEnd));
        poke(kTable + 255, 0);
        ASSERT_NO_FATAL_FAILURE(open());
        expectRect(layoutOf({{{kOk, ""}}}));
        callAX(labels_.at("GUI_DLG_CLOSE"), 0, 0);
        EXPECT_EQ(peek(DLG_OPEN), 0);
    }

    // bd_6502kern-zgb: a table that spans 8 bands (20 rows from row 2) changes nothing; 17 rows from
    // the same row touch 7 bands, all the spare sets, and open and close with all restored.
    TEST_F(DialogTableTest, AnEightBandTableChangesNothingAndASevenBandOneRestoresEverything)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        Dialog d = lines(15, "Eight bands");
        d.form = kSetPos;
        d.col = 20;
        d.row = 2;
        ASSERT_EQ((layoutOf(d).cy + layoutOf(d).ch - 1) / 3 - layoutOf(d).cy / 3 + 1, 8);
        pokeDialog(d);
        ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kETall));

        d = lines(12, "Seven bands");
        d.form = kSetPos;
        d.col = 20;
        d.row = 2;
        const Layout l = layoutOf(d);
        ASSERT_EQ(l.ch, 17);
        ASSERT_EQ(l.cy % 3, 2);
        ASSERT_NO_FATAL_FAILURE(expectOpens(d, l));
        EXPECT_EQ(peek(DLG_NB), 7);
    }

    // The codes: exported equates with the documented values, distinct from each other, from
    // the menus' and from the dialog results. Each refusal's own test asserts its value, from
    // both entries (DLG_E_OPEN: ASecondDialogWhileOneIsOpen...).
    TEST_F(DialogTableTest, TheDialogReasonCodesAreDistinctFromEachOtherTheMenusAndTheResults)
    {
        const std::map<std::string, uint16_t> labels = readLabels(GUI_LBL_PATH);
        const std::map<std::string, int> want = {{"DLG_E_TALL", kETall}, {"DLG_E_NOBUTTON", kENoButton},
                                                 {"DLG_E_COMMAND", kECommand}, {"DLG_E_NOEND", kENoEnd},
                                                 {"DLG_E_WIDE", kEWide}, {"DLG_E_OPEN", kEOpen}};
        std::vector<int> seen = {kROk, kRCancel, kETitles, kEBarWide, kEDropSize, kEItems, kEOrient};
        for (const auto &w : want)
        {
            ASSERT_TRUE(labels.count(w.first)) << w.first;
            EXPECT_EQ(labels.at(w.first), w.second) << w.first;
            EXPECT_EQ(std::count(seen.begin(), seen.end(), w.second), 0) << w.first << " is not distinct";
            seen.push_back(w.second);
        }
    }

    // bd_6502kern-wgh, criterion 14: Return is the default button, and in a dialog with no OK
    // button that is Cancel. (With both, DialogTest.ReturnActsAsOkAndRestoresTheScreen.)
    TEST_F(DialogTableTest, ReturnInACancelOnlyDialogReturnsCancel)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        pokeDialog({{{kText, "Only one way out"}, {kCancel, ""}}});
        runToIdle();
        const std::vector<uint8_t> before = planes();
        ASSERT_NO_FATAL_FAILURE(start());
        runFrames(2);
        ASSERT_NE(peek(DLG_OPEN), 0);
        // No settle frames: the call returns to idle_, and the steps must stop there for A
        // and the carry to be the dialog's.
        ASSERT_NO_FATAL_FAILURE(sendKey(0x0D, 0));
        auto *cpu = box_.getCpu();
        for (const long end = frames_ + 5; frames_ < end && cpu->reg.PC != idle_;) tick();
        ASSERT_EQ(cpu->reg.PC, idle_) << "Return did not close the dialog";
        EXPECT_EQ(cpu->reg.A, kRCancel) << "Return in a dialog with no OK button";
        EXPECT_EQ(cpu->reg.P & 0x01, 0) << "carry set, though Return closed it";
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(planes(), before);
    }

    // Criterion 4: the 160x112 drop and its close, each under 100 ms (400,000 cycles at 4 MHz),
    // with the nine-band split and the jiffy IRQ running, from 8 points in the frame.
    TEST_F(MenuSaveTest, A160By112DropAndCloseFitTheirBudgetsFromEightFramePhases)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        const Menu m = pokeMenu(sevenItems());
        ASSERT_EQ(m.right, 159);
        ASSERT_EQ(m.bottom, 127);
        const Cells c{0, 1, 20, 7};
        paint(c);
        const std::vector<uint8_t> before = planes();
        uint64_t openMin = ~0ull, openMax = 0, closeMin = ~0ull, closeMax = 0;
        const uint64_t irqs0 = bandIrqs_, frames0 = uint64_t(frames_);
        for (int k = 0; k < 8; ++k)
        {
            SCOPED_TRACE("phase " + std::to_string(k));
            const uint64_t open = callAtPhase(labels_.at("GUI_OPEN_MENU"), kTable & 0xFF, kTable >> 8, phase(k));
            ASSERT_NE(peek(MENU_OPEN), 0);
            EXPECT_TRUE(rectIs(0, 1, 20, 7, kMenuAttr));
            const uint64_t close = callAtPhase(labels_.at("GUI_CLOSE_MENU"), 0, 0, phase(k));
            ASSERT_EQ(peek(MENU_OPEN), 0);
            EXPECT_EQ(planes(), before) << "the close did not restore the pattern";
            std::printf("[ MEASURE ] 160x112 menu, phase %d (%llu cycles into the frame): drop %llu cycles, close %llu\n",
                        k, static_cast<unsigned long long>(phase(k)), static_cast<unsigned long long>(open),
                        static_cast<unsigned long long>(close));
            openMin = std::min(openMin, open); openMax = std::max(openMax, open);
            closeMin = std::min(closeMin, close); closeMax = std::max(closeMax, close);
            EXPECT_LE(open, 400'000u) << "drop over the 100 ms budget";
            EXPECT_LE(close, 400'000u) << "close over the 100 ms budget";
        }
        EXPECT_GE(bandIrqs_ - irqs0, 9u * 8u) << "the nine-band split was not running";
        EXPECT_GT(uint64_t(frames_) - frames0, 8u) << "the jiffy/frame events were not running";
        std::printf("[ MEASURE ] 160x112 menu drop (save included), 8 phases: %llu to %llu cycles = %.2f to %.2f ms\n",
                    static_cast<unsigned long long>(openMin), static_cast<unsigned long long>(openMax),
                    openMin / 4000.0, openMax / 4000.0);
        std::printf("[ MEASURE ] 160x112 menu close (restore), 8 phases: %llu to %llu cycles = %.2f to %.2f ms\n",
                    static_cast<unsigned long long>(closeMin), static_cast<unsigned long long>(closeMax),
                    closeMin / 4000.0, closeMax / 4000.0);
        RecordProperty("menu_drop_save_cycles_max", std::to_string(openMax));
        RecordProperty("menu_close_restore_cycles_max", std::to_string(closeMax));
    }

    // Criterion 5: opening and closing a menu writes no byte of user RAM.
    TEST_F(MenuSaveTest, UserRamIsUntouchedByAMenuOpenAndClose)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        runToIdle();
        // A pattern in every byte but the loaded font's, which the menu layout measures with.
        const std::vector<uint8_t> &fnt = font_.raw;
        auto pattern = [&fnt](uint32_t a) {
            return a >= 0x7000 && a < 0x7000 + fnt.size() ? fnt[a - 0x7000] : uint8_t(((a * 11) ^ (a >> 8)) | 0x01);
        };
        for (uint32_t a = 0x0800; a <= 0x87FF; ++a) poke(uint16_t(a), pattern(a));
        auto check = [&](const char *when)
        {
            long changed = 0;
            for (uint32_t a = 0x0800; a <= 0x87FF; ++a) changed += peek(uint16_t(a)) != pattern(a);
            EXPECT_EQ(changed, 0) << "user RAM bytes changed " << when;
        };
        for (int i = 0; i < bar_.count; ++i)
        {
            click(titleX(i), bar_.top + 8);
            ASSERT_NE(peek(MENU_OPEN), 0);
            check("with a menu open");
            click(600, 380);
            ASSERT_EQ(peek(MENU_OPEN), 0);
            check("after the menu closed");
        }
    }

    // Criterion 6: after menus have dropped and closed, File > Dialog still opens and closes
    // the dialog exactly as the dialog tests expect: its bands on spare sets 9-12, each copy
    // its band's glyphs outside the dialog, the colours under it in the tails, and the close
    // leaves every plane byte and colour as before -- nothing the menus kept leaks in.
    TEST_F(MenuSaveTest, ADialogAfterAMenuOpensAndClosesAsTheDialogTestsExpect)
    {
        ASSERT_NO_FATAL_FAILURE(bootDialog());
        scramble();
        for (int i = 0; i < bar_.count; ++i)
        {
            click(titleX(i), bar_.top + 8);
            ASSERT_NE(peek(MENU_OPEN), 0);
            click(600, 380);
            ASSERT_EQ(peek(MENU_OPEN), 0);
        }
        runToIdle();
        const std::vector<uint8_t> font0 = readFont(16);
        const std::vector<uint8_t> before = planes();
        const std::vector<uint8_t> under = colours(cx_, cy_, cw_, ch_);
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        const std::vector<int> bands = touched();
        for (int b = 0; b < 9; ++b)
        {
            const auto it = std::find(bands.begin(), bands.end(), b);
            EXPECT_EQ(peek(uint16_t(BAND_SET + b)), it == bands.end() ? b : kSpareFirst + int(it - bands.begin())) << "band " << b;
        }
        const std::vector<uint8_t> font = readFont(16);
        EXPECT_TRUE(std::equal(font.begin(), font.begin() + 9 * 4096, font0.begin())) << "sets 0-8 changed";
        long wrong = 0, tail = 0;
        for (size_t k = 0; k < bands.size(); ++k)
        {
            const int b = bands[k], set = kSpareFirst + int(k);
            for (int g = 0; g < 240; ++g)
            {
                const int cy = 3 * b + g / 80, cx = g % 80;
                if (cx >= cx_ && cx < cx_ + cw_ && cy >= cy_ && cy < cy_ + ch_) continue;
                for (int r = 0; r < 16; ++r)
                    wrong += font[size_t(set) * 4096 + size_t(g) * 16 + size_t(r)] != font0[size_t(b) * 4096 + size_t(g) * 16 + size_t(r)];
            }
            size_t n = 0;
            for (int cy = std::max(cy_, 3 * b); cy <= std::min(cy_ + ch_ - 1, 3 * b + 2); ++cy)
                for (int cx = cx_; cx < cx_ + cw_; ++cx, ++n)
                    tail += font[size_t(set) * 4096 + kTail + n] != under[size_t(cy - cy_) * size_t(cw_) + size_t(cx - cx_)];
        }
        EXPECT_EQ(wrong, 0) << "a copy's glyphs outside the dialog differ from its band's";
        EXPECT_EQ(tail, 0) << "the tails do not hold the colours under the dialog";
        for (int y = cy_; y < cy_ + ch_; ++y)
            for (int x = cx_; x < cx_ + cw_; ++x)
                ASSERT_EQ(colour(x, y), wantColour(x, y)) << "cell " << x << "," << y;
        ASSERT_NO_FATAL_FAILURE(clickOk());
        EXPECT_EQ(peek(DLG_OPEN), 0);
        const std::vector<uint8_t> after = readFont(16);
        EXPECT_TRUE(std::equal(after.begin(), after.begin() + 9 * 4096, font0.begin())) << "sets 0-8 changed";
        EXPECT_EQ(planes(), before);
        for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b);
    }

    // ---- the directory window (GUI slice 4, bd_6502kern-ij5) ---------------------

    class WindowTest : public DialogTest
    {
    protected:
        // The slots' layout (src/kernel/gui/gui.asm, "The directory window").
        static constexpr int kSlotCols = 6, kSlotW = 12, kSlotH = 4, kSlotDx = 2, kSlotDy = 3, kIconDx = 5;
        static constexpr uint16_t WIN_N = 0x04DE, WIN_REC = 0x0680;

        enum Kind { kProgram, kText, kBasic, kFile, kFolder };
        struct Entry { std::string name; bool drawer; };

        static std::vector<uint8_t> blob(size_t n) { return std::vector<uint8_t>(n, 0x42); }

        // Boot from DESK.PRG + SYSTEM/DESK.FNT + `more`, type `before` at the prompt (each
        // command ends in \r), then `run` to start DESK, and run it to its idle loop.
        void bootWindow(const std::vector<Fat16File> &more, const std::vector<std::string> &before = {},
                        const std::string &run = "DESK\r")
        {
            ASSERT_NO_FATAL_FAILURE(bootFiles(more));
            box_.getMouse()->setSourceAttached(true);
            for (const std::string &cmd : before) type(cmd);
            type(run);
            ASSERT_EQ(bank(), 2) << screen();
            ASSERT_NO_FATAL_FAILURE(startClock());
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
            const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
            bar_ = readMenu(rom, labels_.at("MENU_TAB"));
            file_ = dropOf(rom, bar_, 0);
            edit_ = dropOf(rom, bar_, 1);
            ASSERT_TRUE(font_.load());
            dlgIdle_ = labels_.at("GUI_DLG_IDLE");
        }

        static Kind kindOf(const Entry &e)
        {
            if (e.drawer) return kFolder;
            const size_t dot = e.name.find('.');
            const std::string ext = dot == std::string::npos ? "" : e.name.substr(dot + 1);
            return ext == "PRG" ? kProgram : ext == "TXT" ? kText : ext == "BAS" ? kBasic : kFile;
        }
        std::vector<uint8_t> romIcon(Kind k)
        {
            static const char *names[] = {"ICON_PRG", "ICON_TXT", "ICON_BAS", "ICON_FILE", "ICON_FOLDER"};
            const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
            const size_t at = labels_.at(names[k]) - 0xB000u;
            return std::vector<uint8_t>(rom.begin() + long(at), rom.begin() + long(at) + 64);
        }
        // A cell's 16 glyph bytes out of font sets 0-8.
        static const uint8_t *cellBytes(const std::vector<uint8_t> &font9, int cx, int cy)
        {
            return &font9[size_t(cy / 3) * 4096 + size_t((cy % 3) * 80 + cx) * 16];
        }
        std::vector<uint8_t> iconAt(const std::vector<uint8_t> &font9, int cx, int cy)
        {
            std::vector<uint8_t> out;
            for (const auto &c : {std::pair{cx, cy}, std::pair{cx + 1, cy}, std::pair{cx, cy + 1}, std::pair{cx + 1, cy + 1}})
                out.insert(out.end(), cellBytes(font9, c.first, c.second), cellBytes(font9, c.first, c.second) + 16);
            return out;
        }
        int textWidth(const std::string &s)
        {
            int w = 0;
            for (char c : s) w += font_.width(c);
            return w;
        }
        static int slotX(int k) { return kWinCx + kSlotDx + (k % kSlotCols) * kSlotW; }
        static int slotY(int k) { return kWinCy + kSlotDy + (k / kSlotCols) * kSlotH; }
        int labelPen(int k, const std::string &s) { return slotX(k) * 8 + std::max(0, kSlotW * 8 - textWidth(s)) / 2; }
        static std::string countText(int n) { return std::to_string(n) + (n == 1 ? " item" : " items"); }

        // GUI_TEXT's rendering of s at pen (x, cell row y) into a 640x400 bitmap: each
        // glyph's first min(width, 8) columns replace what was there.
        void render(std::vector<uint8_t> &bmp, const std::string &s, int x, int cy)
        {
            for (char c : s)
            {
                const int cols = std::min(font_.width(c), 8);
                for (int row = 0; row < 16; ++row)
                    for (int col = 0; col < cols; ++col)
                        if (x + col < 640) bmp[size_t(cy * 16 + row) * 640 + size_t(x + col)] = uint8_t(font_.bit(c, col, row));
                x += font_.width(c);
            }
        }

        // The whole screen against the window DESK should show for `entries` (in directory
        // order, at most 24 shown) under `title`: every cell's colour, every pixel inside the
        // window (background, the title, the count, the icons from the ROM and the labels),
        // and the desktop pattern and bar outside it, untouched. With closeBox, the title
        // row's second cell shows the close box (a drawer's window, bd_6502kern-dgx); without
        // it, that cell is background like the rest of the row.
        // atRest false: check the screen as it is now, without running to GUI_IDLE first.
        void expectWindow(const std::vector<Entry> &entries, const std::string &title, int count,
                          bool closeBox = false, bool atRest = true)
        {
            if (atRest) ASSERT_NO_FATAL_FAILURE(runToIdle());
            EXPECT_EQ(peek(WIN_N), count) << "records held";
            for (int cy = 0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx)
                {
                    const bool in = cx >= kWinCx && cx < kWinCx + kWinCw && cy >= kWinCy && cy < kWinCy + kWinCh;
                    const int want = !in ? (cy == 0 ? kBarAttr : kDeskAttr) : cy == kWinCy ? kWinTitleAttr : kWinAttr;
                    ASSERT_EQ(colour(cx, cy), want) << "colour of cell " << cx << "," << cy;
                    ASSERT_EQ(want, restColour(cx, cy));
                    ASSERT_EQ(box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy)), (cy % 3) * 80 + cx);
                }
            const std::vector<uint8_t> font = readFont(9);
            // The icons: each entry's 64 glyph bytes are its kind's default.
            const int shown = std::min<int>(int(entries.size()), 24);
            for (int k = 0; k < shown; ++k)
                EXPECT_EQ(iconAt(font, slotX(k) + kIconDx, slotY(k)), romIcon(kindOf(entries[size_t(k)])))
                    << "icon of entry " << k << " (" << entries[size_t(k)].name << ")";
            // Every pixel of the window, and the ones outside it.
            std::vector<uint8_t> want(size_t(640) * 400, 0);
            render(want, title, (kWinCx + 3) * 8, kWinCy);
            render(want, countText(count), (kWinCx + 1) * 8, kWinCy + 1);
            if (closeBox)
            {
                const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
                const size_t at = labels_.at("CLOSE_BOX") - 0xB000u;
                for (int r = 0; r < 16; ++r)
                    for (int b = 0; b < 8; ++b)
                        want[size_t(kWinCy * 16 + r) * 640 + size_t((kWinCx + 1) * 8 + b)] = uint8_t((rom[at + size_t(r)] >> (7 - b)) & 1);
            }
            for (int k = 0; k < shown; ++k)
            {
                const std::vector<uint8_t> icon = romIcon(kindOf(entries[size_t(k)]));
                for (int q = 0; q < 4; ++q)
                    for (int r = 0; r < 16; ++r)
                        for (int b = 0; b < 8; ++b)
                        {
                            const int x = (slotX(k) + kIconDx + q % 2) * 8 + b, y = (slotY(k) + q / 2) * 16 + r;
                            want[size_t(y) * 640 + size_t(x)] = uint8_t((icon[size_t(q * 16 + r)] >> (7 - b)) & 1);
                        }
                render(want, entries[size_t(k)].name, labelPen(k, entries[size_t(k)].name), slotY(k) + 2);
            }
            long wrongIn = 0, wrongOut = 0;
            for (int y = 0; y < 400; ++y)
                for (int x = 0; x < 640; ++x)
                {
                    const int got = planePixel(font, x, y);
                    const bool in = x >= kWinCx * 8 && x < (kWinCx + kWinCw) * 8 && y >= kWinCy * 16 && y < (kWinCy + kWinCh) * 16;
                    if (in)
                    {
                        if (got != want[size_t(y) * 640 + size_t(x)] && wrongIn++ < 4)
                            ADD_FAILURE() << "window pixel " << x << "," << y;
                    }
                    else if (y >= 16 && got != ((kDeskPattern[y & 7] >> (7 - x % 8)) & 1) && wrongOut++ < 4)
                        ADD_FAILURE() << "desktop pixel " << x << "," << y << " outside the window changed";
                }
            EXPECT_EQ(wrongIn, 0) << "window pixels differ from the title, count, icons and labels on background";
            EXPECT_EQ(wrongOut, 0) << "pixels outside the window are not the desktop";
        }

        // Root files NAME00.DAT ... (a type with no icon of its own) to make n entries in
        // root with DESK.PRG and SYSTEM.
        static std::vector<Fat16File> fillers(int n)
        {
            std::vector<Fat16File> out;
            for (int i = 0; i < n; ++i)
            {
                char name[16];
                std::snprintf(name, sizeof name, "NAME%02d.DAT", i);
                out.push_back({name, blob(10), ""});
            }
            return out;
        }
        // From DESK running: Quit, type `cmd`, and at DESK's entry ($B000) park the CPU
        // until eighth `k` of a frame, then enter.
        void enterDeskAtPhase(int k, const std::string &cmd)
        {
            auto *cpu = box_.getCpu();
            const uint16_t entry = 0xB000;
            constexpr uint16_t kSpin = 0x7D00;                    // user RAM: JMP to itself
            ASSERT_NO_FATAL_FAILURE(quitThroughMenu());
            ASSERT_EQ(bank(), 0);
            for (char c : cmd) box_.getPia()->addKeypress(uint8_t(c));
            for (long n = 0; cpu->reg.PC != entry; ++n)
            {
                ASSERT_LT(n, 40'000'000L) << "DESK never reached its entry";
                tick();
            }
            poke(kSpin, 0x4C); poke(kSpin + 1, kSpin & 0xFF); poke(kSpin + 2, kSpin >> 8);
            cpu->reg.PC = kSpin;                               // park until the phase
            const uint64_t at = nextJiffy_ + uint64_t(k) * kCyclesPerFrame / 8;
            for (long n = 0; cpu->getCycles() < at || inIrq_ || cpu->reg.PC != kSpin; ++n)
            {
                ASSERT_LT(n, 20'000'000L) << "never reached the phase";
                tick();
            }
            cpu->reg.PC = entry;
        }
        static std::vector<Entry> rootOf(const std::vector<Fat16File> &more)
        {
            std::vector<Entry> out = {{"DESK.PRG", false}};
            for (const Fat16File &f : more) if (f.drawer.empty()) out.push_back({f.name, false});
            out.push_back({"SYSTEM", true});
            for (const Fat16File &f : more)
                if (!f.drawer.empty() && f.drawer != "SYSTEM" &&
                    std::find_if(out.begin(), out.end(), [&](const Entry &e) { return e.name == f.drawer; }) == out.end())
                    out.push_back({f.drawer, true});
            return out;
        }
    };

    // Criteria 1, 2 and 6: a root with a .PRG, .TXT, .BAS, another type and drawers shows the
    // window below the bar on the cell grid, every entry once in directory order with its
    // kind's icon and its name, and the records are the 16-byte layout of Question 5.
    TEST_F(WindowTest, ARootOfEveryKindShowsEachEntryOnceInOrderWithItsIcon)
    {
        const std::vector<Fat16File> more = {
            {"HELLO.TXT", blob(300), ""}, {"GAME.BAS", blob(70000), ""}, {"DATA.BIN", blob(5), ""},
            {"NOTES.TXT", blob(1), "TOOLS"}};
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        const std::vector<Entry> want = rootOf(more);
        ASSERT_EQ(want.size(), 6u);
        ASSERT_NO_FATAL_FAILURE(expectWindow(want, "Disk", 6));
        // The window: below the bar, inside the screen, on whole cells (its colours above).
        EXPECT_GE(kWinCy, 1);
        // The generic file icon is not the text icon (ruling 112), and all five differ.
        for (int a = 0; a < 5; ++a)
            for (int b = a + 1; b < 5; ++b) EXPECT_NE(romIcon(Kind(a)), romIcon(Kind(b))) << a << " vs " << b;
        // The records: 11 name, attribute, the size's low 3 bytes, a spare, in order.
        const uint32_t sizes[] = {uint32_t(deskPrg_.size()), 300, 70000, 5, 0, 0};
        const uint8_t attrs[] = {0x20, 0x20, 0x20, 0x20, 0x10, 0x10};
        const char *names[] = {"DESK    PRG", "HELLO   TXT", "GAME    BAS", "DATA    BIN", "SYSTEM     ", "TOOLS      "};
        for (int k = 0; k < 6; ++k)
        {
            SCOPED_TRACE("record " + std::to_string(k));
            const uint16_t r = uint16_t(WIN_REC + 16 * k);
            std::string name;
            for (int i = 0; i < 11; ++i) name.push_back(char(peek(uint16_t(r + i))));
            EXPECT_EQ(name, names[k]);
            EXPECT_EQ(peek(uint16_t(r + 11)) & 0x10, attrs[k] & 0x10);
            EXPECT_EQ(peek(uint16_t(r + 12)) | (peek(uint16_t(r + 13)) << 8) | (peek(uint16_t(r + 14)) << 16), int(sizes[k]));
            EXPECT_EQ(peek(uint16_t(r + 15)), 0);
        }
    }

    // Criterion 3: a one-character base, no extension and a full 8.3 name each read exactly
    // as the name, and every label pixel is inside the body (expectWindow checks the rest of
    // the screen is the desktop and the window's other pixels are background).
    TEST_F(WindowTest, LabelsReadBaseDotExtensionOnlyWithAnExtensionAndStayInTheBody)
    {
        const std::vector<Fat16File> more = {
            {"A.PRG", blob(3), ""}, {"README", blob(3), ""}, {"LONGNAME.TXT", blob(3), ""},
            {"WWWWWWWW.WWW", blob(3), ""}, {"MMMMMMMM", blob(3), ""}, {"X", blob(3), ""}};
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        const std::vector<Entry> want = rootOf(more);
        ASSERT_NO_FATAL_FAILURE(expectWindow(want, "Disk", int(want.size())));
        const int bodyLeft = kWinCx * 8, bodyRight = (kWinCx + kWinCw) * 8;
        for (size_t k = 0; k < want.size(); ++k)
        {
            const int pen = labelPen(int(k), want[k].name);
            EXPECT_GE(pen, bodyLeft);
            EXPECT_LE(pen + textWidth(want[k].name), bodyRight) << want[k].name;
            EXPECT_LE(slotY(int(k)) + 2, kWinCy + kWinCh - 1);
        }
    }

    // Criteria 4 and 7: started inside a drawer, the title is the drawer's name and the
    // listing has neither "." nor ".."; DESK.FNT has the generic file icon. And 5: one entry.
    TEST_F(WindowTest, InsideADrawerTheTitleIsItsNameAndDotEntriesAreNotShown)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}, {"OPEN SYSTEM\r"}, "/DESK\r"));
        ASSERT_EQ(peek(MFC_DOS_CWD_NAME), 'S') << "DESK did not start in SYSTEM";
        ASSERT_NO_FATAL_FAILURE(expectWindow({{"DESK.FNT", false}}, "SYSTEM", 1, true));
        EXPECT_EQ(kindOf({"DESK.FNT", false}), kFile);
        // No record starts with a dot.
        for (int k = 0; k < peek(WIN_N); ++k) EXPECT_NE(peek(uint16_t(WIN_REC + 16 * k)), '.');
    }

    TEST_F(WindowTest, InRootTheTitleIsDisk)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        ASSERT_EQ(peek(MFC_DOS_CWD_NAME), 0);
        ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf({}), "Disk", 2));
    }

    // Criteria 5 and 8: an empty directory shows the empty window with a count of 0.
    TEST_F(WindowTest, AnEmptyDrawerShowsTheEmptyWindowAndACountOfZero)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}, {"NEWDRAWER EMPTY\r", "OPEN EMPTY\r"}, "/DESK\r"));
        ASSERT_EQ(peek(MFC_DOS_CWD_NAME), 'E') << "DESK did not start in EMPTY";
        ASSERT_NO_FATAL_FAILURE(expectWindow({}, "EMPTY", 0, true));
    }

    // Criterion 5: 12 entries, counted by K_DEC_STR's digits.
    TEST_F(WindowTest, TwelveEntriesShowACountOfTwelve)
    {
        const std::vector<Fat16File> more = fillers(10);
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf(more), "Disk", 12));
    }

    TEST_F(WindowTest, TwentyFourEntriesFillThePageAndShowACountOfTwentyFour)
    {
        const std::vector<Fat16File> more = fillers(22);
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf(more), "Disk", 24));
    }

    // Criterion 8: past 24 entries the first 24 show (no paging), nothing past the records
    // is written, and DESK still runs: a menu drops and closes.
    TEST_F(WindowTest, MoreThanTwentyFourEntriesShowTheFirstTwentyFourAndWriteNothingPastTheRecords)
    {
        const std::vector<Fat16File> more = fillers(29);
        ASSERT_NO_FATAL_FAILURE(bootFiles(more));
        box_.getMouse()->setSourceAttached(true);
        // Sentinels: user RAM past the records ($0815 on, after the 21-byte stub, to the
        // font's load address) and the state page's one unused gap, $05F0-$05FF.
        auto sentinel = [](uint32_t a) { return uint8_t((a * 7) ^ 0xA5); };
        std::vector<std::pair<uint32_t, uint32_t>> ranges = {{0x0815, 0x6FFF}, {0x05F0, 0x05FF}};
        for (const auto &r : ranges)
            for (uint32_t a = r.first; a <= r.second; ++a) poke(uint16_t(a), sentinel(a));
        type("DESK\r");
        ASSERT_EQ(bank(), 2) << screen();
        ASSERT_NO_FATAL_FAILURE(startClock());
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        runFrames(3);
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        bar_ = readMenu(rom, labels_.at("MENU_TAB"));
        file_ = dropOf(rom, bar_, 0);
        ASSERT_TRUE(font_.load());
        long changed = 0;
        for (const auto &r : ranges)
            for (uint32_t a = r.first; a <= r.second; ++a) changed += peek(uint16_t(a)) != sentinel(a);
        EXPECT_EQ(changed, 0) << "bytes past the records (or in the unused state bytes) changed";
        const std::vector<Entry> all = rootOf(more);
        ASSERT_EQ(all.size(), 31u);
        ASSERT_NO_FATAL_FAILURE(expectWindow(all, "Disk", 24));
        // The 24th record is the 24th entry; there is no 25th.
        EXPECT_EQ(peek(uint16_t(WIN_REC + 16 * 23)), 'N');
        click(titleX(0), 8);
        EXPECT_NE(peek(MENU_OPEN), 0) << "File did not drop";
        click(600, 380);
        EXPECT_EQ(peek(MENU_OPEN), 0);
        EXPECT_EQ(bank(), 2);
    }

    // Criterion 9: each drop-down over the window puts back every window cell's glyph bytes
    // and colour (bd_6502kern-7cg's restore) -- and the rest of the plane.
    TEST_F(WindowTest, EachDropDownOverTheWindowLeavesEveryWindowCellAsItWas)
    {
        const std::vector<Fat16File> more = fillers(22);
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        for (int i = 0; i < bar_.count; ++i)
        {
            SCOPED_TRACE("title " + bar_.items[size_t(i)].text);
            const Menu m = dropOf(rom, bar_, i);
            ASSERT_LT(m.top / 16, kWinCy + kWinCh);
            ASSERT_GE(m.bottom / 16, kWinCy) << "the drop-down does not cover the window";
            runToIdle();
            const std::vector<uint8_t> font0 = readFont(9);
            const std::vector<uint8_t> before = planes();
            click(titleX(i), bar_.top + 8);
            ASSERT_NE(peek(MENU_OPEN), 0);
            EXPECT_NE(readFont(9), font0) << "the drop-down drew nothing over the window";
            click(600, 380);
            ASSERT_EQ(peek(MENU_OPEN), 0);
            runToIdle();
            const std::vector<uint8_t> font = readFont(9);
            const std::vector<uint8_t> now = planes();
            long wrong = 0;
            for (int cy = kWinCy; cy < kWinCy + kWinCh; ++cy)
                for (int cx = kWinCx; cx < kWinCx + kWinCw; ++cx)
                {
                    bool bad = std::memcmp(cellBytes(font, cx, cy), cellBytes(font0, cx, cy), 16) != 0;
                    const size_t at = size_t(9) * 4096 + (size_t(cy) * 80 + size_t(cx)) * 2;
                    bad |= now[at] != before[at] || now[at + 1] != before[at + 1];
                    if (bad && wrong++ < 4) ADD_FAILURE() << "window cell " << cx << "," << cy << " not restored";
                }
            EXPECT_EQ(wrong, 0);
            EXPECT_EQ(planes(), before) << "the plane differs after the close";
        }
    }

    // Criterion 10: DESK's entry ($B000) to the window fully drawn (GUI_IDLE) for a
    // 24-entry root, 8 runs each started at a different eighth of a frame, with the jiffy
    // IRQ running throughout and the nine-band split from GUI_INIT's install on (the window
    // is drawn over the running bands). Every icon is a default one. Fails over 500 ms.
    TEST_F(WindowTest, DeskEntryToTheWindowDrawnFitsTheFullRedrawBudget)
    {
        const std::vector<Fat16File> more = fillers(22);
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        auto *cpu = box_.getCpu();
        uint64_t lo = ~0ull, hi = 0;
        for (int k = 0; k < 8; ++k)
        {
            SCOPED_TRACE("run " + std::to_string(k));
            ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(k, "DESK\r"));
            const uint64_t t0 = cpu->getCycles(), irqs0 = bandIrqs_, frames0 = uint64_t(frames_);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            const uint64_t cycles = cpu->getCycles() - t0;
            EXPECT_GT(bandIrqs_ - irqs0, 0u) << "the band split never ran during the window's drawing";
            EXPECT_GT(uint64_t(frames_) - frames0, 0u) << "no jiffy IRQ ran";
            std::printf("[ MEASURE ] DESK entry to the 24-entry window drawn, run %d: %llu cycles = %.2f ms\n", k,
                        static_cast<unsigned long long>(cycles), cycles / 4000.0);
            lo = std::min(lo, cycles);
            hi = std::max(hi, cycles);
            EXPECT_EQ(peek(WIN_N), 24);
        }
        ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf(more), "Disk", 24));
        std::printf("[ MEASURE ] DESK entry to the window drawn (24 entries), 8 runs: %llu to %llu cycles = %.2f to %.2f ms "
                    "(fails over 500 ms)\n",
                    static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi), lo / 4000.0, hi / 4000.0);
        RecordProperty("window_drawn_cycles_max", std::to_string(hi));
        EXPECT_LE(hi, 2'000'000u) << "over the 500 ms budget";
        EXPECT_LE(hi, 1'976'000u) << "over the 494.00 ms start-up ceiling (ruling 182)";
    }

    // ---- where the start-up goes (GUI slice 8, bd_6502kern-e6r) ----------------------
    class StartUpProfileTest : public WindowTest {};

    // DESK's entry ($B000) to GUI_IDLE, the same root and frame phases as
    // WindowTest.DeskEntryToTheWindowDrawnFitsTheFullRedrawBudget, split into parts at the
    // program counter's arrival at each boundary. Every instruction's cycles go to the part
    // current when it started, except an interrupt's (its entry to its RTI), which go to the
    // interrupt line. So a part includes the JSR that leaves it and the few instructions
    // between it and the next boundary.
    TEST_F(StartUpProfileTest, DesksStartUpCyclesAreSplitByPart)
    {
        enum Part
        {
            kFont, kSetup, kAround, kMenuBar, kPresent, kPointer, kTimer, kDirRead, kFrame,
            kIcons, kLabels, kCountLine, kWalk, kParts
        };
        static const char *const kNames[kParts] = {
            "the font load (GUI_LOAD_FONT)",
            "the rest of GUI_SETUP (and GUI_INIT before it)",
            "the desktop painted around the window",
            "the menu bar (pixels and colours)",
            "GUI_PRESENT (the cell plane)",
            "the pointer",
            "the timer table and the band handler's install",
            "the directory read (WIN_LIST)",
            "the window's frame (WIN_DRAW; starts at WIN_OPEN)",
            "the 24 icons",
            "the 24 labels",
            "the count line",
            "the walk from WIN_DECORATE to GUI_IDLE"};

        const std::vector<Fat16File> more = fillers(22);
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        auto *cpu = box_.getCpu();

        // The boundaries, in the order DESK must reach them: where, and the part that starts.
        constexpr uint16_t kFontReturn = 0;       // taken from the stack when the load is called
        std::vector<std::pair<uint16_t, Part>> marks = {
            {labels_.at("GUI_LOAD_FONT"), kFont},
            {kFontReturn, kSetup},
            {labels_.at("GUI_PAINT_AROUND"), kAround},
            {labels_.at("GUI_MENUBAR"), kMenuBar},
            {labels_.at("GUI_PRESENT"), kPresent},
            {labels_.at("GUI_BAR_CELLS"), kMenuBar},
            {labels_.at("GUI_POINTER"), kPointer},
            {labels_.at("CLK_INIT"), kTimer},
            {labels_.at("GUI_DIR_WINDOW"), kDirRead},
            {labels_.at("WIN_OPEN"), kFrame},
            {labels_.at("WIN_SHOW_LIST"), kIcons}};
        for (int k = 0; k < 24; ++k)
        {
            marks.push_back({labels_.at("WIN_SLOT"), kIcons});
            marks.push_back({labels_.at("WIN_LABEL"), kLabels});
        }
        marks.push_back({labels_.at("WIN_INFO"), kCountLine});
        marks.push_back({labels_.at("WIN_DECORATE"), kWalk});

        uint64_t lo[kParts], hi[kParts] = {}, irqLo = ~0ull, irqHi = 0, totalLo = ~0ull, totalHi = 0;
        std::fill(std::begin(lo), std::end(lo), ~0ull);
        for (int k = 0; k < 8; ++k)
        {
            SCOPED_TRACE("run " + std::to_string(k));
            ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(k, "DESK\r"));
            const uint64_t t0 = cpu->getCycles();
            uint64_t part[kParts] = {}, irq = 0, last = t0;
            Part now = kSetup;
            size_t next = 0;
            uint16_t fontReturn = 0;
            bool wasInIrq = false;
            onTick_ = [&]
            {
                const uint64_t c = cpu->getCycles();
                if (inIrq_ || wasInIrq) irq += c - last;
                else part[now] += c - last;
                last = c;
                wasInIrq = inIrq_;
                if (inIrq_ || next == marks.size()) return;
                const uint16_t at = marks[next].first == kFontReturn ? fontReturn : marks[next].first;
                if (cpu->reg.PC != at) return;
                if (marks[next].second == kFont)
                {
                    const uint8_t sp = cpu->reg.SP;
                    fontReturn = uint16_t((peek(uint16_t(0x0100 + uint8_t(sp + 1))) |
                                           (peek(uint16_t(0x0100 + uint8_t(sp + 2))) << 8)) + 1);
                }
                now = marks[next++].second;
            };
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            onTick_ = nullptr;
            const uint64_t total = cpu->getCycles() - t0;
            ASSERT_EQ(next, marks.size()) << "boundary " << next << " was never reached";
            EXPECT_EQ(peek(WIN_N), 24);
            EXPECT_GT(irq, 0u) << "no interrupt cycles were counted";

            // The 1% check catches a part left out of the sum, but not a misplaced boundary.
            uint64_t sum = irq;
            for (int p = 0; p < kParts; ++p) sum += part[p];
            const uint64_t gap = sum > total ? sum - total : total - sum;
            EXPECT_LE(gap, total / 100) << "the parts and the interrupts add up to " << sum
                                        << " cycles, the run took " << total;
            for (int p = 0; p < kParts; ++p)
            {
                EXPECT_GT(part[p], 0u) << kNames[p];
                lo[p] = std::min(lo[p], part[p]);
                hi[p] = std::max(hi[p], part[p]);
            }
            irqLo = std::min(irqLo, irq);
            irqHi = std::max(irqHi, irq);
            totalLo = std::min(totalLo, total);
            totalHi = std::max(totalHi, total);
        }
        auto line = [](const char *name, uint64_t a, uint64_t b)
        {
            std::printf("[ MEASURE ] start-up, %s: %llu to %llu cycles = %.2f to %.2f ms\n", name,
                        static_cast<unsigned long long>(a), static_cast<unsigned long long>(b), a / 4000.0, b / 4000.0);
        };
        for (int p = 0; p < kParts; ++p) line(kNames[p], lo[p], hi[p]);
        line("interrupts (in no part)", irqLo, irqHi);
        line("total, entry to GUI_IDLE, 8 runs", totalLo, totalHi);
    }

    // ---- the glyph ramp is a ROM table (GUI slice 8, bd_6502kern-4o3) -----------------
    class GlyphRampTest : public WindowTest {};

    TEST_F(GlyphRampTest, TheGlyphRampIsAPageAlignedTableOfTheBandsCodesInTheRom)
    {
        const std::map<std::string, uint16_t> labels = readLabels(GUI_LBL_PATH);
        ASSERT_EQ(labels.count("GLYPH_RAMP"), 1u) << "GLYPH_RAMP is not exported";
        const uint16_t at = labels.at("GLYPH_RAMP");
        EXPECT_EQ(at & 0xFF, 0) << "the table does not start a page";
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        ASSERT_EQ(rom.size(), 0x4000u);
        ASSERT_GE(at, 0xB000);
        ASSERT_LE(at - 0xB000 + 240, 0x4000);
        for (int i = 0; i < 240; ++i) ASSERT_EQ(rom[size_t(at - 0xB000 + i)], i) << "byte " << i;
    }

    // $0500-$05EF, where the ramp used to be built, is filled with marker bytes before DESK
    // starts: nothing may write them, and the screen is right all the same.
    TEST_F(GlyphRampTest, TheRampsOldPlaceInTheStatePageIsNeverWritten)
    {
        const auto mark = [](int i) { return uint8_t(i ^ 0x5A); };   // never i, the ramp's byte
        const auto expectMarks = [&](const char *when)
        {
            int wrong = 0;
            for (int i = 0; i < 240; ++i) wrong += peek(uint16_t(0x0500 + i)) != mark(i);
            EXPECT_EQ(wrong, 0) << "bytes of $0500-$05EF written, " << when;
        };

        boot();
        box_.getMouse()->setSourceAttached(true);
        for (int i = 0; i < 240; ++i) poke(uint16_t(0x0500 + i), mark(i));
        launch();
        ASSERT_NO_FATAL_FAILURE(startClock());
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        expectMarks("at GUI_IDLE");

        runFrames(3);
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        labels_ = readLabels(GUI_LBL_PATH);
        bar_ = readMenu(rom, labels_.at("MENU_TAB"));
        file_ = dropOf(rom, bar_, 0);
        ASSERT_TRUE(font_.load());
        dlgIdle_ = labels_.at("GUI_DLG_IDLE");

        // Every cell's glyph code and colour, the window's pixels and the desktop's.
        const std::vector<Entry> root = rootOf({});
        ASSERT_NO_FATAL_FAILURE(expectWindow(root, "Disk", int(root.size())));
        const std::vector<uint8_t> before = planes();
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);

        // The File drop-down, opened and closed.
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        const int cx0 = file_.left / 8, cy0 = file_.top / 16;
        const int cw = (file_.right + 1) / 8 - cx0, ch = (file_.bottom + 1) / 16 - cy0;
        EXPECT_TRUE(rectIs(cx0, cy0, cw, ch, kMenuAttr)) << "menu cells not in the menu colours";
        expectMenuPixels(file_, cx0, cy0, cw, ch);
        click(600, 380);
        ASSERT_EQ(peek(MENU_OPEN), 0);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        expectMarks("after the drop-down closed");
        EXPECT_EQ(planes(), before) << "the screen after the drop-down closed";
        ASSERT_NO_FATAL_FAILURE(expectWindow(root, "Disk", int(root.size())));

        // File > Dialog (DESK's own), opened and closed with Cancel.
        const Dialog d = readDialog(rom, labels_.at("DEMO_DLG"));
        const Layout l = layoutOf(d);
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        ASSERT_NO_FATAL_FAILURE(expectShown(d, l, around));
        expectMarks("with the dialog open");
        click(l.btn[1] * 8 + 32, (l.cy + 4) * 16 + 8);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        ASSERT_EQ(peek(DLG_OPEN), 0);
        expectMarks("after the dialog closed");
        EXPECT_EQ(planes(), before) << "the screen after the dialog closed";
        ASSERT_NO_FATAL_FAILURE(expectWindow(root, "Disk", int(root.size())));
    }

    // ---- drawers: open by double-click, back by the close box, restore on quit -------
    // (GUI slice 4, bd_6502kern-dgx; rulings 112 and 113)

    class DrawerTest : public WindowTest
    {
    protected:
        static constexpr uint16_t DOS_CWD_CLUS = MFC_DOS_CWD_CLUS, DOS_CWD_NAME = MFC_DOS_CWD_NAME, JIFFY_LO = 0x31;

        uint16_t cwdClus() { return uint16_t(peek(DOS_CWD_CLUS) | (peek(DOS_CWD_CLUS + 1) << 8)); }
        std::string cwdName()
        {
            std::string out;
            for (uint16_t a = DOS_CWD_NAME; a < DOS_CWD_NAME + 9 && peek(a); ++a) out.push_back(char(peek(a)));
            return out;
        }
        std::vector<uint8_t> cwdBytes()
        {
            std::vector<uint8_t> out;
            for (uint16_t a = DOS_CWD_NAME; a < DOS_CWD_NAME + 9; ++a) out.push_back(peek(a));
            return out;
        }
        uint16_t jiffies() { return uint16_t(peek(JIFFY_LO) | (peek(JIFFY_LO + 1) << 8)); }
        uint16_t lbl(const char *n) { return labels_.at(n); }
        int interval() { return lbl("DBL_CLICK_JIFFIES"); }

        // The middle of slot k's icon, and of the close box's cell.
        static int iconX(int k) { return (slotX(k) + kIconDx) * 8 + 8; }
        static int iconY(int k) { return slotY(k) * 16 + 16; }
        static constexpr int kBoxX = (kWinCx + 1) * 8 + 4, kBoxY = kWinCy * 16 + 8;

        void doubleClick(int k)
        {
            click(iconX(k), iconY(k));
            click(iconX(k), iconY(k));
            ASSERT_NO_FATAL_FAILURE(runToIdle());
        }

        // The root directory entry of drawer `name` (8.3, padded to 11) in the image file:
        // its byte offset, or -1.
        long drawerEntry(const std::string &name)
        {
            std::string pad = name;
            pad.resize(11, ' ');
            const std::vector<uint8_t> img = readFile(image_);
            for (size_t at = 0; at + 32 <= img.size(); at += 32)
                if (std::memcmp(&img[at], pad.data(), 11) == 0 && (img[at + 11] & 0x10)) return long(at);
            return -1;
        }
        uint16_t firstCluster(const std::string &name)
        {
            const long at = drawerEntry(name);
            EXPECT_GE(at, 0) << name << " not in the image";
            if (at < 0) return 0;
            const std::vector<uint8_t> img = readFile(image_);
            return uint16_t(img[size_t(at) + 26] | (img[size_t(at) + 27] << 8));
        }

        // Everything the window shows, and the DOS's current directory.
        struct Shot { std::vector<uint8_t> planes, cwd; uint16_t clus; };
        Shot shot()
        {
            runToIdle();
            return {planes(), cwdBytes(), cwdClus()};
        }
        void expectSame(const Shot &a)
        {
            const Shot b = shot();
            EXPECT_EQ(b.clus, a.clus) << "DOS_CWD_CLUS changed";
            EXPECT_EQ(b.cwd, a.cwd) << "DOS_CWD_NAME changed";
            EXPECT_TRUE(b.planes == a.planes) << "the window (font sets 0-8, glyphs or colours) changed";
        }

        // As expectSame, for `a` taken with no icon selected and slot k pressed since: the 12
        // cells of k's name row, and no others, may be in the highlight's colour.
        static constexpr uint8_t kSelAttr = 0x0F;
        static size_t attrAt(int cx, int cy) { return size_t(9) * 4096 + size_t(cy * 80 + cx) * 2 + 1; }
        void expectSameButHighlight(const Shot &a, int k)
        {
            Shot want = a;
            const std::vector<uint8_t> now = shot().planes;
            for (int cx = slotX(k); cx < slotX(k) + kSlotW; ++cx)
                if (now[attrAt(cx, slotY(k) + 2)] == kSelAttr) want.planes[attrAt(cx, slotY(k) + 2)] = kSelAttr;
            expectSame(want);
        }

        // Root: DESK.PRG, HELLO.TXT, GAME.PRG, SYSTEM, TOOLS (5); TOOLS holds 2, GAMES 1.
        const std::vector<Fat16File> more_ = {
            {"HELLO.TXT", blob(30), ""}, {"GAME.PRG", blob(40), ""},
            {"NOTES.TXT", blob(3), "TOOLS"}, {"RUN.PRG", blob(3), "TOOLS"}, {"CHESS.PRG", blob(3), "GAMES"}};
        static constexpr int kTools = 4, kGames = 5, kHello = 1, kGame = 2;
        const std::vector<Entry> tools_ = {{"NOTES.TXT", false}, {"RUN.PRG", false}};
    };

    // Criteria 1 and 3: a double-click on TOOLS enters it (its first cluster), the window
    // lists exactly its two entries under its name with the close box, and every slot past
    // the last shows the empty body.
    TEST_F(DrawerTest, ADoubleClickOnADrawerEntersItAndListsExactlyItsEntries)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        const std::vector<Entry> root = rootOf(more_);
        ASSERT_EQ(root[size_t(kTools)].name, "TOOLS");
        ASSERT_NO_FATAL_FAILURE(expectWindow(root, "Disk", 6));
        ASSERT_EQ(cwdClus(), 0);
        ASSERT_NO_FATAL_FAILURE(doubleClick(kTools));
        EXPECT_EQ(cwdClus(), firstCluster("TOOLS"));
        EXPECT_NE(cwdClus(), 0);
        EXPECT_EQ(cwdName(), "TOOLS");
        ASSERT_NO_FATAL_FAILURE(expectWindow(tools_, "TOOLS", 2, true));
        // Criterion 3, stated per slot: past the drawer's last entry each icon slot's cells
        // and its label row are the window's empty body (no glyph bit, the body's colours).
        const std::vector<uint8_t> font = readFont(9);
        long stale = 0;
        for (int k = 2; k < 24; ++k)
            for (int cy = slotY(k); cy < slotY(k) + 3; ++cy)
                for (int cx = slotX(k); cx < slotX(k) + kSlotW; ++cx)
                {
                    const uint8_t *b = cellBytes(font, cx, cy);
                    const bool bad = std::any_of(b, b + 16, [](uint8_t v) { return v != 0; }) || colour(cx, cy) != kWinAttr;
                    if (bad && stale++ < 4) ADD_FAILURE() << "slot " << k << " cell " << cx << "," << cy << " is not empty";
                }
        EXPECT_EQ(stale, 0);
        EXPECT_EQ(peek(lbl("DC_SLOT")), 0xFF);
    }

    // Criterion 2: a single press opens nothing.
    TEST_F(DrawerTest, ASinglePressOnADrawerDoesNotOpenIt)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        const Shot before = shot();
        click(iconX(kTools), iconY(kTools));
        runFrames(interval() + 30);
        EXPECT_EQ(peek(lbl("DC_SLOT")), kTools) << "the press was not seen on the drawer";
        expectSameButHighlight(before, kTools);
    }

    // Criterion 2: the second press `gap` jiffies after the first, as K_GET_JIFFIES reads
    // them (checked: DC_TIME records each press's reading).
    class DoubleClickGapTest : public DrawerTest
    {
    protected:
        // One press at slot kTools's icon, made just after a frame boundary.
        void press()
        {
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            runFrames(3);
            box_.getMouse()->setButtons(0);
            runFrames(2);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
        }
        uint16_t dcTime() { return uint16_t(peek(lbl("DC_TIME")) | (peek(uint16_t(lbl("DC_TIME") + 1)) << 8)); }
        void pressPair(int gap)
        {
            moveTo(iconX(kTools), iconY(kTools));
            // The jiffies from a press to the module's reading of them (the press is latched
            // by the last band's interrupt and read by the main loop after the boundary),
            // measured on the first press and the same for the second, made at the same phase.
            const uint16_t j0 = jiffies();
            ASSERT_NO_FATAL_FAILURE(press());
            ASSERT_EQ(peek(lbl("DC_SLOT")), kTools);
            const uint16_t t1 = dcTime(), lag = uint16_t(t1 - j0);
            ASSERT_LT(lag, gap);
            while (uint16_t(jiffies() - t1) < uint16_t(gap - lag)) runFrames(1);
            ASSERT_EQ(uint16_t(jiffies() - t1), gap - lag);
            ASSERT_NO_FATAL_FAILURE(press());
            gapSeen_ = uint16_t(dcTime() - t1);
        }
        int gapSeen_ = -1;
    };

    TEST_F(DoubleClickGapTest, TwoPressesOneJiffyLongerApartThanTheIntervalDoNotOpen)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        EXPECT_EQ(interval(), 30) << "DBL_CLICK_JIFFIES";
        const Shot before = shot();
        ASSERT_NO_FATAL_FAILURE(pressPair(interval() + 1));
        EXPECT_EQ(gapSeen_, interval() + 1) << "the presses were not interval + 1 jiffies apart";
        expectSameButHighlight(before, kTools);
    }

    // The boundary, the positive side: exactly the interval apart opens.
    TEST_F(DoubleClickGapTest, TwoPressesExactlyTheIntervalApartOpen)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        ASSERT_NO_FATAL_FAILURE(pressPair(interval()));
        EXPECT_EQ(gapSeen_, interval());
        EXPECT_EQ(cwdClus(), firstCluster("TOOLS"));
        ASSERT_NO_FATAL_FAILURE(expectWindow(tools_, "TOOLS", 2, true));
    }

    // Criterion 4: the close box in a drawer goes back to root, titled Disk.
    TEST_F(DrawerTest, TheCloseBoxInADrawerReturnsToRoot)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kTools));
        ASSERT_EQ(cwdName(), "TOOLS");
        ASSERT_NO_FATAL_FAILURE(expectWindow(tools_, "TOOLS", 2, true));
        click(kBoxX, kBoxY);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_EQ(cwdClus(), 0);
        EXPECT_EQ(peek(DOS_CWD_NAME), 0);
        ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf(more_), "Disk", 6, false));
    }

    // Criterion 4: in root there is no close box (expectWindow: that cell is background) and
    // a press on its cell changes nothing.
    TEST_F(DrawerTest, InRootThereIsNoCloseBoxAndAPressOnItsCellChangesNothing)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf(more_), "Disk", 6, false));
        EXPECT_EQ(peek(0x04DB) & 0x80, 0) << "WIN_FLAGS has WIN_MAY_CLOSE in root";
        const Shot before = shot();
        click(kBoxX, kBoxY);
        click(kBoxX, kBoxY);
        runFrames(40);
        expectSame(before);
    }

    // Criterion 5: a double-click on a file's icon (.TXT, .PRG) changes nothing but the
    // selection's highlight.
    TEST_F(DrawerTest, ADoubleClickOnAFileChangesNothing)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        const Shot before = shot();
        for (int k : {kHello, kGame})
        {
            SCOPED_TRACE("slot " + std::to_string(k));
            ASSERT_NO_FATAL_FAILURE(doubleClick(k));
            runFrames(40);
            EXPECT_EQ(peek(lbl("DC_SLOT")), 0xFF);
            expectSameButHighlight(before, k);
        }
    }

    // Criterion 6: FS_CHDIR fails (TOOLS's entry deleted from the image after the listing
    // was drawn): the listing stays and the DOS's current directory is untouched.
    TEST_F(DrawerTest, WhenFsChdirFailsTheWindowAndTheDirectoryStay)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        const long at = drawerEntry("TOOLS");
        ASSERT_GE(at, 0);
        {
            std::fstream f(image_, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(at);
            f.put(char(0xE5));                  // deleted
        }
        const Shot before = shot();
        bool called = false;
        bool carry = false;
        const uint16_t chdir = lbl("GUI_CHDIR");
        onTick_ = [&] {
            auto *cpu = box_.getCpu();
            if (cpu->reg.PC == chdir + 3) { called = true; carry = cpu->reg.P & 0x01; }   // after JSR FS_CHDIR
        };
        ASSERT_NO_FATAL_FAILURE(doubleClick(kTools));
        runFrames(40);
        onTick_ = nullptr;
        EXPECT_TRUE(called) << "FS_CHDIR was not called";
        EXPECT_TRUE(carry) << "FS_CHDIR did not fail";
        expectSameButHighlight(before, kTools);
    }

    // Criteria 7 (1): started in root, into a drawer, File > Quit: root at the ] prompt.
    TEST_F(DrawerTest, QuitAfterEnteringADrawerFromRootRestoresRoot)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kTools));
        ASSERT_EQ(cwdClus(), firstCluster("TOOLS"));
        ASSERT_NO_FATAL_FAILURE(quitThroughMenu());
        box_.runInstructions(kRunInstructions);
        expectAtPrompt();
        EXPECT_EQ(cwdClus(), 0);
        EXPECT_EQ(peek(DOS_CWD_NAME), 0);
    }

    // Criteria 7 (2) and 9: started in TOOLS, back to root by the close box, into GAMES,
    // Quit: TOOLS at the ] prompt. START_NAME holds TOOLS from start-up throughout.
    // Criterion 8: with the restore removed from GUI_QUIT, this test fails (run by hand).
    TEST_F(DrawerTest, QuitRestoresTheDrawerDeskStartedIn)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_, {"OPEN TOOLS\r"}, "/DESK\r"));
        const uint16_t toolsClus = firstCluster("TOOLS");
        ASSERT_EQ(cwdClus(), toolsClus);
        const uint16_t start = lbl("START_NAME");
        auto startName = [&] {
            std::string out;
            for (uint16_t a = start; a < start + 9 && peek(a); ++a) out.push_back(char(peek(a)));
            return out;
        };
        EXPECT_EQ(startName(), "TOOLS");
        ASSERT_NO_FATAL_FAILURE(expectWindow(tools_, "TOOLS", 2, true));
        click(kBoxX, kBoxY);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        ASSERT_EQ(cwdClus(), 0);
        EXPECT_EQ(startName(), "TOOLS");
        ASSERT_NO_FATAL_FAILURE(doubleClick(kGames));
        ASSERT_EQ(cwdClus(), firstCluster("GAMES"));
        ASSERT_EQ(cwdName(), "GAMES");
        ASSERT_NO_FATAL_FAILURE(expectWindow({{"CHESS.PRG", false}}, "GAMES", 1, true));
        EXPECT_EQ(startName(), "TOOLS") << "a drawer change overwrote the saved name";
        ASSERT_NO_FATAL_FAILURE(quitThroughMenu());
        box_.runInstructions(kRunInstructions);
        expectAtPrompt();
        EXPECT_EQ(cwdClus(), toolsClus);
        EXPECT_EQ(cwdName(), "TOOLS");
    }

    // Criterion 10: each drop-down over a drawer's listing, dropped and closed, leaves the
    // window (and the directory) as it was.
    TEST_F(DrawerTest, DroppingAndClosingAMenuOverADrawerLeavesTheWindowUnchanged)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kTools));
        ASSERT_EQ(cwdName(), "TOOLS");
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        for (int i = 0; i < bar_.count; ++i)
        {
            SCOPED_TRACE("title " + bar_.items[size_t(i)].text);
            const Shot before = shot();
            const std::vector<uint8_t> font0 = readFont(9);
            click(titleX(i), bar_.top + 8);
            ASSERT_NE(peek(MENU_OPEN), 0);
            EXPECT_NE(readFont(9), font0) << "the drop-down drew nothing over the window";
            click(600, 380);
            ASSERT_EQ(peek(MENU_OPEN), 0);
            expectSame(before);
        }
        ASSERT_NO_FATAL_FAILURE(expectWindow(tools_, "TOOLS", 2, true));
    }

    // Ruling 121: each drawer change re-lists, so the re-list is timed against the window's
    // budget (500 ms, fails over 1 s): from GUI_CHDIR (the second press's FS_CHDIR) to the
    // window drawn (GUI_IDLE), into a 24-entry drawer and back to a 24-entry root.
    TEST_F(DrawerTest, EachDrawerChangeRelistsWithinTheWindowBudget)
    {
        std::vector<Fat16File> more = fillers(21);           // root: DESK.PRG, 21, SYSTEM, BIG = 24
        for (int i = 0; i < 24; ++i)
        {
            char name[16];
            std::snprintf(name, sizeof name, "FILE%02d.DAT", i);
            more.push_back({name, blob(10), "BIG"});
        }
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        ASSERT_EQ(peek(WIN_N), 24);
        const uint16_t chdir = lbl("GUI_CHDIR");
        auto *cpu = box_.getCpu();
        uint64_t t0 = 0;
        onTick_ = [&] { if (cpu->reg.PC == chdir) t0 = cpu->getCycles(); };
        auto timed = [&](int x, int y, const char *what) {
            click(x, y);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            ASSERT_NE(t0, 0u) << what << ": GUI_CHDIR never ran";
            const uint64_t cycles = cpu->getCycles() - t0;
            std::printf("[ MEASURE ] %s: FS_CHDIR to the 24-entry window drawn: %llu cycles = %.2f ms "
                        "(budget 500 ms, fails over 1 s)\n",
                        what, static_cast<unsigned long long>(cycles), cycles / 4000.0);
            RecordProperty(std::string("relist_cycles_") + what, std::to_string(cycles));
            EXPECT_LE(cycles, 4'000'000u) << "over 1 s: the full-redraw row's failure line";
            t0 = 0;
        };
        const int big = 23;
        click(iconX(big), iconY(big));
        ASSERT_NO_FATAL_FAILURE(timed(iconX(big), iconY(big), "into_drawer"));
        ASSERT_EQ(cwdName(), "BIG");
        EXPECT_EQ(peek(WIN_N), 24);
        ASSERT_NO_FATAL_FAILURE(timed(kBoxX, kBoxY, "back_to_root"));
        onTick_ = nullptr;
        EXPECT_EQ(cwdClus(), 0);
        ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf(more), "Disk", 24));
    }

    // GUI slice 5, the DOS half: a program the desktop launched (GUI_RETURN non-zero)
    // that exits through JMP DOS_WARM brings the desktop back from "/DESK.PRG" in root.
    class ReturnTest : public DeskTest
    {
    protected:
        static constexpr uint16_t DOS_WARM = MFC_DOS_WARM, DOS_CWD_CLUS = MFC_DOS_CWD_CLUS,
                                  DOS_CWD_NAME = MFC_DOS_CWD_NAME;
        static constexpr uint16_t kMark = 0x05FF;     // the state page's unused gap

        // Load address $0800: LDA #flag / STA GUI_RETURN / JMP DOS_WARM.
        static std::vector<uint8_t> exitProgram(uint8_t flag)
        {
            return {0x00, 0x08, 0xA9, flag, 0x8D, 0xF4, 0x02, 0x4C, uint8_t(DOS_WARM & 0xFF), uint8_t(DOS_WARM >> 8)};
        }
        // Load address $0800: LDA #$77 / STA kMark / RTS (lands on DOS_WARM).
        static std::vector<uint8_t> decoyProgram()
        {
            return {0x00, 0x08, 0xA9, 0x77, 0x8D, uint8_t(kMark & 0xFF), uint8_t(kMark >> 8), 0x60};
        }
        std::string cwdName()
        {
            std::string out;
            for (uint16_t a = DOS_CWD_NAME; a < DOS_CWD_NAME + 9 && peek(a); ++a) out.push_back(char(peek(a)));
            return out;
        }
        uint16_t cwdClus() { return uint16_t(peek(DOS_CWD_CLUS) | (peek(DOS_CWD_CLUS + 1) << 8)); }

        // Step until the PC reaches `pc`, or fail after a bounded number of instructions.
        bool runTo(uint16_t pc, long limit = 3'000'000)
        {
            for (long n = 0; n < limit; ++n)
            {
                if (box_.getCpu()->reg.PC == pc) return true;
                box_.runInstructions(1);
            }
            return false;
        }

        void expectMissingDeskLandsAtPrompt(uint8_t flag)
        {
            ASSERT_NO_FATAL_FAILURE(bootFiles({{"BACK.PRG", exitProgram(flag), "TOOLS"},
                                               {"DESK.PRG", decoyProgram(), "TOOLS"}}));
            type("ERASE DESK.PRG\r");
            type("OPEN TOOLS\r");
            ASSERT_EQ(cwdName(), "TOOLS");
            ASSERT_EQ(peek(kMark), 0);
            type("BACK\r");                                // one bounded run: a loop would not reach ]
            EXPECT_EQ(peek(GUI_RETURN), 0);
            EXPECT_EQ(peek(kMark), 0) << "the drawer's decoy DESK.PRG ran";
            EXPECT_EQ(cwdName(), "TOOLS");
            EXPECT_EQ(bank(), 0) << screen();
            EXPECT_NE(screen().rfind("TOOLS]"), std::string::npos) << screen();
        }
    };

    // Criterion 1: the relaunch. DESK is entered with bank 2 mapped and GUI_RETURN 2.
    TEST_F(ReturnTest, AProgramExitingThroughDosWarmWithTheFlagSetRelaunchesDeskWithTwo)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles({{"BACK.PRG", exitProgram(1), ""}}));
        for (char c : std::string("BACK\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_TRUE(runTo(0xB000)) << "DESK was not entered\n" << screen();
        EXPECT_EQ(bank(), 2);
        EXPECT_EQ(peek(GUI_RETURN), 2);
    }

    // Criterion 2: with the flag clear, DOS_WARM lands at ] as before.
    TEST_F(ReturnTest, WithNoFlagTheProgramExitLandsAtThePrompt)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles({{"BACK.PRG", exitProgram(0), ""}}));
        type("BACK\r");
        EXPECT_EQ(peek(GUI_RETURN), 0);
        expectAtPrompt();
    }

    // Criterion 3: no /DESK.PRG in root (a decoy in the drawer we are in): the flag is
    // cleared, the prompt appears within the bound, and the decoy never runs.
    TEST_F(ReturnTest, AMissingRootDeskWithTheFlagOneClearsItAndLandsAtThePrompt)
    {
        expectMissingDeskLandsAtPrompt(1);
    }
    TEST_F(ReturnTest, AMissingRootDeskWithTheFlagTwoClearsItAndLandsAtThePrompt)
    {
        expectMissingDeskLandsAtPrompt(2);
    }

    // Criterion 4: launched from inside a drawer, DESK is still reached and the drawer
    // is the one the program was launched from.
    TEST_F(ReturnTest, TheHookRunsDeskFromRootAndLeavesTheCurrentDrawer)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles({{"BACK.PRG", exitProgram(1), "TOOLS"}}));
        type("OPEN TOOLS\r");
        ASSERT_EQ(cwdName(), "TOOLS");
        const uint16_t clus = cwdClus();
        ASSERT_NE(clus, 0);
        for (char c : std::string("BACK\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_TRUE(runTo(0xB000)) << "DESK was not entered\n" << screen();
        EXPECT_EQ(peek(GUI_RETURN), 2);
        EXPECT_EQ(cwdName(), "TOOLS");
        EXPECT_EQ(cwdClus(), clus);
    }

    // Criterion 5: STOP, then Q in the monitor, lands at ] and does not relaunch DESK.
    TEST_F(ReturnTest, StopThenQuitInTheMonitorDoesNotRelaunchDesk)
    {
        ASSERT_NO_FATAL_FAILURE(boot());
        poke(GUI_RETURN, 1);
        box_.getCpu()->requestNmi();
        box_.runInstructions(kRunInstructions);
        ASSERT_EQ(peek(GUI_RETURN), 0);
        type("Q\r");
        EXPECT_EQ(peek(GUI_RETURN), 0);
        expectAtPrompt();
    }

    // GUI slice 5, the desktop half: a double-click on a .PRG's icon runs it on a text
    // screen, and an RTS or a JMP DOS_WARM brings the desktop back on the drawer it was
    // launched from (src/kernel/gui/gui.asm, GUI_LAUNCH; docs/gui_os_design.md,
    // "Launching a .PRG and returning").
    class LaunchTest : public DrawerTest
    {
    protected:
        static constexpr uint16_t DOS_WARM = MFC_DOS_WARM, kMark = 0x8000, CURSOR_X = 0x0276, CURSOR_Y = 0x0277,
                                  K_RASTER_IRQ = 0xFF45, K_CLEAR_SCREEN = 0xFF0C, VREG_CMD = 0xFE32,
                                  kStartName = 0x02F5;
        static constexpr uint8_t kCmdFontReset = 0x0A, kTrash = 0xE5;

        // A .PRG: the load address, then the body.
        static std::vector<uint8_t> prg(uint16_t at, const std::vector<uint8_t> &body)
        {
            std::vector<uint8_t> out = {uint8_t(at & 0xFF), uint8_t(at >> 8)};
            out.insert(out.end(), body.begin(), body.end());
            return out;
        }
        // The way out: RTS, or JMP DOS_WARM.
        static std::vector<uint8_t> exitBy(bool rts)
        {
            if (rts) return {0x60};
            return {0x4C, uint8_t(DOS_WARM & 0xFF), uint8_t(DOS_WARM >> 8)};
        }
        // LDA #$77 / STA kMark, then the exit (at offset 5), then `pad` NOPs.
        static std::vector<uint8_t> markBody(bool rts, size_t pad = 0)
        {
            std::vector<uint8_t> b = {0xA9, 0x77, 0x8D, uint8_t(kMark & 0xFF), uint8_t(kMark >> 8)};
            for (uint8_t v : exitBy(rts)) b.push_back(v);
            b.insert(b.end(), pad, 0xEA);
            return b;
        }
        // Every byte of $0400-$07FF set to kTrash, then LDA #$77 / STA kMark, then the exit
        // (at offset 24).
        static std::vector<uint8_t> trashBody(bool rts)
        {
            std::vector<uint8_t> b = {0xA2, 0x00, 0xA9, kTrash, 0x9D, 0x00, 0x04, 0x9D, 0x00, 0x05,
                                      0x9D, 0x00, 0x06, 0x9D, 0x00, 0x07, 0xE8, 0xD0, 0xEF,
                                      0xA9, 0x77, 0x8D, uint8_t(kMark & 0xFF), uint8_t(kMark >> 8)};
            for (uint8_t v : exitBy(rts)) b.push_back(v);
            return b;
        }

        std::string startName()
        {
            std::string out;
            for (uint16_t a = kStartName; a < kStartName + 9 && peek(a); ++a) out.push_back(char(peek(a)));
            return out;
        }
        void setStartName(const std::string &n)
        {
            for (uint16_t i = 0; i < 9; ++i) poke(uint16_t(kStartName + i), i < n.size() ? uint8_t(n[i]) : 0);
        }
        // From the ] prompt: run `cmd` (DESK) and run it to its idle loop.
        void startDesk(const std::string &cmd)
        {
            type(cmd);
            ASSERT_EQ(bank(), 2) << screen();
            ASSERT_NO_FATAL_FAILURE(startClock());
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
        }

        // What one launch saw.
        struct Run
        {
            bool entered = false, exited = false, reentered = false;
            int returnAtEntry = -1;          // GUI_RETURN at DESK's entry ($B000) after the exit
            uint64_t exitCycle = 0, returnCycles = 0;
            std::string order;               // R: K_RASTER_IRQ 0, F: kCmdFontReset, C: K_CLEAR_SCREEN
        };
        // Double-click slot k, whose program is entered at `entry` and leaves by the
        // instruction at `exitPc`; step until the desktop is back at GUI_IDLE. `atEntry`
        // runs once as the program is entered, `atExit` as it leaves.
        Run launchSlot(int k, uint16_t entry, uint16_t exitPc, std::function<void()> atEntry = nullptr,
                       std::function<void()> atExit = nullptr)
        {
            Run r;
            auto *cpu = box_.getCpu();
            onTick_ = [&] {
                const uint16_t pc = cpu->reg.PC;
                if (!r.entered)
                {
                    if (pc == K_RASTER_IRQ && cpu->reg.A == 0 && cpu->reg.X == 0) r.order += 'R';
                    if (pc == K_CLEAR_SCREEN) r.order += 'C';
                    if (peek(pc) == 0x8D && peek(uint16_t(pc + 1)) == (VREG_CMD & 0xFF) &&
                        peek(uint16_t(pc + 2)) == (VREG_CMD >> 8) && cpu->reg.A == kCmdFontReset)
                        r.order += 'F';
                    if (pc == entry)
                    {
                        r.entered = true;
                        if (atEntry) atEntry();
                    }
                }
                else if (!r.exited)
                {
                    if (pc == exitPc)
                    {
                        r.exited = true;
                        r.exitCycle = cpu->getCycles();
                        if (atExit) atExit();
                    }
                }
                else if (!r.reentered && pc == 0xB000)
                {
                    r.reentered = true;
                    r.returnAtEntry = peek(GUI_RETURN);
                }
            };
            click(iconX(k), iconY(k));
            click(iconX(k), iconY(k));
            for (long n = 0; !(r.exited && cpu->reg.PC == idle_); ++n)
            {
                if (n > 40'000'000L) { ADD_FAILURE() << "the desktop never came back to GUI_IDLE"; break; }
                tick();
            }
            if (r.exited) r.returnCycles = cpu->getCycles() - r.exitCycle;
            onTick_ = nullptr;
            return r;
        }

        // Whether a double-click on slot k reached GUI_LAUNCH, and what it changed:
        // the screen and font sets 0-8 (but for slot k's highlight), the bands, user RAM and
        // GUI_RETURN all as before.
        void expectRefused(int k)
        {
            const Shot before = shot();
            std::vector<uint8_t> bands, ram;
            for (uint16_t a = BAND_SET; a < BAND_SET + 16; ++a) bands.push_back(peek(a));
            for (uint32_t a = 0x0800; a <= 0x87FF; ++a) ram.push_back(peek(uint16_t(a)));
            bool loader = false;
            const uint16_t at = lbl("GUI_LAUNCH");
            onTick_ = [&] { if (box_.getCpu()->reg.PC == at) loader = true; };
            ASSERT_NO_FATAL_FAILURE(doubleClick(k));
            runFrames(40);
            onTick_ = nullptr;
            EXPECT_TRUE(loader) << "the double-click never reached GUI_LAUNCH";
            EXPECT_EQ(peek(GUI_RETURN), 0);
            EXPECT_EQ(peek(kMark), 0) << "the program ran";
            EXPECT_EQ(bank(), 2);
            std::vector<uint8_t> bands2, ram2;
            for (uint16_t a = BAND_SET; a < BAND_SET + 16; ++a) bands2.push_back(peek(a));
            for (uint32_t a = 0x0800; a <= 0x87FF; ++a) ram2.push_back(peek(uint16_t(a)));
            EXPECT_EQ(bands2, bands) << "BAND_SET changed";
            EXPECT_TRUE(ram2 == ram) << "user RAM $0800-$87FF changed";
            expectSameButHighlight(before, k);
        }

        // Root: DESK.PRG, SYSTEM, TOOLS, GAMES. TOOLS: NOTES.TXT; GAMES: the program.
        std::vector<Fat16File> drawers(const std::vector<uint8_t> &program)
        {
            return {{"NOTES.TXT", blob(3), "TOOLS"}, {"PROG.PRG", program, "GAMES"}};
        }
        static constexpr int kToolsSlot = 2, kGamesSlot = 3;
        const std::vector<Entry> games_ = {{"PROG.PRG", false}};
    };

    // Criterion 1: the launch. DESK tears down as Quit does (K_RASTER_IRQ 0, then the font
    // reset, then K_CLEAR_SCREEN), GUI_RETURN is 1, and the program, loaded at its header
    // address, starts on a cleared text screen in the default colours with the cursor home.
    TEST_F(LaunchTest, ADoubleClickOnAPrgRunsItOnAClearedTextScreen)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"PROG.PRG", prg(0x0800, markBody(true)), ""}}));
        const int slot = 1;                                   // DESK.PRG, PROG.PRG, SYSTEM
        bool blank = false, cursorHome = false, cp437 = false;
        int flag = -1, mapped = -1, raster = -1, sprite = -1;
        std::vector<uint8_t> body;
        const Run r = launchSlot(slot, 0x0800, 0x0805, [&] {
            flag = peek(GUI_RETURN);
            mapped = bank();
            raster = peek(VIC::kRegRasterCtl) & VIC::kRasterEnable;
            sprite = peek(kSpr16YHi) & kSprEnable;
            blank = true;
            for (int cy = 0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx)
                    if (box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy)) != ' ' || colour(cx, cy) != 0x02)
                        blank = false;
            uint16_t idx = 0xFFFF;
            bool hidden = true;
            box_.getVideoChip()->getCursorCell(idx, hidden);
            cursorHome = peek(CURSOR_X) == 0 && peek(CURSOR_Y) == 0 && idx == 0 && !hidden;
            cp437 = true;
            for (int set = 0; set < 16; ++set) cp437 = cp437 && setAIsCp437(set);
            for (uint16_t a = 0x0800; a < 0x0806; ++a) body.push_back(peek(a));
        });
        ASSERT_TRUE(r.entered) << "the program was never entered";
        EXPECT_EQ(r.order, "RFC") << "the teardown, in order: K_RASTER_IRQ 0, kCmdFontReset, K_CLEAR_SCREEN";
        EXPECT_EQ(flag, 1) << "GUI_RETURN as the program starts";
        EXPECT_EQ(mapped, 2);
        EXPECT_EQ(raster, 0) << "the raster interrupt is still on";
        EXPECT_EQ(sprite, 0) << "the pointer sprite is still shown";
        EXPECT_TRUE(blank) << "not a cleared screen in the default colours ($02)";
        EXPECT_TRUE(cursorHome) << "the cursor is not home and shown";
        EXPECT_TRUE(cp437) << "a font set is not CP437";
        EXPECT_EQ(body, markBody(true)) << "the body is not at its header address";
        EXPECT_EQ(peek(kMark), 0x77) << "the program did not run";
    }

    // Criteria 2 and 8: the RTS path, launched from a drawer. DESK re-enters its cold start
    // with GUI_RETURN 2, the flag is 0 at GUI_IDLE, and the redrawn window lists the drawer.
    TEST_F(LaunchTest, AProgramEndingInRtsBringsTheDesktopBackOnItsDrawer)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(drawers(prg(0x0800, markBody(true)))));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kGamesSlot));
        ASSERT_EQ(cwdName(), "GAMES");
        const Run r = launchSlot(0, 0x0800, 0x0805);
        ASSERT_TRUE(r.entered && r.exited) << "the program did not run to its RTS";
        EXPECT_EQ(peek(kMark), 0x77);
        EXPECT_TRUE(r.reentered) << "DESK's cold start was not re-entered";
        EXPECT_EQ(r.returnAtEntry, 2) << "GUI_RETURN as DESK re-enters";
        EXPECT_EQ(peek(GUI_RETURN), 0) << "GUI_RETURN at GUI_IDLE";
        EXPECT_EQ(bank(), 2);
        EXPECT_EQ(cwdName(), "GAMES");
        ASSERT_NO_FATAL_FAILURE(expectWindow(games_, "GAMES", 1, true));
        std::printf("[ MEASURE ] RTS path: program exit to GUI_IDLE: %llu cycles = %.2f ms\n",
                    static_cast<unsigned long long>(r.returnCycles), r.returnCycles / 4000.0);
        RecordProperty("return_cycles_rts", std::to_string(r.returnCycles));
    }

    // Criteria 3 and 8: the JMP DOS_WARM path. The DOS hook runs /DESK.PRG, DESK enters with
    // GUI_RETURN 2, the flag is 0 at GUI_IDLE, and the window lists the launch drawer.
    TEST_F(LaunchTest, AProgramEndingInJmpDosWarmBringsTheDesktopBackOnItsDrawer)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(drawers(prg(0x0800, markBody(false)))));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kGamesSlot));
        ASSERT_EQ(cwdName(), "GAMES");
        const Run r = launchSlot(0, 0x0800, 0x0805);
        ASSERT_TRUE(r.entered && r.exited) << "the program did not reach its JMP DOS_WARM";
        EXPECT_EQ(peek(kMark), 0x77);
        EXPECT_TRUE(r.reentered) << "DESK was not entered again";
        EXPECT_EQ(r.returnAtEntry, 2) << "GUI_RETURN as DESK enters";
        EXPECT_EQ(peek(GUI_RETURN), 0) << "GUI_RETURN at GUI_IDLE";
        EXPECT_EQ(bank(), 2);
        EXPECT_EQ(cwdName(), "GAMES");
        ASSERT_NO_FATAL_FAILURE(expectWindow(games_, "GAMES", 1, true));
        std::printf("[ MEASURE ] JMP DOS_WARM path: program exit to GUI_IDLE: %llu cycles = %.2f ms\n",
                    static_cast<unsigned long long>(r.returnCycles), r.returnCycles / 4000.0);
        RecordProperty("return_cycles_dos_warm", std::to_string(r.returnCycles));
    }

    // Criterion 4: a body starting below $0800 is refused before teardown.
    TEST_F(LaunchTest, ABodyStartingBelow0800IsRefusedBeforeTeardown)
    {
        std::vector<uint8_t> body = {0xEA};                  // $07FF, then the marker at $0800
        for (uint8_t v : markBody(true)) body.push_back(v);
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"LOW.PRG", prg(0x07FF, body), ""}}));
        expectRefused(1);
    }

    // Criterion 4: a body that would pass $87FF (17 bytes from $87F0, last at $8800) is refused.
    TEST_F(LaunchTest, ABodyPassing87FFIsRefusedBeforeTeardown)
    {
        const std::vector<uint8_t> body = markBody(true, 11);
        ASSERT_EQ(body.size(), 17u);
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"HIGH.PRG", prg(0x87F0, body), ""}}));
        expectRefused(1);
    }

    // Criterion 4, the accepted edges: a body starting exactly at $0800 and one ending
    // exactly at $87FF (16 bytes from $87F0) are each loaded and run.
    TEST_F(LaunchTest, BodiesStartingAt0800AndEndingAt87FFAreLoadedAndRun)
    {
        const std::vector<uint8_t> hi = markBody(true, 10);
        ASSERT_EQ(hi.size(), 16u);
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"EDGEHI.PRG", prg(0x87F0, hi), ""},
                                            {"EDGELO.PRG", prg(0x0800, markBody(true)), ""}}));
        struct Edge { int slot; uint16_t at; size_t len; };
        for (const Edge e : {Edge{1, 0x87F0, 16}, Edge{2, 0x0800, 6}})
        {
            SCOPED_TRACE("load address " + std::to_string(e.at));
            poke(kMark, 0);
            std::vector<uint8_t> loaded;
            const Run r = launchSlot(e.slot, e.at, uint16_t(e.at + 5), [&] {
                for (uint16_t a = e.at; a < e.at + e.len; ++a) loaded.push_back(peek(a));
            });
            ASSERT_TRUE(r.entered && r.exited) << "not run";
            EXPECT_EQ(loaded.size(), e.len);
            EXPECT_EQ(peek(kMark), 0x77);
            EXPECT_EQ(peek(GUI_RETURN), 0);
            ASSERT_NO_FATAL_FAILURE(expectWindow(rootOf({{"EDGEHI.PRG", {}, ""}, {"EDGELO.PRG", {}, ""}}), "Disk", 4));
        }
    }

    // Criterion 7: a double-click on a file that is not a .PRG (.TXT, .BAS, another type)
    // never reaches the loader and changes nothing; one on a drawer still opens it.
    TEST_F(LaunchTest, ADoubleClickOnAFileThatIsNotAPrgDoesNothingAndADrawerStillOpens)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"HELLO.TXT", blob(30), ""}, {"GAME.BAS", blob(30), ""},
                                            {"DATA.BIN", blob(30), ""}, {"NOTES.TXT", blob(3), "TOOLS"}}));
        bool loader = false;
        const uint16_t at = lbl("GUI_LAUNCH");
        onTick_ = [&] { if (box_.getCpu()->reg.PC == at) loader = true; };
        const Shot before = shot();
        for (int k : {1, 2, 3})
        {
            SCOPED_TRACE("slot " + std::to_string(k));
            ASSERT_NO_FATAL_FAILURE(doubleClick(k));
            runFrames(40);
            EXPECT_EQ(peek(lbl("DC_SLOT")), 0xFF);
            EXPECT_EQ(peek(GUI_RETURN), 0);
            expectSameButHighlight(before, k);
        }
        EXPECT_FALSE(loader) << "a double-click on a file that is not a .PRG reached GUI_LAUNCH";
        ASSERT_NO_FATAL_FAILURE(doubleClick(5));             // DESK.PRG, 3 files, SYSTEM, TOOLS
        onTick_ = nullptr;
        EXPECT_FALSE(loader);
        EXPECT_EQ(cwdName(), "TOOLS");
        ASSERT_NO_FATAL_FAILURE(expectWindow({{"NOTES.TXT", false}}, "TOOLS", 1, true));
    }

    // Criterion 5: START_NAME is page 2's $02F5-$02FD, and survives a program that writes
    // all of $0400-$07FF. DESK starts in TOOLS, goes to GAMES by root, and runs the program
    // there; after it returns, Quit lands in TOOLS. One test per return path.
    class StartNameTest : public LaunchTest
    {
    protected:
        void survives(bool rts)
        {
            ASSERT_NO_FATAL_FAILURE(bootWindow(drawers(prg(0x0800, trashBody(rts))), {"OPEN TOOLS\r"}, "/DESK\r"));
            EXPECT_EQ(lbl("START_NAME"), 0x02F5);
            // Read where the build put it (its label), so a START_NAME moved back into the
            // state page fails on what Quit restores, not only on the address above.
            const uint16_t at = lbl("START_NAME");
            auto saved = [&] {
                std::string out;
                for (uint16_t a = at; a < at + 9 && peek(a); ++a) out.push_back(char(peek(a)));
                return out;
            };
            ASSERT_EQ(cwdName(), "TOOLS");
            ASSERT_EQ(saved(), "TOOLS");
            click(kBoxX, kBoxY);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            ASSERT_EQ(cwdClus(), 0);
            ASSERT_NO_FATAL_FAILURE(doubleClick(kGamesSlot));
            ASSERT_EQ(cwdName(), "GAMES");
            bool trashed = false;
            const Run r = launchSlot(0, 0x0800, 0x0818, nullptr, [&] {
                trashed = true;
                for (uint16_t a = 0x0400; a < 0x0800; ++a) trashed = trashed && peek(a) == kTrash;
            });
            ASSERT_TRUE(r.entered && r.exited) << "the program did not run to its exit";
            EXPECT_TRUE(trashed) << "the program did not overwrite all of $0400-$07FF";
            EXPECT_EQ(r.returnAtEntry, 2);
            EXPECT_EQ(cwdName(), "GAMES");
            EXPECT_EQ(saved(), "TOOLS");
            ASSERT_NO_FATAL_FAILURE(quitThroughMenu());
            box_.runInstructions(kRunInstructions);
            expectAtPrompt();
            EXPECT_EQ(cwdName(), "TOOLS") << "Quit did not restore the drawer DESK first started in";
            EXPECT_EQ(cwdClus(), firstCluster("TOOLS"));
        }
    };

    TEST_F(StartNameTest, StartNameSurvivesAProgramThatOverwritesTheStatePageByRts)
    {
        survives(true);
    }
    TEST_F(StartNameTest, StartNameSurvivesAProgramThatOverwritesTheStatePageByDosWarm)
    {
        survives(false);
    }

    // Criterion 6: the cold-start rule. Entered with GUI_RETURN 2, DESK keeps START_NAME and
    // clears the flag; with 0 or 1 it saves START_NAME fresh from DOS_CWD_NAME, flag 0.
    TEST_F(LaunchTest, ColdStartWithTwoKeepsStartNameAndClearsTheFlag)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles(drawers(prg(0x0800, markBody(true)))));
        type("OPEN TOOLS\r");
        setStartName("GAMES");
        poke(GUI_RETURN, 2);
        ASSERT_NO_FATAL_FAILURE(startDesk("/DESK\r"));
        EXPECT_EQ(cwdName(), "TOOLS");
        EXPECT_EQ(startName(), "GAMES") << "START_NAME was saved fresh";
        EXPECT_EQ(peek(GUI_RETURN), 0);
    }

    TEST_F(LaunchTest, ColdStartWithZeroOrOneSavesStartNameFresh)
    {
        for (uint8_t flag : {uint8_t(0), uint8_t(1)})
        {
            SCOPED_TRACE("GUI_RETURN " + std::to_string(flag));
            ASSERT_NO_FATAL_FAILURE(bootFiles(drawers(prg(0x0800, markBody(true)))));
            type("OPEN TOOLS\r");
            setStartName("GAMES");
            poke(GUI_RETURN, flag);
            ASSERT_NO_FATAL_FAILURE(startDesk("/DESK\r"));
            EXPECT_EQ(startName(), "TOOLS");
            EXPECT_EQ(peek(GUI_RETURN), 0);
        }
    }

    // Criterion 6: STOP and RESET clear GUI_RETURN, so DESK typed after either saves fresh.
    TEST_F(LaunchTest, AfterStopTypingDeskSavesStartNameFresh)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles(drawers(prg(0x0800, markBody(true)))));
        setStartName("GAMES");
        poke(GUI_RETURN, 2);
        box_.getCpu()->requestNmi();
        box_.runInstructions(kRunInstructions);
        ASSERT_EQ(bank(), 4) << "STOP did not break to the monitor";
        type("Q\r");
        type("OPEN TOOLS\r");
        ASSERT_EQ(cwdName(), "TOOLS");
        ASSERT_EQ(startName(), "GAMES") << "STOP cleared START_NAME: this test proves nothing";
        ASSERT_NO_FATAL_FAILURE(startDesk("/DESK\r"));
        EXPECT_EQ(startName(), "TOOLS");
        EXPECT_EQ(peek(GUI_RETURN), 0);
    }

    TEST_F(LaunchTest, AfterResetTypingDeskSavesStartNameFresh)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles(drawers(prg(0x0800, markBody(true)))));
        setStartName("GAMES");
        poke(GUI_RETURN, 2);
        box_.reset();
        box_.runInstructions(kBootInstructions);
        ASSERT_NE(screen().find("OPERATIONAL"), std::string::npos) << screen();
        ASSERT_EQ(peek(GUI_RETURN), 0);
        type("OPEN TOOLS\r");
        ASSERT_EQ(startName(), "GAMES") << "RESET cleared START_NAME: this test proves nothing";
        ASSERT_NO_FATAL_FAILURE(startDesk("/DESK\r"));
        EXPECT_EQ(startName(), "TOOLS");
        EXPECT_EQ(peek(GUI_RETURN), 0);
    }

    // ---- a .PRG's GUI header: its own icon and display name in the window ---------------
    // GUI slice 6, bd_6502kern-kra: docs/gui_os_design.md, Question 5 ("Decorate") and
    // Question 6 ("The file layout"). Every test has a .PRG with a valid header in the window.

    class HeaderTest : public LaunchTest
    {
    protected:
        void SetUp() override
        {
            LaunchTest::SetUp();
            labels_ = readLabels(GUI_LBL_PATH);             // the header's offsets, before a boot
        }
        size_t off(const char *name) { return labels_.at(name); }

        // A headed .PRG as stored, header bytes at the module's own offsets: loaded at
        // $0800, its JMP to `code`, which follows the header. `seed` makes its glyphs.
        std::vector<uint8_t> headed(const std::string &display, uint8_t seed, const std::vector<uint8_t> &code = {})
        {
            std::vector<uint8_t> f(off("HDR_CODE"), 0);
            f[1] = 0x08;
            const uint16_t entry = uint16_t(0x0800 + off("HDR_CODE") - 2);
            f[off("HDR_JMP")] = 0x4C;
            f[off("HDR_JMP") + 1] = uint8_t(entry & 0xFF);
            f[off("HDR_JMP") + 2] = uint8_t(entry >> 8);
            std::memcpy(&f[off("HDR_MAGIC")], "GUI", 3);
            f[off("HDR_VERSION")] = uint8_t(off("HDR_FORMAT"));
            f[off("HDR_ICON_W")] = f[off("HDR_ICON_H")] = uint8_t(off("HDR_CELLS"));
            const uint8_t attrs[4] = {0x1E, 0x2D, 0x3C, 0x4B};
            std::memcpy(&f[off("HDR_ATTRS")], attrs, 4);
            for (size_t i = 0; i < 64; ++i) f[off("HDR_GLYPHS") + i] = uint8_t(seed + i * 7);
            std::memcpy(&f[off("HDR_NAME")], display.data(), std::min<size_t>(display.size(), 16));
            f.insert(f.end(), code.begin(), code.end());
            return f;
        }

        // Slot k's label row, its 12 cells: exactly `label`, centred, on background.
        void expectLabelRow(const std::vector<uint8_t> &font, int k, const std::string &label)
        {
            std::vector<uint8_t> want(size_t(640) * 400, 0);
            render(want, label, labelPen(k, label), slotY(k) + 2);
            long wrong = 0;
            for (int y = (slotY(k) + 2) * 16; y < (slotY(k) + 3) * 16; ++y)
                for (int x = slotX(k) * 8; x < (slotX(k) + kSlotW) * 8; ++x)
                    wrong += planePixel(font, x, y) != want[size_t(y) * 640 + size_t(x)];
            EXPECT_EQ(wrong, 0) << "slot " << k << "'s label is not \"" << label << "\"";
        }
        void expectSlot(int k, const std::vector<uint8_t> &glyphs, const std::vector<uint8_t> &attrs,
                        const std::string &label)
        {
            const std::vector<uint8_t> font = readFont(9);
            EXPECT_EQ(iconAt(font, slotX(k) + kIconDx, slotY(k)), glyphs) << "slot " << k << "'s icon glyphs";
            for (int q = 0; q < 4; ++q)
                EXPECT_EQ(colour(slotX(k) + kIconDx + q % 2, slotY(k) + q / 2), attrs[size_t(q)])
                    << "slot " << k << "'s attribute " << q;
            expectLabelRow(font, k, label);
        }
        void expectHeader(int k, const std::vector<uint8_t> &file, const std::string &label)
        {
            const auto g = file.begin() + long(off("HDR_GLYPHS")), a = file.begin() + long(off("HDR_ATTRS"));
            expectSlot(k, std::vector<uint8_t>(g, g + 64), std::vector<uint8_t>(a, a + 4), label);
        }
        void expectDefault(int k, const std::string &name)
        {
            expectSlot(k, romIcon(kProgram), std::vector<uint8_t>(4, kWinAttr), name);
        }

        // Root: DESK.PRG, BAD*.PRG, GOOD.PRG, SYSTEM. The bad files keep the default icon
        // and their 8.3 names, the good one after them shows its own, and DESK still runs.
        void expectBadFilesKeepTheDefault(const std::vector<std::vector<uint8_t>> &bad)
        {
            const std::vector<uint8_t> good = headed("Good App", 3);
            std::vector<Fat16File> more;
            for (size_t i = 0; i < bad.size(); ++i)
                more.push_back({"BAD" + std::to_string(i) + ".PRG", bad[i], ""});
            more.push_back({"GOOD.PRG", good, ""});
            ASSERT_NO_FATAL_FAILURE(bootWindow(more));
            for (size_t i = 0; i < bad.size(); ++i)
            {
                SCOPED_TRACE("bad file " + std::to_string(i));
                expectDefault(int(i) + 1, "BAD" + std::to_string(i) + ".PRG");
            }
            expectHeader(int(bad.size()) + 1, good, "Good App");
            click(titleX(0), 8);
            EXPECT_NE(peek(MENU_OPEN), 0) << "File did not drop";
            click(600, 380);
            EXPECT_EQ(peek(MENU_OPEN), 0);
            EXPECT_EQ(bank(), 2);
        }

        // Sixteen of the widest letter, and the prefix of them that fits a slot.
        std::string wide() const { return std::string(16, 'W'); }
        std::string clippedWide() { return std::string(size_t(kSlotW * 8 / font_.width('W')), 'W'); }

        // Quit, start DESK again and run it to idle, with `watch` after every instruction.
        void restartWatching(std::function<void()> watch)
        {
            ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(0, "DESK\r"));
            onTick_ = std::move(watch);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            onTick_ = nullptr;
        }
    };

    TEST_F(HeaderTest, AHeadedPrgShowsItsIconAttributesAndDisplayName)
    {
        const std::string narrow = "illiilliilliilli";      // 16 bytes, no NUL, and it fits
        const std::vector<uint8_t> a = headed("Paint Shop", 1, std::vector<uint8_t>(40, 0xEA)),
                                   b = headed(narrow, 90);
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"PAINT.PRG", a, ""}, {"THIN.PRG", b, ""}}));
        ASSERT_LE(textWidth(narrow), kSlotW * 8);
        expectHeader(1, a, "Paint Shop");
        expectHeader(2, b, narrow);
        expectDefault(0, "DESK.PRG");                       // no header of its own
    }

    TEST_F(HeaderTest, APrgWithoutTheGuiMagicShowsTheDefaultIconAndItsFileName)
    {
        std::vector<uint8_t> bad = headed("Not Shown", 40);
        bad[off("HDR_MAGIC") + 2] = 'X';
        expectBadFilesKeepTheDefault({bad});
    }

    TEST_F(HeaderTest, APrgOfAnotherHeaderVersionShowsTheDefaultIconAndItsFileName)
    {
        std::vector<uint8_t> bad = headed("Not Shown", 40);
        bad[off("HDR_VERSION")] = 2;
        expectBadFilesKeepTheDefault({bad});
    }

    TEST_F(HeaderTest, APrgShorterThanTheHeaderShowsTheDefaultIconAndItsFileName)
    {
        std::vector<uint8_t> cut = headed("Not Shown", 40);
        cut.resize(off("HDR_CODE") - 1);                    // one byte short, all the glyphs there
        expectBadFilesKeepTheDefault({cut, {0x00, 0x08, 0x60}});
    }

    TEST_F(HeaderTest, APrgWhoseIconIsNot2By2ShowsTheDefaultIconAndItsFileName)
    {
        std::vector<uint8_t> wider = headed("Not Shown", 40), shorter = headed("Not Shown", 50);
        wider[off("HDR_ICON_W")] = 3;
        shorter[off("HDR_ICON_H")] = 1;
        expectBadFilesKeepTheDefault({wider, shorter});
    }

    // A valid header with an empty display name: its own icon over the file's 8.3 name.
    TEST_F(HeaderTest, APrgWithAnEmptyDisplayNameKeepsItsFileName)
    {
        const std::vector<uint8_t> blank = headed("", 40), good = headed("Good App", 3);
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"BLANK.PRG", blank, ""}, {"GOOD.PRG", good, ""}}));
        expectHeader(1, blank, "BLANK.PRG");
        expectHeader(2, good, "Good App");
    }

    // The window is whole, every icon default and every name 8.3, when the first file is
    // opened; the opens follow the enumerate pass; each reads at most the header and closes;
    // and no byte of user RAM changes while the window is built.
    TEST_F(HeaderTest, TheWindowIsWholeBeforeAnyFileIsOpenedAndNoUserRamChanges)
    {
        const std::vector<uint8_t> a = headed("Paint Shop", 1, std::vector<uint8_t>(600, 0xEA)),
                                   b = headed("illiilliilliilli", 90);
        const std::vector<Fat16File> more = {{"PAINT.PRG", a, ""}, {"THIN.PRG", b, ""}, {"TINY.PRG", blob(10), ""}};
        ASSERT_NO_FATAL_FAILURE(bootWindow(more));
        const std::vector<Entry> want = rootOf(more);
        auto *cpu = box_.getCpu();
        const uint16_t window = lbl("GUI_DIR_WINDOW");
        bool building = false, looked = false, wasInIrq = false;
        std::string calls;                                  // N FS_DIR_NEXT, O open, g getb, C close
        std::vector<uint8_t> ram;
        auto userRam = [&] {
            std::vector<uint8_t> out;
            for (uint32_t at = 0x0800; at <= 0x87FF; ++at) out.push_back(peek(uint16_t(at)));
            return out;
        };
        ASSERT_NO_FATAL_FAILURE(restartWatching([&] {
            const uint16_t pc = cpu->reg.PC;
            if (!building && pc == window) { building = true; ram = userRam(); }
            // An interrupt taken before an instruction shows its address twice: once
            // before the entry, once after the RTI. Count the first only.
            const bool returned = wasInIrq && !inIrq_;
            wasInIrq = inIrq_;
            if (!building || returned) return;
            if (pc == 0xAF12) calls += 'N';
            if (pc == 0xAF06) calls += 'g';
            if (pc == 0xAF0C) calls += 'C';
            if (pc == 0xAF03)
            {
                calls += 'O';
                if (!looked)
                {
                    looked = true;
                    SCOPED_TRACE("at the first FS_OPEN");
                    expectWindow(want, "Disk", int(want.size()), false, false);
                }
            }
        }));
        ASSERT_TRUE(building && looked) << "no file was opened while the window was built";
        EXPECT_TRUE(userRam() == ram) << "user RAM $0800-$87FF changed";
        const size_t first = calls.find('O');
        EXPECT_EQ(calls.find('N', first), std::string::npos) << "FS_DIR_NEXT after an FS_OPEN: " << calls;
        int opens = 0;
        for (size_t at = first; at < calls.size(); ++opens)
        {
            ASSERT_EQ(calls[at], 'O') << calls;
            const size_t close = calls.find('C', at);
            ASSERT_NE(close, std::string::npos) << "an open file was not closed: " << calls;
            EXPECT_EQ(calls.substr(at + 1, close - at - 1), std::string(close - at - 1, 'g')) << calls;
            EXPECT_LE(close - at - 1, off("HDR_CODE")) << "read past the header";
            at = close + 1;
        }
        EXPECT_EQ(opens, 2) << "one open for each .PRG long enough for a header";
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        expectHeader(1, a, "Paint Shop");
        expectHeader(2, b, "illiilliilliilli");
    }

    // Root: DESK.PRG, GOOD.PRG, WIDE.PRG, SYSTEM: an undecorated slot is right of WIDE's.
    TEST_F(HeaderTest, ASixteenByteNameOfTheWidestLettersDrawsNothingOutsideItsSlot)
    {
        const std::vector<uint8_t> good = headed("Good App", 3), w = headed(wide(), 60);
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"GOOD.PRG", good, ""}, {"WIDE.PRG", w, ""}}));
        for (int c = 'A'; c <= 'z'; ++c)                    // no letter is wider than 'W'
            if (std::isalpha(c)) ASSERT_LE(font_.width(c), font_.width('W'));
        ASSERT_GT(textWidth(wide()), kSlotW * 8);
        const uint16_t at = lbl("WIN_DECORATE");
        std::vector<uint8_t> before;
        ASSERT_NO_FATAL_FAILURE(restartWatching([&] {
            if (box_.getCpu()->reg.PC == at) before = readFont(9);
        }));
        ASSERT_FALSE(before.empty()) << "the decorate pass never ran";
        const std::vector<uint8_t> after = readFont(9);
        auto inSlot = [](int k, int x, int y) {
            return x >= slotX(k) * 8 && x < (slotX(k) + kSlotW) * 8 && y >= slotY(k) * 16 && y < (slotY(k) + kSlotH) * 16;
        };
        // GOOD's slot is compared too, but for what GOOD itself draws: its icon's 2x2 cells
        // and its label row (both checked below).
        auto drawnByGood = [&](int x, int y) {
            const int cx = x / 8 - slotX(1), cy = y / 16 - slotY(1);
            return inSlot(1, x, y) && (cy == 2 || (cy < 2 && cx >= kIconDx && cx < kIconDx + 2));
        };
        long outside = 0;
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 640; ++x)
                if (y < 16 && x >= kClockCx * 8) continue;      // the clock, first shown in this run
                else if (!drawnByGood(x, y) && !inSlot(2, x, y)) outside += planePixel(after, x, y) != planePixel(before, x, y);
        EXPECT_EQ(outside, 0) << "pixels changed outside WIDE's slot and GOOD's icon and label";
        expectHeader(1, good, "Good App");
        expectHeader(2, w, clippedWide());
    }

    TEST_F(HeaderTest, ASixteenByteNameChangesNoByteAfterWinStr)
    {
        const std::string narrow = "illiilliilliilli";
        const std::vector<uint8_t> w = headed(wide(), 60), thin = headed(narrow, 90);
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"WIDE.PRG", w, ""}, {"THIN.PRG", thin, ""}}));
        constexpr uint16_t WIN_W = 0x04F6;                  // the byte after WIN_STR's 16
        const uint16_t at = lbl("WIN_DECORATE");
        // WIN_W on to the glyph ramp's end, then the listing's records.
        auto bytes = [&] {
            std::vector<uint8_t> out;
            for (uint16_t a = WIN_W; a < 0x0600; ++a) out.push_back(peek(a));
            for (uint16_t a = WIN_REC; a < 0x0800; ++a) out.push_back(peek(a));
            return out;
        };
        std::vector<uint8_t> before;
        ASSERT_NO_FATAL_FAILURE(restartWatching([&] {
            if (box_.getCpu()->reg.PC != at) return;
            poke(WIN_W, 0xA5);
            poke(WIN_W + 1, 0xA5);
            before = bytes();
        }));
        ASSERT_FALSE(before.empty()) << "the decorate pass never ran";
        EXPECT_EQ(bytes(), before) << "a byte past WIN_STR changed";
        expectHeader(1, w, clippedWide());
        expectHeader(2, thin, narrow);
    }

    // The display name is only drawn: the double-click still loads the file by its name.
    TEST_F(HeaderTest, ADoubleClickOnAHeadedPrgRunsTheFileNotItsDisplayName)
    {
        const std::vector<uint8_t> other = headed("Other App", 3),
                                   run = headed("Paint Shop", 120, markBody(true));
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"OTHER.PRG", other, ""}, {"RUNME.PRG", run, ""}}));
        expectHeader(1, other, "Other App");
        expectHeader(2, run, "Paint Shop");
        const uint16_t code = uint16_t(0x0800 + off("HDR_CODE") - 2);
        const Run r = launchSlot(2, 0x0800, uint16_t(code + 5));
        ASSERT_TRUE(r.entered && r.exited) << "the file was not loaded and run";
        EXPECT_EQ(peek(kMark), 0x77);
    }

    // 24 headed files, in a drawer: DESK's entry ($B000) to the window drawn whole with
    // default icons (WIN_DECORATE's entry), under 500 ms, and from there to the last icon
    // filled in (GUI_IDLE), recorded with no budget. Eight phases, as the window's test.
    TEST_F(HeaderTest, TwentyFourHeadedPrgsFillInAfterTheWindowIsDrawnWithinItsBudget)
    {
        std::vector<Fat16File> more;
        std::vector<std::vector<uint8_t>> files;
        for (int i = 0; i < 24; ++i)
        {
            char name[16];
            std::snprintf(name, sizeof name, "PROG%02d.PRG", i);
            files.push_back(headed("App " + std::to_string(i), uint8_t(i * 5 + 1)));
            more.push_back({name, files.back(), "APPS"});
        }
        ASSERT_NO_FATAL_FAILURE(bootWindow(more, {"OPEN APPS\r"}, "/DESK\r"));
        auto *cpu = box_.getCpu();
        const uint16_t at = lbl("WIN_DECORATE");
        uint64_t lo = ~0ull, hi = 0, fillLo = ~0ull, fillHi = 0;
        for (int k = 0; k < 8; ++k)
        {
            SCOPED_TRACE("run " + std::to_string(k));
            ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(k, "/DESK\r"));
            const uint64_t t0 = cpu->getCycles();
            for (long n = 0; cpu->reg.PC != at; ++n)
            {
                ASSERT_LT(n, 20'000'000L) << "the decorate pass never started";
                tick();
            }
            const uint64_t t1 = cpu->getCycles();
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            const uint64_t drawn = t1 - t0, filled = cpu->getCycles() - t1;
            std::printf("[ MEASURE ] 24 headed .PRGs, run %d: window drawn %llu cycles = %.2f ms, icons filled %llu cycles = %.2f ms\n",
                        k, static_cast<unsigned long long>(drawn), drawn / 4000.0,
                        static_cast<unsigned long long>(filled), filled / 4000.0);
            lo = std::min(lo, drawn);
            hi = std::max(hi, drawn);
            fillLo = std::min(fillLo, filled);
            fillHi = std::max(fillHi, filled);
            EXPECT_EQ(peek(WIN_N), 24);
        }
        std::printf("[ MEASURE ] 24 headed .PRGs, 8 runs: window drawn %llu to %llu cycles = %.2f to %.2f ms (budget 500 ms); "
                    "icons filled %llu to %llu cycles = %.2f to %.2f ms (no budget)\n",
                    static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi), lo / 4000.0, hi / 4000.0,
                    static_cast<unsigned long long>(fillLo), static_cast<unsigned long long>(fillHi), fillLo / 4000.0,
                    fillHi / 4000.0);
        EXPECT_LE(hi, 2'000'000u) << "over the 500 ms budget";
        for (int i = 0; i < 24; ++i)
        {
            SCOPED_TRACE("slot " + std::to_string(i));
            expectHeader(i, files[size_t(i)], "App " + std::to_string(i));
        }
    }

    // A damaged file: its directory entry gives 96 bytes or more, and its data ends inside
    // the header. Two entries of one name make one: the listing shows both, and FS_OPEN finds
    // the first, the short one, for either. The data ends in the glyphs, then in the name.
    TEST_F(HeaderTest, APrgWhoseDataEndsInsideTheHeaderShowsTheDefaultIconAndItsFileName)
    {
        const std::vector<uint8_t> whole = headed("Not Shown", 40), good = headed("Good App", 3);
        const auto cut = [&](size_t n) { return std::vector<uint8_t>(whole.begin(), whole.begin() + long(n)); };
        ASSERT_LT(off("HDR_GLYPHS"), 40u);
        ASSERT_GT(90u, off("HDR_NAME"));
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"DUP.PRG", cut(40), ""}, {"DUP.PRG", whole, ""},
                                            {"NAM.PRG", cut(90), ""}, {"NAM.PRG", whole, ""}, {"GOOD.PRG", good, ""}}));
        for (int k : {2, 4})
            ASSERT_EQ(peek(uint16_t(WIN_REC + k * 16 + 12)), whole.size()) << "the entry's size, slot " << k;
        std::string calls;                                  // O open, C close, e getb: end of data
        auto *cpu = box_.getCpu();
        bool wasInIrq = false, filling = false;
        const uint16_t at = lbl("WIN_DECORATE");
        uint16_t getbBack = 0;
        ASSERT_NO_FATAL_FAILURE(restartWatching([&] {
            const uint16_t pc = cpu->reg.PC;
            const bool returned = wasInIrq && !inIrq_;      // an address seen again after an RTI
            wasInIrq = inIrq_;
            if (pc == at) filling = true;
            if (!filling || inIrq_ || returned) return;
            if (pc == 0xAF03) calls += 'O';
            if (pc == 0xAF0C) calls += 'C';
            if (pc == 0xAF06)
                getbBack = uint16_t((peek(uint16_t(0x101 + cpu->reg.SP)) | (peek(uint16_t(0x102 + cpu->reg.SP)) << 8)) + 1);
            else if (pc == getbBack)
            {
                if (cpu->reg.P & 0x01) calls += 'e';
                getbBack = 0;
            }
        }));
        EXPECT_EQ(calls, "OeCOeCOC") << "each damaged file met its end once and was closed, then GOOD.PRG's turn";
        expectDefault(1, "DUP.PRG");
        expectDefault(2, "DUP.PRG");
        expectDefault(3, "NAM.PRG");
        expectDefault(4, "NAM.PRG");
        expectHeader(5, good, "Good App");
        click(titleX(0), 8);
        EXPECT_NE(peek(MENU_OPEN), 0) << "File did not drop";
        click(600, 380);
        EXPECT_EQ(peek(MENU_OPEN), 0);
        EXPECT_EQ(bank(), 2);
    }

    // ---- clicks while the icons are filled in ------------------------------------------
    // bd_6502kern-ijl: the fill (some 48 frames for 24 files) is a file a turn of the main
    // loop, so a press made during it does what it does at any time.
    class FillClickTest : public HeaderTest
    {
    protected:
        int filled_ = 0;                                    // files closed since the window was drawn whole
        std::vector<Fat16File> more_;

        // more_ gains n headed files in `drawer`: PREFIXnn.PRG, shown as "<prefix> n".
        void addHeaded(int n, const std::string &prefix, const std::string &drawer = "")
        {
            for (int i = 0; i < n; ++i)
            {
                char name[16];
                std::snprintf(name, sizeof name, "%s%02d.PRG", prefix.c_str(), i);
                more_.push_back({name, headed(prefix + " " + std::to_string(i), uint8_t(i * 5 + int(prefix[0]))), drawer});
            }
        }

        // Boot, start DESK and stop with the window drawn whole and no file opened yet.
        // filled_ counts from there; `watch` runs after every instruction, but not at an
        // address seen for the second time, after an interrupt's RTI.
        void startFill(std::function<void(uint16_t)> watch = nullptr)
        {
            ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
            ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(0, "DESK\r"));
            ASSERT_NO_FATAL_FAILURE(runTo(lbl("WIN_DECORATE")));
            filled_ = 0;
            onTick_ = [this, watch, wasInIrq = false]() mutable {
                const bool returned = wasInIrq && !inIrq_;
                wasInIrq = inIrq_;
                if (inIrq_ || returned) return;
                const uint16_t pc = box_.getCpu()->reg.PC;
                if (pc == 0xAF0C) ++filled_;
                if (watch) watch(pc);
            };
        }

        // click(), checked to be a press the main loop could take before the last of `total`
        // icons is filled in.
        void clickMidFill(int x, int y, int total)
        {
            moveTo(x, y);
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            runFrames(1);
            ASSERT_NE(peek(PTR_BTN), 0) << "the press was not seen";
            ASSERT_LT(filled_, total) << "the press came after the last icon was filled in";
            runFrames(2);
            box_.getMouse()->setButtons(0);
            runFrames(2);
        }
    };

    TEST_F(FillClickTest, ADoubleClickOnAPrgDuringTheFillLaunchesItAndAbandonsTheFill)
    {
        constexpr int kSlot = 20, kHeaded = 21;             // DESK.PRG, 20 files, the program, SYSTEM
        addHeaded(kSlot - 1, "APP");
        more_.push_back({"RUNME.PRG", headed("Paint Shop", 120, markBody(true)), ""});
        addHeaded(1, "ZED");
        int filledAtLaunch = -1;
        bool entered = false;
        const uint16_t launch = labels_.at("GUI_LAUNCH");
        ASSERT_NO_FATAL_FAILURE(startFill([&](uint16_t pc) {
            if (pc == launch && filledAtLaunch < 0) filledAtLaunch = filled_;
            if (pc == 0x0800) entered = true;
        }));
        ASSERT_EQ(peek(uint16_t(WIN_REC + kSlot * 16)), 'R') << "RUNME.PRG is not in the slot";
        poke(kMark, 0);
        ASSERT_NO_FATAL_FAILURE(clickMidFill(iconX(kSlot), iconY(kSlot), kHeaded));
        ASSERT_NO_FATAL_FAILURE(clickMidFill(iconX(kSlot), iconY(kSlot), kHeaded));
        for (int i = 0; i < 120 && !entered; ++i) runFrames(1);
        ASSERT_TRUE(entered) << "the double-click did not launch the program";
        EXPECT_LT(filledAtLaunch, kHeaded) << "the fill was not abandoned";
        runFrames(1);
        EXPECT_EQ(peek(kMark), 0x77) << "the program did not run";
        onTick_ = nullptr;
    }

    TEST_F(FillClickTest, ADoubleClickOnADrawerDuringTheFillOpensItAndItsListingGetsItsOwnFill)
    {
        constexpr int kHeaded = 20, kApps = 22, kInside = 3; // DESK.PRG, 20 files, SYSTEM, APPS
        addHeaded(kHeaded, "ROOT");
        addHeaded(kInside, "IN", "APPS");
        int filledAtChdir = -1;
        const uint16_t chdir = labels_.at("GUI_CHDIR");
        ASSERT_NO_FATAL_FAILURE(startFill([&](uint16_t pc) {
            if (pc == chdir && filledAtChdir < 0) filledAtChdir = filled_;
        }));
        ASSERT_NO_FATAL_FAILURE(clickMidFill(iconX(kApps), iconY(kApps), kHeaded));
        ASSERT_NO_FATAL_FAILURE(clickMidFill(iconX(kApps), iconY(kApps), kHeaded));
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        ASSERT_EQ(cwdName(), "APPS") << "the double-click did not open the drawer";
        EXPECT_LT(filledAtChdir, kHeaded) << "the root's fill was not abandoned";
        EXPECT_EQ(filled_ - filledAtChdir, kInside) << "files read for the drawer's own fill";
        onTick_ = nullptr;
        ASSERT_EQ(peek(WIN_N), kInside);
        for (int i = 0; i < kInside; ++i)
            expectHeader(i, more_[size_t(kHeaded + i)].data, "IN " + std::to_string(i));
    }

    TEST_F(FillClickTest, AClickOnAMenuTitleDuringTheFillDropsItsMenuBeforeTheLastIcon)
    {
        constexpr int kHeaded = 22;
        addHeaded(kHeaded, "APP");
        ASSERT_NO_FATAL_FAILURE(startFill());
        ASSERT_NO_FATAL_FAILURE(clickMidFill(titleX(0), 8, kHeaded));
        ASSERT_NE(peek(MENU_OPEN), 0) << "File did not drop";
        EXPECT_LT(filled_, kHeaded) << "the menu dropped only after the last icon";
        onTick_ = nullptr;
        expectMenuPixels(file_, file_.left / 8, 1, (file_.right + 1 - file_.left) / 8, file_.count);
    }

    TEST_F(FillClickTest, TheFillResumesAfterAMenuIsDroppedAndClosedAndEveryHeadedFileGetsItsIconAndName)
    {
        constexpr int kHeaded = 22;
        addHeaded(kHeaded, "APP");
        ASSERT_NO_FATAL_FAILURE(startFill());
        ASSERT_NO_FATAL_FAILURE(clickMidFill(titleX(0), 8, kHeaded));
        ASSERT_NE(peek(MENU_OPEN), 0) << "File did not drop";
        moveTo(file_.left + 16, file_.top + 8);             // an item lit, and the menu left open
        const int atOpen = filled_;
        runFrames(60);
        EXPECT_EQ(filled_, atOpen) << "a file was read under the open menu";
        ASSERT_NO_FATAL_FAILURE(clickMidFill(600, 380, kHeaded));
        ASSERT_EQ(peek(MENU_OPEN), 0) << "the menu did not close";
        ASSERT_LT(filled_, kHeaded) << "the fill was over before the menu closed";
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_EQ(filled_, kHeaded) << "each file read once";
        onTick_ = nullptr;
        for (int i = 0; i < kHeaded; ++i)
        {
            SCOPED_TRACE("slot " + std::to_string(i + 1));
            expectHeader(i + 1, more_[size_t(i)].data, "APP " + std::to_string(i));
        }
        expectDefault(0, "DESK.PRG");
    }

    // ---- the selected icon -------------------------------------------------------------
    // GUI slice 8, bd_6502kern-vj4: a press on an icon or its name selects it, and its slot's
    // name row (12 cells) is shown in $0F (docs/gui_os_design.md, Question 5, "The selection").
    class SelectTest : public FillClickTest
    {
    protected:
        // Any point of slot k's name row: `dx` pixels in from its left edge.
        static int nameX(int k, int dx = kSlotW * 4) { return slotX(k) * 8 + dx; }
        static int nameY(int k, int dy = 8) { return (slotY(k) + 2) * 16 + dy; }

        // Long enough that the next press is not the second of a double-click.
        void settle()
        {
            runFrames(interval() + 10);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
        }
        void press(int x, int y)
        {
            click(x, y);
            ASSERT_NO_FATAL_FAILURE(settle());
        }
        void pressIcon(int k) { press(iconX(k), iconY(k)); }

        bool highlighted(int k) { return rectIs(slotX(k), slotY(k) + 2, kSlotW, 1, kSelAttr); }
        // No cell of any slot's name row is in the highlight's colour.
        bool noneHighlighted()
        {
            for (int k = 0; k < 24; ++k)
                for (int cx = slotX(k); cx < slotX(k) + kSlotW; ++cx)
                    if (colour(cx, slotY(k) + 2) == kSelAttr) return false;
            return true;
        }
        // The whole screen is `plain` (planes() with nothing selected) with slot k's name row
        // in $0F, or `plain` itself for k = -1: every other cell's colour and every pixel the same.
        void expectSelected(const std::vector<uint8_t> &plain, int k)
        {
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            std::vector<uint8_t> want = plain;
            if (k >= 0)
            {
                EXPECT_TRUE(highlighted(k)) << "slot " << k << "'s name row is not all in $0F";
                for (int cx = slotX(k); cx < slotX(k) + kSlotW; ++cx) want[attrAt(cx, slotY(k) + 2)] = kSelAttr;
            }
            const std::vector<uint8_t> now = planes();
            ASSERT_EQ(now.size(), want.size());
            long wrong = 0;
            for (size_t i = 0; i < now.size(); ++i)
                if (now[i] != want[i] && wrong++ < 4)
                {
                    if (i < size_t(9) * 4096) ADD_FAILURE() << "font byte " << i << " changed";
                    else
                        ADD_FAILURE() << "cell " << (i - 9 * 4096) / 2 % 80 << "," << (i - 9 * 4096) / 160 << " is $"
                                      << std::hex << int(now[i]) << ", not $" << int(want[i]);
                }
            EXPECT_EQ(wrong, 0) << "the screen is not the unselected one plus the highlight of slot " << k;
        }

        // Root: DESK.PRG, PLAIN.PRG, HELLO.TXT, PAINT.PRG (headed), SYSTEM, TOOLS. TOOLS has a
        // file in every slot up to its own slot in the root.
        static constexpr int kPlain = 1, kTxt = 2, kHeaded = 3, kDrawer = 5;
        void bootSelect()
        {
            more_ = {{"PLAIN.PRG", prg(0x0800, markBody(true)), ""}, {"HELLO.TXT", blob(30), ""},
                     {"PAINT.PRG", headed("Paint Shop", 1), ""}};
            for (int i = 0; i <= kDrawer; ++i) more_.push_back({"IN" + std::to_string(i) + ".TXT", blob(3), "TOOLS"});
            ASSERT_NO_FATAL_FAILURE(bootWindow(more_));
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            plain_ = planes();
            ASSERT_EQ(peek(WIN_N), kDrawer + 1);
            ASSERT_TRUE(noneHighlighted());
        }
        // Select slot k, and see it highlighted.
        void select(int k)
        {
            ASSERT_NO_FATAL_FAILURE(pressIcon(k));
            ASSERT_TRUE(highlighted(k)) << "slot " << k << " was not highlighted by a press";
        }
        // With a slot selected, a press at (x, y) leaves the screen with none.
        void expectPressClears(int x, int y)
        {
            ASSERT_NO_FATAL_FAILURE(select(kTxt));
            ASSERT_NO_FATAL_FAILURE(press(x, y));
            EXPECT_EQ(peek(MENU_OPEN), 0);
            expectSelected(plain_, -1);
        }
        // SEL_SLOT, or -1 from a module that has none.
        int selectedSlot() { return labels_.count("SEL_SLOT") ? peek(lbl("SEL_SLOT")) : -1; }
        // Nothing is selected in the listing shown, and that is not only the colour: a press on
        // slot k, selected in the listing before it, highlights it.
        void expectFreshListing(int k)
        {
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            EXPECT_TRUE(noneHighlighted()) << "the new listing shows a highlight";
            const int selected = selectedSlot();
            const std::vector<uint8_t> plain = planes();
            ASSERT_NO_FATAL_FAILURE(pressIcon(k));
            expectSelected(plain, k);
            EXPECT_EQ(selected, 0xFF) << "the new listing started with a selection";
        }
        // Run DESK from its entry with every byte of $0400-$07FF set to v.
        void startWithStatePage(uint8_t v)
        {
            ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(0, "DESK\r"));
            for (uint16_t a = 0x0400; a < 0x0800; ++a) poke(a, v);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            EXPECT_TRUE(noneHighlighted());
            const int selected = selectedSlot();
            ASSERT_NO_FATAL_FAILURE(pressIcon(0));          // slot 0: what a zero byte would name
            expectSelected(plain_, 0);
            ASSERT_NO_FATAL_FAILURE(pressIcon(kPlain));
            expectSelected(plain_, kPlain);
            EXPECT_EQ(selected, 0xFF) << "DESK started with a selection";
        }

        std::vector<uint8_t> plain_;
    };

    // Criterion 1, for each kind of entry.
    TEST_F(SelectTest, APressOnADrawerHighlightsItsNameRowAndNothingElse)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(pressIcon(kDrawer));
        expectSelected(plain_, kDrawer);
        EXPECT_EQ(cwdClus(), 0) << "a single press opened it";
    }

    TEST_F(SelectTest, APressOnAPlainPrgHighlightsItsNameRowAndNothingElse)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(pressIcon(kPlain));
        expectSelected(plain_, kPlain);
    }

    TEST_F(SelectTest, APressOnATxtHighlightsItsNameRowAndNothingElse)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(pressIcon(kTxt));
        expectSelected(plain_, kTxt);
    }

    TEST_F(SelectTest, APressOnAHeadedPrgHighlightsItsNameRowAndKeepsItsIconsColours)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        expectHeader(kHeaded, more_[size_t(kHeaded - 1)].data, "Paint Shop");
        ASSERT_NO_FATAL_FAILURE(pressIcon(kHeaded));
        expectSelected(plain_, kHeaded);
        expectHeader(kHeaded, more_[size_t(kHeaded - 1)].data, "Paint Shop");
    }

    // Criterion 2: the name row, its four corners included, selects.
    TEST_F(SelectTest, APressAnywhereOnTheNameRowSelectsTheIcon)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        const int w = kSlotW * 8 - 1;
        struct At { int k, dx, dy; };
        for (const At a : {At{kTxt, 48, 8}, At{kPlain, 0, 0}, At{kTxt, w, 0}, At{kPlain, 0, 15}, At{kDrawer, w, 15}})
        {
            SCOPED_TRACE("slot " + std::to_string(a.k) + " at " + std::to_string(a.dx) + "," + std::to_string(a.dy));
            ASSERT_NO_FATAL_FAILURE(press(nameX(a.k, a.dx), nameY(a.k, a.dy)));
            expectSelected(plain_, a.k);
        }
    }

    TEST_F(SelectTest, TwoPressesOnADrawersNameOpenIt)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        click(nameX(kDrawer), nameY(kDrawer));
        click(nameX(kDrawer), nameY(kDrawer));
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_EQ(cwdName(), "TOOLS") << "the drawer did not open";
        EXPECT_EQ(peek(WIN_N), kDrawer + 1);
    }

    TEST_F(SelectTest, TwoPressesOnAPrgsNameRunIt)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        poke(kMark, 0);
        click(nameX(kPlain), nameY(kPlain));
        click(nameX(kPlain), nameY(kPlain));
        runFrames(60);
        EXPECT_EQ(peek(kMark), 0x77) << "the program did not run";
    }

    // Criterion 3: one at a time, and what clears it.
    TEST_F(SelectTest, APressOnAnotherIconMovesTheHighlight)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        for (int k : {kTxt, kHeaded, kDrawer, kPlain, kTxt})
        {
            SCOPED_TRACE("slot " + std::to_string(k));
            ASSERT_NO_FATAL_FAILURE(pressIcon(k));
            expectSelected(plain_, k);
        }
    }

    TEST_F(SelectTest, APressOnTheWindowsEmptyBodyClearsTheSelection)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(expectPressClears(iconX(20), iconY(20)));       // an empty slot's icon
        ASSERT_NO_FATAL_FAILURE(expectPressClears(nameX(20), nameY(20)));       // and its name row
        ASSERT_NO_FATAL_FAILURE(expectPressClears(nameX(kTxt), nameY(kTxt, 16))); // the gap under a name
        ASSERT_NO_FATAL_FAILURE(expectPressClears(nameX(kTxt, 4), iconY(kTxt)));  // beside an icon
    }

    TEST_F(SelectTest, APressOnTheTitleRowClearsTheSelection)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(expectPressClears(320, kWinCy * 16 + 8));
    }

    TEST_F(SelectTest, APressOnTheInfoLineClearsTheSelection)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(expectPressClears(40, (kWinCy + 1) * 16 + 8));
    }

    TEST_F(SelectTest, APressOnTheDesktopAroundTheWindowClearsTheSelection)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(expectPressClears(320, 380));
        ASSERT_NO_FATAL_FAILURE(expectPressClears(4, 200));
    }

    // Criterion 4: presses on the menus.
    TEST_F(SelectTest, PressesOnTheMenusLeaveTheSelection)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(select(kTxt));
        press(titleX(0), 8);                                // a title: drops its menu
        ASSERT_NE(peek(MENU_OPEN), 0);
        EXPECT_TRUE(highlighted(kTxt)) << "after a press on a title";
        press(titleX(1), 8);                                // another, with one open
        ASSERT_NE(peek(MENU_OPEN), 0);
        EXPECT_TRUE(highlighted(kTxt)) << "after a press on another title";
        press(edit_.left + 16, edit_.top + 8);              // an item (Undo: does nothing)
        ASSERT_EQ(peek(MENU_OPEN), 0);
        expectSelected(plain_, kTxt);
        struct At { const char *what; int x, y; };
        for (const At &a : {At{"another icon", iconX(kDrawer), iconY(kDrawer)}, At{"the empty body", iconX(20), iconY(20)},
                            At{"the desktop", 600, 380}})
        {
            SCOPED_TRACE(a.what);
            press(titleX(0), 8);
            ASSERT_NE(peek(MENU_OPEN), 0);
            press(a.x, a.y);
            ASSERT_EQ(peek(MENU_OPEN), 0);
            expectSelected(plain_, kTxt);
        }
    }

    // Criterion 5: a new listing has nothing selected.
    TEST_F(SelectTest, OpeningADrawerStartsWithNothingSelected)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(select(kDrawer));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kDrawer));
        ASSERT_EQ(cwdName(), "TOOLS");
        expectFreshListing(kDrawer);
    }

    TEST_F(SelectTest, TheCloseBoxStartsTheRootWithNothingSelected)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(doubleClick(kDrawer));
        ASSERT_EQ(cwdName(), "TOOLS");
        ASSERT_NO_FATAL_FAILURE(select(kTxt));
        ASSERT_NO_FATAL_FAILURE(press(kBoxX, kBoxY));
        ASSERT_EQ(cwdClus(), 0);
        EXPECT_TRUE(planes() == plain_) << "the root is not as it was first shown";
        expectFreshListing(kTxt);
    }

    TEST_F(SelectTest, TheDesktopComesBackFromASelectedProgramWithNothingSelected)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(select(kPlain));
        int atEntry = -1;
        const Run r = launchSlot(kPlain, 0x0800, 0x0805, [&] { atEntry = peek(lbl("SEL_SLOT")); });
        ASSERT_TRUE(r.entered && r.exited && r.reentered);
        EXPECT_EQ(atEntry, kPlain) << "the icon was not selected as its program started";
        expectFreshListing(kPlain);
    }

    // Criterion 6: a double-click that opens nothing leaves its icon selected, and no more.
    TEST_F(SelectTest, ADoubleClickOnATxtLeavesItSelected)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(doubleClick(kTxt));
        ASSERT_NO_FATAL_FAILURE(settle());
        expectSelected(plain_, kTxt);
    }

    TEST_F(SelectTest, ARefusedPrgIsLeftSelected)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"LOW.PRG", prg(0x07FF, markBody(true)), ""}}));
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        const std::vector<uint8_t> plain = planes();
        bool loader = false;
        const uint16_t at = lbl("GUI_LAUNCH");
        onTick_ = [&] { if (box_.getCpu()->reg.PC == at) loader = true; };
        ASSERT_NO_FATAL_FAILURE(doubleClick(1));
        ASSERT_NO_FATAL_FAILURE(settle());
        onTick_ = nullptr;
        EXPECT_TRUE(loader) << "the double-click never reached GUI_LAUNCH";
        EXPECT_EQ(bank(), 2);
        expectSelected(plain, 1);
    }

    TEST_F(SelectTest, ADrawerThatCannotBeOpenedIsLeftSelected)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        const long at = drawerEntry("TOOLS");
        ASSERT_GE(at, 0);
        {
            std::fstream f(image_, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(at);
            f.put(char(0xE5));                  // deleted
        }
        bool called = false;
        const uint16_t chdir = lbl("GUI_CHDIR");
        onTick_ = [&] { if (box_.getCpu()->reg.PC == chdir) called = true; };
        ASSERT_NO_FATAL_FAILURE(doubleClick(kDrawer));
        ASSERT_NO_FATAL_FAILURE(settle());
        onTick_ = nullptr;
        EXPECT_TRUE(called) << "the double-click never reached GUI_CHDIR";
        EXPECT_EQ(cwdClus(), 0);
        expectSelected(plain_, kDrawer);
    }

    // Criterion 7: selected before the fill reaches it, a headed file keeps its highlight when
    // its own icon and name are drawn.
    TEST_F(SelectTest, AFileSelectedBeforeItsIconIsFilledInKeepsItsHighlight)
    {
        constexpr int kFiles = 22;                          // DESK.PRG, 22 files, SYSTEM
        addHeaded(kFiles, "APP");
        ASSERT_NO_FATAL_FAILURE(startFill());
        ASSERT_NO_FATAL_FAILURE(clickMidFill(iconX(kFiles), iconY(kFiles), kFiles));
        EXPECT_TRUE(highlighted(kFiles)) << "the press did not select at once";
        ASSERT_NO_FATAL_FAILURE(runTo(lbl("WIN_FILL_STEP")));      // between two files
        ASSERT_LT(filled_, kFiles) << "the file's turn had come";
        expectDefault(kFiles, "APP21.PRG");                 // not filled in yet
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        onTick_ = nullptr;
        EXPECT_EQ(filled_, kFiles);
        expectHeader(kFiles, more_[size_t(kFiles - 1)].data, "APP 21");
        EXPECT_TRUE(highlighted(kFiles)) << "the fill took the highlight away";
        for (int k = 0; k < 24; ++k)
            if (k != kFiles) EXPECT_TRUE(rectIs(slotX(k), slotY(k) + 2, kSlotW, 1, kWinAttr)) << "slot " << k;
    }

    // Criterion 8: what opens over a selected icon puts it back.
    TEST_F(SelectTest, EachDropDownOpensAndClosesWithAnIconSelected)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(select(0));
        const std::vector<uint8_t> before = planes();
        for (int i = 0; i < bar_.count; ++i)
        {
            SCOPED_TRACE("title " + bar_.items[size_t(i)].text);
            press(titleX(i), 8);
            ASSERT_NE(peek(MENU_OPEN), 0);
            EXPECT_FALSE(planes() == before) << "the drop-down drew nothing";
            press(600, 380);
            ASSERT_EQ(peek(MENU_OPEN), 0);
            EXPECT_TRUE(planes() == before) << "the screen after the close";
        }
    }

    // DESK's own drop-downs end above the first name row, so one of ten items covers it here.
    TEST_F(SelectTest, ADropDownOverTheHighlightPutsItBack)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(select(0));
        const std::vector<uint8_t> before = planes();
        const Menu m = placed(pokeMenu(std::vector<std::string>(10, "An item")), slotX(0));
        ASSERT_LE(m.top / 16, slotY(0));
        ASSERT_GE(m.bottom / 16, slotY(0) + 2) << "the drop-down does not cover the name row";
        callAX(lbl("GUI_OPEN_MENU"), kTable & 0xFF, kTable >> 8, uint8_t(slotX(0)));
        ASSERT_EQ(box_.getCpu()->reg.P & 0x01, 0) << "refused";
        EXPECT_EQ(colour(slotX(0), slotY(0) + 2), kMenuAttr) << "the menu does not cover the highlight";
        callAX(lbl("GUI_CLOSE_MENU"), 0, 0);
        ASSERT_EQ(peek(MENU_OPEN), 0);
        EXPECT_TRUE(planes() == before) << "the screen after the close";
    }

    TEST_F(SelectTest, TheDialogOverTheHighlightPutsItBack)
    {
        constexpr int kUnder = 9;                           // second row, fourth column
        ASSERT_NO_FATAL_FAILURE(bootWindow(fillers(22)));
        ASSERT_NO_FATAL_FAILURE(select(kUnder));
        const std::vector<uint8_t> before = planes();
        const Layout l = layoutOf(readDialog(readFile(GUI_ROM_PATH), lbl("DEMO_DLG")));
        const int row = slotY(kUnder) + 2;
        ASSERT_TRUE(l.cy <= slotY(kUnder) && row < l.cy + l.ch && l.cx <= slotX(kUnder) &&
                    slotX(kUnder) + kSlotW <= l.cx + l.cw) << "the dialog does not cover the slot";
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        EXPECT_FALSE(highlighted(kUnder)) << "the dialog does not cover the highlight";
        click(l.btn[1] * 8 + 32, (l.cy + l.ch - 2) * 16 + 8);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        ASSERT_EQ(peek(DLG_OPEN), 0);
        EXPECT_TRUE(planes() == before) << "the screen after the close";
    }

    // Criterion 9: whatever the state page held, nothing is selected at the start.
    TEST_F(SelectTest, WithTheStatePageFullOfFFNothingStartsSelectedAndAPressSelects)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        startWithStatePage(0xFF);
    }

    TEST_F(SelectTest, WithTheStatePageFullOfZeroNothingStartsSelectedAndAPressSelects)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        startWithStatePage(0x00);
    }

    TEST_F(SelectTest, AfterAProgramThatFilledTheStatePageNothingIsSelectedAndAPressSelects)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"RTS.PRG", prg(0x0800, trashBody(true)), ""}}));
        bool trashed = false;
        const Run r = launchSlot(1, 0x0800, 0x0818, nullptr, [&] {
            trashed = true;
            for (uint16_t a = 0x0400; a < 0x0800; ++a) trashed = trashed && peek(a) == kTrash;
        });
        ASSERT_TRUE(r.entered && r.exited && r.reentered);
        ASSERT_TRUE(trashed) << "the program did not overwrite all of $0400-$07FF";
        runFrames(3);
        expectFreshListing(1);
    }

    // Criterion 16 (ruling 193): DESK's start-up, $B000 to GUI_IDLE, runs none of the
    // selection's routines. A press then does, so the watch can see them.
    TEST_F(SelectTest, StartUpRunsNoneOfTheSelectionsRoutines)
    {
        ASSERT_NO_FATAL_FAILURE(bootSelect());
        ASSERT_NO_FATAL_FAILURE(select(kTxt));
        std::map<uint16_t, std::string> routines;
        for (const char *n : {"SEL_ROW_RC", "SEL_NAME_HIT", "SEL_CLEAR", "SEL_SELECT", "SEL_PAINT"}) routines[lbl(n)] = n;
        ASSERT_EQ(routines.size(), 5u);
        std::set<std::string> ran;
        const auto watch = [&] {
            const auto it = routines.find(box_.getCpu()->reg.PC);
            if (it != routines.end()) ran.insert(it->second);
        };
        ASSERT_NO_FATAL_FAILURE(restartWatching(watch));
        EXPECT_TRUE(ran.empty()) << "start-up reached " << *ran.begin();
        ran.clear();
        onTick_ = watch;
        ASSERT_NO_FATAL_FAILURE(pressIcon(kTxt));
        onTick_ = nullptr;
        EXPECT_EQ(ran.size(), 5u) << "the watch did not see every routine on a press";
    }

    // ---- the toolkit opened by a program ----------------------------------------------
    // GUI slice 6, bd_6502kern-wgh: the entry table at $B000 (docs/gui_os_design.md, Question 6,
    // "Entering and leaving the toolkit"). The program under test is assembled here by hand; it
    // is a .PRG on the disk, run from ] or by a double-click, and reaches the module only
    // through the table's addresses.
    class ToolkitTest : public LaunchTest
    {
    protected:
        using DialogTest::kText;            // the command, not WindowTest's icon kind
        static constexpr uint16_t kOpenSlot = 0xB003, kCloseSlot = 0xB006, kDialogSlot = 0xB009;
        static constexpr uint16_t kOrg = 0x0800, kTables = 0x0900, kBodyEnd = 0x0A00;
        // The program's results: kGo is the test's (see `hold`), the rest are its own.
        static constexpr uint16_t kGo = 0x0A00, kOpenP = 0x0A01, kResults = 0x0A02, kResultsEnd = 0x0A20;
        static constexpr uint16_t RASTER_VEC = 0x33, VEC_MOUSE = 0x043A, EVT_X = 0x0432;

        // The program: map bank 2, keeping the bank it found; open; show each dialog; close;
        // map the bank it found; mark kMark; exit. It waits at hold[k], before dialog k (and at
        // the last, before the close), until kGo is over k. An open that fails goes straight
        // to `closed`, as a program with no display would.
        struct Program
        {
            std::vector<uint8_t> body;
            uint16_t open = 0, opened = 0, closed = 0, exit = 0;    // the JSR; after it; after close; the last instruction
            std::vector<uint16_t> hold, call, back;                 // per dialog: the wait, the JSR, after it
        };
        static Program program(const std::vector<Dialog> &dialogs, bool rts)
        {
            Program p;
            auto &b = p.body;
            auto at = [&] { return uint16_t(kOrg + b.size()); };
            auto code = [&](std::initializer_list<int> v) { for (int x : v) b.push_back(uint8_t(x)); };
            auto abs = [&](int op, uint16_t a) { code({op, a & 0xFF, a >> 8}); };
            auto hold = [&](size_t k)
            {
                p.hold.push_back(at());
                abs(0xAD, kGo); code({0xC9, int(k) + 1, 0x90, 0xF9});       // LDA kGo / CMP #k+1 / BCC hold
            };
            abs(0xAD, MODULE_BANK); code({0x48, 0xA9, 0x02}); abs(0x8D, MODULE_BANK);
            p.open = at();
            abs(0x20, kOpenSlot);
            p.opened = at();
            code({0x08, 0x68}); abs(0x8D, kOpenP);                          // PHP / PLA / STA
            code({0x29, 0x01, 0xF0, 0x03});                                 // AND #1 / BEQ over the JMP
            const size_t fix = b.size() + 1;
            abs(0x4C, 0);
            std::vector<uint8_t> tables(kBodyEnd - kTables, 0);
            uint16_t t = kTables;
            for (size_t k = 0; k < dialogs.size(); ++k)
            {
                hold(k);
                code({0xA9, t & 0xFF, 0xA2, t >> 8});
                p.call.push_back(at());
                abs(0x20, kDialogSlot);
                p.back.push_back(at());
                abs(0x8D, uint16_t(kResults + 2 * k));                      // A, then P
                code({0x08, 0x68}); abs(0x8D, uint16_t(kResults + 2 * k + 1));
                writeDialog(dialogs[k], t, uint16_t(t + 0x18),
                            [&](uint16_t a, uint8_t v) { tables.at(size_t(a - kTables)) = v; });
                t = uint16_t(t + 0x40);
            }
            hold(dialogs.size());
            abs(0x20, kCloseSlot);
            p.closed = at();
            b[fix] = uint8_t(p.closed & 0xFF);
            b[fix + 1] = uint8_t(p.closed >> 8);
            code({0x68}); abs(0x8D, MODULE_BANK);                           // PLA / STA
            code({0xA9, 0x77}); abs(0x8D, kMark);
            p.exit = at();
            for (uint8_t v : exitBy(rts)) b.push_back(v);
            EXPECT_LE(b.size(), size_t(kTables - kOrg));
            b.resize(kTables - kOrg, 0xEA);
            b.insert(b.end(), tables.begin(), tables.end());
            return p;
        }
        static Dialog okCancel() { return {{{kTitle, "Hello"}, {kText, "From a program"}, {kOk, ""}, {kCancel, ""}}}; }

        Program p_;
        uint16_t deskIdle_ = 0;

        // Boot to ] with the program as PROG.PRG in root (and TOOLS and GAMES), a mouse attached.
        void bootProgram(const std::vector<Dialog> &dialogs, bool withFont = true)
        {
            p_ = program(dialogs, true);
            ASSERT_NO_FATAL_FAILURE(bootFiles({{"PROG.PRG", prg(kOrg, p_.body), ""}, {"NOTES.TXT", blob(3), "TOOLS"},
                                               {"CHESS.PRG", blob(3), "GAMES"}}, withFont));
            box_.getMouse()->setSourceAttached(true);
            ASSERT_NO_FATAL_FAILURE(startClock());
            deskIdle_ = idle_;
            dlgIdle_ = lbl("GUI_DLG_IDLE");
            ASSERT_TRUE(font_.load());
            poke(kGo, 0);
            poke(kMark, 0);
        }
        // Type `cmd` at ] and step to the program's JSR to open.
        void runToOpen(const std::string &cmd = "PROG\r")
        {
            for (char c : cmd) box_.getPia()->addKeypress(uint8_t(c));
            ASSERT_NO_FATAL_FAILURE(runTo(p_.open));
            ASSERT_EQ(bank(), 2);
        }
        // Step to hold[k]; the harness's calls then run from there, as from GUI_IDLE.
        void runToHold(size_t k)
        {
            ASSERT_NO_FATAL_FAILURE(runTo(p_.hold.at(k)));
            idle_ = p_.hold.at(k);
        }
        void runToOpened()
        {
            ASSERT_NO_FATAL_FAILURE(runToHold(0));
            ASSERT_EQ(peek(kOpenP) & 0x01, 0) << "open returned carry set";
            runFrames(3);
        }
        // Let the program past hold[k].
        void go(size_t k) { poke(kGo, uint8_t(k + 1)); }
        // Dialog k to its loop, then click its button (0 OK, 1 Cancel) and step to the next hold.
        void showDialog(size_t k)
        {
            go(k);
            ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
            runFrames(1);
        }
        void clickButton(size_t k, const Dialog &d, int button)
        {
            const Layout l = layoutOf(d);
            click(l.btn[button] * 8 + 32, (l.cy + l.ch - 2) * 16 + 8);
            ASSERT_NO_FATAL_FAILURE(runToHold(k + 1));
        }
        int result(size_t k) { return peek(uint16_t(kResults + 2 * k)); }
        bool carry(size_t k) { return (peek(uint16_t(kResults + 2 * k + 1)) & 0x01) != 0; }
        uint16_t word(uint16_t a) { return uint16_t(peek(a) | (peek(uint16_t(a + 1)) << 8)); }

        // The prompt again after an exit from p_.exit.
        void finishAtPrompt()
        {
            ASSERT_NO_FATAL_FAILURE(runTo(p_.exit));
            EXPECT_EQ(peek(kMark), 0x77);
            runFrames(20);
        }
    };

    // Criterion 2: what open shows. $0400-$07FF is poisoned first with a bar, a window with a
    // close box and drawers in every icon slot, so state that open left unset would be acted on.
    TEST_F(ToolkitTest, OpenShowsThePlainDesktopWithAPointerAndClicksDoNothing)
    {
        ASSERT_NO_FATAL_FAILURE(bootProgram({}));
        type("OPEN TOOLS\r");
        ASSERT_EQ(cwdName(), "TOOLS");
        ASSERT_NO_FATAL_FAILURE(runToOpen("/PROG\r"));
        for (uint16_t a = 0x0400; a < 0x0800; ++a) poke(a, 0xFF);
        poke(0x0469, 1);                                              // BAR_N: one title, cells 0-9
        poke(BAR_X, 0);
        poke(BAR_X + 1, 10);
        poke(BAR_TBL, uint8_t(lbl("MENU_TAB") & 0xFF));
        poke(BAR_TBL + 1, uint8_t(lbl("MENU_TAB") >> 8));
        const uint8_t win[5] = {kWinCx, kWinCy, kWinCw, kWinCh, 0x80};    // WIN_CX.., WIN_FLAGS
        for (int i = 0; i < 5; ++i) poke(uint16_t(0x04D7 + i), win[i]);
        poke(WIN_N, 24);
        for (int k = 0; k < 24; ++k)
            for (int i = 0; i < 16; ++i)
                poke(uint16_t(WIN_REC + 16 * k + i), i < 11 ? uint8_t("GAMES      "[i]) : i == 11 ? 0x10 : 0);
        ASSERT_NO_FATAL_FAILURE(runToOpened());

        // The plane: every cell the desktop's glyph and colours, every pixel the pattern.
        long cells = 0, pixels = 0;
        for (int cy = 0; cy < 25; ++cy)
            for (int cx = 0; cx < 80; ++cx)
                cells += box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy)) != (cy % 3) * 80 + cx ||
                         colour(cx, cy) != kDeskAttr;
        const std::vector<uint8_t> font = readFont(9);
        for (int y = 0; y < 400; ++y)
            for (int x = 0; x < 640; ++x) pixels += planePixel(font, x, y) != ((kDeskPattern[y & 7] >> (7 - x % 8)) & 1);
        EXPECT_EQ(cells, 0) << "cells that are not the plain desktop's";
        EXPECT_EQ(pixels, 0) << "pixels that differ from the desktop pattern";
        uint16_t cell = 0;
        bool hidden = false;
        box_.getVideoChip()->getCursorCell(cell, hidden);
        EXPECT_TRUE(hidden) << "hardware cursor still shown";

        // The bands.
        for (int b = 0; b < 9; ++b) EXPECT_EQ(peek(uint16_t(BAND_SET + b)), b) << "band " << b;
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
        const uint64_t irqs = bandIrqs_;
        runFrames(30);
        onFrame_ = nullptr;
        EXPECT_EQ(checked, 30);
        EXPECT_EQ(bad, 0) << "frames without the nine bands on their lines and sets";
        EXPECT_GE(bandIrqs_ - irqs, 9u * 29u);

        // The pointer.
        EXPECT_NE(peek(kSpr16YHi) & kSprEnable, 0) << "pointer not enabled";
        EXPECT_NE(peek(kSpr16YHi) & 0x40, 0) << "not a bitmap sprite";
        EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, PTR_SHOWN);
        EXPECT_TRUE(box_.getMouse()->captured());
        struct P { int x, y; };
        for (const P p : {P{320, 200}, P{0, 0}, P{639, 399}, P{17, 301}})
        {
            moveTo(p.x, p.y);
            EXPECT_EQ(sprX(), p.x);
            EXPECT_EQ(sprY(), p.y);
        }

        // Clicks: each is flagged by the interrupt, then dispatched through VEC_MOUSE and
        // VEC_MAIN as the toolkit's loop would. Twice each, for a double-click.
        const std::vector<uint8_t> before = planes(), cwd = cwdBytes();
        const uint16_t clus = cwdClus();
        for (const P p : {P{8, 8}, P{kBoxX, kBoxY}, P{iconX(0), iconY(0)}, P{iconX(23), iconY(23)}, P{320, 200},
                          P{0, 0}, P{639, 399}, P{639, 0}, P{0, 399}})
            for (int n = 0; n < 2; ++n)
            {
                SCOPED_TRACE("click at " + std::to_string(p.x) + "," + std::to_string(p.y));
                click(p.x, p.y);
                ASSERT_EQ(peek(EVT_FLAGS) & 1, 1) << "the press was not flagged";
                ASSERT_EQ(word(EVT_X), p.x);
                ASSERT_EQ(word(EVT_X + 2), p.y);
                poke(EVT_FLAGS, 0);
                ASSERT_NO_FATAL_FAILURE(call(word(VEC_MOUSE)));
                ASSERT_NO_FATAL_FAILURE(call(word(VEC_MOUSE + 2)));
                EXPECT_EQ(peek(MENU_OPEN), 0) << "a menu dropped";
                ASSERT_TRUE(planes() == before) << "the click changed the screen";
                ASSERT_EQ(cwdBytes(), cwd) << "the click changed the drawer";
                ASSERT_EQ(cwdClus(), clus);
                ASSERT_EQ(bank(), 2);
            }
    }

    // Criterion 3: a table in user RAM; each button's result, and two refusals.
    TEST_F(ToolkitTest, DialogReturnsTheButtonClickedOrTheReasonWithNothingChanged)
    {
        const Dialog d = okCancel(), noButton{{{kText, "No way out"}}}, badCommand{{{kOk, ""}, {99, "?"}}};
        ASSERT_NO_FATAL_FAILURE(bootProgram({d, d, noButton, badCommand}));
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        const std::vector<uint8_t> before = planes();
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (int button : {0, 1})
        {
            SCOPED_TRACE(button == 0 ? "OK" : "Cancel");
            const size_t k = size_t(button);
            ASSERT_NO_FATAL_FAILURE(showDialog(k));
            ASSERT_NO_FATAL_FAILURE(expectShown(d, layoutOf(d), around));
            ASSERT_NO_FATAL_FAILURE(clickButton(k, d, button));
            EXPECT_EQ(result(k), button == 0 ? kROk : kRCancel);
            EXPECT_FALSE(carry(k));
            EXPECT_TRUE(planes() == before) << "the close did not restore the screen";
        }
        for (size_t k : {size_t(2), size_t(3)})
        {
            SCOPED_TRACE(k == 2 ? "no button" : "an unknown command");
            go(k);
            ASSERT_NO_FATAL_FAILURE(runTo(p_.call[k]));
            // Interrupts held across the call: the band handler writes the state page.
            auto *cpu = box_.getCpu();
            const std::vector<uint8_t> was = everything();
            cpu->reg.P |= 0x04;
            ASSERT_NO_FATAL_FAILURE(runTo(p_.back[k]));
            const std::vector<uint8_t> now = everything();
            cpu->reg.P &= uint8_t(~0x04);
            const auto diff = std::mismatch(now.begin(), now.end(), was.begin());
            EXPECT_TRUE(diff.first == now.end()) << "a refusal changed " << where(size_t(diff.first - now.begin()));
            ASSERT_NO_FATAL_FAILURE(runToHold(k + 1));
            EXPECT_EQ(result(k), k == 2 ? kENoButton : kECommand);
            EXPECT_TRUE(carry(k));
        }
    }

    // Criterion 4: the machine at the instruction after the JSR to close, before the program's
    // exit or the DOS can clear anything. The clear in close itself turns the raster interrupt
    // off in the VIC, so what shows the handler was removed is RASTER_VEC, back to its value at ].
    TEST_F(ToolkitTest, ClosePutsTheMachineBackBeforeTheProgramRunsOn)
    {
        ASSERT_NO_FATAL_FAILURE(bootProgram({okCancel()}));
        const uint16_t vec = word(RASTER_VEC);
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        ASSERT_EQ(word(RASTER_VEC), bandIrq_);
        ASSERT_NE(vec, bandIrq_);
        ASSERT_TRUE(box_.getMouse()->captured());
        ASSERT_FALSE(setAIsCp437(0));
        ASSERT_NO_FATAL_FAILURE(showDialog(0));
        ASSERT_NO_FATAL_FAILURE(clickButton(0, okCancel(), 0));
        go(1);
        ASSERT_NO_FATAL_FAILURE(runTo(p_.closed));

        EXPECT_EQ(word(RASTER_VEC), vec) << "the band handler is still installed";
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
        EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0) << "PTR_SHOWN left set";
        EXPECT_EQ(peek(kSpr16YHi) & kSprEnable, 0) << "pointer sprite still enabled";
        EXPECT_FALSE(box_.getMouse()->captured()) << "capture still held";
        const std::vector<uint8_t> font = readFont(16);
        for (size_t set = 0; set < 16; ++set)
            EXPECT_EQ(std::memcmp(&font[set * 4096], Computer::kCp437Font, 4096), 0)
                << "font set " << set << " is not CP437";
        long cells = 0;
        for (int cy = 0; cy < 25; ++cy)
            for (int cx = 0; cx < 80; ++cx)
                cells += box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy)) != ' ' || colour(cx, cy) != 0x02;
        EXPECT_EQ(cells, 0) << "cells that are not cleared text in the default colours";
        uint16_t idx = 0xFFFF;
        bool hidden = true;
        box_.getVideoChip()->getCursorCell(idx, hidden);
        EXPECT_FALSE(hidden) << "hardware cursor still hidden";
        EXPECT_EQ(idx, 0);
        EXPECT_EQ(peek(CURSOR_X), 0);
        EXPECT_EQ(peek(CURSOR_Y), 0);
        EXPECT_EQ(bank(), 2) << "close cannot unmap its own bank";
        // The next whole frame is one unsplit band of the ROM font.
        runFrames(2);
        const auto &bands = box_.getVideoChip()->frameBands();
        ASSERT_EQ(bands.size(), 1u) << "bands still split";
        EXPECT_FALSE(bands[0].state.font_ram_active);
        EXPECT_EQ(bands[0].state.font_set, 0);
    }

    // Criterion 5: from ], in a drawer.
    TEST_F(ToolkitTest, FromThePromptAProgramShowsADialogAndExitsToThePromptInItsDrawer)
    {
        ASSERT_NO_FATAL_FAILURE(bootProgram({okCancel()}));
        type("OPEN TOOLS\r");
        const std::vector<uint8_t> cwd = cwdBytes();
        const uint16_t clus = cwdClus();
        ASSERT_EQ(cwdName(), "TOOLS");
        ASSERT_EQ(clus, firstCluster("TOOLS"));
        ASSERT_NO_FATAL_FAILURE(runToOpen("/PROG\r"));
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        ASSERT_NO_FATAL_FAILURE(showDialog(0));
        ASSERT_NO_FATAL_FAILURE(expectShown(okCancel(), layoutOf(okCancel()), around));
        ASSERT_NO_FATAL_FAILURE(clickButton(0, okCancel(), 0));
        EXPECT_EQ(result(0), kROk);
        go(1);
        ASSERT_NO_FATAL_FAILURE(runTo(p_.exit));
        EXPECT_EQ(bank(), 0) << "the bank the program found";
        ASSERT_NO_FATAL_FAILURE(finishAtPrompt());
        expectAtPrompt();
        EXPECT_EQ(cwdBytes(), cwd);
        EXPECT_EQ(cwdClus(), clus);
        EXPECT_NE(screen().find("TOOLS]"), std::string::npos) << screen();
    }

    // Criterion 6: from the desktop, which was started in TOOLS, in the drawer GAMES. What
    // brings the desktop back (GUI_RETURN) and what Quit restores (START_NAME) are untouched by
    // open and by close. One test per way out of the program.
    class ToolkitFromDeskTest : public ToolkitTest
    {
    protected:
        void roundTrip(bool rts)
        {
            p_ = program({okCancel()}, rts);
            ASSERT_NO_FATAL_FAILURE(bootWindow(drawers(prg(kOrg, p_.body)), {"OPEN TOOLS\r"}, "/DESK\r"));
            deskIdle_ = idle_;
            ASSERT_EQ(startName(), "TOOLS");
            click(kBoxX, kBoxY);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            ASSERT_NO_FATAL_FAILURE(doubleClick(kGamesSlot));
            ASSERT_EQ(cwdName(), "GAMES");
            poke(kGo, 0);
            click(iconX(0), iconY(0));
            click(iconX(0), iconY(0));
            ASSERT_NO_FATAL_FAILURE(runToHold(0));
            ASSERT_EQ(peek(kOpenP) & 0x01, 0) << "open returned carry set";
            EXPECT_EQ(peek(GUI_RETURN), 1) << "GUI_RETURN after open";
            EXPECT_EQ(startName(), "TOOLS") << "START_NAME after open";
            runFrames(3);
            ASSERT_NO_FATAL_FAILURE(showDialog(0));
            ASSERT_NO_FATAL_FAILURE(clickButton(0, okCancel(), 1));
            EXPECT_EQ(result(0), kRCancel);
            go(1);
            ASSERT_NO_FATAL_FAILURE(runTo(p_.closed));
            EXPECT_EQ(peek(GUI_RETURN), 1) << "GUI_RETURN after close";
            EXPECT_EQ(startName(), "TOOLS") << "START_NAME after close";
            ASSERT_NO_FATAL_FAILURE(runTo(p_.exit));
            EXPECT_EQ(bank(), 2) << "the bank the program found";
            EXPECT_EQ(peek(kMark), 0x77);

            idle_ = deskIdle_;
            ASSERT_NO_FATAL_FAILURE(runToIdle()) << "the desktop did not come back";
            runFrames(3);
            EXPECT_EQ(peek(GUI_RETURN), 0);
            EXPECT_EQ(cwdName(), "GAMES");
            EXPECT_EQ(startName(), "TOOLS");
            ASSERT_NO_FATAL_FAILURE(expectWindow(games_, "GAMES", 1, true));
            ASSERT_NO_FATAL_FAILURE(quitThroughMenu());
            box_.runInstructions(kRunInstructions);
            expectAtPrompt();
            EXPECT_EQ(cwdName(), "TOOLS") << "Quit did not restore the drawer DESK first started in";
            EXPECT_EQ(cwdClus(), firstCluster("TOOLS"));
        }
    };

    TEST_F(ToolkitFromDeskTest, AProgramEndingInRtsBringsTheDesktopBackAndQuitRestoresItsDrawer)
    {
        roundTrip(true);
    }
    TEST_F(ToolkitFromDeskTest, AProgramEndingInJmpDosWarmBringsTheDesktopBackAndQuitRestoresItsDrawer)
    {
        roundTrip(false);
    }

    // Criterion 7: no font file.
    TEST_F(ToolkitTest, OpenWithNoFontFileReturnsCarrySetAndChangesNoDisplayState)
    {
        ASSERT_NO_FATAL_FAILURE(bootProgram({okCancel()}, false));
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        for (uint16_t b = 0; b < 16; ++b) poke(uint16_t(BAND_SET + b), uint8_t(0xA0 + b));
        auto display = [&]
        {
            std::vector<uint8_t> s = readFont(16);
            const std::vector<uint8_t> cells = planes();
            s.insert(s.end(), cells.begin() + 9 * 4096, cells.end());
            for (uint16_t b = 0; b < 16; ++b) s.push_back(peek(uint16_t(BAND_SET + b)));
            for (uint16_t a : {RASTER_VEC, uint16_t(RASTER_VEC + 1), VIC::kRegRasterCtl, PTR_FLAGS, kSpr16YHi, CURSOR_X, CURSOR_Y})
                s.push_back(peek(a));
            uint16_t cell = 0;
            bool hidden = true;
            box_.getVideoChip()->getCursorCell(cell, hidden);
            for (int v : {cell & 0xFF, cell >> 8, int(hidden)}) s.push_back(uint8_t(v));
            return s;
        };
        const std::vector<uint8_t> before = display();
        const std::string text = screen();
        ASSERT_NO_FATAL_FAILURE(runTo(p_.opened));
        EXPECT_EQ(box_.getCpu()->reg.P & 0x01, 1) << "open returned carry clear with no font file";
        EXPECT_TRUE(display() == before) << "a failed open changed the screen, the bands or a font set";
        EXPECT_EQ(std::memcmp(box_.getVideoChip()->glyphRows('A'), &Computer::kCp437Font['A' * 16], 16), 0)
            << "the ROM font is not showing";
        // The program carries on to its exit, and ] prints another prompt under the old text.
        ASSERT_NO_FATAL_FAILURE(finishAtPrompt());
        EXPECT_EQ(bank(), 0);
        const std::string now = screen();
        EXPECT_GT(std::count(now.begin(), now.end(), ']'), std::count(text.begin(), text.end(), ']')) << now;
        EXPECT_NE(now.find("PROG"), std::string::npos) << "the text screen was cleared\n" << now;
    }

    // Criterion 8: STOP with the toolkit open.
    TEST_F(ToolkitTest, StopWithTheToolkitOpenReachesAReadableMonitorAndQTheDosPrompt)
    {
        ASSERT_NO_FATAL_FAILURE(bootProgram({okCancel()}));
        const uint16_t vec = word(RASTER_VEC);
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        box_.getCpu()->requestNmi();
        runFrames(30);
        EXPECT_EQ(bank(), 4) << "not in the monitor";
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
        EXPECT_EQ(word(RASTER_VEC), vec) << "the band handler is still installed";
        EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0);
        EXPECT_EQ(peek(kSpr16YHi) & kSprEnable, 0);
        EXPECT_FALSE(box_.getMouse()->captured());
        EXPECT_EQ(std::memcmp(box_.getVideoChip()->glyphRows('A'), &Computer::kCp437Font['A' * 16], 16), 0)
            << "the ROM font is not showing";
        EXPECT_NE(screen().find("MFC MONITOR"), std::string::npos) << screen();
        const auto &bands = box_.getVideoChip()->frameBands();
        ASSERT_EQ(bands.size(), 1u) << "bands still split";
        EXPECT_FALSE(bands[0].state.font_ram_active);
        type("Q\r");
        expectAtPrompt();
    }

    // Criterion 9: the font's page range is all of user RAM the toolkit writes.
    TEST_F(ToolkitTest, OpenDialogAndCloseWriteNoUserRamButTheFonts)
    {
        ASSERT_NO_FATAL_FAILURE(bootProgram({okCancel()}));
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        auto ours = [](uint32_t a) { return a >= kGo && a < kResultsEnd; };          // the test's and the program's
        std::vector<uint8_t> want;
        for (uint32_t a = 0x0800; a <= 0x87FF; ++a)
        {
            if (a >= kResultsEnd) poke(uint16_t(a), uint8_t(((a * 7) ^ (a >> 8)) | 0x01));
            want.push_back(peek(uint16_t(a)));
        }
        auto check = [&](const char *when)
        {
            long changed = 0;
            for (uint32_t a = 0x0800; a <= 0x87FF; ++a)
            {
                if (ours(a) || (a >= 0x7000 && a <= 0x77FF) || peek(uint16_t(a)) == want[a - 0x0800]) continue;
                if (changed++ == 0) ADD_FAILURE() << "$" << std::hex << a << " changed " << when;
            }
            EXPECT_EQ(changed, 0) << "user RAM bytes changed " << when;
        };
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        check("by open");
        for (size_t i = 0; i < font_.raw.size(); ++i)
            ASSERT_EQ(peek(uint16_t(0x7000 + i)), font_.raw[i]) << "the font is not at $7000, byte " << i;
        ASSERT_NO_FATAL_FAILURE(showDialog(0));
        check("while the dialog is open");
        ASSERT_NO_FATAL_FAILURE(clickButton(0, okCancel(), 0));
        check("by the dialog");
        go(1);
        ASSERT_NO_FATAL_FAILURE(runTo(p_.closed));
        check("by close");
    }

    // ---- HELLO.PRG, the C program linked with libmfcgui ------------------------
    // Every test runs or reads the file the catalog build made, never bytes made here.
    class HelloTest : public HeaderTest
    {
    protected:
        using DialogTest::kText;            // the command, not WindowTest's icon kind
        static constexpr uint16_t kOpenSlot = 0xB003, kDialogSlot = 0xB009;
        static constexpr size_t kStartUp = 96;          // the start-up code's offset in the file

        std::vector<uint8_t> hello_;

        void SetUp() override
        {
            HeaderTest::SetUp();
            hello_ = readFile(HELLO_PRG_PATH);
            ASSERT_GT(hello_.size(), kStartUp + 17) << "no HELLO.PRG at " << HELLO_PRG_PATH;
        }

        static Dialog helloDialog() { return {{{kTitle, "Hello"}, {kText, "Hello, window"}, {kOk, ""}}}; }

        // main, as crt0 calls it (LDA, LDX, STA, STX for the C stack, then JSR zerobss,
        // JSR initlib, JSR main). main's first instruction is the JSR to gui_open.
        uint16_t mainAt() const { return uint16_t(hello_[kStartUp + 15] | (hello_[kStartUp + 16] << 8)); }

        // What the program did, seen as it ran.
        struct Seen
        {
            int opened = -1;            // what gui_open returned (A | X << 8)
            int bankOpened = -1;        // MODULE_BANK as it returned
            int bankAtExit = -1;        // and as its RTS lands in its caller: DOS_WARM, which
                                        //   unmaps next, or DESK's loader
            int ret = -1, sp = 0;       // where that RTS lands, and SP when it has
            bool calledOpen = false;    // the toolkit's open slot was entered
            int table = -1;             // the address gui_dialog handed the toolkit
        };
        Seen seen_;
        void watch()
        {
            seen_ = Seen{};
            auto *cpu = box_.getCpu();
            onTick_ = [this, cpu] {
                const uint16_t pc = cpu->reg.PC;
                if (pc == kOpenSlot) seen_.calledOpen = true;
                if (pc == kDialogSlot && seen_.table < 0) seen_.table = cpu->reg.A | (cpu->reg.X << 8);
                if (seen_.opened < 0 && pc == uint16_t(mainAt() + 3))
                {
                    seen_.opened = cpu->reg.A | (cpu->reg.X << 8);
                    seen_.bankOpened = bank();
                }
                if (pc == 0x0800 && seen_.ret < 0)
                {
                    seen_.ret = (peek(uint16_t(0x101 + cpu->reg.SP)) | (peek(uint16_t(0x102 + cpu->reg.SP)) << 8)) + 1;
                    seen_.sp = cpu->reg.SP + 2;
                }
                if (seen_.opened >= 0 && seen_.bankAtExit < 0 && pc == seen_.ret && cpu->reg.SP == seen_.sp)
                    seen_.bankAtExit = bank();
            };
        }
        // Step until `done`; a program that never gets there fails here and does not hang.
        void runUntil(const std::function<bool()> &done, const char *what)
        {
            for (long n = 0; !done(); ++n)
            {
                ASSERT_LT(n, 10'000'000L) << what;
                tick();
            }
        }

        // Boot to ] with the built HELLO.PRG in root, a host mouse attached.
        void bootHello(bool withFont = true)
        {
            ASSERT_NO_FATAL_FAILURE(bootFiles({{"HELLO.PRG", hello_, ""}}, withFont));
            box_.getMouse()->setSourceAttached(true);
            ASSERT_NO_FATAL_FAILURE(startClock());
            dlgIdle_ = lbl("GUI_DLG_IDLE");
            ASSERT_TRUE(font_.load());
        }
        void typeHello()
        {
            watch();
            for (char c : std::string("HELLO\r")) box_.getPia()->addKeypress(uint8_t(c));
        }
        // The dialog is in its loop: it shows what HELLO says it holds, where the layout
        // rules put it, over the plain desktop.
        void expectHelloDialog()
        {
            ASSERT_NO_FATAL_FAILURE(runUntil([&] { return box_.getCpu()->reg.PC == dlgIdle_ && bank() == 2; },
                                             "the dialog never opened"));
            runFrames(2);
            const Layout l = layoutOf(helloDialog());
            expectRect(l);
            expectShown(helloDialog(), l, std::vector<uint8_t>(2000, kDeskAttr));
        }
        void clickHelloOk()
        {
            const Layout l = layoutOf(helloDialog());
            click(l.btn[0] * 8 + 32, (l.cy + l.ch - 2) * 16 + 8);
        }

        // gui_open refused: the program went straight to its exit with the bank it found.
        void expectOpenRefused()
        {
            ASSERT_NO_FATAL_FAILURE(runUntil([&] { return seen_.bankAtExit >= 0; },
                                             "the program never returned"));
            EXPECT_EQ(seen_.ret, DOS_WARM) << "not back to the DOS";
            runFrames(20);
            EXPECT_NE(seen_.opened, 0) << "gui_open returned 0";
            EXPECT_EQ(seen_.bankOpened, 0) << "MODULE_BANK not as it was";
            EXPECT_EQ(seen_.bankAtExit, 0);
            EXPECT_EQ(seen_.table, -1) << "a dialog was asked for";
            EXPECT_EQ(bank(), 0);
            const std::string s = screen();
            EXPECT_NE(s.find("HELLO"), std::string::npos) << "the text screen was cleared\n" << s;
            EXPECT_GT(std::count(s.begin(), s.end(), ']'), 1) << "no new prompt\n" << s;
        }
    };

    TEST_F(HelloTest, TheBuiltFileOpensWithTheGuiHeaderAndItsJumpReachesTheStartUpCode)
    {
        EXPECT_EQ(hello_[0] | (hello_[1] << 8), 0x0800) << "load address";
        EXPECT_EQ(std::string(hello_.begin() + 5, hello_.begin() + 8), "GUI") << "magic at offset 5";
        EXPECT_EQ(hello_[8], 1) << "format version";
        EXPECT_NE(hello_[9] & 0x04, 0) << "flags: not standalone";
        EXPECT_EQ(hello_[10], 2) << "icon width";
        EXPECT_EQ(hello_[11], 2) << "icon height";
        EXPECT_EQ(std::vector<uint8_t>(hello_.begin() + 12, hello_.begin() + 16), std::vector<uint8_t>(4, 0x0F))
            << "attributes";
        EXPECT_TRUE(std::any_of(hello_.begin() + 16, hello_.begin() + 80, [](uint8_t b) { return b != 0; }))
            << "the 64 glyph bytes are all zero";
        EXPECT_EQ(std::string(hello_.begin() + 80, hello_.begin() + 96), std::string("HELLO") + std::string(11, '\0'))
            << "display name";
        // The header is the file's first 96 bytes, the 2 of the load address among them, so the
        // byte after it loads at $085E. The JMP lands there, on crt0, which sets
        // the C stack to $8700 (LDA #$00 / LDX #$87).
        EXPECT_EQ(hello_[2], 0x4C) << "no JMP";
        EXPECT_EQ(hello_[3] | (hello_[4] << 8), 0x0800 + 96 - 2) << "the JMP's target";
        EXPECT_EQ(std::vector<uint8_t>(hello_.begin() + long(kStartUp), hello_.begin() + long(kStartUp) + 4),
                  (std::vector<uint8_t>{0xA9, 0x00, 0xA2, 0x87})) << "not the start-up code";
    }

    // The table cc65 emitted, read out of the file at the address gui_dialog passed on.
    TEST_F(HelloTest, TheDialogTableCc65EmitsIsTheFormatTheToolkitReads)
    {
        ASSERT_NO_FATAL_FAILURE(bootHello());
        typeHello();
        ASSERT_NO_FATAL_FAILURE(runUntil([&] { return seen_.table >= 0; }, "gui_dialog never reached the toolkit"));
        auto byte = [&](int a) { return int(hello_.at(size_t(a - 0x0800 + 2))); };
        auto text = [&](int a) {
            std::string out;
            for (; byte(a) != 0; ++a) out.push_back(char(byte(a)));
            return out;
        };
        int at = seen_.table;
        EXPECT_EQ(byte(at), kDefPos) << "form";
        EXPECT_EQ(byte(at + 1), 0);
        EXPECT_EQ(byte(at + 2), 0);
        at += 3;
        for (const Cmd &c : helloDialog().cmds)
        {
            SCOPED_TRACE("command " + std::to_string(c.op));
            EXPECT_EQ(byte(at), c.op);
            const int word = byte(at + 1) | (byte(at + 2) << 8);
            if (c.op == kOk) EXPECT_EQ(word, 0);
            else EXPECT_EQ(text(word), c.text);
            at += 3;
        }
        EXPECT_EQ(byte(at), 0) << "no end byte";
    }

    TEST_F(HelloTest, TheDesktopShowsItsIconAttributesAndDisplayName)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"HELLO.PRG", hello_, ""}}));
        expectHeader(1, hello_, "HELLO");                   // DESK.PRG, HELLO.PRG, SYSTEM
    }

    // From the desktop, in a drawer, so that coming back to the same one can be told from
    // coming back to the root.
    TEST_F(HelloTest, FromTheDesktopItsDialogOpensAndOkBringsTheDesktopBackOnItsDrawer)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"NOTES.TXT", blob(3), "TOOLS"}, {"HELLO.PRG", hello_, "GAMES"}}));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kGamesSlot));
        ASSERT_EQ(cwdName(), "GAMES");
        watch();
        click(iconX(0), iconY(0));
        click(iconX(0), iconY(0));
        ASSERT_NO_FATAL_FAILURE(expectHelloDialog());
        EXPECT_EQ(seen_.opened, 0);
        clickHelloOk();
        ASSERT_NO_FATAL_FAILURE(runUntil([&] { return seen_.bankAtExit >= 0 && box_.getCpu()->reg.PC == idle_; },
                                         "the desktop did not come back"));
        onTick_ = nullptr;
        runFrames(3);
        EXPECT_EQ(seen_.bankAtExit, 2) << "started from the desktop, bank 2 stays mapped";
        EXPECT_EQ(bank(), 2);
        EXPECT_EQ(cwdName(), "GAMES");
        EXPECT_EQ(peek(WIN_N), 1);
        expectHeader(0, hello_, "HELLO");
    }

    TEST_F(HelloTest, FromThePromptItsDialogOpensAndOkLandsAtTheClearedPrompt)
    {
        ASSERT_NO_FATAL_FAILURE(bootHello());
        typeHello();
        ASSERT_NO_FATAL_FAILURE(expectHelloDialog());
        EXPECT_EQ(seen_.opened, 0);
        EXPECT_EQ(seen_.bankOpened, 2) << "gui_open did not map the toolkit";
        clickHelloOk();
        ASSERT_NO_FATAL_FAILURE(runUntil([&] { return seen_.bankAtExit >= 0; },
                                         "the program never returned to DOS"));
        EXPECT_EQ(seen_.ret, DOS_WARM) << "not back to the DOS";
        runFrames(20);
        EXPECT_EQ(seen_.bankAtExit, 0) << "gui_close did not restore MODULE_BANK";
        expectAtPrompt();
        const std::string s = screen();
        EXPECT_EQ(s.find("HELLO"), std::string::npos) << "the screen was not cleared\n" << s;
    }

    TEST_F(HelloTest, WithNoGuiRomGuiOpenFailsAndTheBankIsAsItWas)
    {
        ASSERT_NO_FATAL_FAILURE(bootHello());
        box_.getMemory()->loadBank(2, std::vector<uint8_t>(0x4000, 0x00));   // bank 2 empty
        typeHello();
        ASSERT_NO_FATAL_FAILURE(runUntil([&] { return seen_.calledOpen || seen_.bankAtExit >= 0; },
                                         "the program never returned to DOS"));
        ASSERT_FALSE(seen_.calledOpen) << "gui_open called into a bank that holds no GUI ROM";
        ASSERT_NO_FATAL_FAILURE(expectOpenRefused());
    }

    TEST_F(HelloTest, WithNoFontFileGuiOpenFailsAndTheBankIsAsItWas)
    {
        ASSERT_NO_FATAL_FAILURE(bootHello(false));
        typeHello();
        ASSERT_NO_FATAL_FAILURE(expectOpenRefused());
        EXPECT_TRUE(seen_.calledOpen) << "the refusal was not the toolkit's";
    }

    // ---- a program's own menu bar (MENUTEST.PRG, tests/programs/menutest.c) -----
    // The file the test build's cc65 made, run on the machine; its menus are read out of
    // that file, and the routines' addresses out of its label file.
    class ProgramMenuTest : public HeaderTest
    {
    protected:
        using DialogTest::kText;            // the command, not WindowTest's icon kind
        static constexpr uint16_t kMenubarSlot = 0xB00C, kRunSlot = 0xB00F;
        static constexpr uint16_t kMode = 0x6000, kResult = 0x6001, kCounted = 0x6002, kHold = 0x6003,
                                  kDialogs = 0x6004, kDialogResult = 0x6005, kQuits = 0x6006, kRan = 0x6007,
                                  kOthers = 0x6008;
        static constexpr uint16_t kRunQuit = 0x0488;        // gui.asm's RUN_QUIT
        enum Bar { kNoBar, kGoodBar, kTooMany, kTooWide, kOverBar, kTwoBars };
        static constexpr uint8_t kUnset = 0xEE;

        std::vector<uint8_t> prg_;
        std::map<std::string, uint16_t> own_;       // the program's labels

        void SetUp() override
        {
            HeaderTest::SetUp();
            prg_ = readFile(TEST_PRG_DIR "/menutest.prg");
            ASSERT_GT(prg_.size(), 96u) << "no menutest.prg in " << TEST_PRG_DIR;
            own_ = readLabels(TEST_PRG_DIR "/menutest.lbl");
            ASSERT_TRUE(own_.count("_on_count")) << "no labels in menutest.lbl";
        }

        // A byte of the file as it loads.
        int image(int a) const { return prg_.at(size_t(a - 0x0800 + 2)); }
        int imageWord(int a) const { return image(a) | (image(a + 1) << 8); }
        Menu programMenu(int at) const
        {
            Menu m{};
            m.count = image(at) & 0x7F;
            m.orient = image(at) & 0x80;
            for (int k = 0; k < m.count; ++k)
            {
                const int it = at + 1 + 5 * k;
                MenuItem mi{};
                for (int t = imageWord(it); image(t) != 0; ++t) mi.text.push_back(char(image(t)));
                mi.type = image(it + 2);
                mi.target = imageWord(it + 3);
                m.items.push_back(mi);
            }
            return m;
        }
        Menu programDrop(const Menu &bar, int title) const
        {
            return placed(programMenu(bar.items.at(size_t(title)).target), slotCell(texts(bar), title));
        }

        // What gui_menubar passed the toolkit, and what gui_menubar's call changed.
        int barAt_ = -1;
        std::vector<uint8_t> wasAtCall_, atReturn_;
        uint8_t quitByteAtRun_ = 0;                  // left in RUN_QUIT as gui_run is entered

        // With the CPU about to enter the program that the caller has just started: run
        // to its menubar call (if it makes one) and on to its event loop.
        void runToProgramLoop(Bar which)
        {
            if (which != kNoBar)
            {
                ASSERT_NO_FATAL_FAILURE(runTo(kMenubarSlot));
                auto *cpu = box_.getCpu();
                barAt_ = cpu->reg.A | (cpu->reg.X << 8);
                const uint16_t back = uint16_t((peek(uint16_t(0x101 + cpu->reg.SP)) |
                                                (peek(uint16_t(0x102 + cpu->reg.SP)) << 8)) + 1);
                // Interrupts held across the call: the band handler writes the state page.
                wasAtCall_ = everything();
                cpu->reg.P |= 0x04;
                ASSERT_NO_FATAL_FAILURE(runTo(back));
                atReturn_ = everything();
                cpu->reg.P &= uint8_t(~0x04);
            }
            ASSERT_NO_FATAL_FAILURE(runTo(kRunSlot));
            if (quitByteAtRun_ != 0) poke(kRunQuit, quitByteAtRun_);
            idle_ = lbl("GUI_IDLE");
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(3);
        }
        void pokeMailbox(Bar which)
        {
            for (uint16_t a = kMode; a <= kOthers; ++a) poke(a, 0);
            poke(kMode, which);
            poke(kResult, kUnset);
        }
        // Boot to ] with the program as MENU.PRG, type its name and run to its loop.
        void startFromPrompt(Bar which, const std::string &drawer = "")
        {
            ASSERT_NO_FATAL_FAILURE(bootFiles({{"MENU.PRG", prg_, ""}, {"NOTES.TXT", blob(3), "TOOLS"}}));
            box_.getMouse()->setSourceAttached(true);
            ASSERT_NO_FATAL_FAILURE(startClock());
            dlgIdle_ = lbl("GUI_DLG_IDLE");
            ASSERT_TRUE(font_.load());
            if (!drawer.empty()) type("OPEN " + drawer + "\r");
            pokeMailbox(which);
            for (char c : std::string(drawer.empty() ? "MENU\r" : "/MENU\r")) box_.getPia()->addKeypress(uint8_t(c));
            ASSERT_NO_FATAL_FAILURE(runToProgramLoop(which));
            ASSERT_EQ(bank(), 2);
        }
        // Click title `title` of the program's bar, then item `item` of what drops.
        void clickTitle(const Menu &bar, int title)
        {
            click((slotCell(texts(bar), title) + slotCell(texts(bar), title + 1)) * 4, 8);
        }
        void choose(const Menu &bar, int title, int item)
        {
            const Menu drop = programDrop(bar, title);
            clickTitle(bar, title);
            ASSERT_NE(peek(MENU_OPEN), 0) << "title " << title << " did not drop";
            click(drop.left + 16, drop.top + 16 * item + 8);
        }
        // Choose File's Quit and stop where the program reaches the GUI_CLOSE slot. The
        // button is held until then: click() would run on past the call.
        void quitToGuiClose(const Menu &bar)
        {
            const Menu drop = programDrop(bar, 0);
            clickTitle(bar, 0);
            ASSERT_NE(peek(MENU_OPEN), 0) << "File did not drop";
            moveTo(drop.left + 16, drop.top + 16 * 2 + 8);
            box_.getMouse()->setButtons(Mouse::kButtonLeft);
            ASSERT_NO_FATAL_FAILURE(runTo(0xB006)) << "gui_close was not called";
            box_.getMouse()->setButtons(0);
            EXPECT_EQ(peek(kRan), 1) << "gui_run did not return";
        }
        void runUntilByte(uint16_t at, int want, const char *what)
        {
            for (long n = 0; peek(at) != want; ++n)
            {
                ASSERT_LT(n, 10'000'000L) << what;
                tick();
            }
        }
        // The drop-down under `title` is open where the layout rules put it.
        void expectDropped(const Menu &bar, int title)
        {
            const Menu drop = programDrop(bar, title);
            const int cx = drop.left / 8, cw = (drop.right + 1) / 8 - cx, ch = drop.count;
            ASSERT_NE(peek(MENU_OPEN), 0) << "no menu dropped";
            EXPECT_TRUE(rectIs(cx, 1, cw, ch, kMenuAttr)) << "menu cells not in the menu colours";
            expectMenuPixels(drop, cx, 1, cw, ch);
            const int from = slotCell(texts(bar), title), to = slotCell(texts(bar), title + 1);
            for (int x = 0; x < 80; ++x)
                EXPECT_EQ(colour(x, 0), x >= from && x < to ? kMenuHiAttr : kBarAttr) << "bar cell " << x;
            for (int y = 1; y < 25; ++y)
                for (int x = 0; x < 80; ++x)
                    if (!(x >= cx && x < cx + cw && y <= ch))
                        ASSERT_EQ(colour(x, y), kDeskAttr) << "outside the menu, " << x << "," << y;
        }
    };

    // Criterion 2: the bytes cc65 emitted, in the format GUI_MENUBAR and GUI_OPEN_MENU read.
    TEST_F(ProgramMenuTest, TheMenuTablesCc65EmitsAreTheFormatTheToolkitReads)
    {
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kGoodBar));
        const int at = barAt_;
        ASSERT_GE(at, 0x0800);
        EXPECT_EQ(image(at), 2) << "the bar's count byte: two titles, horizontal";
        const Menu bar = programMenu(at);
        ASSERT_EQ(texts(bar), (std::vector<std::string>{"File", "Tools"}));
        for (const MenuItem &title : bar.items) EXPECT_EQ(title.type, 0x80) << title.text << ": not a sub-menu";
        struct Want { std::string text; const char *routine; };
        const std::vector<std::vector<Want>> menus = {
            {{"Count", "_on_count"}, {"Dialog", "_on_dialog"}, {"Quit", "_on_quit"}},
            {{"Other", "_on_other"}}};
        for (size_t m = 0; m < menus.size(); ++m)
        {
            const int table = bar.items[m].target;
            EXPECT_EQ(image(table), 0x80 | int(menus[m].size())) << "drop-down " << m << "'s count byte";
            const Menu drop = programMenu(table);
            ASSERT_EQ(drop.items.size(), menus[m].size());
            for (size_t k = 0; k < menus[m].size(); ++k)
            {
                EXPECT_EQ(drop.items[k].text, menus[m][k].text);
                EXPECT_EQ(drop.items[k].type, 0) << menus[m][k].text << ": not an action";
                EXPECT_EQ(drop.items[k].target, own_.at(menus[m][k].routine)) << menus[m][k].text;
            }
        }
    }

    // Criterion 3: the bar, a drop-down, an item's C routine, once, over a restored screen.
    TEST_F(ProgramMenuTest, AnItemsCRoutineRunsOnceWithTheMenuClosedAndTheScreenRestored)
    {
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kGoodBar));
        EXPECT_EQ(peek(kResult), 0) << "gui_menubar did not return 0";
        const Menu bar = programMenu(barAt_);
        ASSERT_NO_FATAL_FAILURE(expectBarPixels(texts(bar)));
        for (int x = 0; x < 80; ++x) EXPECT_EQ(colour(x, 0), kBarAttr) << "bar cell " << x;
        const std::vector<uint8_t> before = planes();

        clickTitle(bar, 1);
        ASSERT_NO_FATAL_FAILURE(expectDropped(bar, 1));
        click(500, 300);                                       // away: closed
        ASSERT_EQ(peek(MENU_OPEN), 0);
        ASSERT_TRUE(planes() == before);

        clickTitle(bar, 0);
        ASSERT_NO_FATAL_FAILURE(expectDropped(bar, 0));
        poke(kHold, 1);                                        // on_count waits in the routine
        const Menu file = programDrop(bar, 0);
        click(file.left + 16, file.top + 8);
        ASSERT_EQ(peek(kCounted), 1) << "the routine did not run";
        EXPECT_EQ(peek(MENU_OPEN), 0) << "the menu is open while the routine runs";
        EXPECT_EQ(peek(BAR_SEL), 0) << "the title is lit while the routine runs";
        EXPECT_TRUE(planes() == before) << "not restored while the routine runs";
        poke(kHold, 0);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        runFrames(30);
        EXPECT_EQ(peek(kCounted), 1) << "the routine did not run exactly once";
        EXPECT_EQ(peek(kOthers), 0);
        EXPECT_TRUE(planes() == before);
    }

    // Criterion 4: a dialog from a routine run by the loop.
    TEST_F(ProgramMenuTest, AnItemsRoutineShowsADialogGetsItsResultAndTheMenusGoOnWorking)
    {
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kGoodBar));
        const Menu bar = programMenu(barAt_);
        const Dialog asked{{{kTitle, "Asked"}, {kText, "From a menu item"}, {kOk, ""}, {kCancel, ""}}};
        const std::vector<uint8_t> before = planes();
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (int button : {0, 1})
        {
            SCOPED_TRACE(button == 0 ? "OK" : "Cancel");
            poke(kDialogResult, kUnset);
            ASSERT_NO_FATAL_FAILURE(choose(bar, 0, 1));
            ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
            runFrames(2);
            const Layout l = layoutOf(asked);
            ASSERT_NO_FATAL_FAILURE(expectShown(asked, l, around));
            EXPECT_EQ(peek(kDialogs), button) << "the routine returned before a button";
            click(l.btn[button] * 8 + 32, (l.cy + l.ch - 2) * 16 + 8);
            ASSERT_NO_FATAL_FAILURE(runUntilByte(kDialogs, button + 1, "gui_dialog never returned"));
            EXPECT_EQ(peek(kDialogResult), button == 0 ? kROk : kRCancel);
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            runFrames(2);
            EXPECT_TRUE(planes() == before) << "the screen, bar and all, is not as before the dialog";
        }
        // Both menus still drop and run their routines.
        ASSERT_NO_FATAL_FAILURE(choose(bar, 1, 0));
        EXPECT_EQ(peek(kOthers), 1);
        ASSERT_NO_FATAL_FAILURE(choose(bar, 0, 0));
        EXPECT_EQ(peek(kCounted), 1);
        EXPECT_EQ(peek(kRan), 0) << "gui_run returned with no quit";
        EXPECT_TRUE(planes() == before);
    }

    // Criterion 13: a byte already at $0488 is not a quit.
    TEST_F(ProgramMenuTest, AByteLeftInTheQuitFlagBeforeRunDoesNotEndTheLoop)
    {
        quitByteAtRun_ = 0xA5;
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kGoodBar)) << "gui_run did not keep running";
        const Menu bar = programMenu(barAt_);
        runFrames(30);
        EXPECT_EQ(peek(kRan), 0) << "gui_run returned with no quit";
        ASSERT_NO_FATAL_FAILURE(choose(bar, 0, 0));
        EXPECT_EQ(peek(kCounted), 1) << "the loop stopped";
        EXPECT_EQ(peek(kRan), 0) << "gui_run returned with no quit";
        ASSERT_NO_FATAL_FAILURE(quitToGuiClose(bar));
        EXPECT_EQ(peek(kQuits), 1);
    }

    // Criterion 5, from ]: in a drawer.
    TEST_F(ProgramMenuTest, FromThePromptQuitReturnsFromRunAndTheProgramExitsToThePrompt)
    {
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kGoodBar, "TOOLS"));
        const Menu bar = programMenu(barAt_);
        ASSERT_NO_FATAL_FAILURE(quitToGuiClose(bar));
        EXPECT_EQ(peek(kQuits), 1);
        box_.runInstructions(kRunInstructions);
        expectAtPrompt();
        EXPECT_NE(screen().find("TOOLS]"), std::string::npos) << screen();
        EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "the raster is still on";
    }

    // Criterion 5, from the desktop: started in a drawer, and it comes back there.
    TEST_F(ProgramMenuTest, FromTheDesktopQuitReturnsFromRunAndTheDesktopComesBackOnTheLaunchDrawer)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"NOTES.TXT", blob(3), "TOOLS"}, {"MENU.PRG", prg_, "GAMES"}}));
        ASSERT_NO_FATAL_FAILURE(doubleClick(kGamesSlot));
        ASSERT_EQ(cwdName(), "GAMES");
        pokeMailbox(kGoodBar);
        click(iconX(0), iconY(0));
        moveTo(iconX(0), iconY(0));
        box_.getMouse()->setButtons(Mouse::kButtonLeft);
        ASSERT_NO_FATAL_FAILURE(runTo(0x0800));
        box_.getMouse()->setButtons(0);
        ASSERT_NO_FATAL_FAILURE(runToProgramLoop(kGoodBar));
        const Menu bar = programMenu(barAt_);
        ASSERT_NO_FATAL_FAILURE(quitToGuiClose(bar));
        // The program's loop is over, so the next GUI_IDLE is the desktop's.
        ASSERT_NO_FATAL_FAILURE(runToIdle()) << "the desktop did not come back";
        runFrames(3);
        EXPECT_EQ(bank(), 2);
        EXPECT_EQ(cwdName(), "GAMES");
        EXPECT_EQ(peek(WIN_N), 1);
        expectHeader(0, prg_, "HELLO");
    }

    // Criterion 6: a bar that is refused, with nothing changed.
    TEST_F(ProgramMenuTest, ABarOfSixteenTitlesIsRefusedWithNothingChanged)
    {
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kTooMany));
        ASSERT_EQ(programMenu(barAt_).count, 16);
        EXPECT_EQ(peek(kResult), lbl("MENU_E_TITLES"));
        const auto diff = std::mismatch(atReturn_.begin(), atReturn_.end(), wasAtCall_.begin());
        EXPECT_TRUE(diff.first == atReturn_.end())
            << "a refusal changed " << where(size_t(diff.first - atReturn_.begin()));
    }

    TEST_F(ProgramMenuTest, ABarWiderThanTheScreenIsRefusedWithNothingChanged)
    {
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kTooWide));
        const Menu bar = programMenu(barAt_);
        ASSERT_LE(bar.count, 15);
        ASSERT_GT(slotCell(texts(bar), bar.count), 80);
        EXPECT_EQ(peek(kResult), lbl("MENU_E_BAR_WIDE"));
        const auto diff = std::mismatch(atReturn_.begin(), atReturn_.end(), wasAtCall_.begin());
        EXPECT_TRUE(diff.first == atReturn_.end())
            << "a refusal changed " << where(size_t(diff.first - atReturn_.begin()));
    }

    TEST_F(ProgramMenuTest, ATitleWhoseDropDownIsOverALimitDropsNothingAndTheLoopKeepsRunning)
    {
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kOverBar));
        EXPECT_EQ(peek(kResult), 0);
        const Menu bar = programMenu(barAt_);
        ASSERT_EQ(programMenu(bar.items[1].target).count, 21);
        ASSERT_GT(textCells(programMenu(bar.items[2].target).items.at(0).text), 80);
        const std::vector<uint8_t> before = planes();
        for (int title : {1, 2})
        {
            SCOPED_TRACE(bar.items[size_t(title)].text);
            clickTitle(bar, title);
            EXPECT_EQ(peek(MENU_OPEN), 0) << "a menu dropped";
            EXPECT_EQ(peek(BAR_SEL), 0) << "the title lit";
            EXPECT_TRUE(planes() == before) << "the screen changed";
        }
        ASSERT_NO_FATAL_FAILURE(choose(bar, 0, 0));
        EXPECT_EQ(peek(kCounted), 1) << "the loop stopped";
        EXPECT_EQ(peek(kRan), 0);
    }

    // Criterion 7: no bar, and gui_run is what is running: it clears the byte left at $0488.
    TEST_F(ProgramMenuTest, RunWithNoBarDoesNothingForAPressAnywhere)
    {
        quitByteAtRun_ = 0xA5;
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kNoBar));
        EXPECT_EQ(peek(kRunQuit), 0) << "gui_run did not clear the quit flag";
        const std::vector<uint8_t> before = planes();
        const uint16_t clus = cwdClus();
        for (const auto &[x, y] : {std::pair{8, 8}, std::pair{320, 8}, std::pair{kBoxX, kBoxY},
                                   std::pair{iconX(0), iconY(0)}, std::pair{320, 200}, std::pair{639, 399}})
            for (int n = 0; n < 2; ++n)
            {
                SCOPED_TRACE("click at " + std::to_string(x) + "," + std::to_string(y));
                click(x, y);
                ASSERT_NO_FATAL_FAILURE(runToIdle()) << "gui_run is not running";
                ASSERT_EQ(peek(EVT_FLAGS) & 1, 0) << "the press was not taken";
                EXPECT_EQ(peek(MENU_OPEN), 0);
                EXPECT_TRUE(planes() == before) << "the press changed the screen";
                EXPECT_EQ(cwdClus(), clus);
                EXPECT_EQ(bank(), 2);
            }
        EXPECT_EQ(peek(kRan), 0) << "gui_run returned";
    }

    // gui_menubar twice: File and Tools, then the shorter Go alone (bd_6502kern-ijl).
    TEST_F(ProgramMenuTest, ASecondMenuBarReplacesTheFirst)
    {
        std::vector<int> bars;                                 // each table passed to the toolkit
        onTick_ = [&] {
            auto *cpu = box_.getCpu();
            const int table = cpu->reg.A | (cpu->reg.X << 8);
            if (cpu->reg.PC != kMenubarSlot || bank() != 2 || (!bars.empty() && bars.back() == table)) return;
            bars.push_back(table);
            if (bars.size() == 2) expectBarPixels(texts(programMenu(bars[0])));     // the first was shown
        };
        ASSERT_NO_FATAL_FAILURE(startFromPrompt(kTwoBars));
        onTick_ = nullptr;
        ASSERT_EQ(bars.size(), 2u) << "gui_menubar was not called twice";
        EXPECT_EQ(peek(kResult), 0) << "the second gui_menubar did not return 0";
        const Menu first = programMenu(bars[0]), second = programMenu(bars[1]);
        ASSERT_EQ(texts(first), (std::vector<std::string>{"File", "Tools"}));
        ASSERT_EQ(texts(second), (std::vector<std::string>{"Go"}));
        expectBarPixels(texts(second));
        for (int x = 0; x < 80; ++x) EXPECT_EQ(colour(x, 0), kBarAttr) << "bar cell " << x;
        const std::vector<uint8_t> before = planes();
        ASSERT_GE(slotCell(texts(first), 1), slotCell(texts(second), 1));
        clickTitle(first, 1);                                  // where Tools was
        EXPECT_EQ(peek(MENU_OPEN), 0) << "the first bar's title still drops";
        EXPECT_TRUE(planes() == before) << "the press changed the screen";
        clickTitle(second, 0);
        ASSERT_NO_FATAL_FAILURE(expectDropped(second, 0));
        click(500, 300);
        ASSERT_EQ(peek(MENU_OPEN), 0);
        EXPECT_TRUE(planes() == before);
    }

    // Criterion 12: malloc in a program linked with the shared config stays under the font.
    TEST_F(ProgramMenuTest, MallocNeverReturnsMemoryAtOrAbove7000)
    {
        const std::vector<uint8_t> heap = readFile(TEST_PRG_DIR "/heaptest.prg");
        ASSERT_GT(heap.size(), 96u) << "no heaptest.prg in " << TEST_PRG_DIR;
        const std::map<std::string, uint16_t> at = readLabels(TEST_PRG_DIR "/heaptest.lbl");
        ASSERT_NO_FATAL_FAILURE(bootFiles({{"HEAP.PRG", heap, ""}}));
        box_.getMouse()->setSourceAttached(true);
        ASSERT_NO_FATAL_FAILURE(startClock());
        for (char c : std::string("HEAP\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_NO_FATAL_FAILURE(runTo(kRunSlot));
        ASSERT_EQ(peek(at.at("_done")), 1);
        ASSERT_EQ(peek(at.at("_bar_result")), 0) << "gui_menubar did not return 0";
        const int blocks = peek(at.at("_blocks"));
        ASSERT_GT(blocks, 0) << "malloc gave nothing";
        ASSERT_LT(blocks, 128) << "the program ran out of records before malloc refused";
        auto word = [&](const char *table, int i) {
            const uint16_t a = uint16_t(at.at(table) + 2 * i);
            return peek(a) | (peek(uint16_t(a + 1)) << 8);
        };
        int top = 0;
        for (int i = 0; i < blocks; ++i)
        {
            const int end = word("_block_start", i) + word("_block_size", i);      // one past it
            EXPECT_LE(end, 0x7000) << "block " << i << " at $" << std::hex << word("_block_start", i);
            top = std::max(top, end);
        }
        EXPECT_GT(top, 0x6F00) << "the heap was not filled up to its end";
    }

    // ---- the clock and its timer table (GUI slice 7, bd_6502kern-8mp) --------------
    class ClockTest : public LaunchTest
    {
    protected:
        static constexpr long kShown = 70;              // a new minute shows within this many frames
        // User RAM for a test's own process table: its routines, and a run counter each.
        static constexpr uint16_t kProcs = 0x7C00, kRoutines = 0x7C20, kRuns = 0x7C40;

        // The bar's last six cells show `text` and nothing else, in the bar's colours.
        void expectClock(const std::string &text)
        {
            const std::vector<uint8_t> font = readFont(9);
            std::vector<uint8_t> want(size_t(640) * 400, 0);
            render(want, text, (kClockCx + 1) * 8, 0);
            long wrong = 0, ink = 0;
            for (int y = 0; y < 16; ++y)
                for (int x = kClockCx * 8; x < (kClockCx + kClockCw) * 8; ++x)
                {
                    ink += planePixel(font, x, y);
                    wrong += planePixel(font, x, y) != want[size_t(y) * 640 + size_t(x)];
                }
            EXPECT_EQ(wrong, 0) << "the clock's pixels are not \"" << text << "\"";
            EXPECT_GT(ink, 20) << "nothing is drawn where the clock belongs";
            for (int cx = kClockCx; cx < kClockCx + kClockCw; ++cx)
            {
                EXPECT_EQ(colour(cx, 0), kBarAttr) << "clock cell " << cx;
                EXPECT_EQ(box_.getVideoChip()->getCharacterAt(uint16_t(cx), 0), cx);
            }
        }
        // planes() with the pixels of the clock's cells (and nothing else) left out.
        std::vector<uint8_t> planesButTheClock()
        {
            std::vector<uint8_t> p = planes();
            std::fill(p.begin() + kClockCx * 16, p.begin() + (kClockCx + kClockCw) * 16, uint8_t(0));
            return p;
        }

        // Replace DESK's processes by the test's: routine k is INC kRuns+k / RTS.
        void installProcs(const std::vector<uint8_t> &intervals)
        {
            ASSERT_GE(lbl("PROC_MAX"), 4);
            for (size_t k = 0; k < lbl("PROC_MAX"); ++k)
            {
                const uint16_t at = routine(k), runs = uint16_t(kRuns + k), e = uint16_t(kProcs + 3 * k);
                poke(at, 0xEE); poke(uint16_t(at + 1), runs & 0xFF); poke(uint16_t(at + 2), runs >> 8);
                poke(uint16_t(at + 3), 0x60);
                poke(runs, 0);
                poke(e, at & 0xFF); poke(uint16_t(e + 1), at >> 8);
                poke(uint16_t(e + 2), k < intervals.size() ? intervals[k] : 0);
            }
            callAX(lbl("GUI_PROC_INIT"), kProcs & 0xFF, kProcs >> 8);
        }
        static uint16_t routine(size_t k) { return uint16_t(kRoutines + 4 * k); }
        int runs(size_t k) { return peek(uint16_t(kRuns + k)); }

        // The frame of each entry to `at` over n frames, and how many were made inside an
        // interrupt. (An interrupt taken at the entry comes back to it: not a second entry.)
        std::vector<long> entries(uint16_t at, long n, long *fromIrq)
        {
            std::vector<long> out;
            bool was = inIrq_;
            onTick_ = [&, at] {
                const bool now = inIrq_;
                if (box_.getCpu()->reg.PC == at && !(was && !now))
                {
                    out.push_back(frames_);
                    if (now) ++*fromIrq;
                }
                was = now;
            };
            runFrames(n);
            onTick_ = nullptr;
            return out;
        }

        // From DESK's entry with the state page as it is: the table is set up before the first
        // band interrupt, no process runs before GUI_IDLE, and then the clock shows and moves.
        void expectTheClockComesUp()
        {
            int frozen = -1, due = -1, pend = -1;
            bool early = false;
            auto *cpu = box_.getCpu();
            onTick_ = [&] {
                if (cpu->reg.PC == bandIrq_ && frozen < 0)
                {
                    frozen = peek(lbl("PROC_FROZEN"));
                    due = peek(lbl("PROC_DUE"));
                    pend = peek(lbl("PROC_PEND"));
                }
                if (cpu->reg.PC == lbl("GUI_CLOCK")) early = true;
            };
            ASSERT_NO_FATAL_FAILURE(runToIdle());
            onTick_ = nullptr;
            EXPECT_EQ(frozen, 0x0F) << "a process was running at the first band interrupt";
            EXPECT_EQ(due, 0) << "a process was due at the first band interrupt";
            EXPECT_EQ(pend, 0x01) << "not the clock's process, alone, waiting to start";
            EXPECT_FALSE(early) << "the clock ran before the window was drawn";
            expectTheClockRuns();
        }
        void expectTheClockRuns()
        {
            runFrames(kShown);
            expectClock("12:34");
            setClock(12, 35);
            runFrames(kShown);
            expectClock("12:35");
        }
    };

    // Criterion 1.
    TEST_F(ClockTest, TheBarsRightEndShowsTheTimeInTwentyFourHourDigits)
    {
        setClock(0, 0);
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        expectClock("00:00");
        EXPECT_LE(slotStart(int(bar_.items.size())), kClockCx * 8) << "a title's slot reaches the clock";
        struct T { int h, m; const char *text; };
        for (const T &t : {T{9, 5, "09:05"}, T{12, 0, "12:00"}, T{13, 47, "13:47"}, T{20, 8, "20:08"}, T{23, 59, "23:59"},
                           T{0, 0, "00:00"}})
        {
            SCOPED_TRACE(t.text);
            setClock(t.h, t.m);
            runFrames(kShown);
            expectClock(t.text);
        }
    }

    // Criterion 2.
    TEST_F(ClockTest, ANewMinuteChangesOnlyTheClocksCellsAndTheSameMinuteChangesNothing)
    {
        setClock(9, 5);
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const std::vector<uint8_t> before = planes(), rest = planesButTheClock();
        expectClock("09:05");
        setClock(9, 6);
        runFrames(kShown);
        expectClock("09:06");
        EXPECT_TRUE(planes() != before);
        EXPECT_TRUE(planesButTheClock() == rest) << "something outside the clock's cells changed";

        const std::vector<uint8_t> still = planes();
        long fromIrq = 0;
        EXPECT_TRUE(entries(lbl("GUI_CLOCK_SHOWN"), 300, &fromIrq).empty()) << "drawn again in the same minute";
        EXPECT_TRUE(planes() == still) << "the screen changed while the minute did not";
    }

    // Criterion 3. The clock's own routine, then one of the test's.
    TEST_F(ClockTest, AProcessRunsFromTheMainLoopOnceEveryInterval)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        long fromIrq = 0;
        EXPECT_GE(entries(lbl("GUI_CLOCK"), 330, &fromIrq).size(), 10u) << "the clock's process is not running";
        EXPECT_EQ(fromIrq, 0) << "the clock was entered from inside the interrupt";

        for (const int n : {1, 7, 30})
        {
            SCOPED_TRACE("interval " + std::to_string(n));
            ASSERT_NO_FATAL_FAILURE(installProcs({uint8_t(n)}));
            const std::vector<long> at = entries(routine(0), 12 * n + 3, &fromIrq);
            EXPECT_EQ(fromIrq, 0) << "a routine was entered from inside the interrupt";
            ASSERT_GE(at.size(), 12u);
            // The first run is the start's own; the intervals counted are those after it.
            for (size_t i = 2; i < at.size(); ++i)
                EXPECT_EQ(at[i] - at[i - 1], n) << "frames between runs " << i - 1 << " and " << i;
        }
    }

    // Criterion 4: four processes at once, each on its own interval, and one frozen.
    TEST_F(ClockTest, FourProcessesKeepTheirOwnIntervalsAndAFrozenOneNeitherCountsNorRuns)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const std::vector<uint8_t> every = {2, 5, 9, 30};
        ASSERT_NO_FATAL_FAILURE(installProcs(every));
        runFrames(5);                                   // started, and each has run once at least
        auto counts = [&] { return std::vector<int>{runs(0), runs(1), runs(2), runs(3)}; };
        std::vector<int> was = counts();
        runFrames(90);
        for (size_t k = 0; k < 4; ++k) EXPECT_EQ(counts()[k] - was[k], 90 / every[k]) << "process " << k;

        // Freeze process 1 between two passes, with its due mark set as well: still no run.
        const uint16_t frozen = lbl("PROC_FROZEN"), due = lbl("PROC_DUE"), left = uint16_t(lbl("PROC_COUNT") + 1);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        poke(frozen, uint8_t(peek(frozen) | 0x02));
        poke(due, uint8_t(peek(due) | 0x02));
        was = counts();
        const int count = peek(left);
        runFrames(90);
        EXPECT_EQ(runs(1), was[1]) << "a frozen process ran";
        EXPECT_EQ(peek(left), count) << "a frozen process was counted down";
        for (size_t k : {size_t(0), size_t(2), size_t(3)})
            EXPECT_EQ(counts()[k] - was[k], 90 / every[k]) << "process " << k;

        ASSERT_NO_FATAL_FAILURE(runToIdle());
        poke(frozen, uint8_t(peek(frozen) & ~0x02));
        runFrames(20);
        EXPECT_GE(runs(1) - was[1], 4) << "unfrozen, it did not go on";
    }

    // Criterion 5: with $0400-$07FF all $FF as DESK starts.
    TEST_F(ClockTest, DeskStartsAndShowsTheTimeWithTheStatePageFullOfFF)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles({}));
        ASSERT_TRUE(font_.load());
        ASSERT_NO_FATAL_FAILURE(startClock());
        for (char c : std::string("DESK\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_NO_FATAL_FAILURE(runTo(0xB000));
        for (uint16_t a = 0x0400; a < 0x0800; ++a) poke(a, 0xFF);
        ASSERT_NO_FATAL_FAILURE(expectTheClockComesUp());
    }

    // Criterion 5: and after a launched program that wrote all of it, by either way back.
    TEST_F(ClockTest, TheClockComesBackAfterAProgramThatOverwroteTheStatePage)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({{"RTS.PRG", prg(0x0800, trashBody(true)), ""},
                                            {"WARM.PRG", prg(0x0800, trashBody(false)), ""}}));
        for (int slot : {1, 2})                         // DESK.PRG, RTS.PRG, WARM.PRG, SYSTEM
        {
            SCOPED_TRACE("slot " + std::to_string(slot));
            setClock(12, 34);
            bool trashed = false;
            const Run r = launchSlot(slot, 0x0800, 0x0818, nullptr, [&] {
                trashed = true;
                for (uint16_t a = 0x0400; a < 0x0800; ++a) trashed = trashed && peek(a) == kTrash;
            });
            ASSERT_TRUE(r.entered && r.exited && r.reentered);
            EXPECT_TRUE(trashed) << "the program did not overwrite all of $0400-$07FF";
            expectTheClockRuns();
        }
    }

    // Criterion 6: under an open drop-down.
    TEST_F(ClockTest, TheMinuteChangesUnderAnOpenMenuAndTheCloseRestoresTheRest)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const std::vector<uint8_t> rest = planesButTheClock();
        expectClock("12:34");
        click(titleX(0), 8);
        ASSERT_NE(peek(MENU_OPEN), 0);
        setClock(12, 35);
        runFrames(kShown);
        EXPECT_NE(peek(MENU_OPEN), 0);
        expectClock("12:35");
        click(600, 380);
        ASSERT_EQ(peek(MENU_OPEN), 0);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        expectClock("12:35");
        EXPECT_TRUE(planesButTheClock() == rest) << "the close did not restore the screen";
    }

    // Criterion 6: and while File > Dialog's dialog runs its own loop.
    TEST_F(ClockTest, TheMinuteChangesUnderAnOpenDialogAndTheCloseRestoresTheRest)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const std::vector<uint8_t> rest = planesButTheClock();
        expectClock("12:34");
        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        setClock(12, 35);
        runFrames(kShown);
        EXPECT_NE(peek(DLG_OPEN), 0);
        expectClock("12:35");
        ASSERT_NO_FATAL_FAILURE(sendKey('\r'));
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        ASSERT_EQ(peek(DLG_OPEN), 0);
        expectClock("12:35");
        EXPECT_TRUE(planesButTheClock() == rest) << "the close did not restore the screen";
    }

    // Criterion 7: when the clock first shows, for the 24-entry root and from the same eight
    // phases as WindowTest.DeskEntryToTheWindowDrawnFitsTheFullRedrawBudget.
    TEST_F(ClockTest, DeskEntryToTheClockFirstShownIsMeasured)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow(fillers(22)));
        auto *cpu = box_.getCpu();
        uint64_t lo = ~0ull, hi = 0;
        for (int k = 0; k < 8; ++k)
        {
            SCOPED_TRACE("run " + std::to_string(k));
            ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(k, "DESK\r"));
            const uint64_t t0 = cpu->getCycles();
            bool drawn = false;
            onTick_ = [&] { if (cpu->reg.PC == idle_) drawn = true; };
            ASSERT_NO_FATAL_FAILURE(runTo(lbl("GUI_CLOCK_SHOWN")));
            onTick_ = nullptr;
            const uint64_t cycles = cpu->getCycles() - t0;
            lo = std::min(lo, cycles);
            hi = std::max(hi, cycles);
            EXPECT_TRUE(drawn) << "the clock was shown before the window was drawn";
            EXPECT_EQ(peek(WIN_N), 24);
            expectClock("12:34");
        }
        std::printf("[ MEASURE ] DESK entry to the clock first shown (24 entries), 8 runs: %llu to %llu cycles = %.2f to "
                    "%.2f ms\n",
                    static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi), lo / 4000.0, hi / 4000.0);
        RecordProperty("clock_shown_cycles_max", std::to_string(hi));
    }

    // Criterion 9: the clock is DESK's. A program's display, in the toolkit's event loop and in
    // a dialog's, stays the plain desktop while minutes pass, and the entry table is as it was.
    TEST_F(ToolkitTest, AProgramsDisplayShowsNoClock)
    {
        const Dialog d = okCancel();
        ASSERT_NO_FATAL_FAILURE(bootProgram({d}));
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        auto barRowIsDesktop = [&] {
            const std::vector<uint8_t> font = readFont(9);
            long wrong = 0;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 640; ++x) wrong += planePixel(font, x, y) != ((kDeskPattern[y & 7] >> (7 - x % 8)) & 1);
            return wrong == 0 && rectIs(0, 0, 80, 1, kDeskAttr);
        };
        const std::vector<uint8_t> before = planes();
        EXPECT_TRUE(barRowIsDesktop());

        go(0);
        ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
        setClock(12, 35);
        runFrames(120);
        EXPECT_TRUE(barRowIsDesktop()) << "something was drawn on row 0 under the dialog";
        ASSERT_NO_FATAL_FAILURE(clickButton(0, d, 0));
        EXPECT_TRUE(planes() == before);

        // The event loop: JSR $B00F from the program's hold.
        auto *cpu = box_.getCpu();
        const uint16_t ret = uint16_t(idle_ - 1);
        cpu->pushByte(uint8_t(ret >> 8));
        cpu->pushByte(uint8_t(ret & 0xFF));
        cpu->reg.PC = 0xB00F;
        ASSERT_NO_FATAL_FAILURE(runTo(lbl("GUI_IDLE")));
        runFrames(60);
        setClock(12, 36);
        runFrames(120);
        EXPECT_TRUE(planes() == before) << "a program's display changed with the time";

        // $B000: seven JMPs, to these, and then the desktop's code.
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        size_t at = 0;
        for (const char *name : {"GUI_DESKTOP", "GUI_OPEN", "GUI_CLOSE", "GUI_DIALOG", "GUI_SHOW_BAR", "GUI_RUN", "GUI_END_RUN"})
        {
            EXPECT_EQ(rom[at], 0x4C) << name;
            EXPECT_EQ(rom[at + 1] | (rom[at + 2] << 8), lbl(name)) << name;
            at += 3;
        }
        EXPECT_EQ(lbl("GUI_DESKTOP"), 0xB000 + at) << "the entry table grew";
    }

    // Criterion 9: and has no running process, whatever the state page held as it opened.
    TEST_F(ToolkitTest, AProgramsDisplayHasNoRunningProcess)
    {
        ASSERT_NO_FATAL_FAILURE(bootProgram({}));
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        const uint16_t frozen = lbl("PROC_FROZEN"), due = lbl("PROC_DUE"), pend = lbl("PROC_PEND");
        poke(frozen, 0);
        poke(due, 0xFF);
        poke(pend, 0xFF);
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        ASSERT_NO_FATAL_FAILURE(call(lbl("GUI_PROCS_RUN")));
        runFrames(60);
        EXPECT_EQ(peek(frozen), 0x0F);
        EXPECT_EQ(peek(due), 0);
        EXPECT_EQ(peek(pend), 0);
    }

    // ---- a dialog's text field and its caret (GUI slice 8, bd_6502kern-kd4) ---------
    // DB_GETSTRING (13): docs/gui_os_design.md, Question 3, "Dialogs". These are over three of
    // the fixtures above: DESK with its clock, the dialog refusals, and a program's display.
    template <class Base>
    class WithField : public Base
    {
    protected:
        using typename Base::Cmd;
        using typename Base::Dialog;
        using typename Base::Layout;
        using Base::box_;
        using Base::dlgIdle_;
        using Base::font_;
        using Base::frames_;
        using Base::idle_;
        using Base::labels_;
        using Base::peek;
        using Base::poke;
        using Base::runFrames;
        using Base::runTo;
        using Base::tick;

        uint16_t lbl(const char *n) { return labels_.at(n); }

        static constexpr int kField = 13, kLine = 11, kHead = 0x20, kOkCmd = 1, kCancelCmd = 2;
        static constexpr int kFieldPx = 14 * 8, kMaxName = 12;
        static constexpr uint8_t kCaretBit = 0x02;          // process 1
        static constexpr uint8_t kGuard = 0xC3;
        // The field's 13 bytes, with 16 marker bytes either side of them.
        static constexpr uint16_t kBuf = 0x7D40, kBuf2 = 0x7D80;

        static Dialog nameDialog(const std::string &initial = "")
        {
            return {{{kHead, "Rename"}, {kField, initial}, {kOkCmd, ""}, {kCancelCmd, ""}}};
        }

        void pokeBuffer(const std::string &text, uint16_t at = kBuf)
        {
            for (int i = -16; i < 13 + 16; ++i) poke(uint16_t(at + i), kGuard);
            for (size_t i = 0; i < text.size() && i < 13; ++i) poke(uint16_t(at + i), uint8_t(text[i]));
            if (text.size() < 13) poke(uint16_t(at + text.size()), 0);
        }
        // d at kTable: a field's text is its buffer's, the first at kBuf and the next at kBuf2.
        void pokeFieldDialog(const Dialog &d)
        {
            this->pokeDialog(d);
            uint16_t buf = kBuf;
            for (size_t k = 0; k < d.cmds.size(); ++k)
                if (d.cmds[k].op == kField)
                {
                    poke(uint16_t(Base::kTable + 3 + 3 * k + 1), uint8_t(buf & 0xFF));
                    poke(uint16_t(Base::kTable + 3 + 3 * k + 2), uint8_t(buf >> 8));
                    pokeBuffer(d.cmds[k].text, buf);
                    buf = kBuf2;
                }
        }
        std::string buffer(uint16_t at = kBuf)
        {
            std::string out;
            for (int i = 0; i < 13 && peek(uint16_t(at + i)) != 0; ++i) out.push_back(char(peek(uint16_t(at + i))));
            return out;                                      // 13 characters: no NUL
        }
        bool guardsStand(uint16_t at = kBuf)
        {
            for (int i = 0; i < 16; ++i)
                if (peek(uint16_t(at - 16 + i)) != kGuard || peek(uint16_t(at + 13 + i)) != kGuard) return false;
            return true;
        }

        // The layout rules with a field: a row, and 14 cells wide. 14 M's are a text line of
        // exactly that (112 pixels), so its layout is the one the rules give that line.
        static Layout fieldLayout(Dialog d)
        {
            for (Cmd &c : d.cmds)
                if (c.op == kField) c = {kLine, std::string(14, 'M')};
            return Base::layoutOf(d);
        }
        static int fieldRow(const Dialog &d, const Layout &l)
        {
            int row = l.cy + 2;
            for (const Cmd &c : d.cmds)
            {
                if (c.op == kField) break;
                row += c.op == kLine;
            }
            return row;
        }

        void put(std::vector<uint8_t> &bmp, int w, const std::string &text, int x, int y)
        {
            for (char c : text)
            {
                for (int row = 0; row < 16; ++row)
                    for (int col = 0; col < std::min(font_.width(c), 8); ++col)
                        bmp.at(size_t(y + row) * size_t(w) + size_t(x + col)) = uint8_t(font_.bit(c, col, row));
                x += font_.width(c);
            }
        }
        // The field's 112x16 pixels: the text from the third column, a one-pixel outline over
        // it, and the caret, rows 2-13 of the column just after the last character.
        std::vector<uint8_t> fieldImage(const std::string &text, bool caret)
        {
            std::vector<uint8_t> f(size_t(kFieldPx) * 16, 0);
            put(f, kFieldPx, text, 2, 0);
            for (int x = 0; x < kFieldPx; ++x) f[size_t(x)] = f[size_t(15 * kFieldPx + x)] = 1;
            for (int y = 0; y < 16; ++y) f[size_t(y * kFieldPx)] = f[size_t(y * kFieldPx + kFieldPx - 1)] = 1;
            const int pen = 2 + Base::textPx(text);
            for (int y = 2; y < 14; ++y) f[size_t(y * kFieldPx + pen)] = caret ? 1 : 0;
            return f;
        }

        // The open field: where it is, and its pixels as the screen shows them.
        int fcx_ = 0, fcy_ = 0;
        std::vector<uint8_t> shownField()
        {
            const std::vector<uint8_t> font = this->readSetsKeep(0, 16);
            std::vector<uint8_t> out;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < kFieldPx; ++x) out.push_back(uint8_t(this->shownPixel(font, fcx_ * 8 + x, fcy_ * 16 + y)));
            return out;
        }
        bool shows(const std::string &text, bool caret) { return shownField() == fieldImage(text, caret); }

        // The whole dialog, field and marks and all, over the colours `around`. focus: as putMarks.
        void expectFieldDialog(const Dialog &d, const Layout &l, const std::vector<uint8_t> &around,
                               const std::string &text, bool caret, int focus = -1)
        {
            const int w = l.cw * 8, h = l.ch * 16;
            std::vector<uint8_t> want(size_t(w) * size_t(h), 0);
            int line = 0;
            bool title = false;
            for (const Cmd &c : d.cmds)
            {
                if (c.op == kHead) { put(want, w, c.text, 16, 0); title = true; }
                if (c.op == kLine) put(want, w, c.text, 16, (2 + line) * 16);
                if (c.op == kField)
                {
                    const std::vector<uint8_t> f = fieldImage(text, caret);
                    for (int y = 0; y < 16; ++y)
                        for (int x = 0; x < kFieldPx; ++x)
                            want.at(size_t((2 + line) * 16 + y) * size_t(w) + size_t(16 + x)) = f[size_t(y * kFieldPx + x)];
                }
                line += c.op == kLine || c.op == kField;
            }
            if (l.btn[0] >= 0) put(want, w, "OK", (l.btn[0] - l.cx) * 8 + 24, h - 32);
            if (l.btn[1] >= 0) put(want, w, "Cancel", (l.btn[1] - l.cx) * 8 + 16, h - 32);
            Base::putMarks(want, w, d, l, focus);
            const std::vector<uint8_t> font = this->readSetsKeep(0, 16);
            long wrong = 0;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    wrong += this->shownPixel(font, l.cx * 8 + x, l.cy * 16 + y) != want[size_t(y) * size_t(w) + size_t(x)];
            EXPECT_EQ(wrong, 0) << "pixels that are not the dialog's with \"" << text << "\" in its field";
            for (int y = 0; y < 25; ++y)
                for (int x = 0; x < 80; ++x)
                {
                    int colour = around[size_t(y) * 80 + size_t(x)];
                    if (x >= l.cx && x < l.cx + l.cw && y >= l.cy && y < l.cy + l.ch)
                    {
                        colour = y == l.cy && title ? Base::kDlgTitleAttr : Base::kDlgAttr;
                        for (int b : l.btn)
                            if (b >= 0 && y == l.cy + l.ch - 2 && x >= b && x < b + 8) colour = Base::kDlgButtonAttr;
                    }
                    ASSERT_EQ(this->colour(x, y), colour) << "cell " << x << "," << y;
                }
        }

        // Step to the dialog loop's next pass: a clean point, one a frame.
        void nextPass()
        {
            tick();
            ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
        }
        // GUI_DIALOG on d from DESK's idle loop, to its first pass.
        void startField(const Dialog &d)
        {
            this->runToIdle();
            pokeFieldDialog(d);
            auto *cpu = box_.getCpu();
            const uint16_t ret = uint16_t(idle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = lbl("GUI_DIALOG");
            cpu->reg.A = Base::kTable & 0xFF;
            cpu->reg.X = Base::kTable >> 8;
            for (long n = 0; cpu->reg.PC != dlgIdle_; ++n)
            {
                ASSERT_LT(n, 5'000'000L) << "the dialog never opened";
                ASSERT_NE(cpu->reg.PC, idle_) << "refused, code $" << std::hex << int(cpu->reg.A);
                tick();
            }
            at(d);
        }
        void at(const Dialog &d)
        {
            const Layout l = fieldLayout(d);
            fcx_ = l.cx + 2;
            fcy_ = fieldRow(d, l);
        }
        // Keys as the host queues them, all at once; then to the pass after the last was read.
        void keys(const std::string &s)
        {
            auto *pia = box_.getPia();
            for (char c : s) pia->addKeypress(uint8_t(c));
            for (const long end = frames_ + 30; pia->hasKeypress() && frames_ < end;) tick();
            ASSERT_FALSE(pia->hasKeypress()) << "keys not read";
            ASSERT_NO_FATAL_FAILURE(nextPass());
        }
        void expectText(const std::string &want)
        {
            EXPECT_EQ(buffer(), want);
            EXPECT_TRUE(shows(want, true)) << "the field does not show \"" << want << "\" and its caret";
        }

        // As expectText, where the caret may be at either point of its blink (a key that does
        // nothing does not start it again).
        void expectTextAnyCaret(const std::string &want)
        {
            EXPECT_EQ(buffer(), want);
            EXPECT_TRUE(shows(want, true) || shows(want, false)) << "the field does not show \"" << want << "\"";
        }

        // Close with OK (0) or Cancel (1) by a click, or with Return (2): GUI_DIALOG's A, or -1.
        int finish(const Dialog &d, int how)
        {
            const Layout l = fieldLayout(d);
            if (how == 2) box_.getPia()->addKeypress(0x0D);
            else
            {
                box_.getMouse()->setPosition(l.btn[how] * 8 + 32, (l.cy + l.ch - 2) * 16 + 8);
                runFrames(2);
                box_.getMouse()->setButtons(Mouse::kButtonLeft);
            }
            auto *cpu = box_.getCpu();
            for (const long end = frames_ + 8; cpu->reg.PC != idle_ && frames_ < end;) tick();
            const int result = cpu->reg.PC == idle_ && !(cpu->reg.P & 0x01) ? cpu->reg.A : -1;
            box_.getMouse()->setButtons(0);
            runFrames(3);
            this->runToIdle();
            return result;
        }

        // Everything on the screen: each band's 240 glyphs from the set it shows, then the
        // cells' glyph codes and colours.
        std::vector<uint8_t> screenBytes()
        {
            const std::vector<uint8_t> font = this->readSetsKeep(0, 16);
            std::vector<uint8_t> out;
            for (int b = 0; b < 9; ++b)
            {
                const long set = peek(uint16_t(BAND_SET + b)) * 4096L;
                out.insert(out.end(), font.begin() + set, font.begin() + set + 3840);
            }
            for (int cy = 0; cy < 25; ++cy)
                for (int cx = 0; cx < 80; ++cx)
                {
                    out.push_back(uint8_t(box_.getVideoChip()->getCharacterAt(uint16_t(cx), uint16_t(cy))));
                    out.push_back(uint8_t(this->colour(cx, cy)));
                }
            return out;
        }
        // Is byte i of screenBytes() in one of the field's 14 cells?
        bool inField(size_t i) const
        {
            const size_t first = size_t(fcy_ / 3) * 3840 + size_t((fcy_ % 3) * 80 + fcx_) * 16;
            return i >= first && i < first + 14 * 16;
        }
        // Watch the caret blink `changes` times: each change is 30 frames after the last, from
        // one of the two images of `text` to the other, and nothing but the field's cells differs.
        void expectBlinks(const std::string &text, int changes)
        {
            std::vector<uint8_t> was = screenBytes();
            const std::vector<uint8_t> sets = this->planes();
            bool caret = shows(text, true);
            ASSERT_TRUE(caret || shows(text, false));
            long last = -1, outside = 0;
            for (int seen = 0; seen < changes;)
            {
                const long from = last < 0 ? frames_ : last;
                ASSERT_NO_FATAL_FAILURE(nextPass());
                ASSERT_LT(frames_ - from, 40) << "the caret stopped after " << seen << " changes";
                const std::vector<uint8_t> now = screenBytes();
                if (now == was) continue;
                for (size_t i = 0; i < now.size(); ++i) outside += now[i] != was[i] && !inField(i);
                caret = !caret;
                EXPECT_TRUE(shows(text, caret)) << "change " << seen;
                if (last >= 0) EXPECT_EQ(frames_ - last, 30) << "frames before change " << seen;
                last = frames_;
                was = now;
                ++seen;
            }
            EXPECT_EQ(outside, 0) << "bytes outside the field's cells changed";
            EXPECT_TRUE(this->planes() == sets) << "the sets and colours under the dialog changed";
        }
        // Passes until the caret has just changed to shown (or hidden).
        void waitForCaret(const std::string &text, bool caret)
        {
            for (bool other = false;;)
            {
                if (shows(text, !caret)) other = true;
                else if (other) break;
                const long f = frames_;
                ASSERT_LT(f, waitEnd_) << "the caret never changed";
                ASSERT_NO_FATAL_FAILURE(nextPass());
            }
            ASSERT_TRUE(shows(text, caret));
        }
        void caretTurns(const std::string &text, bool caret)
        {
            waitEnd_ = frames_ + 100;
            waitForCaret(text, caret);
        }
        long waitEnd_ = 0;
    };

    class FieldTest : public WithField<ClockTest>
    {
    protected:
        // This bead's routines, all of them.
        static constexpr const char *kRoutineNames[] = {"FLD_OPEN", "FLD_START", "FLD_RESTART", "FLD_CLOSE", "FLD_KEY",
                                                        "FLD_PTR", "FLD_DRAW", "GUI_CARET"};
        uint8_t frozen() { return peek(lbl("PROC_FROZEN")); }

        // GUI_DIALOG on d, closed with `how`, from and back to the idle loop.
        void openTypeAndClose(const Dialog &d, const std::string &typed, int how, int result, const std::string &want)
        {
            const std::vector<uint8_t> before = planes();
            ASSERT_NO_FATAL_FAILURE(startField(d));
            ASSERT_NO_FATAL_FAILURE(keys(typed));
            EXPECT_EQ(finish(d, how), result);
            EXPECT_EQ(peek(DLG_OPEN), 0);
            EXPECT_EQ(buffer(), want);
            EXPECT_TRUE(guardsStand());
            EXPECT_TRUE(planes() == before) << "the close did not restore every pixel and colour";
        }
    };

    // Criterion 1.
    TEST_F(FieldTest, AFieldIsARowOfTheLayoutFourteenCellsWideInTableOrder)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const std::string wider = "A line that is wider than any field", narrower = "Hi";
        ASSERT_GT(textPx(wider), kFieldPx);
        ASSERT_LT(textPx(narrower), kFieldPx);
        struct Case { const char *what; Dialog d; int cw, ch, row; };
        const int wide = (textPx(wider) + 32 + 7) / 8;
        const std::vector<Case> cases = {
            {"alone", {{{kField, "NAME.TXT"}, {kOk, ""}}}, 18, 6, 2},
            {"between two lines", {{{kTitle, "T"}, {kLine, "One"}, {kField, "NAME.TXT"}, {kLine, "Two"}, {kOk, ""}}}, 18, 8, 3},
            {"with a wider line", {{{kLine, wider}, {kField, "NAME.TXT"}, {kOk, ""}, {kCancel, ""}}}, wide, 7, 3},
            {"with a narrower line", {{{kField, "NAME.TXT"}, {kLine, narrower}, {kCancel, ""}}}, 18, 7, 2}};
        const std::vector<uint8_t> before = planes(), around = colours(0, 0, 80, 25);
        for (const Case &c : cases)
        {
            SCOPED_TRACE(c.what);
            const Layout l = fieldLayout(c.d);
            ASSERT_EQ(l.cw, c.cw);
            ASSERT_EQ(l.ch, c.ch);
            ASSERT_EQ(fieldRow(c.d, l), l.cy + c.row);
            ASSERT_NO_FATAL_FAILURE(startField(c.d));
            expectRect(l);
            ASSERT_NO_FATAL_FAILURE(expectFieldDialog(c.d, l, around, "NAME.TXT", true));
            EXPECT_GT(finish(c.d, 2), 0);
            EXPECT_TRUE(planes() == before);
        }
    }

    // Criterion 2.
    TEST_F(FieldTest, TypingAddsAtTheEndInCapitalsUpToTwelveAndBackspaceTakesTheLast)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const Dialog d = nameDialog();
        ASSERT_NO_FATAL_FAILURE(startField(d));
        ASSERT_NO_FATAL_FAILURE(expectText(""));
        std::vector<uint8_t> ram;
        for (uint32_t a = 0x0800; a < 0x8800; ++a) ram.push_back(peek(uint16_t(a)));
        std::string want;
        for (char c : std::string("aB1.zZ-_wWmMx"))                  // the 13th does nothing
        {
            SCOPED_TRACE(std::string("typed ") + c);
            ASSERT_NO_FATAL_FAILURE(keys(std::string(1, c)));
            if (want.size() < size_t(kMaxName)) want.push_back(char(std::toupper(c)));
            expectText(want);
        }
        EXPECT_EQ(want, "AB1.ZZ-_WWMM");
        for (int n = 0; !want.empty(); ++n)
        {
            ASSERT_NO_FATAL_FAILURE(keys(n % 2 ? "\x7F" : "\x08"));
            want.pop_back();
            SCOPED_TRACE("back to " + want);
            expectText(want);
        }
        for (const char *back : {"\x08", "\x7F"})                     // an empty field
        {
            ASSERT_NO_FATAL_FAILURE(keys(back));
            expectText("");
        }
        ASSERT_NO_FATAL_FAILURE(keys("___@@@___@@@w"));              // the widest there are, in one pass
        expectText("___@@@___@@@");
        EXPECT_TRUE(guardsStand()) << "a byte beside the buffer was written";
        long changed = 0;
        for (uint32_t a = 0x0800; a < 0x8800; ++a)
            changed += !(a >= kBuf && a < kBuf + 13u) && peek(uint16_t(a)) != ram[a - 0x0800];
        EXPECT_EQ(changed, 0) << "user RAM outside the buffer was written";
        EXPECT_EQ(finish(d, 0), kROk);
    }

    // Criterion 3.
    TEST_F(FieldTest, ItTakesOnlyTheCharactersADosNameMayHold)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const std::string refused = " \"*+,/:;<=>?[]\\|", marks = ".!#$%&'()-@^_`{}~";
        const Dialog d = nameDialog("AB");
        ASSERT_NO_FATAL_FAILURE(startField(d));
        int taken = 0;
        for (int c = 0x20; c <= 0x7E; ++c)
        {
            SCOPED_TRACE("key $" + std::to_string(c) + " (decimal)");
            const bool takes = std::isalnum(c) || marks.find(char(c)) != std::string::npos;
            ASSERT_NE(takes, refused.find(char(c)) != std::string::npos) << "the two lists do not cover it once";
            ASSERT_NO_FATAL_FAILURE(keys(std::string(1, char(c))));
            expectText(takes ? std::string("AB") + char(std::toupper(c)) : "AB");
            if (!takes) continue;
            ++taken;
            ASSERT_NO_FATAL_FAILURE(keys("\x08"));
            ASSERT_EQ(buffer(), "AB");
        }
        EXPECT_EQ(taken, 26 + 26 + 10 + 17);
        for (int c : {0x01, 0x09, 0x0A, 0x80, 0x88, 0xC1, 0xE1, 0xFF})
        {
            SCOPED_TRACE("key $" + std::to_string(c) + " (decimal)");
            ASSERT_NO_FATAL_FAILURE(keys(std::string(1, char(c))));
            expectText("AB");
        }
        EXPECT_TRUE(guardsStand());
    }

    // Criterion 4. The host sends a key's sequence at once (DisplayWidget.cpp), so it is queued
    // whole; then again a byte a pass.
    TEST_F(FieldTest, TheArrowKeysTypeNothingWithAndWithoutAHostMouse)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        for (bool mouse : {true, false})
        {
            SCOPED_TRACE(mouse ? "with a host mouse" : "without one");
            box_.getMouse()->setSourceAttached(mouse);
            const Dialog d = nameDialog("N");
            ASSERT_NO_FATAL_FAILURE(startField(d));
            // The arrows, then Home, End, Delete and Page Up, which end in characters a name holds.
            for (const char *seq : {"\x1B[A", "\x1B[B", "\x1B[C", "\x1B[D", "\x1B[H", "\x1B[F", "\x1B[3~", "\x1B[5~"})
            {
                SCOPED_TRACE(std::string("ESC ") + (seq + 1));
                ASSERT_NO_FATAL_FAILURE(keys(seq));
                expectTextAnyCaret("N");
                for (const char *p = seq; *p; ++p) ASSERT_NO_FATAL_FAILURE(keys(std::string(1, *p)));
                expectTextAnyCaret("N");
            }
            ASSERT_NO_FATAL_FAILURE(keys("\x1B[A\x1B[D" "A\x1B[C" "B"));
            expectText("NAB");
            EXPECT_EQ(finish(d, 2), kROk);
        }
    }

    TEST_F(FieldTest, ALoneEscDoesNothingAndAnATypedAfterItIsAdded)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const Dialog d = nameDialog("N");
        ASSERT_NO_FATAL_FAILURE(startField(d));
        for (const char *escs : {"\x1B", "\x1B\x1B"})
        {
            ASSERT_NO_FATAL_FAILURE(keys(escs));
            EXPECT_NE(peek(DLG_OPEN), 0) << "ESC closed the dialog";
            EXPECT_EQ(buffer(), "N");
            ASSERT_NO_FATAL_FAILURE(keys("A"));
            expectText("NA");
            ASSERT_NO_FATAL_FAILURE(keys("\x1B"));
            ASSERT_NO_FATAL_FAILURE(keys("\x08"));
            expectText("N");
        }
        EXPECT_EQ(finish(d, 2), kROk);
    }

    // Criterion 5. (Where it is after each key: expectText, in every test here.)
    TEST_F(FieldTest, TheCaretBlinksEveryThirtyFramesInTheFieldsCellsOnly)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const Dialog d = nameDialog("NAME");
        ASSERT_NO_FATAL_FAILURE(startField(d));
        ASSERT_NO_FATAL_FAILURE(expectBlinks("NAME", 12));
        ASSERT_NO_FATAL_FAILURE(keys("W"));
        ASSERT_NO_FATAL_FAILURE(expectBlinks("NAMEW", 3));
    }

    TEST_F(FieldTest, AfterAKeyTheCaretIsShownAtOnceForAWholeInterval)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        ASSERT_NO_FATAL_FAILURE(startField(nameDialog("N")));
        std::string text = "N";
        for (const char *key : {"A", "\x08"})
        {
            ASSERT_NO_FATAL_FAILURE(caretTurns(text, false));
            runFrames(12);
            ASSERT_NO_FATAL_FAILURE(nextPass());
            ASSERT_TRUE(shows(text, false));
            ASSERT_NO_FATAL_FAILURE(keys(key));
            text = *key == 'A' ? "NA" : "N";
            expectText(text);
            const long from = frames_;
            while (shows(text, true) && frames_ < from + 40) ASSERT_NO_FATAL_FAILURE(nextPass());
            EXPECT_TRUE(shows(text, false));
            EXPECT_GE(frames_ - from, 28) << "hidden too soon after the key";
            EXPECT_LE(frames_ - from, 31);
        }
    }

    // Criterion 6.
    TEST_F(FieldTest, TheCaretsProcessRunsFromTheMainLineAndOnlyWhileAFieldIsOpen)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const uint16_t caret = lbl("GUI_CARET");
        long fromIrq = 0;
        EXPECT_EQ(frozen(), 0x0F & ~0x01) << "at GUI_IDLE: only the clock runs";
        EXPECT_TRUE(entries(caret, 100, &fromIrq).empty()) << "the caret ran with no dialog open";

        ASSERT_NO_FATAL_FAILURE(openFromMenu());
        EXPECT_EQ(frozen() & kCaretBit, kCaretBit) << "under a dialog with no field";
        EXPECT_TRUE(entries(caret, 100, &fromIrq).empty()) << "the caret ran under a dialog with no field";
        ASSERT_NO_FATAL_FAILURE(sendKey('\r'));
        ASSERT_NO_FATAL_FAILURE(runToIdle());

        for (int how : {0, 1, 2})
        {
            SCOPED_TRACE(how == 0 ? "OK" : how == 1 ? "Cancel" : "Return");
            const Dialog d = nameDialog("N");
            ASSERT_NO_FATAL_FAILURE(startField(d));
            EXPECT_EQ(frozen() & kCaretBit, 0) << "not started with the field";
            const std::vector<long> at = entries(caret, 200, &fromIrq);
            EXPECT_GE(at.size(), 6u) << "the caret's process is not running";
            EXPECT_EQ(fromIrq, 0) << "the caret was entered from inside the interrupt";
            EXPECT_GT(finish(d, how), 0);
            EXPECT_EQ(frozen() & kCaretBit, kCaretBit) << "left running after the close";
            EXPECT_EQ(peek(lbl("PROC_DUE")) & kCaretBit, 0);
            EXPECT_TRUE(entries(caret, 100, &fromIrq).empty()) << "the caret ran after the close";
            EXPECT_EQ(frozen() & 0x01, 0) << "the clock was stopped";
        }
        ASSERT_NO_FATAL_FAILURE(openFromMenu());                       // no field, after one
        EXPECT_EQ(frozen() & kCaretBit, kCaretBit);
        EXPECT_TRUE(entries(caret, 100, &fromIrq).empty()) << "the caret ran under a later dialog with no field";
    }

    // Criterion 7.
    TEST_F(FieldTest, ANewMinuteShowsWhileAFieldIsOpenAndTheCaretGoesOnBlinking)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const std::vector<uint8_t> rest = planesButTheClock();
        const Dialog d = nameDialog("N");
        ASSERT_NO_FATAL_FAILURE(startField(d));
        expectClock("12:34");
        setClock(12, 35);
        runFrames(kShown);
        expectClock("12:35");
        ASSERT_NO_FATAL_FAILURE(nextPass());
        ASSERT_NO_FATAL_FAILURE(expectBlinks("N", 4));
        EXPECT_EQ(finish(d, 2), kROk);
        expectClock("12:35");
        EXPECT_TRUE(planesButTheClock() == rest);
    }

    // Criterion 8, over an icon window whose every byte is something else.
    TEST_F(FieldTest, OkReturnAndCancelKeepTheTextAndRestoreTheScreenWithTheCaretShownOrHidden)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        scramble();
        const std::vector<uint8_t> before = planes();
        const Dialog d = nameDialog("OLD");
        for (int how : {0, 1, 2})
            for (bool caret : {true, false})
            {
                SCOPED_TRACE(std::string(how == 0 ? "OK" : how == 1 ? "Cancel" : "Return") + (caret ? ", shown" : ", hidden"));
                ASSERT_NO_FATAL_FAILURE(startField(d));
                ASSERT_NO_FATAL_FAILURE(keys("er.txt"));
                ASSERT_NO_FATAL_FAILURE(caretTurns("OLDER.TXT", caret));
                bool wasCaret = !caret;
                const uint16_t close = lbl("GUI_DLG_CLOSE");
                onTick_ = [&] { if (box_.getCpu()->reg.PC == close && !inIrq_) wasCaret = shows("OLDER.TXT", true); };
                EXPECT_EQ(finish(d, how), how == 1 ? kRCancel : kROk);
                onTick_ = nullptr;
                EXPECT_EQ(wasCaret, caret) << "the close did not come while the caret was so";
                EXPECT_EQ(peek(DLG_OPEN), 0);
                EXPECT_EQ(buffer(), "OLDER.TXT");
                EXPECT_TRUE(guardsStand());
                EXPECT_TRUE(planes() == before) << "a pixel or colour was not restored";
            }
        // A key that was typed after Return, read in the same pass, is not in the name.
        ASSERT_NO_FATAL_FAILURE(startField(d));
        for (char c : std::string("A\rB")) box_.getPia()->addKeypress(uint8_t(c));
        runFrames(5);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_EQ(peek(DLG_OPEN), 0);
        EXPECT_EQ(buffer(), "OLDA");
    }

    // Criterion 11: with $0400-$07FF all $FF as DESK starts.
    TEST_F(FieldTest, AFieldWorksAfterDeskStartedWithTheStatePageFullOfFF)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles({}));
        box_.getMouse()->setSourceAttached(true);
        ASSERT_TRUE(font_.load());
        ASSERT_NO_FATAL_FAILURE(startClock());
        dlgIdle_ = lbl("GUI_DLG_IDLE");
        for (char c : std::string("DESK\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_NO_FATAL_FAILURE(runTo(0xB000));
        for (uint16_t a = 0x0400; a < 0x0800; ++a) poke(a, 0xFF);
        ASSERT_NO_FATAL_FAILURE(expectTheClockComesUp());
        EXPECT_GT(lbl("FLD_ON"), lbl("SEL_SLOT"));
        EXPECT_LT(lbl("FLD_ON"), 0x0490);
        EXPECT_GE(lbl("FLD_FIRST"), 0x0500);
        EXPECT_LT(lbl("FLD_LAST"), 0x05FF);
        const Dialog d = nameDialog("N");
        ASSERT_NO_FATAL_FAILURE(startField(d));
        ASSERT_NO_FATAL_FAILURE(keys("ew\x1B[A"));
        expectText("NEW");
        ASSERT_NO_FATAL_FAILURE(expectBlinks("NEW", 3));
        EXPECT_EQ(finish(d, 0), kROk);
        EXPECT_EQ(buffer(), "NEW");
        EXPECT_EQ(peek(0x05FF), 0xFF) << "the tests' mark was written";
    }

    // Criterion 17.
    TEST_F(FieldTest, TheBuffersTextIsTheInitialTextAndIsEditedFromItsEnd)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const Dialog d = nameDialog("OLD.TXT");
        ASSERT_NO_FATAL_FAILURE(startField(d));
        expectText("OLD.TXT");
        ASSERT_NO_FATAL_FAILURE(keys("2"));
        expectText("OLD.TXT2");
        ASSERT_NO_FATAL_FAILURE(keys("\x08\x08"));
        expectText("OLD.TX");
        EXPECT_EQ(finish(d, 0), kROk);
        EXPECT_EQ(buffer(), "OLD.TX");
    }

    TEST_F(FieldTest, OkWithNoKeyPressedLeavesTheBufferAsItWas)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        for (const char *text : {"OLD.TXT", "", "LONGNAME.TXT", "lower.txt"})
        {
            SCOPED_TRACE(text);
            const Dialog d = nameDialog(text);
            ASSERT_NO_FATAL_FAILURE(startField(d));
            expectText(text);
            std::vector<uint8_t> was;
            for (int i = 0; i < 13; ++i) was.push_back(i < int(std::strlen(text)) ? uint8_t(text[i]) : i == int(std::strlen(text)) ? 0 : kGuard);
            EXPECT_EQ(finish(d, 0), kROk);
            for (int i = 0; i < 13; ++i) EXPECT_EQ(peek(uint16_t(kBuf + i)), was[size_t(i)]) << "byte " << i;
            EXPECT_TRUE(guardsStand());
        }
    }

    TEST_F(FieldTest, ABufferWithNoNulIsReadAsItsFirstTwelveCharacters)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        const Dialog d = nameDialog("ABCDEFGHIJKLM");
        ASSERT_NO_FATAL_FAILURE(startField(d));
        expectText("ABCDEFGHIJKL");
        ASSERT_NO_FATAL_FAILURE(keys("X"));
        expectText("ABCDEFGHIJKL");
        ASSERT_NO_FATAL_FAILURE(keys("\x08Z"));
        expectText("ABCDEFGHIJKZ");
        EXPECT_EQ(finish(d, 0), kROk);
        EXPECT_TRUE(guardsStand());
    }

    // Criterion 18: GUI_FIELD in a C program (tests/programs/fieldtest.c).
    TEST_F(FieldTest, ACProgramsFieldTableIsTheFormatTheToolkitReadsAndItsBufferHoldsTheText)
    {
        const std::vector<uint8_t> file = readFile(TEST_PRG_DIR "/fieldtest.prg");
        ASSERT_GT(file.size(), 96u) << "no fieldtest.prg in " << TEST_PRG_DIR;
        const std::map<std::string, uint16_t> own = readLabels(TEST_PRG_DIR "/fieldtest.lbl");
        ASSERT_TRUE(own.count("_name") && own.count("_ask") && own.count("_result") && own.count("_done"));
        ASSERT_NO_FATAL_FAILURE(bootFiles({{"FIELD.PRG", file, ""}}));
        box_.getMouse()->setSourceAttached(true);
        ASSERT_NO_FATAL_FAILURE(startClock());
        ASSERT_TRUE(font_.load());
        dlgIdle_ = lbl("GUI_DLG_IDLE");
        for (char c : std::string("FIELD\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_NO_FATAL_FAILURE(runTo(0xB009));
        const uint16_t table = own.at("_ask"), name = own.at("_name"), done = own.at("_done");
        EXPECT_EQ(box_.getCpu()->reg.A | (box_.getCpu()->reg.X << 8), table);
        auto byte = [&](int a) { return int(file.at(size_t(a - 0x0800 + 2))); };
        EXPECT_EQ(byte(table), kDefPos);
        const std::vector<int> ops = {kTitle, kLine, kField, kOk, kCancel, 0};
        for (size_t k = 0; k < ops.size(); ++k) EXPECT_EQ(byte(int(table + 3 + 3 * k)), ops[k]) << "command " << k;
        EXPECT_EQ(byte(table + 10) | (byte(table + 11) << 8), name) << "the field's word is not its buffer";

        ASSERT_NO_FATAL_FAILURE(runTo(dlgIdle_));
        at({{{kTitle, "Rename"}, {kLine, "New name:"}, {kField, ""}, {kOk, ""}, {kCancel, ""}}});
        EXPECT_TRUE(shows("OLD.TXT", true));
        ASSERT_NO_FATAL_FAILURE(keys("\x08\x08\x08prg"));
        EXPECT_TRUE(shows("OLD.PRG", true));
        ASSERT_EQ(peek(done), 0);
        box_.getPia()->addKeypress(0x0D);
        for (const long end = frames_ + 20; peek(done) == 0 && frames_ < end;) tick();
        ASSERT_EQ(peek(done), 1) << "gui_dialog did not return";
        EXPECT_EQ(peek(own.at("_result")), kROk);
        EXPECT_EQ(buffer(name), "OLD.PRG");
    }

    // Criterion 19 (ruling 193): DESK's start-up, $B000 to GUI_IDLE, runs none of this. A field
    // then runs all of it, so the watch can see it.
    TEST_F(FieldTest, StartUpRunsNoneOfTheFieldsRoutines)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        std::map<uint16_t, std::string> routines;
        for (const char *n : kRoutineNames) routines[lbl(n)] = n;
        ASSERT_EQ(routines.size(), std::size(kRoutineNames));
        std::set<std::string> ran;
        const auto watch = [&] {
            const auto it = routines.find(box_.getCpu()->reg.PC);
            if (it != routines.end()) ran.insert(it->second);
        };
        ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(0, "DESK\r"));
        onTick_ = watch;
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_TRUE(ran.empty()) << "start-up reached " << *ran.begin();
        onTick_ = nullptr;
        runFrames(3);                                                  // the clock's first draw
        ran.clear();
        onTick_ = watch;
        ASSERT_NO_FATAL_FAILURE(openTypeAndClose(nameDialog(), "a", 2, kROk, "A"));
        onTick_ = nullptr;
        EXPECT_EQ(ran.size(), routines.size()) << "the watch did not see every routine with a field open";
    }

    // Criterion 9: the refusal, and the limits with a field among the rows.
    class FieldLimitTest : public WithField<DialogTableTest> {};

    TEST_F(FieldLimitTest, ATableWithTwoFieldsIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        ASSERT_TRUE(labels_.count("DLG_E_FIELDS"));
        EXPECT_EQ(labels_.at("DLG_E_FIELDS"), 0x26);
        for (const Dialog &d : {Dialog{{{kField, "ONE"}, {kField, "TWO"}, {kOk, ""}}},
                                Dialog{{{kTitle, "T"}, {kField, "ONE"}, {kText, "x"}, {kOk, ""}, {kField, "TWO"}}}})
        {
            pokeFieldDialog(d);
            ASSERT_NO_FATAL_FAILURE(expectDialogRefused(0x26));
            EXPECT_EQ(buffer(), "ONE");
            EXPECT_EQ(buffer(kBuf2), "TWO");
            EXPECT_TRUE(guardsStand() && guardsStand(kBuf2));
        }
    }

    TEST_F(FieldLimitTest, TheLargestDialogsWithAFieldWriteTheirColoursInTheBlankingLines)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const uint64_t blankStart = (kCyclesPerFrame * VIC::kVisibleLines + VIC::kLinesPerFrame - 1) / VIC::kLinesPerFrame;
        const uint64_t window = kCyclesPerFrame - blankStart;
        auto *cpu = box_.getCpu();
        struct Size { int cw, rows; };
        for (const Size &z : {Size{80, 9}, Size{60, 12}, Size{40, 17}})
        {
            SCOPED_TRACE(std::to_string(z.cw) + " by " + std::to_string(z.rows));
            auto full = [&](int rows) {                      // at the bottom, its worst place
                Dialog d{{{kTitle, "Title"}, {kText, wide(z.cw)}, {kField, "NAME.TXT"}}, kSetPos, 0, 25 - rows};
                for (int k = 2; k < rows - 5; ++k) d.cmds.push_back({kText, "x"});
                d.cmds.push_back({kOk, ""});
                d.cmds.push_back({kCancel, ""});
                return d;
            };
            pokeFieldDialog(full(z.rows + 1));
            ASSERT_NO_FATAL_FAILURE(expectDialogRefused(kETall));

            const Dialog most = full(z.rows);
            const Layout l = fieldLayout(most);
            ASSERT_EQ(l.cw, z.cw);
            ASSERT_EQ(l.ch, z.rows);
            ASSERT_EQ(l.cy + l.ch, 25);
            pokeFieldDialog(most);
            at(most);
            runToIdle();
            const std::vector<uint8_t> before = planes(), around = colours(0, 0, 80, 25);
            uint64_t last = 0;
            long writes = 0;
            for (int k = 0; k < 8; ++k)
                for (const char *entry : {"GUI_DLG_OPEN", "GUI_DLG_CLOSE"})
                {
                    SCOPED_TRACE(std::string(entry) + " at phase " + std::to_string(k));
                    const uint8_t was = peek(uint16_t(BAND_SET + 8));
                    uint64_t from = 0;
                    bool store = false;                      // a store to the colour port is about to run
                    writes = 0;
                    onTick_ = [&] {
                        if (from == 0 && peek(uint16_t(BAND_SET + 8)) != was) from = nextJiffy_ - kCyclesPerFrame + blankStart;
                        if (store) { ++writes; last = std::max(last, cpu->getCycles() - from); }
                        const uint16_t pc = cpu->reg.PC;
                        store = from != 0 && !inIrq_ && peek(pc) == 0x8D &&
                                (peek(uint16_t(pc + 1)) | (peek(uint16_t(pc + 2)) << 8)) == VIC::kRegColor;
                    };
                    callAtPhase(labels_.at(entry), kTable & 0xFF, kTable >> 8, phase(k));
                    onTick_ = nullptr;
                    const bool open = std::string(entry) == "GUI_DLG_OPEN";
                    ASSERT_EQ(peek(DLG_OPEN) != 0, open);
                    EXPECT_EQ(writes, z.cw * z.rows + (open ? z.cw + 2 * 8 : 0)) << "colour writes after the switch";
                    if (open && k == 0) ASSERT_NO_FATAL_FAILURE(expectFieldDialog(most, l, around, "NAME.TXT", true));
                    if (!open) EXPECT_TRUE(planes() == before) << "not restored";
                }
            EXPECT_GT(last, 0u);
            EXPECT_LE(last, window) << "a colour write ended after the blanking lines";
            std::printf("[ MEASURE ] %dx%d dialog with a field at the bottom, 8 phases: last colour write %llu cycles after "
                        "line 400 of %llu\n", z.cw, z.rows, static_cast<unsigned long long>(last),
                        static_cast<unsigned long long>(window));
        }
    }

    // Criterion 10: in a program's dialog. The state page is first what a launch from DESK can
    // leave there: every process running, and the desktop's table still named in PROC_TBL.
    class FieldProgramTest : public WithField<ToolkitTest> {};

    TEST_F(FieldProgramTest, AProgramsFieldTakesTextAndItsCaretIsShownAndDoesNotBlink)
    {
        constexpr uint16_t PROC_TBL = 0x041E;
        // The field is the table's last string, so the 12 bytes after its text are free and 0.
        const Dialog d{{{kTitle, "Name"}, {kField, "OLD"}, {kOk, ""}, {kCancel, ""}}};
        const uint16_t buf = uint16_t(kTables + 0x18 + 5);
        ASSERT_NO_FATAL_FAILURE(bootProgram({d}));
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        for (uint16_t a = 0x0400; a < 0x0800; ++a) poke(a, 0xFF);
        poke(lbl("PROC_FROZEN"), 0);
        ASSERT_TRUE(labels_.count("DESK_PROCS")) << "the desktop's table is not exported";
        poke(PROC_TBL, uint8_t(lbl("DESK_PROCS") & 0xFF));
        poke(PROC_TBL + 1, uint8_t(lbl("DESK_PROCS") >> 8));
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        const std::vector<uint8_t> before = planes(), around = colours(0, 0, 80, 25);
        go(0);
        auto *cpu = box_.getCpu();
        for (long n = 0; cpu->reg.PC != dlgIdle_; ++n)
        {
            ASSERT_LT(n, 5'000'000L) << "the dialog never opened";
            ASSERT_NE(cpu->reg.PC, p_.back[0]) << "refused, code $" << std::hex << int(cpu->reg.A);
            tick();
        }
        at(d);
        long running = 0;
        const uint16_t frozen = lbl("PROC_FROZEN"), due = lbl("PROC_DUE"), pend = lbl("PROC_PEND");
        EXPECT_EQ(peek(frozen), 0x0F) << "a process was started with the field";
        onFrame_ = [&] { running += peek(frozen) != 0x0F || peek(due) != 0 || peek(pend) != 0; };
        ASSERT_NO_FATAL_FAILURE(expectFieldDialog(d, fieldLayout(d), around, "OLD", true));
        const auto steady = [&](const std::string &text) {
            long hidden = 0;
            for (int k = 0; k < 130; ++k)
            {
                ASSERT_NO_FATAL_FAILURE(nextPass());
                hidden += !shows(text, true);
            }
            EXPECT_EQ(hidden, 0) << "passes without \"" << text << "\" and its caret";
        };
        ASSERT_NO_FATAL_FAILURE(steady("OLD"));
        ASSERT_NO_FATAL_FAILURE(keys("\x08" "a\x1B[Cb*"));
        EXPECT_EQ(buffer(buf), "OLAB");
        ASSERT_NO_FATAL_FAILURE(steady("OLAB"));
        const Layout l = fieldLayout(d);
        click(l.btn[0] * 8 + 32, (l.cy + l.ch - 2) * 16 + 8);
        ASSERT_NO_FATAL_FAILURE(runToHold(1));
        onFrame_ = nullptr;
        EXPECT_EQ(running, 0) << "frames with a process running, due or pending";
        EXPECT_EQ(result(0), kROk);
        EXPECT_FALSE(carry(0));
        EXPECT_EQ(buffer(buf), "OLAB");
        EXPECT_TRUE(planes() == before) << "the close did not restore the screen";

        // $B000: the seven JMPs, and then the desktop's code.
        const std::vector<uint8_t> rom = readFile(GUI_ROM_PATH);
        size_t at = 0;
        for (const char *name : {"GUI_DESKTOP", "GUI_OPEN", "GUI_CLOSE", "GUI_DIALOG", "GUI_SHOW_BAR", "GUI_RUN", "GUI_END_RUN"})
        {
            EXPECT_EQ(rom[at], 0x4C) << name;
            EXPECT_EQ(rom[at + 1] | (rom[at + 2] << 8), lbl(name)) << name;
            at += 3;
        }
        EXPECT_EQ(lbl("GUI_DESKTOP"), 0xB000 + at) << "the entry table grew";
    }

    // ---- the default button and the focus (GUI slice 8, bd_6502kern-159) -------------
    // DB_DEFAULT ($22), Tab and Return: docs/gui_os_design.md, Question 3, "Dialogs". A Dialog
    // here names the default by its label (defaultOf).
    template <class Base>
    class WithDefault : public WithField<Base>
    {
    protected:
        using Field = WithField<Base>;
        using typename Base::Cmd;
        using typename Base::Dialog;
        using typename Base::Layout;
        using Base::box_;
        using Base::dlgIdle_;
        using Base::frames_;
        using Base::idle_;
        using Base::peek;
        using Base::poke;
        using Field::kField;
        using Field::kLine;
        using Field::lbl;

        // This bead's routines, all of them.
        static constexpr const char *kMarkRoutines[] = {"DCK_DEF_WORD", "DCK_DEF_PICK", "DLG_MARKS", "DLG_TAB",
                                                        "DLG_MARK_ON", "DLG_MARK", "DLG_BTN_AT", "DLG_NEXT_CELL"};

        static const char *label(int button) { return button == 0 ? "OK" : "Cancel"; }
        // Two lines and the buttons, the default named before them (def -1: not named).
        static Dialog ask(int def, bool okFirst = true, bool field = false)
        {
            Dialog d{{{Base::kTitle, "Delete"}, {kLine, "Delete it?"}}};
            if (field) d.cmds.push_back({kField, "NAME"});
            if (def >= 0) d.cmds.push_back({Base::kDefault, label(def)});
            d.cmds.push_back({okFirst ? Base::kOk : Base::kCancel, ""});
            d.cmds.push_back({okFirst ? Base::kCancel : Base::kOk, ""});
            return d;
        }
        static Dialog only(int button, bool named)
        {
            Dialog d{{{kLine, "One button"}, {button == 0 ? Base::kOk : Base::kCancel, ""}}};
            if (named) d.cmds.push_back({Base::kDefault, label(button)});
            return d;
        }

        // The words of the DB_DEFAULT commands of d, whose table is at `table`: the button's number.
        void pokeDefaults(const Dialog &d, uint16_t table)
        {
            for (size_t k = 0; k < d.cmds.size(); ++k)
                if (d.cmds[k].op == Base::kDefault) pokeWord(table, k, uint16_t(d.cmds[k].text == "OK" ? 1 : 2));
        }
        void pokeWord(uint16_t table, size_t k, uint16_t word)
        {
            poke(uint16_t(table + 3 + 3 * k + 1), uint8_t(word & 0xFF));
            poke(uint16_t(table + 3 + 3 * k + 2), uint8_t(word >> 8));
        }

        // GUI_DIALOG on d from DESK's idle loop, to its first pass.
        void openAsk(const Dialog &d)
        {
            this->runToIdle();
            this->pokeFieldDialog(d);
            pokeDefaults(d, Base::kTable);
            auto *cpu = box_.getCpu();
            const uint16_t ret = uint16_t(idle_ - 1);
            cpu->pushByte(uint8_t(ret >> 8));
            cpu->pushByte(uint8_t(ret & 0xFF));
            cpu->reg.PC = lbl("GUI_DIALOG");
            cpu->reg.A = Base::kTable & 0xFF;
            cpu->reg.X = Base::kTable >> 8;
            for (long n = 0; cpu->reg.PC != dlgIdle_; ++n)
            {
                ASSERT_LT(n, 5'000'000L) << "the dialog never opened";
                ASSERT_NE(cpu->reg.PC, idle_) << "refused, code $" << std::hex << int(cpu->reg.A);
                this->tick();
            }
            this->at(d);
        }

        // Button b's 64x16 pixels as the screen shows them, and its label's alone.
        std::vector<uint8_t> shownButton(const Layout &l, int b)
        {
            const std::vector<uint8_t> font = this->readSetsKeep(0, 16);
            std::vector<uint8_t> out;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 64; ++x)
                    out.push_back(uint8_t(this->shownPixel(font, l.btn[b] * 8 + x, (l.cy + l.ch - 2) * 16 + y)));
            return out;
        }
        std::vector<uint8_t> labelOnly(int b)
        {
            std::vector<uint8_t> out(64 * 16, 0);
            this->put(out, 64, label(b), b == 0 ? 24 : 16, 0);
            return out;
        }
        // Button b shows its label, with the border or none and the focus mark or none.
        void expectButton(const Layout &l, int b, bool border, bool focus)
        {
            const std::vector<uint8_t> got = shownButton(l, b), text = labelOnly(b);
            long inked = 0, edge = 0, mark = 0, other = 0;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 64; ++x)
                {
                    const size_t i = size_t(y * 64 + x);
                    if (Base::inBorder(x, y)) edge += got[i] != (border ? 1 : 0);
                    else if (Base::inFocusMark(x, y)) mark += got[i] != (focus ? 1 : 0);
                    else if (text[i]) inked += got[i] != 1;
                    else other += got[i];
                }
            EXPECT_EQ(edge, 0) << label(b) << ": pixels that are not " << (border ? "its border" : "clear of a border");
            EXPECT_EQ(mark, 0) << label(b) << ": pixels that are not " << (focus ? "the focus mark" : "clear of the focus mark");
            EXPECT_EQ(inked, 0) << label(b) << ": label pixels lost";
            EXPECT_EQ(other, 0) << label(b) << ": pixels that are no part of it";
        }
        // Is byte i of screenBytes() in one of d's buttons' cells?
        static bool inButtons(const Layout &l, size_t i)
        {
            const int row = l.cy + l.ch - 2;
            for (int b : l.btn)
            {
                const size_t first = size_t(row / 3) * 3840 + size_t((row % 3) * 80 + b) * 16;
                if (b >= 0 && i >= first && i < first + 8 * 16) return true;
            }
            return false;
        }
        void tabs(int n)
        {
            for (int k = 0; k < n; ++k) ASSERT_NO_FATAL_FAILURE(this->keys("\t"));
        }
    };

    class DefaultTest : public WithDefault<DialogTableTest> {};

    // Criterion 1.
    TEST_F(DefaultTest, ReturnGivesTheButtonDbDefaultNamesAndAClickTheButtonClicked)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        for (int def : {0, 1})
            for (bool okFirst : {true, false})
                for (bool field : {false, true})
                {
                    SCOPED_TRACE(std::string(label(def)) + " the default, " + (okFirst ? "OK first" : "Cancel first") +
                                 (field ? ", a field" : ""));
                    const Dialog d = ask(def, okFirst, field);
                    for (int how : {2, 0, 1})
                    {
                        ASSERT_NO_FATAL_FAILURE(openAsk(d));
                        EXPECT_EQ(finish(d, how), how == 2 ? def + 1 : how + 1)
                            << (how == 2 ? "Return" : how == 0 ? "a click on OK" : "a click on Cancel");
                        ASSERT_EQ(peek(DLG_OPEN), 0);
                    }
                }
    }

    TEST_F(DefaultTest, TheLastDbDefaultCountsWhereverItStandsInTheTable)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        for (int last : {0, 1})
        {
            SCOPED_TRACE(label(last));
            const Cmd first{kDefault, label(1 - last)}, again{kDefault, label(last)};
            for (const Dialog &d : {Dialog{{first, again, {kText, "x"}, {kOk, ""}, {kCancel, ""}}},
                                    Dialog{{{kText, "x"}, {kOk, ""}, first, {kCancel, ""}, again}}})
            {
                const Layout l = layoutOf(d);
                ASSERT_EQ(l.ch, 6) << "a row for DB_DEFAULT";
                ASSERT_EQ(l.cw, 22);
                ASSERT_NO_FATAL_FAILURE(openAsk(d));
                expectRect(l);
                EXPECT_EQ(finish(d, 2), last + 1);
            }
        }
    }

    // Criterion 2. (That mfc.inc and mfcgui.h name the code: the gui_abi test.)
    TEST_F(DefaultTest, ADefaultTheTableDoesNotHaveOrThatIsNoButtonIsRefusedUntouched)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        ASSERT_TRUE(labels_.count("DLG_E_DEFAULT"));
        EXPECT_EQ(labels_.at("DLG_E_DEFAULT"), 0x27);
        struct Case { const char *what; std::vector<int> buttons; int word; };
        const std::vector<Case> cases = {{"Cancel, of OK alone", {kOk}, 2},      {"OK, of Cancel alone", {kCancel}, 1},
                                         {"0", {kOk, kCancel}, 0},                {"3", {kOk, kCancel}, 3},
                                         {"$80", {kOk, kCancel}, 0x80},           {"$0100", {kOk, kCancel}, 0x0100},
                                         {"$0101", {kOk, kCancel}, 0x0101},       {"$8002", {kOk, kCancel}, 0x8002}};
        for (const Case &c : cases)
            for (bool before : {true, false})
            {
                SCOPED_TRACE(std::string(c.what) + (before ? ", before the buttons" : ", after them"));
                Dialog d{{{kText, "x"}}};
                if (before) d.cmds.push_back({kDefault, ""});
                for (int b : c.buttons) d.cmds.push_back({b, ""});
                if (!before) d.cmds.push_back({kDefault, ""});
                pokeDialog(d);
                pokeWord(kTable, before ? 1 : d.cmds.size() - 1, uint16_t(c.word));
                ASSERT_NO_FATAL_FAILURE(expectDialogRefused(0x27));
            }
    }

    // Criteria 1 and 2 together: of two DB_DEFAULTs the last is the one judged, good or bad.
    TEST_F(DefaultTest, OfTwoDbDefaultsOnlyTheLastIsJudged)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const Dialog d{{{kText, "x"}, {kDefault, ""}, {kCancel, ""}, {kDefault, ""}}};
        for (int bad : {1, 0, 3, 0x0102})                    // OK, which it does not have, and no button
        {
            SCOPED_TRACE("word " + std::to_string(bad));
            pokeDialog(d);
            pokeWord(kTable, 1, 2);
            pokeWord(kTable, 3, uint16_t(bad));
            ASSERT_NO_FATAL_FAILURE(expectDialogRefused(0x27));
            pokeWord(kTable, 1, uint16_t(bad));
            pokeWord(kTable, 3, 2);
            runToIdle();
            ASSERT_NO_FATAL_FAILURE(start());
            EXPECT_EQ(finish(d, 2), kRCancel);
        }
    }

    // Criteria 3 and 4: the whole dialog, then each button's pixels by what they are for.
    TEST_F(DefaultTest, TheDefaultAloneHasABorderAndOpensWithTheFocus)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        for (int b : {0, 1})                                 // the marks touch no label, nor each other
        {
            const std::vector<uint8_t> text = labelOnly(b);
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 64; ++x)
                    ASSERT_LE(int(text[size_t(y * 64 + x)]) + inBorder(x, y) + inFocusMark(x, y), 1) << x << "," << y;
        }
        struct Case { std::string what; Dialog d; int def; };
        std::vector<Case> cases;
        for (int def : {0, 1})
        {
            const std::string name = label(def);
            cases.push_back({name + " named, OK first", ask(def, true), def});
            cases.push_back({name + " named, Cancel first", ask(def, false), def});
            cases.push_back({name + " the only button", only(def, false), def});
            cases.push_back({name + " the only button, named", only(def, true), def});
        }
        cases.push_back({"not named, OK first", ask(-1, true), 0});
        cases.push_back({"not named, Cancel first", ask(-1, false), 0});
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (const Case &c : cases)
        {
            SCOPED_TRACE(c.what);
            const Layout l = layoutOf(c.d);
            ASSERT_NO_FATAL_FAILURE(openAsk(c.d));
            ASSERT_NO_FATAL_FAILURE(expectShown(c.d, l, around));
            for (int b : {0, 1})
                if (l.btn[b] >= 0) expectButton(l, b, b == c.def, b == c.def);
            EXPECT_EQ(finish(c.d, 2), c.def + 1);
        }
    }

    TEST_F(DefaultTest, TheMarksAreTheSameWithATextField)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (int def : {0, 1})
        {
            SCOPED_TRACE(label(def));
            const Dialog d = ask(def, true, true);
            ASSERT_NO_FATAL_FAILURE(openAsk(d));
            ASSERT_NO_FATAL_FAILURE(expectFieldDialog(d, fieldLayout(d), around, "NAME", true));
            EXPECT_EQ(finish(d, 2), def + 1);
        }
    }

    // Criterion 5. planes() is the screen under the dialog (sets 0-8) and every colour;
    // screenBytes() is what shows.
    TEST_F(DefaultTest, TabMovesTheFocusMarkAloneAndTwoTabsPutTheScreenBack)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        scramble();
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (int def : {0, 1})
            for (bool okFirst : {true, false})
            {
                SCOPED_TRACE(std::string(label(def)) + (okFirst ? ", OK first" : ", Cancel first"));
                const Dialog d = ask(def, okFirst);
                const Layout l = layoutOf(d);
                ASSERT_NO_FATAL_FAILURE(openAsk(d));
                const std::vector<uint8_t> opened = screenBytes(), under = planes();
                for (int round = 0; round < 2; ++round)
                {
                    ASSERT_NO_FATAL_FAILURE(tabs(1));
                    ASSERT_NO_FATAL_FAILURE(expectShown(d, l, around, 1 - def));
                    expectButton(l, def, true, false);
                    expectButton(l, 1 - def, false, true);
                    const std::vector<uint8_t> now = screenBytes();
                    long outside = 0;
                    for (size_t i = 0; i < now.size(); ++i) outside += now[i] != opened[i] && !inButtons(l, i);
                    EXPECT_EQ(outside, 0) << "bytes outside the buttons' cells changed";
                    EXPECT_TRUE(planes() == under) << "a colour, or a set under the dialog, changed";
                    ASSERT_NO_FATAL_FAILURE(tabs(1));
                    EXPECT_TRUE(screenBytes() == opened) << "two Tabs did not put the screen back";
                    EXPECT_TRUE(planes() == under);
                }
                EXPECT_EQ(finish(d, 2), def + 1);
            }
    }

    TEST_F(DefaultTest, TabInADialogWithOneButtonChangesNothing)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (int button : {0, 1})
        {
            SCOPED_TRACE(label(button));
            const Dialog d = only(button, false);
            ASSERT_NO_FATAL_FAILURE(openAsk(d));
            const std::vector<uint8_t> opened = screenBytes(), under = planes();
            for (int n = 0; n < 3; ++n)
            {
                ASSERT_NO_FATAL_FAILURE(tabs(1));
                EXPECT_TRUE(screenBytes() == opened) << "Tab changed the screen";
                EXPECT_TRUE(planes() == under);
            }
            ASSERT_NO_FATAL_FAILURE(expectShown(d, layoutOf(d), around));
            EXPECT_EQ(finish(d, 2), button + 1);
        }
    }

    // Criterion 6.
    TEST_F(DefaultTest, ReturnPressesTheButtonWithTheFocus)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        for (int def : {-1, 0, 1})
            for (int n = 0; n <= 4; ++n)
            {
                SCOPED_TRACE((def < 0 ? std::string("not named") : label(def)) + ", Tabs: " + std::to_string(n));
                const Dialog d = ask(def);
                const int first = def < 0 ? 0 : def;
                ASSERT_NO_FATAL_FAILURE(openAsk(d));
                ASSERT_NO_FATAL_FAILURE(tabs(n));
                EXPECT_EQ(finish(d, 2), (n % 2 ? 1 - first : first) + 1);
            }
    }

    // Keys read in one pass: the first Return ends the dialog, and what follows it does nothing.
    TEST_F(DefaultTest, KeysQueuedAfterReturnDoNotChangeTheButtonItPressed)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        struct Case { const char *keys; bool moved; };
        for (int def : {0, 1})
            for (const Case &c : {Case{"\r\t\r", false}, Case{"\t\r\t\r", true}, Case{"\t\r\r", true}})
            {
                SCOPED_TRACE(std::string(label(def)) + (c.moved ? ", a Tab first" : "") + ", " +
                             std::to_string(std::strlen(c.keys)) + " keys");
                const Dialog d = ask(def);
                ASSERT_NO_FATAL_FAILURE(openAsk(d));
                for (const char *p = c.keys; *p; ++p) box_.getPia()->addKeypress(uint8_t(*p));
                for (const long end = frames_ + 8; box_.getCpu()->reg.PC != idle_ && frames_ < end;) tick();
                ASSERT_EQ(box_.getCpu()->reg.PC, idle_) << "still open";
                EXPECT_EQ(int(box_.getCpu()->reg.A), (c.moved ? 1 - def : def) + 1);
                runFrames(3);
            }
    }

    // Criterion 7. The focus stands first on the default and then on the other button.
    TEST_F(DefaultTest, NoKeyButTabMovesTheFocusAndNoneButReturnCloses)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (int def : {0, 1})
            for (int moved : {0, 1})
            {
                SCOPED_TRACE(std::string(label(def)) + (moved ? ", after a Tab" : ""));
                const Dialog d = ask(def);
                const int on = moved ? 1 - def : def;
                ASSERT_NO_FATAL_FAILURE(openAsk(d));
                ASSERT_NO_FATAL_FAILURE(tabs(moved));
                const std::vector<uint8_t> was = screenBytes();
                const auto still = [&](const std::string &what) {
                    SCOPED_TRACE(what);
                    ASSERT_NE(peek(DLG_OPEN), 0) << "it closed the dialog";
                    EXPECT_TRUE(screenBytes() == was) << "the screen changed";
                };
                ASSERT_NO_FATAL_FAILURE(keys("\x1B"));
                ASSERT_NO_FATAL_FAILURE(still("a lone ESC"));
                for (const char *seq : {"\x1B[A", "\x1B[B", "\x1B[C", "\x1B[D"})
                {
                    ASSERT_NO_FATAL_FAILURE(keys(seq));
                    ASSERT_NO_FATAL_FAILURE(still(std::string("ESC ") + (seq + 1)));
                    for (const char *p = seq; *p; ++p) ASSERT_NO_FATAL_FAILURE(keys(std::string(1, *p)));
                    ASSERT_NO_FATAL_FAILURE(still(std::string("ESC ") + (seq + 1) + ", a byte a pass"));
                }
                for (int c = 1; c < 256; ++c)
                    if (c != '\t' && c != '\r')
                    {
                        ASSERT_NO_FATAL_FAILURE(keys(std::string(1, char(c))));
                        ASSERT_NO_FATAL_FAILURE(still("key " + std::to_string(c)));
                    }
                ASSERT_NO_FATAL_FAILURE(expectShown(d, layoutOf(d), around, on));
                EXPECT_EQ(finish(d, 2), on + 1);
            }
    }

    // Criterion 8.
    TEST_F(DefaultTest, TabInADialogWithAFieldTypesNothingAndReturnKeepsTheTextAsTyped)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        const std::vector<uint8_t> before = planes(), around = colours(0, 0, 80, 25);
        for (int def : {0, 1})
        {
            SCOPED_TRACE(label(def));
            const Dialog d = ask(def, true, true);
            const Layout l = fieldLayout(d);
            ASSERT_NO_FATAL_FAILURE(openAsk(d));
            ASSERT_NO_FATAL_FAILURE(keys("\t"));
            ASSERT_NO_FATAL_FAILURE(expectFieldDialog(d, l, around, "NAME", true, 1 - def));
            EXPECT_EQ(buffer(), "NAME");
            ASSERT_NO_FATAL_FAILURE(keys("a\tb\tc"));          // after a Tab, and between two
            ASSERT_NO_FATAL_FAILURE(expectFieldDialog(d, l, around, "NAMEABC", true, 1 - def));
            ASSERT_NO_FATAL_FAILURE(keys("\x1B\t" "\x08" "d"));  // and after an ESC
            ASSERT_NO_FATAL_FAILURE(expectFieldDialog(d, l, around, "NAMEABD", true, def));
            ASSERT_NO_FATAL_FAILURE(keys("\t"));
            EXPECT_EQ(finish(d, 2), 1 - def + 1);
            EXPECT_EQ(buffer(), "NAMEABD");
            EXPECT_TRUE(guardsStand());
            EXPECT_TRUE(planes() == before) << "the close did not restore the screen";
        }
    }

    // Criterion 9.
    TEST_F(DefaultTest, TheCloseRestoresTheScreenWhereverTheFocusWasAndTheNextDialogStartsOnItsOwnDefault)
    {
        ASSERT_NO_FATAL_FAILURE(bootRefusals());
        scramble();
        const std::vector<uint8_t> before = planes(), around = colours(0, 0, 80, 25);
        for (int def : {0, 1})
            for (int next : {0, 1})
                for (int how : {2, 0, 1})
                {
                    SCOPED_TRACE(std::string(label(def)) + ", a Tab, then " + label(next) + ", closed " + std::to_string(how));
                    const Dialog d = ask(def), then = ask(next, false);
                    ASSERT_NO_FATAL_FAILURE(openAsk(d));
                    ASSERT_NO_FATAL_FAILURE(tabs(1));
                    EXPECT_EQ(finish(d, how), how == 2 ? 1 - def + 1 : how + 1);
                    EXPECT_TRUE(planes() == before) << "closed with the focus off the default";
                    ASSERT_NO_FATAL_FAILURE(openAsk(then));
                    ASSERT_NO_FATAL_FAILURE(expectShown(then, layoutOf(then), around));
                    EXPECT_EQ(finish(then, 2), next + 1);
                    EXPECT_TRUE(planes() == before) << "closed with the focus on the default";
                }
    }

    class DefaultProgramTest : public WithDefault<ToolkitTest> {};

    TEST_F(DefaultProgramTest, AProgramsDialogHasTheMarksAndTheFocusToo)
    {
        const std::vector<Dialog> dialogs = {ask(1), ask(1), ask(-1)};
        const int tabsSent[] = {1, 0, 1}, want[] = {kROk, kRCancel, kRCancel};
        ASSERT_NO_FATAL_FAILURE(bootProgram(dialogs));
        ASSERT_NO_FATAL_FAILURE(runToOpen());
        for (size_t k = 0; k < dialogs.size(); ++k) pokeDefaults(dialogs[k], uint16_t(kTables + 0x40 * k));
        for (uint16_t a = 0x0400; a < 0x0800; ++a) poke(a, 0xFF);
        ASSERT_NO_FATAL_FAILURE(runToOpened());
        const std::vector<uint8_t> before = planes(), around = colours(0, 0, 80, 25);
        for (size_t k = 0; k < dialogs.size(); ++k)
        {
            SCOPED_TRACE("dialog " + std::to_string(k));
            const Dialog &d = dialogs[k];
            const int def = defaultOf(d);
            go(k);
            for (long n = 0; box_.getCpu()->reg.PC != dlgIdle_; ++n)
            {
                ASSERT_LT(n, 5'000'000L) << "the dialog never opened";
                ASSERT_NE(box_.getCpu()->reg.PC, p_.back[k]) << "refused, code $" << std::hex << int(box_.getCpu()->reg.A);
                tick();
            }
            ASSERT_NO_FATAL_FAILURE(expectShown(d, layoutOf(d), around));
            ASSERT_NO_FATAL_FAILURE(tabs(tabsSent[k]));
            ASSERT_NO_FATAL_FAILURE(expectShown(d, layoutOf(d), around, tabsSent[k] ? 1 - def : def));
            box_.getPia()->addKeypress(0x0D);
            ASSERT_NO_FATAL_FAILURE(runToHold(k + 1));
            EXPECT_EQ(result(k), want[k]);
            EXPECT_FALSE(carry(k));
            EXPECT_TRUE(planes() == before) << "the close did not restore the screen";
        }
    }

    class DefaultDeskTest : public WithDefault<ClockTest> {};

    // Criterion 10: GUI_DEFAULT in a C program (tests/programs/deftest.c).
    TEST_F(DefaultDeskTest, ACProgramsDefaultIsTheCommandTheToolkitReadsAndReturnGivesIt)
    {
        const std::vector<uint8_t> file = readFile(TEST_PRG_DIR "/deftest.prg");
        ASSERT_GT(file.size(), 96u) << "no deftest.prg in " << TEST_PRG_DIR;
        const std::map<std::string, uint16_t> own = readLabels(TEST_PRG_DIR "/deftest.lbl");
        ASSERT_TRUE(own.count("_ask") && own.count("_result") && own.count("_done"));
        ASSERT_NO_FATAL_FAILURE(bootFiles({{"DEF.PRG", file, ""}}));
        box_.getMouse()->setSourceAttached(true);
        ASSERT_NO_FATAL_FAILURE(startClock());
        ASSERT_TRUE(font_.load());
        dlgIdle_ = lbl("GUI_DLG_IDLE");
        for (char c : std::string("DEF\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_NO_FATAL_FAILURE(runTo(0xB009));
        const uint16_t table = own.at("_ask"), done = own.at("_done");
        EXPECT_EQ(box_.getCpu()->reg.A | (box_.getCpu()->reg.X << 8), table);
        auto byte = [&](int a) { return int(file.at(size_t(a - 0x0800 + 2))); };
        const std::vector<int> ops = {kTitle, kLine, kDefault, kOk, kCancel, 0};
        for (size_t k = 0; k < ops.size(); ++k) EXPECT_EQ(byte(int(table + 3 + 3 * k)), ops[k]) << "command " << k;
        EXPECT_EQ(byte(table + 10), 2) << "the default's word is not Cancel's number";
        EXPECT_EQ(byte(table + 11), 0);

        const std::vector<uint8_t> around = colours(0, 0, 80, 25);
        for (long n = 0; box_.getCpu()->reg.PC != dlgIdle_; ++n)
        {
            ASSERT_LT(n, 5'000'000L) << "the dialog never opened";
            ASSERT_EQ(peek(done), 0) << "refused, code " << int(peek(own.at("_result")));
            tick();
        }
        const Dialog d{{{kTitle, "Delete"}, {kLine, "Delete NOTES.TXT?"}, {kDefault, "Cancel"}, {kOk, ""}, {kCancel, ""}}};
        ASSERT_NO_FATAL_FAILURE(expectShown(d, layoutOf(d), around));
        box_.getPia()->addKeypress(0x0D);
        for (const long end = frames_ + 20; peek(done) == 0 && frames_ < end;) tick();
        ASSERT_EQ(peek(done), 1) << "gui_dialog did not return";
        EXPECT_EQ(peek(own.at("_result")), kRCancel);
    }

    // Criterion 11 (ruling 193): DESK's start-up, $B000 to GUI_IDLE, runs none of this. A dialog
    // and a Tab then run all of it, so the watch can see it.
    TEST_F(DefaultDeskTest, StartUpRunsNoneOfTheMarksRoutines)
    {
        ASSERT_NO_FATAL_FAILURE(bootWindow({}));
        std::map<uint16_t, std::string> routines;
        for (const char *n : kMarkRoutines)
        {
            ASSERT_TRUE(labels_.count(n)) << n << " is not in the module";
            routines[lbl(n)] = n;
        }
        ASSERT_EQ(routines.size(), std::size(kMarkRoutines));
        std::set<std::string> ran;
        const auto watch = [&] {
            const auto it = routines.find(box_.getCpu()->reg.PC);
            if (it != routines.end()) ran.insert(it->second);
        };
        ASSERT_NO_FATAL_FAILURE(enterDeskAtPhase(0, "DESK\r"));
        onTick_ = watch;
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        EXPECT_TRUE(ran.empty()) << "start-up reached " << *ran.begin();
        onTick_ = nullptr;
        runFrames(3);                                                  // the clock's first draw
        ran.clear();
        const Dialog d = ask(1);
        onTick_ = watch;
        ASSERT_NO_FATAL_FAILURE(openAsk(d));
        ASSERT_NO_FATAL_FAILURE(tabs(1));
        EXPECT_EQ(finish(d, 2), kROk);
        onTick_ = nullptr;
        EXPECT_EQ(ran.size(), routines.size()) << "the watch did not see every routine with a dialog open";
    }

    // Criterion 12: with $0400-$07FF all $FF as DESK starts.
    TEST_F(DefaultDeskTest, TheFocusStartsOnTheDefaultAfterDeskStartedWithTheStatePageFullOfFF)
    {
        ASSERT_NO_FATAL_FAILURE(bootFiles({}));
        box_.getMouse()->setSourceAttached(true);
        ASSERT_TRUE(font_.load());
        ASSERT_NO_FATAL_FAILURE(startClock());
        dlgIdle_ = lbl("GUI_DLG_IDLE");
        for (char c : std::string("DESK\r")) box_.getPia()->addKeypress(uint8_t(c));
        ASSERT_NO_FATAL_FAILURE(runTo(0xB000));
        for (uint16_t a = 0x0400; a < 0x0800; ++a) poke(a, 0xFF);
        ASSERT_NO_FATAL_FAILURE(runToIdle());
        runFrames(3);
        ASSERT_TRUE(labels_.count("DLG_FOCUS"));
        EXPECT_GT(lbl("DLG_FOCUS"), lbl("FLD_ON"));
        EXPECT_LT(lbl("DLG_FOCUS"), 0x0490);
        for (int def : {1, 0, -1})
        {
            SCOPED_TRACE(def < 0 ? "not named" : label(def));
            const Dialog d = ask(def);
            const std::vector<uint8_t> around = colours(0, 0, 80, 25);
            ASSERT_NO_FATAL_FAILURE(openAsk(d));
            ASSERT_NO_FATAL_FAILURE(expectShown(d, layoutOf(d), around));
            EXPECT_EQ(finish(d, 2), (def < 0 ? 0 : def) + 1);
        }
        EXPECT_EQ(peek(0x05FF), 0xFF) << "the tests' mark was written";
    }
}
