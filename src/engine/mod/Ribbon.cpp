#include "engine/mod/Ribbon.h"

#include "engine/ExchangeBits.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace engine::mod
{
namespace
{
constexpr double kEpsPpq = 1e-9; // the sequencer's window epsilon (engine/seq/Sequencer.cpp)
constexpr int kMaxLevel = 127;   // lint-ok: pressure / velocity 0–127
constexpr double kLateMs = 25.0; // a press heard this late after a grid line is that line's (≤ 1/4 interval)

// The sequencer's / scene switcher's frame of a PPQ t in the block (engine/seq/ScenePatternSwitcher.h frameAt).
int frameAt(double t, double p0, double ppqPerFrame) noexcept
{
    if (! (ppqPerFrame > 0.0))
        return 0;
    const double f = (t - p0) / ppqPerFrame + 1e-6;
    const int i = f < 0.0 ? 0 : static_cast<int>(f);
    return i > kBlockFrames - 1 ? kBlockFrames - 1 : i;
}

// The start of the pass of a pattern (start, length in quarters) that holds t; length 0 = one endless pass.
double passStart(double t, double start, double lengthQ) noexcept
{
    return lengthQ > 0.0 ? start + std::floor((t - start + kEpsPpq) / lengthQ) * lengthQ : start;
}
} // namespace

void Ribbon::setGrid(double patternStartPpq, double lengthQuarters, bool boundary, double boundaryPpq, bool preCount) noexcept
{
    before_ = grid_; // frames before a boundary still play the previous block's pattern
    grid_ = {patternStartPpq, lengthQuarters > 0.0 ? lengthQuarters : 0.0};
    gridBoundary_ = boundary;
    boundaryPpq_ = boundaryPpq;
    gridPreCount_ = preCount;
}

// Grid lines of one pattern: k · q from each pass start, the pass end (the next start) always one of them.
double Ribbon::gridAfter(double t, double q) const noexcept
{
    auto after = [q](double at, const Grid& g) {
        const double s = passStart(at, g.start, g.lengthQ);
        const double line = s + std::ceil((at - s - kEpsPpq) / q) * q;
        return g.lengthQ > 0.0 && line > s + g.lengthQ - kEpsPpq ? s + g.lengthQ : line;
    };
    if (gridPreCount_) // the count-in plays no pattern: the PPQ grid, which reaches step 1 at PPQ 0
        return after(t, Grid {});
    if (gridBoundary_ && t < boundaryPpq_ - kEpsPpq)
    {
        const double line = after(t, before_);
        if (line < boundaryPpq_ - kEpsPpq)
            return line;
        t = boundaryPpq_;
    }
    return after(t, grid_);
}

double Ribbon::gridBefore(double t, double q) const noexcept
{
    const Grid& g = gridPreCount_ ? Grid {} : (gridBoundary_ && t < boundaryPpq_ - kEpsPpq ? before_ : grid_);
    const double s = passStart(t, g.start, g.lengthQ);
    return s + std::floor((t - s + kEpsPpq) / q) * q;
}

bool Ribbon::quantizing(const BlockContext& ctx) const noexcept
{
    return mode_ == Mode::Repeat && effectivePosition() >= 0 && ctx.playing && ctx.ppqEnd > ctx.ppqStart
           && ! gridPreCount_;
}

// A pad press taken out of the router: held like observe() counts it, its first note one grid line away.
void Ribbon::deferPress(const BlockContext& ctx, const notes::NoteEvent& e) noexcept
{
    const auto t = static_cast<std::size_t>(e.track);
    const auto bit = static_cast<std::uint16_t>(1u << e.track);
    stoppedRepeats_ = static_cast<std::uint16_t>(stoppedRepeats_ & ~bit);
    if (heldCount_[t] < 255)
        ++heldCount_[t];
    held_ = static_cast<std::uint16_t>(held_ | bit);
    velocity_[t] = e.velocity;
    semitones_[t] = e.semitones;
    drumNotes_[t] = e.drumNote;
    pressure_[t] = -1;
    float slice = 0.0f;
    if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(kSliceSlot, slice))
    {
        sliceValues_[t][static_cast<std::size_t>(kSliceSlot)] = slice;
        sliceLock_[t] = notes::LockSet {std::uint64_t {1} << kSliceSlot, sliceValues_[t].data(), nullptr, 0};
        sliceMask_ = static_cast<std::uint16_t>(sliceMask_ | bit);
    }
    else
        sliceMask_ = static_cast<std::uint16_t>(sliceMask_ & ~bit);

    const double p0 = ctx.ppqStart;
    const double ppf = (ctx.ppqEnd - p0) / (ctx.frames > 0 ? ctx.frames : kBlockFrames);
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
    const double q = repeatQuartersAt(effectivePosition());
    const double heard = p0 + (e.frame + e.recordFrames) * ppf; // where the press was heard (Engine::heardOffset)
    const double late = std::fmin(0.25 * q, kLateMs / 1000.0 * bpm / 60.0);
    const double last = gridBefore(heard, q);
    const double line = heard - last <= late ? last : gridAfter(heard, q);
    deferred_ = static_cast<std::uint16_t>(deferred_ | bit);
    if (line < p0 - kEpsPpq) // already rendered: the note plays now and is recorded on its line
    {
        catchUp_ = static_cast<std::uint16_t>(catchUp_ | bit);
        catchUpPpq_[t] = line;
    }
    else
        catchUp_ = static_cast<std::uint16_t>(catchUp_ & ~bit);
}

void Ribbon::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    repeatActive_ = false;
    phase_ = 0.0;
    // The router forgets its held pads in prepare (their releases never come): so does the ribbon.
    heldCount_.fill(0);
    drumNotes_.fill(-1);
    sincePress_.fill(1e9);
    held_ = sticky_ = targets_ = stoppedRepeats_ = deferred_ = catchUp_ = sliceMask_ = 0;
    padMappingsPublished_ = 0;
    padMappingLevel_.fill(0.0f);
    padMappingWeight_ = {};
    padMappingReleaseStep_ = static_cast<float>(kBlockFrames / (kAutoPlaceRelease * sampleRate_));
    changed();
}

void Ribbon::onPadPressure(int pad, int pressure, const notes::PadState& pads) noexcept
{
    switch (pads.mode)
    {
        case notes::PadMode::Play:
        case notes::PadMode::Track: onPressure(pad & (kTracks - 1), pressure); break;
        case notes::PadMode::Slice:
        case notes::PadMode::Scale: onPressure(pads.selected & (kTracks - 1), pressure); break;
        default: break;
    }
}

void Ribbon::onStrip(int position, bool contact) noexcept
{
    if (blocked_)
    {
        if (! contact)
            blocked_ = false;
        return;
    }
    if (contact && ! contact_ && ! latched_)
        ++gesture_;
    const int p = model::ribbon::clampPosition(position);
    if (! contact)
    {
        if (contact_ && hold_) // HOLD: the last touched value stays (RIB-005)
        {
            latched_ = true;
            latchedPosition_ = position_;
        }
        contact_ = false;
        changed();
        return;
    }
    if (! contact_)
        stoppedRepeats_ = 0;
    if (! contact_ || p != position_)
        changed();
    contact_ = true;
    position_ = p;
}

void Ribbon::onPressure(int track, int pressure) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    pressure_[static_cast<std::size_t>(track)] =
        static_cast<std::int16_t>(pressure < 0 ? 0 : (pressure > kMaxLevel ? kMaxLevel : pressure));
}

void Ribbon::onPitchBend(int track, int value14) noexcept
{
    if (track < 0 || track >= kTracks || mode_ != Mode::Pitch) // RIB-007: PITCH mode only
        return;
    const auto bit = static_cast<std::uint16_t>(1u << track);
    const float cents = model::ribbon::bendCents(value14, bottomCents_, topCents_);
    bend_[static_cast<std::size_t>(track)] = pitchOffset01(cents);
    bendMask_ = static_cast<std::uint16_t>(cents != 0.0f ? (bendMask_ | bit) : (bendMask_ & ~bit));
    bendDirty_ = true;
}

void Ribbon::releaseAll() noexcept
{
    latched_ = false;
    sticky_ = 0;
    changed();
}

void Ribbon::setMode(Mode m) noexcept
{
    if (m == mode_)
        return;
    if (arpArmed() || ((m == Mode::User1 || m == Mode::User2) && arp_[m == Mode::User2 ? 1 : 0][model::touch::Enabled]))
        cancelPerformance();
    smoothingBank_ = -1;
    mode_ = m;
    hold_ = false; // RIB-005: changing MODE cancels HOLD
    releaseAll();
    repeatActive_ = false;
    deferred_ = catchUp_ = 0;
    if (m != Mode::Pitch && bendMask_ != 0) // incoming pitch bend acts in PITCH mode only
    {
        bendMask_ = 0;
        bendDirty_ = true;
    }
}

void Ribbon::cancelScratchTouch() noexcept
{
    contact_ = false;
    releaseAll();
}

void Ribbon::setHold(bool on) noexcept
{
    if (on == hold_)
        return;
    hold_ = on;
    if (! on)
    {
        releaseAll(); // `releaseParameters`: values return to base
        if (mode_ == Mode::Repeat && ! contact_)
        {
            repeatActive_ = false;
            deferred_ = catchUp_ = 0;
        }
    }
}

void Ribbon::setApplyTo(ApplyTo a) noexcept
{
    if (a == applyTo_)
        return;
    applyTo_ = a;
    changed();
}

void Ribbon::setPitchRange(int bottomCents, int topCents) noexcept
{
    bottomCents_ = bottomCents < -2400 ? -2400 : (bottomCents > 0 ? 0 : bottomCents);
    topCents_ = topCents < 0 ? 0 : (topCents > 2400 ? 2400 : topCents);
    changed();
}

void Ribbon::setItem(int set, int item, const UserItem& it) noexcept
{
    auto clamp01 = [](float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); };
    const bool padMappings = set == model::kAftertouchMappings;
    UserItem& dst = items_[static_cast<std::size_t>(padMappings ? set : (set & 1))]
                         [static_cast<std::size_t>(item & (model::ribbon::kUserItems - 1))];
    dst = it;
    dst.bottom01 = clamp01(it.bottom01);
    dst.top01 = clamp01(it.top01);
    if (padMappings)
        padMappingsChanged_ = true;
    else
        changed();
}

void Ribbon::publishPadMappings(ModMatrix& matrix, std::span<const std::uint8_t> pressure,
                               std::uint16_t enabled) noexcept
{
    std::array<float, kTracks> p01 {};
    for (std::size_t t = 0; t < kTracks && t < pressure.size(); ++t)
        p01[t] = static_cast<float>(pressure[t]) / kMaxLevel;
    PadMappingTimes times;
    times.fall.fill(padMappingReleaseStep_);
    publishPadMappings(matrix, p01, enabled, times);
}

void Ribbon::publishPadMappings(ModMatrix& matrix, std::span<const float> pressure, std::uint16_t enabled,
                               const PadMappingTimes& times) noexcept
{
    constexpr auto source = ModSource::AftertouchMappings;
    const auto& mappings = items_[model::kAftertouchMappings];
    std::uint16_t active = 0;
    // A published track can still be fading or need one last clear after being disabled.
    // All other disabled tracks already have zero level and weights.
    for (std::uint32_t tracks = enabled | padMappingsPublished_; tracks != 0; tracks &= tracks - 1)
    {
        const auto t = static_cast<std::size_t>(std::countr_zero(tracks));
        const auto bit = static_cast<std::uint16_t>(1u << t);
        const bool trackEnabled = (enabled & bit) != 0;
        const float pressure01 = trackEnabled && t < pressure.size() ? pressure[t] : 0.0f;
        if (pressure01 <= 0.0f && (padMappingsPublished_ & bit) == 0)
            continue;
        auto& level = padMappingLevel_[t];
        auto& weights = padMappingWeight_[t];
        bool ended = false; // a place finished its fade this block (the others may still be fading)
        float strongest = 0.0f;
        for (std::size_t i = 0; i < weights.size(); ++i)
        {
            auto& w = weights[i];
            if (pressure01 > 0.0f) // pressed: full weight; pressed again during a chosen fade: back at the rise rate
            {
                const bool rising = times.explicitRelease[i] && w > 0.0f && w < 1.0f;
                w = rising ? w + (1.0f - w) * times.rise : 1.0f;
                if (w > 0.999f)
                    w = 1.0f;
            }
            else
            {
                const float was = w;
                w = trackEnabled ? std::max(0.0f, w - times.fall[i]) : 0.0f;
                ended = ended || (was > 0.0f && w == 0.0f);
            }
            strongest = std::max(strongest, w);
        }
        if (pressure01 > 0.0f)
            level = times.attack ? pressure01 : level + (pressure01 - level) * 0.25f;

        if ((padMappingsPublished_ & bit) != 0 && (strongest == 0.0f || padMappingsChanged_ || ended))
            matrix.clear(static_cast<int>(t), source);
        if (strongest == 0.0f)
        {
            level = 0.0f;
            continue;
        }
        for (std::size_t i = 0; i < mappings.size(); ++i)
        {
            const auto& item = mappings[i];
            if (item.target >= kNoDest || weights[i] == 0.0f)
                continue;
            if (params::spec(item.target).group == "AMP ENV")
            {
                // Combine relative routes to the same envelope parameter. An active strike uses its raw pressure; a
                // lifted pad its held level times each place's own fading weight.
                bool seen = false;
                for (std::size_t j = 0; j < i && ! seen; ++j)
                    seen = mappings[j].target == item.target && weights[j] > 0.0f;
                if (seen)
                    continue;
                float range = 0.0f, sum = 0.0f;
                bool uniform = true;
                const float first = pressure01 > 0.0f ? pressure01 : level * weights[i];
                for (std::size_t j = i; j < mappings.size(); ++j)
                    if (mappings[j].target == item.target && weights[j] > 0.0f)
                    {
                        const float amount = pressure01 > 0.0f ? pressure01 : level * weights[j];
                        uniform = uniform && amount == first;
                        range += mappings[j].top01 - mappings[j].bottom01;
                        sum += (mappings[j].top01 - mappings[j].bottom01) * amount;
                    }
                matrix.set(static_cast<int>(t), item.target, source, ModKind::Offset, uniform ? range * first : sum);
            }
            else
                matrix.set(static_cast<int>(t), item.target, source, ModKind::Override,
                           item.bottom01 + level * (item.top01 - item.bottom01), weights[i]);
        }
        active = static_cast<std::uint16_t>(active | bit);
    }
    padMappingsPublished_ = active;
    padMappingsChanged_ = false;
}

int Ribbon::effectivePosition() const noexcept
{
    return contact_ ? position_ : (hold_ && latched_ ? latchedPosition_ : -1);
}

std::uint8_t Ribbon::ledMask() const noexcept
{
    const int p = effectivePosition();
    return model::ribbon::ledMask(mode_, p < 0 ? 0 : p, p >= 0, repeatZones_);
}

double Ribbon::repeatQuartersAt(int position) const noexcept
{
    return model::ribbon::repeatQuarters(model::ribbon::repeatZone(position, repeatZones_), repeatZones_);
}

double Ribbon::repeatIntervalFrames(double bpm) const noexcept
{
    const int p = effectivePosition();
    if (mode_ != Mode::Repeat || p < 0)
        return 0.0;
    const double b = bpm > 0.0 ? bpm : 120.0;
    return repeatQuartersAt(p) * 60.0 / b * sampleRate_;
}

float Ribbon::pitchCents() const noexcept
{
    const int p = effectivePosition();
    return p < 0 ? 0.0f : model::ribbon::pitchCents(p, bottomCents_, topCents_);
}

std::uint16_t Ribbon::repeatTargets(std::uint16_t held) const noexcept
{
    if (repeatPriority_ == RepeatPriority::HeldFirst && held != 0)
        return held;
    std::uint16_t targets = 0;
    switch (applyTo_)
    {
        case ApplyTo::HeldPads: return held;
        case ApplyTo::SelectedTrack: targets = static_cast<std::uint16_t>(1u << selected_); break;
        case ApplyTo::AllTracks: targets = 0xffffu; break;
    }
    return hold_ ? static_cast<std::uint16_t>(targets & held) : targets;
}

void Ribbon::stopRepeats() noexcept
{
    if (mode_ == Mode::Repeat && effectivePosition() >= 0)
    {
        stoppedRepeats_ = 0xffffu; // lifting a pad can redirect REPEAT to a different track
        repeatActive_ = false;
    }
    deferred_ = catchUp_ = 0;
}

int Ribbon::collectHits(const BlockContext& ctx, std::span<notes::NoteEvent, kMaxHits> out,
                        std::span<const notes::NoteEvent> pending) noexcept
{
    const int p = effectivePosition();
    const bool engaged = mode_ == Mode::Repeat && p >= 0;
    for (auto& s : sincePress_)
        s += kBlockFrames;
    if (! ctx.playing) // a quantised press waits for the running transport's grid only
        deferred_ = catchUp_ = 0;
    const auto repeatTracks = static_cast<std::uint16_t>(engaged ? repeatTargets(held_) & ~stoppedRepeats_ : 0);
    const auto fire = static_cast<std::uint16_t>(repeatTracks | deferred_);
    if (fire == 0)
    {
        repeatActive_ = false;
        return 0;
    }
    if (! repeatActive_)
    {
        repeatActive_ = true;
        phase_ = 0.0; // free run: the first repeat one interval after REPEAT became active
    }
    if (engaged)
        lastQuarters_ = repeatQuartersAt(p);
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : 120.0;
    const double quarters = lastQuarters_;
    const double interval = quarters * 60.0 / bpm * sampleRate_;

    int hitFrame = -1;
    double hitAt = 0.0; // the exact hit time in frames from the block start (the phase keeps the fraction)
    double ppf = 0.0;
    if (ctx.playing && ctx.ppqEnd > ctx.ppqStart) // on the pattern's grid, like the sequencer's steps
    {
        const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
        ppf = (p1 - p0) / (ctx.frames > 0 ? ctx.frames : kBlockFrames);
        const double at = gridAfter(p0, quarters);
        if (at < p1 - kEpsPpq)
        {
            hitFrame = frameAt(at, p0, ppf);
            hitAt = (at - p0) / ppf;
        }
    }
    else // stopped: free-running from the activation, rate changes from the last hit
    {
        const double t = interval - phase_;
        hitAt = t < 0.0 ? 0.0 : t;
        if (hitAt < static_cast<double>(kBlockFrames))
            hitFrame = static_cast<int>(hitAt);
    }
    phase_ = hitFrame >= 0 ? static_cast<double>(kBlockFrames) - hitAt : phase_ + kBlockFrames;
    // A grid line in this block plays the late presses too (a catch-up a few frames before it would flam).
    const auto now = static_cast<std::uint16_t>(hitFrame >= 0 ? fire : catchUp_);
    if (now == 0)
        return 0;

    auto heldAtHit = held_;
    if (hold_ && hitFrame >= 0 && heldAtHit != 0 && ! pending.empty())
    {
        auto remaining = heldCount_;
        // The router applies lifts later in this block. At the repeat frame, count only pads still held.
        for (const auto& e : pending)
        {
            if (e.source != notes::NoteSource::Pad || e.frame > hitFrame || e.track >= kTracks ||
                (e.kind != notes::NoteKind::Off && ! e.padReleased))
                continue;
            auto& count = remaining[e.track];
            if (count > 0 && --count == 0)
                heldAtHit = static_cast<std::uint16_t>(heldAtHit & ~(1u << e.track));
        }
    }

    int n = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        if (! (now >> t & 1u))
            continue;
        const auto ti = static_cast<std::size_t>(t);
        const auto bit = static_cast<std::uint16_t>(1u << t);
        const bool first = (deferred_ & bit) != 0, late = hitFrame < 0;
        const bool isHeld = (heldAtHit & bit) != 0;
        if (hold_ && ! first && ! isHeld)
            continue;
        // the pad's own hit is that note (no flam); a quantised press has none, and unheld targets have no pad hit
        if (! first && isHeld && sincePress_[ti] - kBlockFrames + hitFrame < 0.5 * interval)
            continue;
        notes::NoteEvent& e = out[static_cast<std::size_t>(n++)];
        e = notes::NoteEvent {};
        e.track = static_cast<std::uint8_t>(t);
        const int pr = pressure_[ti];
        if (isHeld || first)
        {
            e.velocity = static_cast<std::uint8_t>(pr >= 0 ? (pr > 0 ? pr : 1) : (velocity_[ti] > 0 ? velocity_[ti] : 1));
            e.semitones = semitones_[ti]; // the held pad's scale note (0 in PLAY / SLICE)
            e.drumNote = drumNotes_[ti];
            e.locks = (sliceMask_ & bit) != 0 ? &sliceLock_[ti] : nullptr;
        }
        else
        {
            e.velocity = static_cast<std::uint8_t>(velocity_[ti] > 0 ? velocity_[ti] : 100);
            e.semitones = 0;
            e.locks = nullptr;
        }
        e.kind = notes::NoteKind::On;
        e.source = notes::NoteSource::Repeat;
        e.frame = static_cast<std::uint8_t>(late ? 0 : hitFrame);
        e.ducks = false; // the router sets it
        if (first)
        {
            const double line = late ? catchUpPpq_[ti] : ctx.ppqStart + hitAt * ppf;
            if (late) // recorded on its line (the sequencer places a hit at frame + recordFrames)
                e.recordFrames = static_cast<std::int32_t>(std::lround((line - ctx.ppqStart) / ppf));
            // the next repeat is one interval after the line, never skipped as a flam
            sincePress_[ti] = static_cast<double>(kBlockFrames) - (late ? (line - ctx.ppqStart) / ppf : hitAt);
            deferred_ = static_cast<std::uint16_t>(deferred_ & ~bit);
            catchUp_ = static_cast<std::uint16_t>(catchUp_ & ~bit);
        }
    }
    return n;
}

void Ribbon::observe(std::span<const notes::NoteEvent> events, const notes::PadState& pads) noexcept
{
    for (const auto& e : events)
    {
        if (e.source != notes::NoteSource::Pad || e.track >= kTracks)
            continue;
        const auto t = static_cast<std::size_t>(e.track);
        if (e.kind == notes::NoteKind::On)
        {
            stoppedRepeats_ = static_cast<std::uint16_t>(stoppedRepeats_ & ~(1u << t));
            sliceMask_ = static_cast<std::uint16_t>(sliceMask_ & ~(1u << t)); // the instrument keeps this hit's slice
            if (heldCount_[t] < 255)
                ++heldCount_[t];
            velocity_[t] = e.velocity;
            semitones_[t] = e.semitones;
            drumNotes_[t] = e.drumNote;
            pressure_[t] = -1;
            sincePress_[t] = static_cast<double>(kBlockFrames - e.frame); // at the end of this block
        }
        else if ((e.kind == notes::NoteKind::Off || e.padReleased) && heldCount_[t] > 0)
            --heldCount_[t];
    }
    std::uint16_t held = 0;
    for (int t = 0; t < kTracks; ++t)
        if (heldCount_[static_cast<std::size_t>(t)] > 0)
            held = static_cast<std::uint16_t>(held | (1u << t));
    held_ = held;
    setSelectedTrack(pads.selected);

    std::uint16_t targets = 0;
    if (effectivePosition() >= 0 && mode_ != Mode::Repeat)
    {
        switch (arpArmed() ? ApplyTo::SelectedTrack : applyTo_)
        {
            case ApplyTo::HeldPads:
                if (hold_)
                    sticky_ = static_cast<std::uint16_t>(sticky_ | held_); // they keep the value under HOLD
                targets = static_cast<std::uint16_t>(held_ | (hold_ ? sticky_ : 0));
                break;
            case ApplyTo::SelectedTrack: targets = static_cast<std::uint16_t>(1u << selected_); break;
            case ApplyTo::AllTracks: targets = 0xFFFF; break;
        }
    }
    if (targets != targets_)
        changed();
    targets_ = targets;
}

int Ribbon::wanted(std::array<Out, kMaxOut>& out) const noexcept
{
    const int p = effectivePosition();
    if (p < 0)
        return 0;
    if (mode_ == Mode::Pitch)
    {
        out[0] = {pitchId_, pitchOffset01(model::ribbon::pitchCents(p, bottomCents_, topCents_)), false};
        return 1;
    }
    if (mode_ != Mode::User1 && mode_ != Mode::User2)
        return 0;
    const auto& set = items_[mode_ == Mode::User1 ? 0 : 1];
    int n = 0;
    for (const auto& it : set)
    {
        if (it.target >= kNoDest)
            continue;
        bool dup = false; // two items on one target: the first wins
        for (int j = 0; j < n && ! dup; ++j)
            dup = out[static_cast<std::size_t>(j)].dest == it.target;
        if (! dup)
            out[static_cast<std::size_t>(n++)] = {it.target,
                                                  smoothingBank_ == userBank()
                                                      ? mapped_[static_cast<std::size_t>(&it - set.data())]
                                                      : model::ribbon::userValue(p, it.bottom01, it.top01),
                                                  true};
    }
    return n;
}
void Ribbon::cancelPerformance() noexcept
{
    blocked_ = blocked_ || contact_;
    contact_ = false;
    // Cancel the latched position. The physical HOLD switch stays enabled until MODE or HOLD changes.
    smoothingBank_ = -1;
    releaseAll();
    ++gesture_;
}

void Ribbon::setBank(int set, const RibbonBank& bank) noexcept
{
    if (set < 0 || set >= model::kRibbonUserSets)
        return;
    auto& a = arp_[static_cast<std::size_t>(set)];
    auto next = model::touch::sanitize(bank.arp);
    if (userBank() == set && (a[model::touch::Enabled] != next[model::touch::Enabled] ||
                              a[model::touch::Source] != next[model::touch::Source]))
        cancelPerformance();
    a = next;
    arpRoot_[static_cast<std::size_t>(set)] = bank.arpRoot;
    // An arp edit arrives as a whole bank. Keep ongoing mapping ramps at their current values.
    if (items_[static_cast<std::size_t>(set)] == bank.items)
        return;
    for (int i = 0; i < model::kRibbonItems; ++i)
        setItem(set, i, bank.items[static_cast<std::size_t>(i)]);
    if (set == userBank())
        smoothingBank_ = -1;
}

void Ribbon::advanceUser() noexcept
{
    const int bank = userBank(), p = effectivePosition();
    if (bank < 0 || p < 0)
    {
        smoothingBank_ = -1;
        return;
    }
    for (int i = 0; i < model::kRibbonItems; ++i)
    {
        const auto& row = item(bank, i);
        if (row.target == kNoDest && ! row.fx)
            continue;
        const float t = model::touch::curve(static_cast<float>(p) / kMaxLevel, row.curve);
        const float desired = row.bottom01 + (row.top01 - row.bottom01) * t;
        float& v = mapped_[static_cast<std::size_t>(i)];
        const float amount =
            row.smoothMs > 0 && smoothingBank_ == bank
                ? static_cast<float>(kBlockFrames / (kBlockFrames + 0.001 * sampleRate_ * row.smoothMs))
                : 1.0f;
        if (v != desired)
        {
            v = amount >= 1.0f || std::fabs(v - desired) < 0.0001f ? desired : v + amount * (desired - v);
            dirty_ = true;
        }
    }
    smoothingBank_ = bank;
}

bool Ribbon::mapFx(int track, int slot, params::midifx::Type type, params::midifx::Values& values) const noexcept
{
    namespace fx = params::midifx;
    const int bank = userBank();
    if (bank < 0 || ! (targets_ & (1u << track)) || effectivePosition() < 0)
        return false;
    bool any = false;
    for (int i = 0; i < model::kRibbonItems; ++i)
    {
        const auto x = item(bank, i).fx;
        if (x.slot != slot || x.type != type || ! fx::shown(type, x.knob, values))
            continue;
        const auto& spec = fx::def(type)->values[static_cast<std::size_t>(x.knob)];
        const float t = type == fx::Type::Arp && x.knob == fx::arp::Rate ? 1.0f - mapped(i) : mapped(i);
        values[static_cast<std::size_t>(x.knob)] =
            spec.lo + static_cast<int>(std::lround(t * static_cast<float>(spec.hi - spec.lo)));
        any = true;
    }
    return any;
}
void Ribbon::exchangeTracks(int a, int b) noexcept
{
    a &= kTracks - 1;
    b &= kTracks - 1;
    if (a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    auto x = [i, j](auto& arr) noexcept { std::swap(arr[i], arr[j]); };
    x(heldCount_), x(velocity_), x(semitones_), x(drumNotes_), x(pressure_), x(sincePress_), x(catchUpPpq_), x(sliceValues_);
    x(sliceLock_), x(pub_), x(pubCount_), x(bend_), x(bendPub_), x(padMappingLevel_), x(padMappingWeight_);
    for (auto k : {i, j}) // each slice lock points into its own values
        sliceLock_[k].values = sliceValues_[k].data();
    for (auto* m : {&held_, &sticky_, &targets_, &stoppedRepeats_, &deferred_, &catchUp_, &sliceMask_, &pubMask_,
                    &retry_, &bendMask_, &bendPubMask_, &padMappingsPublished_})
        *m = exchangeBits(*m, a, b);
    changed();
}

} // namespace engine::mod
