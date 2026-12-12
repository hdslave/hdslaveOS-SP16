// The MIDI FX stage (ported from tristantinus's SP-16 APP, its own code; step 6 of the engine block, after the note
// router): the three MIDI FX slots of every MIDI, AS-1 and PLUGIN track, in series, between the router's notes and the
// track's sink (the MIDI out, the plug-in instrument).
//
//   settings   per scene and track (Engine::installScene from the SceneImage): the slots' types, values and BYPASS;
//              the playing scene's set is loaded at the block start when it changed. A slot whose type changes (or is
//              bypassed) gets fresh state; what it already queued rings on through the slots after it.
//   which      a track routes its notes through the stage while its type takes notes (MIDI, AS-1, PLUGIN) and a slot
//              holds an effect, or a queue still holds its notes (an echo tail after the slots were emptied). The rest
//              keep the direct path untouched (no MIDI FX = the old behaviour, bit for bit).
//   inputs     the engine converts the router's events (EngineMidiFx.cpp): the sequencer's and pads' notes with their
//              LENGTH in samples, held notes (len < 0) with their Off by id. A step of a pattern whose MIDI FX are OFF
//              (NoteEvent::dry) skips the chain.
//   clock      pos = the transport's PPQ in steps while playing (monotonic; free-running while stopped); the pattern
//              position for SWING; samples per step from the block's tempo. PLAY reseeds every slot's random; STOP
//              (and a hard stop or a restart) drops the queues and calls each effect's stop().
//   key        MASTER KEY (root pitch class, minor) for the scale-aware effects; −1 = off (chromatic).
//
// Audio thread only (settings included: the bridge's drain, installScene); fixed arrays, no allocation.
#pragma once

#include "base/Limits.h"
#include "engine/notes/mfx/Core.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::mod
{
class Ribbon;
}
namespace engine::notes::mfx
{
struct SlotImage
{
    std::uint8_t type = 0; // params::midifx::Type
    bool bypass = false;
    std::array<std::int32_t, kValues> values {};
};
using TrackImage = std::array<SlotImage, kSlots>;

struct StageClock
{
    double sampleRate = base::kEngineRate;
    double bpm = 120.0;
    int frames = 64;
    double ppq = 0.0;        // the transport's position at the block start (quarters)
    double passSteps = -1.0; // the pattern's position in steps (< 0: unknown, pos is used)
    bool playing = false, started = false;
    bool stopped = false; // stop, hard stop or a restart in this block: queues dropped, stop() called
};

class MidiFxStage
{
public:
    MidiFxStage() noexcept;
    MidiFxStage(const MidiFxStage&) = delete;
    MidiFxStage& operator= (const MidiFxStage&) = delete;

    // ---- settings ----
    void setTrack(int scene, int track, const TrackImage&) noexcept;
    const TrackImage& trackSettings(int scene, int track) const noexcept;
    void setKey(int root, bool minor) noexcept; // root: pitch class 0–11, −1 = no MASTER KEY

    // ---- audio thread, per block ----
    // noteTracks: the tracks whose current type takes notes (MIDI, AS-1, PLUGIN). Returns the tracks that route.
    std::uint16_t beginBlock(const StageClock&, int scene, std::uint16_t noteTracks) noexcept;
    bool routes(int track) const noexcept { return ((run_ >> track) & 1u) != 0; }
    std::uint16_t routed() const noexcept { return run_; }
    void input(const Ev&) noexcept; // one of this block's notes of a routed track
    void run(const mod::Ribbon* ribbon = nullptr) noexcept; // every routed chain over this block's inputs → outputs()
    std::span<const Ev> outputs() const noexcept { return {merged_.data(), static_cast<std::size_t>(nMerged_)}; }
    void endBlock() noexcept;       // the next block's countdowns
    // A track's chain dropped (choke, ALL NOTES OFF, type change): queues cleared, effect states reset.
    void flushTrack(int track) noexcept;
    // Track exchange (Engine::exchangeTracks): the settings of `scene`; live (the current scene): the two chains with
    // their queues and effect states move with their tracks (each lane keeps its seed: a render stays repeatable).
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;
    // The negative SHIFT of a track's current slots (−1…0 steps; the sequencer plays its steps that much early).
    double earlySteps(int track) const noexcept;
    std::uint32_t newId() noexcept { return ++nextId_; }

    // ---- reads (tests, the bench) ----
    const Ctx& context() const noexcept { return ctx_; }
    int inputCount() const noexcept { return nIn_; }
    std::uint64_t drops() const noexcept { return drops_; }
    const Chain& chain(int track) const noexcept { return chains_[static_cast<std::size_t>(track & (base::kTracks - 1))]; }

private:
    void load(int scene, std::uint16_t noteTracks) noexcept;

    std::array<std::array<TrackImage, base::kTracks>, base::kScenes> settings_ {};
    std::array<Chain, base::kTracks> chains_ {};
    Ctx ctx_ {};
    int keyRoot_ = -1;
    bool keyMinor_ = false;
    bool dirty_ = true;
    int loadedScene_ = -1;
    std::uint16_t loadedTracks_ = 0, active_ = 0, run_ = 0;
    std::uint32_t nextId_ = 0x40000000u; // apart from the router's ids
    double pos_ = 0.0, prevN_ = 0.0, prevSteps_ = 0.0;
    std::int64_t t0_ = 0;
    bool wasPlaying_ = false;
    std::array<Ev, kMergedMax> in_ {}, merged_ {};
    std::array<Ev, kBlockMax> bufA_ {}, bufB_ {}, bufC_ {};
    int nIn_ = 0, nMerged_ = 0;
    std::uint64_t drops_ = 0;
};
} // namespace engine::notes::mfx
