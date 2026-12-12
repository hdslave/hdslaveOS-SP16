// Send/Master Delay — see SendDelay.h. Float steps one C++ float operation each, never fused (APP_FX_NOFUSE); libm in
// double only at filter steps and in prepare(). Addresses are the reference's (research docs/effects/send-delay.md).
#include "base/Limits.h"
#include "fx/effects/SendDelay.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/FxShell.h"
#include "fx/effects/InsertDelay.h"

namespace fx
{
namespace
{
using namespace dsp::delay;

struct Beats
{
    int num, den;
};
// 1/8, 1/4, 1/2, 3/4, 1, 2, 4, 8 beats (index rint(7v); out of range → index 6, the table reader 0x34a498)
constexpr Beats kSyncBeats[8] = {{1, 8}, {1, 4}, {1, 2}, {3, 4}, {1, 1}, {2, 1}, {4, 1}, {8, 1}};
constexpr float kMaxMs = 4000.0f;
} // namespace

float SendDelay::freeMs(float v) noexcept
{
    return static_cast<float>(rintIdx(10, 4001, v));
}

float SendDelay::syncMs(float v, float bpm) noexcept
{
    APP_FX_NOFUSE
    int i = rintIdx(0, 8, v);
    if (i < 0 || i > 7)
        i = 6;
    const auto [a, b] = kSyncBeats[i];
    const float ms = (((static_cast<float>(a) / static_cast<float>(b)) * 1000.0f) * 60.0f) / bpm;
    if (ms < 10.0f)
        return 10.0f;
    return kMaxMs < ms ? kMaxMs : ms;
}

std::uint32_t SendDelay::hiCutStepOf(float v) noexcept
{
    APP_FX_NOFUSE
    return static_cast<std::uint32_t>(truncS32(v * 999.0f)) + 1u;
}

std::uint32_t SendDelay::loCutStepOf(float v) noexcept
{
    APP_FX_NOFUSE
    const float x = 1.0f - v;
    const float x4 = x * (x * (x * x));
    return static_cast<std::uint32_t>(truncS32((1.0f - x4) * 999.0f)) + 1u;
}

void SendDelay::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    colour_.prepare(sampleRate);
    bytes_ = mod_.prepare(sampleRate, kMaxMs);
    const int n = rampSamples(sampleRate);
    fb_.prepareSamples(sampleRate, n);
    direct_.prepareSamples(sampleRate, n);
    cross_.prepareSamples(sampleRate, n);
    hiCut_.prepare(SteppedIir1::Kind::LowPass, sampleRate, 1000, 2000.0, 20000.0);
    loCut_.prepare(SteppedIir1::Kind::HighPass, sampleRate, 1000, 1.0, 1000.0);
    init();
}

void SendDelay::init() noexcept // the constructor 0x1054ac
{
    constexpr float kCtor[base::kKnobs] = {0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    for (int k = 0; k < base::kKnobs; ++k)
        p_[k].init(kCtor[k]);
    sync_.init(0);
    colour_.reset(false);
    bpm_.init(120.0f);
    baseTime_ = 1.0f;
    baseGain_ = 0.0f;
    syncV_ = 0;
    bpmV_ = 120.0f;
    timeV_ = 0.5f;
    pendingTone_ = pendingParams_ = true;
    mod_.init(true); // retain the mono lines' 50 ms constructor rounding
    fb_.snap(0.0f);
    direct_.snap(1.0f);
    cross_.snap(0.0f);
    hiCut_.init();
    loCut_.init();
}

void SendDelay::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
    {
        p_[index].set(value01);
        if (index != 0)
            pendingTone_ = true;
        pendingParams_ = true;
    }
}

void SendDelay::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
    {
        sync_.set(static_cast<float>(value));
        pendingParams_ = true;
    }
    else if (which == kOptMode)
        colour_.set(value == 1);
    else if (which == kClearState && value != 0)
        init();
}

void SendDelay::applyParams() noexcept
{
    bool timeChanged = false;
    if (sync_.changed())
    {
        syncV_ = sync_.get();
        timeChanged = true;
    }
    if (bpm_.changed())
    {
        bpmV_ = bpm_.get();
        timeChanged = true;
    }
    if (p_[0].changed())
    {
        timeV_ = p_[0].get();
        timeChanged = true;
    }
    if (timeChanged) // the same time into DelayTimeLch and DelayTimeRch (F117: no separate L/R times, FX-763)
    {
        const float ms = syncV_ != 0 ? syncMs(timeV_, bpmV_) : freeMs(timeV_);
        baseTime_ = ms;
    }
    if (! pendingTone_)
        return;
    baseGain_ = p_[1].get(); // unquantised (F116)
    hiCut_.setStep(hiCutStepOf(p_[2].get()));
    loCut_.setStep(loCutStepOf(p_[3].get()));
}

void SendDelay::applyBase() noexcept
{
    APP_FX_NOFUSE
    const float c = p_[4].get(); // Spread, read directly by the base
    if (! dsp::nearlyEqual(baseTime_, mod_.ms()))
        mod_.setDelay(baseTime_);
    if (! pendingTone_)
        return;
    if (! dsp::nearlyEqual(baseGain_, fb_.target()))
        fb_.setTarget(baseGain_);
    direct_.setTarget(1.0f - c);
    cross_.setTarget(c);
}

void SendDelay::reset() noexcept // slot 27 0x1049fc → 0x104a04: slot 8, then 0x104108 (slot 8, module resets, ramps)
{
    pendingTone_ = true;
    if ((quirks_ & kDelayQuirkCtorTime) == 0) // Sixteen (FX-782 fix, FX-056): the stored values apply first
    {
        for (auto& p : p_)
            p.untrap();
        sync_.untrap();
        bpm_.untrap();
        applyParams();
    }
    applyBase();
    applyBase();
    pendingTone_ = pendingParams_ = true;
    colour_.reset(colour_.tape());
    const bool referenceTime = (quirks_ & kDelayQuirkGatedTime) != 0;
    const bool stale = (quirks_ & kDelayQuirkStaleRing) != 0;
    warmUp_ = (quirks_ & kDelayQuirkWarmUp) != 0;
    mod_.reset(stale, warmUp_, referenceTime);
    fb_.snap(fb_.target());
    direct_.snap(direct_.target());
    cross_.snap(cross_.target());
    if (! stale) // Sixteen (FX-781): no pre-reset audio, the filter states go with the rings (FX-761 keeps them)
    {
        hiCut_.zeroState();
        loCut_.zeroState();
    }
}

template <bool Vec> void SendDelay::run(float* left, float* right, float bpm) noexcept // slot 25 0x104e90
{
    if (pendingParams_ || bpm != bpm_.get())
    {
        bpm_.set(bpm);
        applyParams();
        applyBase();
        // Reference time changes can remain pending through several gate blocks.
        pendingParams_ = mod_.pending();
        pendingTone_ = false;
    }
    constexpr int n = base::kBlockFrames;
    int pos = 0;
    while (n - pos > 0) // chunks end where the left line's read would pass its delay (F117)
    {
        const int ch = mod_.chunk();
        const int c = ch < n - pos ? ch : n - pos;
        float* a = s0_ + pos;
        float* b = s1_ + pos;
        float* wet[2] = {a, b};
        mod_.read<Vec>(wet, c, warmUp_, colour_.tape());
        if (Vec && ! cross_.ramping() && ! direct_.ramping() && c == base::kBlockFrames)
        {
            // Read each pair once, before either channel's cross-feed overwrites it.
            using base::simd::F32x4;
            const float d = direct_.steady(), x = cross_.steady();
            if (d == 0.0f && x == 1.0f)
                std::swap(a, b);
            else if (d != 1.0f || x != 0.0f)
            {
                for (int k = 0; k < base::kBlockFrames; k += 4)
                {
                    const auto l = F32x4::load(a + k), r = F32x4::load(b + k);
                    const auto zero = F32x4::zero();
                    ((d == 0.0f ? zero : l * d) + (x == 0.0f ? zero : r * x)).store(a + k);
                    ((d == 0.0f ? zero : r * d) + (x == 0.0f ? zero : l * x)).store(b + k);
                }
            }
        }
        else
        {
            float* xa = s2_ + pos; // cross · (yL, yR)
            float* xb = s3_ + pos;
            copy<Vec>(xa, a, c);
            copy<Vec>(xb, b, c);
            smoothMul<Vec>(cross_, xa, xb, c);
            smoothMul<Vec>(direct_, a, b, c); // direct · (yL, yR)
            add<Vec>(a, xb, c);               // L' = d·yL + x·yR
            add<Vec>(b, xa, c);               // R' = d·yR + x·yL
        }
        hiCut_.process<Vec>(a, b, c);
        loCut_.process<Vec>(a, b, c);
        colour_.process(a, b, c);
        mod_.finish<Vec>(fb_, left + pos, right + pos, a, b, c);
        pos += c;
    }
}

void SendDelay::processScalar(float* left, float* right, float bpm) noexcept
{
    run<false>(left, right, bpm);
}

void SendDelay::processVector(float* left, float* right, float bpm) noexcept
{
    run<true>(left, right, bpm);
}


void SendDelay::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    const float bpm = static_cast<float>(ctx.bpm);
    run<true>(left, right, bpm);
}
} // namespace fx

namespace
{
constexpr std::string_view kSendDelayOptions[] = {"fx.delayBus.sync", "fx.delayBus.type1"};
} // namespace

// Registration: Send and Master (FX-040, index 0 of both lists), gate mode 1 (FX-725), no wet
// high-pass (F141), the piecewise delay mix law of k5.
const fx::EffectDescriptor fx::effects::kSendDelayEffect{
    .id = "delayBus",
    .name = "DELAY",
    .slots = static_cast<std::uint8_t>(fx::SlotKind::Send | fx::SlotKind::Master),
    .params = {"fx.delayBus.time", "fx.delayBus.feedback", "fx.delayBus.hiCut", "fx.delayBus.loCut",
               "fx.delayBus.spread", "fx.delayBus.mix"},
    .options = kSendDelayOptions,
    .visual = "delayTaps",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::DelayPiecewise),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::SendDelay>,
    .featureFlag = {},
    .quietWindowMs = static_cast<int>(::fx::kMaxMs)}; // FX sleep waits out the longest gap between repeats
