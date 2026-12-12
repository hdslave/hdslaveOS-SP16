#include "engine/voice/InterpKernels.h"

#include "base/simd/F32x4.h"
#include "base/simd/Interpolation.h"

#include <cmath>
#include <cstddef>
#include <cstring>


namespace engine::voice::kernels
{
namespace scalar
{
void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    for (int c = 0; c < channels; ++c)
    {
        const float* s = src[c];
        float* d = dst[c];
        Fixed p = pos;
        for (int k = 0; k < frames; ++k, p += step)
        {
            const float* t = s + indexOf(p) - 1;
            const HermiteWeights w = hermiteWeights(fractionOf(p));
            d[k] = t[0] * w.wm1 + t[1] * w.w0 + t[2] * w.w1 + t[3] * w.w2;
        }
    }
}

void linear(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    for (int c = 0; c < channels; ++c)
    {
        const float* s = src[c];
        float* d = dst[c];
        Fixed p = pos;
        for (int k = 0; k < frames; ++k, p += step)
        {
            const float* t = s + indexOf(p);
            const float x = fractionOf(p);
            d[k] = t[0] + x * (t[1] - t[0]);
        }
    }
}
} // namespace scalar

namespace vector
{
namespace
{
using base::simd::F32x4;

// One channel's 4 output frames: rows a…d are the taps of frames 0…3; transposed, row m holds tap m of every frame.
// Summed in the scalar reference's order: ((t0·wm1 + t1·w0) + t2·w1) + t3·w2.
APP_ALWAYS_INLINE F32x4 hermiteGroup(const float* s, const std::ptrdiff_t (&i)[4], F32x4 wm1, F32x4 w0, F32x4 w1,
                                     F32x4 w2) noexcept
{
    F32x4 t0 = F32x4::load(s + i[0]), t1 = F32x4::load(s + i[1]);
    F32x4 t2 = F32x4::load(s + i[2]), t3 = F32x4::load(s + i[3]);
    base::simd::transposeFrames(t0, t1, t2, t3);
    return t0 * wm1 + t1 * w0 + t2 * w1 + t3 * w2;
}

template <int Channels>
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
// On ARMv7, keeping this loop out of the interpolator dispatch reduces stack traffic.
APP_HOT APP_NOINLINE
#endif
Fixed hermiteBody(const float* const* src, Fixed pos, Fixed step, float* const* dst, int groups) noexcept
{
    const F32x4 half = F32x4::splat(0.5f), one = F32x4::splat(1.0f), two = F32x4::splat(2.0f);
    const F32x4 oneHalf = F32x4::splat(1.5f), twoHalf = F32x4::splat(2.5f);
    const float* s0 = src[0];
    const float* s1 = Channels == 2 ? src[1] : nullptr;
    float* d0 = dst[0];
    float* d1 = Channels == 2 ? dst[1] : nullptr;
    base::simd::FractionRamp fractions(static_cast<std::uint32_t>(pos), static_cast<std::uint32_t>(step));
    // Advance the first tap (one frame before the playhead) directly. The low word is unchanged.
    // Unsigned steps wrap in either direction. Recover signed indices before each load.
    using Phase = std::uint64_t;
    const auto fraction = [](Phase at) { return fractionOf(static_cast<Fixed>(at)); };
    const auto first = [](Phase at) { return static_cast<std::ptrdiff_t>(indexOf(static_cast<Fixed>(at))); };
    const Phase increment = static_cast<Phase>(step);
    Phase p = static_cast<Phase>(pos) - kOne;
    for (int g = 0; g < groups; ++g)
    {
        const Phase p1 = p + increment, p2 = p1 + increment, p3 = p2 + increment;
        const F32x4 x = fractions.next([&] {
            return F32x4::set(fraction(p), fraction(p1), fraction(p2), fraction(p3));
        });
        const std::ptrdiff_t i[4] = {first(p), first(p1), first(p2), first(p3)};
        p = p3 + increment;
        // Halving a Q32 fraction is exact. Share that product between the two outer weights.
        const F32x4 x2 = x * x;
        const F32x4 halfX = half * x;
        const F32x4 wm1 = ((one - halfX) * x - half) * x;
        const F32x4 w0 = (oneHalf * x - twoHalf) * x2 + one;
        const F32x4 w1 = ((x * -1.5f + two) * x + half) * x;
        const F32x4 w2 = (halfX - half) * x2;
        hermiteGroup(s0, i, wm1, w0, w1, w2).store(d0 + 4 * g);
        if constexpr (Channels == 2)
            hermiteGroup(s1, i, wm1, w0, w1, w2).store(d1 + 4 * g);
    }
    return static_cast<Fixed>(p + kOne); // Restore the playhead for the scalar tail.
}
} // namespace

void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    const int groups = frames / 4;
    if (groups == 0)
        return scalar::hermite4(src, channels, pos, step, dst, frames);
    const Fixed p = channels == 2 ? hermiteBody<2>(src, pos, step, dst, groups)
                                  : hermiteBody<1>(src, pos, step, dst, groups);
    const int done = groups * 4;
    if (done < frames)
    {
        float* tail[2] = {dst[0] + done, channels == 2 ? dst[1] + done : nullptr};
        scalar::hermite4(src, channels, p, step, tail, frames - done);
    }
}
} // namespace vector

void copy(const float* const* src, int channels, std::int64_t index, int direction, float* const* dst,
          int frames) noexcept
{
    if (frames <= 0)
        return;
    for (int c = 0; c < channels; ++c)
    {
        const float* s = src[c] + index;
        float* d = dst[c];
        if (direction > 0)
        {
            std::memcpy(d, s, static_cast<std::size_t>(frames) * sizeof(float));
            continue;
        }
        int k = 0;
        for (; k + 4 <= frames; k += 4) // [s−k−3 … s−k] reversed: moves only
            base::simd::swapHalves(base::simd::swapPairs(base::simd::F32x4::load(s - k - 3))).store(d + k);
        for (; k < frames; ++k)
            d[k] = s[-k];
    }
}

namespace
{
// Splits [0, frames) into runs whose taps idx + lo … idx + hi all lie in the readable range (the fast kernel) and
// single frames that need the zero-outside reader.
template <typename Fast, typename Slow>
void splitRuns(std::int64_t srcFrames, int pad, int lo, int hi, Fixed pos, Fixed step, int frames, Fast&& fast,
               Slow&& slow) noexcept
{
    const std::int64_t first = -static_cast<std::int64_t>(pad) - lo;   // smallest idx with idx + lo >= −pad
    const std::int64_t last = srcFrames + pad - 1 - hi;                // largest idx with idx + hi < srcFrames + pad
    int k = 0;
    Fixed p = pos;
    while (k < frames)
    {
        int m = 0;
        Fixed q = p;
        while (k + m < frames)
        {
            const std::int64_t i = indexOf(q);
            if (i < first || i > last)
                break;
            ++m;
            q += step;
        }
        if (m > 0)
        {
            fast(k, p, m);
            k += m;
            p = q;
        }
        else
        {
            slow(k, p);
            ++k;
            p += step;
        }
    }
}

inline float tapAt(const float* s, std::int64_t i, std::int64_t srcFrames, int pad) noexcept
{
    return i >= -pad && i < srcFrames + pad ? s[i] : 0.0f;
}
} // namespace

void hermite4Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                     float* const* dst, int frames) noexcept
{
    splitRuns(
        srcFrames, pad, -1, 2, pos, step, frames,
        [&](int k, Fixed p, int m) {
            float* d[2] = {dst[0] + k, channels == 2 ? dst[1] + k : nullptr};
            hermite4(src, channels, p, step, d, m);
        },
        [&](int k, Fixed p) {
            const std::int64_t i = indexOf(p);
            const HermiteWeights w = hermiteWeights(fractionOf(p));
            for (int c = 0; c < channels; ++c)
                dst[c][k] = tapAt(src[c], i - 1, srcFrames, pad) * w.wm1 + tapAt(src[c], i, srcFrames, pad) * w.w0
                    + tapAt(src[c], i + 1, srcFrames, pad) * w.w1 + tapAt(src[c], i + 2, srcFrames, pad) * w.w2;
        });
}

void linearChecked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept
{
    splitRuns(
        srcFrames, pad, 0, 1, pos, step, frames,
        [&](int k, Fixed p, int m) {
            float* d[2] = {dst[0] + k, channels == 2 ? dst[1] + k : nullptr};
            scalar::linear(src, channels, p, step, d, m);
        },
        [&](int k, Fixed p) {
            const std::int64_t i = indexOf(p);
            const float x = fractionOf(p);
            for (int c = 0; c < channels; ++c)
            {
                const float a = tapAt(src[c], i, srcFrames, pad), b = tapAt(src[c], i + 1, srcFrames, pad);
                dst[c][k] = a + x * (b - a);
            }
        });
}
namespace
{
// Windowed-sinc tables, one per cutoff band, built once at start-up (static initialisation on the main thread, long
// before the audio thread runs; 5 × 257 × 16 floats = 82 KB). Band b serves |rate| <= kBandRate[b] with cutoff
// 0.92 / kBandRate[b] of Nyquist; faster rates use the last band.
constexpr int kSincPhases = 256;
constexpr int kSincBands = 5;
constexpr double kBandRate[kSincBands] = {1.0, 1.4142135623730951, 2.0, 2.8284271247461903, 4.0};

struct SincTables
{
    alignas(16) float coef[kSincBands][kSincPhases + 1][kSincTaps];

    static double besselI0(double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }

    SincTables() noexcept
    {
        constexpr double beta = 7.0, half = kSincTaps / 2.0, pi = 3.14159265358979323846;
        const double i0beta = besselI0(beta);
        for (int b = 0; b < kSincBands; ++b)
        {
            const double fc = 0.92 / kBandRate[b];
            for (int ph = 0; ph <= kSincPhases; ++ph)
            {
                const double x = static_cast<double>(ph) / kSincPhases;
                double h[kSincTaps], sum = 0.0;
                for (int j = 0; j < kSincTaps; ++j)
                {
                    const double t = static_cast<double>(j - (kSincTaps / 2 - 1)) - x; // tap idx − 7 + j
                    const double u = fc * t;
                    const double sinc = std::fabs(u) < 1e-12 ? 1.0 : std::sin(pi * u) / (pi * u);
                    const double r = t / half;
                    const double w = r * r < 1.0 ? besselI0(beta * std::sqrt(1.0 - r * r)) / i0beta : 0.0;
                    h[j] = fc * sinc * w;
                    sum += h[j];
                }
                for (int j = 0; j < kSincTaps; ++j)
                    coef[b][ph][j] = static_cast<float>(h[j] / sum); // unity gain at DC for every phase
            }
        }
    }
};
const SincTables gSinc;

int sincBand(Fixed step) noexcept
{
    const double rate = std::fabs(fromFixed(step));
    for (int b = 0; b < kSincBands; ++b)
        if (rate <= kBandRate[b] * 1.000001)
            return b;
    return kSincBands - 1;
}

// Interpolate the 16 phase weights once per output frame (shared across stereo channels) and dot with base::simd so
// scalar, SSE2 and NEON — as well as the fast and edge-checked paths — agree bit for bit.
constexpr int kSincQuads = kSincTaps / 4;
static_assert(kSincQuads == 4 && kSincQuads * 4 == kSincTaps);

APP_ALWAYS_INLINE void sincWeights(const float* c0, const float* c1, float f, base::simd::F32x4 (&w)[kSincQuads]) noexcept
{
    using base::simd::F32x4;
    const F32x4 vf = F32x4::splat(f);
    for (int q = 0; q < kSincQuads; ++q)
    {
        const F32x4 a = F32x4::load(c0 + 4 * q);
        const F32x4 b = F32x4::load(c1 + 4 * q);
        w[q] = a + vf * (b - a);
    }
}

APP_ALWAYS_INLINE float sincDot4(const float* t, const base::simd::F32x4 (&w)[kSincQuads]) noexcept
{
    using base::simd::F32x4;
    const F32x4 s0 = F32x4::load(t) * w[0] + F32x4::load(t + 4) * w[1];
    const F32x4 s1 = F32x4::load(t + 8) * w[2] + F32x4::load(t + 12) * w[3];
    return base::simd::horizontalSum(s0 + s1);
}
} // namespace

void sinc16Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept
{
    if (channels <= 0 || frames <= 0)
        return;
    const auto& table = gSinc.coef[sincBand(step)];
    constexpr int lo = -(kSincTaps / 2 - 1), hi = kSincTaps / 2;
    const auto phaseOf = [](Fixed p, int& ph, float& f) noexcept {
        const std::uint32_t low = static_cast<std::uint32_t>(p);
        ph = static_cast<int>(low >> 24); // 256 phases = the top 8 bits of the fraction
        f = static_cast<float>(low & 0xFFFFFFu) * (1.0f / 16777216.0f);
    };
    splitRuns(
        srcFrames, pad, lo, hi, pos, step, frames,
        [&](int k, Fixed p, int m) {
            if (channels == 2)
            {
                const float* s0 = src[0];
                const float* s1 = src[1];
                float* d0 = dst[0] + k;
                float* d1 = dst[1] + k;
                for (int i = 0; i < m; ++i, p += step)
                {
                    int ph;
                    float f;
                    phaseOf(p, ph, f);
                    base::simd::F32x4 w[kSincQuads];
                    sincWeights(table[ph], table[ph + 1], f, w);
                    const std::int64_t baseIdx = indexOf(p) + lo;
                    d0[i] = sincDot4(s0 + baseIdx, w);
                    d1[i] = sincDot4(s1 + baseIdx, w);
                }
            }
            else if (channels == 1)
            {
                const float* s0 = src[0];
                float* d0 = dst[0] + k;
                for (int i = 0; i < m; ++i, p += step)
                {
                    int ph;
                    float f;
                    phaseOf(p, ph, f);
                    base::simd::F32x4 w[kSincQuads];
                    sincWeights(table[ph], table[ph + 1], f, w);
                    d0[i] = sincDot4(s0 + (indexOf(p) + lo), w);
                }
            }
            else
            {
                for (int i = 0; i < m; ++i, p += step)
                {
                    int ph;
                    float f;
                    phaseOf(p, ph, f);
                    base::simd::F32x4 w[kSincQuads];
                    sincWeights(table[ph], table[ph + 1], f, w);
                    const std::int64_t baseIdx = indexOf(p) + lo;
                    for (int c = 0; c < channels; ++c)
                        dst[c][k + i] = sincDot4(src[c] + baseIdx, w);
                }
            }
        },
        [&](int k, Fixed p) {
            int ph;
            float f;
            phaseOf(p, ph, f);
            base::simd::F32x4 w[kSincQuads];
            sincWeights(table[ph], table[ph + 1], f, w);
            const std::int64_t baseIdx = indexOf(p) + lo;
            for (int c = 0; c < channels; ++c)
            {
                alignas(16) float t[kSincTaps];
                for (int j = 0; j < kSincTaps; ++j)
                    t[j] = tapAt(src[c], baseIdx + j, srcFrames, pad);
                dst[c][k] = sincDot4(t, w);
            }
        });
}
} // namespace engine::voice::kernels
