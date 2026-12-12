#include "engine/sources/SampleInstrument.h"

#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::sources
{
namespace
{
using notes::NoteKind;
using notes::NoteSource;
constexpr float kFadeMs = voice::TrackVoice::kFadeMs; // TRK-002 / TRK-020: 2 ms

std::uint8_t clampFrame(int f) noexcept
{
    return static_cast<std::uint8_t>(f < 0 ? 0 : (f > kBlockFrames - 1 ? kBlockFrames - 1 : f));
}

// A new note gets its envelope before the previous note's tails are added.
// Both channels use the same gains. Keep the multiply and add in their original order.
void mixStart(float* l, float* r, const float* gain, const float* tailL, const float* tailR) noexcept
{
    using base::simd::F32x4;
    static_assert(kBlockFrames % 4 == 0);
    for (int i = 0; i < kBlockFrames; i += 4)
    {
        const auto g = F32x4::load(gain + i);
        (F32x4::load(l + i) * g + F32x4::load(tailL + i)).store(l + i);
        (F32x4::load(r + i) * g + F32x4::load(tailR + i)).store(r + i);
    }
}

// The addition still matters for signed zero and subnormals. Use a register
// of positive zeros instead of clearing and reading two unused tail buffers.
void addSilentTail(float* l, float* r) noexcept
{
    using base::simd::F32x4;
    static_assert(kBlockFrames % 4 == 0);
    for (int i = 0; i < kBlockFrames; i += 4)
    {
        (F32x4::load(l + i) + F32x4::zero()).store(l + i);
        (F32x4::load(r + i) + F32x4::zero()).store(r + i);
    }
}
} // namespace

SampleInstrument::SampleInstrument() noexcept = default;
SampleInstrument::~SampleInstrument() = default;

void SampleInstrument::prepare(double sampleRate, int maxBlock)
{
    voice_.prepare(sampleRate, maxBlock);
    locks_.reset();
    numStarts_ = 0;
    pending_.frame = -1;
    onsetFrames_ = static_cast<int>(std::lround((sampleRate > 0.0 ? sampleRate : base::kEngineRate) * 0.001));
}

void SampleInstrument::attach(mod::AmpEnvelopeBank* bank, int lane) noexcept
{
    bank_ = bank;
    lane_ = lane;
}

void SampleInstrument::fadeBeforeZeroLock(int frame, const notes::LockSet* locks) noexcept
{
    if (bank_ == nullptr || ! bank_->stockZeroLock(lane_) || base_.bypass ||
        (! voice_.mainActive() && ! hasPendingStarts()))
        return;
    float value = 0.0f;
    int slice = heldSlice_;
    if (locks != nullptr && locks->get(voice::kLockSlotSlice, value))
        slice = value < 0.0f ? -1 : static_cast<int>(value + 0.5f);
    auto params = base_;
    if (applySlice(params, slice))
        voice_.stop(frame, mod::kStockZeroLockFadeMs);
}

void SampleInstrument::stop() noexcept
{
    voice_.stop(0, kFadeMs); // the sounding note fades out (the envelope keeps applying while it does)
    numStarts_ = 0;
    pending_.frame = -1;
}

void SampleInstrument::setSample(const voice::SampleBuffer* sample, bool keepVoice) noexcept
{
    if (sample != voice_.sample())
        pending_.frame = -1;
    voice_.setSample(sample, keepVoice);
}

void SampleInstrument::stopPlayback(bool loopsOnly) noexcept
{
    if (pending_.frame >= 0 && (! loopsOnly || pending_.start.params.region.loop))
        pending_.frame = -1;
    voice_.stopPlayback(loopsOnly);
}

void SampleInstrument::exchange(SampleInstrument& o) noexcept
{
    using std::swap;
    voice_.exchange(o.voice_);
    swap(locks_, o.locks_);
    swap(base_, o.base_);
    swap(basePitch_, o.basePitch_);
    swap(starts_, o.starts_);
    swap(numStarts_, o.numStarts_);
    swap(pending_, o.pending_);
    swap(onsetFrames_, o.onsetFrames_);
    swap(sliceMap_, o.sliceMap_);
    swap(heldSlice_, o.heldSlice_);
    swap(liveSlice_, o.liveSlice_);
    swap(noteSlice_, o.noteSlice_);
    // gain_, tailL_, tailR_: per-render scratch
}

void SampleInstrument::setPlayback(const voice::PlaybackParams& p) noexcept
{
    const bool changeDirection = base_.region.reverse != p.region.reverse;
    base_ = p;
    const auto resolved = locks_.resolve(base_, 0, nullptr, nullptr); // held locks stay on the sounding note
    basePitch_ = resolved.pitchCents;
    voice_.update(withNoteSlice(resolved), changeDirection);
}

// The slice an On plays (−1 = the track's region). A slice lock with change Hold / Glide stays for the following
// notes (SEQ-021); a REPEAT hit replays the last pad's slice (REPEAT in SLICE pad mode; our choice).
int SampleInstrument::resolveSlice(const notes::NoteEvent& e, std::uint64_t mask, const float* values,
                                   const std::uint8_t* change) noexcept
{
    constexpr std::uint64_t bit = std::uint64_t {1} << voice::kLockSlotSlice;
    int slice = heldSlice_;
    if (values != nullptr && (mask & bit) != 0)
    {
        const float v = values[voice::kLockSlotSlice];
        slice = v < 0.0f ? -1 : static_cast<int>(v + 0.5f);
        const bool hold = change != nullptr && change[voice::kLockSlotSlice] != 0;
        heldSlice_ = hold ? slice : -1;
    }
    if (e.source == NoteSource::Pad)
        liveSlice_ = (mask & bit) != 0 ? slice : -1;
    else if (e.source == NoteSource::Repeat && (mask & bit) == 0)
        slice = liveSlice_;
    return slice;
}

bool SampleInstrument::applySlice(voice::PlaybackParams& p, int slice) const noexcept
{
    if (slice < 0)
        return true;
    voice::SliceRegion r;
    if (! voice::sliceRegion(sliceMap_, voice_.sample() != nullptr ? voice_.sample()->frames : 0, slice, r))
        return false;
    p.region.start = r.start;
    p.region.loopStart = r.start; // the loop runs inside the slice (SLC-004), from the slice start (our choice)
    p.region.length = r.end - r.start;
    return true;
}

voice::PlaybackParams SampleInstrument::withNoteSlice(voice::PlaybackParams p) const noexcept
{
    if (noteSlice_ >= 0 && voice_.mainActive())
        applySlice(p, noteSlice_);
    return p;
}

void SampleInstrument::beginScalePadHits(std::span<const std::int8_t> pads) noexcept
{
    scalePads_ = hasSample() && ! base_.bypass ? pads : std::span<const std::int8_t> {};
    scalePadHits_ = 0;
}

std::uint16_t SampleInstrument::endScalePadHits() noexcept
{
    scalePads_ = {};
    return scalePadHits_;
}

void SampleInstrument::recordScaleHit(const notes::NoteEvent& e, float relativeCents) noexcept
{
    if (scalePads_.empty() || (e.source != NoteSource::Sequencer && e.source != NoteSource::Retrigger))
        return;
    for (std::size_t pad = 0; pad < scalePads_.size(); ++pad)
    {
        const float padCents = static_cast<float>(scalePads_[pad]) * voice::kPitchCentsPerUnit;
        if (std::abs(relativeCents - padCents) < 0.5f) // same pitch to the nearest cent
            scalePadHits_ = static_cast<std::uint16_t>(scalePadHits_ | (1u << pad));
    }
}

void SampleInstrument::queueStart(notes::NoteEvent e, Start start) noexcept
{
    e.track = static_cast<std::uint8_t>(lane_);
    e.frame = start.frame;
    bank_->trigger(e, e.gate);
    if (numStarts_ == kMaxStarts)
        --numStarts_; // TrackVoice also keeps eight events per block
    starts_[static_cast<std::size_t>(numStarts_++)] = start;
}

void SampleInstrument::startPendingThrough(int frame) noexcept
{
    if (pending_.frame < 0 || pending_.frame > frame)
        return;
    // The event may cross a block boundary. Its lock view must use our own values.
    const notes::LockSet locks{pending_.lockMask, pending_.lockValues.data(), nullptr, pending_.lockMaskHi};
    auto event = pending_.event;
    event.locks = locks.any() ? &locks : nullptr;
    pending_.start.frame = static_cast<std::uint8_t>(pending_.frame);
    queueStart(event, pending_.start);
    pending_.frame = -1;
}

void SampleInstrument::releasePending(std::int32_t noteId) noexcept
{
    if (pending_.frame >= 0 && pending_.event.gate && (noteId == notes::kNoNote || pending_.event.noteId == noteId))
        pending_.frame = -1;
}

void SampleInstrument::push(const notes::NoteEvent& e) noexcept
{
    if (bank_ == nullptr)
        return;
    const int frame = clampFrame(e.frame);
    startPendingThrough(frame);
    const std::uint64_t mask = e.locks != nullptr ? e.locks->mask : 0;
    const std::uint64_t maskHi = e.locks != nullptr ? e.locks->maskHi : 0; // the GRAIN knobs past slot 63
    const float* values = e.locks != nullptr ? e.locks->values : nullptr;
    const std::uint8_t* change = e.locks != nullptr ? e.locks->change : nullptr;
    switch (e.kind)
    {
        case NoteKind::On:
        {
            voice::PlaybackParams params = locks_.resolve(base_, mask, values, change, maskHi);
            basePitch_ = params.pitchCents;
            const int slice = resolveSlice(e, mask, values, change);
            if (! applySlice(params, slice))
                return; // the slice does not exist on this grid: no note
            const Start start{static_cast<std::uint8_t>(frame),
                              static_cast<float>(e.semitones) * voice::kPitchCentsPerUnit, params,
                              static_cast<std::int8_t>(slice)};
            const bool idle =
                (! voice_.mainActive() || bank_->stage(lane_) == mod::AmpEnvStage::Idle) && ! voice_.deferred() && numStarts_ == 0;
            if (pending_.frame >= 0 ||
                (bank_->params(lane_).stockTiming && idle && voice_.hasSampleForStarts() && ! params.bypass))
            {
                // A replacement hit still starts from silence, so it gets its own lead-in.
                pending_.frame = frame + onsetFrames_;
                pending_.start = start;
                pending_.event = e;
                pending_.event.locks = nullptr;
                pending_.lockMask = mask;
                pending_.lockMaskHi = maskHi;
                if (e.locks != nullptr)
                    for (int slot = 0; slot < model::kLockSlotCount; ++slot)
                        e.locks->get(slot, pending_.lockValues[static_cast<std::size_t>(slot)]);
            }
            else
                queueStart(e, start);
            recordScaleHit(e, params.pitchCents - base_.pitchCents + start.cents);
            return;
        }
        case NoteKind::Half: // SEQ-011: the envelope restarts on the sounding voice, the sample continues
            if (! voice_.mainActive() && numStarts_ == 0)
                return;
            bank_->trigger(e, e.gate);
            if ((mask | maskHi) != 0)
            {
                const auto resolved = locks_.resolve(base_, mask, values, change, maskHi);
                basePitch_ = resolved.pitchCents;
                voice_.update(withNoteSlice(resolved));
            }
            if (! scalePads_.empty())
            {
                const float offset = numStarts_ > 0 ? starts_[static_cast<std::size_t>(numStarts_ - 1)].cents
                                                    : voice_.modCents(static_cast<int>(voice::ModSource::Note));
                recordScaleHit(e, basePitch_ - base_.pitchCents + offset);
            }
            return;
        case NoteKind::LockOnly:
            bank_->trigger(e, false);
            if ((mask | maskHi) != 0)
            {
                const auto resolved = locks_.resolve(base_, mask, values, change, maskHi);
                basePitch_ = resolved.pitchCents;
                voice_.update(withNoteSlice(resolved));
            }
            return;
        case NoteKind::Off:
        case NoteKind::AllOff:
            releasePending(e.kind == NoteKind::Off ? e.noteId : notes::kNoNote);
            bank_->trigger(e, false); // ignored unless that note was started gated
            return;
        case NoteKind::Choke: choke(frame); return;
        case NoteKind::Bend:
        case NoteKind::Pressure:
        case NoteKind::Cc:
        case NoteKind::Program:
        case NoteKind::PolyPressure:
        case NoteKind::Expr: return; // the sample voice has no per-note expression
    }
}

void SampleInstrument::allNotesOff(int frame) noexcept
{
    if (bank_ != nullptr)
    {
        const int f = clampFrame(frame);
        startPendingThrough(f);
        releasePending(notes::kNoNote);
        bank_->release(lane_, f);
    }
}

void SampleInstrument::choke(int frame) noexcept
{
    const int f = clampFrame(frame);
    startPendingThrough(f);
    pending_.frame = -1;
    int kept = 0; // starts at or before the choke frame never sound; later ones (a re-hit) still do
    for (int i = 0; i < numStarts_; ++i)
        if (starts_[static_cast<std::size_t>(i)].frame > f)
            starts_[static_cast<std::size_t>(kept++)] = starts_[static_cast<std::size_t>(i)];
    numStarts_ = kept;
    if (voice_.active() || kept != 0)
        voice_.stop(f, kFadeMs);
}

int SampleInstrument::masterTempoStarts() const noexcept
{
    int n = voice_.masterTempoStarts();
    if (! voice_.hasSampleForStarts())
        return n;
    if (pending_.frame >= 0 && pending_.frame < kBlockFrames &&
        model::usesMasterTempo(pending_.start.params.stretch))
        ++n;
    for (int i = 0; i < numStarts_; ++i)
    {
        const auto& p = starts_[static_cast<std::size_t>(i)].params;
        if (! p.bypass && model::usesMasterTempo(p.stretch))
            ++n;
    }
    return n;
}

bool SampleInstrument::render(float* l, float* r) noexcept
{
    startPendingThrough(kBlockFrames - 1);
    if (pending_.frame >= 0)
        pending_.frame -= kBlockFrames;
    if (numStarts_ != 0 && voice_.sample() == nullptr && ! voice_.active())
        numStarts_ = 0; // nothing to play (no sample): the track stays silent (and inactive) this block
    // A deferred MASTER TEMPO start (the priming budget was spent) plays at frame 0 of this block: the track is voiced.
    const bool voiced = voice_.active() || voice_.deferred() || numStarts_ != 0;
    if (! voiced || bank_ == nullptr)
    {
        if (bank_ != nullptr && ! bank_->finished(lane_))
            bank_->reset(lane_); // events for a silent track (a release, a lock) must not reach the next note
        return false;
    }
    // New starts, queued events and deferred starts can hand a voice off to a tail in this block.
    const bool starting = numStarts_ != 0;
    const bool mixTails = starting || voice_.hasPendingEvents() || voice_.tailsActive();
    if (mixTails)
    {
        std::memset(tailL_, 0, sizeof(tailL_));
        std::memset(tailR_, 0, sizeof(tailR_));
    }
    if (starting)
    {
        // The envelope first: the gain just before each start frame is the old note's tail gain (PLY-042).
        const float before = bank_->currentGain(lane_);
        bank_->renderGain(lane_, gain_);
        for (int i = 0; i < numStarts_; ++i)
        {
            const Start& s = starts_[static_cast<std::size_t>(i)];
            voice_.start(s.params, s.cents, s.frame, s.frame > 0 ? gain_[s.frame - 1] : before);
            noteSlice_ = s.slice; // later knob changes keep the sounding slice's region
        }
        numStarts_ = 0;
        voice_.render(l, r, tailL_, tailR_);
        mixStart(l, r, gain_, tailL_, tailR_);
    }
    else
    {
        voice_.render(l, r, tailL_, tailR_);
        bank_->process(lane_, l, r);
        if (mixTails)
        {
            dsp::add(l, tailL_, kBlockFrames);
            dsp::add(r, tailR_, kBlockFrames);
        }
        else
            addSilentTail(l, r);
    }
    if (! voice_.active() && ! voice_.deferred())
        bank_->reset(lane_); // the note is over (sample end, choke, stop, no sample): nothing left to shape
    else if (voice_.mainActive() && bank_->finished(lane_))
        voice_.stop(0, 0.1f); // the envelope ended (silent from here): free the voice next block
    return true;
}

float SampleInstrument::heardPitchCents() const noexcept
{
    const auto& m = voice_.pitchModulation();
    if (! m.hasOverride && m.offset01 == 0.0f)
        return basePitch_;
    // The voice's law (TrackVoice::matrixPitchOffset) on the track's base rather than the sounding note's.
    constexpr float span = 2.0f * voice::kMaxPitchCents;
    const float position = std::clamp((basePitch_ + voice::kMaxPitchCents) / span, 0.0f, 1.0f);
    return m.apply(position) * span - voice::kMaxPitchCents;
}
} // namespace engine::sources
