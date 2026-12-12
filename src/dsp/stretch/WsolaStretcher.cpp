#include "dsp/stretch/WsolaStretcher.h"

#include "base/simd/F32x4.h"
#include "dsp/stretch/StretchKernels.h"

#include <algorithm>
#include <cmath>

namespace dsp::stretch
{
namespace k = kernels;

namespace wsola
{
namespace
{
// Run: every candidate's correlation from one kernels::dotRun call per pass. Not Run: one kernels::dot per candidate.
template <bool Run>
int search(const float* t, const float* r, int overlap, int delta, int step, const Scratch& x) noexcept
{
    const int span = 2 * delta + overlap;
    // Coarse pass on the 2× decimated mid signal.
    float* rd = x.regionD;
    float* td = x.tmplD;
    const int halfSpan = span / 2, halfOverlap = overlap / 2;
    for (int i = 0; i < halfSpan; ++i)
        rd[i] = r[2 * i] + r[2 * i + 1];
    for (int i = 0; i < halfOverlap; ++i)
        td[i] = t[2 * i] + t[2 * i + 1];
    double* ed = x.energyD;
    ed[0] = 0.0;
    for (int i = 0; i < halfSpan; ++i)
        ed[i + 1] = ed[i] + static_cast<double>(rd[i]) * static_cast<double>(rd[i]);
    const double eps = 1.0e-9 * overlap;
    // The candidates d = −delta + m·step read the decimated region from m·step/2: a run of offsets step/2 apart
    // (step is even: 4 or 8).
    const bool coarseRun = Run && step % 2 == 0;
    if (coarseRun)
        k::dotRun(rd, step / 2, td, halfOverlap, x.corr, 2 * delta / step + 1);
    auto coarseDot = [&](int d) { return k::dot(rd + (d + delta) / 2, td, halfOverlap); };
    auto coarseScore = [&](int d, float correlation)
    {
        const int off = (d + delta) / 2;
        const double c = static_cast<double>(correlation);
        return c * std::fabs(c) / (ed[off + halfOverlap] - ed[off] + eps);
    };
    int best = 0;
    double bestScore = coarseScore(0, coarseDot(0));
    int m = 0; // the candidate's place in the run (counted, not divided out: a division is a library call on the unit)
    for (int d = -delta; d <= delta; d += step, ++m)
    {
        const double s = coarseScore(d, coarseRun ? x.corr[m] : coarseDot(d));
        if (s > bestScore)
        {
            bestScore = s;
            best = d;
        }
    }
    // Fine pass at full resolution around the coarse winner.
    double* e = x.energy;
    const int lo = std::max(-delta, best - step + 1), hi = std::min(delta, best + step - 1);
    // Only these few windows participate in the fine search. Sum the common region
    // once with the vector kernel and extend each side by at most two coarse steps.
    const int first = lo + delta, last = hi + delta;
    const int common = std::max(0, overlap - (hi - lo));
    const auto square = [](float a) { return static_cast<double>(a) * static_cast<double>(a); };
    e[first] = 0.0;
    for (int i = first; i < first + overlap - common; ++i)
        e[i + 1] = e[i] + square(r[i]);
    e[first + overlap] = e[first + overlap - common] + static_cast<double>(k::dot(r + last, r + last, common));
    for (int i = first + overlap; i < last + overlap; ++i)
        e[i + 1] = e[i] + square(r[i]);
    if (Run)
        k::dotRun(r + lo + delta, 1, t, overlap, x.corr, hi - lo + 1);
    int fine = best;
    double fineScore = -1.0e300;
    for (int d = lo; d <= hi; ++d)
    {
        const int off = d + delta;
        const double c = static_cast<double>(Run ? x.corr[d - lo] : k::dot(r + off, t, overlap));
        const double s = c * std::fabs(c) / (e[off + overlap] - e[off] + eps);
        if (s > fineScore)
        {
            fineScore = s;
            fine = d;
        }
    }
    return fine;
}
} // namespace

int bestOffset(const float* tmpl, const float* region, int overlap, int delta, int step, const Scratch& s) noexcept
{
    return search<true>(tmpl, region, overlap, delta, step, s);
}

int bestOffsetDirect(const float* tmpl, const float* region, int overlap, int delta, int step,
                     const Scratch& s) noexcept
{
    return search<false>(tmpl, region, overlap, delta, step, s);
}
} // namespace wsola

std::unique_ptr<TimeStretcher> WsolaStretcher::make()
{
    return std::make_unique<WsolaStretcher>(); // rt-ok: factory, message thread (StretcherBank::build)
}

GrainStretcher::Geometry WsolaStretcher::geometryFor(int, double sampleRate) const noexcept
{
    const int w = sampleRate > 64000.0 ? 2048 : 1024;
    // Reserve for the largest shift from the nominal start at the shortest duration
    // and lowest pitch. The usual case reads one extra hop, not the entire reserve.
    const int hop = w / 2;
    return {w, hop, static_cast<int>(hop / (kMinTimeRatio * kMinPitch)) - hop, 0};
}

int WsolaStretcher::inputPadding() const noexcept
{
    // One output hop covers hop / R input samples. A compressed grain must see
    // attacks that far ahead, even when its unshifted waveform ends earlier.
    const int hop = geometry().hop;
    if (coreRatio() >= 0.5)
        return hop;
    const int extra = static_cast<int>(std::ceil(hop / coreRatio())) - hop;
    return (extra + kAttackTile - 1) & ~(kAttackTile - 1);
}

void WsolaStretcher::allocateCore(int)
{
    const Geometry g = geometryFor(0, sampleRate());
    const int w = g.window, overlap = g.window - g.hop, span = 2 * searchRadius(g.hop, 0) + overlap;
    win_.assign(static_cast<std::size_t>(w), 0.0f);
    for (int i = 0; i < w; ++i) // periodic Hann: sums to 1 at hop W/2
        win_[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * k::kPiD * i / w));
    frame_.assign(static_cast<std::size_t>(w), 0.0f);
    tmp_.assign(static_cast<std::size_t>(std::max(w, span)), 0.0f);
    region_.assign(static_cast<std::size_t>(span), 0.0f);
    tmpl_.assign(static_cast<std::size_t>(overlap), 0.0f);
    regionD_.assign(static_cast<std::size_t>(span / 2), 0.0f);
    tmplD_.assign(static_cast<std::size_t>(overlap / 2), 0.0f);
    energy_.assign(static_cast<std::size_t>(span + 1), 0.0);
    energyD_.assign(static_cast<std::size_t>(span / 2 + 1), 0.0);
    // Tier 0 has the most coarse candidates, tier 1 the widest fine pass.
    corr_.assign(static_cast<std::size_t>(std::max(wsola::corrSize(searchRadius(g.hop, 0), stepFor(0)),
                                                   wsola::corrSize(searchRadius(g.hop, 1), stepFor(1)))),
                 0.0f);
}

void WsolaStretcher::resetCore() noexcept
{
    prevActual_ = scanned_ = outputAttack_ = 0;
    attack_ = previousAttack_ = -1;
    previousOutput_ = 0;
    attackPeak_ = prevEdge_ = olderEdge_ = 0.0f;
}

// Look for a sharp leading edge against the previous two tiles in the resampled input.
// Read only new tiles. Keep each of the last two hits fixed on its output sample.
void WsolaStretcher::scanAttacks(std::int64_t center, int hop, int radius) noexcept
{
    constexpr int tile = kAttackTile;
    const auto end = (center + hop + radius) & ~std::int64_t {tile - 1};
    // Bound the scan after a large ratio change or a run of unity grains.
    const auto oldest = end - (2 * hop + 2 * radius);
    if (scanned_ < oldest)
    {
        scanned_ = oldest;
        prevEdge_ = olderEdge_ = 0.0f;
    }
    while (scanned_ < end)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(end - scanned_, 2 * hop - tile));
        const float* l = coreSpan(0, scanned_ - 1, n + 1, frame_.data());
        const float* r = channels() > 1 ? coreSpan(1, scanned_ - 1, n + 1, tmp_.data()) : l;
        auto edge = [&](int i) { return std::abs(l[i + 1] - l[i]) + std::abs(r[i + 1] - r[i]); };
        for (int off = 0; off < n; off += tile)
        {
            using base::simd::F32x4;
            static_assert(tile % 4 == 0);
            auto peaks = F32x4::zero();
            for (int i = off; i < off + tile; i += 4)
            {
                const auto dl = F32x4::load(l + i + 1) - F32x4::load(l + i);
                const auto dr = F32x4::load(r + i + 1) - F32x4::load(r + i);
                peaks = base::simd::max(peaks, base::simd::abs(dl) + base::simd::abs(dr));
            }
            const float peak = base::simd::horizontalMax(peaks);
            const float threshold = 3.0f * std::max(prevEdge_, olderEdge_) + 1.0e-6f;
            // The slope of a low note with harmonics can triple every cycle, even
            // when the waveform is smooth. Only a sharp change relative to the
            // local signal level should interrupt the pitch alignment.
            float level = 0.0f;
            if (peak > threshold && (prevEdge_ > 0.0f || olderEdge_ > 0.0f))
            {
                auto levels = F32x4::zero();
                for (int i = off + 1; i <= off + tile; i += 4)
                    levels = base::simd::max(levels, base::simd::abs(F32x4::load(l + i)) +
                                                     base::simd::abs(F32x4::load(r + i)));
                level = base::simd::horizontalMax(levels);
            }
            if (peak > threshold && peak > 0.06f * level)
            {
                // A quiet lead-in and the first real attack can fall in the same tile.
                // Ignore tiny interpolation lobes before a much steeper leading edge.
                const float onset = std::max(threshold, peak * 0.125f);
                int i = off;
                while (i < off + tile && edge(i) <= onset)
                    ++i;
                const auto at = scanned_ + i;
                const bool newHit = attack_ < 0 || at - attack_ > 2 * hop;
                if (newHit || (attack_ < tile && peak > 12.0f * attackPeak_))
                {
                    if (newHit)
                    {
                        previousAttack_ = attack_;
                        previousOutput_ = outputAttack_;
                    }
                    attack_ = at;
                    attackPeak_ = peak;
                    outputAttack_ = static_cast<std::int64_t>(grainIndex()) * hop +
                                    std::llround((static_cast<double>(attack_ - center) - analysisFraction()) * coreRatio());
                }
            }
            olderEdge_ = prevEdge_;
            prevEdge_ = peak;
        }
        scanned_ += n;
    }
}

// Return the right channel as well so a cancelled mid can use it directly.
const float* WsolaStretcher::readMid(std::int64_t start, int n, float* mid) noexcept
{
    if (channels() == 1)
    {
        readCore(0, start, n, mid);
        return mid;
    }
    const float* l = coreSpan(0, start, n, mid);
    const float* r = coreSpan(1, start, n, tmp_.data());
    for (int i = 0; i < n; ++i)
        mid[i] = l[i] + r[i];
    return r;
}

// A sub-bass cycle can be much longer than the usual search window. Match smooth
// continuations against the history already in the ring. Require agreement in both
// level and shape, so the wider search cannot pull in a different note or a loud hit.
bool WsolaStretcher::matchBass(std::int64_t nominal, bool single, float energy, std::int64_t& actual, int& stepSize) noexcept
{
    const int h = geometry().hop;
    const float* t = tmpl_.data();
    float slope = 0.0f;
    for (int i = 1; i < h; i += 4)
    {
        const float d = t[i] - t[i - 1];
        slope += d * d;
    }
    if (slope > energy * 0.0002f)
        return false;

    // One hop of lookahead plus five hops of history covers a 16 Hz period at 48 kHz.
    // Stop at the last transient. A new attack in the lookahead keeps the usual search.
    const auto first = std::max(nominal - 5 * h, attack_ + kAttackTile);
    const auto last = nominal + h;
    constexpr int step = 16;
    const int count = static_cast<int>((last - first) / step);
    if (count < 1)
        return false;
    // If the full waveform rejects this low-frequency match, its slow slope
    // admits the coarser first pass. The final pass still visits every sample.
    stepSize = stepFor(1);
    const auto sample = [&](std::int64_t pos) {
        if (single)
            return coreSample(1, pos);
        return channels() > 1 ? coreSample(0, pos) + coreSample(1, pos) : coreSample(0, pos);
    };
    float* r = regionD_.data();
    float* a = tmplD_.data();
    const int n = h / (2 * step);
    for (int i = 0; i < n; ++i)
        a[i] = t[2 * i * step];
    for (int i = 0; i < count + 2 * n; ++i)
        r[i] = sample(first + i * step);
    // Score four adjacent offsets together. Squared differences avoid both a
    // prefix scan and subtracting almost equal energies on a sustained note.
    float* errors = frame_.data();
    int j = 0;
    if (! referencePaths())
    {
        using base::simd::F32x4;
        for (; j + 3 <= count; j += 4)
        {
            auto sum = F32x4::zero();
            for (int i = 0; i < n; ++i)
            {
                const auto d = F32x4::load(r + j + 2 * i) - F32x4::splat(a[i]);
                sum = sum + d * d;
            }
            sum.store(errors + j);
        }
    }
    for (; j <= count; ++j)
    {
        float sum = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const float d = r[j + 2 * i] - a[i];
            sum += d * d;
        }
        errors[j] = sum;
    }
    int best = 0;
    for (int k = 1; k <= count; ++k)
        if (errors[k] < errors[best])
            best = k;
    auto chosen = first + best * step;
    if (best > 0 && best < count)
    {
        const double left = static_cast<double>(errors[best - 1] - errors[best]);
        const double right = static_cast<double>(errors[best + 1] - errors[best]);
        if (left + right > 0.0)
            chosen += std::llround(0.5 * step * (left - right) / (left + right));
    }
    // Check the full waveform before accepting any sparsely sampled match.
    float* dots = frame_.data();
    if (single)
        readCore(1, chosen, h, dots);
    else
        readMid(chosen, h, dots);
    for (int i = 0; i < h; ++i)
        dots[i] -= t[i];
    if (k::dot(dots, dots, h) > energy * 0.02f)
        return false;
    actual = chosen;
    return true;
}

void WsolaStretcher::synthesise(std::int64_t anaStart, int anaHop) noexcept
{
    const Geometry& g = geometry();
    const int w = g.window, hs = g.hop, overlap = w - hs, delta = searchRadius(hs, quality());
    std::int64_t actual = anaStart;
    // A correlation match alone can replay a drum hit in both grains at different times.
    // Align the entire overlap, including a grain that could otherwise play it early.
    bool anchored = false;
    if (coreRatio() != 1.0)
    {
        const auto center = anaStart + hs;
        const int padding = inputPadding();
        scanAttacks(center, hs, padding);
        if (attack_ >= 0 && std::abs(attack_ - center) <= hs + padding)
        {
            const auto output = static_cast<std::int64_t>(grainIndex()) * hs;
            // The next attack may already be visible while the preceding one is
            // still audible. Align to the nearer output beat, keeping the other hit
            // outside both overlapping grains when stretching a short interval.
            const auto until = outputAttack_ - output;
            const auto prior = previousOutput_ - output;
            const bool usePrior = previousAttack_ >= 0 && std::abs(prior) < std::abs(until);
            const auto at = usePrior ? previousAttack_ : attack_;
            const auto distance = usePrior ? prior : until;
            if (std::abs(distance) <= hs || std::abs(at - center) <= hs + delta ||
                std::abs(attack_ - center) <= hs + delta)
            {
                auto desired = at - distance - hs;
                if (coreRatio() > 1.0 && previousAttack_ >= 0 && prior < -hs && until > hs)
                {
                    const auto latest = attack_ - w;
                    const auto earliest = std::min(latest, previousAttack_ + kAttackTile);
                    desired = std::clamp(desired, earliest, latest);
                }
                actual = std::clamp(desired, anaStart - padding, anaStart + padding);
                anchored = true;
            }
        }
    }
    // If the previous grain continues inside the normal search window it is already
    // an exact match, including the whole run when time ratio times pitch is one.
    const auto natural = prevActual_ + hs;
    if (! anchored && anaHop > 0 && std::abs(anaStart - natural) <= delta)
        actual = natural;
    else if (! anchored && anaHop > 0 && delta > 0)
    {
        // The template: the natural continuation of the previous grain over the overlap.
        float* t = tmpl_.data();
        const float* right = readMid(prevActual_ + hs, overlap, t);
        float tmplEnergy = k::dot(t, t, overlap);
        // The mid can vanish in wide stereo. Use the same channel for both sides of
        // the correlation when that happens. Both output channels retain one offset.
        const bool cancelled = channels() == 2 && tmplEnergy < 0.01f * k::dot(right, right, overlap);
        if (cancelled)
        {
            std::copy_n(right, overlap, t);
            tmplEnergy = k::dot(t, t, overlap);
        }
        int step = coarseStep();
        if (tmplEnergy > 1.0e-12f && ! matchBass(anaStart, cancelled, tmplEnergy, actual, step))
        {
            const int span = 2 * delta + overlap;
            float* r = region_.data();
            if (cancelled)
                readCore(1, anaStart - delta, span, r);
            else
                readMid(anaStart - delta, span, r);
            const wsola::Scratch scratch {regionD_.data(), tmplD_.data(), energyD_.data(), energy_.data(),
                                          corr_.data()};
            actual = anaStart + (referencePaths() ? wsola::bestOffsetDirect(t, r, overlap, delta, step, scratch)
                                                  : wsola::bestOffset(t, r, overlap, delta, step, scratch));
        }
    }
    prevActual_ = actual;
    for (int c = 0; c < channels(); ++c)
    {
        const float* frame = coreSpan(c, actual, w, frame_.data());
        k::addWindowed(acc(c), frame, win_.data(), w);
    }
}

std::unique_ptr<TimeStretcher> makeWsola() { return WsolaStretcher::make(); }
} // namespace dsp::stretch

