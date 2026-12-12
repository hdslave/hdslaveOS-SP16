// Four consecutive planar frames in L/R lanes for recursive stereo filters.
// Load both channels before storing either output. Each step sees its predecessor's state.
#pragma once

#include "base/simd/F32x2.h"

namespace base::simd
{
template <class Step>
APP_ALWAYS_INLINE void processStereoPairs(float* l, float* r, int n, Step step) noexcept
{
    int i = 0;
#if APP_SIMD_NEON
    for (; i < (n & ~3); i += 4)
    {
        const auto in = vzipq_f32(vld1q_f32(l + i), vld1q_f32(r + i));
        const auto a = step(F32x2{vget_low_f32(in.val[0])});
        const auto b = step(F32x2{vget_high_f32(in.val[0])});
        const auto c = step(F32x2{vget_low_f32(in.val[1])});
        const auto d = step(F32x2{vget_high_f32(in.val[1])});
        const auto out = vuzpq_f32(join(a, b).v, join(c, d).v);
        vst1q_f32(l + i, out.val[0]);
        vst1q_f32(r + i, out.val[1]);
    }
#endif
    for (; i < n; ++i)
    {
        const auto y = step(F32x2::set(l[i], r[i]));
        l[i] = y.lo();
        r[i] = y.hi();
    }
}
} // namespace base::simd
