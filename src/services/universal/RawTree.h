// UNIVERSAL PROJECT LOADING: the chunk trees as openBundle reads them, before they are decoded (services/universal).
// A chunk is the codec's CBOR (store/ModelCodec.h): a struct is a map keyed by its fields.def tags, holding only what
// differs from the default; a std::array of structs is a map {index: struct}; a vector or an array of numbers is an
// array. tag<&S::member>() names a member by its tag, so the rules here name this app's members, never bare numbers;
// another app's own tags are named constants in its sources/ file.
#pragma once

#include "model/Reflect.h"
#include "services/store/Cbor.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <type_traits>

namespace services::universal::raw
{
using store::cbor::Value;

template <typename>
struct MemberOf;
template <typename S, typename T>
struct MemberOf<T S::*>
{
    using Struct = S;
};

// The codec tag of a model member (fields.def).
template <auto Member>
consteval int tag()
{
    using S = typename MemberOf<decltype(Member)>::Struct;
    int found = 0;
    model::forEachField<S>(
        [&](const auto& field)
        {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(field.member)>, decltype(Member)>)
                if (field.member == Member)
                    found = field.tag;
        });
    return found;
}

// The value at `key` of a map; nullptr when `map` is no map or lacks the key.
inline const Value* at(const Value& map, std::int64_t key) noexcept { return map.isMap() ? map.find(key) : nullptr; }
inline Value* at(Value& map, std::int64_t key) noexcept
{
    return const_cast<Value*>(at(static_cast<const Value&>(map), key));
}
inline bool has(const Value& map, std::int64_t key) noexcept { return at(map, key) != nullptr; }
inline bool erase(Value& map, std::int64_t key)
{
    if (! map.isMap())
        return false;
    auto& m = map.map();
    const auto before = m.size();
    std::erase_if(m, [&](const auto& kv) { return kv.first.isInt() && kv.first.asInt() == key; });
    return m.size() != before;
}
// An integer member (absent: `fallback`, the model's default).
inline std::int64_t intAt(const Value& map, std::int64_t key, std::int64_t fallback = 0) noexcept
{
    const auto* v = at(map, key);
    return v != nullptr && v->isNumber() ? v->asInt() : fallback;
}
inline double numberAt(const Value& map, std::int64_t key, double fallback = 0.0) noexcept
{
    const auto* v = at(map, key);
    return v != nullptr && v->isNumber() ? v->asDouble() : fallback;
}
// Sets an integer member, or removes it when it is the default (as the codec writes).
inline void setInt(Value& map, std::int64_t key, std::int64_t value, std::int64_t def = 0)
{
    if (value == def)
        erase(map, key);
    else
        map.set(key, value);
}

// Each element of a std::array of structs ({index: struct}): f(index, element).
template <typename V, typename F>
void eachIndexed(V& map, F&& f)
{
    if (! map.isMap())
        return;
    const auto each = [&](auto& entries)
    {
        for (auto& [key, element] : entries)
            if (key.isInt() && element.isMap())
                f(static_cast<int>(key.asInt()), element);
    };
    if constexpr (std::is_const_v<V>)
        each(map.asMap());
    else
        each(map.map());
}
// Each element of a vector of structs (an array): f(element).
template <typename V, typename F>
void eachListed(V& array, F&& f)
{
    if (! array.isArray())
        return;
    const auto each = [&](auto& elements)
    {
        for (auto& element : elements)
            if (element.isMap())
                f(element);
    };
    if constexpr (std::is_const_v<V>)
        each(array.asArray());
    else
        each(array.array());
}

// A scene chunk's tracks, patterns and effect slots (model::Scene). `where` texts name them as the screens do.
template <typename V, typename F>
void eachTrack(V& scene, F&& f) // f(track, Track map)
{
    if (auto* tracks = at(scene, tag<&model::Scene::tracks>()))
        eachIndexed(*tracks, f);
}
template <typename V, typename F>
void eachPattern(V& scene, F&& f) // f(pattern, Pattern map)
{
    if (auto* patterns = at(scene, tag<&model::Scene::patterns>()))
        eachIndexed(*patterns, f);
}
// Every EffectSlot of a scene: the tracks' inserts, SEND FX, MASTER FX: f(where, EffectSlot map).
template <typename V, typename F>
void eachEffectSlot(V& scene, F&& f)
{
    eachTrack(scene,
              [&](int track, V& t)
              {
                  if (auto* inserts = at(t, tag<&model::Track::insertFx>()))
                      eachIndexed(*inserts,
                                  [&](int unit, V& slot)
                                  {
                                      f("TRACK " + std::to_string(track + 1) + " › FX" + std::to_string(unit + 1),
                                        slot);
                                  });
              });
    if (auto* send = at(scene, tag<&model::Scene::sendFx>()); send != nullptr && send->isMap())
        f(std::string("SEND FX"), *send);
    if (auto* master = at(scene, tag<&model::Scene::masterFx>()); master != nullptr && master->isMap())
        f(std::string("MASTER FX"), *master);
}
} // namespace services::universal::raw
