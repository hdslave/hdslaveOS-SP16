#include "engine/Engine.h"
#include "engine/taps/TrackTap.h"

#include "base/os/Time.h"

#include "dsp/BlockOps.h"
#include "dsp/SampleBuffer.h"
#include "fx/FxMode.h"

#include "engine/seq/FxLocks.h"
#include "fx/EffectRegistry.h"
#include "model/MuteLayers.h"

#include <algorithm>
#include <cstring>

namespace engine
{
Engine::Engine() // rt-ok: message thread (the engine's buffers are allocated once, here)
    : fxScenesStore_(std::make_unique<std::array<fxbank::FxSlotState, kScenes>>()), // rt-ok: constructor
      fxScenes_(*fxScenesStore_)
{
    b_ = std::make_unique<BlockBuffers>();                    // rt-ok: constructor
    inputTap_ = std::make_unique<base::capture::CaptureRing>(); // rt-ok: constructor
    inputTap_->allocate(kInputTapFrames);                       // rt-ok: constructor (no memory: no tap, never a reading)
    inCollect_ = std::make_unique<std::array<Block, kInputs>>(); // rt-ok: constructor
    inReady_ = std::make_unique<std::array<Block, kInputs>>();   // rt-ok: constructor
    outBlock_ = std::make_unique<std::array<Block, kOutputs>>(); // rt-ok: constructor
    midi_.attach(this);
}

Engine::~Engine()
{
    for (auto& sc : samples_)
        for (auto*& b : sc)
        {
            if (b != nullptr)
                dsp::release(b);
            b = nullptr;
        }
}

void Engine::prepare(const EngineConfig& config) // rt-ok: message thread (allocates)
{
    config_ = config;
    const double fs = config.sampleRate > 0.0 ? config.sampleRate : base::kEngineRate;
    config_.sampleRate = fs;
    transport_.prepare(fs);
    preview_.prepare(fs);
    switcher_.reset();
    sequencer_.prepare(fs);
    perf_.prepare(fs);
    perf_.setSequencer(&sequencer_);
    sources_.prepare(fs, kBlockFrames);
    sources_.setContext(&ctx_);
    sources_.setPluginPlay(&midi_); // what a PLUGIN track's trigger plays: NOTE … NOTE4, as the MIDI stage holds them
    stretch_.prepare(fs, kBlockFrames); // the selected backend's 16 stretchers (allocates)
    for (int t = 0; t < kTracks; ++t)
        sources_.sample(t).voice().attachStretch(&stretch_, t);
    mixer_.prepare(fs, kBlockFrames);
    peakHold_.setSampleRate(fs); // MIXER's peak readouts: the 2 s hold and the 20 dB/s fall
    feedFrames_ = 0;
    mixer_.setTrimInMaster(false); // the output stage trims every logical output (MIX-023)
    router_.attach(&sources_, &mixer_);
    router_.prepare();
    router_.setSlicePads(&slicePads_);
    // Recording (PAD-005, SEQ-013): live hits reach the sequencer's recorder; its RecordedHit / ErasedStep events go
    // out through the engine's event queue (domain::Recorder writes them into the pattern).
    router_.setLiveHitSink(&sequencer_);
    sequencer_.setEventSink(&events_);
    matrix_.prepare();
    lfos_.prepare(fs);
    modSink_.attach(&sources_, &mixer_);
    touchArp_ = {};
    touchPlugin_ = {};
    ribbon_.prepare(fs);
    pressure_.prepare(fs);
    fx_.build(::fx::EffectRegistry::builtin(), {}, config.fxInstances);
    fx_.setSleepWhenSilent(config.fxSleep);
    fx_.prepare(fs, kBlockFrames);
    xyFx_.build(::fx::EffectRegistry::builtin()); // XY FX (freesp16): its own Master processors
    xyFx_.prepare(fs, kBlockFrames);
    xyFx_.setContext(&fx_.context());
    xyFx_.setBlock(&ctx_); // LOOPER: the transport's grid
    xfader_.prepare(fs);   // XFADER (freesp16)
    slots_.attach(&sources_, &fx_, &mixer_);
    outputs_.prepare(fs);
    outputs_.setTopology(config.topology);
    directPresent_ = config.topology.direct;
    afs_.prepare(fs);
    afs_.setInvertReturn(config.topology.invertAnalogReturn);
    afs_.setLoopLatencyFrames(config.topology.analogLoopLatencyFrames, config.topology.analogLoop);
    sampling_.prepare(fs);
    midi_.prepare(fs);
    framesOut_ = 0;
    ctx_ = {};
    ctx_.sampleRate = fs;
    inFill_ = 0;
    inPresentCollect_.fill(false);
    inPresentReady_.fill(false);
    outValid_.fill(false);
    directOut_.fill(nullptr);
    outPos_ = kBlockFrames;
}

// ---- the scene mirror ----

void Engine::installScene(const scene::SceneImage& im) noexcept
{
    const int s = im.scene & (kScenes - 1);
    const base::Scope sceneScope = base::Scope::ofScene(base::SceneIndex {s});
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& tr = im.tracks[static_cast<std::size_t>(t)];
        using F = notes::TrackField;
        router_.setTrackParam(s, t, F::Type, static_cast<float>(tr.type));
        router_.setTrackParam(s, t, F::TriggerMode, static_cast<float>(tr.triggerMode));
        router_.setTrackParam(s, t, F::ChokeGroup, tr.chokeGroup);
        router_.setTrackParam(s, t, F::Input, tr.input);
        router_.setTrackParam(s, t, F::ScaleType, tr.scaleType);
        router_.setTrackParam(s, t, F::KeyShift, tr.keyShift);
        router_.setTrackParam(s, t, F::ScaleArea, tr.scaleArea);
        router_.setTrackParam(s, t, F::MidiScaleType, tr.midiScaleType);
        router_.setTrackParam(s, t, F::MidiScaleRoot, tr.midiScaleRoot);
        router_.setTrackParam(s, t, F::MidiScaleArea, tr.midiScaleArea);
        router_.setTrackParam(s, t, F::MidiScaleDegreeOffset, tr.midiScaleDegreeOffset);
        router_.setTrackParam(s, t, F::MidiNote1, tr.midiNote);
        for (int pad = 0; pad < base::kPads; ++pad)
            router_.setDrumNote(s, t, pad, tr.drumNotes[static_cast<std::size_t>(pad)]);
        router_.setTrackParam(s, t, F::Transpose, tr.transpose);
        mixer_.setStrip(s, t, tr.strip, 0);
        lfos_.setParams(s, t, tr.lfo);
        perf_.setRetrig(s, t, tr.retrig.count, tr.retrig.speedIndex);
        sequencer_.setGateSteps(s, t, tr.gateSteps);
        sequencer_.setTrackOffset(s, t, tr.offset48);
        sequencer_.setTrackCondition(s, t, tr.condition);
        sequencer_.setTrackProbability(s, t, tr.probability);
        sequencer_.setGenerative(s, t, tr.generative);
        const base::Scope ts = base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t});
        outputs_.set(mix::RoutingParam::OutAssign, ts, tr.outAssign);
        outputs_.set(mix::RoutingParam::DirectAssign, ts, tr.directOut);
        outputs_.set(mix::RoutingParam::ThruBypass, ts, tr.thruBypass ? 1.0f : 0.0f);
        playback_.at(s, t) = tr.playback;
        midi_.setTrack(s, t, tr.midi);
        mfx_.setTrack(s, t, tr.midiFx);
        env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = tr.env;
    }
    for (int p = 0; p < seq::kPatterns; ++p)
    {
        switcher_.setPatternLength(s, p, im.patternLength[static_cast<std::size_t>(p)]);
        switcher_.setPatternMuteSolo(s, p, im.patternMute[static_cast<std::size_t>(p)],
                                     im.patternSolo[static_cast<std::size_t>(p)]);
        xfader_.setGroups(s, p, im.patternXfadeB[static_cast<std::size_t>(p)]);
        sequencer_.setMidiFxOff(s, p, im.patternMidiFxOff[static_cast<std::size_t>(p)]);
    }
    switcher_.setSceneBpm(s, im.bpm);
    follow_.setSceneRule(s, im.follow);
    outputs_.set(mix::RoutingParam::AssignMode, sceneScope, static_cast<float>(im.assignMode));
    outputs_.set(mix::RoutingParam::HeadphoneCue, sceneScope, im.headphoneCue);
    afsScenes_[static_cast<std::size_t>(s)] = im.afs;
    fxScenes_[static_cast<std::size_t>(s)] = im.fx;
    fxScenes_[static_cast<std::size_t>(s)].scene = static_cast<std::uint8_t>(s);
    installedScenes_ = static_cast<std::uint16_t>(installedScenes_ | 1u << s);
    if (s == currentScene())
        activateScene(s);
}

void Engine::setPatternMask(int scene, int pattern, bool solo, std::uint16_t mask) noexcept
{
    const int s = scene & (kScenes - 1), p = pattern & (seq::kPatterns - 1);
    switcher_.setPatternMuteSolo(s, p, solo ? switcher_.patternMute(s, p) : mask, solo ? mask : switcher_.patternSolo(s, p));
}

void Engine::activateScene(int s) noexcept
{
    s &= kScenes - 1;
    for (int t = 0; t < kTracks; ++t)
    {
        auto& src = sources_.sample(t);
        src.setSample(samples_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
        src.setPlayback(playback_.at(s, t));
        sources_.envelopes().setParams(t, env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)],
                                       ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
    }
    for (int t = 0; t < kTracks; ++t)
    {
        const voice::SliceMap* m = sliceMaps_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
        sources_.sample(t).setSliceMap(m);
        slicePads_.setMap(t, m);
        sources_.sample(t).voice().setWaveTable(waveTables_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
    }
    for (int t = 0; t < kTracks; ++t) // the outgoing scene's instruments fade (InstrumentSource.h)
    {
        auto* next = instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
        if (auto* old = sources_.instrument(t); old != nullptr && old != next)
            midi_.leaveInstrument(t, *old); // a keyboard's sustain pedal is lifted on the one being left
        sources_.setInstrument(t, next, true);
    }
    for (int sl = 0; sl < fxbank::kFxSlots; ++sl) // PLUGIN slots: this scene's hosted effects (the others let go)
        fx_.setPlugin(sl, fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(sl)]);
    if (((installedScenes_ >> s) & 1u) != 0)
    {
        fx_.applyScene(fxScenes_[static_cast<std::size_t>(s)]);
        afs_.setConfig(afsScenes_[static_cast<std::size_t>(s)]); // AFS-007: the analog filter's routing per scene
    }
    outputs_.setScene(s);
    router_.setScene(s); // the new scene's track types, triggers, scales (and the MIDI stage's per-scene values)
}

void Engine::setSample(int s, int t, const voice::SampleBuffer* buffer, bool keepVoice) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    auto& slot = samples_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    const voice::SampleBuffer* old = slot;
    slot = buffer;
    if (s == currentScene())
        sources_.sample(t).setSample(buffer, keepVoice && buffer != nullptr && sampling_.live().scene() == s &&
                                                sampling_.live().take().track == t &&
                                                sampling_.live().state() == taps::LiveState::Looping);
    if (old != nullptr)
        dsp::release(old);
}

namespace
{
bool validFxSlot(int slot) noexcept { return slot >= 0 && slot < fxbank::kFxSlots; }
} // namespace

void Engine::setFxSettings(int s, int slot, const fxbank::FxSlotSettings& next) noexcept
{
    if (! validFxSlot(slot) || s < 0 || s >= kScenes)
        return;
    auto& old = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    const bool changedType = old.type != next.type;
    if (changedType)
        setFxType(s, slot, next.type);
    if (old.bypass != next.bypass)
        setFxBypass(s, slot, next.bypass != 0);
    if (next.type < 0)
        return;
    // Use the existing live parameter path. In particular setKnob keeps a
    // currently latched/locked value audible while changing its stored value.
    // Unchanged knobs/options must not restart ramps or disturb a RING tail.
    for (int i = 0; i < fxbank::kSlotOptions; ++i)
        if (((next.optionMask >> i) & 1u) != 0 &&
            (changedType || ((old.optionMask >> i) & 1u) == 0 || old.options[i] != next.options[i]))
            setFxOption(s, slot, next.type, i, next.options[i]);
    for (int k = 0; k < base::kEffectKnobs; ++k)
        if (changedType || old.params[k] != next.params[k])
            setFxKnob(s, slot, next.type, k, next.params[k]);
    old.optionMask = next.optionMask;
}

void Engine::setFxType(int s, int slot, int type) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type != type)
    {
        st.type = static_cast<std::int8_t>(type < 0 ? -1 : type);
        st.optionMask = 0; // the old type's options do not apply to the new one
        for (auto& v : st.params)
            v = 0.0f;
        if (type >= 0)
            for (int k = 0; k < base::kEffectKnobs; ++k)
                st.params[k] = fx_.stored(slot, type, k); // the bank's stored values of that type (FX-006)
    }
    if (s == currentScene())
        fx_.setType(slot, type);
}

void Engine::setFxBypass(int s, int slot, bool on) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].bypass = on ? 1 : 0;
    if (s == currentScene())
        fx_.setBypass(slot, on);
}

void Engine::setFxKnob(int s, int slot, int type, int k, float v01) noexcept
{
    if (! validFxSlot(slot) || k < 0 || k >= base::kEffectKnobs)
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type == type)
        st.params[k] = v01 < 0.0f ? 0.0f : (v01 > 1.0f ? 1.0f : v01);
    if (s == currentScene())
        fx_.setKnob(slot, type, k, v01);
}

void Engine::setFxOption(int s, int slot, int type, int which, int v) noexcept
{
    if (! validFxSlot(slot) || which < 0 || which >= fxbank::kSlotOptions)
        return;
    s &= kScenes - 1;
    auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
    if (st.type == type)
    {
        st.options[which] = static_cast<std::int16_t>(v);
        st.optionMask = static_cast<std::uint8_t>(st.optionMask | 1u << which);
    }
    if (s == currentScene())
        fx_.setOption(slot, type, which, v);
}

void Engine::setFxMode(int s, int mode) noexcept
{
    s &= kScenes - 1;
    fxScenes_[static_cast<std::size_t>(s)].fxMode = static_cast<std::uint8_t>(mode);
    if (s == currentScene())
        fx_.setFxMode(::fx::fxModeFromValue(mode));
}

void Engine::setInstrument(int s, int t, sources::InstrumentSource* inst) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    auto& slot = instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    sources::InstrumentSource* old = slot;
    slot = inst;
    if (s == currentScene())
        sources_.setInstrument(t, inst, false); // the old one is being retired: no fade
    if (old != nullptr && old != inst)
        sources_.forget(old);
}

void Engine::setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(slot)] = node;
    if (s == currentScene())
        fx_.setPlugin(slot, node);
}

fxbank::FxPlugin* Engine::fxPlugin(int s, int slot) const noexcept
{
    return validFxSlot(slot) ? fxPlugins_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(slot)]
                             : nullptr;
}

void Engine::clearFxPlugins() noexcept
{
    for (auto& scene : fxPlugins_)
        scene.fill(nullptr);
    fx_.clearPlugins();
}

void Engine::setSliceMap(int s, int t, const voice::SliceMap* map) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    sliceMaps_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = map;
    if (s == currentScene())
    {
        sources_.sample(t).setSliceMap(map);
        slicePads_.setMap(t, map);
    }
}

void Engine::setWaveTable(int s, int t, const voice::wave::WaveTable* table) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    waveTables_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = table;
    if (s == currentScene())
        sources_.sample(t).voice().setWaveTable(table);
}

void Engine::exchangeTracks(int s, int a, int b) noexcept
{
    s &= kScenes - 1;
    a &= kTracks - 1;
    b &= kTracks - 1;
    if (a == b)
        return;
    events_.exchanged(); // what the stages push from here on names the tracks as they are after it
    const auto sc = static_cast<std::size_t>(s);
    const auto ia = static_cast<std::size_t>(a), ib = static_cast<std::size_t>(b);
    // Pointers with their references: exchanged as they are (no retain / release, nothing retired). The image
    // installed next carries the rest of the scene's per-track tables (playback, envelope, strips, routing, FX).
    std::swap(samples_[sc][ia], samples_[sc][ib]);
    std::swap(sliceMaps_[sc][ia], sliceMaps_[sc][ib]);
    std::swap(waveTables_[sc][ia], waveTables_[sc][ib]); // the current scene's voices take theirs along
    std::swap(instruments_[sc][ia], instruments_[sc][ib]);
    for (int u = 0; u < fxbank::kInsertUnits; ++u) // the PLUGIN inserts' hosted effects
        std::swap(fxPlugins_[sc][static_cast<std::size_t>(fxbank::insertSlot(a, u))],
                  fxPlugins_[sc][static_cast<std::size_t>(fxbank::insertSlot(b, u))]);
    exchangeStageTracks(s, a, b);
}

void Engine::setPlayback(int s, int t, const voice::PlaybackParams& p) noexcept
{
    playback_.at(s, t) = p;
    if ((s & (kScenes - 1)) == currentScene())
        sources_.sample(t).setPlayback(p);
}

void Engine::setPlaybackField(int s, int t, voice::PlaybackField f, float value) noexcept
{
    auto p = playback_.at(s, t);
    voice::setField(p, f, value);
    setPlayback(s, t, p);
}

void Engine::setEnvelope(int s, int t, const mod::AmpEnvParams& p) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    env_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)] = p;
    if (s == currentScene())
        sources_.envelopes().setParams(t, p, ctx_.bpm > 0.0 ? ctx_.bpm : transport_.bpm());
}

int Engine::heardOffset(std::int64_t timeNs) const noexcept
{
    const auto& clock = midi_.clock();
    const auto& a = clock.anchor();
    if (clock.synthetic() || ! a.valid || a.nsPerFrame <= 0.0)
        return 0;
    const double blockStart = static_cast<double>(ctx_.blockIndex) * kBlockFrames;
    const double produced = timeNs > 0 ? clock.frameOf(timeNs) : blockStart; // the frame being rendered then
    const double heard = produced - static_cast<double>(a.leadNs) / a.nsPerFrame;
    return static_cast<int>(std::lround(std::clamp(heard - blockStart, -static_cast<double>(kMaxHeardLag), 0.0)));
}

// ---- the period adapter ----

void Engine::process(const AudioIO& io) noexcept
{
    midi_.beginPeriod(framesOut_, io.timeNs, io.frames, io.outputLatencyFrames);
    framesOut_ += io.frames > 0 ? io.frames : 0;
    const int numIn = std::min(io.numIn, kInputs);
    const int numOut = std::min(io.numOut, kOutputs);
    std::uint8_t direct = 0;
    for (int c = 0; io.out != nullptr && c < kDirectChannels && kDirectFirst + c < numOut; ++c)
        if (io.out[kDirectFirst + c] != nullptr)
            direct = static_cast<std::uint8_t>(direct | (1u << c));
    if (direct != directPresent_)
    {
        directPresent_ = direct;
        auto topology = config_.topology;
        topology.direct = direct;
        outputs_.setTopology(topology);
    }
    constexpr int fsPort = 2 * static_cast<int>(OutPort::FilterSend);
    filterTransportHealthy_ = io.filterTransportHealthy;
    filterSendPort_ =
        io.out != nullptr && numOut > fsPort + 1 && io.out[fsPort] != nullptr && io.out[fsPort + 1] != nullptr;
    int done = 0;
    while (done < io.frames)
    {
        // A whole block that starts on both block boundaries (the unit's 64-frame periods always do) is written by
        // stepTaps straight into the device's buffers, with no copy through outBlock_. n and the frames are the same.
        bool directCopy = false;
        if (outPos_ == kBlockFrames)
        {
            directCopy = inFill_ == 0 && io.frames - done >= kBlockFrames && io.out != nullptr;
            if (directCopy)
                for (int c = 0; c < numOut; ++c)
                    directOut_[static_cast<std::size_t>(c)] = io.out[c] != nullptr ? io.out[c] + done : nullptr;
            processBlock();
            directOut_.fill(nullptr);
            outPos_ = 0;
        }
        const int n = std::min(io.frames - done, std::min(kBlockFrames - outPos_, kBlockFrames - inFill_));
        // Outputs: the frames of the current engine block not handed out yet.
        for (int c = 0; c < numOut && ! directCopy; ++c)
        {
            float* dst = io.out[c];
            if (dst == nullptr)
                continue;
            if (outValid_[static_cast<std::size_t>(c)])
                std::memcpy(dst + done, (*outBlock_)[static_cast<std::size_t>(c)].data() + outPos_,
                            sizeof(float) * static_cast<std::size_t>(n));
            else
                std::memset(dst + done, 0, sizeof(float) * static_cast<std::size_t>(n));
        }
        // Inputs: collected for the next engine block (one block late).
        for (int c = 0; c < kInputs; ++c)
        {
            const float* src = c < numIn && io.in != nullptr ? io.in[c] : nullptr;
            auto& blk = (*inCollect_)[static_cast<std::size_t>(c)];
            if (src != nullptr)
            {
                std::memcpy(blk.data() + inFill_, src + done, sizeof(float) * static_cast<std::size_t>(n));
                inPresentCollect_[static_cast<std::size_t>(c)] = true;
            }
            else if (inPresentCollect_[static_cast<std::size_t>(c)])
                std::memset(blk.data() + inFill_, 0, sizeof(float) * static_cast<std::size_t>(n)); // vanished mid-block
        }
        inFill_ += n;
        outPos_ += n;
        done += n;
        if (inFill_ == kBlockFrames)
        {
            std::swap(inCollect_, inReady_);
            inPresentReady_ = inPresentCollect_;
            inPresentCollect_.fill(false);
            inFill_ = 0;
        }
    }
    publishFeed();
}

void Engine::accumulateFeed() noexcept
{
    const auto& m = mixer_.meters();
    for (int k = 0; k < mix::kMeters; ++k)
        for (int c = 0; c < 2; ++c)
            feedAcc_.peak[k][c] = std::max(feedAcc_.peak[k][c], m.peak[k][c]);
    feedAcc_.clip |= m.clip;
    const int xy = xyFx_.output();
    if (feedAcc_.xyOutput != xy)
        feedAcc_.xyPeak = {};
    feedAcc_.xyOutput = static_cast<std::uint8_t>(xy);
    if (xy > 0 && xyFx_.routedOutput() == xy)
    {
        const auto assign = mix::outAssignFromIndex(xy);
        const bool mono = assign.mono >= 0;
        const int first = mono ? assign.mono : 2 * assign.pair;
        for (int c = 0; c < (mono ? 1 : 2); ++c)
        {
            const float* p = b_->port[static_cast<std::size_t>(first + c)];
            if (p != nullptr)
                feedAcc_.xyPeak[c] = std::max(feedAcc_.xyPeak[c], dsp::peakAbs(p, kBlockFrames));
        }
    }
    feedFrames_ += kBlockFrames;
}

void Engine::publishFeed() noexcept
{
    for (int t = 0; t < kTracks; ++t)
    {
        const auto& v = sources_.sample(t).voice();
        feedAcc_.position[static_cast<std::size_t>(t)] = sources_.sample(t).playPosition();
        auto& marks = feedAcc_.resynth[static_cast<std::size_t>(t)];
        if ((v.playMode() == voice::StretchMode::Grain || v.playMode() == voice::StretchMode::Wave) && v.mainActive())
            v.resynth().marks(marks, v.sample() != nullptr ? v.sample()->frames : 0);
        else if (marks.head >= 0.0f || marks.count != 0)
            marks = {};
    }
    feedAcc_.ppq = transport_.ppq();
    feedAcc_.patternStartPpq = b_->timing.patternStartPpq;
    feedAcc_.phaseOriginPpq = sequencer_.phaseOrigin();
    feedAcc_.patternPass = sequencer_.patternPass();
    feedAcc_.runStartPpq = sequencer_.runStart();
    feedAcc_.genSeed = sequencer_.chanceSeed();
    feedAcc_.genStarts = sequencer_.chanceStarts();
    {
        // The playhead is what is heard: the render's position less the output latency (the MIDI clock's lead).
        const auto& a = midi_.clock().anchor();
        const double lead = midi_.clock().synthetic() || a.nsPerFrame <= 0.0
                                ? 0.0
                                : static_cast<double>(a.leadNs) / a.nsPerFrame;
        const double ppf = transport_.bpm() / (60.0 * config_.sampleRate);
        feedAcc_.heardPpq = transport_.playing() ? std::max(0.0, feedAcc_.ppq - lead * ppf) : feedAcc_.ppq;
    }
    feedAcc_.bpm = static_cast<float>(transport_.bpm());
    feedAcc_.playing = transport_.playing();
    feedAcc_.scene = b_->timing.scene;
    feedAcc_.pattern = b_->timing.pattern;
    feedAcc_.patternStep = feedAcc_.ppq > 0.0 ? static_cast<std::uint8_t>(switcher_.stepAt(feedAcc_.ppq)) : 0;
    feedAcc_.xfadePos = xfader_.position();
    feedAcc_.xfadeAuto = xfader_.autoRunning();
    feedAcc_.xfadeEngaged = xfader_.engaged();
    feedAcc_.xfadeProgress = xfader_.autoProgress();
    for (int t = 0; t < kTracks; ++t)
        feedAcc_.xfadeGain[static_cast<std::size_t>(t)] = xfader_.gain(t);
    feedAcc_.ribbonTargets = ribbon_.targetTracks();
    feedAcc_.stripArmed = touchArp_.enabled();
    feedAcc_.stripTaken = xfader_.stripEnabled() || xyFx_.stripEnabled();
    feedAcc_.stripNotes = touchArp_.size();
    feedAcc_.stripChord = touchArp_.chord();
    feedAcc_.stripStep = touchArp_.playhead();
    feedAcc_.stripTrack = touchArp_.track();
    feedAcc_.stripBank = ribbon_.userBank();
    feedAcc_.stripMarks = feedAcc_.stripStep < 0 ? params::display::TouchArpMarks{} : touchArp_.marks();
    feedAcc_.stripPosition = ribbon_.effectivePosition();
    for (int i = 0; i < model::kRibbonItems; ++i)
        feedAcc_.stripValues[static_cast<std::size_t>(i)] = ribbon_.mapped(i);
    feedAcc_.scratchStripLeds =
        ribbon_.scratchActive() && ! xfader_.stripEnabled() && ! xyFx_.stripEnabled() ? ribbon_.ledMask() : 0;
    feedAcc_.pendingScene = switcher_.state().pendingScene;
    feedAcc_.pendingPattern = switcher_.state().pendingPattern;
    const auto row = arranger_.playing();
    feedAcc_.arrangerRow = row.row;
    feedAcc_.arrangerRemaining = row.remaining;
    feedAcc_.chainActive = chain_.active();
    feedAcc_.chainNext = static_cast<std::int8_t>(chain_.next());
    feedAcc_.blocks = ctx_.blockIndex;
    feedAcc_.afsOver = afs_.overLevel();
    feedAcc_.afsLatency = afs_.measuredLatency();
    feedAcc_.afsPings = afs_.pingCount();
    feedAcc_.afsLoop = afs_.loopAvailable();
    feedAcc_.afsLooping = afs_.looping();
    feedAcc_.xyOutputs = outputs_.xyOutputs(outputs_.router().pendingMode());
    feedAcc_.xyActive = xyFx_.routedOutput() == xyFx_.output() && xyFx_.engaged();
    fx_.publish(feedAcc_.fx);
    fx_.publishInserts(router_.padState().selected, feedAcc_.fxInserts);
    mix::publishTrackLive(mixer_, sources_, feedAcc_.trackLive);
    feedAcc_.midiActivity = midi_.out().activity();
    feedAcc_.scalePads = midi_.scalePadHits();
    feedAcc_.syncSource = static_cast<std::uint8_t>(midi_.syncSource());
    feedAcc_.syncBpm = midi_.syncTempo();
    feedAcc_.syncLost = midi_.syncLost();
    feedAcc_.periodFrames = midi_.clock().periodFrames();
    {
        const auto& a = midi_.clock().anchor();
        const double lead = midi_.clock().synthetic() || a.nsPerFrame <= 0.0
                                ? 0.0
                                : static_cast<double>(a.leadNs) / a.nsPerFrame;
        feedAcc_.leadFrames = static_cast<std::int32_t>(std::lround(lead));
    }
    peakHold_.period(feedAcc_.peak, feedFrames_);
    feedFrames_ = 0;
    for (int k = 0; k < mix::kMeters; ++k)
        for (int c = 0; c < 2; ++c)
            feedAcc_.peakHold[k][c] = peakHold_.value(k, c);
    feed_.store(feedAcc_);
    feedAcc_.clip = 0;
    feedAcc_.xyPeak = {};
    for (auto& k : feedAcc_.peak)
        k[0] = k[1] = 0.0f;
}

// ---- one engine block ----

void Engine::processBlock() noexcept
{
    slots_.wakeHelper();
    if (measureDsp_)
    {
        const auto drainStart = base::os::monotonicNs();
        stepDrain();                               // 1
        dspTiming_.drain.add(base::os::monotonicNs() - drainStart);
    }
    else
        stepDrain();                               // 1
    stepInputs();                                  // 2
    stepMidiIn();                                  // 3
    stepTransport();                               // 4–5 (the sync correction runs inside the transport's advance)
    const auto sampleScaleHits = stepProducers();  // 6
    stepModulation();                              // 7
    midi_.processOut(ctx_, sampleScaleHits);       // 8
    if (measureDsp_)
    {
        const auto tracks = base::os::monotonicNs();
        stepTracks();
        const auto send = base::os::monotonicNs();
        stepSend();
        const auto master = base::os::monotonicNs();
        stepMaster();
        const auto end = base::os::monotonicNs();
        dspTiming_.tracks.add(send - tracks);
        dspTiming_.send.add(master - send);
        dspTiming_.master.add(end - master);
    }
    else
    {
        stepTracks();                              // 9
        stepSend();                                // 10
        stepMaster();                              // 11
    }
    stepOutputs();                                 // 12
    stepTaps();                                    // 13 (14: the events are pushed by the stages as they happen)
    accumulateFeed();
    ++ctx_.blockIndex;
}

void Engine::stepDrain() noexcept
{
    if (drain_ != nullptr)
        drain_(drainUser_, *this);
}

void Engine::stepInputs() noexcept
{
    auto& b = *b_;
    for (int c = 0; c < kInputs; ++c)
        b.inputs[static_cast<std::size_t>(c)] =
            inPresentReady_[static_cast<std::size_t>(c)] ? (*inReady_)[static_cast<std::size_t>(c)].data() : nullptr;
    sampling_.input(b);
    if (inputTapUsers_.load(std::memory_order_relaxed) > 0) // AUDIO INPUT BPM, AUDIO IN sync
    {
        const auto origin = static_cast<std::int64_t>(ctx_.blockIndex) * kBlockFrames - inputTap_->head();
        if (origin != inputTapOrigin_.load(std::memory_order_relaxed))
            inputTapOrigin_.store(origin, std::memory_order_release); // before the write publishes the head
        auto c = model::input::decode(inputTapSource_.load(std::memory_order_relaxed));
        if (c.special) // L+R summed / RESAMPLE: not a tap source
            c = model::input::decode(model::input::kCodeLine);
        const float* l = b.inputs[static_cast<std::size_t>(c.left)];
        const float* r = b.inputs[static_cast<std::size_t>(c.right)];
        if (l != nullptr && r != nullptr)
            inputTap_->write(l, r, kBlockFrames);
        else
            inputTap_->write(silence_.data(), nullptr, kBlockFrames);
    }
}

void Engine::stepMidiIn() noexcept { midi_.processIn(ctx_); }

void Engine::stepTransport() noexcept
{
    auto& b = *b_;
    ctx_.sampleRate = config_.sampleRate;
    ctx_.frames = kBlockFrames;
    // PAD STARTS SEQ (SEQ-047): the hit the sequencer took on step 1 while stopped starts the transport, as PLAY would
    // (not while a MIDI clock's START owns it: the bridge's drain refuses PLAY then too).
    if (sequencer_.takeStartRequest() && ! midi_.clockStarts() && ! transport_.playing())
        transport_.command(TransportCmd {TransportCmd::Play, 0.0});
    transport_.process(ctx_, b);
    if (ctx_.hardStopThisBlock)
    {
        // Fade the voices already sounding and cancel deferred starts before routing this block's notes.
        for (int t = 0; t < kTracks; ++t)
        {
            sources_.sample(t).stopPlayback(false);
            router_.trackSilent(t);
        }
        ribbon_.stopRepeats();
        preview_.stop();
        fx_.silenceAndClear();
        xyFx_.stop();
    }
    if (follow_.process(ctx_, b.timing, switcher_, chain_, arranger_.engaged(), sequencer_)) // FOLLOW ACTIONS: STOP
        transport_.command(TransportCmd {TransportCmd::Stop, 1.0});
    chain_.setSuspended(arranger_.suspendsChain());
    chain_.process(ctx_, b.timing, switcher_, chainPlan_);
    arranger_.process(ctx_, b.timing, switcher_, transport_, arrangementPlan_);
    const double tempoBefore = transport_.bpm();
    const auto r = switcher_.process(ctx_, b.timing, transport_, mixer_, events_);
    arranger_.afterSwitch(ctx_, b.timing, transport_, tempoBefore);
    if (r.sceneChanged)
    {
        activateScene(b.timing.scene);
        if (r.frame > 0)
            for (int t = 0; t < kTracks; ++t)
                sources_.thru(t).scheduleInput(r.frame);
    }
    // LATCH locks end when the transport starts or stops and when another pattern or scene plays (lock end modes). At a
    // switch the old pattern's steps before its frame are routed after this (stepProducers): the mixer and the FX
    // locks (stepModulation) end their latches at the switch frame, after those steps, also in the block a start
    // (CONTINUE) plays the old pattern's last steps in. Those steps' ratchet repeats after it do not latch the mixer
    // again (the FX locks ignore repeats).
    const bool otherPattern = r.switched && (r.sceneChanged || switcher_.previous().pattern != switcher_.state().pattern);
    if (ctx_.startedThisBlock || ctx_.stoppedThisBlock)
    {
        mixer_.releaseHolds(0);
        fx_.releaseLatches();
    }
    if (otherPattern)
    {
        mixer_.releaseHoldsAt(r.frame);
        fxReleaseAt_ = r.frame;
        perf_.retrig.endLatchesAt(r.frame, std::uint64_t {1} << mix::kLockVolume | std::uint64_t {1} << mix::kLockPan |
                                               std::uint64_t {1} << mix::kLockSend | std::uint64_t {1} << mix::kLockMute);
    }
    if (r.latched) // mute latch: the mutes of the scene that plays from r.frame (the model follows the event)
        landMutes(r, b.timing.scene);
}

// The latched tracks change by the message thread's rule (model/MuteLayers.h), on the engine's own two layers: SCENE
// memory changes the tracks' own mutes (an unmute also clears the track's pattern mutes in the scene), PATTERN memory
// the playing pattern's (an unmute of a track held by its own mute moves that mute to the scene's other patterns).
void Engine::landMutes(const seq::SwitchResult& r, int s) noexcept
{
    model::mutes::Layers was;
    for (int t = 0; t < kTracks; ++t)
        if (mixer_.strip(s, t).mute)
            was.scene = static_cast<std::uint16_t>(was.scene | 1u << t);
    for (int q = 0; q < seq::kPatterns; ++q)
        was.patterns[static_cast<std::size_t>(q)] = switcher_.patternMute(s, q);
    const int cur = switcher_.state().pattern;
    const auto memory = r.latchToPattern ? model::mutes::Memory::Pattern : model::mutes::Memory::Scene;
    const auto now = model::mutes::change(was, memory, cur, r.latchedMute, r.latchedUnmute);
    for (int q = 0; q < seq::kPatterns; ++q)
        if (const auto m = now.patterns[static_cast<std::size_t>(q)]; m != was.patterns[static_cast<std::size_t>(q)])
            switcher_.setPatternMuteSolo(s, q, m, switcher_.patternSolo(s, q));
    for (int t = 0; t < kTracks; ++t)
    {
        auto p = mixer_.strip(s, t);
        if (const bool mute = (now.scene >> t & 1u) != 0; p.mute != mute)
        {
            p.mute = mute;
            mixer_.setStrip(s, t, p, r.frame);
        }
    }
    if (const auto m = now.patterns[static_cast<std::size_t>(cur)]; m != was.patterns[static_cast<std::size_t>(cur)])
        mixer_.setPatternMuteSolo(m, switcher_.patternSolo(s, cur), r.frame); // the switcher's copy follows next block
}

std::uint16_t Engine::stepProducers() noexcept
{
    auto& b = *b_;
    const auto& tm = b.timing;
    const auto& pads = router_.padState();
    ribbon_.setSelectedTrack(pads.selected);
    ribbon_.setGrid(tm.patternStartPpq, switcher_.currentLength() * 0.25, tm.boundary.has, tm.boundary.ppq, tm.preCount);
    ribbon_.quantizePadHits(ctx_, router_); // REPEAT engaged: a pad press plays on the grid (before any stage sees it)
    sampling_.schedule(ctx_, b.timing, switcher_, &router_);
    stepMidiFxBegin();
    sequencer_.collect(ctx_, b.timing, router_);
    perf_.process(ctx_, b.timing, router_);
    ribbon_.collect(ctx_, router_, router_.pendingEvents());
    auto* scaleSample = pads.mode == notes::PadMode::Scale && sources_.type(pads.selected) == notes::TrackType::Sample
                            ? &sources_.sample(pads.selected)
                            : nullptr;
    if (scaleSample != nullptr)
        scaleSample->beginScalePadHits(router_.settings(tm.scene, pads.selected).padSemitones);
    beginTouchArp();
    router_.process(touchArp_.enabled() ? &touchArp_ : nullptr);
    mixer_.flushRelease(); // a switch's LATCH release, when no lock application came after its frame
    ribbon_.observe(router_.blockEvents(), pads);
    ribbon_.advanceUser();
    stepMidiFx();
    perf_.afterRouter(router_);
    return scaleSample != nullptr ? scaleSample->endScalePadHits() : 0;
}

void Engine::stepModulation() noexcept
{
    auto& b = *b_;
    pressure_.process(router_.padPressure()); // AT ATTACK / AT RELEASE (identity by default)
    lfos_.process(ctx_, b.timing.scene, router_.blockEvents(), matrix_, &sources_, pressure_.dest());
    motion_.process(ctx_, b.timing, matrix_);
    ribbon_.publish(matrix_);
    std::uint16_t aftertouchTracks = 0;
    for (int t = 0; t < kTracks; ++t)
        if (sources_.type(t) == notes::TrackType::Sample &&
            lfos_.params(b.timing.scene, t).useAftertouchMappings)
            aftertouchTracks = static_cast<std::uint16_t>(aftertouchTracks | (1u << t));
    ribbon_.publishPadMappings(matrix_, pressure_.held(), aftertouchTracks, pressure_.mappingTimes());
    seq::applyFxLocks(router_, fx_, fxReleaseAt_);
    fxReleaseAt_ = -1;
    matrix_.applyBlock(fx_, modSink_);
}

::fx::ProcessContext Engine::fxContext() const noexcept
{
    ::fx::ProcessContext pc {};
    pc.sampleRate = config_.sampleRate;
    pc.bpm = ctx_.bpm;
    pc.transportRunning = ctx_.playing;
    pc.ppqStart = ctx_.ppqStart; // a hosted effect's CLAP transport
    // The Ducker feed (FX-1240…1242): the router's rule — unmuted On / Half hits only, the later one in frame order.
    pc.triggerMask = router_.duckMask();
    pc.triggerOffset.fill(-1);
    for (std::uint32_t m = pc.triggerMask; m != 0; m &= m - 1)
    {
        const int t = __builtin_ctz(m);
        pc.triggerOffset[static_cast<std::size_t>(t)] = static_cast<std::int16_t>(router_.duckFrame(t));
    }
    std::uint16_t midi = 0;
    for (int t = 0; t < kTracks; ++t)
        if (sources_.type(t) == notes::TrackType::Midi)
            midi = static_cast<std::uint16_t>(midi | 1u << t);
    pc.midiTrackMask = midi;
    return pc;
}

void Engine::stepTracks() noexcept
{
    auto& b = *b_;
    b.auxActive = false; // the aux writers of this block (preview, metronome) start from nothing
    b.phonesAuxActive = false;
    fx_.beginBlock(fxContext(), ctx_.startedThisBlock);
    // Time stretch (step 8a): a queued backend swap, the governor (FX load + last block's MASTER TEMPO voices), the
    // tempo pair of every voice, and the priming budget handed out in track order before the parallel render.
    const int activeInserts = fx_.fillHooks(hooks_);
    stretch_.beginBlock(voice::stretch::governorInput(fx_, activeInserts));
    const int scene = router_.scene();
    for (const auto& fade : sequencer_.zeroLockFades())
        if (fade.scene == scene && sources_.type(fade.track) == notes::TrackType::Sample &&
            ! mixer_.stepsMuted(fade.track))
            sources_.sample(fade.track).fadeBeforeZeroLock(fade.frame, fade.locks);
    const bool scratchMode = ribbon_.scratchActive() && ! xfader_.stripEnabled() && ! xyFx_.stripEnabled();
    const std::uint16_t scratchTargets = scratchMode ? ribbon_.scratchTargets() : 0;
    const float scratchPos = scratchTargets != 0 ? ribbon_.scratchPos01() : 0.0f;
    const bool scratchContact = ribbon_.scratchContact();
    const bool scratchHold = ribbon_.scratchHold();
    const bool scratchDirect = ribbon_.scratchDirect();
    for (int t = 0; t < kTracks; ++t)
    {
        auto& src = sources_.sample(t);
        const bool scratch = (scratchTargets & (1u << t)) != 0;
        if (scratch || src.voice().scratchEngaged())
            src.voice().setScratch(scratch, scratchPos, scratchContact, scratchHold, scratchDirect);
        src.voice().setTempo(ctx_.bpm, stretch_.sampleTempo(scene, t));
        src.voice().grantPrimes(stretch_.grantPrimes(src.masterTempoStarts()));
    }
    // Tracks on a direct output leave the main bus (faded) for it (step 12).
    mixer_.setMainExcluded(outputs_.directTracks());
    // The analog filter (step 9 to 13): its ports this block, its track point around that track's inserts.
    using model::input::kInReturnL, model::input::kInReturnR;
    const auto control = fx_.analogFilterControls();
    if (control.highpass != feedAcc_.afsFx.highpass)
        analogFxHighpass_.store(control.highpass, std::memory_order_relaxed);
    feedAcc_.afsFx = control;
    const bool hasController = control.highpass >= 0;
    afs_.setFxControls(hasController ? control.drive : -1, hasController ? static_cast<int>(control.active) : -1);
    afs_.beginBlock(filterSendPort_, b.inputs[kInReturnL], b.inputs[kInReturnR], filterTransportHealthy_);
    slots_.setSerialTracks(afs_.wrapHooks(hooks_, mixer_));
    {
        const int ps = b.timing.scene, pp = b.timing.pattern;
        xfader_.beginBlock(ps, pp, ctx_, static_cast<double>(switcher_.patternLength(ps, pp)) * seq::kQuartersPerStep);
        hooks_.xfader = &xfader_;
    }
    xyFx_.routeOutput(outputs_.xyOutputs(outputs_.router().mode()), xfader_.groupB());
    const bool master = xyFx_.routedOutput() == 0 && xyFx_.routedTracks() != 0;
    hooks_.xyFx = master ? &xyFx_ : nullptr;
    mixer_.setXyTracks(master && xyFx_.routedTracks() > 0 ? static_cast<std::uint16_t>(xyFx_.routedTracks()) : 0);
    slots_.setKeepAlive(afs_.keepAliveMask());
    slots_.process(b, hooks_);
}

void Engine::stepSend() noexcept { mixer_.processSend(*b_, hooks_); }

void Engine::stepMaster() noexcept
{
    auto& b = *b_;
    outputs_.monitor(b, mixer_);
    // PREVIEW MONITOR = HEADPHONES: the headphones' own bus; with no headphone port (the desktop), MAIN as MASTER.
    if (preview_.active() && previewPhonesOnly_ && outputs_.hasPhones())
    {
        b.phonesAux.clear();
        preview_.render(b.phonesAux.l, b.phonesAux.r);
        b.phonesAuxActive = true;
    }
    else if (preview_.active()) // the preview clears aux: before the click, which adds to it
    {
        if (! b.auxActive)
            b.aux.clear();
        preview_.render(b.aux.l, b.aux.r);
        b.auxActive = true;
    }
    transport_.renderClick(ctx_, b);
    mixer_.processMaster(b, hooks_);
    afs_.processMaster(b); // MASTER → ANALOG FILTER → MAIN OUT (OVER watches the master with ACTIVE off)
}

void Engine::stepOutputs() noexcept
{
    const int xy = xyFx_.routedOutput();
    const int tracks = xyFx_.routedTracks();
    outputs_.process(*b_, mixer_, tracks != 0 ? &xyFx_ : nullptr, xy,
                     tracks > 0 ? static_cast<std::uint16_t>(tracks) : 0);
    if (tracks == 0 || xy < 0 || (xy > 0 && (outputs_.xyOutputs(outputs_.router().mode()) & (1u << xy)) == 0))
        xyFx_.skipOutputBlock();
}

void Engine::stepTaps() noexcept
{
    auto& b = *b_;
    outputs_.output(b);
    if (trackTap_ != nullptr)
    {
        bool silent = false;
        const float* gain = outputs_.router().muteAllGains(silent);
        trackTap_->capture(b.track, silent ? 0 : mixer_.stripOutputMask(), gain);
    }
    afs_.routeOutputs(b);
    afs_.endBlock();
    for (int c = 0; c < kOutputs; ++c)
    {
        const float* p = b.port[static_cast<std::size_t>(c)];
        outValid_[static_cast<std::size_t>(c)] = p != nullptr;
        float* direct = directOut_[static_cast<std::size_t>(c)];
        if (direct != nullptr && p != nullptr)
            std::memcpy(direct, p, sizeof(float) * kBlockFrames);
        else if (direct != nullptr)
            std::memset(direct, 0, sizeof(float) * kBlockFrames); // what process() writes for an invalid port
        else if (p != nullptr)
            std::memcpy((*outBlock_)[static_cast<std::size_t>(c)].data(), p, sizeof(float) * kBlockFrames);
    }
    sampling_.capture(ctx_, b, outputs_.resampleTap(0), outputs_.resampleTap(1), transport_.startFrame());
}
} // namespace engine
