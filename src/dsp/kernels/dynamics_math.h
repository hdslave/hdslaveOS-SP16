// Double intermediates for compressor and ducker control points.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace dsp::dynamics
{
// Positive normal float. Fold the mantissa into [1/sqrt(2), sqrt(2)].
// Then |s| < 0.172, and the terms after s^17 in 2 atanh(s) sum to < 4e-16.
// Keep the result in double until the final float rounding point.
inline double log2Normal(float x) noexcept
{
    const auto bits = std::bit_cast<std::uint32_t>(x);
    int exponent = static_cast<int>(bits >> 23) - 127;
    double m = static_cast<double>(std::bit_cast<float>((bits & 0x007fffffu) | 0x3f800000u));
    if (m > std::numbers::sqrt2)
    {
        m *= 0.5;
        ++exponent;
    }
    const double s = (m - 1.0) / (m + 1.0);
    const double t = s * s;
    double f = 1.0 / 17.0;
    for (int i = 15; i > 0; i -= 2)
        f = 1.0 / static_cast<double>(i) + t * f;
    return exponent + (2.0 * std::numbers::log2e * s) * f;
}

// For exponents in [-300, 798] reduce to |t| <= ln(2)/2. The
// degree-11 exponential remainder here is below 1e-14.
inline double exp2Normal(double exponent) noexcept
{
    const int power = static_cast<int>(exponent + (exponent < 0.0 ? -0.5 : 0.5));
    const double t = (exponent - power) * std::numbers::ln2;
    constexpr double invFact[] = {1.0, 1.0, 1.0 / 2, 1.0 / 6, 1.0 / 24, 1.0 / 120,
                                 1.0 / 720, 1.0 / 5040, 1.0 / 40320, 1.0 / 362880,
                                 1.0 / 3628800, 1.0 / 39916800};
    double v = invFact[11];
    for (int i = 10; i >= 0; --i)
        v = invFact[i] + t * v;
    // The supported exponent range keeps this a normal double.
    const double scale = std::bit_cast<double>(static_cast<std::uint64_t>(power + 1023) << 52);
    return v * scale;
}

inline bool roundsSafely(double x) noexcept
{
    // Rounding double to normal float discards 29 bits. Use libm within
    // 8192 double ulps of a midpoint, well beyond the series error.
    const auto low = std::bit_cast<std::uint64_t>(x) & 0x1fffffffU;
    return std::abs(x) >= 1.0e-30 && std::abs(x) < 1.0e30 && (low < 0x0fffe000U || low > 0x10002000U);
}

inline float powF(float x, float y) noexcept
{
    // The gain computers only need the rounded float. Keep pow for values
    // near a float rounding boundary and outside the supported range.
    if (x >= 1.0e-30f && x <= 1024.0f && y >= -8.0f && y <= 3.0f)
    {
        const double log2x = x == 10.0f ? std::numbers::log2e * std::numbers::ln10 : log2Normal(x);
        const double z = exp2Normal(log2x * static_cast<double>(y));
        if (roundsSafely(z))
            return static_cast<float>(z);
    }
    return static_cast<float>(std::pow(static_cast<double>(x), static_cast<double>(y)));
}
} // namespace dsp::dynamics
