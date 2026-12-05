#include "services/interop/sp16/ProjectSidecar.h"

#include "base/Sha256.h"
#include "model/LfoLaw.h"
#include "services/interop/sp16/StockIR.h"
#include "services/store/ModelCodec.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <algorithm>
#include <cmath>

namespace services::interop::sp16
{
namespace
{
namespace cbor = store::cbor;
using model::EffectSlot;
using model::EffectType;
using Bytes = std::vector<std::byte>;

constexpr std::string_view kFormat = "hdslaveOS-SP16/stock-extras/1";

Result<std::string> stockFingerprint(const Node& tree, bool legacySwing = false)
{
    auto read = importTree(tree);
    if (! read)
        return read.error();
    auto& project = *read.value().project;
    project.origin = {}; // importer version and the file name are not stock project fields
    // The hash keeps the reading the earlier sidecars were written with: a track insert's "Reverb" as REVERB (the
    // importer now reads it as PLATE REVERB, and nothing else in a stock project becomes a plate).
    for (auto& scene : project.scenes)
        for (auto& track : scene.tracks)
            for (std::size_t i = 0; i < ir::kStockInserts; ++i)
                if (track.insertFx[i].type == EffectType::PlateReverb)
                    track.insertFx[i].type = EffectType::Reverb;
    if (legacySwing)
    {
        MigrationReport report;
        const auto data = ir::read(tree, report);
        if (! data)
            return data.error();
        const double swing = data.value().props.swingRate.value_or(0.0);
        // Schema 1's default (50) was omitted. Use the new default to reproduce that omission.
        project.settings.swing = swing >= 1.0 && swing <= 50.0
                                     ? static_cast<int>(std::lround(50.0 + swing / 2.0))
                                     : 0;
    }
    const auto bytes = cbor::encode(store::toCbor(project));
    return base::Sha256::contentId(bytes);
}

bool needsNativeSlot(EffectType type, bool bus) noexcept
{
    // A track insert's REVERB is exported as Off: its stock name reads back as PLATE REVERB.
    return type >= EffectType::VintagePitch ||
           (bus ? type == EffectType::InsertDelay || type == EffectType::Ducker : type == EffectType::Reverb);
}

void copyEffectExtras(const EffectSlot& from, EffectSlot& to, bool bus)
{
    if (needsNativeSlot(from.type, bus) && to.type == EffectType::Off)
    {
        to = from;
        if (to.type == EffectType::Plugin)
            to.plugin.state.clear(); // the stock package does not contain native plug-in state blobs
    }
    else if (from.shiftParams)
        to.shiftParams = from.shiftParams;
}

// What a sidecar carries beyond the first format: a sidecar written before a part existed leaves what SP-16 APP's own
// fields in the stock file gave that part.
struct Parts
{
    bool envelopeAndPressure = true, midiMixer = true;
    bool midiFx = true;    // MIDI FX1–FX3 and every pattern's MIDI FX OFF
    bool grainWave = true; // the GRAIN and WAVE knobs
};

void copyTrackExtras(const model::Track& from, model::Track& to, const Parts& parts)
{
    for (std::size_t i = 0; i < ir::kStockInserts; ++i)
        copyEffectExtras(from.insertFx[i], to.insertFx[i], false);
    if (from.insertFx.back().type != EffectType::Off)
    {
        to.insertFx.back() = from.insertFx.back();
        if (to.insertFx.back().type == EffectType::Plugin)
            to.insertFx.back().plugin.state.clear();
    }
    if (! from.name.empty())
        to.name = from.name;
    if (from.send.postFader)
        to.send.postFader = true;
    if (from.slices.gridStart != 0 || ! from.slices.grids.empty())
        to.slices = from.slices;
    if (! from.motion.empty())
        to.motion = from.motion;
    to.masterKeyFollow = from.masterKeyFollow;
    if (parts.midiFx)
        to.midiFx = from.midiFx; // MIDI FX1–FX3: the stock format has no place for them
    if (model::lfo::extendedSpeed(from.lfo.speed))
        to.lfo.speed = from.lfo.speed;
    to.lfo.destination2 = from.lfo.destination2;
    to.lfo.depth2 = from.lfo.depth2;
    to.lfo.envelopeDestination = from.lfo.envelopeDestination;
    to.lfo.envelopeDepth = from.lfo.envelopeDepth;
    to.lfo.envelopeDecay = from.lfo.envelopeDecay;
    to.lfo.aftertouchDestination = from.lfo.aftertouchDestination;
    to.lfo.aftertouchDepth = from.lfo.aftertouchDepth;
    if (parts.envelopeAndPressure)
    {
        to.ampEnv.decay = from.ampEnv.decay;
        to.ampEnv.sustain = from.ampEnv.sustain;
        to.lfo.useAftertouchMappings = from.lfo.useAftertouchMappings;
    }
    to.midi.padAftertouchMode = from.midi.padAftertouchMode;
    if (parts.midiMixer)
    {
        to.midi.mixCc = from.midi.mixCc;
        to.midi.mixValue = from.midi.mixValue;
    }
    to.midi.cc3 = from.midi.cc3;
    to.midi.cc4 = from.midi.cc4;
    to.midi.cc3Bypass = from.midi.cc3Bypass;
    to.midi.cc4Bypass = from.midi.cc4Bypass;
    to.midiScale.drumNotes = from.midiScale.drumNotes;
    if (from.midiScale.type == model::scales::kDrumMap)
        to.midiScale.type = from.midiScale.type;
    // TIME STRETCH GRAIN and WAVE: the stock file says Off; the mode and its knobs live here.
    if (from.playback.stretch == model::StretchMode::Grain || from.playback.stretch == model::StretchMode::Wave)
        to.playback.stretch = from.playback.stretch;
    if (parts.grainWave)
    {
        to.playback.grain = from.playback.grain;
        to.playback.wave = from.playback.wave;
    }
    if (from.lfo.destination.starts_with("playback.grain.") || // a GRAIN or WAVE knob has no stock LFO destination id
        from.lfo.destination.starts_with("playback.wave."))
        to.lfo.destination = from.lfo.destination;
    to.seq.probability = from.seq.probability; // step chance: no stock field
}

bool nativeLock(model::LockSlot s) noexcept // a lock slot the stock file has no place for, kept by the sidecar
{
    return (s >= model::LockSlot::Fx3P1 && s <= model::LockSlot::Fx3P6) ||
           (s >= model::LockSlot::GrainJitter && s <= model::LockSlot::GrainSpread) ||
           (s >= model::LockSlot::WavePosition && s <= model::LockSlot::WaveTone);
}

// POLYMETER: every pattern's track loops, RATE and RESET (not in the stock format).
void copyPatternLoops(const model::Scene& from, model::Scene& to)
{
    for (std::size_t i = 0; i < from.patterns.size(); ++i)
        to.patterns[i].loops = from.patterns[i].loops;
}

// FOLLOW ACTIONS: the scene's, every pattern's and every track's rule (not in the stock format).
void copyFollow(const model::Scene& from, model::Scene& to)
{
    to.follow = from.follow;
    for (std::size_t i = 0; i < from.patterns.size(); ++i)
    {
        to.patterns[i].follow = from.patterns[i].follow;
        to.patterns[i].trackFollow = from.patterns[i].trackFollow;
    }
}

// Lock end modes (LATCH, RING) have no stock field: the sidecar keeps the mode of every other lock that has one, and a
// restore gives it back to the lock the stock file holds at the same place (a lock removed or added outside hdslaveOS
// stays as the stock file has it).
void copyLockEnds(const model::Pattern& from, model::Pattern& to, bool restore)
{
    for (const auto& lock : from.locks)
    {
        if (lock.change == model::LockChange::Revert)
            continue;
        const auto* there = to.lock(lock.step, lock.track, lock.slot);
        if (! restore && there == nullptr)
            to.setLock(lock); // into the sidecar (a lock copied whole above is there already)
        else if (restore && there != nullptr)
        {
            auto kept = *there;
            kept.change = lock.change;
            to.setLock(kept);
        }
    }
}

void copySceneExtras(const model::Scene& from, model::Scene& to, const Parts& parts, bool restore = false)
{
    copyEffectExtras(from.sendFx, to.sendFx, true);
    copyEffectExtras(from.masterFx, to.masterFx, true);
    for (std::size_t i = 0; i < from.tracks.size(); ++i)
        copyTrackExtras(from.tracks[i], to.tracks[i], parts);
    for (std::size_t i = 0; i < from.patterns.size(); ++i)
    {
        auto& pattern = to.patterns[i];
        pattern.xfadeB = from.patterns[i].xfadeB;
        if (parts.midiFx)
            pattern.midiFxOff = from.patterns[i].midiFxOff;
        for (const auto& lock : from.patterns[i].locks)
            if (nativeLock(lock.slot) ||
                (lock.slot == model::LockSlot::LfoSpeed && model::lfo::extendedSpeed(lock.value)) ||
                (parts.envelopeAndPressure && (lock.slot == model::LockSlot::AmpDecay || lock.slot == model::LockSlot::AmpSustain)) ||
                lock.slot == model::LockSlot::Probability)
                pattern.setLock(lock);
        copyLockEnds(from.patterns[i], pattern, restore);
    }
}
} // namespace

Result<Bytes> makeProjectSidecar(const model::Project& project, const Node& stock, int sourceScene)
{
    auto extras = std::make_unique<model::Project>();
    extras->ribbon.aftertouch = project.ribbon.aftertouch;
    extras->ribbon.aftertouchRelease = project.ribbon.aftertouchRelease;
    const bool oneScene = sourceScene >= 0 && sourceScene < base::kScenes;
    const bool stockTiming = oneScene ? project.stockEnvelopeTiming(sourceScene) : project.origin.stockEnvelopeTiming();
    if (oneScene)
    {
        copySceneExtras(project.scenes[static_cast<std::size_t>(sourceScene)], extras->scenes.front(), Parts {});
        copyPatternLoops(project.scenes[static_cast<std::size_t>(sourceScene)], extras->scenes.front());
        copyFollow(project.scenes[static_cast<std::size_t>(sourceScene)], extras->scenes.front());
    }
    else
    {
        extras->settings.masterKey = project.settings.masterKey;
        extras->settings.sendIntoMaster = project.settings.sendIntoMaster;
        for (std::size_t i = 0; i < project.scenes.size(); ++i)
        {
            copySceneExtras(project.scenes[i], extras->scenes[i], Parts {});
            copyPatternLoops(project.scenes[i], extras->scenes[i]);
            copyFollow(project.scenes[i], extras->scenes[i]);
            extras->scenes[i].stockEnvelopeTiming = project.scenes[i].stockEnvelopeTiming;
        }
    }

    auto data = store::toCbor(*extras);
    if (stockTiming && data.asMap().empty())
        return Bytes {};
    auto fingerprint = stockFingerprint(stock);
    if (! fingerprint)
        return fingerprint.error();
    cbor::Value value(cbor::Map {});
    value.set("format", kFormat);
    value.set("stock", std::move(fingerprint.value()));
    value.set("extras", std::move(data));
    value.set("midiMixer", cbor::Value(true));
    value.set("envelopeAndPressure", cbor::Value(true));
    value.set("stockEnvelopeTiming", cbor::Value(stockTiming));
    value.set("polymeter", cbor::Value(true));
    value.set("follow", cbor::Value(true));
    value.set("midiFx", cbor::Value(true));
    value.set("grainWave", cbor::Value(true));
    value.set("plateReverb", cbor::Value(true));
    auto bytes = cbor::encode(value);
    if (bytes.size() > kMaxProjectSidecarBytes)
        return Result<Bytes>::failure("The stock project sidecar exceeds its size limit");
    return bytes;
}

Result<void> restoreProjectSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project& project)
{
    if (bytes.empty() || bytes.size() > kMaxProjectSidecarBytes)
        return Result<void>::failure("The stock project sidecar has an invalid size");
    if (hasContainerMagic(bytes))
    {
        const auto restored = restoreTristanSidecar(bytes, stock, project);
        if (! restored)
            return restored.error();
        if (restored.value() == 0)
            return Result<void>::failure("The Tristan sidecar contains no supported extensions for the matching tracks");
        return {};
    }
    auto decoded = cbor::decode(bytes);
    if (! decoded)
        return decoded.error();
    const auto* format = decoded.value().find("format");
    const auto* expected = decoded.value().find("stock");
    const auto* data = decoded.value().find("extras");
    const auto* timing = decoded.value().find("stockEnvelopeTiming");
    if (format == nullptr || format->asText() != kFormat || expected == nullptr || ! expected->isText() ||
        data == nullptr || ! data->isMap() || (timing != nullptr && ! timing->isBool()))
        return Result<void>::failure("The stock project sidecar has an unknown format");
    auto fingerprint = stockFingerprint(stock);
    if (! fingerprint)
        return fingerprint.error();
    if (fingerprint.value() != expected->asText())
    {
        const auto legacy = stockFingerprint(stock, true);
        if (! legacy || legacy.value() != expected->asText())
            return Result<void>::failure("The sidecar belongs to a different stock project state");
    }

    auto extras = std::make_unique<model::Project>();
    store::DecodeReport report;
    store::fromCbor(*data, *extras, report);
    if (! report.warnings.empty())
        return Result<void>::failure("The stock project sidecar has invalid settings");
    project.settings.masterKey = extras->settings.masterKey;
    if (extras->settings.sendIntoMaster)
        project.settings.sendIntoMaster = true;
    // Sidecars written before the port do not override newly readable Tristan fields.
    const auto flag = [&decoded](std::string_view key) {
        const auto* v = decoded.value().find(key);
        return v != nullptr && v->asBool();
    };
    const Parts parts {flag("envelopeAndPressure"), flag("midiMixer"), flag("midiFx"), flag("grainWave")};
    if (parts.envelopeAndPressure)
    {
        project.ribbon.aftertouch = extras->ribbon.aftertouch;
        project.ribbon.aftertouchRelease = extras->ribbon.aftertouchRelease;
    }
    // Older hdslaveOS sidecars were written when every project used native timing.
    project.origin.nativeEnvelopeTiming = timing == nullptr || ! timing->asBool();
    const auto* poly = decoded.value().find("polymeter"); // older sidecars leave the Tristan fields read
    const bool polymeter = poly != nullptr && poly->asBool();
    const auto* follow = decoded.value().find("follow");
    const bool follows = follow != nullptr && follow->asBool();
    for (std::size_t i = 0; i < project.scenes.size(); ++i)
    {
        copySceneExtras(extras->scenes[i], project.scenes[i], parts, true);
        if (polymeter)
            copyPatternLoops(extras->scenes[i], project.scenes[i]);
        if (follows)
            copyFollow(extras->scenes[i], project.scenes[i]);
        project.scenes[i].stockEnvelopeTiming = extras->scenes[i].stockEnvelopeTiming;
    }
    if (! flag("plateReverb"))
    {
        // Written before a track insert's "Reverb" was read as the SP-16 APP plate: such an insert in the stock file
        // is this app's own REVERB, as it was exported.
        auto plain = importTree(stock);
        if (! plain)
            return plain.error();
        for (std::size_t s = 0; s < project.scenes.size(); ++s)
            for (std::size_t t = 0; t < project.scenes[s].tracks.size(); ++t)
                for (std::size_t i = 0; i < ir::kStockInserts; ++i)
                {
                    auto& slot = project.scenes[s].tracks[t].insertFx[i];
                    if (slot.type == EffectType::PlateReverb &&
                        plain.value().project->scenes[s].tracks[t].insertFx[i].type == EffectType::PlateReverb)
                        slot.type = EffectType::Reverb;
                }
    }
    return {};
}
} // namespace services::interop::sp16
