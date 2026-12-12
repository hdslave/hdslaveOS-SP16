// MIDI FX in the engine (engine/EngineMidiFx.cpp, MidiStage::midiFxOut): a MIDI track's notes through its chain to
// the MIDI out, a PLUGIN track's to its instrument; the sequencer's steps on the transport (ARP across pattern passes,
// a negative SHIFT played early, a pattern's MIDI FX OFF); STOP; REC records what was played, never the chain's
// output; MASTER KEY; and no MIDI FX = the direct path. Built from a model project through the SceneImage, as the
// bridge installs it.
#include "MidiRig.h"

#include "engine/bridge/ParamApply.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "params/MidiFxTarget.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

using engine::notes::NoteKind;
using miditest::Rig;
namespace fxp = params::midifx;

namespace
{
constexpr double kSps = 5512.5; // 120 BPM

struct Fx
{
    Rig r;
    std::unique_ptr<model::Project> p = model::newProject();
    std::vector<const engine::seq::PatternData*> patterns;

    Fx()
    {
        p->scenes[0].tracks[0].type = model::TrackType::Midi;
        p->scenes[0].tracks[0].midi.length = 1.0;
    }
    ~Fx()
    {
        for (int q = 0; q < base::kPatterns; ++q)
            r.e->sequencer().install(0, q, nullptr);
        for (const auto* d : patterns)
            engine::seq::destroyPattern(d);
    }
    Fx(const Fx&) = delete;
    Fx& operator= (const Fx&) = delete;

    std::int64_t start = 0; // the frame PLAY started at
    void play()
    {
        start = r.frame();
        r.play(120.0);
    }
    model::Track& track(int t = 0) { return p->scenes[0].tracks[static_cast<std::size_t>(t)]; }
    model::Pattern& pattern(int q = 0) { return p->scenes[0].patterns[static_cast<std::size_t>(q)]; }
    void slot(int s, fxp::Type type, std::initializer_list<std::pair<int, int>> values = {}, int t = 0)
    {
        auto& sl = track(t).midiFx[static_cast<std::size_t>(s)];
        sl.type = static_cast<int>(type);
        const auto d = fxp::defaults(type);
        for (int k = 0; k < fxp::kValues; ++k)
            sl.values[static_cast<std::size_t>(k)] = d[static_cast<std::size_t>(k)];
        for (const auto& [k, v] : values)
            sl.values[static_cast<std::size_t>(k)] = v;
    }
    void step(int s, int t = 0, int q = 0)
    {
        auto& c = pattern(q).cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)];
        c.trig = model::Trig::Full;
        c.velocity = 100;
    }
    // The bridge's install: the scene image, then every pattern.
    void install()
    {
        r.e->installScene(*engine::scene::buildSceneImage(*p, 0, r.e->fx()));
        for (int q = 0; q < base::kPatterns; ++q)
        {
            const auto* d = engine::seq::buildPattern(pattern(q));
            patterns.push_back(d);
            r.e->sequencer().install(0, q, d);
        }
    }
    std::vector<miditest::Sent> ons(int port = 0) const
    {
        std::vector<miditest::Sent> v;
        for (const auto& s : r.sent(0x90, port))
            if (s.bytes[2] > 0)
                v.push_back(s);
        return v;
    }
};

// A PLUGIN track's instrument that records what reaches it.
class Recorder final : public engine::sources::InstrumentSource
{
public:
    struct Got
    {
        std::int64_t frame;
        engine::notes::NoteEvent e;
    };
    explicit Recorder(const engine::Engine& e) : e_(e) {}
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        got.push_back({static_cast<std::int64_t>(e_.blocks()) * engine::kBlockFrames + e.frame, e});
    }
    void allNotesOff(int) noexcept override { ++allOffs; }
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }
    std::vector<Got> of(NoteKind k) const
    {
        std::vector<Got> v;
        for (const auto& g : got)
            if (g.e.kind == k)
                v.push_back(g);
        return v;
    }
    std::vector<Got> got;
    int allOffs = 0;

private:
    const engine::Engine& e_;
};
} // namespace

TEST_CASE("MIDI step velocity OFF silences the locked note before MIDI FX", "[midifx][midi][step-velocity]")
{
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::As1);
    const int shift = GENERATE(0, 12);
    const int trackVelocity = GENERATE(0, 94);
    Fx f;
    f.track().type = type;
    f.track().midi.velocity = trackVelocity;
    if (shift != 0)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, shift}});
    using model::LockSlot;
    for (int i = 0; i < 4; ++i)
    {
        f.step(i);
        f.pattern().cells[0][static_cast<std::size_t>(i)].velocity = 127;
    }
    f.pattern().setLock({0, 0, LockSlot::MidiNote, 53.0});
    f.pattern().setLock({0, 0, LockSlot::MidiVelocity, 100.0});
    f.pattern().setLock({1, 0, LockSlot::MidiNote, 54.0});
    f.pattern().setLock({1, 0, LockSlot::MidiVelocity, 100.0});
    f.pattern().setLock({2, 0, LockSlot::MidiNote, 89.0});
    f.pattern().setLock({2, 0, LockSlot::Note2, 7.0});
    f.pattern().setLock({2, 0, LockSlot::MidiVelocity, 0.0});
    f.pattern().setLock({3, 0, LockSlot::MidiNote, 89.0}); // no velocity lock
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
    const auto on = f.ons();
    REQUIRE(on.size() == 3);
    CHECK(on[0].bytes[1] == 53 + shift);
    CHECK(on[0].bytes[2] == 100);
    CHECK(on[1].bytes[1] == 54 + shift);
    CHECK(on[1].bytes[2] == 100);
    CHECK(on[2].bytes[1] == 89 + shift);
    CHECK(on[2].bytes[2] == (trackVelocity == 0 ? 127 : trackVelocity));
    CHECK(std::abs(static_cast<double>(on[2].frame - f.start) - 3.0 * kSps) <= 1.0);
}

TEST_CASE("MIDI FX out: a MIDI track without MIDI FX keeps the direct path", "[midifx][midi]")
{
    Fx f;
    f.install();
    f.r.press(0, 5);
    f.r.blocks(1);
    CHECK(f.r.e->midiFx().routed() == 0);
    const auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].frame == 5);
    CHECK(on[0].bytes[1] == 60);
}

TEST_CASE("MIDI tracks: a VELOCITY OFF step silences the whole chord before MIDI FX", "[midi][velocity]")
{
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::As1);
    const bool chain = GENERATE(false, true);
    CAPTURE(static_cast<int>(type), chain);
    Fx f;
    f.track().type = type;
    f.track().midi.notes[1] = 7;
    if (chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    for (int step : {0, 1, 2})
    {
        f.step(step);
        f.pattern().cells[0][static_cast<std::size_t>(step)].velocity = 47;
    }
    f.pattern().setLock({0, 0, model::LockSlot::MidiVelocity, 1.0});
    f.pattern().setLock({1, 0, model::LockSlot::MidiVelocity, 0.0});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
    const auto ons = f.ons();
    const std::size_t voices = type == model::TrackType::As1 ? 1 : 2;
    REQUIRE(ons.size() == 2 * voices);
    for (std::size_t i = 0; i < voices; ++i)
    {
        CHECK(ons[i].bytes[2] == 1);
        CHECK(ons[voices + i].bytes[2] == 100); // no lock, track default
        CHECK(ons[voices + i].frame == Catch::Approx(2 * kSps).margin(1));
    }
    CHECK(ons.front().bytes[1] == (chain ? 72 : 60));
}

TEST_CASE("MIDI FX out: NOTE ECHO on a MIDI track sends the repeats on the grid, each with its LENGTH", "[midifx][midi]")
{
    Fx f;
    f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 3}, {fxp::echo::Pitch, 12}}); // 1/16, 3 repeats, 25 %
    f.install();
    f.r.press(0, 0, 100);
    f.r.blocks(400);
    const auto on = f.ons();
    REQUIRE(on.size() == 4);
    const int vel[] = {100, 75, 56, 42};
    for (int i = 0; i < 4; ++i)
    {
        const auto& s = on[static_cast<std::size_t>(i)];
        CHECK(std::abs(s.frame - static_cast<std::int64_t>(i * kSps)) <= 1);
        CHECK(s.bytes[1] == 60 + 12 * i);
        CHECK(s.bytes[2] == vel[i]);
    }
    // Each repeat ends after the track's LENGTH (1 step).
    std::vector<miditest::Sent> offs = f.r.sent(0x80);
    for (const auto& s : f.r.sent(0x90))
        if (s.bytes[2] == 0)
            offs.push_back(s);
    REQUIRE(offs.size() == 4);
}

TEST_CASE("MIDI FX out: ARP over a looping pattern plays one note per 1/16, across every pass boundary", "[midifx][midi]")
{
    Fx f;
    f.track().midi.length = 4.0; // the step lasts the whole 4-step pass
    f.pattern().length = 4;
    f.step(0);
    f.slot(0, fxp::Type::Arp, {{fxp::arp::Octaves, 2}});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(16.5 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    REQUIRE(on.size() == 17); // 4 passes of 4 steps, and the first tick of the fifth
    for (std::size_t i = 1; i < on.size(); ++i)
    {
        CAPTURE(i);
        CHECK(std::abs(static_cast<double>(on[i].frame - on[i - 1].frame) - kSps) <= 1.0);
        CHECK(on[i].bytes[1] == (i % 2 == 0 ? 60 : 72)); // two octaves of the one note
    }
}

TEST_CASE("MIDI FX out: a pattern change keeps the ARP grid", "[midifx][midi]")
{
    Fx f;
    f.track().midi.length = 4.0;
    f.pattern(0).length = 4;
    f.pattern(1).length = 4;
    f.step(0, 0, 0);
    f.step(0, 0, 1);
    f.pattern(1).setLock({0, 0, model::LockSlot::MidiNote, 67.0, model::LockChange::Revert});
    f.slot(0, fxp::Type::Arp, {});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(2.5 * kSps / engine::kBlockFrames));
    f.r.e->switcher().request(0, 1); // the next pattern at the pass end
    f.r.blocks(static_cast<int>(std::ceil(10.0 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    REQUIRE(on.size() >= 10);
    bool sixtySeven = false;
    for (std::size_t i = 1; i < on.size(); ++i)
    {
        CAPTURE(i);
        CHECK(std::abs(static_cast<double>(on[i].frame - on[i - 1].frame) - kSps) <= 1.0);
        sixtySeven = sixtySeven || on[i].bytes[1] == 67;
    }
    CHECK(sixtySeven);
}

TEST_CASE("MIDI FX out: a negative SHIFT plays the steps early, a pattern's MIDI FX OFF plays them dry", "[midifx][midi]")
{
    Fx f;
    f.pattern().length = 4;
    f.step(1);
    f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, -12}});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(4.0 * kSps / engine::kBlockFrames)));
    auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(std::abs(on[0].frame - (f.start + static_cast<std::int64_t>(0.5 * kSps))) <= 1);

    Fx d;
    d.pattern().length = 4;
    d.step(1);
    d.pattern().midiFxOff[0] = true;
    d.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, -12}});
    d.slot(1, fxp::Type::Pitch, {{fxp::pitch::Transpose, 7}});
    d.install();
    d.play();
    d.r.blocks(static_cast<int>(std::ceil(4.0 * kSps / engine::kBlockFrames)));
    on = d.ons();
    REQUIRE(on.size() == 1);
    CHECK(std::abs(on[0].frame - (d.start + static_cast<std::int64_t>(kSps))) <= 1); // on the grid
    CHECK(on[0].bytes[1] == 60);                         // no PITCH either
    d.r.clear();
    d.r.press(0, 0);
    d.r.blocks(1);
    on = d.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 67); // a pad still goes through the MIDI FX
}

TEST_CASE("MIDI FX out: a PLUGIN track's PATTERN OFF step ends on time: a later SHIFT does not hold it longer",
          "[midifx][midi][plugin]")
{
    // The step's On and Off as the instrument gets them, with SHIFT +12 ticks in the slot or with no MIDI FX at all.
    const auto played = [](bool shift) {
        Fx d;
        d.track().type = model::TrackType::Plugin;
        d.pattern().length = 4;
        d.step(1);
        d.pattern().midiFxOff[0] = true;
        if (shift)
            d.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, 12}}); // half a step later, for what goes through it
        Recorder rec(*d.r.e);
        d.install();
        d.r.e->setInstrument(0, 0, &rec);
        d.play();
        d.r.blocks(static_cast<int>(std::ceil(3.5 * kSps / engine::kBlockFrames)));
        const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
        d.r.e->setInstrument(0, 0, nullptr);
        REQUIRE(ons.size() == 1);
        REQUIRE(offs.size() == 1);
        CHECK(offs[0].e.noteId == ons[0].e.noteId);
        return std::pair {ons[0].frame - d.start, offs[0].frame - d.start};
    };
    const auto plain = played(false), dry = played(true);
    CHECK(dry.first == plain.first);   // the step, on the grid
    CHECK(dry.second == plain.second); // and its Off, after its own gate
}

TEST_CASE("MIDI FX out: STOP drops the queued notes and ends what sounds", "[midifx][midi]")
{
    Fx f;
    f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 6}, {fxp::echo::Repeats, 8}, {fxp::echo::Feedback, 5}});
    f.install();
    f.play();
    f.r.blocks(2);
    f.r.press(0, 0);
    f.r.blocks(static_cast<int>(2.5 * kSps / engine::kBlockFrames)); // the note and one echo
    REQUIRE(f.ons().size() == 2);
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    const auto sentBefore = f.ons().size();
    f.r.blocks(static_cast<int>(10 * kSps / engine::kBlockFrames));
    CHECK(f.ons().size() == sentBefore); // the other seven never come
    CHECK(f.r.e->midiFx().chain(0).pending() == false);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: REC records the pads as played, never the chain's notes", "[midifx][midi]")
{
    Fx f;
    f.pattern().length = 16;
    f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 3}});
    f.install();
    f.r.e->sequencer().setRecordArmed(true);
    f.play();
    f.r.blocks(4);
    engine::notes::LiveNote n;
    n.pad = 0;
    n.track = 0;
    n.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(5 * kSps / engine::kBlockFrames));
    CHECK(f.ons().size() == 4);
    CHECK(f.r.events(engine::EngineEvent::Kind::RecordedHit).size() == 1);
}

TEST_CASE("MIDI FX out: MASTER KEY reaches the scale-aware effects", "[midifx][midi]")
{
    Fx f;
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 1}, {fxp::pitch::Scale, 1}});
    f.install();
    REQUIRE(engine::bridge::applyParam(*f.r.e, params::ParamId::ProjectMasterKey, base::Scope::project(), 16.0f)); // 8B · C
    f.r.press(0, 0);
    f.r.blocks(1);
    auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 62); // C → D, one degree of C major
    REQUIRE(engine::bridge::applyParam(*f.r.e, params::ParamId::ProjectMasterKey, base::Scope::project(), 0.0f));
    f.r.clear();
    f.r.press(0, 0);
    f.r.blocks(1);
    on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 61); // no key: a semitone
}

TEST_CASE("MIDI FX out: a PLUGIN track's chain notes reach its instrument, each ended, the step's own Off replaced",
          "[midifx][midi][plugin]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.pattern().length = 4;
    f.step(0);
    f.slot(0, fxp::Type::Ratchet, {{fxp::ratchet::Repeats, 2}, {fxp::ratchet::Span, 1}});
    f.slot(1, fxp::Type::Pitch, {{fxp::pitch::Transpose, -12}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(3.0 * kSps / engine::kBlockFrames)));
    const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].e.semitones == -12);
    CHECK(std::abs(ons[1].frame - ons[0].frame - static_cast<std::int64_t>(kSps / 2)) <= 1);
    REQUIRE(offs.size() == 2); // one per hit, the sequencer's own Off swallowed
    for (const auto& o : offs)
    {
        CHECK(o.e.semitones == -12);
        bool paired = false;
        for (const auto& n : ons)
            paired = paired || n.e.noteId == o.e.noteId;
        CHECK(paired);
    }
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("MIDI FX out: a PLUGIN track's held live note through ARP, released by its Off", "[midifx][midi][plugin]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().triggerMode = model::TriggerMode::Gate;
    f.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 50}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::notes::LiveNote n;
    n.pad = 0;
    n.track = 0;
    n.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
    n.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(3.0 * kSps / engine::kBlockFrames));
    const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
    CHECK(ons.size() == 4); // ticks 0, 1, 2, 3 while held, none after the release
    CHECK(offs.size() == ons.size());
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("MIDI FX out: a MIDI IN key on a MIDI track plays through its chain once; its Off ends it, chain or not",
          "[midifx][midi][midi-in-tracks]")
{
    const bool removeChain = GENERATE(false, true);
    CAPTURE(removeChain);
    Fx f;
    f.track().midi.notes[0] = 48; // key 64 plays 52 …
    f.track().midi.velocity = 110; // … at the key's own velocity (VELOCITY belongs to steps and pads) …
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}); // … and the chain plays it an octave up
    f.install();
    f.r.blocks(1);
    f.r.clear();
    const auto key = [&f](int vel) {
        f.r.in(f.r.frame() + 1, {static_cast<std::uint8_t>(vel > 0 ? 0x90 : 0x80), 64, static_cast<std::uint8_t>(vel)});
    };
    key(90);
    f.r.blocks(2);
    const auto on = f.ons();
    REQUIRE(on.size() == 1); // the chain's note only, never the key's direct one as well
    CHECK(on[0].bytes[1] == 64);
    CHECK(on[0].bytes[2] == 90);
    f.r.blocks(static_cast<int>(2.0 * kSps / engine::kBlockFrames));
    CHECK(f.r.sent(0x80).empty()); // held while the key is
    if (removeChain) // the chain goes while the key is down: the key's Off must still end the chain's note
    {
        f.track().midiFx[0] = {};
        f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
        f.r.blocks(2);
        REQUIRE(f.r.e->midiFx().routed() == 0);
    }
    key(0);
    f.r.blocks(2);
    const auto off = f.r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(off[0].bytes[1] == 64);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: a PLUGIN track's PATTERN OFF steps and their repeats end on the instrument, past an ARP",
          "[midifx][midi][plugin]")
{
    const int retrig = GENERATE(0, 2);
    CAPTURE(retrig);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.pattern().length = 4;
    f.step(1);
    if (retrig > 1)
        f.track().seq.retriggerCount = retrig; // RETRIGGER: the step's repeats
    f.pattern().midiFxOff[0] = true;
    f.slot(0, fxp::Type::Arp); // it would hold the step and drop its Off
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(3.0 * kSps / engine::kBlockFrames)));
    const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
    REQUIRE(ons.size() == static_cast<std::size_t>(retrig > 1 ? retrig : 1)); // the step (and its repeat), dry
    REQUIRE(offs.size() == ons.size());                                       // each with its own Off
    for (const auto& n : ons)
    {
        bool paired = false;
        for (const auto& o : offs)
            paired = paired || (o.e.noteId == n.e.noteId && o.frame > n.frame);
        CHECK(paired);
    }
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("MIDI FX out: a held key ends when let go after its slot became ARP", "[midifx][midi][midi-in-tracks]")
{
    Fx f;
    f.slot(0, fxp::Type::Velocity);
    f.install();
    f.r.blocks(1);
    f.r.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    f.r.blocks(2);
    REQUIRE(f.ons().size() == 1);
    f.slot(0, fxp::Type::Arp); // a scene switch to a scene with ARP does the same
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(2);
    CHECK(f.r.sent(0x80).size() == 1);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: a key let go while its SHIFTed start waits plays once, as long as it was held, and ends",
          "[midifx][midi][midi-in-tracks]")
{
    const int how = GENERATE(0, 1, 2); // SHIFT to 0, the slot bypassed, another effect in the slot
    CAPTURE(how);
    Fx f;
    f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, 24}}); // one step later
    f.install();
    f.r.blocks(1);
    f.r.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    f.r.blocks(2);
    REQUIRE(f.ons().empty()); // it waits a step
    if (how == 0)
        f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, 0}});
    else if (how == 1)
        f.track().midiFx[0].bypass = true;
    else
        f.slot(0, fxp::Type::Velocity);
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(static_cast<int>(std::ceil(2.0 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    const auto off = f.r.sent(0x80);
    REQUIRE(on.size() == 1);
    REQUIRE(off.size() == 1);
    CHECK(off[0].frame - on[0].frame == Catch::Approx(4 * engine::kBlockFrames).margin(engine::kBlockFrames));
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: a negative SHIFT adds to a negative OFF SET; the step still plays, that much early",
          "[midifx][midi]")
{
    Fx f;
    f.pattern().length = 4;
    f.step(2);
    f.track().seq.offset = -24;                              // half a step early …
    f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, -24}}); // … and one more step
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(3.5 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(std::abs(on[0].frame - (f.start + static_cast<std::int64_t>(0.5 * kSps))) <= 1);
}

TEST_CASE("MIDI FX out: OUT NOTE/CC off or no output port ends a key's held chain note", "[midifx][midi][midi-in-tracks]")
{
    const bool noPort = GENERATE(false, true);
    CAPTURE(noPort);
    Fx f;
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    f.install();
    f.r.blocks(1);
    f.r.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    f.r.blocks(2);
    REQUIRE(f.ons().size() == 1);
    if (noPort)
        f.r.e->midi().setUnitOutPorts(0);
    else
        f.r.e->midi().setEnable(true, engine::midi_rt::Enable::NoteCc, false);
    f.r.blocks(2);
    CHECK(f.r.sent(0x80).size() == 1);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: a track exchange moves a chain's queued notes and a held key's chain with its track",
          "[midifx][midi][track-exchange]")
{
    const bool held = GENERATE(false, true);
    CAPTURE(held);
    Fx f;
    f.track(1).type = model::TrackType::Midi;
    f.track(1).midi.length = 1.0;
    if (held)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}); // a MIDI IN key held through PITCH
    else
        f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 6}, {fxp::echo::Repeats, 3}}); // a pad's echoes still to come
    f.install();
    f.play();
    f.r.blocks(2);
    f.r.clear();
    if (held)
        f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    else
        f.r.press(0, 0);
    f.r.blocks(2);
    REQUIRE(f.ons().size() == 1);
    CHECK((f.ons()[0].bytes[0] & 0x0F) == 0); // track 1's channel
    if (!held)
        REQUIRE(f.r.e->midiFx().chain(0).pending());

    // What the bridge applies (bridge/TrackExchange.h): the engine's exchange, then the scene's new image.
    std::swap(f.track(0), f.track(1));
    f.r.e->exchangeTracks(0, 0, 1);
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(1);
    if (!held)
    {
        CHECK(f.r.e->midiFx().chain(1).pending()); // the echoes go on from where the track now is …
        CHECK_FALSE(f.r.e->midiFx().chain(0).pending());
    }
    else
    {
        auto& mixer = f.r.e->mixer(); // the track now in the first place goes silent: the moved key is not its note
        auto strip = mixer.strip(0, 0);
        strip.mute = true;
        mixer.setStrip(0, 0, strip, 0);
        f.r.blocks(2);
        CHECK(f.r.sent(0x80).empty());
        f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    }
    f.r.blocks(static_cast<int>(std::ceil(12.0 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    if (held)
    {
        REQUIRE(f.r.sent(0x80).size() == 1); // … and the key's Off goes through the chain that started its note
        CHECK(f.r.sent(0x80)[0].bytes[1] == on[0].bytes[1]);
    }
    else
    {
        REQUIRE(on.size() == 4);
        for (std::size_t i = 1; i < on.size(); ++i)
            CHECK((on[i].bytes[0] & 0x0F) == 1); // … on the channel of the place it moved to
    }
    CHECK(f.r.e->midi().out().soundingCount() == 0);
    CHECK_FALSE(f.r.e->midiFx().chain(0).pending());
    CHECK_FALSE(f.r.e->midiFx().chain(1).pending());
}

TEST_CASE("MIDI FX out: a track exchange ends a PLUGIN chain note on the instrument that moved with its track",
          "[midifx][midi][plugin][track-exchange]")
{
    Fx f;
    f.track(0).type = model::TrackType::Plugin;
    f.track(1).type = model::TrackType::Plugin;
    f.pattern().length = 4;
    f.step(0);
    f.slot(0, fxp::Type::Ratchet, {{fxp::ratchet::Repeats, 2}, {fxp::ratchet::Span, 1}});
    Recorder a(*f.r.e), b(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &a);
    f.r.e->setInstrument(0, 1, &b);
    f.play();
    f.r.blocks(2);
    REQUIRE(a.of(NoteKind::On).size() == 1); // the first hit sounds; the chain ends it after its length
    REQUIRE(a.of(NoteKind::Off).empty());

    std::swap(f.track(0), f.track(1));
    f.r.e->exchangeTracks(0, 0, 1);
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(static_cast<int>(0.9 * kSps / engine::kBlockFrames)); // up to the next step
    const auto ons = a.of(NoteKind::On), offs = a.of(NoteKind::Off);
    REQUIRE(ons.size() == 2); // the second hit, from the chain that moved
    for (const auto& n : ons)
    {
        bool paired = false;
        for (const auto& o : offs)
            paired = paired || (o.e.noteId == n.e.noteId && o.frame > n.frame);
        CHECK(paired);
    }
    CHECK(b.got.empty()); // the other track's instrument gets none of it
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(0, 1, nullptr);
}

TEST_CASE("MIDI FX out: a MIDI IN key on a PLUGIN track plays its ARP while held, across a scene switch too",
          "[midifx][midi][plugin][keyboard]")
{
    const bool switchScene = GENERATE(false, true);
    CAPTURE(switchScene);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 50}});
    Recorder rec(*f.r.e), next(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    if (switchScene) // scene 2 has the same PLUGIN track with the same ARP: the chain's state goes on
    {
        f.p->scenes[1].tracks[0] = f.p->scenes[0].tracks[0];
        f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 1, f.r.e->fx()));
        f.r.e->setInstrument(1, 0, &next);
    }
    const auto ticks = [&f](double n) { f.r.blocks(static_cast<int>(n * kSps / engine::kBlockFrames)); };
    const auto key = [&f](int vel) {
        f.r.in(f.r.frame() + 1, {static_cast<std::uint8_t>(vel > 0 ? 0x90 : 0x80), 64, static_cast<std::uint8_t>(vel)});
    };
    key(90);
    ticks(1.5);
    if (switchScene)
    {
        f.r.e->switcher().request(1, 0); // stopped: immediate
        f.r.blocks(1);
        REQUIRE(f.r.e->switcher().state().scene == 1);
    }
    const auto before = rec.of(NoteKind::On).size(); // the first instrument's notes when its scene was left
    ticks(2.0);
    const auto played = rec.of(NoteKind::On).size() + next.of(NoteKind::On).size();
    CHECK(played >= 3); // a note per tick while the key is down
    if (switchScene)
        CHECK(! next.of(NoteKind::On).empty()); // the held key plays the scene's instrument
    else
        CHECK(rec.of(NoteKind::On).front().e.semitones == 4); // key 64
    key(0);
    ticks(1.0); // the last note's gate ends
    const auto after = rec.of(NoteKind::On).size() + next.of(NoteKind::On).size();
    ticks(3.0);
    CHECK(rec.of(NoteKind::On).size() + next.of(NoteKind::On).size() == after); // let go: the ARP stops
    // … and nothing is left sounding: every note an instrument got has its own Off there (the note that sounded at
    // the switch ended with the scene on the instrument left: allNotesOff; its Off finds nothing on the new one).
    const auto allEnded = [](const Recorder& r) {
        const auto offs = r.of(NoteKind::Off);
        for (const auto& on : r.of(NoteKind::On))
            if (std::none_of(offs.begin(), offs.end(), [&](const auto& off) { return off.e.noteId == on.e.noteId; }))
                return false;
        return true;
    };
    CHECK(allEnded(next));
    if (switchScene) // the instrument left ended with its scene (allNotesOff) and plays nothing more
    {
        CHECK(rec.allOffs > 0);
        CHECK(rec.of(NoteKind::On).size() == before);
    }
    else
        CHECK(allEnded(rec));
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(1, 0, nullptr);
}

// ---- a PLUGIN track's notes: NOTE … NOTE4, VELOCITY and LENGTH per step, as a MIDI track's ----
namespace
{
// Every On of `r` has an Off of its own noteId at the same pitch, `frames` later (0 = any time after it).
bool endedOnKey(const Recorder& r, std::int64_t frames = 0)
{
    const auto offs = r.of(NoteKind::Off);
    for (const auto& on : r.of(NoteKind::On))
    {
        const auto same = [&](const auto& o) { return o.e.noteId == on.e.noteId; };
        const auto off = std::find_if(offs.begin(), offs.end(), same);
        if (off == offs.end() || off->e.semitones != on.e.semitones || off->frame < on.frame ||
            (frames > 0 && std::llabs(off->frame - on.frame - frames) > 2))
            return false;
    }
    return true;
}
std::vector<int> pitches(const std::vector<Recorder::Got>& v)
{
    std::vector<int> p;
    for (const auto& g : v)
        p.push_back(60 + g.e.semitones);
    return p;
}
} // namespace

TEST_CASE("PLUGIN velocity controls playback before MIDI FX while REC keeps pad and key strengths", "[midi][velocity]")
{
    const bool sensitive = GENERATE(true, false);
    const bool chain = GENERATE(false, true);
    CAPTURE(sensitive, chain);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    REQUIRE(f.track().ampEnv.velocitySensitive);
    if (! sensitive)
        f.track().ampEnv.velocitySensitive = false;
    if (chain)
        f.slot(0, fxp::Type::Velocity, {{fxp::velocity::Offset, -10}});
    f.step(0);
    f.pattern().cells[0][0].velocity = 72;
    f.pattern().setLock({0, 0, model::LockSlot::Note2, 7.0});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.r.e->sequencer().setRecordArmed(true);
    f.play();
    f.r.blocks(4);
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.velocity = 40;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(2);
    pad.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.in(f.r.frame() + 1, {0x90, 65, 113});
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 65, 0});
    f.r.blocks(2);
    const auto ons = rec.of(NoteKind::On);
    const auto heard = [&](int v) { return (sensitive ? v : 127) - (chain ? 10 : 0); };
    REQUIRE(ons.size() == 4);
    CHECK(ons[0].e.velocity == heard(72));
    CHECK(ons[1].e.velocity == heard(72));
    CHECK(ons[2].e.velocity == heard(40));
    CHECK(ons[3].e.velocity == heard(113));
    const auto hits = f.r.events(engine::EngineEvent::Kind::RecordedHit);
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].value == 40);
    CHECK(hits[1].value == 113);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's step plays its NOTE and chord at its own velocity, each note ended on its key after LENGTH",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[0] = 62; // NOTE: D4, for a step without a NOTE of its own
    f.track().midi.velocity = 55; // a MIDI track's VELOCITY: not a PLUGIN track's
    f.track().seq.transpose = 1;
    f.step(0);
    f.pattern().cells[0][0].velocity = 77;
    f.step(2);
    f.pattern().setLock({2, 0, model::LockSlot::MidiNote, 72.0}); // C5 with a major third and a fifth
    f.pattern().setLock({2, 0, model::LockSlot::Note2, 4.0});
    f.pattern().setLock({2, 0, model::LockSlot::Note3, 7.0});
    f.pattern().setLock({2, 0, model::LockSlot::MidiLength, 0.5});
    f.step(4);
    f.pattern().cells[0][4].velocity = 90;
    f.pattern().setLock({4, 0, model::LockSlot::MidiVelocity, 33.0}); // a MIDI track's lock: the step's own plays
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(6.5 * kSps / engine::kBlockFrames));
    const auto ons = rec.of(NoteKind::On);
    REQUIRE(ons.size() == 5);
    CHECK(pitches(ons) == std::vector<int> {63, 73, 77, 80, 63}); // each moved by TRANSPOSE
    CHECK(ons[0].e.velocity == 77); // the step's own
    CHECK(ons[1].e.velocity == 100);
    CHECK(ons[3].e.velocity == 100);
    CHECK(ons[4].e.velocity == 90);
    CHECK(ons[1].e.noteId < 0x40000000);                           // NOTE: the trigger's own id,
    CHECK(static_cast<std::uint32_t>(ons[2].e.noteId) >= 0x60000000u); // NOTE2–4: apart from the chain's ids too
    CHECK(ons[1].frame == ons[2].frame);
    CHECK(ons[1].frame == ons[3].frame);
    for (std::size_t i = 0; i < ons.size(); ++i)
        for (std::size_t j = 0; j < i; ++j)
            CHECK(ons[i].e.noteId != ons[j].e.noteId);
    CHECK(endedOnKey(rec));
    const auto offs = rec.of(NoteKind::Off);
    REQUIRE(offs.size() == 5);
    const auto endOf = [&](const Recorder::Got& on) {
        return std::find_if(offs.begin(), offs.end(), [&](const auto& o) { return o.e.noteId == on.e.noteId; })->frame;
    };
    CHECK(endOf(ons[0]) - ons[0].frame == Catch::Approx(kSps).margin(2));       // LENGTH 1 step
    CHECK(endOf(ons[1]) - ons[1].frame == Catch::Approx(0.5 * kSps).margin(2)); // its LENGTH lock, all three
    CHECK(endOf(ons[2]) == endOf(ons[1]));
    CHECK(endOf(ons[3]) == endOf(ons[1]));
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's pads play the track's chord while held; a MIDI IN key plays its own pitch alone",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 7; // NOTE2: a fifth above NOTE
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.track = 0;
    pad.velocity = 80;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(4);
    auto ons = rec.of(NoteKind::On);
    REQUIRE(ons.size() == 2);
    CHECK(pitches(ons) == std::vector<int> {60, 67});
    CHECK(ons[0].e.velocity == 80);
    CHECK(rec.of(NoteKind::Off).empty()); // held
    CHECK(f.r.e->sources().pluginNotesHeld() == 2);
    pad.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(2);
    CHECK(rec.of(NoteKind::Off).size() == 2);
    CHECK(endedOnKey(rec));
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);

    rec.got.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 70}); // a keyboard's E4
    f.r.blocks(2);
    ons = rec.of(NoteKind::On);
    REQUIRE(ons.size() == 1); // no chord
    CHECK(pitches(ons) == std::vector<int> {64});
    CHECK(ons[0].e.velocity == 70);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(2);
    CHECK(endedOnKey(rec));

    rec.got.clear();
    REQUIRE(f.r.e->router().pushLive([&] { pad.velocity = 80; return pad; }()));
    f.r.blocks(2);
    REQUIRE(f.r.e->sources().pluginNotesHeld() == 2);
    f.r.in(f.r.frame() + 1, {0xB0, 123, 0}); // ALL NOTES OFF: the instrument ends them, nothing is left remembered
    f.r.blocks(2);
    CHECK(rec.of(NoteKind::AllOff).size() == 1);
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's chord goes through its MIDI FX chain: a step's by its LENGTH, a pad's while held",
          "[midifx][midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 4; // NOTE2: a major third
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}); // the chain plays everything an octave up
    Recorder rec(*f.r.e);
    SECTION("a step")
    {
        f.track().ampEnv.velocitySensitive = false;
        f.step(1);
        f.pattern().cells[0][1].velocity = 36;
        f.pattern().setLock({1, 0, model::LockSlot::MidiNote, 65.0});
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
        const auto ons = rec.of(NoteKind::On);
        REQUIRE(ons.size() == 2);
        CHECK(pitches(ons) == std::vector<int> {77, 81});
        CHECK(ons[0].e.velocity == 127);
        CHECK(ons[1].e.velocity == 127);
        CHECK(f.pattern().cells[0][1].velocity == 36);
        CHECK(endedOnKey(rec, std::llround(kSps)));
    }
    SECTION("a pad")
    {
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        engine::notes::LiveNote pad;
        pad.pad = 0;
        pad.track = 0;
        pad.velocity = 100;
        REQUIRE(f.r.e->router().pushLive(pad));
        f.r.blocks(8);
        REQUIRE(rec.of(NoteKind::On).size() == 2);
        CHECK(pitches(rec.of(NoteKind::On)) == std::vector<int> {72, 76});
        CHECK(rec.of(NoteKind::Off).empty());
        pad.velocity = 0;
        REQUIRE(f.r.e->router().pushLive(pad));
        f.r.blocks(4);
        CHECK(rec.of(NoteKind::Off).size() == 2);
        CHECK(endedOnKey(rec));
    }
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("Notes nothing ends cannot use up a PLUGIN track's room: the oldest end, the other tracks play on",
          "[midi][plugin][keyboard]")
{
    using Bank = engine::sources::SourceBank;
    Fx f;
    f.track(0).type = model::TrackType::Plugin;
    f.track(1).type = model::TrackType::Plugin;
    Recorder rec(*f.r.e), other(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.r.e->setInstrument(0, 1, &other);
    engine::notes::LiveNote held; // track 2 holds a pad all along
    held.pad = 1;
    held.track = 1;
    held.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(held));
    f.r.blocks(1);
    REQUIRE(other.of(NoteKind::On).size() == 1);
    // One-note hits that nothing ends (the touch strip's REPEAT), more than the track remembers.
    constexpr int kHits = Bank::kPluginNotesPerTrack + 8;
    for (int i = 0; i < kHits; ++i)
    {
        f.r.press(0, 0, 100, engine::notes::NoteSource::Repeat);
        f.r.blocks(1);
    }
    CHECK(rec.of(NoteKind::On).size() == static_cast<std::size_t>(kHits)); // every hit played
    CHECK(rec.of(NoteKind::Off).size() == 8);                              // the eight oldest ended
    CHECK(f.r.e->sources().pluginNotesHeld() == Bank::kPluginNotesPerTrack + 1);
    // A four-note chord now needs the room of four of them.
    f.track(0).midi.notes[1] = 3;
    f.track(0).midi.notes[2] = 7;
    f.track(0).midi.notes[3] = 10;
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.press(0, 0, 100, engine::notes::NoteSource::Repeat);
    f.r.blocks(1);
    const auto ons = rec.of(NoteKind::On);
    const auto offs = rec.of(NoteKind::Off);
    REQUIRE(ons.size() == static_cast<std::size_t>(kHits) + 4);
    CHECK(pitches({ons.end() - 4, ons.end()}) == std::vector<int> {60, 63, 67, 70});
    REQUIRE(offs.size() == 12);
    for (std::size_t i = 0; i < ons.size(); ++i) // exactly the twelve oldest ended, each on its own id and key
    {
        const auto same = [&](const auto& o) { return o.e.noteId == ons[i].e.noteId; };
        const auto off = std::find_if(offs.begin(), offs.end(), same);
        CHECK((off != offs.end()) == (i < offs.size()));
        if (off != offs.end())
            CHECK(off->e.semitones == ons[i].e.semitones);
    }
    CHECK(f.r.e->sources().pluginNotesHeld() == Bank::kPluginNotesPerTrack + 1);
    CHECK(other.of(NoteKind::Off).empty()); // track 2's held pad was never touched …
    held.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(held));
    f.r.blocks(1);
    CHECK(endedOnKey(other)); // … and its lift still ends it
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(0, 1, nullptr);
}

TEST_CASE("A PLUGIN track's held chord ends when its MIDI FX chain comes or goes under it",
          "[midifx][midi][plugin][keyboard]")
{
    const bool chainFirst = GENERATE(false, true);
    CAPTURE(chainFirst);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 4;
    f.track().midi.notes[2] = 7;
    if (chainFirst)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    // A key on CH1 from a keyboard would do; a pad holds a chord (a key plays alone).
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.track = 0;
    pad.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(4);
    REQUIRE(rec.of(NoteKind::On).size() == 3);
    CHECK(rec.of(NoteKind::Off).empty());
    CHECK(f.r.e->sources().pluginNotesHeld() == (chainFirst ? 0 : 3)); // the chain's notes are the engine's to end
    if (chainFirst) // the chain goes while the pad is down
        f.track().midiFx[0] = {};
    else // … or comes
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(4);
    CHECK(rec.of(NoteKind::Off).size() == 3); // all three, the pad's lift could no longer reach them …
    CHECK(endedOnKey(rec));                   // … each on its own key
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    pad.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(4);
    CHECK(rec.of(NoteKind::On).size() == 3);  // the lift starts nothing
    CHECK(rec.of(NoteKind::Off).size() == 3); // … and ends nothing twice
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's chain going does not cut a step's note short; STOP keeps a held chord's Offs to come",
          "[midifx][midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 7;
    f.track().midi.length = 2.0;
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    Recorder rec(*f.r.e);
    SECTION("a step's timed notes")
    {
        f.step(0);
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        f.r.blocks(static_cast<int>(0.5 * kSps / engine::kBlockFrames));
        REQUIRE(rec.of(NoteKind::On).size() == 2);
        f.track().midiFx[0] = {}; // the chain goes half a step into a two-step note
        f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
        f.r.blocks(4);
        CHECK(rec.of(NoteKind::Off).empty()); // not cut
        f.r.blocks(static_cast<int>(2.0 * kSps / engine::kBlockFrames));
        CHECK(endedOnKey(rec, std::llround(2.0 * kSps))); // each ends when its LENGTH is over
    }
    SECTION("a pad held through STOP")
    {
        f.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 50}});
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        engine::notes::LiveNote pad;
        pad.pad = 0;
        pad.track = 0;
        pad.velocity = 100;
        REQUIRE(f.r.e->router().pushLive(pad));
        f.r.blocks(static_cast<int>(2.5 * kSps / engine::kBlockFrames));
        f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
        f.r.blocks(4);
        pad.velocity = 0;
        REQUIRE(f.r.e->router().pushLive(pad)); // the lift ends both of the chord's notes in the chain
        f.r.blocks(static_cast<int>(1.0 * kSps / engine::kBlockFrames));
        const auto after = rec.of(NoteKind::On).size();
        f.r.blocks(static_cast<int>(4.0 * kSps / engine::kBlockFrames));
        CHECK(rec.of(NoteKind::On).size() == after); // nothing goes on arpeggiating
    }
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A MIDI IN key on a PLUGIN track plays from the track's NOTE, and its poly pressure goes where it sounds",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track(0).type = model::TrackType::Plugin;
    f.track(0).midi.notes[0] = 48; // an octave down: key 60 sounds C3
    f.track(3).type = model::TrackType::Plugin;
    f.track(3).midi.notes[0] = 67; // a fifth up
    Recorder low(*f.r.e), high(*f.r.e);
    f.install();
    f.r.midi().setInChannel(3, 1); // both listen on CH1
    f.r.e->setInstrument(0, 0, &low);
    f.r.e->setInstrument(0, 3, &high);
    f.r.in(f.r.frame() + 1, {0x90, 64, 70});
    f.r.blocks(2);
    REQUIRE(low.of(NoteKind::On).size() == 1);
    REQUIRE(high.of(NoteKind::On).size() == 1);
    CHECK(pitches(low.of(NoteKind::On)) == std::vector<int> {52});
    CHECK(pitches(high.of(NoteKind::On)) == std::vector<int> {71});
    f.r.in(f.r.frame() + 1, {0xA0, 64, 99});
    f.r.in(f.r.frame() + 2, {0xA0, 5, 98});   // would sound below 0 on the first: only the second has it (12)
    f.r.in(f.r.frame() + 3, {0xA0, 125, 97}); // … above 127 on the second: only the first has it (113)
    f.r.blocks(2);
    const auto keys = [](const Recorder& r) {
        std::vector<int> v;
        for (const auto& g : r.of(NoteKind::PolyPressure))
            v.push_back(g.e.key);
        return v;
    };
    CHECK(keys(low) == std::vector<int> {52, 113});
    CHECK(keys(high) == std::vector<int> {71, 12});
    CHECK(low.of(NoteKind::PolyPressure)[0].e.velocity == 99);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(2);
    CHECK(endedOnKey(low));
    CHECK(endedOnKey(high));
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(0, 3, nullptr);
}

TEST_CASE("A PLUGIN note ended for want of room, or by a chain coming, ends on the channel it was played on",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track(1).type = model::TrackType::Plugin; // track 2: CH2
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 1, &rec);
    f.r.in(f.r.frame() + 1, {0x91, 64, 70}); // a keyboard's key, held
    f.r.blocks(2);
    REQUIRE(rec.of(NoteKind::On).size() == 1);
    CHECK(rec.of(NoteKind::On)[0].e.channel == 1);
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}, 1); // a chain comes under it
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(2);
    const auto offs = rec.of(NoteKind::Off);
    REQUIRE(offs.size() == 1);
    CHECK(offs[0].e.channel == 1);
    CHECK(offs[0].e.semitones == 4);
    f.r.in(f.r.frame() + 1, {0x81, 64, 0}); // the key's own lift: nothing is left for it to end
    f.r.blocks(2);
    CHECK(rec.of(NoteKind::Off).size() == 1);
    f.r.e->setInstrument(0, 1, nullptr);
}

// The sustain pedal a keyboard holds on a PLUGIN track, with an instrument on the track in both scenes.
TEST_CASE("The sustain pedal follows the instruments through scene switches", "[midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.p->scenes[1].tracks[0] = f.p->scenes[0].tracks[0];
    Recorder a(*f.r.e), b(*f.r.e); // scene 1's and scene 2's
    f.install();
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 1, f.r.e->fx()));
    f.r.e->setInstrument(0, 0, &a);
    f.r.e->setInstrument(1, 0, &b);
    const auto pedal = [&f](int value) { f.r.in(f.r.frame() + 1, {0xB0, 64, static_cast<std::uint8_t>(value)}); };
    const auto to = [&f](int scene) {
        f.r.e->switcher().request(scene, 0); // stopped: immediate
        f.r.blocks(1);
        REQUIRE(f.r.e->switcher().state().scene == scene);
    };
    const auto pedals = [](const Recorder& r) {
        std::vector<int> v;
        for (const auto& g : r.of(NoteKind::Cc))
            if (g.e.key == 64)
                v.push_back(static_cast<int>(g.e.value));
        return v;
    };
    SECTION("down in scene 1, lifted in scene 2, back to scene 1: each instrument hears one lift")
    {
        pedal(127);
        f.r.blocks(1);
        to(1);
        pedal(0);
        f.r.blocks(1);
        to(0);
        f.r.blocks(2);
        CHECK(pedals(a) == std::vector<int> {127, 0});
        CHECK(pedals(b) == std::vector<int> {0});
    }
    SECTION("held down through scene 2 and back: lifted where it was pressed, and nothing sent to scene 2's")
    {
        pedal(127);
        f.r.blocks(1);
        to(1);
        to(0);
        f.r.blocks(2);
        CHECK(pedals(a) == std::vector<int> {127, 0});
        CHECK(pedals(b).empty());
    }
    SECTION("pressed in the block of the switch: scene 2's instrument has it, and a forced lift still finds it")
    {
        pedal(127);
        to(1);
        CHECK(pedals(b) == std::vector<int> {127});
        f.r.midi().setInChannel(0, 9); // the track's channel is remapped: the pedal's own lift will not come
        f.r.blocks(1);
        CHECK(pedals(b) == std::vector<int> {127, 0});
    }
    SECTION("a lift a full block refused is given to the instrument left, and not again to the next")
    {
        pedal(127);
        f.r.blocks(1);
        engine::notes::NoteEvent filler {};
        filler.track = 5;
        filler.kind = NoteKind::LockOnly;
        for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
            REQUIRE(f.r.e->router().push(filler));
        pedal(0);
        f.r.blocks(1); // refused: owed
        for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
            REQUIRE(f.r.e->router().push(filler)); // … and the retry is refused too, in the block of the switch
        to(1);
        f.r.blocks(2);
        CHECK(pedals(a) == std::vector<int> {127, 0});
        CHECK(pedals(b).empty());
    }
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(1, 0, nullptr);
}

namespace
{
auto& armStrip(Fx& f, bool keys = false)
{
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    bank.arp[model::touch::Source] = keys ? 1 : 0;
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(0, bank);
    ribbon.setMode(model::ribbon::Mode::User1);
    return ribbon;
}
} // namespace

TEST_CASE("Touch Arp: a fresh touch plays the chord on a free grid, HOLD and lift own its offs", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    f.install();
    auto& ribbon = armStrip(f);
    f.r.blocks(1);
    REQUIRE(f.ons().empty());
    ribbon.onStrip(0, true);
    f.r.blocks(90);
    auto on = f.ons();
    REQUIRE(on.size() == 2);
    CHECK(on.front().bytes[1] == 60);
    CHECK(on.back().bytes[1] == 63);
    CHECK(std::abs(static_cast<double>(on.back().frame - on.front().frame) - kSps) <= 1);
    const auto off = f.r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(std::abs(static_cast<double>(off.front().frame - on.front().frame) - kSps * .1) <= 1);
    ribbon.setHold(true);
    ribbon.onStrip(127, true);
    ribbon.onStrip(0, false);
    f.r.blocks(86);
    REQUIRE(f.ons().size() == 3);
    CHECK(f.ons().back().bytes[1] == 67);
    ribbon.setHold(false);
    f.r.blocks(100);
    CHECK(f.ons().size() == 3);
    CHECK(f.r.sent(0x80).size() == 3);
    ribbon.onStrip(127, true);
    f.r.blocks(1);
    REQUIRE(f.ons().size() == 4);
    CHECK(f.ons().back().bytes[1] == 60);
    ribbon.setMode(model::ribbon::Mode::Pitch);
    f.r.blocks(1);
    CHECK(f.r.sent(0x80).size() == 4);
}
TEST_CASE("Touch Arp: a three-note phrase crosses the 16-column boundary in phase", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 0};
    f.install();
    auto& ribbon = armStrip(f);
    ribbon.onStrip(64, true);
    f.r.blocks(static_cast<int>(16.5 * kSps / engine::kBlockFrames));
    const auto on = f.ons();
    REQUIRE(on.size() == 17);
    CHECK(on.back().bytes[1] == 63);
    CHECK(f.r.e->touchArp().playhead() == 16);
    ribbon.onStrip(0, false);
    f.r.blocks(1);
    CHECK(f.r.e->touchArp().playhead() == -1);
}
TEST_CASE("Touch Arp: each page of marks follows MIDI output through random, pitch and gate edits", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    namespace a = model::touch;
    bank.arp = a::preset(0);
    bank.arp[a::Order] = fxp::arp::Random;
    bank.arp[a::Octaves] = 2;
    engine::AudioIO period{};
    period.frames = engine::kBlockFrames;
    for (int i = 0; i < 20; ++i)
    {
        bank.arp[a::Pitch] = i % 7 - 3;
        ribbon.setBank(0, bank);
        ribbon.onStrip((i * 37) % 128, true);
        while (f.r.frame() < (static_cast<double>(i) + .98) * kSps)
        {
            f.r.e->process(period);
            f.r.drain();
        }
        const auto feed = f.r.e->uiFeed();
        const auto on = f.ons();
        const auto off = f.r.sent(0x80);
        REQUIRE(on.size() == static_cast<std::size_t>(i + 1));
        REQUIRE(off.size() == on.size());
        CHECK(feed.stripStep == i);
        CHECK(feed.stripTrack == 0);
        CHECK(feed.stripBank == 0);
        for (std::size_t j = 0; j < feed.stripMarks.size(); ++j)
        {
            const auto& mark = feed.stripMarks[j];
            const auto n = on.size() - 1 - (on.size() - 1) % feed.stripMarks.size() + j;
            if (n >= on.size())
            {
                CHECK(mark.key == -1);
                continue;
            }
            CHECK(mark.key == on[n].bytes[1]);
            CHECK(off[n].bytes[1] == mark.key);
            CHECK(std::abs(static_cast<double>(mark.gate) * kSps - static_cast<double>(off[n].frame - on[n].frame)) <
                  .01);
        }
    }
    ribbon.onStrip(0, false);
    f.r.e->process(period);
    const auto stopped = f.r.e->uiFeed();
    CHECK(stopped.stripStep == -1);
    for (const auto& mark : stopped.stripMarks)
        CHECK(mark.key == -1);
}

TEST_CASE("Touch Arp: rate change shortens the displayed gate on a retrigger", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 0};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(1);
    bank.arp[model::touch::Gate] = 95;
    ribbon.setBank(0, bank);
    f.play();
    ribbon.onStrip(0, true);
    f.r.blocks(12);
    ribbon.onStrip(127, true);
    f.r.blocks(35);
    const auto on = f.ons(), off = f.r.sent(0x80);
    REQUIRE(on.size() == 2);
    REQUIRE(off.size() == 1);
    CHECK(off.front().frame == on[1].frame);
    const auto& mark = f.r.e->touchArp().marks()[0];
    CHECK(mark.key == on.front().bytes[1]);
    CHECK(std::abs(static_cast<double>(mark.gate) * 4 * kSps -
                   static_cast<double>(off.front().frame - on.front().frame)) < .01);
}

TEST_CASE("Touch Arp: held MIDI keys feed only the arp and last release ends it", "[midifx][ribbon]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f, true);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    bank.arp[model::touch::Scale] = model::touch::Chromatic; // play the captured E natural unchanged
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 67, 110});
    f.r.in(f.r.frame() + 2, {0x90, 64, 110});
    f.r.blocks(2);
    CHECK(f.ons().empty());
    ribbon.onStrip(120, true);
    f.r.blocks(90);
    auto on = f.ons();
    REQUIRE(on.size() == 2);
    CHECK(on.front().bytes[1] == 64);
    CHECK(on.back().bytes[1] == 67);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.in(f.r.frame() + 2, {0x80, 67, 0});
    f.r.blocks(100);
    CHECK(f.ons().size() == 2);
    CHECK(f.r.sent(0x80).size() == 2);
}
TEST_CASE("Touch Arp: a regular retrigger owns the key after lift", "[midifx][ribbon]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f);
    ribbon.onStrip(127, true);
    f.r.blocks(2);
    f.r.press(0);
    f.r.blocks(1);
    REQUIRE(f.ons().size() == 2);
    ribbon.onStrip(0, false);
    f.r.blocks(1);
    CHECK(f.r.sent(0x80).size() == 1);
    f.r.blocks(100);
    CHECK(f.r.sent(0x80).size() == 2);
}
TEST_CASE("Touch Arp: a plug-in gets one matched release when stopped", "[midifx][ribbon][plugin]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    auto& ribbon = armStrip(f);
    ribbon.onStrip(127, true);
    f.r.blocks(1);
    ribbon.onStrip(0, false);
    f.r.blocks(120);
    CHECK(rec.of(NoteKind::On).size() == 1);
    CHECK(rec.of(NoteKind::Off).size() == 1);
    CHECK(f.ons().empty());
    f.r.e->setInstrument(0, 0, nullptr);
}
TEST_CASE("Touch strip: MIDI FX only modulates the named slot and type and restores on lift", "[midifx][ribbon]")
{
    Fx f;
    f.slot(0, fxp::Type::Velocity);
    f.install();
    engine::mod::RibbonBank bank;
    bank.items[0].fx = {0, fxp::Type::Velocity, fxp::velocity::Rate};
    bank.items[0].top01 = .25f;
    bank.items[1].fx = {0, fxp::Type::Pitch, fxp::pitch::Transpose};
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(1, bank);
    ribbon.setMode(model::ribbon::Mode::User2);
    ribbon.setApplyTo(model::ribbon::ApplyTo::SelectedTrack);
    ribbon.onStrip(127, true);
    f.r.press(0);
    f.r.blocks(2);
    ribbon.onStrip(0, false);
    f.r.press(0);
    f.r.blocks(2);
    const auto on = f.ons();
    REQUIRE(on.size() == 2);
    CHECK(on.front().bytes[2] == 50);
    CHECK(on.back().bytes[2] == 100);
    CHECK(on.front().bytes[1] == 60);
}
TEST_CASE("Touch strip: changing the key preserves a simultaneous CC ramp", "[midi][ribbon]")
{
    engine::mod::Ribbon ribbon;
    ribbon.prepare(44100);
    ribbon.setMode(model::ribbon::Mode::User1);
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    bank.items[0].target = params::ParamId::Cc1P3Value;
    bank.items[0].smoothMs = 120;
    ribbon.setBank(0, bank);
    ribbon.onStrip(0, true);
    ribbon.advanceUser();
    ribbon.onStrip(127, true);
    ribbon.advanceUser();
    const float first = ribbon.mapped(0);
    REQUIRE(first > 0.f);
    REQUIRE(first < 0.1f);
    bank.arpRoot = 3;
    ribbon.setBank(0, bank);
    ribbon.advanceUser();
    const float second = ribbon.mapped(0);
    CHECK(second > first);
    CHECK(second < first * 2.f);
    bank.arp[model::touch::Scale] = model::touch::Major;
    ribbon.setBank(0, bank);
    ribbon.advanceUser();
    CHECK(ribbon.mapped(0) > second);
    CHECK(ribbon.mapped(0) < second + first);
}

TEST_CASE("Touch Arp: SCALE pads play independently or supply the phrase on a non-C track", "[midifx][ribbon]")
{
    namespace a = model::touch;
    const bool keys = GENERATE(false, true);
    CAPTURE(keys);
    Fx f;
    f.track().midi.notes = {48, 0, 0, 0};
    f.track().midiScale.rootNote = 65; // F, independent of NOTE 1
    f.track().midiScale.type = 6;      // natural minor
    f.install();
    auto& router = f.r.e->router();
    router.setPadMode(engine::notes::PadMode::Scale);
    auto& ribbon = armStrip(f, keys);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    bank.arpRoot = 3; // D
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    engine::notes::LiveNote pad;
    pad.pad = 2; // third pad, A-flat
    pad.velocity = 100;
    REQUIRE(router.pushLive(pad));
    f.r.blocks(2);
    if (keys)
        REQUIRE(f.ons().empty());
    else
    {
        REQUIRE(f.ons().size() == 1);
        CHECK(f.ons().front().bytes[1] == 68);
    }
    ribbon.onStrip(100, true);
    f.r.blocks(1);
    REQUIRE(f.ons().size() == (keys ? 1 : 2));
    CHECK(f.ons().back().bytes[1] == (keys ? 65 : 45)); // F minor to D minor
    bank.arp[a::Scale] = a::Major;
    ribbon.setBank(0, bank);
    f.r.blocks(86);
    REQUIRE(f.ons().size() == (keys ? 2 : 3));
    CHECK(f.ons().back().bytes[1] == (keys ? 66 : 45));
    bank.arpRoot = 0; // follow F again
    ribbon.setBank(0, bank);
    f.r.blocks(86);
    REQUIRE(f.ons().size() == (keys ? 3 : 4));
    CHECK(f.ons().back().bytes[1] == (keys ? 69 : 48));
    pad.velocity = 0;
    REQUIRE(router.pushLive(pad));
    ribbon.onStrip(0, false);
    f.r.blocks(100);
    CHECK(f.r.sent(0x80).size() == f.ons().size());
}

TEST_CASE("Touch strip: an active CC sweeps and returns without a trigger", "[midi][ribbon]")
{
    Fx f;
    f.track().midi.cc1[0] = {74, 30, true, {}};
    f.install();
    engine::mod::RibbonBank bank;
    bank.items[0].target = params::ParamId::Cc1P3Value;
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(0, bank);
    ribbon.setMode(model::ribbon::Mode::User1);
    ribbon.setApplyTo(model::ribbon::ApplyTo::SelectedTrack);
    ribbon.onStrip(127, true);
    f.r.blocks(20);
    ribbon.onStrip(0, false);
    f.r.blocks(20);
    std::vector<int> values;
    for (const auto& s : f.r.sent(0xb0))
        if (s.bytes[1] == 74)
            values.push_back(s.bytes[2]);
    REQUIRE(values.size() == 2);
    CHECK(values[0] == 127);
    CHECK(values[1] == 30);
}

TEST_CASE("Touch Arp: transport, triplet zones and STOP share the MIDI FX clock", "[ribbon][midifx]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(1);
    ribbon.setBank(0, bank);
    f.play();
    f.r.blocks(10);
    ribbon.onStrip(50, true); // eighth-note triplets
    f.r.blocks(240);
    const auto ons = f.ons();
    REQUIRE(ons.size() == 2);
    CHECK(std::abs(static_cast<double>(ons[0].frame - f.start) - kSps * 4 / 3) < 1.1);
    CHECK(std::abs(static_cast<double>(ons[1].frame - f.start) - kSps * 8 / 3) < 1.1);
    f.r.e->transport().command({engine::TransportCmd::Stop, 1.0});
    f.r.blocks(130);
    CHECK(f.ons().size() == 2);
    CHECK(f.r.sent(0x80).size() == 2);
    CHECK(ribbon.effectivePosition() == -1);
}

TEST_CASE("Touch Arp: HOLD remembers the chord across staggered key lifts", "[ribbon][midifx]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f, true);
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 60, 100});
    f.r.in(f.r.frame() + 2, {0x90, 67, 100});
    ribbon.setHold(true);
    ribbon.onStrip(96, true);
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 60, 0});
    f.r.blocks(3);
    f.r.in(f.r.frame() + 1, {0x80, 67, 0});
    ribbon.onStrip(0, false);
    f.r.blocks(180);
    const auto on = f.ons();
    REQUIRE(on.size() == 3);
    CHECK(on[0].bytes[1] == 60);
    CHECK(on[1].bytes[1] == 67);
    CHECK(on[2].bytes[1] == 60);
    ribbon.setHold(false);
    f.r.blocks(1);
    CHECK(f.r.sent(0x80).size() == 3);
}

TEST_CASE("Touch strip: endpoints, scale degrees and response curves", "[ribbon][midifx]")
{
    namespace a = model::touch;
    CHECK(a::effective(a::preset(0), 0)[a::Gate] == 10);
    CHECK(a::effective(a::preset(0), 127)[a::Gate] == 95);
    CHECK(a::effective(a::preset(1), 0)[a::Rate] == 0);
    CHECK(a::effective(a::preset(1), 127)[a::Rate] == 5);
    CHECK(a::effective(a::preset(2), 0)[a::Pitch] == -7);
    CHECK(a::effective(a::preset(2), 64)[a::Pitch] == 0);
    CHECK(a::effective(a::preset(2), 127)[a::Pitch] == 7);
    CHECK(a::transpose(60, 0, 2, 0) == 63);
    CHECK(a::transpose(60, 0, 2, 1) == 64);
    CHECK(a::transpose(60, 0, -2, 2) == 58);
    CHECK(a::curve(.5f, 1) == .25f);
    CHECK(a::curve(.5f, 2) == .75f);
    CHECK_FALSE(fxp::target("strip.mfx.1.5.4")); // latch
    CHECK_FALSE(fxp::target("strip.mfx.3.5.0")); // nonexistent slot
    CHECK_FALSE(fxp::target("strip.mfx.1.5.0x"));
    CHECK_FALSE(fxp::target("strip.mfx.-1.5.0"));
    CHECK_FALSE(fxp::target("strip.mfx.1.255.0"));
}

TEST_CASE("Touch Arp: every scale maps the tonic and both directions in semitones", "[ribbon][midifx]")
{
    namespace a = model::touch;
    // Independent expected pitches in persisted ID order, including the non-heptatonic scales.
    const std::vector<int> tones[] = {{0, 2, 3, 5, 7, 8, 10},
                                      {0, 2, 4, 5, 7, 9, 11},
                                      {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
                                      {0, 2, 3, 5, 7, 8, 11},
                                      {0, 2, 3, 5, 7, 9, 11},
                                      {0, 2, 3, 5, 7, 9, 10},
                                      {0, 1, 3, 5, 7, 8, 10},
                                      {0, 2, 4, 6, 7, 9, 11},
                                      {0, 1, 3, 6, 7, 8, 11},
                                      {0, 2, 4, 6, 8, 10},
                                      {0, 1, 5, 7, 8},
                                      {0, 3, 5, 7, 10},
                                      {0, 2, 4, 7, 9},
                                      {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}};
    static_assert(std::size(tones) == a::ScaleCount);
    for (int id = 0; id < a::ScaleCount; ++id)
    {
        CAPTURE(id);
        const auto& notes = tones[id];
        const int n = static_cast<int>(notes.size());
        for (int d = -7; d <= 7; ++d)
        {
            const int k = (id == a::Reverse ? -d : d) + 2 * n;
            const int expected = 65 + notes[static_cast<std::size_t>(k % n)] + (k / n - 2) * 12;
            CHECK(a::transpose(65, 5, d, id) == expected);
        }
        for (int key = 0; key <= 127; ++key)
        {
            const int snapped = a::transpose(key, 5, 0, id);
            CHECK((snapped >= 0 && snapped <= 127));
            CHECK(std::ranges::find(notes, (snapped - 5 + 12) % 12) != notes.end());
        }
    }
    CHECK(a::transpose(70, 0, 0, a::HarmonicMinor) == 71);
    CHECK(a::transpose(63, 0, 0, a::Japanese) == 65);
    CHECK(a::transpose(60, 0, 5, a::MinorPenta) == 72);
    CHECK(a::transpose(60, 0, -5, a::MajorPenta) == 48);
    CHECK(a::transpose(60, 0, -7, a::Japanese) == 43);
    CHECK(a::transpose(0, 0, -1, a::Japanese) == -4);
    CHECK(a::transpose(127, 7, 1, a::HarmonicMinor) == 129);
}

TEST_CASE("Touch Arp: live scale changes follow the clock without resetting the chord or marks", "[ribbon][midifx]")
{
    namespace a = model::touch;
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    ribbon.onStrip(127, true);
    const int scales[]{a::Minor,      a::Major,   a::Japanese,   a::HarmonicMinor,
                       a::MinorPenta, a::Reverse, a::MajorPenta, a::Japanese};
    const int offsets[]{0, 0, 0, 0, 1, 1, 1, -1};
    const int expected[]{60, 64, 67, 71, 63, 62, 69, 68};
    const auto gesture = ribbon.gesture();
    // Use complete audio periods so the engine also publishes the UI feed.
    engine::AudioIO period{};
    period.frames = engine::kBlockFrames;
    for (std::size_t i = 0; i < std::size(expected); ++i)
    {
        CAPTURE(i);
        bank.arp[a::Scale] = scales[i];
        bank.arp[a::Pitch] = offsets[i];
        ribbon.setBank(0, bank);
        CHECK(ribbon.gesture() == gesture);
        while (f.r.frame() < (static_cast<double>(i) + .1) * kSps)
        {
            f.r.e->process(period);
            f.r.drain();
        }
        const auto on = f.ons();
        REQUIRE(on.size() == i + 1);
        CHECK(on.back().bytes[1] == expected[i]);
        CHECK(std::abs(static_cast<double>(on.back().frame - on.front().frame) - static_cast<double>(i) * kSps) <= 1);
        const auto feed = f.r.e->uiFeed();
        CHECK(feed.stripStep == static_cast<int>(i));
        for (std::size_t j = 0; j <= i; ++j)
            CHECK(feed.stripMarks[j].key == expected[j]);
    }
    f.r.blocks(74);
    ribbon.onStrip(0, false);
    f.r.blocks(1);
    const auto off = f.r.sent(0x80);
    const auto on = f.ons();
    REQUIRE(off.size() == std::size(expected));
    for (std::size_t i = 0; i < off.size(); ++i)
    {
        CHECK(off[i].bytes[1] == expected[i]);
        CHECK(std::abs(static_cast<double>(off[i].frame - on[i].frame) - kSps * .95) <= 1);
    }
}

TEST_CASE("Touch Arp: changing scales on HOLD keeps the original captured note", "[ribbon][midifx]")
{
    namespace a = model::touch;
    Fx f;
    f.install();
    auto& ribbon = armStrip(f, true);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 70, 100});
    ribbon.setHold(true);
    ribbon.onStrip(96, true);
    f.r.blocks(5);
    ribbon.onStrip(0, false);
    f.r.in(f.r.frame() + 1, {0x80, 70, 0});
    for (int id : {a::HarmonicMinor, a::Japanese, a::Chromatic})
    {
        bank.arp[a::Scale] = id;
        ribbon.setBank(0, bank);
        f.r.blocks(86);
    }
    const auto on = f.ons();
    REQUIRE(on.size() == 4);
    CHECK(on[0].bytes[1] == 70);
    CHECK(on[1].bytes[1] == 71);
    CHECK(on[2].bytes[1] == 72);
    CHECK(on[3].bytes[1] == 70);
    ribbon.setHold(false);
    f.r.blocks(100);
    CHECK(f.ons().size() == 4);
    CHECK(f.r.sent(0x80).size() == 4);
}

TEST_CASE("Touch Arp: root changes move the phrase on the next trigger without losing HOLD", "[ribbon][midifx]")
{
    namespace a = model::touch;
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    ribbon.setHold(true);
    ribbon.onStrip(87, true);
    const auto gesture = ribbon.gesture();
    engine::AudioIO period{};
    period.frames = engine::kBlockFrames;
    constexpr int choices[]{0, 3, 3, 3, 3, 6, 12, 0};
    constexpr int expected[]{60, 65, 69, 72, 62, 68, 78, 70};
    for (std::size_t i = 0; i < std::size(expected); ++i)
    {
        bank.arpRoot = choices[i];
        ribbon.setBank(0, bank);
        CHECK(ribbon.gesture() == gesture);
        while (f.r.frame() < (static_cast<double>(i) + .15) * kSps)
        {
            f.r.e->process(period);
            f.r.drain();
        }
        if (! i)
            ribbon.onStrip(0, false);
        const auto feed = f.r.e->uiFeed();
        REQUIRE(feed.stripStep == static_cast<int>(i));
        CHECK(feed.stripChord[0] == 60);
        const auto ons = f.ons();
        REQUIRE(ons.size() == i + 1);
        CHECK(ons.back().bytes[1] == expected[i]);
        CHECK(std::abs(static_cast<double>(ons.back().frame) - static_cast<double>(i) * kSps) <= 1);
        for (std::size_t j = 0; j <= i; ++j)
            CHECK(feed.stripMarks[j].key == expected[j]);
    }
    f.r.blocks(58);
    ribbon.setHold(false);
    f.r.blocks(100);
    const auto on = f.ons(), off = f.r.sent(0x80);
    REQUIRE(on.size() == std::size(expected));
    REQUIRE(off.size() == on.size());
    for (std::size_t i = 0; i < on.size(); ++i)
    {
        CHECK(off[i].bytes[1] == expected[i]);
        CHECK(off[i].frame - on[i].frame == 3748);
    }
    CHECK(a::playKey(65, 5, 0, 0, a::Minor) == 65);
    CHECK(a::playKey(65, 5, 1, 0, a::Minor) == 60);
    CHECK(a::playKey(65, 5, 3, 1, a::Japanese) == 63);
    CHECK(a::playKey(65, 5, 12, -1, a::MinorPenta) == 69);
    CHECK(a::playKey(65, 5, 13, 0, a::Minor) == 65);
    CHECK(a::playKey(-1, 0, 12, 0, a::Chromatic) == -1);
    CHECK(a::playKey(127, 0, 12, 0, a::Chromatic) > 127);
}
