// FxProcessor — see FxProcessor.h. Comments name the functions of the MIT model tools/fx/fx_processors.py mirrored.
#include "fx/FxProcessor.h"

#include "dsp/Vec.h"

#include <algorithm>
#include <cstdint>
#include <cmath>

namespace fx
{
namespace
{
// A block below the sleep threshold for the output (−120 dBFS) on both sides.
bool quietBlock(const float* l, const float* r) noexcept
{
    return dsp::vec::peakAbs(l, base::kBlockFrames) <= FxProcessor::kSleepOutput &&
           dsp::vec::peakAbs(r, base::kBlockFrames) <= FxProcessor::kSleepOutput;
}
} // namespace

FxProcessor::~FxProcessor()
{
    while (auto* e = takeReleased())
        delete e; // rt-ok: message thread, destruction
}

void FxProcessor::build(SlotKind kind, std::span<const EffectDescriptor* const> types, Instances mode)
{
    kind_ = kind;
    mode_ = mode;
    types_.assign(types.begin(), types.end());
    effects_.clear();
    effects_.reserve(types_.size()); // rt-ok: message thread, build()
    for (const auto* d : types_)
        effects_.push_back(mode == Instances::AllTypes ? d->create() : nullptr); // rt-ok: message thread (FX-005, D7)
    shells_.clear();
    shells_.resize(types_.size()); // rt-ok: message thread, build()
    cur_ = pend_ = keep_ = -1;
    while (auto* e = takeReleased())
        delete e; // rt-ok: message thread, build()
    spare_.reset(); // rt-ok: message thread, build() (RING instances of the old types)
    tailFx_.reset(); // rt-ok: message thread, build()
    spareType_ = tailType_ = -1;
    spareWant_.store(-1, std::memory_order_relaxed);
    trim();
}

std::unique_ptr<EffectBase> FxProcessor::makeInstance(int type) const
{
    if (! valid(type))
        return nullptr;
    auto e = types_[static_cast<std::size_t>(type)]->create(); // rt-ok: message thread (D7)
    if (e)
        e->prepare(fs_, maxBlock_);
    return e;
}

EffectBase* FxProcessor::adopt(int type, EffectBase* e) noexcept
{
    if (e == nullptr)
        return nullptr;
    if (! valid(type) || type >= 64 || hasInstance(type))
        return e;
    auto& slot = effects_[static_cast<std::size_t>(type)];
    slot.reset(e); // was null: nothing is destroyed here
    shells_[static_cast<std::size_t>(type)].attach(e);
    keep_ = type;
    idle_ = false; // a waiting type activates at the next block
    trim();
    return nullptr;
}

EffectBase* FxProcessor::takeReleased() noexcept
{
    if (outCount_ == 0)
        return nullptr;
    return out_[static_cast<std::size_t>(--outCount_)];
}

void FxProcessor::trim() noexcept
{
    if (keep_ == cur_ || keep_ == pend_) // the prefetch was used: it is held as current or pending from now on
        keep_ = -1;
    std::uint64_t present = 0;
    for (std::size_t t = 0; t < effects_.size(); ++t)
    {
        auto& e = effects_[t];
        if (! e)
            continue;
        const int i = static_cast<int>(t);
        if (mode_ == Instances::OnDemand && i != cur_ && i != pend_ && i != keep_ && outCount_ < kOutbox)
        {
            shells_[t].attach(nullptr); // not running: a non-current shell has finished its stop fade
            out_[static_cast<std::size_t>(outCount_++)] = e.release();
            continue;
        }
        if (t < 64)
            present |= std::uint64_t {1} << t;
    }
    int wait = -1;
    if (valid(pend_) && ! effects_[static_cast<std::size_t>(pend_)])
        wait = pend_;
    else if (valid(cur_) && ! effects_[static_cast<std::size_t>(cur_)])
        wait = cur_;
    present_.store(present, std::memory_order_relaxed);
    missing_.store(wait, std::memory_order_relaxed);
}

bool FxProcessor::prepare(double sampleRate, int maxBlock)
{
    if (maxBlock < base::kBlockFrames)
        return false;
    fs_ = sampleRate;
    maxBlock_ = maxBlock;
    for (std::size_t i = 0; i < effects_.size(); ++i)
    {
        if (! effects_[i] && mode_ == Instances::AllTypes)
            return false;
        if (effects_[i])
            effects_[i]->prepare(sampleRate, maxBlock);
        int count = base::kEffectKnobs;
        while (count > base::kKnobs && types_[i]->params[static_cast<std::size_t>(count - 1)].empty())
            --count;
        shells_[i].prepare(effects_[i].get(), types_[i]->shell, sampleRate, kind_, copyL_, copyR_, count);
    }
    const int nMute = dsp::muteFadeSamples(sampleRate);
    // Send: Sixteen starts muted when Off (FX-048's start-up ramp is a reference quirk); the reference processor starts
    // with the mute open (fx_processors.py SendProcessor: MuteSmoother(n, 0)) — see setReferenceStartUp.
    ms_.prepare(nMute, kind_ == SlotKind::Send);
    kill_.prepare(nMute, false);
    byp_.prepare(nMute, false);
    killPhase_ = 0;
    cur_ = pend_ = keep_ = -1;
    bypass_ = disabled_ = false;
    inPeak_ = outPeak_ = 0.0f;
    spare_.reset(); // rt-ok: message thread, prepare() (RING instances prepared at the old rate)
    tailFx_.reset(); // rt-ok: message thread, prepare()
    spareType_ = tailType_ = -1;
    spareWant_.store(-1, std::memory_order_relaxed);
    const auto frames = [sampleRate](float ms) {
        return std::max(1, static_cast<int>(std::lround(sampleRate * static_cast<double>(ms) / 1000.0)));
    };
    ringStep_ = 1.0f / static_cast<float>(frames(kRingFadeMs));
    ringQuietFrames_ = frames(kRingQuietMs);
    ringMaxFrames_ = frames(kRingMaxMs);
    trim();
    updateIdle();
    return true;
}

void FxProcessor::setReferenceStartUp() noexcept
{
    ms_.prepare(dsp::muteFadeSamples(fs_), false);
    idle_ = false;
}

const EffectDescriptor* FxProcessor::descriptor(int type) const noexcept
{
    return valid(type) ? types_[static_cast<std::size_t>(type)] : nullptr;
}

EffectBase* FxProcessor::effect(int type) const noexcept
{
    return valid(type) ? effects_[static_cast<std::size_t>(type)].get() : nullptr;
}

FxShell* FxProcessor::shell(int type) noexcept
{
    return valid(type) ? &shells_[static_cast<std::size_t>(type)] : nullptr;
}

const FxShell* FxProcessor::shell(int type) const noexcept
{
    return valid(type) ? &shells_[static_cast<std::size_t>(type)] : nullptr;
}

int FxProcessor::latencySamples() const noexcept
{
    return hasInstance(cur_) ? effects_[static_cast<std::size_t>(cur_)]->latencySamples() : 0;
}

float FxProcessor::telemetry(int which) const noexcept
{
    return hasInstance(cur_) ? effects_[static_cast<std::size_t>(cur_)]->telemetry(which) : 0.0f;
}

double FxProcessor::clampTempo(double bpm) noexcept // fx_processors.py clamp_tempo
{
    const float f = static_cast<float>(bpm);
    if (f < 1.0f)
        return 1.0;
    if (f > 999.0f)
        return 999.0;
    return static_cast<double>(f);
}

void FxProcessor::requestType(int n) noexcept // set_fx_type (Master 0x1132e4 = Send 0x11a254 = Insert 0x11735c)
{
    if (! valid(n))
        n = -1;
    if (pend_ == n)
        return;
    wake();
    idle_ = false;
    dropRing();
    if (cur_ == -1)
    {
        cur_ = pend_ = n;
        if (mode_ == Instances::OnDemand)
            trim();
        return;
    }
    shells_[static_cast<std::size_t>(cur_)].stop();
    pend_ = n;
    if (mode_ == Instances::OnDemand)
        trim();
}

void FxProcessor::setBypass(bool on) noexcept
{
    if (bypass_ == on)
        return;
    bypass_ = on;
    idle_ = false;
    wake();
}

void FxProcessor::setDisabled(bool on) noexcept // FxProcessorBase 0x112a08
{
    if (disabled_ == on)
        return;
    disabled_ = on;
    idle_ = false;
    wake();
    if (on && valid(cur_))
        shells_[static_cast<std::size_t>(cur_)].stop();
}

void FxProcessor::setParam(int type, int k, float v01) noexcept
{
    if (valid(type))
        shells_[static_cast<std::size_t>(type)].setParam(k, v01);
}

void FxProcessor::setOption(int type, int which, int value) noexcept
{
    if (valid(type))
        shells_[static_cast<std::size_t>(type)].setOption(which, value);
}

void FxProcessor::setQuirkProfile(std::uint32_t mask) noexcept
{
    for (auto& s : shells_)
        s.setQuirkProfile(mask);
}

void FxProcessor::wake() noexcept
{
    if (asleep_ && sleptFrames_ > 0 && hasInstance(cur_))
        effects_[static_cast<std::size_t>(cur_)]->advance(sleptFrames_);
    asleep_ = false;
    quietBlocks_ = 0;
    sleptFrames_ = 0;
}

void FxProcessor::retrigger() noexcept
{
    // Asleep, the slot stays asleep: the effect marks its LFO restart, and the frames it sleeps from here are the ones
    // its LFO moves on by when it wakes (in step with a slot that ran). Waking every slot on PLAY cost each sleeping
    // slot another 0.5 s of full processing.
    if (asleep_)
        sleptFrames_ = 0;
    else
        wake();
    if (hasInstance(cur_))
        effects_[static_cast<std::size_t>(cur_)]->retrigger();
    if (hasInstance(pend_) && pend_ != cur_)
        effects_[static_cast<std::size_t>(pend_)]->retrigger();
}

void FxProcessor::silenceAndClear() noexcept
{
    wake();
    killTail();
    if (cur_ < 0 && pend_ < 0) // nothing sounds: mark every instance, no fade needed
    {
        for (auto& s : shells_)
            s.clearOnNextActivation();
        return;
    }
    kill_.setMuted(true);
    killPhase_ = 1;
    idle_ = false;
}

void FxProcessor::swap() noexcept // _FxProcessor._swap
{
    const int p = pend_;
    const int old = cur_;
    cur_ = p;
    if (p >= 0 && ! disabled_)
        shells_[static_cast<std::size_t>(p)].activate(kind_ != SlotKind::Send); // no instance: stays silent (D7)
    if (old != p && mode_ == Instances::OnDemand)
        trim();
}

void FxProcessor::run(float* l, float* r, ProcessContext& ctx) noexcept // _FxProcessor._run
{
    if (cur_ < 0)
        return;
    // Check after swap so a newly activated DUCKER sees the hit in its first block.
    const auto type = static_cast<std::size_t>(cur_);
    if (kind_ != SlotKind::Insert && ! types_[type]->busTriggers)
    {
        ctx.triggerMask = 0;
        ctx.triggerOffset.fill(-1);
    }
    shells_[type].process(l, r, ctx);
}

void FxProcessor::killStep() noexcept
{
    if (killPhase_ == 1 && kill_.state() == dsp::MuteSmoother::Closed)
    {
        for (std::size_t t = 0; t < shells_.size(); ++t)
        {
            auto& s = shells_[t];
            if (static_cast<int>(t) == cur_ && s.running())
                s.clearNow();
            else
                s.clearOnNextActivation();
        }
        kill_.setMuted(false);
        killPhase_ = 2;
    }
    else if (killPhase_ == 2 && kill_.state() == dsp::MuteSmoother::Open)
        killPhase_ = 0;
}

void FxProcessor::updateIdle() noexcept
{
    if (killPhase_ != 0 || tailFx_)
    {
        idle_ = false;
        return;
    }
    // D7: a type waiting for its instance is Off (adopt() wakes the slot).
    const bool waiting = cur_ >= 0 && pend_ == cur_ && ! hasInstance(cur_);
    const bool settled =
        cur_ < 0 || waiting || (pend_ == cur_ && ! shells_[static_cast<std::size_t>(cur_)].running() && disabled_);
    switch (kind_)
    {
    case SlotKind::Insert:
        idle_ = settled && ms_.state() == dsp::MuteSmoother::Open;
        break;
    case SlotKind::Master: // settled = the input passes, bypassed or not: only a bypass ramp keeps it busy
        idle_ = settled && byp_.state() != dsp::MuteSmoother::Ramp;
        break;
    case SlotKind::Send:
        // Muted input and nothing left to swap or to ring: Off after its swap, or disabled with the stop done.
        idle_ = ms_.state() == dsp::MuteSmoother::Closed && byp_.state() != dsp::MuteSmoother::Ramp &&
                (cur_ < 0 ? pend_ == -1 : waiting || (disabled_ && ! shells_[static_cast<std::size_t>(cur_)].running()));
        break;
    }
}

int FxProcessor::quietWindowFrames(int type, const EffectBase* instance) const noexcept
{
    const int fixed = static_cast<int>(fs_ * types_[static_cast<std::size_t>(type)]->quietWindowMs / 1000.0);
    const int own = instance != nullptr ? instance->quietWindowFrames() : -1;
    return own > fixed ? own : fixed;
}

bool FxProcessor::process(float* l, float* r, const ProcessContext& ctx) noexcept
{
    if (idle_)
        return kind_ != SlotKind::Send;
    // One loud sample rules out sleep. Keep the full stereo check for quiet onsets.
    const bool quietIn = sleepEnabled_ && kind_ != SlotKind::Master && std::abs(l[0]) <= kSleepInput &&
                         dsp::vec::peakAbs(l, base::kBlockFrames) <= kSleepInput &&
                         dsp::vec::peakAbs(r, base::kBlockFrames) <= kSleepInput && ! needsSilentInput(ctx);
    if (asleep_)
    {
        if (quietIn)
        {
            sleptFrames_ += base::kBlockFrames;
            return kind_ != SlotKind::Send; // the near-silent input passes (Insert), the bus is skipped (Send)
        }
        wake();
    }
    if (metered_)
    {
        const float a = dsp::vec::peakAbs(l, base::kBlockFrames), b = dsp::vec::peakAbs(r, base::kBlockFrames);
        inPeak_ = a > b ? a : b;
    }
    ProcessContext c = ctx;
    c.bpm = clampTempo(ctx.bpm);   // FX-049
    // Bypassed (or crossfading) the slot's output is the dry signal, so the effect's own output is measured here: a
    // bypassed slot sleeps only once its effect has gone quiet too, so un-bypassing it later sounds as it would have.
    bool wetQuiet = true;
    switch (kind_)
    {
    case SlotKind::Insert: // InsertProcessorFull.process_block
    {
        ms_.setMuted(bypass_);
        const bool crossfade = ms_.state() != dsp::MuteSmoother::Open;
        if (crossfade)
        {
            dsp::vec::copy(dryL_, l, base::kBlockFrames);
            dsp::vec::copy(dryR_, r, base::kBlockFrames);
        }
        if (tailFx_)
            ringSplit(l, r); // RING: the tail's share of the input
        if (cur_ >= 0 && ! shells_[static_cast<std::size_t>(cur_)].running())
            swap();
        run(l, r, c);
        if (crossfade)
        {
            wetQuiet = ! quietIn || quietBlock(l, r);
            ms_.crossfade(l, r, dryL_, dryR_, base::kBlockFrames);
        }
        if (tailFx_)
            ringTail(l, r, c); // after the bypass crossfade: BYPASS does not cut the tail
        break;
    }
    case SlotKind::Master: // MasterProcessor.process_block (+ the FX-046 bypass: the main bus dry)
    {
        byp_.setMuted(bypass_);
        const bool crossfade = byp_.state() != dsp::MuteSmoother::Open;
        if (crossfade)
        {
            dsp::vec::copy(dryL_, l, base::kBlockFrames);
            dsp::vec::copy(dryR_, r, base::kBlockFrames);
        }
        if (cur_ >= 0 && ! shells_[static_cast<std::size_t>(cur_)].running())
            swap();
        run(l, r, c);
        if (crossfade)
            byp_.crossfade(l, r, dryL_, dryR_, base::kBlockFrames);
        break;
    }
    case SlotKind::Send: // SendProcessor.process_block (+ the FX-046 bypass: the muted-input send bus to the return)
    {
        ms_.setMuted(pend_ == -1 || disabled_ || ! hasInstance(pend_)); // D7: no instance yet = Off
        ms_.process(l, r, base::kBlockFrames);
        byp_.setMuted(bypass_);
        const bool crossfade = byp_.state() != dsp::MuteSmoother::Open;
        if (crossfade)
        {
            dsp::vec::copy(dryL_, l, base::kBlockFrames);
            dsp::vec::copy(dryR_, r, base::kBlockFrames);
        }
        if (cur_ >= 0 && ! disabled_ && ! shells_[static_cast<std::size_t>(cur_)].running())
            swap();
        run(l, r, c);
        if (crossfade)
        {
            wetQuiet = ! quietIn || quietBlock(l, r);
            byp_.crossfade(l, r, dryL_, dryR_, base::kBlockFrames);
        }
        break;
    }
    }
    if (killPhase_ != 0)
    {
        kill_.process(l, r, base::kBlockFrames);
        killStep();
    }
    if (metered_)
    {
        const float a = dsp::vec::peakAbs(l, base::kBlockFrames), b = dsp::vec::peakAbs(r, base::kBlockFrames);
        outPeak_ = a > b ? a : b;
    }
    updateIdle();
    if (quietIn)
    {
        // An Insert may sleep bypassed (its ms_ Closed); a Send's ms_ is its input mute, which must be Open.
        const bool mixSteady = kind_ == SlotKind::Insert ? ms_.state() != dsp::MuteSmoother::Ramp
                                                         : ms_.state() == dsp::MuteSmoother::Open;
        const bool steady = ! idle_ && ! tailFx_ && killPhase_ == 0 && cur_ >= 0 && pend_ == cur_ && hasInstance(cur_) &&
                            mixSteady && byp_.state() != dsp::MuteSmoother::Ramp;
        const bool quietOut = wetQuiet && quietBlock(l, r);
        quietBlocks_ = steady && quietOut ? std::min(quietBlocks_ + 1, kQuietBlocksCap) : 0;
        if (quietBlocks_ >= kSleepBlocks)
        {
            const int window = quietWindowFrames(cur_, effects_[static_cast<std::size_t>(cur_)].get());
            // An infinite tail stays active even after INT32_MAX silent frames.
            asleep_ = window != EffectBase::kNeverQuiet &&
                      static_cast<std::int64_t>(quietBlocks_) * base::kBlockFrames >= window;
        }
    }
    else
        quietBlocks_ = 0;
    return true;
}

// ---- RING ----

bool FxProcessor::release(std::unique_ptr<EffectBase>& e) noexcept
{
    if (! e)
        return true;
    if (outCount_ >= kOutbox)
        return false;
    out_[static_cast<std::size_t>(outCount_++)] = e.release();
    return true;
}

void FxProcessor::requestSpare() noexcept
{
    if (spare_ && spareType_ != cur_ && release(spare_)) // left from a type change while the outbox was full
        spareType_ = -1;
    if (kind_ != SlotKind::Insert || spare_ || tailFx_ || cur_ < 0 || cur_ != pend_ || ! hasInstance(cur_))
        return;
    spareWant_.store(cur_, std::memory_order_relaxed);
}

EffectBase* FxProcessor::adoptSpare(int type, EffectBase* e) noexcept
{
    if (e == nullptr)
        return nullptr;
    if (kind_ != SlotKind::Insert || type != cur_ || type != pend_ || spare_ || tailFx_)
        return e; // the slot moved on (another type, or a tail rings): the caller frees it
    spare_.reset(e); // was null: nothing is destroyed here
    spareType_ = type;
    spareUsed_ = false;
    spareWant_.store(-1, std::memory_order_relaxed);
    return nullptr;
}

bool FxProcessor::ringOut() noexcept
{
    if (kind_ != SlotKind::Insert || ! spare_ || tailFx_ || disabled_ || cur_ < 0 || cur_ != pend_ ||
        spareType_ != cur_ || ! hasInstance(cur_))
        return false;
    auto& live = shells_[static_cast<std::size_t>(cur_)];
    if (! live.running())
        return false;
    tail_ = live; // the running instance with every value it has, its gate and its post stage
    tailFx_ = std::move(effects_[static_cast<std::size_t>(cur_)]);
    effects_[static_cast<std::size_t>(cur_)] = std::move(spare_);
    tailType_ = cur_;
    spareType_ = -1;
    // A former tail is cleared first: nothing of its last throw may come back.
    live.handOver(effects_[static_cast<std::size_t>(cur_)].get(), spareUsed_);
    ringIn_ = 0.0f;
    tailGain_ = 1.0f;
    tailKill_ = false;
    tailQuiet_ = tailAge_ = 0;
    idle_ = false;
    wake();
    return true;
}

void FxProcessor::killTail() noexcept
{
    if (tailFx_)
        tailKill_ = true;
}

void FxProcessor::dropRing() noexcept
{
    spareWant_.store(-1, std::memory_order_relaxed);
    if (release(spare_))
        spareType_ = -1;
    killTail(); // endTail() lets it go: its type is no longer the slot's
}

void FxProcessor::ringSplit(float* l, float* r) noexcept
{
    float f = ringIn_;
    if (f >= 1.0f)
    {
        std::fill_n(tailL_, base::kBlockFrames, 0.0f);
        std::fill_n(tailR_, base::kBlockFrames, 0.0f);
        return;
    }
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        f = std::min(1.0f, f + ringStep_);
        tailL_[i] = l[i] * (1.0f - f);
        tailR_[i] = r[i] * (1.0f - f);
        l[i] *= f;
        r[i] *= f;
    }
    ringIn_ = f;
}

void FxProcessor::ringTail(float* l, float* r, const ProcessContext& ctx) noexcept
{
    if (tailKill_ && tailGain_ <= 0.0f)
    {
        endTail(); // faded out earlier and still waiting for room in the outbox
        return;
    }
    ProcessContext c = ctx;
    c.triggerMask = 0; // the tail plays on: no LFO restarts
    c.triggerOffset.fill(-1);
    tail_.process(tailL_, tailR_, c);
    tailAge_ += base::kBlockFrames;
    if (tailAge_ >= ringMaxFrames_)
        tailKill_ = true;
    float g = tailGain_;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        if (tailKill_)
            g = std::max(0.0f, g - ringStep_);
        l[i] += tailL_[i] * g;
        r[i] += tailR_[i] * g;
    }
    tailGain_ = g;
    const float peak = std::max(dsp::vec::peakAbs(tailL_, base::kBlockFrames), dsp::vec::peakAbs(tailR_, base::kBlockFrames));
    tailQuiet_ = ringIn_ >= 1.0f && peak < kRingSilent ? tailQuiet_ + base::kBlockFrames : 0;
    if (tailQuiet_ >= std::max(ringQuietFrames_, quietWindowFrames(tailType_, tailFx_.get())) || (tailKill_ && g <= 0.0f))
        endTail();
}

void FxProcessor::endTail() noexcept
{
    if (tailType_ == cur_ && tailType_ == pend_ && ! spare_)
    {
        spare_ = std::move(tailFx_); // rung out: the spare for the next throw
        spareType_ = tailType_;
        spareUsed_ = true;
    }
    else if (! release(tailFx_))
    {
        tailGain_ = 0.0f; // the outbox is full: silent until it has room
        tailKill_ = true;
        return;
    }
    tailType_ = -1;
}
} // namespace fx
