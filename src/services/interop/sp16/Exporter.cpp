#include "services/interop/sp16/Exporter.h"

#include "model/LfoLaw.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockIR.h"
#include "services/interop/sp16/StockNames.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace services::interop::sp16
{
namespace
{
using namespace names;
using model::LockSlot;
using model::TrackType;
constexpr auto Fw = Evidence::Firmware, Ob = Evidence::Observed, Doc = Evidence::Documented, As = Evidence::Assumed;
const std::string kArrow = " › ";

ir::I i64(std::int64_t v) { return ir::I(v); }

// `name` with `prefix` when the original's value had it, or (no original value) when real files use it.
std::string styled(std::string_view name, std::string_view prefix, const ir::S& original, bool observedPrefixed)
{
    const bool pre = original ? original->starts_with(prefix) : observedPrefixed;
    return pre ? std::string(prefix) + std::string(name) : std::string(name);
}

struct Ctx
{
    MigrationReport& r;
    void lost(const std::string& path, std::string model, std::string written, std::string rule, Evidence e)
    {
        r.add(Severity::Lost, path, std::move(model), std::move(written), std::move(rule), e);
    }
    void approx(const std::string& path, std::string model, std::string written, std::string rule, Evidence e)
    {
        r.add(Severity::Approx, path, std::move(model), std::move(written), std::move(rule), e);
    }
    void info(const std::string& path, std::string model, std::string written, std::string rule, Evidence e)
    {
        r.add(Severity::Info, path, std::move(model), std::move(written), std::move(rule), e);
    }
};

bool isMidi(TrackType t) { return t == TrackType::Midi || t == TrackType::As1; }

// The original track's kind as the importer reads it (the lock slots' meanings follow it).
bool irMidi(const std::optional<ir::Track>& t)
{
    if (! t || ! t->props.trackMode)
        return false;
    std::string_view m = *t->props.trackMode;
    if (m.starts_with("TrackMode_"))
        m.remove_prefix(10);
    return m == "Midi" || m == "Instrument";
}

std::int64_t packed(int hi, int lo) { return (static_cast<std::int64_t>(hi) << 16) | lo; } // lint-ok: a 16-bit half

// ── effects ──────────────────────────────────────────────────────────────────────────────────────────────────────
// The effects from tristantinus's SP-16 APP (DriftOS's track inserts): their names, "" for every other type.
std::string_view sp16AppEffectName(model::EffectType t) noexcept
{
    switch (t)
    {
        case model::EffectType::RingMod: return "RING MOD";
        case model::EffectType::Tremolo: return "TREMOLO";
        case model::EffectType::AutoPan: return "AUTO PAN";
        case model::EffectType::AutoWah: return "AUTO WAH";
        case model::EffectType::Limiter: return "LIMITER";
        case model::EffectType::ChannelEq: return "CHANNEL EQ";
        case model::EffectType::Transient: return "TRANSIENT";
        case model::EffectType::TapeEcho: return "TAPE ECHO";
        case model::EffectType::ParametricEqFour: return "PARAMETRIC EQ";
        case model::EffectType::PlateReverb: return "PLATE REVERB";
        default: return {};
    }
}

void effectToIr(Ctx& c, const model::EffectSlot& in, ir::Effect& out, const std::string& path, bool insert)
{
    const ir::Effect orig = out;
    std::string_view freesp16Effect;
    switch (in.type)
    {
    case model::EffectType::VintagePitch:
        freesp16Effect = "VINTAGE PITCH";
        break;
    case model::EffectType::StereoImager:
        freesp16Effect = "STEREO IMAGER";
        break;
    case model::EffectType::FreqShifter:
        freesp16Effect = "FREQ SHIFTER";
        break;
    case model::EffectType::Resonator:
        freesp16Effect = "RESONATOR";
        break;
    case model::EffectType::ReverseReverb:
        freesp16Effect = "REVERSE REVERB";
        break;
    case model::EffectType::PingPong:
        freesp16Effect = "PING PONG DELAY";
        break;
    default:
        break;
    }
    if (! freesp16Effect.empty())
    {
        c.lost(path + ".effectType", std::string(freesp16Effect), "Off", "effect has no stock counterpart", As);
        out.type = "Off";
    }
    else if (in.type == model::EffectType::AnalogFilterControl)
    {
        c.lost(path + ".effectType", "ANALOG FILTER CTRL", "Off", "the stock sampler has no filter controller insert", As);
        out.type = "Off";
    }
    else if (insert && in.type == model::EffectType::PlateReverb)
    {
        // A track insert's "Reverb" is the SP-16 APP plate (the importer reads it so): the plate keeps that name and
        // its knobs, and the REVERB has no insert spelling left.
        out.type = styled(*spelling(model::EffectType::Reverb, kEffects), "FxType_", orig.type, true);
    }
    else if (insert && in.type == model::EffectType::Reverb)
    {
        c.lost(path + ".effectType", "REVERB", "Off", "a track insert's Reverb is read as PLATE REVERB", Doc);
        out.type = "Off";
    }
    else if (const auto name = sp16AppEffectName(in.type); ! name.empty())
    {
        c.lost(path + ".effectType", std::string(name), "Off", "an EMBER16 effect (no stock counterpart)", As);
        out.type = "Off";
    }
    else if (! insert && (in.type == model::EffectType::InsertDelay || in.type == model::EffectType::Ducker))
    {
        const auto busName = in.type == model::EffectType::InsertDelay ? "DELAY" : "DUCKER";
        c.lost(path + ".effectType", busName, "Off", "the stock bus cannot run this insert", As);
        out.type = "Off";
    }
    else if (in.type == model::EffectType::Plugin)
    {
        c.lost(path + ".effectType", "PLUGIN", "Off", "a hosted CLAP effect (no stock counterpart)", As);
        out.type = "Off";
    }
    else if (in.type == model::EffectType::Off)
        out.type = orig.type && (*orig.type == "Off" || *orig.type == "None") ? *orig.type : std::string("Off");
    else
        out.type = styled(*spelling(in.type, kEffects), "FxType_", orig.type, true);
    // [name, value] × 6: the original's names, else "None".
    std::vector<Var> pairs;
    for (std::size_t k = 0; k < in.params.size(); ++k)
    {
        Var name = Var::ofString("None");
        if (orig.params && orig.params->a.size() == in.params.size() && orig.params->a[k].t == Var::T::Array &&
            orig.params->a[k].a.size() == 2)
            name = orig.params->a[k].a[0];
        pairs.push_back(Var::ofArray({name, Var::ofDouble(in.params[k])}));
    }
    out.params = Var::ofArray(std::move(pairs));
    out.sync = in.sync;
    out.lookAhead = orig.lookAhead || in.lookAhead ? ir::B(in.lookAhead) : ir::B {};
    if (insert || ! orig.bypass)
        out.bypass = insert ? in.bypass : false; // Send/Master: the stock never reads bBypass (FX-046)

    // Options: the observed strings, or the documented ints when the original used those.
    const bool asInts = (orig.type1 || orig.type2) && ! orig.option1 && ! orig.option2;
    if (asInts)
    {
        out.type1 = i64(in.type1);
        out.type2 = i64(in.type2);
        return;
    }
    auto option = [&](int which, int v) -> ir::S
    {
        std::optional<std::string_view> s;
        switch (in.type)
        {
            case model::EffectType::MultiModeFilter: s = which == 1 ? spelling(v, kMmf1) : spelling(v, kMmf2); break;
            case model::EffectType::LoFi: s = which == 1 ? spelling(v, kLoFi1) : spelling(v, kLoFi2); break;
            case model::EffectType::ParametricEq2: s = spelling(v, kEqBand); break;
            case model::EffectType::Ducker:
                if (which == 1)
                    return "SourceTrack" + std::to_string(std::clamp(v, 0, base::kTracks - 1) + 1);
                break;
            default: break;
        }
        if (s)
            return std::string(*s);
        const auto& keep = which == 1 ? orig.option1 : orig.option2;
        return keep ? keep : ir::S("FilterTypeOff"); // the effect has no such option: the original's string stays
    };
    out.option1 = option(1, in.type1);
    out.option2 = option(2, in.type2);
}

// ── tracks ───────────────────────────────────────────────────────────────────────────────────────────────────────
struct Samples
{
    const model::Project& project;
    const ExportOptions& options;
    std::optional<std::string> url(const std::string& id) const
    {
        const auto* ref = project.sample(id);
        if (options.sampleUrl)
            return ref != nullptr ? options.sampleUrl(*ref) : std::nullopt;
        if (id.starts_with("sp16:"))
            return id.substr(5);
        return std::nullopt;
    }
};

Var scaleVar(int type, const ir::V& orig)
{
    if (orig && orig->t != Var::T::String)
        return Var::ofInt(type);
    const auto k = static_cast<std::size_t>(std::clamp(type, 0, static_cast<int>(std::size(kScales)) - 1));
    return Var::ofString(std::string(kScales[k]));
}

double envNorm(double fraction, double steps, Ctx& c, const std::string& path, const char* what)
{
    // Stock: k/127, 127 = 1 (on HOLD/RELEASE: INFINITY). The model: attack k/127, hold/release k/128 (128 = INFINITY).
    const auto k = std::lround(fraction * steps);
    if (steps == 128.0 && k >= 128)
        return 1.0;
    if (steps == 128.0 && k == 127)
    {
        c.approx(path, std::string(what) + " 127", "126", "the stock has 127 steps and INFINITY", Fw);
        return 126.0 / 127.0;
    }
    return static_cast<double>(std::clamp<long>(k, 0, 127)) / 127.0;
}

// halvedOffsets: as patternSteps.
void trackToIr(Ctx& c, const model::Track& in, const model::Track* baseline, ir::Track& out, const Samples& samples,
               const std::string& path, bool halvedOffsets)
{
    const ir::Track orig = out;
    auto& tp = out.props;
    const char* mode = in.type == TrackType::Thru ? "Thru" : isMidi(in.type) ? "Midi" : "Sample";
    if (in.type == TrackType::Plugin)
        c.lost(path + ".trackMode", "PLUGIN", "Sample", "no stock counterpart (the plug-in stays in the DriftOS project)", As);
    tp.trackMode = styled(mode, "TrackMode_", orig.props.trackMode, false);
    if (in.triggerMode == model::TriggerMode::Toggle)
        c.lost(path + ".triggerMode", "TOGGLE", "OneShot", "TOGGLE has no stock counterpart", As);
    tp.triggerMode = styled(*spelling(in.triggerMode == model::TriggerMode::Toggle ? model::TriggerMode::OneShot
                                                                                   : in.triggerMode,
                                      kTriggerModes),
                            "TriggerMode_", orig.props.triggerMode, false);
    tp.chokeGroup = std::clamp(in.chokeGroup, 0, kStockChokeGroups) - 1;
    tp.volume = in.volume;
    tp.pan = in.pan;
    tp.solo = in.solo;
    tp.mute = in.mute;
    tp.colour = in.colour;
    tp.instrument = in.category.empty() ? std::string("Off") : in.category;
    if (orig.props.assignableOutCh) // the routing table holds the output; TrackData only where the original had it
        tp.assignableOutCh = std::string(*spelling(in.output, kOutputs));
    if (in.muteMode != model::MuteMode::Sound)
        c.lost(path + ".muteMode", "STEPS", "", "STEPS mute has no stock counterpart", As);
    if (! in.name.empty())
        c.lost(path + ".name", "\"" + in.name + "\"", "", "the stock has no track names", Doc);
    if (in.type == TrackType::Thru && (in.inputSource != 0 || in.thruBypass))
        c.lost(path + ".inputSource", std::to_string(in.inputSource), "", "THRU input settings not in the stock file",
               As);
    if (! in.motion.empty())
        c.lost(path + ".motion", std::to_string(in.motion.size()) + " lanes", "", "motion lanes have no stock counterpart", As);

    auto& pb = out.playback ? *out.playback : out.playback.emplace();
    pb.start = in.playback.start;
    pb.loopStart = in.playback.loopStart;
    pb.length = in.playback.length;
    pb.loop = in.playback.loop;
    pb.reverse = in.playback.reverse;
    pb.pitchCent = in.playback.pitchCents;
    {
        const bool longForm = orig.playback && orig.playback->stretchMode &&
                              (*orig.playback->stretchMode == "MasterTempo" || *orig.playback->stretchMode == "Resample");
        const auto s = in.playback.stretch;
        const bool native = s == model::StretchMode::Grain || s == model::StretchMode::Wave; // the sidecar's modes
        pb.stretchMode = s == model::StretchMode::Off || native ? std::string("Off")
                         : model::usesMasterTempo(s)             ? std::string(longForm ? "MasterTempo" : "MT")
                                                                : std::string(longForm ? "Resample" : "RS");
        if (s == model::StretchMode::TwoBand)
            c.lost(path + kArrow + "PlaybackData.stretchMode", "TWO BAND", *pb.stretchMode,
                   "TIME STRETCH TWO BAND uses the native sidecar", As);
        if (native)
            c.lost(path + kArrow + "PlaybackData.stretchMode", s == model::StretchMode::Grain ? "GRAIN" : "WAVE", "Off",
                   s == model::StretchMode::Grain ? "TIME STRETCH GRAIN uses the native sidecar"
                                                  : "TIME STRETCH WAVE uses the native sidecar",
                   As);
    }
    pb.bypass = in.playback.bypass;
    if (in.playback.sample.empty())
        pb.url = std::string();
    else if (auto u = samples.url(in.playback.sample))
        pb.url = *u;
    else
    {
        const auto* ref = samples.project.sample(in.playback.sample);
        c.lost(path + kArrow + "PlaybackData.audioSourceUrl", ref != nullptr ? ref->name : in.playback.sample, "",
               "sample not on the stock disk", Doc);
        pb.url = std::string();
    }

    auto& e = out.ampEnv ? *out.ampEnv : out.ampEnv.emplace();
    const auto ep = path + kArrow + "AmpEnvelopeData.";
    e.attack = envNorm(in.ampEnv.attack, 127.0, c, ep + "attackNorm", "ATTACK");
    e.hold = envNorm(in.ampEnv.hold, 128.0, c, ep + "holdNorm", "HOLD");
    e.release = envNorm(in.ampEnv.release, 128.0, c, ep + "releaseNorm", "RELEASE");
    e.volume = in.ampEnv.volume;
    e.sync = in.ampEnv.sync;
    e.velocitySensitive = in.ampEnv.velocitySensitive;
    e.retrigger = in.ampEnv.retrigger;
    e.attackCurve = std::string(*spelling(in.ampEnv.attackCurve, kCurves));
    e.releaseCurve = std::string(*spelling(in.ampEnv.releaseCurve, kCurves));
    e.bypass = in.ampEnv.bypass;
    if (in.ampEnv.decay != 0 || in.ampEnv.sustain != 0)
        c.lost(ep + "DECAY/SUSTAIN", "amp decay settings", "", "amp decay uses the native project format", As);

    auto& sq = out.seq ? *out.seq : out.seq.emplace();
    sq.retriggerCount = in.seq.retriggerCount;
    {
        constexpr int kDenominators[] = {8, 6, 4, 3, 2, 1};
        const int idx = std::clamp(in.seq.retriggerSpeed, 0, 5);
        const auto o = orig.seq && orig.seq->retriggerSpeed ? asInt(*orig.seq->retriggerSpeed) : std::nullopt;
        sq.retriggerSpeed = o && *o >= 0 && *o <= 5 ? Var::ofInt(idx)
                                                    : Var::ofInt(static_cast<std::int32_t>(packed(1, kDenominators[idx])));
    }
    // 1/48 step, as the unit counts it. An OFF SET that still holds an earlier import's halved reading keeps the
    // original's value, odd ones included (as the exporters before 13 kept it).
    {
        const std::int64_t o = in.seq.offset;
        const ir::I was = orig.seq ? orig.seq->offset : ir::I {};
        sq.offset = halvedOffsets && was && o % 2 == 0 && *was / 2 == o / 2 ? *was : o;
    }
    {
        const bool asString = orig.seq && orig.seq->stepShiftArea && orig.seq->stepShiftArea->t == Var::T::String;
        const int area = in.seq.stepShiftArea != 0 ? 1 : 0; // any int a native file holds, as STEP SHIFT reads it
        sq.stepShiftArea = asString ? Var::ofString(std::string(*spelling(area, kShiftAreas))) : Var::ofInt(area);
    }
    sq.transpose = in.seq.transpose;

    auto& sl = out.slice ? *out.slice : out.slice.emplace();
    const bool editedGrid =
        baseline ? in.slices.grids != baseline->slices.grids || in.slices.gridStart != baseline->slices.gridStart
                 : ! in.slices.grids.empty() || in.slices.gridStart != 0;
    if (editedGrid)
        c.lost(path + kArrow + "SliceData.grids", "custom slice grid", "",
               "custom slice edits use the native sidecar", Ob);
    if (! sl.grids)
        sl.grids = Var::ofArray({});
    sl.gridCount = in.slices.gridCount;
    sl.windowOffset = in.slices.padOffset.value_or(in.slices.windowOffset);

    auto& sc = out.scale ? *out.scale : out.scale.emplace();
    sc.type = scaleVar(in.padScale.type, orig.scale ? orig.scale->type : ir::V {});
    sc.keyShift = in.padScale.keyShift;
    sc.windowOffset = in.padScale.windowOffset;

    auto& ms = out.midiScale ? *out.midiScale : out.midiScale.emplace();
    const bool drumMap = in.midiScale.type == model::scales::kDrumMap;
    ms.type = scaleVar(drumMap ? 0 : in.midiScale.type, orig.midiScale ? orig.midiScale->type : ir::V {});
    if (drumMap)
        c.lost(path + kArrow + "DRUM MAP", "assigned drum notes", "Chromatic", "DRUM MAP uses the native sidecar", As);
    ms.position = kStockMidiAreaOrigin +
                  model::scales::midiFirstPadDegree(in.midiScale.position, in.midiScale.degreeOffset);
    ms.rootNote = in.midiScale.rootNote;

    for (std::size_t k = 0; k < out.insertFx.size(); ++k)
    {
        auto& fx = out.insertFx[k] ? *out.insertFx[k] : out.insertFx[k].emplace();
        effectToIr(c, in.insertFx[k], fx, path + kArrow + "FX" + std::to_string(k + 1), true);
    }
    for (std::size_t k = out.insertFx.size(); k < in.insertFx.size(); ++k)
        if (in.insertFx[k].type != model::EffectType::Off)
            c.lost(path + kArrow + "FX" + std::to_string(k + 1), "active insert", "",
                   "stock projects have two insert slots", As);
    if (base::validInsertOrder(in.insertOrder) != base::kDefaultInsertOrder)
        c.lost(path + kArrow + "Device order", "custom order", "", "device order uses the native sidecar", As);
    auto& sd = out.send ? *out.send : out.send.emplace();
    sd.channel = in.send.channel;
    sd.amount = in.send.amount;
    if (in.send.postFader)
        c.lost(path + kArrow + "SendData.tap", "POST", "PRE", "the post-fader send uses the native sidecar", As);
    if (! in.motion.empty())
        c.lost(path + kArrow + "Motion", "recorded lanes", "", "recorded motion uses the native sidecar", As);

    auto& l = out.lfo ? *out.lfo : out.lfo.emplace();
    const auto lp = path + kArrow + "LfoData.";
    const double speed = model::lfo::extendedSpeed(in.lfo.speed) ? 0.0 : in.lfo.speed;
    if (model::lfo::extendedSpeed(in.lfo.speed))
        c.lost(lp + "speed", in.lfo.speed == model::lfo::kSteps512 ? "512" : "256", "128",
               "long LFO divisions use the native sidecar", As);
    l.speed = orig.lfo && orig.lfo->speed && *orig.lfo->speed > 1.0 ? speed : speed / 127.0;
    l.depth = in.lfo.depth;
    l.phaseOffset = in.lfo.phaseOffset;
    if (in.lfo.destination.empty())
        l.destination = 0;
    else if (const auto id = lfoId(in))
        l.destination = *id;
    else
    {
        c.lost(lp + "destination", in.lfo.destination, "0", "no stock destination id known for it", Doc);
        l.destination = 0;
    }
    l.shape = std::string(*spelling(in.lfo.shape, kShapes));
    if (! in.lfo.destination2.empty())
        c.lost(lp + "destination2", in.lfo.destination2, "", "second LFO routing uses the native project format", As);
    if (! in.lfo.envelopeDestination.empty())
        c.lost(lp + "envelopeDestination", in.lfo.envelopeDestination, "", "envelope routing uses the native project format", As);
    if (! in.lfo.aftertouchDestination.empty())
        c.lost(lp + "aftertouchDestination", in.lfo.aftertouchDestination, "", "pad pressure routing uses the native project format", As);
    if (in.lfo.useAftertouchMappings)
        c.lost(lp + "AT MAPPINGS", "enabled", "", "pad pressure mappings use the native project format", As);
    l.triggerMode = std::string(*spelling(in.lfo.triggerMode, kLfoTriggerModes));
    {
        // Observed: "Pad", "Full" (STEP); FULL & HALF assumed "FullAndHalf"; the spec's "Step"/"Both" when the
        // original used those.
        const bool spec = orig.lfo && orig.lfo->triggerOn &&
                          (*orig.lfo->triggerOn == "Step" || *orig.lfo->triggerOn == "Both");
        const auto t = in.lfo.triggerOn;
        l.triggerOn = t == model::LfoTriggerOn::Pad    ? std::string("Pad")
                      : t == model::LfoTriggerOn::Step ? std::string(spec ? "Step" : "Full")
                                                       : std::string(spec ? "Both" : "FullAndHalf");
    }
    l.sync = in.lfo.sync;
    l.randomStart = in.lfo.randomSeedCount;
    l.bypass = in.lfo.bypass;

    // MIDI (every track holds it, as the stock).
    const auto& m = in.midi;
    if (m.padAftertouchMode != 0)
        c.lost(path + kArrow + "AT MODE", "pad pressure enabled", "", "live pad pressure uses the native project format", As);
    auto& n = out.midiNote ? *out.midiNote : out.midiNote.emplace();
    n.note1 = m.notes[0];
    n.note2 = m.notes[1];
    n.note3 = m.notes[2];
    n.note4 = m.notes[3];
    n.velocity = m.velocity;
    n.length = orig.midiNote && orig.midiNote->length && orig.midiNote->length->t == Var::T::Double
                   ? Var::ofDouble(m.length)
                   : Var::ofInt(static_cast<std::int32_t>(std::lround(m.length * 4.0))); // quarter steps (assumed)
    if (orig.midiNote && orig.midiNote->bypass)
        n.bypass = m.noteBypass;
    else if (m.noteBypass)
        n.bypass = true;

    auto& c1 = out.cc1 ? *out.cc1 : out.cc1.emplace();
    c1.bypass = m.cc1Bypass;
    // A 0–16383 encoding where the original used one (assumed, plan §17), else −8192…8191.
    const bool offset = orig.cc1 && orig.cc1->pitchBend && *orig.cc1->pitchBend > 8191;
    c1.pitchBend = offset ? m.pitchBend + 8192 : m.pitchBend;
    c1.pitchBendActive = m.pitchBendActive;
    c1.aftertouch = m.aftertouch;
    c1.aftertouchActive = m.aftertouchActive;
    for (std::size_t k = 0; k < m.cc1.size(); ++k)
    {
        c1.number[k + 2] = m.cc1[k].cc;
        c1.value[k + 2] = m.cc1[k].value;
        c1.active[k + 2] = m.cc1[k].active;
    }
    auto& c2 = out.cc2 ? *out.cc2 : out.cc2.emplace();
    c2.bypass = m.cc2Bypass;
    for (std::size_t k = 0; k < m.cc2.size(); ++k)
    {
        c2.number[k] = m.cc2[k].cc;
        c2.value[k] = m.cc2[k].value;
        c2.active[k] = m.cc2[k].active;
    }
    auto& o = out.midiOther ? *out.midiOther : out.midiOther.emplace();
    if (in.type == TrackType::As1 && ! in.usesAs1())
        c.lost(path + kArrow + "Synth preset", m.synthPreset, "MIDI", "the preset name and CC3/CC4 use the project sidecar", As);
    o.bankMsb = m.bankMsb;
    o.bankLsb = m.bankLsb;
    o.program = m.program;
    auto& mm = out.midiMode ? *out.midiMode : out.midiMode.emplace();
    mm.mode = in.usesAs1() ? 1 : isMidi(in.type) ? 0 : -1;
}

// ── patterns ─────────────────────────────────────────────────────────────────────────────────────────────────────
struct Tally
{
    std::map<std::pair<bool, int>, int> noSlot; // (midi kind, LockSlot) → locks the stock cannot hold
    int changes = 0, cellExtras = 0, clamped = 0, sampleVelocity = 0;
};

model::Trig trigOf(const StepRecord& rec)
{
    if (rec.programmed())
        return rec.typeFlags == 11 ? model::Trig::Half : rec.typeFlags == 8 ? model::Trig::Param : model::Trig::Full;
    return rec.typeFlags == 8 && rec.hasLocks() ? model::Trig::Param : model::Trig::Off;
}

bool covered(std::span<const LockRule> rules, LockSlot s)
{
    if (s >= LockSlot::Fx1P1 && s <= LockSlot::Fx2P6)
        return true;
    return std::any_of(rules.begin(), rules.end(), [&](const LockRule& r) { return r.target == s; });
}

void setWord(LockWord& w, std::int64_t v, Tally& tally)
{
    constexpr std::int64_t lo = -(1 << 21) + 1, hi = (1 << 21) - 1; // −32768 is the "no lock" sentinel
    auto c = std::clamp(v, lo, hi);
    if (c == kNoLockValue)
        c = kNoLockValue + 1;
    if (c != v)
        ++tally.clamped;
    w.value22 = static_cast<std::int32_t>(c);
    w.empty = false;
}

void clearWord(LockWord& w)
{
    if (! w.empty)
        w = LockWord::none(w.idx);
}

// halvedOffsets: an importer before 13 read the original's OFFSET locks halved (1/24 step) and opening doubled them.
Var patternSteps(const model::Pattern& in, const model::Pattern* baseline, const model::Scene& scene, const ir::Scene* origScene,
                 const ir::Pattern* origPat, int origVersion, bool preserveOpaqueMidiSequence, bool halvedOffsets,
                 Tally& tally)
{
    std::vector<StepRecord> recs;
    if (origPat && origPat->steps && origPat->steps->t == Var::T::Binary)
        if (auto r = readSteps(origPat->steps->bin, origVersion))
            recs = std::move(r.value());
    if (recs.size() != static_cast<std::size_t>(kStepCount * kTrackCount))
        recs.assign(static_cast<std::size_t>(kStepCount * kTrackCount), StepRecord::emptyRecord());

    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        const bool midi = isMidi(track.type);
        const bool wasMidi = origScene ? irMidi(origScene->tracks[static_cast<std::size_t>(t)]) : midi;
        const auto rules = midi ? midiLockRules() : sampleLockRules();
        for (int step = 0; step < kStepCount; ++step)
        {
            auto& rec = recs[recordIndex(step, t)];
            const auto& cell = in.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)];
            if (midi != wasMidi) // another kind: the old slot meanings do not apply
                for (auto& w : rec.slots)
                    clearWord(w);
            if (trigOf(rec) != cell.trig)
            {
                if (cell.trig == model::Trig::Off)
                {
                    rec.trigger = kEmptyTrigger;
                    rec.value2 = kEmptyValue2;
                    rec.typeFlags = kEmptyTypeFlags;
                }
                else
                {
                    rec.trigger = t;
                    rec.value2 = step;
                    rec.typeFlags = cell.trig == model::Trig::Half ? 11 : cell.trig == model::Trig::Param ? 8 : 15;
                }
            }
            if (! midi && cell.velocity != 127)
                ++tally.sampleVelocity;
            if (cell.offset != 0 || cell.retrig != 0)
                ++tally.cellExtras;

            // Editing one step re-encodes the entire matrix. Preserve an untouched lock's raw word even if
            // its imported value was clamped or rounded, including any high word paired with it.
            const auto unchanged = [&](const LockWord& word, const model::StepLock& lock) {
                if (word.empty || baseline == nullptr || midi != wasMidi)
                    return false;
                const auto* before = baseline->lock(step, t, lock.slot);
                return before && before->value == lock.value;
            };
            for (const auto& rule : rules)
            {
                auto& w = rec.slots[static_cast<std::size_t>(rule.slot)];
                if (rule.codec == LockCodec::MidiVelocity)
                {
                    if (const auto* lk = in.lock(step, t, rule.target))
                    {
                        if (lk->change != model::LockChange::Revert)
                            ++tally.changes;
                        if (! unchanged(w, *lk))
                            setWord(w, std::llround(lk->value), tally);
                    }
                    else if (cell.velocity != 127)
                        setWord(w, cell.velocity, tally);
                    else
                        clearWord(w);
                    continue;
                }
                const auto* lk = in.lock(step, t, rule.target);
                if (lk == nullptr)
                {
                    // Older native imports never read these MIDI words. An absent lock there is not a deletion.
                    if (preserveOpaqueMidiSequence && midi && wasMidi && rule.slot >= 10 && rule.slot <= 12)
                        continue;
                    // A high part goes with its low word only: alone (a word freesp16 does not read) it stays.
                    if (rule.highSlot >= 0 && ! w.empty)
                        clearWord(rec.slots[static_cast<std::size_t>(rule.highSlot)]);
                    clearWord(w);
                    continue;
                }
                if (lk->change != model::LockChange::Revert)
                    ++tally.changes;
                if (unchanged(w, *lk))
                    continue;
                const double v = lk->value;
                switch (rule.codec)
                {
                    case LockCodec::Raw: setWord(w, std::llround(v), tally); break;
                    case LockCodec::Cents: setWord(w, std::llround(v * 100.0), tally); break;
                    case LockCodec::Frames:
                    {
                        const auto total = std::max<std::int64_t>(0, std::llround(v));
                        setWord(w, total % kFrameBase, tally);
                        auto& high = rec.slots[static_cast<std::size_t>(rule.highSlot)];
                        if (total / kFrameBase > 0)
                            setWord(high, total / kFrameBase, tally);
                        else
                            clearWord(high);
                        break;
                    }
                    case LockCodec::Norm127:
                    {
                        double stock = std::clamp(v, 0.0, 127.0);
                        if (rule.target == LockSlot::LfoSpeed)
                        {
                            stock = model::lfo::extendedSpeed(v) ? 0.0 : std::round(stock);
                            if (stock != v)
                                ++tally.clamped;
                        }
                        setWord(w, std::llround(stock / 127.0 * kValueFull), tally);
                        break;
                    }
                    case LockCodec::EnvHoldRelease:
                    {
                        const double k = std::clamp(std::round(v), 0.0, 128.0);
                        setWord(w, k >= 127.0 ? (k >= 128.0 ? kValueFull : std::llround(126.0 / 127.0 * kValueFull))
                                              : std::llround(k / 127.0 * kValueFull),
                                tally);
                        if (k == 127.0)
                            ++tally.clamped;
                        break;
                    }
                    case LockCodec::LegacyFlag: break; // only used for reading older files
                    case LockCodec::Fx: setWord(w, std::llround(std::clamp(v, 0.0, 1.0) * kValueFull), tally); break;
                    case LockCodec::QuarterSteps: setWord(w, std::llround(v * 4.0), tally); break;
                    case LockCodec::Offset:
                    {
                        // 1/48 step. A lock that still holds an earlier import's halved reading keeps the original's
                        // word, odd ones included (as the exporters before 13 kept them).
                        const auto o = std::llround(v);
                        const bool halvedReading = halvedOffsets && ! w.empty && o % 2 == 0 && w.value22 / 2 == o / 2;
                        if (w.empty || (w.value22 != o && ! halvedReading))
                            setWord(w, o, tally);
                        break;
                    }
                    case LockCodec::RetrigSpeed:
                    {
                        const int rate = std::clamp(static_cast<int>(std::lround(v)), 0, 5);
                        if (w.empty || w.value22 < 0 || w.value22 > 8 || kRetrigFromStock[w.value22] != rate)
                            setWord(w, kRetrigToStock[rate], tally);
                        break;
                    }
                    case LockCodec::MidiVelocity: break;
                }
            }
            for (int k = 0; k < kLockWords - kFxFirstSlot; ++k)
            {
                auto& w = rec.slots[static_cast<std::size_t>(kFxFirstSlot + k)];
                const auto target = static_cast<LockSlot>(static_cast<int>(LockSlot::Fx1P1) + k);
                if (const auto* lk = in.lock(step, t, target))
                {
                    if (lk->change != model::LockChange::Revert)
                        ++tally.changes;
                    if (! unchanged(w, *lk))
                        setWord(w, std::llround(std::clamp(lk->value, 0.0, 1.0) * kValueFull), tally);
                }
                else
                    clearWord(w);
            }
        }
    }
    for (const auto& lk : in.locks)
    {
        if (lk.step >= kStepCount)
            continue;
        const bool midi = isMidi(scene.tracks[lk.track].type);
        if (! covered(midi ? midiLockRules() : sampleLockRules(), lk.slot))
            ++tally.noSlot[{midi, static_cast<int>(lk.slot)}];
    }
    return Var::ofBinary(encodeSteps(recs));
}

Var flags(const std::array<bool, base::kTracks>& v, const ir::V& orig)
{
    const bool ints = orig && orig->t == Var::T::Array && ! orig->a.empty() && orig->a[0].t == Var::T::Int;
    std::vector<Var> a;
    for (const bool b : v)
        a.push_back(ints ? Var::ofInt(b ? 1 : 0) : Var::ofBool(b));
    return Var::ofArray(std::move(a));
}

// ── the project ──────────────────────────────────────────────────────────────────────────────────────────────────
Var quantizeVar(model::QuantizeUnit q, const ir::V& orig)
{
    if (orig && orig->t == Var::T::String)
    {
        const char* n = q == model::QuantizeUnit::Off    ? "Off"
                        : q == model::QuantizeUnit::Step ? "Step"
                        : q == model::QuantizeUnit::Beat ? "Beat"
                        : q == model::QuantizeUnit::Bar  ? "Bar"
                                                         : "Pattern";
        return Var::ofString(styled(n, "QuantizeUnit_", ir::S(orig->s), false));
    }
    // A note length hi/lo bars (observed 1/16, 1/4, 1/1, 4/1; the reading is an assumption).
    switch (q)
    {
        case model::QuantizeUnit::Off: return Var::ofInt(0);
        case model::QuantizeUnit::Step: return Var::ofInt(static_cast<std::int32_t>(packed(1, 16))); // lint-ok: 1/16
        case model::QuantizeUnit::Beat: return Var::ofInt(static_cast<std::int32_t>(packed(1, 4)));
        case model::QuantizeUnit::Bar: return Var::ofInt(static_cast<std::int32_t>(packed(1, 1)));
        case model::QuantizeUnit::Pattern: return Var::ofInt(static_cast<std::int32_t>(packed(4, 1)));
    }
    return Var::ofInt(0);
}

void afsToIr(const model::AfsSettings& a, ir::B& enabled, ir::S& route, ir::S& send, ir::I& track)
{
    const ir::S oRoute = route, oSend = send;
    enabled = a.enabled;
    route = styled(*spelling(a.routeMode, kAfsRoutes), "DaveSmithRouteMode_", oRoute, true);
    send = styled(*spelling(std::clamp(a.sendMode, 0, 1), kAfsSends), "DaveSmithSendMode_", oSend, true);
    track = a.sendTrack;
}

ir::Project toIr(Ctx& c, const model::Project& p, const model::Project* baseline, const ir::Project& orig,
                 int origVersion, const ExportOptions& o, Tally& tally)
{
    ir::Project out = orig;
    const Samples samples {p, o};
    const bool preserveOpaqueMidiSequence =
        p.origin.format == "sp16-prj" && p.origin.importer < kStockSequencerImporterVersion;
    const bool halvedOffsets = p.origin.format == "sp16-prj" && p.origin.importer < kStockOffsetImporterVersion;
    const auto& s = p.settings;
    auto& pp = out.props;
    pp.masterVolume = s.masterVolume;
    pp.headphoneVolume = s.headphoneVolume;
    pp.sendTrackVolume = s.sendTrackVolume;
    pp.monitorVolume = s.monitorVolume;
    afsToIr(s.afs, pp.afsEnabled, pp.afsRouteMode, pp.afsSendMode, pp.afsSendTrack);
    pp.softLimiter = s.softLimiter;
    pp.playArrangement = s.playArrangement;
    pp.swingRate = std::clamp(s.swing, 0, 75); // the shown 0–75 (assumed)
    pp.bpm = s.tempo;
    pp.patternQuantize = quantizeVar(s.patternQuantize, orig.props.patternQuantize);
    pp.padQuantize = quantizeVar(s.padQuantize, orig.props.padQuantize);
    pp.padSequenceStart = s.padStartsSequence;
    pp.sceneIndex = s.currentScene;
    pp.patternIndex = s.currentPattern;
    if (! orig.props.projectFilePath)
        pp.projectFilePath = std::string(); // real files have it; empty reads as absent
    pp.versionNo = 3;
    pp.minorVersionNo = orig.props.minorVersionNo ? *orig.props.minorVersionNo : 1;
    if (s.recQuantize != model::QuantizeUnit::Off)
        c.lost("Project.recQuantize", "on", "", "REC QUANTIZE has no stock counterpart", As);

    for (int si = 0; si < base::kScenes; ++si)
    {
        const auto& sc = p.scenes[static_cast<std::size_t>(si)];
        auto& isc = out.scenes[static_cast<std::size_t>(si)];
        const ir::Scene* origScene = orig.scenes[static_cast<std::size_t>(si)] ? &*orig.scenes[static_cast<std::size_t>(si)]
                                                                               : nullptr;
        if (! isc)
            isc.emplace();
        const auto where = scenePath(si);
        isc->props.colour = sc.colour;
        isc->props.name = sc.name;
        isc->props.bpm = sc.bpm ? *sc.bpm : 0.0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& it = isc->tracks[static_cast<std::size_t>(t)];
            if (! it)
                it.emplace();
            const auto* prior = baseline == nullptr ? nullptr
                : &baseline->scenes[static_cast<std::size_t>(si)].tracks[static_cast<std::size_t>(t)];
            trackToIr(c, sc.tracks[static_cast<std::size_t>(t)], prior, *it, samples, trackPath(si, t), halvedOffsets);
        }
        for (int q = 0; q < base::kPatterns; ++q)
        {
            const auto& pat = sc.patterns[static_cast<std::size_t>(q)];
            auto& ip = isc->patterns[static_cast<std::size_t>(q)];
            const ir::Pattern* origPat = origScene && origScene->patterns[static_cast<std::size_t>(q)]
                                             ? &*origScene->patterns[static_cast<std::size_t>(q)]
                                             : nullptr;
            if (! ip)
                ip.emplace();
            ip->length = std::min(pat.length, kStepCount);
            if (pat.hasSequenceAfter(kStepCount))
                c.lost(where + kArrow + "Pattern " + std::to_string(q + 1), "bars 5–8", "bars 1–4 only",
                       "stock patterns store up to 64 steps", Doc);
            ip->mutes = flags(pat.trackMutes, origPat ? origPat->mutes : ir::V {});
            ip->solos = flags(pat.trackSolos, origPat ? origPat->solos : ir::V {});
            const auto* prior = baseline ? &baseline->scenes[static_cast<std::size_t>(si)].patterns[q] : nullptr;
            ip->steps = patternSteps(pat, prior, sc, origScene, origPat, origVersion,
                                     preserveOpaqueMidiSequence, halvedOffsets, tally);
        }
        auto& send = isc->sendFx ? *isc->sendFx : isc->sendFx.emplace();
        effectToIr(c, sc.sendFx, send, where + kArrow + "SendFx", false);
        auto& master = isc->masterFx ? *isc->masterFx : isc->masterFx.emplace();
        effectToIr(c, sc.masterFx, master, where + kArrow + "MasterFx", false);

        auto& rt = isc->routing ? *isc->routing : isc->routing.emplace();
        const ir::Routing ort = rt;
        rt.assignMode = std::string(*spelling(sc.routing.assignMode, kAssignModes));
        if (ort.headphone && ort.headphone->t != Var::T::String)
            rt.headphone = Var::ofInt(sc.routing.headphoneSource);
        else
            rt.headphone = Var::ofString(std::string(*spelling(std::clamp(sc.routing.headphoneSource, 0, 12), kHeadphone)));
        {
            auto name = std::string(*spelling(sc.routing.fxMode, kFxModes)); // "EffectModeBoth"
            if (ort.fxMode && ! ort.fxMode->starts_with("EffectMode"))
                name = name.substr(10);
            rt.fxMode = name;
        }
        // Real files hold the AFS settings in every scene: a scene without its own gets the project's.
        afsToIr(sc.afs ? *sc.afs : s.afs, rt.afsEnabled, rt.afsRouteMode, rt.afsSendMode, rt.afsSendTrack);
        for (std::size_t t = 0; t < rt.output.size(); ++t)
        {
            const auto& track = sc.tracks[t];
            rt.output[t] = std::string(*spelling(track.output, kOutputs));
            if (track.directOut != model::DirectOut::Off)
                c.lost(where + ".track[" + std::to_string(t + 1) + "].USB OUT", "USB OUT", *rt.output[t],
                       "stock projects use the internal OUT ASSIGN", As);
        }
    }

    if (p.settings.masterKey != 0)
        c.lost("Project.MasterKey", "set", "", "stock has no project-wide key setting", As);
    if (p.settings.sendIntoMaster)
        c.lost("Project.SendReturn", "INTO MASTER FX", "", "send return routing uses the native sidecar", As);
    auto& arrangement = out.arrangement ? *out.arrangement : out.arrangement.emplace();
    const auto count = std::min<std::size_t>(p.arrangement.sections.size(), kSectionCount);
    // Stock keeps default records in unused slots. Only length determines which rows belong to the song.
    std::vector<SectionRecord> rows(static_cast<std::size_t>(kSectionCount));
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& section = p.arrangement.sections[i];
        const auto bpm = section.bpm.value_or(0);
        const double stockBpm = std::isfinite(bpm) && bpm > 0 ? std::clamp(bpm, 60.0, 220.0) : 0.0;
        const int repeats = std::clamp(section.repeats, 1, 32);
        if (repeats != section.repeats || stockBpm != bpm)
        {
            const auto path = "Arrangement[" + std::to_string(i + 1) + "]";
            if (repeats != section.repeats)
                c.approx(path + ".repeats", std::to_string(section.repeats), std::to_string(repeats),
                         "stock supports 1 to 32 repeats", As);
            if (stockBpm != bpm)
                c.approx(path + ".bpm", std::to_string(bpm), std::to_string(stockBpm),
                         "stock supports fixed tempos from 60 to 220 BPM", As);
        }
        rows[i] = SectionRecord::row(std::clamp(section.scene, 0, base::kScenes - 1),
                                     std::clamp(section.pattern, 0, base::kPatterns - 1), repeats,
                                     static_cast<float>(stockBpm));
    }
    if (count < p.arrangement.sections.size())
        c.lost("Arrangement", std::to_string(p.arrangement.sections.size()), std::to_string(count),
               "stock row limit", Doc);
    // Keep the original compressed blob (including its unused rows and flags) when the playable rows match.
    bool unchanged = false;
    if (arrangement.sections && arrangement.length == static_cast<std::int64_t>(count))
        if (const auto decoded = decodeSections(arrangement.sections->bin); decoded && decoded.value().size() >= count)
            unchanged = std::equal(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(count), decoded.value().begin(),
                                   [](const auto& a, const auto& b) {
                return (a.a & 0x00ffffff) == (b.a & 0x00ffffff) && a.b == b.b;
            });
    arrangement.length = static_cast<std::int64_t>(count);
    if (! unchanged)
        arrangement.sections = Var::ofBinary(encodeSections(rows));

    auto& rb = out.ribbon ? *out.ribbon : out.ribbon.emplace();
    for (std::size_t u = 0; u < rb.user.size(); ++u)
        for (std::size_t k = 0; k < rb.user[u].size(); ++k)
        {
            const auto& in = p.ribbon.user[u][k];
            auto& item = rb.user[u][k] ? *rb.user[u][k] : rb.user[u][k].emplace();
            const bool asString = item.target && item.target->t == Var::T::String;
            if (in.target.empty() || in.disabled || in.target.starts_with("strip.mfx."))
                item.target = asString ? Var::ofString("") : Var::ofInt(255);
            else if (asString)
                item.target = Var::ofString(in.target);
            else
            {
                c.lost("Ribbon › User " + std::to_string(u + 1) + " › Item " + std::to_string(k + 1) + ".target",
                       in.target, "255", "the stock target id format is unknown", Ob);
                item.target = Var::ofInt(255);
            }
            item.top = in.top;
            item.bottom = in.bottom;
        }
    if (std::any_of(p.ribbon.aftertouch.begin(), p.ribbon.aftertouch.end(), [](const auto& item) {
            return ! item.target.empty();
        }))
        c.lost("RibbonData.AT MAPPINGS", "assigned", "", "pad pressure mappings use the native project format", As);
    rb.pitchTop = p.ribbon.pitchTopCents;
    rb.pitchBottom = p.ribbon.pitchBottomCents;

    auto port = [&](const model::MidiPortSettings& in, std::optional<ir::MidiPort>& dst, const std::string& path)
    {
        auto& m = dst ? *dst : dst.emplace();
        const auto old = m.channels;
        m.clock = in.clock;
        m.startStop = in.startStop;
        m.noteCc = in.noteCc;
        m.songPosition = in.songPosition;
        std::vector<Var> ch;
        for (std::size_t k = 0; k < in.channels.size(); ++k)
        {
            const int v = in.channels[k];
            if (v >= 1 && v <= base::kMidiChannels)
                ch.push_back(Var::ofInt(v - 1));
            else
            {
                c.lost(path + ".channelNo[" + std::to_string(k + 1) + "]", v == 0 ? "OFF" : std::to_string(v), "",
                       "no stock encoding known for it", Doc);
                ch.push_back(old && k < old->a.size() ? old->a[k] : Var::ofInt(static_cast<std::int32_t>(k)));
            }
        }
        m.channels = Var::ofArray(std::move(ch));
    };
    port(p.midi.input, out.midiIn, "MIDI › Input");
    port(p.midi.output, out.midiOut, "MIDI › Output");
    if (! p.midiLearn.empty())
        c.lost("MIDI learn", std::to_string(p.midiLearn.size()) + " controls", "", "MIDI learn mappings have no stock counterpart", As);
    return out;
}

void reportTally(Ctx& c, const Tally& t)
{
    for (const auto& [key, n] : t.noSlot)
        c.lost("Step locks", std::to_string(n) + " locks", "",
               std::string("no stock slot for this parameter on a ") + (key.first ? "MIDI" : "sample") + " track",
               Fw);
    if (t.changes > 0)
        c.approx("Step locks", std::to_string(t.changes) + " LATCH / RING / GLIDE", "REVERT (STEP)",
                 "the stock's value-change field is not understood", As);
    if (t.sampleVelocity > 0)
        c.lost("Steps", std::to_string(t.sampleVelocity) + " step velocities on sample tracks", "",
               "the stock keeps no per-step velocity there", Fw);
    if (t.cellExtras > 0)
        c.lost("Steps", std::to_string(t.cellExtras) + " micro-timing / per-step retrigger values", "",
               "these step settings have no stock counterpart", As);
    if (t.clamped > 0)
        c.approx("Step locks", std::to_string(t.clamped) + " values", "nearest stock value",
                 "outside the stock encoding", Fw);
}
// What the file holds, in the importer's terms: every scene, track and pattern is written; steps are the trigs
// that sound (not PARAM), notes those on MIDI tracks; locks without a stock slot are counted as dropped.
void countWritten(MigrationReport& r, const model::Project& p, const Samples& samples, const Tally& t)
{
    auto& n = r.counts;
    r.exported = true;
    std::set<std::string> ids;
    for (const auto& sc : p.scenes)
    {
        ++n.scenes;
        for (const auto& tr : sc.tracks)
        {
            ++n.tracks;
            switch (tr.type)
            {
                case model::TrackType::Sample: ++n.sampleTracks; break;
                case model::TrackType::Thru: ++n.thruTracks; break;
                case model::TrackType::Midi: ++n.midiTracks; break;
                case model::TrackType::As1:
                    if (tr.usesAs1())
                        ++n.as1Tracks;
                    else
                        ++n.midiTracks;
                    break;
                default: break;
            }
            if (! tr.playback.sample.empty())
                ids.insert(tr.playback.sample);
        }
        for (const auto& pat : sc.patterns)
        {
            ++n.patterns;
            for (std::size_t k = 0; k < pat.cells.size(); ++k)
            {
                const bool midi = sc.tracks[k].type == model::TrackType::Midi;
                for (int step = 0; step < kStepCount; ++step)
                    if (const auto& cell = pat.cells[k][step]; ! cell.empty() && cell.trig != model::Trig::Param)
                    {
                        ++n.steps;
                        n.notes += midi ? 1 : 0;
                    }
            }
            for (const auto& lock : pat.locks)
                if (lock.step < kStepCount)
                    ++n.locks;
                else
                    ++n.droppedLocks;
        }
    }
    for (const auto& [key, k] : t.noSlot)
    {
        n.droppedLocks += k;
        n.locks -= k;
    }
    for (const auto& id : ids)
    {
        ++n.samples;
        n.samplesMissing += samples.url(id) ? 0 : 1;
    }
}
} // namespace

Result<Exported> exportTree(const model::Project& project, const Node* original, const ExportOptions& options)
{
    Exported out;
    Ctx c {out.report};
    // An ir::Project is ~0.9 MB: two on the stack overflow ASAN's fake stack (and press the real one).
    auto origOwned = std::make_unique<ir::Project>();
    auto refOwned = std::make_unique<ir::Project>();
    ir::Project& orig = *origOwned;
    ir::Project& ref = *refOwned;
    std::unique_ptr<model::Project> baseline;
    int origVersion = 3;
    if (original != nullptr)
    {
        MigrationReport scratch;
        auto o = ir::read(*original, scratch);
        if (! o)
            return o.error();
        orig = std::move(o.value());
        if (orig.props.versionNo && stepLayout(static_cast<int>(*orig.props.versionNo)) != nullptr)
            origVersion = static_cast<int>(*orig.props.versionNo);
        // The reference: the original as the project's import saw it, in IR the same way.
        auto again = importTree(*original, options.reimport);
        if (! again)
            return again.error();
        baseline = std::move(again.value().project);
        MigrationReport refReport;
        Ctx rc {refReport};
        Tally refTally;
        // The reference uses the original URLs. Applying a package's sampleUrl callback here too would make
        // restoreUnchanged put the old disk URLs back in place of the package's new sample references.
        ref = toIr(rc, *baseline, baseline.get(), orig, origVersion, {}, refTally);
        out.tree = *original;
    }
    else
        out.tree.type = "ProjectData";

    Tally tally;
    auto ir = toIr(c, project, baseline.get(), orig, origVersion, options, tally);
    if (original != nullptr)
    {
        ir::restoreUnchanged(ir, ref, orig);
        // A missing velocity switch depends on LOOP. Restoring the original omission after changing LOOP
        // can reverse an explicit user override. Packages also need an unambiguous setting on old readers.
        for (std::size_t s = 0; s < ir.scenes.size(); ++s)
            if (auto& scene = ir.scenes[s])
                for (std::size_t t = 0; t < scene->tracks.size(); ++t)
                {
                    auto& track = scene->tracks[t];
                    const auto& current = project.scenes[s].tracks[t];
                    if (! track || current.type != model::TrackType::Sample ||
                        (track->ampEnv && track->ampEnv->velocitySensitive.has_value()))
                        continue;
                    const bool loop = current.playback.loop;
                    if ((options.explicitLoopVelocity && loop) || current.ampEnv.velocitySensitive != ! loop)
                    {
                        if (! track->ampEnv)
                            track->ampEnv.emplace();
                        track->ampEnv->velocitySensitive = current.ampEnv.velocitySensitive;
                    }
                }
        if (origVersion != 3)
        {
            // Older StepData: every blob is written as version 3 (the layout the firmware writes).
            for (std::size_t s = 0; s < ir.scenes.size(); ++s)
                for (std::size_t q = 0; ir.scenes[s] && q < ir.scenes[s]->patterns.size(); ++q)
                {
                    auto& pat = ir.scenes[s]->patterns[q];
                    const auto& op = orig.scenes[s] ? orig.scenes[s]->patterns[q] : std::optional<ir::Pattern> {};
                    if (pat && op && pat->steps && op->steps && *pat->steps == *op->steps)
                        if (auto r = readSteps(op->steps->bin, origVersion))
                            pat->steps = Var::ofBinary(encodeSteps(r.value()));
                }
            c.approx("Project.versionNo", "version " + std::to_string(origVersion), "3",
                     "the step data is written in the current layout", Fw);
            ir.props.versionNo = 3;
        }
    }
    reportTally(c, tally);
    countWritten(out.report, project, Samples {project, options}, tally);
    ir::write(ir, out.tree);
    return out;
}

Result<std::vector<std::byte>> exportPrj(const model::Project& project, std::span<const std::byte> original,
                                         const ExportOptions& options, MigrationReport* report)
{
    std::optional<Node> tree;
    if (! original.empty())
    {
        auto t = readContainer(original);
        if (! t)
            return t.error();
        tree = std::move(t.value());
    }
    auto e = exportTree(project, tree ? &*tree : nullptr, options);
    if (! e)
        return e.error();
    if (report != nullptr)
        *report = std::move(e.value().report);
    return writeContainer(e.value().tree);
}
} // namespace services::interop::sp16
