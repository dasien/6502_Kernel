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

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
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

    std::vector<uint8_t> readFile(const std::string &path)
    {
        std::ifstream f(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
    }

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
        void boot()
        {
            image_ = (std::filesystem::temp_directory_path() / "mfc_desk_test.img").string();
            const std::vector<uint8_t> img =
                Fat16ImageBuilder::build({{"DESK.PRG", deskPrg_, ""}});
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

        // Set up what a running desktop leaves in the machine, by hand: the pointer
        // shown with capture claimed, the raster interrupt on, the relaunch flag set,
        // and a soft font set 3 with 'A' scribbled.
        void dirtyTheMachine()
        {
            box_.getMouse()->setSourceAttached(true);
            poke(Mouse::kRegControl, 0x01);                       // capture
            ASSERT_TRUE(box_.getMouse()->captured());
            poke(PTR_FLAGS, peek(PTR_FLAGS) | PTR_SHOWN);
            poke(VIC::kRegRasterCtl, VIC::kRasterEnable);
            ASSERT_NE(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0);
            poke(GUI_RETURN, 1);
            const uint16_t at = 3 * 4096 + 'A' * 16;
            poke(VIC::kRegFontLo, uint8_t(at & 0xFF));
            poke(VIC::kRegFontHi, uint8_t(at >> 8));
            for (int i = 0; i < 16; ++i) poke(VIC::kRegFontData, 0xFF);
        }

        // Font set 3's 'A' read back through the font port.
        bool setThreeAIsCp437()
        {
            const uint16_t at = 3 * 4096 + 'A' * 16;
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
        // Stepped one instruction at a time, the CPU is in the module's window
        // (it calls the kernel for each key poll, so not on every step).
        int inModule = 0;
        for (int i = 0; i < 2000; ++i)
        {
            box_.runInstructions(1);
            const uint16_t pc = box_.getCpu()->reg.PC;
            if (pc >= 0xB000 && pc < 0xF000) ++inModule;
        }
        EXPECT_GT(inModule, 0) << "the module is not what is running";
    }

    TEST_F(DeskTest, QQuitsThroughTheQuitSequenceToThePrompt)
    {
        for (char q : {'Q', 'q'})
        {
            SCOPED_TRACE(std::string("key ") + q);
            boot();
            launch();
            dirtyTheMachine();
            ASSERT_FALSE(setThreeAIsCp437());

            type(std::string(1, q));

            expectAtPrompt();
            EXPECT_EQ(peek(VIC::kRegRasterCtl) & VIC::kRasterEnable, 0) << "raster still on";
            EXPECT_TRUE(setThreeAIsCp437()) << "font set 3 not reset to CP437";
            EXPECT_EQ(peek(GUI_RETURN), 0);
            // Ruling 68: K_PTR_SHOW with A=0 -- hidden, capture released, PTR_SHOWN clear.
            EXPECT_EQ(peek(PTR_FLAGS) & PTR_SHOWN, 0) << "PTR_SHOWN left set";
            EXPECT_FALSE(box_.getMouse()->captured());
            EXPECT_EQ(peek(Mouse::kRegControl), 0x00);
        }
    }

    TEST_F(DeskTest, AnotherKeyDoesNotQuit)
    {
        boot();
        launch();
        type("A");
        EXPECT_EQ(bank(), 2);
        type("x1 ");
        EXPECT_EQ(bank(), 2);
    }

    TEST_F(DeskTest, ALoneEscDoesNotQuit)
    {
        boot();
        launch();
        type("\x1B");
        EXPECT_EQ(bank(), 2);
        type("\x1B");
        EXPECT_EQ(bank(), 2);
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
