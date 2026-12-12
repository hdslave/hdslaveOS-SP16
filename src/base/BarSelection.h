// The edit page shared by the step keys, the screen and the bar lamps.
#pragma once

#include "base/Limits.h"

#include <algorithm>

namespace base
{
inline int barCount(int steps) noexcept
{
    return (std::clamp(steps, 1, kStepsPerPattern) - 1) / kStepsPerBar + 1;
}

enum class SequenceFollow { Auto, Off, On };

class BarSelection
{
public:
    static constexpr auto kFollowSetting = "sequence.follow";

    void setCount(int count) noexcept
    {
        count_ = count;
        if (pinned_ >= count_)
            pinned_ = follows_ ? -1 : count_ - 1;
    }

    void followStep(int step, bool stepHeld) noexcept
    {
        // An explicit unpin can use the live bar even while automatic page changes are paused.
        playBar_ = step < 0 ? 0 : step / kStepsPerBar;
        if (! stepHeld)
            followBar_ = playBar_;
    }

    void setFollows(bool on, bool resume) noexcept
    {
        if (on == follows_)
            return;
        if (! on && pinned_ < 0)
            pinned_ = shown();
        if (on && resume)
        {
            followBar_ = shown();
            pinned_ = -1;
        }
        follows_ = on;
    }

    void select(int bar) noexcept
    {
        if (bar < 0 || bar >= count_)
            return;
        if (follows_ && pinned_ == bar)
        {
            pinned_ = -1;
            followBar_ = playBar_;
        }
        else
            pinned_ = bar;
    }

    int shown() const noexcept
    {
        return pinned_ >= 0 ? pinned_ : follows_ ? std::min(followBar_, count_ - 1) : 0;
    }
    bool following() const noexcept { return follows_ && pinned_ < 0; }
    bool follows() const noexcept { return follows_; }

private:
    int count_ = 1;
    int pinned_ = -1;
    int playBar_ = 0;
    int followBar_ = 0;
    bool follows_ = true;
};
} // namespace base
