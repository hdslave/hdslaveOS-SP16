// domain::midifx::freezeToPattern: what a MIDI track's MIDI FX play, written into the next empty pattern as steps
// (NOTE / NOTE2–4 / VELOCITY / LENGTH locks, offsets from the swung grid) with the track's MIDI FX OFF there; the
// refusals; the period (passes) and the one-take case; one undo step. And the proof: the frozen pattern played dry
// sends what the live chain sends from the source, note for note (time within one OFFSET unit, 1/48 step).
#include "domain/MidiFxFreeze.h"

#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "unit/engine/SeqRig.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <tuple>
#include <vector>

namespace fxp = params::midifx;
namespace mfx = domain::midifx;

namespace
{
constexpr double kSps = 5512.5; // samples per step at 120 BPM, 44.1 kHz

std::unique_ptr<model::Project> midiProject(int length = 16)
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& t = p->scenes[0].tracks[0];
    t.type = model::TrackType::Midi;
    t.midi.length = 1.0;
    t.midi.velocity = 0; // OFF: the steps' velocities
    p->scenes[0].patterns[0].length = length;
    return p;
}

void slot(model::Project& p, int s, fxp::Type type, std::initializer_list<std::pair<int, int>> values = {})
{
    auto& sl = p.scenes[0].tracks[0].midiFx[static_cast<std::size_t>(s)];
    sl.type = static_cast<int>(type);
    sl.values = fxp::defaults(type);
    for (const auto& [k, v] : values)
        sl.values[static_cast<std::size_t>(k)] = v;
}

void step(model::Project& p, int s, int velocity = 100)
{
    auto& c = p.scenes[0].patterns[0].cells[0][static_cast<std::size_t>(s)];
    c.trig = model::Trig::Full;
    c.velocity = static_cast<std::uint8_t>(velocity);
}

double lockOf(const model::Pattern& p, int s, model::LockSlot slot)
{
    const auto* l = p.lock(s, 0, slot);
    return l == nullptr ? -999.0 : l->value;
}

struct On
{
    double at; // frames from PLAY
    int key, vel;
};

// Plays `pattern` of scene 1 of `p` (as the bridge installs it) for `steps` steps; the MIDI note-ons of port 1.
std::vector<On> play(const model::Project& p, int pattern, double steps)
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    e->midi().hub().setOutputMask(0xFF);
    e->installScene(*engine::scene::buildSceneImage(p, 0, e->fx()));
    std::vector<const engine::seq::PatternData*> built;
    for (int q = 0; q < base::kPatterns; ++q)
    {
        built.push_back(engine::seq::buildPattern(p.scenes[0].patterns[static_cast<std::size_t>(q)]));
        e->sequencer().install(0, q, built.back());
    }
    e->sequencer().setSwing(p.settings.swing);
    e->switcher().request(0, pattern);
    e->processBlock();
    REQUIRE(e->switcher().state().pattern == pattern);
    e->transport().setTempo(p.settings.tempo);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    const auto start = static_cast<std::int64_t>(e->blocks()) * engine::kBlockFrames;
    std::vector<On> ons;
    while (static_cast<double>(static_cast<std::int64_t>(e->blocks()) * engine::kBlockFrames - start) < steps * kSps)
    {
        e->processBlock();
        engine::midi_rt::MidiOutEvent m;
        while (e->midi().hub().popOut(0, m))
            if ((m.bytes[0] & 0xF0) == 0x90 && m.bytes[2] > 0)
                ons.push_back({static_cast<double>(m.frame - start) + m.frac / 65536.0, m.bytes[1], m.bytes[2]});
    }
    for (int q = 0; q < base::kPatterns; ++q)
        e->sequencer().install(0, q, nullptr);
    for (const auto* d : built)
        engine::seq::destroyPattern(d);
    return ons;
}

// The live chain (source) against the frozen pattern played dry, over `period` steps after `from` steps. The same key
// struck twice at the same time counts once, at the louder velocity (a step plays it once).
void sameNotes(const model::Project& live, const model::Project& frozen, int target, double from, double period)
{
    const auto window = [&](const std::vector<On>& all) {
        std::vector<std::tuple<int, int, double>> w;
        for (const auto& o : all)
            if (o.at >= (from - 0.5) * kSps && o.at < (from + period - 0.5) * kSps)
            {
                const auto twin = std::find_if(w.begin(), w.end(), [&](const auto& x) {
                    return std::get<0>(x) == o.key && std::abs(std::get<2>(x) - o.at) <= kSps / 48.0;
                });
                if (twin == w.end())
                    w.emplace_back(o.key, o.vel, o.at);
                else
                    std::get<1>(*twin) = std::max(std::get<1>(*twin), o.vel);
            }
        std::sort(w.begin(), w.end(), [](const auto& a, const auto& b) { return std::get<2>(a) < std::get<2>(b); });
        return w;
    };
    const auto a = window(play(live, 0, from + period + 1));
    const auto b = window(play(frozen, target, from + period + 1));
    REQUIRE(! a.empty());
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        INFO("note " << i << " live at " << std::get<2>(a[i]) << " frozen at " << std::get<2>(b[i]));
        CHECK(std::get<0>(a[i]) == std::get<0>(b[i]));
        CHECK(std::get<1>(a[i]) == std::get<1>(b[i]));
        CHECK(std::abs(std::get<2>(a[i]) - std::get<2>(b[i])) <= kSps / 48.0 + 2.0);
    }
}
} // namespace

TEST_CASE("FREEZE TO PATTERN: refusals", "[domain][midi-fx][freeze]")
{
    auto p = midiProject();
    step(*p, 0);
    CHECK(mfx::freezeToPattern(*p, 0, 0, 0).why == "NO MIDI FX ON THIS TRACK");
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 7}});
    p->scenes[0].tracks[0].midiFx[0].bypass = true;
    CHECK(mfx::freezeToPattern(*p, 0, 0, 0).why == "NO MIDI FX ON THIS TRACK"); // bypassed only
    p->scenes[0].tracks[0].midiFx[0].bypass = false;
    CHECK(mfx::freezeToPattern(*p, 0, 0, 1).why == "MIDI / EXTERNAL SYNTH TRACKS ONLY"); // a SAMPLE track
    p->scenes[0].tracks[1].type = model::TrackType::Plugin;
    CHECK(mfx::freezeToPattern(*p, 0, 0, 1).why == "MIDI / EXTERNAL SYNTH TRACKS ONLY");
    CHECK(mfx::freezeToPattern(*p, 0, 1, 0).why == "NO STEPS ON THIS TRACK");
    p->scenes[0].patterns[0].midiFxOff[0] = true;
    CHECK(mfx::freezeToPattern(*p, 0, 0, 0).why == "THIS PATTERN'S MIDI FX ARE OFF");
    p->scenes[0].patterns[0].midiFxOff[0] = false;
    for (int q = 1; q < base::kPatterns; ++q)
        p->scenes[0].patterns[static_cast<std::size_t>(q)].cells[5][0].trig = model::Trig::Full;
    const auto full = mfx::freezeToPattern(*p, 0, 0, 0);
    CHECK(full.why == "NO EMPTY PATTERN IN THIS SCENE");
    CHECK(full.noEmptyPattern);
    CHECK(mfx::freezeToPattern(*p, 0, 0, 0, true).command != nullptr); // replace: the source itself
}

TEST_CASE("FREEZE TO PATTERN: replace writes the source pattern itself, one undo step", "[domain][midi-fx][freeze]")
{
    auto p = midiProject();
    step(*p, 0, 90);
    step(*p, 8, 70);
    p->scenes[0].patterns[0].cells[2][4].trig = model::Trig::Full; // another track's step stays
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, -12}});
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0, true);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.target == 0);
    bus.execute(std::move(f.command));
    const auto& out = bus.project().scenes[0].patterns[0];
    CHECK(out.midiFxOff[0]);
    CHECK(out.cells[2][4].trig == model::Trig::Full);
    CHECK(lockOf(out, 0, model::LockSlot::MidiNote) == 48.0);
    CHECK(lockOf(out, 8, model::LockSlot::MidiVelocity) == 70.0);
    for (int q = 1; q < base::kPatterns; ++q)
        CHECK(bus.project().scenes[0].patterns[static_cast<std::size_t>(q)] == p->scenes[0].patterns[static_cast<std::size_t>(q)]);
    // Frozen once, the source's MIDI FX are OFF: nothing left to freeze there.
    CHECK(mfx::freezeToPattern(bus.project(), 0, 0, 0, true).why == "THIS PATTERN'S MIDI FX ARE OFF");
    REQUIRE(bus.undo());
    CHECK(bus.project() == *p);
}

TEST_CASE("FREEZE TO PATTERN: PITCH into the next empty pattern, MIDI FX OFF there, one undo step",
          "[domain][midi-fx][freeze]")
{
    auto p = midiProject();
    for (int s = 0; s < 16; s += 4)
        step(*p, s, 90);
    step(*p, 2, 50);
    p->scenes[0].patterns[0].cells[3][7].trig = model::Trig::Full; // another track's step comes along
    p->scenes[0].patterns[1].cells[3][0].trig = model::Trig::Full; // pattern 2 is not empty: pattern 3 is the target
    p->scenes[0].tracks[0].midi.notes = {60, 4, 0, 0};             // the track's own NOTE2 (+4)
    slot(*p, 1, fxp::Type::Pitch, {{fxp::pitch::Transpose, 7}});
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.target == 2);
    CHECK(f.report.length == 16);
    CHECK(f.report.passes == 1);
    CHECK(f.report.repeats);
    CHECK(f.report.steps == 5);
    CHECK(f.report.notes == 10); // NOTE and NOTE2 of each step, as one chord each
    CHECK(f.report.moved + f.report.merged + f.report.dropped + f.report.shortNotes == 0);
    bus.execute(std::move(f.command));
    const auto& src = bus.project().scenes[0].patterns[0];
    const auto& out = bus.project().scenes[0].patterns[2];
    CHECK_FALSE(src.midiFxOff[0]);
    CHECK(out.midiFxOff[0]);
    CHECK(out.cells[3][7].trig == model::Trig::Full);
    for (int s = 0; s < 16; ++s)
    {
        INFO("step " << s + 1);
        const bool on = s % 4 == 0 || s == 2;
        CHECK((out.cells[0][static_cast<std::size_t>(s)].trig == model::Trig::Full) == on);
        if (! on)
            continue;
        CHECK(out.cells[0][static_cast<std::size_t>(s)].offset == 0);
        CHECK(lockOf(out, s, model::LockSlot::MidiNote) == 67.0);
        CHECK(lockOf(out, s, model::LockSlot::Note2) == 4.0);
        CHECK(lockOf(out, s, model::LockSlot::MidiVelocity) == (s == 2 ? 50.0 : 90.0));
        CHECK(lockOf(out, s, model::LockSlot::MidiLength) == Catch::Approx(1.0).margin(1e-3));
    }
    REQUIRE(bus.undo());
    CHECK(bus.project() == *p);
}

TEST_CASE("FREEZE TO PATTERN: the frozen pattern played dry = the live chain (ECHO > PITCH > SWING, SWING on)",
          "[domain][midi-fx][freeze]")
{
    auto p = midiProject(12);
    p->settings.swing = 20;
    step(*p, 0, 110);
    step(*p, 5, 80);
    step(*p, 9, 100);
    slot(*p, 0, fxp::Type::Echo, {{fxp::echo::Repeats, 3}, {fxp::echo::Time, 4}, {fxp::echo::Feedback, 60}});
    slot(*p, 1, fxp::Type::Pitch, {{fxp::pitch::Transpose, -5}});
    slot(*p, 2, fxp::Type::Swing, {{fxp::swing::Amount, 62}});
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    const auto r = f.report;
    bus.execute(std::move(f.command));
    CHECK(r.repeats);
    CHECK(r.passes == 1);
    // Step 6's third repeat lands on step 10 (both swung): one note, the louder. Twelve steps hold the other eleven.
    CHECK(r.merged == 1);
    CHECK(r.notes == 11);
    CHECK(r.moved + r.dropped == 0);
    const double period = static_cast<double>(r.length);
    sameNotes(bus.project(), bus.project(), r.target, 4.0 * period, period);
}

TEST_CASE("FREEZE TO PATTERN: a note just before the loop's end stays there (the last step's +47) or on step 1",
          "[domain][midi-fx][freeze]")
{
    // SHIFT −1 ms: 44 frames before step 1, within half an OFFSET unit (1/96 step, 57.4 frames): step 1, OFFSET 0.
    // SHIFT −2 ms (88 frames) and step 1's OFFSET −1 (1/48 step, 115 frames): the last step, OFFSET +47.
    struct Case
    {
        int ms, lock, step, offset;
    };
    for (const auto& k : {Case {-1, 0, 0, 0}, Case {-2, 0, 15, 47}, Case {0, -1, 15, 47}})
    {
        CAPTURE(k.ms, k.lock);
        auto p = midiProject();
        step(*p, 0, 100);
        if (k.lock != 0)
            p->scenes[0].patterns[0].setLock({0, 0, model::LockSlot::Offset, static_cast<double>(k.lock)});
        if (k.ms != 0)
            slot(*p, 0, fxp::Type::Shift, {{fxp::shift::Mode, 1}, {fxp::shift::Ms, k.ms}});
        else
            slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
        edit::CommandBus bus(std::make_unique<model::Project>(*p));
        auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
        INFO(f.why);
        REQUIRE(f.command);
        const auto r = f.report;
        bus.execute(std::move(f.command));
        CHECK(r.notes == 1);
        CHECK(r.moved + r.dropped == 0);
        const auto& out = bus.project().scenes[0].patterns[static_cast<std::size_t>(r.target)];
        const auto& cell = out.cells[0][static_cast<std::size_t>(k.step)];
        CHECK(cell.trig == model::Trig::Full);
        CHECK(cell.offset == k.offset);
        sameNotes(bus.project(), bus.project(), r.target, 4.0 * 16, 16);
    }
}

TEST_CASE("FREEZE TO PATTERN: ARP over passes takes the whole cycle; RANDOM takes one take of 64 steps",
          "[domain][midi-fx][freeze]")
{
    auto p = midiProject(12);
    p->scenes[0].tracks[0].midi.notes = {60, 4, 7, 0};
    step(*p, 0);
    p->scenes[0].tracks[0].midi.length = 12.0; // the chord held the whole pass
    // ARP UP 1/8T over a three-note chord: 12 steps hold 9 notes, the cycle of 3 starts again after one pass.
    slot(*p, 0, fxp::Type::Arp, {{fxp::arp::Rate, 4}, {fxp::arp::Mode, 0}});
    {
        edit::CommandBus bus(std::make_unique<model::Project>(*p));
        auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
        INFO(f.why);
        REQUIRE(f.command);
        const auto r = f.report;
        CHECK(r.repeats);
        bus.execute(std::move(f.command));
        sameNotes(bus.project(), bus.project(), r.target, 3.0 * r.length, r.length);
    }
    slot(*p, 1, fxp::Type::Velocity, {{fxp::velocity::Random, 40}});
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    REQUIRE(f.command);
    CHECK_FALSE(f.report.repeats);
    CHECK(f.report.passes == 5); // 5 × 12 steps fit 64
    CHECK(f.report.length == 60);
    bus.execute(std::move(f.command));
    CHECK(bus.project().scenes[0].patterns[static_cast<std::size_t>(f.report.target)].length == 60);
}


TEST_CASE("FREEZE TO PATTERN: an eight-bar source keeps its last MIDI note", "[domain][midi-fx][freeze]")
{
    auto p = midiProject(128);
    step(*p, 127);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    edit::CommandBus bus(std::move(p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.length == 128);
    CHECK(f.report.passes == 1);
    bus.execute(std::move(f.command));
    const auto& target = bus.project().scenes[0].patterns[static_cast<std::size_t>(f.report.target)];
    CHECK(target.cells[0][127].trig == model::Trig::Full);
    CHECK(lockOf(target, 127, model::LockSlot::MidiNote) == 62.0);
}

TEST_CASE("FREEZE TO PATTERN: a POLYMETER track (its own loop and RATE) freezes onto the pattern's grid",
          "[domain][midi-fx][freeze][polymeter]")
{
    auto p = midiProject(16);
    auto& loops = p->scenes[0].patterns[0].loops;
    loops.length[0] = 4; // a 4-step loop at 1/8: two loops a pass
    loops.rate[0] = model::TrackRate::Eighth;
    step(*p, 0, 110);
    step(*p, 1, 90);
    step(*p, 3, 70);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    const auto r = f.report;
    bus.execute(std::move(f.command));
    const auto& target = bus.project().scenes[0].patterns[static_cast<std::size_t>(r.target)];
    CHECK(target.loops.length[0] == 0);
    CHECK(target.loops.rate[0] == model::TrackRate::Sixteenth);
    CHECK(bus.project().scenes[0].patterns[0].loops.rate[0] == model::TrackRate::Eighth); // the source keeps its own
    CHECK(r.notes == 6); // steps 1, 2, 4 at 1/8: sixteenths 0, 2, 6, 8, 10, 14
    const double period = static_cast<double>(r.length);
    sameNotes(bus.project(), bus.project(), r.target, 4.0 * period, period);
}

TEST_CASE("FREEZE TO PATTERN: the render rolls PROBABILITY once and keeps the first pass silent for !1ST",
          "[domain][midi-fx][freeze][probability]")
{
    const int chance = GENERATE(100, 50);
    const int condition = GENERATE(0, 2, 7); // ALWAYS, !1ST, 3:3
    CAPTURE(chance, condition);
    auto p = midiProject(16);
    p->scenes[0].tracks[0].seq.condition = condition;
    p->scenes[0].tracks[0].seq.probability = chance;
    for (int s = 0; s < 16; ++s)
        step(*p, s);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    const auto r = f.report;
    bus.execute(std::move(f.command));
    const auto& target = bus.project().scenes[0].patterns[static_cast<std::size_t>(r.target)];
    REQUIRE(r.steps > 0);
    if (condition == 7)
        CHECK(r.passes == 3); // a random take also ends on a whole cycle
    int frozen = 0;
    for (int s = 0; s < target.length; ++s)
        if (target.cells[0][static_cast<std::size_t>(s)].trig == model::Trig::Full)
        {
            ++frozen;
            if (condition == 7)
                CHECK(s >= 32); // third pass
            const double expected = condition == 0 ? -999.0 : condition == 2 && s < 16 ? 2.0 : 0.0;
            CHECK(lockOf(target, s, model::LockSlot::Condition) == expected);
            CHECK(lockOf(target, s, model::LockSlot::Probability) == (chance < 100 ? 100.0 : -999.0));
        }
    CHECK(frozen == r.steps);
    if (chance < 100)
        CHECK(r.notes < 16 * (condition == 7 ? 1 : r.passes)); // the render did roll
}

TEST_CASE("FREEZE TO PATTERN: a frozen pattern of several passes keeps the source's passes; FOLLOW ACTIONS are off in "
          "the render",
          "[domain][midi-fx][freeze][polymeter][follow]")
{
    // VELOCITY RANDOM never repeats: as many passes as 64 steps hold. Track 2 (MIDI, key 72) loops 3 steps and
    // restarts with every pass (RESET PATTERN).
    const auto source = [](int length) {
        auto p = midiProject(length);
        for (int s = 0; s < length; s += 4)
            step(*p, s);
        slot(*p, 0, fxp::Type::Velocity, {{fxp::velocity::Random, 40}});
        auto& other = p->scenes[0].tracks[1];
        other.type = model::TrackType::Midi;
        other.midi.notes = {72, 0, 0, 0};
        other.midi.length = 1.0;
        other.midi.velocity = 0;
        auto& pat = p->scenes[0].patterns[0];
        pat.cells[1][0].trig = model::Trig::Full;
        pat.loops.length[1] = 3;
        pat.loops.reset = model::PhaseReset::Pattern;
        return p;
    };
    {
        auto p = source(16);
        auto& pat = p->scenes[0].patterns[0];
        pat.follow = {model::FollowAction::Next, 8};    // 8 plays: 2 of the frozen pattern's
        pat.trackFollow[0] = {model::FollowAction::Goto, 2, 100, 5}; // the render would play pattern 6's empty steps
        p->scenes[0].follow = {model::FollowAction::Next, 4};        // counts the patterns' plays
        p->scenes[0].patterns[5].cells[2][0].trig = model::Trig::Full;
        edit::CommandBus bus(std::make_unique<model::Project>(*p));
        auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
        INFO(f.why);
        REQUIRE(f.command);
        const auto r = f.report;
        CHECK(r.passes == 4);
        CHECK(r.length == 64);
        CHECK(r.resetBars == 1);
        CHECK(r.loopsLonger == 0);
        CHECK(r.followScaled == 1);
        CHECK(r.followChain); // the pattern's own
        CHECK(r.followLonger == 2); // track 1's COUNT 2, and the scene's rule
        CHECK_FALSE(r.swingParity);
        bus.execute(std::move(f.command));
        const auto& target = bus.project().scenes[0].patterns[static_cast<std::size_t>(r.target)];
        CHECK(target.loops.reset == model::PhaseReset::Bar1);
        CHECK(target.follow.count == 2);
        CHECK(target.trackFollow[0].count == 2);
        CHECK(bus.project().scenes[0].patterns[0].loops.reset == model::PhaseReset::Pattern); // the source keeps it
        // Track 2's notes: the frozen pattern plays them where the source does (steps 1, 4, … 16, then 17, …).
        const auto key72 = [](const std::vector<On>& all) {
            std::vector<double> at;
            for (const auto& o : all)
                if (o.key == 72)
                    at.push_back(o.at);
            return at;
        };
        const auto live = key72(play(bus.project(), 0, 60));
        const auto frozen = key72(play(bus.project(), r.target, 60));
        REQUIRE(live.size() >= 22); // 6 a pass
        CHECK(live[6] - live[5] == Catch::Approx(kSps).margin(2.0)); // step 16, then step 1 of the next pass
        REQUIRE(frozen.size() == live.size());
        for (std::size_t i = 0; i < live.size(); ++i)
            CHECK(std::abs(live[i] - frozen[i]) <= 2.0);
    }
    {
        auto p = source(13); // no BARS reset is 13 steps; SWING on an odd length
        p->settings.swing = 30;
        // Track 3 at 1/32 over the whole pattern: 26 grid points a pass, two whole loops, the restart changes nothing.
        // Track 4 loops 1 step: 13 points a pass, an odd number, so its swing falls on others once it runs on.
        // Track 5 at 1/8: 6.5 grid points a pass, so the restart cuts its last one short.
        auto& pat = p->scenes[0].patterns[0];
        pat.cells[2][0].trig = model::Trig::Full;
        pat.loops.rate[2] = model::TrackRate::ThirtySecond;
        pat.cells[3][0].trig = model::Trig::Full;
        pat.loops.length[3] = 1;
        pat.cells[4][0].trig = model::Trig::Full;
        pat.loops.rate[4] = model::TrackRate::Eighth;
        edit::CommandBus bus(std::make_unique<model::Project>(*p));
        auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
        REQUIRE(f.command);
        const auto r = f.report;
        CHECK(r.passes == 4);
        CHECK(r.resetBars == 0);
        CHECK(r.loopsLonger == 3); // tracks 2, 4 and 5
        CHECK(r.followScaled + r.followLonger == 0);
        CHECK(r.swingParity);
        bus.execute(std::move(f.command));
        CHECK(bus.project().scenes[0].patterns[static_cast<std::size_t>(r.target)].loops.reset ==
              model::PhaseReset::Pattern);
    }
}

TEST_CASE("FREEZE TO PATTERN: a frozen pattern of several passes plays every motion lane as the source's passes do",
          "[domain][midi-fx][freeze][motion]")
{
    auto p = midiProject(16);
    for (int s = 0; s < 16; s += 4)
        step(*p, s);
    slot(*p, 0, fxp::Type::Velocity, {{fxp::velocity::Random, 40}}); // 4 passes
    const auto lane = [](const char* key, std::initializer_list<model::MotionPoint> points) {
        model::MotionLane l;
        l.param = key;
        l.pattern = 0;
        l.points = points;
        return l;
    };
    auto& tracks = p->scenes[0].tracks;
    tracks[2].motion.push_back(lane("track.volume", {{8.0, 100.0, {}}, {4.0, 20.0, {}}})); // held at both ends
    tracks[3].motion.push_back(lane("track.pan", {{12.0, -40.0, {}}, {20.0, 40.0, {}}}));  // a point past the end
    tracks[0].motion.push_back(lane("lfo.shape", {{2.0, 1.0, {}}, {10.0, 3.0, {}}}));    // steps; the frozen track's own
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    REQUIRE(f.report.passes == 4);
    bus.execute(std::move(f.command));
    const auto& sc = bus.project().scenes[0];
    const auto destroy = [](const engine::mod::MotionSet* m) { engine::mod::destroyMotion(m); };
    std::unique_ptr<const engine::mod::MotionSet, decltype(destroy)> src {engine::mod::buildMotion(sc, 0), destroy};
    std::unique_ptr<const engine::mod::MotionSet, decltype(destroy)> frozen {
        engine::mod::buildMotion(sc, f.report.target), destroy};
    REQUIRE(src != nullptr);
    REQUIRE(frozen != nullptr);
    REQUIRE(src->lanes.size() == 3);
    REQUIRE(frozen->lanes.size() == 3);
    for (std::size_t i = 0; i < 3; ++i)
    {
        const auto& a = src->lanes[i];
        const auto& b = frozen->lanes[i];
        REQUIRE(a.track == b.track);
        REQUIRE(a.dest == b.dest);
        int wrong = 0;
        double first = -1.0;
        for (int j = 0; j < 64 * 32; ++j) // every 1/32 step of the 64, the pass ends included
        {
            const double x = j / 32.0;
            if (std::fabs(engine::mod::motionValueAt(b, x) - engine::mod::motionValueAt(a, std::fmod(x, 16.0))) > 1e-6f)
                first = wrong++ == 0 ? x : first;
        }
        CAPTURE(i, first);
        CHECK(wrong == 0);
    }
}

TEST_CASE("FREEZE TO PATTERN: a scene rule counting bars is reported: it decides at the longer pass's ends",
          "[domain][midi-fx][freeze][follow]")
{
    // 16 steps, 4 passes: a 4-bar pass. The scene rule decides at pass ends, and the scene's bars go on from the
    // patterns played before: COUNT 4 fires after the first frozen pass from a start at bar 0, a pass late from bar 1.
    for (const int count : {1, 2, 4, 8, 6})
    {
        CAPTURE(count);
        auto p = midiProject(16);
        for (int s = 0; s < 16; s += 4)
            step(*p, s);
        slot(*p, 0, fxp::Type::Velocity, {{fxp::velocity::Random, 40}});
        p->scenes[0].follow = {model::FollowAction::Next, static_cast<std::uint8_t>(count), 100, 0, true};
        auto f = mfx::freezeToPattern(*p, 0, 0, 0);
        REQUIRE(f.command);
        REQUIRE(f.report.passes == 4);
        CHECK(f.report.followLonger == 1);
    }
}

TEST_CASE("FREEZE TO PATTERN: another pattern's track rule that the frozen pattern's track rules reach is reported",
          "[domain][midi-fx][freeze][follow]")
{
    // 16 steps, 4 passes into pattern 2. Track 2: GOTO pattern 3 after 4 plays (1 frozen play); pattern 3 hands it to
    // pattern 4 and pattern 4 back to pattern 2: their rules now count the frozen pattern's longer passes. Pattern 6's
    // rule (to pattern 1) is never reached, and neither is pattern 1's own.
    auto p = midiProject(16);
    for (int s = 0; s < 16; s += 4)
        step(*p, s);
    slot(*p, 0, fxp::Type::Velocity, {{fxp::velocity::Random, 40}});
    auto& patterns = p->scenes[0].patterns;
    for (const int k : {0, 2, 3, 5})
        patterns[static_cast<std::size_t>(k)].cells[1][0].trig = model::Trig::Full;
    patterns[0].trackFollow[1] = {model::FollowAction::Goto, 4, 100, 2};
    patterns[2].trackFollow[1] = {model::FollowAction::Goto, 1, 100, 3};
    patterns[3].trackFollow[1] = {model::FollowAction::Goto, 2, 100, 1};
    patterns[5].trackFollow[1] = {model::FollowAction::Goto, 1, 100, 0};
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    REQUIRE(f.command);
    REQUIRE(f.report.passes == 4);
    REQUIRE(f.report.target == 1);
    CHECK(f.report.followScaled == 1); // the frozen pattern's own: COUNT 4 → 1
    CHECK_FALSE(f.report.followChain); // a track rule: a chain has none
    CHECK(f.report.followLonger == 2); // patterns 3 and 4
}

TEST_CASE("FREEZE TO PATTERN: a frozen pattern of several passes drops what other tracks kept past the source's length",
          "[domain][midi-fx][freeze][polymeter]")
{
    // 16 steps, 4 passes. Track 2 (MIDI, key 72) plays steps 1 and 5; the pattern was longer once and kept a VELOCITY
    // lock of step 21 and a loop of steps 9–24, which the 16-step source never plays (it plays all its steps).
    auto p = midiProject(16);
    for (int s = 0; s < 16; s += 4)
        step(*p, s);
    slot(*p, 0, fxp::Type::Velocity, {{fxp::velocity::Random, 40}});
    auto& other = p->scenes[0].tracks[1];
    other.type = model::TrackType::Midi;
    other.midi.notes = {72, 0, 0, 0};
    other.midi.length = 1.0;
    other.midi.velocity = 0;
    auto& pat = p->scenes[0].patterns[0];
    for (auto* c : {&pat.cells[1][0], &pat.cells[1][4]})
    {
        c->trig = model::Trig::Full;
        c->velocity = 100;
    }
    pat.setLock({20, 1, model::LockSlot::MidiVelocity, 30.0});
    pat.setLock({16, 1, model::LockSlot::MidiVelocity, 40.0}); // at the length itself: the second pass's step 1
    pat.loops.start[1] = 8;
    pat.loops.length[1] = 16;
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    REQUIRE(f.command);
    const auto r = f.report;
    REQUIRE(r.passes == 4);
    bus.execute(std::move(f.command));
    const auto key72 = [](const std::vector<On>& all) {
        std::vector<On> out;
        for (const auto& o : all)
            if (o.key == 72)
                out.push_back(o);
        return out;
    };
    const auto live = key72(play(bus.project(), 0, 62));
    const auto frozen = key72(play(bus.project(), r.target, 62));
    REQUIRE(live.size() == 8); // steps 1 and 5 of four passes
    REQUIRE(frozen.size() == live.size());
    for (std::size_t i = 0; i < live.size(); ++i)
    {
        CAPTURE(i);
        CHECK(std::abs(live[i].at - frozen[i].at) <= 2.0);
        CHECK(frozen[i].vel == live[i].vel);
    }
}

TEST_CASE("FREEZE TO PATTERN: another track's MIDI FX SWING that a longer pass moves is reported",
          "[domain][midi-fx][freeze]")
{
    // The other track's note at `note`: in pass k at note + k × length. GRID 1/32, 1/16, 1/8 pairs 1, 2, 4 steps; LAID
    // BACK moves the notes at 4 and 12 of every 16 steps.
    struct Case
    {
        int length, grid, amount, groove;
        bool bypass, off, moved;
        int note = 2;
    };
    for (const auto& c : {Case {16, 2, 60, 0, false, false, false}, Case {14, 1, 60, 0, false, false, false},
                          Case {14, 2, 60, 0, false, false, true}, Case {14, 2, 50, 0, false, false, false},
                          Case {13, 1, 60, 0, false, false, true}, // at 2, then 15: swung in the second pass
                          Case {12, 0, 50, 1, false, false, true, 4}, // at 4, 16, 28: on, off, on LAID BACK's beats
                          Case {16, 0, 50, 1, false, false, false}, Case {8, 0, 50, 1, false, false, false},
                          Case {13, 0, 75, 0, false, false, false}, Case {14, 2, 60, 0, true, false, false},
                          Case {14, 2, 60, 0, false, true, false},
                          Case {14, 2, 60, 0, false, false, false, 20}}) // past the source's length: never played
    {
        CAPTURE(c.length, c.grid, c.amount, c.groove, c.bypass, c.off, c.note);
        auto p = midiProject(c.length);
        for (int s = 0; s < c.length; s += 4)
            step(*p, s);
        slot(*p, 0, fxp::Type::Velocity, {{fxp::velocity::Random, 40}});
        auto& other = p->scenes[0].tracks[1];
        other.type = model::TrackType::Midi;
        auto& sl = other.midiFx[0];
        sl.type = static_cast<int>(fxp::Type::Swing);
        sl.values = fxp::defaults(fxp::Type::Swing);
        sl.values[static_cast<std::size_t>(fxp::swing::Grid)] = c.grid;
        sl.values[static_cast<std::size_t>(fxp::swing::Amount)] = c.amount;
        sl.values[static_cast<std::size_t>(fxp::swing::Groove)] = c.groove;
        sl.bypass = c.bypass;
        auto& pat = p->scenes[0].patterns[0];
        pat.cells[1][static_cast<std::size_t>(c.note)].trig = model::Trig::Full;
        pat.midiFxOff[1] = c.off;
        auto f = mfx::freezeToPattern(*p, 0, 0, 0);
        REQUIRE(f.command);
        REQUIRE(f.report.passes > 1);
        CHECK(f.report.midiFxSwing == c.moved);
        CHECK_FALSE(f.report.swingParity); // the project's SWING is 0
    }
}

TEST_CASE("FREEZE TO PATTERN: two identical passes do not rule out a fourth-pass fill",
          "[domain][midi-fx][freeze][condition]")
{
    const bool steady = GENERATE(false, true);
    const bool trackDefault = GENERATE(false, true);
    CAPTURE(steady, trackDefault);
    auto p = midiProject(16);
    auto& pat = p->scenes[0].patterns[0];
    step(*p, 8);
    if (trackDefault)
        p->scenes[0].tracks[0].seq.condition = 11; // 4:4
    else
        pat.setLock({8, 0, model::LockSlot::Condition, 11.0});
    if (steady)
    {
        step(*p, 0);
        pat.setLock({0, 0, model::LockSlot::Condition, 0.0}); // ALWAYS
    }
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    const auto live = play(*p, 0, 63.95);
    REQUIRE(live.size() == (steady ? 5u : 1u));
    REQUIRE(std::abs(live.back().at / kSps - 56.0) < 0.01);

    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    CAPTURE(f.report.passes, f.report.notes, f.report.repeats);
    REQUIRE(f.command);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    const auto frozen = play(bus.project(), f.report.target, 63.95);
    REQUIRE(frozen.size() == live.size());
    CHECK(std::abs(frozen.back().at - live.back().at) <= kSps / 48.0);
}

TEST_CASE("FREEZE TO PATTERN: the warm-up must not rotate a three-pass cycle",
          "[domain][midi-fx][freeze][condition]")
{
    auto p = midiProject(16);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    step(*p, 8);
    p->scenes[0].patterns[0].setLock({8, 0, model::LockSlot::Condition, 7.0}); // 3:3
    const auto live = play(*p, 0, 47.95);
    REQUIRE(live.size() == 1);
    REQUIRE(std::lround(live.front().at / kSps) == 40);

    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    const auto frozen = play(bus.project(), f.report.target, 47.95);
    REQUIRE(frozen.size() == 1);
    CHECK(std::lround(frozen.front().at / kSps) == std::lround(live.front().at / kSps));
}

TEST_CASE("FREEZE TO PATTERN: expanding to two passes keeps another track's conditional hits",
          "[domain][midi-fx][freeze][condition]")
{
    auto p = midiProject(16);
    auto& pat = p->scenes[0].patterns[0];
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    step(*p, 0);
    pat.setLock({0, 0, model::LockSlot::Condition, 4.0}); // 2:2
    const bool own = GENERATE(false, true);
    const int condition = GENERATE(1, 2, 4, 7); // 1ST, !1ST, 2:2, 3:3
    CAPTURE(own, condition);
    pat.cells[1][2].trig = model::Trig::Full;
    if (own)
    {
        pat.loops.length[1] = 5;
        pat.loops.rate[1] = model::TrackRate::EighthTriplet;
        p->scenes[0].tracks[1].seq.condition = condition;
    }
    else
        pat.setLock({2, 1, model::LockSlot::Condition, static_cast<double>(condition)});
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    REQUIRE(f.report.passes == 2);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    const auto positions = [&](int pattern) {
        seqtest::Rig r;
        const auto& scene = bus.project().scenes[0];
        r.seq.setTrackCondition(0, 1, scene.tracks[1].seq.condition);
        r.setPattern(0, 0, scene.patterns[static_cast<std::size_t>(pattern)]);
        r.clock.play();
        r.runUntilPpq(15.95);
        std::vector<std::int64_t> frames;
        for (const auto& hit : r.of(seqtest::NoteKind::On, 1))
            frames.push_back(hit.frame);
        return frames;
    };
    const auto original = positions(0);
    REQUIRE_FALSE(original.empty());
    if (! own && condition == 4)
        CHECK(original == std::vector<std::int64_t>{seqtest::frameOf(4.5), seqtest::frameOf(12.5)});
    CHECK(positions(f.report.target) == original);
}

TEST_CASE("FREEZE TO PATTERN: mixed cycles use six passes when they fit and leave the source alone otherwise",
          "[domain][midi-fx][freeze][condition]")
{
    auto p = midiProject(16);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    step(*p, 0);
    step(*p, 8);
    p->scenes[0].tracks[0].seq.condition = 4; // 2:2
    p->scenes[0].patterns[0].setLock({8, 0, model::LockSlot::Condition, 7.0}); // 3:3
    edit::CommandBus bus(std::move(p));
    const auto shortMode = mfx::freezeToPattern(bus.project(), 0, 0, 0, true, 64);
    CHECK_FALSE(shortMode.command);
    CHECK(shortMode.why == "CONDITION CYCLE EXCEEDS PATTERN LENGTH LIMIT");

    auto f = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.passes == 6);
    CHECK(f.report.length == 96);
    CHECK(f.report.notes == 5);
    bus.execute(std::move(f.command));
    sameNotes(bus.project(), bus.project(), f.report.target, 0, 192);
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].patterns[0].length == 16);
    CHECK(bus.project().scenes[0].patterns[1] == model::Pattern {});
}

TEST_CASE("FREEZE TO PATTERN: only reachable conditions can lengthen a take", "[domain][midi-fx][freeze][condition]")
{
    auto p = midiProject(32);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    auto& pat = p->scenes[0].patterns[0];
    p->scenes[0].tracks[0].seq.condition = 37; // 8:8
    step(*p, 0);
    pat.setLock({0, 0, model::LockSlot::Condition, 0.0}); // ALWAYS overrides 8:8
    step(*p, 4);
    pat.setLock({4, 0, model::LockSlot::Probability, 0.0});
    step(*p, 12);
    pat.loops.length[0] = 8; // step 13 is outside the loop
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.passes == 1);
    CHECK(f.report.notes == 4);
}

TEST_CASE("FREEZE TO PATTERN: a second freeze keeps the original pass length on remaining tracks",
          "[domain][midi-fx][freeze][condition]")
{
    auto p = midiProject(16);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    auto& scene = p->scenes[0];
    auto& pat = scene.patterns[0];
    step(*p, 0);
    pat.setLock({0, 0, model::LockSlot::Condition, 4.0}); // 2:2
    scene.tracks[1] = scene.tracks[0];
    scene.tracks[1].seq.condition = 11; // 4:4
    pat.cells[1][8].trig = model::Trig::Full;
    pat.cells[2][1].trig = model::Trig::Full;
    pat.setLock({1, 2, model::LockSlot::Condition, 1.0}); // 1ST
    edit::CommandBus bus(std::move(p));
    auto first = mfx::freezeToPattern(bus.project(), 0, 0, 0);
    REQUIRE(first.command);
    REQUIRE(first.report.length == 32);
    bus.execute(std::move(first.command));
    auto second = mfx::freezeToPattern(bus.project(), 0, first.report.target, 1, true);
    INFO(second.why);
    REQUIRE(second.command);
    REQUIRE(second.report.length == 64);
    bus.execute(std::move(second.command));
    const auto& target = bus.project().scenes[0].patterns[static_cast<std::size_t>(first.report.target)];
    CHECK(target.cells[1][56].trig == model::Trig::Full);
    CHECK(target.loops.conditionLength[1] == 0);
    CHECK(target.loops.conditionLength[2] == 16);
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].patterns[static_cast<std::size_t>(first.report.target)].loops.conditionLength[1] == 16);
}

TEST_CASE("FREEZE TO PATTERN: 1ST and !1ST still distinguish the first play from later loops",
          "[domain][midi-fx][freeze][condition]")
{
    const int condition = GENERATE(1, 2);
    const bool mixed = GENERATE(false, true);
    CAPTURE(condition, mixed);
    auto p = midiProject(16);
    auto& pat = p->scenes[0].patterns[0];
    step(*p, 2);
    p->scenes[0].tracks[0].seq.condition = condition;
    if (mixed)
    {
        step(*p, 6);
        pat.setLock({6, 0, model::LockSlot::Condition, 0.0}); // ALWAYS
        step(*p, 10);
        pat.setLock({10, 0, model::LockSlot::Condition, 4.0}); // 2:2
    }
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    sameNotes(bus.project(), bus.project(), f.report.target, 0, 96);
}

TEST_CASE("FREEZE TO PATTERN: the condition and a free-running three-step loop restart together",
          "[domain][midi-fx][freeze][condition][polymeter]")
{
    auto p = midiProject(16);
    auto& pat = p->scenes[0].patterns[0];
    pat.loops.length[0] = 3;
    pat.loops.rate[0] = GENERATE(model::TrackRate::Sixteenth, model::TrackRate::Eighth, model::TrackRate::EighthTriplet);
    const bool reset = GENERATE(false, true);
    pat.loops.reset = reset ? model::PhaseReset::Pattern : model::PhaseReset::Free;
    CAPTURE(pat.loops.rate[0], reset);
    step(*p, 1);
    pat.setLock({1, 0, model::LockSlot::Condition, 4.0}); // 2:2
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.passes == (reset || pat.loops.rate[0] == model::TrackRate::EighthTriplet ? 2 : 6));
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    sameNotes(bus.project(), bus.project(), f.report.target, 0, 192);
}

TEST_CASE("FREEZE TO PATTERN: generated notes are not added a second time on a conditional track",
          "[domain][midi-fx][freeze][condition][generative]")
{
    auto p = midiProject(16);
    auto& track = p->scenes[0].tracks[0];
    track.seq.gen.enabled = true;
    track.seq.gen.hits = 2;
    track.seq.gen.length = 16;
    track.seq.gen.route = GENERATE(model::GenRoute::Add, model::GenRoute::Play, model::GenRoute::Gate);
    step(*p, 0);
    p->scenes[0].patterns[0].setLock({0, 0, model::LockSlot::Condition, 4.0}); // 2:2
    step(*p, 8);
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    const auto& scene = bus.project().scenes[0];
    CHECK_FALSE(scene.patterns[0].generatorFrozen(0));
    CHECK(scene.patterns[static_cast<std::size_t>(f.report.target)].generatorFrozen(0));
    sameNotes(bus.project(), bus.project(), f.report.target, 0, 96);
}

TEST_CASE("FREEZE TO PATTERN: a generated rhythm can be frozen without a stored trigger",
          "[domain][midi-fx][freeze][generative]")
{
    auto p = midiProject(16);
    auto& gen = p->scenes[0].tracks[0].seq.gen;
    gen.enabled = true;
    gen.hits = 2;
    gen.route = model::GenRoute::Play;
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.notes == 2);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    sameNotes(bus.project(), bus.project(), f.report.target, 0, 48);
}

TEST_CASE("FREEZE TO PATTERN: the echoes of a 1ST note can spill into the next pass",
          "[domain][midi-fx][freeze][condition]")
{
    const int length = GENERATE(16, 64);
    CAPTURE(length);
    auto p = midiProject(length);
    step(*p, length - 1);
    p->scenes[0].patterns[0].setLock({static_cast<std::uint8_t>(length - 1), 0, model::LockSlot::Condition, 1.0});
    slot(*p, 0, fxp::Type::Echo, {{fxp::echo::Repeats, 3}, {fxp::echo::Time, 4}, {fxp::echo::Feedback, 60}});
    if (length == 64)
    {
        const auto before = p->scenes[0].patterns[0];
        const auto limited = mfx::freezeToPattern(*p, 0, 0, 0, true, 64);
        CHECK_FALSE(limited.command);
        CHECK(limited.why == "FIRST PASS TAIL EXCEEDS PATTERN LENGTH LIMIT");
        CHECK(p->scenes[0].patterns[0] == before);
    }
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.length == 2 * length);
    CHECK(f.report.notes == 4);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    sameNotes(bus.project(), bus.project(), f.report.target, 0, 4 * length);
}

TEST_CASE("FREEZE TO PATTERN: a loop with only 1ST hits needs just its opening",
          "[domain][midi-fx][freeze][condition][polymeter]")
{
    auto p = midiProject(32);
    step(*p, 2);
    p->scenes[0].patterns[0].loops.length[0] = 7;
    p->scenes[0].tracks[0].seq.condition = 1;
    slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    auto f = mfx::freezeToPattern(*p, 0, 0, 0);
    INFO(f.why);
    REQUIRE(f.command);
    CHECK(f.report.passes == 1);
    edit::CommandBus bus(std::move(p));
    bus.execute(std::move(f.command));
    sameNotes(bus.project(), bus.project(), f.report.target, 0, 96);
}

TEST_CASE("FREEZE TO PATTERN: offsets can separate first and later notes unless they need the same step",
          "[domain][midi-fx][freeze][condition]")
{
    auto p = midiProject(16);
    auto& pat = p->scenes[0].patterns[0];
    step(*p, 0);
    pat.setLock({0, 0, model::LockSlot::Condition, 1.0});
    step(*p, 1);
    const bool collide = GENERATE(false, true);
    pat.cells[0][1].offset = collide ? 0 : -47;
    pat.setLock({1, 0, model::LockSlot::Condition, 2.0});
    pat.setLock({1, 0, model::LockSlot::MidiNote, 67.0});
    if (collide)
        slot(*p, 0, fxp::Type::Echo, {{fxp::echo::Repeats, 1}, {fxp::echo::Time, 3}}); // echo on step 2
    else
        slot(*p, 0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 2}});
    const auto before = pat;
    auto f = mfx::freezeToPattern(*p, 0, 0, 0, true);
    if (collide)
    {
        CHECK_FALSE(f.command);
        CHECK(f.why == "FIRST AND LATER NOTES DO NOT FIT THE GRID");
        CHECK(pat == before);
        return;
    }
    INFO(f.why);
    REQUIRE(f.command);
    edit::CommandBus bus(std::make_unique<model::Project>(*p));
    bus.execute(std::move(f.command));
    sameNotes(*p, bus.project(), 0, 0, 96);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *p);
}
