/**
 * @file Mouse.cpp
 * @brief The mouse: the host pointer as seen by the guest.
 */

#include "Mouse.h"

#include <algorithm>

namespace Computer
{
    uint8_t Mouse::read(const uint16_t address)
    {
        if (!attached_ || !isMouseAddress(address))
            return 0x00;
        switch (address)
        {
        case kRegXLo:
            latch_x_hi_ = static_cast<uint8_t>(x_ >> 8);
            latch_y_ = y_;
            return static_cast<uint8_t>(x_ & 0xFF);
        case kRegXHi: return latch_x_hi_;
        case kRegYLo: return static_cast<uint8_t>(latch_y_ & 0xFF);
        case kRegYHi: return static_cast<uint8_t>(latch_y_ >> 8);
        case kRegButtons: return buttons_;
        case kRegWheel: return wheel_;
        case kRegControl: return capture_ ? kCapture : 0x00;
        default: return 0x00;
        }
    }

    void Mouse::write(const uint16_t address, const uint8_t value)
    {
        if (address != kRegControl)
            return;
        capture_ = attached_ && (value & kCapture) != 0;
    }

    void Mouse::setSourceAttached(const bool attached)
    {
        attached_ = attached;
        if (!attached_)
            capture_ = false;
    }

    void Mouse::setPosition(const int x, const int y)
    {
        x_ = static_cast<uint16_t>(std::clamp(x, 0, kMaxX));
        y_ = static_cast<uint16_t>(std::clamp(y, 0, kMaxY));
    }
} // namespace Computer
