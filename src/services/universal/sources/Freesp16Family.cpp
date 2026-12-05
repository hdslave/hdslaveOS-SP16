// UNIVERSAL PROJECT LOADING › freesp16 and LiveSP16: what both apps changed the same way since this app forked from
// freesp16 v2 (LiveSP16 takes freesp16's model from upstream). Checked against the revisions in upstreams.tsv.
//
// Their members at other tags than fields.def's:
//   PadScale 4       AREA: the scale degree pad 1 plays, −24…+12 (here windowOffset 3 counts pages of 16 degrees)
//   PadScale 3       an older page value they no longer read (left in a file they saved before they moved AREA)
//   MidiScale 4      AREA, the same degree (here position 2 counts pages and degreeOffset 5 adds degrees; 4 = drumNotes)
//   MidiScale 2      the older page value, unread
//   EffectSettings 7, EffectSlot 10    the preset mark (here 8 and 11; 7 and 10 hold the SHIFT page's knobs)
//
// Laws whose meaning changed with no change of tag:
//   ATTACK, HOLD, RELEASE   their time table for all three stages (units of a 1/16 note at 120 BPM, 125 ms; with SYNC
//                           1/16 notes of the tempo), linear between knots. This app's stock timing (Scene::
//                           stockEnvelopeTiming) plays the same HOLD and RELEASE except index 127 (8.125 s there, 8 s
//                           here); its ATTACK has its own law (model/EnvTime.h), so ATTACK moves to the nearest index.
//   LFO SPEED, SYNC off     0.01 · 4000^(v/127) Hz there, faster as v rises; a cycle of 1/16 s + 15.9375 s · (v/127)²
//                           here, slower as v rises (model/LfoLaw.h). SYNC's divisions for 0–127 are the same.
#include "model/EnvTime.h"
#include "model/LfoLaw.h"
#include "model/Scales.h"
#include "services/universal/RawTree.h"
#include "services/universal/Sources.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <tuple>

namespace services::universal::sources
{
namespace
{
using raw::tag;
using raw::Value;
namespace env = model::ampenv;

// Their tags (see the top of the file).
constexpr int kTheirArea = 4;
constexpr int kTheirOldPadPage = 3;
constexpr int kTheirOldMidiPage = 2;
constexpr int kTheirSlotPreset = 10;
constexpr int kTheirSettingsPreset = 7;
constexpr int kTheirMinArea = -24, kTheirMaxArea = 12;

// Their envelope table (freesp16's model/EnvTime.cpp): (index, units), linear between knots. HOLD and RELEASE end with
// 126 → 64 and 127 → 65 units.
struct Knot
{
    int index;
    double units;
};
constexpr Knot kTheirAttack[] = {{0, 0}, {20, 1}, {30, 2}, {60, 8}, {92, 16}, {98, 19}, {111, 32}, {127, 64}};
constexpr double kTheirUnitSeconds = 0.125;
constexpr double kQuartersPerUnit = 0.25; // a unit is a 1/16 note
constexpr int kStockLastIndex = 127;      // HOLD / RELEASE: 8.125 s there, 8 s here
constexpr int kSyncIndexesPerStep = (env::kMaxFiniteIndex + 1) / env::kSyncSteps;

double theirAttackUnits(int index)
{
    index = std::clamp(index, 0, static_cast<int>(env::kMaxFiniteIndex));
    const Knot* k = kTheirAttack;
    while (k[1].index < index)
        ++k;
    return k->units + (k[1].units - k->units) * (index - k->index) / (k[1].index - k->index);
}

struct Attack
{
    int index = 0;
    bool approximate = false; // more than 10 % from their time (or a length where theirs was none)
    double theirs = 0.0, ours = 0.0; // seconds at 120 BPM
};
// Their ATTACK index as the nearest of this app's (in proportion: the ear hears times by their ratio).
Attack attackIndex(int theirs, bool sync)
{
    const double units = theirAttackUnits(theirs);
    Attack a;
    a.theirs = units * kTheirUnitSeconds;
    if (! sync)
    {
        if (units <= 0.0)
            return a; // 0 ms here too
        double best = 1e300;
        for (int i = 1; i <= env::kMaxFiniteIndex; ++i)
        {
            const double s = env::envSecondsExact(env::EnvStage::Attack, static_cast<std::uint8_t>(i), false, 120.0);
            if (const double d = std::abs(std::log(s / a.theirs)); d < best)
            {
                best = d;
                a.index = i;
                a.ours = s;
            }
        }
        a.approximate = best > std::log(1.1);
        return a;
    }
    // SYNC: the musical length nearest theirs (index 8·k plays step k). None is zero: theirs of 0 takes the shortest.
    const double quarters = units * kQuartersPerUnit;
    double best = 1e300;
    for (int k = 0; k < env::kSyncSteps; ++k)
    {
        const double q = env::syncBeats(k);
        const double d = quarters > 0.0 ? std::abs(std::log(q / quarters)) : q;
        if (d < best)
        {
            best = d;
            a.index = k * kSyncIndexesPerStep;
            a.ours = q * 0.5; // seconds of a quarter at 120 BPM
        }
    }
    a.approximate = quarters <= 0.0 || best > std::log(1.1);
    return a;
}

struct Speed
{
    double value = 0.0;
    bool outside = false; // their rate is beyond this app's free range (1/16…16 Hz): the nearest end
    double theirHz = 0.0;
};
constexpr double kKnobMax = model::lfo::kKnobMax;
constexpr double kShortestCycle = model::lfo::kShortestCycle, kCycleSpan = model::lfo::kCycleSpan;
Speed lfoSpeed(double theirs)
{
    const double v = std::clamp(theirs, 0.0, kKnobMax);
    Speed s;
    s.theirHz = 0.01 * std::pow(4000.0, v / kKnobMax);
    double x2 = (1.0 / s.theirHz - kShortestCycle) / kCycleSpan; // (v/127)² here
    s.outside = x2 < 0.0 || x2 > 1.0;
    x2 = std::clamp(x2, 0.0, 1.0);
    s.value = std::round(kKnobMax * 10.0 * std::sqrt(x2)) / 10.0; // the knob's fine step
    return s;
}

std::string seconds(double s)
{
    char buf[32];
    if (s < 1.0)
        std::snprintf(buf, sizeof buf, "%.1f ms", s * 1000.0);
    else
        std::snprintf(buf, sizeof buf, "%.2f s", s);
    return buf;
}
std::string hertz(double hz)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, hz < 1.0 ? "%.3f Hz" : "%.2f Hz", hz);
    return buf;
}

// PadScale: their AREA (the degree pad 1 plays) as a page and KEY SHIFT here. Some AREAs have no page here; then the
// setting that plays the most pads alike (then the smallest total difference) is kept.
void convertPadScale(Value& scale, const std::string& where, Report& report)
{
    const bool stale = raw::erase(scale, kTheirOldPadPage);
    const int area = static_cast<int>(std::clamp<std::int64_t>(raw::intAt(scale, kTheirArea), kTheirMinArea,
                                                               kTheirMaxArea));
    raw::erase(scale, kTheirArea);
    if (stale && area == 0)
        report.add(Severity::Info, where, "SCALE: an older AREA value freesp16 no longer read was dropped");
    if (area == 0)
        return;
    const auto mask = model::scales::scaleMask(static_cast<int>(raw::intAt(scale, tag<&model::PadScale::type>())));
    const int key = static_cast<int>(raw::intAt(scale, tag<&model::PadScale::keyShift>()));
    const auto theirs = [&](int pad)
    {
        return model::scales::degreeSemitones(pad + area, mask) +
               model::scales::clampInt(key, model::scales::kMinKeyShift, model::scales::kMaxKeyShift);
    };
    struct Best
    {
        int differing = model::scales::kPads + 1, total = 0, keyMove = 0, page = 0, key = 0;
    } best;
    for (int page = model::scales::kMinWindow; page <= model::scales::kMaxWindow; ++page)
        for (int k = model::scales::kMinKeyShift; k <= model::scales::kMaxKeyShift; ++k)
        {
            int differing = 0, total = 0;
            for (int pad = 0; pad < model::scales::kPads; ++pad)
            {
                const int d = std::abs(model::scales::padSemitones(pad, mask, k, page) - theirs(pad));
                differing += d != 0;
                total += d;
            }
            const Best b {differing, total, std::abs(k - key) + std::abs(page), page, k};
            if (std::tie(b.differing, b.total, b.keyMove) < std::tie(best.differing, best.total, best.keyMove))
                best = b;
        }
    raw::setInt(scale, tag<&model::PadScale::windowOffset>(), best.page);
    raw::setInt(scale, tag<&model::PadScale::keyShift>(), best.key);
    const auto what = "SCALE AREA " + std::to_string(area) + ": AREA " + std::to_string(best.page) + ", KEY " +
                      std::to_string(best.key);
    if (best.differing == 0)
        report.add(Severity::Info, where, what + " (the same notes)");
    else
        report.add(Severity::Approx, where,
                   what + " (" + std::to_string(best.differing) + " of " + std::to_string(model::scales::kPads) +
                       " pads play other notes: this app moves AREA by pages)");
}

// MidiScale: their AREA is exactly position 0 with that many degrees added.
void convertMidiScale(Value& scale, const std::string& where, Report& report)
{
    const bool stale = raw::erase(scale, kTheirOldMidiPage);
    const auto* area = raw::at(scale, kTheirArea);
    if (area == nullptr || ! area->isInt())
    {
        if (stale)
            report.add(Severity::Info, where, "MIDI SCALE: an older AREA value freesp16 no longer read was dropped");
        return; // an array there is this app's drum map (kept)
    }
    const auto degrees = std::clamp<std::int64_t>(area->asInt(), kTheirMinArea, kTheirMaxArea);
    raw::erase(scale, kTheirArea);
    raw::setInt(scale, tag<&model::MidiScale::degreeOffset>(), degrees);
}

// A preset mark at their tag moves to this app's (theirs is what they showed last).
void movePreset(Value& map, int theirs, int ours)
{
    auto* mark = raw::at(map, theirs);
    if (mark == nullptr || ! mark->isMap())
        return;
    Value moved = std::move(*mark);
    raw::erase(map, theirs);
    map.set(ours, std::move(moved));
}
} // namespace

void familyTrace(int chunk, const Value& v, Trace& trace)
{
    if (chunk < 0)
        return; // project.cbor: no member of theirs moved
    raw::eachTrack(v,
                   [&](int, const Value& track)
                   {
                       if (const auto* s = raw::at(track, tag<&model::Track::padScale>()))
                           trace.familyCarried |= raw::has(*s, kTheirArea); // not a member here: kept unread
                       if (const auto* s = raw::at(track, tag<&model::Track::midiScale>()))
                           if (const auto* a = raw::at(*s, kTheirArea))
                               trace.family |= a->isInt(); // drumNotes here (an array)
                   });
    raw::eachEffectSlot(v,
                        [&](const std::string&, const Value& slot)
                        {
                            if (const auto* p = raw::at(slot, kTheirSlotPreset))
                                trace.family |= p->isMap(); // shiftParams here (an array)
                            if (const auto* memory = raw::at(slot, tag<&model::EffectSlot::memory>()))
                                raw::eachListed(*memory,
                                                [&](const Value& settings)
                                                {
                                                    if (const auto* p = raw::at(settings, kTheirSettingsPreset))
                                                        trace.family |= p->isMap();
                                                });
                        });
}

void familyRaw(int chunk, Value& v, Report& report)
{
    if (chunk < 0)
        return;
    raw::eachTrack(v,
                   [&](int track, Value& t)
                   {
                       const auto where = trackWhere(chunk, track);
                       if (auto* s = raw::at(t, tag<&model::Track::padScale>()))
                           convertPadScale(*s, where, report);
                       if (auto* s = raw::at(t, tag<&model::Track::midiScale>()))
                           convertMidiScale(*s, where, report);
                   });
    raw::eachEffectSlot(v,
                        [&](const std::string&, Value& slot)
                        {
                            movePreset(slot, kTheirSlotPreset, tag<&model::EffectSlot::preset>());
                            if (auto* memory = raw::at(slot, tag<&model::EffectSlot::memory>()))
                                raw::eachListed(*memory,
                                                [&](Value& settings)
                                                {
                                                    movePreset(settings, kTheirSettingsPreset,
                                                               tag<&model::EffectSettings::preset>());
                                                });
                        });
}

void familyScene(model::Scene& scene, int index, Report& report)
{
    scene.stockEnvelopeTiming = true; // their HOLD and RELEASE
    const auto where = sceneWhere(index);
    int attacksMoved = 0;
    const auto attackNote = [&](const std::string& at, const char* what, int theirs, const Attack& a, bool sync)
    {
        if (a.approximate)
            report.add(Severity::Approx, at,
                       std::string(what) + " " + std::to_string(theirs) + (sync ? " (SYNC)" : "") + " played " +
                           seconds(a.theirs) + ", here " + std::to_string(a.index) + " plays " + seconds(a.ours) +
                           (sync ? " at 120 BPM" : ""));
        else
            ++attacksMoved;
    };
    const auto stockEndNote = [&](const std::string& at, const char* what)
    {
        report.add(Severity::Approx, at, std::string(what) + " 127 played 8.125 s, here 8 s");
    };

    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const auto at = trackWhere(index, t);
        auto& e = track.ampEnv;
        if (const int theirs = env::indexFromStored(env::EnvStage::Attack, e.attack); theirs > 0 || e.sync)
        {
            const auto a = attackIndex(theirs, e.sync);
            attackNote(at, "ATTACK", theirs, a, e.sync);
            e.attack = env::storedFromIndex(env::EnvStage::Attack, static_cast<std::uint8_t>(a.index));
        }
        if (env::indexFromStored(env::EnvStage::Hold, e.hold) == kStockLastIndex)
            stockEndNote(at, "HOLD");
        if (env::indexFromStored(env::EnvStage::Release, e.release) == kStockLastIndex)
            stockEndNote(at, "RELEASE");

        auto& lfo = track.lfo;
        const bool drives = ! lfo.destination.empty() || ! lfo.destination2.empty();
        if (! lfo.sync)
        {
            const auto s = lfoSpeed(lfo.speed);
            if (s.outside && drives)
                report.add(Severity::Approx, at,
                           "LFO SPEED played " + hertz(s.theirHz) + ", here the nearest this app has (" +
                               hertz(model::lfo::speedHz(static_cast<float>(s.value))) + ")");
            lfo.speed = s.value;
        }

        for (auto& lane : track.motion)
        {
            if (lane.param == "env.attack")
                for (auto& p : lane.points)
                    p.value = attackIndex(static_cast<int>(std::lround(p.value)), e.sync).index;
            else if (lane.param == "lfo.speed" && ! lfo.sync)
                for (auto& p : lane.points)
                    p.value = lfoSpeed(p.value).value;
        }
    }

    for (int p = 0; p < base::kPatterns; ++p)
        for (auto& lock : scene.patterns[static_cast<std::size_t>(p)].locks)
        {
            if (lock.track >= base::kTracks)
                continue;
            const auto& track = scene.tracks[lock.track];
            const auto at = trackWhere(index, lock.track) + " › PATTERN " + std::to_string(p + 1) + " STEP " +
                            std::to_string(lock.step + 1);
            const int value = static_cast<int>(std::lround(lock.value));
            switch (lock.slot)
            {
                case model::LockSlot::Attack:
                {
                    const auto a = attackIndex(value, track.ampEnv.sync);
                    attackNote(at, "ATTACK lock", value, a, track.ampEnv.sync);
                    lock.value = a.index;
                    break;
                }
                case model::LockSlot::Hold:
                case model::LockSlot::Release:
                    if (value == kStockLastIndex)
                        stockEndNote(at, lock.slot == model::LockSlot::Hold ? "HOLD lock" : "RELEASE lock");
                    break;
                case model::LockSlot::LfoSpeed:
                    if (! track.lfo.sync)
                        lock.value = lfoSpeed(lock.value).value;
                    break;
                default:
                    break;
            }
        }
    if (attacksMoved > 0)
        report.add(Severity::Info, where,
                   "ATTACK: " + std::to_string(attacksMoved) +
                       " values moved to the nearest time this app has (within 10 %)");
}
} // namespace services::universal::sources
