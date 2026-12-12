// 16- and 24-bit sample memory in the voices (dsp/SampleBuffer.h, engine/voice/VoiceHead.cpp): a sample held as
// int16 or packed 24-bit plays bit for bit what the same sample held as float plays — every interpolator, pitch (to
// the 16× limit, several window passes a block), reverse, loops with their seam, region edges, retriggers into the
// tail, the BROWSE preview voice. Each case runs once per packed format.
#include "VoiceHarness.h"

#include "engine/voice/VoiceHead.h"
#include "engine/voice/stretch/StretcherBank.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

using namespace voicetest;
using engine::voice::InterpolatorKind;
using engine::voice::TrackVoice;

namespace
{
using Ptr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

// The same 16- or 24-bit audio twice: packed (what the loader now keeps) and as float (what it kept before).
struct Pair
{
    Ptr packed, float32;
    Pair(int frames, int channels, std::uint32_t seed, dsp::SampleFormat format)
        : packed(dsp::allocateSampleBuffer(frames, channels, kRate, format)),
          float32(dsp::allocateSampleBuffer(frames, channels, kRate, dsp::SampleFormat::Float32))
    {
        REQUIRE(packed);
        REQUIRE(float32);
        const bool wide = format == dsp::SampleFormat::Int24;
        const int top = wide ? 8388607 : 32767;
        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> v(-top - 1, top);
        for (int c = 0; c < channels; ++c)
        {
            float* f = dsp::writableChannel(float32.get(), c);
            for (int i = 0; i < frames; ++i)
            {
                // full-scale noise with a slow sine under it, so every interpolator has something to round
                const int x = (v(rng) / 4) + static_cast<int>(0.6 * top * std::sin(0.013 * i + c));
                const int y = std::clamp(x, -top - 1, top);
                if (wide)
                {
                    const auto u = static_cast<std::uint32_t>(y);
                    dsp::writableInt24(packed.get(), c)[i] = dsp::Int24 {
                        {static_cast<std::uint8_t>(u), static_cast<std::uint8_t>(u >> 8),
                         static_cast<std::uint8_t>(u >> 16)}};
                    // the decoder's 24-bit conversion: the value at the top of an int32, times 2^-31
                    f[i] = static_cast<float>(static_cast<std::int32_t>(u << 8)) * (1.0f / 2147483648.0f);
                }
                else
                {
                    dsp::writableInt16(packed.get(), c)[i] = static_cast<std::int16_t>(y);
                    f[i] = static_cast<float>(y) / 32768.0f; // the decoder's 16-bit conversion
                }
            }
        }
    }
};

bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

struct Scenario
{
    InterpolatorKind quality;
    float cents;
    bool reverse, loop;
    std::int64_t start, length, loopStart;
};

Rendered play(const dsp::SampleBuffer* b, const Scenario& s, int blocks)
{
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setSample(b);
    v.setQuality(s.quality);
    auto out = run(v, blocks, [&](int block) {
        const auto p = playback(s.start, s.length, s.loop, s.loopStart, s.reverse, s.cents);
        if (block == 0 || block == blocks / 2) // the retrigger hands the first note to the tail
            v.start(p, 0.0f, block == 0 ? 0 : 17, 1.0f);
        if (block == blocks / 2 + 3)
            v.setModCents(static_cast<int>(engine::voice::ModSource::Transpose), 350.0f); // a pitch change while playing
    });
    v.setSample(nullptr);
    return out;
}
} // namespace

TEST_CASE("voice.int16: a 16- or 24-bit sample plays bit for bit as its float copy", "[voice][int16][int24]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    const std::vector<Scenario> scenarios {
        {InterpolatorKind::Hermite4, 0.0f, false, false, 0, engine::voice::kWholeSample, 0},     // the copy path
        {InterpolatorKind::Hermite4, 0.0f, true, false, 0, engine::voice::kWholeSample, 0},      // reverse copy
        {InterpolatorKind::Hermite4, 300.0f, false, false, 1234, 20000, 0},                       // pitched
        {InterpolatorKind::Hermite4, -1900.0f, true, true, 500, 9000, 3000},                      // reverse loop
        {InterpolatorKind::Hermite4, 4800.0f, false, true, 0, engine::voice::kWholeSample, 7000}, // 16×: passes
        {InterpolatorKind::Hermite4, 4800.0f, true, false, 0, engine::voice::kWholeSample, 0},
        {InterpolatorKind::Hermite4, 37.0f, false, true, 3, 4001, 2999},                          // short loop seam
        {InterpolatorKind::Sinc16, 0.0f, false, false, 0, engine::voice::kWholeSample, 0},
        {InterpolatorKind::Sinc16, 700.0f, false, true, 100, 30000, 5000},
        {InterpolatorKind::Sinc16, -700.0f, true, true, 100, 30000, 5000},
        {InterpolatorKind::Sinc16, 3600.0f, true, false, 0, engine::voice::kWholeSample, 0},
        {InterpolatorKind::Linear, 450.0f, false, true, 0, 12000, 6000},
        {InterpolatorKind::Linear, -450.0f, true, false, 2, 12000, 0},
    };
    for (const int channels : {1, 2})
    {
        const Pair pair(40000, channels, static_cast<std::uint32_t>(channels), format);
        for (std::size_t k = 0; k < scenarios.size(); ++k)
        {
            INFO("format " << static_cast<int>(format) << ", " << channels << " channel(s), scenario " << k);
            const auto a = play(pair.packed.get(), scenarios[k], 300);
            const auto b = play(pair.float32.get(), scenarios[k], 300);
            float peak = 0.0f;
            for (const float x : b.mainL)
                peak = std::max(peak, std::abs(x));
            CHECK(peak > 0.1f); // it played
            CHECK(sameBits(a.mainL, b.mainL));
            CHECK(sameBits(a.mainR, b.mainR));
            CHECK(sameBits(a.tailL, b.tailL));
            CHECK(sameBits(a.tailR, b.tailR));
        }
        CHECK(pair.packed->refs.load() == 0); // every head released its reference
    }
}

TEST_CASE("stretch voice: float and packed pulls match the block reader through loops and retriggers",
          "[stretch][voice][int16][int24]")
{
    using engine::voice::StretchMode;
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    const auto mode = GENERATE(StretchMode::MasterTempo, StretchMode::TwoBand);
    for (int channels : {1, 2})
    {
        CAPTURE(format, mode, channels);
        const Pair pair(5000, channels, 715u, format);
        auto render = [&](const SampleBuffer* sample, InterpolatorKind kind)
        {
            engine::voice::stretch::StretcherBank bank;
            bank.prepare(kRate, kBlockFrames);
            TrackVoice v;
            v.prepare(kRate, kBlockFrames);
            v.attachStretch(&bank, 0);
            v.setSample(sample);
            v.setQuality(kind);
            auto params = playback(3, 4611, true, 137, false, 300.0f);
            params.stretch = mode;
            auto audio = run(v, 224, [&](int block) {
                bank.beginBlock({});
                v.setTempo(block < 64 ? 96.0 : 240.0, 120.0f);
                if (block == 0 || block == 117)
                    v.start(params, 0.0f, block == 0 ? 0 : 17, 1.0f);
            });
            CHECK(v.stretching());
            return audio;
        };
        // At unity input step the linear reader returns the exact sample and always takes the block path.
        const auto reference = render(pair.float32.get(), InterpolatorKind::Linear);
        CHECK(std::any_of(reference.mainL.begin(), reference.mainL.end(), [](float x) { return std::abs(x) > 0.1f; }));
        CHECK(std::any_of(reference.tailL.begin(), reference.tailL.end(), [](float x) { return x != 0.0f; }));
        for (auto* sample : {pair.float32.get(), pair.packed.get()})
        {
            const auto out = render(sample, InterpolatorKind::Hermite4);
            CHECK(sameBits(reference.mainL, out.mainL));
            CHECK(sameBits(reference.mainR, out.mainR));
            CHECK(sameBits(reference.tailL, out.tailL));
            CHECK(sameBits(reference.tailR, out.tailR));
            CHECK(sample->refs.load() == 0);
        }
    }
}

TEST_CASE("voice.int16: the read head at any step reads the window it needs", "[voice][int16][int24]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    // Direct Head use (the shared core of TrackVoice and PreviewVoice) with steps past the voices' limit: one output
    // frame per pass and more, both directions, every interpolator.
    const Pair pair(6000, 2, 99, format);
    for (const auto kind : {InterpolatorKind::Hermite4, InterpolatorKind::Sinc16, InterpolatorKind::Linear})
        for (const double rate : {1.0, 0.25, 7.5, 31.0, 700.0})
            for (const bool reverse : {false, true})
            {
                INFO("format " << static_cast<int>(format) << " kind " << static_cast<int>(kind) << " rate " << rate
                               << " reverse " << reverse);
                engine::voice::Head h[2];
                const engine::voice::Region region {0, 0, 6000, false, reverse};
                std::vector<float> out[2][2];
                for (int which = 0; which < 2; ++which)
                {
                    const auto* b = which == 0 ? pair.packed.get() : pair.float32.get();
                    engine::voice::beginHead(h[which], b, region, engine::voice::kernels::toFixed(rate), kind);
                    alignas(16) float l[kBlockFrames], r[kBlockFrames], sl[kBlockFrames], sr[kBlockFrames];
                    float* o[2] = {l, r};
                    float* scratch[2] = {sl, sr};
                    for (int block = 0; block < 40 && h[which].active && ! h[which].finished; ++block)
                    {
                        engine::voice::renderHead(h[which], o, kBlockFrames, scratch);
                        out[which][0].insert(out[which][0].end(), l, l + kBlockFrames);
                        out[which][1].insert(out[which][1].end(), r, r + kBlockFrames);
                    }
                    engine::voice::endHead(h[which]);
                }
                REQUIRE_FALSE(out[0][0].empty());
                CHECK(sameBits(out[0][0], out[1][0]));
                CHECK(sameBits(out[0][1], out[1][1]));
            }
}

TEST_CASE("voice.int16: the voices' one sample reader (GRAIN, WAVE tables) reads int16 or 24-bit as its float copy",
          "[voice][int16][int24][grain]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    // readFrames is what the GRAIN cloud and the WAVE table builder read through: signed steps from any position,
    // whole frames at rate ±1 (the copy) included, every interpolator, mono and stereo.
    namespace k = engine::voice::kernels;
    for (const int channels : {1, 2})
    {
        const Pair pair(8000, channels, 7u + static_cast<std::uint32_t>(channels), format);
        std::mt19937 rng(42);
        std::uniform_real_distribution<double> at(800.0, 7000.0); // every tap inside the sample at these rates
        for (const auto kind : {InterpolatorKind::Hermite4, InterpolatorKind::Sinc16, InterpolatorKind::Linear})
            for (const double rate : {1.0, -1.0, 0.5, -0.75, 2.25, -3.0, 11.0})
                for (int trial = 0; trial < 8; ++trial)
                {
                    // half the trials on a whole frame (the unpitched copy at rate ±1)
                    const double pos = (trial & 1) != 0 ? std::floor(at(rng)) : at(rng);
                    INFO("format " << static_cast<int>(format) << " channels " << channels << " kind "
                                   << static_cast<int>(kind) << " rate " << rate << " pos " << pos);
                    constexpr int m = 64; // lint-ok: the reader's block
                    std::vector<float> out[2][2];
                    for (int which = 0; which < 2; ++which)
                    {
                        alignas(16) float l[m] = {}, r[m] = {};
                        float* o[2] = {l, r};
                        engine::voice::readFrames(which == 0 ? pair.packed.get() : pair.float32.get(),
                                                  k::toFixed(pos), k::toFixed(rate), kind, o, m);
                        out[which][0].assign(l, l + m);
                        out[which][1].assign(r, r + m);
                    }
                    CHECK(sameBits(out[0][0], out[1][0]));
                    if (channels == 2)
                        CHECK(sameBits(out[0][1], out[1][1]));
                }
    }
}

TEST_CASE("voice.int16: the BROWSE preview voice plays an int16 or 24-bit buffer as its float copy",
          "[voice][int16][int24]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    INFO("format " << static_cast<int>(format));
    const Pair pair(9000, 2, 5, format);
    std::vector<float> got[2][2];
    for (int which = 0; which < 2; ++which)
    {
        engine::voice::PreviewVoice v;
        v.prepare(kRate);
        v.install(which == 0 ? pair.packed.get() : pair.float32.get());
        for (int block = 0; block < 160; ++block)
        {
            alignas(16) float l[kBlockFrames] {}, r[kBlockFrames] {};
            {
                base::rt::ScopedRealtimeThread realtime;
                v.render(l, r);
            }
            got[which][0].insert(got[which][0].end(), l, l + kBlockFrames);
            got[which][1].insert(got[which][1].end(), r, r + kBlockFrames);
        }
        v.install(nullptr);
        alignas(16) float l[kBlockFrames] {}, r[kBlockFrames] {};
        for (int block = 0; block < 4; ++block)
            v.render(l, r); // the fade-out ends the head and drops its reference
    }
    CHECK(sameBits(got[0][0], got[1][0]));
    CHECK(sameBits(got[0][1], got[1][1]));
}

TEST_CASE("voice: touch strip scratches packed PCM bit for bit, then resumes sample playback", "[voice][scratch]")
{
    const auto format = GENERATE(dsp::SampleFormat::Int16, dsp::SampleFormat::Int24);
    const bool direct = GENERATE(false, true);
    const Pair b(10000, 2, 5, format);
    const auto playScratch = [direct](const dsp::SampleBuffer* sample) {
        TrackVoice voice;
        voice.prepare(kRate, kBlockFrames);
        voice.setSample(sample);
        std::int64_t high = 0, low = 0;
        const auto rendered = run(voice, 96, [&](int block) {
            const float position = block < 40 ? 0.7f + 0.007f * static_cast<float>(block)
                                              : 0.97f - 0.022f * static_cast<float>(block - 40);
            voice.setScratch(block < 82, position, block < 76, block >= 76 && block < 82, direct);
            if (block == 0)
                voice.start(playback(2000, 6000, false), 0, 17, 0);
        }, [&](int block) {
            if (block == 40)
                high = voice.position();
            if (block == 82)
                low = voice.position();
        });
        CHECK(high > 2100);
        CHECK(low >= 2000);
        CHECK(low < high);
        CHECK(voice.position() > low);
        CHECK(std::any_of(rendered.mainL.begin(), rendered.mainL.end(), [](float x) { return x != 0; }));
        return rendered;
    };
    const auto reference = playScratch(b.float32.get());
    const auto packed = playScratch(b.packed.get());
    CHECK(sameBits(reference.mainL, packed.mainL));
    CHECK(sameBits(reference.mainR, packed.mainR));
}

TEST_CASE("voice: scratch HOLD settles in place and silences a stationary sample", "[voice][scratch]")
{
    const TestBuffer b(std::vector<float>(4000, 0.25f));
    dsp::stretch::ScratchScrubber scrubber;
    scrubber.prepare(kRate);
    scrubber.reset(1000, 200, 3200, false);
    std::array<float, kBlockFrames> left {}, right {};
    const auto block = [&](bool contact) {
        base::rt::ScopedRealtimeThread realtime;
        scrubber.updateStrip(0.9f, contact, true, dsp::stretch::ScrubLaw::Direct);
        scrubber.render(*b.get(), left.data(), right.data(), kBlockFrames);
    };
    for (int i = 0; i < 16; ++i)
        block(true);
    CHECK(scrubber.positionFrames() > 1000);
    for (int i = 0; i < 200; ++i)
        block(false);
    const double held = scrubber.positionFrames();
    block(false);
    CHECK(std::abs(scrubber.currentRate()) < 0.01f);
    CHECK(std::abs(scrubber.positionFrames() - held) < 0.5);
    CHECK(std::all_of(left.begin(), left.end(), [](float x) { return x == 0; }));
}

TEST_CASE("voice: a stationary scratch fades into and out of the sample", "[voice][scratch-review]")
{
    const TestBuffer sample(std::vector<float>(8192, 0.5f));
    TrackVoice voice;
    voice.prepare(kRate, kBlockFrames);
    voice.setSample(sample.get());
    const auto signal = run(voice, 4, [&](int block) {
        if (block == 0)
            voice.start(playback(), 0, 0, 0);
        voice.setScratch(block == 1 || block == 2, 0.5f, true, false, false);
    });
    CHECK(signal.mainL[kBlockFrames - 1] == 0.5f);
    CHECK(signal.mainL[kBlockFrames] == Catch::Approx(signal.mainL[kBlockFrames - 1]).margin(0.02f));
    CHECK(signal.mainL[3 * kBlockFrames - 1] == 0.0f);
    CHECK(signal.mainL[3 * kBlockFrames] == Catch::Approx(0.0f).margin(0.02f));
    CHECK(signal.mainL.back() == 0.5f);
}

TEST_CASE("voice: scratching past the end of a slice does not hold a DC level", "[voice][scratch-review]")
{
    const TestBuffer sample(std::vector<float>(4000, 0.5f));
    dsp::stretch::ScratchScrubber scrubber;
    scrubber.prepare(kRate);
    scrubber.reset(2999, 1000, 3000, false);
    std::array<float, kBlockFrames> left {}, right {};
    {
        base::rt::ScopedRealtimeThread realtime;
        scrubber.updateStrip(0.25f, true, false, dsp::stretch::ScrubLaw::Velocity);
        scrubber.render(*sample.get(), left.data(), right.data(), kBlockFrames);
        scrubber.updateStrip(0.75f, true, false, dsp::stretch::ScrubLaw::Velocity);
        scrubber.render(*sample.get(), left.data(), right.data(), kBlockFrames);
    }
    CHECK(scrubber.currentRate() > 0.1f);
    CHECK(scrubber.positionFrames() == 2999);
    CHECK(std::all_of(left.begin(), left.end(), [](float x) { return x == 0; }));
}

TEST_CASE("voice: retriggering a stationary scratch keeps both outgoing tails silent", "[voice][scratch-retrigger]")
{
    const TestBuffer sample(std::vector<float>(8192, 0.5f), std::vector<float>(8192, -0.25f));
    TrackVoice voice;
    voice.prepare(kRate, kBlockFrames);
    voice.setSample(sample.get());
    const auto signal = run(voice, 6, [&](int block) {
        voice.setScratch(block > 0, 0.5f, true, true, false);
        if (block == 0 || block == 3 || block == 4)
            voice.start(playback(), 0.0f, block == 3 ? 17 : 0, 1.0f);
    });
    REQUIRE(signal.mainL[kBlockFrames - 1] == 0.5f);
    CHECK(signal.mainL[3 * kBlockFrames + 16] == 0.0f);
    const auto silent = [](float x) { return x == 0.0f; };
    CHECK(std::all_of(signal.tailL.begin(), signal.tailL.end(), silent));
    CHECK(std::all_of(signal.tailR.begin(), signal.tailR.end(), silent));
}
