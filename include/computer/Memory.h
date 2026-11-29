/**
 * @file Memory.h
 * @brief 64KB System Memory with Memory-Mapped I/O
 * @author 6502 Kernel Project
 */

#ifndef MEMORY_H
#define MEMORY_H

#include <vector>
#include <cstdint>

namespace Computer
{
    class VIC;
    class PIA;
    class BlockDevice;
    class ACIA;
    class SID;
    class RTC;
    class PowerSwitch;
    class TimingCircuit;
    class Mouse;

    /**
     * @class Memory
     * @brief 64KB system memory with memory-mapped I/O support
     *
     * This class implements the complete memory system for the 6502 computer,
     * providing 64KB of addressable memory space with memory-mapped I/O
     * integration for video chip (VIC) and peripheral interface (PIA).
     *
     * Memory Layout:
     * - $0000-$03FF: System RAM (1KB) - Zero page, stack, and system variables
     * - $0400-$07FF: Screen memory (1KB) - Character display data
     * - $0800-$87FF: User RAM (32KB) - Available for programs / module working RAM
     * - $8800-$AFFF: DOS ROM (10KB) - always-mapped FAT16 filesystem / DOS shell
     * - $B000-$EFFF: Module window (16KB) - bank 0 = RAM, banks 1..255 = ROM modules
     * - $F000-$FFFF: ROM area (4KB) - Kernel BIOS (I/O page at $FE00, bank reg $FE23,
     *                block-device registers $FE24-$FE28)
     *
     * @see VIC, PIA, CPU6502
     */
    class Memory
    {
    public:
        /// DOS ROM ($8800-$AFFF, 10KB). Always-mapped, read-only ROM holding the
        /// resident FAT16 filesystem and the DOS shell. Unlike the module window it
        /// is never banked. When no image is installed the region falls through to
        /// RAM, preserving the pre-DOS memory map.
        ///
        /// The base moved down from $9000 to $8800 to give the DOS 2 KB of room --
        /// it had 145 bytes left below the $AF00 ABI table while the kernel sat on
        /// 3.7 KB spare. User RAM pays for it, dropping to $0800-$87FF (32 KB). The
        /// $AF00 ABI table did NOT move, so no caller of the DOS changed.
        static constexpr uint16_t kDosRomStart = 0x8800;
        static constexpr uint16_t kDosRomEnd = 0xAFFF;
        static constexpr size_t kDosRomSize = 0x2800; // 10 KB

        /// Bankable module window ($B000-$EFFF, 16KB). Backed by RAM when the
        /// selected bank is 0, or by a read-only module ROM for banks 1..255.
        static constexpr uint16_t kModuleWindowStart = 0xB000;
        static constexpr uint16_t kModuleWindowEnd = 0xEFFF;
        static constexpr size_t kModuleWindowSize = 0x4000; // 16 KB

        /// Kernel ROM ($F000-$FFFF, 4KB): the BIOS -- screen, keyboard, hex and
        /// decimal conversion, the pager, IRQ/NMI, sound, bank launching -- plus the
        /// $FF00 ABI jump table and the $FFFA vectors. The I/O page is carved out of
        /// it at $FE00-$FE60. The monitor is no longer here; it is module bank 4.
        static constexpr uint16_t kKernelRomStart = 0xF000;

        /// MODULE_BANK select register. Write n to map bank n into the window;
        /// read returns the current bank. Lives in the always-mapped I/O page.
        static constexpr uint16_t kModuleBankRegister = 0xFE23;

        /// Number of selectable banks (one byte of bank index: 0..255).
        static constexpr int kBankCount = 256;

        /**
         * @brief Construct a new Memory system
         * @param video_chip Pointer to VIC chip for memory-mapped video I/O
         * @param pia Pointer to PIA for memory-mapped peripheral I/O
         */
        explicit Memory(VIC *video_chip = nullptr, PIA *pia = nullptr);

        /**
         * @brief Read a byte from memory
         * @param address 16-bit memory address to read from
         * @return uint8_t Value at the specified memory address
         * @note Automatically handles memory-mapped I/O for VIC and PIA regions
         */
        [[nodiscard]] uint8_t read(uint16_t address) const;

        /**
         * @brief Write a byte to memory
         * @param address 16-bit memory address to write to
         * @param value 8-bit value to write
         * @note Automatically handles memory-mapped I/O for VIC and PIA regions
         */
        void write(uint16_t address, uint8_t value);

        /**
         * @brief Read a 16-bit word from memory (little-endian)
         * @param address Starting address to read from
         * @return uint16_t 16-bit value read in little-endian format
         * @note Reads low byte first, then high byte (6502 convention)
         */
        [[nodiscard]] uint16_t readWord(uint16_t address) const;

        /**
         * @brief Write a 16-bit word to memory (little-endian)
         * @param address Starting address to write to
         * @param value 16-bit value to write in little-endian format
         * @note Writes low byte first, then high byte (6502 convention)
         */
        void writeWord(uint16_t address, uint16_t value);

        /**
         * @brief Load a program or ROM data into memory
         * @param program Vector containing the program data to load
         * @param start_address Memory address where the program should be loaded
         * @note Used to load kernel ROM segments and user programs
         */
        void loadProgram(const std::vector<uint8_t> &program, uint16_t start_address);

        /**
         * @brief Make the kernel ROM region ($E000-$FFFF) ignore writes
         * @param protect true once a kernel ROM image has been installed
         * @note Off by default so a bare Memory (used by CPU unit tests, which poke
         *       the $FFFE vector directly) stays fully writable. Computer6502 turns
         *       it on after loading the ROM segments, matching the real board where
         *       ROM at $E000 simply ignores stores -- without it, `F:E000-FFFF,00`
         *       from the monitor zeroes the running kernel and its reset vectors.
         */
        void setRomWriteProtect(bool protect) { rom_write_protect_ = protect; }

        /**
         * @brief Set or update the video chip for memory-mapped I/O
         * @param video_chip Pointer to VIC chip instance
         */
        void setVideoChip(VIC *video_chip);

        /**
         * @brief Set or update the PIA for memory-mapped I/O
         * @param pia Pointer to PIA instance
         */
        void setPia(PIA *pia);

        /**
         * @brief Set or update the block device for memory-mapped I/O
         * @param block_device Pointer to BlockDevice instance ($FE24-$FE28)
         */
        void setBlockDevice(BlockDevice *block_device);

        /**
         * @brief Set or update the ACIA (serial UART) for memory-mapped I/O
         * @param acia Pointer to ACIA instance ($FE29-$FE2C)
         */
        void setAcia(ACIA *acia);

        /**
         * @brief Set or update the SID sound chip for memory-mapped I/O
         * @param sid Pointer to SID instance ($FE38-$FE54)
         */
        void setSid(SID *sid);

        /**
         * @brief Set or update the RTC for memory-mapped I/O
         * @param rtc Pointer to RTC instance ($FE55-$FE60)
         */
        void setRtc(RTC *rtc);

        /**
         * @brief Attach the soft power switch.
         * @param power PowerSwitch to route $FE61 to
         */
        void setPowerSwitch(PowerSwitch *power);

        /**
         * @brief Attach the clock's speed latch.
         * @param timing TimingCircuit to route CPU_SPEED ($FED4) to
         */
        void setTimingCircuit(TimingCircuit *timing);

        /**
         * @brief Attach the mouse.
         * @param mouse Mouse to route $FED5-$FEDB to
         */
        void setMouse(Mouse *mouse);

        /**
         * @brief Install the always-mapped DOS ROM image ($8800-$AFFF)
         * @param image DOS ROM image; truncated/zero-padded to kDosRomSize (10KB)
         * @note Once installed the region is read-only (writes ignored). Passing
         *       an empty image leaves the region as RAM (the pre-DOS default).
         */
        void loadDosRom(const std::vector<uint8_t> &image);

        /**
         * @brief Whether a DOS ROM image has been installed
         */
        [[nodiscard]] bool isDosRomLoaded() const;

        /**
         * @brief Install a module ROM image into a bank (host bank table)
         * @param bank Bank index 1..255 (bank 0 is RAM and cannot be loaded)
         * @param image Module ROM image; truncated/zero-padded to 12KB
         * @note Pre-loaded once at startup; bank switching is just a pointer change.
         */
        void loadBank(uint8_t bank, const std::vector<uint8_t> &image);

        /**
         * @brief Map a bank into the module window (same effect as writing MODULE_BANK)
         * @param bank 0 = RAM, 1..255 = ROM module
         */
        void selectBank(uint8_t bank);

        /**
         * @brief Get the currently mapped bank
         * @return uint8_t Current bank (0 = RAM)
         */
        [[nodiscard]] uint8_t currentBank() const;

        /**
         * @brief Whether a ROM image has been installed for a bank
         * @param bank Bank index (bank 0 is RAM, always returns false)
         */
        [[nodiscard]] bool isBankLoaded(uint8_t bank) const;

    private:
        std::vector<uint8_t> ram_;    ///< 64KB system RAM storage
        VIC *video_chip_;             ///< Pointer to VIC for memory-mapped video I/O
        PIA *pia_;                    ///< Pointer to PIA for memory-mapped peripheral I/O
        BlockDevice *block_device_ = nullptr; ///< Block device ($FE24-$FE28), or null
        ACIA *acia_ = nullptr;                ///< Serial ACIA ($FE29-$FE2C), or null
        SID *sid_ = nullptr;                  ///< SID sound chip ($FE38-$FE54), or null
        RTC *rtc_ = nullptr;                  ///< real-time clock ($FE55-$FE60), or null
        PowerSwitch *power_ = nullptr;        ///< soft power switch ($FE61), or null
        TimingCircuit *timing_ = nullptr;     ///< the clock's speed latch ($FED4), or null
        Mouse *mouse_ = nullptr;              ///< the mouse ($FED5-$FEDB), or null

        /// Module ROM images, indexed by bank (1..255). Each entry is either
        /// empty (no module installed) or exactly kModuleWindowSize bytes.
        std::vector<std::vector<uint8_t>> bank_rom_;
        uint8_t current_bank_ = 0;    ///< Bank mapped into $B000-$DFFF (0 = RAM)

        /// Always-mapped DOS ROM image ($9000-$AFFF). Empty = not installed
        /// (region behaves as RAM); otherwise exactly kDosRomSize bytes.
        std::vector<uint8_t> dos_rom_;

        /// True once a kernel ROM is installed: writes to $E000-$FFFF are ignored.
        bool rom_write_protect_ = false;
    };
} // namespace Computer

#endif // MEMORY_H
