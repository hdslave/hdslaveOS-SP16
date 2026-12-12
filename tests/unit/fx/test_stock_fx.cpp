// Exercises the STOCK processors as heard through a slot, including the unit's silent-slot sleep.
#include "unit/fx/FxTestUtil.h"

#include "fx/FxProcessor.h"
#include "fx/effects/Ducker.h"
#include "fx/effects/Effects.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

namespace
{
constexpr int N = base::kBlockFrames;

struct Block
{
    alignas(16) float l[N]{}, r[N]{};
    explicit Block(float level = 0.0f)
    {
        std::fill_n(l, N, level);
        std::fill_n(r, N, -level);
    }
};
} // namespace

TEST_CASE("stock DUCKER follows its source at the exact sample in every slot", "[fx][ducker][sleep]")
{
    using fx::effects::Ducker;
    const auto kind = GENERATE(fx::SlotKind::Insert, fx::SlotKind::Send, fx::SlotKind::Master);
    CAPTURE(static_cast<int>(kind));
    fx::FxProcessor slot;
    const fx::EffectDescriptor* types[] = {&fx::effects::kDuckerEffect};
    slot.build(kind, types);
    REQUIRE(slot.prepare(44100.0, N));
    slot.setSleepWhenSilent(true);
    slot.setOption(0, Ducker::kOptSource, 3);
    slot.setParam(0, 0, 0.0f);
    slot.setParam(0, 1, 0.5f);
    slot.setParam(0, 2, 0.1f);
    slot.setParam(0, 3, 0.5f);
    slot.setParam(0, 5, 1.0f);
    slot.requestType(0);
    auto ctx = fxtest::context();
    for (int i = 0; i < fx::FxProcessor::kSleepBlocks + 10; ++i)
    {
        Block silence;
        slot.process(silence.l, silence.r, ctx);
    }
    CHECK(slot.asleep() == (kind != fx::SlotKind::Master));
    constexpr int offset = 31;
    ctx.triggerMask = 1u << 3;
    ctx.triggerOffset[3] = offset;
    SECTION("a silent source hit starts the envelope before audio arrives")
    {
        Block silence;
        slot.process(silence.l, silence.r, ctx);
        CHECK_FALSE(slot.asleep());
        ctx.triggerMask = 0;
        ctx.triggerOffset[3] = -1;
        Block next(0.25f);
        slot.process(next.l, next.r, ctx);
        CHECK(next.l[0] > 0.0f);
        CHECK(next.l[0] < 0.01f);
        CHECK(next.l[0] == -next.r[0]);
    }
    SECTION("a MIDI source is ignored and the next audio hit ducks both channels")
    {
        ctx.midiTrackMask = 1u << 3;
        Block midi(0.25f);
        slot.process(midi.l, midi.r, ctx);
        CHECK(midi.l[offset] == 0.25f);
        ctx.midiTrackMask = 0;
        Block audio(0.25f);
        slot.process(audio.l, audio.r, ctx);
        CHECK(audio.l[offset - 1] == 0.25f);
        CHECK(audio.r[offset - 1] == -0.25f);
        CHECK(audio.l[offset] == 0.0f);
        CHECK(audio.r[offset] == 0.0f);
    }
}

TEST_CASE("stock DELAY keeps both maximum-time echoes with FX sleep on", "[fx][delay][delayBus][sleep]")
{
    for (auto kind : {fx::SlotKind::Insert, fx::SlotKind::Send})
    {
        const bool insert = kind == fx::SlotKind::Insert;
        CAPTURE(insert);
        const fx::EffectDescriptor* types[] = {insert ? &fx::effects::kInsertDelayEffect : &fx::effects::kSendDelayEffect};
        fx::FxProcessor slot;
        slot.build(kind, types);
        constexpr int rate = 44100;
        REQUIRE(slot.prepare(rate, N));
        slot.setSleepWhenSilent(true);
        slot.setParam(0, 0, 1.0f);
        slot.setParam(0, 1, 0.5f);
        slot.setParam(0, 2, 1.0f);
        slot.setParam(0, 5, 1.0f);
        slot.requestType(0);
        const auto ctx = fxtest::context(rate);
        const int delay = rate * (insert ? 1 : 4);
        constexpr int hit = 10 * N + N - 1;
        for (int frame = 0; frame <= hit + 2 * delay; frame += N)
        {
            Block b;
            if (frame == hit - (N - 1))
                b.l[N - 1] = 1.0f;
            slot.process(b.l, b.r, ctx);
            for (int repeat : {1, 2})
            {
                const int i = hit + repeat * delay - frame;
                if (i >= 0 && i < N)
                {
                    CAPTURE(repeat);
                    CHECK(std::fabs(b.l[i]) > 0.2f);
                    CHECK(b.r[i] == 0.0f);
                }
            }
        }
    }
}
