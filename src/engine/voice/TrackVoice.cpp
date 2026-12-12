#include "engine/voice/TrackVoice.h"

#include "base/IntMath.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::voice
{
namespace
{
constexpr int kScratchFadeFrames = 32; // short de-click when switching between read heads
constexpr float kMaxTotalCents = 4800.0f; // note pitch ±2400 + modulation, bounded so the step stays sane

int msToFrames(float ms, double rate) noexcept
{
    const long n = std::lround(static_cast<double>(ms) * 0.001 * rate);
    return n < 1 ? 1 : static_cast<int>(n);
}

std::uint8_t clampFrame(int frame) noexcept
{
    return static_cast<std::uint8_t>(frame < 0 ? 0 : (frame > kBlockFrames - 1 ? kBlockFrames - 1 : frame));
}

void zero(float* const out[2], int n) noexcept
{
    std::memset(out[0], 0, static_cast<std::size_t>(n) * sizeof(float));
    std::memset(out[1], 0, static_cast<std::size_t>(n) * sizeof(float));
}
} // namespace

TrackVoice::~TrackVoice()
{
    endHead(main_);
    endHead(tail_.head);
    endHead(cut_.head);
    if (sample_ != nullptr)
        dsp::release(sample_);
}

void TrackVoice::prepare(double sampleRate, int maxBlock)
{
    (void) maxBlock; // the engine block is fixed at 64 frames
    engineRate_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    fadeFrames_ = msToFrames(kFadeMs, engineRate_);
    endHead(main_);
    endHead(tail_.head);
    endHead(cut_.head);
    numEvents_ = 0;
    ended_ = false;
    mod_.fill(0.0f);
    pitchModulation_ = {};
    stretch_.prepare();
    resynth_.prepare(engineRate_);
    scrubber_.prepare(engineRate_);
    scratchInput_ = {};
    lastMainSample_ = {};
    scratchFade_ = {};
    resumeStretch_ = false;
    playMode_ = StretchMode::Off;
    deferred_ = false;
}

void TrackVoice::setSample(const SampleBuffer* buffer, bool keepVoice) noexcept
{
    if (buffer == sample_)
        return;
    if (! keepVoice)
        fadeHead(main_, fadeFrames_);
    if (buffer != nullptr)
        dsp::retain(buffer);
    if (sample_ != nullptr)
        dsp::release(sample_);
    sample_ = buffer;
}

void TrackVoice::exchange(TrackVoice& o) noexcept
{
    using std::swap;
    swap(engineRate_, o.engineRate_);
    swap(fadeFrames_, o.fadeFrames_);
    swap(quality_, o.quality_);
    swap(sample_, o.sample_);
    swap(main_, o.main_);
    swap(tail_, o.tail_);
    swap(cut_, o.cut_);
    swap(note_, o.note_);
    swap(mod_, o.mod_);
    swap(pitchModulation_, o.pitchModulation_);
    swap(appliedCents_, o.appliedCents_);
    swap(bypass_, o.bypass_);
    swap(ended_, o.ended_);
    swap(events_, o.events_);
    swap(numEvents_, o.numEvents_);
    stretch_.exchange(o.stretch_);
    resynth_.exchange(o.resynth_);
    swap(scrubber_, o.scrubber_);
    swap(scratchInput_, o.scratchInput_);
    swap(lastMainSample_, o.lastMainSample_);
    swap(scratchFade_, o.scratchFade_);
    swap(resumeStretch_, o.resumeStretch_);
    swap(playMode_, o.playMode_);
    swap(appliedRate_, o.appliedRate_);
    swap(deferred_, o.deferred_);
    swap(deferredEvent_, o.deferredEvent_);
    // scratchA_ / scratchB_: per-render scratch, nothing carries over
}

void TrackVoice::start(const PlaybackParams& params, float modCents, int frame, float tailGain) noexcept
{
    queue({Event::Start, clampFrame(frame), 0, tailGain, modCents, params});
}

void TrackVoice::stop(int frame, float fadeMs) noexcept
{
    queue({Event::Stop, clampFrame(frame), msToFrames(fadeMs, engineRate_), 0.0f, 0.0f, {}});
}

void TrackVoice::stopPlayback(bool loopsOnly) noexcept
{
    if (! loopsOnly || main_.loop)
        fadeHead(main_, fadeFrames_);
    if (deferred_ && (! loopsOnly || deferredEvent_.params.region.loop))
        deferred_ = false;
}

void TrackVoice::queue(const Event& e) noexcept
{
    if (numEvents_ == kMaxEventsPerBlock)
        --numEvents_; // the last one is replaced
    int i = numEvents_++;
    while (i > 0 && events_[static_cast<std::size_t>(i - 1)].frame > e.frame)
    {
        events_[static_cast<std::size_t>(i)] = events_[static_cast<std::size_t>(i - 1)];
        --i;
    }
    events_[static_cast<std::size_t>(i)] = e;
}

int TrackVoice::masterTempoStarts() const noexcept
{
    const int resuming = resumeStretch_ && ! scratchInput_.active && main_.active ? 1 : 0;
    if (bypass_ || sample_ == nullptr)
        return resuming;
    int n = (deferred_ ? 1 : 0) + resuming;
    for (int i = 0; i < numEvents_; ++i)
    {
        const auto& e = events_[static_cast<std::size_t>(i)];
        if (e.kind == Event::Start && ! e.params.bypass && model::usesMasterTempo(e.params.stretch))
            ++n;
    }
    return n;
}

void TrackVoice::setModCents(int source, float cents) noexcept
{
    if (source >= 0 && source < static_cast<int>(ModSource::Count))
        mod_[static_cast<std::size_t>(source)] = cents;
}

void TrackVoice::update(const PlaybackParams& params, bool changeDirection) noexcept
{
    if (params.bypass && ! bypass_)
        fadeHead(main_, fadeFrames_);
    bypass_ = params.bypass;
    const bool reverse = note_.region.reverse;
    note_ = params;
    if (! changeDirection || model::usesMasterTempo(playMode_))
        note_.region.reverse = reverse;
    setHeadRegion(main_, note_.region);
    if (scrubber_.active())
    {
        const Region r = note_.region.clamp(main_.buf->frames);
        scrubber_.setRegion(static_cast<double>(r.start), static_cast<double>(r.end()), main_.loop);
    }
}

void TrackVoice::setQuality(InterpolatorKind kind) noexcept { quality_ = kind; }

float TrackVoice::modCents(int source) const noexcept
{
    if (source < 0 || source >= static_cast<int>(ModSource::Count))
        return 0.0f;
    const float cents = mod_[static_cast<std::size_t>(source)];
    return source == static_cast<int>(ModSource::Lfo) ? cents + matrixPitchOffset() : cents;
}

float TrackVoice::matrixPitchOffset() const noexcept
{
    if (! pitchModulation_.hasOverride && pitchModulation_.offset01 == 0.0f)
        return 0.0f;
    // The offset belongs to the note's own stored or locked pitch, before its scale or MIDI transposition.
    constexpr float span = 2.0f * kMaxPitchCents;
    const float base = note_.pitchCents;
    const float position = std::clamp((base + kMaxPitchCents) / span, 0.0f, 1.0f);
    return pitchModulation_.apply(position) * span - kMaxPitchCents - base;
}

float TrackVoice::totalCents() const noexcept
{
    float c = note_.pitchCents;
    for (const float m : mod_)
        c += m;
    c += matrixPitchOffset();
    return c < -kMaxTotalCents ? -kMaxTotalCents : (c > kMaxTotalCents ? kMaxTotalCents : c);
}

Fixed TrackVoice::stepFor(float cents) const noexcept
{
    const SampleBuffer* b = main_.active ? main_.buf : sample_;
    const double ratio = b != nullptr && b->sampleRate > 0.0 ? b->sampleRate / engineRate_ : 1.0;
    const double rate = static_cast<double>(std::exp2(cents * (1.0f / 1200.0f))) * ratio; // once per note per block
    const Fixed s = kernels::toFixed(rate);
    return s < 1 ? 1 : s;
}

Fixed TrackVoice::stepForRate(double rate) const noexcept
{
    const SampleBuffer* b = main_.active ? main_.buf : sample_;
    const double ratio = b != nullptr && b->sampleRate > 0.0 ? b->sampleRate / engineRate_ : 1.0;
    const Fixed s = kernels::toFixed(rate * ratio);
    return s < 1 ? 1 : s;
}

void TrackVoice::updateRate() noexcept
{
    const float c = totalCents();
    switch (playMode_)
    {
        case StretchMode::Off:
        case StretchMode::Grain: // the note's rate moves the play position and sets the grains' speed
        case StretchMode::Wave:  // … or the oscillator's pitch
            if (c != appliedCents_)
            {
                appliedCents_ = c;
                main_.step = stepFor(c);
            }
            break;
        case StretchMode::TwoBand:
        case StretchMode::MasterTempo:
            stretch_.blockStart(stretch_.plan(playMode_, c, main_.buf));
            if (stretch_.active())
                break;
            playMode_ = StretchMode::Resample; // the backend became "none": the note continues resampled
            appliedRate_ = 0.0;
            [[fallthrough]];
        case StretchMode::Resample:
        {
            const double rate = stretch_.plan(StretchMode::Resample, c, main_.buf).rate;
            if (rate != appliedRate_)
            {
                appliedRate_ = rate;
                main_.step = stepForRate(rate);
            }
            break;
        }
    }
}

void TrackVoice::handOffToTail(float gainScale) noexcept
{
    if (! main_.active)
        return;
    const bool scratched = scrubber_.active();
    if (scratched)
    {
        // The outgoing scratch keeps its position, rate and mute envelope through the retrigger fade.
        stretch_.end();
        resynth_.end();
    }
    if (stretch_.active()) // the stretcher stays with the voice; its next 2 ms go to the stretch tail
    {
        const int left = main_.fadeLeft;
        float* scratch[2] = {scratchB_[0], scratchB_[1]};
        stretch_.handOff(main_, main_.gain * (gainScale > 0.0f ? gainScale : 0.0f),
                         left > 0 && left < fadeFrames_ ? left : fadeFrames_, scratch);
        endHead(main_);
        return;
    }
    if (resynth_.active()) // GRAIN: the cloud's next 2 ms go to the stage's tail
    {
        const int left = main_.fadeLeft;
        resynth_.handOff(main_, note_, main_.gain * (gainScale > 0.0f ? gainScale : 0.0f),
                         left > 0 && left < fadeFrames_ ? left : fadeFrames_);
        endHead(main_);
        return;
    }
    if (tail_.head.active) // a retrigger inside the previous tail's 2 ms: cut that tail with a 64-frame fade
    {
        endHead(cut_.head);
        cut_ = tail_;
        fadeHead(cut_.head, kSeamFrames);
    }
    const int left = main_.fadeLeft;
    tail_.head = main_; // the buffer reference moves with the head
    main_ = Head {};
    tail_.head.gain *= gainScale > 0.0f ? gainScale : 0.0f;
    tail_.head.fadeLeft = 0;
    if (scratched)
    {
        tail_.scrubber = scrubber_;
        scrubber_.deactivate();
    }
    else
        tail_.scrubber.deactivate();
    tail_.scratchFade.remaining = 0;
    if (scratched || scratchFade_.remaining > 0)
        tail_.scratchFade.start(lastMainSample_);
    if (tail_.head.gain <= 0.0f)
    {
        endHead(tail_.head);
        return;
    }
    fadeHead(tail_.head, left > 0 && left < fadeFrames_ ? left : fadeFrames_);
}

void TrackVoice::apply(const Event& e) noexcept
{
    if (e.kind == Event::Stop)
    {
        fadeHead(main_, e.fadeFrames);
        deferred_ = false;
        return;
    }
    handOffToTail(e.tailGain);
    resynth_.end();
    lastMainSample_ = {};
    scratchFade_ = {};
    resumeStretch_ = false;
    note_ = e.params;
    mod_[static_cast<std::size_t>(ModSource::Note)] = e.modCents;
    ended_ = false;
    if (bypass_ || e.params.bypass || sample_ == nullptr)
        return;
    appliedCents_ = totalCents();
    Fixed step = stepFor(appliedCents_); // main_ is idle here: the step of the track's buffer
    playMode_ = note_.stretch;
    deferred_ = false;
    if (model::usesMasterTempo(playMode_))
    {
        switch (stretch_.begin(stretch_.plan(playMode_, appliedCents_, sample_)))
        {
            case stretch::VoiceStretch::Start::Stretched: step = stepForRate(1.0); break;
            case stretch::VoiceStretch::Start::Deferred: // the priming budget is spent: frame 0 of the next block
                deferred_ = true;
                deferredEvent_ = e;
                deferredEvent_.frame = 0;
                return;
            case stretch::VoiceStretch::Start::Resample: playMode_ = StretchMode::Resample; break;
        }
    }
    if (playMode_ == StretchMode::Resample)
    {
        appliedRate_ = stretch_.plan(StretchMode::Resample, appliedCents_, sample_).rate;
        step = stepForRate(appliedRate_);
    }
    beginHead(main_, sample_, note_.region, step, quality_);
    if (playMode_ == StretchMode::Grain || playMode_ == StretchMode::Wave)
        resynth_.begin(playMode_, main_);
    if (scratchInput_.active)
        updateScratch(); // a note triggered while the strip is already touched
}

void TrackVoice::setScratch(bool active, float pos01, bool contact, bool hold, bool direct) noexcept
{
    if (! active && ! scratchInput_.active)
        return;
    scratchInput_ = {pos01, active, contact, hold, direct};
    if (active)
        updateScratch();
    else if (scrubber_.active())
    {
        scrubber_.deactivate();
        scratchFade_.start(lastMainSample_);
        // Restart MASTER TEMPO from the scrubbed head using the same per-block priming budget as a new note.
        resumeStretch_ = resumeStretch_ || stretch_.active();
        stretch_.end();
        if (resynth_.active())
            resynth_.begin(playMode_, main_);
        main_.finished = false;
    }
}

void TrackVoice::updateScratch() noexcept
{
    if (! main_.active || main_.buf == nullptr)
        return;
    if (! scrubber_.active())
    {
        const Region r = note_.region.clamp(main_.buf->frames);
        const Fixed position = main_.dir > 0 ? main_.d : -main_.d;
        scrubber_.reset(kernels::fromFixed(position), base::toDouble(r.start), base::toDouble(r.end()), main_.loop);
        scratchFade_.start(lastMainSample_);
    }
    const auto law = scratchInput_.direct ? dsp::stretch::ScrubLaw::Direct : dsp::stretch::ScrubLaw::Velocity;
    scrubber_.updateStrip(scratchInput_.position, scratchInput_.contact, scratchInput_.hold, law);
}

void TrackVoice::ScratchFade::start(const std::array<float, 2>& sample) noexcept
{
    from = sample;
    remaining = kScratchFadeFrames;
}

void TrackVoice::ScratchFade::apply(float* const out[2], int frames) noexcept
{
    const int count = std::min(frames, remaining);
    for (int i = 0; i < count; ++i, --remaining)
    {
        constexpr float step = 1.0f / static_cast<float>(kScratchFadeFrames);
        const float old = static_cast<float>(remaining) * step;
        for (std::size_t c = 0; c < from.size(); ++c)
            out[c][i] += (from[c] - out[c][i]) * old;
    }
}

void TrackVoice::renderRange(float* const dst[2], float* const tail[2], int from, int to) noexcept
{
    const int n = to - from;
    if (n <= 0)
        return;
    float* d[2] = {dst[0] + from, dst[1] + from};
    float* scratchB[2] = {scratchB_[0], scratchB_[1]};
    if (main_.active)
    {
        const int m = main_.fadeLeft > 0 && main_.fadeLeft < n ? main_.fadeLeft : n;
        const bool scratching = scrubber_.active() && main_.buf != nullptr;
        const bool stretched = ! scratching && stretch_.active();
        const bool resynth = ! scratching && resynth_.active();
        bool drained = false;
        if (scratching)
        {
            scrubber_.render(*main_.buf, d[0], d[1], m);
            const Fixed posFx = kernels::toFixed(scrubber_.positionFrames());
            main_.d = main_.dir > 0 ? posFx : -posFx;
            main_.finished = false;
        }
        else if (stretched) // the head feeds the stretcher; the region ends when its output has played out
            drained = stretch_.render(main_, d, m, scratchB);
        else if (resynth) // GRAIN: the head only moves, the cloud is the sound; WAVE: the oscillator
            drained = resynth_.render(main_, note_, d, m);
        else
            renderHead(main_, d, m, scratchB); // a fade ending inside the range: applyGain zeroes the rest
        scratchFade_.apply(d, m);
        lastMainSample_ = {d[0][m - 1], d[1][m - 1]};
        applyGain(main_, d, n);
        if (! main_.active && scratching)
        {
            scrubber_.deactivate();
            stretch_.end();
            resynth_.end();
        }
        if (main_.active && ! scratching && (stretched || resynth ? drained : main_.finished))
        {
            ended_ = true;
            endHead(main_);
        }
        if (stretched && ! main_.active)
            stretch_.end();
        if (resynth && ! main_.active)
            resynth_.end();
    }
    else
        zero(d, n);

    if (! tailsActive())
        return;
    float* t[2] = {tail[0] + from, tail[1] + from};
    float* s[2] = {scratchA_[0], scratchA_[1]};
    for (Tail* outgoing : {&tail_, &cut_})
    {
        auto& h = outgoing->head;
        if (! h.active)
            continue;
        const int m = h.fadeLeft > 0 && h.fadeLeft < n ? h.fadeLeft : n;
        const bool scratched = outgoing->scrubber.active();
        if (scratched)
            outgoing->scrubber.render(*h.buf, s[0], s[1], m);
        else
            renderHead(h, s, m, scratchB);
        outgoing->scratchFade.apply(s, m);
        const bool finished = ! scratched && h.finished;
        addWithGain(h, t, s, m);
        if (h.active && finished)
            endHead(h);
    }
    stretch_.addTail(t, n);
    resynth_.addTail(t, n);
}

void TrackVoice::render(float* dstL, float* dstR, float* tailL, float* tailR) noexcept
{
    float* dst[2] = {dstL, dstR};
    float* tail[2] = {tailL, tailR};
    if (deferred_) // a MASTER TEMPO start the previous block's priming budget could not take
    {
        const Event e = deferredEvent_;
        deferred_ = false;
        apply(e);
    }
    if (main_.active)
    {
        if (resumeStretch_ && ! scratchInput_.active)
        {
            const auto result = stretch_.begin(stretch_.plan(playMode_, totalCents(), main_.buf));
            resumeStretch_ = result == stretch::VoiceStretch::Start::Deferred;
        }
        if (! resumeStretch_)
            updateRate(); // while waiting for a grant, the raw head keeps playing
    }
    int from = 0;
    for (int i = 0; i < numEvents_; ++i)
    {
        const Event& e = events_[static_cast<std::size_t>(i)];
        renderRange(dst, tail, from, e.frame);
        apply(e);
        from = e.frame;
    }
    numEvents_ = 0;
    renderRange(dst, tail, from, kBlockFrames);
}

std::int64_t TrackVoice::position() const noexcept
{
    if (! main_.active)
        return -1;
    const std::int64_t p = main_.position();
    return p < 0 ? 0 : p;
}

float TrackVoice::playPosition() const noexcept
{
    if (! main_.active || main_.buf == nullptr || main_.buf->frames <= 0)
        return -1.0f;
    return static_cast<float>(base::toDouble(position()) / base::toDouble(main_.buf->frames));
}
} // namespace engine::voice
