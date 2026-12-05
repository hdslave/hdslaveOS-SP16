// UNIVERSAL PROJECT LOADING › freesp16 alone (github.com/freesp16/freesp16; revision in upstreams.tsv). What freesp16
// writes that LiveSP16 does not:
//
//   Pattern 7         TRACK LENGTH: 16 integers, 0 = the pattern's LENGTH, else 1–64 steps (here Pattern 7 is POLYMETER's
//                     TrackLoops, a map). A track plays step (run step mod length) from the start of the run: POLYMETER
//                     with that length, start 0, 1/16 and RESET FREE plays the same while the length fits the pattern.
//   EffectType 15–19  LIMITER, STEREO IMAGER, TRANSIENT SHAPER, FREQ SHIFTER, RESONATOR (here 15–19 are RING MOD …
//                     LIMITER). LIMITER and TRANSIENT SHAPER become this app's LIMITER and TRANSIENT, their knobs
//                     converted; the other three have no counterpart here (their slot is OFF).
//     LIMITER    k0 GAIN 0…24 dB by 0.5 (here by 1), k1 CEILING the same, k2 RELEASE 10^(0.03·i) ms on 0…100 (here
//                5…1000 ms, linear), k3 LINK and k4 CLIP (none here: always linked, a hard ceiling)
//     TRANSIENT  k0 ATTACK, k1 SUSTAIN the same steps (their gains differ), k2 TIME 50^(i/100) ms (here SPEED: a 30·10^−v
//                ms detector), k3 OUTPUT ±12 dB by 0.5 (here ±15 dB by 0.1), k4 CLIP % (here the CLIP option, type1),
//                k5 MIX the same
#include "model/Enums.h"
#include "services/universal/RawTree.h"
#include "services/universal/Sources.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>

namespace services::universal::sources
{
namespace
{
using raw::tag;
using raw::Value;
using model::EffectType;

constexpr int kTheirTrackLength = 7; // Pattern
constexpr int kTheirMaxLength = 64;

// Their effect numbers 15–19 (freesp16's model/Enums.h).
enum class Theirs : int { Limiter = 15, StereoImager, TransientShaper, FreqShifter, Resonator };
constexpr bool theirs(EffectType t) noexcept
{
    const int n = static_cast<int>(t);
    return n >= static_cast<int>(Theirs::Limiter) && n <= static_cast<int>(Theirs::Resonator);
}
const char* theirName(int n) noexcept
{
    switch (static_cast<Theirs>(n))
    {
        case Theirs::Limiter:
            return "LIMITER";
        case Theirs::StereoImager:
            return "STEREO IMAGER";
        case Theirs::TransientShaper:
            return "TRANSIENT SHAPER";
        case Theirs::FreqShifter:
            return "FREQ SHIFTER";
        case Theirs::Resonator:
            break;
    }
    return "RESONATOR";
}

// Step fractions on a [lo, hi) grid of integer steps (FX-060: v = (i − lo)/(hi − 1 − lo); fx/Knobs.h stepIndex
// rounds v·span + lo).
int stepOf(double v, int lo, int hi) { return static_cast<int>(std::lround(lo + std::clamp(v, 0.0, 1.0) * (hi - 1 - lo))); }
double valueOf(int i, int lo, int hi) { return static_cast<double>(std::clamp(i, lo, hi - 1) - lo) / (hi - 1 - lo); }

// One knob of theirs as this app's knob value; nullopt: none here (the knob, its locks and motion are dropped).
using KnobLaw = std::optional<double> (*)(double);
std::optional<double> same(double v) { return v; }
std::optional<double> dropped(double) { return std::nullopt; }
std::optional<double> limiterGain(double v) // 0.5 dB steps → 1 dB steps
{
    const double db = stepOf(v, 0, 49) * 0.5;
    return valueOf(static_cast<int>(std::lround(db)), 0, 25);
}
std::optional<double> limiterRelease(double v)
{
    const double ms = std::pow(10.0, 0.03 * stepOf(v, 0, 101));
    return valueOf(static_cast<int>(std::lround(ms)), 5, 1001);
}
std::optional<double> transientSpeed(double v) // TIME (ms) → SPEED (the detector's 30·10^−s ms)
{
    const double ms = std::pow(50.0, stepOf(v, 0, 101) / 100.0);
    return valueOf(static_cast<int>(std::lround(100.0 * std::log10(30.0 / ms))), 0, 101);
}
std::optional<double> transientOutput(double v) // ±12 dB by 0.5 → ±15 dB by 0.1
{
    const double db = stepOf(v, -24, 25) * 0.5;
    return valueOf(static_cast<int>(std::lround(db * 10.0)), -150, 151);
}

struct Remap
{
    EffectType to = EffectType::Off;
    std::array<KnobLaw, base::kKnobs> knobs {dropped, dropped, dropped, dropped, dropped, dropped};
};
Remap remapOf(int n)
{
    switch (static_cast<Theirs>(n))
    {
        case Theirs::Limiter:
            return {EffectType::Limiter, {limiterGain, same, limiterRelease, dropped, dropped, dropped}};
        case Theirs::TransientShaper:
            return {EffectType::Transient, {same, same, transientSpeed, transientOutput, dropped, same}};
        default:
            return {};
    }
}

constexpr int kClipOff = 0;
std::string percent(double v)
{
    return std::to_string(stepOf(v, 0, 101)) + " %";
}

// One slot's (or one remembered type's) effect of theirs as this app's. Notes say what did not carry over; a
// remembered type (EffectSlot::memory) does not play, so it gets none.
template <typename Fx>
void remapEffect(Fx& fx, const std::string& where, Report& report, bool remembered)
{
    const int n = static_cast<int>(fx.type);
    const auto r = remapOf(n);
    const std::string name = theirName(n);
    const auto old = fx.params;
    fx.type = r.to;
    fx.type1 = fx.type2 = 0;
    fx.sync = fx.lookAhead = false;
    fx.preset = {}; // one of their presets
    fx.shiftParams.reset();
    for (std::size_t k = 0; k < r.knobs.size(); ++k)
        fx.params[k] = r.knobs[k](old[k]).value_or(0.0);
    if (r.to == EffectType::Off)
    {
        if (! remembered)
            report.add(Severity::Lost, where, name + " has no counterpart in this app: the slot is OFF");
        return;
    }
    const int clip = stepOf(old[4], 0, 101);
    if (static_cast<Theirs>(n) == Theirs::TransientShaper)
        fx.type1 = clip > kClipOff ? 1 : 0;
    if (remembered)
        return;
    if (static_cast<Theirs>(n) == Theirs::Limiter)
    {
        if (stepOf(old[3], 0, 101) != 100 || clip != kClipOff)
            report.add(Severity::Lost, where,
                       name + ": LINK " + percent(old[3]) + " and CLIP " + percent(old[4]) +
                           " have no knob here (always linked, a hard ceiling)");
        if (stepOf(old[0], 0, 49) % 2 != 0)
            report.add(Severity::Approx, where, name + ": GAIN in whole dB here");
        report.add(Severity::Approx, where, name + " plays as this app's LIMITER (its detector differs)");
        return;
    }
    if (clip > kClipOff && clip < 100)
        report.add(Severity::Approx, where, name + ": CLIP " + std::to_string(clip) + " % is CLIP ON here");
    report.add(Severity::Approx, where, name + " plays as this app's TRANSIENT (its ATTACK and SUSTAIN gains differ)");
}

// The locks and motion of an insert whose effect was converted: each knob by its law, or dropped.
void remapInsertAutomation(model::Scene& scene, int index, int track, int unit, const Remap& r, Report& report)
{
    const auto where = trackWhere(index, track) + " › FX" + std::to_string(unit + 1);
    int droppedLocks = 0;
    for (auto& pattern : scene.patterns)
    {
        std::erase_if(pattern.locks,
                      [&](model::StepLock& lock)
                      {
                          if (lock.track != track || model::fxLockUnit(lock.slot) != unit)
                              return false;
                          const auto knob = static_cast<std::size_t>(static_cast<int>(lock.slot) -
                                                                     static_cast<int>(model::fxLockSlot(unit, 0)));
                          const auto v = r.knobs[knob](lock.value);
                          if (! v)
                          {
                              ++droppedLocks;
                              return true;
                          }
                          lock.value = *v;
                          return false;
                      });
    }
    auto& lanes = scene.tracks[static_cast<std::size_t>(track)].motion;
    const auto key = [&](std::size_t knob) { return "fx" + std::to_string(unit + 1) + ".p" + std::to_string(knob + 1); };
    int droppedLanes = 0;
    std::erase_if(lanes,
                  [&](model::MotionLane& lane)
                  {
                      for (std::size_t k = 0; k < r.knobs.size(); ++k)
                          if (lane.param == key(k))
                          {
                              bool keep = true;
                              for (auto& p : lane.points)
                                  if (const auto v = r.knobs[k](p.value))
                                      p.value = *v;
                                  else
                                      keep = false;
                              if (! keep)
                                  ++droppedLanes;
                              return ! keep;
                          }
                      return false;
                  });
    if (droppedLocks > 0 || droppedLanes > 0)
        report.add(Severity::Lost, where,
                   std::to_string(droppedLocks) + " step locks and " + std::to_string(droppedLanes) +
                       " motion lanes on knobs this app does not have were dropped");
    const auto& lfo = scene.tracks[static_cast<std::size_t>(track)].lfo;
    for (std::size_t k = 0; k < r.knobs.size(); ++k)
        for (const auto* dest : {&lfo.destination, &lfo.destination2})
            if (*dest == key(k))
                report.add(Severity::Approx, where, "the LFO moves " + key(k) + ", whose law changed");
}
} // namespace

void freesp16Trace(int chunk, const Value& v, Trace& trace)
{
    if (chunk < 0)
        return;
    raw::eachPattern(v,
                     [&](int, const Value& pattern)
                     {
                         if (const auto* lengths = raw::at(pattern, kTheirTrackLength))
                             trace.freesp16 |= lengths->isArray(); // TrackLoops here (a map)
                     });
}

void freesp16Raw(int chunk, Value& v, Report& report)
{
    if (chunk < 0)
        return;
    static const int kDefaultLength = model::Pattern {}.length;
    raw::eachPattern(
        v,
        [&](int p, Value& pattern)
        {
            const auto* lengths = raw::at(pattern, kTheirTrackLength);
            if (lengths == nullptr || ! lengths->isArray())
                return;
            const auto patternLength =
                static_cast<int>(raw::intAt(pattern, tag<&model::Pattern::length>(), kDefaultLength));
            store::cbor::Array ours(base::kTracks, Value(0));
            bool any = false;
            const auto& a = lengths->asArray();
            for (std::size_t t = 0; t < a.size() && t < ours.size(); ++t)
            {
                const int length = static_cast<int>(std::clamp<std::int64_t>(a[t].asInt(), 0, kTheirMaxLength));
                if (length == 0 || length == patternLength)
                    continue;
                if (length > patternLength)
                {
                    report.add(Severity::Approx, trackWhere(chunk, static_cast<int>(t)),
                               "PATTERN " + std::to_string(p + 1) + ": TRACK LENGTH " + std::to_string(length) +
                                   " is longer than the pattern (" + std::to_string(patternLength) +
                                   " steps): it plays the pattern's length");
                    continue;
                }
                ours[t] = length;
                any = true;
            }
            raw::erase(pattern, kTheirTrackLength);
            if (! any)
                return;
            Value loops(store::cbor::Map {});
            loops.set(tag<&model::TrackLoops::length>(), Value(std::move(ours)));
            pattern.set(tag<&model::Pattern::loops>(), std::move(loops));
            if (patternLength % 2 != 0)
                report.add(Severity::Info, sceneWhere(chunk),
                           "PATTERN " + std::to_string(p + 1) + ": TRACK LENGTH plays as POLYMETER; with an odd "
                                                                "pattern length SWING may fall on other steps");
        });
}

void freesp16Scene(model::Scene& scene, int index, Report& report)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = scene.tracks[static_cast<std::size_t>(t)];
        for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
        {
            auto& slot = track.insertFx[static_cast<std::size_t>(unit)];
            const auto where = trackWhere(index, t) + " › FX" + std::to_string(unit + 1);
            for (auto& m : slot.memory)
                if (theirs(m.type))
                    remapEffect(m, where, report, true);
            std::erase_if(slot.memory, [](const model::EffectSettings& m) { return m.type == EffectType::Off; });
            if (theirs(slot.type))
            {
                const auto r = remapOf(static_cast<int>(slot.type));
                remapEffect(slot, where, report, false);
                remapInsertAutomation(scene, index, t, unit, r, report);
            }
        }
    }
    for (auto* bus : {&scene.sendFx, &scene.masterFx})
    {
        const auto where = sceneWhere(index) + (bus == &scene.sendFx ? " › SEND FX" : " › MASTER FX");
        for (auto& m : bus->memory)
            if (theirs(m.type))
                remapEffect(m, where, report, true);
        std::erase_if(bus->memory, [](const model::EffectSettings& m) { return m.type == EffectType::Off; });
        if (theirs(bus->type))
            remapEffect(*bus, where, report, false);
    }
}
} // namespace services::universal::sources
