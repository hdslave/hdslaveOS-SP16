// TWO BAND: streaming adaptation of tristantinus's SP-16 APP LockedTwoBand design.
// The head supplies a continuous stereo stream, including region boundaries, reverse and loop seams. Keep a
// bounded history instead of preparing a second copy of every sample. Both bands follow one source clock and
// the same hit markers, but align their overlapping grains independently. No allocation or locks while playing.
#include "dsp/stretch/TimeStretcher.h"

#include "dsp/stretch/StretchKernels.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace dsp::stretch
{
namespace
{
// Rebase by a whole ring on long loops. The A9 converts 32-bit frame numbers directly in VFP.
using Frame = std::int32_t;
constexpr int kTile = 256;
constexpr int kBatchFrames = 32;
constexpr int kGuard = 2 * kTile;
constexpr int kAhead = 8192;
constexpr int kBassHop = 2048, kTrebleHop = 1024;
constexpr int kBassSearch = 1400, kTrebleSearch = 384;
// At most two hops at 4x consumption and 0.5x pitch, plus the search radius, behind the clock.
// Reserve the rest for lookahead so slow playback pitched up an octave can finish the bass overlap.
constexpr int kRing = 32768;
static_assert(kRing > 7 * kBassHop + kBassSearch + kAhead);
static_assert(kRing / 2 > 7 * kTrebleHop + 2 * kTrebleSearch + kAhead);
constexpr Frame kNoHit = std::numeric_limits<Frame>::max();

struct Stereo
{
    float l, r;
    Stereo operator+(Stereo b) const noexcept { return {l + b.l, r + b.r}; }
    Stereo operator-(Stereo b) const noexcept { return {l - b.l, r - b.r}; }
    Stereo operator*(float g) const noexcept { return {l * g, r * g}; }
};

template <int Size> struct BandData
{
    Stereo samples[Size];
    Stereo& at(Frame i) noexcept { return samples[i & (Size - 1)]; }
    Stereo at(Frame i) const noexcept { return samples[i & (Size - 1)]; }
    Stereo interpolate(double pos, Frame start) const noexcept
    {
        const Frame i = static_cast<Frame>(pos);
        return interpolate(i, static_cast<float>(pos - static_cast<double>(i)), start);
    }
    Stereo interpolate(Frame i, float t, Frame start) const noexcept
    {
        const Stereo a = at(i), b = at(i + 1);
        if constexpr (Size == kRing / 2)
        {
            // Cubic interpolation reduces the loss of high frequencies at fractional
            // positions. Keep the leading tap on this side of the hit marker.
            const auto prev = i > start ? samples[(i - 1) & (Size - 1)] : a;
            const auto next = samples[(i + 2) & (Size - 1)];
            const auto d = b - a;
            const auto slope = (b - prev) * 0.5f;
            const auto curve = (next - prev) * 0.5f - d * 1.5f;
            return a + (slope + (d - slope + curve * (t - 1.0f)) * t) * t;
        }
        return a + (b - a) * t;
    }
    Stereo read(double pos, Frame end) const noexcept
    {
        if (pos >= static_cast<double>(end))
            return {};
        const Frame i = static_cast<Frame>(pos);
        const auto a = samples[i & (Size - 1)];
        const Stereo b = i + 1 < end ? samples[(i + 1) & (Size - 1)] : a;
        return a + (b - a) * static_cast<float>(pos - static_cast<double>(i));
    }
};

// Two cascaded 150 Hz poles forward, then backward. For the reverse pass include two tiles of the future so
// truncating the filter tail has negligible effect at a tile boundary. The residual reconstructs the original.
class Splitter
{
public:
    void prepare(double rate) noexcept
    {
        pole_ = static_cast<float>(std::exp(-2.0 * kernels::kPiD * 150.0 / rate));
        decay_ = std::pow(pole_, static_cast<float>(kTile));
        coupling_ = kTile * (1.0f - pole_);
        // Responses of one and two cascaded poles to a unit impulse. Accumulate
        // the next reverse pass's initial state while the forward data is hot.
        float weight = 1.0f - pole_;
        for (int i = 0; i < kTile; ++i)
        {
            weightA_[i] = weight;
            weightB_[i] = weight * (1.0f - pole_) * static_cast<float>(i + 1);
            weight *= pole_;
        }
        minGap_ = static_cast<Frame>(0.040 * rate);
    }

    void reset() noexcept
    {
        written = ready = head_ = tail_ = 0;
        first_ = second_ = warmA_ = warmB_ = nextA_ = nextB_ = {};
        previous_ = {};
        edge_ = prevEdge_ = olderEdge_ = 0.0f;
        level_ = 0.0f;
        initialPeak_ = 0.0f;
        prevSound_ = false;
        last_ = -minGap_;
    }

    void push(const float* left, const float* right, int n) noexcept
    {
        // Tiles divide both rings, so an input run needs no wrapping or bounds checks inside the loop.
        while (n > 0)
        {
            const int count = std::min(n, kTile - (written & (kTile - 1)));
            auto* raw = &high.at(written);
            auto* f = forward_ + (written & (4 * kTile - 1));
            Stereo a = first_, b = second_, prev = previous_;
            const int at = written & (kTile - 1);
            Stereo nextA = nextA_, nextB = nextB_;
            float peak = edge_, level = level_;
            for (int i = 0; i < count; ++i)
            {
                const Stereo x {left[i], right[i]};
                raw[i] = x;
                f[i] = filter(x, a, b);
                nextA = nextA + f[i] * weightA_[at + i];
                nextB = nextB + f[i] * weightB_[at + i];
                peak = std::max(peak, slope(x, prev));
                level = std::max(level, std::abs(x.l) + std::abs(x.r));
                prev = x;
            }
            nextA_ = nextA;
            nextB_ = nextB;
            first_ = a;
            second_ = b;
            previous_ = prev;
            edge_ = peak;
            level_ = level;
            left += count;
            right += count;
            written += count;
            n -= count;
            if ((written & (kTile - 1)) == 0)
                finishTile();
        }
    }

    Frame next() const noexcept { return head_ != tail_ ? hits_[head_ & (kMarkers - 1)] : kNoHit; }
    void pop() noexcept { ++head_; }

    void rebase() noexcept
    {
        written -= kRing;
        ready -= kRing;
        last_ = std::max(-minGap_, last_ - kRing);
        for (unsigned i = head_; i != tail_; ++i)
            hits_[i & (kMarkers - 1)] -= kRing;
    }

    BandData<kRing> low;
    BandData<kRing / 2> high;
    Frame written = 0, ready = 0;

private:
    Stereo filter(Stereo x, Stereo& a, Stereo& b) const noexcept
    {
        a = x + (a - x) * pole_;
        b = a + (b - a) * pole_;
        return b;
    }

    void finishTile() noexcept
    {
        detect();
        // The backward filter uses two tiles of lookahead. Reuse the previous tile's
        // zero-state response. Through N samples the two poles carry a by p^N and b
        // by p^N * (b + N * (1-p) * a). This avoids scanning both lookahead tiles again.
        // Continue the last forward sample beyond the lookahead. Zero padding would
        // modulate even DC at each boundary once the two bands move independently.
        Stereo a = nextA_ + second_ * decay_;
        Stereo b = nextB_ + second_ * ((1.0f + coupling_) * decay_);
        const auto savedA = warmA_, savedB = warmB_;
        warmA_ = nextA_;
        warmB_ = nextB_;
        nextA_ = nextB_ = {};
        if (written <= kGuard)
            return;
        b = savedB + (b + a * coupling_) * decay_;
        a = savedA + a * decay_;
        const auto* f = forward_ + (ready & (4 * kTile - 1));
        auto* bass = &low.at(ready);
        auto* treble = &high.at(ready);
        for (int i = kTile; i-- > 0;)
        {
            bass[i] = filter(f[i], a, b);
            treble[i] = treble[i] - bass[i];
        }
        ready += kTile;
    }

    static float slope(Stereo a, Stereo b) noexcept
    {
        return std::abs(a.l - b.l) + std::abs(a.r - b.r);
    }

    void detect() noexcept
    {
        // A new attack has a much steeper edge than the preceding audio. Looking only at
        // level mistakes a sustained bass note beating against the kick for another attack.
        // The last two tiles are still raw, even at a ring boundary.
        const Frame start = written - kTile;
        const bool sound = level_ > 0.0f;
        const float threshold = 3.0f * std::max(prevEdge_, olderEdge_) + 1.0e-6f;
        if (tail_ - head_ < kMarkers)
        {
            if (! sound && prevSound_ && start >= 2 * kTile && start - last_ > kTile)
            {
                Frame stop = start;
                while (stop > start - kTile && high.at(stop - 1).l == 0.0f && high.at(stop - 1).r == 0.0f)
                    --stop;
                hits_[tail_++ & (kMarkers - 1)] = stop;
            }
            else if (sound && (! prevSound_ || (edge_ > threshold && edge_ > 0.06f * level_)))
            {
                // Cut at the leading edge, not at the loudest sample several frames into it.
                Frame hit = start;
                if (! prevSound_)
                {
                    while (hit < written && high.at(hit).l == 0.0f && high.at(hit).r == 0.0f)
                        ++hit;
                    // A soft lead-in in the first tile must not hide a following drum hit.
                    if (start == 0 && edge_ > 0.06f * level_)
                    {
                        Frame strong = hit;
                        Stereo prev {};
                        while (strong < written && slope(high.at(strong), prev) < edge_ * 0.0625f)
                            prev = high.at(strong++);
                        if (strong - hit > 8)
                            hit = strong;
                    }
                }
                else
                    while (hit < written && slope(high.at(hit), high.at(hit - 1)) <= threshold)
                        ++hit;
                // A soft first tile should not consume the 40 ms retrigger guard.
                // Keep its own marker, then allow a much stronger attack to supersede it.
                if (start == 0)
                    initialPeak_ = edge_;
                const bool afterLead = start > 0 && last_ >= 0 && last_ < kTile &&
                                       edge_ > 12.0f * initialPeak_ && hit - last_ > 8;
                if (hit > 0 && hit < written && (hit - last_ > minGap_ || afterLead))
                {
                    hits_[tail_++ & (kMarkers - 1)] = hit;
                    last_ = hit;
                }
            }
        }
        olderEdge_ = prevEdge_;
        prevEdge_ = edge_;
        edge_ = 0.0f;
        prevSound_ = sound;
        level_ = 0.0f;
    }

    static constexpr int kMarkers = 64;
    Frame hits_[kMarkers], minGap_ = 0, last_ = 0;
    unsigned head_ = 0, tail_ = 0;
    float pole_ = 0.0f, edge_ = 0.0f, prevEdge_ = 0.0f, olderEdge_ = 0.0f;
    float level_ = 0.0f, initialPeak_ = 0.0f;
    bool prevSound_ = false;
    Stereo previous_{};
    float decay_ = 0, coupling_ = 0;
    float weightA_[kTile], weightB_[kTile];
    Stereo nextA_{}, nextB_{}, warmA_{}, warmB_{}, first_{}, second_{}, forward_[4 * kTile];
};

// Normalised stereo correlation. Cache the continuation and a decimated strip around the next nominal
// position. Adjacent candidates share all but one point. Spread the dot products across the remaining batches.
template <int Hop, int Radius> class Band
{
    using Data = BandData<Hop == kBassHop ? kRing : kRing / 2>;
    static constexpr int kStep = Hop / 256;
    static constexpr int kCount = 2 * Radius / kStep + 1;
    static constexpr int kPoints = 128;

public:
    void prepare() noexcept
    {
        for (int i = 0; i < Hop; ++i)
            window_[i] = 0.5f - 0.5f * std::cos(kernels::kPi * static_cast<float>(i) / Hop);
    }

    void restart(Frame at, bool cheap) noexcept
    {
        start_ = at;
        current_ = static_cast<double>(at);
        phase_ = 0;
        searching_ = false;
        late_ = false;
        single_ = true;
        step_ = kStep;
        points_ = cheap ? kPoints / 2 : kPoints;
    }

    void rebase() noexcept
    {
        start_ = std::max(0, start_ - kRing);
        current_ -= kRing;
        if (! single_)
            previous_ -= kRing;
        if (searching_ && phase_ >= Hop / 2)
            origin_ -= kRing;
    }

    int untilBatch() const noexcept { return kBatchFrames - (phase_ & (kBatchFrames - 1)); }

    void render(const Data& data, double clock, double speed, double pitch, Frame end, Stereo* dst, int n) noexcept
    {
        if (phase_ == Hop)
        {
            previous_ = current_;
            // A sudden tempo change can put the previous prediction outside this hop's search range.
            const double chosen = searching_ ? refined() : current_;
            const int radius = step_ * (kCount / 2);
            current_ = std::abs(chosen - clock) <= radius + 1 && chosen >= static_cast<double>(start_) &&
                               chosen < static_cast<double>(end)
                           ? chosen
                           : clock;
            single_ = current_ == previous_;
            phase_ = 0;
        }
        if (phase_ == Hop / 2)
        {
            // At launch a fast clock can outrun the filtered lead. Let the
            // next quarter-hop of input arrive before matching that grain.
            late_ = clock + speed * (Hop / 2) >= static_cast<double>(end);
            searching_ = false;
        }
        const int remaining = late_ ? Hop / 4 : Hop / 2;
        if (phase_ == Hop - remaining)
            startSearch(data, clock + speed * remaining, current_ + pitch * remaining, pitch - speed, end);
        if (phase_ >= Hop / 2 && searching_ && (phase_ & (kBatchFrames - 1)) == 0)
        {
            const int progress = (phase_ + kBatchFrames - Hop + remaining) * kCount;
            advanceSearch(late_ ? progress / (Hop / 4) : progress / (Hop / 2));
        }

        // Most runs lie entirely inside the ring. Keep boundary handling and the first
        // grain out of their interpolation loop.
        const double furthest = single_ ? current_ : std::max(current_, previous_);
        const bool interior = furthest + n * pitch + kTurn < static_cast<double>(end - 1);
        if (interior && single_ && (pitch == 1.0 || pitch == 2.0) &&
            current_ == static_cast<Frame>(current_))
        {
            // The launch grain and exact continuations often fall on whole
            // samples. Avoid four-tap interpolation when only one tap is used.
            const Frame stride = static_cast<Frame>(pitch);
            Frame at = static_cast<Frame>(current_);
            for (int i = 0; i < n; ++i, at += stride)
            {
                const Stereo y = data.at(at);
                if constexpr (Hop == kBassHop)
                    dst[i] = y;
                else
                    dst[i] = dst[i] + y;
            }
            current_ = at;
        }
        // Reusing a fraction is exact only if adding and removing the
        // whole advance preserves it, including at powers of two.
        else if (interior && (pitch == 1.0 || pitch == 0.5 || pitch == 2.0) &&
                 current_ + n * pitch - n * pitch == current_ &&
                 (single_ || previous_ + n * pitch - n * pitch == previous_))
        {
            if (pitch == 0.5)
                mixFixed<1>(data, dst, n);
            else if (pitch == 1.0)
                mixFixed<2>(data, dst, n);
            else
                mixFixed<4>(data, dst, n);
        }
        else if (interior)
            mix<true>(data, pitch, end, dst, n);
        else
            mix<false>(data, pitch, end, dst, n);
        phase_ += n;
    }

private:
    // When a fast grain runs ahead, turn it around before the next attack instead of
    // jumping to silence. Ease the turn over a short interval so the slope is continuous.
    static constexpr double kTurn = 24.0;
    template <bool Interior>
    Stereo play(const Data& data, double pos, Frame end) const noexcept
    {
        if constexpr (Interior)
            return data.interpolate(pos, start_);
        const double limit = static_cast<double>(end - 1);
        // A partial batch must use the same taps as a long interior batch at this position.
        if (pos <= limit - kTurn)
            return data.interpolate(pos, start_);
        double d = std::abs(limit - pos);
        if (d < kTurn && limit - static_cast<double>(start_) >= kTurn)
        {
            const double u = d / kTurn;
            d *= u * (2.0 - u);
        }
        const double p = limit - d;
        const double available = p - static_cast<double>(start_);
        if (pos > limit && available <= 0.0)
            return {};
        const auto y = p < limit - 1.0 ? data.interpolate(p, start_) : data.read(p, end);
        if (pos <= limit)
            return y;
        const double taper = std::min(128.0, limit - static_cast<double>(start_));
        return y * static_cast<float>(std::min(1.0, available / taper));
    }

    // Whole or half-sample increments repeat at most two fractional offsets.
    // Indices are in half frames. Only the octave down uses both offsets.
    template <int HalfSteps> void mixFixed(const Data& data, Stereo* dst, int n) noexcept
    {
        const Frame a = static_cast<Frame>(2 * current_), b = static_cast<Frame>(2 * previous_);
        const float t[2] = {static_cast<float>(current_ - a / 2), static_cast<float>(current_ + 0.5 - (a + 1) / 2)};
        const float u[2] = {static_cast<float>(previous_ - b / 2), static_cast<float>(previous_ + 0.5 - (b + 1) / 2)};
        for (int i = 0; i < n; ++i)
        {
            const int offset = i * HalfSteps;
            Stereo y = data.interpolate((a + offset) / 2, t[offset & 1], start_);
            if (! single_)
            {
                const auto tail = data.interpolate((b + offset) / 2, u[offset & 1], start_);
                y = tail + (y - tail) * window_[phase_ + i];
            }
            if constexpr (Hop == kBassHop)
                dst[i] = y;
            else
                dst[i] = dst[i] + y;
        }
        current_ += n * HalfSteps * 0.5;
        if (! single_)
            previous_ += n * HalfSteps * 0.5;
    }

    template <bool Interior>
    void mix(const Data& data, double pitch, Frame end, Stereo* dst, int n) noexcept
    {
        double a = current_, b = previous_;
        for (int i = 0; i < n; ++i)
        {
            Stereo y = play<Interior>(data, a, end);
            if (! single_)
            {
                const auto tail = play<Interior>(data, b, end);
                y = tail + (y - tail) * window_[phase_ + i];
                b += pitch;
            }
            if constexpr (Hop == kBassHop)
                dst[i] = y;
            else
                dst[i] = dst[i] + y;
            a += pitch;
        }
        current_ = a;
        previous_ = b;
    }

    void startSearch(const Data& data, double target, double natural, double drift, Frame end) noexcept
    {
        searching_ = false;
        step_ = kStep;
        // An exact continuation inside the allowed search is already a perfect match.
        // It needs neither the correlation pass nor two identical reads during the overlap.
        const double room = kAhead - kGuard - kTile - 2 * Hop * drift;
        if ((std::abs(target - natural) <= Radius && natural - target <= room) ||
            target >= static_cast<double>(end) || natural >= static_cast<double>(end))
            return;
        // Use the side signal if the channels cancel in the mid. The channels always share one
        // alignment. Borrow the candidate buffer for the side samples until the choice is made.
        float midEnergy = 0.0f, sideEnergy = 0.0f;
        for (int k = 0; k < points_; ++k)
        {
            const auto x = data.read(natural + k * kStep, end);
            reference_[k] = x.l + x.r;
            strip_[k] = x.l - x.r;
            midEnergy += reference_[k] * reference_[k];
            sideEnergy += strip_[k] * strip_[k];
        }
        if (midEnergy == 0.0f && sideEnergy == 0.0f)
            return;
        const bool side = midEnergy < 0.01f * sideEnergy;
        if (side)
            std::copy_n(strip_, points_, reference_);
        // Below the crossover the high band still carries part of the bass. Let it
        // find the same cycle instead of fading against a short, out-of-phase match.
        length_ = points_;
        if constexpr (Hop == kTrebleHop)
        {
            float slope = 0.0f;
            for (int k = 1; k < points_; ++k)
            {
                const float d = reference_[k] - reference_[k - 1];
                slope += d * d;
            }
            if (slope < 0.006f * (side ? sideEnergy : midEnergy))
            {
                step_ *= 2;
                length_ /= 2;
                for (int k = 0; k < length_; ++k)
                    reference_[k] = reference_[2 * k];
            }
        }
        const int radius = step_ * (kCount / 2);
        lastCandidate_ = static_cast<int>((radius + room) / step_);
        origin_ = target - radius;
        const int count = kCount + length_ - 1;
        const int span = (count - 1) * step_;
        const Frame first = static_cast<Frame>(origin_);
        // Integer strides retain the same fractional offset throughout the
        // strip if the last position can represent it without rounding.
        if (origin_ >= start_ && first + span + 1 < end && origin_ + span - span == origin_)
        {
            const float t = static_cast<float>(origin_ - first);
            for (int k = 0; k < count; ++k)
            {
                const Frame pos = first + k * step_;
                const auto a = data.at(pos);
                const auto x = t == 0.0f ? a : a + (data.at(pos + 1) - a) * t;
                strip_[k] = side ? x.l - x.r : x.l + x.r;
            }
        }
        else
            for (int k = 0; k < count; ++k)
            {
                const double p = origin_ + k * step_;
                const auto x = p < static_cast<double>(start_) ? Stereo{} : data.read(p, end);
                strip_[k] = side ? x.l - x.r : x.l + x.r;
            }
        // Each alignment advances by one decimated sample. Sum the first window once, then
        // replace just its outgoing sample. Double precision keeps quiet passages after a hit stable.
        energy_ = 0.0;
        for (int k = 0; k < length_; ++k)
            energy_ += static_cast<double>(strip_[k] * strip_[k]);
        best_ = kCount / 2;
        bestScore_ = 0.0f;
        candidate_ = 0;
        searching_ = true;
    }

    void advanceSearch(int until) noexcept
    {
        constexpr int kBatch = (kCount * kBatchFrames + Hop / 4 - 1) / (Hop / 4);
        float dots[kBatch];
        const int n = until - candidate_;
        kernels::dotRun(strip_ + candidate_, 1, reference_, length_, dots, n);
        for (int i = 0; i < n; ++i, ++candidate_)
        {
            const float* x = strip_ + candidate_;
            if (candidate_ > 0)
                energy_ += static_cast<double>(x[length_ - 1] * x[length_ - 1]) - static_cast<double>(x[-1] * x[-1]);
            const double pos = origin_ + candidate_ * step_;
            scores_[candidate_] = 0;
            if (candidate_ > lastCandidate_ || pos < static_cast<double>(start_) || dots[i] <= 0.0f || energy_ <= 0.0)
                continue;
            const float score = dots[i] * dots[i] / (static_cast<float>(energy_) + 1.0e-9f);
            scores_[candidate_] = score;
            // A boundary winner lacks one neighbour for interpolation. A slightly
            // out-of-tune match there can repeat the same phase error every hop.
            if (score > bestScore_ && candidate_ > 0 && candidate_ + 1 < kCount)
            {
                bestScore_ = score;
                best_ = candidate_;
            }
        }
    }

    // Interpolate the peak rather than accumulating a different rounding error on each side of the crossover.
    double refined() const noexcept
    {
        double offset = best_;
        if (best_ > 0 && best_ < kCount - 1)
        {
            const float l = scores_[best_ - 1], r = scores_[best_ + 1];
            const float curvature = (bestScore_ - l) + (bestScore_ - r);
            // A discarded boundary candidate may exceed the interior winner.
            // Only interpolate a local maximum, so the shift stays within half a step.
            if (curvature > 0.0f && l <= bestScore_ && r <= bestScore_)
                offset += 0.5 * static_cast<double>((r - l) / curvature);
        }
        return origin_ + offset * step_;
    }

    double current_ = 0, previous_ = 0, origin_ = 0, energy_ = 0;
    int best_ = 0, lastCandidate_ = 0;
    int step_ = kStep, length_ = kPoints;
    float scores_[kCount];
    Frame start_ = 0;
    float bestScore_ = 0;
    int phase_ = 0, points_ = kPoints, candidate_ = 0;
    bool single_ = true, searching_ = false, late_ = false;
    float window_[Hop], reference_[kPoints], strip_[kCount + kPoints];
};

class TwoBandStretcher final : public TimeStretcher
{
public:
    void prepare(double rate, int, int channels) override
    {
        const double fs = rate > 0 && std::isfinite(rate) ? rate : 44100.0;
        stereo_ = channels >= 2;
        split_.prepare(fs);
        bass_.prepare();
        treble_.prepare();
        fade_ = std::max(1.0, 0.005 * fs);
        reset();
    }

    void reset() noexcept override
    {
        split_.reset();
        clock_ = 0;
        lead_ = kGuard + kTile;
        direct_ = true;
        cheap_ = pendingCheap_;
        restart(0);
    }
    bool hasQualityTiers() const noexcept override { return true; }
    void setQuality(int tier) noexcept override { pendingCheap_ = tier > 0; }
    int latencySamples() const noexcept override { return 0; }
    void setRatios(double time, double pitch) noexcept override
    {
        speed_ = std::isfinite(time) ? 1.0 / std::clamp(time, 0.25, 4.0) : 1.0;
        pitch_ = std::isfinite(pitch) ? std::clamp(pitch, 0.5, 2.0) : 1.0;
        // Cover a full grain at its playback pitch by the first half-hop.
        // At high speed build the source lead over the following quarter-hop too.
        growth_ = static_cast<int>(std::ceil(std::max(0.5 * speed_, 2.0 * pitch_ - speed_)));
    }

    // Grow the lookahead gradually so a pad hit doesn't have to process the full search history at once.
    int framesNeeded(int n) const noexcept override
    {
        if (n <= 0)
            return 0;
        if (direct_ && speed_ == 1.0 && pitch_ == 1.0)
            return n;
        const Frame last = static_cast<Frame>(clock_ + n * speed_) + std::min(kAhead, lead_ + growth_ * n);
        return static_cast<int>(std::max<Frame>(0, last - split_.written));
    }

    int process(const float* const* in, int frames, float* const* out, int n) noexcept override
    {
        if (n <= 0)
            return 0;
        // Until the first actual stretch, keep the source bit-exact and avoid priming two
        // filters and both searches. Once primed, the ring owns the lookahead until reset.
        if (direct_ && speed_ == 1.0 && pitch_ == 1.0 && frames == n)
        {
            for (int c = 0; c < (stereo_ ? 2 : 1); ++c)
                std::copy_n(in[c], n, out[c]);
            return n;
        }
        direct_ = false;
        int fed = 0;
        Stereo block[kBatchFrames];
        for (int i = 0; i < n;)
        {
            lead_ = std::min(kAhead, lead_ + growth_);
            const Frame need = static_cast<Frame>(clock_) + lead_;
            const int add = std::min(frames - fed, need - split_.written);
            if (add > 0)
            {
                split_.push(in[0] + fed, in[stereo_ ? 1 : 0] + fed, add);
                fed += add;
            }
            if (clock_ >= static_cast<double>(split_.next()))
            {
                restart(split_.next());
                split_.pop();
            }
            const Frame hit = split_.next();
            const Frame end = std::min(hit, split_.ready);
            // Both bands start together. Stop at a search batch, newly available tile,
            // attack or ring wrap so different host block sizes use identical data.
            int count = std::min(n - i, bass_.untilBatch());
            const Frame nextTile = (split_.written & ~(kTile - 1)) + kTile;
            const Frame boundary = std::min(hit, 2 * kRing);
            const double last = clock_ + count * speed_;
            // last is exclusive. When a batch ends exactly at a tile or
            // hit, the next batch already handles that boundary.
            if (last > boundary || last + std::min(kAhead, lead_ + growth_ * count) > nextTile)
            {
                double at = clock_;
                int k = 1;
                for (; k < count; ++k)
                {
                    at += speed_;
                    if (at >= boundary || static_cast<Frame>(at) + std::min(kAhead, lead_ + growth_ * k) >= nextTile)
                        break;
                }
                count = k;
            }
            lead_ = std::min(kAhead, lead_ + growth_ * (count - 1));
            bass_.render(split_.low, clock_, speed_, pitch_, end, block, count);
            treble_.render(split_.high, clock_, speed_, pitch_, end, block, count);
            // Bring the bands back to the same waveform just before the next hit.
            const double fadeFrames = fade_ * speed_;
            const bool blend = end == hit && static_cast<double>(end - piece_) > fade_ * 4.0 &&
                               static_cast<double>(end) - last < fadeFrames;
            for (int j = 0; j < count; ++j)
            {
                Stereo y = block[j];
                const double left = static_cast<double>(end) - clock_;
                if (blend && left < fadeFrames)
                {
                    const double pos = static_cast<double>(end) - left * pitch_ / speed_;
                    const auto next = split_.low.read(pos, end) + split_.high.read(pos, end);
                    const float t = static_cast<float>(1.0 - left / fadeFrames);
                    y = y + (next - y) * (t * t * (3.0f - 2.0f * t));
                }
                out[0][i + j] = y.l;
                if (stereo_)
                    out[1][i + j] = y.r;
                clock_ += speed_;
            }
            i += count;
            // Rebase on the same sample for every host block size.
            if (clock_ >= 2 * kRing)
            {
                clock_ -= kRing;
                piece_ = std::max(0, piece_ - kRing);
                split_.rebase();
                bass_.rebase();
                treble_.rebase();
            }
        }
        if (fed < frames)
            split_.push(in[0] + fed, in[stereo_ ? 1 : 0] + fed, frames - fed);
        return n;
    }

private:
    void restart(Frame at) noexcept
    {
        piece_ = at;
        bass_.restart(at, cheap_);
        treble_.restart(at, cheap_);
    }

    Splitter split_;
    Band<kBassHop, kBassSearch> bass_;
    Band<kTrebleHop, kTrebleSearch> treble_;
    double speed_ = 1.0, pitch_ = 1.0, clock_ = 0, fade_ = 220;
    Frame piece_ = 0;
    int lead_ = 0, growth_ = 1;
    bool direct_ = true, stereo_ = true, cheap_ = false, pendingCheap_ = false;
};
} // namespace

std::unique_ptr<TimeStretcher> makeTwoBand()
{
    return std::make_unique<TwoBandStretcher>(); // rt-ok: factory, message thread
}
} // namespace dsp::stretch
