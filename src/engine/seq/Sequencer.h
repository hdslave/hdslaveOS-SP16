// Step 6 of the engine block (plan §5.1; ported from v1 engine/sequencer/Sequencer): plays the current pattern of the
// current scene for every track into the NoteRouter, pairs every note it starts with its Off (plan §5.3), and records
// live hits.
//
//   timing     step s of a pattern sits at patternStartPpq + s × 0.25 (SEQ-002/003); odd steps (2nd, 4th, …) are
//              delayed by swing × 0.25 (SEQ-004: project.swing 0–75 % of a step); the step's offset — its own
//              (PatternData: OFF SET lock or cell micro timing), else the track's OFF SET — moves it by offset48 / 48
//              step (SEQ-005). collect() scans only the grid steps that can land in [p0, p1) (≤ 1 step early,
//              ≤ swing + 1 step late) and emits those whose final time is in [p0, p1): half-open, so every step fires
//              exactly once per pass, step 1 included on start (SEQ-014); a MIDI FX SHIFT moved earlier while the
//              track plays sounds the steps it moved before p0 at p0 (decided_ below). A negative offset on step 1
//              fires at the end of the previous pass; nothing fires before the pattern's first pass. Frame =
//              seq::frameAt(t).
//   passes     timing.patternStartPpq is the start of the pass that holds p0 (the switcher moves it at every wrap): the
//              sequencer counts the passes of a run (Where::pass) so "recorded this pass" and a late offset across the
//              wrap ("pass −1" of the block after it) stay exact; a new pattern, a start edge or a locate begins a run,
//              except a locate within the pass or by whole passes, which goes on with it.
//   switch     the boundary contract of engine/seq/ScenePatternSwitcher.h: with timing.boundary in the block the old
//              pattern (the previous block's, kept here) plays [p0, B) and frames [0, boundary.frame), the new one
//              (timing.*) [B, p1); stopped or counting in, the switch is immediate (no boundary).
//   events     FULL → NoteKind::On, HALF → Half, PARAM → LockOnly (SEQ-011), source Sequencer (TRIGGER MODE is
//              ignored for steps, SEQ-015), ducks for On / Half (SEQ-027), the cell's LockSet by pointer (owned by the
//              installed PatternData, alive ≥ 2 blocks after a swap).
//   gate       (new in v2) a track with a gate (setGateSteps: MIDI / AS-1 / PLUGIN tracks get LENGTH 0.25–64 steps, a
//              step's MidiLength lock overrides it; 0 = none, the sample tracks' default) gets every On / Half paired
//              with an Off of the same noteId, `gate` steps later at the tempo of the step (a later tempo change does
//              not move it, our choice). Pending Offs wait in a fixed min-heap of absolute frames; a refused push is
//              retried at the next block start; a full heap sends its earliest Off at once (counted). When the
//              transport stops or pauses every pending Off goes out at frame 0 of that block: no stuck notes.
//   generate   (GENERATE, model/Generative.h, engine/seq/Generative.h) a track with it on takes its triggers from a
//              Euclidean cell instead of, or together with, the stored steps (PLAY / GATE / ADD). The cell and the
//              chaos that moves it are a pure function of the transport clock, so a render repeats. A stored step
//              still contributes its velocity, offset, locks and retrigger when the cell hits it. Empty steps the
//              cell adds are full notes. The track is scanned even when the pattern stores no trigger for it.
//   condition  The step's CONDITION lock overrides its track's default. Test the unswung pattern pass before
//              rolling probability, even for independent loops, displaced steps and the zero-velocity lookahead.
//   chance     (STEP PROBABILITY, after tristantinus's SP-16 APP) a step plays with its PROBABILITY lock's chance, else its
//              track's (setTrackProbability, 0–100 %, 100 = always): a step that loses its roll emits nothing — no
//              note, no locks, no Off, no ratchets. The roll is a hash of the seed, the transport starts since prepare(),
//              the step's absolute grid position and the track: no state, the same for any block size, a repeat of
//              the same start plays the same steps (an offline render is repeatable and its stems agree with its mix),
//              and every new start of the live transport rolls anew (setChanceSeed varies the first one per session).
//   recording  armed and playing: every live On pad / MIDI hit (the router's LiveHitSink, PAD-005, SEQ-041/048) — and
//              every touch strip REPEAT hit of the running pass (origin kOriginRepeat, RIB-008) — is placed at its
//              exact PPQ, quantised (engine/seq/Quantize.h, PAD QUANTIZE as a 1/48-step grid) and sent as
//              EngineEvent::RecordedHit {track, step, velocity, offset48; a pitched hit's semitones; a SLICE-mode
//              pad's slice}; the message thread writes it inside the pass's CommandGroup. A hit whose stored trigger
//              plays later in the pass sets a per-track "recorded this pass" bit, so that step does not sound a second
//              time. ERASE held (SEQ-046) removes the track's triggers as the playhead passes: EngineEvent::ErasedStep,
//              the step is not played. Pre-count blocks play nothing; a hit late in the count-in that quantises onto
//              step 1 is recorded there (SEQ-044, our choice). PAD STARTS SEQ (SEQ-047): the first hit while stopped
//              and armed is recorded on step 1 and asks the transport to start (takeStartRequest).
//   key length a MIDI IN key or a pad recorded on a note track (a gate: MIDI / AS-1 / PLUGIN) is remembered until its
//              Off (onLiveRelease): EngineEvent::RecordedLength {track, step, scene, pattern; origin kOriginMidi for
//              a key, kOriginLive for a pad; amount = the steps from where it was heard to where its release was}
//              (domain::Recorder keeps a pad's on a PLUGIN track only). Stop and REC off forget held keys (their
//              steps keep the track's LENGTH); a key recorded while stopped (PAD STARTS SEQ) counts from the start.
//   polymeter  (ported from tristantinus's SP-16 APP, its own design; SequencerOwnGrid.cpp) a track whose loop or rate
//              is its own (PatternData::ownGridMask, model/TrackLoop.h) steps on its own grid from the run's phase
//              origin (Where::origin: the first pass of the run; a start edge on the same pattern keeps it, so a pause
//              and CONTINUE keep the phase) or from each pass (RESET PATTERN): grid point k plays loop step
//              start + k mod length, odd points swing by swing × the track's step (triplets straight), the step's
//              offset still moves it in 1/48 of a 1/16 step. Recording on such a track places a hit on its own grid
//              (PAD QUANTIZE OFF keeps the offset, any other value snaps to the track's step); PAD STARTS SEQ records
//              on the loop's first step. The pattern's own passes, switches and playhead are unchanged.
//   follow     (FOLLOW ACTIONS, engine/seq/FollowPlayer.h) setTrackSources: from a pass end on, a track plays another
//              pattern's steps of the scene (that pattern's loop and RATE for the track, the playing pattern's RESET;
//              FREE and N BARS count from the take-over), until another pattern plays or the transport stops. The block
//              is split at the take-over as at a switch. A live hit on such a track is recorded into the playing
//              pattern's own steps; ERASE leaves its source's steps alone. fenceAt: a follow STOP's pass end, nothing of
//              this block sounds from it on (the transport stops at the next block start).
//
// Real-time: index arithmetic only, no search, no allocation, lock sets by pointer.
#pragma once

#include "base/StepMask.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/EngineEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/Generative.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/Quantize.h"

#include <array>
#include <cstdint>

namespace engine::seq
{
struct RecordPitch // a pitched hit's semitones (EngineEvent::pitched / semitones), a SLICE pad's slice (slice)
{
    bool pitched = false;
    std::int8_t semitones = 0;
    std::int8_t slice = -1; // the slice a SLICE-mode pad played (EngineEvent::slice), −1 = none
};

class Sequencer final : public notes::LiveHitSink
{
public:
    static constexpr double kStepPpq = model::musictime::kQuartersPerStep;
    static constexpr int kMaxPendingOffs = kTracks * 16; // lint-ok: 16 overlapping notes per track
    static constexpr float kMaxGateSteps = 64.0f;        // MIDI LENGTH 0.25–64 steps
    static constexpr int kMaxSwing = 75; // project.swing %

    Sequencer() noexcept;
    Sequencer(const Sequencer&) = delete;
    Sequencer& operator= (const Sequencer&) = delete;

    // ---- message thread (set-up) ----
    void prepare(double sampleRate) noexcept;
    void setEventSink(EventSink* sink) noexcept { events_ = sink; } // EngineEvents out (null = none)

    // ---- audio thread ----
    // The object installed for (scene, pattern) (the engine's swap protocol retires the old one).
    // Track exchange (Engine::exchangeTracks): the scene's gate and offset of tracks a and b, and, when `live`, their
    // pending Offs, "recorded this pass" steps (ERASE stays with the lane the surface holds it on) and where their
    // steps were taken to under a moving SHIFT (decided_).
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;
    void install(int scene, int pattern, const PatternData* p) noexcept
    {
        patterns_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)] = p;
    }
    const PatternData* installed(int scene, int pattern) const noexcept
    {
        return patterns_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)];
    }
    void setSwing(int percent) noexcept; // project.swing 0–75 % of a step (SEQ-004)
    void setTrackOffset(int scene, int track, int offset48) noexcept;
    void setGateSteps(int scene, int track, float steps) noexcept; // 0 = no Off (sample tracks); 0.25–64
    // MIDI FX (engine/notes/mfx): the tracks whose MIDI FX a pattern turns OFF (their steps leave as NoteEvent::dry),
    // and a track's negative SHIFT (−1…0 steps; the steps of the other patterns play that much early, as a negative
    // OFF SET does: a step that would sound before PLAY waits for the next pass). Set every block by the MIDI FX stage.
    void setMidiFxOff(int scene, int pattern, std::uint16_t tracks) noexcept
    {
        midiFxOff_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)] = tracks;
    }
    void setEarlyShift(int track, double steps) noexcept
    {
        const double ppq = (steps < -1.0 ? -1.0 : (steps > 0.0 ? 0.0 : steps)) * kStepPpq;
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        early_[t] = ppq;
        const auto bit = 1u << t;
        earlyTracks_ = ppq < 0.0 ? earlyTracks_ | bit : earlyTracks_ & ~bit;
    }
    void setTrackCondition(int scene, int track, int value) noexcept;
    void setTrackProbability(int scene, int track, int percent) noexcept; // 0–100 (seq.probability)
    void setGenerative(int scene, int track, const GenSpec&) noexcept;
    const GenSpec& generative(int scene, int track) const noexcept
    {
        return gen_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    std::uint64_t chanceSeed() const noexcept { return seed_; }
    std::uint64_t chanceStarts() const noexcept { return starts_; }
    void setChanceSeed(std::uint64_t seed) noexcept { seed_ = seed; }    // message thread, before the transport runs
    void setRecordArmed(bool armed) noexcept;
    void setRecordQuantize(model::QuantizeUnit q) noexcept { quantize_ = q; }
    void setPadStartsSequence(bool on) noexcept { padStarts_ = on; }
    void setErase(int track, bool held) noexcept; // SEQ-046

    // Emits the due Offs and every step event whose time ∈ [p0, p1), split at the switch boundary (old pattern
    // before, new after). `timing` = BlockBuffers::timing (from the switcher and the transport).
    void collect(const BlockContext&, const BlockBuffers::Timing& timing, notes::NoteRouter&) noexcept;
    // Audio-only lookahead. A fade never emits an early note or applies the step's other locks.
    struct ZeroLockFade
    {
        std::uint8_t scene, track, frame;
        const notes::LockSet* locks;
    };
    std::span<const ZeroLockFade> zeroLockFades() const noexcept { return {zeroFades_.data(), numZeroFades_}; }
    void onLiveHit(const notes::NoteEvent&, bool pitched) noexcept override; // record capture → EngineEvent
    void onLiveRelease(const notes::NoteEvent&) noexcept override;           // a recorded key's length
    // The ratchet stage (engine/seq/PerfStage.h) pairs its repeats through these: a step event of this block's gate
    // in frames (0 = ungated), an Off for `noteId` at absolute frame `at`, and the step's own Off moved earlier (to
    // the first repeat: one key never overlaps itself).
    std::int64_t gateFrames(const notes::NoteEvent& step) const noexcept;
    // dry: the Off of a step whose pattern turns its MIDI FX OFF passes the chain by, as its On did.
    void scheduleOff(int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router, bool dry = false) noexcept;
    void clampOff(std::int32_t noteId, std::int64_t at) noexcept;
    bool takeStartRequest() noexcept // PAD STARTS SEQ: the engine posts Play to the transport
    {
        const bool r = startRequest_;
        startRequest_ = false;
        return r;
    }

    // ---- state (audio thread; tests after the block) ----
    int playStep() const noexcept { return playStep_; } // 0–127 of the current pattern at p0 (the playhead feed)
    bool armed() const noexcept { return armed_; }
    float swing() const noexcept { return static_cast<float>(swing_ / kStepPpq); } // 0–0.75 step
    model::QuantizeUnit recordQuantize() const noexcept { return quantize_; }
    int trackProbability(int scene, int track) const noexcept
    {
        return prob_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    std::uint64_t chanceSkipped() const noexcept { return chanceSkipped_; } // steps that lost their roll
    // The roll of one step: true = it plays. `percent` 0–100; `grid` = its absolute step index since the start.
    static bool chanceWins(std::uint64_t seed, std::uint64_t starts, long long grid, int track, int percent) noexcept;
    float gateSteps(int scene, int track) const noexcept
    {
        return gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    base::StepMask recordedThisPass(int track) const noexcept
    {
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        return suppress_[t] | suppressNext_[t];
    }
    int eventsThisBlock() const noexcept { return pushed_; }
    std::uint64_t routerDropped() const noexcept { return routerDropped_; }
    int pendingOffs() const noexcept { return numOffs_; }
    std::uint64_t offsForced() const noexcept { return offsForced_; } // Offs sent early because the heap was full
    std::int64_t clock() const noexcept { return clock_; }           // absolute frame of the next block
    double phaseOrigin() const noexcept { return cur_.origin; }       // POLYMETER: where the current run began (PPQ)
    long long patternPass() const noexcept { return cur_.pass; }
    double runStart() const noexcept { return cur_.runStart; }        // where the current run began to play (PPQ)
    // FOLLOW ACTIONS (FollowPlayer.h, step 5 of this block): from `at`, track t of (scene, pattern) plays the steps of
    // pattern sources[t] of the scene (−1 = its own); the next set replaces any set not yet taken over.
    void setTrackSources(int scene, int pattern, const std::array<std::int8_t, kTracks>& sources, double at) noexcept;
    int trackSource(int track) const noexcept { return src_[static_cast<std::size_t>(track & kTrackMask)] - 1; }
    void clearTrackSources() noexcept { clearSources(); } // every track back on its own steps now (song mode, restart)
    void fenceAt(double ppq) noexcept // a follow STOP: nothing of this block from `ppq` on
    {
        fence_ = ppq;
        fenced_ = true;
    }

private:
    static constexpr int kSceneMask = kScenes - 1, kPatternMask = base::kPatterns - 1, kTrackMask = kTracks - 1;

    // The pattern a segment plays: `start` = timing.patternStartPpq, `pass` = that pass's number since the run began,
    // `first` = no earlier pass of this run exists (a step of "pass −1" only fires when it is false).
    struct Where
    {
        int scene = 0, pattern = 0;
        double start = 0.0;
        long long pass = 0;
        bool first = true;
        double origin = 0.0; // POLYMETER: the run's phase origin (own-grid tracks start their loop there)
        double runStart = 0.0; // where the run began to play: a switch's boundary, a start, a locate off its passes
    };
    struct PendingOff
    {
        std::int64_t at = 0; // absolute frame
        std::int32_t noteId = notes::kNoNote;
        std::uint8_t track = 0;
        bool dry = false; // NoteEvent::dry
    };

    Where follow(const BlockContext& ctx, const BlockBuffers::Timing& timing) const noexcept;
    void emit(const Where& w, double a, double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept;
    // The step the hit was recorded on, −1 = none.
    int record(int track, int velocity, double hitPpq, const Where& w, bool current,
               std::uint8_t origin = EngineEvent::kOriginLive, RecordPitch pitch = {}) noexcept;
    void holdKey(const notes::NoteEvent& e, int step, const Where& w, double onPpq, bool waitsForStart) noexcept;
    void push(EngineEvent::Kind kind, int track, int step, int value, int offset48,
              std::uint8_t origin = EngineEvent::kOriginLive, RecordPitch pitch = {}, int scene = -1,
              int pattern = -1) noexcept;
    void clearSuppress() noexcept;
    void advancePass(long long pass) noexcept;
    // POLYMETER (SequencerOwnGrid.cpp): the own-grid tracks of a segment, and a hit recorded on one.
    void emitOwn(const Where& w, const PatternData& pd, unsigned sources, double a, double b, bool current,
                 notes::NoteRouter& router, int frameEnd) noexcept;
    int recordOwn(int track, int velocity, double hitPpq, const Where& w, const PatternData& pd, bool current,
                  std::uint8_t origin, RecordPitch pitch) noexcept; // the step recorded, or -1
    bool ownGrid(const PatternData* pd, int track) const noexcept
    {
        return pd != nullptr && (pd->ownGridMask >> (track & kTrackMask) & 1u) != 0;
    }
    // One own-grid track: segments from `base` every `period` quarters (0 = one), none before `firstAt`; `live` = the
    // run's recording state applies (ERASE, "recorded this pass", PAD STARTS SEQ).
    void emitGrid(const Where& w, const PatternData& pd, int track, const model::trackloop::Grid& g, double base,
                  double period, double firstAt, double a, double b, bool live, bool dry, notes::NoteRouter& router,
                  int frameEnd) noexcept;
    bool mfxOff(int scene, int pattern, int track) const noexcept // the pattern's MIDI FX OFF for the track (dry steps)
    {
        return (midiFxOff_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(pattern & kPatternMask)]
                    >> (track & kTrackMask) & 1u) != 0;
    }
    // FOLLOW ACTIONS: track t of segment w plays another pattern's steps; the take-over; back to every track's own.
    bool sourced(const Where& w, int track) const noexcept
    {
        return (srcMask_ >> (track & kTrackMask) & 1u) != 0 && w.scene == srcScene_ && w.pattern == srcPattern_;
    }
    // The MIDI FX SHIFT (PPQ, ≤ 0) of track t's steps in segment w: none when the pattern they come from has its MIDI FX
    // OFF.
    double shiftOf(const Where& w, int track) const noexcept
    {
        const auto t = static_cast<std::size_t>(track & kTrackMask);
        const bool dry = sourced(w, track) ? mfxOff(w.scene, src_[t] - 1, track) : mfxOff(w.scene, w.pattern, track);
        return dry ? 0.0 : early_[t];
    }
    double zeroLockScanEnd(double end, double epsilon, bool hasZeroLocks) const noexcept;
    void queueZeroLockFade(int scene, int track, double at, double from, const notes::LockSet*) noexcept;
    void applyCut() noexcept;
    void clearSources() noexcept;

    bool generateStep(StepCell& cell, const GenSpec& spec, bool stored, int phase, int span, GenClock clock,
                      int track) noexcept;
    static float gateOf(float trackGate, const notes::LockSet* locks) noexcept;
    bool conditionMet(const Where& w, int track, const notes::LockSet* locks, double gridPpq) const noexcept;
    bool stepWins(int scene, int track, const notes::LockSet* locks, double gridPpq, double gridUnit) const noexcept;
    // Pending Offs (min-heap on `at`).
    void flushOffs(notes::NoteRouter& router, std::int64_t until, bool all) noexcept;
    bool pushOff(int track, std::int32_t noteId, int frame, notes::NoteRouter& router, bool dry) noexcept;
    void heapPush(const PendingOff&) noexcept;
    PendingOff heapPop() noexcept;

    EventSink* events_ = nullptr;
    std::array<std::array<const PatternData*, base::kPatterns>, kScenes> patterns_ {};
    std::array<std::array<std::int8_t, kTracks>, kScenes> trackOffset_ {};
    std::array<std::array<float, kTracks>, kScenes> gate_ {};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> condition_ {};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> prob_ {}; // seq.probability (filled with 100)
    std::array<std::array<GenSpec, kTracks>, kScenes> gen_ {};
    std::array<std::uint16_t, kScenes> offsetTracks_ {}; // tracks with a nonzero track OFF SET
    std::array<std::uint16_t, kScenes> genVoice_ {}; // bit t: GENERATE can sound with no stored trigger (PLAY, ADD)
    std::uint64_t seed_ = 0, starts_ = 0, chanceSkipped_ = 0;
    double swing_ = 0.0; // in PPQ
    std::array<std::array<std::uint16_t, base::kPatterns>, kScenes> midiFxOff_ {}; // MIDI FX OFF per pattern
    std::array<double, kTracks> early_ {}; // negative MIDI FX SHIFT per track, PPQ (≤ 0)
    std::uint32_t earlyTracks_ = 0; // bit t: early_[t] < 0
    std::uint16_t aheadTracks_ = 0; // tracks with steps already decided past the last segment end
    // A SHIFT that moves while the track plays: per track, the time without SHIFT (grid + OFF SET) up to which its steps
    // were sounded or passed over (decided_), carried to the next segment of the same pattern that continues it. A
    // segment [a, b) takes the steps from there to b minus its SHIFT, so each step is taken once: a SHIFT moved toward 0
    // waits for the steps it already sounded early, and one moved earlier sounds the steps it moved before a at a. A
    // segment that does not continue the last one (a start, a locate, another pattern, another track source) begins at
    // a minus its SHIFT, as a steady SHIFT always does. segFrom_ is only valid for the tracks in segMoved_,
    // where the start differs from a minus SHIFT. Other tracks use the exact [a, b) test of the shifted time.
    std::array<double, kTracks> decided_ {}, segFrom_ {};
    std::array<std::uint8_t, kTracks> decidedSrc_ {};
    std::uint16_t segMoved_ = 0;
    double decidedEnd_ = 0.0;
    int decidedScene_ = -1, decidedPattern_ = -1;
    bool decidedValid_ = false;
    double sampleRate_ = base::kEngineRate;
    model::QuantizeUnit quantize_ = model::QuantizeUnit::Step; // PAD QUANTIZE default 1/16 (SEQ-042)
    bool armed_ = false, padStarts_ = false, startRequest_ = false;
    std::uint16_t erase_ = 0;
    // "Recorded this pass": bit s = step s of the track must not sound again — for grid pass supBase_ (suppress_) and
    // the one after it (suppressNext_: a hit quantised onto the next pass's step 1).
    std::array<base::StepMask, kTracks> suppress_ {}, suppressNext_ {};
    long long supBase_ = 0;
    // POLYMETER: an own-grid track's "recorded this pass" points (their grid times; bit i of `used` = slot i holds one),
    // and PAD STARTS SEQ's "the run's first point" (bit t of ownFirst_). A recorded point waits until it plays: at most
    // its track's OFF SET (+1 step) and SWING (0.75 of a grid step) past the hit, plus half a grid step for the snap,
    // so on the finest grid (1/32) up to (0.25 + 0.094 + 0.0625) / 0.125 → 4 recorded points can wait at once.
    static constexpr int kOwnWaiting = 4; // lint-ok: see above
    struct OwnSuppress
    {
        std::array<double, kOwnWaiting> at {};
        std::uint8_t used = 0;
    };
    std::array<OwnSuppress, kTracks> ownSuppress_ {};
    std::uint16_t ownFirst_ = 0;
    // FOLLOW ACTIONS: per track its source pattern + 1 (0 = its own steps) for srcScene_ / srcPattern_, where it took
    // over, the next set (from cutAt_), and a STOP's fence.
    std::array<std::uint8_t, kTracks> src_ {}, srcNext_ {};
    std::array<double, kTracks> srcOrigin_ {};
    std::uint16_t srcMask_ = 0;
    int srcScene_ = -1, srcPattern_ = -1;
    double cutAt_ = 0.0, fence_ = 0.0;
    bool cutPending_ = false, fenced_ = false;

    // The block being processed (collect → onLiveHit, same block).
    bool playing_ = false, preCount_ = false, hasPrev_ = false, boundary_ = false;
    int boundaryFrame_ = 0, firstFrame_ = 0; // start block: no step before the transport edge
    double p0_ = 0.0, ppf_ = 0.0, p1_ = 0.0, zeroLockUntil_ = 0.0;
    int zeroFadeFrames_ = 44;
    std::array<ZeroLockFade, notes::NoteRouter::kMaxEvents> zeroFades_ {};
    std::size_t numZeroFades_ = 0;
    std::int64_t blockStart_ = 0, clock_ = 0; // absolute frames of this block / the next one
    Where cur_ {}, prev_ {};
    Where older_ {};          // the run before the current one (a pattern switch): where a hit heard before it goes
    bool hasOlder_ = false;
    int playStep_ = 0, pushed_ = 0;
    std::uint64_t routerDropped_ = 0, offsForced_ = 0;

    std::array<PendingOff, kMaxPendingOffs> offs_ {};
    int numOffs_ = 0;

    // Recorded MIDI IN keys still held (key length), at most as many as the router pairs.
    struct HeldKey
    {
        std::int32_t noteId = notes::kNoNote; // kNoNote = free
        double onPpq = 0.0;
        std::uint8_t track = 0, step = 0;
        std::int8_t scene = 0, pattern = 0;
        bool waitsForStart = false; // recorded while stopped: measured from the first played block
        std::uint8_t origin = EngineEvent::kOriginMidi; // a MIDI IN key's, or a pad's (kOriginLive)
    };
    std::array<HeldKey, notes::NoteRouter::kMaxHeldMidi> heldKeys_ {};

    // Keep the optional RANDOM history out of the data used on every block.
    std::array<RandomHalf, kTracks> randomHalf_{};
};
} // namespace engine::seq
