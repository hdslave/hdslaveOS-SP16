// Chorus — see Chorus.h. Float32 steps are single C++ float operations (never fused: APP_FX_NOFUSE, -ffp-contract=off
// on the host, -fno-unsafe-math-optimizations on the device); no libm per sample (the oscillator's set-up only).
// Addresses are the reference's (research docs/effects/chorus.md "1.60 code map"); the bit patterns are the kernel's
// literals (tools/fx/chorus.py).
#include "base/Limits.h"
#include "fx/effects/Chorus.h"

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
const float kRateMin = std::bit_cast<float>(0x3a8888a5u); // 0.00104167 (kernel slot 3 clamp)
constexpr float kRateMax = 64.0f;
const float kTenth = std::bit_cast<float>(0x3dcccccdu);   // 0.1
const float kHundredth = std::bit_cast<float>(0x3c23d70au); // 0.01
const float kMilli = std::bit_cast<float>(0x3a83126fu);   // 0.001
const float kOff = std::bit_cast<float>(0x3e4ccccdu);     // 0.2
const float kPh380 = std::bit_cast<float>(0x3b2c7692u);   // 1/380 (phase degrees → cycles)
const float kPhMax380 = std::bit_cast<float>(0x3ef286bdu); // 180/380
const float kRamp = std::bit_cast<float>(0x3b5844d0u);    // 0.0033
// Sync fractions (a, b): one LFO cycle = a/b beats (16, 8, 4, 2, 1, 3/4, 1/2, 1/4, 1/8, 1/16), chorus.py SYNC_FRACTIONS.
constexpr int kFrac[10][2] = {{16, 1}, {8, 1}, {4, 1}, {2, 1}, {1, 1}, {3, 4}, {1, 2}, {1, 4}, {1, 8}, {1, 16}};

// Keep the fractional part in the original coordinates. A tiny negative
// position rounded up to ln has fraction zero and maps back to position 0.
inline float tap(const float* rb, int w, int physical, float d, int ln, int mask) noexcept
{
    APP_FX_NOFUSE
    const float raw = static_cast<float>(w) - d;
    const int offset = raw < 0.0f ? ln : 0;
    const float pos = raw + static_cast<float>(offset);
    const int index = static_cast<int>(pos);
    const float fr = pos - static_cast<float>(index);
    const int i = (index - offset + physical - w) & mask;
    return fr * rb[i + 1] + (1.0f - fr) * rb[i];
}
} // namespace

int Chorus::kernelRateFor(std::uint32_t quirks) const noexcept
{
    return (quirks & kChorusQuirkFixed44k) != 0 ? 44100 : static_cast<int>(fs_); // FX-182
}

void Chorus::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    const int rate = std::max(static_cast<int>(sampleRate), 44100);
    size_ = static_cast<int>(std::bit_ceil(static_cast<unsigned>(rate / 100 + N)));
    ring_.assign(static_cast<std::size_t>(2 * (size_ + 1)), 0.0f); // rt-ok: prepare, message thread
    storedMask_ = 0;
    build();
}

void Chorus::zeroRings() noexcept
{
    std::fill(ring_.begin(), ring_.end(), 0.0f);
}

void Chorus::build() noexcept // c_chorus ctor 0xff008 + the Chorus fields (InsertFxProcessor ctor 0x118b0c)
{
    APP_FX_NOFUSE
    built_ = quirks_;
    const bool fixed = (built_ & kChorusQuirkFixed44k) != 0;
    kfs_ = kernelRateFor(built_);
    ln_ = kfs_ / 10 + N;
    osc_ = ModOscillator{};
    osc_.setQuirkProfile(fixed ? kOscQuirkPeriod44k : 0u);
    osc_.init(ModOscillator::kSine, 1.0f, fixed ? 44100.0 : static_cast<double>(kfs_)); // the literal 44100
    const float fsf = static_cast<float>(kfs_);
    const float k = fsf * kRamp;
    w_ = write_ = 0;
    const float q = static_cast<float>(N) / k;
    coef_ = 1.0f / k;
    tol_ = q * (q * (q * (q * q)));
    retrig_ = false;
    resetFlag_ = true;
    glide_ = {};
    g_ = target_ = step_ = 0.0f;
    full_ = false;
    rate_ = kTenth;
    depth_ = 100.0f;
    phase_ = 0.0f;
    scale_ = 1.0f;
    osc_.setFrequency(kTenth);
    const float amp = (fsf * kMilli) * 0.5f;
    osc_.setAmplitude(amp);
    osc_.setOffset(amp + kOff);
    osc_.setPhaseOffset(0.0f);
    std::fill(std::begin(dL_), std::end(dL_), 0.0f);
    std::fill(std::begin(dR_), std::end(dR_), 0.0f);
    zeroRings();
    pRate_.init(0.5f);
    pSync_.init(0);
    pBpm_.init(120.0f);
    rateV_ = 0.5f;
    syncV_ = 0;
    bpmV_ = 120.0f;
    dirty_ = (built_ & kChorusQuirkChangeTrap) == 0; // FX-056: Sixteen applies the first rate whatever it is
    fresh_ = true;
    for (int i = 0; i < base::kKnobs; ++i)
        if ((storedMask_ >> i) & 1u)
            apply(i, stored_[i]);
    if ((storedMask_ >> base::kKnobs) & 1u)
        pSync_.set(static_cast<float>(storedSync_));
}

void Chorus::setRate(float hz) noexcept // kernel slot 3 0xfeb10
{
    float mag;
    const float arg = dsp::mod::clampRate(hz, kRateMin, kRateMax, mag);
    rate_ = mag;
    if (ln_ == 0 || ! osc_.setFrequency(arg))
        rate_ = 0.0f;
}

void Chorus::applyAmp() noexcept
{
    APP_FX_NOFUSE
    const float t = (depth_ * scale_) * kHundredth;
    if (t < 0.0f || ! (t <= 100.0f))
        return;
    const float amp = ((t * static_cast<float>(kfs_)) * kMilli) * 0.5f;
    osc_.setAmplitude(amp);
    osc_.setOffset(amp + kOff);
}

void Chorus::setDepth(float v) noexcept // kernel slot 5 0xfed90, grid [0, 101)
{
    float d = static_cast<float>(dsp::mod::rintIdx(0, 101, v));
    d = d < 0.0f ? 0.0f : (d > 100.0f ? 100.0f : d);
    depth_ = d;
    if (ln_ != 0)
        applyAmp();
}

void Chorus::setScale(float v) noexcept // kernel slot 7 0xfeecc, grid [10, 101) × 0.1
{
    APP_FX_NOFUSE
    float s = static_cast<float>(dsp::mod::rintIdx(10, 101, v)) * kTenth;
    s = s < 1.0f ? 1.0f : (s > 100.0f ? 100.0f : s);
    scale_ = s;
    if (ln_ != 0)
        applyAmp();
}

void Chorus::setPhase(float v) noexcept // kernel slot 6 0xfec34, grid [0, 181) degrees
{
    APP_FX_NOFUSE
    const bool q380 = (quirks_ & kChorusQuirkPhase380) != 0; // FX-181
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

void Chorus::apply(int k, float v) noexcept // Chorus slot 14 0x116224
{
    switch (k)
    {
    case 0:
        pRate_.set(v); // deferred to the next block (FX-160)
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
    default: // 4 unused, 5 mix: the shell's (FX-124)
        break;
    }
}

void Chorus::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs)
        return;
    stored_[index] = value01;
    storedMask_ |= 1u << index;
    apply(index, value01);
}

void Chorus::setOption(int which, int value) noexcept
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

void Chorus::reset() noexcept // slot 27 0x115a14 → kernel slot 2: zero the rings and the LFO buffers (FX-161)
{
    // The profile is honoured here (FX-053): a kernel never run is rebuilt as constructed under it; a running one
    // only when its kernel rate changes (FX-182 at fs != 44.1 kHz).
    glide_ = {};
    if (fresh_ || kernelRateFor(quirks_) != kfs_)
        build();
    osc_.setQuirkProfile((quirks_ & kChorusQuirkFixed44k) != 0 ? kOscQuirkPeriod44k : 0u);
    zeroRings();
    std::fill(std::begin(dL_), std::end(dL_), 0.0f);
    std::fill(std::begin(dR_), std::end(dR_), 0.0f);
}

void Chorus::delayScalar(float* l, float* r) noexcept
{
    float* rb0 = ring_.data();
    float* rb1 = rb0 + size_ + 1;
    int w = w_;
    for (int i = 0; i < N; ++i)
    {
        const int j = write_ + i;
        rb0[j] = l[i];
        rb1[j] = r[i];
        if (j == 0)
        {
            rb0[size_] = l[i];
            rb1[size_] = r[i];
        }
        l[i] = tap(rb0, w, j, dL_[i], ln_, size_ - 1);
        r[i] = tap(rb1, w, j, dR_[i], ln_, size_ - 1);
        if (++w >= ln_)
        {
            w = 0;
            full_ = true;
        }
    }
    w_ = w;
    write_ = (write_ + N) & (size_ - 1);
}

void Chorus::delayVector(float* l, float* r) noexcept
{
#if APP_SIMD_NEON || APP_SIMD_SSE2
    using base::simd::F32x4;
    using base::simd::I32x4;
    static_assert(std::has_single_bit(static_cast<unsigned>(N)) && N % 4 == 0);
    const auto lnf = F32x4::splat(static_cast<float>(ln_)), zero = F32x4::zero(), one = F32x4::splat(1.0f);
    const auto lnv = I32x4::splat(ln_), zi = I32x4::splat(0), mask = I32x4::splat(size_ - 1);
    float* rb0 = ring_.data();
    float* rb1 = rb0 + size_ + 1;
    if (write_ == 0)
    {
        rb0[size_] = l[0];
        rb1[size_] = r[0];
    }
    auto w = I32x4::splat(w_) + I32x4::set(0, 1, 2, 3);
    auto shift = I32x4::splat(write_ - w_);
    for (int i = 0; i < N; i += 4)
    {
        F32x4::load(l + i).store(rb0 + write_ + i);
        F32x4::load(r + i).store(rb1 + write_ + i);
        // Only the logical clock can wrap within a block.
        const auto wrap = select(greaterEqual(w, lnv), lnv, zi);
        w = w - wrap;
        shift = shift + wrap;
        const auto fw = toFloat(w);
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* rb = ch == 0 ? rb0 : rb1;
            const auto raw = fw - F32x4::load((ch == 0 ? dL_ : dR_) + i);
            const auto negative = greaterThan(bitsOf(zero - raw), zi);
            const auto pos = select(negative, raw + lnf, raw);
            const auto index = truncToInt(pos);
            const auto f = pos - toFloat(index);
            const auto physical = (index + shift) - select(negative, lnv, zi);
#if APP_SIMD_NEON
            const I32x4 j{vandq_s32(physical.v, mask.v)};
            const auto ab = vcombine_f32(vld1_f32(rb + j.lane(0)), vld1_f32(rb + j.lane(1)));
            const auto cd = vcombine_f32(vld1_f32(rb + j.lane(2)), vld1_f32(rb + j.lane(3)));
            const auto taps = vuzpq_f32(ab, cd);
            const F32x4 a{taps.val[0]}, b{taps.val[1]};
#else
            const I32x4 j{_mm_and_si128(physical.v, mask.v)};
            const F32x4 a = gather(rb, j), b = gather(rb, j + I32x4::splat(1));
#endif
            (f * b + (one - f) * a).store((ch == 0 ? l : r) + i);
        }
        w = w + I32x4::splat(4);
    }
    w_ += N;
    if (w_ >= ln_)
    {
        w_ -= ln_;
        full_ = true;
    }
    write_ = (write_ + N) & (size_ - 1);
#else
    delayScalar(l, r);
#endif
}

void Chorus::gainStage(float* l, float* r) noexcept // the output gain of slot 19 (FX-123, FX-180)
{
    APP_FX_NOFUSE
    if ((quirks_ & kChorusQuirkStartMute) == 0)
        return; // Sixteen: g_out = 1 (1·y = y)
    float g = g_;
    target_ = full_ ? 1.0f : 0.0f;
    const float step = (target_ - g) * coef_;
    step_ = step;
    for (int i = 0; i < N; ++i)
    {
        g = g + step;
        l[i] = g * l[i];
        r[i] = r[i] * g;
    }
    g_ = g;
    if (step > 0.0f && target_ < g + tol_)
        g_ = target_;
    if (step < 0.0f && g - tol_ < target_)
        g_ = target_;
}

void Chorus::advance(std::int64_t frames) noexcept
{
    if (retrig_) // a retrigger that came while the slot slept: the LFO restarts there, then runs on
    {
        osc_.resetPhase(0.0f);
        retrig_ = false;
    }
    osc_.advance(frames);
    if (frames > 0)
        glide_ = {};
}

void Chorus::process(float* left, float* right, const ProcessContext& ctx) noexcept // slot 25 0x115d70
{
    APP_FX_NOFUSE
    fresh_ = false;
    pBpm_.set(static_cast<float>(ctx.bpm)); // FX-049: the tempo every block (the reference's BPM index 7)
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
        float hz;
        if (syncV_ != 0)
        {
            int i = dsp::mod::rintIdx(0, 10, rateV_);
            if (i < 0 || i > 9)
                i = 2; // the reference's assert path
            hz = dsp::mod::syncHz(kFrac[i][0], kFrac[i][1], bpmV_);
        }
        else
            hz = static_cast<float>(dsp::mod::rintIdx(1, 101, rateV_)) * kTenth;
        setRate(hz);
        dirty_ = false;
    }
    // kernel slot 19 0xfe710
    if (resetFlag_)
    {
        w_ = write_ = 0;
        zeroRings();
        full_ = false;
        osc_.resetPhase(0.0f);
        resetFlag_ = false;
    }
    if (retrig_)
    {
        osc_.resetPhase(0.0f);
        retrig_ = false;
    }
    if ((quirks_ & kChorusQuirkStepDelay) != 0)
        osc_.process(dL_, dR_, N);
    else
        osc_.processDelay(dL_, dR_, N, glide_);
    if (scalar_)
        delayScalar(left, right);
    else
        delayVector(left, right);
    gainStage(left, right);
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kChorusEffect{
    .id = "chorus",
    .name = "CHORUS",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.chorus.rate", "fx.chorus.width", "fx.chorus.phase", "fx.chorus.delay", "", "fx.chorus.mix"},
    .options = fx::kChorusOptions,
    .visual = "lfoCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::UnityDryK5),
              .wetHighPass = true,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Chorus>,
    .featureFlag = {}};
