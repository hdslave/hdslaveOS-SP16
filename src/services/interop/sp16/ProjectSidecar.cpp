#include "services/interop/sp16/ProjectSidecar.h"

#include "base/Sha256.h"
#include "model/LfoLaw.h"
#include "model/MusicTime.h"
#include "params/Params.h"
#include "services/interop/sp16/StockIR.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/store/Bundle.h"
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

constexpr std::string_view kFormat = "hdslaveOS-SP16/stock-extras/1"; // on-disk format shared with prior releases

Result<std::string> stockFingerprint(const Node& tree, model::Project& project, bool legacySwing = false)
{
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
    for (std::size_t i = ir::kStockInserts; i < from.insertFx.size(); ++i)
    {
        if (from.insertFx[i].type == EffectType::Off)
            continue;
        to.insertFx[i] = from.insertFx[i];
        if (to.insertFx[i].type == EffectType::Plugin)
            to.insertFx[i].plugin.state.clear();
    }
    to.insertOrder = base::validInsertOrder(from.insertOrder);
    to.sendB = from.sendB;
    if (! from.name.empty())
        to.name = from.name;
    if (from.send.postFader)
        to.send.postFader = true;
    if (from.slices.gridStart != 0 || ! from.slices.grids.empty())
        to.slices = from.slices;
    else
        to.slices.colours = from.slices.colours;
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
    to.lfo.envelopeAttack = from.lfo.envelopeAttack;
    to.lfo.envelopeHold = from.lfo.envelopeHold;
    to.lfo.envelopeDecay = from.lfo.envelopeDecay;
    to.lfo.aftertouchDestination = from.lfo.aftertouchDestination;
    to.lfo.aftertouchDepth = from.lfo.aftertouchDepth;
    if (parts.envelopeAndPressure)
    {
        to.ampEnv.decay = from.ampEnv.decay;
        to.ampEnv.sustain = from.ampEnv.sustain;
        to.lfo.useAftertouchMappings = from.lfo.useAftertouchMappings;
    }
    if (! from.midi.synthPreset.empty())
    {
        to.midi.synthPreset = from.midi.synthPreset;
        if (from.type == model::TrackType::As1)
            to.type = model::TrackType::As1; // the stock file represents other synth profiles as generic MIDI
    }
    to.midi.guideLabels = from.midi.guideLabels;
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
    to.midiScale.drumMapName = from.midiScale.drumMapName;
    to.midiScale.drumNames = from.midiScale.drumNames;
    if (from.midiScale.type == model::scales::kDrumMap)
        to.midiScale.type = from.midiScale.type;
    // Stock playback falls back to OFF for GRAIN and WAVE and MASTER TEMPO for TWO BAND.
    if (from.playback.stretch == model::StretchMode::Grain || from.playback.stretch == model::StretchMode::Wave ||
        from.playback.stretch == model::StretchMode::TwoBand)
        to.playback.stretch = from.playback.stretch;
    if (parts.grainWave)
    {
        to.playback.grain = from.playback.grain;
        to.playback.wave = from.playback.wave;
    }
    if (const auto* spec = params::find(from.lfo.destination);
        spec != nullptr && spec->has(params::kLfoTarget) && ! lfoId(from))
        to.lfo.destination = from.lfo.destination;
    to.seq.condition = from.seq.condition;
    to.seq.probability = from.seq.probability; // step chance: no stock field
    to.seq.gen = from.seq.gen;                 // GENERATE: no stock field
}

bool nativeLock(model::LockSlot s) noexcept // a lock slot the stock file has no place for, kept by the sidecar
{
    return s == model::LockSlot::Stretch || s == model::LockSlot::LfoPhase ||
           s == model::LockSlot::Loop || s == model::LockSlot::TriggerMode ||
           model::fxLockUnit(s) >= static_cast<int>(ir::kStockInserts) ||
           (s >= model::LockSlot::GrainJitter && s <= model::LockSlot::GrainSpread) ||
           (s >= model::LockSlot::WavePosition && s <= model::LockSlot::WaveTone);
}

bool changedLfoLock(model::LockSlot slot)
{
    using enum model::LockSlot;
    return slot == LfoSpeed || slot == LfoDepth || slot == LfoPhase || slot == Loop || slot == TriggerMode;
}

// A verified older sidecar keeps the interpretation its exporter used when saving the project.
void restoreLegacyLocks(const model::Project& old, model::Project& project, StockProjectLayout layout)
{
    const bool lfo = layout.lfo == StockLfoLayout::Legacy;
    const bool sequencer = layout.sequencer == StockSequencerLayout::Legacy;
    const auto changed = [=](model::LockSlot slot) {
        using enum model::LockSlot;
        return (lfo && changedLfoLock(slot)) ||
               (sequencer && (slot == Offset || slot == RetriggerCount || slot == RetriggerSpeed));
    };
    for (std::size_t s = 0; s < project.scenes.size(); ++s)
    {
        auto& scene = project.scenes[s];
        const auto& previous = old.scenes[s];
        if (sequencer)
            for (std::size_t t = 0; t < scene.tracks.size(); ++t)
                scene.tracks[t].seq.offset = previous.tracks[t].seq.offset;
        for (std::size_t p = 0; p < scene.patterns.size(); ++p)
        {
            auto& pattern = scene.patterns[p];
            std::erase_if(pattern.locks, [&](const auto& lock) { return changed(lock.slot); });
            for (const auto& lock : previous.patterns[p].locks)
                if (changed(lock.slot))
                    pattern.setLock(lock);
        }
    }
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
    const auto copyDevices = [](const auto& source, auto& destination) {
        destination = source;
        for (auto& device : destination)
            if (device.type == EffectType::Plugin)
                device.plugin.state.clear();
    };
    copyDevices(from.rackFx, to.rackFx);
    copyDevices(from.sendFxExtra, to.sendFxExtra);
    copyDevices(from.sendBFx, to.sendBFx);
    copyDevices(from.masterFxExtra, to.masterFxExtra);
    for (std::size_t i = 0; i < from.tracks.size(); ++i)
        copyTrackExtras(from.tracks[i], to.tracks[i], parts);
    for (std::size_t i = 0; i < from.patterns.size(); ++i)
    {
        auto& pattern = to.patterns[i];
        const auto& source = from.patterns[i];
        // Only the first 64 steps belong to the stock matrix. A short loop can still have later steps.
        if (source.length > kStepCount)
            pattern.length = source.length;
        for (std::size_t track = 0; track < source.cells.size(); ++track)
            std::copy(source.cells[track].begin() + kStepCount, source.cells[track].end(),
                      pattern.cells[track].begin() + kStepCount);
        pattern.xfadeB = source.xfadeB;
        pattern.midiPrograms = source.midiPrograms;
        if (parts.midiFx)
            pattern.midiFxOff = source.midiFxOff;
        for (const auto& lock : source.locks)
            if (lock.step >= kStepCount || nativeLock(lock.slot) ||
                (lock.slot == model::LockSlot::LfoSpeed &&
                 (model::lfo::extendedSpeed(lock.value) || lock.value != std::round(lock.value))) ||
                (parts.envelopeAndPressure && (lock.slot == model::LockSlot::AmpDecay || lock.slot == model::LockSlot::AmpSustain)) ||
                lock.slot == model::LockSlot::Probability || lock.slot == model::LockSlot::Condition)
                pattern.setLock(lock);
        copyLockEnds(source, pattern, restore);
    }
}

bool validPatterns(const model::Project& extras)
{
    for (const auto& scene : extras.scenes)
        for (const auto& pattern : scene.patterns)
        {
            if (pattern.length < 1 || pattern.length > base::kStepsPerPattern)
                return false;
            for (const auto& track : pattern.cells)
                for (std::size_t i = kStepCount; i < track.size(); ++i)
                    if (const auto& cell = track[i]; cell.trig > model::Trig::Param || cell.velocity > 127 ||
                        std::abs(cell.offset) > model::musictime::kMaxOffset)
                        return false;
            for (const auto& lock : pattern.locks)
                if (lock.step >= base::kStepsPerPattern || lock.track >= base::kTracks ||
                    lock.slot >= model::LockSlot::Count_ || lock.change > model::LockChange::Ring ||
                    ! std::isfinite(lock.value))
                    return false;
        }
    return true;
}

enum class SidecarKind { Foreign, Native, Repacked };

SidecarKind sidecarKind(std::span<const std::byte> bytes)
{
    if (bytes.empty() || bytes.size() > kMaxProjectSidecarBytes || hasContainerMagic(bytes))
        return SidecarKind::Foreign;
    const auto decoded = cbor::decode(bytes);
    const auto* format = decoded ? decoded->find("format") : nullptr;
    if (! format || format->asText() != kFormat)
        return SidecarKind::Foreign;
    const auto* repacked = decoded->find("repacked");
    return repacked && repacked->asBool() ? SidecarKind::Repacked : SidecarKind::Native;
}

Result<StockProjectLayout> restoreSettings(std::span<const std::byte> bytes, const Node& stock,
                                           model::Project& project, MigrationReport* notes, const char* source);
} // namespace

bool isDriftSidecar(std::span<const std::byte> bytes)
{
    return sidecarKind(bytes) != SidecarKind::Foreign;
}

ProjectExtras restoreProjectExtras(const Node& stock, std::span<const std::byte> sidecar, model::Project& project,
                                   MigrationReport& report)
{
    ProjectExtras result;
    const auto apply = [&](std::span<const std::byte> bytes, const char* where) {
        const auto applied = restoreSettings(bytes, stock, project, &report, where);
        report.add(Severity::Info, where, "extra settings", applied ? "restored" : "ignored",
                   applied ? "verified against the stock project" : applied.error().message, Evidence::Observed);
        if (applied)
        {
            result.layout = applied.value();
            result.restored = true;
        }
        return applied.ok();
    };
    // A repacked project still has the other app's original settings. Replaying them before the verified
    // DriftOS copy would turn cleared settings back on. Older projects without that copy layer both as before.
    const auto* extra = stock.prop(kInlineExtras);
    const auto kind = sidecarKind(sidecar);
    result.keepSidecar = ! sidecar.empty() && kind == SidecarKind::Foreign;
    const bool nativeFirst = kind == SidecarKind::Repacked || (kind == SidecarKind::Native && extra != nullptr);
    if (nativeFirst && apply(sidecar, "Project sidecar"))
        return result;
    if (extra != nullptr)
    {
        if (extra->t == Var::T::Binary && ! hasContainerMagic(extra->bin))
        {
            if (apply(extra->bin, "DriftOS inline settings"))
                return result;
        }
        else
            report.add(Severity::Info, "DriftOS inline settings", "extra settings", "ignored",
                       "invalid inline settings", Evidence::Observed);
    }
    result.restored = restoreTristanInline(stock, project, &report) > 0;
    if (! sidecar.empty() && ! nativeFirst)
        apply(sidecar, "Project sidecar");
    return result;
}

Result<Bytes> makeProjectSidecar(const model::Project& project, const Node& stock, int sourceScene,
                                 StockProjectLayout layout, bool repacked)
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
        extras->ribbon.user = project.ribbon.user;
        extras->ribbon.arp = project.ribbon.arp;
        extras->ribbon.arpRoot = project.ribbon.arpRoot;
        extras->settings.masterKey = project.settings.masterKey;
        extras->settings.sendIntoMaster = project.settings.sendIntoMaster;
        extras->midi.output.programPerPattern = project.midi.output.programPerPattern;
        for (std::size_t i = 0; i < project.scenes.size(); ++i)
        {
            copySceneExtras(project.scenes[i], extras->scenes[i], Parts {});
            copyPatternLoops(project.scenes[i], extras->scenes[i]);
            copyFollow(project.scenes[i], extras->scenes[i]);
            extras->scenes[i].stockEnvelopeTiming = project.scenes[i].stockEnvelopeTiming;
        }
    }

    auto data = store::toCbor(*extras);
    if (! repacked && layout.lfo == StockLfoLayout::Stock && layout.sequencer == StockSequencerLayout::Stock &&
        layout.mixer == StockMixerLockLayout::Stock && layout.offsets == StockOffsetLayout::Stock && stockTiming &&
        data.asMap().empty())
        return Bytes {};
    auto read = importTree(stock, {.layout = layout});
    if (! read)
        return read.error();
    auto fingerprint = stockFingerprint(stock, *read.value().project);
    if (! fingerprint)
        return fingerprint.error();
    cbor::Value value(cbor::Map {});
    value.set("format", kFormat);
    value.set("stock", std::move(fingerprint.value()));
    value.set("extras", std::move(data));
    if (repacked)
        value.set("repacked", cbor::Value(true)); // stock may later strip the inline copy
    value.set("midiMixer", cbor::Value(true));
    value.set("envelopeAndPressure", cbor::Value(true));
    value.set("stockEnvelopeTiming", cbor::Value(stockTiming));
    value.set("polymeter", cbor::Value(true));
    value.set("follow", cbor::Value(true));
    value.set("stripBanks", cbor::Value(! oneScene));
    value.set("midiFx", cbor::Value(true));
    value.set("grainWave", cbor::Value(true));
    value.set("plateReverb", cbor::Value(true));
    value.set("loopVelocity", cbor::Value(true));
    if (layout.lfo == StockLfoLayout::Stock)
        value.set("stockLfoLayout", cbor::Value(true));
    if (layout.sequencer == StockSequencerLayout::Stock)
        value.set("stockSequencerLayout", cbor::Value(true));
    if (layout.mixer == StockMixerLockLayout::Stock)
        value.set("stockMixerLockLayout", cbor::Value(true));
    if (layout.offsets == StockOffsetLayout::Stock)
        value.set("stockOffsetUnits", cbor::Value(true));
    auto bytes = cbor::encode(value);
    if (bytes.size() > kMaxProjectSidecarBytes)
        return Result<Bytes>::failure("The stock project sidecar exceeds its size limit");
    return bytes;
}

Result<StockProjectLayout> restoreProjectSidecar(std::span<const std::byte> bytes, const Node& stock,
                                                 model::Project& project, MigrationReport* notes)
{
    return restoreSettings(bytes, stock, project, notes, "Project sidecar");
}

namespace
{
Result<StockProjectLayout> restoreSettings(std::span<const std::byte> bytes, const Node& stock,
                                           model::Project& project, MigrationReport* notes, const char* source)
{
    using Outcome = Result<StockProjectLayout>;
    if (bytes.empty() || bytes.size() > kMaxProjectSidecarBytes)
        return Outcome::failure("The stock project sidecar has an invalid size");
    if (hasContainerMagic(bytes))
    {
        const auto restored = restoreTristanSidecar(bytes, stock, project, notes);
        if (! restored)
            return restored.error();
        if (restored.value() == 0)
            return Outcome::failure("The EMBER16 sidecar contains no supported extensions for the matching tracks");
        return StockProjectLayout {};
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
        return Outcome::failure("The stock project sidecar has an unknown format");
    const auto flag = [&decoded](std::string_view key) {
        const auto* v = decoded.value().find(key);
        return v != nullptr && v->asBool();
    };
    StockProjectLayout layout {
        flag("stockLfoLayout") ? StockLfoLayout::Stock : StockLfoLayout::Legacy,
        flag("stockSequencerLayout") ? StockSequencerLayout::Stock : StockSequencerLayout::Legacy,
        flag("stockMixerLockLayout") ? StockMixerLockLayout::Stock : StockMixerLockLayout::Legacy,
        flag("stockOffsetUnits") ? StockOffsetLayout::Stock : StockOffsetLayout::Halved,
    };
    // Some writers already followed LOOP before they marked that convention. Try the current reading first.
    // The older default is only for checking an unmarked file's hash, never for playback.
    auto read = importTree(stock, {.layout = layout});
    if (! read)
        return read.error();
    auto fingerprint = stockFingerprint(stock, *read.value().project);
    if (! fingerprint)
        return fingerprint.error();
    if (fingerprint.value() != expected->asText())
    {
        if (! decoded->find("loopVelocity"))
        {
            read = importTree(stock, {.layout = layout, .legacyLoopVelocity = true});
            if (! read)
                return read.error();
            fingerprint = stockFingerprint(stock, *read->project);
            // The old swing conversion maps every rate above 50 to zero. The first new marker after
            // the swing correction was midiMixer. Later writers must never match through that conversion.
            if (fingerprint && fingerprint.value() != expected->asText() && ! decoded->find("midiMixer") &&
                ! decoded->find("plateReverb") && ! decoded->find("stockOffsetUnits"))
                fingerprint = stockFingerprint(stock, *read->project, true);
        }
        if (! fingerprint || fingerprint.value() != expected->asText())
            return Outcome::failure("The sidecar belongs to a different stock project state");
    }

    auto extras = std::make_unique<model::Project>();
    store::DecodeReport report;
    store::fromCbor(*data, *extras, report);
    // A newer enum value can fall back without rejecting the other, verified settings.
    if (report.damaged > 0 || ! validPatterns(*extras))
        return Outcome::failure("The stock project sidecar has invalid settings");
    // A sidecar written before 13 is checked against that importer's halved OFF SET, but the project keeps 1/48 step,
    // as a new import reads it (an earlier release's 1/24-step export values doubled); a rebased sidecar says Stock.
    if (layout.lfo == StockLfoLayout::Legacy || layout.sequencer == StockSequencerLayout::Legacy)
    {
        std::unique_ptr<model::Project> reread; // the same reading with OFF SET in 1/48 step
        if (layout.offsets == StockOffsetLayout::Halved)
        {
            auto r = importTree(stock, {.layout = {layout.lfo, layout.sequencer, layout.mixer}});
            if (! r)
                return r.error();
            reread = std::move(r.value().project);
        }
        restoreLegacyLocks(reread ? *reread : *read.value().project, project, layout);
    }
    layout.offsets = StockOffsetLayout::Stock;
    // An earlier release's sidecar is checked against its reading of slots 13 and 15, but the project keeps the unit's
    // (VOLUME, SEND AMOUNT), as an older import does when it opens (store::openBundle): the end modes the sidecar keeps
    // for those locks move with them (its tracks' types are the stock file's), and a rebased sidecar says Stock.
    if (layout.mixer == StockMixerLockLayout::Legacy)
        for (std::size_t i = 0; i < extras->scenes.size(); ++i)
            store::swapStockMixerLocks(extras->scenes[i], read.value().project->scenes[i]);
    layout.mixer = StockMixerLockLayout::Stock;
    project.settings.masterKey = extras->settings.masterKey;
    if (extras->settings.sendIntoMaster)
        project.settings.sendIntoMaster = true;
    project.midi.output.programPerPattern = extras->midi.output.programPerPattern;
    // Sidecars written before the port do not override newly readable Tristan fields.
    if (flag("stripBanks"))
    {
        project.ribbon.user = extras->ribbon.user;
        project.ribbon.arp = extras->ribbon.arp;
        project.ribbon.arpRoot = extras->ribbon.arpRoot;
    }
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
    if (notes != nullptr)
        for (const auto& w : report.warnings)
        {
            const auto colon = w.find(": ");
            const auto what = colon == std::string::npos ? w : w.substr(colon + 2);
            notes->add(Severity::Lost, std::string(source) + " › " + w.substr(0, colon), what,
                       what.starts_with("unknown value") ? "the default" : "—",
                       "a value this version does not know (a newer version's)", Evidence::Observed);
        }
    return layout;
}
} // namespace
} // namespace services::interop::sp16
