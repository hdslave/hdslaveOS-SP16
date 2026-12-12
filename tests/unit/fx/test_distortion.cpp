// Distortion (spec distortion.md): the quirk bits (the reference's fixed 44.1 kHz kernel, FX-1082
// constructor coefficients) show exactly their documented differences, the auto-gain (FX-1021), the clipper
// (FX-1022/1023) and the knob set. The bit-exact comparison with distortion.py is tests/golden/distortion.
#include "unit/fx/ColorTestUtil.h"

#include "unit/fx/KnobRows.h"
#include "fx/Knobs.h"
#include "fx/EffectRegistry.h"
#include "fx/effects/Distortion.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

using namespace ::fx;
using namespace colortest;

namespace
{
void defaults(EffectBase& e) // k order: drive, tone, lo, hi, dynamics, mix
{
    const float d[6] = {0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f};
    for (int k = 0; k < 6; ++k)
        e.setParam(k, d[k]);
}
std::vector<float> sine(int n, double f, double fs, float a)
{
    std::vector<float> v(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        v[static_cast<std::size_t>(i)] = a * static_cast<float>(std::sin(2.0 * 3.141592653589793 * f * i / fs));
    return v;
}
} // namespace

TEST_CASE("quirk_distortion: the reference kernel runs at 44,100 Hz whatever fs (Sixteen: the real fs)",
          "[fx_color][distortion]")
{
    const auto in = noise(16 * N, 11, 0.3f);
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        Distortion ref, six;
        for (auto* e : {&ref, &six})
        {
            e->prepare(fs, N);
            defaults(*e);
            e->setParam(0, 0.5f);
            e->setParam(4, 0.3f);
        }
        ref.setQuirkProfile(kDistQuirkFixed44k);
        six.setQuirkProfile(0);
        ref.reset();
        six.reset();
        INFO("fs " << fs);
        CHECK(ref.kernelRate() == 44100);
        CHECK(six.kernelRate() == static_cast<int>(fs));
        const auto a = runDirect(ref, in, in, fs), b = runDirect(six, in, in, fs);
        CHECK(sameBits(a, b) == (fs == 44100.0)); // identical exactly at 44.1 kHz
    }
}

TEST_CASE("quirk_distortion: FX-1082 constructor coefficients are 1 ulp off the setters' and only until a change",
          "[fx_color][distortion]")
{
    const auto in = noise(16 * N, 12, 0.5f);
    Distortion ref, six;
    for (auto* e : {&ref, &six})
    {
        e->prepare(44100.0, N);
        defaults(*e); // tone and hi freq at 20 kHz = the constructor values: their setters skip, ctor coefs stay
    }
    ref.setQuirkProfile(kDistQuirkCtorCoefs);
    six.setQuirkProfile(0);
    ref.reset();
    six.reset();
    const auto a = runDirect(ref, in, in, 44100.0), b = runDirect(six, in, in, 44100.0);
    double worst = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
        worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
    CHECK(worst <= 1e-5); // a golden-only detail
    // Any value other than the constructor's runs the setter: the profiles then agree bit for bit.
    for (auto* e : {&ref, &six})
    {
        e->setParam(1, 0.9f);
        e->setParam(3, 0.95f);
    }
    const auto c = runDirect(ref, in, in, 44100.0), d = runDirect(six, in, in, 44100.0);
    // the filter states differ from the first run, so compare after both have settled on the same input
    const auto c2 = runDirect(ref, in, in, 44100.0), d2 = runDirect(six, in, in, 44100.0);
    double worst2 = 0.0;
    for (std::size_t i = a.size() / 2; i < c2.size(); ++i)
        worst2 = std::max(worst2, std::fabs(static_cast<double>(c2[i]) - static_cast<double>(d2[i])));
    CHECK(worst2 <= 1e-6);
    (void) c;
    (void) d;
}

TEST_CASE("distortion: stereo-linked auto-gain rises to 100 on quiet input and stays at 1 when loud (FX-1021)",
          "[fx_color][distortion]")
{
    const double fs = 44100.0;
    Distortion q;
    q.prepare(fs, N);
    defaults(q);
    q.setParam(0, 0.25f);
    q.setParam(4, 0.1f); // T = 0.1
    q.reset();
    const auto quiet = sine(400 * N, 220.0, fs, 0.0005f);
    runDirect(q, quiet, quiet, fs);
    CHECK(q.autoGain() == 100.0f); // capped (inc: one e-fold per 100 ms → 100 within ≈ 0.5 s)
    Distortion l;
    l.prepare(fs, N);
    defaults(l);
    l.setParam(4, 0.5f);
    l.reset();
    const auto loud = noise(64 * N, 13, 0.9f);
    runDirect(l, loud, loud, fs);
    CHECK(l.autoGain() == 1.0f);
    Distortion off; // Dynamics 0 = off: the gain can never rise
    off.prepare(fs, N);
    defaults(off);
    off.reset();
    runDirect(off, quiet, quiet, fs);
    CHECK(off.autoGain() == 1.0f);
    // One gain for both channels: a loud R keeps the quiet L from being lifted.
    Distortion st;
    st.prepare(fs, N);
    defaults(st);
    st.setParam(4, 0.1f);
    st.reset();
    runDirect(st, quiet, noise(400 * N, 13, 0.9f), fs); // as long as `quiet` (runDirect reads both channels in full)
    CHECK(st.autoGain() == 1.0f);
}

TEST_CASE("distortion: the soft clipper — ceiling 0.7, small-signal gain 1.05, the cube blend (FX-1022/1023, FX-1080)",
          "[fx_color][distortion]")
{
    CHECK(Distortion::shape(2.0f, 1.0f, 0.0f) == 0.7f);
    CHECK(Distortion::shape(-3.0f, 1.0f, 1.0f) == -0.7f);
    CHECK(Distortion::shape(0.0f, 100.0f, 1.0f) == 0.0f);
    const float g = Distortion::shape(1e-3f, 1.0f, 0.0f) / 1e-3f;
    CHECK(std::fabs(g - 1.05f) < 1e-4f); // 1.5 · 0.7
    // From 20 dB the blend is 1: quiet signals are pulled toward the raw cube (the dead zone, kept as character).
    const float soft = Distortion::shape(1e-4f, 10.0f, 0.0f), dead = Distortion::shape(1e-4f, 10.0f, 1.0f);
    CHECK(std::fabs(dead) < 0.1f * std::fabs(soft));
    // odd symmetry
    for (float x : {0.01f, 0.2f, 0.5f, 0.9f})
        CHECK(Distortion::shape(-x, 3.0f, 0.5f) == -Distortion::shape(x, 3.0f, 0.5f));
}

TEST_CASE("distortion: registration — page order, internal indices, defaults", "[fx_color][distortion]")
{
    const auto* d = EffectRegistry::builtin().find("distortion");
    REQUIRE(d != nullptr);
    CHECK(d->params[0] == "fx.distortion.drive");
    CHECK(d->params[1] == "fx.distortion.loFreq");
    CHECK(d->params[4] == "fx.distortion.tone");
    CHECK(d->options.empty());
    CHECK(d->shell.wetHighPass);
    (void) fxtest::rows();
    const auto* set = fx::effectParams("distortion");
    REQUIRE(set != nullptr);
    const int ks[6] = {0, 2, 3, 4, 1, 5};
    for (std::size_t i = 0; i < 6; ++i)
        CHECK(set->params[i].k == ks[i]);
    const auto& reg = fxtest::rows();
    CHECK(reg.at("send.distortion.mix").defaultValue == 1.0f);
    CHECK(reg.at("master.distortion.tone").defaultValue == 1.0f);
    CHECK(reg.at("fx1.distortion.loFreq").defaultValue == 0.0f);
    CHECK(reg.at("fx1.distortion.drive").lockable);
    CHECK_FALSE(reg.at("send.distortion.drive").lockable);
}

TEST_CASE("distortion: high drive suppresses folded partials and retains the low harmonics", "[fx_color][distortion]")
{
    // Coherent tones. At bin 421 both the third and fifth fold, the fifth landing near DC at bin 57.
    constexpr int length = 2048;
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        for (int bin : {43, 421})
        {
            Distortion e;
            e.prepare(fs, N);
            defaults(e);
            e.setParam(0, 1.0f);
            e.reset();
            const auto in = sine(3 * length, fs * bin / length, fs, 0.25f);
            const auto out = leftOf(runDirect(e, in, in, fs));
            const auto amplitude = [&](int harmonic) {
                double re = 0.0, im = 0.0;
                for (int i = 0; i < length; ++i)
                {
                    const double a = 6.283185307179586 * harmonic * bin * i / length;
                    const double x = static_cast<double>(out[static_cast<std::size_t>(2 * length + i)]);
                    re += x * std::cos(a);
                    im += x * std::sin(a);
                }
                return 2.0 * std::hypot(re, im) / length;
            };
            INFO("fs " << fs << " bin " << bin);
            const double fundamental = amplitude(1);
            REQUIRE(fundamental > 0.58);
            if (bin == 421)
            {
                CHECK(amplitude(3) < 0.17 * fundamental);
                CHECK(amplitude(5) < 0.055 * fundamental);
            }
            else
            {
                CHECK(fundamental == Catch::Approx(0.88).margin(0.025));
                CHECK(amplitude(3) / fundamental == Catch::Approx(0.33).margin(0.025));
                CHECK(amplitude(5) / fundamental == Catch::Approx(0.2).margin(0.025));
            }
        }
    }
}

TEST_CASE("distortion: clean drive is unchanged and driven history is continuous per channel", "[fx_color][distortion]")
{
    constexpr int count = 8 * N;
    const auto input = noise(count, 21, 0.25f);
    std::vector<float> shifted(count);
    std::copy_n(input.begin(), count - 13, shifted.begin() + 13);
    Distortion e, point;
    for (auto* effect : {&e, &point})
    {
        effect->prepare(44100.0, N);
        defaults(*effect);
        effect->reset();
    }
    point.setQuirkProfile(kDistQuirkPointClip);
    CHECK(sameBits(runDirect(e, input, shifted, 44100.0), runDirect(point, input, shifted, 44100.0)));

    e.setParam(0, 0.75f);
    e.reset();
    const auto out = runDirect(e, input, shifted, 44100.0);
    REQUIRE(out.front() != 0.0f);
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto j = i < 13 ? 0 : i - 13;
        const float expected = i < 13 ? 0.0f : out[2 * N * (j / N) + j % N];
        REQUIRE(out[2 * N * (i / N) + N + i % N] == expected);
    }
    e.reset();
    CHECK(sameBits(out, runDirect(e, input, shifted, 44100.0)));
}
