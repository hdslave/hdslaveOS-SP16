#include "engine/bridge/EngineBridge.h"

#include "base/rt/CaptureHub.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/ParamApply.h"
#include "engine/bridge/TrackExchange.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/seq/PatternData.h"
#include "engine/voice/wave/WaveTable.h"
#include "engine/scene/SceneImage.h"

namespace engine::bridge
{
namespace
{
template <class... F> struct Overload : F...
{
    using F::operator()...;
};
template <class... F> Overload(F...) -> Overload<F...>;

void drainThunk(void* user, Engine& e) noexcept { static_cast<EngineBridge*>(user)->drain(e); }

bool validScene(int s) noexcept { return s >= 0 && s < kScenes; }

void destroyEffect(const void* p) noexcept
{
    delete static_cast<const ::fx::EffectBase*>(p); // rt-ok: message thread (collect)
}

void destroyMotionSet(const void* p) noexcept
{
    mod::destroyMotion(static_cast<const mod::MotionSet*>(p));
}
} // namespace

void destroyTrackExchange(const void* object) noexcept // rt-ok: message thread (collect, or a failed post)
{
    const auto* x = static_cast<const TrackExchange*>(object);
    if (x == nullptr)
        return;
    if (! x->installed)
        for (int p = 0; p < base::kPatterns; ++p)
        {
            seq::destroyPattern(x->patterns[static_cast<std::size_t>(p)]);
            mod::destroyMotion(x->motion[static_cast<std::size_t>(p)]);
        }
    delete x; // rt-ok: message thread
}

EngineBridge::EngineBridge(Engine& engine) noexcept : engine_(engine)
{
    engine_.setDrainHook(&drainThunk, this);
}

EngineBridge::~EngineBridge() // rt-ok: message thread (the engine is stopped)
{
    engine_.setDrainHook(nullptr, nullptr);
    if (hasPending_)
        freeMsg(pending_);
    // The audio thread was this queue's consumer; it is stopped, so the message thread drains what it left.
    msgs_.releaseOwnership();
    EngineMsg m;
    while (msgs_.pop(m))
        freeMsg(m);
    auto drop = [](Held& h) noexcept {
        if (h.object != nullptr && h.destroy != nullptr)
            h.destroy(h.object);
        h = {};
    };
    // The engine's stages still point at what we hold: clear them first.
    for (int s = 0; s < kScenes; ++s)
        for (int p = 0; p < base::kPatterns; ++p)
        {
            engine_.sequencer().install(s, p, nullptr);
            engine_.motion().install(s, p, nullptr);
            drop(patterns_[static_cast<std::size_t>(s)][static_cast<std::size_t>(p)]);
            drop(motion_[static_cast<std::size_t>(s)][static_cast<std::size_t>(p)]);
        }
    for (int s = 0; s < kScenes; ++s)
        for (int t = 0; t < kTracks; ++t)
        {
            engine_.setSliceMap(s, t, nullptr);
            engine_.setInstrument(s, t, nullptr);
            engine_.setWaveTable(s, t, nullptr);
            drop(slices_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
            drop(instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
            drop(waves_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)]);
        }
    engine_.clearFxPlugins();
    for (auto& scene : fxPlugins_)
        for (auto& h : scene)
            drop(h);
    engine_.sampling().install(nullptr);
    engine_.setChainPlan(nullptr);
    engine_.setArrangementPlan(nullptr);
    drop(hub_);
    drop(chain_);
    drop(arrangement_);
    retired_.collect(UINT64_MAX, 0);
}

bool EngineBridge::post(const EngineMsg& m) noexcept
{
    if ((! postingProjectPrograms_ || msgs_.sizeApprox() < msgs_.capacity() - 1) && msgs_.push(m))
        return true;
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool EngineBridge::beginProjectPrograms() noexcept
{
    if (msgs_.sizeApprox() >= msgs_.capacity() - 1)
        return false;
    postingProjectPrograms_ = control(ControlId::MidiProjectPrograms, 0, true);
    return postingProjectPrograms_;
}

bool EngineBridge::finishProjectPrograms(int scene, int pattern, bool perPattern) noexcept
{
    postingProjectPrograms_ = false;
    return control(ControlId::MidiProjectPrograms, perPattern ? 1.0f : 0.0f, false, scene, pattern);
}

bool EngineBridge::installRaw(InstallKind kind, int scene, int index, const void* object,
                              void (*destroy)(const void*) noexcept) noexcept
{
    return postInstall({kind, static_cast<std::uint8_t>(scene), static_cast<std::uint8_t>(index), object, destroy});
}

bool EngineBridge::postInstall(const InstallMsg& m) noexcept
{
    if (post(m))
        return true;
    freeMsg(m);
    return false;
}

bool EngineBridge::installSample(int scene, int track, const dsp::SampleBuffer* buffer, bool keepVoice,
                                 float sampleBpm) noexcept
{
    if (buffer != nullptr)
        dsp::retain(buffer);
    return postInstall({keepVoice ? InstallKind::LiveSample : InstallKind::Sample, static_cast<std::uint8_t>(scene),
                        static_cast<std::uint8_t>(track), buffer, nullptr, buffer ? sampleBpm : 0.0f});
}

bool EngineBridge::installTrackExchange(std::unique_ptr<TrackExchange> exchange) noexcept
{
    if (! exchange)
        return false;
    const int scene = exchange->scene;
    return installRaw(InstallKind::TrackExchange, scene, 0, exchange.release(), &destroyTrackExchange);
}

bool EngineBridge::installPreview(const dsp::SampleBuffer* buffer) noexcept
{
    if (buffer != nullptr)
        dsp::retain(buffer);
    return installRaw(InstallKind::Preview, 0, 0, buffer, nullptr);
}

std::size_t EngineBridge::collect() // rt-ok: message thread
{
    serviceFx();
    return retired_.collect(block_.load(std::memory_order_acquire));
}

bool EngineBridge::sendFx(int slot, int type) // rt-ok: message thread (allocates and prepares the instance)
{
    auto e = engine_.fx().slot(slot).makeInstance(type);
    if (! e)
        return false;
    const auto i = static_cast<std::size_t>(slot);
    const auto block = block_.load(std::memory_order_acquire);
    const bool posted = install(InstallKind::FxInstance, slot, type, std::move(e));
    if (posted)
        ++fxPosted_[i];
    fxSent_[i] = {type, block, posted ? fxPosted_[i] : kFxNeverHandled};
    return posted;
}

bool EngineBridge::prefetchFx(int slot, int type) // rt-ok: message thread
{
    if (slot < 0 || slot >= fxbank::kFxSlots || type < 0 || type >= 64)
        return false;
    const auto& p = engine_.fx().slot(slot);
    const auto& sent = fxSent_[static_cast<std::size_t>(slot)];
    // The counter before the mask: an instance counted as handled was adopted before the count moved, so the mask
    // read after it already shows it (read the other way round, an adoption between the two reads looked like
    // "handled and gone" and a second instance was sent).
    const bool handled = fxHandled_[static_cast<std::size_t>(slot)].load(std::memory_order_acquire) >= sent.seq;
    if (p.instances() != ::fx::Instances::OnDemand || type >= p.typeCount() || ((p.presentMask() >> type) & 1u) != 0)
        return false;
    if (sent.type == type && ! handled && block_.load(std::memory_order_acquire) < sent.block + kFxResendBlocks)
        return false;
    return sendFx(slot, type);
}

int EngineBridge::prefetchFxScene(const fxbank::FxSlotState& scene) // rt-ok: message thread
{
    int sent = 0;
    for (int s = 0; s < fxbank::kFxSlots; ++s)
    {
        const int t = scene.slot[static_cast<std::size_t>(s)].type;
        if (t >= 0)
            sent += prefetchFx(s, t) ? 1 : 0;
    }
    return sent;
}

bool EngineBridge::sendSpare(int slot, int type) // rt-ok: message thread (allocates and prepares the instance)
{
    auto& sent = spareSent_[static_cast<std::size_t>(slot)];
    const std::uint64_t now = block_.load(std::memory_order_acquire);
    if (sent.type == type && now < sent.block + kSpareResendBlocks)
        return false; // one is on its way
    auto e = engine_.fx().slot(slot).makeInstance(type);
    if (! e)
        return false;
    sent = {type, now};
    return install(InstallKind::FxSpare, slot, type, std::move(e));
}

int EngineBridge::serviceFx() // rt-ok: message thread
{
    int posted = 0;
    for (int s = 0; s < fxbank::kInsertSlots; ++s) // RING spares, whatever the instance policy
        if (const int type = engine_.fx().slot(s).spareWanted(); type >= 0)
            posted += sendSpare(s, type) ? 1 : 0;
    for (int s = 0; s < fxbank::kFxSlots; ++s)
    {
        const auto& p = engine_.fx().slot(s);
        if (p.instances() != ::fx::Instances::OnDemand)
            return posted; // one policy for the whole bank
        const int want = p.missing();
        if (want < 0)
            continue;
        posted += prefetchFx(s, want) ? 1 : 0;
    }
    return posted;
}

bool EngineBridge::postNote(const notes::LiveNote& n) noexcept
{
    if (notes_.push(n))
        return true;
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

void EngineBridge::freeMsg(const EngineMsg& m) noexcept
{
    if (const auto* i = std::get_if<InstallMsg>(&m))
    {
        if (i->kind == InstallKind::Sample || i->kind == InstallKind::LiveSample || i->kind == InstallKind::Preview)
        {
            if (i->object != nullptr)
                dsp::release(static_cast<const dsp::SampleBuffer*>(i->object));
        }
        else if (i->object != nullptr && i->destroy != nullptr)
            i->destroy(i->object);
    }
}

// ---- audio thread ----

void EngineBridge::drain(Engine& e) noexcept
{
    block_.store(e.blocks(), std::memory_order_release);

    // D7: the FX instances the slots released last block, to be freed by collect().
    while (retired_.canRetire())
    {
        auto* old = e.fx().takeReleased();
        if (old == nullptr)
            break;
        retired_.retire(old, &destroyEffect, block_.load(std::memory_order_relaxed));
    }

    // Live notes first (latency): the router takes what fits its live share; the rest waits for the next block.
    if (hasPendingNote_)
    {
        pendingNote_.recordFrames = e.heardOffset(pendingNote_.timeNs);
        if (! e.router().pushLive(pendingNote_))
            deferred_.fetch_add(1, std::memory_order_relaxed);
        else
            hasPendingNote_ = false;
    }
    if (! hasPendingNote_)
    {
        notes::LiveNote n;
        while (notes_.pop(n))
        {
            n.recordFrames = e.heardOffset(n.timeNs);
            if (! e.router().pushLive(n))
            {
                pendingNote_ = n;
                hasPendingNote_ = true;
                deferred_.fetch_add(1, std::memory_order_relaxed);
                break;
            }
        }
    }

    int budget = kMaxPerBlock;
    if (hasPending_)
    {
        if (! apply(e, pending_))
        {
            deferred_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        hasPending_ = false;
        --budget;
    }
    EngineMsg m;
    while (budget > 0 && msgs_.pop(m))
    {
        if (! apply(e, m))
        {
            pending_ = m;
            hasPending_ = true;
            deferred_.fetch_add(1, std::memory_order_relaxed);
            break;
        }
        --budget;
    }
    if (counting_)
        countTaken(kMaxPerBlock - budget);
    else if (budget > 0 && ! hasPending_)
    {
        counting_ = true; // the queue is empty: what was sent before the engine's first blocks is applied
        countedFrom_.store(static_cast<std::int64_t>(block_.load(std::memory_order_relaxed)) + 1,
                           std::memory_order_relaxed);
    }
}

void EngineBridge::countTaken(int taken) noexcept
{
    const auto n = static_cast<std::uint32_t>(taken);
    if (n != 0 && n >= mostInOneBlock_.load(std::memory_order_relaxed)) // the last block with the most
    {
        mostInOneBlock_.store(n, std::memory_order_relaxed);
        mostAtBlock_.store(block_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    if (taken == kMaxPerBlock)
        blocksAtLimit_.fetch_add(1, std::memory_order_relaxed);
}

bool EngineBridge::apply(Engine& e, const EngineMsg& m) noexcept
{
    applied_.fetch_add(1, std::memory_order_relaxed);
    return std::visit(
        Overload {
            [&](const ParamMsg& p) noexcept {
                if (! applyParam(e, p.id, p.scope, p.value))
                    ignored_.fetch_add(1, std::memory_order_relaxed);
                return true;
            },
            [&](const LfoDestMsg& p) noexcept {
                applyLfoDestination(e, p.scope, p.dest);
                return true;
            },
            [&](const TransportCmd& c) noexcept {
                // Following a MIDI clock with IN START/STOP: only the clock's Start / Continue start the transport (the
                // domain shows PLAY armed, plan §9.3); STOP still stops it.
                if (e.midi().clockStarts() && (c.kind == TransportCmd::Play || c.kind == TransportCmd::Continue))
                {
                    ignored_.fetch_add(1, std::memory_order_relaxed);
                    return true;
                }
                if (e.ribbon().arpArmed() && (c.kind == TransportCmd::Stop || c.kind == TransportCmd::Pause ||
                                              c.kind == TransportCmd::HardStop || c.kind == TransportCmd::Locate))
                    e.ribbon().cancelPerformance();
                e.transport().command(c);
                return true;
            },
            [&](const SwitchMsg& s) noexcept {
                applySwitch(e, s);
                return true;
            },
            [&](const FxMsg& f) noexcept {
                applyFx(e, f);
                return true;
            },
            [&](const ControlMsg& c) noexcept {
                applyControl(e, c);
                return true;
            },
            [&](const MuteArmMsg& a) noexcept {
                e.switcher().setMuteArm(a.changed, a.mute, a.unmute, a.toPattern);
                return true;
            },
            [&](const InstallMsg& i) noexcept { return applyInstall(e, i); },
        },
        m);
}

bool EngineBridge::swapHeld(Held& slot, const InstallMsg& m) noexcept
{
    if (slot.object != nullptr && ! retired_.canRetire())
        return false;
    if (slot.object != nullptr)
        retired_.retire(slot.object, slot.destroy, block_.load(std::memory_order_relaxed));
    slot = {m.object, m.destroy};
    return true;
}

bool EngineBridge::applyInstall(Engine& e, const InstallMsg& m) noexcept
{
    const int s = m.scene;
    const int i = m.index;
    switch (m.kind)
    {
        case InstallKind::Scene:
        {
            if (! retired_.canRetire())
                return false;
            if (m.object != nullptr)
                e.installScene(*static_cast<const scene::SceneImage*>(m.object));
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed)); // copied: done with it
            return true;
        }
        case InstallKind::RibbonBank:
            if (! retired_.canRetire())
                return false;
            if (m.object != nullptr)
                e.ribbon().setBank(s, *static_cast<const mod::RibbonBank*>(m.object));
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        case InstallKind::FxSettings:
        {
            if (! retired_.canRetire())
                return false;
            if (m.object != nullptr && validScene(s) && i >= 0 && i < fxbank::kFxSlots)
                e.setFxSettings(s, i, *static_cast<const fxbank::FxSlotSettings*>(m.object));
            retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        }
        case InstallKind::Pattern:
        case InstallKind::Motion:
        {
            if (! validScene(s) || i < 0 || i >= base::kPatterns)
            {
                retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
                return true;
            }
            const bool pattern = m.kind == InstallKind::Pattern;
            auto& slot = (pattern ? patterns_ : motion_)[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)];
            if (! swapHeld(slot, m))
                return false;
            if (pattern)
                e.sequencer().install(s, i, static_cast<const seq::PatternData*>(m.object));
            else
                e.motion().install(s, i, static_cast<const mod::MotionSet*>(m.object));
            return true;
        }
        case InstallKind::Sample:
        case InstallKind::LiveSample:
            if (! validScene(s) || i < 0 || i >= kTracks)
            {
                if (m.object != nullptr)
                    dsp::release(static_cast<const dsp::SampleBuffer*>(m.object));
                return true;
            }
            e.stretchBank().setSampleTempo(s, i, m.sampleBpm);
            e.setSample(s, i, static_cast<const dsp::SampleBuffer*>(m.object), m.kind == InstallKind::LiveSample);
            return true;
        case InstallKind::Preview:
        {
            const auto* buf = static_cast<const dsp::SampleBuffer*>(m.object);
            e.preview().install(buf); // the voice's head takes its own reference
            if (buf != nullptr)
                dsp::release(buf); // the poster's (RT-safe: the pool frees at refs 0 off the audio thread)
            return true;
        }
        case InstallKind::SliceMap:
        {
            if (! validScene(s) || i < 0 || i >= kTracks)
            {
                retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
                return true;
            }
            if (! swapHeld(slices_[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)], m))
                return false;
            e.setSliceMap(s, i, static_cast<const voice::SliceMap*>(m.object));
            return true;
        }
        case InstallKind::WaveTable:
        {
            if (! validScene(s) || i < 0 || i >= kTracks)
            {
                retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
                return true;
            }
            if (! swapHeld(waves_[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)], m))
                return false;
            const auto* ref = static_cast<const voice::wave::WaveTableRef*>(m.object);
            e.setWaveTable(s, i, ref != nullptr ? ref->table.get() : nullptr);
            return true;
        }
        case InstallKind::Instrument:
        {
            if (! validScene(s) || i < 0 || i >= kTracks)
            {
                retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
                return true;
            }
            if (! swapHeld(instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)], m))
                return false;
            e.setInstrument(s, i, const_cast<sources::InstrumentSource*>( // lint-ok: the track renders it
                                      static_cast<const sources::InstrumentSource*>(m.object)));
            return true;
        }
        case InstallKind::FxPlugin:
        {
            if (! validScene(s) || i < 0 || i >= fxbank::kFxSlots)
            {
                retired_.retire(m.object, m.destroy, block_.load(std::memory_order_relaxed));
                return true;
            }
            if (! swapHeld(fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(i)], m))
                return false;
            e.setFxPlugin(s, i,
                          const_cast<fxbank::FxPlugin*>( // lint-ok: the slot runs it
                              static_cast<const fxbank::FxPlugin*>(m.object)));
            return true;
        }
        case InstallKind::CaptureHub:
            if (! swapHeld(hub_, m))
                return false;
            // The hub is shared with the services (refcounted); the stage writes its ring.
            e.sampling().install(const_cast<base::capture::CaptureHub*>( // lint-ok: the stage writes the shared ring
                static_cast<const base::capture::CaptureHub*>(m.object)));
            return true;
        case InstallKind::Chain:
            if (! swapHeld(chain_, m))
                return false;
            // Song mode refuses a new chain as it refuses pattern requests (applySwitch): no chain, not one that
            // waits for song mode to end.
            e.setChainPlan(e.arranger().engaged() ? nullptr : static_cast<const seq::ChainPlan*>(m.object));
            return true;
        case InstallKind::Arrangement:
            if (! swapHeld(arrangement_, m))
                return false;
            e.setArrangementPlan(static_cast<const seq::ArrangementPlan*>(m.object));
            return true;
        case InstallKind::TrackExchange:
            return applyTrackExchange(e, m);
        case InstallKind::FxInstance:
        {
            if (! retired_.canRetire())
                return false;
            auto* inst = const_cast<::fx::EffectBase*>( // lint-ok: the slot runs the instance it adopts
                static_cast<const ::fx::EffectBase*>(m.object));
            if (auto* rejected = e.fx().adopt(s, i, inst))
                retired_.retire(rejected, m.destroy, block_.load(std::memory_order_relaxed));
            if (s >= 0 && s < fxbank::kFxSlots)
                fxHandled_[static_cast<std::size_t>(s)].fetch_add(1, std::memory_order_release);
            return true;
        }
        case InstallKind::FxSpare:
        {
            if (! retired_.canRetire())
                return false;
            auto* inst = const_cast<::fx::EffectBase*>( // lint-ok: the slot runs the instance it adopts
                static_cast<const ::fx::EffectBase*>(m.object));
            if (auto* rejected = e.fx().adoptSpare(s, i, inst))
                retired_.retire(rejected, m.destroy, block_.load(std::memory_order_relaxed));
            return true;
        }
    }
    return true;
}

bool EngineBridge::applyTrackExchange(Engine& e, const InstallMsg& m) noexcept
{
    const auto* x = static_cast<const TrackExchange*>(m.object);
    const std::uint64_t block = block_.load(std::memory_order_relaxed);
    if (x == nullptr || ! validScene(x->scene) || x->a >= kTracks || x->b >= kTracks || x->image.scene != x->scene)
    {
        retired_.retire(m.object, m.destroy, block);
        return true;
    }
    // Room for every pattern and motion set it replaces and for the bundle itself, before anything changes: the whole
    // exchange happens in one block or waits for the next.
    if (! retired_.canRetire(2 * base::kPatterns + 1))
        return false;
    const auto s = static_cast<std::size_t>(x->scene);
    const auto a = static_cast<std::size_t>(x->a), b = static_cast<std::size_t>(x->b);
    // What the engine keeps per track (samples, slice maps, instruments; the current scene's live state) changes
    // lanes first, so the image below finds every track where it now is.
    e.exchangeTracks(x->scene, x->a, x->b);
    std::swap(slices_[s][a], slices_[s][b]);
    std::swap(instruments_[s][a], instruments_[s][b]);
    std::swap(waves_[s][a], waves_[s][b]);
    for (int u = 0; u < fxbank::kInsertUnits; ++u) // the PLUGIN inserts' hosted effects, as the engine's table
        std::swap(fxPlugins_[s][static_cast<std::size_t>(fxbank::insertSlot(x->a, u))],
                  fxPlugins_[s][static_cast<std::size_t>(fxbank::insertSlot(x->b, u))]);
    for (int p = 0; p < base::kPatterns; ++p)
    {
        const auto i = static_cast<std::size_t>(p);
        swapHeld(patterns_[s][i], InstallMsg {InstallKind::Pattern, x->scene, static_cast<std::uint8_t>(p),
                                              x->patterns[i], &seq::destroyPattern});
        e.sequencer().install(x->scene, p, x->patterns[i]);
        swapHeld(motion_[s][i], InstallMsg {InstallKind::Motion, x->scene, static_cast<std::uint8_t>(p), x->motion[i],
                                            &destroyMotionSet});
        e.motion().install(x->scene, p, x->motion[i]);
    }
    x->installed = true;
    e.installScene(x->image);
    retired_.retire(m.object, m.destroy, block); // the image was copied: the bundle is done
    return true;
}

void EngineBridge::applySwitch(Engine& e, const SwitchMsg& m) noexcept
{
    auto& sw = e.switcher();
    switch (m.op)
    {
        case SwitchOp::Request:
            if (! e.arranger().engaged())
                sw.request(m.scene, m.pattern, m.flag);
            break;
        case SwitchOp::RequestAtPassEnd:
            if (! e.arranger().engaged())
                sw.requestAtPassEnd(m.scene, m.pattern);
            break;
        case SwitchOp::Cancel: sw.cancel(); break;
        case SwitchOp::Queue:
            if (! e.arranger().refusesSwitch(m.value))
                sw.applyQueue(m.value);
            break;
        case SwitchOp::Switchable: sw.setSwitchable(m.flag); break;
        case SwitchOp::Unit: sw.setUnit(static_cast<seq::SwitchUnit>(m.value)); break;
        case SwitchOp::Continue: sw.setContinue(m.flag); break;
        case SwitchOp::FollowSceneBpm: sw.setFollowSceneBpm(m.flag); break;
        case SwitchOp::SongMode: e.arranger().setSongMode(m.flag); break;
        case SwitchOp::ArrangerStart:
        {
            auto& arranger = e.arranger();
            auto& transport = e.transport();
            if (m.flag && ! arranger.engaged())
                break;
            const double bpm = arranger.startFrom(static_cast<int>(m.value), transport.playing());
            if (m.flag && ! transport.playing() && ! transport.preCount() && ! e.midi().clockStarts())
            {
                if (bpm > 0.0)
                    transport.setArrangementTempo(bpm);
                transport.command({TransportCmd::Play, 0.0});
            }
            break;
        }
        case SwitchOp::ChainNext:
            if (! e.arranger().engaged())
                e.chain().setNext(m.scene, m.pattern);
            break;
    }
}

void EngineBridge::applyFx(Engine& e, const FxMsg& m) noexcept
{
    switch (m.op)
    {
        case FxOp::Type: e.setFxType(m.scene, m.slot, m.type); break;
        case FxOp::Bypass: e.setFxBypass(m.scene, m.slot, m.value >= 0.5f); break;
        case FxOp::Knob: e.setFxKnob(m.scene, m.slot, m.type, m.index, m.value); break;
        case FxOp::Option: e.setFxOption(m.scene, m.slot, m.type, m.index, static_cast<int>(m.value)); break;
    }
}

void EngineBridge::applyControl(Engine& e, const ControlMsg& m) noexcept
{
    const int v = static_cast<int>(m.value);
    auto& smp = e.sampling();
    switch (m.id)
    {
        case ControlId::PadMode: e.router().setPadMode(static_cast<notes::PadMode>(v), m.flag); break;
        case ControlId::SelectedTrack: e.router().setSelected(m.a); break;
        case ControlId::Shift:
            e.router().setShift(m.flag);
            break;
        case ControlId::Erase: e.sequencer().setErase(m.a, m.flag); break;
        case ControlId::RecordArm: e.sequencer().setRecordArmed(m.flag); break;
        case ControlId::Metronome: e.transport().setMetronome(m.flag); break;
        case ControlId::MetronomeVolume: e.transport().setMetronomeVolume(v); break;
        case ControlId::Nudge: e.transport().setNudge(v); break;
        case ControlId::NudgeAmount: e.transport().setNudgeAmount(m.value); break;
        case ControlId::LfoSyncTable: e.lfos().setSyncTable(static_cast<model::lfo::SyncTable>(v)); break;
        case ControlId::OutputTrim: e.outputs().setOutputTrim(m.value); break;
        case ControlId::MasterLimiter: e.mixer().setGlobal(mix::GlobalParam::MasterLimiter, m.flag ? 1.0f : 0.0f); break;
        case ControlId::Monitor: e.outputs().set(mix::RoutingParam::Monitor, base::Scope::project(), m.flag ? 1.0f : 0.0f); break;
        case ControlId::MainKnob: e.outputs().set(mix::RoutingParam::MainKnob, base::Scope::project(), m.value); break;
        case ControlId::AfsDrive: e.analogFilter().setDrive(v); break;
        case ControlId::AfsPing: e.analogFilter().ping(); break;
        case ControlId::FxQuirkProfile: e.fx().setQuirkProfile(static_cast<std::uint32_t>(v)); break;
        case ControlId::FxMeteredSlot: e.fx().setMeteredSlot(v); break;
        case ControlId::FxRestartLfos: e.fx().setRestartLfosOnPlay(m.flag); break;
        case ControlId::RibbonMode:
        {
            constexpr int maxMode = static_cast<int>(mod::RibbonMode::Scratch);
            const int clamped = v < 0 ? 0 : (v > maxMode ? maxMode : v);
            e.ribbon().setMode(static_cast<mod::RibbonMode>(clamped));
            break;
        }
        case ControlId::RibbonHold: e.ribbon().setHold(m.flag); break;
        case ControlId::RibbonApplyTo: e.ribbon().setApplyTo(static_cast<mod::RibbonApplyTo>(v)); break;
        case ControlId::RibbonRepeatZones: e.ribbon().setRepeatZones(model::ribbon::repeatZonesOf(v)); break;
        case ControlId::RibbonRepeatPriority: e.ribbon().setRepeatPriority(model::ribbon::repeatPriorityOf(v)); break;
        case ControlId::RibbonStrip:
            if (! m.flag && (e.xfader().stripEnabled() || e.xyFx().stripEnabled()))
                e.ribbon().onStrip(v, false); // a lift also clears a blocked gesture
            if (e.xfader().stripEnabled()) // XFADER plays the strip instead of the ribbon (freesp16)
                e.xfader().onStrip(v, m.flag);
            else if (e.xyFx().stripEnabled()) // XY FX plays the strip instead of the ribbon (freesp16)
                e.xyFx().onStrip(v, m.flag);
            else
                e.ribbon().onStrip(v, m.flag);
            break;
        case ControlId::RibbonItemTarget:
        case ControlId::RibbonItemRange:
        {
            auto item = e.ribbon().item(m.a, m.b);
            if (m.id == ControlId::RibbonItemRange)
                (m.flag ? item.top01 : item.bottom01) = m.value;
            else
                item.target = v >= 0 && v < static_cast<int>(params::ParamId::Count_) ? static_cast<params::ParamId>(v)
                                                                                      : mod::kNoDest;
            e.ribbon().setItem(m.a, m.b, item);
            break;
        }
        case ControlId::RibbonScratchLaw: e.ribbon().setScratchLaw(m.flag); break;
        case ControlId::AftertouchAttack: e.pressureFollow().setAttackMs(m.value); break;
        case ControlId::AftertouchRelease: e.pressureFollow().setReleaseMs(m.value); break;
        case ControlId::AftertouchPlaceRelease: e.pressureFollow().setPlaceReleaseMs(m.b, m.value); break;
        case ControlId::SamplingSource: smp.setSource(v); break;
        case ControlId::SamplingThreshold: smp.setThreshold(v); break;
        case ControlId::SamplingLength: smp.setLengthBars(v); break;
        case ControlId::SamplingPreRoll: smp.setPreRollMs(v); break;
        case ControlId::SamplingQuantize: smp.setQuantize(v); break;
        case ControlId::SamplingLatency: smp.setInputLatency(v); break;
        case ControlId::SamplingScreen: smp.setScreenOpen(m.flag); break;
        case ControlId::SamplingRec: smp.rec(m.flag, m.a, m.b); break;
        case ControlId::SamplingDrop: smp.drop(m.a, m.b); break;
        case ControlId::MidiInEnable:
        case ControlId::MidiOutEnable:
            if (m.a < 4)
                e.midi().setEnable(m.id == ControlId::MidiOutEnable, static_cast<midi_rt::Enable>(m.a), m.flag);
            break;
        case ControlId::MidiInChannel: e.midi().setInChannel(m.a, v); break;
        case ControlId::MidiOutChannel: e.midi().setOutChannel(m.a, v); break;
        case ControlId::MidiSyncSource:
            e.midi().setSyncSource(static_cast<midi_rt::SyncSource>(v < 0 ? 0 : (v > 5 ? 5 : v)));
            break;
        case ControlId::MidiSyncPorts: e.midi().setSyncPorts(m.a, m.b); break;
        case ControlId::MidiUnitOutPorts: e.midi().setUnitOutPorts(static_cast<std::uint32_t>(v)); break;
        case ControlId::MidiClockLoss: e.midi().setClockLoss(v != 0 ? midi_rt::ClockLoss::Stop : midi_rt::ClockLoss::KeepTempo); break;
        case ControlId::MidiClockWhileStopped: e.midi().setClockWhileStopped(m.flag); break;
        case ControlId::MidiCcResend: e.midi().setCcResend(v != 0 ? midi_rt::CcResend::OnChange : midi_rt::CcResend::EveryTrigger); break;
        case ControlId::MidiNudgeReset: e.midi().resetNudge(); break;
        case ControlId::MidiBankProgram: e.midi().requestBankProgram(); break;
        case ControlId::MidiProgramScope: e.midi().setProgramPerPattern(m.flag); break;
        case ControlId::MidiProjectPrograms:
            if (m.flag && e.ribbon().arpArmed())
                e.ribbon().cancelPerformance();
            if (m.flag)
                e.midi().beginProjectPrograms();
            else
            {
                if (! e.transport().playing() && ! e.arranger().engaged())
                    e.switcher().request(m.a, m.b);
                e.midi().finishProjectPrograms(v != 0);
            }
            break;
        case ControlId::MidiInToMidiTracks: e.midi().setInToNoteTracks(m.flag); break;
        case ControlId::PreviewGain: e.preview().setGain(m.value); break;
        case ControlId::PreviewPhones: e.setPreviewPhonesOnly(m.flag); break;
        case ControlId::SamplingNewProject: smp.newProject(); break;
        case ControlId::LiveMode: smp.live().setMode(m.flag); break;
        case ControlId::LiveArm: smp.live().arm(m.a, m.b, static_cast<std::uint32_t>(m.value)); break;
        case ControlId::LiveDisarm: smp.live().disarm(); break;
        case ControlId::LiveOverdub: smp.overdub(m.flag, m.a, m.b); break;
        case ControlId::LiveLength: smp.live().setLengthIndex(v); break;
        case ControlId::LiveLoopAfterRec: smp.live().setLoopAfterRec(m.flag); break;
        case ControlId::LiveRetro: smp.live().setRetro(m.flag); break;
        case ControlId::LiveNudge: smp.live().setNudge(v); break;
        case ControlId::LiveTakeReady: smp.live().takeReady(m.a, static_cast<std::uint32_t>(m.value), m.flag); break;
        case ControlId::LiveUnload: smp.live().unload(m.a); break;
        case ControlId::Xy:
            if (m.a < static_cast<int>(fxbank::XyField::Count))
                e.xyFx().onField(static_cast<fxbank::XyField>(m.a), m.value, m.b);
            break;
        case ControlId::Xfade:
            if (m.a < static_cast<int>(mix::XfField::Count))
                e.xfader().onField(static_cast<mix::XfField>(m.a), m.value);
            break;
        case ControlId::MotionLive:
            if (v >= 0 && v < static_cast<int>(params::ParamId::Count_))
                e.motion().setLive(m.a, static_cast<params::ParamId>(v), m.flag, m.b);
            break;
        case ControlId::MotionTakeOver:
            if (v >= 0 && v < static_cast<int>(params::ParamId::Count_))
                e.motion().setTaken(m.a, static_cast<params::ParamId>(v), m.flag);
            break;
        case ControlId::PatternMasks: e.setPatternMask(m.a, m.b, m.flag, static_cast<std::uint16_t>(v)); break;
        case ControlId::Count: break;
    }
    // Its next release may go to another owner. A scratch should restart only on a new touch.
    if ((m.id == ControlId::Xy || m.id == ControlId::Xfade) && (e.xyFx().stripEnabled() || e.xfader().stripEnabled()))
    {
        if (e.ribbon().arpArmed())
            e.ribbon().cancelPerformance();
        else if (e.ribbon().mode() == mod::RibbonMode::Scratch && e.ribbon().scratchActive())
            e.ribbon().cancelScratchTouch();
        else if (e.ribbon().contact())
            e.ribbon().onStrip(0, false);
    }
}
} // namespace engine::bridge
