// MIDI FX benches (engine/notes/mfx, ported from tristantinus's SP-16 APP). Budgets in A9 cycles per 64-frame block
// (Bench.h: host runs rank and guard regressions; the unit measures them).
//
//   midifx_stage_off        the stage's block with 16 note tracks and every slot empty (what every block pays)
//   midifx_note_velocity    simultaneous PLUGIN and MIDI chords, including fixed velocity and silent steps
//   midifx_stage_16x3       16 tracks × 3 slots (ARP 1/32 → NOTE ECHO 8 repeats → SWING), a 4-note chord per track
//                           every step: the queues full of echoes, the worst case of the stage alone
//   engine_midifx_16_tracks a whole engine block with 16 MIDI tracks playing a 16-step pattern each through RATCHET →
//                           NOTE ECHO → PITCH, the MIDI out on (compare engine_empty in bench_engine)
#include "bench/harness/Bench.h"

#include "engine/Engine.h"
#include "engine/notes/mfx/MidiFxStage.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "params/Params.h"

#include <array>
#include <cmath>
#include <memory>
#include <vector>

using engine::Engine;
namespace fxp = params::midifx;
namespace mfx = engine::notes::mfx;

namespace
{
constexpr int N = engine::kBlockFrames;

mfx::SlotImage slotOf(fxp::Type t, std::initializer_list<std::pair<int, int>> v = {})
{
    mfx::SlotImage s;
    s.type = static_cast<std::uint8_t>(t);
    const auto d = fxp::defaults(t);
    for (int k = 0; k < fxp::kValues; ++k)
        s.values[static_cast<std::size_t>(k)] = d[static_cast<std::size_t>(k)];
    for (const auto& [k, x] : v)
        s.values[static_cast<std::size_t>(k)] = x;
    return s;
}

struct StageRun
{
    std::unique_ptr<mfx::MidiFxStage> stage = std::make_unique<mfx::MidiFxStage>();
    double ppq = 0.0;
    std::int64_t frame = 0;
    bool first = true;
    bool notes = false;
    void block()
    {
        mfx::StageClock c;
        c.frames = N;
        c.ppq = ppq;
        c.playing = true;
        c.started = first;
        c.passSteps = ppq * 4.0;
        first = false;
        stage->beginBlock(c, 0, 0xFFFF);
        const double sps = c.sampleRate * 15.0 / c.bpm;
        const auto stepAt = static_cast<std::int64_t>(std::ceil(ppq * 4.0)) * sps;
        if (notes && stepAt < static_cast<double>(frame + N) && stepAt >= static_cast<double>(frame))
            for (int t = 0; t < base::kTracks; ++t)
                for (int k = 0; k < 4; ++k) // a four-note chord
                {
                    mfx::Ev e;
                    e.off = static_cast<std::int32_t>(stepAt - static_cast<double>(frame));
                    e.len = static_cast<std::int32_t>(sps);
                    e.id = stage->newId();
                    e.key = static_cast<std::uint8_t>(48 + 4 * k);
                    e.src = mfx::FromSeq;
                    e.track = static_cast<std::uint8_t>(t);
                    stage->input(e);
                }
        stage->run();
        stage->endBlock();
        frame += N;
        ppq += N / sps / 4.0;
    }
};
} // namespace

// A block of controller traffic on DIN plus clock and a key release on USB. Target 1% of a 64-frame block
// at 44.1 kHz on a 1 GHz A9, including the test producer.
BENCH(midi_input_burst, 14500)
{
    using namespace engine::midi_rt;
    auto hub = std::make_unique<MidiHub>();
    AudioClock clock;
    clock.prepare(base::kEngineRate);
    InQueue queue;
    std::int64_t frame = 0;
    state.run([&] {
        clock.period(frame, 0, N);
        const auto now = clock.anchor().ns;
        for (std::uint8_t v = 0; v < 32; ++v)
            hub->pushIn(0, {now, 0, 3, {0xB0, 1, v}});
        hub->pushIn(1, {now, 1, 1, {0xF8}});
        hub->pushIn(1, {now, 1, 3, {0x80, 60, 0}});
        queue.collect(*hub, clock, frame, N);
        bench::doNotOptimize(queue.count());
        frame += N;
    });
}

BENCH(midifx_stage_off, 3000)
{
    StageRun r;
    state.run([&] {
        r.block();
        bench::doNotOptimize(r.stage->outputs().size());
    });
}

// Allow a tenth of engine_midifx_16_tracks for resolving all 16 triggers on a step boundary.
BENCH(midifx_note_velocity, 6000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    std::array<float, model::kLockSlotCount> values {};
    engine::notes::LockSet silent;
    silent.set(static_cast<int>(model::LockSlot::MidiVelocity));
    silent.values = values.data();
    std::array<engine::notes::NoteEvent, base::kTracks> hits {};
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& hit = hits[static_cast<std::size_t>(t)];
        hit.track = static_cast<std::uint8_t>(t);
        hit.source = engine::notes::NoteSource::Sequencer;
        hit.velocity = 42;
        engine::midi_rt::TxTrack tx;
        tx.notes = {60, 4, 7, 12};
        tx.velocitySensitive = t % 2 == 0;
        if (t >= base::kTracks / 2 && t % 2 != 0)
            hit.locks = &silent;
        e->midi().setTrack(0, t, tx);
    }
    state.run([&] {
        for (const auto& hit : hits)
            if (hit.track < base::kTracks / 2)
                bench::doNotOptimize(e->midi().pluginPlay(hit));
            else
                bench::doNotOptimize(e->midi().notePlay(hit, 0, 120.0));
    });
}

BENCH(midifx_stage_16x3, 120000)
{
    StageRun r;
    r.notes = true;
    for (int t = 0; t < base::kTracks; ++t)
        r.stage->setTrack(0, t,
                          {slotOf(fxp::Type::Arp, {{fxp::arp::Rate, 0}}),
                           slotOf(fxp::Type::Echo, {{fxp::echo::Repeats, 8}, {fxp::echo::Time, 0}, {fxp::echo::Feedback, 5}}),
                           slotOf(fxp::Type::Swing)});
    for (int i = 0; i < 2000; ++i) // the queues filled
        r.block();
    state.run([&] {
        r.block();
        bench::doNotOptimize(r.stage->outputs().size());
    });
}

BENCH(plugin_track_velocity, 3000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    for (int t = 0; t < base::kTracks; ++t)
        e->midi().setTrackParam(0, t, params::ParamId::EnvVelocitySensitive, static_cast<float>(t % 2));
    engine::notes::NoteEvent hit {.velocity = 40};
    state.run([&] {
        for (int t = 0; t < base::kTracks; ++t)
        {
            hit.track = static_cast<std::uint8_t>(t);
            bench::doNotOptimize(e->midi().pluginPlay(hit));
        }
    });
}

BENCH(engine_midifx_16_tracks, 60000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    auto p = model::newProject();
    auto& sc = p->scenes[0];
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& tr = sc.tracks[static_cast<std::size_t>(t)];
        tr.type = model::TrackType::Midi;
        tr.midi.notes = {60, 4, 7, 0};
        const auto set = [&](int s, fxp::Type type, std::initializer_list<std::pair<int, int>> v) {
            const auto im = slotOf(type, v);
            auto& sl = tr.midiFx[static_cast<std::size_t>(s)];
            sl.type = im.type;
            for (int k = 0; k < fxp::kValues; ++k)
                sl.values[static_cast<std::size_t>(k)] = im.values[static_cast<std::size_t>(k)];
        };
        set(0, fxp::Type::Ratchet, {{fxp::ratchet::Repeats, 4}});
        set(1, fxp::Type::Echo, {{fxp::echo::Repeats, 4}});
        set(2, fxp::Type::Pitch, {{fxp::pitch::Random, 5}});
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            auto& c = sc.patterns[0].cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)];
            c.trig = model::Trig::Full;
            c.velocity = 100;
        }
    }
    e->installScene(*engine::scene::buildSceneImage(*p, 0, e->fx()));
    const auto* pd = engine::seq::buildPattern(sc.patterns[0]);
    e->sequencer().install(0, 0, pd);
    e->midi().hub().setOutputMask(0xFF);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    engine::midi_rt::MidiOutEvent drop;
    auto drain = [&] {
        for (int port = 0; port < engine::midi_rt::kMaxPorts; ++port)
            while (e->midi().hub().popOut(port, drop))
                bench::doNotOptimize(drop.size);
    };
    for (int i = 0; i < 2000; ++i)
    {
        e->processBlock();
        drain();
    }
    state.run([&] {
        e->processBlock();
        drain();
        bench::doNotOptimize(e->midiFx().outputs().size());
    });
    e->sequencer().install(0, 0, nullptr);
    engine::seq::destroyPattern(pd);
}

BENCH(engine_touch_arp, 60000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    auto p = model::newProject();
    auto& tr = p->scenes[0].tracks[0];
    tr.type = model::TrackType::Midi;
    tr.midi.notes = {60, 3, 7, 10};
    e->installScene(*engine::scene::buildSceneImage(*p, 0, e->fx()));
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(1);
    bank.items[0].target = params::ParamId::Cc1P3Value;
    bank.items[0].smoothMs = 20;
    auto& ribbon = e->ribbon();
    ribbon.setBank(0, bank);
    ribbon.setMode(model::ribbon::Mode::User1);
    int phase = 0;
    state.run(
        [&]
        {
            phase = (phase + 1) & 127;
            ribbon.onStrip(phase, true);
            e->processBlock();
            bench::doNotOptimize(e->touchArp().playhead());
        });
}
