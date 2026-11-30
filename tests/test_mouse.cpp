/**
 * @file test_mouse.cpp
 * @brief The mouse device ($FED5-$FEDB): register contract, and its routing through Memory.
 *
 * Device tests need no CPU and no Qt; the Memory-level tests use the whole machine
 * the way Computer6502 wires it.
 */

#include <gtest/gtest.h>
#include "computer/Mouse.h"
#include "computer/Computer6502.h"
#include "computer/Memory.h"
#include "computer/PIA.h"
#include "computer/BlockDevice.h"
#include "computer/ACIA.h"
#include "computer/SID.h"
#include "computer/RTC.h"
#include "computer/PowerSwitch.h"
#include "computer/TimingCircuit.h"
#include "computer/VIC.h"

using Computer::Mouse;

namespace {

Mouse attached()
{
    Mouse m;
    m.setSourceAttached(true);
    return m;
}

TEST(Mouse, RegisterAddressesArePinned)
{
    EXPECT_EQ(Mouse::kRegXLo, 0xFED5);
    EXPECT_EQ(Mouse::kRegXHi, 0xFED6);
    EXPECT_EQ(Mouse::kRegYLo, 0xFED7);
    EXPECT_EQ(Mouse::kRegYHi, 0xFED8);
    EXPECT_EQ(Mouse::kRegButtons, 0xFED9);
    EXPECT_EQ(Mouse::kRegWheel, 0xFEDA);
    EXPECT_EQ(Mouse::kRegControl, 0xFEDB);
}

TEST(Mouse, ClaimsExactlyFed5ToFedb)
{
    for (uint32_t a = 0; a <= 0xFFFF; ++a)
        EXPECT_EQ(Mouse::isMouseAddress(static_cast<uint16_t>(a)), a >= 0xFED5 && a <= 0xFEDB)
            << std::hex << a;
}

TEST(Mouse, NoOverlapWithAnyOtherChip)
{
    Computer::PIA pia;
    for (uint32_t a = 0xFED5; a <= 0xFEDB; ++a)
    {
        const auto addr = static_cast<uint16_t>(a);
        EXPECT_FALSE(pia.isPiaAddress(addr)) << std::hex << a;
        EXPECT_FALSE(Computer::BlockDevice::isBlockAddress(addr)) << std::hex << a;
        EXPECT_FALSE(Computer::ACIA::isAciaAddress(addr)) << std::hex << a;
        EXPECT_FALSE(Computer::SID::isSidAddress(addr)) << std::hex << a;
        EXPECT_FALSE(Computer::RTC::isRtcAddress(addr)) << std::hex << a;
        EXPECT_FALSE(Computer::PowerSwitch::isPowerAddress(addr)) << std::hex << a;
        EXPECT_FALSE(Computer::TimingCircuit::isSpeedAddress(addr)) << std::hex << a;
        EXPECT_FALSE(Computer::VIC::isVideoRegAddress(addr)) << std::hex << a;
    }
    EXPECT_FALSE(Mouse::isMouseAddress(Computer::TimingCircuit::kRegSpeed));
}

TEST(Mouse, PositionReadsBackAcrossRegisters)
{
    Mouse m = attached();
    m.setPosition(0x1A5, 0x18F);    // X = 421 (bit 8 set), Y = 399
    EXPECT_EQ(m.read(Mouse::kRegXLo), 0xA5);
    EXPECT_EQ(m.read(Mouse::kRegXHi), 0x01);
    EXPECT_EQ(m.read(Mouse::kRegYLo), 0x8F);
    EXPECT_EQ(m.read(Mouse::kRegYHi), 0x01);
}

TEST(Mouse, ReadingXLoLatchesTheRest)
{
    Mouse m = attached();
    m.setPosition(0x123, 0x0AB);
    EXPECT_EQ(m.read(Mouse::kRegXLo), 0x23);
    m.setPosition(0x055, 0x155);                 // the pointer moves mid-read
    EXPECT_EQ(m.read(Mouse::kRegXHi), 0x01);     // still the old pair
    EXPECT_EQ(m.read(Mouse::kRegYLo), 0xAB);
    EXPECT_EQ(m.read(Mouse::kRegYHi), 0x00);
    EXPECT_EQ(m.read(Mouse::kRegXLo), 0x55);     // a fresh X_LO read takes the new position
    EXPECT_EQ(m.read(Mouse::kRegXHi), 0x00);
    EXPECT_EQ(m.read(Mouse::kRegYLo), 0x55);
    EXPECT_EQ(m.read(Mouse::kRegYHi), 0x01);
}

TEST(Mouse, PositionClamps)
{
    Mouse m = attached();
    m.setPosition(5000, 5000);
    EXPECT_EQ(m.read(Mouse::kRegXLo), 639 & 0xFF);
    EXPECT_EQ(m.read(Mouse::kRegXHi), 639 >> 8);
    EXPECT_EQ(m.read(Mouse::kRegYLo), 399 & 0xFF);
    EXPECT_EQ(m.read(Mouse::kRegYHi), 399 >> 8);
    m.setPosition(-30, -1);
    EXPECT_EQ(m.read(Mouse::kRegXLo), 0);
    EXPECT_EQ(m.read(Mouse::kRegXHi), 0);
    EXPECT_EQ(m.read(Mouse::kRegYLo), 0);
    EXPECT_EQ(m.read(Mouse::kRegYHi), 0);
}

TEST(Mouse, ButtonsAreBitsZeroToTwo)
{
    Mouse m = attached();
    m.setButtons(Mouse::kButtonLeft);
    EXPECT_EQ(m.read(Mouse::kRegButtons), 0x01);
    m.setButtons(Mouse::kButtonRight);
    EXPECT_EQ(m.read(Mouse::kRegButtons), 0x02);
    m.setButtons(Mouse::kButtonMiddle);
    EXPECT_EQ(m.read(Mouse::kRegButtons), 0x04);
    m.setButtons(0xFF);
    EXPECT_EQ(m.read(Mouse::kRegButtons), 0x07);
    m.setButtons(0);
    EXPECT_EQ(m.read(Mouse::kRegButtons), 0x00);
}

TEST(Mouse, WheelWrapsAndReadingDoesNotClearIt)
{
    Mouse m = attached();
    m.addWheel(0xFF);
    EXPECT_EQ(m.read(Mouse::kRegWheel), 0xFF);
    EXPECT_EQ(m.read(Mouse::kRegWheel), 0xFF);   // not cleared by reading
    m.addWheel(1);
    EXPECT_EQ(m.read(Mouse::kRegWheel), 0x00);   // $FF -> $00
    m.addWheel(-1);
    EXPECT_EQ(m.read(Mouse::kRegWheel), 0xFF);
}

TEST(Mouse, NoSourceEverythingReadsZeroEvenCapture)
{
    Mouse m;                                     // no host pointer: console build, harness
    m.setPosition(100, 100);
    m.setButtons(7);
    m.addWheel(3);
    m.write(Mouse::kRegControl, 0x01);
    for (uint16_t a = Mouse::kRegXLo; a <= Mouse::kRegControl; ++a)
        EXPECT_EQ(m.read(a), 0x00) << std::hex << a;
    EXPECT_FALSE(m.captured());
}

TEST(Mouse, WithSourceCaptureReadsBack)
{
    Mouse m = attached();
    EXPECT_EQ(m.read(Mouse::kRegControl), 0x00);
    m.write(Mouse::kRegControl, 0x01);
    EXPECT_EQ(m.read(Mouse::kRegControl), 0x01);
    EXPECT_TRUE(m.captured());
    m.write(Mouse::kRegControl, 0x00);
    EXPECT_EQ(m.read(Mouse::kRegControl), 0x00);
    EXPECT_FALSE(m.captured());
}

TEST(Mouse, DetachingClearsCapture)
{
    Mouse m = attached();
    m.write(Mouse::kRegControl, 0x01);
    m.setSourceAttached(false);
    EXPECT_FALSE(m.captured());
    EXPECT_EQ(m.read(Mouse::kRegControl), 0x00);
}

// Memory with every chip wired as Computer6502 wires them.
TEST(MouseRouting, MemoryReachesTheMouseAndStillReachesCpuSpeed)
{
    Computer::Computer6502 box;
    Computer::Memory *mem = box.getMemory();
    Mouse *mouse = box.getMouse();
    mouse->setSourceAttached(true);
    mouse->setPosition(0x1A5, 0x8F);
    mouse->setButtons(Mouse::kButtonLeft | Mouse::kButtonMiddle);
    mouse->addWheel(7);

    EXPECT_EQ(mem->read(Mouse::kRegXLo), 0xA5);
    EXPECT_EQ(mem->read(Mouse::kRegXHi), 0x01);
    EXPECT_EQ(mem->read(Mouse::kRegYLo), 0x8F);
    EXPECT_EQ(mem->read(Mouse::kRegYHi), 0x00);
    EXPECT_EQ(mem->read(Mouse::kRegButtons), 0x05);
    EXPECT_EQ(mem->read(Mouse::kRegWheel), 0x07);

    mem->write(Mouse::kRegControl, 0x01);
    EXPECT_TRUE(mouse->captured());
    EXPECT_EQ(mem->read(Mouse::kRegControl), 0x01);

    // $FED4 is the clock's, one byte below the mouse.
    mem->write(Computer::TimingCircuit::kRegSpeed, Computer::TimingCircuit::kSpeedSlow);
    EXPECT_EQ(box.clockHz(), Computer::TimingCircuit::kSlowHz);
    EXPECT_EQ(mem->read(Computer::TimingCircuit::kRegSpeed), Computer::TimingCircuit::kSpeedSlow);
    EXPECT_TRUE(mouse->captured());              // the speed write did not touch the mouse
    mem->write(Computer::TimingCircuit::kRegSpeed, Computer::TimingCircuit::kSpeedFull);
    EXPECT_EQ(mem->read(Mouse::kRegWheel), 0x07);
}

TEST(MouseRouting, HeadlessMachineReadsZero)
{
    Computer::Computer6502 box;                  // no host pointer attached
    Computer::Memory *mem = box.getMemory();
    mem->write(Mouse::kRegControl, 0x01);
    for (uint16_t a = Mouse::kRegXLo; a <= Mouse::kRegControl; ++a)
        EXPECT_EQ(mem->read(a), 0x00) << std::hex << a;
}

} // namespace
