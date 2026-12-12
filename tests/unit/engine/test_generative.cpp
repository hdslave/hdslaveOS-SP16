// GENERATE: the Euclidean cell, the clocked chaos, and the sequencer playing it on the transport grid.
#include "SeqRig.h"

#include "base/StepMask.h"
#include "engine/seq/Generative.h"
#include "model/TrackLoop.h"

#include <catch_amalgamated.hpp>

using namespace seqtest;
using engine::seq::GenSpec;
using engine::seq::decide;
using engine::seq::genHit;

namespace
{
GenSpec still(int hits, int length, int route = 0, int part = 0)
{
    GenSpec g;
    g.enabled = true;
    g.hits = static_cast<std::uint8_t>(hits);
    g.length = static_cast<std::uint8_t>(length);
    g.woggle = 0;
    g.smooth = 0;
    g.disturb = 0;
    g.burst = 0;
    g.route = static_cast<std::uint8_t>(route);
    g.part = static_cast<std::uint8_t>(part);
    return g;
}
} // namespace

TEST_CASE("generative: euclidean cells put a hit on step 0 and spread the rest", "[seq][generative]")
{
    CHECK_FALSE(genHit(0, 8, 0, 0, 0));
    CHECK(genHit(8, 8, 0, 0, 3));
    // E(3,8) = hits on 0, 3, 6. E(4,16) = 0, 4, 8, 12.
    for (const int i : {0, 3, 6})
        CHECK(genHit(3, 8, 0, 0, i));
    for (const int i : {1, 2, 4, 5, 7})
        CHECK_FALSE(genHit(3, 8, 0, 0, i));
    for (const int i : {0, 4, 8, 12})
        CHECK(genHit(4, 16, 0, 0, i));
    CHECK_FALSE(genHit(4, 16, 0, 0, 1));
    // ECHO is half a cycle later: 0,3,6 turned by 4 → 4, 7, 2.
    CHECK(genHit(3, 8, 0, 1, 4));
    CHECK(genHit(3, 8, 0, 1, 7));
    CHECK(genHit(3, 8, 0, 1, 2));
    CHECK_FALSE(genHit(3, 8, 0, 1, 0));
    // GHOST is the rests. HALF of 4 hits in 16 is the on-beats 0 and 8.
    CHECK(genHit(3, 8, 0, 2, 1));
    CHECK_FALSE(genHit(3, 8, 0, 2, 0));
    CHECK(genHit(4, 16, 0, 3, 0));
    CHECK(genHit(4, 16, 0, 3, 8));
    CHECK_FALSE(genHit(4, 16, 0, 3, 4));
}

TEST_CASE("generative: an own-grid step's clock is its RATE, and a 1/16 track matches the pass clock",
          "[seq][generative]")
{
    using model::PhaseReset;
    using model::TrackRate;
    engine::seq::GenPosition pos{.heard = 2.5};
    const auto eighth = pos.cycle(16, {0, 8}, TrackRate::Eighth, PhaseReset::Free);
    CHECK(eighth.advance(1).sixteenth() == 2);
    CHECK(eighth.advance(5).sixteenth() == 10);
    pos.heard = 5.0;
    pos.patternStart = 4.0;
    const auto reset = pos.cycle(16, {0, 3}, TrackRate::Eighth, PhaseReset::Pattern);
    CHECK(reset.sixteenth() == 16);
    CHECK(reset.advance(1).sixteenth() == 18);
    const auto main = pos.cycle(16, {0, 16}, TrackRate::Sixteenth, PhaseReset::Free);
    for (int phase = 0; phase < 16; ++phase)
        CHECK(main.advance(phase).sixteenth() == 16 + phase);
    pos.heard = 4.4;
    CHECK(pos.cycle(16, {0, 3}, TrackRate::ThirtySecond, PhaseReset::Bar1).tick == 420);
}

TEST_CASE("generative: a free-running preview assigns each hit to its pattern pass", "[seq][generative][condition]")
{
    // A CONTINUE two beats into pass zero. The third pass starts six beats after CONTINUE.
    const engine::seq::GenPosition pos{.heard = 9.0, .runStart = 2.0, .patternStart = 8.0, .patternPass = 2};
    const auto start = engine::seq::GenClock::at(6.0);
    CHECK(pos.passAt(start.advance(-1), 16) == 1);
    CHECK(pos.passAt(start, 16) == 2);
    CHECK(pos.passAt(start.advance(15), 16) == 2);
    CHECK(pos.passAt(start.advance(16), 16) == 3);
}

TEST_CASE("generative: chaos is a function of the clock, and WOGGLE 0 leaves the cell still", "[seq][generative]")
{
    const auto g = still(4, 16);
    const auto a = decide(g, false, 0, 16, 0, 1, 1);
    const auto b = decide(g, false, 0, 16, 0, 1, 1);
    CHECK(a.play);
    CHECK(a.velocity == 100);
    CHECK(a.ratchet == 0);
    CHECK(a.play == b.play);
    auto moved = g;
    moved.woggle = 100;
    moved.smooth = 0;
    moved.disturb = 0;
    const auto first = decide(moved, false, 0, 16, 0, 9, 1);
    const auto again = decide(moved, false, 0, 16, 0, 9, 1);
    const auto restarted = decide(moved, false, 0, 16, 0, 9, 2);
    CHECK(first.play == again.play);
    CHECK(first.velocity == again.velocity);
    // A new transport start draws again. It can land on the same sample; the clock position must not.
    const auto later = decide(moved, false, 0, 16, 64, 9, 1);
    CHECK((later.velocity != first.velocity || later.play != first.play || restarted.velocity != first.velocity));

    // A full-scale sample at WOGGLE 100 must be able to move the cell, not only the velocity.
    bool movedCell = false;
    for (std::uint64_t salt = 1; salt < 40 && ! movedCell; ++salt)
    {
        const auto loud = decide(moved, false, 0, 16, 0, salt, 1);
        const auto stillCell = decide(g, false, 0, 16, 0, salt, 1);
        movedCell = loud.play != stillCell.play;
        for (int step = 1; step < 16 && ! movedCell; ++step)
            movedCell = decide(moved, false, step, 16, 0, salt, 1).play !=
                        decide(g, false, step, 16, 0, salt, 1).play;
    }
    CHECK(movedCell);
}

TEST_CASE("generative: PLAY, GATE and ADD meet the stored steps", "[seq][generative]")
{
    const auto play = still(4, 16, 0);
    CHECK(decide(play, false, 0, 16, 0, 0, 0).bare);   // step 0 is a hit, nothing stored
    CHECK_FALSE(decide(play, true, 1, 16, 0, 0, 0).play); // step 1 is a rest, stored or not
    CHECK(decide(play, true, 0, 16, 0, 0, 0).play);
    CHECK_FALSE(decide(play, true, 0, 16, 0, 0, 0).bare);

    const auto gate = still(4, 16, 1);
    CHECK_FALSE(decide(gate, false, 0, 16, 0, 0, 0).play);
    CHECK(decide(gate, true, 0, 16, 0, 0, 0).play);
    CHECK_FALSE(decide(gate, true, 1, 16, 0, 0, 0).play);

    const auto add = still(4, 16, 2);
    CHECK(decide(add, true, 1, 16, 0, 0, 0).play); // a stored rest-of-the-cell still plays
    CHECK_FALSE(decide(add, true, 1, 16, 0, 0, 0).bare);
    CHECK(decide(add, false, 0, 16, 0, 0, 0).bare);
}

TEST_CASE("generative: an empty track plays four on the floor, on the clock", "[seq][generative]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.seq.setGenerative(0, 0, still(4, 16));
    r.clock.play();
    r.runUntilPpq(4.01);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 4);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(1.0));
    CHECK(ons[2].frame == frameOf(2.0));
    CHECK(ons[3].frame == frameOf(3.0));
    CHECK(ons[0].e.velocity == 100);
    if (ons.size() > 4)
        CHECK(ons[4].frame == frameOf(4.0));
}

TEST_CASE("generative: track offsets follow a live exchange on an empty pattern", "[seq][generative][track-exchange]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.seq.setGenerative(0, 0, still(4, 16));
    r.seq.setTrackOffset(0, 0, 24);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.seq.exchangeTracks(0, 0, 1, true);
    r.runUntilPpq(1.5);
    r.seq.setTrackOffset(0, 1, -24);
    r.runUntilPpq(2.5);
    r.seq.setTrackOffset(0, 1, 0);
    r.runUntilPpq(3.5);

    const auto first = r.of(NoteKind::On, 0);
    const auto second = r.of(NoteKind::On, 1);
    REQUIRE(first.size() == 1);
    CHECK(first[0].frame == frameOf(0.125));
    REQUIRE(second.size() == 3);
    CHECK(second[0].frame == frameOf(1.125));
    CHECK(second[1].frame == frameOf(1.875));
    CHECK(second[2].frame == frameOf(3.0));
}

TEST_CASE("generative: moving and releasing MIDI FX SHIFT takes each hit once", "[seq][generative][midifx]")
{
    for (bool own : {false, true})
        for (bool bypass : {false, true})
        {
            CAPTURE(own, bypass);
            Rig r;
            auto pat = pattern(16, 0, {});
            if (own)
                pat.loops.length[0] = 8;
            r.setPattern(0, 0, pat);
            r.seq.setGenerative(0, 0, own ? still(2, 8) : still(4, 16));
            r.clock.play();
            r.runUntilPpq(0.95);
            const auto now = r.clock.block * engine::kBlockFrames;
            r.seq.setEarlyShift(0, -0.5); // quarter 1 moved behind the playhead
            r.runUntilPpq(1.93);
            if (bypass)
                r.seq.setMidiFxOff(0, 0, 1);
            else
                r.seq.setEarlyShift(0, 0.0);
            r.runUntilPpq(3.1);

            const auto ons = r.of(NoteKind::On, 0);
            REQUIRE(ons.size() == 4);
            CHECK(ons[0].frame == 0);
            CHECK(ons[1].frame == now);
            CHECK(ons[2].frame == frameOf(1.875)); // already heard when SHIFT was removed
            CHECK(ons[3].frame == frameOf(3.0));
        }
}

TEST_CASE("generative: GATE keeps stored steps, ADD fills gaps, PLAY dresses a hit", "[seq][generative]")
{
    std::initializer_list<int> all {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    Rig gate;
    gate.setPattern(0, 0, pattern(16, 0, all, 90));
    gate.seq.setGenerative(0, 0, still(4, 16, 1));
    gate.clock.play();
    gate.runUntilPpq(4.01);
    const auto gated = gate.of(NoteKind::On, 0);
    REQUIRE(gated.size() >= 4);
    CHECK(gated[0].e.velocity == 90);
    CHECK(gated[1].frame == frameOf(1.0));
    CHECK(gated[3].frame == frameOf(3.0));

    Rig added;
    added.setPattern(0, 0, pattern(16, 0, {1}, 70));
    added.seq.setGenerative(0, 0, still(4, 16, 2));
    added.clock.play();
    added.runUntilPpq(4.01);
    const auto ons = added.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 5);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(0.25));
    CHECK(ons[1].e.velocity == 70);
    CHECK(ons[0].e.velocity == 100);

    Rig dressed;
    dressed.setPattern(0, 0, pattern(16, 0, {0}, 40));
    dressed.seq.setGenerative(0, 0, still(4, 16, 0));
    dressed.clock.play();
    dressed.runUntilPpq(4.01);
    const auto play = dressed.of(NoteKind::On, 0);
    REQUIRE(play.size() >= 4);
    CHECK(play[0].e.velocity == 40);
    CHECK(play[1].e.velocity == 100);
    CHECK(play[1].frame == frameOf(1.0));
}

TEST_CASE("generative: a frozen track keeps its printed hits on both grids until MIDI FX is re-enabled",
          "[seq][generative][freeze]")
{
    const bool own = GENERATE(false, true);
    const int route = GENERATE(0, 1, 2); // PLAY, GATE, ADD
    CAPTURE(own, route);
    Rig r;
    auto p = pattern(16, 0, {1}, 87);
    if (own)
        p.loops.length[0] = 8;
    p.midiFxOff[0] = true;
    p.printedGenerator[0] = true;
    r.setPattern(0, 0, p);
    r.seq.setGenerative(0, 0, still(1, 8, route));
    r.clock.play();
    r.runUntilPpq(3.95);
    const auto printed = r.of(NoteKind::On, 0);
    REQUIRE(printed.size() == (own ? 2u : 1u));
    CHECK(printed[0].frame == frameOf(0.25));
    CHECK(printed[0].e.velocity == 87);
    if (own)
        CHECK(printed[1].frame == frameOf(2.25));

    p.midiFxOff[0] = false;
    r.setPattern(0, 0, p);
    r.hits.clear();
    r.runUntilPpq(5.95);
    const auto live = r.of(NoteKind::On, 0);
    REQUIRE(live.size() == (route == 1 ? 0u : route == 2 ? 2u : 1u));
    if (route != 1)
        CHECK(live[0].frame == frameOf(4.0));
}

TEST_CASE("generative: a bare hit does not inherit another step's lock", "[seq][generative]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    p.setLock({1, 0, model::LockSlot::Volume, 11.0}); // a lock with no trigger, first in the list
    r.setPattern(0, 0, p);
    r.seq.setGenerative(0, 0, still(4, 16));
    r.clock.play();
    r.runUntilPpq(4.01);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 4);
    CHECK(ons[0].e.locks == nullptr);
    CHECK(ons[1].e.locks == nullptr);
}

TEST_CASE("generative: a track loop of its own still steps the cell", "[seq][generative]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    p.loops.length[0] = 8; // own grid, 1/16, the first half of the pattern
    r.setPattern(0, 0, p);
    auto g = still(2, 0); // LENGTH 0 follows the 8-step loop: hits on 0 and 4, then again
    r.seq.setGenerative(0, 0, g);
    r.clock.play();
    r.runUntilPpq(4.01);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() >= 4);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(1.0));
    CHECK(ons[2].frame == frameOf(2.0));
    CHECK(ons[3].frame == frameOf(3.0));
}

TEST_CASE("GENERATE RANDOM draws on the track grid and HALF alternates actual BODY hits", "[seq][generative]")
{
    auto g = still(8, 16);
    g.cell = model::kGenCellRandom;
    const auto start = engine::seq::GenClock::at(0.0, 0.125);
    for (int depth : {0, 75})
    {
        g.woggle = static_cast<std::uint8_t>(depth);
        g.rate = 0;
        auto half = g;
        half.part = 3;
        int hits = 0;
        bool different = false, previous = false;
        for (int i = 0; i < 256; ++i)
        {
            if (i % 16 == 0)
                hits = 0;
            const auto clock = start.advance(i);
            const bool body = decide(g, false, i % 16, 16, clock, 0, 1).hit;
            if (i > 0 && i % 2 == 0 && previous != body)
                different = true;
            CHECK(decide(half, false, i % 16, 16, clock, 0, 1).hit == (body && hits % 2 == 0));
            hits += body ? 1 : 0;
            previous = body;
        }
        CHECK(different);
    }
}

TEST_CASE("GENERATE RANDOM HALF follows BODY after seeks, grid changes and edits", "[seq][generative]")
{
    using engine::seq::GenClock;
    auto g = still(32, 0, 0, 3);
    g.cell = model::kGenCellRandom;
    g.woggle = 83;
    g.rate = 0;
    g.burst = 90;
    engine::seq::RandomHalf half;
    const auto check = [&](GenClock origin, int span, std::uint64_t seed, std::uint64_t starts)
    {
        auto body = g;
        body.part = 0;
        base::StepMask expected;
        bool keep = true;
        for (int i = 0; i < span; ++i)
        {
            if (decide(body, false, i, span, origin.advance(i), seed, starts).hit)
            {
                expected[static_cast<std::size_t>(i)] = keep;
                keep = ! keep;
            }
        }
        const auto visit = [&](int i)
        {
            CAPTURE(i, span, origin.tick, origin.stride, seed, starts);
            const auto d = decide(g, false, i, span, origin.advance(i), seed, starts, &half);
            CHECK(d.hit == expected[static_cast<std::size_t>(i)]);
        };
        // Start late, repeat a point, then move back across a swing or offset boundary.
        for (int i : {span - 1, span - 1, span - 3, span - 2, 1, 10, 0})
            visit(i);
        for (int i = 0; i < span; ++i)
            visit(i);
    };
    check({-48, 12}, 128, 7, 1);
    check({-48, 16}, 128, 7, 1);
    check({-48, 16}, 128, 7, 2);
    check({-48, 16}, 128, 0, 2);
    check({-48, 16}, 31, 0, 2);
    g.rotate = 13;
    check({-48, 16}, 31, 0, 2);
    check({448, 16}, 31, 0, 2);
    g.woggle = 0;
    g.hits = 12;
    check({448, 16}, 31, 0, 2);
}

TEST_CASE("GENERATE fades a zero-velocity PARAM only when it becomes a note", "[seq][generative]")
{
    Rig r;
    auto p = pattern(16, 0, {});
    p.cells[0][6].trig = model::Trig::Param;
    p.setLock({6, 0, model::LockSlot::Velocity, 0.0});
    if (GENERATE(false, true))
        p.loops.length[0] = 8;
    const bool voiced = GENERATE(false, true);
    r.setPattern(0, 0, p);
    if (voiced)
        r.seq.setGenerative(0, 0, still(8, 8));
    r.clock.play();
    // Step 7 and its fade both fall in the same block at 120 BPM.
    r.run(33075 / engine::kBlockFrames + 1);
    CHECK(r.seq.zeroLockFades().size() == (voiced ? 1u : 0u));
}
