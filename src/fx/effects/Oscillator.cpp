// ModOscillator — see Oscillator.h. Operation for operation as tools/fx/osc.py (MIT): float32 steps are C++ float
// expressions (one rounding per operation, never fused: APP_FX_NOFUSE, -ffp-contract=off on the host), double steps
// are double expressions; the libm calls are std:: in double (correctly rounded in practice, as the reference's glibc
// 2.13 dbl-64 sin/cos/acos; sinf/cosf/expf are evaluated in double and rounded once — the reference's fdlibm sinf/cosf
// and glibc expf differ by 1 ulp in rare arguments, research oscillator.md "Math library").
#include "fx/effects/Oscillator.h"

#include "base/simd/StereoPair.h"
#include "dsp/Numerics.h"
#include "fx/effects/OscillatorRandomTable.h"

#include <cmath>
#include <cstdint>

namespace fx
{
namespace
{
constexpr double kTwoPi = 6.283185307179586;  // double literal 0x401921fb54442d18
constexpr float kTwoPiF = 6.2831855f;         // 0x40c90fdb
constexpr float kNegTwoPiF = -6.2831855f;     // 0xc0c90fdb (setSmoothingHz)
constexpr float kSmoothInitK = -314.15927f;   // 0xc39d1463 = −2π·50 (init: 50 Hz smoother)
constexpr float kPeriodFloor = 9999998.0f;    // setFrequency period for f <= kMinFrequency
constexpr std::uint32_t kTableMask = 0x1fffu; // 8192 entries; index 0x2000 → table[0]

float expf32(float x) noexcept
{
    return static_cast<float>(std::exp(static_cast<double>(x)));
}

// Wrap into [0, 1) by whole cycles in float32 (osc.py _wrap01); a non-finite or absurd value becomes 0 (FX-1308).
float wrap01(float ph) noexcept
{
    APP_FX_NOFUSE
    if (! (dsp::absf(ph) < 65536.0f))
        return 0.0f;
    while (ph < 0.0f)
        ph = ph + 1.0f;
    while (ph >= 1.0f)
        ph = ph - 1.0f;
    return ph;
}

float fdiv(float a, float b) noexcept
{
    // VFP vdiv.f32 semantics; a zero old period (never initialised) keeps the counter at 0 instead of a NaN.
    return b == 0.0f ? 0.0f : a / b;
}
} // namespace

void ModOscillator::clear() noexcept
{
    table_ = kOscRandomTable.data();
    amp_ = 1.0f;
    off_ = 0.0f;
    wave_ = -1;
    freq_ = 0.0f;
    invFs_ = slope_ = d28_ = d30_ = d38_ = d40_ = d48_ = 0.0;
    ph_ = ph2_ = 0.0f;
    a_ = b_ = 0.0f;
    sm_[0] = sm_[1] = 0.0f;
    rsCnt_ = rsPer_ = 0;
    hold_ = smoothOff_ = false;
    c_ = P_ = fsf_ = 0.0f;
    rOff_ = rIdx_ = 0;
}

void ModOscillator::setTable(const float* table) noexcept
{
    table_ = table != nullptr ? table : kOscRandomTable.data();
}

bool ModOscillator::init(int wave, float freq, double fsIn, std::uint32_t resyncSeed) noexcept
{
    APP_FX_NOFUSE
    const auto fs = static_cast<std::int64_t>(fsIn);
    std::uint32_t x = resyncSeed * 448u;
    if (rOff_ > 0x2000u)
        rOff_ = 0;
    const auto fsu = static_cast<std::uint32_t>(fs);
    rsCnt_ = x;
    wave_ = -1;
    off_ = 0.0f;
    freq_ = 0.0f;
    invFs_ = slope_ = d28_ = d30_ = d38_ = d40_ = d48_ = 0.0;
    amp_ = 1.0f;
    ph_ = ph2_ = 0.0f;
    rsPer_ = fsu;
    rIdx_ = 0;
    if (fsu != 0 && fsu < x) // the reference's subtract loop: x ends in (0, fs]
        rsCnt_ = (x - 1u) % fsu + 1u;
    hold_ = false;
    if (fs <= 0)
        return false;
    invFs_ = 1.0 / static_cast<double>(fs);
    fsf_ = static_cast<float>(fs);
    const float e = expf32(static_cast<float>(invFs_) * kSmoothInitK);
    smoothOff_ = false;
    sm_[0] = sm_[1] = 0.0f;
    b_ = e;
    a_ = 1.0f - e;
    if (freq == 0.0f)
        return false;
    const auto fsf = static_cast<float>(fs);
    if (freq <= kMinFrequency)
        freq = kMinFrequency;
    float P = fsf / freq - 1.0f;
    if (P < 1.0f)
        P = 1.0f;
    P_ = P;
    if (wave < 0 || wave > 6)  // lint-ok: seven waveforms 0…6
        return false;
    switch (wave)
    {
    case kSine:
    {
        const double w = (static_cast<double>(dsp::absf(freq)) * kTwoPi) * invFs_;
        slope_ = w;
        d28_ = std::cos(w);
        ph_ = 1.0f;
        ph2_ = 0.0f;
        d38_ = std::sin(w);
        d48_ = 0.0;
        d40_ = 1.0;
        d30_ = d28_ + d28_;
        break;
    }
    case kTriangle:
        ph_ = 0.0f;
        d40_ = 1.0;
        slope_ = (invFs_ * 4.0) * static_cast<double>(freq);
        c_ = P * 0.25f;
        break;
    case kSaw:
        c_ = 0.0f;
        ph_ = 0.0f;
        d40_ = 2.0;
        slope_ = (invFs_ * -2.0) * static_cast<double>(freq);
        break;
    case kPulse50:
    case kPulse25:
    case kPulse12:
        d28_ = wave == kPulse50 ? 0.5 : (wave == kPulse25 ? 0.25 : 0.125);
        slope_ = invFs_ * static_cast<double>(freq);
        c_ = 0.0f;
        d40_ = 0.0;
        ph_ = 0.0f;
        break;
    default: // kRandom
    {
        d40_ = 0.0;
        const float fa = dsp::absf(freq);
        c_ = 0.0f;
        std::uint32_t idx = rIdx_ + rOff_;
        if (idx >= 0x2000u)
            idx -= 0x2000u;
        rIdx_ = rIdx_ < 0x2000u ? rIdx_ + 1 : 0;
        const float v = table_[idx & kTableMask];
        ph2_ = v;
        ph_ = 0.0f;
        slope_ = invFs_ * static_cast<double>(fa);
        d48_ = static_cast<double>(v);
        break;
    }
    }
    freq_ = freq;
    wave_ = wave;
    return true;
}

bool ModOscillator::setFrequency(float f) noexcept
{
    APP_FX_NOFUSE
    if (f == 0.0f)
    {
        hold_ = true;
        return true;
    }
    const float Pold = P_;
    float Pn;
    if (f <= kMinFrequency)
    {
        Pn = kPeriodFloor;
        f = kMinFrequency;
        P_ = Pn;
    }
    else
    {
        const float fsP = quirk44k_ ? 44100.0f : fsf_; // FX-1380: the reference's literal 44100
        Pn = fsP / f - 1.0f;
        P_ = Pn;
        if (Pn < 1.0f)
        {
            Pn = 1.0f;
            P_ = Pn;
        }
    }
    c_ = fdiv(Pn * c_, Pold);
    switch (wave_)
    {
    case kSine:
    {
        const double w = (static_cast<double>(dsp::absf(f)) * kTwoPi) * invFs_;
        const double y1 = d40_, sOld = d38_, cwOld = d28_, y2 = d48_;
        const double d10 = y1 * sOld;
        const double d11 = y2 - y1 * cwOld;
        const double s = std::sin(w), c = std::cos(w);
        slope_ = w;
        d28_ = c;
        d38_ = s;
        const double d18 = (d10 * c) / s;
        d40_ = d10 / s;
        d30_ = c + c;
        d48_ = d18 + d11;
        break;
    }
    case kTriangle:
        slope_ = (invFs_ * 4.0) * static_cast<double>(f);
        break;
    case kSaw:
        slope_ = (invFs_ * -2.0) * static_cast<double>(f);
        break;
    case kPulse50:
        d28_ = 0.5;
        slope_ = invFs_ * static_cast<double>(f);
        break;
    case kPulse25:
    case kPulse12:
        d28_ = wave_ == kPulse25 ? 0.25 : 0.125;
        slope_ = invFs_ * static_cast<double>(f);
        if (f < 0.0f)
            d28_ = wave_ == kPulse25 ? 0.75 : 0.875;
        break;
    case kRandom:
        slope_ = invFs_ * static_cast<double>(dsp::absf(f));
        break;
    default:
        return false;
    }
    freq_ = f;
    return true;
}

bool ModOscillator::setPeriodMs(float ms) noexcept
{
    if (ms == 0.0f)
        return false;
    return setFrequency(1000.0f / ms);
}

bool ModOscillator::setPhaseOffset(float phi) noexcept
{
    APP_FX_NOFUSE
    if (freq_ == 0.0f)
        return false;
    phi = wrap01(phi);
    switch (wave_)
    {
    case kSine:
    {
        const float a = phi * kTwoPiF;
        ph_ = static_cast<float>(std::cos(static_cast<double>(a)));
        ph2_ = static_cast<float>(std::sin(static_cast<double>(a)));
        break;
    }
    case kTriangle:
        ph_ = phi * 4.0f;
        break;
    case kSaw:
        ph_ = phi + phi;
        break;
    case kPulse50:
    case kPulse25:
    case kPulse12:
    case kRandom:
        ph_ = phi;
        break;
    default:
        return false;
    }
    return true;
}

bool ModOscillator::resetPhase(float phi) noexcept
{
    APP_FX_NOFUSE
    if (freq_ == 0.0f)
        return false;
    phi = wrap01(phi);
    switch (wave_)
    {
    case kSine:
    {
        const double d8 = static_cast<double>(phi) * kTwoPi;
        const double s = d38_;
        d40_ = std::cos(d8) / s;
        d48_ = std::cos(d8 - slope_) / s;
        c_ = P_ * phi;
        break;
    }
    case kTriangle:
    {
        const double d16 = 1.0 + static_cast<double>(phi) * 4.0;
        d40_ = d16;
        const float c = (phi + 0.25f) * P_;
        c_ = c;
        if (d16 >= 4.0)
            d40_ = d16 - 4.0;
        if (P_ < c)
            c_ = c - P_;
        break;
    }
    case kSaw:
        c_ = P_ * phi;
        d40_ = static_cast<double>(phi) + static_cast<double>(phi);
        break;
    case kPulse50:
    case kPulse25:
    case kPulse12:
    case kRandom:
        c_ = P_ * phi;
        d40_ = static_cast<double>(phi);
        break;
    default:
        return false;
    }
    return true;
}

bool ModOscillator::setSmoothingHz(float hz) noexcept
{
    APP_FX_NOFUSE
    if (! (invFs_ > 0.0))
        return false;
    if (! (hz > 0.0f))
    {
        b_ = 0.0f;
        a_ = 1.0f;
        return true;
    }
    const float e = expf32((hz * kNegTwoPiF) * static_cast<float>(invFs_));
    b_ = e;
    a_ = 1.0f - e;
    return true;
}

void ModOscillator::resync() noexcept // 0x101b30
{
    if (wave_ == kSine)
    {
        const double y1 = d40_, s = d38_, y2 = d48_;
        double v = y1 * s;
        const double dr = (y1 <= y2 || y1 != y1 || y2 != y2) ? 1.0 : -1.0;
        if (v > 1.0)
            v = 1.0;
        else if (v < -1.0)
            v = -1.0;
        d40_ = v / s;
        const double a = std::acos(v);
        d48_ = std::cos(a * dr - slope_) / s;
    }
    rsCnt_ = 0;
}

float ModOscillator::fetch() noexcept
{
    std::uint32_t idx = rIdx_ + rOff_;
    if (idx > 0x1fffu)
        idx -= 0x2000u;
    rIdx_ = rIdx_ > 0x1fffu ? 0 : rIdx_ + 1;
    return table_[idx & kTableMask];
}

void ModOscillator::holdValues(float& lc, float& rc) const noexcept
{
    APP_FX_NOFUSE
    const float ph = ph_;
    switch (wave_)
    {
    case kSine:
    {
        lc = static_cast<float>(d40_ * d38_);
        const double t = d48_ - d40_ * d28_;
        rc = lc * ph - static_cast<float>(t) * ph2_;
        return;
    }
    case kTriangle:
    {
        const float f = static_cast<float>(d40_);
        lc = d40_ > 2.0 ? 3.0f - f : f - 1.0f;
        float t = f + ph;
        if (t >= 4.0f)
            t = t - 4.0f;
        rc = t > 2.0f ? 3.0f - t : t - 1.0f;
        return;
    }
    case kSaw:
    {
        const float f = static_cast<float>(d40_);
        float t = f + ph;
        lc = f - 1.0f;
        if (t >= 2.0f)
            t = t - 2.0f;
        rc = t - 1.0f;
        return;
    }
    case kPulse50:
    case kPulse25:
    case kPulse12:
    {
        const float f = static_cast<float>(d40_);
        float t = f + ph;
        lc = d40_ <= d28_ ? 1.0f : -1.0f;
        if (t >= 1.0f)
            t = t - 1.0f;
        rc = d28_ < static_cast<double>(t) ? -1.0f : 1.0f;
        return;
    }
    default:
        lc = static_cast<float>(d48_);
        rc = ph2_;
        return;
    }
}

template <bool quadrature>
void ModOscillator::runSine(float* l, float* r, int n) noexcept // 0x1021c0
{
    APP_FX_NOFUSE
    const double s = d38_;
    const float ph = ph_, ph2 = ph2_;
    const double inv = s != 0.0 ? 1.0 / s : 1.0;
    if (n > 0)
    {
        const double k2 = d30_, cw = d28_, ninv = -inv;
        double y1 = d40_, y2 = d48_;
        for (int i = 0; i < n; ++i)
        {
            const double y = k2 * y1 - y2;
            float x = static_cast<float>(s * y);
            double prev, cur;
            if (std::abs(x) > 1.0f)
            {
                prev = cur = x > 0.0f ? inv : ninv;
                x = x > 0.0f ? 1.0f : -1.0f;
            }
            else
            {
                prev = y1;
                cur = y;
            }
            l[i] = x;
            const double q = prev - cur * cw;
            r[i] = quadrature ? static_cast<float>(q) : ph * x - static_cast<float>(q) * ph2;
            y1 = cur;
            y2 = prev;
        }
        d40_ = y1;
        d48_ = y2;
    }
    float c = c_ + static_cast<float>(n);
    const float P = P_;
    if (! (P > c))
    {
        c = c - P;
        while (P <= c)
            c = c - P;
    }
    c_ = c;
}

void ModOscillator::runTriangle(float* l, float* r, int n) noexcept // 0x101e14 / 0x10252c
{
    APP_FX_NOFUSE
    const float P = P_, q = P * 0.25f, k = static_cast<float>(slope_), offR = q * ph_, half = P * 0.5f;
    const bool pos = ! (k < 0.0f);
    auto tri = [&](float t) noexcept
    {
        const float ck = t * k;
        if (pos)
            return t > half ? 3.0f - ck : ck - 1.0f;
        return (t > half ? 3.0f : 1.0f) + ck;
    };
    float c = c_;
    // Step four lanes at once only when the last counter represents the
    // initial fraction exactly. Otherwise keep the rounded single-frame steps.
    int i = 0;
    const float end = c + static_cast<float>(n);
    if (pos && c >= 0.0f && end < P && end < 16777216.0f && end - static_cast<float>(n) == c)
    {
        using base::simd::F32x4;
        const auto period = F32x4::splat(P), turn = F32x4::splat(half);
        const auto one = F32x4::splat(1.0f), three = F32x4::splat(3.0f);
        // These counters are nonnegative and the thresholds strictly positive.
        // Their ordered bits keep ARMv7 GCC from scalarizing the comparisons.
        auto fold = [&](F32x4 t) noexcept {
            const auto v = t * k;
            return select(greaterThan(bitsOf(t), bitsOf(turn)), three - v, v - one);
        };
        auto left = F32x4::splat(c) + F32x4::set(1.0f, 2.0f, 3.0f, 4.0f);
        for (; i < (n & ~3); i += 4)
        {
            const auto right = left + F32x4::splat(offR);
            fold(left).store(l + i);
            fold(select(greaterEqual(bitsOf(right), bitsOf(period)), right - period, right)).store(r + i);
            left = left + F32x4::splat(4.0f);
        }
        c += static_cast<float>(i);
    }
    for (; i < n; ++i)
    {
        c = c + 1.0f;
        if (c >= P)
            c = c - P;
        l[i] = tri(c);
        float cr = c + offR;
        if (cr >= P)
            cr = cr - P;
        r[i] = tri(cr);
    }
    const double ck = static_cast<double>(c) * static_cast<double>(k);
    d40_ = pos ? ck : -ck;
    c_ = c;
}

void ModOscillator::runSaw(float* l, float* r, int n) noexcept // 0x101f08 / 0x1024bc
{
    APP_FX_NOFUSE
    const float P = P_, offR = (P * ph_) * 0.5f, k = static_cast<float>(slope_);
    const bool pos = ! (k < 0.0f);
    float c = c_;
    for (int i = 0; i < n; ++i)
    {
        c = c + 1.0f;
        if (c >= P)
            c = c - P;
        float cr = c + offR;
        if (cr >= P)
            cr = cr - P;
        if (pos)
        {
            l[i] = c * k - 1.0f;
            r[i] = cr * k - 1.0f;
        }
        else
        {
            l[i] = 1.0f + c * k;
            r[i] = 1.0f + cr * k;
        }
    }
    const double ck = static_cast<double>(c) * static_cast<double>(k);
    d40_ = pos ? ck : -ck;
    c_ = c;
}

void ModOscillator::runPulse(float* l, float* r, int n) noexcept // 0x101fa0 / 0x102430
{
    APP_FX_NOFUSE
    const float P = P_, offR = P * ph_, k = static_cast<float>(slope_), thr = static_cast<float>(d28_) * P;
    const bool pos = ! (k < 0.0f);
    float c = c_;
    for (int i = 0; i < n; ++i)
    {
        c = c + 1.0f;
        if (c >= P)
            c = c - P;
        float cr = c + offR;
        if (pos)
            l[i] = ! (c > thr) ? 1.0f : -1.0f;
        else
            l[i] = c < thr ? -1.0f : 1.0f;
        if (cr >= P)
            cr = cr - P;
        r[i] = ! (cr > thr) ? 1.0f : -1.0f;
    }
    const double ck = static_cast<double>(c) * static_cast<double>(k);
    d40_ = pos ? ck : -ck;
    c_ = c;
}

void ModOscillator::runRandom(float* l, float* r, int n) noexcept // 0x102058
{
    APP_FX_NOFUSE
    const float P = P_, ph = ph_;
    float cL = c_;
    float cR = cL + ph * P;
    if (cR >= P)
        cR = cR - P;
    const float k = static_cast<float>(slope_);
    float vL = static_cast<float>(d48_), vR = ph2_;
    if (n > 0)
    {
        if (! (ph >= 0.5f) && ph == ph) // R leads (φ < 0.5)
        {
            float r8 = vR;
            for (int i = 0; i < n; ++i)
            {
                cR = cR + 1.0f;
                if (! (P > cR))
                {
                    r8 = vR;
                    for (;;)
                    {
                        cR = cR - P;
                        vR = fetch();
                        if (P > cR)
                            break;
                        r8 = vR;
                    }
                }
                cL = cL + 1.0f;
                r[i] = vR;
                if (! (P > cL))
                {
                    do
                        cL = cL - P;
                    while (! (P > cL));
                    vL = r8;
                }
                l[i] = vL;
            }
        }
        else // L leads
        {
            float sl = vL;
            for (int i = 0; i < n; ++i)
            {
                cL = cL + 1.0f;
                if (! (P > cL))
                {
                    sl = vL;
                    for (;;)
                    {
                        cL = cL - P;
                        vL = fetch();
                        if (P > cL)
                            break;
                        sl = vL;
                    }
                }
                cR = cR + 1.0f;
                l[i] = vL;
                if (! (P > cR))
                {
                    do
                        cR = cR - P;
                    while (! (P > cR));
                    vR = sl;
                }
                r[i] = vR;
            }
        }
    }
    ph2_ = vR;
    c_ = cL;
    d40_ = static_cast<double>(cL) * static_cast<double>(k);
    d48_ = static_cast<double>(vL);
}

void ModOscillator::advance(std::int64_t frames) noexcept
{
    APP_FX_NOFUSE
    if (frames <= 0 || ! valid() || hold_ || wave_ == kRandom || freq_ == 0.0f || ! (P_ > 0.0f))
        return;
    // The sine's smoother has a closed form; the other waves (smoothing off in every effect that uses them) run their
    // last kSettleFrames for real when smoothing is on.
    const bool settle = wave_ != kSine && ! smoothOff_;
    const std::int64_t jump = settle ? (frames > kSettleFrames ? frames - kSettleFrames : 0) : frames;
    if (jump > 0)
    {
        const double n = static_cast<double>(jump);
        // The counter wraps at P (it times every waveform but the sine, which runs on its own recursion).
        const double c = std::fmod(static_cast<double>(c_) + n, static_cast<double>(P_));
        c_ = static_cast<float>(c);
        if (! (c_ < P_))
            c_ = 0.0f;
        if (wave_ == kSine)
        {
            // y1 = cos θ / sin w, y2 = cos(θ − w) / sin w (resetPhase), θ the phase of the last sample: θ from the
            // recursion, moved on by n·w.
            const double s = d38_, cw = d28_, w = slope_, y1 = d40_, y2 = d48_;
            const double start = std::atan2(y2 - y1 * cw, y1 * s);
            const double th = start + std::fmod(w * n, kTwoPi);
            d40_ = std::cos(th) / s;
            d48_ = std::cos(th - w) / s;
            rsCnt_ = 0;
            if (! smoothOff_)
            {
                // The one-pole's steady state for a cosine of frequency w: H = a / (1 − b·e^(−jw)), y = Re(H·e^(jθ)).
                const double a = static_cast<double>(a_), b = static_cast<double>(b_);
                const double re = 1.0 - b * std::cos(w), im = b * std::sin(w), den = re * re + im * im;
                const double hRe = a * re / den, hIm = -a * im / den;
                const double phiR = std::atan2(static_cast<double>(ph2_), static_cast<double>(ph_));
                const auto steady = [&](double t) {
                    return static_cast<double>(off_) +
                           static_cast<double>(amp_) * (hRe * std::cos(t) - hIm * std::sin(t));
                };
                // PLAY resets phase while the smoother still holds its old value. After n samples
                // the difference from steady state has decayed by b^n, even for a one-block rest.
                const double decay = std::pow(b, n);
                const double oldL = static_cast<double>(sm_[0]), oldR = static_cast<double>(sm_[1]);
                sm_[0] = static_cast<float>(steady(th) + decay * (oldL - steady(start)));
                sm_[1] = static_cast<float>(steady(th + phiR) + decay * (oldR - steady(start + phiR)));
            }
        }
        else
        {
            const double ck = static_cast<double>(c_) * slope_;
            d40_ = slope_ < 0.0 ? -ck : ck;
            if (settle) // the smoother starts at the jumped-to value; the run below brings its lag back
            {
                float lc, rc;
                holdValues(lc, rc);
                sm_[0] = off_ + amp_ * lc;
                sm_[1] = off_ + amp_ * rc;
            }
        }
    }
    float scratchL[64], scratchR[64];
    for (std::int64_t left = frames - jump; left > 0; left -= 64)
        process(scratchL, scratchR, static_cast<int>(left < 64 ? left : 64));
}

void ModOscillator::countFrames(int n) noexcept
{
    rsCnt_ += static_cast<std::uint32_t>(n);
    if (rsCnt_ > rsPer_)
        resync();
}

void ModOscillator::DelayGlide::Pair::set(float a, float b, int frames) noexcept
{
    if (remaining < 0 || frames <= 0)
    {
        x = targetX = a;
        y = targetY = b;
        remaining = 0;
    }
    else if (a != targetX || b != targetY)
    {
        targetX = a;
        targetY = b;
        remaining = frames;
    }
}

void ModOscillator::processDelay(float* l, float* r, int n, DelayGlide& glide) noexcept
{
    APP_FX_NOFUSE
    // The 50 Hz pole alone can move a tap several samples in one frame. Spread even a full
    // 10 ms depth change over 32 ms. A phase edit must never restart the left tap's glide.
    const int frames = wave_ == kSine && ! hold_ && ! smoothOff_ ? static_cast<int>(fsf_ * 0.032f) : 0;
    auto& d = glide.depth;
    auto& p = glide.phase;
    d.set(amp_, off_, frames);
    p.set(ph_, ph2_, frames);
    if (d.remaining == 0 && p.remaining == 0)
    {
        process(l, r, n);
        return;
    }

    // Generate the sine and its quadrature once. Interpolating between phase vectors keeps
    // the right tap inside the delay range even on a 180 degree edit.
    runSine<true>(l, r, n);
    countFrames(n);
    const float di = d.remaining > 0 ? 1.0f / static_cast<float>(d.remaining) : 0.0f;
    const float pi = p.remaining > 0 ? 1.0f / static_cast<float>(p.remaining) : 0.0f;
    const float da = (amp_ - d.x) * di, dOff = (off_ - d.y) * di;
    const float dc = (ph_ - p.x) * pi, ds = (ph2_ - p.y) * pi;
    float y0 = sm_[0], y1 = sm_[1];
    for (int i = 0; i < n; ++i)
    {
        const float x = p.x * l[i] - r[i] * p.y;
        y0 = a_ * (d.y + d.x * l[i]) + b_ * y0;
        y1 = a_ * (d.y + d.x * x) + b_ * y1;
        l[i] = y0;
        r[i] = y1;
        if (d.remaining > 0)
        {
            --d.remaining;
            d.x = d.remaining ? d.x + da : amp_;
            d.y = d.remaining ? d.y + dOff : off_;
        }
        if (p.remaining > 0)
        {
            --p.remaining;
            p.x = p.remaining ? p.x + dc : ph_;
            p.y = p.remaining ? p.y + ds : ph2_;
        }
    }
    sm_[0] = y0;
    sm_[1] = y1;
}

void ModOscillator::process(float* l, float* r, int n) noexcept // 0x101bdc
{
    APP_FX_NOFUSE
    if (n <= 0)
        return;
    if (! valid())
    {
        for (int i = 0; i < n; ++i) // FX-1308 (our choice): silent at the offset (the reference leaves the buffers)
            l[i] = r[i] = off_;
        return;
    }
    if (hold_)
    {
        float lc, rc;
        holdValues(lc, rc);
        for (int i = 0; i < n; ++i)
        {
            l[i] = lc;
            r[i] = rc;
        }
    }
    else
    {
        switch (wave_)
        {
        case kSine:
            runSine<false>(l, r, n);
            break;
        case kTriangle:
            runTriangle(l, r, n);
            break;
        case kSaw:
            runSaw(l, r, n);
            break;
        case kRandom:
            runRandom(l, r, n);
            break;
        default:
            runPulse(l, r, n);
            break;
        }
        countFrames(n);
    }
    const float amp = amp_, off = off_;
    if (! smoothOff_) // out = off + amp·x, then the smoother: one pass, the L and R chains interleaved
    {
        using base::simd::F32x2;
        const auto offset = F32x2::splat(off);
        F32x2 y = F32x2::load(sm_);
        base::simd::processStereoPairs(l, r, n, [&](F32x2 x) noexcept {
            y = (offset + x * amp) * a_ + y * b_;
            return y;
        });
        y.store(sm_);
    }
    else
    {
        using base::simd::F32x4;
        const auto offset = F32x4::splat(off);
        const int vectorEnd = n & ~3;
        for (int i = 0; i < vectorEnd; i += 4)
        {
            (offset + F32x4::load(l + i) * amp).store(l + i);
            (offset + F32x4::load(r + i) * amp).store(r + i);
        }
        for (int i = vectorEnd; i < n; ++i)
        {
            l[i] = off + amp * l[i];
            r[i] = off + amp * r[i];
        }
        sm_[0] = sm_[1] = 0.0f;
    }
}
} // namespace fx
