// Stored indices are part of the project format. Keep the block side and the preview on the same laws.
#pragma once
#include "model/Scales.h"

#include <algorithm>
#include <array>
#include <iterator>

namespace model::touch
{
enum Field : int
{
    Enabled,
    Source,
    Axis,
    Pitch,
    Rate,
    Gate,
    Order,
    Octaves,
    Scale,
    Count
};
// IDs are persisted per USER bank. The encoder and the scale chooser use panel order.
enum ScaleId : int
{
    Minor = 0,
    Major = 1,
    Chromatic = 2,
    HarmonicMinor,
    MelodicMinor,
    Dorian,
    Phrygian,
    Lydian,
    Exotic1,
    Exotic2,
    Japanese,
    MinorPenta,
    MajorPenta,
    Reverse,
    ScaleCount
};
inline constexpr std::uint16_t scaleMasks[]{
    scales::scaleMask(6), // natural minor
    scales::scaleMask(1), // major
    scales::scaleMask(0), // chromatic
    scales::maskOf({0, 2, 3, 5, 7, 8, 11}),
    scales::scaleMask(19), // melodic minor (ascending)
    scales::scaleMask(2),  // Dorian
    scales::scaleMask(3),  // Phrygian
    scales::scaleMask(4),  // Lydian
    scales::scaleMask(18), // Exotic 1
    scales::scaleMask(10), // Exotic 2, whole tone
    scales::scaleMask(21), // Japanese
    scales::scaleMask(9),  // minor pentatonic
    scales::scaleMask(8),  // major pentatonic
    scales::scaleMask(0)   // reverse chromatic
};
static_assert(std::size(scaleMasks) == ScaleCount);
using Arp = std::array<int, Count>;
inline constexpr Arp defaults{0, 0, 0, 0, 3, 60, 0, 1, 0};
inline constexpr Arp minimum{0, 0, 0, -7, 0, 10, 0, 1, 0};
inline constexpr Arp maximum{1, 1, 2, 7, 5, 95, 4, 4, ScaleCount - 1};
inline constexpr int syncIndex[]{9, 6, 4, 3, 1, 0}; // quarter through 32nd, including two triplets
inline constexpr Arp sanitize(Arp a) noexcept
{
    for (int k = 0; k < Count; ++k)
        a[k] = std::clamp(a[k], minimum[k], maximum[k]);
    return a;
}
inline constexpr Arp preset(int i) noexcept
{
    auto a = defaults;
    a[Enabled] = 1;
    a[Axis] = i == 3 ? 0 : std::clamp(i, 0, 2);
    if (i == 3)
    {
        a[Order] = 2;
        a[Octaves] = 2;
    }
    return a;
}
inline constexpr Arp effective(Arp a, int p) noexcept
{
    a = sanitize(a);
    p = std::clamp(p, 0, 127);
    if (a[Axis] == 0)
        a[Gate] = 10 + (85 * p + 63) / 127;
    if (a[Axis] == 1)
        a[Rate] = 6 * p / 128;
    if (a[Axis] == 2)
        a[Pitch] = ((p - 64) * 7 + (p < 64 ? -32 : 31)) / (p < 64 ? 64 : 63);
    return a;
}
inline constexpr int transpose(int key, int root, int degrees, int scale) noexcept
{
    if (key < 0 || key > 127)
        return -1;
    if (scale == Chromatic || scale == Reverse)
        return key + (scale == Reverse ? -degrees : degrees);
    const auto mask = scaleMasks[std::clamp(scale, 0, ScaleCount - 1)];
    // Quantize the original input, even at zero offset. Prefer the higher note on
    // ties. At the ends of the MIDI range choose the nearest playable degree.
    for (int distance = 0; distance < 12; ++distance)
        for (int candidate : {key + distance, key - distance})
        {
            if (candidate < 0 || candidate > 127)
                continue;
            const int degree = scales::degreeOf(candidate - root, mask);
            if (degree != scales::kNoDegree)
                return root + scales::degreeSemitones(degree + degrees, mask);
        }
    return -1;
}
// Zero follows the track. An explicit root (1..12, C..B) moves the whole phrase
// within the track root's octave, leaving the input notes and pad tuning intact.
inline constexpr int rootNote(int trackRoot, int choice) noexcept
{
    return choice >= 1 && choice <= 12 ? choice - 1 : std::clamp(trackRoot, 0, 11);
}
inline constexpr int playKey(int key, int trackRoot, int choice, int degrees, int scale) noexcept
{
    if (key < 0 || key > 127)
        return -1;
    const int root = std::clamp(trackRoot, 0, 11);
    return transpose(key, root, degrees, scale) + rootNote(root, choice) - root;
}
inline constexpr float curve(float t, int shape) noexcept
{
    switch (shape)
    {
    case 1:
        return t * t;
    case 2:
        return t * (2.0f - t);
    case 3:
        return static_cast<float>(static_cast<int>(7 * t + .5f)) / 7;
    default:
        return t;
    }
}
} // namespace model::touch
