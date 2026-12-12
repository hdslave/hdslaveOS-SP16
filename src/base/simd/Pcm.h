// Integer PCM conversion steps for the codec (platform/imx6/io/CodecMap) and the packed sample readers
// (dsp/SampleBuffer), one source per architecture (NEON on ARM, SSE2 on x86-64, plain lanes elsewhere or with
// APP_SIMD_SCALAR). Each step gives the bits of the per-sample scalar form (platform::shared::toS16 / toS24 / fromS24
// with a gain, dsp::toFloat): tests/unit/platform_imx6/test_codec_simd.cpp and tests/unit/dsp/test_sample_buffer.cpp
// compare them, and scripts/armel-check.sh runs those on the unit's ABI (NEON).
//
//   quantize            round(clamp(x·gain, ±1)·fullScale) half away from zero: the same operations in the same order
//                       as the scalar form (no fused step: -ffp-contract=off). On ARMv7 NEON a subnormal flushes to
//                       zero, which changes nothing: such values quantize to 0 either way
//   storeInterleaved    a0 b0 a1 b1 a2 b2 a3 b3 (vst2q)
//   loadDeinterleaved   the inverse (vld2q)
//   signExtend24        bit 23 copied into the top byte (S24_LE's padding is never trusted)
//   storeS32Transposed  four channels of four 32-bit samples → four frames, high 16-bit half first
//   readS16, readS24LE  convert to normalized floats and return the number of samples consumed
#pragma once

#include "base/simd/F32x4.h" // the backend selection (APP_SIMD_NEON / APP_SIMD_SSE2 / APP_SIMD_PLAIN)

#include <cstddef>
#include <cstdint>

namespace base::simd
{
APP_ALWAYS_INLINE I32x4 quantize(F32x4 x, F32x4 gain, F32x4 fullScale) noexcept
{
    const F32x4 s = clamp(x * gain, F32x4::splat(-1.0f), F32x4::splat(1.0f)) * fullScale;
    return truncToInt(s + select(greaterEqual(s, F32x4::zero()), F32x4::splat(0.5f), F32x4::splat(-0.5f)));
}

// Round an in-range PCM word to nearest even without a per-sample libm call.
// NEON also saturates out-of-range results and converts NaN to zero.
APP_ALWAYS_INLINE I32x4 roundEvenToInt(F32x4 scaled) noexcept
{
#if APP_SIMD_NEON && defined(__aarch64__)
    return {vcvtnq_s32_f32(scaled.v)};
#elif APP_SIMD_NEON
    // The 2^23 bias rounds a binary32 magnitude to an integer. Larger magnitudes already have no fractional bits.
    const auto bias = F32x4::splat(0x1p23f);
    const auto magnitude = abs(scaled);
    const auto rounding = (magnitude + bias) - bias;
    const auto rounded = select(lessThan(magnitude, bias), rounding, magnitude);
    const auto sign = vdupq_n_u32(0x80000000u);
    return {vcvtq_s32_f32(vbslq_f32(sign, scaled.v, rounded.v))};
#else
    const auto whole = truncToInt(scaled);
    const auto wholeFloat = toFloat(whole);
    const auto half = truncToInt(wholeFloat * F32x4::splat(0.5f));
    const auto even = equal(whole - half - half, I32x4::splat(0));
    const auto fraction = abs(scaled - wholeFloat);
    const auto halfway = F32x4::splat(0.5f);
    const auto keep = lessThan(fraction, halfway) | (lessEqual(fraction, halfway) & even);
    const auto step = select(lessThan(scaled, F32x4::zero()), I32x4::splat(-1), I32x4::splat(1));
    return whole + select(keep, I32x4::splat(0), step);
#endif
}

// An explicit slot assignment can override a DAC word's low half with another sample's high half.
APP_ALWAYS_INLINE I32x4 replaceLowHalf(I32x4 word, I32x4 sample) noexcept
{
#if APP_SIMD_NEON
    return {vsriq_n_s32(word.v, sample.v, 16)};
#elif APP_SIMD_SSE2
    return {_mm_or_si128(_mm_and_si128(word.v, _mm_set1_epi32(-65536)), _mm_srli_epi32(sample.v, 16))};
#else
    for (int k = 0; k < 4; ++k)
    {
        const auto high = static_cast<std::uint32_t>(word.v[k]) & 0xFFFF0000u;
        const auto low = static_cast<std::uint32_t>(sample.v[k]) >> 16;
        word.v[k] = static_cast<std::int32_t>(high | low);
    }
    return word;
#endif
}

APP_ALWAYS_INLINE void storeInterleaved(int* p, I32x4 a, I32x4 b) noexcept
{
#if APP_SIMD_NEON
    int32x4x2_t pair;
    pair.val[0] = a.v;
    pair.val[1] = b.v;
    vst2q_s32(p, pair);
#elif APP_SIMD_SSE2
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p), _mm_unpacklo_epi32(a.v, b.v));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(p + 4), _mm_unpackhi_epi32(a.v, b.v));
#else
    for (int k = 0; k < 4; ++k)
    {
        p[2 * k] = a.v[k];
        p[2 * k + 1] = b.v[k];
    }
#endif
}

APP_ALWAYS_INLINE void loadDeinterleaved(const int* p, I32x4& a, I32x4& b) noexcept
{
#if APP_SIMD_NEON
    const int32x4x2_t pair = vld2q_s32(p);
    a.v = pair.val[0];
    b.v = pair.val[1];
#elif APP_SIMD_SSE2
    // a0 b0 a1 b1 | a2 b2 a3 b3 → a0 a1 b0 b1 | a2 a3 b2 b3 → the low and high halves.
    const __m128i lo = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)), _MM_SHUFFLE(3, 1, 2, 0));
    const __m128i hi =
        _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 4)), _MM_SHUFFLE(3, 1, 2, 0));
    a.v = _mm_unpacklo_epi64(lo, hi);
    b.v = _mm_unpackhi_epi64(lo, hi);
#else
    for (int k = 0; k < 4; ++k)
    {
        a.v[k] = p[2 * k];
        b.v[k] = p[2 * k + 1];
    }
#endif
}

APP_ALWAYS_INLINE I32x4 signExtend24(I32x4 x) noexcept
{
#if APP_SIMD_NEON
    return {vshrq_n_s32(vshlq_n_s32(x.v, 8), 8)};
#elif APP_SIMD_SSE2
    return {_mm_srai_epi32(_mm_slli_epi32(x.v, 8), 8)};
#else
    I32x4 r;
    for (int k = 0; k < 4; ++k)
        r.v[k] = static_cast<int>(static_cast<unsigned>(x.v[k]) << 8) >> 8;
    return r;
#endif
}

// Transpose whole 32-bit lanes first. Each row then needs just one swap of its 16-bit halves.
APP_ALWAYS_INLINE void storeS32Transposed(const I32x4* cols, std::int16_t* dst, std::size_t stride) noexcept
{
#if APP_SIMD_NEON
    const int32x4x2_t ab = vzipq_s32(cols[0].v, cols[1].v);
    const int32x4x2_t cd = vzipq_s32(cols[2].v, cols[3].v);
    const auto store = [](std::int16_t* out, int32x2_t first, int32x2_t second)
    { vst1q_s16(out, vrev32q_s16(vreinterpretq_s16_s32(vcombine_s32(first, second)))); };
    store(dst, vget_low_s32(ab.val[0]), vget_low_s32(cd.val[0]));
    store(dst + stride, vget_high_s32(ab.val[0]), vget_high_s32(cd.val[0]));
    store(dst + 2 * stride, vget_low_s32(ab.val[1]), vget_low_s32(cd.val[1]));
    store(dst + 3 * stride, vget_high_s32(ab.val[1]), vget_high_s32(cd.val[1]));
#else
    int lanes[4][4];
    for (int k = 0; k < 4; ++k)
        cols[k].store(lanes[k]);
    for (int r = 0; r < 4; ++r)
    {
        auto* row = dst + static_cast<std::size_t>(r) * stride;
        for (int k = 0; k < 4; ++k)
        {
            const auto word = lanes[k][r];
            row[2 * k] = static_cast<std::int16_t>(word >> 16);
            row[2 * k + 1] = static_cast<std::int16_t>(word);
        }
    }
#endif
}

#if APP_SIMD_NEON
// For at least eight frames, place the last vector flush with the end of the window.
// It can repeat a few exact conversions. No load or store goes outside the window.
template <typename Convert>
APP_ALWAYS_INLINE int readGroupsOfEight(int count, Convert convert) noexcept
{
    if (count < 8)
        return 0;
    for (int i = 0; i < count - 8; i += 8)
        convert(i);
    convert(count - 8);
    return count;
}
#endif

APP_ALWAYS_INLINE int readS16(const std::int16_t* src, int count, float* dst) noexcept
{
#if APP_SIMD_NEON
    // Fixed-point conversion folds the exact scale of 2^-15 into the conversion.
    if (count >= 8)
        return readGroupsOfEight(count, [&](int at) {
            const auto v = vld1q_s16(src + at);
            vst1q_f32(dst + at, vcvtq_n_f32_s32(vmovl_s16(vget_low_s16(v)), 15));
            vst1q_f32(dst + at + 4, vcvtq_n_f32_s32(vmovl_s16(vget_high_s16(v)), 15));
        });
    if (count >= 4)
    {
        vst1q_f32(dst, vcvtq_n_f32_s32(vmovl_s16(vld1_s16(src)), 15));
        return 4;
    }
    return 0;
#else
    int i = 0;
    for (; i <= count - 4; i += 4)
    {
#if APP_SIMD_SSE2
        const __m128i v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + i));
        const F32x4 samples {_mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(v, v), 16))};
#else
        const auto samples = F32x4::set(src[i], src[i + 1], src[i + 2], src[i + 3]);
#endif
        (samples * F32x4::splat(0x1p-15f)).store(dst + i);
    }
    return i;
#endif
}

APP_ALWAYS_INLINE int readS24LE(const std::uint8_t* src, int count, float* dst) noexcept
{
#if APP_SIMD_NEON
    // Load exactly eight triples. Put each signed value in bits 31..8 as in the scalar reader.
    return readGroupsOfEight(count, [&](int i) {
        const auto bytes = vld3_u8(src + static_cast<std::size_t>(i) * 3);
        const auto hi = vaddw_u8(vshll_n_u8(bytes.val[2], 8), bytes.val[1]);
        const auto lo = vshll_n_u8(bytes.val[0], 8);
        const auto unpack = [](uint16x4_t h, uint16x4_t l) {
            return vcvtq_n_f32_s32(vreinterpretq_s32_u32(vaddw_u16(vshll_n_u16(h, 16), l)), 31);
        };
        vst1q_f32(dst + i, unpack(vget_low_u16(hi), vget_low_u16(lo)));
        vst1q_f32(dst + i + 4, unpack(vget_high_u16(hi), vget_high_u16(lo)));
    });
#else
    (void) src;
    (void) count;
    (void) dst;
    return 0;
#endif
}
} // namespace base::simd
