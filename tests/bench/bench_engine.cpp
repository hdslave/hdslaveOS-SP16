// Engine block benches (plan §7.3: audio ≤ 60 % of a period on core 1, fork-join overhead < 30 µs per block;
// v1's "empty engine (16 silent tracks) ≤ 15 k cycles per block", a voice ≤ 6 k). Budgets in A9 cycles per 64-frame
// block; the unit measures them (HIL), host / qemu runs rank and guard regressions only.
//
//   engine_empty               16 silent tracks, every FX slot Off, transport stopped
//   live_retro_capture         live sampling ring write, preview and quantized RETRO capture at a fractional tempo
//   engine_16_voices           16 sample tracks looping a 1 s stereo sample (RESAMPLE, pitch +3 st), transport running
//   engine_16_pattern_int16    what a project does: 16 tracks holding a 16-bit sample (the read converts a window to
//                              float first), a pattern playing each track's own rhythm at its own pitch, −8 … +7 st
//   sequencer_sparse           eight bars on the main grid with a few triggers per track
//   sequencer_zero_locks       sparse pattern with AMP ENVELOPE velocity zero on triggered steps
//   sequencer_polymeter        eight bars with short independent loops, mixed rates, swing, and step probability
//   sequencer_generate         16 RANDOM HALF tracks with clocked modulation on the fast grids
//   sequencer_generate_main    16 RANDOM HALF tracks on the shared grid
//   sequencer_generate_euclid  16 EUCLID HALF tracks on the shared grid
//   sequencer_shift_one        EUCLID with MIDI FX SHIFT on one track
//   sequencer_shift_all        EUCLID with MIDI FX SHIFT on every track
//   sequencer_conditions       the same grids with different pass conditions on all tracks
//   sequencer_frozen_passes    conditions counting the original one-bar passes after FREEZE TO PATTERN
//   sequencer_printed_generator  eight tracks with printed notes alongside eight live generators
//   engine_mod_envelopes       16 retriggering attack, hold and decay envelopes routed to cutoff
//   sequencer_gate_offs        one block of MIDI gate releases with no transposed plug-in notes held
//   engine_16_scratch          16 playing stereo samples scrubbed bidirectionally by the touch strip
//   engine_hard_stop_16        hard stop on 16 ringing sample tracks and a preview, with new pad hits in the same block
//   engine_16_voices_post_send those voices feeding a post-fader send and a serial master return
//   engine_16_voices_forkjoin  the same with the dsp helper rendering tracks 9–16 (the parallel gain, or the overhead)
//   engine_16_master_tempo     16 MASTER TEMPO voices (the stretcher's worst case; the governor holds new notes)
//   engine_16_two_band         the same 16 tracks using TWO BAND
//   engine_16_retrigger_*      repeated bass pad launches, one callback per timing sample
//   engine_16_packed_*         16-bit stereo loops at double tempo, one callback per timing sample
//   engine_16_chord_*          sustained chord from 120 to 96 BPM, one callback per timing sample
//   engine_16_grain            16 TIME STRETCH GRAIN voices at the default knobs (a voice = (this − empty) / 16)
//   engine_16_grain_dense      the same with every grain busy: SIZE and DENSITY at 127, SPREAD 127 (no grain reads
//                              at the sample's own rate, so none takes the copy path), SPRAY 64
//   engine_16_wave             16 TIME STRETCH WAVE voices at the default knobs, one shared table (a voice = (this −
//                              empty) / 16)
//   engine_16_wave_busy        the same at WAVE's dearest: DETUNE 127 (two oscillators), MORPH 127 between two frames,
//                              SCAN 40 (the position moving), TONE 64 (the low-pass running)
//   bridge_drain_512           512 parameter messages through the bridge in one block (a burst, e.g. a scene load)
//   mixer_strip_edits          one fader edit per track while the pan and send are modulated
//   mixer_partial_ramps        the second block of a 100-frame fader ramp on all 16 tracks
//   engine_afs_master_loop     engine_empty with the analog filter ACTIVE on MASTER through the loop (FILTER SEND
//                              and the return present, DRIVE up): the slot's copies, drive and OVER meter (+3 k)
//   engine_mute_latch          the transport running, every track armed each block, a latch at every pass end
//   engine_xyfx_reverb         engine_empty with XY FX played (REVERB): one Master-slot effect + the crossfade
//   engine_xyfx_looper         engine_empty with XY FX's LOOPER played (interpolated read, the wrap crossfade)
//   engine_16_voices_xfader    engine_16_voices with XFADER in the middle and both groups' HP on (a biquad and a
//                              gain ramp per track)
//   aftertouch_follow_16       the aftertouch's time stages with AT ATTACK and AT RELEASE set, 16 tracks pressing
//                              and lifting, all 8 AT MAPPINGS places in use with their own RELEASE: the follower and
//                              the places' weights (the stages the engine runs once per block before the LFOs)
#include "bench/harness/Bench.h"

#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/taps/TrackTap.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/TrackSlot.h"
#include "engine/seq/PatternData.h"
#include "engine/voice/wave/WaveTable.h"
#include "engine/mix/Ramps.h"
#include "engine/mix/StripKernels.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/PressureFollow.h"
#include "engine/mod/Ribbon.h"
#include "engine/sources/SourceBank.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Pattern.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using engine::Engine;
using params::ParamId;

BENCH(stock_sample_onsets, 120000)
{
    constexpr auto frames = engine::kBlockFrames;
    auto sources = std::make_unique<engine::sources::SourceBank>();
    sources->prepare(base::kEngineRate, frames);
    auto* sample = dsp::allocateSampleBuffer(frames, 1, base::kEngineRate);
    std::fill_n(dsp::writableChannel(sample, 0), frames, 0.5f);
    engine::mod::AmpEnvParams env;
    env.stockTiming = true;
    for (int t = 0; t < base::kTracks; ++t)
    {
        sources->sample(t).setSample(sample);
        sources->envelopes().setParams(t, env, 120.0);
    }
    std::array<float, frames> l{}, r{};
    {
        base::rt::ScopedRealtimeThread rt;
        state.run(
            [&]
            {
                for (int t = 0; t < base::kTracks; ++t)
                {
                    sources->sample(t).push({.track = static_cast<std::uint8_t>(t), .velocity = 127, .frame = 32});
                    sources->sample(t).render(l.data(), r.data());
                    sources->sample(t).render(l.data(), r.data());
                    sources->sample(t).render(l.data(), r.data());
                }
                bench::doNotOptimize(l.data());
            });
    }
    sources.reset();
    dsp::freeSampleBuffer(sample);
}

BENCH(plugin_half_trigger, 6000)
{
    struct Instrument final : engine::sources::InstrumentSource
    {
        void push(const engine::notes::NoteEvent& e) noexcept override { last = e.kind; }
        void allNotesOff(int) noexcept override {}
        bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
        bool sounding() const noexcept override { return false; }
        engine::notes::NoteKind last = engine::notes::NoteKind::Off;
    } instrument;
    auto sources = std::make_unique<engine::sources::SourceBank>();
    sources->prepare(44100.0, engine::kBlockFrames);
    sources->setType(0, engine::notes::TrackType::Plugin);
    sources->setInstrument(0, &instrument, false);
    engine::notes::NoteEvent on {.velocity = 100, .kind = engine::notes::NoteKind::Half, .noteId = 1};
    auto off = on;
    off.kind = engine::notes::NoteKind::Off;
    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        sources->push(on);
        bench::doNotOptimize(instrument.last);
        sources->push(off);
        bench::doNotOptimize(instrument.last);
    });
}

namespace
{
constexpr int N = engine::kBlockFrames;

enum class Conditions { Off, Pattern, Frozen };

void sequencerBench(bench::State& state, bool polymeter, bool zeroLocks = false, int genCell = -1,
                    Conditions conditions = Conditions::Off, int shiftedTracks = 0)
{
    const bool generate = genCell >= 0;
    model::Pattern pattern;
    pattern.length = base::kStepsPerPattern;
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (generate && conditions == Conditions::Frozen && t % 2 == 0)
        {
            pattern.printedGenerator[t] = pattern.midiFxOff[t] = true;
            for (int s = 0; s < pattern.length; s += 2)
                pattern.cells[t][s].trig = model::Trig::Full;
        }
        else if (polymeter)
        {
            pattern.loops.length[t] = generate ? 0 : static_cast<std::uint8_t>(5 + t % 8);
            pattern.loops.rate[t] = t % 2 == 0 ? model::TrackRate::ThirtySecond : model::TrackRate::SixteenthTriplet;
            for (int s = 0; s < pattern.loops.length[t]; ++s)
                pattern.cells[t][s].trig = model::Trig::Full;
            pattern.setLock({1, static_cast<std::uint8_t>(t), model::LockSlot::Probability, 37.0});
            if (conditions == Conditions::Frozen)
                pattern.loops.conditionLength[t] = base::kStepsPerBar;
            if (conditions != Conditions::Off)
                for (int s = 0; s < pattern.loops.length[t]; ++s)
                    pattern.setLock({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(t),
                                     model::LockSlot::Condition, 3.0 + t});
        }
        else if (! generate)
        {
            for (int s = t % 4; s < pattern.length; s += base::kStepsPerBar)
            {
                pattern.cells[t][s].trig = model::Trig::Full;
                if (zeroLocks)
                    pattern.setLock({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(t), model::LockSlot::Velocity, 0.0});
            }
        }
    }
    const auto* data = engine::seq::buildPattern(pattern);
    auto sequencer = std::make_unique<engine::seq::Sequencer>();
    auto router = std::make_unique<engine::notes::NoteRouter>();
    sequencer->prepare(base::kEngineRate);
    sequencer->install(0, 0, data);
    sequencer->setSwing(25);
    if (generate)
    {
        engine::seq::GenSpec g;
        g.enabled = true;
        g.cell = static_cast<std::uint8_t>(genCell);
        g.part = static_cast<std::uint8_t>(model::GenPart::Half);
        g.hits = 32;
        g.length = 0; // follow the full eight-bar pattern
        g.rate = 0;
        g.woggle = 80;
        for (int t = 0; t < base::kTracks; ++t)
        {
            g.seed = static_cast<std::uint8_t>(t + 1);
            sequencer->setGenerative(0, t, g);
        }
    }
    for (int t = 0; t < shiftedTracks; ++t)
        sequencer->setEarlyShift(t, -0.5);
    router->prepare();
    engine::BlockContext ctx {};
    ctx.playing = ctx.startedThisBlock = true;
    ctx.bpm = 160.0;
    ctx.frames = N;
    engine::BlockBuffers::Timing timing {};
    constexpr double pass = base::kStepsPerPattern * model::musictime::kQuartersPerStep;
    const double blockPpq = ctx.bpm * N / (60.0 * base::kEngineRate);
    double nextPpq = 0.0;
    state.run([&] {
        ctx.ppqStart = nextPpq;
        ctx.ppqEnd = ++ctx.blockIndex * blockPpq;
        if (ctx.ppqStart >= timing.patternStartPpq + pass)
            timing.patternStartPpq += pass;
        sequencer->collect(ctx, timing, *router);
        router->process();
        bench::doNotOptimize(router->blockEvents().size());
        bench::doNotOptimize(sequencer->zeroLockFades().size());
        nextPpq = ctx.ppqEnd;
        ctx.startedThisBlock = false;
    });
    engine::seq::destroyPattern(data);
}

struct Io
{
    std::vector<float> inL = std::vector<float>(N), inR = std::vector<float>(N);
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(Engine::kOutputs, std::vector<float>(N));
    std::array<float*, Engine::kOutputs> out {};
    std::array<const float*, 2> in {};
    engine::AudioIO io {};
    Io()
    {
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        in = {inL.data(), inR.data()};
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = N;
    }
};

base::Scope trackScope(int t) { return base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {t}); }

dsp::SampleBuffer* stereoSine(float radiansPerFrame = 0.031f)
{
    auto* b = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    for (int c = 0; c < 2; ++c)
    {
        float* x = dsp::writableChannel(b, c);
        for (int i = 0; i < 44100; ++i)
            x[i] = 0.3f * std::sin(radiansPerFrame * static_cast<float>(i) + static_cast<float>(c));
    }
    return b;
}

// The same second of sound held as 16-bit integers, as most projects' samples are.
dsp::SampleBuffer* stereoSine16()
{
    auto* b = dsp::allocateSampleBuffer(44100, 2, 44100.0, dsp::SampleFormat::Int16);
    for (int c = 0; c < 2; ++c)
    {
        std::int16_t* x = dsp::writableInt16(b, c);
        for (int i = 0; i < 44100; ++i)
            x[i] = static_cast<std::int16_t>(
                std::lround(9830.0f * std::sin(0.031f * static_cast<float>(i) + static_cast<float>(c))));
    }
    return b;
}

void postPads(engine::bridge::EngineBridge& b)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        engine::notes::LiveNote n;
        n.pad = static_cast<std::int8_t>(t);
        n.track = static_cast<std::uint8_t>(t);
        n.velocity = 100;
        b.postNote(n);
    }
}

// 16 looping voices, started from the pads, the transport running.
void voices(Engine& e, engine::bridge::EngineBridge& b, const dsp::SampleBuffer* buf, int stretch, Io& io,
            float pitch = 3.0f, float tempo = 100.0f)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        b.installSample(0, t, buf, false, 120.0f);
        b.setParam(ParamId::PlaybackLoop, trackScope(t), 1.0f);
        b.setParam(ParamId::PlaybackPitch, trackScope(t), pitch);
        b.setParam(ParamId::PlaybackStretch, trackScope(t), static_cast<float>(stretch));
    }
    b.setParam(ParamId::ProjectTempo, base::Scope::project(), tempo);
    b.transport(engine::TransportCmd::Play);
    e.process(io.io);
    postPads(b);
    for (int i = 0; i < 64; ++i) // every voice started (the priming budget is 2 per block)
        e.process(io.io);
}
} // namespace

BENCH(engine_empty, 15000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    Io io;
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(live_retro_capture, 2500)
{
    base::capture::CaptureHub hub;
    if (! hub.ring.allocate(static_cast<std::int64_t>(base::kEngineRate)))
        return;
    engine::taps::SamplingStage stage;
    stage.prepare(base::kEngineRate);
    stage.install(&hub);
    stage.setSource(engine::taps::kSourceResample);
    stage.live().setMode(true);
    stage.live().setRetro(true);
    stage.live().setLengthIndex(2);
    engine::seq::ScenePatternSwitcher sw;
    sw.setUnit(engine::seq::SwitchUnit::Beat);
    auto b = std::make_unique<engine::BlockBuffers>();
    engine::BlockContext ctx;
    ctx.playing = true;
    ctx.bpm = 93.3;
    const double step = ctx.bpm * engine::kBlockFrames / (60.0 * base::kEngineRate);
    std::array<float, engine::kBlockFrames> tap {};
    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        if (stage.live().state() != base::capture::LiveState::Armed)
            stage.live().arm(0, 0);
        ctx.ppqStart = ctx.ppqEnd;
        ctx.ppqEnd += step;
        if (ctx.ppqStart >= b->timing.patternStartPpq + 4.0)
            b->timing.patternStartPpq += 4.0;
        stage.schedule(ctx, b->timing, sw, nullptr);
        stage.capture(ctx, *b, tap.data(), tap.data(), 0);
        bench::doNotOptimize(hub.ring.head());
    });
}

BENCH(sequencer_sparse, 12000)
{
    sequencerBench(state, false);
}

BENCH(sequencer_zero_locks, 12000)
{
    sequencerBench(state, false, true);
}

BENCH(sequencer_polymeter, 18000)
{
    sequencerBench(state, true);
}

BENCH(sequencer_generate, 18000)
{
    sequencerBench(state, true, false, model::kGenCellRandom);
}

BENCH(sequencer_generate_main, 18000)
{
    sequencerBench(state, false, false, model::kGenCellRandom);
}

BENCH(sequencer_generate_euclid, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid);
}

BENCH(sequencer_shift_one, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid, Conditions::Off, 1);
}

BENCH(sequencer_shift_all, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid, Conditions::Off, base::kTracks);
}

BENCH(sequencer_conditions, 18000)
{
    sequencerBench(state, true, false, -1, Conditions::Pattern);
}

BENCH(sequencer_frozen_passes, 18000)
{
    sequencerBench(state, true, false, -1, Conditions::Frozen);
}

BENCH(sequencer_printed_generator, 18000)
{
    sequencerBench(state, false, false, model::kGenCellEuclid, Conditions::Frozen);
}

BENCH(engine_mod_envelopes, 18000)
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(base::kEngineRate);
    engine::mod::ModMatrix matrix;
    engine::mod::LfoParams p;
    p.envelopeDestination = ParamId::Fx1P1;
    p.envelopeDepth = 31;
    p.envelopeAttack = 1;
    p.envelopeHold = 1;
    std::array<engine::notes::NoteEvent, base::kTracks> hits {};
    for (int t = 0; t < base::kTracks; ++t)
    {
        stage->setParams(0, t, p);
        hits[t].track = static_cast<std::uint8_t>(t);
    }
    engine::BlockContext context {};
    context.bpm = 120.0;
    state.run([&] {
        const bool trigger = (context.blockIndex++ % 32) == 0;
        stage->process(context, 0, {hits.data(), trigger ? hits.size() : 0}, matrix);
        bench::doNotOptimize(matrix.value(0, ParamId::Fx1P1).offset01);
    });
}

BENCH(sequencer_gate_offs, 10000)
{
    auto router = std::make_unique<engine::notes::NoteRouter>();
    router->prepare();
    engine::notes::NoteEvent step;
    step.source = engine::notes::NoteSource::Sequencer;
    step.kind = engine::notes::NoteKind::Off;
    for (int t = 0; t < base::kTracks; ++t)
        router->setTrackParam(0, t, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    state.run([&] {
        for (int t = 0; t < base::kTracks; ++t)
        {
            step.track = static_cast<std::uint8_t>(t);
            step.noteId = router->newNoteId();
            router->push(step);
        }
        router->process();
        bench::doNotOptimize(router->blockEvents().size());
    });
}

BENCH(engine_lfo_sparse_routes, 12000)
{
    auto stage = std::make_unique<engine::mod::LfoStage>();
    stage->prepare(base::kEngineRate);
    engine::mod::ModMatrix matrix;
    engine::mod::LfoParams p;
    p.destination = params::ParamId::TrackPan;
    stage->setParams(0, 0, p);
    engine::BlockContext context {};
    context.bpm = 120.0;
    stage->process(context, 0, {}, matrix);
    state.run([&] {
        stage->process(context, 0, {}, matrix);
        bench::doNotOptimize(stage->amount(0));
    });
}

BENCH(engine_midi_scale_lamps, 18000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    e->router().setPadMode(engine::notes::PadMode::Scale);
    e->midi().setUnitOutPorts(0);
    engine::midi_rt::TxTrack chord;
    chord.notes = {60, 4, 7, 11};
    e->midi().setTrack(0, 0, chord);
    engine::notes::NoteEvent step;
    step.velocity = 100;
    step.source = engine::notes::NoteSource::Sequencer;
    Io io;
    state.run([&] {
        e->router().push(step);
        e->process(io.io);
        bench::doNotOptimize(e->midi().scalePadHits().blocks[0]);
    });
}

BENCH(engine_sample_scale_lamps, 24000)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    dsp::retain(sample.get()); // the engine owns the slot reference
    e->setSample(0, 0, sample.get());
    e->router().setPadMode(engine::notes::PadMode::Scale);
    engine::notes::NoteEvent step;
    step.velocity = 100;
    step.semitones = 4;
    step.source = engine::notes::NoteSource::Sequencer;
    Io io;
    state.run([&] {
        e->router().push(step);
        e->process(io.io);
        bench::doNotOptimize(e->midi().scalePadHits().blocks[4]);
    });
}

BENCH(engine_16_voices, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_tap, 123000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    engine::TrackTap tap;
    e->setTrackTap(&tap);
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(tap.consume([](const auto& block) {
                bench::doNotOptimize(block.samples);
            }));
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

// A pattern playing 16 tracks of 16-bit samples: the sequencer's steps, the notes they start and the pitched reads
// out of integer samples. The budget is engine_16_voices', until the unit measures this one.
BENCH(engine_16_pattern_int16, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine16();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        model::Pattern p;
        p.length = base::kStepsPerPattern;
        for (int t = 0; t < base::kTracks; ++t)
        {
            b.installSample(0, t, buf);
            b.setParam(ParamId::PlaybackPitch, trackScope(t), static_cast<float>(t - 8));
            for (int step = 0; step < p.length; ++step)
                if (step % base::kStepsPerBar == 0 || (step + t) % (2 + t % 3) == 0) // the downbeat, then every 2nd, 3rd or 4th step
                    p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        }
        b.installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(p),
                     &engine::seq::destroyPattern);
        b.setParam(ParamId::ProjectTempo, base::Scope::project(), 120.0f);
        b.transport(engine::TransportCmd::Play);
        // Start measuring just inside bar 5, after its downbeat has started all tracks.
        constexpr int kBar5Frames = static_cast<int>(base::kEngineRate * 8.0); // four bars at 120 BPM
        const int warmupBlocks = kBar5Frames / engine::kBlockFrames + 2;
        for (int i = 0; i < warmupBlocks; ++i)
            e->process(io.io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_scratch, 175000)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*e);
    Io io;
    voices(*e, bridge, sample.get(), 0, io);
    e->ribbon().setMode(engine::mod::RibbonMode::Scratch);
    e->ribbon().setApplyTo(engine::mod::RibbonApplyTo::AllTracks);
    int phase = 0;
    state.run([&] {
        phase = (phase + 1) & 63;
        e->ribbon().onStrip(phase < 32 ? phase * 4 : (63 - phase) * 4, true);
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_hard_stop_16, 200000)
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(stereoSine());
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    for (int t = 0; t < base::kTracks; ++t)
    {
        dsp::retain(sample.get()); // the engine owns each slot reference
        e->setSample(0, t, sample.get());
    }
    Io io;
    base::rt::ScopedRealtimeThread rt;
    state.run(
        [&]
        {
            e->preview().install(sample.get());
            e->transport().command({engine::TransportCmd::HardStop, 0.0});
            for (int t = 0; t < base::kTracks; ++t)
                e->router().push({.track = static_cast<std::uint8_t>(t), .velocity = 100});
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
}

static void benchPostSend(bench::State& state, bool switchRoute)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        using namespace engine::fxbank;
        engine::bridge::EngineBridge b(*e);
        e->setFxType(0, kSendSlot, ::fx::typeIndexOf(e->fx().types(::fx::SlotKind::Send), "compressor"));
        e->setFxType(0, kMasterSlot, ::fx::typeIndexOf(e->fx().types(::fx::SlotKind::Master), "compressor"));
        b.setParam(ParamId::ProjectSendIntoMaster, base::Scope::project(), 1.0f);
        for (int t = 0; t < base::kTracks; ++t)
        {
            b.setParam(ParamId::SendAmount, trackScope(t), 100.0f);
            b.setParam(ParamId::SendPostFader, trackScope(t), 1.0f);
            b.setParam(ParamId::TrackVolume, trackScope(t), 42.0f);
        }
        voices(*e, b, buf, 1, io);
        bool serial = true;
        state.run([&] {
            if (switchRoute)
            {
                serial = ! serial;
                e->mixer().setGlobal(engine::mix::GlobalParam::SendIntoMaster, serial ? 1.0f : 0.0f);
            }
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_post_send, 145000) { benchPostSend(state, false); }

// Same workload and budget with the return moving continuously around a live master processor.
BENCH(engine_return_routing_fade, 145000) { benchPostSend(state, true); }

// XFADER (freesp16): engine_16_voices with the crossfader in the middle (every track's gain ramps) and HP A / HP B on.
BENCH(engine_16_voices_xfader, 131000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using F = engine::mix::XfField;
    e->xfader().onField(F::Pos, 0.5f);
    e->xfader().onField(F::HpA, 40.0f);
    e->xfader().onField(F::HpB, 60.0f);
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_usb_direct, 111000)
{
    auto renderEngine = std::make_unique<Engine>();
    renderEngine->prepare(engine::EngineConfig{});
    auto* sample = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge bridge(*renderEngine);
        for (int t = 0; t < base::kTracks; ++t)
            bridge.setParam(ParamId::TrackDirectOut, trackScope(t), static_cast<float>(1 + t % 4));
        voices(*renderEngine, bridge, sample, 1, io);
        state.run(
            [&]
            {
                renderEngine->process(io.io);
                bench::doNotOptimize(io.bufs[engine::kDirectFirst][3]);
            });
    }
    renderEngine.reset();
    dsp::freeSampleBuffer(sample);
}

// Assign a heavy instrument, a serial plug-in group and a smaller insert group under measured load.
BENCH(engine_plugin_homes, 3000)
{
    using Slots = engine::mix::TrackSlots;
    Slots::UnitCost units[] {{920}, {310, true}, {200}};
    state.run([&] {
        bench::doNotOptimize(units);
        const auto homes = Slots::chooseHomes(units, 3, 0, 0);
        bench::doNotOptimize(homes);
    });
}

BENCH(engine_16_voices_forkjoin, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    e->setForkJoin(&fj);
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
        std::printf("BENCH engine_16_voices_forkjoin: forks=%llu sleeps=%llu\n",
                    static_cast<unsigned long long>(fj.forks()), static_cast<unsigned long long>(fj.sleeps()));
    }
    e->setForkJoin(nullptr);
    fj.stop();
    helper.join();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

namespace
{
enum class StretchLoad { Sine, Retrigger, Chord, Packed };

dsp::SampleBuffer* sustainedChord()
{
    // A one-second loop with whole cycles, so the seam needs no attack.
    auto* b = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    for (int c = 0; c < 2; ++c)
    {
        float* x = dsp::writableChannel(b, c);
        for (int i = 0; i < 44100; ++i)
        {
            const float t = 6.283185307f * static_cast<float>(i) / 44100.0f;
            x[i] = 0.1f * (std::sin(110 * t) + std::sin(139 * t + static_cast<float>(c)) + std::sin(165 * t));
        }
    }
    return b;
}

void stretchVoices(bench::State& state, int mode, StretchLoad load = StretchLoad::Sine)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    const bool retrigger = load == StretchLoad::Retrigger;
    const bool packed = load == StretchLoad::Packed;
    dsp::SampleBuffer* buf;
    if (packed)
        buf = stereoSine16();
    else if (load == StretchLoad::Chord)
        buf = sustainedChord();
    else
        buf = stereoSine(retrigger ? 0.00784f : 0.031f);
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        if (packed)
            voices(*e, b, buf, mode, io, 0.0f, 240.0f);
        else if (load == StretchLoad::Chord)
            voices(*e, b, buf, mode, io, 0.0f, 96.0f);
        else
            voices(*e, b, buf, mode, io);
        if (load != StretchLoad::Sine)
            state.disableBatching();
        unsigned block = 0;
        state.run([&] {
            if (retrigger && block++ % 32 == 0)
                postPads(b);
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}
} // namespace

BENCH(engine_16_master_tempo, 400000) { stretchVoices(state, 2); }
BENCH(engine_16_two_band, 400000) { stretchVoices(state, 5); }
BENCH(engine_16_retrigger_master_tempo, 400000) { stretchVoices(state, 2, StretchLoad::Retrigger); }
BENCH(engine_16_retrigger_two_band, 400000) { stretchVoices(state, 5, StretchLoad::Retrigger); }
BENCH(engine_16_packed_master_tempo, 400000) { stretchVoices(state, 2, StretchLoad::Packed); }
BENCH(engine_16_packed_two_band, 400000) { stretchVoices(state, 5, StretchLoad::Packed); }
BENCH(engine_16_chord_master_tempo, 400000) { stretchVoices(state, 2, StretchLoad::Chord); }
BENCH(engine_16_chord_two_band, 400000) { stretchVoices(state, 5, StretchLoad::Chord); }

// The same at time ratio 1, pitch 0 (project tempo = sample tempo): WSOLA skips its search.
BENCH(engine_16_master_tempo_unity, 400000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 2, io, 0.0f, 120.0f);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

namespace
{
// TIME STRETCH GRAIN: the cloud renders up to 8 grains per voice through the voice's own reader.
void grainVoices(bench::State& state, bool dense)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        if (dense)
            for (int t = 0; t < base::kTracks; ++t)
            {
                b.setParam(ParamId::PlaybackGrainSize, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackGrainDensity, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackGrainSpread, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackGrainSpray, trackScope(t), 64.0f);
            }
        voices(*e, b, buf, 3, io);
        for (int i = 0; i < 400; ++i) // past the first grains' start: the cloud at its steady overlap
            e->process(io.io);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}
} // namespace

BENCH(engine_16_grain, 400000)
{
    grainVoices(state, false);
}

BENCH(engine_16_grain_dense, 600000)
{
    grainVoices(state, true);
}

namespace
{
// TIME STRETCH WAVE: each voice renders one oscillator (two with DETUNE) from a table built here, off the clock.
void waveVoices(bench::State& state, bool busy)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    std::shared_ptr<const engine::voice::wave::WaveTable> table =
        engine::voice::wave::build(buf, 0, buf->frames, 0); // AUTO: 21 frames of 2048
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        for (int t = 0; t < base::kTracks; ++t)
        {
            b.install(engine::bridge::InstallKind::WaveTable, 0, t,
                      std::make_unique<engine::voice::wave::WaveTableRef>(engine::voice::wave::WaveTableRef {table}));
            if (busy)
            {
                b.setParam(ParamId::PlaybackWavePosition, trackScope(t), 30.0f);
                b.setParam(ParamId::PlaybackWaveScan, trackScope(t), 40.0f);
                b.setParam(ParamId::PlaybackWaveMorph, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackWaveDetune, trackScope(t), 127.0f);
                b.setParam(ParamId::PlaybackWaveTone, trackScope(t), 64.0f);
            }
        }
        voices(*e, b, buf, 4, io);
        float peak = 0.0f;
        for (int i = 0; i < 100; ++i)
        {
            e->process(io.io);
            for (const float v : io.bufs[0])
                peak = std::max(peak, std::fabs(v));
        }
        int playing = 0; // the voices really play a table (a WAVE note without one is silent and cheap)
        for (int t = 0; t < base::kTracks; ++t)
            playing += e->waveTable(0, t) == table.get() ? 1 : 0;
        std::printf("BENCH %s: tables=%d main_peak=%.3f\n", busy ? "engine_16_wave_busy" : "engine_16_wave", playing,
                    static_cast<double>(peak));
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    table.reset();
    dsp::freeSampleBuffer(buf);
}
} // namespace

BENCH(engine_16_wave, 400000)
{
    waveVoices(state, false);
}

BENCH(engine_16_wave_busy, 600000)
{
    waveVoices(state, true);
}

BENCH(mixer_strip_edits, 15000)
{
    using engine::mix::Mixer;
    auto mixer = std::make_unique<Mixer>();
    mixer->prepare(base::kEngineRate, N);
    for (int t = 0; t < base::kTracks; ++t)
    {
        mixer->setModulation(t, Mixer::StripMod::Pan, 12.0f, true, -8.0f);
        mixer->setModulation(t, Mixer::StripMod::Send, 3.0f);
    }
    int v = 0;
    state.run([&] {
        v = (v + 1) & 127;
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto p = mixer->strip(0, t);
            p.volume = static_cast<std::uint8_t>((v + t) & 127);
            mixer->setStrip(0, t, p, 0);
        }
        bench::doNotOptimize(mixer->audibleMask());
    });
}

BENCH(mixer_partial_ramps, 15000)
{
    namespace k = engine::mix::kernels;
    k::Ramp4 r {};
    r.cur[k::PanL] = r.target[k::PanL] = 1.0f;
    r.cur[k::PanR] = r.target[k::PanR] = 1.0f;
    r.cur[k::Fader] = 1.0f;
    r.step[k::Fader] = -engine::mix::GainRamp::kInv;
    r.end[k::Fader] = engine::mix::GainRamp::kLength - N;
    for (int i = 0; i < N; ++i)
        r.cur[k::Fader] += r.step[k::Fader];
    alignas(16) float gains[k::kLanes * N], acc[k::kLanes];
    state.run([&] {
        for (int t = 0; t < base::kTracks; ++t)
        {
            k::rampFill(r, gains, acc, N);
            bench::doNotOptimize(gains);
            bench::doNotOptimize(acc);
        }
    });
}

BENCH(bridge_drain_512, 60000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge b(*e);
    Io io;
    int v = 0;
    state.run([&] {
        for (int i = 0; i < engine::bridge::EngineBridge::kMaxPerBlock; ++i)
            b.setParam(ParamId::TrackVolume, trackScope(i & (base::kTracks - 1)), static_cast<float>((v + i) & 127));
        ++v;
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_afs_master_loop, 18000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->analogFilter().setConfig({.active = true, .track = -1});
    e->analogFilter().setDrive(600);
    Io io;
    std::vector<float> ret(N, 0.1f);
    std::array<const float*, 4> in {io.inL.data(), io.inR.data(), ret.data(), ret.data()};
    io.io.in = in.data();
    io.io.numIn = 4;
    for (int i = 0; i < 8; ++i) // past the switch's dip and the send's fade-in
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_afs_crossfade, 23000)
{
    engine::EngineConfig config;
    config.topology.analogLoopLatencyFrames = 804;
    auto e = std::make_unique<Engine>();
    e->prepare(config);
    e->analogFilter().setDrive(600);
    Io io;
    const std::vector<float> ret(N, 0.1f);
    const std::array<const float*, 4> in {io.inL.data(), io.inR.data(), ret.data(), ret.data()};
    io.io.in = in.data();
    io.io.numIn = 4;
    int block = 0;
    bool active = false;
    state.run([&] {
        if (block++ % 32 == 0)
        {
            active = ! active;
            e->analogFilter().setConfig({.active = active, .track = -1});
        }
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

// Six NRPN assignments on every track at one step, sent to DIN and USB.
BENCH(midi_controller_burst, 250000)
{
    using namespace engine::midi_rt;
    constexpr std::array<OutScheduler::Controller, 4> nrpn {{{99, 8}, {98, 6}, {6, 64}, {38, 2}}};
    auto hub = std::make_unique<MidiHub>();
    hub->setOutputMask(3);
    OutScheduler scheduler;
    scheduler.attach(hub.get());
    state.run([&] {
        scheduler.beginBlock(0);
        for (int ch = 0; ch < base::kTracks; ++ch)
            for (int port = 0; port < 2; ++port)
                for (int controller = 0; controller < base::kKnobs; ++controller)
                    scheduler.controllerGroup(port, ch, nrpn, 0);
        scheduler.endBlock();
        MidiOutEvent event;
        for (int port = 0; port < 2; ++port)
            while (hub->popOut(port, event))
                bench::doNotOptimize(event.bytes);
    });
}

// A same-scene pattern switch recalls 16 AS-1 patches over DIN and USB (112 channel messages per port).
BENCH(midi_pattern_program_recall, 150000)
{
    using namespace engine::midi_rt;
    std::array<engine::seq::PatternData, 2> patterns;
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->midi().hub().setOutputMask(3);
    e->midi().setUnitOutPorts(3);
    e->midi().setProgramPerPattern(true);
    for (int track = 0; track < base::kTracks; ++track)
    {
        e->router().setTrackParam(0, track, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::As1));
        patterns[0].midiPrograms[static_cast<std::size_t>(track)].program = 1;
        patterns[1].midiPrograms[static_cast<std::size_t>(track)].program = 2;
    }
    for (int pattern = 0; pattern < 2; ++pattern)
        e->sequencer().install(0, pattern, &patterns[static_cast<std::size_t>(pattern)]);
    Io io;
    int pattern = 1;
    state.run([&] {
        e->switcher().request(0, pattern);
        e->process(io.io);
        pattern ^= 1;
        MidiOutEvent event;
        for (int port = 0; port < 2; ++port)
            while (e->midi().hub().popOut(port, event))
                bench::doNotOptimize(event.bytes);
    });
}

// Mute latch (freesp16): the transport running on a 4-step pattern (a pass every 690 blocks), every track re-armed
// each block (mute / unmute in turn); the latch lands on the 16 mixer strips at each pass end. Over engine_empty: the
// running transport and the arm checks.
BENCH(engine_mute_latch, 16500)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge b(*e);
    e->switcher().setPatternLength(0, 0, 4);
    b.transport(engine::TransportCmd::Play);
    Io io;
    e->process(io.io);
    std::uint16_t mute = 0xaaaau;
    state.run([&] {
        constexpr std::uint16_t all = 0xffffu;
        const auto unmute = static_cast<std::uint16_t>(mute ^ all);
        e->switcher().setMuteArm(all, mute, unmute);
        mute = unmute;
        e->process(io.io);
        engine::EngineEvent ev;
        while (e->events().pop(ev))
            bench::doNotOptimize(ev.value);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

// XY FX (freesp16): engine_empty with XY FX played (REVERB, a finger on the pad): one Master-slot reverb and the
// crossfade on the master bus (idle it is two peak scans, inside engine_empty).
BENCH(engine_xyfx_reverb, 37000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using F = engine::fxbank::XyField;
    e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("REVERB")));
    e->xyFx().onField(F::Touch, 1.0f);
    e->xyFx().onField(F::X, 0.7f);
    Io io;
    for (int i = 0; i < 8; ++i) // engaged and faded in
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(engine_xyfx_limiter, 19500)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto& xy = e->xyFx();
    using F = engine::fxbank::XyField;
    fx::ProcessContext context {};
    context.sampleRate = 48000.0;
    context.bpm = 120.0;
    xy.setContext(&context);
    xy.onField(F::Touch, 1.0f);
    xy.onField(F::X, 1.0f);
    xy.onField(F::Y, 0.0f);
    float l[engine::kBlockFrames], r[engine::kBlockFrames];
    state.run([&] {
        std::fill_n(l, engine::kBlockFrames, 2.0f);
        std::fill_n(r, engine::kBlockFrames, 0.5f);
        xy.process(l, r);
        bench::doNotOptimize(l[0]);
    });
}

// The same effect through a routed output: includes the jack's level tap.
BENCH(engine_xyfx_reverb_individual_out, 42000)
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.topology.outputs |= engine::bit(engine::OutPort::Out34);
    e->prepare(config);
    using F = engine::fxbank::XyField;
    e->xyFx().onField(F::Output, 2.0f);
    e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("REVERB")));
    Io io;
    e->process(io.io); // select OUT 3-4 before starting the gesture
    e->xyFx().onField(F::Touch, 1.0f);
    for (int i = 0; i < 8; ++i)
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[2][3]);
    });
}

// XY FX's LOOPER (freesp16): engine_empty with the LOOPER played at 0.5× (the slowest read: interpolated, the wrap
// crossfade every quarter beat): the ring write and the loop read on the master bus.
BENCH(engine_xyfx_looper, 19500)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    using F = engine::fxbank::XyField;
    e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("LOOPER")));
    e->xyFx().onField(F::X, 0.2f);
    e->xyFx().onField(F::Y, 0.8f);
    e->xyFx().onField(F::Touch, 1.0f);
    Io io;
    for (int i = 0; i < 8; ++i)
        e->process(io.io);
    state.run([&] {
        e->process(io.io);
        bench::doNotOptimize(io.bufs[0][3]);
    });
}

BENCH(aftertouch_follow_16, 6000)
{
    engine::mod::PressureFollow follow;
    follow.setAttackMs(20.0f);
    follow.setReleaseMs(200.0f);
    for (int i = 0; i < model::kRibbonItems; ++i)
        follow.setPlaceReleaseMs(i, i % 2 == 0 ? -1.0f : 50.0f * static_cast<float>(i));
    engine::mod::Ribbon ribbon;
    ribbon.prepare(base::kEngineRate);
    const std::array<ParamId, model::kRibbonItems> targets {ParamId::TrackPan,      ParamId::TrackVolume,
                                                            ParamId::PlaybackStart, ParamId::PlaybackLength,
                                                            ParamId::PlaybackPitch, ParamId::SendAmount,
                                                            ParamId::EnvAttack,     ParamId::EnvRelease};
    for (int i = 0; i < model::kRibbonItems; ++i)
        ribbon.setItem(model::kAftertouchMappings, i, {targets[static_cast<std::size_t>(i)], 0.0f, 1.0f});
    auto matrix = std::make_unique<engine::mod::ModMatrix>();
    matrix->prepare();
    std::array<std::uint8_t, base::kTracks> pressure {};
    int block = 0;
    state.run([&] {
        // Every track presses for 48 blocks and lifts for 16, offset per track, the pressure moving while held.
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int phase = (block + 4 * t) & 63;
            pressure[static_cast<std::size_t>(t)] = phase < 48 ? static_cast<std::uint8_t>(40 + phase) : 0;
        }
        ++block;
        follow.process(pressure);
        ribbon.publishPadMappings(*matrix, follow.held(), 0xFFFF, follow.mappingTimes());
        bench::doNotOptimize(follow.dest()[5]);
    });
}

BENCH(engine_plugin_midi_chord, 35000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    Io io;
    state.run([&] {
        const double start = static_cast<double>(e->blocks() * N);
        for (std::uint8_t key = 60; key < 68; ++key)
        {
            engine::midi_rt::MidiInEvent msg;
            msg.size = 3;
            msg.bytes = {0x90, key, 100};
            e->midi().injectAt(msg, start);
            msg.bytes[0] = 0x80;
            e->midi().injectAt(msg, start + N / 2);
        }
        e->process(io.io);
        bench::doNotOptimize(e->router().blockEvents().size());
    });
}

BENCH(afs_transport_fade, 6000)
{
    engine::afs::ExternalLoop loop;
    loop.prepare();
    std::array<float, engine::kBlockFrames> l{}, r{}, ret{};
    unsigned block = 0;
    state.run(
        [&]
        {
            l.fill(0.125f);
            r.fill(0.25f);
            loop.setReturn(ret.data(), ret.data());
            loop.transportHealth((++block % 20) >= 2, 0);
            loop.process(l.data(), r.data());
            bench::doNotOptimize(l);
        });
}

// One shared XY path with the playing pattern's B tracks and the other strips left dry.
BENCH(engine_xyfx_16_voices_group, 145000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge bridge(*e);
        voices(*e, bridge, buf, 1, io);
        using F = engine::fxbank::XyField;
        e->xyFx().onField(F::Effect, static_cast<float>(engine::fxbank::xyIndexOf("PING-PONG")));
        e->xyFx().onField(F::Tracks, base::xy::kGroupB);
        e->xyFx().onField(F::Touch, 1.0f);
        state.run([&] {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}
