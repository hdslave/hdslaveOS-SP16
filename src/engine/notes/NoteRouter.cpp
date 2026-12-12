#include "engine/notes/NoteRouter.h"
#include "engine/notes/TouchArp.h"

#include "engine/ExchangeBits.h"
#include "engine/mix/Mixer.h"
#include "engine/voice/SlicePadLocks.h"

#include <algorithm>

#include <cmath>

namespace engine::notes
{
namespace
{
std::int8_t clampSemis(int s) noexcept { return static_cast<std::int8_t>(s < -127 ? -127 : (s > 127 ? 127 : s)); }

constexpr std::uint64_t kMixerLockSlots = 1u << mix::kLockVolume | 1u << mix::kLockPan | 1u << mix::kLockSend
                                          | 1u << mix::kLockMute;

bool isHit(NoteKind k) noexcept { return k == NoteKind::On || k == NoteKind::Half; }
bool isLive(NoteSource s) noexcept { return s == NoteSource::Pad || s == NoteSource::Midi; }
} // namespace

NoteRouter::NoteRouter() noexcept = default;

void NoteRouter::prepare()
{
    heldPads_.fill(HeldPad {});
    heldMidi_.fill(HeldMidi {});
    stepNotes_.fill(StepNote {});
    nextStepNote_ = numStepNotes_ = 0;
    pressuredMidi_ = 0;
    retryMidiOffs_ = false;
    latch_.fill(kNoNote);
    numEvents_ = numApplied_ = 0;
}

void NoteRouter::attach(TrackSinks* sinks, mix::Mixer* mixer) noexcept
{
    sinks_ = sinks;
    mixer_ = mixer;
    heldPads_.fill(HeldPad {});
}

std::int32_t NoteRouter::newNoteId() noexcept
{
    if (++nextId_ <= 0) // wraps after 2^31 notes, skipping kNoNote
        nextId_ = 1;
    return nextId_;
}

bool NoteRouter::push(const NoteEvent& e) noexcept
{
    if (e.track >= kTracks)
        return true; // nothing to route: consumed
    if (numEvents_ == kMaxEvents)
    {
        ++dropped_;
        return false;
    }
    NoteEvent& slot = events_[static_cast<std::size_t>(numEvents_++)];
    slot = e;
    if (slot.frame >= kBlockFrames)
        slot.frame = kBlockFrames - 1;
    if (isHit(slot.kind) && slot.noteId == kNoNote)
        slot.noteId = newNoteId();
    return true;
}

void NoteRouter::releaseLatch(int track, int frame) noexcept
{
    auto& l = latch_[static_cast<std::size_t>(track)];
    if (l == kNoNote)
        return;
    NoteEvent off {};
    off.track = static_cast<std::uint8_t>(track);
    off.kind = NoteKind::Off;
    off.source = NoteSource::Pad;
    off.frame = static_cast<std::uint8_t>(frame);
    off.noteId = l;
    l = kNoNote;
    push(off);
}

// A live press (velocity > 0) of a resolved track: a TOGGLE track latches its first press and releases on the next.
// Returns whether the note was consumed; heldPads_ / heldMidi_ remember what the release must send.
bool NoteRouter::pushLiveNote(NoteEvent e, int pad) noexcept
{
    const int t = e.track;
    auto& latch = latch_[static_cast<std::size_t>(t)];
    // A keyboard note (MIDI in on a note track) is held while its key is: gated, never latched, and refused when its
    // Off could not be paired (a note track sends it until that Off).
    if (pad < 0 && isNoteTrack(settings_[scene_][t].type))
    {
        const auto slot =
            std::find_if(heldMidi_.begin(), heldMidi_.end(), [](const HeldMidi& h) { return h.noteId == kNoNote; });
        if (slot == heldMidi_.end())
            return false;
        e.noteId = newNoteId();
        e.gate = true;
        if (! push(e))
            return false;
        *slot = HeldMidi {e.noteId, e.port, e.channel, e.key, e.track, e.semitones};
        return true;
    }
    if (settings_[scene_][t].triggerMode == TriggerMode::Toggle)
    {
        if (pad >= 0)
            heldPads_[static_cast<std::size_t>(pad)] = HeldPad {}; // a TOGGLE lift does nothing
        if (latch != kNoNote)
        {
            releaseLatch(t, 0);
            return true;
        }
        e.noteId = newNoteId();
        latch = e.noteId;
        if (pad >= 0)
            heldPads_[static_cast<std::size_t>(pad)] = HeldPad {static_cast<std::int8_t>(t), e.semitones, e.noteId, 0, true};
        return push(e);
    }
    e.noteId = newNoteId();
    if (pad >= 0)
        heldPads_[static_cast<std::size_t>(pad)] = HeldPad {static_cast<std::int8_t>(t), e.semitones, e.noteId};
    else
        for (auto& h : heldMidi_)
            if (h.noteId == kNoNote)
            {
                h = HeldMidi {e.noteId, e.port, e.channel, e.key, e.track, e.semitones};
                break;
            }
    return push(e);
}

bool NoteRouter::pushLive(const LiveNote& t) noexcept
{
    if (numEvents_ >= kMaxLiveEvents)
        return false; // not dropped: the engine keeps it queued for the next block
    NoteEvent e {};
    e.frame = 0; // live notes play at the next block's start (one block of latency)
    e.recordFrames = t.recordFrames; // …and are recorded where they were heard
    e.velocity = t.velocity;
    e.kind = t.velocity > 0 ? NoteKind::On : NoteKind::Off;
    e.key = t.key;
    e.channel = t.channel;
    e.port = t.port;
    if (t.pad >= 0 && t.pad < base::kPads)
    {
        e.source = NoteSource::Pad;
        const int pad = t.pad;
        e.pad = t.pad;
        auto& held = heldPads_[static_cast<std::size_t>(pad)];
        if (t.pressure)
        {
            const auto pressure = std::min<std::uint8_t>(t.velocity, 127); // lint-ok: MIDI pressure range
            if (held.track < 0 || held.pressure == pressure)
                return true;
            held.pressure = pressure;
            e.velocity = pressure;
            e.track = static_cast<std::uint8_t>(held.track);
            e.semitones = held.semitones;
            e.noteId = held.noteId;
            e.kind = NoteKind::Pressure;
            e.value = static_cast<float>(pressure) / 127.0f; // lint-ok: normalized MIDI pressure
            return push(e);
        }
        if (t.velocity == 0) // the press's note hears the release, whatever the pad mode is now
        {
            if (held.track < 0)
                return true;
            e.track = static_cast<std::uint8_t>(held.track);
            e.semitones = held.semitones;
            e.noteId = held.noteId;
            if (held.toggle)
            {
                e.kind = NoteKind::Pressure;
                e.padReleased = true; // the ribbon needs the physical lift even with zero pressure
            }
            held = HeldPad {};
            return push(e);
        }
        if (suppressPadPresses_)
            return true;
        if (pads_.shift && pads_.mode != PadMode::Mute) // SHIFT + pad: pause that track (A p.89)
        {
            const bool padTrack = pads_.mode == PadMode::Play || pads_.mode == PadMode::Track;
            const int track = padTrack ? pad : pads_.selected;
            latch_[static_cast<std::size_t>(track)] = kNoNote;
            e.track = static_cast<std::uint8_t>(track);
            e.kind = NoteKind::Choke;
            e.velocity = 0;
            return push(e);
        }
        int semis = static_cast<int>(t.key) - 60;
        switch (pads_.mode)
        {
            case PadMode::Play:
            case PadMode::Track:
                e.track = static_cast<std::uint8_t>(pad);
                break;
            case PadMode::Mute: return true;
            case PadMode::Slice: // the pad's slice as a slice-number lock (SlicePadLocks)
                e.track = pads_.selected;
                if (isNoteTrack(settings_[scene_][pads_.selected].type))
                    return true; // SLICE mode cannot be used on MIDI / AS-1 tracks (the manual): silent
                if (slicePads_ != nullptr)
                {
                    const int slice = slicePads_->slice(e.track, pad);
                    if (slice < 0)
                        return true; // the grid has no slice on this pad: silent
                    e.locks = slicePads_->lock(slice);
                }
                break;
            case PadMode::Scale:
            {
                e.track = pads_.selected;
                const auto& settings = settings_[scene_][pads_.selected];
                if (settings.midiScaleType == model::scales::kDrumMap && isNoteTrack(settings.type))
                {
                    const auto drum = settings.drumNotes[static_cast<std::size_t>(pad)];
                    if (drum == model::scales::kDrumOff)
                        return true;
                    semis = scalePadSemitones(settings, pad);
                    e.drumNote = static_cast<std::int8_t>(drum);
                }
                else
                    semis += scalePadSemitones(settings, pad);
                break;
            }
        }
        e.semitones = clampSemis(semis);
        return pushLiveNote(e, pad);
    }
    // MIDI note (pad −1): the MIDI-in stage mapped it to a track; note 60 = no transpose.
    e.source = NoteSource::Midi;
    e.track = static_cast<std::uint8_t>(t.track & (kTracks - 1));
    e.semitones = clampSemis(static_cast<int>(t.key) - 60);
    if (t.velocity > 0)
        return pushLiveNote(e, -1);
    for (auto& h : heldMidi_) // note off: the note of the same port / channel / key (a TOGGLE note has none)
        if (h.noteId != kNoNote && h.port == t.port && h.channel == t.channel && h.key == t.key)
        {
            e.track = h.track;
            e.semitones = h.semitones;
            e.noteId = h.noteId;
            pressuredMidi_ &= ~(std::uint64_t {1} << (&h - heldMidi_.data()));
            h = HeldMidi {};
            return push(e);
        }
    return true;
}

std::array<std::uint8_t, kTracks> NoteRouter::padPressure() const noexcept
{
    std::array<std::uint8_t, kTracks> result {};
    for (const auto& held : heldPads_)
        if (held.track >= 0)
        {
            auto& value = result[static_cast<std::size_t>(held.track)];
            if (value < held.pressure)
                value = held.pressure;
        }
    for (auto mask = pressuredMidi_; mask != 0; mask &= mask - 1)
    {
        const auto& held = heldMidi_[static_cast<std::size_t>(__builtin_ctzll(mask))];
        result[held.track] = std::max(result[held.track], held.pressure);
    }
    return result;
}

void NoteRouter::forgetMidiChannel(std::uint8_t port, std::uint8_t channel) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
        if (heldMidi_[i].port == port && heldMidi_[i].channel == channel && heldMidi_[i].releaseVelocity < 0)
        {
            heldMidi_[i] = {};
            pressuredMidi_ &= ~(std::uint64_t {1} << i);
        }
}

void NoteRouter::releaseMidiChannel(int frame, std::uint8_t port, std::uint8_t channel) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
    {
        auto& h = heldMidi_[i];
        if (h.noteId == kNoNote || h.port != port || h.channel != channel ||
            ! isNoteTrack(settings_[scene_][h.track].type))
            continue;
        releaseMidiNote(h, frame, 0);
    }
}

void NoteRouter::midiPressure(std::uint8_t port, std::uint8_t channel, int key, std::uint8_t value) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
    {
        auto& held = heldMidi_[i];
        if (! held.acceptsPressure || held.noteId == kNoNote || held.port != port || held.channel != channel || (key >= 0 && held.key != key))
            continue;
        held.pressure = std::min<std::uint8_t>(value, 127); // lint-ok: MIDI pressure range
        const auto bit = std::uint64_t {1} << i;
        pressuredMidi_ = value > 0 ? pressuredMidi_ | bit : pressuredMidi_ & ~bit;
    }
}

bool NoteRouter::pushMidi(int track, int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                          std::uint8_t velocity, int semitones) noexcept
{
    if (numEvents_ >= kMaxLiveEvents || velocity == 0)
        return false;
    NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    e.frame = static_cast<std::uint8_t>(frame < 0 ? 0 : (frame >= kBlockFrames ? kBlockFrames - 1 : frame));
    e.velocity = velocity;
    e.kind = NoteKind::On;
    e.source = NoteSource::Midi;
    e.key = key;
    e.channel = channel;
    e.port = port;
    e.semitones = clampSemis(semitones);
    return pushLiveNote(e, -1);
}

// MIDI in on a PLUGIN track's channel: a continuous controller's message (a wheel's CC, bend, pressure) of a track
// that already has one of the same controller, port and channel queued in this block takes its place there, at its own
// frame. The caller keeps the messages whose order counts out of it (MidiStage::pluginInput).
bool NoteRouter::replaceMidi(const NoteEvent& e) noexcept
{
    const bool keyed = e.kind == NoteKind::Cc || e.kind == NoteKind::PolyPressure;
    for (int i = numEvents_ - 1; i >= 0; --i)
    {
        NoteEvent& q = events_[static_cast<std::size_t>(i)];
        if (q.track != e.track || q.kind != e.kind || q.source != NoteSource::Midi || q.port != e.port ||
            q.channel != e.channel || (keyed && q.key != e.key))
            continue;
        q.key = e.key;
        q.velocity = e.velocity;
        q.value = e.value;
        q.frame = e.frame < kBlockFrames ? e.frame : static_cast<std::uint8_t>(kBlockFrames - 1);
        return true;
    }
    return false;
}

void NoteRouter::forgetMidi(int track) noexcept
{
    for (std::size_t i = 0; i < heldMidi_.size(); ++i)
        if (heldMidi_[i].noteId != kNoNote && heldMidi_[i].track == track)
        {
            heldMidi_[i] = {};
            pressuredMidi_ &= ~(std::uint64_t {1} << i);
        }
}

// The Off of one held MIDI note. A full block keeps the slot and sends the Off in the next block (process()): a gated
// note whose Off was dropped would sound on.
void NoteRouter::releaseMidiNote(HeldMidi& h, int frame, std::uint8_t velocity) noexcept
{
    NoteEvent e {};
    e.track = h.track;
    e.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, kBlockFrames - 1));
    e.kind = NoteKind::Off;
    e.source = NoteSource::Midi;
    e.key = h.key;
    // The key-up's release velocity is the plug-in's; the other sinks keep an Off's velocity of 0 (NoteEvent.h).
    e.velocity = settings_[scene_][h.track].type == TrackType::Plugin ? velocity : 0;
    e.channel = h.channel;
    e.port = h.port;
    e.semitones = h.semitones;
    e.noteId = h.noteId;
    pressuredMidi_ &= ~(std::uint64_t {1} << (&h - heldMidi_.data()));
    if (push(e))
        h = HeldMidi {};
    else
    {
        h.pressure = 0;
        h.acceptsPressure = false;
        h.releaseVelocity = velocity;
        retryMidiOffs_ = true;
    }
}

void NoteRouter::releaseMidi(int track, int port) noexcept
{
    for (auto& h : heldMidi_)
        if (h.track == track && h.noteId != kNoNote && (port < 0 || h.port == port))
            releaseMidiNote(h, 0, 0);
}

void NoteRouter::midiOff(int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                         std::uint8_t velocity) noexcept
{
    std::array<HeldMidi*, kTracks> oldest {};
    for (auto& h : heldMidi_)
    {
        if (h.noteId == kNoNote || h.releaseVelocity >= 0 || h.port != port || h.channel != channel || h.key != key)
            continue;
        if (settings_[scene_][h.track].type != TrackType::Plugin)
            releaseMidiNote(h, frame, velocity);
        else if (oldest[h.track] == nullptr || h.noteId < oldest[h.track]->noteId)
            oldest[h.track] = &h; // overlapping strikes of the same pitch: one key-up per note-on, on each layer
    }
    for (auto* h : oldest)
        if (h != nullptr)
            releaseMidiNote(*h, frame, velocity);
}

void NoteRouter::setChoke(int scene, int track, int group) noexcept
{
    const int s = scene & (kScenes - 1), t = track & (kTracks - 1);
    const auto bit = static_cast<std::uint16_t>(1u << t);
    for (auto& g : groups_[static_cast<std::size_t>(s)])
        g = static_cast<std::uint16_t>(g & ~bit);
    const int gr = group < 0 ? 0 : (group > kChokeGroups ? kChokeGroups : group);
    settings_[s][t].chokeGroup = static_cast<std::uint8_t>(gr);
    if (gr > 0)
        groups_[static_cast<std::size_t>(s)][static_cast<std::size_t>(gr - 1)] |= bit;
}

void NoteRouter::setTrackParam(int scene, int track, TrackField field, float value) noexcept
{
    const int s = scene & (kScenes - 1), t = track & (kTracks - 1);
    TrackSettings& ts = settings_[s][t];
    if (field == TrackField::ChokeGroup)
    {
        setChoke(s, t, static_cast<int>(value + 0.5f));
        return;
    }
    if (! applyTrackParam(ts, field, value) || s != scene_)
        return;
    if (field == TrackField::TriggerMode && ts.triggerMode != TriggerMode::Toggle)
        releaseLatch(t, 0);
    if (sinks_ == nullptr)
        return;
    if (field == TrackField::Type)
    {
        latch_[static_cast<std::size_t>(t)] = kNoNote;
        sinks_->setType(t, ts.type);
    }
    else if (field == TrackField::Input)
        sinks_->setInput(t, ts.input);
}

void NoteRouter::setPadMode(PadMode m, bool suppressPresses) noexcept
{
    pads_.mode = m;
    suppressPadPresses_ = suppressPresses;
}

void NoteRouter::setDrumNote(int scene, int track, int pad, std::uint8_t note) noexcept
{
    auto& map = settings_[scene & (kScenes - 1)][track & (kTracks - 1)].drumNotes;
    map[static_cast<std::size_t>(pad & (base::kPads - 1))] = note;
}

void NoteRouter::setScene(int scene) noexcept
{
    if ((scene & (kScenes - 1)) != scene_)
    {
        pressuredMidi_ = 0;
        for (auto& held : heldMidi_)
            held.acceptsPressure = false; // still pair a late note-off with its original press
        for (int t = 0; t < kTracks; ++t)
            releaseLatch(t, 0); // a latch belongs to the scene it was played in
    }
    scene_ = scene & (kScenes - 1);
    if (sinks_ == nullptr)
        return;
    for (int t = 0; t < kTracks; ++t)
    {
        sinks_->setType(t, settings_[scene_][t].type);
        sinks_->setInput(t, settings_[scene_][t].input);
    }
}

void NoteRouter::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    const int s = scene & (kScenes - 1);
    a &= kTracks - 1;
    b &= kTracks - 1;
    if (a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    std::swap(settings_[s][a], settings_[s][b]);
    for (auto& g : groups_[static_cast<std::size_t>(s)])
        g = exchangeBits(g, a, b);
    if (! live)
        return;
    auto track = [a, b](auto t) noexcept { return static_cast<decltype(t)>(exchangedTrack(t, a, b)); };
    for (auto& h : heldPads_)
        if (h.track >= 0)
            h.track = track(h.track);
    for (auto& h : heldMidi_)
        if (h.noteId != kNoNote)
            h.track = track(h.track);
    for (int k = 0; k < numEvents_; ++k)
        events_[static_cast<std::size_t>(k)].track = track(events_[static_cast<std::size_t>(k)].track);
    for (int k = 0; k < numApplied_; ++k)
        applied_[static_cast<std::size_t>(k)].track = track(applied_[static_cast<std::size_t>(k)].track);
    std::swap(latch_[i], latch_[j]);
    std::swap(hits_[i], hits_[j]);
    std::swap(chokedAt_[i], chokedAt_[j]);
    std::swap(startedAt_[i], startedAt_[j]);
    std::swap(duckFrame_[i], duckFrame_[j]);
    duckMask_ = exchangeBits(duckMask_, a, b);
    mixerLocked_ = exchangeBits(mixerLocked_, a, b);
}

void NoteRouter::trackSilent(int track) noexcept { latch_[static_cast<std::size_t>(track & (kTracks - 1))] = kNoNote; }

bool NoteRouter::muted(int t) const noexcept
{
    return mixer_ != nullptr && (((mixer_->audibleMask() >> t) & 1u) == 0 || mixer_->stepsMuted(t));
}

void NoteRouter::process(TouchArp* arp) noexcept
{
    // Stable counting sort by frame into applied_ (≤ 64 events × 64 frames: O(n + 64), no compares).
    if (numEvents_ > 1)
    {
        std::array<std::uint8_t, kBlockFrames + 1> start {};
        for (int i = 0; i < numEvents_; ++i)
            ++start[static_cast<std::size_t>(events_[static_cast<std::size_t>(i)].frame) + 1];
        for (int f = 1; f <= kBlockFrames; ++f)
            start[static_cast<std::size_t>(f)] = static_cast<std::uint8_t>(start[static_cast<std::size_t>(f)] + start[static_cast<std::size_t>(f - 1)]);
        for (int i = 0; i < numEvents_; ++i)
        {
            const NoteEvent& e = events_[static_cast<std::size_t>(i)];
            applied_[start[e.frame]++] = e;
        }
    }
    else if (numEvents_ == 1)
        applied_[0] = events_[0];

    const auto& groups = groups_[static_cast<std::size_t>(scene_)];
    chokedAt_.fill(-1);
    startedAt_.fill(-1);
    duckMask_ = 0;
    for (int i = 0; i < numEvents_; ++i)
    {
        NoteEvent& e = applied_[static_cast<std::size_t>(i)];
        const int t = e.track & (kTracks - 1); // push() refused larger tracks
        const TrackSettings& ts = settings_[scene_][t];
        const bool step = e.source == NoteSource::Sequencer || e.source == NoteSource::Retrigger;
        if (arp && arp->capture(e))
        {
            e.stripKey = true;
            if (liveHits_ && e.kind == NoteKind::On)
                liveHits_->onLiveHit(e, e.source == NoteSource::Midi || pads_.mode == PadMode::Scale);
            if (liveHits_ && e.kind == NoteKind::Off)
                liveHits_->onLiveRelease(e);
            continue;
        }
        // MUTE MODE = STOP STEPS (Mixer::stepsMuted): a muted track's sequencer step does nothing — a lock-only event
        // without locks, so no stage (voice, choke, LFO, MIDI out, ducker) sees a hit; live notes still play.
        if (e.source == NoteSource::Sequencer && isHit(e.kind) && mixer_ != nullptr && mixer_->stepsMuted(t))
        {
            e.kind = NoteKind::LockOnly;
            e.locks = nullptr;
        }
        const bool hit = isHit(e.kind);
        if (hit)
        {
            ++hits_[static_cast<std::size_t>(t)]; // the pad-flash feed (wraps)
            float lockedPitch = 0.0f;
            if (step && ts.type == TrackType::Plugin && e.locks != nullptr && e.locks->values != nullptr &&
                e.locks->get(kLockSlotPitch, lockedPitch))
                e.semitones = clampSemis(e.semitones + static_cast<int>(std::lround(lockedPitch)));
            if (step && ts.transpose != 0)
                e.semitones = clampSemis(e.semitones + ts.transpose);
            if (step && ts.type == TrackType::Plugin && e.noteId != kNoNote && e.semitones != 0)
            {
                // Reuse cleared entries before evicting the oldest. A long note can outlive many short ones.
                auto slot = nextStepNote_;
                for (std::size_t probe = 0; probe < stepNotes_.size(); ++probe)
                {
                    const auto candidate = (nextStepNote_ + probe) % stepNotes_.size();
                    if (stepNotes_[candidate].id == kNoNote)
                    {
                        slot = candidate;
                        break;
                    }
                }
                if (stepNotes_[slot].id == kNoNote)
                    ++numStepNotes_;
                stepNotes_[slot] = {e.noteId, e.semitones};
                nextStepNote_ = (slot + 1) % stepNotes_.size();
            }
            if (isLive(e.source))
            {
                bool gate = ts.triggerMode != TriggerMode::OneShot;
                float lockedMode = 0.0f;
                if (e.locks != nullptr && e.locks->values != nullptr && e.locks->get(kLockSlotTriggerMode, lockedMode))
                    gate = lockedMode >= 0.5f;
                e.gate = e.gate || gate;
            }
        }
        else if (numStepNotes_ != 0 && e.kind == NoteKind::Off && step && e.noteId != kNoNote)
        {
            for (auto& note : stepNotes_)
                if (note.id == e.noteId)
                {
                    e.semitones = note.semitones;
                    note = {};
                    --numStepNotes_;
                    break;
                }
        }
        // TRK-020; a muted track never chokes (A p.23). Once choked in this block, a track needs no second stop
        // until a new On of its own.
        if (e.kind == NoteKind::On && ts.chokeGroup > 0 && sinks_ != nullptr && ! muted(t))
            for (std::uint32_t m = groups[static_cast<std::size_t>(ts.chokeGroup - 1)] & ~(1u << t), u = 0; m != 0;
                 ++u, m >>= 1)
            {
                if (! (m & 1u) || (chokedAt_[u] >= 0 && startedAt_[u] < chokedAt_[u]))
                    continue;
                NoteEvent c {};
                c.track = static_cast<std::uint8_t>(u);
                c.kind = NoteKind::Choke;
                c.source = e.source;
                c.frame = e.frame;
                sinks_->push(c);
                latch_[u] = kNoNote;
                chokedAt_[u] = static_cast<std::int8_t>(e.frame);
            }
        if (e.kind == NoteKind::On)
            startedAt_[static_cast<std::size_t>(t)] = static_cast<std::int8_t>(e.frame);
        if (e.kind == NoteKind::Choke)
            latch_[static_cast<std::size_t>(t)] = kNoNote;
        if (mixer_ != nullptr && (hit || e.kind == NoteKind::LockOnly))
        {
            // Mixer::applyLocks retargets the strip and re-evaluates the mute/solo gates: only when this note locks a
            // mixer slot or a previous note of the track did (whose Revert this one is), else a no-op.
            const auto bit = 1u << t;
            const bool locks = e.locks != nullptr && e.locks->values != nullptr && (e.locks->mask & kMixerLockSlots) != 0;
            if (locks || (mixerLocked_ & bit) != 0)
            {
                mixer_->applyLocks(t, e.locks, e.frame);
                mixerLocked_ = locks ? (mixerLocked_ | bit) : (mixerLocked_ & ~bit);
            }
        }
        // A step can lock MUTE off for its voice. The track mute still vetoes the sidechain.
        e.ducks = hit && ! muted(t) && (mixer_ == nullptr || ! mixer_->strip(scene_, t).mute);
        if (e.ducks) // the Ducker feed (FX-1240…1242): unmuted On / Half only, the later one in frame order wins
        {
            duckMask_ = static_cast<std::uint16_t>(duckMask_ | 1u << t);
            duckFrame_[static_cast<std::size_t>(t)] = static_cast<std::int8_t>(e.frame);
        }
        if (sinks_ != nullptr && (e.kind != NoteKind::Pressure || e.pad < 0))
            sinks_->push(e);
        if (liveHits_ != nullptr && e.kind == NoteKind::On
            && (e.source == NoteSource::Pad || e.source == NoteSource::Midi || e.source == NoteSource::Repeat))
            liveHits_->onLiveHit(e, e.source == NoteSource::Midi
                                        || ((e.source == NoteSource::Pad || e.source == NoteSource::Repeat)
                                            && pads_.mode == PadMode::Scale));
        else if (liveHits_ != nullptr && e.kind == NoteKind::Off &&
                 (e.source == NoteSource::Midi || e.source == NoteSource::Pad)) // a held key's or pad's length
            liveHits_->onLiveRelease(e);
    }
    numApplied_ = numEvents_;
    numEvents_ = 0;
    if (retryMidiOffs_)
    {
        retryMidiOffs_ = false;
        for (auto& h : heldMidi_)
            if (h.releaseVelocity >= 0)
                releaseMidiNote(h, 0, static_cast<std::uint8_t>(h.releaseVelocity));
    }
    if (slicePads_ != nullptr)
        slicePads_->endBlock(); // the next block's pad hits use the other lock bank
}
} // namespace engine::notes
