/**
 * @file Computer6502.cpp
 * @brief Machine assembly: owns the CPU, memory and every peripheral.
 */

#include "Computer6502.h"
#include "MapFileParser.h"
#include <vector>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <cstdio>
#include <string>

#ifdef QT_GUI
#include <QMessageBox>
#include <QApplication>
#endif

// Four-digit hex for the ROM-layout diagnostics below.
static std::string toHex4(size_t v)
{
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%04X", static_cast<unsigned>(v));
    return buf;
}

namespace Computer
{
    Computer6502::Computer6502() : memory(&video_chip, &pia), cpu(memory), reset_circuit(cpu)
    {
        // Let the PIA acknowledge (deassert) the CPU IRQ line when the timer
        // interrupt is serviced.
        pia.setCpu(&cpu);

        // Route the block-device registers ($FE24-$FE28) through memory. The
        // image is created on first write, so a missing disk.img is harmless.
        memory.setBlockDevice(&block_device);

        // Route the ACIA (serial) registers ($FE29-$FE2C) through memory.
        memory.setAcia(&acia);

        // Route the SID sound-chip registers ($FE38-$FE54) through memory.
        memory.setSid(&sid);

        // Route the RTC registers ($FE55-$FE60) through memory.
        memory.setRtc(&rtc);
        memory.setPowerSwitch(&power);

        // CPU_SPEED ($FED4): the slow switch re-derives the whole machine's timing.
        memory.setTimingCircuit(&timing_circuit);
        timing_circuit.setFullHz(kDefaultClockHz);
        timing_circuit.setOnChange([this](uint32_t hz) { setClockHz(hz); });

        // MOUSE_* ($FED5-$FEDB): the host pointer, absolute, in nominal pixels.
        memory.setMouse(&mouse);

        // The VIC's raster runs on machine time: the CPU's cycle count, and a frame's
        // worth of it -- the jiffy interval, since the frame boundary IS the jiffy.
        video_chip.setClock([this] { return cpu.getCycles(); }, clock_hz_ / kJiffyHz);
        // The VIC raises and drops its share of the IRQ line itself, when it changes.
        video_chip.setIrqLine([this](bool asserted) {
            cpu.setIrqSource(CPU6502::kIrqRaster, asserted);
        });
        // The SID runs on machine time too, caught up on each register write and at
        // the end of each run of instructions -- see SID::clock.
        sid.setClockHz(clock_hz_);
        sid.setClock([this] { return cpu.getCycles(); });
    }

    void Computer6502::showFatalError(const std::string& message)
    {
#ifdef QT_GUI
        QMessageBox::critical(nullptr, "6502 Computer System - Fatal Error",
                              QString::fromStdString(message));
#else
        fprintf(stderr, "FATAL ERROR: %s\n", message.c_str());
#endif
        fprintf(stderr, "FATAL ERROR: %s\n", message.c_str());
        fflush(stderr);
        std::exit(1);
    }

    void Computer6502::power_on()
    {
        // Plugging it back in: whatever the last run did to the power switch, this
        // one starts with the machine on.
        power.powerOn();

        // The kernel ROM file.
        std::vector<uint8_t> kernel_rom;

        // Set path for ROM file.
        const std::string rom_path = "../kernel/kernel.rom";

        // Try to open it.
        std::ifstream rom_file(rom_path, std::ios::binary | std::ios::ate);

        // Check to see if we found the file.
        if (!rom_file.is_open())
        {
            // Show error.
            showFatalError("Could not open kernel.rom file at expected location: " + rom_path);
        }

        // Get file size.
        std::streamsize size = rom_file.tellg();

        // Go back to beginning of file.
        rom_file.seekg(0, std::ios::beg);

        // Allocate vector space.
        kernel_rom.resize(size);

        // Read the file.
        if (!rom_file.read(reinterpret_cast<char *>(kernel_rom.data()), size))
        {
            // If read failed, inform user.
            showFatalError("Failed to read kernel.rom file.");
        }

        // Close file stream.
        rom_file.close();

        // Parser for map file.
        MapFileParser parser;

        // Set path for map file.
        const std::string map_path = "../kernel/kernel.map";

        // Try to open it
        std::ifstream map_file(map_path);

        // Check to see if it was found.
        if (!map_file.is_open())
        {
            // Show error.
            showFatalError("Could not find kernel.map file at expected location: " + map_path);
        }

        // Close the file.
        map_file.close();

        // Parse the map file segments.
        auto segments = parser.parseMapFile(map_path);

        // Check to see if any were created.
        if (segments.empty())
        {
            showFatalError("Could not parse kernel.map file.");
        }

        // Create segments.
        SegmentInfo *codeSegment = parser.findSegment(segments, "CODE");
        SegmentInfo *jumpsSegment = parser.findSegment(segments, "JUMPS");
        SegmentInfo *vecsSegment = parser.findSegment(segments, "VECS");

        // Check to see if any are missing.
        if (!codeSegment || !jumpsSegment || !vecsSegment)
        {
            // Show error.
            std::string missingSegments = "Missing required segments in kernel.map file:\n\n";
            if (!codeSegment) missingSegments += "• CODE segment (main kernel code)\n";
            if (!jumpsSegment) missingSegments += "• JUMPS segment (kernel API functions)\n";
            if (!vecsSegment) missingSegments += "• VECS segment (interrupt vectors)\n";

            showFatalError(missingSegments);
        }

        // The ROM image is the window contents laid out at their real addresses, so a
        // segment's file offset is its address minus the window base. That base comes
        // from the constant rather than a literal: it moved from $E000 (8 KB) to
        // $F000 (4 KB) when the monitor left the kernel, and the literal that used to
        // be here computed an offset past the end of the file. The out-of-range
        // iterators loaded nothing, the reset vector read $0000, and the machine sat
        // at $0000 with no diagnostic at all -- so the size is checked up front now.
        const size_t romBase = Memory::kKernelRomStart;
        const size_t romExpected = 0x10000u - romBase;
        if (kernel_rom.size() != romExpected)
        {
            showFatalError("kernel.rom is " + std::to_string(kernel_rom.size()) +
                           " bytes but the ROM window at $" + toHex4(romBase) +
                           "-$FFFF is " + std::to_string(romExpected) +
                           " bytes. The linker config and Memory::kKernelRomStart "
                           "disagree about where the kernel lives.");
        }

        size_t codeOffset = codeSegment->start - romBase;
        size_t jumpsOffset = jumpsSegment->start - romBase;
        size_t vecsOffset = vecsSegment->start - romBase;

        for (const auto &seg : {codeSegment, jumpsSegment, vecsSegment})
        {
            if (seg->start < romBase ||
                seg->start - romBase + seg->size > kernel_rom.size())
            {
                showFatalError("kernel.map places segment '" + seg->name + "' at $" +
                               toHex4(seg->start) + " (" + std::to_string(seg->size) +
                               " bytes), outside the ROM window at $" +
                               toHex4(romBase) + "-$FFFF.");
            }
        }

        // Load CODE segment.
        memory.loadProgram(
            std::vector<uint8_t>(kernel_rom.begin() + codeOffset,
                                 kernel_rom.begin() + codeOffset + codeSegment->size),
            codeSegment->start
        );

        // Load JUMPS segment.
        memory.loadProgram(
            std::vector<uint8_t>(kernel_rom.begin() + jumpsOffset,
                                 kernel_rom.begin() + jumpsOffset + jumpsSegment->size),
            jumpsSegment->start
        );

        // Load VECS segment.
        memory.loadProgram(
            std::vector<uint8_t>(kernel_rom.begin() + vecsOffset,
                                 kernel_rom.begin() + vecsOffset + vecsSegment->size),
            vecsSegment->start
        );

        // The kernel ROM is in place: from here on $E000-$FFFF ignores stores, as
        // it does on the real board. Without this a stray write (or `F:E000-FFFF,00`
        // from the monitor) overwrites the running kernel and the reset vectors.
        memory.setRomWriteProtect(true);

        // Module bank table: pre-load each module ROM into a switchable bank in
        // the $B000-$EFFF window (MODULE_BANK selects one). 1 = BASIC, 2 = GUI,
        // 3 = FORTH, 4 = MONITOR. A module launched by name (BASIC, FORTH, the
        // monitor) needs an entry here and one in the kernel's MODULE_DIR. The GUI
        // is not in MODULE_DIR: DESK.PRG on the disk maps bank 2 itself.
        auto installBank = [this](uint8_t bank, const std::string &path, const char *name)
        {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            if (!file.is_open())
            {
                std::cout << "Warning: " << name << " ROM not found at " << path
                          << " - bank " << static_cast<int>(bank) << " will be empty\n";
                return;
            }
            std::streamsize size = file.tellg();
            file.seekg(0, std::ios::beg);
            std::vector<uint8_t> image(size);
            if (file.read(reinterpret_cast<char *>(image.data()), size))
            {
                memory.loadBank(bank, image);
                std::cout << name << " ROM installed as module bank "
                          << static_cast<int>(bank) << " (" << size << " bytes)\n";
            }
        };

        installBank(1, "../kernel/basic.rom", "BASIC");
        // Bank 2 was the DEV TOOLS assembler (now part of the monitor, bank 4); it is
        // the GUI, which DESK.PRG maps and jumps into.
        installBank(2, "../kernel/gui.rom", "GUI");
        installBank(3, "../kernel/forth.rom", "FORTH");
        // Bank 4 is the monitor. It moved out of kernel ROM: as a disk program it
        // would load at $0800 and overwrite the very memory it exists to inspect,
        // whereas a bank costs no user RAM and is present even with no disk. The
        // kernel maps it on demand from K_MON_ENTRY ($FF1E) and on an NMI STOP.
        installBank(4, "../kernel/monitor.rom", "MONITOR");

        // Always-mapped DOS ROM at $8800-$AFFF (resident FAT16 filesystem / DOS
        // shell). If absent, the region stays RAM and the machine boots as before.
        {
            std::ifstream dos_file("../kernel/dos.rom", std::ios::binary | std::ios::ate);
            if (dos_file.is_open())
            {
                std::streamsize dos_size = dos_file.tellg();
                dos_file.seekg(0, std::ios::beg);
                std::vector<uint8_t> dos_image(dos_size);
                if (dos_file.read(reinterpret_cast<char *>(dos_image.data()), dos_size))
                {
                    memory.loadDosRom(dos_image);
                    std::cout << "DOS ROM installed at $8800-$AFFF (" << dos_size
                              << " bytes)\n";
                }
            }
            else
            {
                std::cout << "Warning: DOS ROM not found at ../kernel/dos.rom - "
                             "$8800-$AFFF will be RAM\n";
            }
        }

        // Power-on reset
        reset_circuit.powerOnReset();
        afterReset();
    }

    void Computer6502::runInstructions(const int count)
    {
        for (int i = 0; i < count; ++i)
        {
            if (!cpu.executeSingleInstruction())
            {
                // Execution stopped due to unknown instruction
                break;
            }

            // Process any pending file operations
            pia.processFileOperations();
            raster();
        }
        sid.clock(cpu.getCycles());             // the rest of this run's sound
    }

    /* After every instruction: one comparison. The raster interrupt is an event at a
     * cycle the VIC worked out in advance (VIC::nextRasterEvent), so the machine only
     * checks whether that cycle has come -- as VICE's alarms do -- and the VIC drives
     * its share of the IRQ line itself. The SID is not here at all: it catches up on
     * its own register writes and at the end of each run (see SID::clock). */
    void Computer6502::raster()
    {
        if (cpu.getCycles() >= video_chip.nextRasterEvent()) video_chip.pollRaster();
    }

    /* How many frame boundaries runCycles() crossed, for the host's repaint. Reading
     * it clears it: the caller wants "did anything change since I last painted", and a
     * stalled host that crossed four boundaries still only needs one repaint. */
    unsigned Computer6502::takeFramesElapsed()
    {
        const unsigned n = frames_elapsed_;
        frames_elapsed_ = 0;
        return n;
    }

    bool Computer6502::takeRepaintDue()
    {
        const bool presented = video_chip.takePresent();
        const unsigned frames = takeFramesElapsed();   // taken either way, to clear it
        return presented || (frames > 0 && !video_chip.presentDriven());
    }

    /* Run a slice of the machine's time, and generate the interval-timer IRQ from the
     * emulated clock rather than from a host timer ticking alongside it.
     *
     * That separation is what let the two disagree. The GUI used to run a fixed number
     * of INSTRUCTIONS per host millisecond and pulse the jiffy from its own 16ms
     * QTimer, so the CPU speed was whatever that loop bound happened to work out to and
     * the two drifted apart under load. Deriving the tick from cycles means a jiffy is
     * always clockHz/60 cycles of work, whatever the host is doing. */
    void Computer6502::runCycles(const uint64_t cycles)
    {
        const uint64_t cycles_per_jiffy = clock_hz_ / kJiffyHz;
        const uint64_t until = cpu.getCycles() + cycles;

        if (next_jiffy_ == 0)
        {
            next_jiffy_ = cpu.getCycles() + cycles_per_jiffy;
            video_chip.endFrame(cpu.getCycles());   // line 0 of the first frame is now
        }

        while (cpu.getCycles() < until)
        {
            if (!cpu.executeSingleInstruction())
            {
                break;
            }
            pia.processFileOperations();
            raster();

            if (cpu.getCycles() >= next_jiffy_)
            {
                const uint64_t boundary = next_jiffy_;
                next_jiffy_ += cycles_per_jiffy;
                pia.pulseTimerIrq();
                /* The frame boundary IS the jiffy boundary, ticked here so the two
                 * cannot drift. The guest sees it as $FECD changing; the host repaints
                 * on it. Separate register rather than "read the jiffy counter"
                 * because a PIA interval timer and a video signal are different
                 * things, and a raster split would want to move one without the
                 * other. */
                video_chip.endFrame(boundary);  // the raster restarts ON the boundary
                frames_elapsed_++;
            }
        }
        sid.clock(cpu.getCycles());             // the rest of this slice's sound
    }

    /* A reset loads the CPU's cycle count with 0, and two things are scheduled against
     * that count: the next jiffy, and the SID's catch-up point. Left alone, the jiffy
     * would not come round again until the new count reached the old one -- the timer
     * silent for as long as the machine had been running -- and the SID would compute
     * now - last as an unsigned wrap and try to render billions of samples, which
     * froze the machine on its first catch-up after any reset. */
    void Computer6502::afterReset()
    {
        next_jiffy_ = 0;            // runCycles re-arms it, and restarts the frame, from now
        sid.restartClock();
        timing_circuit.reset();     // a reset line clears the slow latch: full speed
        mouse.reset();              // and the guest's claim on the mouse
    }

    void Computer6502::reset()
    {
        reset_circuit.triggerReset();
        afterReset();
    }
}
