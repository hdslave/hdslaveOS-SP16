// The engine (plan §5.1): every stage of the block in its fixed order, behind a period adapter.
//
//   process(io)       the device callback (audio thread): any period 1…kMaxPeriod frames, cut into 64-frame engine
//                     blocks. Inputs are one block late (a block reads the 64 input frames the device delivered before
//                     it: the latency the sampler compensates, SMP-027); outputs have no extra latency when the period is
//                     a multiple of 64, otherwise the remainder of a block waits for the next callback.
//   processBlock()    one engine block, steps 1–14 (one function per step in Engine.cpp):
//      1 drain        the bridge's messages and swaps (drainHook; engine/bridge wires it)
//      2 inputs       BlockBuffers::inputs ← the previous device block; SamplingStage::input (limiter, meters,
//                     the monitored input)
//      3 MIDI in      midi_rt::MidiStage::processIn (Appendix A.3: notes, CCs, scene select, Start / Stop / SPP,
//                     the clock follower's ticks)
//      4 sync         the transport's correction hook (MIDI clock follower / PRO DJ LINK beat grid), run by step 5
//      5 transport    TransportStage; ChainPlayer / Arranger; ScenePatternSwitcher (PATTERN QUANTIZE)
//      6 producers    Ribbon REPEAT quantising pad presses, live sampling boundaries, Sequencer, PerfStage
//                     (ratchets), Ribbon REPEAT hits, live pads →
//                     NoteRouter::process (choke, mute, scale, transpose → the sources)
//      7 modulation   LFO, MotionPlayer, Ribbon contributions, the FX step locks, ModMatrix::applyBlock
//      8 MIDI out     midi_rt::MidiStage::processOut (Appendix A.4: MIDI / AS-1 tracks, bank / program, clock out)
//      9 tracks       FxSlotBank::beginBlock + hooks; TrackSlots (source → FX1 → FX2 → strip), fork-join
//     10 send         Mixer::processSend
//     11 master       the input monitor, the metronome click (aux), Mixer::processMaster
//     12 outputs      OutputRouterStage::process (MAIN, OUT 3-4/5-6/7-8, PHONES / cue)
//     13 taps         OutputRouterStage::output (trim, mute-all), SamplingStage::capture (ring)
//     14 publish      events (EngineEvent queue), feeds (later)
//
// Threads: the constructor, prepare() and the stage set-up on the message thread before the audio starts; process()
// on the audio thread; the fork-join helper (optional) runs ForkJoin::workerLoop() on its own thread.
#pragma once

#include "base/rt/CaptureHub.h"
#include "base/rt/SeqLock.h"
#include "base/rt/SpscQueue.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/EngineEvent.h"
#include "engine/Topology.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxPlugin.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/XyFx.h"
#include "engine/midi_rt/MidiStage.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/OutputRouterStage.h"
#include "engine/mix/PeakHold.h"
#include "engine/mix/TrackLive.h"
#include "engine/mix/TrackSlot.h"
#include "engine/mix/Xfader.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/mod/PressureFollow.h"
#include "engine/mod/Ribbon.h"
#include "engine/notes/NoteRouter.h"
#include "engine/notes/TouchArp.h"
#include "engine/notes/mfx/MidiFxStage.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/Arranger.h"
#include "engine/seq/ChainPlayer.h"
#include "engine/seq/FollowPlayer.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "engine/sources/SourceBank.h"
#include "engine/taps/SamplingStage.h"
#include "engine/transport/TransportStage.h"
#include "engine/voice/PreviewVoice.h"
#include "engine/voice/SlicePadLocks.h"
#include "engine/voice/stretch/StretcherBank.h"
#include "model/InputCodes.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace engine
{
class TrackTap;

// One device callback's buffers: logical channels only (the app maps the device's physical channels).
//   in[c]   engine input channel c (model/InputCodes.h order), null = absent; numIn ≤ kMaxInputs
//   out[c]  logical output channel c = OutPort c / 2, side c % 2 (Topology.h order), then the direct outputs from
//           kDirectFirst; null = not present
struct AudioIO
{
    const float* const* in = nullptr;
    int numIn = 0;
    float* const* out = nullptr;
    int numOut = 0;
    int frames = 0;
    // The MIDI time anchor (plan §9.1): the callback's monotonic time (0 = none: synthetic time, offline renders and
    // tests) and the frames until the period's first output frame is heard (0 = unknown: two periods).
    std::int64_t timeNs = 0;
    int outputLatencyFrames = 0;
    bool filterTransportHealthy = true;
};

// The engine's events to the message thread (lossless as long as the UI drains them; a full queue counts drops).
class EventQueue final : public EventSink
{
public:
    static constexpr std::size_t kCapacity = 1024;
    bool pushEvent(const EngineEvent& e) noexcept override
    {
        EngineEvent stamped = e;
        stamped.exchanges = exchanges_;
        if (queue_.push(stamped))
            return true;
        ++dropped_;
        return false;
    }
    bool pop(EngineEvent& e) noexcept { return queue_.pop(e); } // message thread
    std::uint64_t dropped() const noexcept { return dropped_; }
    // A track exchange was applied (Engine::exchangeTracks): later events are stamped with one more.
    void exchanged() noexcept { ++exchanges_; }

private:
    base::rt::SpscQueue<EngineEvent, kCapacity> queue_;
    std::uint64_t dropped_ = 0;
    std::uint32_t exchanges_ = 0;
};

struct EngineConfig
{
    double sampleRate = base::kEngineRate;
    AudioTopology topology {};
    // D7: AllTypes pre-allocates every FX type in every slot (tests, goldens, the desktop); OnDemand holds the live,
    // the fading and one prefetched instance per slot (the unit) — the bridge then makes the instances (collect()).
    ::fx::Instances fxInstances = ::fx::Instances::AllTypes;
    bool fxSleep = false;
};

// What the UI shows of the engine (meters, play positions, transport), published once per device period through a
// SeqLock (wait-free for the audio thread; the UI's load() retries over a concurrent store). Peaks are the max |x|
// over the period's blocks (tracks post-fader, the send return, the master after the limiter; mix::MeterBlock order),
// clip bit m = meter m reached 1.0 in the period.
struct UiFeed
{
    float peak[mix::kMeters][2] {};
    // MIXER's peak readouts (freesp16, mix::PeakHold): the recent peak per meter, linear — held 2 s, then falling
    // 20 dB/s.
    float peakHold[mix::kMeters][2] {};
    std::uint32_t clip = 0;
    std::array<float, kTracks> position {}; // play position 0–1 of each track's sample voice, −1 idle
    std::array<voice::ResynthMarks, kTracks> resynth {}; // each track's TIME STRETCH GRAIN / WAVE marks (the waveform's)
    double ppq = 0.0;                       // the transport's position (the render's)
    double heardPpq = 0.0;                  // the position being heard (ppq less the output latency): the playhead
    double patternStartPpq = 0.0;           // where the current pattern's pass started (its step 1)
    double phaseOriginPpq = 0.0;            // POLYMETER: where the current pattern's run began (own-grid tracks' phase)
    long long patternPass = 0;              // zero-based pass since the pattern began to play
    double runStartPpq = 0.0;               // where the current pattern's run began to play (a switch's boundary, a start)
    std::uint64_t genSeed = 0, genStarts = 0; // GENERATE's chaos: the session seed and the transport starts since prepare
    float bpm = 0.0f;                       // the stored tempo
    bool playing = false;
    std::uint8_t scene = 0, pattern = 0;    // current scene / pattern (0-based)
    std::int8_t pendingScene = -1, pendingPattern = -1; // the switch the switcher has queued (−1 none)
    std::uint8_t patternStep = 0;           // the rendered step within the active pattern (0-based)
    std::int16_t arrangerRow = -1;          // the arrangement row the song plays (−1 none, ARR-007)
    std::uint8_t arrangerRemaining = 0;     // passes left in it, the current one included
    bool chainActive = false;               // a pattern chain plays or waits to (seq::ChainPlayer::active)
    std::int8_t chainNext = -1;             // SHIFT + a pattern key: the pattern the chain plays next (−1 none)
    std::uint64_t blocks = 0;               // engine blocks since prepare
    float afsOver = 0.0f;                   // the analog filter's OVER peak, held (OVER ≥ afs::kOverThreshold)
    std::int32_t afsLatency = 0;            // the loop's measured latency in frames (0 none, −1 failed)
    std::uint32_t afsPings = 0;             // measurements finished so far
    bool afsLoop = false;                   // the send and the return ports are there (else the filter passes through)
    fxbank::AnalogFilterControls afsFx {};  // controller insert values, including modulation
    bool afsLooping = false;                // ACTIVE and the loop in use
    fxbank::FxMeterFeed fx {};              // the metered FX slot's peaks and telemetry (the effect panel's visual)
    std::array<float, 2> xyPeak {};          // selected individual output, after device gain
    std::uint16_t xyOutputs = 1;            // available OutputAssign indices for the scene and device
    std::uint8_t xyOutput = 0;
    bool xyActive = false;
    std::array<base::MidiActivity, kTracks> midiActivity {};
    midi_rt::ScalePadHits scalePads {};     // sequenced pitches visible on the current SCALE pads
    std::uint8_t syncSource = 0;            // midi_rt::SyncSource
    float syncBpm = 0.0f;                   // the followed tempo shown (0 = INTERNAL, or none yet)
    bool syncLost = false;                  // the followed source is lost now (the transport keeps its tempo)
    std::int32_t periodFrames = 0;          // the device's period (the audio input's latency estimate)
    std::int32_t leadFrames = 0;            // frames from render to heard (the output latency; 0 = unknown)
    // XFADER (freesp16): the fader 0 = A … 1 = B, AUTO running and its progress 0–1, each track's crossfade gain.
    float xfadePos = 0.0f, xfadeProgress = 0.0f;
    bool xfadeAuto = false, xfadeEngaged = false;
    std::array<float, kTracks> xfadeGain {};
    // The selected track's FX inserts as heard (the knobs' live markers and the effect pictures; FxInsertLive).
    fxbank::FxInsertLive fxInserts {};
    // Every track's VOLUME, PAN, SEND and PITCH as heard (the docks' and the MIXER strips' live marks; TrackLive).
    mix::TrackLive trackLive {};
    std::array<int, 16> stripChord{};
    params::display::TouchArpMarks stripMarks{};
    int stripTrack = -1, stripBank = -1;
    std::array<float, model::kRibbonItems> stripValues{};
    int stripNotes = 0, stripStep = -1, stripPosition = -1;
    bool stripArmed = false;
    bool stripTaken = false;
    std::uint16_t ribbonTargets = 0;        // bit t = the strip's PITCH / USER act on track t (MOTION RECORD records it)
    std::uint8_t scratchStripLeds = 0;      // the audible SCRATCH touch or HOLD position, after ownership changes
};
static_assert(std::is_trivially_copyable_v<UiFeed>);

class Engine
{
public:
    static constexpr int kMaxPeriod = 4096;
    static constexpr int kInputs = model::input::kMaxInputs;
    static constexpr int kOutputs = kOutputChannels;
    // Set only while audio is stopped. The host owns the tap.
    void setTrackTap(TrackTap* tap) noexcept { trackTap_ = tap; }

    using DrainHook = void (*)(void* user, Engine&) noexcept;

    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator= (const Engine&) = delete;

    // ---- message thread ----
    void prepare(const EngineConfig& config); // builds and prepares every stage (allocates)
    void setDrainHook(DrainHook hook, void* user) noexcept
    {
        drain_ = hook;
        drainUser_ = user;
    }
    void setForkJoin(parallel::ForkJoin* fj,
                     mix::TrackSlots::HelperSplit split = mix::TrackSlots::HelperSplit::Fixed) noexcept
    {
        slots_.setHelperSplit(split);
        slots_.setForkJoin(fj);
    }
    struct DspTiming
    {
        base::rt::TimingHistogram drain, tracks, send, master; // drain: step 1, the bridge's messages
    };
    void setDspTiming(bool on) noexcept { measureDsp_ = on; }
    const DspTiming& dspTiming() const noexcept { return dspTiming_; } // read after audio stops
    double sampleRate() const noexcept { return config_.sampleRate; }

    // ---- audio thread ----
    void process(const AudioIO& io) noexcept;
    void processBlock() noexcept; // one engine block (process() calls it; tests may drive it directly)

    // ---- the stages (set-up and the bridge's typed setters run against these; tests inspect them) ----
    transport::TransportStage& transport() noexcept { return transport_; }
    seq::ScenePatternSwitcher& switcher() noexcept { return switcher_; }
    seq::ChainPlayer& chain() noexcept { return chain_; }
    seq::FollowPlayer& followPlayer() noexcept { return follow_; } // FOLLOW ACTIONS
    seq::Arranger& arranger() noexcept { return arranger_; }
    seq::Sequencer& sequencer() noexcept { return sequencer_; }
    seq::PerfStage& perf() noexcept { return perf_; }
    notes::NoteRouter& router() noexcept { return router_; }
    sources::SourceBank& sources() noexcept { return sources_; }
    mod::ModMatrix& matrix() noexcept { return matrix_; }
    mod::LfoStage& lfos() noexcept { return lfos_; }
    mod::MotionPlayer& motion() noexcept { return motion_; }
    const notes::TouchArp& touchArp() const noexcept { return touchArp_; }
    mod::Ribbon& ribbon() noexcept { return ribbon_; }
    mod::PressureFollow& pressureFollow() noexcept { return pressure_; } // AT ATTACK / AT RELEASE
    const mod::PressureFollow& pressureFollow() const noexcept { return pressure_; }
    afs::AnalogFilterSlot& analogFilter() noexcept { return afs_; }
    fxbank::FxSlotBank& fx() noexcept { return fx_; }
    const fxbank::FxSlotBank& fx() const noexcept { return fx_; }
    fxbank::XyFx& xyFx() noexcept { return xyFx_; }
    mix::Xfader& xfader() noexcept { return xfader_; }
    voice::stretch::StretcherBank& stretchBank() noexcept { return stretch_; }
    mix::Mixer& mixer() noexcept { return mixer_; }
    mix::TrackSlots& tracks() noexcept { return slots_; }
    mix::OutputRouterStage& outputs() noexcept { return outputs_; }
    taps::SamplingStage& sampling() noexcept { return sampling_; }
    voice::PreviewVoice& preview() noexcept { return preview_; }
    // PREVIEW MONITOR (BROWSE / FILES SETTING): false = MASTER + HEADPHONES (into aux, after the master fader), true =
    // HEADPHONES only (BlockBuffers::phonesAux; as MASTER where the device has no headphone port). Audio thread
    // (ControlId::PreviewPhones), from the next block.
    void setPreviewPhonesOnly(bool on) noexcept { previewPhonesOnly_ = on; }
    bool previewPhonesOnly() const noexcept { return previewPhonesOnly_; }
    midi_rt::MidiStage& midi() noexcept { return midi_; }
    const midi_rt::MidiStage& midi() const noexcept { return midi_; }
    notes::mfx::MidiFxStage& midiFx() noexcept { return mfx_; } // MIDI FX (EngineMidiFx.cpp)
    const notes::mfx::MidiFxStage& midiFx() const noexcept { return mfx_; }
    EventQueue& events() noexcept { return events_; }
    const BlockBuffers& buffers() const noexcept { return *b_; }
    const BlockContext& context() const noexcept { return ctx_; }
    std::uint64_t blocks() const noexcept { return ctx_.blockIndex; }

    // ---- the scene mirror (audio thread; the bridge calls these) ----
    // Copies the image into the per-scene tables; the current scene's single-scene stages follow at once.
    void installScene(const scene::SceneImage& image) noexcept;
    // Applies scene `s`'s tables to the single-scene stages (sample, playback, envelope, FX, routing scene). The
    // engine calls it at a scene switch; installScene calls it for the current scene.
    void activateScene(int s) noexcept;
    void landMutes(const seq::SwitchResult& r, int scene) noexcept; // the mute latch, at r.frame
    // One pattern's track mute (solo = false) or solo mask, as installScene sets it, without installing the scene again:
    // a mute or solo of MUTE / SOLO MEMORY's PATTERN layer leaves the playing FX locks and voices as they are. The
    // mixer hears an edit of the playing pattern at the next block start (ScenePatternSwitcher).
    void setPatternMask(int scene, int pattern, bool solo, std::uint16_t mask) noexcept;
    int currentScene() const noexcept { return b_->timing.scene; }
    int midiSceneAt(int frame) const noexcept
    {
        const auto& timing = b_->timing;
        return timing.sceneChanged && timing.boundary.has && frame < timing.boundary.frame ?
            switcher_.previous().scene : router_.scene();
    }
    // Live edits of the mirror (scene s, track t): applied to the stage when s is current.
    // setSample adopts one reference of `buffer` (the poster retained it) and releases the one it held (RT-safe: the
    // pool frees at refs 0, never the audio thread); the engine's destructor releases what is left.
    void setSample(int s, int t, const voice::SampleBuffer* buffer, bool keepVoice = false) noexcept;
    void setPlayback(int s, int t, const voice::PlaybackParams& p) noexcept;
    void setPlaybackField(int s, int t, voice::PlaybackField f, float value) noexcept;
    void setEnvelope(int s, int t, const mod::AmpEnvParams& p) noexcept;
    // The PLUGIN instrument of (scene s, track t) (null = none; owned by the bridge, which retires the one replaced).
    void setInstrument(int s, int t, sources::InstrumentSource* inst) noexcept;
    sources::InstrumentSource* instrument(int s, int t) const noexcept
    {
        return instruments_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    // The PLUGIN effect of (scene s, FX slot) (null = none; owned by the bridge, which retires the one replaced). The
    // current scene's runs in the FX bank (FxSlotBank::setPlugin: the one it replaces there lets go at once).
    void setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept;
    fxbank::FxPlugin* fxPlugin(int s, int slot) const noexcept;
    void clearFxPlugins() noexcept; // message thread, the engine stopped (the bridge's teardown): nothing is called
    // The slice table of (scene s, track t) (null = the default grid; owned by the bridge, which retires it).
    void setSliceMap(int s, int t, const voice::SliceMap* map) noexcept;
    // The TIME STRETCH WAVE table of (scene s, track t) (null = none: a WAVE note is silent; owned by the bridge, which
    // retires it). The current scene's voice plays it at once.
    void setWaveTable(int s, int t, const voice::wave::WaveTable* table) noexcept;
    const voice::wave::WaveTable* waveTable(int s, int t) const noexcept
    {
        return waveTables_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    // Tracks `a` and `b` of scene `s` exchange lanes (TRACK SETTING's swap; the bridge calls it just before it installs
    // the scene's new image, patterns and motion sets in the same block, bridge/TrackExchange.h): the samples, slice
    // maps and instruments the engine holds for the scene, and, when `s` is the current scene, everything that is
    // sounding or pending on the two lanes (exchangeStageTracks), so both tracks play on without a break.
    void exchangeTracks(int s, int a, int b) noexcept;
    const voice::SliceMap* sliceMap(int s, int t) const noexcept
    {
        return sliceMaps_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const voice::PlaybackParams& playback(int s, int t) const noexcept { return playback_.at(s, t); }
    const mod::AmpEnvParams& envelope(int s, int t) const noexcept
    {
        return env_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const voice::SampleBuffer* sample(int s, int t) const noexcept
    {
        return samples_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(t & (kTracks - 1))];
    }
    const fxbank::FxSlotState& fxScene(int s) const noexcept { return fxScenes_[static_cast<std::size_t>(s & (kScenes - 1))]; }
    // FX edits of scene s: the scene's snapshot follows, the bank too when s is current (FX-004: FX are per scene).
    void setFxSettings(int s, int slot, const fxbank::FxSlotSettings& settings) noexcept;
    void setFxType(int s, int slot, int type) noexcept;
    void setFxBypass(int s, int slot, bool on) noexcept;
    void setFxKnob(int s, int slot, int type, int k, float v01) noexcept;
    void setFxOption(int s, int slot, int type, int which, int v) noexcept;
    void setFxMode(int s, int mode) noexcept;
    // project.ribbon.pitchBottom / Top (cents): the ribbon takes both at once.
    void setRibbonPitch(bool top, int cents) noexcept
    {
        (top ? ribbonTop_ : ribbonBottom_) = cents;
        ribbon_.setPitchRange(ribbonBottom_, ribbonTop_);
    }

    // Plans installed with the chain / arrangement (bridge swaps; null = none).
    void setChainPlan(const seq::ChainPlan* p) noexcept { chainPlan_ = p; }
    void setArrangementPlan(const seq::ArrangementPlan* p) noexcept
    {
        arrangementPlan_ = p;
        arranger_.install(p);
    }

    // ---- live recording (audio thread) ----
    // Frames from the current block's start back to the frame that was being heard at monotonic time `timeNs` (0 =
    // now): the device clock's anchor (the MIDI stage's AudioClock) and its lead, the output latency. 0 without a
    // device clock (tests, offline renders); at most kMaxHeardLag back.
    static constexpr int kMaxHeardLag = 44100;
    int heardOffset(std::int64_t timeNs) const noexcept;

    // ---- the UI feed (any thread) ----
    // Independent of display refresh; the board's CV writer samples the latest block.
    int analogFxHighpass() const noexcept { return analogFxHighpass_.load(std::memory_order_relaxed); }
    UiFeed uiFeed() const noexcept { return feed_.load(); }

    // ---- the input tap (AUDIO INPUT BPM: domain/InputBpm; AUDIO IN sync: app/AudioBeatSync) ----
    // AUDIO IN SOURCE (an input code, model/InputCodes.h; UTILITY › SYNC, not the sampler's SOURCE; a mono code is
    // heard on both sides, code 3 means LINE IN; silence while its channels are missing), one engine block at a
    // time, written by the audio thread while anyone uses it (any thread; every acquire is released once).
    // kInputTapFrames long. inputTapOrigin(): the engine frame of tap frame 0 (tap frame f was processed in the
    // block that rendered frame f + origin), published before the head; it changes when the tap starts again.
    static constexpr int kInputTapFrames = 65536; // ≈ 1.5 s at 44.1 kHz
    void acquireInputTap() noexcept { inputTapUsers_.fetch_add(1, std::memory_order_relaxed); }
    void releaseInputTap() noexcept { inputTapUsers_.fetch_sub(1, std::memory_order_relaxed); }
    bool inputTapOn() const noexcept { return inputTapUsers_.load(std::memory_order_relaxed) > 0; }
    void setInputTapSource(int code) noexcept { inputTapSource_.store(code, std::memory_order_relaxed); }
    int inputTapSource() const noexcept { return inputTapSource_.load(std::memory_order_relaxed); }
    const base::capture::CaptureRing& inputTap() const noexcept { return *inputTap_; }
    std::int64_t inputTapOrigin() const noexcept { return inputTapOrigin_.load(std::memory_order_acquire); }

private:
    // The stages' part of exchangeTracks (EngineExchange.cpp): what each stage keeps per track of scene `s` that the
    // scene image does not carry, and the live state of the current scene's lanes.
    void exchangeStageTracks(int s, int a, int b) noexcept;
    void accumulateFeed() noexcept; // end of every block
    void publishFeed() noexcept;    // end of every process()
    base::rt::SeqLock<UiFeed> feed_ {};
    UiFeed feedAcc_ {};
    mix::PeakHold peakHold_ {};
    int feedFrames_ = 0; // frames accumulated into feedAcc_ since the last publish
    std::unique_ptr<base::capture::CaptureRing> inputTap_;
    std::atomic<int> inputTapUsers_ {0};
    std::atomic<int> inputTapSource_ {0}; // LINE IN
    std::atomic<std::int64_t> inputTapOrigin_ {0};
    std::array<float, kBlockFrames> silence_ {};
    void stepDrain() noexcept;
    void stepInputs() noexcept;
    void stepMidiIn() noexcept;
    void stepTransport() noexcept;
    std::uint16_t stepProducers() noexcept;
    void stepMidiFxBegin() noexcept; // 6, before the producers: the MIDI FX stage's block, its SHIFT and divert
    void stepMidiFx() noexcept;      // 6, after the router: the routed notes through the chains
    void midiFxPluginOut(const notes::mfx::Ev&) noexcept;
    void midiFxEndPluginNotes(int track, int frame, bool heldOnly = false) noexcept; // −1 = every track
    void midiFxForgetChord(int track) noexcept;
    void stepModulation() noexcept;
    void stepTracks() noexcept;
    void stepSend() noexcept;
    void stepMaster() noexcept;
    void stepOutputs() noexcept;
    void stepTaps() noexcept;
    ::fx::ProcessContext fxContext() const noexcept;

    EngineConfig config_ {};
    TrackTap* trackTap_ = nullptr;
    DrainHook drain_ = nullptr;
    void* drainUser_ = nullptr;

    // Stages (declaration order = construction order; the router and the sinks before their users).
    transport::TransportStage transport_;
    seq::ScenePatternSwitcher switcher_;
    seq::ChainPlayer chain_;
    seq::Arranger arranger_;
    seq::FollowPlayer follow_; // FOLLOW ACTIONS (step 5, before the chain)
    seq::Sequencer sequencer_;
    seq::PerfStage perf_;
    sources::SourceBank sources_;
    mix::Mixer mixer_;
    notes::NoteRouter router_;
    mod::ModMatrix matrix_;
    mod::LfoStage lfos_;
    mod::TrackModSink modSink_;
    mod::MotionPlayer motion_;
    mod::Ribbon ribbon_;
    notes::TouchArp touchArp_;
    notes::mfx::Ev touchPlugin_{};
    void beginTouchArp() noexcept;
    void renderTouchArp() noexcept;
    mod::PressureFollow pressure_;
    fxbank::FxSlotBank fx_;
    fxbank::XyFx xyFx_; // XY FX (freesp16)
    mix::Xfader xfader_; // XFADER (freesp16)
    mix::Hooks hooks_ {};
    afs::AnalogFilterSlot afs_;
    std::atomic<int> analogFxHighpass_ {-1};
    std::array<afs::AfsConfig, kScenes> afsScenes_ {};
    std::uint8_t directPresent_ = 0;
    bool filterTransportHealthy_ = true;
    bool filterSendPort_ = false; // this period's device has the FilterSend output
    mix::TrackSlots slots_;
    DspTiming dspTiming_;
    bool measureDsp_ = false;
    mix::OutputRouterStage outputs_;
    taps::SamplingStage sampling_;
    voice::PreviewVoice preview_; // the BROWSE preview (LIB-011), added into aux before the click
    bool previewPhonesOnly_ = false;
    EventQueue events_;
    midi_rt::MidiStage midi_;
    // MIDI FX (EngineMidiFx.cpp): the stage, and for PLUGIN tracks the chain's notes the engine ends itself (their Off
    // at `at`; held: INT64_MAX until the chain's Off) and the sequencer notes whose own Off the chain replaces.
    notes::mfx::MidiFxStage mfx_;
    struct MidiFxPluginNote
    {
        std::int64_t at = 0;
        std::uint32_t id = 0;
        std::int8_t semitones = 0;
        std::uint8_t track = 0;
    };
    static constexpr int kMidiFxPluginNotes = 256;
    std::array<MidiFxPluginNote, kMidiFxPluginNotes> mfxNotes_ {};
    int mfxNumNotes_ = 0;
    std::array<std::int32_t, kMidiFxPluginNotes> mfxSwallow_ {};
    int mfxNumSwallow_ = 0;
    // A PLUGIN track's held chord note in its chain (NOTE2–4 of a pad's press): ended with its trigger's Off.
    struct MidiFxChordNote
    {
        std::int32_t owner = 0;
        std::uint32_t id = 0;
        std::uint8_t track = 0;
    };
    static constexpr int kMidiFxChordNotes = 64;
    std::array<MidiFxChordNote, kMidiFxChordNotes> mfxChord_ {}; // oldest first
    int mfxNumChord_ = 0;
    std::uint16_t mfxChained_ = 0; // the PLUGIN tracks whose notes their chain played in the last block
    int fxReleaseAt_ = -1; // a pattern switch's frame: the FX LATCH locks end there (stepTransport → stepModulation)
    std::int64_t framesOut_ = 0; // engine frames handed to the device (the MIDI anchor's frame)
    const seq::ChainPlan* chainPlan_ = nullptr;
    const seq::ArrangementPlan* arrangementPlan_ = nullptr;

    // The per-scene tables of the single-scene stages (the rest keep their own per-scene tables).
    voice::PlaybackParamBlock playback_;
    std::array<std::array<mod::AmpEnvParams, kTracks>, kScenes> env_ {};
    std::array<std::array<const voice::SampleBuffer*, kTracks>, kScenes> samples_ {};
    std::array<std::array<const voice::SliceMap*, kTracks>, kScenes> sliceMaps_ {};
    std::array<std::array<const voice::wave::WaveTable*, kTracks>, kScenes> waveTables_ {};
    std::array<std::array<sources::InstrumentSource*, kTracks>, kScenes> instruments_ {};
    std::array<std::array<fxbank::FxPlugin*, fxbank::kFxSlots>, kScenes> fxPlugins_{};
    voice::SlicePadLocks slicePads_;
    voice::stretch::StretcherBank stretch_;
    std::unique_ptr<std::array<fxbank::FxSlotState, kScenes>> fxScenesStore_;
    std::array<fxbank::FxSlotState, kScenes>& fxScenes_;
    std::uint16_t installedScenes_ = 0;
    int ribbonBottom_ = -200, ribbonTop_ = 200; // model::RibbonSettings defaults

    std::unique_ptr<BlockBuffers> b_;
    BlockContext ctx_ {};

    // The period adapter: the device input of the block being collected and of the previous block (read by the
    // next engine block), and the output of the last block not yet handed to the device.
    using Block = std::array<float, kBlockFrames>;
    std::unique_ptr<std::array<Block, kInputs>> inCollect_, inReady_;
    std::array<bool, kInputs> inPresentCollect_ {}, inPresentReady_ {};
    int inFill_ = 0;
    std::unique_ptr<std::array<Block, kOutputs>> outBlock_;
    std::array<bool, kOutputs> outValid_ {};
    std::array<float*, kOutputs> directOut_ {}; // the device buffers stepTaps writes (process() only; else null)
    int outPos_ = kBlockFrames; // frames of outBlock_ already handed out (kBlockFrames = none left)
};
} // namespace engine
