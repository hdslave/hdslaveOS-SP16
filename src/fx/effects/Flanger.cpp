// Flanger — see Flanger.h. Float32 steps are single C++ float operations (never fused); no libm per sample.
// Addresses are the reference's (research docs/effects/flanger.md "1.60 code map"); the bit patterns are the kernel's
// literals (tools/fx/flanger.py).
#include "base/Limits.h"
#include "fx/effects/Flanger.h"

#include "base/simd/F32x4.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/FxShell.h"

#include <algorithm>
#include <bit>


namespace fx
{
namespace
{
constexpr int N = base::kBlockFrames;
const float kRateMin = std::bit_cast<float>(0x3988888au); // 0.00026041671 (kernel slot 3 clamp)
constexpr float kRateMax = 128.0f;
const float kTenth = std::bit_cast<float>(0x3dcccccdu);
const float kHundredth = std::bit_cast<float>(0x3c23d70au);
const float kMilli = std::bit_cast<float>(0x3a83126fu);
const float kOff = std::bit_cast<float>(0x3e4ccccdu);     // 0.2
const float kPh380 = std::bit_cast<float>(0x3b2c7692u);   // 1/380
const float kPhMax380 = std::bit_cast<float>(0x3ef286bdu); // 180/380
const float kFbMax = std::bit_cast<float>(0x3f7d70a3u);   // 0.98999995
const float kKnee = 48.0f;                                // 0x42400000
const float kGSlope = std::bit_cast<float>(0x3c578493u);  // 0.013154167
const float kGSub = std::bit_cast<float>(0x3f21a36eu);    // 0.6314
// Sync fractions (a, b): one LFO cycle = a/b beats (64, 32, 16, 8, 4, 2, 1), flanger.py SYNC_FRACTIONS.
constexpr int kFrac[7][2] = {{64, 1}, {32, 1}, {16, 1}, {8, 1}, {4, 1}, {2, 1}, {1, 1}};
} // namespace

float Flanger::delayGain(float d) noexcept
{
    APP_FX_NOFUSE
    return d <= kKnee ? (1.0f + d * kGSlope) - kGSub : 1.0f;
}

int Flanger::kernelRateFor(std::uint32_t quirks) const noexcept
{
    return (quirks & kFlangerQuirkFixed44k) != 0 ? 44100 : static_cast<int>(fs_); // FX-280
}

void Flanger::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    cap_ = std::max(static_cast<int>(sampleRate) * 7 / 1000, 44100 * 7 / 1000) + N;
    ring_.assign(static_cast<std::size_t>(2 * cap_), 0.0f); // rt-ok: prepare, message thread
    storedMask_ = 0;
    build();
}

void Flanger::zeroBuffers() noexcept // kernel slot 2 0xff990 → 0xff798: rings, oscillator and gain buffers
{
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    std::fill(std::begin(dL_), std::end(dL_), 0.0f);
    std::fill(std::begin(dR_), std::end(dR_), 0.0f);
}

void Flanger::build() noexcept // c_flanger ctor 0x100234 + the Flanger fields
{
    APP_FX_NOFUSE
    const bool fixed = (quirks_ & kFlangerQuirkFixed44k) != 0;
    kfs_ = kernelRateFor(quirks_);
    ln_ = kfs_ * 7 / 1000 + N;
    osc_ = ModOscillator{}; // FX-282: a zeroed oscillator (counter 0)
    osc_.setQuirkProfile(fixed ? kOscQuirkPeriod44k : 0u);
    osc_.init(ModOscillator::kSine, 1.0f, fixed ? 44100.0 : static_cast<double>(kfs_)); // the literal 44100
    const float fsf = static_cast<float>(kfs_);
    w_ = 0;
    retrig_ = false;
    resetFlag_ = true;
    glide_ = {};
    y_[0] = y_[1] = 0.0f;
    fb_ = 0.0f;
    feedbackGain_.prepare(fs_);
    feedbackGain_.setTime(5.0f);
    zeroBuffers();
    rate_ = kTenth;
    depth_ = 100.0f;
    phase_ = 0.0f;
    scale_ = 2.0f;
    fbI_ = 0.0f;
    osc_.setFrequency(kTenth);
    const float amp = ((fsf + fsf) * kMilli) * 0.5f;
    osc_.setAmplitude(amp);
    osc_.setOffset(amp + kOff);
    pRate_.init(0.5f);
    pSync_.init(0);
    pBpm_.init(120.0f);
    rateV_ = 0.5f;
    syncV_ = 0;
    bpmV_ = 120.0f;
    dirty_ = (quirks_ & kFlangerQuirkChangeTrap) == 0; // FX-056
    fresh_ = true;
    for (int i = 0; i < base::kKnobs; ++i)
        if ((storedMask_ >> i) & 1u)
            apply(i, stored_[i]);
    if ((storedMask_ >> base::kKnobs) & 1u)
        pSync_.set(static_cast<float>(storedSync_));
}

void Flanger::setRate(float hz) noexcept // kernel slot 3 0xffdc4
{
    float mag;
    const float arg = dsp::mod::clampRate(hz, kRateMin, kRateMax, mag);
    rate_ = mag;
    if (ln_ == 0 || ! osc_.setFrequency(arg))
        rate_ = 0.0f;
}

void Flanger::applyAmp() noexcept
{
    APP_FX_NOFUSE
    float t = (depth_ * scale_) * kHundredth;
    if (t < 0.0f)
        t = 0.0f;
    const float amp = ((static_cast<float>(kfs_) * t) * kMilli) * 0.5f;
    osc_.setAmplitude(amp);
    osc_.setOffset(amp + kOff);
}

void Flanger::setDepth(float v) noexcept // kernel slot 5 0xfffd4, grid [0, 101)
{
    float d = static_cast<float>(dsp::mod::rintIdx(0, 101, v));
    d = d < 0.0f ? 0.0f : (d > 100.0f ? 100.0f : d);
    depth_ = d;
    if (ln_ != 0)
        applyAmp();
}

void Flanger::setScale(float v) noexcept // kernel slot 7 0x100104, grid [1, 71) × 0.1
{
    APP_FX_NOFUSE
    float s = static_cast<float>(dsp::mod::rintIdx(1, 71, v)) * kTenth;
    s = s < kTenth ? kTenth : (s > 7.0f ? 7.0f : s);
    scale_ = s;
    if (ln_ != 0)
        applyAmp();
}

void Flanger::setPhase(float v) noexcept // kernel slot 6 0xffe68, grid [0, 181) degrees
{
    APP_FX_NOFUSE
    const bool q380 = (quirks_ & kFlangerQuirkPhase380) != 0; // FX-281
    float deg = static_cast<float>(dsp::mod::rintIdx(0, 181, v)), ph;
    if (deg < 0.0f)
        deg = ph = 0.0f;
    else if (deg > 180.0f)
    {
        deg = 180.0f;
        ph = q380 ? kPhMax380 : 0.5f;
    }
    else
        ph = q380 ? deg * kPh380 : deg / 360.0f;
    phase_ = deg;
    if (ln_ == 0 || ! osc_.setPhaseOffset(ph))
        phase_ = 0.0f;
}

void Flanger::setFeedback(float v) noexcept // kernel slot 8 0xff694, grid [0, 100)
{
    APP_FX_NOFUSE
    float i = static_cast<float>(dsp::mod::rintIdx(0, 100, v)), f;
    if (i < 0.0f)
        i = f = 0.0f;
    else if (i <= 99.0f)
        f = i * kHundredth;
    else
    {
        i = 99.0f;
        f = kFbMax;
    }
    fbI_ = i;
    if (ln_ == 0 || ! (f >= 0.0f) || ! (f < 1.0f))
    {
        fbI_ = 0.0f;
        return;
    }
    fb_ = f;
    if (fresh_ || (quirks_ & kFlangerQuirkStepFeedback) != 0)
        feedbackGain_.snap(f);
    else
        feedbackGain_.setTarget(f);
}

void Flanger::apply(int k, float v) noexcept // Flanger slot 14 0x1163f0
{
    switch (k)
    {
    case 0:
        pRate_.set(v);
        break;
    case 1:
        setDepth(v);
        break;
    case 2:
        setPhase(v);
        break;
    case 3:
        setScale(v);
        break;
    case 4:
        setFeedback(v);
        break;
    default: // 5 mix: the shell's (FX-224)
        break;
    }
}

void Flanger::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs)
        return;
    stored_[index] = value01;
    storedMask_ |= 1u << index;
    apply(index, value01);
}

void Flanger::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
    {
        storedSync_ = value;
        storedMask_ |= 1u << base::kKnobs;
        pSync_.set(static_cast<float>(value));
    }
    else if (which == kRetrigger && value != 0)
        retrigger();
    else if (which == kClearState && value != 0)
        build();
}

void Flanger::reset() noexcept // slot 27 0x1159b0 → kernel slot 2 (FX-261)
{
    glide_ = {};
    if (fresh_ || kernelRateFor(quirks_) != kfs_)
        build();
    osc_.setQuirkProfile((quirks_ & kFlangerQuirkFixed44k) != 0 ? kOscQuirkPeriod44k : 0u);
    zeroBuffers();
    feedbackGain_.snap(fb_);
    if ((quirks_ & kFlangerQuirkKeepSample) == 0)
        y_[0] = y_[1] = 0.0f;
}

template <bool Vec> void Flanger::delay(float* l, float* r, const float* gains) noexcept
{
    APP_FX_NOFUSE
    using base::simd::F32x4;
    const int ln = ln_;
    for (int ch = 0; ch < 2; ++ch)
    {
        float* ring = ring_.data() + ch * cap_;
        float* x = ch ? r : l;
        const float* d = ch ? dR_ : dL_;
        float previous = y_[ch];
        int w = w_;
        for (int i = 0; i < N;)
        {
            // Below one sample the current write is the newer tap. Keep
            // it in a register and use the preceding write for the other.
            if (d[i] < 1.0f)
            {
                const float input = x[i] + previous * (gains ? gains[i] : fb_);
                previous = (1.0f - d[i]) * input + d[i] * ring[w == 0 ? ln - 1 : w - 1];
                ring[w] = input;
                if (++w == ln)
                    w = 0;
                x[i] = previous * delayGain(d[i]);
                ++i;
                continue;
            }
            const int lag = static_cast<int>(d[i]);
            const int tap = w < lag ? w - lag + ln : w - lag;
            if constexpr (Vec)
            {
                // Both taps must precede all four writes. Equal integer lags
                // let us read five adjacent samples without a gather.
                if (lag >= 4 && i + 4 <= N && w + 4 < ln && tap >= 1 && tap + 4 <= ln &&
                    static_cast<int>(d[i + 1]) == lag && static_cast<int>(d[i + 2]) == lag &&
                    static_cast<int>(d[i + 3]) == lag)
                {
                    const auto dv = F32x4::load(d + i), one = F32x4::splat(1.0f);
                    const auto f = dv - F32x4::splat(static_cast<float>(lag));
                    const auto y = (one - f) * F32x4::load(ring + tap) + f * F32x4::load(ring + tap - 1);
                    const auto gain = gains ? F32x4::load(gains + i) : F32x4::splat(fb_);
                    const auto prior = F32x4::set(previous, y.lane(0), y.lane(1), y.lane(2));
                    (F32x4::load(x + i) + prior * gain).store(ring + w);
                    previous = y.lane(3);
                    const auto slope = (one + dv * kGSlope) - F32x4::splat(kGSub);
                    // Every delay in this group is positive. Compare its ordered bits in NEON.
                    const auto above = greaterThan(bitsOf(dv), bitsOf(F32x4::splat(kKnee)));
                    (y * select(above, one, slope)).store(x + i);
                    w += 4;
                    i += 4;
                    continue;
                }
            }
            ring[w] = x[i] + previous * (gains ? gains[i] : fb_);
            if (++w == ln)
                w = 0;
            const float f = d[i] - static_cast<float>(lag);
            previous = (1.0f - f) * ring[tap] + f * ring[tap == 0 ? ln - 1 : tap - 1];
            x[i] = previous * delayGain(d[i]);
            ++i;
        }
        y_[ch] = previous;
    }
    w_ += N;
    if (w_ >= ln)
        w_ -= ln;
}

void Flanger::advance(std::int64_t frames) noexcept
{
    if (retrig_) // a retrigger that came while the slot slept: the LFO restarts there, then runs on
    {
        osc_.resetPhase(0.0f);
        retrig_ = false;
    }
    osc_.advance(frames);
    if (frames > 0)
    {
        glide_ = {};
        feedbackGain_.snap(fb_);
    }
}

void Flanger::process(float* left, float* right, const ProcessContext& ctx) noexcept // slot 25 0x115f58
{
    fresh_ = false;
    pBpm_.set(static_cast<float>(ctx.bpm)); // FX-049
    if (pRate_.changed())
    {
        rateV_ = pRate_.get();
        dirty_ = true;
    }
    if (pSync_.changed())
    {
        syncV_ = pSync_.get();
        dirty_ = true;
    }
    if (pBpm_.changed())
    {
        bpmV_ = pBpm_.get();
        dirty_ = true;
    }
    if (dirty_)
    {
        APP_FX_NOFUSE
        float hz;
        if (syncV_ != 0)
        {
            int i = dsp::mod::rintIdx(0, 7, rateV_);
            if (i < 0 || i > 6)  // lint-ok: seven SYNC divisions 0…6
                i = 4; // the reference's assert path
            hz = dsp::mod::syncHz(kFrac[i][0], kFrac[i][1], bpmV_);
        }
        else
            hz = static_cast<float>(dsp::mod::rintIdx(1, 101, rateV_)) * kHundredth;
        setRate(hz);
        dirty_ = false;
    }
    // kernel slot 19 0xff9ac
    if (resetFlag_)
    {
        w_ = 0;
        std::fill(ring_.begin(), ring_.end(), 0.0f);
        y_[0] = y_[1] = 0.0f;
        resetFlag_ = false;
    }
    if (retrig_)
    {
        osc_.resetPhase(0.0f);
        retrig_ = false;
    }
    if ((quirks_ & kFlangerQuirkStepDelay) != 0)
        osc_.process(dL_, dR_, N);
    else
        osc_.processDelay(dL_, dR_, N, glide_);
    // Ramp only the loop gain. Repeated knob posts leave the ramp in
    // progress, and both channels use the same value for each frame.
    alignas(16) float gains[N];
    const bool moving = feedbackGain_.ramping();
    if (moving)
        feedbackGain_.block(gains, N);
    if (scalar_)
        delay<false>(left, right, moving ? gains : nullptr);
    else
        delay<true>(left, right, moving ? gains : nullptr);
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kFlangerEffect{
    .id = "flanger",
    .name = "FLANGER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.flanger.rate", "fx.flanger.width", "fx.flanger.phase", "fx.flanger.delay", "fx.flanger.feedback",
               "fx.flanger.mix"},
    .options = fx::kFlangerOptions,
    .visual = "lfoCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::UnityDryK5),
              .wetHighPass = true,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Flanger>,
    .featureFlag = {}};
