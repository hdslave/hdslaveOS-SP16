// Step 6 of the block, MIDI FX (ported from tristantinus's SP-16 APP, its own design; the stage is
// engine/notes/mfx/MidiFxStage.h): the notes the router applied to a MIDI, AS-1 or PLUGIN track with MIDI FX go through
// the track's chain; what the chain plays reaches the track's sink in this block.
//
//   begin     (before the sequencer) the stage's block: the playing scene's settings, the clock, which tracks route;
//             a negative SHIFT moves the sequencer's steps early (Sequencer::setEarlyShift); PLUGIN tracks that route
//             have their notes held back from the instrument (SourceBank::setNoteDivert)
//   inputs    (after the router, so live hits are recorded as played: REC never records MIDI FX output)
//               MIDI / AS-1   per On / Half: the trigger's NOTE…NOTE4 with its VELOCITY and LENGTH in samples
//                             (MidiStage::notePlay, as the direct path sends them); the router's Offs are not needed
//                             (the LENGTH gate ends every note)
//               PLUGIN        the sequencer's notes with their gate (Sequencer::gateFrames; their own Off is replaced
//                             by the chain's), live notes held until their Off (by noteId)
//               held          a live MIDI note on a MIDI / AS-1 track (NoteSource::Midi with the router's gate) enters
//                             held, its Off by noteId: the hook for MIDI IN on note tracks (its NOTE alone)
//               dry           a step of a pattern whose MIDI FX are OFF plays the direct path
//               Choke/AllOff  flush the track's chain (queues and states); a PLUGIN track's chain notes end
//   outputs   MIDI / AS-1: MidiStage::midiFxOut in step 8. PLUGIN: SourceBank::pushGenerated now, with the Off of a
//             note with a length kept here (mfxNotes_) and sent in the block it is due; STOP ends them all.
#include "engine/Engine.h"

#include <algorithm>
#include <bit>
#include <climits>

namespace engine
{
namespace
{
namespace mfx = notes::mfx;

bool takesNotes(notes::TrackType t) noexcept
{
    return t == notes::TrackType::Midi || t == notes::TrackType::As1 || t == notes::TrackType::Plugin;
}

std::int8_t semitonesOf(int key) noexcept { return static_cast<std::int8_t>(std::clamp(key, 0, 127) - 60); }
} // namespace

void Engine::beginTouchArp() noexcept
{
    const auto& pads = router_.padState();
    const int t = pads.selected, scene = router_.scene();
    const auto type = router_.settings(scene, t).type;
    const bool plugin = type == notes::TrackType::Plugin;
    const bool armed = ribbon_.arpArmed();
    const bool enabled = armed && takesNotes(type) && ! xfader_.stripEnabled() && ! xyFx_.stripEnabled() &&
                         (mixer_.audibleMask() & (1u << t)) != 0 && ! midi_.syncLost();
    const bool changed = touchArp_.enabled() && (! enabled || ! touchArp_.matches(scene, t, plugin));
    if (changed || (armed && ((! enabled && ribbon_.effectivePosition() >= 0) || ctx_.stoppedThisBlock ||
                              ctx_.hardStopThisBlock || transport_.transport().restartedThisBlock() ||
                              (transport_.locatedThisBlock() && ! ctx_.startedThisBlock))))
    {
        if (armed)
            ribbon_.cancelPerformance();
        touchArp_.interrupt();
    }
    touchArp_.arm(scene, enabled ? t : -1, enabled && ribbon_.arp()[model::touch::Source], plugin);
}

void Engine::renderTouchArp() noexcept
{
    if (touchArp_.enabled())
    {
        const int track = touchArp_.track();
        notes::NoteEvent e{};
        e.track = static_cast<std::uint8_t>(track);
        e.velocity = 100;
        auto chord = midi_.notePlay(e, router_.scene(), ctx_.bpm);
        if (touchArp_.plugin())
        {
            const auto play = midi_.pluginPlay(e);
            chord.keys = play.keys;
            chord.velocity = play.velocity;
        }
        const auto& ts = router_.settings(router_.scene(), track);
        touchArp_.render(mfx_.context(), ribbon_.arp(), ribbon_.effectivePosition(), ribbon_.gesture(), chord.keys,
                         chord.velocity, ts.midiRoot % 12, ribbon_.hold(), ribbon_.arpRoot());
    }
    else
    {
        touchArp_.render(mfx_.context(), ribbon_.arp(), -1, 0, {}, 0, 0, false);
    }
    if ((touchArp_.cut() || touchArp_.fired()) && touchPlugin_.id)
    {
        touchPlugin_.kind = mfx::Off;
        touchPlugin_.off = touchArp_.cut() ? 0 : touchArp_.hit().off;
        midiFxPluginOut(touchPlugin_);
        touchPlugin_ = {};
    }
    if (touchArp_.fired() && touchArp_.plugin())
    {
        touchPlugin_ = touchArp_.hit();
        midiFxPluginOut(touchPlugin_);
    }
}

void Engine::stepMidiFxBegin() noexcept
{
    const auto& tm = b_->timing;
    const int scene = tm.scene;
    std::uint16_t noteTracks = 0, plugins = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto type = router_.settings(scene, t).type;
        if (takesNotes(type))
            noteTracks = static_cast<std::uint16_t>(noteTracks | 1u << t);
        if (type == notes::TrackType::Plugin)
            plugins = static_cast<std::uint16_t>(plugins | 1u << t);
    }
    mfx::StageClock c;
    c.sampleRate = ctx_.sampleRate;
    c.bpm = ctx_.bpm;
    c.frames = ctx_.frames;
    c.ppq = ctx_.ppqStart;
    c.passSteps = ctx_.playing && ! tm.preCount ? (ctx_.ppqStart - tm.patternStartPpq) * 4.0 : -1.0;
    c.playing = ctx_.playing;
    c.started = ctx_.startedThisBlock;
    c.stopped = ctx_.stoppedThisBlock || ctx_.hardStopThisBlock || transport_.transport().restartedThisBlock();
    const auto routed = mfx_.beginBlock(c, scene, noteTracks);
    // A PLUGIN track that leaves its chain (the last MIDI FX removed or bypassed, another TYPE): what the chain still
    // sounds on its instrument ends now, since the Offs the chain would have sent will not come.
    const auto chained = static_cast<std::uint16_t>(routed & plugins);
    for (unsigned left = mfxChained_ & ~static_cast<unsigned>(chained); left != 0; left &= left - 1)
    {
        const int t = std::countr_zero(left);
        midiFxEndPluginNotes(t, 0, true); // the held ones: a note with a length still gets its Off when it is due
        midiFxForgetChord(t);
    }
    mfxChained_ = chained;
    sources_.setNoteDivert(chained);
    for (int t = 0; t < kTracks; ++t)
        sequencer_.setEarlyShift(t, mfx_.earlySteps(t));
    if (c.stopped)
    {
        midiFxEndPluginNotes(-1, 0);
        mfxNumSwallow_ = 0; // (the chain keeps its held notes through STOP: mfxChord_ stays for their Offs)
    }
}

void Engine::stepMidiFx() noexcept
{
    const auto routed = mfx_.routed();
    if (routed != 0)
    {
        const int scene = router_.scene();
        auto swallowed = [this](std::int32_t id) noexcept {
            for (int i = 0; i < mfxNumSwallow_; ++i)
                if (mfxSwallow_[static_cast<std::size_t>(i)] == id)
                {
                    mfxSwallow_[static_cast<std::size_t>(i)] = mfxSwallow_[static_cast<std::size_t>(--mfxNumSwallow_)];
                    return true;
                }
            return false;
        };
        for (const auto& e : router_.blockEvents())
        {
            const int t = e.track;
            if (((routed >> t) & 1u) == 0)
                continue;
            const auto type = router_.settings(scene, t).type;
            if (e.kind == notes::NoteKind::AllOff || e.kind == notes::NoteKind::Choke)
            {
                mfx_.flushTrack(t);
                if (type == notes::TrackType::Plugin)
                {
                    midiFxEndPluginNotes(t, e.frame);
                    midiFxForgetChord(t); // the flushed chain holds nothing of the track
                }
                continue;
            }
            const bool on = e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half;
            if (e.stripKey || e.dry || (! on && e.kind != notes::NoteKind::Off))
                continue;
            const bool fromSeq = e.source == notes::NoteSource::Sequencer || e.source == notes::NoteSource::Retrigger;
            mfx::Ev x;
            x.off = e.frame;
            x.track = static_cast<std::uint8_t>(t);
            x.src = fromSeq ? mfx::FromSeq : mfx::FromLive;
            if (type == notes::TrackType::Plugin)
            {
                x.key = static_cast<std::uint8_t>(std::clamp(60 + e.semitones, 0, 127));
                x.id = static_cast<std::uint32_t>(e.noteId);
                if (! on)
                {
                    if (swallowed(e.noteId))
                        continue; // a sequencer note's gate: the chain ends its notes itself
                    x.kind = mfx::Off;
                    mfx_.input(x);
                    int kept = 0; // … and the held chord notes its trigger entered with it (the list stays in order)
                    for (int i = 0; i < mfxNumChord_; ++i)
                    {
                        const auto c = mfxChord_[static_cast<std::size_t>(i)];
                        if (c.owner != e.noteId || c.track != t)
                        {
                            mfxChord_[static_cast<std::size_t>(kept++)] = c;
                            continue;
                        }
                        x.id = c.id;
                        mfx_.input(x);
                    }
                    mfxNumChord_ = kept;
                    continue;
                }
                // What the trigger plays, as the direct path does (MidiStage::pluginPlay): NOTE … NOTE4 with the
                // step's locks. NOTE enters under the trigger's own id (its Off, or its gate, ends it); a further note
                // gets an id of its own, and one that is held is ended with the trigger's Off (mfxChord_).
                const auto play = midi_.pluginPlay(e);
                x.kind = mfx::On;
                x.vel = static_cast<std::uint8_t>(std::clamp(play.velocity, 1, 127)); // lint-ok: MIDI velocity
                const std::int64_t gate = fromSeq ? sequencer_.gateFrames(e) : 0;
                x.len = gate > 0 ? static_cast<std::int32_t>(std::min<std::int64_t>(gate, INT32_MAX)) : -1;
                bool first = true;
                for (const int key : play.keys)
                {
                    if (key < 0)
                        continue;
                    x.key = static_cast<std::uint8_t>(key);
                    if (first)
                    {
                        x.id = static_cast<std::uint32_t>(e.noteId);
                        if (x.len > 0 && e.noteId != notes::kNoNote && mfxNumSwallow_ < kMidiFxPluginNotes)
                            mfxSwallow_[static_cast<std::size_t>(mfxNumSwallow_++)] = e.noteId;
                    }
                    else
                    {
                        if (x.len < 0 && mfxNumChord_ == kMidiFxChordNotes)
                        {
                            // No room: the oldest held chord note ends first (one whose trigger nothing ends, as the
                            // touch strip's REPEAT plays).
                            mfx::Ev old = x;
                            old.kind = mfx::Off;
                            old.id = mfxChord_[0].id;
                            old.track = mfxChord_[0].track;
                            mfx_.input(old);
                            std::copy(mfxChord_.begin() + 1, mfxChord_.begin() + mfxNumChord_, mfxChord_.begin());
                            --mfxNumChord_;
                        }
                        x.id = mfx_.newId();
                        if (x.len < 0)
                            mfxChord_[static_cast<std::size_t>(mfxNumChord_++)] = {e.noteId, x.id, x.track};
                    }
                    first = false;
                    mfx_.input(x);
                }
                continue;
            }
            // MIDI / AS-1
            const bool held = e.source == notes::NoteSource::Midi && e.gate;
            if (! on)
            {
                // A key's Off carries its noteId but no gate (NoteRouter): it ends the held note of that id. An Off of
                // an id the chain does not hold finds nothing.
                if (e.source == notes::NoteSource::Midi && e.noteId != notes::kNoNote)
                {
                    x.kind = mfx::Off;
                    x.id = static_cast<std::uint32_t>(e.noteId);
                    mfx_.input(x);
                }
                continue;
            }
            const int noteScene = midiSceneAt(e.frame);
            const auto noteType = router_.settings(noteScene, t).type;
            if (noteType != notes::TrackType::Midi && noteType != notes::TrackType::As1)
                continue;
            const auto play = midi_.notePlay(e, noteScene, ctx_.bpm);
            x.kind = mfx::On;
            if (held) // a MIDI IN key enters as MidiStage::keyboardOut plays it: the track's NOTE + its semitones, alone,
            {         // at the key's velocity (VELOCITY, NOTE2–4 and LENGTH belong to steps and pads)
                if (play.keys[0] < 0)
                    continue;
                x.vel = static_cast<std::uint8_t>(std::clamp<int>(e.velocity, 1, 127)); // lint-ok: the MIDI velocity range
                x.key = static_cast<std::uint8_t>(play.keys[0]);
                x.len = -1;
                x.id = static_cast<std::uint32_t>(e.noteId);
                mfx_.input(x);
                continue;
            }
            x.vel = static_cast<std::uint8_t>(std::clamp(play.velocity, 1, 127));
            for (const int key : play.keys)
            {
                if (key < 0)
                    continue;
                x.key = static_cast<std::uint8_t>(key);
                x.len = static_cast<std::int32_t>(std::clamp<std::int64_t>(play.length, 1, INT32_MAX));
                x.id = mfx_.newId();
                mfx_.input(x);
            }
        }
        mfx_.run(ribbon_.userBank() >= 0 ? &ribbon_ : nullptr);
        for (const auto& ev : mfx_.outputs())
            if (router_.settings(scene, ev.track).type == notes::TrackType::Plugin)
                midiFxPluginOut(ev);
    }
    const std::int64_t t0 = static_cast<std::int64_t>(ctx_.blockIndex) * kBlockFrames;
    // The chain's PLUGIN notes whose length ends in this block.
    for (int i = mfxNumNotes_ - 1; i >= 0; --i)
    {
        const auto n = mfxNotes_[static_cast<std::size_t>(i)];
        if (n.at >= t0 + kBlockFrames)
            continue;
        mfxNotes_[static_cast<std::size_t>(i)] = mfxNotes_[static_cast<std::size_t>(--mfxNumNotes_)];
        notes::NoteEvent off {};
        off.kind = notes::NoteKind::Off;
        off.track = n.track;
        off.semitones = n.semitones;
        off.noteId = static_cast<std::int32_t>(n.id);
        off.frame = static_cast<std::uint8_t>(std::clamp<std::int64_t>(n.at - t0, 0, kBlockFrames - 1));
        sources_.pushGenerated(off);
    }
    renderTouchArp();
    mfx_.endBlock();
}

void Engine::midiFxPluginOut(const notes::mfx::Ev& ev) noexcept
{
    const std::int64_t t0 = static_cast<std::int64_t>(ctx_.blockIndex) * kBlockFrames;
    notes::NoteEvent e {};
    e.track = ev.track;
    e.frame = static_cast<std::uint8_t>(std::clamp(ev.off, 0, kBlockFrames - 1));
    e.noteId = static_cast<std::int32_t>(ev.id);
    e.source = ev.src == mfx::FromSeq ? notes::NoteSource::Sequencer : notes::NoteSource::Pad;
    if (ev.kind == mfx::Off)
    {
        e.kind = notes::NoteKind::Off;
        for (int i = 0; i < mfxNumNotes_; ++i) // a held note ends on the key it sounds
            if (mfxNotes_[static_cast<std::size_t>(i)].id == ev.id && mfxNotes_[static_cast<std::size_t>(i)].track == ev.track)
            {
                e.semitones = mfxNotes_[static_cast<std::size_t>(i)].semitones;
                mfxNotes_[static_cast<std::size_t>(i)] = mfxNotes_[static_cast<std::size_t>(--mfxNumNotes_)];
                sources_.pushGenerated(e);
                break;
            }
        // An Off for a note that sounds no more (it was played directly and ended when the chain came, or its length
        // was over) is not sent: its key is not one a note of this trigger sounds on.
        return;
    }
    if (mfxNumNotes_ >= kMidiFxPluginNotes)
        return; // no room to end it: not played (never stuck)
    e.kind = notes::NoteKind::On;
    e.velocity = ev.vel;
    e.semitones = semitonesOf(ev.key);
    e.gate = ev.len < 0;
    sources_.pushGenerated(e);
    mfxNotes_[static_cast<std::size_t>(mfxNumNotes_++)] = {ev.len > 0 ? t0 + ev.off + ev.len : INT64_MAX, ev.id,
                                                           e.semitones, ev.track};
}

void Engine::midiFxForgetChord(int track) noexcept
{
    int kept = 0;
    for (int i = 0; i < mfxNumChord_; ++i)
        if (mfxChord_[static_cast<std::size_t>(i)].track != track)
            mfxChord_[static_cast<std::size_t>(kept++)] = mfxChord_[static_cast<std::size_t>(i)];
    mfxNumChord_ = kept;
}

void Engine::midiFxEndPluginNotes(int track, int frame, bool heldOnly) noexcept
{
    for (int i = mfxNumNotes_ - 1; i >= 0; --i)
    {
        const auto n = mfxNotes_[static_cast<std::size_t>(i)];
        if ((track >= 0 && n.track != track) || (heldOnly && n.at != INT64_MAX))
            continue;
        mfxNotes_[static_cast<std::size_t>(i)] = mfxNotes_[static_cast<std::size_t>(--mfxNumNotes_)];
        notes::NoteEvent off {};
        off.kind = notes::NoteKind::Off;
        off.track = n.track;
        off.semitones = n.semitones;
        off.noteId = static_cast<std::int32_t>(n.id);
        off.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, kBlockFrames - 1));
        sources_.pushGenerated(off);
    }
}
} // namespace engine
