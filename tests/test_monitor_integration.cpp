/**
 * @file test_monitor_integration.cpp
 * @brief Integration tests for 6502 Monitor Commands
 *
 * This file tests the complete 6502 kernel by:
 * - Loading the actual kernel ROM
 * - Sending keyboard commands via PIA
 * - Capturing screen output via VIC
 * - Verifying expected responses
 */

#include <iostream>
#include <string>
#include <vector>
#include <iomanip>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#if defined(_WIN32)
#include <process.h>    // _popen/_pclose
#else
#include <sys/wait.h>   // WIFEXITED/WEXITSTATUS for the fsck.fat subprocess
#endif
#include "computer/Computer6502.h"
#include "computer/PowerSwitch.h"
#include "computer/VIC.h"
#include "support/fat16_image.h"

// Repository examples/ directory, passed in by CMake so the suite can build the
// shipped sources the way examples/README.md tells users to.
#ifndef MFC_EXAMPLES_DIR
#define MFC_EXAMPLES_DIR ""
#endif

// Path to the host's FAT checker, found by CMake. Empty when dosfstools is not
// installed, in which case the host-interop check reports SKIP instead of failing.
#ifndef MFC_FSCK_FAT
#define MFC_FSCK_FAT ""
#endif

// BASIC's page-2 output vector (PG2_TABS: ccflag $0200, ccbyte, ccnull, VEC_CC,
// VEC_IN, then VEC_OUT). Only valid while BASIC is the running module.
static constexpr uint16_t kBasicVecOut = 0x0207;

// DOS_MOUNTED (dos.asm): 0 = not mounted. Cleared by the harness whenever it swaps
// the backing image, so the DOS re-reads the BPB instead of reusing cached geometry.
static constexpr uint16_t kDosMounted = 0x0300;

// DOS_VERSION: two bytes, major then minor, immediately after the eight-byte
// "MFC-DOS\0" signature at the ROM base. The VERSION command prints them, and
// this test derives its expectation from them rather than restating the number
// -- a literal here would fail on every version bump while still not checking
// the thing it claims to, since a hardcoded string in the print routine would
// satisfy it just as well.
static constexpr uint16_t kDosVersion = 0x8808;

// MODULE_BANK ($FE23): which bank is mapped into $B000-$DFFF. 0 = window is RAM.
// The monitor is bank 4, so this is how the harness sees it come and go.
static constexpr uint16_t kModuleBank = 0xFE23;
static constexpr uint8_t  kMonBank    = 4;

// The assembler module's source-text buffer (SRC_BUF in assembler.asm). Nothing
// shares that symbol with the host build, so this tracks it by hand -- it moved
// down with the DOS ROM base when user RAM shrank to $0800-$87FF.
static constexpr uint16_t kAsmSrcBuf = 0x7800;

// Run a command, collect everything it printed, and return its exit status.
//
// Spawning a child is the one place this suite talks to the host OS directly, and
// the two families disagree twice over: the pipe calls are spelled differently, and
// POSIX hands back a wait status that has to be decoded where Windows hands back the
// exit code as it is. Returns -1 if the child could not be started or did not exit
// normally, which the caller reports as a failure like any other bad status.
static int runCaptured(const std::string& cmd, std::string& out) {
#if defined(_WIN32)
    FILE* pipe = _popen(cmd.c_str(), "r");
#else
    FILE* pipe = popen(cmd.c_str(), "r");
#endif
    if (pipe == nullptr) return -1;

    char buf[256];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) out += buf;

#if defined(_WIN32)
    return _pclose(pipe);
#else
    const int status = pclose(pipe);
    return (status >= 0 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
#endif
}

class MonitorIntegrationTester {
public:
    MonitorIntegrationTester() : tests_passed(0), tests_failed(0) {
        // Power on the system and let it initialize
        computer.power_on();
        // Allow kernel initialization. RESET zeroes the 12KB module window
        // (~90K cycles), then the DOS draws the sign-on splash; give boot ample
        // room to reach the command prompt before the first test runs.
        computer.runInstructions(300000);

        std::cout << "6502 Monitor Integration Test Suite" << std::endl;
        std::cout << "===================================" << std::endl;
    }

    void runAllTests() {
        std::cout << "\nRunning integration tests...\n" << std::endl;

        // The machine boots into the DOS shell. Exercise the DOS first, then the
        // ROM modules (launched from the DOS by name, returning to the DOS), then
        // drop into the monitor (MON) for the pure-monitor command tests.
        testDosShell();
        testUserRamTopBoundary();
        testRomWindowBoundaries();
        testPromptColorReset();
        testPagerLongType();
        testDosRemainingVerbs();
        testTheme();
        testDosMissingArgUsage();
        testDosFileVerbs();
        testDosSaveDiskFullReclaims();
        testSaveLoadAtTopOfUserRam();
        testDosTransfer();
        testDosUtils();
        testDate();
        testFileTimestamp();
        testDosDrawers();
        testDosCrossDrawer();
        testDiskStaysHostCleanAfterGuestWrites();
        testHostFileNamedByTheGuest();
        testRunDiskProgram();
        testRunOverride();
        testDosWarmUnmapsBank();
        testRunNotFound();
        testAsmModuleRetired();

        // Launch-by-name for a ROM module: FORTH runs via its MODULE_DIR name and
        // returns to the DOS prompt on exit. (BANK_LAUNCH clears the screen.)
        testForthModule();

        // Monitor tests run inside MON.
        sendCommand("MON");
        testMonitorIsBankModule();
        testMonitorLSRetired();

        testClearScreen();
        testHelpCommand();
        testScrollIntegrity();
        testGoPromptNewline();
        testFillCommand();
        testFillMoveStateGuards();
        testReadCommand();
        testMoveCommand();
        testMoveOverlapBackward();
        testSearchCommand();
        testWriteCommand();
        testStackCommand();
        testZeroPageCommand();
        testZeroPageShowsItsOwnCursorBytes();
        testHexToDecimal();
        testDecimalToHex();
        testDecimalOverflowNoCorruption();
        testMoveDestEqualsEnd();
        testMoveOverlapClearKeepsData();
        testEscAtPromptNoError();
        // The assembler is part of the monitor now (it was bank 2, "DEV TOOLS"),
        // so these run at the monitor prompt using its colon grammar.
        testDisassembler();
        testDisassemblerBackspace();
        testDisassemblerEscMidline();
        testAssembler();
        testTwoPassAssembler();
        testTwoPassDirectives();
        testAssemblerListing();
        testAssemblerCaseInsensitive();
        testAssemblerForwardEquate();
        testAssemblerRangeDiagnostics();
        testAssemblerLongLineDiagnosed();
        testAssemblerOriginGuards();
        testSourceSurvivesRunAndRebuild();
        testLineNumbersCountBlankLines();
        testShippedExamplesAssemble();


        // Must run last: it launches BASIC, which keeps running and would
        // otherwise consume the keystrokes of any following test.
        testBankLaunch();

        // Runs on a machine of its own -- it switches that machine off, and nothing
        // can follow a halted CPU.
        testShutdown();

        // Print summary
        printSummary();
    }

    ~MonitorIntegrationTester() {
        if (!disk_path_.empty()) {
            std::error_code ec;
            std::filesystem::remove(disk_path_, ec);
        }
    }

    // Number of failed assertions (0 = all passed). Lets main() return a
    // non-zero exit code so ctest actually flags integration regressions.
    int failureCount() const { return tests_failed; }

    // Build a FAT16 image with the given files and point the block device at it,
    // so the '@' DOS preview command has a disk to read.
    //
    // The default geometry is small so the suite can rebuild an image per test
    // cheaply. Pass kHostFat16Clusters (and numFats 2) for a volume real host
    // tools would recognise -- see testDiskStaysHostCleanAfterGuestWrites.
    void mountDisk(const std::vector<mfcdos_test::Fat16File>& files,
                   uint32_t dataClusters = mfcdos_test::Fat16ImageBuilder::kDefaultDataClusters,
                   uint8_t numFats = mfcdos_test::Fat16ImageBuilder::kNumFats) {
        if (disk_path_.empty()) {
            disk_path_ = (std::filesystem::temp_directory_path() /
                          "mfcdos_monitor_disk.img").string();
        }
        const std::vector<uint8_t> img = mfcdos_test::Fat16ImageBuilder::build(
            files, dataClusters, numFats);
        std::ofstream f(disk_path_, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(img.data()),
                static_cast<std::streamsize>(img.size()));
        f.close();
        computer.getBlockDevice()->setImagePath(disk_path_);

        // Swapping the image out from under a mounted filesystem is a media change,
        // and the DOS has no way to notice one: _FS_MOUNT caches the BPB geometry
        // and _FS_ENSURE_MOUNT short-circuits on DOS_MOUNTED forever after. Clearing
        // the flag is the host standing in for a media-change signal, forcing the
        // next FS call to re-read the boot sector. Without it a mount whose geometry
        // differs from the previous image writes through the old layout -- root
        // directory sectors land on top of the FAT.
        computer.getMemory()->write(kDosMounted, 0x00);
    }

    // The user RAM / DOS ROM boundary, checked on the running machine rather than
    // against a synthetic image. The unit tests in test_memory_banking.cpp drive
    // this off Memory::kDosRomStart, so they follow the constant wherever it goes
    // and cannot catch the constant disagreeing with dos_memory.cfg. These pin the
    // real thing: the top byte of user RAM takes a write, the first byte of the DOS
    // ROM does not, and the figure the DOS reports to the user matches.
    void testUserRamTopBoundary() {
        // $87FF is the last byte of user RAM: writable through the monitor's own
        // fill, and readable back.
        sendCommand("MON");
        clearScreen();
        sendCommand("F:87FF-87FF,3C");
        verifyMemEquals(0x87FF, 0x3C, "top of user RAM ($87FF) is writable");

        // $8800 is the DOS ROM base -- the store is discarded. Its real content is
        // the DOS signature 'M', which also proves dos.rom linked where the host
        // expects it.
        verifyMemEquals(0x8800, 'M', "DOS ROM base ($8800) holds the signature");
        clearScreen();
        sendCommand("F:8800-8800,3C");
        verifyMemEquals(0x8800, 'M', "a write to the DOS ROM base is discarded");
        sendCommand("Q");

        // And the number the DOS puts in front of the user agrees with the map.
        clearScreen();
        sendCommand("MEMMAP", 400000);
        verifyResponse("$0800-$87FF USER RAM   (32K)",
                       "MEMMAP reports the shifted user RAM range");
        verifyResponse("$8800-$AFFF DOS ROM   (10K)",
                       "MEMMAP reports the shifted DOS ROM range");
    }

    // The MFC/OS DOS shell: boots to its banner, CATALOG/TYPE work, and MON
    // launches the monitor with Q returning to the shell. Runs FIRST (at the DOS
    // prompt), then leaves us in the monitor for the rest of the suite.
    void testDosShell() {
        // Boot landed at the DOS shell.
        verifyResponse("MFC/OS", "Boots into the MFC/OS shell");
        verifyResponse("]", "DOS prompt is ]");

        // CATALOG + TYPE against a mounted disk.
        std::string greet = "HOWDY\r\n";
        mountDisk({{"GREET.TXT", std::vector<uint8_t>(greet.begin(), greet.end())},
                   {"ZEBRA.DAT", std::vector<uint8_t>(30, 'Z')}});
        sendCommand("CATALOG");
        verifyResponse("GREET.TXT", "DOS CATALOG lists GREET.TXT");
        verifyResponse("ZEBRA.DAT", "DOS CATALOG lists ZEBRA.DAT");
        sendCommand("TYPE GREET.TXT");
        verifyResponse("HOWDY", "DOS TYPE prints file contents");

        // Unknown command is reported clearly.
        sendCommand("FROB");
        verifyResponse("COMMAND NOT FOUND", "Unknown command reports COMMAND NOT FOUND");

        // MON launches the monitor: its MFC sign-on banner shows on entry...
        sendCommand("MON");
        verifyResponse("MFC MONITOR", "MON shows the MFC sign-on banner");
        sendCommand("?");
        verifyResponse("MONITOR COMMANDS", "MON launches the monitor");
        // Q returns to the DOS shell (HELP's built-in list proves we're back).
        sendCommand("Q");
        sendHelp();
        verifyResponse("RENAME", "Q returns to the DOS shell");
        // HELP is now a two-column verb/description list (like the monitor's ?).
        verifyResponse("clear the screen", "HELP shows command descriptions");
    }

    // THEME: the display colours.
    //
    // Attributes name palette slots, so loading the palette changes what the
    // machine looks like without any program knowing. A program with an opinion
    // about its colours loads its own and the shell puts the theme back, which is
    // the mechanism that lets a game assert colours a theme must not override.
    void testTheme() {
        auto slot = [&](int i, uint8_t &r, uint8_t &g, uint8_t &b) {
            computer.getVideoChip()->paletteColor(static_cast<uint8_t>(i), r, g, b);
        };
        uint8_t r = 0, g = 0, b = 0;

        sendCommand("THEME AMBER", 400000);
        slot(2, r, g, b);
        verifyTrue(r == 0xff && g == 0xcc && b == 0x2f, "THEME sets the text colour");
        slot(0, r, g, b);
        verifyTrue(r == 0x2c && g == 0x1c && b == 0x15, "THEME sets the background");

        // Bare THEME lists what there is, marking the active one. Checking every
        // name matters more than it looks: the table is data, and a theme whose
        // record is mistyped simply never appears rather than failing loudly.
        clearScreen();
        sendCommand("THEME", 400000);
        for (const char *name : {"GREEN", "MONO", "AMBER", "SLATE",
                                 "TURBO", "CYAN", "PAPER", "LINEN"}) {
            verifyResponse(name, std::string("THEME lists ") + name);
        }

        // Spot-check one dark and one light for their actual values -- a
        // mistyped hex digit would otherwise only show up by eye.
        sendCommand("THEME MONO", 400000);
        slot(2, r, g, b);
        verifyTrue(r == 0xff && g == 0xff && b == 0xff, "MONO is white text");
        slot(0, r, g, b);
        verifyTrue(r == 0x00 && g == 0x00 && b == 0x00, "MONO is a black ground");

        sendCommand("THEME LINEN", 400000);
        slot(0, r, g, b);
        verifyTrue(r == 0xef && g == 0xf1 && b == 0xf5, "LINEN is a light ground");
        slot(2, r, g, b);
        verifyTrue(r == 0x4c && g == 0x4f && b == 0x69, "LINEN is slate ink");

        sendCommand("THEME AMBER", 400000);   // back to where the rest expects

        // The shell reclaims the palette, so a program that loads its own colours
        // need not restore them -- and one that forgets cannot leave the shell
        // wearing them. Stand in for such a program by writing the port directly.
        computer.getMemory()->write(Computer::VIC::kRegPaletteIdx, 6);   // slot 2
        computer.getMemory()->write(Computer::VIC::kRegPaletteData, 0x11);
        computer.getMemory()->write(Computer::VIC::kRegPaletteData, 0x22);
        computer.getMemory()->write(Computer::VIC::kRegPaletteData, 0x33);
        slot(2, r, g, b);
        verifyTrue(r == 0x11, "the stand-in program's palette took effect");

        sendCommand("CLS", 400000);          // any command returns us to the prompt
        slot(2, r, g, b);
        verifyTrue(r == 0xff && g == 0xcc && b == 0x2f,
                   "the prompt restored the theme after a program changed it");

        // An unknown name says so rather than silently doing nothing.
        clearScreen();
        sendCommand("THEME NOSUCH", 400000);
        verifyResponse("NO SUCH THEME", "an unknown theme is reported");

        // Back to the machine's own colours for the tests that follow.
        sendCommand("THEME GREEN", 400000);
        slot(2, r, g, b);
        verifyTrue(r == 0x00 && g == 0xff && b == 0x00, "THEME GREEN restores the default");
    }

    // The two verbs no other test drives. _DOS_DISPATCH is table-driven, so every
    // verb's entry is data: a mistranscribed or missing row would only show up when
    // that particular verb is typed. CLEAR is also the alias case (CLEAR and CLS
    // must reach the same handler), and BANKS was the last built-in with no coverage.
    void testDosRemainingVerbs() {
        mountDisk({{"MARK.TXT", std::vector<uint8_t>(4, 'Q')}});

        // CLEAR is an alias of CLS: put something on screen, then check it is gone.
        sendCommand("CATALOG");
        verifyResponse("MARK.TXT", "CATALOG printed before CLEAR");
        sendCommand("CLEAR", 200000);
        verifyAbsent("MARK.TXT", "CLEAR (alias of CLS) clears the screen");

        // BANKS lists the ROM modules from the kernel's MODULE_DIR catalog.
        sendCommand("BANKS", 300000);
        verifyResponse("BASIC", "BANKS lists the BASIC module");
        verifyResponse("FORTH", "BANKS lists the FORTH module");
        verifyResponse("MON", "BANKS lists the monitor module");
        // ASM was bank 2 until the assembler was folded into the monitor. The
        // catalog must not offer a module that is not installed -- launching it
        // would map an empty bank. (Screen was cleared by CLEAR just above.)
        verifyAbsent("ASM", "BANKS no longer lists the retired ASM module");
        // Bank 2 is the GUI now, but it is launched by DESK.PRG, not by a MODULE_DIR
        // record, so BANKS (which lists only MODULE_DIR) is unchanged by it.
        verifyAbsent("GUI", "BANKS does not list the GUI (bank 2 is not in MODULE_DIR)");
        verifyAbsent("DESK", "BANKS does not list DESK");
    }

    // A verb that needs an argument and is given none must print USAGE and leave the
    // shell usable. This path had no coverage at all, and it is the one
    // _DOS_ARG_OR_USAGE changed: on a missing argument the helper discards its own
    // JSR return address (PLA/PLA) and tail-jumps to the usage message, so
    // _DOS_PERR_USAGE's RTS unwinds to the handler's caller. Get that wrong and the
    // handler resumes with a corrupt stack, or the stack leaks two bytes per error.
    // Repeating it ten times and then requiring the shell to still work is the
    // probe for a leak; a single case would not notice.
    void testDosMissingArgUsage() {
        mountDisk({{"KEEP.TXT", std::vector<uint8_t>(4, 'K')}});

        clearScreen();
        sendCommand("ERASE", 200000);            // no filename
        verifyResponse("USAGE", "ERASE with no argument prints USAGE");

        clearScreen();
        sendCommand("SAVE", 200000);
        verifyResponse("USAGE", "SAVE with no argument prints USAGE");

        clearScreen();
        sendCommand("RENAME", 200000);
        verifyResponse("USAGE", "RENAME with no argument prints USAGE");

        for (int i = 0; i < 10; ++i) sendCommand("ERASE", 120000);

        // Still alive and functional after eleven usage errors?
        clearScreen();
        sendCommand("CATALOG", 300000);
        verifyResponse("KEEP.TXT", "Shell still works after repeated USAGE errors");
        verifyAbsent("USAGE", "CATALOG output is not a stale USAGE message");
    }

    // DOS file verbs: SAVE (with .PRG header) / LOAD / RENAME / ERASE, exercised
    // at the DOS prompt as a round trip. Runs while still in the DOS shell.
    void testDosFileVerbs() {
        mountDisk({}); // empty formatted disk
        // Poke "HI!" and SAVE the range (writes a 2-byte load-address header).
        computer.getMemory()->write(0x0900, 'H');
        computer.getMemory()->write(0x0901, 'I');
        computer.getMemory()->write(0x0902, '!');
        sendCommand("SAVE DEMO.BIN,0900-0902");
        verifyResponse("SAVED", "DOS SAVE reports SAVED");
        sendCommand("CATALOG");
        verifyResponse("DEMO.BIN", "Saved file appears in CATALOG");

        // LOAD with an explicit address loads the body (past the header) there.
        sendCommand("LOAD DEMO.BIN,0A00");
        verifyResponse("LOADED", "DOS LOAD reports LOADED");
        verifyMemEquals(0x0A00, 'H', "LOAD body byte 0 -> $0A00");
        verifyMemEquals(0x0A02, '!', "LOAD body byte 2 -> $0A02");

        // LOAD without an address uses the header's load address ($0900). Zero it
        // first so a successful load must restore it from the file.
        computer.getMemory()->write(0x0900, 0x00);
        sendCommand("LOAD DEMO.BIN");
        verifyMemEquals(0x0900, 'H', "LOAD uses the file's header address");

        // RENAME then confirm the new name catalogs.
        sendCommand("RENAME DEMO.BIN,RENAMED.BIN");
        verifyResponse("RENAMED", "DOS RENAME reports RENAMED");
        sendCommand("CATALOG");
        verifyResponse("RENAMED.BIN", "Renamed file appears in CATALOG");

        // ERASE the renamed file.
        sendCommand("ERASE RENAMED.BIN");
        verifyResponse("ERASED", "DOS ERASE reports ERASED");
    }

    // Regression: a SAVE that runs out of clusters must not leak its partial
    // chain. The write-error path used to jump straight to WRITE ERROR without
    // calling _FS_CLOSE, so the directory entry kept first_cluster=0/size=0 while
    // the clusters stayed chained -- and _DOS_FREE_CHAIN stops below cluster 2, so
    // ERASE walked from cluster 0 and freed nothing. The space was gone for good
    // and the volume could never be written to again.
    //
    // This drives the real DOS shell (not the FS ABI) because the bug lives in the
    // shell's error path. The volume is filled by FAT allocation rather than by
    // shrinking it -- a tiny volume does not work, because the DOS derives its
    // cluster count from the BPB and the block device simply grows the host file,
    // so the write "succeeds" past the intended end. 124 + 1 of 128 clusters are
    // taken, leaving 3; BIG.DAT (2050 bytes = 5 clusters) allocates 3 and fails.
    // The discriminating assertion is the SECOND SAVE: it only succeeds if the
    // ERASE actually recovered those 3 clusters.
    // IMPORT/EXPORT with a guest-supplied host filename.
    //
    // The host file used to come only from a Qt picker, which put every host-file
    // verb out of reach of a test: the dialog code is behind QT_GUI (not defined
    // here), so all four paths returned kFileError unconditionally. Naming the file
    // from the 6502 side is what makes them reachable -- and it is why this test
    // could not have been written before.
    //
    // Names resolve against the working directory, which for this suite is bin/.
    void testHostFileNamedByTheGuest() {
        const std::string content = "MFC HOST FILE\r\n";
        mountDisk({{"SRC.TXT", std::vector<uint8_t>(content.begin(), content.end())}});

        std::filesystem::remove("EXPD.TXT");

        // EXPORT: disk -> host, no dialog.
        clearScreen();
        sendCommand("EXPORT SRC.TXT,EXPD.TXT", 900000);
        verifyResponse("EXPORTED", "EXPORT to a named host file succeeds");

        bool wrote = std::filesystem::exists("EXPD.TXT");
        std::string got;
        if (wrote) {
            std::ifstream f("EXPD.TXT", std::ios::binary);
            got.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }
        verifyTrue(wrote, "EXPORT created the host file it was told to");
        verifyTrue(got == content, "the host file holds what the disk file held");

        // IMPORT: host -> disk, no dialog. Round-trips through the same name.
        clearScreen();
        sendCommand("IMPORT BACK.TXT,EXPD.TXT", 900000);
        verifyResponse("IMPORTED", "IMPORT from a named host file succeeds");
        clearScreen();
        sendCommand("TYPE BACK.TXT", 900000);
        verifyResponse("MFC HOST FILE", "the imported file reads back on the disk");

        // A name the host cannot write. The point is not the failure -- it is that
        // the 6502 is told about it: closeStream() reports the flush result, and
        // before this test nothing checked that the DOS passes it on.
        std::filesystem::create_directory("EXPDIR.TXT");
        clearScreen();
        sendCommand("EXPORT SRC.TXT,EXPDIR.TXT", 900000);
        verifyResponse("HOST I/O ERROR", "EXPORT reports a host write it could not do");

        std::filesystem::remove("EXPD.TXT");
        std::filesystem::remove_all("EXPDIR.TXT");
    }

    void testDosSaveDiskFullReclaims() {
        std::string a = "hi\r\n";
        // Explicitly 128 clusters: this test is ABOUT running out of room, so it
        // needs a volume it can nearly fill. It rode the suite default until that
        // became the host cluster count, at which point 124 clusters left 3,971
        // free and the SAVE below simply succeeded.
        mountDisk({{"FILL.DAT", std::vector<uint8_t>(124 * 512, 'F')},   // 124 clusters
                   {"A.TXT", std::vector<uint8_t>(a.begin(), a.end())}}, // 1 cluster
                  /*dataClusters=*/128);

        clearScreen();                                   // DOS mode -> CLS
        sendCommand("SAVE BIG.DAT,0800-0FFF", 900000);   // needs 5 clusters, 3 free
        verifyResponse("WRITE ERROR", "SAVE past end of disk reports WRITE ERROR");

        clearScreen();
        sendCommand("ERASE BIG.DAT", 300000);
        verifyResponse("ERASED", "Partially written file can be erased");

        // The reclaimed clusters must be usable again. The clearScreen() above is
        // load-bearing: verifyAbsent() below would pass on the stale WRITE ERROR.
        clearScreen();
        sendCommand("SAVE OK.DAT,0800-08FF", 300000);    // 258 bytes = 1 cluster
        verifyResponse("SAVED", "Space is reclaimed after erasing a failed SAVE");
        verifyAbsent("WRITE ERROR", "Reclaimed disk is writable again");

        // A.TXT must have survived all of it.
        clearScreen();
        sendCommand("TYPE A.TXT", 300000);
        verifyResponse("hi", "Pre-existing file survives a failed SAVE + ERASE");
    }

    // SAVE/LOAD sitting exactly on the top of user RAM. The DOS walks an address
    // range to a boundary that moved (twice this cycle -- $8FFF, then $87FF), and
    // off-by-one mistakes in that kind of loop only show up on the edge: a SAVE
    // that reads one byte too many takes it out of DOS ROM and writes it to the
    // file, and a LOAD that writes one too many loses it silently, because ROM
    // discards stores. Every other SAVE test here uses a small range near $0900,
    // where either bug is invisible.
    void testSaveLoadAtTopOfUserRam() {
        mountDisk({});
        Computer::Memory *mem = computer.getMemory();

        // 128 bytes whose last byte is the last byte of user RAM.
        for (uint16_t a = 0x8780; a <= 0x87FF; ++a)
            mem->write(a, static_cast<uint8_t>(0xC0 | (a & 0x0F)));
        const uint8_t dosFirst = mem->read(Computer::Memory::kDosRomStart);

        sendCommand("SAVE TOP.BIN,8780-87FF", 900000);
        verifyResponse("SAVED", "SAVE accepts a range ending at the last RAM byte");

        // 128 data bytes + the 2-byte .PRG load-address header. A SAVE that ran one
        // past the end would store 131 and quietly include a byte of DOS ROM.
        clearScreen();
        sendCommand("CATALOG", 600000);
        verifyResponse("130", "SAVE wrote exactly the range, not one byte more");

        // Wipe the range and the byte below it, then restore from the header.
        for (uint16_t a = 0x877F; a <= 0x87FF; ++a) mem->write(a, 0x00);
        clearScreen();
        sendCommand("LOAD TOP.BIN", 900000);
        verifyResponse("LOADED", "LOAD restores a file that ends at the boundary");

        verifyMemEquals(0x8780, 0xC0, "first byte of the range round-tripped");
        verifyMemEquals(0x87FE, 0xCE, "penultimate byte round-tripped");
        verifyMemEquals(0x87FF, 0xCF, "LAST byte of user RAM round-tripped");
        verifyMemEquals(0x877F, 0x00, "LOAD wrote nothing below the range");
        verifyMemEquals(Computer::Memory::kDosRomStart, dosFirst,
                        "DOS ROM is untouched across the boundary");
    }

    // Launch-by-name for a disk program (.PRG). Save a tiny program (header +
    // body ending in RTS) to the disk, type its name, and confirm it loaded at
    // its header address, ran (wrote a marker), and returned to the ] prompt.
    void testRunDiskProgram() {
        // .PRG: header $0820, body = LDA #$42 / STA $0900 / RTS
        std::vector<uint8_t> prg = {0x20, 0x08, 0xA9, 0x42, 0x8D, 0x00, 0x09, 0x60};
        mountDisk({{"RUNME.PRG", prg}});
        computer.getMemory()->write(0x0820, 0x00); // clear load target + marker
        computer.getMemory()->write(0x0900, 0x00);
        sendCommand("RUNME.PRG", 300000);
        verifyMemEquals(0x0820, 0xA9, "Program body loaded at its header address");
        verifyMemEquals(0x0900, 0x42, "Disk program ran (wrote its marker)");
        // Launch-by-name defaults the .PRG extension: "RUNME" runs "RUNME.PRG".
        computer.getMemory()->write(0x0900, 0x00);
        sendCommand("RUNME", 300000);
        verifyMemEquals(0x0900, 0x42, "Launch without .PRG resolves to the .PRG file");
        // Launch-by-name passes the command tail to the program in DOS_ARGBUF ($0382),
        // so "EDIT SYSTEM/DIAL.LST" can open that file. Verify the arg is captured.
        computer.getMemory()->write(0x0900, 0x00);
        sendCommand("RUNME.PRG SYSTEM/DIAL.LST", 300000);
        verifyMemEquals(0x0900, 0x42, "Program with an argument still runs");
        {
            std::string arg;
            for (int i = 0; i < 40; i++) { uint8_t b = readMem(0x0382 + i); if (!b) break; arg += (char)b; }
            bool ok = (arg == "SYSTEM/DIAL.LST");
            std::cout << std::left << std::setw(30) << "Launch arg in DOS_ARGBUF"
                      << ": " << (ok ? "PASS" : "FAIL");
            if (!ok) { std::cout << " (got '" << arg << "')"; tests_failed++; } else tests_passed++;
            std::cout << std::endl;
        }
        // Back at the DOS prompt and responsive (program RTS'd to DOS_WARM).
        sendHelp();
        verifyResponse("RENAME", "Returned to the DOS prompt after the program");
    }

    // The '&' override runs a disk program even when a ROM module shares its name.
    void testRunOverride() {
        // Disk file named "MON" (same as the monitor module -- this used to be
        // "ASM" until the assembler was folded into the monitor and that module
        // name retired). Body: LDA #$37 / STA $0950 / RTS at header $0930.
        std::vector<uint8_t> prg = {0x30, 0x09, 0xA9, 0x37, 0x8D, 0x50, 0x09, 0x60};
        mountDisk({{"MON", prg}});
        computer.getMemory()->write(0x0950, 0x00);
        sendCommand("&MON", 300000);  // force the disk version
        verifyMemEquals(0x0950, 0x37, "& override ran the disk program over the module");
    }

    // A program that maps a module bank and exits through JMP DOS_WARM ($AF1E), as
    // a desktop-launched program does, must leave MODULE_BANK at 0 at the prompt.
    void testDosWarmUnmapsBank() {
        // header $0960: LDA #$02 / STA $FE23 / JMP $AF1E
        std::vector<uint8_t> prg = {0x60, 0x09, 0xA9, 0x02, 0x8D, 0x23, 0xFE, 0x4C, 0x1E, 0xAF};
        mountDisk({{"BANKWARM.PRG", prg}});
        sendCommand("BANKWARM.PRG", 300000);
        verifyMemEquals(0xFE23, 0x00, "DOS_WARM unmaps MODULE_BANK");
        sendHelp();
        verifyResponse("RENAME", "Prompt responsive after DOS_WARM unmap");
    }

    // A name that is neither a command, a module, nor a file reports not found.
    void testRunNotFound() {
        mountDisk({{"REAL.PRG", std::vector<uint8_t>{0x00, 0x08, 0x60}}});
        sendCommand("GHOST.PRG");
        verifyResponse("COMMAND NOT FOUND", "Unknown program reports not found");
    }

    // ASM is retired: the assembler is part of the monitor now. The name must fall
    // through to "not found" like any other, rather than resolving to a bank that
    // is no longer installed -- BANK_LAUNCH would map an empty window and read $00
    // (BRK) at the entry.
    void testAsmModuleRetired() {
        clearScreen();
        sendCommand("ASM", 300000);
        verifyResponse("COMMAND NOT FOUND", "ASM is retired and does not resolve");
        // ...and the machine is still usable afterwards.
        sendCommand("CLS");
        sendCommand("VERSION", 200000);
        verifyResponse("MFC/OS", "shell still responsive after the retired name");
    }

    // IMPORT/EXPORT (host <-> filesystem). In a console build there is no file
    // picker, so the host open fails; confirm the verbs are recognized and fail
    // gracefully (no hang/crash) rather than reporting COMMAND NOT FOUND.
    void testDosTransfer() {
        mountDisk({{"AFILE.TXT", std::vector<uint8_t>(10, 'A')}});
        sendCommand("IMPORT NEWF.TXT");
        verifyResponse("HOST I/O ERROR", "IMPORT handles no host dialog gracefully");
        // EXPORT of an existing file reaches the host write (then errors, no GUI).
        sendCommand("EXPORT AFILE.TXT");
        verifyResponse("HOST I/O ERROR", "EXPORT reaches host write, errors gracefully");
        // EXPORT of a missing file fails before any host I/O.
        sendCommand("EXPORT NOPE.TXT");
        verifyResponse("FILE NOT FOUND", "EXPORT of a missing file reports not found");
    }

    // DOS utility batch: VER, MEM, FREE, COPY, wildcard CATALOG, MORE (incl. its
    // pager). Runs at the DOS prompt.
    void testDosUtils() {
        std::string greet = "HOWDY\r\n";
        std::string note  = "NOTE\r\n";
        std::string longtxt;
        for (int i = 1; i <= 25; ++i) longtxt += "L" + std::to_string(i) + "\r\n";
        mountDisk({{"GREET.TXT", std::vector<uint8_t>(greet.begin(), greet.end())},
                   {"ZEBRA.DAT", std::vector<uint8_t>(30, 'Z')},
                   {"NOTE.TXT",  std::vector<uint8_t>(note.begin(), note.end())},
                   {"LONG.TXT",  std::vector<uint8_t>(longtxt.begin(), longtxt.end())}});

        // VERSION / MEMMAP are static info commands.
        const std::string version =
            "MFC/OS " + std::to_string(computer.getMemory()->read(kDosVersion)) +
            "." + std::to_string(computer.getMemory()->read(kDosVersion + 1));
        sendCommand("VERSION");
        verifyResponse(version, "VERSION reports the OS version from DOS_VERSION");
        sendCommand("MEMMAP");
        verifyResponse("USER RAM", "MEMMAP shows the memory map");

        // DISKFREE scans the FAT and reports free space (decimal bytes + KB).
        sendCommand("DISKFREE", 400000);
        verifyResponse("DISK FREE", "DISKFREE reports free space");

        // COPY duplicates a file (read into RAM, write back out).
        sendCommand("COPY GREET.TXT,COPYOF.TXT", 400000);
        verifyResponse("COPIED", "COPY reports COPIED");
        sendCommand("TYPE COPYOF.TXT");
        verifyResponse("HOWDY", "COPY's destination has the source's contents");

        // Wildcard CATALOG: *.TXT lists the .TXT files but not ZEBRA.DAT.
        sendCommand("CLS");
        sendCommand("CAT *.TXT");
        verifyResponse("GREET.TXT", "Wildcard CAT lists matching .TXT files");
        verifyAbsent("ZEBRA", "Wildcard CAT excludes non-matching files");

        // MORE on a short file prints it (no pager pause needed).
        sendCommand("CLS");
        sendCommand("MORE NOTE.TXT");
        verifyResponse("NOTE", "MORE prints a short file");

        // MORE on a 25-line file pauses once (--MORE--); a queued space resumes it
        // through to the last line. Queue the command, then the space, then run.
        sendCommand("CLS");
        for (char c : std::string("MORE LONG.TXT\r")) computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress(' ');   // resume past the single page break
        computer.runInstructions(3000000);
        verifyResponse("L25", "MORE pages through a long file after a keypress");
    }

    // DATE reads the RTC ($FE55-$FE5C) and prints the date + time. Pin UTC and
    // inject a fixed timestamp so the output is deterministic.
    void testDate() {
        setenv("TZ", "UTC", 1);
        tzset();
        std::tm t{};
        t.tm_year = 2021 - 1900;
        t.tm_mon = 3 - 1;   // March
        t.tm_mday = 4;
        t.tm_hour = 5;
        t.tm_min = 6;
        t.tm_sec = 7;
        const std::time_t e = timegm(&t); // 2021-03-04 05:06:07 UTC (a Thursday)
        computer.getRtc()->setTimeProvider([e] { return e; });

        sendCommand("DATE");
        verifyResponse("THU 2021-03-04 05:06:07", "DATE shows the RTC date and time");
    }

    // Files written by DOS are stamped from the RTC; CATALOG shows the date/time.
    // testDate() has pinned the RTC to 2021-03-04 05:06, so a file created now
    // must list with that timestamp; the host-built SEED.TXT shows the build date.
    void testFileTimestamp() {
        mountDisk({{"SEED.TXT", std::vector<uint8_t>(10, 'X')}});
        sendCommand("COPY SEED.TXT,STAMPED.TXT", 400000);
        sendCommand("CLS");
        sendCommand("CAT", 400000);
        verifyResponse("MODIFIED", "CATALOG header has a MODIFIED column");
        verifyResponse("STAMPED.TXT", "the new file is listed");
        verifyResponse("2021-03-04 05:06", "CATALOG shows the RTC timestamp on a written file");
        verifyResponse("2026-01-01 00:00", "host-built file shows the build date");
    }

    // Drawers (one-level FAT16 subdirectories). All drawers are created at
    // runtime (the image builder is root-only), exercising the write engine.
    void testDosDrawers() {
        mountDisk({}); // empty formatted disk
        // Create a drawer; it lists with the <D> tag.
        sendCommand("NEWDRAWER UTILS", 400000);
        verifyResponse("DRAWER CREATED", "NEWDRAWER creates a drawer");
        sendCommand("CATALOG");
        verifyResponse("UTILS", "CATALOG lists the drawer");
        verifyResponse("<D>", "CATALOG marks a drawer with <D>");

        // Enter it (prompt shows the name) and create a file inside.
        sendCommand("OPEN UTILS");
        verifyResponse("UTILS]", "OPEN switches to the drawer (prompt shows it)");
        computer.getMemory()->write(0x0900, 'Z');
        sendCommand("SAVE INDRW.BIN,0900-0900", 400000);
        verifyResponse("SAVED", "SAVE writes into the open drawer");
        sendCommand("CATALOG");
        verifyResponse("INDRW.BIN", "CATALOG inside the drawer lists its file");

        // Back to root: the drawer's file is not visible there.
        sendCommand("CLOSE");
        sendCommand("CLS");
        sendCommand("CATALOG");
        verifyAbsent("INDRW.BIN", "the drawer's file is hidden from root");

        // Cross-checks resolved through the current dir: a drawer is not a file.
        sendCommand("TYPE UTILS");
        verifyResponse("FILE NOT FOUND", "TYPE refuses a drawer (not a file)");

        // One-level guard: can't make a drawer inside a drawer.
        sendCommand("OPEN UTILS");
        sendCommand("NEWDRAWER INNER");
        verifyResponse("NOT IN ROOT", "NEWDRAWER is rejected inside a drawer");
        sendCommand("CLOSE");

        // DROPDRAWER refuses a non-empty drawer, then succeeds once emptied.
        sendCommand("CLS");
        sendCommand("DROPDRAWER UTILS");
        verifyResponse("DRAWER NOT EMPTY", "DROPDRAWER refuses a non-empty drawer");
        sendCommand("OPEN UTILS");
        sendCommand("ERASE INDRW.BIN");
        sendCommand("CLOSE");
        sendCommand("DROPDRAWER UTILS", 400000);
        verifyResponse("DRAWER DROPPED", "DROPDRAWER removes an empty drawer");
        sendCommand("CLS");
        sendCommand("CATALOG");
        verifyAbsent("UTILS", "the dropped drawer is gone from CATALOG");

        // Growable directory: a drawer's directory chains a 2nd cluster past 14
        // files (16 entries/cluster - ./..). Create 15 to force the growth and
        // confirm the 15th (which lives in the new cluster) lists.
        sendCommand("NEWDRAWER BIG", 400000);
        sendCommand("OPEN BIG");
        for (int i = 1; i <= 15; ++i) {
            char cmd[32];
            std::snprintf(cmd, sizeof(cmd), "SAVE D%d.B,0900-0900", i);
            computer.getMemory()->write(0x0900, static_cast<uint8_t>('0' + (i % 10)));
            sendCommand(cmd, 600000);
        }
        sendCommand("CLS");
        sendCommand("CATALOG", 1500000);
        verifyResponse("D15.B", "growable drawer lists a file in its 2nd cluster");
        // tidy up so later tests see a clean disk
        sendCommand("CLOSE");
    }

    // Cross-drawer COPY (qualified paths) + the new MOVE command.
    void testDosCrossDrawer() {
        mountDisk({}); // empty disk
        computer.getMemory()->write(0x0900, 'H');
        computer.getMemory()->write(0x0901, 'I');
        sendCommand("SAVE A.TXT,0900-0901", 400000);
        sendCommand("NEWDRAWER BOX", 400000);

        // COPY root -> drawer, then read it back inside the drawer.
        sendCommand("COPY A.TXT,BOX/B.TXT", 600000);
        verifyResponse("COPIED", "COPY root -> drawer");
        sendCommand("OPEN BOX");
        sendCommand("TYPE B.TXT");
        verifyResponse("HI", "copied file readable in the drawer");
        sendCommand("CLOSE");

        // COPY drawer -> root, contents intact.
        sendCommand("COPY BOX/B.TXT,/C.TXT", 600000);
        verifyResponse("COPIED", "COPY drawer -> root");
        sendCommand("TYPE C.TXT");
        verifyResponse("HI", "drawer->root copy has the right contents");

        // MOVE root -> drawer: source disappears from root, lands in the drawer.
        sendCommand("MOVE C.TXT,BOX/D.TXT", 600000);
        verifyResponse("MOVED", "MOVE root -> drawer reports MOVED");
        sendCommand("CLS"); sendCommand("CATALOG");
        verifyAbsent("C.TXT", "MOVE removed the source from root");
        sendCommand("OPEN BOX"); sendCommand("CLS"); sendCommand("CATALOG");
        verifyResponse("D.TXT", "MOVE created the file in the drawer");
        sendCommand("CLOSE");

        // MOVE drawer -> root.
        sendCommand("MOVE BOX/B.TXT,/E.TXT", 600000);
        verifyResponse("MOVED", "MOVE drawer -> root reports MOVED");
        sendCommand("CLS"); sendCommand("CATALOG");
        verifyResponse("E.TXT", "moved file is now in root");

        // Same-dir MOVE behaves like a rename.
        sendCommand("MOVE A.TXT,F.TXT", 600000);
        verifyResponse("MOVED", "same-dir MOVE renames");
        sendCommand("CLS"); sendCommand("CATALOG");
        verifyResponse("F.TXT", "renamed file present");
        verifyAbsent("A.TXT", "old name gone after same-dir MOVE");

        // A two-level path is rejected.
        sendCommand("COPY A/B/C.TXT,X.TXT");
        verifyResponse("FILE NOT FOUND", "two-level path is rejected");
    }

    // The top of the map: a 16 KB module window ($B000-$EFFF) under a 4 KB kernel
    // BIOS ($F000-$FFFF). Worth asserting on the running machine, because the host
    // loads kernel.rom by subtracting the window base from each segment address --
    // when the kernel moved from $E000 to $F000 a stale literal there computed an
    // offset past the end of the file, loaded nothing, and left the CPU sitting at
    // $0000 with no error message of any kind. Every one of these would have caught
    // it on the first run.
    void testRomWindowBoundaries() {
        Computer::Memory* mem = computer.getMemory();

        // The kernel is actually resident and the reset vector points into it.
        const uint16_t reset = mem->read(0xFFFC) | (mem->read(0xFFFD) << 8);
        if (reset >= Computer::Memory::kKernelRomStart) { tests_passed++; }
        else { tests_failed++; }
        std::cout << std::left << std::setw(30) << "reset vector points into ROM"
                  << ": " << (reset >= Computer::Memory::kKernelRomStart ? "PASS" : "FAIL")
                  << " ($" << std::hex << reset << std::dec << ")" << std::endl;
        verifyMemEquals(0xF000, 0xD8, "kernel BIOS is resident at $F000 (CLD)");

        // $F000 is ROM: writes are discarded.
        mem->write(0xF000, 0x5A);
        verifyMemEquals(0xF000, 0xD8, "a write to kernel ROM is discarded");

        // The 4 KB reclaimed from the kernel is window RAM now, not ROM. Bank 0 is
        // selected at the DOS prompt, so the whole window reads and writes as RAM.
        verifyMemEquals(kModuleBank, 0x00, "window is bank 0 at the DOS prompt");
        mem->write(0xE000, 0x3C);
        verifyMemEquals(0xE000, 0x3C, "$E000 is window RAM (was kernel ROM)");
        mem->write(0xEFFF, 0xC3);
        verifyMemEquals(0xEFFF, 0xC3, "$EFFF is the top of the window");
    }

    // Host interop after the GUEST has written. fat16_image_clean checks a freshly
    // built, host-authored image; nothing checked an image the machine itself wrote
    // to, which is the dangerous direction. Orphaned cluster chains, a second FAT
    // that disagrees with the first, and clobbered drawer entries are all produced
    // by the DOS write path, and a host "repairing" any of them discards data. Our
    // own assertions can only confirm the driver agrees with itself; fsck is an
    // independent reader of the same bytes. So: run every write verb over the
    // image, then hand it to the host's checker.
    void testDiskStaysHostCleanAfterGuestWrites() {
        // Two FATs at the host cluster count: the geometry mkfs.fat and
        // newfs_msdos actually produce, and the only one fsck can read. FAT type
        // is derived from the cluster count, not declared -- under 4085 clusters
        // the standard says FAT12, so the suite's small default volume is parsed
        // as 12-bit by any host tool and every reading off it is noise. The second
        // FAT is what makes the driver's mirroring live: the two copies drifting
        // apart is the corruption a host "repair" turns into data loss.
        mountDisk({{"SEED.TXT", std::vector<uint8_t>(600, 'S')}},   // spans 2 clusters
                  mfcdos_test::Fat16ImageBuilder::kHostFat16Clusters, /*numFats=*/2);

        // Grow a file past one cluster through the write path, then free it again:
        // allocating and releasing a multi-cluster chain is where orphans appear.
        for (uint16_t i = 0; i < 600; ++i)
            computer.getMemory()->write(0x0900 + i, static_cast<uint8_t>('A' + (i % 26)));
        sendCommand("SAVE LONG.BIN,0900-0B57", 900000);
        verifyResponse("SAVED", "multi-cluster SAVE succeeds");

        // A drawer, a file inside it, and the cross-directory verbs.
        sendCommand("NEWDRAWER ARCHIVE", 400000);
        sendCommand("COPY LONG.BIN,ARCHIVE/KEPT.BIN", 900000);
        sendCommand("MOVE SEED.TXT,ARCHIVE/SEED.TXT", 900000);
        sendCommand("RENAME LONG.BIN,RENAMED.BIN", 400000);

        // Free a multi-cluster chain, and empty + drop a drawer so its directory
        // cluster is returned to the FAT too.
        sendCommand("ERASE RENAMED.BIN", 400000);
        sendCommand("OPEN ARCHIVE");
        sendCommand("ERASE KEPT.BIN", 400000);
        sendCommand("ERASE SEED.TXT", 400000);
        sendCommand("CLOSE");
        sendCommand("DROPDRAWER ARCHIVE", 400000);
        verifyResponse("DRAWER DROPPED", "drawer dropped after emptying it");

        // Reuse the freed space: a fresh file must land in reclaimed clusters
        // without inheriting anything from the chains just released.
        computer.getMemory()->write(0x0900, 'R');
        sendCommand("SAVE REUSE.BIN,0900-0900", 400000);
        verifyResponse("SAVED", "space freed by the workload is reusable");

        verifyImageHostClean("guest-written image is clean FAT16");

        // The scratch area is shared with later tests that expect it clear.
        for (uint16_t i = 0; i < 600; ++i) computer.getMemory()->write(0x0900 + i, 0x00);
    }

    // The monitor is module bank 4, not kernel ROM. Everything else in this suite
    // exercises the commands; these check the banking itself, which is the part
    // that has no other symptom until something is badly wrong.
    void testMonitorIsBankModule() {
        // We are inside the monitor here (the suite entered it with MON).
        verifyMemEquals(kModuleBank, kMonBank, "monitor runs with its bank mapped");

        // The documented blind spot, asserted so it reads as a decision rather than
        // a bug: the monitor sits in the window it would otherwise show. $B000 is
        // the entry table's JMP ($4C), not bank-0 RAM.
        clearScreen();
        sendCommand("R:B000-B000");
        verifyResponse("4C", "R: in the window shows the monitor's own ROM");

        // Q must unmap on the way out (RETURN_FROM_MODULE), or 12 KB of the DOS's
        // scratch RAM would stay hidden behind this ROM for the rest of the session.
        sendCommand("Q");
        verifyMemEquals(kModuleBank, 0x00, "Q unmaps the monitor bank");
        computer.getMemory()->write(0xB000, 0x5A);
        verifyMemEquals(0xB000, 0x5A, "window is writable RAM again after Q");

        // BANKS lists it alongside the other modules.
        clearScreen();
        sendCommand("BANKS", 400000);
        verifyResponse("MON", "BANKS lists the monitor module");
        sendCommand("MON");   // back in for the remaining monitor tests
    }

    // "? LINE nnnn" has to name the right line or it is worse than no diagnostic.
    // The reader used to consume a terminator and then swallow the next byte if it
    // was also CR or LF -- meant for CRLF pairs, but it cannot tell $0A$0A (a blank
    // line) from $0D$0A (one ending). A blank line after a content line vanished
    // from the count, so every error after the first blank pointed one line high.
    // That is what made a bad identifier on line 17 of colors.asm report LINE 0010.
    void testLineNumbersCountBlankLines() {
        struct { const char *src; const char *want; const char *name; } cases[] = {
            {".ORG $0800\nBADNAMEISWAYTOOLONG = 1\n.END\n", "0002",
             "line number with no blank lines"},
            {".ORG $0800\n\nBADNAMEISWAYTOOLONG = 1\n.END\n", "0003",
             "blank line before the error is counted"},
            {".ORG $0800\n\n\nBADNAMEISWAYTOOLONG = 1\n.END\n", "0004",
             "two blank lines are both counted"},
            {".ORG $0800\r\n\r\nBADNAMEISWAYTOOLONG = 1\r\n.END\r\n", "0003",
             "CRLF pair still counts as one ending"},
        };
        for (auto &c : cases) {
            uint16_t addr = kAsmSrcBuf;
            for (const char *p = c.src; *p; ++p)
                computer.getMemory()->write(addr++, static_cast<uint8_t>(*p));
            computer.getMemory()->write(addr, 0);
            clearScreen();
            sendCommand("B:", 1000000);
            verifyResponse(std::string("? LINE ") + c.want, c.name);
            sendKey(0x1B, 200000);
        }
    }

    // examples/README.md tells users they can assemble these in the built-in
    // assembler. For a long time most of them could not: nine of the twelve use
    // identifiers longer than the old 8-character limit and five use .byte with a
    // string, and the only feedback was "? LINE nnnn" pointing at the wrong line.
    // Documentation that does not work is worse than none, so this builds all of
    // them every run.
    void testShippedExamplesAssemble() {
        const std::string dir = MFC_EXAMPLES_DIR;
        if (dir.empty()) {
            std::cout << std::left << std::setw(30) << "shipped examples assemble"
                      << ": SKIP (examples dir not configured)" << std::endl;
            return;
        }
        int built = 0, failed = 0;
        std::string firstFailure;
        for (const auto &e : std::filesystem::directory_iterator(dir)) {
            if (e.path().extension() != ".asm") continue;
            std::ifstream f(e.path());
            std::string src((std::istreambuf_iterator<char>(f)),
                            std::istreambuf_iterator<char>());
            uint16_t addr = kAsmSrcBuf;
            for (char c : src) computer.getMemory()->write(addr++, static_cast<uint8_t>(c));
            computer.getMemory()->write(addr, 0);
            clearScreen();
            sendCommand("B:", 4000000);
            const std::string scr = getScreenText();
            const size_t k = scr.find("? LINE");
            if (k == std::string::npos) { ++built; }
            else {
                ++failed;
                if (firstFailure.empty())
                    firstFailure = e.path().filename().string() + " " + scr.substr(k, 11);
            }
            sendKey(0x1B, 200000);
        }
        std::cout << std::left << std::setw(30) << "shipped examples assemble" << ": "
                  << (failed == 0 ? "PASS" : "FAIL");
        if (failed) {
            std::cout << " (" << failed << " of " << (built + failed)
                      << " failed; first: " << firstFailure << ")";
            tests_failed++;
        } else {
            std::cout << " (" << built << " files)";
            tests_passed++;
        }
        std::cout << std::endl;
    }

    // The reason the assembler was folded into the monitor, asserted rather than
    // claimed. Before, running what you had just built meant ESC out of the ASM
    // module to the DOS and MON back in -- two bank swaps, and SRC_BUF and the
    // symbol table gone with them, so every iteration started with a reload. Now
    // build, run, inspect, patch and rebuild all happen at one prompt, and the
    // source is still there at the end of it.
    void testSourceSurvivesRunAndRebuild() {
        assembleSource(".ORG $0900\n"
                       "VAL = $5A\n"
                       "START:  LDA #VAL\n"
                       "        STA $0940\n"
                       "        RTS\n"
                       ".END\n");

        // Built and runnable, without leaving the monitor.
        computer.getMemory()->write(0x0940, 0x00);
        clearScreen();
        sendCommand("G:0900", 300000);
        verifyMemEquals(0x0940, 0x5A, "G: ran the code B: just built");

        // Patch the immediate operand in place and re-run -- still no bank swap.
        sendCommand("W:0901");
        for (char c : std::string("3C")) computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress('\r');
        computer.runInstructions(5000);
        computer.getPia()->addKeypress(27);          // ESC out of write mode
        computer.runInstructions(3000);
        computer.getMemory()->write(0x0940, 0x00);
        sendCommand("G:0900", 300000);
        verifyMemEquals(0x0940, 0x3C, "W: patch takes effect on the next G:");

        // The point: rebuild with NO reload. If the run had cost us the module,
        // SRC_BUF would be gone and B: would emit nothing; instead it reassembles
        // and puts the original operand back over the patch.
        computer.getMemory()->write(0x0900, 0x00);
        computer.getMemory()->write(0x0901, 0x00);
        clearScreen();
        sendCommand("B:", 400000);
        verifyResponse("OK", "B: rebuilds after a G: without reloading source");
        verifyMemEquals(0x0900, 0xA9, "rebuild re-emitted the opcode");
        verifyMemEquals(0x0901, 0x5A, "rebuild restored the pre-patch operand");

        // The symbol table survived too: VAL and START still resolve.
        computer.getMemory()->write(0x0940, 0x00);
        sendCommand("G:0900", 300000);
        verifyMemEquals(0x0940, 0x5A, "rebuilt code runs with its symbols intact");
        sendKey(0x1B, 200000);
    }

    // The monitor's L:/S: host commands are retired (now invalid -> ERROR?).
    // S: is retired (host save dialog; use the DOS SAVE/EXPORT verbs). L: is NOT
    // retired any more -- it was reclaimed for "load assembler source" when the
    // assembler was folded in, which is what the letter always meant.
    void testMonitorLSRetired() {
        clearScreen();
        sendCommand("S:0800-0810");
        verifyResponse("ERROR?", "Monitor S: is retired");
        clearScreen();
        sendCommand("H:1234");
        verifyResponse("ERROR?", "H: is retired (hex conversion moved to $:)");
    }

private:
    Computer::Computer6502 computer;
    std::string disk_path_;
    int tests_passed;
    int tests_failed;
    bool in_monitor_ = false;   // false = at the DOS ']' prompt (where we boot)

    // Default cycle budget is generous so multi-line output (e.g. the help
    // listing, ~18 lines) fully prints and the keystroke queue drains before
    // the next command - otherwise a backlog delays later commands past their
    // verification point.
    bool sendCommand(const std::string& command, int cycles = 60000) {
        // Track which shell we are talking to, so clearScreen() can pick the right
        // clear command (the DOS and the monitor do not share a command set).
        if (command == "MON") in_monitor_ = true;
        else if (command == "Q") in_monitor_ = false;

        // Send each character
        for (char c : command) {
            computer.getPia()->addKeypress(c);
        }
        // Send enter
        computer.getPia()->addKeypress('\r');

        // Run cycles to process command
        computer.runInstructions(cycles);
        return true;
    }

    std::string getScreenText() {
        auto& screen_buffer = computer.getVideoChip()->getScreenBuffer();
        std::string content;

        // Convert screen buffer to string (80x25 = kScreenSize cells)
        for (int i = 0; i < Computer::VIC::kScreenSize; ++i) {
            uint8_t ch = screen_buffer[i];
            if (ch >= 0x20 && ch <= 0x7E) {
                content += static_cast<char>(ch);
            } else {
                content += ' ';
            }
        }
        return content;
    }

    bool verifyResponse(const std::string& expected, const std::string& test_name) {
        std::string screen = getScreenText();
        bool found = screen.find(expected) != std::string::npos;

        std::cout << std::left << std::setw(30) << test_name << ": "
                  << (found ? "PASS" : "FAIL");

        if (!found) {
            std::cout << " (Expected: '" << expected << "')";
            tests_failed++;
        } else {
            tests_passed++;
        }
        std::cout << std::endl;

        return found;
    }

    // Clear the screen so a following verifyResponse() can't match stale text
    // (e.g. "OK" left by a prior command, or hex digits inside an echoed command).
    // Clear the screen so a test's assertions cannot match leftover text. The two
    // shells have different verbs: the monitor clears with "C:", the DOS with
    // "CLS". Sending the wrong one does NOT clear -- it prints an error and leaves
    // the old screen in place, which silently makes verifyAbsent() vacuous and can
    // let a verifyResponse() match output from an earlier command. in_monitor_ is
    // maintained by sendCommand() (MON enters, Q leaves).
    void clearScreen() {
        sendCommand(in_monitor_ ? "C:" : "CLS");
    }

    // Launch the assembler module by name from the DOS prompt (replaces the old
    // B:-menu path). BANK_LAUNCH clears the screen, so callers needn't. The module
    // returns to the DOS prompt on ESC.
    // Was: launch the bank-2 assembler by name. The assembler is part of the
    // monitor now, so its commands are typed straight at the monitor prompt and
    // there is nothing to launch. Kept as a no-op so the call sites still read as
    // "make sure the assembler is available here".
    void launchAsm() {}

    // Regression: after a program leaves the VIC attribute latch on a non-default
    // colour (as TERM does when a BBS ends on white), the DOS prompt must reclaim
    // the default green ($02) rather than inherit the stale colour.
    void testPromptColorReset() {
        computer.getMemory()->write(0xFE31, 0x07);   // white latch, as if left by TERM
        sendCommand("");                              // empty line -> DOS reprints ']'
        auto& chars = computer.getVideoChip()->getScreenBuffer();
        auto& cols  = computer.getVideoChip()->getColorBuffer();
        int idx = -1;
        for (int i = 0; i < Computer::VIC::kScreenSize; ++i)
            if (chars[i] == ']') idx = i;             // the newest (bottom) prompt
        bool ok = (idx >= 0 && cols[idx] == 0x02);
        std::cout << std::left << std::setw(30) << "Prompt reclaims default colour"
                  << ": " << (ok ? "PASS" : "FAIL");
        if (!ok) {
            std::cout << " (]' colour=$" << std::hex << std::uppercase
                      << (idx >= 0 ? (int)cols[idx] : -1) << std::dec << ")";
            tests_failed++;
        } else {
            tests_passed++;
        }
        std::cout << std::endl;

        // CLEAR_SCREEN clears in the default colour even when the latch was left
        // on another colour, so the whole plane (incl. the blank cursor cell) is
        // $02 -- otherwise the block cursor, drawn from its cell's colour, is stale.
        computer.getMemory()->write(0xFE31, 0x07);   // white latch again
        sendCommand("CLS");
        bool clr = (cols[80 * 12 + 40] == 0x02);      // a mid-screen blank cell
        std::cout << std::left << std::setw(30) << "CLS clears in default colour"
                  << ": " << (clr ? "PASS" : "FAIL");
        if (!clr) { std::cout << " (colour=$" << std::hex << std::uppercase
                              << (int)cols[80 * 12 + 40] << std::dec << ")"; tests_failed++; }
        else tests_passed++;
        std::cout << std::endl;
    }

    // System-wide pager: a file longer than one screen must pause with --MORE--
    // (the kernel pages all output now, so plain TYPE pages), then complete after
    // ENTER. This exercises the shared pager that also covers BASIC/ASM/FORTH.
    void testPagerLongType() {
        std::string big;
        for (int i = 1; i <= 30; ++i) big += "LINE" + std::to_string(i) + "\r\n";
        mountDisk({{"BIG.TXT", std::vector<uint8_t>(big.begin(), big.end())}});
        clearScreen();
        sendCommand("TYPE BIG.TXT", 2'000'000);        // fills a screen, then pauses
        verifyResponse("--MORE--", "TYPE pauses with the pager on a long file");
        computer.getPia()->addKeypress('\r');          // continue past the page break
        computer.runInstructions(2'000'000);
        verifyResponse("LINE30", "TYPE completes after the pager continue");
    }

    // Read a byte straight from emulator RAM - robust, unlike screen scraping.
    uint8_t readMem(uint16_t address) {
        return computer.getMemory()->read(address);
    }

    // Plain boolean assertion, for facts that are not screen text or memory bytes.
    bool verifyTrue(bool ok, const std::string& test_name) {
        std::cout << std::left << std::setw(30) << test_name << ": "
                  << (ok ? "PASS" : "FAIL") << std::endl;
        if (ok) tests_passed++; else tests_failed++;
        return ok;
    }

    bool verifyMemEquals(uint16_t address, uint8_t expected, const std::string& test_name) {
        uint8_t actual = readMem(address);
        bool ok = (actual == expected);

        std::cout << std::left << std::setw(30) << test_name << ": "
                  << (ok ? "PASS" : "FAIL");
        if (!ok) {
            std::cout << " (mem[$" << std::hex << std::uppercase << address
                      << "] = $" << std::setw(2) << std::setfill('0')
                      << static_cast<int>(actual) << ", expected $"
                      << static_cast<int>(expected) << std::dec << std::setfill(' ') << ")";
            tests_failed++;
        } else {
            tests_passed++;
        }
        std::cout << std::endl;
        return ok;
    }

    /* HELP, resuming past the page break.
     *
     * The verb list outgrew a 24-line page, so HELP now stops at --MORE-- like
     * any other long output. That is the pager working rather than a fault, but
     * a test that does not resume it leaves the machine waiting for a keypress
     * and every command after this one is swallowed. */
    void sendHelp() {
        for (char c : std::string("HELP\r")) computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress(' ');   // resume past the page break
        computer.runInstructions(900000);
    }

    // Hand the current disk image to the host's own FAT checker.
    //
    // -n never writes; it reports only. A non-zero exit means fsck would have
    // changed something, but the text matters too: some findings are reported and
    // auto-handled without affecting the status, so a clean exit alone is not
    // enough. Mirrors tests/scripts/validate_fat16_image.cmake, which applies the
    // same two checks to host-built images.
    bool verifyImageHostClean(const std::string& test_name) {
        const std::string fsck = MFC_FSCK_FAT;
        if (fsck.empty()) {
            std::cout << std::left << std::setw(30) << test_name
                      << ": SKIP (fsck.fat not found - install dosfstools)"
                      << std::endl;
            return true;
        }

        const std::string cmd = fsck + " -n \"" + disk_path_ + "\" 2>&1";
        std::string report;
        const int rc = runCaptured(cmd, report);

        // Findings fsck reports without necessarily failing: the FAT copies
        // disagreeing is the one that silently destroys data when "repaired".
        static const char* kProblems[] = {"clearing", "Auto-removing", "auto-removing",
                                          "differ", "Corrupt", "corrupt", "Invalid",
                                          "invalid", "Unexpected"};
        std::string complaint;
        for (const char* p : kProblems) {
            if (report.find(p) != std::string::npos) { complaint = p; break; }
        }

        const bool ok = (rc == 0) && complaint.empty();
        std::cout << std::left << std::setw(30) << test_name << ": "
                  << (ok ? "PASS" : "FAIL");
        if (!ok) {
            if (rc != 0) std::cout << " (fsck exit " << rc << ")";
            else std::cout << " (fsck reported '" << complaint << "')";
            std::cout << "\n--- fsck.fat report ---\n" << report
                      << "-----------------------";
            tests_failed++;
        } else {
            tests_passed++;
        }
        std::cout << std::endl;
        return ok;
    }

    // Verify the screen does NOT contain a given substring (e.g. an error msg).
    bool verifyAbsent(const std::string& unwanted, const std::string& test_name) {
        bool found = getScreenText().find(unwanted) != std::string::npos;
        std::cout << std::left << std::setw(30) << test_name << ": "
                  << (found ? "FAIL" : "PASS");
        if (found) {
            std::cout << " (unexpected '" << unwanted << "')";
            tests_failed++;
        } else {
            tests_passed++;
        }
        std::cout << std::endl;
        return !found;
    }

    // Verify a command did NOT produce a range error on a freshly cleared screen.
    bool verifyNoRangeError(const std::string& test_name) {
        std::string screen = getScreenText();
        bool errored = screen.find("RANGE") != std::string::npos;

        std::cout << std::left << std::setw(30) << test_name << ": "
                  << (errored ? "FAIL" : "PASS");
        if (errored) {
            std::cout << " (unexpected RANGE? error)";
            tests_failed++;
        } else {
            tests_passed++;
        }
        std::cout << std::endl;
        return !errored;
    }

    // Drain a paged dump (T:/Z:/large ranges page at 24 lines and block on a
    // keypress); ESC aborts it and returns to the prompt so the next command
    // isn't swallowed by the pending page break.
    void drainPaging() {
        computer.getPia()->addKeypress(27);  // ESC
        computer.runInstructions(20000);
    }

    void testClearScreen() {
        sendCommand("C:");
        verifyResponse("0000>", "Clear Screen Command");
    }

    void testHelpCommand() {
        // Help is '?' (no colon). The listing grew to 19 commands when the
        // assembler was folded in, which pushed it past a screen, so it pauses at
        // --MORE-- part way down and the tail only appears after a continue.
        clearScreen();
        sendCommand("?");
        verifyResponse("MONITOR COMMANDS", "Help Command Display");
        verifyResponse("A:XXXX", "Help lists the line assembler");
        verifyResponse("D:XXXX", "Help lists the disassembler");
        drainPaging();
        // The '?' and '.' meta-commands are listed too, at the end.
        verifyResponse("RECALL LAST COMMAND", "Help lists the . recall command");
        verifyResponse("#:NNNNN", "Help lists the relettered decimal conversion");
    }

    // Regression: SCROLL_SCREEN once interleaved its four page-copies, which
    // corrupted every byte spanning a screen page boundary (a line printed
    // across $04FF/$0500 etc. would come out blended, e.g. "ZERO PAGE" -> "ZERO
    // PAGE MORY"). The help listing is 18 lines; two consecutive '?' (no clear
    // between them) prints 36 lines and forces ~11 scrolls. After that the most
    // recent help must still be on screen with every line intact. We assert the
    // full text of several lines, including long ones whose bytes straddle a
    // page boundary after scrolling - a cross-page scroll bug would split them.
    void testScrollIntegrity() {
        clearScreen();
        sendCommand("?");
        sendCommand("?");   // second help without clearing -> forces scrolling
        // The help lines now tab their descriptions to a fixed column, so assert
        // the description text (the trailing part of each line that straddles a
        // page boundary after scrolling - a cross-page scroll bug would split it).
        verifyResponse("COPY/MOVE (B 0=COPY 1=MOVE)",
                       "Scroll: M: help line intact");
        verifyResponse("X:XXXX-YYYY,PATTERN",
                       "Scroll: X: help syntax intact");
        verifyResponse("SEARCH MEMORY",
                       "Scroll: X: help description intact");
        verifyResponse("READ MEMORY",
                       "Scroll: R: help line intact");
        verifyResponse("PRINT ZERO PAGE",
                       "Scroll: Z: help line intact");
        verifyResponse("RECALL LAST COMMAND",
                       "Scroll: . help line intact");
    }

    // Deliver a single keystroke (no trailing CR) and run, for the bank menu's
    // single-key selection prompt.
    void sendKey(uint8_t key, int cycles = 60000) {
        computer.getPia()->addKeypress(key);
        computer.runInstructions(cycles);
    }


    // FIG-Forth (bank 3). Launch via "FORTH", confirm the sign-on, define a word
    // (proving new definitions compile into the RAM dictionary - the ROMable
    // vocabulary fix), execute it, then exit via the MON word back to the DOS.
    void testForthModule() {
        sendCommand("FORTH", 4000000);   // cold start + sign-on
        verifyMemEquals(0xFE23, 0x03, "FORTH maps bank 3 (MODULE_BANK)");
        verifyResponse("MFC FORTH", "FORTH module shows the MFC sign-on banner");
        verifyResponse("fig-FORTH", "FORTH module signs on");

        sendCommand(": DOUBLE 2 * ;", 3000000);   // compiles into RAM at $0802
        sendCommand("21 DOUBLE .", 3000000);       // -> 42, proving lookup+exec work
        verifyResponse("42", "FORTH runs a user-defined word (RAM dictionary)");
        // FORTHLATEST ($0800) is the relocated FORTH thread cell; after the
        // definition it points at DOUBLE's header at $0802 (little-endian).
        verifyMemEquals(0x0800, 0x02, "New word linked via RAM thread cell (lo)");
        verifyMemEquals(0x0801, 0x08, "New word linked via RAM thread cell (hi)");

        sendCommand("MON", 2000000);     // MON word -> JMP $FF12 -> DOS
        verifyMemEquals(0xFE23, 0x00, "FORTH MON word exits to DOS (bank unmapped)");
    }

    // The dev-tools disassembler (D xxxx). Poke a known 65C02 sequence into RAM
    // at $0800 (below the module window, so it stays RAM whatever bank is mapped),
    // launch the module, disassemble it, and check the decoded text - including a
    // 65C02-only mode and a computed branch target.
    void testDisassembler() {
        Computer::Memory *mem = computer.getMemory();
        const uint8_t code[] = {
            0xA9, 0x05,        // LDA #$05      immediate
            0x8D, 0x00, 0x04,  // STA $0400     absolute
            0xB2, 0xFB,        // LDA ($FB)     zero-page indirect (65C02)
            0x80, 0xF7         // BRA $0800     relative (target = $0809 - 9)
        };
        for (size_t i = 0; i < sizeof(code); ++i)
            mem->write(static_cast<uint16_t>(0x0800 + i), code[i]);

        launchAsm();

        for (char c : std::string("D:0800"))
            computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress('\r');
        computer.runInstructions(500000);

        verifyResponse("LDA #$05",  "Disasm: immediate operand");
        verifyResponse("STA $0400", "Disasm: absolute operand");
        verifyResponse("LDA ($FB)", "Disasm: zero-page indirect (65C02)");
        verifyResponse("BRA $0800", "Disasm: relative branch target");

        sendKey(0x1B, 200000);           // ESC at the prompt: clean no-op
        verifyMemEquals(kModuleBank, kMonBank, "Disasm: still in the monitor bank");
    }

    // Backspace in the address entry: type a wrong digit, erase it, finish, and
    // confirm the corrected address ($0800) is what gets disassembled.
    void testDisassemblerBackspace() {
        Computer::Memory *mem = computer.getMemory();
        mem->write(0x0800, 0xA9);        // LDA #$05 marker at $0800
        mem->write(0x0801, 0x05);

        launchAsm();

        // "D085" then backspace (drops the 5 -> $0008) then "00" -> $0800.
        for (char c : std::string("D:085"))
            computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress(0x08);   // backspace
        for (char c : std::string("00"))
            computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress('\r');
        computer.runInstructions(500000);

        verifyResponse("0800: A9 05", "Disasm: backspace corrected the address");

        sendKey(0x1B, 200000);
    }

    // Mid-line ESC cancels the entry and the module reprompts and stays usable
    // (regression: ESC-cancel used to restart the read loop without reprinting
    // the prompt, leaving the module on a blank line).
    void testDisassemblerEscMidline() {
        computer.getMemory()->write(0x0800, 0xEA);   // NOP marker

        launchAsm();

        for (char c : std::string("D:08"))            // partial address...
            computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress(0x1B);        // ...ESC cancels the line
        computer.runInstructions(200000);

        // The typed text is erased in place (not left on a stale line above).
        verifyAbsent("D08", "Disasm: ESC erases the typed line in place");

        // Module must accept a fresh command afterward.
        for (char c : std::string("D:0800"))
            computer.getPia()->addKeypress(c);
        computer.getPia()->addKeypress('\r');
        computer.runInstructions(500000);
        verifyResponse("0800: EA", "Disasm: usable after mid-line ESC cancel");

        sendKey(0x1B, 200000);
    }

    // End-to-end: typing "BASIC" at the DOS prompt maps bank 1 into the window and
    // jumps into the module. Verifies the bank register, that the window now shows
    // bank-1 ROM (LAB_COLD opcode $A0), and that BASIC's banner prints. Runs LAST
    // (BASIC keeps running afterward). Q exits the monitor back to the DOS first.
    void testBankLaunch() {
        sendCommand("Q");        // leave the monitor -> DOS prompt
        sendCommand("BASIC", 200000);
        verifyMemEquals(0xFE23, 0x01, "BASIC maps bank 1 (MODULE_BANK)");
        verifyMemEquals(0xB000, 0xA0, "Window shows bank-1 ROM (LAB_COLD opcode)");
        sendKey('\r', 2000000);  // accept default memory size -> sign-on banner
        verifyResponse("MFC BASIC", "BASIC launches from bank 1");

        // An error message must reach the screen even when VEC_OUT is redirected.
        // LOAD aims VEC_OUT at BASIC_NULLOUT to suppress the echo of the program it
        // is reading, so an error raised *during* a load went into the sink: the load
        // ran on to EOF, printed "Ready", and left a partially loaded program with
        // nothing said about it. LAB_XERR now restores VEC_OUT before printing.
        //
        // A real LOAD needs the host file dialog, which a headless build has not got,
        // so reproduce the condition directly: point VEC_OUT at an RTS (exactly what
        // BASIC_NULLOUT is) and then make a syntax error.
        // Clear the screen from the HOST side, not with clearScreen(): that sends a
        // DOS/monitor command, which BASIC cannot parse, so it (a) leaves the screen
        // untouched and (b) raises an error of its own whose warm start restores
        // VEC_OUT -- the assertion below then passed without the fix, satisfied by
        // the leftover message. Exactly one error may occur while the sink is armed.
        auto *mem = computer.getMemory();
        computer.getVideoChip()->clearScreen();
        mem->write(0x0500, 0x60);            // RTS -- a synthetic BASIC_NULLOUT
        mem->write(kBasicVecOut, 0x00);      // VEC_OUT -> $0500, as LOAD leaves it
        mem->write(kBasicVecOut + 1, 0x05);

        sendCommand("PRNT", 2000000);        // not a keyword -> Syntax error
        verifyResponse("Syntax", "BASIC error is visible with VEC_OUT redirected");
    }

    // The dev-tools line assembler (A xxxx). Assembles a sequence covering many
    // addressing modes (incl. 65C02 (zp), accumulator, and a computed branch)
    // and verifies the emitted bytes straight from memory.
    void testAssembler() {
        launchAsm();

        sendCommand("A:0800");           // assemble mode at $0800
        sendCommand("LDA #$05");         // A9 05      immediate
        sendCommand("STA $0400");        // 8D 00 04   absolute
        sendCommand("NOP");              // EA         implied
        sendCommand("ASL A");            // 0A         accumulator
        sendCommand("LDA ($40)");        // B2 40      zp indirect (65C02)
        sendCommand("STA $10,X");        // 95 10      zp,X
        sendCommand("LDA ($30,X)");      // A1 30      (zp,X)
        sendCommand("LDA ($20),Y");      // B1 20      (zp),Y
        sendCommand("BEQ $080F");        // F0 FE      relative (to self -> -2)
        sendCommand("JSR $FF00");        // 20 00 FF   absolute (JSR: no-suffix handler)
        sendCommand("JMP $1234");        // 4C 34 12   absolute
        sendCommand("");                 // empty line exits assemble mode

        verifyMemEquals(0x0800, 0xA9, "ASM: LDA #imm opcode");
        verifyMemEquals(0x0801, 0x05, "ASM: LDA #imm operand");
        verifyMemEquals(0x0802, 0x8D, "ASM: STA abs opcode");
        verifyMemEquals(0x0803, 0x00, "ASM: STA abs lo");
        verifyMemEquals(0x0804, 0x04, "ASM: STA abs hi");
        verifyMemEquals(0x0805, 0xEA, "ASM: NOP");
        verifyMemEquals(0x0806, 0x0A, "ASM: ASL A (accumulator)");
        verifyMemEquals(0x0807, 0xB2, "ASM: LDA (zp) 65C02 opcode");
        verifyMemEquals(0x0808, 0x40, "ASM: LDA (zp) operand");
        verifyMemEquals(0x0809, 0x95, "ASM: STA zp,X");
        verifyMemEquals(0x080B, 0xA1, "ASM: LDA (zp,X)");
        verifyMemEquals(0x080D, 0xB1, "ASM: LDA (zp),Y");
        verifyMemEquals(0x080F, 0xF0, "ASM: BEQ opcode");
        verifyMemEquals(0x0810, 0xFE, "ASM: BEQ offset (target-PC-2)");
        verifyMemEquals(0x0811, 0x20, "ASM: JSR abs opcode");
        verifyMemEquals(0x0812, 0x00, "ASM: JSR abs lo");
        verifyMemEquals(0x0813, 0xFF, "ASM: JSR abs hi");
        verifyMemEquals(0x0814, 0x4C, "ASM: JMP abs opcode");
        verifyMemEquals(0x0815, 0x34, "ASM: JMP abs lo");
        verifyMemEquals(0x0816, 0x12, "ASM: JMP abs hi");

        sendKey(0x1B, 200000);           // ESC at the prompt: clean no-op
        verifyMemEquals(kModuleBank, kMonBank, "ASM: still in the monitor bank");
    }

    // The two-pass assembler (B = build the source buffer at $A000). Pokes a
    // small program with labels, a forward branch (BEQ DONE), a backward branch
    // (BNE LOOP), and an absolute label ref (JMP START) into the source buffer,
    // builds it, and verifies the emitted bytes (so labels + forward refs work).
    void testTwoPassAssembler() {
        Computer::Memory *mem = computer.getMemory();
        const char *src =
            ".ORG $0800\n"
            "START: LDA #$00\n"
            "BEQ DONE\n"
            "LOOP: INX\n"
            "BNE LOOP\n"
            "NOP\n"
            "DONE: JMP START\n"
            ".END\n";
        uint16_t a = kAsmSrcBuf; // assembler source buffer
        for (const char *p = src; *p; ++p)
            mem->write(a++, static_cast<uint8_t>(*p));
        mem->write(a, 0x00);             // source terminator

        launchAsm();
        sendCommand("B:", 300000);        // build

        verifyMemEquals(0x0800, 0xA9, "2pass: LDA #imm");
        verifyMemEquals(0x0801, 0x00, "2pass: imm operand");
        verifyMemEquals(0x0802, 0xF0, "2pass: BEQ opcode");
        verifyMemEquals(0x0803, 0x04, "2pass: BEQ forward offset");
        verifyMemEquals(0x0804, 0xE8, "2pass: INX (LOOP)");
        verifyMemEquals(0x0805, 0xD0, "2pass: BNE opcode");
        verifyMemEquals(0x0806, 0xFD, "2pass: BNE backward offset");
        verifyMemEquals(0x0807, 0xEA, "2pass: NOP");
        verifyMemEquals(0x0808, 0x4C, "2pass: JMP opcode");
        verifyMemEquals(0x0809, 0x00, "2pass: JMP target lo (label)");
        verifyMemEquals(0x080A, 0x08, "2pass: JMP target hi (label)");

        sendKey(0x1B, 200000);           // exit the module
    }

    // Two-pass directives + expressions: NAME = expr assignment, .ASCII, .BYTE,
    // .WORD (with a label and a literal), and #<MSG / #>MSG / #COUNT+1 operand
    // expressions. Verifies the emitted bytes.
    void testTwoPassDirectives() {
        Computer::Memory *mem = computer.getMemory();
        const char *src =
            ".ORG $0900\n"
            "COUNT = 3\n"
            "MSG: .ASCII \"HI\"\n"
            ".BYTE COUNT,$FF\n"
            ".WORD MSG,$1234\n"
            "LDA #<MSG\n"
            "LDA #>MSG\n"
            "LDX #COUNT+1\n"
            ".END\n";
        uint16_t a = kAsmSrcBuf; // assembler source buffer
        for (const char *p = src; *p; ++p)
            mem->write(a++, static_cast<uint8_t>(*p));
        mem->write(a, 0x00);

        launchAsm();
        sendCommand("B:", 300000);

        verifyMemEquals(0x0900, 0x48, "dir: .ASCII 'H'");
        verifyMemEquals(0x0901, 0x49, "dir: .ASCII 'I'");
        verifyMemEquals(0x0902, 0x03, "dir: .BYTE COUNT (=3)");
        verifyMemEquals(0x0903, 0xFF, "dir: .BYTE $FF");
        verifyMemEquals(0x0904, 0x00, "dir: .WORD MSG lo");
        verifyMemEquals(0x0905, 0x09, "dir: .WORD MSG hi");
        verifyMemEquals(0x0906, 0x34, "dir: .WORD $1234 lo");
        verifyMemEquals(0x0907, 0x12, "dir: .WORD $1234 hi");
        verifyMemEquals(0x0909, 0x00, "expr: #<MSG (low byte)");
        verifyMemEquals(0x090B, 0x09, "expr: #>MSG (high byte)");
        verifyMemEquals(0x090D, 0x04, "expr: #COUNT+1");

        sendKey(0x1B, 200000);
    }

    // Build listing (sub-step 6): pass 2 echoes each line as "AAAA: <source>".
    // (The L host-file load needs the GUI open-dialog, so it's smoke-tested by
    // hand, not here; the engine is exercised via the poked source buffer.)
    void testAssemblerListing() {
        Computer::Memory *mem = computer.getMemory();
        const char *src =
            ".ORG $0800\n"
            "LDA #$2A\n"
            "RTS\n"
            ".END\n";
        uint16_t a = kAsmSrcBuf; // assembler source buffer
        for (const char *p = src; *p; ++p)
            mem->write(a++, static_cast<uint8_t>(*p));
        mem->write(a, 0x00);

        launchAsm();
        sendCommand("B:", 300000);

        verifyResponse("0800: LDA #$2A", "listing: address + source line");
        verifyResponse("0802: RTS", "listing: second line address");
        verifyMemEquals(0x0800, 0xA9, "listing build emitted LDA");
        verifyMemEquals(0x0802, 0x60, "listing build emitted RTS");

        sendKey(0x1B, 200000);
    }

    // The assembler is case-insensitive and accepts underscores in identifiers
    // (task #73). Lowercase directives (.org), mnemonics (lda), labels (start),
    // hex ($ab), and index operands (,x) all assemble, and an underscore in an
    // identifier (my_val) is part of the name.
    void testAssemblerCaseInsensitive() {
        Computer::Memory *mem = computer.getMemory();
        const char *src =
            ".org $0800\n"
            "my_val = $2a\n"
            "start: lda #my_val\n"
            "ldx #$ab\n"
            "sta $10,x\n"
            "jmp start\n"
            ".end\n";
        uint16_t a = kAsmSrcBuf; // assembler source buffer
        for (const char *p = src; *p; ++p)
            mem->write(a++, static_cast<uint8_t>(*p));
        mem->write(a, 0x00);

        launchAsm();
        sendCommand("B:", 300000);

        verifyMemEquals(0x0800, 0xA9, "ci: lowercase lda #imm");
        verifyMemEquals(0x0801, 0x2A, "ci: underscore equate my_val (=$2a)");
        verifyMemEquals(0x0802, 0xA2, "ci: lowercase ldx");
        verifyMemEquals(0x0803, 0xAB, "ci: lowercase hex $ab");
        verifyMemEquals(0x0804, 0x95, "ci: lowercase sta zp,x");
        verifyMemEquals(0x0805, 0x10, "ci: zp operand");
        verifyMemEquals(0x0806, 0x4C, "ci: lowercase jmp");
        verifyMemEquals(0x0807, 0x00, "ci: label 'start' lo (case-insensitive ref)");
        verifyMemEquals(0x0808, 0x08, "ci: label 'start' hi");

        sendKey(0x1B, 200000);
    }

    // Feed a source into SRC_BUF and build it. Shared by the diagnostics tests.
    void assembleSource(const char *src) {
        Computer::Memory *mem = computer.getMemory();
        uint16_t a = kAsmSrcBuf;                 // assembler source buffer
        for (const char *p = src; *p; ++p)
            mem->write(a++, static_cast<uint8_t>(*p));
        mem->write(a, 0x00);
        launchAsm();
        sendCommand("B:", 400000);
    }

    // Regression: "NAME = expr" must be re-evaluated on pass 2. Pass 1 evaluated it
    // with MSG still undefined (worth 0), pass 2 re-evaluated correctly and then
    // threw the result away -- so every use of PTR assembled as 0 and printed OK.
    void testAssemblerForwardEquate() {
        assembleSource(".ORG $0900\n"
                       "PTR = MSG\n"
                       "LDA #<PTR\n"
                       "LDX #>PTR\n"
                       "RTS\n"
                       "MSG: .BYTE $41,$42\n"
                       ".END\n");
        // MSG sits at $0900 + 2 + 2 + 1 = $0905.
        verifyMemEquals(0x0900, 0xA9, "fwd equate: LDA #imm");
        verifyMemEquals(0x0901, 0x05, "fwd equate: low byte of MSG (was 0)");
        verifyMemEquals(0x0902, 0xA2, "fwd equate: LDX #imm");
        verifyMemEquals(0x0903, 0x09, "fwd equate: high byte of MSG (was 0)");
        verifyMemEquals(0x0905, 0x41, "fwd equate: .BYTE data follows");
        sendKey(0x1B, 200000);
    }

    // Out-of-range operands used to be truncated silently: LDA #$100 assembled as
    // A9 00, .BYTE 300 stored $2C, and a 5-digit hex value shifted its top nibble
    // out ($12345 -> $2345). Branch range was the only check that existed, which
    // made the inconsistency worse. Each must now report "? LINE".
    void testAssemblerRangeDiagnostics() {
        clearScreen();
        assembleSource(".ORG $0900\nLDA #$100\n.END\n");
        verifyResponse("? LINE", "asm: immediate > $FF is diagnosed");
        sendKey(0x1B, 200000);

        clearScreen();
        assembleSource(".ORG $0900\n.BYTE 300\n.END\n");
        verifyResponse("? LINE", "asm: .BYTE > 255 is diagnosed");
        sendKey(0x1B, 200000);

        clearScreen();
        assembleSource(".ORG $0900\nLDA $12345\n.END\n");
        verifyResponse("? LINE", "asm: hex wider than 4 digits is diagnosed");
        sendKey(0x1B, 200000);
    }

    // A source line longer than the 79-char buffer had its tail dropped silently,
    // so a split token assembled as something else (typically a label-only line),
    // omitting the instruction from both passes and shifting every later label --
    // while the build still printed OK. Only lost CODE is an error: a long trailing
    // comment is harmless, and several shipped examples/*.asm rely on that (their
    // comment lines run to 86 columns).
    void testAssemblerLongLineDiagnosed() {
        // Code pushed past the buffer -> refused.
        std::string bad = ".ORG $0900\n";
        bad.append(75, ' ');
        bad += "LDA #$01\n.END\n";                // the instruction itself is cut off
        clearScreen();
        assembleSource(bad.c_str());
        verifyResponse("? LINE", "asm: over-length CODE is diagnosed");
        sendKey(0x1B, 200000);

        // Same overall length, but everything past column 79 is comment -> accepted.
        std::string ok = ".ORG $0900\nLDA #$5C   ; ";
        ok.append(70, 'x');                       // comment runs well past 79 columns
        ok += "\nRTS\n.END\n";
        computer.getMemory()->write(0x0900, 0x00);
        clearScreen();
        assembleSource(ok.c_str());
        verifyMemEquals(0x0900, 0xA9, "asm: long trailing comment still assembles");
        verifyMemEquals(0x0901, 0x5C, "asm: operand survives a truncated comment");
        verifyMemEquals(0x0902, 0x60, "asm: next line assembles after a long comment");
        sendKey(0x1B, 200000);
    }

    // Pass 2 emits with plain stores, so the origin has to be writable RAM. An
    // origin below $0200 wrote over the monitor's zero page and the 6502 stack
    // (killing the machine mid-build); $8800+ landed in the DOS ROM, this module's
    // own bank window or the kernel ROM, where writes are discarded -- so the build
    // printed OK having emitted nothing. Also: with no .ORG at all the default is
    // now $0800 (where a .PRG loads), not $0000.
    void testAssemblerOriginGuards() {
        clearScreen();
        assembleSource(".ORG $0000\nLDA #$01\n.END\n");
        verifyResponse("? LINE", "asm: origin in zero page is refused");
        sendKey(0x1B, 200000);

        clearScreen();
        assembleSource(".ORG $B000\nLDA #$01\n.END\n");
        verifyResponse("? LINE", "asm: origin in the module window is refused");
        sendKey(0x1B, 200000);

        clearScreen();
        assembleSource(".ORG $E000\nLDA #$01\n.END\n");
        verifyResponse("? LINE", "asm: origin in the kernel ROM is refused");
        sendKey(0x1B, 200000);

// Legal origins are $0800-$77FF. Below $0800 is the assembler's own
        // workspace -- identifier buffers and symbol table at $0500-$07FF, the
        // T:/Z: snapshot at $0400 -- and then system RAM. At or above SRC_BUF
        // ($7800) is the source text being assembled, then ROM. Both look legal
        // and are not: emitting into SYM_TBL corrupts the labels pass 2 resolves
        // from, which reports success while producing garbage.
        clearScreen();
        assembleSource(".ORG $0500\nLDA #$01\n.END\n");
        verifyResponse("? LINE", "asm: origin at the identifier buffers is refused");
        sendKey(0x1B, 200000);

        clearScreen();
        assembleSource(".ORG $0700\nLDA #$01\n.END\n");
        verifyResponse("? LINE", "asm: origin inside the symbol table is refused");
        sendKey(0x1B, 200000);

        clearScreen();
        assembleSource(".ORG $7800\nLDA #$01\n.END\n");
        verifyResponse("? LINE", "asm: origin at the source buffer is refused");
        sendKey(0x1B, 200000);

        clearScreen();
        assembleSource(".ORG $8000\nLDA #$01\n.END\n");
        verifyResponse("? LINE", "asm: origin inside the source buffer is refused");
        sendKey(0x1B, 200000);

        // Just below the source buffer is legal -- 512 bytes the assembler handed
        // back to user programs when the symbol table left $7600 for low RAM.
        computer.getMemory()->write(0x77FD, 0x00);
        clearScreen();
        assembleSource(".ORG $77FD\nLDA #$5A\nRTS\n.END\n");
        verifyMemEquals(0x77FD, 0xA9, "asm: origin just below the source buffer is allowed");
        verifyMemEquals(0x77FE, 0x5A, "asm: operand emitted below the source buffer");
        sendKey(0x1B, 200000);

        // No .ORG: assembles at the $0800 default and really emits there.
        computer.getMemory()->write(0x0800, 0x00);
        clearScreen();
        assembleSource("LDA #$7E\nRTS\n.END\n");
        verifyMemEquals(0x0800, 0xA9, "asm: default origin is $0800");
        verifyMemEquals(0x0801, 0x7E, "asm: default-origin operand");
        verifyMemEquals(0x0802, 0x60, "asm: default-origin RTS");
        sendKey(0x1B, 200000);
    }

    // Regression: a G:-run program that prints without a trailing CR must not
    // leave the monitor prompt trailing its output ("*0820>"). The prompt now
    // starts on a fresh line when the cursor was mid-line.
    void testGoPromptNewline() {
        Computer::Memory *mem = computer.getMemory();
        mem->write(0x0820, 0xA9);  // LDA #$2A  ('*')
        mem->write(0x0821, 0x2A);
        mem->write(0x0822, 0x20);  // JSR $FF00 (kernel print-char)
        mem->write(0x0823, 0x00);
        mem->write(0x0824, 0xFF);
        mem->write(0x0825, 0x60);  // RTS

        clearScreen();
        sendCommand("G:0820");
        verifyResponse("*", "G: program output present");
        verifyAbsent("*0820>", "G: prompt starts on a new line after output");
    }

    void testFillCommand() {
        // Test fill command
        clearScreen();
        sendCommand("F:8000-8007,BB");
        verifyResponse("OK", "Fill Memory F:8000-8007,BB");

        // Verify the fill worked. Clear first: the echoed command line still holds
        // "BB", so without this the assertion passes even if F: and R: do nothing.
        clearScreen();
        sendCommand("R:8000-8007");
        verifyResponse("BB", "Verify Fill Result");
        verifyMemEquals(0x8000, 0xBB, "F: actually wrote $8000");
        verifyMemEquals(0x8007, 0xBB, "F: actually wrote $8007");
    }

    // F: and M: keep their live pointer, loop bound and fill byte in ordinary RAM
    // and re-read them each iteration, so a range covering that state rewrote the
    // loop as it ran: F:0000-00FF,00 hung the machine outright, F:0200-02FF,AA set
    // the bound to $AAAA and wiped all of user RAM, and an M: destination over the
    // same span (or one whose end carried past $FFFF) ran away. All must be refused.
    void testFillMoveStateGuards() {
        // Marker in user RAM: the runaway fill used to obliterate $0800-$8FFF.
        computer.getMemory()->write(0x0800, 0x5A);

        clearScreen();
        sendCommand("F:0000-00FF,00");        // used to loop forever
        verifyResponse("RANGE?", "F: over zero page is refused");

        clearScreen();
        sendCommand("F:0200-02FF,AA");        // used to corrupt MON_ENDADDR -> $AAAA
        verifyResponse("RANGE?", "F: over monitor page-2 state is refused");
        verifyMemEquals(0x0800, 0x5A, "User RAM survives the refused fill");

        clearScreen();
        sendCommand("M:0800-08FF,0000,0");    // destination over the monitor's pointers
        verifyResponse("RANGE?", "M: destination over monitor state is refused");

        clearScreen();
        sendCommand("M:0000-00FF,FFF0,0");    // dest+length carries past $FFFF
        verifyResponse("RANGE?", "M: destination wrapping past $FFFF is refused");
        verifyMemEquals(0x0800, 0x5A, "User RAM survives the refused moves");

        // The monitor must still be alive and working after all that.
        clearScreen();
        sendCommand("F:8100-8103,77");
        verifyResponse("OK", "Monitor still works after refused ranges");
        verifyMemEquals(0x8100, 0x77, "A legitimate fill still writes memory");
    }

    void testReadCommand() {
        // Test single address read
        sendCommand("R:8000");
        verifyResponse("8000:", "Read Single Address");

        // Test range read
        sendCommand("R:8000-8003");
        verifyResponse("8000:", "Read Address Range");
    }

    // Regression: a valid M: range must NOT fall through into the range-error
    // handler (bug: BCS to the next line meant M: always printed RANGE? and the
    // copy/move engine was unreachable). Verified via RAM, not screen scraping.
    void testMoveCommand() {
        // --- Copy (mode 0) ---
        sendCommand("F:8010-8017,CC");   // source = CC
        sendCommand("F:8020-8027,00");   // destination pre-cleared so CC proves the copy
        clearScreen();
        sendCommand("M:8010-8017,8020,0");
        verifyNoRangeError("M: Copy No RANGE Error");
        verifyMemEquals(0x8020, 0xCC, "M: Copy Dest Written");
        verifyMemEquals(0x8027, 0xCC, "M: Copy Dest End Written");
        verifyMemEquals(0x8010, 0xCC, "M: Copy Source Preserved");

        // --- Move (mode 1): destination written, source cleared ---
        sendCommand("F:8030-8033,DD");
        sendCommand("F:8040-8043,00");
        clearScreen();
        sendCommand("M:8030-8033,8040,1");
        verifyNoRangeError("M: Move No RANGE Error");
        verifyMemEquals(0x8040, 0xDD, "M: Move Dest Written");
        verifyMemEquals(0x8030, 0x00, "M: Move Source Cleared");
    }

    // Regression: large (>256 byte) overlapping move that goes through the
    // backward-copy path. Exercises the destination-end calculation where the
    // high byte of the block offset must be added (bug: offset_hi was discarded
    // and "ADC $00" read zero-page $00 instead of propagating carry).
    void testMoveOverlapBackward() {
        // Source $8000-$82FF (768 bytes): first half 11, second half 22.
        sendCommand("F:8000-817F,11");
        sendCommand("F:8180-82FF,22");
        sendCommand("F:8300-837F,00");   // clear the top of the destination tail
        clearScreen();
        // Copy up by $80 into an overlapping region -> backward copy.
        // dest range $8080-$837F; dest_end = $8080 + $2FF = $837F.
        sendCommand("M:8000-82FF,8080,0", 60000);
        verifyNoRangeError("M: Overlap Move No RANGE");
        // Last destination byte must come from source end ($82FF = 22).
        // If offset_hi were lost, dest_end is ~$200 too low and $837F stays 00.
        verifyMemEquals(0x837F, 0x22, "M: Overlap Dest End (offset_hi)");
        verifyMemEquals(0x8080, 0x11, "M: Overlap Dest Start");
        verifyMemEquals(0x8200, 0x22, "M: Overlap Dest Midpoint");
    }

    // Regression: a valid X: range must NOT fall through into the range-error
    // handler (same class of bug as M:). Match address is chosen so it does not
    // collide with any hex in the echoed command text.
    void testSearchCommand() {
        sendCommand("F:8100-81FF,00");
        // Place a distinctive 2-byte pattern DE AD at $8155.
        sendCommand("W:8155");
        for (char c : std::string("DE AD")) {
            computer.getPia()->addKeypress(c);
        }
        computer.getPia()->addKeypress('\r');
        computer.runInstructions(5000);
        computer.getPia()->addKeypress(27);  // ESC out of write mode
        computer.runInstructions(3000);

        clearScreen();
        sendCommand("X:8100-81FF,DE AD");
        verifyNoRangeError("X: Search No RANGE Error");
        verifyResponse("8155", "X: Search Finds Pattern");
    }

    void testWriteCommand() {
        // Test entering write mode
        sendCommand("W:8050");
        verifyResponse("8050>", "Write Mode Entry");

        // Write some data bytes in write mode
        std::string writeData = "AB CD EF 12";
        for (char c : writeData) {
            computer.getPia()->addKeypress(c);
        }
        computer.getPia()->addKeypress('\r');  // Enter to confirm
        computer.runInstructions(5000);

        // After writing 4 bytes from $8050, the prompt advances to the next
        // address ($8054), not the last-written one.
        verifyResponse("8054>", "Write Mode Data Entry");

        // Exit write mode with ESC
        computer.getPia()->addKeypress(27);  // ESC
        computer.runInstructions(3000);

        // Verify the data was written straight from RAM (robust).
        verifyMemEquals(0x8050, 0xAB, "Write Data $8050 = AB");
        verifyMemEquals(0x8051, 0xCD, "Write Data $8051 = CD");
        verifyMemEquals(0x8052, 0xEF, "Write Data $8052 = EF");
        verifyMemEquals(0x8053, 0x12, "Write Data $8053 = 12");
    }

    // T: and Z: are one routine (DUMP_ONE_PAGE) differing only in the page. Beyond
    // the base address, assert real content and -- the property the shared routine is
    // responsible for -- that the prompt's current address survives the dump. T:
    // used to park it in MON_DEST_ADDR (M:'s destination variable) while Z: used the
    // stack; both use the stack now, so a mistake here would silently move the
    // user's current address.
    void testStackCommand() {
        // A marker low in the stack page: the live stack sits near $01FF, so $0110
        // is untouched by the command itself.
        computer.getMemory()->write(0x0110, 0xA5);
        sendCommand("R:8000");                   // set a known current address
        clearScreen();
        sendCommand("T:");
        verifyResponse("0100:", "Stack Display Command");
        verifyResponse("A5", "T: shows real stack-page content");
        drainPaging();
        clearScreen();
        sendCommand("");                         // bare Enter -> just reprint the prompt
        verifyResponse("8000>", "T: preserves the prompt's current address");
    }

    void testZeroPageCommand() {
        computer.getMemory()->write(0x0050, 0x5A); // outside the kernel's $14-$39 ZP
        sendCommand("R:8000");
        clearScreen();
        sendCommand("Z:");
        verifyResponse("0000:", "Zero Page Display Command");
        verifyResponse("5A", "Z: shows real zero-page content");
        drainPaging();
        clearScreen();
        sendCommand("");
        verifyResponse("8000>", "Z: preserves the prompt's current address");
    }

    // Z: must show what is IN zero page, including the bytes the dump itself uses.
    // The dump walks MON_CURRADDR ($14/$15) as its cursor and PRINT_CHAR rewrites its
    // own scratch ($16/$17, $1A-$1D) between bytes, so a live read reported the dump's
    // own state: after poking $14/$15, Z: showed "14 00" rather than the poked values.
    // T:/Z: now snapshot the page first. This is the review's exact repro.
    void testZeroPageShowsItsOwnCursorBytes() {
        auto *mem = computer.getMemory();
        // Distinctive values in the dump's own cursor and in PRINT_CHAR's scratch.
        mem->write(0x0014, 0xAB);
        mem->write(0x0015, 0xCD);
        mem->write(0x0016, 0xEF);

        clearScreen();
        sendCommand("Z:", 400000);
        // The first dump line covers $0000-$0007; $14-$16 land on the third line,
        // which reads "0010: xx xx xx xx AB CD EF ..".
        verifyResponse("AB CD EF", "Z: reports the real $14-$16, not its own cursor");
        drainPaging();

        // And R: must still read LIVE memory -- the snapshot must not leak into it.
        mem->write(0x8000, 0x11);
        clearScreen();
        sendCommand("R:8000-8000");
        verifyResponse("11", "R: still reads live memory after a Z:");
    }

    // H: hex->decimal. Exercises the double-dabble (binary->BCD via decimal
    // mode) conversion across boundary, carry-propagation, and max cases.
    void testHexToDecimal() {
        clearScreen();
        sendCommand("$:0000");
        verifyResponse("#0", "Hex->Dec zero");

        clearScreen();
        sendCommand("$:000A");
        verifyResponse("#10", "Hex->Dec small (10)");

        clearScreen();
        sendCommand("$:0064");          // carry from tens into hundreds
        verifyResponse("#100", "Hex->Dec 100");

        clearScreen();
        sendCommand("$:0102");
        verifyResponse("#258", "Hex->Dec 258");

        clearScreen();
        sendCommand("$:FFFF");          // 16-bit maximum, all 5 digits
        verifyResponse("#65535", "Hex->Dec max (65535)");
    }

    // D: decimal->hex (unchanged, but guards the round trip with H:).
    void testDecimalToHex() {
        clearScreen();
        sendCommand("#:65535");
        verifyResponse("$FFFF", "Dec->Hex max (65535)");

        clearScreen();
        sendCommand("#:258");
        verifyResponse("$0102", "Dec->Hex 258");
    }

    // Regression: D: overflow must not corrupt the stack. "D:65536" drives the
    // high-byte-carry overflow path (65530 + 6) that previously did an unbalanced
    // PLA and trashed the return address. The monitor must survive: a following
    // command still produces its expected output.
    void testDecimalOverflowNoCorruption() {
        clearScreen();
        sendCommand("#:65536");          // overflow -> RANGE? but must NOT crash
        clearScreen();
        sendCommand("$:00FF");           // if the stack was corrupted, this never runs
        verifyResponse("#255", "#: overflow does not corrupt stack");
    }

    // Regression: M: with dest == source-end must use the backward copy. Forward
    // copy would clobber source[end] before reading it. Set $0900-$0902 = AA BB CC,
    // copy that 3-byte range to dest $0902 (== end); $0904 must end up CC.
    void testMoveDestEqualsEnd() {
        computer.getMemory()->write(0x0900, 0xAA);
        computer.getMemory()->write(0x0901, 0xBB);
        computer.getMemory()->write(0x0902, 0xCC);
        clearScreen();
        sendCommand("M:0900-0902,0902,0");   // copy, dest == end
        verifyMemEquals(0x0904, 0xCC, "M: dest==end uses backward copy");
        verifyMemEquals(0x0903, 0xBB, "M: dest==end middle byte");
        verifyMemEquals(0x0902, 0xAA, "M: dest==end overlap byte");
    }

    // Regression: an overlapping MOVE (mode 1) must clear only the VACATED
    // source bytes, not the bytes that now hold moved data. Mirrors the reported
    // case: fill $0900-$0907 with FF, move to $0907 (dest == source-end). All 8
    // bytes must survive at $0907-$090E; only $0900-$0906 are cleared.
    void testMoveOverlapClearKeepsData() {
        for (uint16_t a = 0x0900; a <= 0x0907; ++a)
            computer.getMemory()->write(a, 0xFF);
        clearScreen();
        sendCommand("M:0900-0907,0907,1");        // move, dest == end (overlap)
        verifyMemEquals(0x0906, 0x00, "M: overlap move clears vacated byte");
        verifyMemEquals(0x0907, 0xFF, "M: overlap move keeps dest-start byte");
        verifyMemEquals(0x090E, 0xFF, "M: overlap move keeps dest-end byte");
        verifyMemEquals(0x090F, 0x00, "M: overlap move leaves past-dest clear");
    }

    // Regression: a bare ESC at the command prompt is a clean no-op, not ERROR?.
    // SHUTDOWN: the DOS arms and fires the soft power switch, then halts the CPU.
    //
    // On its own Computer6502, because it ends with a machine that cannot run another
    // instruction -- sharing the suite's would kill every test after it.
    void testShutdown() {
        Computer::Computer6502 box;
        box.power_on();
        box.runInstructions(300000);                       // boot to the DOS prompt

        verifyTrue(!box.isPoweredOff(), "the machine starts up powered on");

        // The arming guard first: one write is not the sequence, and must not take a
        // running machine down. This is the whole reason the register wants two.
        box.getMemory()->write(Computer::PowerSwitch::kRegPower,
                               Computer::PowerSwitch::kFire);
        verifyTrue(!box.isPoweredOff(), "a lone write does nothing");
        box.getMemory()->write(Computer::PowerSwitch::kRegPower,
                               Computer::PowerSwitch::kArm);
        box.getMemory()->write(Computer::PowerSwitch::kRegPower, 0x00);
        verifyTrue(!box.isPoweredOff(), "a stray byte cancels the arming");

        for (char c : std::string("SHUTDOWN")) box.getPia()->addKeypress(c);
        box.getPia()->addKeypress('\r');
        box.runInstructions(200000);

        verifyTrue(box.isPoweredOff(), "SHUTDOWN switches the machine off");
        verifyTrue(box.getCpu()->isStopped(), "SHUTDOWN halts the CPU too");
    }

    void testEscAtPromptNoError() {
        clearScreen();
        computer.getPia()->addKeypress(27);   // ESC at an empty prompt
        computer.runInstructions(20000);
        verifyAbsent("ERROR", "ESC at prompt is a no-op (no ERROR?)");
    }

    void printSummary() {
        std::cout << "\n=== TEST SUMMARY ===" << std::endl;
        std::cout << "Tests Passed: " << tests_passed << std::endl;
        std::cout << "Tests Failed: " << tests_failed << std::endl;
        std::cout << "Total Tests:  " << (tests_passed + tests_failed) << std::endl;

        if (tests_failed == 0) {
            std::cout << "\n🎉 ALL TESTS PASSED! 🎉" << std::endl;
        } else {
            std::cout << "\n❌ " << tests_failed << " test(s) failed" << std::endl;
        }
        std::cout << "=====================" << std::endl;
    }
};

int main() {
    try {
        MonitorIntegrationTester tester;
        tester.runAllTests();
        return tester.failureCount() == 0 ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "Test suite failed: " << e.what() << std::endl;
        return 1;
    }
}