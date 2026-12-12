// The MIDI FX stage (ported from tristantinus's SP-16 APP, its own code): see MidiFxStage.h.
#include "engine/notes/mfx/MidiFxStage.h"

#include "engine/ExchangeBits.h"
#include "engine/mod/Ribbon.h"
#include "engine/notes/mfx/effects/Shift.h"

#include <utility>

namespace engine::notes::mfx
{
namespace
{
constexpr std::size_t ti(int t) noexcept { return static_cast<std::size_t>(t & (base::kTracks - 1)); }
} // namespace

MidiFxStage::MidiFxStage() noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
        for (int s = 0; s < kSlots; ++s)
        {
            auto& sl = chains_[ti(t)].slot[s];
            sl.seed = 0x9E3779B9u * static_cast<std::uint32_t>(t * kSlots + s + 1) | 1u;
            sl.rng.s = sl.seed;
        }
}

void MidiFxStage::setTrack(int scene, int track, const TrackImage& im) noexcept
{
    settings_[static_cast<std::size_t>(scene & (base::kScenes - 1))][ti(track)] = im;
    dirty_ = true;
}

const TrackImage& MidiFxStage::trackSettings(int scene, int track) const noexcept
{
    return settings_[static_cast<std::size_t>(scene & (base::kScenes - 1))][ti(track)];
}

void MidiFxStage::setKey(int root, bool minor) noexcept
{
    keyRoot_ = root >= 0 && root < 12 ? root : -1;
    keyMinor_ = minor;
}

void MidiFxStage::load(int scene, std::uint16_t noteTracks) noexcept
{
    loadedScene_ = scene;
    loadedTracks_ = noteTracks;
    dirty_ = false;
    active_ = 0;
    const auto& sc = settings_[static_cast<std::size_t>(scene & (base::kScenes - 1))];
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& ch = chains_[ti(t)];
        const bool takesNotes = ((noteTracks >> t) & 1u) != 0;
        for (int s = 0; s < kSlots; ++s)
        {
            const auto& im = sc[ti(t)][static_cast<std::size_t>(s)];
            auto& sl = ch.slot[s];
            const Kernel* k = takesNotes && ! im.bypass ? kernel(static_cast<fxp::Type>(im.type)) : nullptr;
            if (k != sl.kernel)
                sl.setKernel(k);
            for (int v = 0; v < kValues; ++v)
                sl.values[v] = im.values[static_cast<std::size_t>(v)];
        }
        if (ch.any())
            active_ = static_cast<std::uint16_t>(active_ | 1u << t);
    }
}

std::uint16_t MidiFxStage::beginBlock(const StageClock& c, int scene, std::uint16_t noteTracks) noexcept
{
    const bool started = c.started || (c.playing && ! wasPlaying_);
    const double sps = 0.25 * 60.0 / (c.bpm > 0.0 ? c.bpm : 120.0) * c.sampleRate;
    if (c.playing)
        pos_ = c.ppq * 4.0; // the transport's monotonic position: a locate or a sync jump moves the grids with it
    const bool stopped = c.stopped || (wasPlaying_ && ! c.playing);
    wasPlaying_ = c.playing;
    ctx_.n = c.frames;
    ctx_.sampleRate = c.sampleRate;
    ctx_.sps = sps > 1.0 ? sps : 1.0;
    ctx_.pos = pos_;
    ctx_.pass = c.playing && c.passSteps >= 0.0 ? c.passSteps : pos_;
    ctx_.t0 = t0_;
    ctx_.playing = c.playing;
    ctx_.started = started;
    ctx_.keyRoot = keyRoot_;
    ctx_.keyMinor = keyMinor_;
    ctx_.nextId = &nextId_;
    for (auto& ch : chains_)
        for (auto& sl : ch.slot)
        {
            sl.queue.elapse(prevN_, prevSteps_);
            if (started)
                sl.rng.s = sl.seed; // repeatable from every PLAY
            if (stopped)
            {
                sl.queue.clear();
                if (sl.kernel != nullptr && sl.kernel->stop != nullptr)
                    sl.kernel->stop(sl.state);
            }
        }
    nIn_ = 0;
    nMerged_ = 0;
    if (dirty_ || scene != loadedScene_ || noteTracks != loadedTracks_)
        load(scene, noteTracks);
    run_ = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (((noteTracks >> t) & 1u) != 0 && (((active_ >> t) & 1u) != 0 || chains_[ti(t)].pending()))
            run_ = static_cast<std::uint16_t>(run_ | 1u << t);
    return run_;
}

void MidiFxStage::input(const Ev& e) noexcept
{
    if (nIn_ < kMergedMax)
        in_[static_cast<std::size_t>(nIn_++)] = e;
    else
        ++drops_;
}

void MidiFxStage::run(const mod::Ribbon* ribbon) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (! routes(t))
            continue;
        int m = 0;
        for (int i = 0; i < nIn_; ++i)
            if (in_[static_cast<std::size_t>(i)].track == t && m < kBlockMax)
                bufA_[static_cast<std::size_t>(m++)] = in_[static_cast<std::size_t>(i)];
        sortEvents(bufA_.data(), m);
        const Ev* cur = bufA_.data();
        int nc = m;
        Ev* bufs[2] = {bufB_.data(), bufC_.data()};
        int which = 0;
        for (auto& sl : chains_[ti(t)].slot)
        {
            Emit em(bufs[which], kBlockMax, sl.queue, ctx_);
            int w = 0; // the slot's due queue entries first
            for (int i = 0; i < sl.queue.n; ++i)
            {
                const auto& q = sl.queue.q[i];
                const double x = q.synced ? q.wait * ctx_.sps : q.wait;
                if (x < ctx_.n - 1e-9)
                    em.put(q.e, x <= 0.0 ? 0 : static_cast<int>(x + 1e-6 < ctx_.n ? x + 1e-6 : ctx_.n - 1));
                else
                    sl.queue.q[w++] = q;
            }
            sl.queue.n = w;
            if (sl.kernel != nullptr && sl.kernel->process != nullptr)
            {
                const int* values = sl.values;
                fxp::Values modulated;
                if (ribbon && (ribbon->targetTracks() & (1u << t)))
                {
                    std::copy_n(sl.values, kValues, modulated.begin());
                    const int slot = static_cast<int>(&sl - &chains_[ti(t)].slot[0]);
                    if (ribbon->mapFx(t, slot, sl.kernel->type, modulated))
                        values = modulated.data();
                }
                sl.kernel->process(sl.state, values, ctx_, sl.rng, cur, nc, em);
            }
            else
                for (int i = 0; i < nc; ++i)
                    em.now(cur[i]);
            sortEvents(em.events(), em.count());
            int kept = 0; // a held note's release that overtook its own waiting start ends it there (Queue::adoptRelease)
            for (int i = 0; i < em.count(); ++i)
            {
                const Ev& e = em.events()[i];
                if (e.kind == Off && sl.queue.adoptRelease(e.id, ctx_.t0 + e.off))
                    continue;
                em.events()[kept++] = e;
            }
            em.keep(kept);
            drops_ += static_cast<std::uint64_t>(em.drops + sl.queue.drops);
            sl.queue.drops = 0;
            cur = em.events();
            nc = em.count();
            which ^= 1;
        }
        for (int i = 0; i < nc && nMerged_ < kMergedMax; ++i)
        {
            merged_[static_cast<std::size_t>(nMerged_)] = cur[i];
            merged_[static_cast<std::size_t>(nMerged_++)].track = static_cast<std::uint8_t>(t);
        }
    }
    sortEvents(merged_.data(), nMerged_);
}

void MidiFxStage::endBlock() noexcept
{
    prevN_ = ctx_.n;
    prevSteps_ = ctx_.n / ctx_.sps;
    pos_ += prevSteps_;
    t0_ += ctx_.n;
}

void MidiFxStage::flushTrack(int track) noexcept
{
    for (auto& sl : chains_[ti(track)].slot)
    {
        sl.queue.clear();
        sl.setKernel(sl.kernel);
    }
}

void MidiFxStage::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    auto& sc = settings_[static_cast<std::size_t>(scene & (base::kScenes - 1))];
    std::swap(sc[ti(a)], sc[ti(b)]);
    dirty_ = true;
    if (! live)
        return;
    auto& ca = chains_[ti(a)];
    auto& cb = chains_[ti(b)];
    std::swap(ca, cb);
    for (int s = 0; s < kSlots; ++s)
        std::swap(ca.slot[s].seed, cb.slot[s].seed);
    active_ = exchangeBits(active_, a, b);
    run_ = exchangeBits(run_, a, b);
}

double MidiFxStage::earlySteps(int track) const noexcept
{
    if (! routes(track))
        return 0.0;
    double s = 0.0;
    for (const auto& sl : chains_[ti(track)].slot)
        if (sl.kernel != nullptr && sl.kernel->type == fxp::Type::Shift)
            s += shiftfx::earlySteps(sl.values, ctx_.sps, ctx_.sampleRate);
    return s < -1.0 ? -1.0 : s;
}
} // namespace engine::notes::mfx
