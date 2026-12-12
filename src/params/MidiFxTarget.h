#pragma once

#include "params/MidiFx.h"
#include <charconv>
#include <string>

namespace params::midifx
{
// Bind to both slot and effect. A replaced effect must never inherit the old control.
struct Target
{
    int slot = -1;
    Type type = Type::None;
    int knob = 0;
    friend bool operator==(const Target&, const Target&) = default;
    explicit operator bool() const noexcept { return slot >= 0; }
};
inline constexpr std::string_view prefix = "strip.mfx.";
inline bool assignable(Type t, int k) noexcept
{
    const auto* d = def(t);
    if (! d || k < 0 || k >= d->count)
        return false;
    switch (t)
    {
    case Type::Arp:
        return k != arp::Latch;
    case Type::Echo:
        return k != echo::Sync && k != echo::Scale;
    case Type::Gate:
        return k != gate::Mode;
    case Type::Pitch:
        return k != pitch::Scale;
    case Type::Shift:
    case Type::None:
        return false;
    default:
        return true;
    }
}
inline std::string keyOf(Target x)
{
    return std::string(prefix) + std::to_string(x.slot) + "." + std::to_string(static_cast<int>(x.type)) + "." +
           std::to_string(x.knob);
}
inline Target target(std::string_view s) noexcept
{
    if (! s.starts_with(prefix))
        return {};
    s.remove_prefix(prefix.size());
    int slot = 0, t = 0, k = 0;
    auto read = [&](int& v, bool last)
    {
        const auto parsed = std::from_chars(s.data(), s.data() + s.size(), v);
        if (parsed.ec != std::errc{})
            return false;
        s.remove_prefix(static_cast<std::size_t>(parsed.ptr - s.data()));
        if (last)
            return s.empty();
        if (! s.starts_with('.'))
            return false;
        s.remove_prefix(1);
        return true;
    };
    if (! read(slot, false) || ! read(t, false) || ! read(k, true) || slot < 0 || slot >= kSlots || t < 1 ||
        t > kTypes || ! assignable(static_cast<Type>(t), k))
        return {};
    return {slot, static_cast<Type>(t), k};
}
} // namespace params::midifx
