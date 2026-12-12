// Distortion — see Distortion.h. Float32 steps are single C++ float operations (never fused), libm (exp, pow) only in
// the setters (parameter changes), never per sample. Addresses are the reference's (research docs/effects/
// distortion.md "1.60 code map"); the bit patterns are the kernel's literals (tools/fx/distortion.py).
#include "base/Limits.h"
#include "fx/effects/Distortion.h"

#include "base/simd/StereoPair.h"
#include "base/simd/F32x4.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/FxShell.h"
#include "dsp/Numerics.h"

#include <algorithm>
#include <bit>
#include <cmath>


namespace fx
{
namespace
{
const float kTenth = 0.1f;                               // 0x3dcccccd
const float kLo0 = std::bit_cast<float>(0x3d90fcbfu);     // 0.1 · 0.70794576 (init)
const float kM3dB = std::bit_cast<float>(0x3f353befu);    // 0.70794576 = 10^(−3/20)
const float k3ms = std::bit_cast<float>(0x3b449ba6u);     // 0.003
const float kW20k = std::bit_cast<float>(0xc7f56fdbu);    // −2π·20000 (init only)
const float kW50 = std::bit_cast<float>(0xc39d1463u);     // −2π·50 (init only)
const float kM2Pi = std::bit_cast<float>(0xc0c90fdbu);    // −6.2831855 (setters)
constexpr float kFMin = 50.0f, kFMax = 20000.0f, kGMax = 100.0f;
const float k07 = std::bit_cast<float>(0x3f333333u);      // 0.7
const float k005 = std::bit_cast<float>(0x3d4ccccdu);     // 0.05

float expf32(float x) noexcept // glibc expf in the reference; exp in double rounded once here (crmath.expf)
{
    return static_cast<float>(std::exp(static_cast<double>(x)));
}

float freqOf(float v) noexcept // slot 14 indices 1..3: f32(20 · pow(10, f32(3v))) in double
{
    APP_FX_NOFUSE
    const float e = v * 3.0f;
    return static_cast<float>(20.0 * std::pow(10.0, static_cast<double>(e)));
}

using base::simd::F32x4;

F32x4 pointClip(F32x4 x, F32x4 blend) noexcept
{
    APP_FX_NOFUSE
    const F32x4 one = F32x4::splat(1.0f);
    const F32x4 u = clamp(x, F32x4::splat(-1.0f), one);
    const F32x4 c = u * (u * u);
    const F32x4 s = c * -0.5f + u * 1.5f;
    const F32x4 t = one - abs(s);
    const F32x4 w = blend * (t * (t * t));
    return (w * c + (one - w) * s) * k07;
}

float pointClip(float x, float blend) noexcept { return Distortion::shape(x, 1.0f, blend); }

template <class T> T clipFour(T x, T step, T blend) noexcept
{
    APP_FX_NOFUSE
    // Four equally spaced evaluations of the same curve along the input slope. Average before
    // returning to the base rate. No extra filter history or whole-sample delay on the wet path.
    x = x + step * 0.25f; // a 1/16-sample lead at full width compensates some treble loss
    const T a = pointClip(x, blend);
    const T b = pointClip(x - step, blend);
    const T c = pointClip(x - step * 2.0f, blend);
    const T d = pointClip(x - step * 3.0f, blend);
    return ((a + b) + (c + d)) * 0.25f;
}
} // namespace

float Distortion::coefOf(float fc) const noexcept // a = expf(f32(f32(fc · −2π) · (1/fs)))
{
    APP_FX_NOFUSE
    return expf32((fc * kM2Pi) * invFs_);
}

void Distortion::initKernel(int fs) noexcept // 0xfa36c
{
    APP_FX_NOFUSE
    kfs_ = fs;
    const auto fsf = static_cast<float>(fs);
    hi_ = kTenth;
    lo_ = kLo0;
    drive_ = 1.0f;
    g_ = 1.0f;
    inc_ = expf32(1.0f / (fsf * kTenth));
    dec_ = expf32(-1.0f / (fsf * k3ms));
    blend_ = 0.0f;
    reload_ = fs / 50;
    hold_ = reload_;
    invFs_ = 1.0f / fsf;
    const bool ctor = (quirks_ & kDistQuirkCtorCoefs) != 0; // FX-1082
    out_.fc = kFMax;
    out_.a = ctor ? expf32(invFs_ * kW20k) : coefOf(kFMax);
    out_.b = 1.0f - out_.a;
    hp_.fc = kFMin;
    hp_.a = ctor ? expf32(invFs_ * kW50) : coefOf(kFMin);
    hp_.b = 1.0f - hp_.a;
    pre_.fc = kFMax;
    pre_.a = ctor ? expf32(invFs_ * kW20k) : coefOf(kFMax);
    pre_.b = 1.0f - pre_.a;
    for (OnePole* f : {&out_, &hp_, &pre_})
        f->z[0] = f->z[1] = 0.0f;
    history_[0] = history_[1] = 0.0f;
    pDrive_ = 0.0f;
    out_.p = kFMax;
    hp_.p = kFMin;
    pre_.p = kFMax;
    pThr_ = kTenth;
    snapControls();
}

void Distortion::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    for (float& s : stored_)
        s = 0.0f;
    initKernel((quirks_ & kDistQuirkFixed44k) != 0 ? 44100 : static_cast<int>(sampleRate));
}

void Distortion::setDriveDb(float p) noexcept // 0xfa614
{
    APP_FX_NOFUSE
    if (pDrive_ == p)
        return;
    const float e = p * k005;
    drive_ = static_cast<float>(std::pow(10.0, static_cast<double>(e))); // the reference: fdlibm powf
    blend_ = 0.0f;
    if (p > 0.0f)
    {
        blend_ = e;
        if (e > 1.0f)
            blend_ = 1.0f;
    }
    pDrive_ = p;
}

void Distortion::setCutoff(OnePole& f, float v) noexcept // kernel slots 5/6/7
{
    APP_FX_NOFUSE
    if (f.p == v)
        return;
    float stored = v, fc;
    if (v < kFMin)
        fc = stored = kFMin;
    else if (v > kFMax)
        fc = stored = kFMax;
    else if (v <= kFMax)
        fc = v;
    else
        fc = kFMax; // NaN: the raw value is stored, the coefficient computed from 20 kHz
    f.fc = stored;
    const float a = coefOf(fc);
    f.p = v;
    f.a = a;
    f.b = 1.0f - a;
}

void Distortion::setThreshold(float v) noexcept // kernel slot 8 0xfa07c
{
    APP_FX_NOFUSE
    if (pThr_ == v)
        return;
    float hi, lo;
    if (v < 0.0f)
        hi = lo = 0.0f;
    else if (v > 1.0f)
    {
        hi = 1.0f;
        lo = kM3dB;
    }
    else
    {
        hi = v;
        lo = v * kM3dB;
    }
    hi_ = hi;
    lo_ = lo;
    pThr_ = hi;
}

void Distortion::apply(int k, float v) noexcept // slot 14 0x1164d8
{
    APP_FX_NOFUSE
    switch (k)
    {
    case 0:
        setDriveDb(v * 40.0f);
        break;
    case 1:
        setCutoff(out_, freqOf(v));
        break;
    case 2:
        setCutoff(hp_, freqOf(v));
        break;
    case 3:
        setCutoff(pre_, freqOf(v));
        break;
    case 4:
        setThreshold(v);
        break;
    default: // 5 = mix: the shell's crossfade (FX-1024)
        break;
    }
}

void Distortion::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs)
        return;
    apply(index, value01);
    stored_[index] = value01;
}

void Distortion::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        prepare(fs_, base::kBlockFrames);
}

void Distortion::reset() noexcept // slot 27 0x115b0c: kernel slot 2 re-init, then slot 14 for i = 0…5
{
    initKernel((quirks_ & kDistQuirkFixed44k) != 0 ? 44100 : static_cast<int>(fs_));
    for (int k = 0; k < base::kKnobs; ++k)
        apply(k, stored_[k]);
    snapControls();
}

void Distortion::snapControls() noexcept
{
    driveCur_ = drive_;
    blendCur_ = blend_;
    for (auto* pole : {&out_, &hp_, &pre_})
    {
        pole->aCur = pole->a;
        pole->bCur = pole->b;
    }
}

float Distortion::shape(float y, float drive, float blend) noexcept
{
    APP_FX_NOFUSE
    float x = y * drive;
    x = x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
    const float c = x * (x * x);
    const float s = c * -0.5f + x * 1.5f;
    float t = s < 0.0f ? s + 1.0f : 1.0f - s;
    t = t * (t * t);
    const float w = blend * t;
    return (w * c + (1.0f - w) * s) * k07;
}

void Distortion::highPass(float* l, float* r) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;
    const float a = hp_.a, b = hp_.b;
    if (hp_.aCur != a || hp_.bCur != b)
    {
        float ac = hp_.aCur, bc = hp_.bCur;
        const float da = (a - ac) / static_cast<float>(n), db = (b - bc) / static_cast<float>(n);
        float zl = hp_.z[0], zr = hp_.z[1];
        for (int i = 0; i < n; ++i)
        {
            zl = bc * l[i] + ac * zl;
            l[i] -= zl;
            zr = bc * r[i] + ac * zr;
            r[i] -= zr;
            ac += da;
            bc += db;
        }
        hp_.z[0] = zl;
        hp_.z[1] = zr;
        hp_.aCur = a;
        hp_.bCur = b;
        return;
    }
    if (! scalar_) // L/R lanes (base::simd), bit-equal
    {
        using base::simd::F32x2;
        F32x2 z = F32x2::load(hp_.z);
        base::simd::processStereoPairs(l, r, n, [&](F32x2 x) noexcept {
            z = x * b + z * a;
            return x - z;
        });
        z.store(hp_.z);
        return;
    }
    float zl = hp_.z[0], zr = hp_.z[1];
    for (int i = 0; i < n; ++i)
    {
        zl = b * l[i] + a * zl;
        l[i] = l[i] - zl;
        zr = b * r[i] + a * zr;
        r[i] = r[i] - zr;
    }
    hp_.z[0] = zl;
    hp_.z[1] = zr;
}

void Distortion::lowPass(OnePole& f, float* l, float* r) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;
    const float a = f.a, b = f.b;
    if (f.aCur != a || f.bCur != b)
    {
        float ac = f.aCur, bc = f.bCur;
        const float da = (a - ac) / static_cast<float>(n), db = (b - bc) / static_cast<float>(n);
        float yl = f.z[0], yr = f.z[1];
        for (int i = 0; i < n; ++i)
        {
            yl = bc * l[i] + ac * yl;
            l[i] = yl;
            yr = bc * r[i] + ac * yr;
            r[i] = yr;
            ac += da;
            bc += db;
        }
        f.z[0] = yl;
        f.z[1] = yr;
        f.aCur = a;
        f.bCur = b;
        return;
    }
    if (! scalar_) // L/R lanes (base::simd), bit-equal
    {
        using base::simd::F32x2;
        F32x2 y = F32x2::load(f.z);
        base::simd::processStereoPairs(l, r, n, [&](F32x2 x) noexcept {
            y = x * b + y * a;
            return y;
        });
        y.store(f.z);
        return;
    }
    float yl = f.z[0], yr = f.z[1];
    for (int i = 0; i < n; ++i)
    {
        yl = b * l[i] + a * yl;
        l[i] = yl;
        yr = b * r[i] + a * yr;
        r[i] = yr;
    }
    f.z[0] = yl;
    f.z[1] = yr;
}

void Distortion::autoGainStage(float* l, float* r) noexcept // FX-1021, scalar and branchy
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;
    float g = g_;
    int hold = hold_;
    const float hi = hi_, lo = lo_, inc = inc_, dec = dec_;
    const int reload = reload_;
    if (hi == 0.0f && g == 1.0f) // Dynamics 0 (off): m >= 0 every sample, g·dec clamps back to 1, L·1 = L
    {
        // The scalar path treats NaNs specially. Only a NaN has magnitude
        // bits above +infinity, including when a channel has a negative sign.
        const auto inf = base::simd::I32x4::splat(0x7f800000);
        auto nan = base::simd::M32x4{};
        static_assert(n % 4 == 0);
        for (int i = 0; i < n; i += 4)
        {
            nan = nan | greaterThan(bitsOf(abs(F32x4::load(l + i))), inf);
            nan = nan | greaterThan(bitsOf(abs(F32x4::load(r + i))), inf);
        }
        if (! any(nan))
        {
            hold_ = reload;
            return;
        }
    }
    for (int i = 0; i < n; ++i)
    {
        const float xl = l[i] * g, xr = r[i] * g;
        l[i] = xl;
        r[i] = xr;
        float m = dsp::absf(xl);
        const float mr = dsp::absf(xr);
        if (m < mr)
            m = mr;
        if (m >= hi)
        {
            g = g * dec;
            hold = reload;
            if (g < 1.0f)
                g = 1.0f;
        }
        else if (m >= lo)
            hold = reload;
        else if (hold > 0)
            --hold;
        else
        {
            g = g * inc;
            if (g > kGMax)
                g = kGMax;
        }
    }
    g_ = g;
    hold_ = hold;
}

void Distortion::clipStage(float* x, float& previous) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;
    const float d = drive_, bl = blend_;
    const float last = previous;
    previous = x[n - 1];
    if ((quirks_ & kDistQuirkPointClip) == 0 && (bl > 0.0f || blendCur_ > 0.0f))
    {
        // Gradually widen the sampling interval from zero to one quarter sample over 0–8 dB.
        // This preserves the clean setting and keeps the transition continuous during automation.
        const float dd = (d - driveCur_) / static_cast<float>(n), db = (bl - blendCur_) / static_cast<float>(n);
        if (! scalar_)
        {
            // Work backwards so the previous sample is still available in place.
            static_assert(n % 4 == 0);
            const F32x4 offset = F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
            const bool moving = d != driveCur_ || bl != blendCur_;
            const auto fixedWidth = F32x4::splat(std::min(bl * 0.625f, 0.25f));
            for (int i = n - 4; i >= 0; i -= 4)
            {
                const auto index = offset + F32x4::splat(static_cast<float>(i));
                const auto dc = moving ? F32x4::splat(driveCur_) + index * dd : F32x4::splat(d);
                const auto bc = moving ? F32x4::splat(blendCur_) + index * db : F32x4::splat(bl);
                const auto width = moving ? clamp(bc * 0.625f, F32x4::zero(), F32x4::splat(0.25f)) : fixedWidth;
                const auto prev = i ? F32x4::load(x + i - 1) : F32x4::set(last, x[0], x[1], x[2]);
                const auto v = F32x4::load(x + i);
                clipFour(v * dc, (v - prev) * dc * width, bc).store(x + i);
            }
        }
        else
        {
            float prev = last;
            for (int i = 0; i < n; ++i)
            {
                const float dc = driveCur_ + static_cast<float>(i) * dd;
                const float bc = blendCur_ + static_cast<float>(i) * db;
                const float v = x[i];
                const float step = (v - prev) * dc * std::min(bc * 0.625f, 0.25f);
                x[i] = clipFour(v * dc, step, bc);
                prev = v;
            }
        }
        return;
    }
    if (driveCur_ != d || blendCur_ != bl)
    {
        float dc = driveCur_, bc = blendCur_;
        const float dd = (d - dc) / static_cast<float>(n), db = (bl - bc) / static_cast<float>(n);
        for (int i = 0; i < n; ++i)
        {
            x[i] = shape(x[i], dc, bc);
            dc += dd;
            bc += db;
        }
        return; // both channels start at the same controls; process() commits them after the second
    }
    if (! scalar_) // four lanes (base::simd), bit-equal to shape()
    {
        for (int i = 0; i < n; i += 4)
            pointClip(F32x4::load(x + i) * d, F32x4::splat(bl)).store(x + i);
        return;
    }
    for (int i = 0; i < n; ++i)
        x[i] = shape(x[i], d, bl);
}

void Distortion::process(float* left, float* right, const ProcessContext&) noexcept // kernel process 0xfa78c
{
    if (quirks_ == kQuirkProfileReference)
        snapControls(); // preserve the documented reference behaviour exactly
    if (! scalar_ && hp_.aCur == hp_.a && hp_.bCur == hp_.b && pre_.aCur == pre_.a && pre_.bCur == pre_.b)
    {
        // Carry both settled input filters through the same stereo load and store.
        using base::simd::F32x2;
        auto low = F32x2::load(hp_.z), band = F32x2::load(pre_.z);
        base::simd::processStereoPairs(left, right, base::kBlockFrames, [&](F32x2 x) noexcept {
            low = x * hp_.b + low * hp_.a;
            band = (x - low) * pre_.b + band * pre_.a;
            return band;
        });
        low.store(hp_.z);
        band.store(pre_.z);
    }
    else
    {
        highPass(left, right);
        lowPass(pre_, left, right);
    }
    autoGainStage(left, right);
    clipStage(left, history_[0]);
    clipStage(right, history_[1]);
    driveCur_ = drive_;
    blendCur_ = blend_;
    lowPass(out_, left, right);
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kDistortionEffect{
    .id = "distortion",
    .name = "DISTORTION",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.distortion.drive", "fx.distortion.loFreq", "fx.distortion.hiFreq", "fx.distortion.dynamics",
               "fx.distortion.tone", "fx.distortion.mix"},
    .options = {},
    .visual = "none",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = true,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Distortion>,
    .featureFlag = {}};
