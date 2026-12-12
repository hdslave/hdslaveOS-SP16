// Compressor kernels (spec 02-features/effects/compressor.md FX-1120/1123/1125; research
// docs/effects/compressor.md, CC BY 4.0; arithmetic operation for operation as the MIT model tools/fx/compressor.py).
// The per-block scalar work (gain computer, target tracking, the geometric ramp and the slew limiter, which are serial
// recurrences) lives in engine/fx/effects/Compressor.cpp; these are its vectorisable stages, each with a scalar
// reference (`scalar::`) and a four-lane version (`vec::`, base::simd: abs/max/compare/select/mul/add — never fused),
// bit for bit equal on normal (finite) inputs (tests/unit/fx/test_fx_dyn_simd.cpp):
//
//   peakDetect   the peak detector 0xf8b88: level = max over the block of max(|L|, |R|), floored at 1e-8, and the
//                1-based position of its FIRST occurrence (the attack ramp length, FX-1120/1160)
//   applyGain    out = f32(g[i]·in[i]) on both channels (FX-1123 "out = gain·in")
//   crossfade    the look-ahead mix a = f32(f32(d·c) + f32(x·f)) with per-sample c = 1 − f, f (FX-1125), non-fused
//
// Hot helpers are inline (the device ABI is softfp: float arguments travel in core registers).
#pragma once

#include "base/simd/F32x4.h"
#include "dsp/Numerics.h"


namespace dsp::compressor
{
constexpr float kLevelFloor = 1e-8f; // 0x322bcc77 (FX-1120)

namespace scalar
{
// Returns the level; pos = 1-based in-block position of the first maximum (1 when n <= 0).
inline float peakDetect(const float* l, const float* r, int n, int& pos) noexcept
{
    float peak = 0.0f;
    pos = 1;
    for (int i = 0; i < n; ++i)
    {
        float a = l[i], b = r[i];
        if (a <= 0.0f)
            a = -a;
        if (b <= 0.0f)
            b = -b;
        if (a <= b)
            a = b;
        if (a < kLevelFloor)
            a = kLevelFloor;
        if (peak < a)
        {
            pos = i + 1;
            peak = a;
        }
    }
    return peak;
}

inline void applyGain(const float* g, const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        outL[i] = g[i] * inL[i];
        outR[i] = inR[i] * g[i];
    }
}

// a[i] = f32(f32(d[i]·c[i]) + f32(x[i]·f[i])), in place on a (a may alias d).
inline void crossfade(float* a, const float* d, const float* x, const float* c, const float* f, int n) noexcept
{
    APP_FX_NOFUSE
    for (int i = 0; i < n; ++i)
    {
        const float p = d[i] * c[i];
        const float q = x[i] * f[i];
        a[i] = p + q;
    }
}
} // namespace scalar

namespace vec
{
// End of the 4-wide part: the loops run [0, nv) in quads and [nv, n) one by one, two loops with their own induction
// variables and fixed bounds (one index carried from the quad loop into the tail made GCC at -O3 derive an unbounded
// tail trip count once inlined with n = 64: -Waggressive-loop-optimizations). n <= 0 runs neither loop.
constexpr int vectorEnd(int n) noexcept
{
    return n > 0 ? n - n % 4 : 0;
}

inline float peakDetect(const float* l, const float* r, int n, int& pos, float& inL, float& inR) noexcept
{
    // Per lane: the largest value and the index of its first occurrence (strictly greater replaces), then across lanes
    // the largest value with the smallest index — the scalar loop's result for finite input.
    using base::simd::F32x4;
    using base::simd::I32x4;
    const int nv = vectorEnd(n);
    const F32x4 floor = F32x4::splat(kLevelFloor);
    F32x4 best = F32x4::zero(), peakL = best, peakR = best;
    I32x4 idx = I32x4::set(0, 1, 2, 3);
    I32x4 bestIdx = idx;
    const I32x4 four = I32x4::splat(4);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 a = abs(F32x4::load(l + i));
        const F32x4 b = abs(F32x4::load(r + i));
        peakL = max(peakL, a);
        peakR = max(peakR, b);
        const F32x4 m = max(max(a, b), floor);
        // Both magnitudes are nonnegative. Integer comparison avoids four scalar tests on ARMv7.
        const auto gt = greaterThan(bitsOf(m), bitsOf(best));
        best = select(gt, m, best);
        bestIdx = select(gt, idx, bestIdx);
        idx = idx + four;
    }
    inL = horizontalMax(peakL);
    inR = horizontalMax(peakR);
    float bv[4];
    int bi[4];
    best.store(bv);
    bestIdx.store(bi);
    float peak = 0.0f;
    int at = -1;
    if (nv > 0)
        for (int k = 0; k < 4; ++k)
            if (bv[k] > peak || (bv[k] == peak && at >= 0 && bi[k] < at))
            {
                peak = bv[k];
                at = bi[k];
            }
    pos = at >= 0 ? at + 1 : 1;
    for (int i = nv; i < n; ++i) // tail (n % 4 != 0): later samples win only when strictly greater
    {
        float a = absf(l[i]), b = absf(r[i]);
        inL = a > inL ? a : inL;
        inR = b > inR ? b : inR;
        if (a <= b)
            a = b;
        if (a < kLevelFloor)
            a = kLevelFloor;
        if (peak < a)
        {
            pos = i + 1;
            peak = a;
        }
    }
    return peak;
}

inline float peakDetect(const float* l, const float* r, int n, int& pos) noexcept
{
    float inL, inR;
    return peakDetect(l, r, n, pos, inL, inR);
}

inline void applyGain(const float* g, const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
{
    using base::simd::F32x4;
    const int nv = vectorEnd(n);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 gv = F32x4::load(g + i);
        (gv * F32x4::load(inL + i)).store(outL + i);
        (F32x4::load(inR + i) * gv).store(outR + i);
    }
    for (int i = nv; i < n; ++i)
    {
        outL[i] = g[i] * inL[i];
        outR[i] = inR[i] * g[i];
    }
}

inline void crossfade(float* a, const float* d, const float* x, const float* c, const float* f, int n) noexcept
{
    APP_FX_NOFUSE
    using base::simd::F32x4;
    const int nv = vectorEnd(n);
    for (int i = 0; i < nv; i += 4)
    {
        const F32x4 p = F32x4::load(d + i) * F32x4::load(c + i);
        const F32x4 q = F32x4::load(x + i) * F32x4::load(f + i);
        (p + q).store(a + i);
    }
    for (int i = nv; i < n; ++i)
    {
        const float p = d[i] * c[i];
        const float q = x[i] * f[i];
        a[i] = p + q;
    }
}
} // namespace vec
} // namespace dsp::compressor
