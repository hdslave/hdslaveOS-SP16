// Every TimeStretcher in dsp::stretch::backends() keeps the same contract:
//   - consumption: Σ framesNeeded(n) / Σ n → 1 / timeRatio (steady state within 0.1 %), for time ratios 0.5–2
//   - length: a finite input comes out timeRatio times as long, within 1 %
//   - pitch: a 440 Hz sine stays at 440 Hz ± 1 Hz at every time ratio, and moves to 440·pitchScale ± 1 Hz
//     ("none" resamples: its pitch follows the speed, 440 / timeRatio)
//   - latency: an onset at input frame k sounds at output frame k·timeRatio + latencySamples() (± 10 ms)
//   - level: a steady sine keeps its RMS within 1 dB; no NaN/Inf; reset() returns to silence
//   - real time: framesNeeded() and process() never allocate (run on a real-time-marked thread)
#include "dsp/stretch/TimeStretcher.h"
#include "unit/dsp/StretchHarness.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>
#include <string_view>

namespace
{
using namespace stretchtest;
bool preservesPitch(std::string_view name) { return name != "none"; }

template <typename F> void forEachBackend(F&& f)
{
    int n = 0;
    for (const auto& e : dsp::stretch::backends())
    {
        INFO("backend " << std::string(e.name));
        auto s = e.create();
        REQUIRE(s != nullptr);
        s->prepare(kRate, 64, 2);
        f(std::string(e.name), *s);
        ++n;
    }
    CHECK(n >= 4); // pvoc, wsola, none, two-band
}
} // namespace

TEST_CASE("test_stretcher_contract: the own backends and none are listed", "[contracts][stretch]")
{
    for (const char* name : {"pvoc", "wsola", "none", "two-band"})
    {
        INFO(name);
        CHECK(dsp::stretch::findBackend(name) != nullptr);
    }
}

TEST_CASE("test_stretcher_contract: consumption follows the time ratio", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(200000, 440.0);
        for (const double t : {0.5, 0.8, 1.0, 1.25, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const int out = 44100;
            const auto o = run(s, in, in, out);
            CHECK_FALSE(o.allocated);
            // Steady state: between output blocks 200 and the last.
            const long c0 = o.consumedAt[200], c1 = o.consumedAt.back();
            const double outSpan = static_cast<double>(out - 201 * 64);
            const double rate = static_cast<double>(c1 - c0) / outSpan; // input frames per output frame
            CHECK(std::fabs(rate * t - 1.0) < 1.0e-3);
        }
    });
}

TEST_CASE("test_stretcher_contract: length within 1 % for time ratios 0.5-2", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const int frames = 88200; // 2 s of 440 Hz, then silence
        const auto in = sine(frames, 440.0);
        for (const double t : {0.5, 0.8, 1.25, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const int out = static_cast<int>(frames * t) + 22050;
            const auto o = run(s, in, in, out);
            CHECK_FALSE(o.allocated);
            const long end = endOf(o.l, 0.5 * 0.5 / std::sqrt(2.0)); // half the steady RMS
            const double expected = frames * t;
            INFO("end " << end << " expected " << expected);
            CHECK(std::fabs(static_cast<double>(end) - expected) <= 0.01 * expected);
        }
    });
}

TEST_CASE("test_stretcher_contract: 440 Hz stays 440 Hz +-1 Hz, pitch scale moves it", "[contracts][stretch]")
{
    forEachBackend([](const std::string& name, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(250000, 440.0);
        struct Case
        {
            double t, p;
        };
        for (const Case c : {Case {0.5, 1.0}, Case {0.8, 1.0}, Case {1.0, 1.0}, Case {1.25, 1.0}, Case {2.0, 1.0},
                             Case {1.0, std::exp2(7.0 / 12.0)}, Case {1.25, std::exp2(7.0 / 12.0)},
                             Case {0.8, std::exp2(-12.0 / 12.0)}, Case {2.0, std::exp2(12.0 / 12.0)}})
        {
            INFO("timeRatio " << c.t << " pitch " << c.p);
            s.setRatios(c.t, c.p);
            s.reset();
            const auto o = run(s, in, in, 66150);
            CHECK_FALSE(o.allocated);
            CHECK(finite(o.l));
            const double expected = preservesPitch(name) ? 440.0 * c.p : 440.0 / c.t;
            const double f = frequency(o.l, 11025, 66150);
            INFO("measured " << f << " expected " << expected);
            CHECK(std::fabs(f - expected) <= 1.0);
            const double fr = frequency(o.r, 11025, 66150);
            CHECK(std::fabs(fr - expected) <= 1.0);
        }
    });
}

TEST_CASE("test_stretcher_contract: the onset sounds at the declared latency", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const int start = 22050;
        const auto in = sine(start + 66150, 440.0, 0.5f, start);
        for (const double t : {0.5, 1.0, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const auto o = run(s, in, in, static_cast<int>(start * t) + 22050);
            const long on = onset(o.l, 0.5 * 0.5 / std::sqrt(2.0));
            const double expected = start * t + s.latencySamples();
            INFO("onset " << on << " expected " << expected);
            CHECK(std::fabs(static_cast<double>(on) - expected) <= 441.0);
        }
    });
}

TEST_CASE("test_stretcher_contract: level kept within 1 dB, reset returns to silence", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(200000, 440.0);
        const double ref = 0.5 / std::sqrt(2.0);
        for (const double t : {0.5, 1.0, 2.0})
        {
            INFO("timeRatio " << t);
            s.setRatios(t, 1.0);
            s.reset();
            const auto o = run(s, in, in, 44100);
            const double db = 20.0 * std::log10(rms(o.l, 11025, 44100) / ref);
            INFO("level " << db << " dB");
            CHECK(std::fabs(db) <= 1.0);
        }
        s.reset();
        const std::vector<float> silence;
        const auto o = run(s, silence, silence, 8192);
        CHECK(rms(o.l, 0, 8192) == 0.0);
        CHECK(rms(o.r, 0, 8192) == 0.0);
    });
}

TEST_CASE("test_stretcher_contract: ratio changes every block stay finite and in step", "[contracts][stretch]")
{
    forEachBackend([](const std::string&, dsp::stretch::TimeStretcher& s) {
        const auto in = sine(400000, 330.0);
        s.setRatios(1.0, 1.0);
        s.reset();
        double expected = 0.0;
        double t = 1.0;
        const auto o = run(s, in, in, 88200, 64, [&](int b, dsp::stretch::TimeStretcher& st) {
            t = 0.5 + 1.5 * (0.5 + 0.5 * std::sin(b * 0.05)); // 0.5…2, a slow sweep
            const double p = std::exp2((b % 97 - 48) / 48.0);  // −12…+12 st
            st.setRatios(t, p);
            expected += 64.0 / t;
        });
        CHECK_FALSE(o.allocated);
        CHECK(finite(o.l));
        CHECK(finite(o.r));
        CHECK(rms(o.l, 22050, 88200) > 0.1);
        // Total consumption against Σ n / t: the only difference is the look-ahead, which depends on the current ratio
        // (≤ W/2·(1 + 1/R) + search + one analysis hop, a few thousand frames; 8192 bounds it for every backend).
        CHECK(std::fabs(static_cast<double>(o.consumed) - expected) <= 8192.0);
    });
}

TEST_CASE("test_stretcher_contract: wsola at 1.0x plays the input frame for frame", "[contracts][stretch]")
{
    // At time ratio 1 and pitch 1 each grain starts where the previous one continues, so the Hann grains add back up
    // to the input. Decaying stereo bursts (100 Hz left, 103 Hz right) used to pull the search a few frames off the
    // natural continuation at each new burst, so the output slipped against the input.
    const int frames = 6 * 24000;
    std::vector<float> l(static_cast<std::size_t>(frames)), r(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i)
    {
        const int p = i % 24000;
        const double e = std::exp(-p / 3000.0);
        l[static_cast<std::size_t>(i)] = static_cast<float>(e * std::sin(2.0 * M_PI * 100.0 * p / kRate));
        r[static_cast<std::size_t>(i)] = static_cast<float>(e * std::sin(2.0 * M_PI * 103.0 * p / kRate));
    }
    auto s = dsp::stretch::findBackend("wsola")();
    s->prepare(kRate, 64, 2);
    for (const int tier : {0, 1})
    {
        INFO("tier " << tier);
        s->setQuality(tier);
        s->setRatios(1.0, 1.0);
        s->reset();
        const int out = frames - 8192;
        const auto o = run(*s, l, r, out);
        CHECK_FALSE(o.allocated);
        const int lag = s->latencySamples();
        float worst = 0.0f;
        for (int i = 4096 + lag; i < out; ++i)
        {
            const auto k = static_cast<std::size_t>(i - lag), j = static_cast<std::size_t>(i);
            worst = std::max({worst, std::fabs(o.l[j] - l[k]), std::fabs(o.r[j] - r[k])});
        }
        CHECK(worst < 1.0e-6f);
    }
}

TEST_CASE("TWO BAND: bass stays in tune and the crossover keeps its level", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    for (const double hz : {55.0, 110.0})
    {
        const auto in = sine(88200, hz);
        const double pitch = std::exp2(7.0 / 12.0);
        s->setRatios(1.25, pitch);
        s->reset();
        const auto o = run(*s, in, in, 88200);
        CHECK_FALSE(o.allocated);
        CHECK(std::abs(frequency(o.l, 5000, 83000) - hz * pitch) < 0.5);
        CHECK(std::abs(20.0 * std::log10(rms(o.l, 5000, 83000) * std::sqrt(8.0))) < 1.0);
    }
}

TEST_CASE("TWO BAND: the bass overlap keeps its level at maximum stretch and pitch", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    s->setRatios(4.0, 2.0);
    s->reset();
    const auto in = sine(44100, 55.0);
    const auto o = run(*s, in, in, 54000);
    double quietest = 1.0;
    for (std::size_t i = 6000; i < 52000; i += 128)
        quietest = std::min(quietest, rms(o.l, i, i + 401)); // one 110 Hz cycle
    CHECK(quietest > 0.34);
}

TEST_CASE("TWO BAND: pitched stereo hits stay on the timeline across block and ring boundaries", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    const int hits[] = {0, 4999, 12113, 18757, 32580, 46080, 54321, 65536, 87777, 99123};
    constexpr int frames = 110000;
    std::vector<float> l(frames), r(frames);
    for (const int hit : hits)
    {
        l[static_cast<std::size_t>(hit)] = 1.0f;
        r[static_cast<std::size_t>(hit)] = -0.25f;
    }
    for (const auto time : {0.5, 1.0, 1.25, 2.0})
    {
        INFO(time);
        s->setRatios(time, time == 1.0 ? 1.0 : 2.0);
        s->reset();
        const int length = static_cast<int>(frames * time);
        const auto a = run(*s, l, r, length, 64);
        s->reset();
        const auto b = run(*s, l, r, length, 37);
        CHECK_FALSE(a.allocated);
        CHECK((a.l == b.l));
        CHECK((a.r == b.r));
        int loud = 0;
        for (std::size_t i = 0; i < a.l.size(); ++i)
            loud += std::abs(a.l[i]) > 0.5f ? 1 : 0;
        CHECK(loud == static_cast<int>(std::size(hits)));
        for (const int hit : hits)
        {
            const auto at = static_cast<std::size_t>(std::lround(hit * time));
            const auto peak = a.l[at] > 0.5f ? at : at + 1;
            CHECK(a.l[peak] == Catch::Approx(1.0f));
            CHECK(a.r[peak] == Catch::Approx(-0.25f));
        }
        if (time == 1.0)
        {
            CHECK(a.l == l);
            CHECK(a.r == r);
        }
    }
}

TEST_CASE("TWO BAND: sustained fractional matches agree across batch and tile boundaries", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 128, 2);
    const auto left = sine(150000, 110.0);
    const auto right = sine(150000, 164.8);
    for (double time : {0.5, 1.25})
        for (double pitch : {0.5, 1.0, 2.0})
        {
            CAPTURE(time, pitch);
            s->setRatios(time, pitch);
            s->reset();
            const auto a = run(*s, left, right, 70001, 128);
            s->reset();
            const auto b = run(*s, left, right, 70001, 13);
            CHECK_FALSE(a.allocated);
            CHECK(a.consumed == b.consumed);
            CHECK((a.l == b.l));
            CHECK((a.r == b.r));
            CHECK(rms(a.l, 4096, 69000) > 0.25);
        }
}

TEST_CASE("TWO BAND: mono and stereo agree after reset, including the cheaper tier", "[stretch][two-band]")
{
    auto mono = dsp::stretch::makeTwoBand();
    auto stereo = dsp::stretch::makeTwoBand();
    mono->prepare(48000, 64, 1);
    stereo->prepare(48000, 64, 2);
    const auto in = sine(96000, 200.0);
    for (const int tier : {0, 1})
    {
        for (auto* s : {mono.get(), stereo.get()})
        {
            s->setQuality(tier);
            s->reset();
            s->setRatios(0.25, 0.5);
        }
        const auto a = run(*mono, in, {}, 22050);
        const auto b = run(*stereo, in, in, 22050);
        CHECK((a.l == b.l));
        CHECK(a.l == b.r);
        CHECK(rms(a.r, 0, 22050) == 0.0);
        CHECK(finite(a.l));
    }
}

TEST_CASE("TWO BAND: stereo cancellation does not lose pitch or collapse the side signal", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    for (double hz : {55.0, 110.0, 440.0})
    {
        INFO(hz);
        const auto left = sine(88200, hz);
        auto right = left;
        for (auto& x : right)
            x = -x;
        s->setRatios(1.25, 1.0);
        s->reset();
        const auto out = run(*s, left, right, 88200);
        CHECK(std::abs(frequency(out.l, 5000, 83000) - hz) < 0.5);
        CHECK(std::abs(20.0 * std::log10(rms(out.l, 5000, 83000) * std::sqrt(8.0))) < 1.0);
        float mid = 0.0f;
        for (std::size_t i = 0; i < out.l.size(); ++i)
            mid = std::max(mid, std::abs(out.l[i] + out.r[i]));
        CHECK(mid < 1.0e-6f);
    }
}

TEST_CASE("TWO BAND: an attack after a short silent lead-in stays on time", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    for (const int hit : {1, 73, 256, 511, 707})
    {
        std::vector<float> in(4096);
        in[static_cast<std::size_t>(hit)] = 1.0f;
        for (const double time : {0.25, 1.25, 4.0})
        {
            CAPTURE(hit, time);
            s->setRatios(time, 2.0);
            s->reset();
            const auto out = run(*s, in, in, 8192);
            const auto pos = static_cast<std::size_t>(hit * time);
            CHECK(std::max(out.l[pos], out.l[pos + 1]) == Catch::Approx(1.0f));
            CHECK(std::count_if(out.l.begin(), out.l.end(), [](float x) { return x > 0.5f; }) == 1);
        }
    }
}

TEST_CASE("Stretch: sharp attacks over a sustained note do not repeat or cut the note", "[stretch][stability]")
{
    // An unbroken low note with short, bright ticks. Between the ticks neither channel should
    // have a sudden step, even when an outgoing grain reaches the next attack before its beat.
    auto left = sine(110250, 83.0, 0.14f);
    auto right = sine(110250, 107.0, 0.11f);
    struct Setting
    {
        double time, pitch;
        int tier;
    };
    constexpr int interval = 11025;
    for (std::size_t i = interval; i < left.size(); i += interval)
    {
        left[i] += 0.75f;
        right[i] -= 0.36f;
    }
    for (const auto backend : {"two-band", "wsola"})
    {
        auto s = dsp::stretch::findBackend(backend)();
        s->prepare(kRate, 64, 2);
        for (const auto [time, pitch, tier] : {Setting {0.8, 1.0, 0}, Setting {1.25, 1.0, 0}, Setting {0.5, 0.5, 0},
                                              Setting {0.8, 1.0, 1}, Setting {1.25, 1.0, 1}, Setting {0.5, 0.5, 1}})
        {
            CAPTURE(backend, time, pitch, tier);
            s->setQuality(tier);
            s->setRatios(time, pitch);
            s->reset();
            const auto out = run(*s, left, right, static_cast<int>(96000 * time));
            CHECK_FALSE(out.allocated);
            // At half pitch Hermite interpolation spreads a one-sample tick over seven samples.
            // Its first nonzero tap can precede the peak by three samples.
            const int radius = pitch == 0.5 ? 7 : 3;
            float step = 0, weakest = 1;
            for (std::size_t i = 1; i < out.l.size(); ++i)
            {
                const double offset = std::remainder(static_cast<double>(i), interval * time);
                if (std::abs(offset) > radius)
                    step = std::max({step, std::abs(out.l[i] - out.l[i - 1]), std::abs(out.r[i] - out.r[i - 1])});
            }
            for (int beat = 1; beat <= 8; ++beat)
            {
                const auto i = static_cast<std::size_t>(std::lround(beat * interval * time));
                const auto* peak = out.l.data() + i;
                weakest = std::min(weakest, *std::max_element(peak - 3, peak + 4));
            }
            CHECK(step < 0.02f);
            CHECK(weakest > 0.50f);
        }
    }
}

TEST_CASE("WSOLA: opposite stereo channels stay in tune", "[stretch][stability]")
{
    auto s = dsp::stretch::makeWsola();
    s->prepare(kRate, 64, 2);
    const auto left = sine(110250, 220.0);
    auto right = left;
    for (auto& v : right)
        v = -v;
    s->setRatios(1.25, 1.0);
    s->reset();
    const auto out = run(*s, left, right, 88200);
    CHECK(std::abs(frequency(out.l, 5000, 83000) - 220.0) < 0.5);
    CHECK(rms(out.l, 5000, 83000) > 0.34);
    s->reset();
    const auto same = run(*s, left, left, 88200);
    CHECK((out.l == same.l));
}

TEST_CASE("TWO BAND: unity consumes exactly the input until the first tempo change", "[stretch][stability]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    const auto left = sine(32768, 97.0);
    const auto right = sine(32768, 116.0);
    s->setRatios(1.0, 1.0);
    s->reset();
    constexpr int start = 128 * 64;
    const auto out = run(*s, left, right, 16384, 64, [](int b, dsp::stretch::TimeStretcher& st) {
        if (b == 128)
            st.setRatios(1.25, 1.0);
    });
    CHECK_FALSE(out.allocated);
    CHECK(out.consumedAt[127] == start);
    CHECK(std::equal(left.begin(), left.begin() + start, out.l.begin()));
    CHECK(std::equal(right.begin(), right.begin() + start, out.r.begin()));
    CHECK(std::abs(out.l[start] - left[start]) < 1.0e-6f);
    CHECK(std::abs(out.r[start] - right[start]) < 1.0e-6f);
    CHECK(rms(out.l, start, out.l.size()) > 0.25);
}

TEST_CASE("TWO BAND: pad starts bound the initial pull and build the search lead gradually", "[stretch][stability]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    const auto in = sine(32768, 55.0);
    for (double time : {0.25, 0.5, 1.25, 4.0})
        for (double pitch : {0.5, 1.0, 2.0})
        {
            CAPTURE(time, pitch);
            s->setRatios(time, pitch);
            s->reset();
            const auto out = run(*s, in, in, 4096);
            // One usable tile and two filter guards. The fastest clock and
            // a typical drum loop both need at most two extra frames per sample.
            const int growth = time <= 0.5 || (time == 1.25 && pitch == 1.0) ? 2 : 4;
            const auto limit = static_cast<int>(std::ceil(64 / time)) + growth * 64;
            CHECK(out.consumedAt.front() <= 3 * 256 + limit);
            int largest = 0;
            for (std::size_t i = 1; i < out.consumedAt.size(); ++i)
                largest = std::max(largest, static_cast<int>(out.consumedAt[i] - out.consumedAt[i - 1]));
            CHECK(largest <= limit);
            CHECK_FALSE(out.allocated);
            CHECK(finite(out.l));
            CHECK(rms(out.l, 0, 4096) > 0.23);
        }
}

TEST_CASE("TWO BAND: fast playback waits for the first bass match", "[stretch][stability]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    const auto in = sine(65536, 33.0);
    // Inspect the first overlaps, before the lookahead reaches its steady size.
    for (double time : {0.25, 0.26, 0.5})
        for (double pitch : {0.5, 1.0, 2.0})
        {
            CAPTURE(time, pitch);
            s->setRatios(time, pitch);
            s->reset();
            const auto out = run(*s, in, in, 12288);
            CHECK(std::abs(frequency(out.l, 2048, 11264) - 33.0 * pitch) < 0.08);
            CHECK(rms(out.l, 2048, 11264) > 0.32);
        }
}

TEST_CASE("TWO BAND: a constant input stays flat across filter boundaries", "[stretch][stability]")
{
    // The two bands read different parts of the same note. Even small errors at the end of the
    // reverse filter's lookahead can turn into a repeating step once the bands are out of phase.
    auto s = dsp::stretch::makeTwoBand();
    const std::vector<float> in(65536, 0.25f);
    for (const double rate : {44100.0, 48000.0, 96000.0})
    {
        CAPTURE(rate);
        s->prepare(rate, 64, 2);
        s->setRatios(1.25, 1.0);
        s->reset();
        const auto out = run(*s, in, in, 49152, 64, [](int b, dsp::stretch::TimeStretcher& st) {
            st.setRatios(b % 32 < 16 ? 1.25 : 0.8, b % 48 < 24 ? 0.75 : 1.5);
        });
        CHECK_FALSE(out.allocated);
        float error = 0.0f;
        for (std::size_t i = 16384; i < out.l.size(); ++i)
            error = std::max(error, std::abs(out.l[i] - 0.25f));
        CHECK(error < 1.0e-5f);
    }
}

TEST_CASE("Stretch: deep bass stays in tune without level pumping", "[stretch][stability]")
{
    for (const char* backend : {"wsola", "two-band"})
    {
        auto s = dsp::stretch::findBackend(backend)();
        s->prepare(kRate, 64, 2);
        for (const int tier : {0, 1})
            for (const double hz : {41.2, 55.0})
                for (const double pitch : {0.5, 1.0})
                {
                    CAPTURE(backend, tier, hz, pitch);
                    const auto in = sine(65536, hz);
                    s->setQuality(tier);
                    s->setRatios(1.25, pitch);
                    s->reset();
                    const auto out = run(*s, in, in, 65536);
                    CHECK_FALSE(out.allocated);
                    const auto period = static_cast<std::size_t>(std::lround(kRate / (hz * pitch)));
                    double quietest = 1.0;
                    for (std::size_t i = 8192; i + period < out.l.size(); i += 128)
                        quietest = std::min(quietest, rms(out.l, i, i + period));
                    CHECK(quietest > 0.34);
                    CHECK(std::abs(frequency(out.l, 8192, out.l.size()) - hz * pitch) < 0.15);
                }
    }
}

TEST_CASE("TWO BAND: fractional grain alignment preserves the treble", "[stretch][two-band]")
{
    auto s = dsp::stretch::makeTwoBand();
    s->prepare(kRate, 64, 2);
    const auto in = sine(65536, 9500.0);
    s->setRatios(1.25, 1.0);
    s->reset();
    const auto out = run(*s, in, in, 65536);
    CHECK(rms(out.l, 8192, out.l.size()) > 0.325);
}

TEST_CASE("Stretch: fast drum rolls after a quiet lead-in keep every beat", "[stretch][stability]")
{
    // At +12 semitones, 50 ms between hits leaves only 78 frames between WSOLA windows.
    // Move the first hit to both sides of the onset detector's tile boundary.
    constexpr int spacing = 2205;
    for (const int first : {137, 256, 990})
    {
        auto in = sine(32768, 55.0, 0.13f);
        for (int hit = first; hit + 90 < static_cast<int>(in.size()); hit += spacing)
            for (int j = 0; j < 90; ++j)
                in[static_cast<std::size_t>(hit + j)] += 0.7f * std::exp(-0.12f * static_cast<float>(j));
        for (const char* backend : {"two-band", "wsola"})
        {
            auto s = dsp::stretch::findBackend(backend)();
            s->prepare(kRate, 64, 2);
            for (const double time : {0.8, 1.25, 2.0})
            {
                CAPTURE(backend, first, time);
                s->setRatios(time, 2.0);
                s->reset();
                const auto out = run(*s, in, in, static_cast<int>(24000 * time));
                CHECK_FALSE(out.allocated);
                float weakest = 1.0f, between = 0.0f;
                for (int hit = first; hit < 24000; hit += spacing)
                {
                    const auto* at = out.l.data() + std::lround(hit * time);
                    weakest = std::min(weakest, *std::max_element(at - 6, at + 7));
                }
                for (std::size_t i = 0; i < out.l.size(); ++i)
                {
                    const double d = std::remainder(static_cast<double>(i) - first * time, spacing * time);
                    if (d < -12.0 || d > 40.0)
                        between = std::max(between, std::abs(out.l[i]));
                }
                CHECK(weakest > 0.35f);
                CHECK(between < 0.22f);
            }
        }
    }
}

TEST_CASE("WSOLA: bass harmonics do not retrigger the attack detector", "[stretch][stability]")
{
    constexpr double hz = 49.0;
    std::vector<float> in(44100);
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        const double t = static_cast<double>(i) / kRate;
        const double p = 2.0 * M_PI * t * hz;
        const double a = std::sin(std::min(1.0, t / 0.005) * M_PI / 2.0);
        in[i] = static_cast<float>(0.44 * a * a * std::exp(-0.58 * t) *
                                   (std::sin(p) + 0.24 * std::sin(2 * p) + 0.11 * std::sin(3 * p) + 0.045 * std::sin(5 * p)));
    }
    auto s = dsp::stretch::makeWsola();
    s->prepare(kRate, 64, 2);
    s->setRatios(1.25, 1.0);
    s->reset();
    const auto out = run(*s, in, in, 50000);
    CHECK(std::abs(frequency(out.l, 8192, 49000) - hz) < 0.15);
}
