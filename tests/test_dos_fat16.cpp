/**
 * @file test_dos_fat16.cpp
 * @brief Exercises the MFC-DOS FAT16 driver (phase 2, step 2.3) against a built
 *        FAT16 image, by running the real dos.rom 6502 routines.
 *
 * 2.3a covers mount (BPB parse) + directory enumeration: FS_DIR_FIRST ($AF0F)
 * and FS_DIR_NEXT ($AF12) walk the root directory, leaving each 32-byte entry in
 * the DOS state block at DOS_ENTRY ($0320). The image is constructed by the
 * host-side Fat16ImageBuilder, so a match validates the driver end-to-end.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "computer/BlockDevice.h"
#include "computer/Computer6502.h"
#include "computer/CPU6502.h"
#include "computer/Memory.h"
#include "computer/VIC.h"
#include "support/fat16_image.h"

using Computer::BlockDevice;
using Computer::Computer6502;
using Computer::CPU6502;
using Computer::Memory;
using mfcdos_test::Fat16File;
using mfcdos_test::Fat16ImageBuilder;

namespace {

// DOS ABI jump-table entry points (fixed addresses; see dos.asm).
constexpr uint16_t kFsOpen = 0xAF03;
constexpr uint16_t kFsGetb = 0xAF06;
constexpr uint16_t kFsPutb = 0xAF09;
constexpr uint16_t kFsClose = 0xAF0C;
constexpr uint16_t kFsDirFirst = 0xAF0F;
constexpr uint16_t kFsDirNext = 0xAF12;
constexpr uint16_t kFsDelete = 0xAF1B;
constexpr uint16_t kFsRename = 0xAF21;
constexpr uint16_t kFsChdir = 0xAF24;
constexpr uint16_t kDosCwdClus = MFC_DOS_CWD_CLUS;
constexpr uint16_t kDosCwdName = MFC_DOS_CWD_NAME; // 9 bytes, NUL-terminated

// DOS second name pointer (FS_RENAME new name).
constexpr uint16_t kDosPtr2 = 0x003E;
// A second RAM scratch address for the "new" name in rename.
constexpr uint16_t kNameAddr2 = 0x0840;

// A RAM scratch address (in user RAM, untouched by the FS) for filename strings.
constexpr uint16_t kNameAddr = 0x0800;

// DOS state block.
constexpr uint16_t kDosEntry = 0x0320;     // 32-byte current directory entry
constexpr uint16_t kDirSizeOff = 0x1C;     // size field within the entry

struct DirEntry {
    std::string name; // decoded "NAME.EXT"
    uint32_t size;
};

// Decode an 11-byte 8.3 directory name (space-padded) into "NAME.EXT".
std::string decode83(const std::array<uint8_t, 11> &raw) {
    std::string base, ext;
    for (int i = 0; i < 8; ++i)
        if (raw[i] != ' ') base.push_back(static_cast<char>(raw[i]));
    for (int i = 8; i < 11; ++i)
        if (raw[i] != ' ') ext.push_back(static_cast<char>(raw[i]));
    return ext.empty() ? base : base + "." + ext;
}

class DosFat16Test : public ::testing::Test {
protected:
    void SetUp() override {
        static int counter = 0;
        image_path_ = (std::filesystem::temp_directory_path() /
                       ("mfcdos_fat16_test_" + std::to_string(++counter) + ".img"))
                          .string();
        computer.power_on();
        mem_ = computer.getMemory();
        cpu_ = computer.getCpu();
        computer.getBlockDevice()->setImagePath(image_path_);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove(image_path_, ec);
    }

    // rootEntries defaults to the shipped 512. The tests that deliberately exhaust
    // the root pass a small value: filling 512 slots through FS_PUTB one byte at a
    // time would be absurdly slow, and the behaviour under test is the same.
    void writeImage(const std::vector<Fat16File> &files,
                    uint16_t rootEntries = Fat16ImageBuilder::kRootEntries) {
        const std::vector<uint8_t> img = Fat16ImageBuilder::build(
            files, Fat16ImageBuilder::kDefaultDataClusters,
            Fat16ImageBuilder::kNumFats, rootEntries);
        std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(img.data()),
                static_cast<std::streamsize>(img.size()));
    }

    // Run a DOS routine to completion (RTS leaves the DOS ROM). Returns carry.
    bool callRoutine(uint16_t entry, bool &carry_out, uint8_t a = 0, uint8_t x = 0,
                     uint8_t y = 0) {
        cpu_->reg.SP = 0xFF;
        cpu_->pushByte(0xFF);
        cpu_->pushByte(0xFF); // return address $FFFF -> RTS to $0000
        cpu_->reg.PC = entry;
        cpu_->reg.A = a;
        cpu_->reg.X = x;
        cpu_->reg.Y = y;
        for (int i = 0; i < 2000000; ++i) {
            const uint16_t pc = cpu_->reg.PC;
            if (pc < Memory::kDosRomStart || pc > Memory::kDosRomEnd) {
                carry_out = cpu_->getFlag(CPU6502::kCarry);
                return true;
            }
            if (!cpu_->executeSingleInstruction()) return false;
        }
        return false;
    }

    DirEntry readEntry() {
        std::array<uint8_t, 11> raw{};
        for (int i = 0; i < 11; ++i) raw[i] = mem_->read(kDosEntry + i);
        uint32_t size = 0;
        for (int i = 0; i < 4; ++i)
            size |= static_cast<uint32_t>(mem_->read(kDosEntry + kDirSizeOff + i)) << (8 * i);
        return {decode83(raw), size};
    }

    // Enumerate the whole directory via FS_DIR_FIRST / FS_DIR_NEXT.
    std::vector<DirEntry> enumerate() {
        std::vector<DirEntry> out;
        bool carry = true;
        if (!callRoutine(kFsDirFirst, carry) || carry) return out; // empty
        out.push_back(readEntry());
        for (;;) {
            if (!callRoutine(kFsDirNext, carry) || carry) break;
            out.push_back(readEntry());
        }
        return out;
    }

    // Open a file by name, read it to EOF via FS_GETB, then FS_CLOSE.
    // Returns true if FS_OPEN succeeded; the contents are returned in `out`.
    bool openReadClose(const std::string &name, std::vector<uint8_t> &out) {
        out.clear();
        for (size_t i = 0; i < name.size(); ++i)
            mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
        mem_->write(kNameAddr + name.size(), 0); // null terminator

        bool carry = true;
        if (!callRoutine(kFsOpen, carry, kNameAddr & 0xFF, kNameAddr >> 8) || carry)
            return false; // not found / not mounted

        for (;;) {
            if (!callRoutine(kFsGetb, carry)) break; // runaway guard
            if (carry) break;                        // EOF
            out.push_back(cpu_->reg.A);
        }
        callRoutine(kFsClose, carry);
        return true;
    }

    // Write a file through the 6502 FS write path: FS_OPEN(write) + FS_PUTB per
    // byte + FS_CLOSE. Returns true on success.
    bool fsWriteFile(const std::string &name, const std::vector<uint8_t> &data) {
        for (size_t i = 0; i < name.size(); ++i)
            mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
        mem_->write(kNameAddr + name.size(), 0);

        bool carry = true;
        if (!callRoutine(kFsOpen, carry, kNameAddr & 0xFF, kNameAddr >> 8, /*mode=*/1) || carry)
            return false;
        for (uint8_t b : data) {
            if (!callRoutine(kFsPutb, carry, b) || carry) return false;
        }
        if (!callRoutine(kFsClose, carry) || carry) return false;
        return true;
    }

    // Build an image with a chosen number of 512-byte data clusters, for the
    // tests that need to run the volume out of space.
    void writeImageWithClusters(const std::vector<Fat16File> &files,
                                uint32_t dataClusters) {
        const std::vector<uint8_t> img = Fat16ImageBuilder::build(
            files, dataClusters, Fat16ImageBuilder::kNumFats,
            Fat16ImageBuilder::kRootEntries);
        std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(img.data()),
                static_cast<std::streamsize>(img.size()));
    }

    // Write a file the way a careless caller does: stream every byte without
    // looking at the result, then close. `close_failed` returns what FS_CLOSE
    // reported, which is the only thing such a caller can act on.
    // Returns false if the open itself failed.
    bool fsWriteIgnoringPutbErrors(const std::string &name,
                                   const std::vector<uint8_t> &data,
                                   bool &close_failed) {
        for (size_t i = 0; i < name.size(); ++i)
            mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
        mem_->write(kNameAddr + name.size(), 0);

        bool carry = true;
        if (!callRoutine(kFsOpen, carry, kNameAddr & 0xFF, kNameAddr >> 8, /*mode=*/1) || carry)
            return false;
        for (uint8_t b : data)
            callRoutine(kFsPutb, carry, b);         // deliberately unchecked
        callRoutine(kFsClose, carry);
        close_failed = carry;
        return true;
    }

    // Delete a file through the 6502 FS_DELETE path. Returns true on success.
    bool fsDelete(const std::string &name) {
        for (size_t i = 0; i < name.size(); ++i)
            mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
        mem_->write(kNameAddr + name.size(), 0);
        bool carry = true;
        return callRoutine(kFsDelete, carry, kNameAddr & 0xFF, kNameAddr >> 8) && !carry;
    }

    // Rename via the 6502 FS_RENAME path (old name -> A/X, new name -> DOS_PTR2).
    bool fsRename(const std::string &oldName, const std::string &newName) {
        for (size_t i = 0; i < oldName.size(); ++i)
            mem_->write(kNameAddr + i, static_cast<uint8_t>(oldName[i]));
        mem_->write(kNameAddr + oldName.size(), 0);
        for (size_t i = 0; i < newName.size(); ++i)
            mem_->write(kNameAddr2 + i, static_cast<uint8_t>(newName[i]));
        mem_->write(kNameAddr2 + newName.size(), 0);
        mem_->write(kDosPtr2, kNameAddr2 & 0xFF);
        mem_->write(kDosPtr2 + 1, kNameAddr2 >> 8);
        bool carry = true;
        return callRoutine(kFsRename, carry, kNameAddr & 0xFF, kNameAddr >> 8) && !carry;
    }

    // Read the current on-disk image back from the host file.
    std::vector<uint8_t> readImageFile() {
        std::ifstream f(image_path_, std::ios::binary | std::ios::ate);
        std::streamsize n = f.tellg();
        f.seekg(0, std::ios::beg);
        std::vector<uint8_t> img(n > 0 ? static_cast<size_t>(n) : 0);
        if (n > 0) f.read(reinterpret_cast<char *>(img.data()), n);
        return img;
    }

    Computer6502 computer;
    Memory *mem_ = nullptr;
    CPU6502 *cpu_ = nullptr;
    std::string image_path_;
};

TEST_F(DosFat16Test, EnumeratesAllFilesWithSizes) {
    writeImage({
        {"HELLO.TXT", std::vector<uint8_t>(15, 'H')},
        {"README", std::vector<uint8_t>(40, 'R')},
        {"DATA.BIN", std::vector<uint8_t>(600, 0xAB)}, // spans 2 clusters
        {"EMPTY.TXT", {}},
    });

    const auto entries = enumerate();
    ASSERT_EQ(entries.size(), 4u);
    EXPECT_EQ(entries[0].name, "HELLO.TXT");
    EXPECT_EQ(entries[0].size, 15u);
    EXPECT_EQ(entries[1].name, "README");
    EXPECT_EQ(entries[1].size, 40u);
    EXPECT_EQ(entries[2].name, "DATA.BIN");
    EXPECT_EQ(entries[2].size, 600u);
    EXPECT_EQ(entries[3].name, "EMPTY.TXT");
    EXPECT_EQ(entries[3].size, 0u);
}

// A drawer with >14 files spans multiple directory clusters (#79). The 6502 DOS
// must follow the directory's FAT chain to open a file living past the first
// cluster. 40 files + '.'/'..' = 42 entries = 3 clusters; GAME39 sits in the 3rd.
TEST_F(DosFat16Test, OpensFileInMultiClusterDrawer) {
    std::vector<Fat16File> files;
    for (int i = 0; i < 40; ++i)
        files.push_back({"GAME" + std::to_string(i) + ".PRG",
                         std::vector<uint8_t>(4, static_cast<uint8_t>('A' + (i % 26))),
                         "GAMES"});
    writeImage(files);

    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("GAMES/GAME39.PRG", out));   // last entry, 3rd cluster
    EXPECT_EQ(out, std::vector<uint8_t>(4, static_cast<uint8_t>('A' + (39 % 26))));
}

TEST_F(DosFat16Test, EmptyDirectoryYieldsNothing) {
    writeImage({});
    EXPECT_TRUE(enumerate().empty());
}

TEST_F(DosFat16Test, EnumerationIsRepeatable) {
    writeImage({{"ONE.TXT", std::vector<uint8_t>(10, '1')},
                {"TWO.TXT", std::vector<uint8_t>(20, '2')}});
    const auto first = enumerate();
    const auto second = enumerate(); // FS_DIR_FIRST must rewind
    ASSERT_EQ(first.size(), 2u);
    ASSERT_EQ(second.size(), 2u);
    EXPECT_EQ(first[0].name, second[0].name);
    EXPECT_EQ(first[1].name, second[1].name);
}

// --- File read (FS_OPEN / FS_GETB / FS_CLOSE) -----------------------------

// A deterministic byte pattern so multi-cluster reads are meaningfully checked.
std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<uint8_t>((i * 31 + seed) & 0xFF);
    return v;
}

TEST_F(DosFat16Test, ReadsSmallFile) {
    const std::vector<uint8_t> content = {'H', 'i', ' ', 'D', 'O', 'S', '!'};
    writeImage({{"HELLO.TXT", content}});

    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("HELLO.TXT", out));
    EXPECT_EQ(out, content);
}

TEST_F(DosFat16Test, OpenIsCaseInsensitive) {
    const std::vector<uint8_t> content = {'a', 'b', 'c'};
    writeImage({{"READ.ME", content}});
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("read.me", out)); // lowercase request
    EXPECT_EQ(out, content);
}

TEST_F(DosFat16Test, ReadsEmptyFile) {
    writeImage({{"EMPTY.TXT", {}}});
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("EMPTY.TXT", out)); // opens OK
    EXPECT_TRUE(out.empty());                     // immediate EOF
}

TEST_F(DosFat16Test, OpenNonexistentFails) {
    writeImage({{"REAL.TXT", {'x'}}});
    std::vector<uint8_t> out;
    EXPECT_FALSE(openReadClose("NOPE.TXT", out));
}

TEST_F(DosFat16Test, ReadsExactlyOneCluster) {
    const auto content = pattern(512, 0x40); // exactly one 512-byte cluster
    writeImage({{"ONE.BIN", content}});
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("ONE.BIN", out));
    EXPECT_EQ(out, content);
}

TEST_F(DosFat16Test, ReadsMultiClusterFile) {
    const auto content = pattern(600, 0x11); // spans 2 clusters
    writeImage({{"DATA.BIN", content}});
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("DATA.BIN", out));
    EXPECT_EQ(out, content);
}

TEST_F(DosFat16Test, ReadsFileSpanningSeveralClusters) {
    const auto content = pattern(2000, 0x9C); // 4 clusters, partial last
    writeImage({{"BIG.DAT", content}});
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("BIG.DAT", out));
    ASSERT_EQ(out.size(), content.size());
    EXPECT_EQ(out, content);
}

TEST_F(DosFat16Test, ReadsSecondFileAfterFirst) {
    const auto a = pattern(300, 0x01);
    const auto b = pattern(900, 0x02);
    writeImage({{"A.BIN", a}, {"B.BIN", b}});
    std::vector<uint8_t> oa, ob;
    ASSERT_TRUE(openReadClose("A.BIN", oa));
    ASSERT_TRUE(openReadClose("B.BIN", ob));
    EXPECT_EQ(oa, a);
    EXPECT_EQ(ob, b);
}

// --- File write (FS_OPEN write / FS_PUTB / FS_CLOSE) ----------------------

using mfcdos_test::Fat16ImageReader;

TEST_F(DosFat16Test, WritesAndReadsBackSmallFile) {
    writeImage({}); // format an empty volume
    const auto content = pattern(20, 0x42);
    ASSERT_TRUE(fsWriteFile("OUT.TXT", content));

    // (a) verify the on-disk image is valid FAT16 to an independent parser.
    Fat16ImageReader reader(readImageFile());
    Fat16ImageReader::Entry e;
    ASSERT_TRUE(reader.find("OUT.TXT", e));
    EXPECT_EQ(e.size, 20u);
    EXPECT_GE(e.firstCluster, 2u);
    std::vector<uint8_t> parsed;
    ASSERT_TRUE(reader.read("OUT.TXT", parsed));
    EXPECT_EQ(parsed, content);

    // (b) verify the 6502 read path round-trips it too.
    std::vector<uint8_t> readback;
    ASSERT_TRUE(openReadClose("OUT.TXT", readback));
    EXPECT_EQ(readback, content);
}

TEST_F(DosFat16Test, WritesEmptyFile) {
    writeImage({});
    ASSERT_TRUE(fsWriteFile("EMPTY.TXT", {}));
    Fat16ImageReader reader(readImageFile());
    Fat16ImageReader::Entry e;
    ASSERT_TRUE(reader.find("EMPTY.TXT", e));
    EXPECT_EQ(e.size, 0u);
    std::vector<uint8_t> rb;
    ASSERT_TRUE(openReadClose("EMPTY.TXT", rb));
    EXPECT_TRUE(rb.empty());
}

TEST_F(DosFat16Test, WritesMultiClusterFile) {
    writeImage({});
    const auto content = pattern(1500, 0x07); // 3 clusters (512 each)
    ASSERT_TRUE(fsWriteFile("BIG.DAT", content));

    Fat16ImageReader reader(readImageFile());
    std::vector<uint8_t> parsed;
    ASSERT_TRUE(reader.read("BIG.DAT", parsed));
    EXPECT_EQ(parsed, content);
    // 1500 bytes / 512 = 3 clusters allocated.
    EXPECT_EQ(reader.allocatedClusters(), 3);
}

TEST_F(DosFat16Test, WritesTwoFilesIndependently) {
    writeImage({});
    const auto a = pattern(700, 0x10);  // 2 clusters
    const auto b = pattern(300, 0x20);  // 1 cluster
    ASSERT_TRUE(fsWriteFile("A.BIN", a));
    ASSERT_TRUE(fsWriteFile("B.BIN", b));

    Fat16ImageReader reader(readImageFile());
    std::vector<uint8_t> pa, pb;
    ASSERT_TRUE(reader.read("A.BIN", pa));
    ASSERT_TRUE(reader.read("B.BIN", pb));
    EXPECT_EQ(pa, a);
    EXPECT_EQ(pb, b);
    EXPECT_EQ(reader.allocatedClusters(), 3); // 2 + 1, no overlap/leak
}

TEST_F(DosFat16Test, OverwriteTruncatesAndFreesOldChain) {
    writeImage({});
    ASSERT_TRUE(fsWriteFile("F.DAT", pattern(2000, 0x55))); // 4 clusters
    const auto small = pattern(100, 0xAA);                   // 1 cluster
    ASSERT_TRUE(fsWriteFile("F.DAT", small));                // same name -> truncate

    Fat16ImageReader reader(readImageFile());
    Fat16ImageReader::Entry e;
    ASSERT_TRUE(reader.find("F.DAT", e));
    EXPECT_EQ(e.size, 100u);
    std::vector<uint8_t> parsed;
    ASSERT_TRUE(reader.read("F.DAT", parsed));
    EXPECT_EQ(parsed, small);
    // Only the new single cluster should remain allocated (old 4 freed).
    EXPECT_EQ(reader.allocatedClusters(), 1);
    // And there must be exactly one directory entry for the name.
    int count = 0;
    for (const auto &de : reader.entries()) if (de.name == "F.DAT") ++count;
    EXPECT_EQ(count, 1);
}

TEST_F(DosFat16Test, WrittenFileAppearsInCatalogEnumeration) {
    writeImage({});
    ASSERT_TRUE(fsWriteFile("HELLO.TXT", pattern(10, 1)));
    ASSERT_TRUE(fsWriteFile("WORLD.TXT", pattern(10, 2)));
    const auto entries = enumerate(); // 6502 directory walk
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].name, "HELLO.TXT");
    EXPECT_EQ(entries[1].name, "WORLD.TXT");
}

// --- Host-mountable (genuine FAT16) geometry ------------------------------
// A >= 4085-cluster volume has a multi-sector FAT and a much larger data
// region; confirm mount derives the geometry and read/write still land right.

TEST_F(DosFat16Test, ReadsHostSizedFat16Image) {
    const auto content = pattern(1000, 0x5C);
    const auto img = Fat16ImageBuilder::build(
        {{"HOST.TXT", content}}, Fat16ImageBuilder::kHostFat16Clusters);
    std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(img.data()),
            static_cast<std::streamsize>(img.size()));
    f.close();

    std::vector<uint8_t> rb;
    ASSERT_TRUE(openReadClose("HOST.TXT", rb));
    EXPECT_EQ(rb, content);
}

TEST_F(DosFat16Test, WritesToHostSizedFat16Image) {
    const auto img = Fat16ImageBuilder::build({}, Fat16ImageBuilder::kHostFat16Clusters);
    std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(img.data()),
            static_cast<std::streamsize>(img.size()));
    f.close();

    const auto content = pattern(1200, 0x77);
    ASSERT_TRUE(fsWriteFile("NEW.TXT", content));
    Fat16ImageReader reader(readImageFile());
    std::vector<uint8_t> parsed;
    ASSERT_TRUE(reader.read("NEW.TXT", parsed));
    EXPECT_EQ(parsed, content);
}

/* Running out of room has to be visible at close.
 *
 * FS_PUTB reports a failed allocation in carry, but a program that streams a
 * file out -- a high-score table, a saved game -- checks the open and the
 * close and not each of several hundred bytes. Without a sticky flag the close
 * sees nothing wrong: the last full sector flushed cleanly and the directory
 * entry it writes carries an honest count of the bytes that landed, so it
 * reports success on a file that is short. The program then tells the player
 * the game is saved.
 *
 * Four 512-byte clusters, and more than four clusters of data. */
TEST_F(DosFat16Test, CloseReportsAWriteThatRanOutOfSpace) {
    writeImageWithClusters({}, 4);

    bool close_failed = false;
    ASSERT_TRUE(fsWriteIgnoringPutbErrors("BIG.DAT", pattern(3000, 0x5A), close_failed));
    EXPECT_TRUE(close_failed)
        << "the volume ran out of clusters mid-write and FS_CLOSE said the file was fine";
}

/* The flag is per-open, not per-session: a failed write must not condemn the
 * next one on a volume with room. */
TEST_F(DosFat16Test, AFailedWriteDoesNotPoisonTheNextFile) {
    writeImageWithClusters({}, 8);

    bool close_failed = false;
    ASSERT_TRUE(fsWriteIgnoringPutbErrors("BIG.DAT", pattern(6000, 0x5A), close_failed));
    ASSERT_TRUE(close_failed);

    ASSERT_TRUE(fsDelete("BIG.DAT"));
    const auto small = pattern(300, 0x22);
    EXPECT_TRUE(fsWriteFile("SMALL.DAT", small)) << "a later write inherited the failure";
    Fat16ImageReader reader(readImageFile());
    std::vector<uint8_t> parsed;
    ASSERT_TRUE(reader.read("SMALL.DAT", parsed));
    EXPECT_EQ(parsed, small);
}

// --- Erase (FS_DELETE) ----------------------------------------------------

TEST_F(DosFat16Test, EraseRemovesFileAndFreesClusters) {
    writeImage({});
    ASSERT_TRUE(fsWriteFile("DEL.DAT", pattern(700, 0x09)));   // 2 clusters
    ASSERT_TRUE(fsWriteFile("KEEP.TXT", pattern(50, 0x03)));   // 1 cluster
    ASSERT_TRUE(fsDelete("DEL.DAT"));

    // Gone from the 6502 directory walk; KEEP.TXT remains.
    const auto entries = enumerate();
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].name, "KEEP.TXT");

    // Independent parser: DEL.DAT gone, only KEEP's single cluster allocated.
    Fat16ImageReader reader(readImageFile());
    Fat16ImageReader::Entry e;
    EXPECT_FALSE(reader.find("DEL.DAT", e));
    EXPECT_EQ(reader.allocatedClusters(), 1);

    // KEEP.TXT still reads back correctly via the 6502 path.
    std::vector<uint8_t> rb;
    ASSERT_TRUE(openReadClose("KEEP.TXT", rb));
    EXPECT_EQ(rb, pattern(50, 0x03));
}

TEST_F(DosFat16Test, RenamePreservesContentsAndChain) {
    writeImage({});
    const auto content = pattern(700, 0x44); // 2 clusters
    ASSERT_TRUE(fsWriteFile("OLD.DAT", content));
    ASSERT_TRUE(fsRename("OLD.DAT", "NEW.DAT"));

    Fat16ImageReader reader(readImageFile());
    Fat16ImageReader::Entry e;
    EXPECT_FALSE(reader.find("OLD.DAT", e)); // old name gone
    ASSERT_TRUE(reader.find("NEW.DAT", e));  // new name present
    EXPECT_EQ(e.size, 700u);
    std::vector<uint8_t> parsed;
    ASSERT_TRUE(reader.read("NEW.DAT", parsed)); // same clusters/data
    EXPECT_EQ(parsed, content);
    EXPECT_EQ(reader.allocatedClusters(), 2); // chain untouched (rename != copy)
}

TEST_F(DosFat16Test, RenameNonexistentFails) {
    writeImage({});
    ASSERT_TRUE(fsWriteFile("REAL.TXT", pattern(8, 1)));
    EXPECT_FALSE(fsRename("NOPE.TXT", "WHATEVER.TXT"));
}

TEST_F(DosFat16Test, DeleteNonexistentFails) {
    writeImage({});
    ASSERT_TRUE(fsWriteFile("REAL.TXT", pattern(8, 1)));
    EXPECT_FALSE(fsDelete("NOPE.TXT"));
}

TEST_F(DosFat16Test, FreedClustersAreReused) {
    writeImage({});
    ASSERT_TRUE(fsWriteFile("BIG.DAT", pattern(1500, 0x11))); // 3 clusters
    ASSERT_TRUE(fsDelete("BIG.DAT"));
    ASSERT_TRUE(fsWriteFile("NEW.DAT", pattern(1500, 0x22))); // 3 clusters again
    Fat16ImageReader reader(readImageFile());
    std::vector<uint8_t> parsed;
    ASSERT_TRUE(reader.read("NEW.DAT", parsed));
    EXPECT_EQ(parsed, pattern(1500, 0x22));
    EXPECT_EQ(reader.allocatedClusters(), 3); // old chain was freed and reused
}

TEST_F(DosFat16Test, SkipsDeletedEntries) {
    // Build a normal image, then mark the first root entry deleted ($E5) and
    // confirm the driver skips it.
    auto img = Fat16ImageBuilder::build(
        {{"GONE.TXT", std::vector<uint8_t>(5, 'X')},
         {"KEEP.TXT", std::vector<uint8_t>(5, 'Y')}});
    // Root directory is at sector (reserved + numFats*fatSize); compute as the
    // builder does: reserved(1) + 1*fatSize. Re-derive via a fresh build's BPB.
    const uint16_t reserved = img[0x0E] | (img[0x0F] << 8);
    const uint8_t numFats = img[0x10];
    const uint16_t fatSize = img[0x16] | (img[0x17] << 8);
    const uint32_t rootSector = reserved + numFats * fatSize;
    img[rootSector * 512 + 0] = 0xE5; // delete "GONE.TXT"

    std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(img.data()),
            static_cast<std::streamsize>(img.size()));
    f.close();

    const auto entries = enumerate();
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].name, "KEEP.TXT");
}

// ================================================================
// Write-path regressions (data loss)
// ================================================================

// The root holds more than one sector's worth of entries. It used to be a single
// 512-byte sector (16 entries), so the 17th root-level file failed with DIR FULL
// however empty the data area was; images now declare 512 entries (32 sectors), the
// mkfs.fat/newfs_msdos default. The 6502 driver already read RootEntCnt from the BPB
// and advances the root LBA every 16 entries, so this needed no ROM change -- but
// nothing had ever exercised it, and writing entry 17+ means _DOS_DIR_FIND_FOR_WRITE
// and _DOS_DIR_ADVANCE both have to cross a root sector boundary.
TEST_F(DosFat16Test, RootHoldsMoreThanOneSectorOfEntries) {
    writeImage({});                                   // empty, 512-entry root

    // 20 files: entries 1-16 live in the first root sector, 17-20 in the second.
    for (int i = 0; i < 20; ++i) {
        const std::string name = "R" + std::to_string(i) + ".TXT";
        ASSERT_TRUE(fsWriteFile(name, std::vector<uint8_t>(4, static_cast<uint8_t>('a' + i))))
            << "write failed at root entry " << (i + 1)
            << " -- the root should no longer be capped at 16";
    }

    EXPECT_EQ(enumerate().size(), 20u) << "all 20 root entries must enumerate";

    // Files on both sides of the boundary must read back correctly.
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("R3.TXT", out));        // first root sector
    EXPECT_EQ(out, std::vector<uint8_t>(4, 'd'));
    ASSERT_TRUE(openReadClose("R19.TXT", out));       // second root sector
    EXPECT_EQ(out, std::vector<uint8_t>(4, static_cast<uint8_t>('a' + 19)));

    // And the host still considers the volume clean.
    const mfcdos_test::Fat16ImageReader reader(readImageFile());
    EXPECT_EQ(reader.entries().size(), 20u);
}

// FS_GETB ($AF06) must preserve X. It only destroyed X on the path that crosses a
// 512-byte sector boundary (_DOS_NEXT_SECTOR does LDX DOS_F_LBA+1, and
// _DOS_CLUS_TO_LBA under it uses X as a loop counter), so a read loop holding an
// index in X survived every small-file test and corrupted itself on the 513th byte.
// Reading past two boundaries with a sentinel in X is what makes that visible.
TEST_F(DosFat16Test, FsGetbPreservesXAcrossSectorBoundaries) {
    const auto content = pattern(1200, 0x64);          // spans 3 sectors/clusters
    writeImage({{"BIG.DAT", content}});

    const std::string name = "BIG.DAT";
    for (size_t i = 0; i < name.size(); ++i)
        mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
    mem_->write(kNameAddr + name.size(), 0);

    bool carry = true;
    ASSERT_TRUE(callRoutine(kFsOpen, carry, kNameAddr & 0xFF, kNameAddr >> 8));
    ASSERT_FALSE(carry);

    std::vector<uint8_t> out;
    int x_clobbered_at = -1;
    for (int i = 0; i < 1300; ++i) {
        // Sentinels in X and Y; the published ABI must bring both back.
        if (!callRoutine(kFsGetb, carry, /*a=*/0, /*x=*/0x5A, /*y=*/0x3C)) break;
        if (carry) break;                              // EOF
        if (cpu_->reg.X != 0x5A && x_clobbered_at < 0) x_clobbered_at = i;
        EXPECT_EQ(cpu_->reg.Y, 0x3C) << "Y must be preserved too (byte " << i << ")";
        out.push_back(cpu_->reg.A);
        if (x_clobbered_at >= 0 && out.size() > 600) break;   // enough to report
    }
    callRoutine(kFsClose, carry);

    EXPECT_EQ(x_clobbered_at, -1)
        << "X was destroyed at byte " << x_clobbered_at
        << " -- the sector-boundary path must preserve it";
    EXPECT_EQ(out.size(), content.size());
    EXPECT_EQ(out, content);
}

// A cluster link outside 2..DOS_MAX_CLUS must end the walk. _DOS_CLUS_TO_LBA computes
// (c - 2) * spc + data_start with no guard, and none of its five callers check a
// status, so a 0 link underflowed and pointed the LBA *before* the data area -- into
// the root directory or the FAT. Reading then returned bytes from outside the file
// (bounded only by its recorded size); on the directory path, which writes, a stray
// link would flush a 32-byte entry over the FAT. Orphaned chains and host-side
// repairs are exactly what leave such links behind.
TEST_F(DosFat16Test, CorruptClusterLinkEndsTheChain) {
    const auto content = pattern(1500, 0x77);           // 3 clusters
    writeImage({{"BIG.DAT", content}});

    // Point the first cluster's FAT link at cluster 0 (reserved, never valid).
    std::vector<uint8_t> img = readImageFile();
    const uint16_t bps = static_cast<uint16_t>(img[11] | (img[12] << 8));
    const uint16_t reserved = static_cast<uint16_t>(img[14] | (img[15] << 8));
    const size_t fat = static_cast<size_t>(reserved) * bps;
    img[fat + 2 * 2] = 0x00;                            // FAT[2] = $0000
    img[fat + 2 * 2 + 1] = 0x00;
    {
        std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(img.data()),
                static_cast<std::streamsize>(img.size()));
    }

    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("BIG.DAT", out)) << "the file should still open";
    EXPECT_LE(out.size(), 512u)
        << "the read must stop at the corrupt link, not follow it out of the data area";
    // Whatever we did return has to be the real first cluster, not garbage.
    ASSERT_FALSE(out.empty());
    EXPECT_TRUE(std::equal(out.begin(), out.end(), content.begin()));
}

// FS_RENAME validated nothing. Renaming onto a name that already exists left TWO
// entries of that name, each keeping a live cluster chain -- so a later write to
// that name freed one chain while the other entry still pointed at those clusters,
// cross-linking the files once they were reallocated.
TEST_F(DosFat16Test, RenameOntoAnExistingNameIsRefused) {
    writeImage({{"A.TXT", std::vector<uint8_t>(10, 'a')},
                {"B.TXT", std::vector<uint8_t>(20, 'b')}});

    EXPECT_FALSE(fsRename("A.TXT", "B.TXT")) << "renaming onto a live name must fail";

    // Both files must be intact and distinct -- exactly one entry per name.
    const auto entries = enumerate();
    ASSERT_EQ(entries.size(), 2u);
    int a = 0, b = 0;
    for (const auto &e : entries) {
        if (e.name == "A.TXT") ++a;
        if (e.name == "B.TXT") ++b;
    }
    EXPECT_EQ(a, 1) << "A.TXT must still exist under its own name";
    EXPECT_EQ(b, 1) << "there must not be two B.TXT entries";

    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("A.TXT", out));
    EXPECT_EQ(out, std::vector<uint8_t>(10, 'a'));
    ASSERT_TRUE(openReadClose("B.TXT", out));
    EXPECT_EQ(out, std::vector<uint8_t>(20, 'b'));
}

// An all-space name is not a valid FAT name: it shows as a nameless CATALOG row and
// can only be erased by accident. The DOS shell produced one from "RENAME A,",
// because the new-name pointer lands on the NUL written at the end of the line.
TEST_F(DosFat16Test, RenameToAnEmptyNameIsRefused) {
    writeImage({{"A.TXT", std::vector<uint8_t>(10, 'a')}});

    EXPECT_FALSE(fsRename("A.TXT", "")) << "an empty new name must fail";

    const auto entries = enumerate();
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].name, "A.TXT") << "the file must keep its name";
}

// Mount must reject anything that is not a 512-byte-sector FAT16 volume, instead of
// parsing the geometry "successfully" and destroying the image on the first write:
// 12-bit FAT entries read as 16-bit give garbage chains, and marking a byte pair
// $FFFF writes over a packed FAT12 table. On FAT32, RootEntCnt and FATSize16 are 0,
// which collapses root_start onto fat_start -- directory entries would be written
// into the FAT itself. Build a good image, then break one BPB field.
class DosFat16MountTest : public DosFat16Test {
protected:
    // Write a valid image, patch one boot-sector byte, and report whether the DOS
    // will still open a file on it.
    bool mountsAfterPatch(size_t offset, uint8_t value, uint8_t value2 = 0,
                          size_t offset2 = 0) {
        std::vector<uint8_t> img = Fat16ImageBuilder::build(
            {{"A.TXT", std::vector<uint8_t>(10, 'a')}});
        img[offset] = value;
        if (offset2) img[offset2] = value2;
        std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(img.data()),
                static_cast<std::streamsize>(img.size()));
        f.close();
        std::vector<uint8_t> out;
        return openReadClose("A.TXT", out);
    }
};

TEST_F(DosFat16MountTest, SanityGoodVolumeStillMounts) {
    // Guards the guard: if this failed, the rejections below would be meaningless.
    EXPECT_TRUE(mountsAfterPatch(0x3A, '6')) << "an unmodified FAT16 image must mount";
}

TEST_F(DosFat16MountTest, RefusesFat12Volume) {
    // BPB type string "FAT12   " instead of "FAT16   " (only the 5th char differs).
    EXPECT_FALSE(mountsAfterPatch(0x3A, '2'));
}

// NOTE: these next two pass with or without the mount checks -- verified by reverting
// dos.asm. Zeroing RootEntryCount or FATSize16 breaks the geometry so thoroughly that
// the open fails downstream anyway (root_start collapses onto fat_start, so the
// directory scan reads FAT bytes and finds nothing). They are kept as guards, not as
// regression tests: the explicit check turns an accidental failure into a deliberate
// refusal, and stops a future change from letting a FAT32 image half-work.
TEST_F(DosFat16MountTest, RefusesFat32Geometry) {
    // FAT32 marks the fixed root as absent: RootEntryCount == 0.
    EXPECT_FALSE(mountsAfterPatch(0x11, 0x00, 0x00, 0x12));
}

TEST_F(DosFat16MountTest, RefusesZeroFatSize) {
    // FATSize16 == 0 is the other FAT32 marker.
    EXPECT_FALSE(mountsAfterPatch(0x16, 0x00, 0x00, 0x17));
}

TEST_F(DosFat16MountTest, RefusesNon512SectorSize) {
    // 1024-byte sectors: every LBA computation would be wrong.
    EXPECT_FALSE(mountsAfterPatch(0x0B, 0x00, 0x04, 0x0C));
}

// On a two-FAT volume every FAT copy must be updated. Host tools format with two
// FATs by default (Linux `mkfs.fat -F 16` and macOS newfs_msdos both do), and the
// driver used to write only FAT #1 -- so a host checker would find the copies
// disagreeing and "repair" the volume by copying FAT #2 over FAT #1, silently
// discarding every file the machine had written. Our own images use one FAT, so this
// path is invisible unless the image is built with two.
TEST_F(DosFat16Test, WritesAreMirroredIntoEveryFat) {
    const std::vector<uint8_t> img = Fat16ImageBuilder::build(
        {{"A.TXT", std::vector<uint8_t>(10, 'a')}},
        Fat16ImageBuilder::kDefaultDataClusters, /*numFats=*/2);
    {
        std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(img.data()),
                static_cast<std::streamsize>(img.size()));
    }

    // A multi-cluster write, so several FAT entries are touched (chain + EOC).
    ASSERT_TRUE(fsWriteFile("NEW.DAT", pattern(1500, 0x33)));

    const std::vector<uint8_t> out = readImageFile();
    // Geometry straight from the BPB.
    const uint16_t bps = static_cast<uint16_t>(out[11] | (out[12] << 8));
    const uint16_t reserved = static_cast<uint16_t>(out[14] | (out[15] << 8));
    const uint8_t nfats = out[16];
    const uint16_t fatSize = static_cast<uint16_t>(out[22] | (out[23] << 8));
    ASSERT_EQ(nfats, 2) << "the image must really have two FATs";

    const size_t fat1 = static_cast<size_t>(reserved) * bps;
    const size_t fat2 = fat1 + static_cast<size_t>(fatSize) * bps;
    const size_t bytes = static_cast<size_t>(fatSize) * bps;
    ASSERT_LE(fat2 + bytes, out.size());

    const bool identical = std::equal(out.begin() + fat1, out.begin() + fat1 + bytes,
                                      out.begin() + fat2);
    EXPECT_TRUE(identical)
        << "FAT #2 diverged from FAT #1: a host fsck would 'repair' this by "
           "discarding the file just written";

    // And the file itself must still be readable, i.e. mirroring did not corrupt
    // the chain it was mirroring.
    std::vector<uint8_t> back;
    ASSERT_TRUE(openReadClose("NEW.DAT", back));
    EXPECT_EQ(back, pattern(1500, 0x33));
}

// A write whose name matches a DRAWER must be refused. _DOS_DIR_FIND_FOR_WRITE
// used to compare only the 11 name bytes, so it took the drawer's slot, freed the
// drawer's *directory* cluster chain, and rewrote the entry as a $20 file --
// orphaning every file inside. `SAVE GAMES,0800-0809` (a missing '/') was enough.
TEST_F(DosFat16Test, WriteOntoDrawerNameIsRefused) {
    writeImage({{"A.TXT", std::vector<uint8_t>(10, 'a')},
                {"CHESS.PRG", std::vector<uint8_t>(20, 'c'), "GAMES"},
                {"PIRATE.PRG", std::vector<uint8_t>(30, 'p'), "GAMES"}});

    EXPECT_FALSE(fsWriteFile("GAMES", std::vector<uint8_t>(10, 'x')))
        << "writing a file over a drawer name must fail";

    // The drawer is still a drawer, and its contents are still reachable.
    const mfcdos_test::Fat16ImageReader reader(readImageFile());
    mfcdos_test::Fat16ImageReader::Entry games{};
    ASSERT_TRUE(reader.find("GAMES", games));
    EXPECT_TRUE(games.attr & 0x10) << "GAMES must still be a directory";

    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("GAMES/CHESS.PRG", out));
    EXPECT_EQ(out, std::vector<uint8_t>(20, 'c'));
    ASSERT_TRUE(openReadClose("GAMES/PIRATE.PRG", out));
    EXPECT_EQ(out, std::vector<uint8_t>(30, 'p'));
}

// Guards the invariant the DOS shell's write-error paths now depend on: after
// FS_PUTB fails on a full volume, FS_CLOSE finalizes the entry so the partial
// chain is reclaimable by ERASE.
//
// NOTE: this is an invariant test, NOT the regression test for the orphan-chain
// bug. _FS_CLOSE_WRITE was always correct -- the bug was that SAVE/IMPORT/COPY
// jumped straight to their error message without closing, leaving
// first_cluster=0/size=0 on disk while the clusters stayed chained (and
// _DOS_FREE_CHAIN stops below cluster 2, so ERASE freed nothing and the volume was
// permanently unwritable). Those shell paths run the command interpreter, so they
// are unreachable from this ABI-level fixture: the regression test for them is
// testDosSaveDiskFullReclaims() in test_monitor_integration.cpp. This case passes
// with or without the shell fix -- it exists so a future change to
// _FS_CLOSE_WRITE cannot silently break what that shell fix relies on.
TEST_F(DosFat16Test, DiskFullWriteIsFinalizedAndReclaimable) {
    // 8 data clusters: 1 holds A.TXT, so BIG.DAT runs out partway through.
    const std::vector<uint8_t> img =
        Fat16ImageBuilder::build({{"A.TXT", std::vector<uint8_t>(10, 'a')}}, /*dataClusters=*/8);
    std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char *>(img.data()),
            static_cast<std::streamsize>(img.size()));
    f.close();

    // Open for write, then stream bytes until FS_PUTB reports failure.
    const std::string name = "BIG.DAT";
    for (size_t i = 0; i < name.size(); ++i)
        mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
    mem_->write(kNameAddr + name.size(), 0);

    bool carry = true;
    ASSERT_TRUE(callRoutine(kFsOpen, carry, kNameAddr & 0xFF, kNameAddr >> 8, /*mode=*/1));
    ASSERT_FALSE(carry);

    size_t written = 0;
    for (int i = 0; i < 20000; ++i) {
        ASSERT_TRUE(callRoutine(kFsPutb, carry, 0x5A));
        if (carry) break; // disk full
        ++written;
    }
    ASSERT_GT(written, 0u);
    ASSERT_LT(written, 20000u) << "the volume should have filled up";

    ASSERT_TRUE(callRoutine(kFsClose, carry)); // what the shell now does on @werr

    {
        const mfcdos_test::Fat16ImageReader reader(readImageFile());
        mfcdos_test::Fat16ImageReader::Entry big{};
        ASSERT_TRUE(reader.find("BIG.DAT", big));
        EXPECT_NE(big.firstCluster, 0)
            << "a part-written file must record its chain, or ERASE cannot free it";
        EXPECT_EQ(big.size, written);
    }

    // The whole chain must come back, and A.TXT must be untouched.
    EXPECT_TRUE(fsDelete("BIG.DAT"));
    const mfcdos_test::Fat16ImageReader after(readImageFile());
    EXPECT_EQ(after.allocatedClusters(), 1) << "only A.TXT's cluster should remain";
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("A.TXT", out));
    EXPECT_EQ(out, std::vector<uint8_t>(10, 'a'));
}

// Deleted directory slots must be reusable. The root is a fixed 16-entry region,
// and the scan used to skip $E5 slots outright, so once the root had been filled
// once, every later root-level write failed with DIR FULL forever -- even with the
// entire data area free. 15 files + 1 leaves no end-of-directory slot, so each
// cycle here can only succeed by reclaiming the previous one's $E5 entry.
TEST_F(DosFat16Test, DeletedRootSlotIsReclaimed) {
    std::vector<Fat16File> files;
    for (int i = 0; i < 15; ++i)
        files.push_back({"F" + std::to_string(i) + ".TXT", std::vector<uint8_t>(4, 'z')});
    writeImage(files, /*rootEntries=*/16); // exactly one free root slot remains

    for (int cycle = 0; cycle < 20; ++cycle) {
        ASSERT_TRUE(fsWriteFile("T.TXT", std::vector<uint8_t>(8, 't')))
            << "write failed on cycle " << cycle << " -- deleted slot not reclaimed";
        ASSERT_TRUE(fsDelete("T.TXT")) << "delete failed on cycle " << cycle;
    }

    // The 15 originals must have survived every cycle.
    const auto entries = enumerate();
    EXPECT_EQ(entries.size(), 15u);
    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("F7.TXT", out));
    EXPECT_EQ(out, std::vector<uint8_t>(4, 'z'));
}

// A genuinely full root must still report failure -- the reclaim path must not
// invent a slot when no deleted entry exists.
TEST_F(DosFat16Test, FullRootStillRejectsNewFile) {
    std::vector<Fat16File> files;
    for (int i = 0; i < 16; ++i)
        files.push_back({"F" + std::to_string(i) + ".TXT", std::vector<uint8_t>(4, 'z')});
    writeImage(files, /*rootEntries=*/16);   // a genuinely full root

    EXPECT_FALSE(fsWriteFile("EXTRA.TXT", std::vector<uint8_t>(4, 'x')));
    EXPECT_EQ(enumerate().size(), 16u);
}

// FS_CLOSE after a FAILED FS_OPEN(write) must do nothing. _FS_OPEN committed the
// write mode before validating, so a caller that cleaned up with FS_CLOSE
// finalized the *previous* file's directory entry under the new name -- observed
// silently renaming the last-written file -- and reported success.
TEST_F(DosFat16Test, CloseAfterFailedOpenLeavesPreviousFileAlone) {
    std::vector<Fat16File> files;
    for (int i = 0; i < 15; ++i)
        files.push_back({"F" + std::to_string(i) + ".TXT", std::vector<uint8_t>(4, 'z')});
    writeImage(files, /*rootEntries=*/16);

    // Fill the last root slot with a known file through the write path.
    ASSERT_TRUE(fsWriteFile("LAST.TXT", std::vector<uint8_t>(30, 'L')));

    // Now the root is full: this open must fail.
    const std::string name = "NOPE.TXT";
    for (size_t i = 0; i < name.size(); ++i)
        mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
    mem_->write(kNameAddr + name.size(), 0);
    bool carry = false;
    ASSERT_TRUE(callRoutine(kFsOpen, carry, kNameAddr & 0xFF, kNameAddr >> 8, /*mode=*/1));
    ASSERT_TRUE(carry) << "open into a full root must fail";

    callRoutine(kFsClose, carry); // the cleanup that used to corrupt the directory

    const mfcdos_test::Fat16ImageReader reader(readImageFile());
    mfcdos_test::Fat16ImageReader::Entry e{};
    EXPECT_FALSE(reader.find("NOPE.TXT", e)) << "a failed open must not create an entry";
    ASSERT_TRUE(reader.find("LAST.TXT", e)) << "LAST.TXT must not have been renamed";
    EXPECT_EQ(e.size, 30u);

    std::vector<uint8_t> out;
    ASSERT_TRUE(openReadClose("LAST.TXT", out));
    EXPECT_EQ(out, std::vector<uint8_t>(30, 'L'));
}

// ---- FS_CHDIR ($AF24) -------------------------------------------------------

class DosChdirTest : public DosFat16Test {
protected:
    void SetUp() override {
        DosFat16Test::SetUp();
        writeImage({
            {"ROOT.TXT", std::vector<uint8_t>(10, 'R')},
            {"ONE.TXT", std::vector<uint8_t>(20, '1'), "GAMES"},
            {"TWO.TXT", std::vector<uint8_t>(30, '2'), "GAMES"},
        });
    }

    // Call FS_CHDIR with a NUL-terminated name; returns carry.
    bool chdir(const std::string &name) {
        for (size_t i = 0; i < name.size(); ++i)
            mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
        mem_->write(kNameAddr + name.size(), 0);
        bool carry = true;
        EXPECT_TRUE(callRoutine(kFsChdir, carry, kNameAddr & 0xFF, kNameAddr >> 8));
        return carry;
    }

    uint16_t cwdClus() { return mem_->read(kDosCwdClus) | (mem_->read(kDosCwdClus + 1) << 8); }
    std::string cwdName() {
        std::string n;
        for (int i = 0; i < 9; ++i) {
            const uint8_t c = mem_->read(kDosCwdName + i);
            if (!c) return n;
            n.push_back(static_cast<char>(c));
        }
        return n + "<unterminated>";
    }
    std::array<uint8_t, 9> cwdBytes() {
        std::array<uint8_t, 9> b{};
        for (int i = 0; i < 9; ++i) b[i] = mem_->read(kDosCwdName + i);
        return b;
    }
    std::vector<uint8_t> screen() {
        std::vector<uint8_t> v;
        auto *vic = computer.getVideoChip();
        for (uint16_t y = 0; y < 25; ++y)
            for (uint16_t x = 0; x < 80; ++x) {
                v.push_back(vic->getCharacterAt(x, y));
                v.push_back(vic->getColorAt(x, y));
            }
        return v;
    }
    uint16_t imageDrawerCluster() {
        const mfcdos_test::Fat16ImageReader reader(readImageFile());
        mfcdos_test::Fat16ImageReader::Entry e{};
        EXPECT_TRUE(reader.find("GAMES", e));
        EXPECT_TRUE(e.attr & 0x10);
        return e.firstCluster;
    }
};

TEST_F(DosChdirTest, EntersARootDrawerByName) {
    EXPECT_FALSE(chdir("GAMES"));
    EXPECT_EQ(cwdClus(), imageDrawerCluster());
    EXPECT_NE(cwdClus(), 0);
    EXPECT_EQ(cwdName(), "GAMES");
}

TEST_F(DosChdirTest, EmptyNameReturnsToRoot) {
    ASSERT_FALSE(chdir("GAMES"));
    ASSERT_NE(cwdClus(), 0);
    EXPECT_FALSE(chdir(""));
    EXPECT_EQ(cwdClus(), 0);
    EXPECT_EQ(mem_->read(kDosCwdName), 0);
}

TEST_F(DosChdirTest, MissingNameFailsAndLeavesTheDrawerAlone) {
    ASSERT_FALSE(chdir("GAMES"));
    const uint16_t clus = cwdClus();
    const auto name = cwdBytes();
    EXPECT_TRUE(chdir("NOPE"));
    EXPECT_EQ(cwdClus(), clus);
    EXPECT_EQ(cwdBytes(), name);
}

TEST_F(DosChdirTest, PlainFileFailsAndLeavesTheDrawerAlone) {
    ASSERT_FALSE(chdir("GAMES"));
    const uint16_t clus = cwdClus();
    const auto name = cwdBytes();
    EXPECT_TRUE(chdir("ROOT.TXT"));
    EXPECT_EQ(cwdClus(), clus);
    EXPECT_EQ(cwdBytes(), name);
}

TEST_F(DosChdirTest, FailureFromRootLeavesRootAlone) {
    EXPECT_TRUE(chdir("NOPE"));
    EXPECT_TRUE(chdir("ROOT.TXT"));
    EXPECT_EQ(cwdClus(), 0);
    EXPECT_EQ(mem_->read(kDosCwdName), 0);
}

TEST_F(DosChdirTest, EnumerationFollowsTheCurrentDrawer) {
    auto names = [](const std::vector<DirEntry> &v) {
        std::vector<std::string> n;
        for (const auto &e : v)
            if (e.name != "." && e.name != "..") n.push_back(e.name);
        std::sort(n.begin(), n.end());
        return n;
    };
    EXPECT_EQ(names(enumerate()), (std::vector<std::string>{"GAMES", "ROOT.TXT"}));
    ASSERT_FALSE(chdir("GAMES"));
    EXPECT_EQ(names(enumerate()), (std::vector<std::string>{"ONE.TXT", "TWO.TXT"}));
    ASSERT_FALSE(chdir(""));
    EXPECT_EQ(names(enumerate()), (std::vector<std::string>{"GAMES", "ROOT.TXT"}));
}

TEST_F(DosChdirTest, PrintsNothing) {
    const auto before = screen();
    EXPECT_FALSE(chdir("GAMES"));
    EXPECT_EQ(screen(), before);
    EXPECT_FALSE(chdir(""));
    EXPECT_EQ(screen(), before);
    EXPECT_TRUE(chdir("NOPE"));
    EXPECT_EQ(screen(), before);
}

// ---- FS_NEWDRAWER ($AF27) and FS_DROPDRAWER ($AF2A) --------------------------

// Host-side geometry of an image, for looking at sectors the reader does not expose.
struct ImageLayout {
    explicit ImageLayout(const std::vector<uint8_t> &img) {
        fat_lba = img[0x0E] | (img[0x0F] << 8);
        num_fats = img[0x10];
        root_entries = img[0x11] | (img[0x12] << 8);
        fat_sectors = img[0x16] | (img[0x17] << 8);
        root_lba = fat_lba + num_fats * fat_sectors;
        data_lba = root_lba + (root_entries * 32 + 511) / 512;
    }
    size_t cluster(uint16_t c) const { return (data_lba + (c - 2)) * 512; } // 1 sector each
    size_t fat_lba, num_fats, root_entries, fat_sectors, root_lba, data_lba;
};

class DosDrawerTest : public DosChdirTest {
protected:
    // What a call returned: FS_E_* when refused, 0 when done.
    static constexpr int kDone = 0;

    int callNamed(uint16_t entry, const std::string &name) {
        for (size_t i = 0; i < name.size(); ++i)
            mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
        mem_->write(kNameAddr + name.size(), 0);
        bool carry = true;
        EXPECT_TRUE(callRoutine(entry, carry, kNameAddr & 0xFF, kNameAddr >> 8));
        return carry ? cpu_->reg.A : kDone;
    }
    int newDrawer(const std::string &name) { return callNamed(MFC_FS_NEWDRAWER, name); }
    int dropDrawer(const std::string &name) { return callNamed(MFC_FS_DROPDRAWER, name); }

    // The call must refuse with `code` and leave every byte of the image alone.
    void expectRefused(uint16_t entry, const std::string &name, int code) {
        SCOPED_TRACE("name \"" + name + "\"");
        const auto before = readImageFile();
        EXPECT_EQ(callNamed(entry, name), code);
        EXPECT_TRUE(readImageFile() == before) << "a refusal changed the disk image";
    }

    std::vector<uint8_t> rootBytes() {
        const auto img = readImageFile();
        const ImageLayout at(img);
        return {img.begin() + at.root_lba * 512, img.begin() + at.data_lba * 512};
    }
    int allocated() { return Fat16ImageReader(readImageFile()).allocatedClusters(); }
    uint16_t firstCluster(const std::string &name) {
        Fat16ImageReader::Entry e{};
        EXPECT_TRUE(Fat16ImageReader(readImageFile()).find(name, e)) << name;
        return e.firstCluster;
    }

    // 30 files then a drawer, so both looked-for names are past root's 24th entry.
    void writeLongRoot() {
        std::vector<Fat16File> files;
        for (int i = 0; i < 30; ++i)
            files.push_back({"F" + std::to_string(i) + ".TXT", std::vector<uint8_t>(4, 'z')});
        files.push_back({"IN.TXT", std::vector<uint8_t>(4, 'i'), "DEEP"});
        writeImage(files);
        const auto entries = Fat16ImageReader(readImageFile()).entries();
        ASSERT_EQ(entries.size(), 31u);
        ASSERT_EQ(entries[29].name, "F29.TXT");
        ASSERT_EQ(entries[30].name, "DEEP");
    }
};

TEST_F(DosDrawerTest, NewDrawerMakesAnEmptyDrawerInRoot) {
    const int before = allocated();
    ASSERT_EQ(newDrawer("TOOLS"), kDone);

    const auto img = readImageFile();
    const Fat16ImageReader reader(img);
    Fat16ImageReader::Entry e{};
    ASSERT_TRUE(reader.find("TOOLS", e));
    EXPECT_EQ(e.attr, 0x10);
    EXPECT_EQ(reader.allocatedClusters(), before + 1);
    EXPECT_GE(reader.fatEntry(e.firstCluster), 0xFFF8);

    // "." and ".." and then nothing: the rest of the cluster is zeros.
    const uint8_t *dir = &img[ImageLayout(img).cluster(e.firstCluster)];
    EXPECT_EQ(std::string(dir, dir + 11), ".          ");
    EXPECT_EQ(dir[0x0B], 0x10);
    EXPECT_EQ(dir[0x1A] | (dir[0x1B] << 8), e.firstCluster);
    EXPECT_EQ(std::string(dir + 32, dir + 43), "..         ");
    EXPECT_EQ(dir[32 + 0x0B], 0x10);
    EXPECT_EQ(dir[32 + 0x1A] | (dir[32 + 0x1B] << 8), 0);
    EXPECT_TRUE(std::all_of(dir + 64, dir + 512, [](uint8_t b) { return b == 0; }));

    EXPECT_FALSE(chdir("TOOLS"));
    EXPECT_EQ(cwdClus(), e.firstCluster);
    EXPECT_EQ(cwdName(), "TOOLS");
}

TEST_F(DosDrawerTest, NewDrawerRefusesNoName) {
    expectRefused(MFC_FS_NEWDRAWER, "", MFC_FS_E_NAME);
    expectRefused(MFC_FS_NEWDRAWER, ".", MFC_FS_E_NAME);
}

TEST_F(DosDrawerTest, NewDrawerRefusesInsideADrawer) {
    ASSERT_FALSE(chdir("GAMES"));
    expectRefused(MFC_FS_NEWDRAWER, "TOOLS", MFC_FS_E_NOTROOT);
}

TEST_F(DosDrawerTest, NewDrawerRefusesATakenName) {
    expectRefused(MFC_FS_NEWDRAWER, "GAMES", MFC_FS_E_EXISTS);
    expectRefused(MFC_FS_NEWDRAWER, "ROOT.TXT", MFC_FS_E_EXISTS);
}

TEST_F(DosDrawerTest, NewDrawerRefusesATakenNamePastThe24thEntry) {
    ASSERT_NO_FATAL_FAILURE(writeLongRoot());
    expectRefused(MFC_FS_NEWDRAWER, "DEEP", MFC_FS_E_EXISTS);
    expectRefused(MFC_FS_NEWDRAWER, "F29.TXT", MFC_FS_E_EXISTS);
}

TEST_F(DosDrawerTest, NewDrawerOnAFullDiskChangesNothing) {
    writeImageWithClusters({{"BIG.DAT", pattern(4 * 512, 0x31)}}, 4);
    ASSERT_EQ(allocated(), 4) << "the volume must have no free cluster";
    const auto root = rootBytes();

    EXPECT_EQ(newDrawer("TOOLS"), MFC_FS_E_WRITE);
    EXPECT_EQ(rootBytes(), root);
    EXPECT_EQ(allocated(), 4);
}

TEST_F(DosDrawerTest, NewDrawerInAFullRootFreesItsCluster) {
    std::vector<Fat16File> files;
    for (int i = 0; i < 16; ++i)
        files.push_back({"F" + std::to_string(i) + ".TXT", std::vector<uint8_t>(4, 'z')});
    writeImage(files, /*rootEntries=*/16);
    const auto root = rootBytes();
    const int before = allocated();

    EXPECT_EQ(newDrawer("TOOLS"), MFC_FS_E_WRITE);
    EXPECT_EQ(rootBytes(), root);
    EXPECT_EQ(allocated(), before) << "the new drawer's cluster was not freed";
}

TEST_F(DosDrawerTest, DropDrawerRemovesAnEmptyDrawer) {
    const int before = allocated();
    ASSERT_EQ(newDrawer("TOOLS"), kDone);
    const uint16_t clus = firstCluster("TOOLS");
    ASSERT_EQ(allocated(), before + 1);

    EXPECT_EQ(dropDrawer("TOOLS"), kDone);
    const Fat16ImageReader reader(readImageFile());
    Fat16ImageReader::Entry e{};
    EXPECT_FALSE(reader.find("TOOLS", e));
    EXPECT_EQ(reader.fatEntry(clus), 0);
    EXPECT_EQ(reader.allocatedClusters(), before);
    EXPECT_TRUE(reader.find("GAMES", e)) << "another drawer went with it";
}

TEST_F(DosDrawerTest, DropDrawerFreesTheSecondClusterOfAGrownDrawer) {
    const int before = allocated();
    ASSERT_EQ(newDrawer("TOOLS"), kDone);
    const uint16_t first = firstCluster("TOOLS");

    // 14 files fill the first cluster beside "." and ".."; the 15th grows the drawer.
    ASSERT_FALSE(chdir("TOOLS"));
    for (int i = 0; i < 15; ++i)
        ASSERT_TRUE(fsWriteFile("F" + std::to_string(i), {'x'}));
    const uint16_t second = Fat16ImageReader(readImageFile()).fatEntry(first);
    ASSERT_GE(second, 2);
    ASSERT_LT(second, 0xFFF8) << "the drawer did not grow";
    for (int i = 0; i < 15; ++i) ASSERT_TRUE(fsDelete("F" + std::to_string(i)));
    ASSERT_FALSE(chdir(""));
    ASSERT_EQ(allocated(), before + 2) << "an emptied drawer keeps both its clusters";

    EXPECT_EQ(dropDrawer("TOOLS"), kDone);
    const Fat16ImageReader reader(readImageFile());
    Fat16ImageReader::Entry e{};
    EXPECT_FALSE(reader.find("TOOLS", e));
    EXPECT_EQ(reader.fatEntry(first), 0);
    EXPECT_EQ(reader.fatEntry(second), 0);
    EXPECT_EQ(reader.allocatedClusters(), before);
}

TEST_F(DosDrawerTest, DropDrawerRefusesADrawerHoldingAFile) {
    expectRefused(MFC_FS_DROPDRAWER, "GAMES", MFC_FS_E_NOTEMPTY);
}

TEST_F(DosDrawerTest, DropDrawerRefusesAMissingNameAndAFile) {
    expectRefused(MFC_FS_DROPDRAWER, "NOPE", MFC_FS_E_NOTFOUND);
    expectRefused(MFC_FS_DROPDRAWER, "ROOT.TXT", MFC_FS_E_NOTFOUND);
}

TEST_F(DosDrawerTest, DropDrawerRefusesInsideADrawer) {
    ASSERT_EQ(newDrawer("TOOLS"), kDone);           // empty, so only the open drawer refuses it
    ASSERT_FALSE(chdir("GAMES"));
    expectRefused(MFC_FS_DROPDRAWER, "TOOLS", MFC_FS_E_NOTROOT);
}

TEST_F(DosDrawerTest, NeitherEntryPrintsOrMovesTheCurrentDrawer) {
    const auto before = screen();
    auto expectQuiet = [&](uint16_t entry, const std::string &name, int code) {
        SCOPED_TRACE("name \"" + name + "\"");
        const uint16_t clus = cwdClus();
        const auto cwd = cwdBytes();
        EXPECT_EQ(callNamed(entry, name), code);
        EXPECT_EQ(cwdClus(), clus);
        EXPECT_EQ(cwdBytes(), cwd);
        EXPECT_EQ(screen(), before);
    };
    expectQuiet(MFC_FS_NEWDRAWER, "TOOLS", kDone);
    expectQuiet(MFC_FS_NEWDRAWER, "TOOLS", MFC_FS_E_EXISTS);
    expectQuiet(MFC_FS_NEWDRAWER, "", MFC_FS_E_NAME);
    expectQuiet(MFC_FS_DROPDRAWER, "GAMES", MFC_FS_E_NOTEMPTY);
    expectQuiet(MFC_FS_DROPDRAWER, "NOPE", MFC_FS_E_NOTFOUND);

    ASSERT_FALSE(chdir("GAMES"));
    expectQuiet(MFC_FS_NEWDRAWER, "MORE", MFC_FS_E_NOTROOT);
    expectQuiet(MFC_FS_DROPDRAWER, "TOOLS", MFC_FS_E_NOTROOT);
    ASSERT_FALSE(chdir(""));

    expectQuiet(MFC_FS_DROPDRAWER, "TOOLS", kDone);

    // A write that fails is a refusal too.
    writeImageWithClusters({{"BIG.DAT", pattern(4 * 512, 0x31)}}, 4);
    mem_->write(0x0300, 0);                         // DOS_MOUNTED: a different volume
    expectQuiet(MFC_FS_NEWDRAWER, "TOOLS", MFC_FS_E_WRITE);
}

/* Only the write of the deleted mark fails here. The call is stepped until the
 * drawer's cluster is free on the disk and the block device is pointed at the root
 * directory again, which is the mark; the image is then moved out of reach, so that
 * write -- and nothing before it -- reports an error. */
TEST_F(DosDrawerTest, DropDrawerReportsAFailedDeletedMark) {
    ASSERT_EQ(newDrawer("TOOLS"), kDone);
    const uint16_t clus = firstCluster("TOOLS");
    const size_t root_lba = ImageLayout(readImageFile()).root_lba;

    const std::string name = "TOOLS";
    for (size_t i = 0; i < name.size(); ++i)
        mem_->write(kNameAddr + i, static_cast<uint8_t>(name[i]));
    mem_->write(kNameAddr + name.size(), 0);
    cpu_->reg.SP = 0xFF;
    cpu_->pushByte(0xFF);
    cpu_->pushByte(0xFF);
    cpu_->reg.PC = MFC_FS_DROPDRAWER;
    cpu_->reg.A = kNameAddr & 0xFF;
    cpu_->reg.X = kNameAddr >> 8;

    bool cut = false, was_at_root = false, returned = false;
    for (int i = 0; i < 2000000 && !returned; ++i) {
        ASSERT_TRUE(cpu_->executeSingleInstruction());
        const uint16_t pc = cpu_->reg.PC;
        returned = pc < Memory::kDosRomStart || pc > Memory::kDosRomEnd;
        const size_t lba = mem_->read(0xFE24) | (mem_->read(0xFE25) << 8);  // BLK_LBA
        const bool at_root = lba == root_lba;
        if (!cut && at_root && !was_at_root &&
            Fat16ImageReader(readImageFile()).fatEntry(clus) == 0) {
            computer.getBlockDevice()->setImagePath(image_path_ + ".gone/disk.img");
            cut = true;
        }
        was_at_root = at_root;
    }
    ASSERT_TRUE(returned);
    ASSERT_TRUE(cut) << "the call never came back to the root to mark the entry";

    // The image as the failed write left it: the entry is still there.
    Fat16ImageReader::Entry e{};
    EXPECT_TRUE(Fat16ImageReader(readImageFile()).find("TOOLS", e));
    EXPECT_TRUE(cpu_->getFlag(CPU6502::kCarry)) << "a failed mark was reported as done";
    EXPECT_EQ(cpu_->reg.A, MFC_FS_E_WRITE);
}

/* Make a drawer, use it, empty it and drop it on the two-FAT, host-sized volume a
 * host tool would format; the host's own checker must find nothing to say. */
TEST_F(DosDrawerTest, TheDiskStaysHostCleanAfterMakingAndDroppingADrawer) {
    const auto img = Fat16ImageBuilder::build({{"KEEP.TXT", pattern(700, 0x12)}},
                                              Fat16ImageBuilder::kHostFat16Clusters,
                                              /*numFats=*/2);
    {
        std::ofstream f(image_path_, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(img.data()),
                static_cast<std::streamsize>(img.size()));
    }
    const int before = allocated();
    ASSERT_EQ(newDrawer("TOOLS"), kDone);
    ASSERT_FALSE(chdir("TOOLS"));
    ASSERT_TRUE(fsWriteFile("T.DAT", pattern(1500, 0x21)));
    ASSERT_TRUE(fsDelete("T.DAT"));
    ASSERT_FALSE(chdir(""));
    ASSERT_EQ(dropDrawer("TOOLS"), kDone);

    const auto out = readImageFile();
    const ImageLayout at(out);
    ASSERT_EQ(at.num_fats, 2u);
    const auto fat1 = out.begin() + at.fat_lba * 512;
    const auto bytes = at.fat_sectors * 512;
    EXPECT_TRUE(std::equal(fat1, fat1 + bytes, fat1 + bytes)) << "the two FATs disagree";
    EXPECT_EQ(allocated(), before);

#if !defined(MFC_FSCK_FAT) || defined(_WIN32)
    GTEST_SKIP() << "fsck.fat not found - install dosfstools";
#else
    // The same findings verifyImageHostClean (test_monitor_integration.cpp) rejects.
    const std::string cmd = std::string(MFC_FSCK_FAT) + " -n \"" + image_path_ + "\" 2>&1";
    FILE *pipe = popen(cmd.c_str(), "r");
    ASSERT_NE(pipe, nullptr);
    std::string report;
    char buf[256];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) report += buf;
    EXPECT_EQ(pclose(pipe), 0) << report;
    for (const char *p : {"clearing", "Auto-removing", "auto-removing", "differ", "Corrupt",
                          "corrupt", "Invalid", "invalid", "Unexpected"})
        EXPECT_EQ(report.find(p), std::string::npos) << report;
#endif
}

// FS_RENAME's second argument is part of the ABI mfc.inc gives a program.
static_assert(MFC_DOS_PTR2 == 0x3E, "mfc.inc must name DOS_PTR2 at $3E");

} // namespace
