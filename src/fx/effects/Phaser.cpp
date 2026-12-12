// Phaser — see Phaser.h. Float32 steps are single C++ float operations (never fused); libm (tan, pow, exp) only in the
// set-up paths (activation, parameter changes), never per sample. Addresses are the reference's (research
// docs/effects/phaser.md "1.60 code map"); the constants are the model's literals (tools/fx/phaser.py).
#include "base/Limits.h"
#include "fx/effects/Phaser.h"

#include "base/simd/F32x2.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/FxShell.h"
#include "dsp/kernels/filter_fdlibm.h"
#include "dsp/kernels/phaser_tanf.h"

#include <bit>
#include <cmath>


namespace fx
{
namespace
{
constexpr int N = base::kBlockFrames;
const float kPiF = std::bit_cast<float>(0x40490fdbu); // f32(π)
const float kLo = 314.15927f;                         // π·100 (ctor literal)
const float kHi = 62831.855f;                         // π·20000 (ctor literal)
constexpr double kFbLp = -62831.853071795864;         // −2π·10000 (double literal): pole = exp(kFbLp / fs)
constexpr float kCtor[base::kKnobs] = {0.5f, 1.0f, 0.0f, 0.0f, 0.5f, 1.0f}; // the constructor's "last" values (CTOR_VALUES)
// Sync divisions (beats per LFO cycle = num/den): 64, 32, 16, 8, 4, 2, 1, 3/4, 1/2, 1/4, 1/8, 1/16.
constexpr int kFrac[12][2] = {{64, 1}, {32, 1}, {16, 1}, {8, 1}, {4, 1}, {2, 1},
                              {1, 1},  {3, 4},  {1, 2},  {1, 4}, {1, 8}, {1, 16}};

float rateHz(float v) noexcept // free Rate 0x34c220/0x34c240: rint(1 + 999v)·0.01
{
    APP_FX_NOFUSE
    return static_cast<float>(dsp::mod::rintIdx(1, 1001, v)) * 0.01f;
}

int syncIndex(float v) noexcept // sync Rate 0x34c28c/0x34c2a8
{
    const int i = dsp::mod::rintIdx(0, 12, v);
    return i >= 0 && i <= 11 ? i : 4;
}
} // namespace

float Phaser::frequencyHz(float v, bool parity) noexcept // Frequency 0x34c8a8/0x34c8c8
{
    APP_FX_NOFUSE
    const int idx = dsp::mod::rintIdx(0, 257, v);
    const float e = static_cast<float>(idx) * 0.00390625f;
    const float p = parity ? dsp::fdlibm::powf(60.0f, e)
                           : static_cast<float>(std::pow(60.0, static_cast<double>(e)));
    return p * 300.0f;
}

float Phaser::tanOf(float x) const noexcept
{
    return parity_ ? dsp::fdlibm::tanf(x) : static_cast<float>(std::tan(static_cast<double>(x)));
}

void Phaser::initLfo(float hz) noexcept // 0x100b28 → 0x100710, then the Phaser's oscillator set-up
{
    lfo_ = ModOscillator{};
    lfo_.setQuirkProfile((quirks_ & kPhaserQuirkPeriod44k) != 0 ? kOscQuirkPeriod44k : 0u);
    lfo_.init(ModOscillator::kTriangle, hz, fs_);
    lfo_.resetPhase(0.25f);
    lfo_.setOffset(0.5f);
    lfo_.setAmplitude(0.5f);
    lfo_.setSmoothingOff(true);
}

void Phaser::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    storedMask_ = 0;
    build();
}

void Phaser::build() noexcept // ctor 0x10d654
{
    APP_FX_NOFUSE
    fsf_ = static_cast<float>(fs_);
    rc_ = 3 * N;
    tLo_ = tanOf(kLo / fsf_);
    tHi_ = tanOf(kHi / fsf_);
    aLo_ = (tLo_ - 1.0f) / (tLo_ + 1.0f);
    aHi_ = (tHi_ - 1.0f) / (tHi_ + 1.0f);
    gHi_ = 0.5f;
    gLo_ = 0.7f;
    for (int k = 0; k < base::kKnobs; ++k)
        p_[k].init(kCtor[k]);
    pSync_.init(0);
    pBpm_.init(120.0f);
    cntA_ = cntF_ = -1;
    fb_ = 0.0f;
    y_[0] = y_[1] = 0.0f;
    a_[0] = a_[1] = aHi_;
    aT_[0] = aT_[1] = aHi_;
    for (auto& z : z_)
        z[0] = z[1] = 0.0f;
    pole_ = static_cast<float>(std::exp(kFbLp / fs_));
    pole1_ = 1.0f - pole_;
    s_[0] = s_[1] = 0.0f;
    loT_ = tLo_;
    hiT_ = tHi_;
    initLfo(1.0f);
    retrig_ = false;
    // ctor tail: the per-block apply on the constructor values (rate, phase, range, feedback)
    updateRate(true);
    lfo_.setPhaseOffset(p_[2].get() * 0.5f);
    updateRange(false);
    fbT_ = 0.0f + p_[4].get() * 0.99f;
    fb_ = fbT_;
    fresh_ = true;
    for (int k = 0; k < base::kKnobs; ++k)
        if ((storedMask_ >> k) & 1u)
            p_[k].set(stored_[k]);
    if ((storedMask_ >> base::kKnobs) & 1u)
        pSync_.set(static_cast<float>(storedSync_));
}

void Phaser::updateRate(bool apply) noexcept // 0x10df00
{
    APP_FX_NOFUSE
    const float v = p_[0].get();
    float ms;
    if (pSync_.get() == 0)
        ms = 1000.0f / rateHz(v);
    else
    {
        const auto& fr = kFrac[syncIndex(v)];
        ms = ((60000.0f / pBpm_.get()) * static_cast<float>(fr[0])) / static_cast<float>(fr[1]);
    }
    periodMs_ = ms;
    if (apply)
        lfo_.setPeriodMs(ms);
}

void Phaser::updateRange(bool setCount) noexcept // inline in 0x10d260 (also the ctor and slot 27)
{
    APP_FX_NOFUSE
    const float width = p_[1].get();
    // WIDTH changes only the low corner. Reuse the power and high tangent during a sweep.
    if (! setCount || frequencyValue_ != p_[3].get() || rangeParity_ != parity_)
    {
        frequencyValue_ = p_[3].get();
        rangeParity_ = parity_;
        frequencyHz_ = frequencyHz(frequencyValue_, parity_);
        const float hi = tanOf((frequencyHz_ * kPiF) / fsf_);
        hiT_ = tHi_ < hi ? tHi_ : hi;
    }
    const float f = frequencyHz_;
    const float u = 1.0f - width;
    const float loF = f - (1.0f - u * u) * (f - 100.0f);
    const float lo = loF == f ? hiT_ : tanOf((loF * kPiF) / fsf_);
    if (setCount)
        cntA_ = rc_;
    loT_ = tLo_ > lo ? tLo_ : lo;
}

float Phaser::coefOf(float u) const noexcept
{
    APP_FX_NOFUSE
    const float rng = hiT_ - loT_;
    const float w = loT_ + (u * u) * u * rng;
    return (w - 1.0f) / (w + 1.0f);
}

void Phaser::setParam(int index, float value01) noexcept // EffectBase slot 14 0x105d24
{
    if (index < 0 || index >= base::kKnobs)
        return;
    stored_[index] = value01;
    storedMask_ |= 1u << index;
    p_[index].set(value01);
}

void Phaser::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
    {
        storedSync_ = value;
        storedMask_ |= 1u << base::kKnobs;
        pSync_.set(static_cast<float>(value));
    }
    else if (which == kOptParityMaths)
        parity_ = value != 0;
    else if (which == kRetrigger && value != 0)
        retrigger();
    else if (which == kClearState && value != 0)
        build();
}

void Phaser::reset() noexcept // slot 27 0x10cf30 → 0x10cb78 (FX-361); the change flags are not consumed
{
    APP_FX_NOFUSE
    if (fresh_)
        build(); // a never-run instance: as constructed under the current profile and maths
    cntA_ = -1;
    updateRate(false);
    const float ms = periodMs_;
    if (ms != 0.0f)
        initLfo(1000.0f / ms);
    else
    {
        lfo_.resetPhase(0.25f);
        lfo_.setOffset(0.5f);
        lfo_.setAmplitude(0.5f);
        lfo_.setSmoothingOff(true);
    }
    lfo_.setPhaseOffset(p_[2].get() * 0.5f);
    updateRange(false);
    cntF_ = -1;
    y_[0] = y_[1] = 0.0f;
    fbT_ = 0.0f + p_[4].get() * 0.99f;
    fb_ = fbT_;
    for (auto& z : z_)
        z[0] = z[1] = 0.0f;
    s_[0] = s_[1] = 0.0f;
    float l1, r1;
    lfo_.process(&l1, &r1, 1); // one sample seeds a
    a_[0] = coefOf(l1);
    a_[1] = coefOf(r1);
    retrig_ = false;
}

bool Phaser::transpose(int ch, float da) const noexcept
{
    APP_FX_NOFUSE
    // In direct form II, y = a*x + (1-a²)*z. Rapid growth of the state multiplier
    // can turn stored bass into a burst across all six stages. Keep the regular
    // kernel for normal modulation (up to 5% growth within a block).
    const float from = a_[ch], to = from + static_cast<float>(N) * da;
    return (quirks_ & kPhaserQuirkFixedForm) == 0 && 1.0f - to * to > 1.05f * (1.0f - from * from);
}

template <bool transposed>
float Phaser::kernelChannel(float* buf, int ch, float dfb, float da) noexcept
{
    APP_FX_NOFUSE
    const float inv = 1.0f / (aHi_ - aLo_), diff = gLo_ - gHi_;
    float a = a_[ch], s = s_[ch], y = y_[ch], fb = fb_;
    // At constant a the transposed delay holds (1-a²)*z. Convert at the two
    // block boundaries so an edit never clears the filter or restarts its LFO.
    float z[kStages];
    for (int k = 0; k < kStages; ++k)
        z[k] = transposed ? (1.0f - a * a) * z_[k][ch] : z_[k][ch];
    for (int i = 0; i < N; ++i)
    {
        fb = fb + dfb;
        a = a + da;
        s = y * pole1_ + s * pole_;
        const float xin = buf[i];
        float x = s * fb + xin;
        const float g = gLo_ - ((a - aLo_) * inv) * diff;
        for (float& state : z)
        {
            if constexpr (transposed)
            {
                const float v = a * x + state;
                state = x - a * v;
                x = v;
            }
            else
            {
                const float v = x - a * state;
                x = a * v + state;
                state = v;
            }
        }
        y = (xin + x) * g;
        buf[i] = y;
    }
    const float scale = transposed ? 1.0f / (1.0f - a * a) : 1.0f;
    for (int k = 0; k < kStages; ++k)
        z_[k][ch] = transposed ? scale * z[k] : z[k];
    y_[ch] = y;
    s_[ch] = s;
    a_[ch] = a;
    return fb;
}

void Phaser::kernelVector(float* l, float* r, float dfb, const float* da) noexcept // 0x10cf40, L/R lanes (base::simd)
{
    using base::simd::F32x2;
    const F32x2 inv = F32x2::splat(1.0f / (aHi_ - aLo_)), diff = F32x2::splat(gLo_ - gHi_);
    const F32x2 pole = F32x2::splat(pole_), pole1 = F32x2::splat(pole1_), aLo = F32x2::splat(aLo_),
                gLo = F32x2::splat(gLo_), dfbv = F32x2::splat(dfb), dav = F32x2::load(da);
    F32x2 fb = F32x2::splat(fb_), y = F32x2::load(y_), s = F32x2::load(s_), a = F32x2::load(a_);
    F32x2 z[kStages];
    for (int k = 0; k < kStages; ++k)
        z[k] = F32x2::load(z_[k]);
    for (int i = 0; i < N; ++i)
    {
        fb = fb + dfbv;
        const F32x2 t1 = y * pole1, t2 = s * pole;
        a = a + dav;
        s = t1 + t2;
        const F32x2 xin = F32x2::set(l[i], r[i]);
        F32x2 x = s * fb + xin;
        const F32x2 g = gLo - ((a - aLo) * inv) * diff;
        for (int k = 0; k < kStages; ++k)
        {
            const F32x2 v = x - a * z[k];
            x = a * v + z[k];
            z[k] = v;
        }
        y = (xin + x) * g;
        l[i] = y.lo();
        r[i] = y.hi();
    }
    fb_ = fb.lo();
    y.store(y_);
    s.store(s_);
    a.store(a_);
    for (int k = 0; k < kStages; ++k)
        z[k].store(z_[k]);
}

void Phaser::coefficientTargets() noexcept
{
    APP_FX_NOFUSE
    const float lo = loT_, rng = hiT_ - lo;
    const float xr = lR_[N - 1], xl = lL_[N - 1];
    const float r3 = (xr * xr) * xr, l3 = (xl * xl) * xl;
    const float wR = lo + rng * r3, wL = lo + l3 * rng;
    aT_[1] = (wR - 1.0f) / (wR + 1.0f);
    aT_[0] = (wL - 1.0f) / (wL + 1.0f);
}

void Phaser::advance(std::int64_t frames) noexcept
{
    APP_FX_NOFUSE
    if (retrig_) // a retrigger that came while the slot slept: the LFO restarts at its peak there, then runs on
    {
        lfo_.resetPhase(0.25f);
        retrig_ = false;
    }
    if (frames < N)
    {
        lfo_.advance(frames);
        return;
    }
    // All but the last block jumps; the last runs, so the all-pass coefficients end where that block would leave them.
    lfo_.advance(frames - N);
    lfo_.process(lL_, lR_, N);
    coefficientTargets();
    if (cntA_ <= 0)
    {
        a_[0] = aT_[0];
        a_[1] = aT_[1];
    }
}

void Phaser::process(float* left, float* right, const ProcessContext& ctx) noexcept // slot 25 0x10d630 → 0x10d260
{
    APP_FX_NOFUSE
    fresh_ = false;
    pBpm_.set(static_cast<float>(ctx.bpm)); // FX-049: the reference's BPM index 7, every block
    if (retrig_)
    {
        lfo_.resetPhase(0.25f); // FX-360: at the peak
        retrig_ = false;
    }
    if (p_[0].changed() || pBpm_.changed() || pSync_.changed()) // the reference's short-circuit order
    {
        updateRate(true);
        cntA_ = rc_;
    }
    if (p_[2].changed())
    {
        lfo_.setPhaseOffset(p_[2].get() * 0.5f);
        cntA_ = rc_;
    }
    lfo_.process(lL_, lR_, N);
    if (p_[3].changed() || p_[1].changed())
        updateRange(true);
    coefficientTargets();
    const float div = cntA_ > 0 ? static_cast<float>(cntA_) : static_cast<float>(N);
    const float da[2] = {(aT_[0] - a_[0]) / div, (aT_[1] - a_[1]) / div};
    if (p_[4].changed())
    {
        fbT_ = 0.0f + p_[4].get() * 0.99f;
        cntF_ = rc_;
    }
    const float dfb = cntF_ > 0 ? (fbT_ - fb_) / static_cast<float>(cntF_) : 0.0f;
    const bool tl = transpose(0, da[0]), tr = transpose(1, da[1]);
    if (! scalar_ && ! tl && ! tr)
        kernelVector(left, right, dfb, da);
    else
    {
        if (tl)
            kernelChannel<true>(left, 0, dfb, da[0]);
        else
            kernelChannel<false>(left, 0, dfb, da[0]);
        // Both channels start with the same feedback and advance the ramp once.
        fb_ = tr ? kernelChannel<true>(right, 1, dfb, da[1]) : kernelChannel<false>(right, 1, dfb, da[1]);
    }
    if (cntA_ > 0)
    {
        cntA_ -= N;
        if (cntA_ <= 0)
        {
            a_[0] = aT_[0];
            a_[1] = aT_[1];
        }
    }
    if (cntF_ > 0)
    {
        cntF_ -= N;
        if (cntF_ <= 0)
            fb_ = fbT_;
    }
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kPhaserEffect{
    .id = "phaser",
    .name = "PHASER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.phaser.rate", "fx.phaser.width", "fx.phaser.phase", "fx.phaser.frequency", "fx.phaser.feedback",
               "fx.phaser.mix"},
    .options = fx::kPhaserOptions,
    .visual = "lfoCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = true,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Phaser>,
    .featureFlag = {}};
