/**
 * @file test_display_band_colour.cpp
 * @brief DisplayWidget paints a frame drawn in bands with the colours the attribute
 *        plane held when that frame ended (endFrame), not the live plane.
 *
 * A real DisplayWidget on Qt's offscreen platform, grabbed to an image. A cell holding
 * a space shows its background colour in every pixel, so one pixel says which colour
 * the cell was painted with.
 */

#include <gtest/gtest.h>

#include <QApplication>
#include <QImage>
#include <QRgb>

#include "computer/VIC.h"
#include "ui/DisplayWidget.h"

using Computer::VIC;

namespace
{
    constexpr uint64_t kCyclesPerFrame = 50'000;
    constexpr uint64_t kCyclesPerLine = kCyclesPerFrame / VIC::kLinesPerFrame;
    constexpr int kCellX = 5, kCellY = 5;
    constexpr uint8_t kAttrA = 0x10, kAttrB = 0x20;     // background slot 1, background slot 2

    QApplication &app()
    {
        static int argc = 1;
        static char name[] = "display_band_colour_tests";
        static char *argv[] = {name, nullptr};
        qputenv("QT_QPA_PLATFORM", "offscreen");
        static QApplication a(argc, argv);
        return a;
    }

    struct Rig
    {
        VIC v;
        uint64_t now = 0;
        Rig()
        {
            app();
            v.setClock([this] { return now; }, kCyclesPerFrame);
            v.endFrame(0);
        }
        void setColour(uint8_t attr)
        {
            const uint16_t cell = kCellY * VIC::kScreenWidth + kCellX;
            v.write(VIC::kRegAddrLo, cell & 0xFF);
            v.write(VIC::kRegAddrHi, cell >> 8);
            v.write(VIC::kRegColor, attr);
        }
        // A palette write on a visible line splits the frame there; it writes a slot
        // no cell uses, so nothing visible changes.
        void split()
        {
            now = (now / kCyclesPerFrame) * kCyclesPerFrame + 200 * kCyclesPerLine;
            v.write(VIC::kRegPaletteIdx, 9 * 3);
            v.write(VIC::kRegPaletteData, 0x11);
            v.write(VIC::kRegPaletteData, 0x22);
            v.write(VIC::kRegPaletteData, 0x33);
        }
        void endFrame()
        {
            now = (now / kCyclesPerFrame + 1) * kCyclesPerFrame;
            v.endFrame(now);
        }
        QRgb pixel()
        {
            DisplayWidget w(&v, nullptr);
            return w.grab().toImage().pixel(kCellX * 8 + 1, kCellY * 16 + 1);
        }
        // Two split frames in a row with no present: the renderer draws in bands.
        void bandedFrames(uint8_t attr)
        {
            setColour(attr);
            split(); endFrame();
            split(); endFrame();
        }
    };

    // What a cell painted from each attribute looks like, found from an unsplit frame,
    // which paints the live plane, so the reference does not depend on the snapshot.
    QRgb painted(uint8_t attr)
    {
        Rig r;
        r.setColour(attr);
        r.endFrame(); r.endFrame();
        EXPECT_FALSE(r.v.drawInBands());
        return r.pixel();
    }
}

TEST(DisplayBandColour, TheTwoAttributesPaintDifferently)
{
    ASSERT_NE(painted(kAttrA), painted(kAttrB));
}

TEST(DisplayBandColour, ABandedFramePaintsTheColoursFromItsEndFrameNotTheLivePlane)
{
    const QRgb a = painted(kAttrA), b = painted(kAttrB);
    Rig r;
    r.bandedFrames(kAttrA);     // the frame ended with A in the cell
    r.setColour(kAttrB);        // the program changes it before the host paints
    ASSERT_TRUE(r.v.drawInBands());
    ASSERT_EQ(r.v.getColorAt(kCellX, kCellY), kAttrB);
    const QRgb got = r.pixel();
    EXPECT_EQ(got, a) << "painted " << std::hex << got << ", the live colour is " << b
                      << ", the endFrame colour is " << a;
}

TEST(DisplayBandColour, ANewEndFrameTakesANewSnapshot)
{
    const QRgb b = painted(kAttrB);
    Rig r;
    r.bandedFrames(kAttrA);
    r.setColour(kAttrB);
    r.split(); r.endFrame();
    EXPECT_EQ(r.pixel(), b);
}

TEST(DisplayBandColour, AColourWrittenAfterTheVisibleLinesEndedIsNotInThatFrame)
{
    const QRgb a = painted(kAttrA);
    Rig r;
    r.setColour(kAttrA);
    r.split(); r.endFrame();
    r.split();
    r.now = (r.now / kCyclesPerFrame) * kCyclesPerFrame + 410 * kCyclesPerLine;
    r.setColour(kAttrB);        // after line 400, before this frame's endFrame
    r.endFrame();
    ASSERT_TRUE(r.v.drawInBands());
    ASSERT_EQ(r.v.getColorAt(kCellX, kCellY), kAttrB);
    EXPECT_EQ(r.pixel(), a) << "a colour written in the blanking lines reached the frame that had ended";
}

TEST(DisplayBandColour, AnUnsplitFrameKeepsPaintingItsColoursLive)
{
    const QRgb b = painted(kAttrB);
    Rig r;
    r.setColour(kAttrA);
    r.endFrame(); r.endFrame(); r.endFrame();
    ASSERT_FALSE(r.v.drawInBands());
    r.setColour(kAttrB);
    EXPECT_EQ(r.pixel(), b) << "an unsplit frame painted a snapshot, not the live plane";
}
