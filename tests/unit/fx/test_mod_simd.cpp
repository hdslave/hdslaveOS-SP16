// Vector ↔ scalar parity of Chorus, Flanger and Phaser (bit-exact on normal inputs): the same effect run with its
// base::simd kernels (NEON on the unit, SSE2 on x86-64, plain lanes otherwise) and with its scalar reference kernels
// (useScalarKernels) gives the same bits for
// every block, over settings that exercise every path (Chorus: the ring wrap, negative read positions, the start-up
// mute ramp, the widest sweep; Flanger: feedback 0.99, the 48-sample knee, the ring wrap; Phaser: the 192-sample
// ramps, feedback, every corner) in both quirk profiles and at 44.1/48/96 kHz. scripts/armel-check.sh runs them on the
// unit's ABI (NEON).
#include "unit/fx/ModTestUtil.h"

#include "dsp/Numerics.h"
#include "fx/FxShell.h"
#include "fx/effects/Chorus.h"
#include "fx/effects/Flanger.h"
#include "fx/effects/Phaser.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

using namespace ::fx;
using namespace modtest;

namespace
{
struct Set
{
    float k[base::kKnobs];
    int sync;
};

template <typename E>
void compareKernels(const Set* sets, int nSets)
{
    const auto inL = noise(160 * N, 31), inR = noise(160 * N, 32, 0.5f);
    for (int s = 0; s < nSets; ++s)
        for (double fs : {44100.0, 48000.0, 96000.0})
            for (std::uint32_t q : {kQuirkProfileReference, kQuirkProfileSixteen})
            {
                INFO("set " << s << " fs " << fs << " profile " << q);
                E a, b;
                b.useScalarKernels(true);
                for (auto* e : {&a, &b})
                {
                    e->prepare(fs, N);
                    for (int k = 0; k < base::kKnobs; ++k)
                        e->setParam(k, sets[s].k[k]);
                    e->setOption(0, sets[s].sync);
                    e->setQuirkProfile(q);
                    e->reset();
                }
                auto events = [&](E& e)
                {
                    return [&e](int blk, ProcessContext& ctx)
                    {
                        if (blk == 50) // mid-run changes: rate, width, phase, k3, k4, a retrigger, a tempo change
                        {
                            e.setParam(0, 0.83f);
                            e.setParam(1, 0.37f);
                            e.setParam(2, 0.61f);
                            e.setParam(3, 0.12f);
                            e.setParam(4, 0.95f);
                            e.retrigger();
                            ctx.bpm = 147.0;
                        }
                        if (blk == 100)
                        {
                            e.reset();
                            e.setParam(3, 1.0f);
                        }
                    };
                };
                const auto ya = runDirect(a, inL, inR, fs, 120.0, events(a));
                const auto yb = runDirect(b, inL, inR, fs, 120.0, events(b));
                CHECK(sameBits(ya, yb));
            }
}
} // namespace

TEST_CASE("mod: a full depth edit cannot reverse the moving tap at a slow rate", "[fx_mod][chorus][flanger]")
{
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        ModOscillator osc;
        REQUIRE(osc.init(ModOscillator::kSine, 0.1f, fs));
        REQUIRE(osc.resetPhase(0.0f)); // start at maximum excursion as on CHORUS activation
        ModOscillator::DelayGlide glide;
        osc.setAmplitude(0.0f);
        osc.setOffset(0.2f);
        float l[N], r[N];
        for (int b = 0; b < 64; ++b)
            osc.processDelay(l, r, N, glide);
        float last = l[N - 1], peak = 0.0f;
        const float amp = static_cast<float>(0.005 * fs);
        osc.setAmplitude(amp);
        osc.setOffset(amp + 0.2f);
        for (int b = 0; b < 128; ++b)
        {
            osc.processDelay(l, r, N, glide);
            for (float sample : l)
            {
                peak = std::max(peak, std::fabs(sample - last));
                last = sample;
            }
        }
        CHECK(peak < 0.33f); // less than one third of a sample per frame
        CHECK(last > 1.95f * amp);
    }
}

namespace
{
template <class E>
void overlappingEdits(std::uint32_t step)
{
    const auto input = noise(240 * N, 74, 0.25f);
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        INFO("fs " << fs);
        auto render = [&](int knob, bool phase, std::uint32_t mask)
        {
            E e;
            e.prepare(fs, N);
            e.setQuirkProfile(mask);
            e.setParam(0, 0.0f);
            e.setParam(1, 0.2f);
            e.setParam(2, 0.0f);
            e.setParam(3, 1.0f);
            e.reset();
            return runDirect(e, input, input, fs, 120.0, [&](int b, ProcessContext&) {
                if (b == 64 && knob != 0)
                    e.setParam(knob, knob == 3 ? 0.0f : 1.0f);
                if (b == 70 && phase)
                    e.setParam(2, 1.0f);
            });
        };
        const auto held = render(0, false, 0);
        for (int k : {1, 2, 3})
        {
            const auto smooth = render(k, false, 0), instant = render(k, false, step);
            constexpr int first = 2 * N * 64, end = 2 * N * 220;
            CHECK(smooth[first] == held[first]);
            CHECK(smooth[first + N] == held[first + N]);
            CHECK_FALSE(sameBits(smooth.data() + first, instant.data() + first, 2 * N));
            CHECK_FALSE(sameBits(smooth.data() + end, held.data() + end, 2 * N));
            CHECK(sameBits(smooth.data() + end, instant.data() + end, 2 * N));
        }
        // A right-phase change during the width glide must leave the left trajectory alone.
        const auto width = render(1, false, 0), both = render(1, true, 0);
        CHECK_FALSE(sameBits(width, both));
        for (int b = 70; b < 240; ++b)
            REQUIRE(sameBits(width.data() + b * 2 * N, both.data() + b * 2 * N, N));
    }
}
} // namespace

TEST_CASE("chorus: live delay edits keep the left tap independent of stereo phase", "[fx_mod][chorus]")
{
    overlappingEdits<Chorus>(kChorusQuirkStepDelay);
}

TEST_CASE("flanger: live delay edits keep the left tap independent of stereo phase", "[fx_mod][flanger]")
{
    overlappingEdits<Flanger>(kFlangerQuirkStepDelay);
}

TEST_CASE("simd_vs_scalar_chorus: Vector taps and interpolation equal the scalar reference bit for bit",
          "[fx_mod][chorus][simd]")
{
    const Set sets[] = {{{19.0f / 99, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f}, 0},     // defaults (ring wrap at block 69)
                        {{1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f}, 0},           // 10 Hz, the widest sweep, 180°
                        {{7.0f / 9, 0.5f, 0.3f, 0.6f, 0.0f, 1.0f}, 1},       // SYNC 1/4 beat
                        {{0.02f, 0.01f, 0.9f, 0.0f, 0.0f, 1.0f}, 0}};        // shallow, slow
    compareKernels<Chorus>(sets, 4);
}

TEST_CASE("simd_vs_scalar_flanger: the L/R-lane feedback loop and the vector gains equal the scalar reference",
          "[fx_mod][flanger][simd]")
{
    const Set sets[] = {{{19.0f / 99, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f}, 0},
                        {{0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f}, 0},           // 7 ms, feedback 0.99, 180°
                        {{0.9f, 1.0f, 0.2f, 14.0f / 69, 0.6f, 1.0f}, 0},     // straddling the knee
                        {{1.0f, 0.7f, 0.5f, 0.5f, 0.8f, 1.0f}, 1}};          // SYNC 1 beat
    compareKernels<Flanger>(sets, 4);
}

TEST_CASE("simd_vs_scalar_phaser: the L/R-lane all-pass chain equals the scalar reference bit for bit",
          "[fx_mod][phaser][simd]")
{
    const Set sets[] = {{{199.0f / 999, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f}, 0},   // defaults
                        {{0.05f, 0.5f, 1.0f, 0.8f, 1.0f, 1.0f}, 0},          // feedback 0.99, 180°
                        {{0.0f, 0.0f, 0.3f, 204.0f / 256, 0.4f, 1.0f}, 0},   // width 0
                        {{5.0f / 11, 0.8f, 0.6f, 0.3f, 0.7f, 1.0f}, 1}};     // SYNC
    compareKernels<Phaser>(sets, 4);
}

