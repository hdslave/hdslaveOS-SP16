// The engine's MIDI stage (plan §9; steps 3, 4 and 8 of the block, Engine.h). A plain member of engine::Engine; audio
// thread only except prepare(). It owns the MidiHub (the wire to the port threads of src/midi) and drives:
//
//   step 3  processIn   (MidiInApply.cpp) drain the ports, schedule at arrival + the fixed latency (InQueue), then
//                       per due event in time order — Appendix A.3:
//                         a PLUGIN track's IN channel is a keyboard's (pluginInput): keys 0–127 with their
//                         velocity, pitch bend, CCs (sustain and bank select included), channel / poly pressure and
//                         program change reach its instrument, CC123 releases and CC120 chokes it; on such a channel
//                         notes 0–15 trigger no track and CC0 / CC32 select no scene / pattern
//                         notes 0–15 (any channel) → SAMPLE track n+1; notes 24–72 (mapped channel) → each SAMPLE
//                         track of the channel at note − 48 (±12 under MASTER TEMPO); Note Off / On vel 0 releases
//                         the notes the same (port, channel, key) started (NoteRouter::midiOff)
//                         MIDI IN TO MIDI TRACKS (machine setting, default on): every key on the IN channel of a MIDI /
//                         AS-1 track plays through that track (keyboardNote); such a channel's keys reach SAMPLE
//                         tracks only in the pitched range 24–72 (notes 0–15 do not trigger tracks 1–16 there)
//                         the feedback guard (EchoGuard.h): a CC, or a key on a MIDI / AS-1 track's channel, that
//                         repeats what the stage sent on that channel in the last 200 ms is an echo and is dropped
//                         CCs of the catalogue's fixed map (params::forMidiCc; 21–23 over the track's sample, 46–51 /
//                         63–68 = FX1 / FX2 knob 1–6 of the current effect) → SAMPLE and THRU tracks of the channel;
//                         CC0 + CC32 scene / pattern select (any channel, 1–16, ≥ 16 → 16, 0 ignored; at the CC32;
//                         not while SAMPLING / EDIT is open; other MIDI ignored while a CC0 waits, ≤ 1 s); CC123 /
//                         CC120 ALL NOTE OFF of the channel's SAMPLE / THRU tracks; pitch bend → the strip (PITCH
//                         mode, SAMPLE tracks); poly / channel pressure → the held keys of the port and channel
//                         (NoteRouter::midiPressure); program change and SysEx are not received
//                         F8 (sync port, IN CLOCK) → ClockFollower; FA / FB / FC (IN START/STOP/CONTINUE); F2 (IN SONG
//                         POSITION)
//   step 4  correction  (MidiStage.cpp) the transport's correction hook while following: the follower's tempo and the
//                       phase steered onto its ticks (±5 %, a jump above ½ tick), plus the persistent NUDGE offset
//                       (resetNudge clears it); PRO DJ LINK and the audio input's beat grid arrive through the
//                       same hook (setBeatGrid / setAudioGrid); the audio grid is steered more gently (its beats
//                       are measured, not sent: a few ms of jitter) and jumps only from kAudioJump
//                       (a quarter's 1/16)
//   step 8  processOut  (MidiOutGen.cpp) MIDI and AS-1 tracks — Appendix A.4: per On / Half of the router, the ACTIVE
//                       PB / AT / CC values (EVERY TRIGGER, or ON CHANGE per port / channel / controller) then NOTE and
//                       NOTE2–4 (AS-1: NOTE alone) with the LENGTH gate (locks of the step applied); a MOTION RECORD
//                       lane of one of those rows plays in its value's place and, between triggers, is sent when it
//                       changes (laneOut: at most once per lane slot and kLiveCcIntervalS, the MIDI mixer's pace, only
//                       for ACTIVE rows of unbypassed pages, never over the sounding note's step lock); BANK MSB / LSB /
//                       PROGRAM (AS-1: after the NRPN preamble) on a scene change, the first Start and on request. Pattern
//                       mode adds pattern changes and later transport starts. The hanging-note guard handles stops, type
//                       and port changes. ClockOut sends clock, S/S/C and SPP.
//
// Output ports: MIDI tracks and the clock go to every port of setUnitOutPorts (A.2: the ports whose OUT MODE carries
// the unit's output; the merge and thru of the other modes are the port threads' business).
#pragma once

#include "engine/BlockContext.h"
#include "engine/midi_rt/ClockFollower.h"
#include "engine/midi_rt/ClockOut.h"
#include "engine/midi_rt/EchoGuard.h"
#include "engine/midi_rt/InQueue.h"
#include "engine/midi_rt/MidiWire.h"
#include "engine/midi_rt/OutScheduler.h"
#include "engine/midi_rt/TxTrack.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/PluginPlay.h"
#include "engine/mod/MotionPlayer.h"

#include <array>
#include <cstdint>

namespace engine
{
class Engine;
}
namespace engine::notes
{
struct NoteEvent;
}
namespace engine::sources
{
class InstrumentSource;
}

namespace engine::midi_rt
{
// A p.13, machine setting; AudioIn (v2): the beat of the monitored input (app/AudioBeatSync).
enum class SyncSource : std::uint8_t { Internal, ProDjLink, DinMidi, UsbMidi, AudioIn, Link };
enum class Enable : std::uint8_t { Clock, StartStop, NoteCc, SongPosition };     // A.1 IN / OUT enables
enum class CcResend : std::uint8_t { EveryTrigger, OnChange };                   // §9.2 (EVERY TRIGGER = manual)
enum class As1SceneProgram : std::uint8_t { Changed, Always, Hold };
enum class ClockLoss : std::uint8_t { KeepTempo, Stop };                         // SYN-013

struct MidiStats
{
    std::uint64_t received = 0, late = 0, notesIn = 0, ccsIn = 0, ticksIn = 0, sent = 0, dropped = 0, ignored = 0;
    std::uint64_t echoes = 0; // CCs and keys dropped by the feedback guard
};

// Last trigger block (1-based) for each pad in the selected SCALE layout. Zero means no hit.
struct ScalePadHits
{
    std::array<std::uint64_t, base::kPads> blocks {};
    int scene = -1, track = -1;
    int scaleType = 0, root = 60, window = 0, degreeOffset = 0;
    model::TrackType trackType = model::TrackType::Sample;
};

class MidiStage final : public notes::PluginPlaySource
{
public:
    static constexpr double kRemoteSelectWaitS = 1.0; // a CC0 waits ≤ 1 s for its CC32 (v2)
    static constexpr double kActivityS = 0.05;        // MidiActivity events at most every 50 ms per port
    static constexpr double kAudioJump = 1.0 / 16.0;  // the audio grid's phase error that jumps (quarters)
    static constexpr double kLiveCcIntervalS = 0.006; // a value sent while it moves (MIDI mixer, motion lanes): at most this often

    MidiStage() noexcept;
    void attach(Engine* engine) noexcept { engine_ = engine; }
    void prepare(double sampleRate) noexcept;
    MidiHub& hub() noexcept { return hub_; }

    // ---- settings (audio thread: the bridge's drain; tests) ----
    void setEnable(bool output, Enable which, bool on) noexcept;
    bool enabled(bool output, Enable which) const noexcept
    {
        return (output ? out_ : in_)[static_cast<std::size_t>(which)];
    }
    void setInChannel(int track, int channel) noexcept;  // 0 = OFF, 1–16
    void setOutChannel(int track, int channel) noexcept; // 1–16
    int inChannel(int track) const noexcept { return inChannel_[static_cast<std::size_t>(track & (kTracksMask))]; }
    int outChannel(int track) const noexcept { return outChannel_[static_cast<std::size_t>(track & (kTracksMask))]; }
    void setSyncSource(SyncSource s) noexcept;
    void setSyncPorts(int dinPort, int usbPort) noexcept; // which hub slots are "DIN" and "USB" (§9.2)
    void setUnitOutPorts(std::uint32_t mask) noexcept;
    void setClockLoss(ClockLoss l) noexcept { clockLoss_ = l; }
    void setClockWhileStopped(bool on) noexcept { clockWhileStopped_ = on; }
    void setCcResend(CcResend r) noexcept;
    // MIDI IN TO MIDI TRACKS (machine setting, default on): keys on a MIDI / AS-1 track's IN channel play through it.
    // Off: those keys are ignored (sample tracks keep the Appendix A rules). Held keys end with their Off either way.
    void setInToNoteTracks(bool on) noexcept { inToNoteTracks_ = on; }
    bool inToNoteTracks() const noexcept { return inToNoteTracks_; }
    void resetNudge() noexcept { nudgeOffset_ = 0.0; } // RESET (A p.72)
    void setAs1SceneProgram(As1SceneProgram policy) noexcept { as1SceneProgram_ = policy; }
    void requestBankProgram() noexcept { bankPending_ = true; }
    void setProgramPerPattern(bool on) noexcept;
    void beginProjectPrograms() noexcept { loadingPrograms_ = true; }
    void finishProjectPrograms(bool perPattern) noexcept;
    void setBeatGrid(const BeatGrid& g) noexcept { grid_ = g; } // tests; the listener publishes through the hub
    void setAudioGrid(const BeatGrid& g) noexcept { audioGrid_ = g; } // tests; AudioBeatSync publishes through the hub
    // MIDI / AS-1 track values per [scene][track] (Engine::installScene, ParamApply).
    void setTrack(int scene, int track, const TxTrack& t) noexcept;
    bool setTrackParam(int scene, int track, params::ParamId id, float value) noexcept;
    const TxTrack& track(int scene, int t) const noexcept;
    // The notes one MIDI / AS-1 trigger plays (A.4): NOTE (its lock) + the event's semitones and NOTE2–4 (AS-1: NOTE
    // alone, −1 = none). Track VELOCITY OFF follows the trigger. A step locked to OFF has no notes. LENGTH is in
    // frames at `bpm`. Both direct out and the MIDI FX stage take these same notes.
    struct NotePlay
    {
        std::array<int, base::kMidiNotesPerStep> keys {-1, -1, -1, -1};
        int velocity = 100;
        std::int64_t length = 0;
    };
    NotePlay notePlay(const notes::NoteEvent& e, int scene, double bpm) const noexcept;
    // A PLUGIN track's trigger as its instrument plays it (notes::PluginPlaySource): the same NOTE … NOTE4 with the
    // step's locks, in the playing scene; a held MIDI IN key plays NOTE + its semitones alone, as on a MIDI track.
    // TRACK SETTING VELOCITY selects the trigger's own velocity or full strength before MIDI FX. The MIDI NOTE
    // velocity value and locks only apply to external instruments.
    notes::PluginPlay pluginPlay(const notes::NoteEvent& on) const noexcept override;
    const ScalePadHits& scalePadHits() const noexcept { return scalePadHits_; }

    // ---- audio thread ----
    // Once per device period (Engine::process): the engine frame of the period's first frame, its monotonic time
    // (0 = synthetic), its frames and the frames until it is heard (0 = unknown).
    void beginPeriod(std::int64_t frame, std::int64_t timeNs, int frames, int leadFrames) noexcept;
    void processIn(const BlockContext& ctx) noexcept; // step 3 (before the transport advances)
    // Steps 4–5, before a scene switch replaces the track's instrument by another: the sustain pedal a keyboard holds
    // down on `old` is lifted on it (MidiInApply.cpp).
    void leaveInstrument(int track, sources::InstrumentSource& old) noexcept;
    void processOut(const BlockContext& ctx, std::uint16_t sampleScaleHits) noexcept; // step 8 (after the router and the modulation)
    // Tests: an event scheduled at an exact engine frame (as if it arrived with the fixed latency applied).
    void injectAt(MidiInEvent e, double frame) noexcept
    {
        e.generation = static_cast<std::uint16_t>(hub_.generation(e.port));
        queue_.schedule(e, frame);
    }

    // ---- reads ----
    bool following() const noexcept { return following_; }
    bool followingGrid() const noexcept { return sync_ == SyncSource::ProDjLink || sync_ == SyncSource::AudioIn || sync_ == SyncSource::Link; }
    SyncSource syncSource() const noexcept { return sync_; }
    // The followed tempo for the display (0 = INTERNAL, or nothing followed yet) and whether the source is lost now
    // (the clock silent, no PRO DJ LINK master, the audio input's beats not heard).
    float syncTempo() const noexcept { return sync_ == SyncSource::Internal ? 0.0f : shownTempo_; }
    bool syncLost() const noexcept;
    // Only the clock's Start / Continue start the transport (following, IN START/STOP enabled): the unit's PLAY arms
    // and waits (plan §9.3); the bridge drops a UI Play / Continue then.
    bool clockStarts() const noexcept { return following_ && in_[static_cast<std::size_t>(Enable::StartStop)]; }
    bool clockLost() const noexcept { return following_ && follower_.lost(blockStart_); }
    double nudgeOffset() const noexcept { return nudgeOffset_; } // quarters
    const ClockFollower& follower() const noexcept { return follower_; }
    ClockFollower& follower() noexcept { return follower_; }
    const OutScheduler& out() const noexcept { return outSched_; }
    const AudioClock& clock() const noexcept { return clock_; }
    int inputLatency() const noexcept { return InQueue::latencyFor(clock_.periodFrames()); }
    int syncPort() const noexcept { return sync_ == SyncSource::UsbMidi ? usbPort_ : dinPort_; }
    MidiStats stats() const noexcept;
    // Track exchange (Engine::exchangeTracks): the scene's MIDI track settings of tracks a and b, and, when `live`,
    // the notes they own and their note-track bits. The IN / OUT channels belong to the lanes (the project's MIDI
    // settings) and stay.
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;

private:
    static constexpr int kTracksMask = base::kTracks - 1;
    static void correction(void* self, double ppq, double& bpm, double& phase, double& tempo) noexcept;
    void correct(double ppq, double& bpm, double& phase, double& followed) noexcept;
    void updateFollowing() noexcept;
    // MidiInApply.cpp
    void handle(const DueEvent& d) noexcept;
    void realtime(const DueEvent& d) noexcept;
    void channelMessage(const MidiInEvent& e, int frame) noexcept;
    bool pluginInput(const MidiInEvent& e, int frame) noexcept;
    void liftPluginPedal(int track, int channel, int port = -1) noexcept;
    bool pushPedalLift(int track, int channel, int port = 0) noexcept;
    void retryOwed() noexcept;
    void releaseMidiInput(int track, int port = -1) noexcept;
    void note(const MidiInEvent& e, int frame, bool instrument) noexcept;
    bool keyboardNote(const MidiInEvent& e, int frame) noexcept; // true: a MIDI / AS-1 track listens on the channel
    void controlChange(int ch, int cc, int value, int frame) noexcept;
    void applyCc(int scene, int track, int cc, int value) noexcept;
    void select(int scene, int pattern) noexcept;
    bool trackIs(int track, bool sampleOnly) const noexcept; // SAMPLE (and THRU unless sampleOnly)
    void event(int kind, int track, int scene, int value, float amount) noexcept;
    // MidiOutGen.cpp
    void sendMixer(int scene, std::uint16_t tracks, std::uint32_t ports, std::int64_t at) noexcept;
    void trackOut(const BlockContext& ctx, std::uint32_t ports) noexcept;
    void keyboardOut(const notes::NoteEvent& e, int scene, std::uint32_t ports, std::int64_t at) noexcept;
    void endKeyboardOut(int track, bool send) noexcept; // track −1 = all; send = the Note Offs (else already ended)
    void markSent() noexcept;                           // the feedback guard's marks of this block's output
    void midiFxOut(std::uint32_t ports, std::uint16_t audible) noexcept; // the MIDI FX stage's notes of MIDI / AS-1 tracks
    void endHeldFx(std::uint32_t id, std::int64_t at) noexcept;           // a live note's held MIDI FX notes, by noteId
    void endAllHeldFx() noexcept;                                          // all of them (no output: OUT NOTE/CC off)
    void laneOut(int scene, std::uint16_t tracks, std::uint32_t ports, std::int64_t at) noexcept;
    void recordScalePadHits(const BlockContext& ctx, std::uint16_t sampleScaleHits) noexcept;
    void sendBankProgram(int scene, std::uint16_t mask, std::uint32_t ports, std::int64_t at,
                         std::uint32_t recallPorts, bool force) noexcept;
    void sendControl(std::uint32_t ports, int ch, const TxControl&, std::int64_t at) noexcept;
    void sendCc(std::uint32_t ports, int ch, int cc, int value, std::int64_t at) noexcept;

    Engine* engine_ = nullptr;
    MidiHub hub_;
    double sampleRate_ = base::kEngineRate;
    AudioClock clock_;
    InQueue queue_;
    ClockFollower follower_;
    OutScheduler outSched_;
    ClockOut clockOut_;

    // Settings (defaults: the model's MidiPortSettings — every enable on, track n ↔ channel n).
    std::array<bool, 4> in_ {true, true, true, true}, out_ {true, true, true, true};
    std::array<std::int8_t, base::kTracks> inChannel_ {}, outChannel_ {};
    SyncSource sync_ = SyncSource::Internal;
    int dinPort_ = 0, usbPort_ = 1;
    std::uint32_t unitOut_ = 0x3;
    ClockLoss clockLoss_ = ClockLoss::KeepTempo;
    bool clockWhileStopped_ = false;
    As1SceneProgram as1SceneProgram_ = As1SceneProgram::Changed;
    CcResend ccResend_ = CcResend::EveryTrigger;
    std::array<std::array<TxTrack, base::kTracks>, base::kScenes> tracks_ {};

    // Runtime state.
    bool following_ = false, correctionInstalled_ = false;
    int followPort_ = -1;
    enum class Pending : std::uint8_t { None, Start, Continue } pendingStart_ = Pending::None;
    double startPpq_ = 0.0, resumePpq_ = -1.0;
    // The master's transport as its Start / Continue / Stop said (Unknown until one came, and again after a clock loss,
    // another sync port or IN START/STOP switched): an SPP received while the unit is stopped is a loop when the master
    // plays (the count goes on from it), else a cue the transport is located to; a Stop keeps the cue only when the
    // master had said Stop.
    enum class Master : std::uint8_t { Unknown, Playing, Stopped } master_ = Master::Unknown;
    bool lostHandled_ = false, bankPending_ = true, startedOnce_ = false;
    double nudgeOffset_ = 0.0;
    const BeatGrid& activeGrid() const noexcept;
    BeatGrid grid_ {}, audioGrid_ {}, linkGrid_ {};
    std::uint32_t gridSeq_ = 0, audioGridSeq_ = 0, linkGridSeq_ = 0;
    std::int64_t blockStart_ = 0;
    ScalePadHits scalePadHits_ {};
    std::uint16_t audibleNoteMask_ = 0; // unmuted MIDI / AS-1 tracks in the previous block
    struct PadOutput
    {
        std::array<int, base::kMidiNotesPerStep> keys {-1, -1, -1, -1};
        std::uint32_t ports = 0;
        std::int32_t noteId = 0;
        int track = -1;
        std::uint8_t channel = 0, mode = 0, pressure = 0;
        // AT ATTACK / AT RELEASE (mod::PressureFollow::eases): the pad's pressure the value eases toward (0–127), the
        // eased value, and the pad lifted (it eases back to 0, then the entry ends).
        std::uint8_t target = 0;
        float level = 0.0f;
        bool lifted = false;
    };
    std::array<PadOutput, base::kPads> padOutput_ {};
    // The MIDI IN keys a MIDI / AS-1 track is sending (keyboardOut): the router's note id, the note, the channel and
    // the ports it went to, so the key's Off ends exactly that note whatever changed since (mapping, setting, type).
    struct KeyOutput
    {
        std::int32_t noteId = 0;
        int track = -1; // −1 = free
        std::uint8_t channel = 0, note = 0;
        std::uint32_t ports = 0;
    };
    static constexpr int kMaxKeyOutputs = 64; // = NoteRouter::kMaxHeldMidi (a key is played only when it can pair)
    std::array<KeyOutput, kMaxKeyOutputs> keyOutput_ {};
    bool inToNoteTracks_ = true;
    EchoGuard echo_;
    // Held MIDI FX notes (len < 0: a live note's chain output), until their Off: the key and channel they sound on.
    struct HeldFxNote
    {
        std::uint32_t id = 0;
        std::uint32_t ports = 0;
        std::int16_t key = -1;
        std::uint8_t channel = 0, track = 0;
    };
    static constexpr int kMaxHeldFx = 64;
    std::array<HeldFxNote, kMaxHeldFx> heldFx_ {};
    int numHeldFx_ = 0;
    std::array<std::array<std::uint8_t, kChannels>, kMaxPorts> padChannelPressure_ {};
    void publishPadChannelPressure(std::uint32_t ports) noexcept;
    void sendPolyPressure(const PadOutput& pad, std::uint32_t ports, std::uint8_t value, std::int64_t at) noexcept;
    void easePadPressure(std::uint32_t ports) noexcept;
    std::array<std::uint32_t, kMaxPorts> generation_ {};
    std::uint32_t changedPorts_ = 0;
    std::array<std::int8_t, base::kTracks> sustainPort_ {}; // last pedal-down sender per plug-in lane, −1 = up
    std::array<std::int8_t, base::kTracks> liftOwed_ {};    // a pedal lift a full block refused: its channel, −1 none
    std::uint16_t allOffOwed_ = 0, chokeOwed_ = 0; // bit t: a PLUGIN track's CC123 / CC120 a full block refused
    int remoteScene_ = -1;
    std::int64_t remoteSceneAt_ = 0;
    float shownTempo_ = 0.0f;
    struct MixerControlSent
    {
        int number = -1, value = -1, channel = -1;
        std::uint32_t ports = 0;
    };
    bool mixerActive_ = false;
    std::array<std::array<MixerControlSent, 3>, base::kTracks> mixerSent_ {};
    std::int64_t nextMixerFrame_ = 0;
    // MOTION RECORD lanes of MIDI rows (engine::mod::MotionPlayer::midiRows): what each track's rows last sent (bit r of
    // laneValid_ = laneSent_ holds row r, cleared while the row has no lane), the rows the track's sounding note locks
    // (its step lock wins until the next note), and when a moving lane value may next be sent.
    struct LaneSent
    {
        std::int16_t value = 0;
        std::int32_t slot = -1;
    };
    std::array<std::array<LaneSent, mod::kMidiMotionRows>, base::kTracks> laneSent_ {};
    std::array<std::uint32_t, base::kTracks> laneValid_{}, lockedRows_{},
        stripRows_{}; // strip overrides to restore on lift
    std::int64_t nextLaneFrame_ = 0;
    int lastScene_ = -1, lastPattern_ = -1;
    bool programPerPattern_ = false, loadingPrograms_ = false;
    std::uint32_t programPorts_ = 0;
    std::array<std::int64_t, kMaxPorts> activityAt_ {};
    // ON CHANGE cache: the last value sent per port / channel / controller (−1 = unknown; invalidated on a scene
    // change, a Start and a reconnect). PB and AT use controllers 128 and 129.
    std::array<std::array<std::array<std::int16_t, 130>, kChannels>, kMaxPorts> ccCache_ {};
    std::uint64_t notesIn_ = 0, ccsIn_ = 0, ticksIn_ = 0, ignored_ = 0, echoes_ = 0;
};
} // namespace engine::midi_rt
