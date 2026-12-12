#pragma once

#include "base/Limits.h"
#include <array>

namespace params::display
{
// One column per arp trigger. Store the resolved pitch and gate in units of that trigger's own interval.
struct TouchArpMark
{
    int key = -1;
    float gate = 0;
};
using TouchArpMarks = std::array<TouchArpMark, base::kStepsPerBar>;
} // namespace params::display
