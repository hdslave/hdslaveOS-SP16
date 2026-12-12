// The reference profile follows the MIT model tools/fx/ducker.py (research pinned commit 8901c97).
// Its F(x) rounds to float32. The curve pow and target sum are calculated in double. See Ducker.h.
#include "base/Limits.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/effects/Ducker.h"

#include "base/simd/F32x4.h"
#include "dsp/kernels/ducker_tables.h"
#include "dsp/kernels/dynamics_math.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace fx::effects
{
namespace
{
const dsp::ducker::SyncTables kTables{}; // FX-1210, built before main()

constexpr double kEpsD = 1.1920928955078125e-07; // 2^-23 (double literal: the curve |c − 1| test)
constexpr float kEpsF = 1.1920929e-07f;          // 2^-23 (float literal: the retrigger DEPTH test)
constexpr float kQuarter = 0.25f, k60 = 60.0f, k127 = 127.0f, kMilli = 0.001f, k8 = 8.0f;
constexpr float kStepF = static_cast<float>(Ducker::kStep);

int truncS32(float x) noexcept // vcvt.s32.f32 (saturating, NaN → 0)
{
    if (! (x == x))
        return 0;
    if (x >= 2147483647.0f)
        return 2147483647;
    if (x <= -2147483648.0f)
        return -2147483647 - 1;
    return static_cast<int>(x);
}
int rintEven(float x) noexcept
{
    return static_cast<int>(std::nearbyint(static_cast<double>(x)));
}
// The curve base c = F(pow(100, F(F(2v) − 1))) (the model: correctly rounded double pow, rounded to float).
float curveOf(float v) noexcept
{
    const float e = (v + v) - 1.0f;
    return dsp::dynamics::powF(100.0f, e);
}
bool curved(float c) noexcept
{
    const double dc = static_cast<double>(c);
    return (dc - 1.0 > kEpsD) || (1.0 - dc > kEpsD);
}
// Keep the original double computation up to the final float rounding.
// Near unity, dividing by c - 1 amplifies even a tiny power error. Bound
// it after the division and use libm if it could change the target.
template <bool Attack>
float curveTarget(float c, float phase, double floor, double amount) noexcept
{
    const double denominator = static_cast<double>(c - 1.0f);
    const auto target = [&](double power) noexcept {
        const double y = (power - 1.0) / denominator;
        return floor + (Attack ? 1.0 - y : y) * amount;
    };
    if (c >= 0.009f && c <= 101.0f && phase >= 0.0f && phase <= 1.0f)
    {
        if (phase == 1.0f)
            return static_cast<float>(target(static_cast<double>(c)));
        const double power = dsp::dynamics::exp2Normal(dsp::dynamics::log2Normal(c) * static_cast<double>(phase));
        const double value = target(power);
        // The reduced exponential and log contribute < 1e-13 relative
        // error over this range. Include headroom for the final arithmetic.
        const double error = 2e-13 * (1.0 + power * std::abs(amount / denominator));
        const float lo = static_cast<float>(value - error);
        if (lo == static_cast<float>(value + error))
            return lo;
    }
    return static_cast<float>(target(std::pow(static_cast<double>(c), static_cast<double>(phase))));
}

// Default maths for the model's fdlibm log10f port (retrigger only).
float log10F(float x) noexcept
{
    return static_cast<float>(std::log10(static_cast<double>(x)));
}
} // namespace

bool Ducker::Lin::changed() noexcept
{
    const float d = last - cur;
    if (d <= FLT_MIN && -FLT_MIN <= d)
        return false;
    last = cur;
    return true;
}

void Ducker::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    clear();
}

void Ducker::clear() noexcept // ducker.py constructor state (+ Sixteen's dirty lengths, see Ducker.h)
{
    for (int k = 0; k < 4; ++k)
        p_[k] = {0.5f, 0.5f};
    p_[4] = p_[5] = {0.0f, 0.0f};
    bpmP_ = {120.0f, 120.0f};
    syncLast_ = syncCur_ = trigLast_ = trigCur_ = 0;
    offsetCur_ = 0;
    attack_ = release_ = 0.5f;
    ca_ = cr_ = 1.0f;
    depth_ = 0.0f;
    bpm_ = 120.0f;
    sync_ = trig_ = offset_ = 0;
    paramsPending_ = dirty_ = true;
    g_ = 1.0f;
    startReduction01_ = 0.0f;
    incA_ = incR_ = 0.0f;
    cnt_ = 0;
    aDone_ = rDone_ = false;
    x_ = 0.0f;
    pinc_ = pdec_ = 1.0f;
    na_ = 44;
    i_ = 0;
    state_ = 0;
}

void Ducker::reset() noexcept // slot 27: run the parameter update only (FX-1261)
{
    update();
}

void Ducker::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
    {
        p_[index].cur = value01;
        paramsPending_ = true;
    }
}

void Ducker::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptSync:
        syncCur_ = value != 0 ? 1 : 0; // ToggleParameter
        break;
    case kOptSource:
        source_ = value < 0 ? 0 : (value > base::kTracks - 1 ? base::kTracks - 1 : value); // FX-1282: clamped
        break;
    case kOptFollowMidi:
        followMidi_ = value != 0;
        break;
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

float Ducker::telemetry(int which) const noexcept
{
    switch (which)
    {
    case kTelEnvelope:
        return 1.0f - g_;
    case kTelGain:
        return g_;
    default:
        return 0.0f;
    }
}

void Ducker::update() noexcept // 0xf6630
{
    APP_FX_NOFUSE
    // TRIGGER: the reference toggle acts on an off → on edge (FX-1280); Sixteen fires on every block's trigger.
    bool fire = false;
    if (edgeTrigger_)
    {
        if (trigCur_ != trigLast_)
        {
            trigLast_ = trigCur_;
            fire = trigCur_ != 0;
        }
    }
    else
        fire = trigCur_ != 0;
    if (fire && ! legacyRetrigger_)
    {
        // Keep the current segment intact until the hit within this block.
        offset_ = std::clamp(offsetCur_, 0, base::kBlockFrames - 1);
        trig_ = 1;
        trigCur_ = 0;
    }
    else if (fire)
    {
        startReduction01_ = 0.0f;
        if (state_ == 0 || state_ == 2)
        {
            cnt_ = 0;
            offset_ = offsetCur_;
            trig_ = 1;
        }
        i_ = 0;
        trigCur_ = 0; // written back to off (current value only)
    }
    if (! edgeTrigger_)
        trigCur_ = 0; // Sixteen: one block's trigger fires once (a reset() in between does not fire it again)
    // The trigger must always run. Revisit the knobs only after a post or
    // a clock change, leaving the segment and its sample offset untouched.
    if (! paramsPending_ && bpmP_.cur == bpmP_.last && syncCur_ == syncLast_)
        return;
    paramsPending_ = false;
    if (p_[1].changed())
        ca_ = curveOf(p_[1].cur);
    if (p_[3].changed())
        cr_ = curveOf(p_[3].cur);
    if (p_[5].changed())
        depth_ = p_[5].cur;
    if (bpmP_.changed())
    {
        bpm_ = bpmP_.cur;
        dirty_ = true;
    }
    if (syncCur_ != syncLast_)
    {
        syncLast_ = syncCur_;
        sync_ = syncCur_;
        dirty_ = true;
    }
    if (p_[0].changed())
    {
        attack_ = p_[0].cur;
        dirty_ = true;
    }
    if (p_[2].changed())
    {
        release_ = p_[2].cur;
        dirty_ = true;
    }
    if (! dirty_)
        return;
    const float fs = static_cast<float>(fs_);
    float A, Rl;
    if (sync_ != 0)
    {
        const float q = ((fs * kQuarter) * k60) / bpm_;
        int ia = rintEven(attack_ * k127), ir = rintEven(release_ * k127);
        ia = ia < 0 ? 0 : (ia > 127 ? 127 : ia);
        ir = ir < 0 ? 0 : (ir > 127 ? 127 : ir);
        A = q * kTables.attack[ia];
        Rl = q * kTables.release[ir];
    }
    else
    {
        A = fs * attack_;
        Rl = (fs * release_) * k8;
    }
    if (A < 1.0f)
    {
        na_ = 1;
        pinc_ = 1.0f;
    }
    else
    {
        na_ = truncS32(A);
        pinc_ = 1.0f / static_cast<float>(na_);
    }
    dirty_ = false;
    float m = fs * kMilli;
    if (m <= Rl)
        m = Rl;
    pdec_ = 1.0f / m;
}

int Ducker::attackSeg(int pos, int n) noexcept // 0xf69e4
{
    APP_FX_NOFUSE
    const float c = ca_, D = depth_, span = D * (1.0f - startReduction01_);
    const int Na = na_;
    float g = g_, x = x_, inc = incA_;
    int cnt = cnt_, i = i_;
    if (n <= 0)
    {
    }
    else if (Na <= i)
    {
        aDone_ = true;
        cnt = 0;
        x = 1.0f;
    }
    else
    {
        const bool curve = curved(c);
        for (;;)
        {
            if (--cnt <= 0)
            {
                x = x + pinc_ * kStepF;
                cnt = std::min(Na - i, kStep);
                x = std::min(x, 1.0f);
                float tgt;
                if (curve)
                    tgt = curveTarget<true>(c, x, static_cast<double>(1.0f - D), static_cast<double>(span));
                else
                    tgt = (1.0f - D) + span * (1.0f - x);
                inc = (tgt - g) / static_cast<float>(cnt);
            }
            // A control point holds its increment for up to eleven samples.
            // Keep the additions sequential and stop at a shortened live attack.
            const int run = std::min(n, std::min(cnt, Na - i));
            cnt -= run - 1;
            n -= run;
            i += run;
            // Keep the clamp on the last segment or after a profile switch.
            // One extra increment covers rounding in this short run.
            if (! clampGain_ || (g >= 0.0f && (inc >= 0.0f || g > -inc * (kStepF + 1.0f))))
            {
                auto emit = [&](int frames) noexcept {
                    for (int j = 0; j < frames; ++j)
                    {
                        g += inc;
                        gbuf_[pos + j] = g;
                    }
                };
                if (run == kStep)
                    emit(kStep);
                else
                    emit(run);
                pos += run;
            }
            else
            {
                for (int j = 0; j < run; ++j)
                {
                    g += inc;
                    if (g < 0.0f)
                        g = 0.0f;
                    gbuf_[pos++] = g;
                }
            }
            if (n == 0)
                break;
            if (i == Na)
            {
                aDone_ = true;
                cnt = 0;
                x = 1.0f;
                break;
            }
        }
    }
    g_ = g;
    x_ = x;
    i_ = i;
    incA_ = inc;
    cnt_ = cnt;
    n_ = n;
    return pos;
}

int Ducker::releaseSeg(int pos, int n) noexcept // 0xf6c6c
{
    APP_FX_NOFUSE
    const float c = cr_, D = depth_, r = pdec_;
    float g = g_, x = x_, inc = incR_;
    int cnt = cnt_;
    const bool curve = curved(c);
    bool done = false;
    if (n > 0)
    {
        x = x - r;
        if (! (x > 0.0f))
            done = true;
        while (! done)
        {
            if (--cnt <= 0)
            {
                // Only the last control point needs an exact remaining frame count.
                // Leave a full frame of headroom for rounding near the boundary.
                cnt = x > r * (kStepF + 1.0f) ? kStep : std::clamp(truncS32(x / r), 1, kStep);
                float y = (1.0f - x) + r * kStepF;
                if (y > 1.0f)
                    y = 1.0f;
                if (curve)
                {
                    const float tgt = curveTarget<false>(c, y, static_cast<double>(1.0f - D), static_cast<double>(D));
                    inc = (tgt - g) / static_cast<float>(cnt);
                }
                else
                    inc = (((1.0f - D) + y * D) - g) / static_cast<float>(cnt);
            }
            // Away from the release endpoint, advance a whole control
            // segment. Keep both accumulators in the original sample order.
            const int run = std::min(n, cnt);
            if (run == kStep && x > r * (kStepF + 1.0f) && g >= 0.0f && inc >= 0.0f)
            {
                // A complete control interval always ends with the next target due.
                cnt = 1;
                n -= kStep;
                g += inc;
                gbuf_[pos] = g;
                for (int j = 1; j < kStep; ++j)
                {
                    x -= r;
                    g += inc;
                    gbuf_[pos + j] = g;
                }
                pos += kStep;
            }
            else if (run > 1 && x > r * kStepF && g >= 0.0f && inc >= 0.0f)
            {
                cnt -= run - 1;
                n -= run;
                g += inc;
                gbuf_[pos++] = g;
#if defined(__GNUC__) && ! defined(__clang__)
#pragma GCC unroll 4
#endif
                for (int j = 1; j < run; ++j)
                {
                    x -= r;
                    g += inc;
                    gbuf_[pos++] = g;
                }
            }
            else
            {
                g += inc;
                if (clampGain_ && g < 0.0f)
                    g = 0.0f;
                gbuf_[pos++] = g;
                --n;
            }
            if (n <= 0)
                break;
            x = x - r;
            if (! (x > 0.0f))
                done = true;
        }
    }
    if (done)
    {
        rDone_ = true;
        x = 0.0f;
        g = 1.0f;
    }
    g_ = g;
    x_ = x;
    incR_ = inc;
    cnt_ = cnt;
    n_ = n;
    return pos;
}

void Ducker::retriggerPhase() noexcept // the release → attack re-entry (FX-1224)
{
    APP_FX_NOFUSE
    const float D = depth_;
    trig_ = 0;
    if (! (D > kEpsF))
        return;
    const float c = ca_;
    if (curved(c))
    {
        const float s17 = (g_ + (D + c * (1.0f - g_))) - 1.0f;
        if (s17 <= 0.0f)
            x_ = 0.0f;
        else
        {
            const float lc = log10F(c);
            x_ = log10F(s17 / D) / lc;
        }
    }
    else
        x_ = (1.0f - g_) / D;
}

void Ducker::traceRange(int pos, int n) noexcept
{
    while (n > 0)
    {
        if (state_ == 1)
        {
            pos = attackSeg(pos, n);
            n = n_;
            if (aDone_)
            {
                aDone_ = false;
                state_ = 2;
            }
        }
        else if (state_ == 2)
        {
            if (trig_ == 0)
            {
                pos = releaseSeg(pos, n);
                n = n_;
                if (rDone_)
                {
                    state_ = 0;
                    rDone_ = false;
                }
            }
            else
            {
                retriggerPhase();
                state_ = 1;
            }
        }
        else
        {
            if (trig_ == 0)
                break;
            const int off = offset_;
            if (off > 0)
            {
                if (off > n)
                    break;
                std::fill_n(gbuf_ + pos, off, 1.0f);
                pos += off;
                n -= off;
                offset_ = 0;
            }
            trig_ = 0;
            state_ = 1;
        }
    }
    // Leave active segments untouched. Only the idle tail needs unity gain.
    if (n > 0)
        std::fill_n(gbuf_ + pos, n, 1.0f);
}

template <bool Vec> void Ducker::run(float* left, float* right, float bpm, bool trigger, int offset) noexcept
{
    bpmP_.cur = bpm;           // set_param(7, bpm)
    trigCur_ = trigger ? 1 : 0; // set_param(8, flag)
    offsetCur_ = offset;       // set_param(9, offset)
    update();
    if (state_ == 0 && trig_ == 0)
        return; // FX-1260: an idle Ducker passes its input unchanged
    int pos = 0;
    if (trig_ != 0 && ! legacyRetrigger_)
    {
        trig_ = 0;
        pos = offset_;
        traceRange(0, pos);
        // Starting partway through the curve but counting a full attack pins gain at the floor
        // early. Sweep only the remaining distance, starting at the last pre-hit sample.
        // Store a fraction so a live DEPTH change scales the whole attack, including its starting level.
        startReduction01_ = depth_ > kEpsF ? std::clamp((1.0f - g_) / depth_, 0.0f, 1.0f) : 0.0f;
        x_ = 0.0f;
        cnt_ = i_ = 0;
        state_ = 1;
    }
    traceRange(pos, base::kBlockFrames - pos);
    if constexpr (Vec)
    {
        using base::simd::F32x4;
        static_assert(base::kBlockFrames % 4 == 0);
        for (int i = 0; i < base::kBlockFrames; i += 4)
        {
            const auto gain = F32x4::load(gbuf_ + i);
            (F32x4::load(left + i) * gain).store(left + i);
            (F32x4::load(right + i) * gain).store(right + i);
        }
    }
    else
    {
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            left[i] *= gbuf_[i];
            right[i] *= gbuf_[i];
        }
    }
}

void Ducker::processScalar(float* left, float* right, float bpm, bool trigger, int offset) noexcept
{
    run<false>(left, right, bpm, trigger, offset);
}

void Ducker::processVector(float* left, float* right, float bpm, bool trigger, int offset) noexcept
{
    run<true>(left, right, bpm, trigger, offset);
}


void Ducker::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    // The host rule (F201): this block's trigger slot of the Source track (FX-1242/1243); MIDI sources never duck
    // unless FX-1263 is on (FX-1241). BPM as fed by the processor (clamped, FX-049).
    const int s = source_;
    const bool trigger = triggeredBy(ctx);
    int offset = trigger ? ctx.triggerOffset[static_cast<std::size_t>(s)] : 0;
    offset = offset < 0 ? 0 : (offset > base::kBlockFrames - 1 ? base::kBlockFrames - 1 : offset);
    const float bpm = static_cast<float>(ctx.bpm);
    run<true>(left, right, bpm, trigger, offset);
}
} // namespace fx::effects

// Registration: inserts and both buses, shell gate 0, no wet high-pass, dry 0 / wet 1 (FX-1260).
const fx::EffectDescriptor fx::effects::kDuckerEffect{
    .id = "ducker",
    .name = "DUCKER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.ducker.attack", "fx.ducker.attackCurve", "fx.ducker.release", "fx.ducker.releaseCurve", "",
               "fx.ducker.depth"},
    .options = fx::effects::kDuckerOptions,
    .visual = "duckEnvelope",
    .shell = {},
    .create = &fx::make<fx::effects::Ducker>,
    .busTriggers = true};
