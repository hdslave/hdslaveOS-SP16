// Interpolation kernels (PLY-021): the vector Hermite against its scalar reference (bit for bit), exactness
// properties, the Interpolator contract (position returned, edges read as zero without padding — ASan would catch an
// out-of-bounds read) and the sinc16 quality mode.
#include "VoiceHarness.h"

#include "base/simd/Interpolation.h"
#include "engine/voice/InterpKernels.h"
#include "engine/voice/Interpolators.h"

#include <catch_amalgamated.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

namespace k = engine::voice::kernels;
using Catch::Matchers::WithinAbs;

namespace
{
std::vector<float> noise(int n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> v(static_cast<std::size_t>(n));
    for (auto& x : v)
        x = d(rng);
    return v;
}
} // namespace

TEST_CASE("voice.hermite: weights sum to one and hit the taps at fraction 0 and 1", "[voice][interp]")
{
    for (float x = 0.0f; x <= 1.0f; x += 1.0f / 64.0f)
    {
        const auto w = k::hermiteWeights(x);
        CHECK_THAT(static_cast<double>(w.wm1 + w.w0 + w.w1 + w.w2), WithinAbs(1.0, 1e-6));
    }
    const auto w0 = k::hermiteWeights(0.0f);
    CHECK(w0.w0 == 1.0f);
    CHECK(w0.wm1 == 0.0f);
    CHECK(w0.w1 == 0.0f);
    CHECK(w0.w2 == 0.0f);
    const auto w1 = k::hermiteWeights(1.0f);
    CHECK_THAT(static_cast<double>(w1.w1), WithinAbs(1.0, 1e-7));
}

TEST_CASE("voice.hermite: a linear ramp is reproduced exactly at any fraction and rate", "[voice][interp]")
{
    voicetest::TestBuffer b(voicetest::ramp(400, -1.0f, 0.005f));
    const float* src[1] = {b.channel(0)};
    for (const double rate : {1.0, 1.0594630943592953, 0.5, 2.0, -1.0, -0.73})
    {
        std::vector<float> out(64);
        float* dst[1] = {out.data()};
        const double pos = rate > 0 ? 10.37 : 380.61;
        k::hermite4(src, 1, k::toFixed(pos), k::toFixed(rate), dst, 64);
        for (int i = 0; i < 64; ++i)
        {
            const double p = k::fromFixed(k::toFixed(pos) + i * k::toFixed(rate));
            CHECK_THAT(static_cast<double>(out[static_cast<std::size_t>(i)]), WithinAbs(-1.0 + 0.005 * p, 2e-6));
        }
    }
}

TEST_CASE("voice.hermite: the vector kernel matches the scalar reference bit for bit", "[voice][interp][simd]")
{
    const auto l = noise(5000, 7), r = noise(5000, 8);
    voicetest::TestBuffer b(l, r);
    const float* src[2] = {b.channel(0), b.channel(1)};
    std::mt19937 rng(42);
    std::uniform_real_distribution<double> rates(-4.0, 4.0);
    int mismatches = 0;
    for (int trial = 0; trial < 400; ++trial)
    {
        double rate = rates(rng);
        if (trial % 7 == 0)
            rate = trial % 2 ? 1.0 : -1.0; // exact steps with a fraction
        if (std::fabs(rate) < 0.01)
            rate = 0.25;
        const int frames = 1 + trial % 67;
        const double pos = rate > 0 ? 100.0 + trial * 3.137 : 4800.0 - trial * 3.137;
        for (int channels = 1; channels <= 2; ++channels)
        {
            std::vector<float> s0(80), s1(80), v0(80), v1(80);
            float* ds[2] = {s0.data(), s1.data()};
            float* dv[2] = {v0.data(), v1.data()};
            k::scalar::hermite4(src, channels, k::toFixed(pos), k::toFixed(rate), ds, frames);
            k::vector::hermite4(src, channels, k::toFixed(pos), k::toFixed(rate), dv, frames);
            for (int i = 0; i < frames; ++i)
                for (int c = 0; c < channels; ++c)
                {
                    const auto at = static_cast<std::size_t>(i);
                    if (std::bit_cast<std::uint32_t>((c ? v1 : v0)[at]) != std::bit_cast<std::uint32_t>((c ? s1 : s0)[at]))
                        ++mismatches;
                }
        }
    }
    CHECK(mismatches == 0);
}

TEST_CASE("voice.hermite: tap transpose preserves frame order and all sample bits", "[voice][interp][simd]")
{
    using base::simd::F32x4;
    constexpr std::uint32_t bits[4][4] {{0u, 0x80000000u, 1u, 0x80000001u},
                                        {0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u},
                                        {0x7fc12345u, 0xffc12345u, 0x007fffffu, 0x807fffffu},
                                        {0x12345678u, 0xabcdef01u, 0x7f7fffffu, 0xff7fffffu}};
    F32x4 rows[4];
    for (int frame = 0; frame < 4; ++frame)
    {
        float taps[4];
        std::memcpy(taps, bits[frame], sizeof taps);
        rows[frame] = F32x4::load(taps);
    }
    base::simd::transposeFrames(rows[0], rows[1], rows[2], rows[3]);
    for (int tap = 0; tap < 4; ++tap)
    {
        float frames[4];
        rows[tap].store(frames);
        for (int frame = 0; frame < 4; ++frame)
            CHECK(std::bit_cast<std::uint32_t>(frames[frame]) == bits[frame][tap]);
    }
}

TEST_CASE("voice.hermite: Q32 fractions round and wrap identically in both directions", "[voice][interp][simd]")
{
    const auto l = noise(512, 19), r = noise(512, 29);
    const float* src[] {l.data() + 256, r.data() + 256};
    float reference[2][67] {}, result[2][67] {};
    float* ds[] {reference[0], reference[1]};
    float* dv[] {result[0], result[1]};
    for (auto low : {0u, 1u, 0x7fffffbfu, 0x7fffffc0u, 0x80000081u, 0xffffff7fu, 0xffffff80u, 0xffffffffu})
        for (auto step : {k::kOne + 1, -k::kOne - 1, k::kOne / 3, -k::kOne / 3})
            for (int frames : {3, 4, 5, 8, 15, 64, 67})
            {
                CAPTURE(low, step, frames);
                const k::Fixed start = -k::kOne + low;
                k::scalar::hermite4(src, 2, start, step, ds, frames);
                k::vector::hermite4(src, 2, start, step, dv, frames);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < frames; ++i)
                        CHECK(std::bit_cast<std::uint32_t>(dv[c][i]) == std::bit_cast<std::uint32_t>(ds[c][i]));
            }
}

TEST_CASE("voice.hermite: the first tap crosses zero in forward and reverse playback", "[voice][interp][simd]")
{
    // Seven output frames span exactly ten input samples, including the two outer taps.
    const auto l = noise(10, 73), r = noise(10, 79);
    const float* src[] {l.data() + 4, r.data() + 4};
    for (int channels : {1, 2})
        for (auto step : {k::kOne, -k::kOne})
            for (auto low : {0u, 1u, 0x80000000u, 0xffffffffu})
                for (int frames : {4, 5, 6, 7})
                {
                    CAPTURE(channels, step, low, frames);
                    const k::Fixed start = -3 * step + low;
                    float reference[2][8] {}, result[2][8] {};
                    float* ds[] {reference[0], reference[1]};
                    float* dv[] {result[0], result[1]};
                    k::scalar::hermite4(src, channels, start, step, ds, frames);
                    k::vector::hermite4(src, channels, start, step, dv, frames);
                    CHECK(std::memcmp(reference, result, sizeof result) == 0);
                }
}

TEST_CASE("voice.hermite: the copy fast path equals the interpolated path at rate ±1", "[voice][interp]")
{
    const auto l = noise(300, 3);
    voicetest::TestBuffer b(l);
    const float* src[1] = {b.channel(0)};
    std::vector<float> a(64), c(64);
    float* da[1] = {a.data()};
    float* dc[1] = {c.data()};
    k::copy(src, 1, 20, 1, dc, 64);
    k::hermite4(src, 1, k::toFixed(20.0), k::kOne, da, 64);
    for (int i = 0; i < 64; ++i)
        CHECK(a[static_cast<std::size_t>(i)] == c[static_cast<std::size_t>(i)]);
    k::copy(src, 1, 250, -1, dc, 61);
    k::hermite4(src, 1, k::toFixed(250.0), -k::kOne, da, 61);
    for (int i = 0; i < 61; ++i)
        CHECK(a[static_cast<std::size_t>(i)] == c[static_cast<std::size_t>(i)]);
}

TEST_CASE("voice.interp: Interpolator::render returns the new position and reads zero outside the buffer",
          "[voice][interp]")
{
    engine::voice::Hermite4 h;
    engine::voice::Sinc16 s;
    engine::voice::Linear lin;
    CHECK(h.taps() == 4);
    CHECK(s.taps() == 16);
    CHECK(lin.taps() == 2);
    // An unpadded heap buffer: any read outside [0, 32) is an ASan error.
    std::vector<float> data(32, 1.0f);
    const float* src[1] = {data.data()};
    std::vector<float> out(100);
    float* dst[1] = {out.data()};
    for (engine::voice::Interpolator* ip : {static_cast<engine::voice::Interpolator*>(&h),
                                             static_cast<engine::voice::Interpolator*>(&s),
                                             static_cast<engine::voice::Interpolator*>(&lin)})
    {
        const double end = ip->render(src, 1, 32, -10.25, 0.5, dst, 100);
        CHECK_THAT(static_cast<double>(end), WithinAbs(-10.25 + 50.0, 1e-9));
        CHECK(out[0] == 0.0f);                                      // far before the start: silence
        CHECK_THAT(static_cast<double>(out[50]), WithinAbs(1.0, 0.02));                  // inside (position 14.75): the DC value
        const double back = ip->render(src, 1, 32, 40.0, -1.5, dst, 40);
        CHECK_THAT(static_cast<double>(back), WithinAbs(-20.0, 1e-9));
        CHECK(out[0] == 0.0f);
    }
}

TEST_CASE("voice.sinc16: transposition up keeps aliasing far below hermite4", "[voice][interp][sinc]")
{
    // An 18 kHz tone played a fifth up (rate 1.5): the result at 27 kHz folds back to 17.1 kHz. A band-limited
    // interpolator removes it; Hermite leaves a large alias.
    const int n = 8192;
    voicetest::TestBuffer b(voicetest::sine(n, 18000.0));
    const float* src[1] = {b.channel(0)};
    auto energy = [&](engine::voice::Interpolator& ip) {
        std::vector<float> out(2048);
        float* dst[1] = {out.data()};
        ip.render(src, 1, n, 1000.0, 1.5, dst, 2048);
        double e = 0;
        for (float x : out)
            e += static_cast<double>(x) * static_cast<double>(x);
        return e / 2048.0;
    };
    engine::voice::Hermite4 h;
    engine::voice::Sinc16 s;
    const double eh = energy(h), es = energy(s);
    INFO("alias energy hermite4 " << 10 * std::log10(eh) << " dB, sinc16 " << 10 * std::log10(es) << " dB");
    CHECK(es < eh * 0.01); // ≥ 20 dB less
    CHECK(10 * std::log10(es) < -30.0);
}

TEST_CASE("voice.sinc16: a low tone is reproduced accurately at fractional positions", "[voice][interp][sinc]")
{
    const int n = 4096;
    voicetest::TestBuffer b(voicetest::sine(n, 1000.0));
    const float* src[1] = {b.channel(0)};
    engine::voice::Sinc16 s;
    std::vector<float> out(1000);
    float* dst[1] = {out.data()};
    s.render(src, 1, n, 500.3, 0.77, dst, 1000);
    double worst = 0;
    for (int i = 0; i < 1000; ++i)
    {
        const double p = 500.3 + 0.77 * i;
        worst = std::max(worst, std::fabs(static_cast<double>(out[static_cast<std::size_t>(i)]) - std::sin(2 * M_PI * 1000.0 * p / 44100.0)));
    }
    INFO("worst error " << 20 * std::log10(worst) << " dBFS");
    CHECK(worst < 1e-3); // < −60 dBFS
}

TEST_CASE("voice.sinc16: stereo matches independent mono bit for bit and agrees across padded and unpadded buffers",
          "[voice][interp][sinc][simd]")
{
    const int n = 1024;
    const auto l = noise(n, 11), r = noise(n, 12);
    voicetest::TestBuffer padded(l, r);
    const float* srcPadded[2] = {padded.channel(0), padded.channel(1)};
    const float* srcRaw[2] = {l.data(), r.data()};
    for (const double rate : {0.5, 0.77, 1.0, 1.37, 2.25, -0.83, -1.6})
    {
        const double pos = rate > 0 ? 64.31 : 950.73;
        const int frames = 97;
        std::vector<float> stL(static_cast<std::size_t>(frames)), stR(static_cast<std::size_t>(frames));
        std::vector<float> monoL(static_cast<std::size_t>(frames)), monoR(static_cast<std::size_t>(frames));
        std::vector<float> rawL(static_cast<std::size_t>(frames)), rawR(static_cast<std::size_t>(frames));
        float* dstSt[2] = {stL.data(), stR.data()};
        float* dstML[1] = {monoL.data()};
        float* dstMR[1] = {monoR.data()};
        float* dstRaw[2] = {rawL.data(), rawR.data()};
        const float* srcML[1] = {padded.channel(0)};
        const float* srcMR[1] = {padded.channel(1)};
        const k::Fixed fpos = k::toFixed(pos), fstep = k::toFixed(rate);
        k::sinc16Checked(srcPadded, 2, n, voicetest::kPad, fpos, fstep, dstSt, frames);
        k::sinc16Checked(srcML, 1, n, voicetest::kPad, fpos, fstep, dstML, frames);
        k::sinc16Checked(srcMR, 1, n, voicetest::kPad, fpos, fstep, dstMR, frames);
        k::sinc16Checked(srcRaw, 2, n, 0, fpos, fstep, dstRaw, frames);
        int diffMono = 0, diffRaw = 0;
        for (int i = 0; i < frames; ++i)
        {
            const auto at = static_cast<std::size_t>(i);
            if (std::bit_cast<std::uint32_t>(stL[at]) != std::bit_cast<std::uint32_t>(monoL[at]) ||
                std::bit_cast<std::uint32_t>(stR[at]) != std::bit_cast<std::uint32_t>(monoR[at]))
                ++diffMono;
            if (std::bit_cast<std::uint32_t>(stL[at]) != std::bit_cast<std::uint32_t>(rawL[at]) ||
                std::bit_cast<std::uint32_t>(stR[at]) != std::bit_cast<std::uint32_t>(rawR[at]))
                ++diffRaw;
        }
        INFO("rate " << rate);
        CHECK(diffMono == 0);
        CHECK(diffRaw == 0);
    }
    // Edge crossing with stereo unpadded buffer (ASan catches any OOB read and exercises the shared-weight edge path).
    std::vector<float> edgeL(80), edgeR(80), edgeMonoL(80), edgeMonoR(80);
    float* dstEdge[2] = {edgeL.data(), edgeR.data()};
    float* dstEML[1] = {edgeMonoL.data()};
    float* dstEMR[1] = {edgeMonoR.data()};
    const float* srcRawL[1] = {l.data()};
    const float* srcRawR[1] = {r.data()};
    const k::Fixed epos = k::toFixed(-3.4), estep = k::toFixed(0.65);
    k::sinc16Checked(srcRaw, 2, n, 0, epos, estep, dstEdge, 80);
    k::sinc16Checked(srcRawL, 1, n, 0, epos, estep, dstEML, 80);
    k::sinc16Checked(srcRawR, 1, n, 0, epos, estep, dstEMR, 80);
    for (int i = 0; i < 80; ++i)
    {
        const auto at = static_cast<std::size_t>(i);
        CHECK(std::bit_cast<std::uint32_t>(edgeL[at]) == std::bit_cast<std::uint32_t>(edgeMonoL[at]));
        CHECK(std::bit_cast<std::uint32_t>(edgeR[at]) == std::bit_cast<std::uint32_t>(edgeMonoR[at]));
    }
}
