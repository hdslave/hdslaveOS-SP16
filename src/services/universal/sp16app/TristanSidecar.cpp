#include "services/universal/sp16app/TristanSidecar.h"

#include "base/Limits.h"
#include "model/FollowRule.h"
#include "model/LockEnds.h"
#include "model/AftertouchLaw.h"
#include "model/Scales.h"
#include "params/MidiFx.h"
#include "params/Params.h"
#include "services/interop/sp16/Importer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace services::interop::sp16
{
namespace
{
using ExtrasMask = std::set<std::pair<std::string, std::string>>;
using Hashes = std::map<std::string, std::uint64_t>;

const Node* child(const Node* n, std::string_view name)
{
    if (n == nullptr)
        return nullptr;
    const auto it = std::find_if(n->children.begin(), n->children.end(), [&](const Node& c) { return c.type == name; });
    return it == n->children.end() ? nullptr : &*it;
}

const Var* property(const Node* node, std::string_view key) { return node == nullptr ? nullptr : node->prop(key); }

std::string_view string(const Node* node, std::string_view key)
{
    const auto* v = property(node, key);
    return v != nullptr && v->t == Var::T::String ? std::string_view(v->s) : std::string_view {};
}

int integer(const Node* node, std::string_view key, int fallback = 0)
{
    const auto* v = property(node, key);
    if (v == nullptr)
        return fallback;
    if (v->isBool())
        return v->t == Var::T::True ? 1 : 0;
    if (! v->isNumber() || ! std::isfinite(v->number()) || v->number() < -32768 || v->number() > 32767)
        return fallback;
    return static_cast<int>(v->number());
}

bool indexed(const Node& node, std::string_view type, int limit)
{
    const auto [name, index] = splitSuffix(node.type);
    return name == type && index && *index >= 0 && *index < limit;
}

std::string pathOf(std::string_view parent, std::string_view name)
{
    return parent.empty() ? std::string(name) : std::string(parent) + "/" + std::string(name);
}

struct Fingerprint
{
    // The initial value and multiplier are fixed by the version 1 wire format.
    std::uint64_t value = 1469598103934665603ull;
    void byte(unsigned char b) { value = (value ^ b) * 1099511628211ull; }
    void text(std::string_view s)
    {
        for (char b : s)
            byte(static_cast<unsigned char>(b));
        byte(0);
    }
    void encoded(const Var& v)
    {
        for (auto b : encodeVar(v))
            byte(std::to_integer<unsigned char>(b));
    }
};

bool positionProperty(std::string_view key)
{
    return key == "projectFilePath" || key == "sceneIndex" || key == "patternIndex";
}

void hashUnit(const Node& n, std::string_view path, const ExtrasMask& mask, Fingerprint& h, Hashes& units)
{
    h.text(n.type);
    for (const auto& [name, value] : n.props)
    {
        if ((path.empty() && positionProperty(name)) || mask.contains({std::string(path), name}))
            continue;
        h.text(name);
        h.encoded(value);
    }
    for (const auto& c : n.children)
    {
        const auto next = pathOf(path, c.type);
        if (mask.contains({next, {}}))
            continue;
        const bool separate = (path.empty() && (indexed(c, "SceneData", base::kScenes) ||
                                                splitSuffix(c.type).first == "ArrangementData")) ||
                              (path.find('/') == std::string_view::npos && path.starts_with("SceneData") &&
                               (indexed(c, "TrackData", base::kTracks) || indexed(c, "PatternData", base::kPatterns)));
        if (separate)
        {
            Fingerprint unit;
            hashUnit(c, next, mask, unit, units);
            units.emplace(next, unit.value);
        }
        else
            hashUnit(c, next, mask, h, units);
    }
}

std::string unitOf(std::string_view path)
{
    if (path.starts_with("ArrangementData"))
        return std::string(path.substr(0, path.find('/')));
    if (! path.starts_with("SceneData"))
        return {};
    const auto sceneEnd = path.find('/');
    if (sceneEnd == std::string_view::npos)
        return std::string(path);
    const auto leaf = path.substr(sceneEnd + 1);
    return std::string(path.substr(0, leaf.starts_with("TrackData") || leaf.starts_with("PatternData")
                                         ? path.find('/', sceneEnd + 1) : sceneEnd));
}

Node* target(Node& tree, std::string_view path)
{
    Node* n = &tree;
    while (! path.empty())
    {
        const auto sep = path.find('/');
        const auto key = path.substr(0, sep);
        const auto at = std::find_if(n->children.begin(), n->children.end(), [&](const Node& c) { return c.type == key; });
        if (at == n->children.end())
            return nullptr;
        n = &*at;
        if (sep == std::string_view::npos)
            break;
        path.remove_prefix(sep + 1);
    }
    return n;
}

bool significant(const Node* n, std::string_view path, const model::Project& project)
{
    if (n == nullptr)
        return false;
    if (! string(child(n, "PlaybackData"), "audioSourceUrl").empty())
        return true;
    const auto slash = path.find('/');
    if (slash == std::string_view::npos || ! indexed(*n, "PatternData", base::kPatterns))
        return false;
    const auto [prefix, scene] = splitSuffix(path.substr(0, slash));
    if (prefix != "SceneData" || ! scene || *scene < 0 || *scene >= base::kScenes)
        return false;
    const auto pattern = *splitSuffix(n->type).second;
    const auto& p = project.scenes[static_cast<std::size_t>(*scene)].patterns[static_cast<std::size_t>(pattern)];
    return ! p.locks.empty() || std::any_of(p.cells.begin(), p.cells.end(), [](const auto& track) {
        return std::any_of(track.begin(), track.end(), [](const auto& step) { return ! step.empty(); });
    });
}

int camelot(std::string_view text)
{
    if (text.size() < 2 || text.size() > 3 || (text.back() != 'A' && text.back() != 'B'))
        return 0;
    int n = 0;
    const auto end = text.data() + text.size() - 1;
    const auto r = std::from_chars(text.data(), end, n);
    return r.ec == std::errc{} && r.ptr == end && n >= 1 && n <= 12 ? 2 * n - (text.back() == 'A' ? 1 : 0) : 0;
}

template <typename Array> void fxValues(const Var* value, Array& slots)
{
    if (value == nullptr || value->t != Var::T::Array)
        return;
    for (std::size_t k = 0; k < std::min(value->a.size(), slots.size()); ++k)
    {
        const auto& v = value->a[k];
        const auto* n = v.t == Var::T::Array && v.a.size() == 2 ? &v.a[1] : &v;
        if (n->isNumber() && std::isfinite(n->number()))
            slots[k] = std::clamp(n->number(), 0.0, 1.0);
    }
}

enum class Unit { Bus, Insert, Extension }; // Send/Master, FX1/FX2, FX3

bool effect(const Node* n, model::EffectSlot& slot, Unit unit)
{
    using T = model::EffectType;
    auto name = string(n, "effectType");
    if (name.starts_with("FxType_"))
        name.remove_prefix(7);
    constexpr std::pair<std::string_view, T> names[] {
        {"Chorus", T::Chorus}, {"Flanger", T::Flanger}, {"Phaser", T::Phaser},
        {"ParametricEq", T::ParametricEq2}, {"MultiModeFilter", T::MultiModeFilter}, {"Delay", T::InsertDelay},
        {"Reverb", T::Reverb}, {"LoFi", T::LoFi}, {"Distortion", T::Distortion}, {"Compressor", T::Compressor},
        {"Ducker", T::Ducker}, {"RingMod", T::RingMod}, {"Tremolo", T::Tremolo}, {"AutoPan", T::AutoPan},
        {"AutoWah", T::AutoWah}, {"TapeEcho", T::TapeEcho}, {"Sp16Limiter", T::Limiter},
        {"Sp16ChannelEq", T::ChannelEq}, {"Sp16ParamEq", T::ParametricEqFour}, {"Sp16Transient", T::Transient}
    };
    const auto found = std::find_if(std::begin(names), std::end(names), [&](const auto& row) { return row.first == name; });
    // A track insert's "Reverb" is the SP-16 APP plate; the Send and Master buses keep REVERB.
    auto type = found == std::end(names) ? T::Off : found->second;
    if (type == T::Reverb && unit != Unit::Bus)
        type = T::PlateReverb;
    bool changed = false;
    if (found != std::end(names) && (unit == Unit::Extension || (slot.type == T::Off && type >= T::RingMod)))
    {
        slot.type = type;
        slot.bypass = integer(n, "bBypass") != 0;
        slot.sync = integer(n, "bSync") != 0;
        slot.type1 = integer(n, "bType1");
        slot.type2 = integer(n, "bType2");
        fxValues(property(n, "params"), slot.params);
        if (type == T::Transient) // SP-16 APP: knob 5 MIX, knob 6 CLIP (0 / 1); here MIX is knob 6, CLIP the option
        {
            const double clip = slot.params[5];
            slot.params[5] = slot.params[4];
            slot.params[4] = 0.0;
            slot.type1 = clip >= 0.5 ? 1 : 0;
        }
        changed = true;
    }
    if (const auto* extra = property(n, "sp16Params"); extra != nullptr && extra->t == Var::T::Array && slot.type != T::Off)
    {
        if (! slot.shiftParams)
            slot.shiftParams.emplace();
        fxValues(extra, *slot.shiftParams);
        changed = true;
    }
    return changed;
}

// The step locks of a TRANSIENT that came from SP-16 APP: its knob 5 (MIX) is knob 6 here, and its knob 6 (CLIP) is an
// option here, which no lock reaches.
void moveTransientLocks(model::Scene& scene, int track, int unit)
{
    const auto mix = model::fxLockSlot(unit, 4), clip = model::fxLockSlot(unit, 5);
    for (auto& pattern : scene.patterns)
    {
        const auto ours = [&](const model::StepLock& l) { return l.track == track; };
        std::erase_if(pattern.locks, [&](const model::StepLock& l) { return ours(l) && l.slot == clip; });
        for (auto& l : pattern.locks)
            if (ours(l) && l.slot == mix)
                l.slot = clip;
        std::sort(pattern.locks.begin(), pattern.locks.end(), model::StepLock::before);
    }
}

std::string modulationTarget(int id)
{
    switch (id)
    {
        case 10: return "playback.pitch";
        case 20: return "env.velocity";
        case 21: return "env.attack";
        case 22: return "env.hold";
        case 23: return "env.release";
        case 30: return "track.volume";
        case 31: return "track.pan";
        case 32: return "send.amount";
        case 35: return "env.decay";
        case 36: return "env.sustain";
        case 37: return "playback.grain.jitter"; // 37–42: SP-16 APP's GRAIN knobs, knob order
        case 38: return "playback.grain.speed";
        case 39: return "playback.grain.size";
        case 40: return "playback.grain.density";
        case 41: return "playback.grain.spray";
        case 42: return "playback.grain.spread";
        case 43: return "playback.wave.position"; // 43–48: SP-16 APP's WAVE knobs (45, FRAME SIZE, is never a target)
        case 44: return "playback.wave.scan";
        case 46: return "playback.wave.morph";
        case 47: return "playback.wave.detune";
        case 48: return "playback.wave.tone";
        default: break;
    }
    const auto slot = id / 100;
    if (const auto t = lfoTarget(slot == 3 ? id - 100 : id))
    {
        std::string name = t->key;
        if (slot == 3 && name.starts_with("fx2."))
            name[2] = '3';
        return name;
    }
    return {};
}

bool commaInts(std::string_view value, std::span<int> numbers, char delimiter)
{
    for (int& n : numbers)
    {
        while (value.starts_with(' '))
            value.remove_prefix(1);
        if (value.empty())
            return false;
        const auto r = std::from_chars(value.data(), value.data() + value.size(), n);
        if (r.ec != std::errc{})
            return false;
        value.remove_prefix(static_cast<std::size_t>(r.ptr - value.data()));
        if (value.starts_with(delimiter))
            value.remove_prefix(1);
        else if (&n != &numbers.back())
            return false;
    }
    return value.empty();
}

int restoreMixMotion(const Node& pattern, model::Scene& scene, int index)
{
    const auto* raw = property(&pattern, "sp16appMotion");
    if (raw == nullptr || raw->t != Var::T::Binary)
        return 0;
    const auto& bytes = raw->bin;
    if (bytes.size() < 2 || bytes[0] != std::byte{'M'} || bytes[1] != std::byte{1})
        return 0;
    constexpr unsigned kSubsteps = 8, kNativeSlots = kSubsteps * base::kStepsPerPattern;
    constexpr std::size_t kMaxLanes = 64; // lint-ok: the v1 format's pattern lane limit
    std::size_t at = 2;
    const auto take = [&](unsigned count) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < count; ++i)
            value |= std::to_integer<std::uint32_t>(bytes[at++]) << (8 * i);
        return value;
    };
    std::vector<std::pair<unsigned, model::MotionLane>> decoded;
    std::size_t lanes = 0;
    while (at < bytes.size())
    {
        if (bytes.size() - at < 7 || ++lanes > kMaxLanes)
            return 0;
        const auto flags = take(1);
        const auto dest = take(4);
        const auto count = take(2);
        const auto track = flags & 0x7fu;
        if (track >= scene.tracks.size())
            return 0;
        model::MotionLane lane;
        lane.pattern = index;
        lane.enabled = (flags & 0x80u) == 0;
        const auto* spec = dest == 10 || dest == 30 || dest == 31 || dest == 32
                               ? params::find(modulationTarget(static_cast<int>(dest))) : nullptr;
        if (spec != nullptr)
            lane.param = spec->key;
        unsigned end = 0;
        for (unsigned run = 0; run < count; ++run)
        {
            if (bytes.size() - at < 4)
                return 0;
            const auto start = take(2), length = take(2);
            if (length == 0 || start < end || length > (bytes.size() - at) / 4)
                return 0;
            end = start + length;
            for (auto slot = start; slot < end; ++slot)
            {
                const double value = static_cast<double>(std::bit_cast<float>(take(4)));
                if (spec != nullptr && slot < kNativeSlots && std::isfinite(value))
                    lane.points.push_back({static_cast<double>(slot) / kSubsteps,
                                           spec->clamp(dest == 10 ? value / 100.0 : value)});
            }
        }
        if (! lane.points.empty())
            decoded.emplace_back(track, std::move(lane));
    }
    for (auto& [track, lane] : decoded)
    {
        auto& target = scene.tracks[track].motion;
        const auto found = std::find_if(target.begin(), target.end(), [&lane](const auto& old) {
            return old.pattern == lane.pattern && old.param == lane.param;
        });
        if (found == target.end())
            target.push_back(std::move(lane));
        else
            *found = std::move(lane);
    }
    return static_cast<int>(decoded.size());
}

// A list property of up to 16 comma-separated integers ("1,0,12"), each clamped to [lo, hi]; false when absent.
bool intList(const Node* node, std::string_view key, std::span<int, base::kTracks> out, int lo, int hi)
{
    auto text = string(node, key);
    if (text.empty())
        return false;
    for (int& n : out)
    {
        while (text.starts_with(' '))
            text.remove_prefix(1);
        if (text.empty())
            break;
        int v = 0;
        const auto r = std::from_chars(text.data(), text.data() + text.size(), v);
        if (r.ec == std::errc {})
            n = std::clamp(v, lo, hi);
        const auto comma = text.find(',');
        if (comma == std::string_view::npos)
            break;
        text.remove_prefix(comma + 1);
    }
    return true;
}

// POLYMETER: a PatternData's track loops, RATE and RESET (sp16appLength / sp16appStart / sp16appRate, 16 values each;
// sp16appReset). Loops longer than our 64 steps are clamped; one that then no longer fits plays the whole pattern.
int restoreTrackLoops(const Node& pattern, model::Pattern& to)
{
    std::array<int, base::kTracks> length {}, start {}, rate {};
    rate.fill(static_cast<int>(model::TrackRate::Sixteenth));
    // Each list is read whether or not another is there.
    const bool hasLength = intList(&pattern, "sp16appLength", length, 0, base::kStepsPerPattern);
    const bool hasStart = intList(&pattern, "sp16appStart", start, 0, base::kStepsPerPattern - 1);
    const bool hasRate = intList(&pattern, "sp16appRate", rate, 0, 5); // lint-ok: the six RATE values
    const bool any = hasLength || hasStart || hasRate;
    const bool reset = property(&pattern, "sp16appReset") != nullptr;
    if (! any && ! reset)
        return 0;
    for (std::size_t t = 0; t < base::kTracks; ++t)
    {
        to.loops.length[t] = static_cast<std::uint8_t>(length[t]);
        to.loops.start[t] = static_cast<std::uint8_t>(start[t]);
        to.loops.rate[t] = static_cast<model::TrackRate>(rate[t]);
    }
    to.loops.reset = static_cast<model::PhaseReset>(std::clamp(integer(&pattern, "sp16appReset"), 0, 6)); // lint-ok: RESET values
    return 1;
}

// FOLLOW ACTIONS: a packed rule (sp16xFollow on a SceneData or PatternData: action | bars << 7 | count << 8 |
// chance << 16 | target << 24, model/FollowRule.h) and a PatternData's 16 track rules (sp16xFollowTracks: 64 bytes, each
// rule little-endian). Another app's banks: a GOTO past pattern (scene) 16 is OFF; a track rule has no STOP.
int restoreFollow(const Node& node, model::FollowRule& to)
{
    const auto* v = property(&node, "sp16xFollow");
    if (v == nullptr || ! v->isNumber())
        return 0;
    to = model::unpackFollow(static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::int64_t>(v->number()))));
    return 1;
}
int restoreTrackFollow(const Node& pattern, model::Pattern& to)
{
    constexpr std::size_t kRuleBytes = 4; // lint-ok: one packed 32-bit rule
    const auto* v = property(&pattern, "sp16xFollowTracks");
    if (v == nullptr || v->t != Var::T::Binary || v->bin.size() < base::kTracks * kRuleBytes)
        return 0;
    for (std::size_t t = 0; t < base::kTracks; ++t)
    {
        std::uint32_t u = 0;
        for (std::size_t b = 0; b < kRuleBytes; ++b)
            u |= static_cast<std::uint32_t>(std::to_integer<unsigned char>(v->bin[t * kRuleBytes + b])) << (8 * b);
        auto r = model::unpackFollow(static_cast<std::int32_t>(u));
        if (r.action == model::FollowAction::Stop)
            r.action = model::FollowAction::Off;
        to.trackFollow[t] = r;
    }
    return 1;
}

// SP-16 APP's MIDI FX: SceneDataN/TrackDataM/Sp16MidiFx holds one Slot per used slot (index, type = the effect's tree
// name, p0..p11 = its values, bBypass); an absent slot is empty.
int midiFx(const Node* node, model::Track& track)
{
    if (node == nullptr)
        return 0;
    namespace fxp = params::midifx;
    int applied = 0;
    for (const auto& slot : node->children)
    {
        const int s = integer(&slot, "index", -1);
        const auto* d = slot.type == "Slot" ? fxp::byTreeName(string(&slot, "type")) : nullptr;
        if (d == nullptr || s < 0 || s >= model::kMidiFxSlots)
            continue;
        auto& out = track.midiFx[static_cast<std::size_t>(s)];
        out = {};
        out.type = static_cast<int>(d->type);
        const auto defaults = fxp::defaults(d->type);
        for (int k = 0; k < d->count; ++k)
        {
            const auto i = static_cast<std::size_t>(k);
            out.values[i] = fxp::clampValue(d->type, k, integer(&slot, "p" + std::to_string(k), defaults[i]));
        }
        out.bypass = integer(&slot, "bBypass") != 0;
        ++applied;
    }
    return applied;
}

// The lock a word of the stock step record holds as this importer reads it (sampleLockRules / midiLockRules; words
// 26–37 = FX1 and FX2 knobs 1–6), or none.
std::optional<model::LockSlot> lockSlotOfWord(model::TrackType type, int word)
{
    constexpr int kFxWords = 26, kRecordStart = 3;
    if (word >= kFxWords && word < kFxWords + 2 * base::kKnobs)
        return static_cast<model::LockSlot>(static_cast<int>(model::LockSlot::Fx1P1) + word - kFxWords);
    const bool midi = type == model::TrackType::Midi || type == model::TrackType::As1;
    for (const auto& rule : midi ? midiLockRules() : sampleLockRules())
        if (rule.slot == word - kRecordStart)
            return rule.target;
    return std::nullopt;
}

// SP-16 APP's lock end modes (PatternData property sp16appLockModes): 4 bytes per entry, little endian, step << 12 |
// track << 8 | word << 2 | mode (1 LATCH, 2 RING), word = the lock's word in the stock step record. A mode goes to the
// lock this importer read from that word, when that lock exists and its slot has the mode here (model/LockEnds.h; RING
// on the insert knobs only).
int restoreLockEnds(const Node& pattern, model::Scene& scene, int index)
{
    const auto* raw = property(&pattern, "sp16appLockModes");
    if (raw == nullptr || raw->t != Var::T::Binary || raw->bin.size() % 4 != 0)
        return 0;
    auto& pat = scene.patterns[static_cast<std::size_t>(index)];
    int applied = 0;
    for (std::size_t at = 0; at + 4 <= raw->bin.size(); at += 4)
    {
        std::uint32_t e = 0;
        for (std::size_t i = 0; i < 4; ++i)
            e |= std::to_integer<std::uint32_t>(raw->bin[at + i]) << (8 * i);
        const int mode = static_cast<int>(e & 3u), word = static_cast<int>(e >> 2 & 63u);
        const int track = static_cast<int>(e >> 8 & 15u), step = static_cast<int>(e >> 12 & 0xffu);
        if ((mode != model::lockend::kLatch && mode != model::lockend::kRing) || step >= base::kStepsPerPattern)
            continue;
        const auto slot = lockSlotOfWord(scene.tracks[static_cast<std::size_t>(track)].type, word);
        if (! slot)
            continue;
        const bool allowed = mode == model::lockend::kRing ? model::fxLockUnit(*slot) >= 0
                                                           : ((model::lockend::modes(*slot) >> mode) & 1u) != 0;
        const auto* lock = pat.lock(step, track, *slot);
        if (! allowed || lock == nullptr)
            continue;
        auto changed = *lock;
        changed.change = model::lockend::change(mode);
        pat.setLock(changed);
        ++applied;
    }
    return applied;
}

// SP-16 APP's per-pattern MIDI FX OFF: PatternData's sp16appMfxOff, one bit per track.
int midiFxOff(const Node& pattern, model::Pattern& p)
{
    const auto* v = property(&pattern, "sp16appMfxOff");
    if (v == nullptr || ! v->isNumber() || ! std::isfinite(v->number()) || v->number() < 0 || v->number() > 65535)
        return 0;
    const auto mask = static_cast<std::uint32_t>(v->number());
    for (int t = 0; t < base::kTracks; ++t)
        p.midiFxOff[static_cast<std::size_t>(t)] = ((mask >> t) & 1u) != 0;
    return mask != 0 ? 1 : 0;
}

int controls(const Node* page, std::span<model::MidiControl> bank, bool& bypass)
{
    if (page == nullptr)
        return 0;
    bypass = integer(page, "MidiBypassFlg") != 0;
    for (std::size_t i = 0; i < bank.size(); ++i)
    {
        auto& c = bank[i];
        const auto suffix = std::to_string(i + 1);
        const auto plain = "param" + suffix;
        c.active = integer(page, plain + "Active") != 0;
        c.number = std::clamp(integer(page, plain + "CcNo"), 0, 127);
        c.value = std::clamp(integer(page, plain + "Value"), 0, 127);
        const auto ext = "sp16Param" + suffix;
        const auto binding = string(page, ext + "Bind");
        if (binding.empty())
            continue;
        std::array<int, 7> b {};
        if (! commaInts(binding, b, ',') || b[0] < 1 || b[0] > 3 ||
            b[1] < 0 || b[1] > 127 || b[2] < 0 || b[2] > 127 ||
            (b[0] == 2 && (b[1] > 31 || b[2] != b[1] + 32)) ||
            (b[0] == 3 && b[4] <= 127))
        {
            c.active = false; // a saved binding takes precedence over its stock CC fallback
            continue;
        }
        c.mode = static_cast<model::MidiControlMode>(b[0] - 1);
        c.number = b[0] == 3 ? b[1] * 128 + b[2] : b[1];
        c.value = std::clamp(integer(page, ext + "Value", c.value), 0, b[0] == 1 ? 127 : 16383);
    }
    return 1;
}
} // namespace

int restoreTristanInline(const Node& stock, model::Project& p)
{
    int applied = 0;
    const bool bothBuses = string(&stock, "sp16BusFx") == "BOTH";
    if (bothBuses)
    {
        p.settings.sendIntoMaster = true;
        ++applied;
    }
    if (const int key = camelot(string(&stock, "masterKey")); key != 0)
    {
        p.settings.masterKey = key;
        ++applied;
    }
    if (const auto* ribbon = child(&stock, "RibbonData"))
        for (std::size_t i = 0; i < p.ribbon.aftertouch.size(); ++i)
        {
            const auto suffix = std::to_string(i);
            const int dest = integer(ribbon, "modAtDest" + suffix);
            const auto key = modulationTarget(dest);
            const auto* spec = key.empty() ? nullptr : params::find(key);
            if (spec == nullptr || ! params::isAftertouchTarget(*spec))
                continue;
            const int lo = dest == 10 ? -24 : (dest == 31 ? -64 : 0);
            const int hi = dest == 10 ? 24 : (dest == 31 ? 63 : (dest >= 100 ? 99 : 127));
            const auto normalized = [&](std::string_view keyName, int fallback)
            {
                const int value = std::clamp(integer(ribbon, std::string(keyName) + suffix, fallback), lo, hi);
                return static_cast<double>(value - lo) / (hi - lo);
            };
            p.ribbon.aftertouch[i] = {key, normalized("modAtTop", hi), normalized("modAtBottom", lo)};
            ++applied;
        }
    // AT RELEASE in ms: the project's, a place's (0 = the project's).
    if (const auto* ribbon = child(&stock, "RibbonData"))
    {
        namespace at = model::aftertouch;
        if (property(ribbon, "modAtRelease") != nullptr)
        {
            p.ribbon.aftertouchRelease = at::releaseIndexNear(std::max(0, integer(ribbon, "modAtRelease")));
            ++applied;
        }
        for (std::size_t i = 0; i < p.ribbon.aftertouch.size(); ++i)
            if (const int ms = integer(ribbon, "modAtRelease" + std::to_string(i)); ms > 0)
            {
                p.ribbon.aftertouch[i].release = at::releaseIndexNear(ms);
                ++applied;
            }
    }
    for (const auto& source : stock.children)
    {
        if (! indexed(source, "SceneData", base::kScenes))
            continue;
        auto& scene = p.scenes[static_cast<std::size_t>(*splitSuffix(source.type).second)];
        if (bothBuses)
            scene.routing.fxMode = model::FxMode::Both;
        applied += effect(child(&source, "MasterFx"), scene.masterFx, Unit::Bus);
        applied += effect(child(&source, "SendFx"), scene.sendFx, Unit::Bus);
        applied += restoreFollow(source, scene.follow);
        std::vector<std::pair<int, int>> transients; // (track, insert) set to SP-16 APP's TRANSIENT
        for (const auto& t : source.children)
        {
            if (indexed(t, "PatternData", base::kPatterns))
            {
                const int index = *splitSuffix(t.type).second;
                applied += restoreMixMotion(t, scene, index);
                applied += restoreTrackLoops(t, scene.patterns[static_cast<std::size_t>(index)]);
                applied += restoreFollow(t, scene.patterns[static_cast<std::size_t>(index)].follow);
                applied += restoreTrackFollow(t, scene.patterns[static_cast<std::size_t>(index)]);
                applied += midiFxOff(t, scene.patterns[static_cast<std::size_t>(index)]);
                applied += restoreLockEnds(t, scene, index);
                continue;
            }
            if (! indexed(t, "TrackData", base::kTracks))
                continue;
            const int trackIndex = *splitSuffix(t.type).second;
            auto& track = scene.tracks[static_cast<std::size_t>(trackIndex)];
            if (const auto tap = string(child(&t, "SendData"), "sp16SendMode"); tap == "PRE" || tap == "POST")
            {
                track.send.postFader = tap == "POST";
                ++applied;
            }
            const auto insert = [&](std::string_view node, int unit, Unit kind)
            {
                auto& slot = track.insertFx[static_cast<std::size_t>(unit)];
                const bool set = effect(child(&t, node), slot, kind);
                if (set && slot.type == model::EffectType::Transient)
                    transients.emplace_back(trackIndex, unit);
                return set;
            };
            applied += insert("InsertFx0", 0, Unit::Insert);
            applied += insert("InsertFx1", 1, Unit::Insert);
            applied += insert("InsertFx2", 2, Unit::Extension);
            const auto* lfo = child(&t, "LfoData");
            if (property(lfo, "ampDecay") != nullptr || property(lfo, "ampSustain") != nullptr)
            {
                track.ampEnv.decay = std::clamp(integer(lfo, "ampDecay"), 0, 127);
                track.ampEnv.sustain = std::clamp(integer(lfo, "ampSustain"), 0, 127);
                ++applied;
            }
            if (track.type == model::TrackType::Sample && integer(lfo, "atDestination") != 0)
            {
                track.lfo.useAftertouchMappings = true;
                ++applied;
            }
            if (property(lfo, "grainOn") != nullptr) // TIME STRETCH GRAIN: SP-16 APP keeps it on LfoData
            {
                // grainOn bit 0 = the track plays GRAIN; the knobs in SP-16 APP's order (its SCATTER is JITTER, its
                // SCAN is SPEED). The stock TIME STRETCH of such a track reads Off.
                constexpr std::string_view kGrainProps[] = {"grainScatter", "grainScan",  "grainSize",
                                                            "grainDensity", "grainSpray", "grainSpread"};
                static_assert(std::size(kGrainProps) == model::kGrainKnobs);
                for (std::size_t k = 0; k < std::size(kGrainProps); ++k)
                    if (property(lfo, kGrainProps[k]) != nullptr)
                    {
                        const bool speed = k == 1; // −64 … 63, the others 0 … 127
                        track.playback.grain[k] = std::clamp(integer(lfo, kGrainProps[k]), speed ? -64 : 0, speed ? 63 : 127);
                    }
                if ((integer(lfo, "grainOn") & 1) != 0)
                    track.playback.stretch = model::StretchMode::Grain;
                ++applied;
            }
            if (property(lfo, "waveOn") != nullptr) // TIME STRETCH WAVE: on LfoData too, GRAIN's way
            {
                // waveOn bit 0 = the track plays WAVE (SP-16 APP switches GRAIN off when WAVE goes on); the knobs in
                // this port's order.
                constexpr std::string_view kWaveProps[] = {"wavePosition", "waveScan",   "waveFrameSize",
                                                           "waveMorph",    "waveDetune", "waveTone"};
                static_assert(std::size(kWaveProps) == model::kWaveKnobs);
                constexpr int kLo[] = {0, -64, 0, 0, 0, 0}, kHi[] = {127, 63, 5, 127, 127, 127};
                for (std::size_t k = 0; k < std::size(kWaveProps); ++k)
                    if (property(lfo, kWaveProps[k]) != nullptr)
                        track.playback.wave[k] = std::clamp(integer(lfo, kWaveProps[k]), kLo[k], kHi[k]);
                if ((integer(lfo, "waveOn") & 1) != 0)
                    track.playback.stretch = model::StretchMode::Wave;
                ++applied;
            }
            if (property(lfo, "destination2") != nullptr)
            {
                track.lfo.destination2 = modulationTarget(integer(lfo, "destination2"));
                track.lfo.depth2 = std::clamp(integer(lfo, "depth2"), -64, 63);
                ++applied;
            }
            if (property(lfo, "envDestination") != nullptr)
            {
                track.lfo.envelopeDestination = modulationTarget(integer(lfo, "envDestination"));
                track.lfo.envelopeDepth = std::clamp(integer(lfo, "envDepth"), -64, 63);
                track.lfo.envelopeDecay = std::clamp(integer(lfo, "envDecay", 64), 0, 127);
                ++applied;
            }
            if (integer(lfo, "atDestination") != 0 && (track.type == model::TrackType::Midi || track.type == model::TrackType::As1))
            {
                track.midi.padAftertouchMode = integer(lfo, "atDepth") == 1 ? 2 : 1;
                ++applied;
            }
            const auto* scale = child(&t, "ScaleSetting");
            const auto* midiScale = child(&t, "ScaleSettingMidi");
            if (property(scale, "keyFollow") != nullptr)
            {
                track.masterKeyFollow = integer(scale, "keyFollow") != 0 ? 1 : 2;
                ++applied;
            }
            if (integer(midiScale, "sp16DrumOn") != 0 || integer(scale, "sp16DrumOn") != 0)
            {
                const auto* map = property(midiScale, "sp16DrumMap") != nullptr ? midiScale : scale;
                std::array<int, base::kPads> parsed {};
                track.midiScale.drumNotes = model::scales::kDefaultDrumNotes;
                if (commaInts(string(map, "sp16DrumMap"), parsed, ' '))
                    for (std::size_t i = 0; i < parsed.size(); ++i)
                        track.midiScale.drumNotes[i] = parsed[i] < 0 ? model::scales::kDrumOff
                                                                    : static_cast<std::uint8_t>(std::min(parsed[i], 127));
                track.midiScale.type = model::scales::kDrumMap;
                ++applied;
            }
            const auto* mix = child(&t, "Sp16MidiMix");
            constexpr std::array<std::string_view, 3> values {"vol", "pan", "send"}, numbers {"ccVol", "ccPan", "ccSend"};
            for (std::size_t i = 0; i < values.size(); ++i)
            {
                if (property(mix, values[i]) != nullptr)
                {
                    const int v = integer(mix, values[i]);
                    track.midi.mixValue[i] = i == 1 ? std::clamp(v, -64, 63) + 64 : std::clamp(v, 0, 127);
                    ++applied;
                }
                if (property(mix, numbers[i]) != nullptr)
                {
                    track.midi.mixCc[i] = std::clamp(integer(mix, numbers[i]), -1, 127);
                    ++applied;
                }
            }
            const auto* midi = child(&t, "MidiTrackData");
            applied += controls(child(midi, "Sp16MidiCc3Data"), track.midi.cc3, track.midi.cc3Bypass);
            applied += controls(child(midi, "Sp16MidiCc4Data"), track.midi.cc4, track.midi.cc4Bypass);
            applied += midiFx(child(&t, "Sp16MidiFx"), track);
        }
        for (const auto& [track, unit] : transients)
            moveTransientLocks(scene, track, unit);
    }
    return applied;
}

Result<int> restoreTristanSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project& project)
{
    using R = Result<int>;
    Limits limits;
    limits.maxChildren = kTristanSidecarMaxChildren;
    const auto decoded = readContainer(bytes, limits);
    if (! decoded)
        return decoded.error();
    const auto& sc = decoded.value();
    const auto* extras = child(&sc, "Ex");
    const auto* fingerprints = child(&sc, "Fp");
    if (sc.type != "Sp16xSidecar" || integer(&sc, "v") != 1 || extras == nullptr ||
        fingerprints == nullptr || fingerprints->children.empty())
        return R::failure("The Tristan sidecar is not version 1");

    // The extension records identify fields and children omitted from the saved fingerprint.
    ExtrasMask mask;
    for (const auto& e : extras->children)
    {
        const auto path = string(&e, "p");
        if (e.type == "P" && ! string(&e, "k").empty())
            mask.emplace(std::string(path), string(&e, "k"));
        else if (e.type == "N" && e.children.size() == 1)
            mask.emplace(pathOf(path, e.children[0].type), std::string{});
    }
    Hashes actual;
    Fingerprint root;
    hashUnit(stock, {}, mask, root, actual);
    actual.emplace("", root.value);
    Node scratch = stock;
    std::set<std::string> matches;
    int distinctive = 0, matchingDistinctive = 0;
    for (const auto& u : fingerprints->children)
    {
        const std::string name(string(&u, "n"));
        const auto code = string(&u, "h");
        if (u.type != "U" || code.empty())
            return R::failure("A Tristan sidecar fingerprint is invalid");
        std::uint64_t expected = 0;
        const auto h = std::from_chars(code.data(), code.data() + code.size(), expected, 16);
        if (h.ec != std::errc{} || h.ptr != code.data() + code.size())
            return R::failure("A Tristan sidecar fingerprint is invalid");
        const auto found = actual.find(name);
        const bool match = found != actual.end() && found->second == expected;
        if (match)
            matches.insert(name);
        if (! name.empty() && significant(target(scratch, name), name, project))
        {
            ++distinctive;
            matchingDistinctive += match;
        }
    }
    if (matches.size() != fingerprints->children.size() &&
        (matchingDistinctive == 0 || matchingDistinctive * 2 < distinctive))
        return R::failure("The Tristan sidecar does not match this stock project");
    for (const auto& e : extras->children)
    {
        const auto path = string(&e, "p");
        if (const auto unit = unitOf(path); ! unit.empty() && ! matches.contains(unit))
            continue;
        auto* n = target(scratch, path);
        if (n == nullptr)
            continue;
        if (e.type == "P")
        {
            const auto key = string(&e, "k");
            if (const auto* v = property(&e, "v"); ! key.empty() && v != nullptr && n->prop(key) == nullptr)
                n->props.emplace_back(key, *v);
        }
        else if (e.type == "N" && e.children.size() == 1 && child(n, e.children[0].type) == nullptr)
            n->children.push_back(e.children[0]);
    }
    return restoreTristanInline(scratch, project);
}
} // namespace services::interop::sp16
