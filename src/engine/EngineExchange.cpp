// Engine::exchangeStageTracks (Engine.h): the stages' part of a track exchange (TRACK SETTING's swap,
// bridge/TrackExchange.h). Engine::exchangeTracks has swapped the scene's samples, slice maps and instruments; the
// bridge installs the scene's new patterns, motion sets and image right after this, in the same block.
//
// Every scene: the per-(scene, track) tables a stage keeps are exchanged too, although the new image re-sets most of
// them, so the image's setters find each value already in place (no LFO reconfigure, no strip ramp, no router type
// change, no mute ramp while the image is half applied).
// The current scene: everything sounding or pending on the two lanes moves with its track: the sample voice with its
// envelope and stretcher, the thru source, the instrument and the ones still fading, the strip's ramps, locks and
// mute, the FX inserts (processors and their state), held pads and MIDI notes, TOGGLE latches, pending Offs, ratchets
// and "recorded this pass" steps, the LFOs, the matrix's contributions, the motion and touch-strip state, the MIDI
// notes the tracks own and their MIDI FX chains (queues, states, held notes), the output selectors, and the analog
// filter's INSERT TRACK. What belongs to a lane stays: the surface's selection and ERASE, the MIDI IN / OUT channels
// (project settings), the metered FX slot, the note sinks.
#include "engine/Engine.h"
#include "engine/ExchangeBits.h"

#include <utility>

namespace engine
{
void Engine::exchangeStageTracks(int s, int a, int b) noexcept
{
    const bool live = s == currentScene();
    const auto sc = static_cast<std::size_t>(s), ia = static_cast<std::size_t>(a), ib = static_cast<std::size_t>(b);
    std::swap(env_[sc][ia], env_[sc][ib]);
    std::swap(playback_.at(s, a), playback_.at(s, b));
    mixer_.exchangeTracks(s, a, b, live);
    router_.exchangeTracks(s, a, b, live);
    lfos_.exchangeTracks(s, a, b, live);
    perf_.exchangeTracks(s, a, b, live);
    sequencer_.exchangeTracks(s, a, b, live);
    follow_.exchangeTracks(s, a, b); // FOLLOW ACTIONS: a track's source and count move with it
    outputs_.exchangeTracks(s, a, b, live);
    midi_.exchangeTracks(s, a, b, live);
    mfx_.exchangeTracks(s, a, b, live); // MIDI FX: the chains, their queues and states
    motion_.exchangeTracks(s, a, b, live); // the lanes being recorded in the scene; the current one's published state
    stretch_.exchangeSampleTempo(s, a, b);
    if (! live)
        return;
    if (touchArp_.enabled() && (touchArp_.track() == a || touchArp_.track() == b))
    {
        ribbon_.cancelPerformance();
        touchArp_.interrupt();
        touchPlugin_.track = static_cast<std::uint8_t>(exchangedTrack(touchPlugin_.track, a, b));
    }
    for (int i = 0; i < mfxNumNotes_; ++i) // the chains' PLUGIN notes still due an Off
    {
        auto& n = mfxNotes_[static_cast<std::size_t>(i)];
        n.track = static_cast<std::uint8_t>(exchangedTrack(n.track, a, b));
    }
    for (int i = 0; i < mfxNumChord_; ++i) // … and their held chord notes
    {
        auto& n = mfxChord_[static_cast<std::size_t>(i)];
        n.track = static_cast<std::uint8_t>(exchangedTrack(n.track, a, b));
    }
    sources_.exchangeTracks(a, b);
    stretch_.exchangeLanes(a, b);
    fx_.exchangeInserts(a, b);
    matrix_.exchangeTracks(a, b);
    ribbon_.exchangeTracks(a, b);
    pressure_.exchangeTracks(a, b);
    afs_.exchangeTracks(a, b);
    slots_.exchangeTracks(a, b);
    slicePads_.setMap(a, sliceMaps_[sc][ia]); // the voices' maps moved with them (SampleInstrument::exchange)
    slicePads_.setMap(b, sliceMaps_[sc][ib]);
    std::swap(feedAcc_.position[ia], feedAcc_.position[ib]);
}
} // namespace engine
