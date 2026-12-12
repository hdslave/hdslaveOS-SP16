// FxProcessor — one FX slot (spec effect-shell.md "Processor requirements" FX-040…051; research
// docs/effects/fx-processors.md, CC BY 4.0). Operation for operation equal to the MIT models tools/fx/fx_processors.py
// (MasterProcessor, SendProcessor, InsertProcessorFull, MuteSmoother) and effectbase.py (InsertProcessor), so the
// processor goldens (tests/golden/fx_shell, subject fx.processor) match them within 1e-6 with the exact swap block.
//
// One instance of every type the slot supports, built and prepared on the message thread (FX-005/040), each wrapped in
// its own FxShell; a type change only switches the index (never allocates):
//
//   requestType(t)   FX-041/042: from Off, t is current at once and activates at the next block; otherwise the current
//                    effect stops (N_shell fade), the processor polls it at each block start and swaps at the first
//                    finished block (3 blocks later at 64 frames), then activates t (reset + fade-in). A later request
//                    re-arms the stop and replaces the pending type. t = −1 is Off.
//   process(L, R)    Insert: dry copy → bypass MuteSmoother → poll/swap → effect → bypass crossfade (FX-044)
//                    Send:   input mute (Off, disabled) → dry copy → poll/swap unless disabled → effect → bypass
//                            crossfade (FX-043/046/047)
//                    Master: dry copy → poll/swap → effect → bypass crossfade (a disabled Master swaps without
//                            activating, FX-046/047)
//                    The tempo is clamped to 1…999 BPM (FX-049). Bus effects see no triggers (FX-050) unless
//                    they explicitly request source-track hits, as DUCKER does.
//   setDisabled(b)   FX-047 (FX mode, MIDI tracks): stop fade; re-enable = full re-activation (+ N_mute unmute on
//   Send). idle()           Off (or disabled and settled) with no ramp: process() returns at once — the idle
//   slot.
//
// Plus the Sixteen additions: silenceAndClear() (FX-036 second STOP: output fade over N_mute, kClearState, fade back
// in), retrigger() (FX-089), per-type parameter and option state kept across type changes (FX-006), peak meters.
//
// Instances (plan D7). AllTypes (v1, the goldens and the benches): build() creates one instance of every type.
// OnDemand (the engine on the unit): build() creates none; the slot holds at most the current (live or fading), the
// pending and one prefetched instance, and an instance of any other type is released (≤ 2 in use, ≤ 3 while a
// prefetch for a queued type waits). The message thread makes instances (makeInstance) and the audio thread adopts
// them (adopt): a requested type without an instance plays as Off until its instance arrives, then activates as a
// type change does (reset + fade-in, the stored parameters FX-056). missing() tells the message thread which type
// the slot waits for; presentMask() which types it holds. Released instances wait in a small outbox for the caller
// to take (takeReleased) and free off the audio thread. With the instance there before the type change the output
// equals AllTypes bit for bit; a type used again starts from a fresh instance, as at its first use (what an effect's
// reset() keeps across activations — the Filter's cutoff glide, ring contents a reset leaves — does not carry over
// from its previous use; our choice, the price of D7).
//
// RING (an Insert slot's lock end mode, after tristantinus's SP-16 APP; engine/fx/FxSlotBank.h): a RING lock that
// plays asks for one spare instance of the slot's type (spareWanted(); the message thread makes it, adoptSpare() takes
// it). When the lock ends, ringOut() turns the running instance, with every value it has, into the tail: its own copy
// of the shell, whose input fades to zero over kRingFadeMs while the spare takes the live input at the slot's values,
// fading in over the same time. The tail's output is added after the bypass crossfade (BYPASS does not cut it). It rings
// until it has stayed under kRingSilent for kRingQuietMs (at most kRingMaxMs, then it fades out over kRingFadeMs) and
// becomes the spare again. killTail() fades it out over kRingFadeMs (a new RING throw). No spare = ringOut() is false
// (the lock ends as STEP). A type change drops the spare and fades the tail out; both then leave through the outbox.
// Cost only where RING is used: one more instance, and a second shell's process() while a tail rings.
//
// Threads: build()/prepare()/makeInstance() on the message thread (allocate); missing()/presentMask()/spareWanted() on
// any thread; everything else on the audio thread (noexcept).
#pragma once

#include "fx/EffectBase.h"
#include "fx/FxShell.h"
#include "dsp/Ramps.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace fx
{
enum class Instances : std::uint8_t
{
    AllTypes, // one instance of every type, built up front (v1)
    OnDemand  // D7: the live, the fading/pending and one prefetched instance
};

class FxProcessor
{
public:
    static constexpr int kOutbox = 8;

    FxProcessor() = default;
    ~FxProcessor(); // message thread: frees the instances still waiting in the outbox
    FxProcessor(const FxProcessor&) = delete;
    FxProcessor& operator=(const FxProcessor&) = delete;

    // Message thread: one instance per type (types in slot order, e.g. listFor(registry, kind)). Re-building drops
    // the previous instances.
    void build(SlotKind kind, std::span<const EffectDescriptor* const> types, Instances mode = Instances::AllTypes);
    // Message thread: prepares every instance (allocates their buffers) and every shell. H073/H078: rebuild only on a
    // sample-rate change (stop, prepare, re-activate). Returns false if maxBlock < 64.
    bool prepare(double sampleRate, int maxBlock);
    // After prepare(): a Send slot starts with its input mute open, as the reference processor does, so a slot that
    // starts Off passes one N_mute decaying ramp of the bus (FX-048, reference quirk profile and goldens only).
    void setReferenceStartUp() noexcept;

    void requestType(int type) noexcept; // −1 = Off; out of range = Off
    void setBypass(bool on) noexcept;    // N_mute crossfade to the dry copy (Insert FX-044, Send/Master FX-046)
    void setDisabled(bool on) noexcept;  // FX-047
    void setParam(int type, int k, float v01) noexcept; // per-type state (FX-006), applied now (block start)
    void setOption(int type, int which, int value) noexcept;
    void setQuirkProfile(std::uint32_t mask) noexcept; // every instance, at its next activation (FX-053)
    void retrigger() noexcept;                         // FX-089: current and pending instance
    void silenceAndClear() noexcept;                   // FX-036

    // Exactly 64 frames, in place. Returns false when the output is silence the caller may skip (Send only: Off or
    // disabled and settled; the buffer is then left as it was); true otherwise.
    bool process(float* left, float* right, const ProcessContext& ctx) noexcept;
    bool idle() const noexcept { return idle_; }
    // Silent sleep (the units; off by default, so the goldens never see it): an Insert or Send slot whose input stayed
    // below kSleepInput and whose output below kSleepOutput for kSleepBlocks in a steady state (no type change, fade,
    // bypass ramp, kill or RING tail) stops calling its effect once the type's quiet window also elapses. A bypassed
    // slot counts, but only once the effect's own output (which the bypass drops) is below kSleepOutput too. The first
    // louder input, or any type / bypass / disable / kill, wakes it, with the effect as it was (its tail below
    // −120 dBFS) except that an LFO moves on by the time it slept, so it comes back in step. A retrigger (PLAY with LFO
    // restart on) does not wake it: the effect restarts its LFO and moves it on from there when it wakes. Asleep, an
    // Insert slot's track needs no rendering for it (FxSlotBank::insertRings) and a Send slot's silent bus is skipped.
    static constexpr float kSleepInput = 1.0e-7f, kSleepOutput = 1.0e-6f; // −140 / −120 dBFS
    static constexpr int kSleepBlocks = 345;                              // 0.5 s of 64-frame blocks
    static constexpr int kQuietBlocksCap = 0x3fffffff;                    // the quiet count stops here (no overflow)
    void setSleepWhenSilent(bool on) noexcept { sleepEnabled_ = on, asleep_ = false, quietBlocks_ = 0, sleptFrames_ = 0; }
    bool asleep() const noexcept { return asleep_; }
    // The mixer can skip a silent track entirely. Count that block just as process() would.
    void skipSilentBlock() noexcept
    {
        if (asleep_)
            sleptFrames_ += base::kBlockFrames;
    }
    bool needsSilentInput(const ProcessContext& ctx) const noexcept
    {
        const auto* e = effect(cur_);
        return e != nullptr && e->needsSilentInput(ctx);
    }

    SlotKind kind() const noexcept { return kind_; }
    int typeCount() const noexcept { return static_cast<int>(effects_.size()); }
    const EffectDescriptor* descriptor(int type) const noexcept;
    int current() const noexcept { return cur_; }
    int pending() const noexcept { return pend_; }
    bool disabled() const noexcept { return disabled_; }
    bool bypassed() const noexcept { return bypass_; }
    int latencySamples() const noexcept;
    EffectBase* effect(int type) const noexcept;
    FxShell* shell(int type) noexcept;
    const FxShell* shell(int type) const noexcept;
    float telemetry(int which) const noexcept; // the current effect's (0 when Off)
    double sampleRate() const noexcept { return fs_; }

    // Peak meters of the last block (only computed while enabled: one panel shows them at a time).
    void setMetered(bool on) noexcept { metered_ = on; }
    float inPeak() const noexcept { return inPeak_; }
    float outPeak() const noexcept { return outPeak_; }

    static double clampTempo(double bpm) noexcept; // f32(bpm) clamped to [1, 999] (FX-049; NaN passes)

    // ---- D7 instances ----
    Instances instances() const noexcept { return mode_; }
    // Message thread (after prepare): a new instance of `type`, prepared at the slot's rate (null for a bad type).
    std::unique_ptr<EffectBase> makeInstance(int type) const;
    // Audio thread: takes a prepared instance of `type`. Returns null when taken, else `e` itself (a bad type, an
    // instance already held, or the outbox full) for the caller to free off the audio thread.
    EffectBase* adopt(int type, EffectBase* e) noexcept;
    // Audio thread: one released instance (null when none), to be freed off the audio thread.
    EffectBase* takeReleased() noexcept;
    bool hasReleased() const noexcept { return outCount_ != 0; }
    // Any thread: the type the slot waits for an instance of (−1 = none); the types it holds (bit = type, < 64).
    int missing() const noexcept { return missing_.load(std::memory_order_relaxed); }
    std::uint64_t presentMask() const noexcept { return present_.load(std::memory_order_relaxed); }
    int instanceCount() const noexcept { return __builtin_popcountll(presentMask()); }
    bool hasInstance(int type) const noexcept { return valid(type) && effects_[static_cast<std::size_t>(type)]; }

    // ---- RING (Insert slots) ----
    static constexpr float kRingFadeMs = 5.0f, kRingQuietMs = 250.0f, kRingMaxMs = 10000.0f;
    static constexpr float kRingSilent = 3.1622777e-5f; // −90 dBFS
    // Any thread: the type a spare instance is wanted for (−1 = none).
    int spareWanted() const noexcept { return spareWant_.load(std::memory_order_relaxed); }
    // Audio thread: a RING lock plays. Asks for a spare unless one is held or a tail rings.
    void requestSpare() noexcept;
    // Audio thread: takes a prepared instance of `type` as the spare (null = taken), else returns `e` to be freed.
    EffectBase* adoptSpare(int type, EffectBase* e) noexcept;
    // Audio thread: the running instance becomes the tail and the spare runs on. False: no spare (nothing changes).
    bool ringOut() noexcept;
    void killTail() noexcept; // audio thread: the tail fades out over kRingFadeMs
    bool ringing() const noexcept { return tailFx_ != nullptr; }
    bool hasSpare() const noexcept { return spare_ != nullptr; }
    const FxShell& tail() const noexcept { return tail_; } // meaningful only while ringing()

private:
    bool valid(int t) const noexcept { return t >= 0 && t < static_cast<int>(effects_.size()); }
    void swap() noexcept;
    void run(float* l, float* r, ProcessContext& ctx) noexcept;
    void updateIdle() noexcept;
    int quietWindowFrames(int type, const EffectBase* instance) const noexcept;
    void killStep() noexcept;
    void trim() noexcept; // OnDemand: release what is neither current, pending nor prefetched; publish missing/present
    bool release(std::unique_ptr<EffectBase>& e) noexcept; // into the outbox; false = full (kept)
    void dropRing() noexcept;                              // a type change: the spare leaves, the tail fades out
    void ringSplit(float* l, float* r) noexcept;           // the input's tail share (fading out); l/r keep the rest
    void ringTail(float* l, float* r, const ProcessContext& ctx) noexcept; // runs the tail, adds it to l/r
    void endTail() noexcept;                               // rung out: the spare again, or into the outbox

    SlotKind kind_ = SlotKind::Insert;
    std::vector<const EffectDescriptor*> types_;
    std::vector<std::unique_ptr<EffectBase>> effects_;
    std::vector<FxShell> shells_;
    double fs_ = 44100.0;
    int cur_ = -1, pend_ = -1;
    bool bypass_ = false, disabled_ = false, idle_ = true, metered_ = false;
    // Wakes a sleeping slot; its effect first moves any LFO on by the frames it slept (EffectBase::advance).
    void wake() noexcept;
    bool sleepEnabled_ = false, asleep_ = false;
    int quietBlocks_ = 0;
    std::int64_t sleptFrames_ = 0; // asleep: the silent frames skipped since it fell asleep or was last retriggered
    dsp::MuteSmoother ms_{};     // Insert: bypass crossfade; Send: input mute
    dsp::MuteSmoother kill_{};   // FX-036 output fade
    dsp::MuteSmoother byp_{};    // Send/Master: bypass crossfade (FX-046; the effect keeps running behind it)
    std::uint8_t killPhase_ = 0; // 0 none, 1 fading out, 2 fading in
    Instances mode_ = Instances::AllTypes;
    int maxBlock_ = base::kBlockFrames;
    int keep_ = -1; // OnDemand: the last adopted type (a prefetch), kept while neither current nor pending
    std::array<EffectBase*, kOutbox> out_{};
    int outCount_ = 0;
    std::atomic<int> missing_{-1};
    std::atomic<std::uint64_t> present_{0};
    float inPeak_ = 0.0f, outPeak_ = 0.0f;
    // RING: the spare (an idle instance of spareType_) and the tail (tailFx_ run by its own shell copy tail_).
    std::unique_ptr<EffectBase> spare_, tailFx_;
    int spareType_ = -1, tailType_ = -1;
    bool spareUsed_ = false; // the spare rang before: its state is cleared before it runs again
    std::atomic<int> spareWant_{-1};
    FxShell tail_{};
    float ringIn_ = 1.0f;    // the live share of the input (0 → 1 over kRingFadeMs after a hand-over)
    float tailGain_ = 1.0f;  // the tail's output gain (falls to 0 once killed)
    float ringStep_ = 1.0f;  // per sample: 1 / the kRingFadeMs fade
    bool tailKill_ = false;
    int tailQuiet_ = 0, tailAge_ = 0, ringQuietFrames_ = 0, ringMaxFrames_ = 0; // frames
    alignas(16) float tailL_[base::kBlockFrames]{};
    alignas(16) float tailR_[base::kBlockFrames]{};
    alignas(16) float copyL_[base::kBlockFrames]{};
    alignas(16) float copyR_[base::kBlockFrames]{};
    alignas(16) float dryL_[base::kBlockFrames]{};
    alignas(16) float dryR_[base::kBlockFrames]{};
};
} // namespace fx
