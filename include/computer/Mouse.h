/**
 * @file Mouse.h
 * @brief The mouse: the host pointer, reported to the guest in nominal pixels.
 * @author 6502 Kernel Project
 */

#ifndef MOUSE_H
#define MOUSE_H

#include <cstdint>

namespace Computer
{
    /**
     * @class Mouse
     * @brief The pointing device, MOUSE_* at $FED5-$FEDB.
     *
     * The host reports the pointer's ABSOLUTE position on the 640x400 nominal grid,
     * so there are no deltas, no acceleration and no pointer grab: the guest's sprite
     * sits where the host's pointer is.
     *
     *   $FED5 MOUSE_X_LO   X bits 7-0. Reading it latches X-high and Y, so the
     *                      pair read afterwards is coherent (the RTC's and the
     *                      raster's rule).
     *   $FED6 MOUSE_X_HI   X bits 9-8, from the latch.
     *   $FED7 MOUSE_Y_LO   Y bits 7-0, from the latch.
     *   $FED8 MOUSE_Y_HI   Y bit 8, from the latch.
     *   $FED9 MOUSE_BTN    bit 0 left, bit 1 right, bit 2 middle, held right now.
     *   $FEDA MOUSE_WHEEL  wrapping count of wheel steps; reading does not clear it
     *                      (the frame counter's rule).
     *   $FEDB MOUSE_CTL    bit 0 capture: the guest says it owns the mouse.
     *
     * With no host pointer source attached (the console build, the headless harness)
     * every register, MOUSE_CTL included, reads 0 and a write to MOUSE_CTL is not
     * kept, so a guest that writes capture and reads it back learns there is no
     * mouse and falls back to the keyboard.
     */
    class Mouse
    {
    public:
        static constexpr uint16_t kRegXLo = 0xFED5;     ///< MOUSE_X_LO (R)
        static constexpr uint16_t kRegXHi = 0xFED6;     ///< MOUSE_X_HI (R)
        static constexpr uint16_t kRegYLo = 0xFED7;     ///< MOUSE_Y_LO (R)
        static constexpr uint16_t kRegYHi = 0xFED8;     ///< MOUSE_Y_HI (R)
        static constexpr uint16_t kRegButtons = 0xFED9; ///< MOUSE_BTN (R)
        static constexpr uint16_t kRegWheel = 0xFEDA;   ///< MOUSE_WHEEL (R)
        static constexpr uint16_t kRegControl = 0xFEDB; ///< MOUSE_CTL (R/W)

        static constexpr uint8_t kButtonLeft = 0x01;
        static constexpr uint8_t kButtonRight = 0x02;
        static constexpr uint8_t kButtonMiddle = 0x04;
        static constexpr uint8_t kCapture = 0x01;       ///< MOUSE_CTL bit 0

        static constexpr int kMaxX = 639;
        static constexpr int kMaxY = 399;

        [[nodiscard]] static bool isMouseAddress(const uint16_t address)
        {
            return address >= kRegXLo && address <= kRegControl;
        }

        [[nodiscard]] uint8_t read(uint16_t address);
        void write(uint16_t address, uint8_t value);

        /// A host pointer feeds this device. Detaching clears capture.
        void setSourceAttached(bool attached);
        [[nodiscard]] bool hasSource() const { return attached_; }

        /// Host side: where the pointer is, in nominal pixels (clamped to 0..639, 0..399).
        void setPosition(int x, int y);
        /// Host side: the held buttons, kButton* bits.
        void setButtons(const uint8_t mask) { buttons_ = mask & 0x07; }
        /// Host side: wheel steps (signed); the counter wraps.
        void addWheel(const int steps) { wheel_ = static_cast<uint8_t>(wheel_ + steps); }

        /// Whether the guest has set capture (only ever true with a source attached).
        [[nodiscard]] bool captured() const { return attached_ && capture_; }

        /// Reset line: capture clears. The host pointer state is not the guest's to reset.
        void reset() { capture_ = false; }

    private:
        bool attached_ = false;
        bool capture_ = false;
        uint16_t x_ = 0;
        uint16_t y_ = 0;
        uint8_t buttons_ = 0;
        uint8_t wheel_ = 0;
        uint8_t latch_x_hi_ = 0;
        uint16_t latch_y_ = 0;
    };
} // namespace Computer

#endif // MOUSE_H
