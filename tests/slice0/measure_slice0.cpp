/**
 * @file measure_slice0.cpp
 * @brief THROWAWAY harness for GUI slice 0 (bd_6502kern-1yr): times the pass-criteria
 *        operations of docs/gui_os_design.md, Question 7, on the emulated machine.
 *
 * The machine is stepped one instruction at a time with the same event rules as
 * Computer6502::runCycles (raster poll after every instruction; the jiffy IRQ and the
 * VIC frame boundary every clockHz / kJiffyHz cycles), so an elapsed time is the CPU's
 * own cycle counter at kDefaultClockHz with the nine-band split and the jiffy IRQ
 * running.  runCycles itself is not used because it also catches the SID up after
 * every call, and this steps one instruction at a time.
 *
 * Run from cmake-build-debug/bin (the machine finds ../kernel/kernel.rom there):
 *     ./slice0_measure
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "computer/CPU6502.h"
#include "computer/Computer6502.h"
#include "computer/Memory.h"
#include "computer/PIA.h"
#include "computer/VIC.h"

using Computer::Computer6502;
using Computer::CPU6502;
using Computer::VIC;

namespace
{
    constexpr uint64_t kClockHz = Computer6502::kDefaultClockHz;
    constexpr uint64_t kCyclesPerFrame = kClockHz / Computer6502::kJiffyHz;   // 66,666
    constexpr double kCyclesPerMs = kClockHz / 1000.0;
    constexpr int kRuns = 8;
    constexpr int kFramesPerRun = 600;

    // The blob's zero page and fixed buffers (tests/slice0/slice0.s).
    constexpr uint16_t ZP_SRC = 0x90, ZP_DST = 0x92, ZP_CX = 0x98, ZP_CY = 0x99,
                       ZP_CW = 0x9A, ZP_CH = 0x9B, ZP_TX = 0xA5;
    constexpr uint16_t GLYPHS = 0x1C00, CHARS = 0x1E00, CWIDTH = 0x1E40,
                       TABHI = 0x2000, TABLO = 0x2800, MENUBUF = 0x3000, DLGBUF = 0x4000,
                       SAVEBUF = 0x5900, DESKBUF = 0x7200;
    // The kernel's own state (src/kernel/kernel_vars.inc).
    constexpr uint16_t SOUND_ENABLE = 0x29, BEEP_TIMER = 0x2A, CHIME_ON = 0x02E0,
                       CHIME_IDX = 0x02E1, CHIME_WAIT = 0x02E2;

    std::map<std::string, uint16_t> readLabels(const char *path)
    {
        std::map<std::string, uint16_t> out;
        std::ifstream f(path);
        if (!f.good()) { std::fprintf(stderr, "cannot open %s\n", path); std::exit(2); }
        std::string kind, addr, name;
        while (f >> kind >> addr >> name)
            if (kind == "al" && name.size() > 1)
                out[name.substr(1)] = static_cast<uint16_t>(std::stoul(addr, nullptr, 16));
        return out;
    }

    uint16_t rowBase(int row) { return static_cast<uint16_t>((row / 3) * 4096 + (row % 3) * 1280); }

    struct Stats
    {
        std::vector<uint64_t> v;
        void add(uint64_t x) { v.push_back(x); }
        uint64_t lo() const { return *std::min_element(v.begin(), v.end()); }
        uint64_t hi() const { return *std::max_element(v.begin(), v.end()); }
    };

    // Deterministic pseudo-random bytes, so a run is reproducible.
    struct Rng
    {
        uint32_t s = 12345;
        uint8_t next() { s = s * 1664525u + 1013904223u; return static_cast<uint8_t>(s >> 24); }
    };

    struct LateStats
    {
        long frames = 0, switches = 0, late = 0, wrong = 0, badFrames = 0;
        int maxLate = 0;
    };

    class Rig
    {
    public:
        Computer6502 c;
        CPU6502 *cpu = nullptr;
        Computer::Memory *mem = nullptr;
        Computer::PIA *pia = nullptr;
        VIC *vic = nullptr;
        std::map<std::string, uint16_t> L, K;
        uint16_t idle = 0, aEntry = 0, aTimerExtra = 0, aDone = 0, aBand = 0;
        uint64_t nextJiffy = 0;
        long frames = 0;
        std::vector<uint8_t> font;          // host copy of font sets 0..9 (what the harness wrote)

        // band IRQ accounting
        bool statsOn = false;
        bool inIrq = false, epRaster = false, epCounted = false;
        uint64_t epTotal = 0, epTimer = 0;
        uint64_t bandCycles = 0, bandCount = 0, timerOnlyCycles = 0, timerOnlyCount = 0,
                 coincident = 0, jiffyBase = 0;
        std::vector<uint64_t> bandEpisodes;   // cost of each raster-only episode
        uint64_t irqCyclesAll = 0;

        // late-switch accounting
        LateStats late;                      // every frame while statsOn
        std::function<void()> frameHook;

        explicit Rig(int phaseIndex)
        {
            c.power_on();
            cpu = c.getCpu();
            mem = c.getMemory();
            pia = c.getPia();
            vic = c.getVideoChip();
            L = readLabels("../kernel/slice0.lbl");
            K = readLabels("../kernel/slice0_kernel.lbl");
            idle = L.at("idle");
            aEntry = K.at("IRQ_HANDLER");
            aTimerExtra = static_cast<uint16_t>(K.at("IRQ_TIMER") + 5);   // past LDA abs / BPL: the STA ack
            aDone = K.at("IRQ_HANDLER_DONE");                             // PLA; the RTI follows
            aBand = L.at("band_irq");

            std::ifstream f("../kernel/slice0.bin", std::ios::binary);
            std::vector<uint8_t> blob((std::istreambuf_iterator<char>(f)),
                                      std::istreambuf_iterator<char>());
            for (size_t i = 0; i < blob.size(); ++i)
                mem->write(static_cast<uint16_t>(0x0800 + i), blob[i]);

            loadData();

            cpu->reg.SP = 0xFF;
            cpu->reg.PC = idle;
            cpu->setFlag(CPU6502::kInterrupt, false);
            mem->write(SOUND_ENABLE, 1);

            vic->endFrame(cpu->getCycles());
            nextJiffy = cpu->getCycles() + kCyclesPerFrame;

            call(L.at("band_init"));
            runFrames(3);
            runUntil(cpu->getCycles() + static_cast<uint64_t>(phaseIndex) * (kCyclesPerFrame / kRuns) + 777);
        }

        // ---- the machine -----------------------------------------------------
        void tick()
        {
            const uint16_t pc0 = cpu->reg.PC;
            const uint64_t c0 = cpu->getCycles();
            cpu->executeSingleInstruction();
            const uint64_t dc = cpu->getCycles() - c0;
            account(pc0, dc);
            if (cpu->getCycles() >= vic->nextRasterEvent()) vic->pollRaster();
            if (cpu->getCycles() >= nextJiffy)
            {
                const uint64_t boundary = nextJiffy;
                nextJiffy += kCyclesPerFrame;
                pia->pulseTimerIrq();
                vic->endFrame(boundary);
                ++frames;
                onFrame();
            }
        }

        void account(uint16_t pc0, uint64_t dc)
        {
            const uint16_t irqEntry = aEntry, timerExtra = aTimerExtra, done = aDone, bandIrq = aBand;
            if (!inIrq)
            {
                if (dc == 7 && cpu->reg.PC == irqEntry)
                {
                    inIrq = true; epTotal = 7; epTimer = 0; epRaster = false; epCounted = statsOn;
                }
                return;
            }
            epTotal += dc;
            if (pc0 == bandIrq) epRaster = true;
            if (pc0 >= timerExtra && pc0 < done) epTimer += dc;
            if (pc0 == done + 1)            // the RTI
            {
                inIrq = false;
                if (epCounted)
                {
                    irqCyclesAll += epTotal;
                    if (epRaster)
                    {
                        bandCycles += epTotal - epTimer;
                        ++bandCount;
                        if (epTimer) ++coincident; else bandEpisodes.push_back(epTotal);
                    }
                    else { timerOnlyCycles += epTotal; ++timerOnlyCount; }
                }
            }
        }

        void onFrame()
        {
            if (statsOn)
            {
                const auto &b = vic->frameBands();
                ++late.frames;
                if (b.size() != 9) ++late.badFrames;
                for (size_t k = 1; k < b.size() && k <= 8; ++k)
                {
                    ++late.switches;
                    if (b[k].state.font_set != k) { ++late.wrong; continue; }
                    const int lines = static_cast<int>(b[k].line) - static_cast<int>(48 * k);
                    if (lines > 0) { ++late.late; late.maxLate = std::max(late.maxLate, lines); }
                }
            }
            if (frameHook) frameHook();
        }

        void runUntil(uint64_t target)
        {
            while (cpu->getCycles() < target || cpu->reg.PC != idle) tick();
        }
        void runFrames(long n)
        {
            const long goal = frames + n;
            while (frames < goal || cpu->reg.PC != idle) tick();
        }

        // JSR addr from the idle loop: elapsed cycles from the routine's first
        // instruction to its RTS.  An interrupt taken first is part of the time.
        uint64_t call(uint16_t addr, bool maskIrq = false)
        {
            const uint16_t ret = static_cast<uint16_t>(idle - 1);
            cpu->pushByte(static_cast<uint8_t>(ret >> 8));
            cpu->pushByte(static_cast<uint8_t>(ret & 0xFF));
            if (maskIrq) cpu->setFlag(CPU6502::kInterrupt, true);
            cpu->reg.PC = addr;
            const uint64_t t0 = cpu->getCycles();
            do tick(); while (cpu->reg.PC != idle);
            const uint64_t t1 = cpu->getCycles();
            if (maskIrq) cpu->setFlag(CPU6502::kInterrupt, false);
            return t1 - t0;
        }

        // ---- memory helpers --------------------------------------------------
        void poke16(uint16_t a, uint16_t v)
        {
            mem->write(a, static_cast<uint8_t>(v & 0xFF));
            mem->write(static_cast<uint16_t>(a + 1), static_cast<uint8_t>(v >> 8));
        }
        void region(int x, int y, int w, int h)
        {
            mem->write(ZP_CX, static_cast<uint8_t>(x)); mem->write(ZP_CY, static_cast<uint8_t>(y));
            mem->write(ZP_CW, static_cast<uint8_t>(w)); mem->write(ZP_CH, static_cast<uint8_t>(h));
        }
        void fillRam(uint16_t at, size_t n, Rng &r)
        {
            for (size_t i = 0; i < n; ++i) mem->write(static_cast<uint16_t>(at + i), r.next());
        }
        uint8_t fontAt(uint32_t index)
        {
            vic->write(VIC::kRegFontLo, static_cast<uint8_t>(index & 0xFF));
            vic->write(VIC::kRegFontHi, static_cast<uint8_t>(index >> 8));
            return vic->read(VIC::kRegFontData);
        }
        bool fontMatchesModel(const char *what)
        {
            vic->write(VIC::kRegFontLo, 0);
            vic->write(VIC::kRegFontHi, 0);
            for (size_t i = 0; i < font.size(); ++i)
                if (vic->read(VIC::kRegFontData) != font[i])
                {
                    std::fprintf(stderr, "VERIFY FAILED (%s): font byte %zu\n", what, i);
                    std::exit(3);
                }
            return true;
        }
        // The model of draw_region: a tile-ordered buffer written into the font.
        void modelRegion(int x, int y, int w, int h, const std::vector<uint8_t> &buf)
        {
            size_t p = 0;
            for (int r = y; r < y + h; ++r)
                for (int i = 0; i < w * 16; ++i)
                    font[static_cast<size_t>(rowBase(r)) + static_cast<size_t>(x) * 16 + static_cast<size_t>(i)] = buf[p++];
        }
        std::vector<uint8_t> modelRead(int x, int y, int w, int h)
        {
            std::vector<uint8_t> out;
            for (int r = y; r < y + h; ++r)
                for (int i = 0; i < w * 16; ++i)
                    out.push_back(font[static_cast<size_t>(rowBase(r)) + static_cast<size_t>(x) * 16 + static_cast<size_t>(i)]);
            return out;
        }
        std::vector<uint8_t> ramRead(uint16_t at, size_t n)
        {
            std::vector<uint8_t> out(n);
            for (size_t i = 0; i < n; ++i) out[i] = mem->read(static_cast<uint16_t>(at + i));
            return out;
        }

        // text data, kept for the host model
        std::vector<uint8_t> glyph;     // 32 x 16
        uint8_t width[32]{};
        uint8_t chars[40]{};

        void loadData()
        {
            Rng r;
            // font sets 0..9 start as noise, so a save/restore has something to lose
            font.assign(10 * 4096, 0);
            for (auto &b : font) b = r.next();
            vic->write(VIC::kRegFontLo, 0);
            vic->write(VIC::kRegFontHi, 0);
            for (uint8_t b : font) vic->write(VIC::kRegFontData, b);

            for (int s = 0; s < 8; ++s)
                for (int v = 0; v < 256; ++v)
                {
                    mem->write(static_cast<uint16_t>(TABHI + s * 256 + v), static_cast<uint8_t>(v >> s));
                    mem->write(static_cast<uint16_t>(TABLO + s * 256 + v), static_cast<uint8_t>((v << (8 - s)) & 0xFF));
                }
            glyph.assign(32 * 16, 0);
            for (int g = 0; g < 32; ++g)
            {
                width[g] = static_cast<uint8_t>(3 + (g * 5) % 6);          // 3..8 pixels
                const uint8_t m = static_cast<uint8_t>((0xFF << (8 - width[g])) & 0xFF);
                for (int row = 0; row < 16; ++row)
                    glyph[static_cast<size_t>(g * 16 + row)] = static_cast<uint8_t>(r.next() & m);
                mem->write(static_cast<uint16_t>(CWIDTH + g), width[g]);
            }
            for (size_t i = 0; i < glyph.size(); ++i) mem->write(static_cast<uint16_t>(GLYPHS + i), glyph[i]);
            for (int i = 0; i < 40; ++i)
            {
                chars[i] = static_cast<uint8_t>((i * 7 + 3) % 32);
                mem->write(static_cast<uint16_t>(CHARS + i), chars[i]);
            }
            fillRam(MENUBUF, 2240, r);
            fillRam(DLGBUF, 6400, r);
            fillRam(DESKBUF, 3840, r);
        }
    };

    // ---- the measurements --------------------------------------------------
    struct Result { Stats cycles; };

    double ms(uint64_t cycles) { return static_cast<double>(cycles) / kCyclesPerMs; }
    double fr(uint64_t cycles) { return static_cast<double>(cycles) / static_cast<double>(kCyclesPerFrame); }

    void report(const char *name, const Stats &s)
    {
        std::printf("%-34s min %8llu cyc %8.2f ms %6.2f fr | max %8llu cyc %8.2f ms %6.2f fr\n", name,
                    (unsigned long long)s.lo(), ms(s.lo()), fr(s.lo()),
                    (unsigned long long)s.hi(), ms(s.hi()), fr(s.hi()));
    }

    void drawingOps()
    {
        Stats menu, open, close, text, full, region4k, bandPort, bandRam, bandPortMasked, bandRamMasked;
        for (int run = 0; run < kRuns; ++run)
        {
            Rig m(run);
            // ---- menu: 20 x 7 cells = 160 x 112 px = 2,240 bytes, rows 2..8
            std::vector<uint8_t> buf = m.ramRead(MENUBUF, 2240);
            m.region(10, 2, 20, 7);
            m.poke16(ZP_SRC, MENUBUF);
            menu.add(m.call(m.L.at("draw_region")));
            m.modelRegion(10, 2, 20, 7, buf);
            m.fontMatchesModel("menu");
            m.runUntil(m.cpu->getCycles() + 5000);

            // ---- dialog open: 40 x 10 cells = 320 x 160 px = 6,400 bytes, rows 6..15
            const std::vector<uint8_t> under = m.modelRead(20, 6, 40, 10);
            buf = m.ramRead(DLGBUF, 6400);
            m.region(20, 6, 40, 10);
            m.poke16(ZP_SRC, DLGBUF);
            m.poke16(ZP_DST, SAVEBUF);
            open.add(m.call(m.L.at("dialog_open")));
            if (m.ramRead(SAVEBUF, 6400) != under) { std::fprintf(stderr, "VERIFY FAILED: save\n"); std::exit(3); }
            m.modelRegion(20, 6, 40, 10, buf);
            m.fontMatchesModel("dialog open");
            m.runUntil(m.cpu->getCycles() + 9000);

            // ---- dialog close: the saved bytes back
            m.region(20, 6, 40, 10);
            m.poke16(ZP_SRC, SAVEBUF);
            close.add(m.call(m.L.at("draw_region")));
            m.modelRegion(20, 6, 40, 10, under);
            m.fontMatchesModel("dialog close");
            m.runUntil(m.cpu->getCycles() + 4000);

            // ---- 40 proportional glyphs, row 4, from pixel x = 16
            m.mem->write(ZP_CY, 4);
            m.poke16(ZP_TX, 16);
            uint64_t x = 16;
            for (int i = 0; i < 40; ++i)
            {
                const int g = m.chars[i], w = m.width[g], s = static_cast<int>(x & 7);
                const int cell = static_cast<int>(x >> 3);
                const uint8_t mk = static_cast<uint8_t>((0xFF << (8 - w)) & 0xFF);
                const uint8_t keepL = static_cast<uint8_t>(~(mk >> s));
                const uint8_t keepR = static_cast<uint8_t>(~((mk << (8 - s)) & 0xFF));
                for (int row = 0; row < 16; ++row)
                {
                    const uint8_t gb = m.glyph[static_cast<size_t>(g * 16 + row)];
                    uint8_t &l = m.font[static_cast<size_t>(rowBase(4)) + static_cast<size_t>(cell) * 16 + static_cast<size_t>(row)];
                    uint8_t &rr = m.font[static_cast<size_t>(rowBase(4)) + static_cast<size_t>(cell + 1) * 16 + static_cast<size_t>(row)];
                    l = static_cast<uint8_t>((l & keepL) | (gb >> s));
                    rr = static_cast<uint8_t>((rr & keepR) | ((gb << (8 - s)) & 0xFF));
                }
                x += static_cast<uint64_t>(w);
            }
            text.add(m.call(m.L.at("draw_text")));
            m.fontMatchesModel("text");
            m.runUntil(m.cpu->getCycles() + 6000);

            // ---- full-screen redraw: 32,000 bytes
            const std::vector<uint8_t> desk = m.ramRead(DESKBUF, 3840);
            for (int b = 0; b < 9; ++b)
                for (int i = 0; i < (b < 8 ? 3840 : 1280); ++i)
                    m.font[static_cast<size_t>(b) * 4096 + static_cast<size_t>(i)] = desk[static_cast<size_t>(i)];
            full.add(m.call(m.L.at("redraw_screen")));
            m.fontMatchesModel("full redraw");
            m.runUntil(m.cpu->getCycles() + 3000);

            // ---- no-budget figures
            // a 4 KB region: 16 x 16 cells = 128 x 256 px, rows 4..19, from DLGBUF
            buf = m.ramRead(DLGBUF, 4096);
            m.region(32, 4, 16, 16);
            m.poke16(ZP_SRC, DLGBUF);
            region4k.add(m.call(m.L.at("draw_region")));
            m.modelRegion(32, 4, 16, 16, buf);
            m.fontMatchesModel("4 KB region");
            m.runUntil(m.cpu->getCycles() + 2000);

            // the 240-glyph band copy into spare set 9, then the same loop into RAM
            bandPort.add(m.call(m.L.at("copy_band_port")));
            for (int i = 0; i < 3840; ++i) m.font[9 * 4096 + static_cast<size_t>(i)] = desk[static_cast<size_t>(i)];
            m.fontMatchesModel("band copy");
            m.runUntil(m.cpu->getCycles() + 2000);
            bandRam.add(m.call(m.L.at("copy_band_ram")));
            m.runUntil(m.cpu->getCycles() + 2000);
            // the same pair with interrupts held off, so the two counts are the loops alone
            bandPortMasked.add(m.call(m.L.at("copy_band_port"), true));
            bandRamMasked.add(m.call(m.L.at("copy_band_ram"), true));
        }
        std::printf("\n== drawing operations, %d runs, bands + jiffy running ==\n", kRuns);
        report("menu 160x112", menu);
        report("dialog open + save 320x160", open);
        report("dialog close", close);
        report("40-char proportional line", text);
        report("full-screen redraw", full);
        std::printf("\n== no budget ==\n");
        report("4 KB region", region4k);
        report("240-glyph band copy -> port", bandPort);
        report("same loop -> RAM", bandRam);
        std::printf("masked (loops alone): port %llu..%llu  RAM %llu..%llu cycles\n",
                    (unsigned long long)bandPortMasked.lo(), (unsigned long long)bandPortMasked.hi(),
                    (unsigned long long)bandRamMasked.lo(), (unsigned long long)bandRamMasked.hi());
    }

    void controls()
    {
        Rig m(0);
        m.poke16(ZP_SRC, DESKBUF);
        const uint64_t delay = m.call(m.L.at("ctl_delay"), true);
        const uint64_t copy = m.call(m.L.at("ctl_copy256"), true);
        // 65C02 timings: LDY# 2; per outer pass LDX# 2 + (DEX 2 + BNE 3) x 99 + DEX 2 + BNE 2 + DEY 2,
        // BNE 3 (2 on the last); RTS 6.
        const uint64_t inner = 99 * 5 + 4;
        const uint64_t expectDelay = 2 + 10 * (2 + inner + 2) + 9 * 3 + 2 + 6;
        // LDA# 2 STA zp 3 LDA# 2 STA zp 3, LDY# 2, 255 x (LDA (zp),Y 5 STA abs 4 INY 2 BNE 3) + 13, RTS 6
        const uint64_t expectCopy = 10 + 2 + 255 * 14 + 13 + 6;
        std::printf("\n== control ==\n");
        std::printf("ctl_delay    measured %llu expected %llu  diff %+.3f%%\n", (unsigned long long)delay,
                    (unsigned long long)expectDelay,
                    100.0 * (static_cast<double>(delay) - static_cast<double>(expectDelay)) / static_cast<double>(expectDelay));
        std::printf("ctl_copy256  measured %llu expected %llu  diff %+.3f%%\n", (unsigned long long)copy,
                    (unsigned long long)expectCopy,
                    100.0 * (static_cast<double>(copy) - static_cast<double>(expectCopy)) / static_cast<double>(expectCopy));
    }

    void bandSplit()
    {
        Stats perFrame, perIrq, count;
        std::printf("\n== nine-band split, CPU per frame (%d runs of %d frames) ==\n", kRuns, kFramesPerRun);
        for (int run = 0; run < kRuns; ++run)
        {
            Rig m(run);
            m.statsOn = true;
            const long goal = m.frames + kFramesPerRun;
            while (m.frames < goal || m.cpu->reg.PC != m.idle) m.tick();
            m.statsOn = false;
            const double per = static_cast<double>(m.bandCycles) / kFramesPerRun;
            perFrame.add(static_cast<uint64_t>(per + 0.5));
            count.add(m.bandCount);
            for (uint64_t e : m.bandEpisodes) perIrq.add(e);
            std::printf("run %d: band IRQs %llu, band cycles %llu = %.1f/frame = %.3f%%; raster-only episodes %zu, "
                        "coincident with the jiffy %llu; jiffy-only episodes %llu (%.1f cyc each)\n",
                        run, (unsigned long long)m.bandCount, (unsigned long long)m.bandCycles, per,
                        100.0 * per / static_cast<double>(kCyclesPerFrame), m.bandEpisodes.size(),
                        (unsigned long long)m.coincident, (unsigned long long)m.timerOnlyCount,
                        m.timerOnlyCount ? static_cast<double>(m.timerOnlyCycles) / static_cast<double>(m.timerOnlyCount) : 0.0);
        }
        std::printf("cycles per frame: min %llu max %llu  (%.3f%% .. %.3f%% of %llu)\n",
                    (unsigned long long)perFrame.lo(), (unsigned long long)perFrame.hi(),
                    100.0 * static_cast<double>(perFrame.lo()) / static_cast<double>(kCyclesPerFrame),
                    100.0 * static_cast<double>(perFrame.hi()) / static_cast<double>(kCyclesPerFrame),
                    (unsigned long long)kCyclesPerFrame);
        std::printf("one band IRQ (raster-only): min %llu max %llu cycles\n",
                    (unsigned long long)perIrq.lo(), (unsigned long long)perIrq.hi());
    }

    void lateIdle()
    {
        std::printf("\n== late switches, idle, no sound ==\n");
        LateStats total;
        for (int run = 0; run < 5; ++run)
        {
            Rig m(run);
            m.statsOn = true;
            const long goal = m.frames + kFramesPerRun;
            while (m.frames < goal || m.cpu->reg.PC != m.idle) m.tick();
            const LateStats &l = m.late;
            std::printf("run %d: %ld frames (%.1f s), %ld switches, %ld late, max %d lines late, "
                        "%ld wrong set, %ld frames without 9 bands\n",
                        run, l.frames, static_cast<double>(l.frames) / 60.0, l.switches, l.late, l.maxLate,
                        l.wrong, l.badFrames);
            total.frames += l.frames; total.switches += l.switches; total.late += l.late;
            total.wrong += l.wrong; total.badFrames += l.badFrames; total.maxLate = std::max(total.maxLate, l.maxLate);
        }
        std::printf("total: %ld frames, %ld switches, %ld late, max %d, wrong %ld, bad frames %ld\n",
                    total.frames, total.switches, total.late, total.maxLate, total.wrong, total.badFrames);
    }

    // The counter has to be able to see a late switch: the same count, with a main
    // line that holds SEI for about 700 cycles (5 lines) at a time.
    void lateNegativeControl()
    {
        std::printf("\n== negative control: main line holds SEI ~700 cycles at a time ==\n");
        Rig m(0);
        m.idle = m.L.at("sei_spin");
        m.cpu->reg.PC = m.idle;
        m.runFrames(3);
        m.late = LateStats();
        m.statsOn = true;
        m.runFrames(60);
        const LateStats &l = m.late;
        std::printf("%ld frames, %ld switches, %ld late, max %d lines late, %ld wrong set, %ld frames without 9 bands\n",
                    l.frames, l.switches, l.late, l.maxLate, l.wrong, l.badFrames);
    }

    void lateSound(bool chime)
    {
        const int kSounds = 25;
        Rig m(3);
        const uint16_t chimeTable = m.K.at("CHIME_TABLE");
        auto active = [&] { return m.mem->read(BEEP_TIMER) != 0 || m.mem->read(CHIME_ON) != 0; };
        bool wasActive = false;
        long soundFrames = 0, switches = 0, lateSwitches = 0, wrong = 0, bad = 0;
        int maxLate = 0, soundsWithLate = 0, soundsHeard = 0;
        long curLate = 0;
        // each frame's bands, judged only if a sound was playing in it
        m.statsOn = false;
        m.frameHook = [&] {
            const bool now = active();
            if (now || wasActive)
            {
                ++soundFrames;
                const auto &b = m.vic->frameBands();
                if (b.size() != 9) ++bad;
                for (size_t k = 1; k < b.size() && k <= 8; ++k)
                {
                    ++switches;
                    if (b[k].state.font_set != k) { ++wrong; continue; }
                    const int lines = static_cast<int>(b[k].line) - static_cast<int>(48 * k);
                    if (lines > 0) { ++lateSwitches; ++curLate; maxLate = std::max(maxLate, lines); }
                }
            }
            wasActive = now;
        };
        for (int i = 0; i < kSounds; ++i)
        {
            m.runFrames(2 + i % 3);
            curLate = 0;
            if (chime)
            {
                m.mem->write(CHIME_IDX, 0);
                m.mem->write(CHIME_WAIT, m.mem->read(chimeTable));
                m.mem->write(CHIME_ON, 1);
            }
            else
                m.call(m.K.at("BEEP"));
            if (!active()) { std::fprintf(stderr, "sound did not start\n"); std::exit(3); }
            wasActive = true;
            int guard = 0;
            while (active() && guard++ < 1200) m.runFrames(1);
            m.runFrames(1);
            ++soundsHeard;
            if (curLate) ++soundsWithLate;
        }
        std::printf("%s: %d sounds, %ld frames with a sound playing, %ld switches, %ld late, "
                    "%d sounds with a late switch, max %d lines late, %ld wrong set, %ld frames without 9 bands\n",
                    chime ? "chime" : "beep", soundsHeard, soundFrames, switches, lateSwitches, soundsWithLate,
                    maxLate, wrong, bad);
    }
}

int main()
{
    std::printf("clock %llu Hz, frame %llu cycles (%.3f ms)\n", (unsigned long long)kClockHz,
                (unsigned long long)kCyclesPerFrame, ms(kCyclesPerFrame));
    controls();
    drawingOps();
    bandSplit();
    lateIdle();
    lateNegativeControl();
    std::printf("\n== late switches, with a sound ==\n");
    lateSound(false);
    lateSound(true);
    return 0;
}
