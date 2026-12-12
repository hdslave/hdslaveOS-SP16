// GENERATE and SEQUENCE use the same track, pattern, settings and edit history.
#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "edit/CommandBus.h"
#include "engine/seq/Generative.h"
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/sequence/GenerateView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"
#include "unit/engine/SeqRig.h"

#include <cmath>

#include <catch_amalgamated.hpp>

namespace
{
struct GenerateArea
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext ctx;
    app::track::Shared shared{ctx};
    app::UiRouter router;
    model::Scene& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    model::Pattern& pat = scene.patterns[0];
    model::GenerativeSettings& gen = scene.tracks[0].seq.gen;

    GenerateArea()
    {
        ctx.bus = &bus;
        ctx.settings = &settings;
        app::track::registerSequence(router, shared);
        gen.enabled = true;
        pat.length = 16;
    }
    const gui::screens::GenerateView& preview()
    {
        return *static_cast<const gui::screens::GenerateView*>(router.view("generate"));
    }
};
} // namespace

TEST_CASE_METHOD(GenerateArea, "GENERATE writes only the played bars and undoes separately from RATE",
                 "[app][generative]")
{
    settings.set("seq.barMode", 0, 0);
    pat.length = 128;
    gen.length = 0;
    pat.cells[0][65].trig = model::Trig::Full;
    pat.setLock({65, 0, model::LockSlot::Volume, 77.0});
    double now = 10;
    bus.setClock([&] { return now; });
    REQUIRE(router.command({"seq.rate", 0, 4, 0}));
    const auto before = pat;
    now += 500;
    const auto& v = preview();
    CHECK(v.patternLength == 64);
    CHECK(v.added.count() == 4);
    CHECK(v.gated.none());
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    CHECK(pat.length == 128);
    CHECK(pat.cells[0][65] == before.cells[0][65]);
    CHECK(pat.locks == before.locks);
    for (std::size_t i = 0; i < 128; ++i)
        CHECK(! pat.cells[0][i].empty() == (i == 65 || (i < 64 && i % 16 == 0)));
    REQUIRE(bus.undo());
    CHECK(pat == before);
    REQUIRE(bus.undo());
    CHECK(pat.loops.rate[0] == model::TrackRate::Sixteenth);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE previews and writes the same eight bars of RANDOM HALF", "[app][generative]")
{
    settings.set("seq.barMode", 0, 1);
    pat.length = 128;
    gen.cell = model::kGenCellRandom;
    gen.part = model::GenPart::Half;
    gen.length = 0;
    gen.hits = 32;
    gen.woggle = 85;
    gen.burst = 100;
    gen.rate = 0;
    pat.loops.rate[0] = model::TrackRate::ThirtySecond;
    const bool conditional = GENERATE(false, true);
    if (conditional)
    {
        scene.tracks[0].seq.condition = 2; // !1ST
        for (int i = 1; i < pat.length; i += 2)
            pat.setLock({static_cast<std::uint8_t>(i), 0, model::LockSlot::Condition, 1.0}); // 1ST
    }
    const auto v = preview();
    REQUIRE(v.loopLength == 128);
    REQUIRE(v.output.any());
    if (conditional)
        CHECK(v.output.count() < v.added.count());
    const auto steps = *static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    const auto spec = engine::seq::specFrom(gen);
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    const auto origin = engine::seq::GenClock::at(0, 0.125);
    for (int i = 0; i < 128; ++i)
    {
        CAPTURE(i);
        const auto s = static_cast<std::size_t>(i);
        const auto d = engine::seq::decide(spec, false, i, 128, origin.advance(i), 0, 0);
        // Conditions silence notes on this pass. They leave the underlying rhythm and its saved repeats intact.
        const bool sounds = d.hit && (! conditional || i % 2 == 1);
        CHECK(v.added[s] == d.hit);
        CHECK(v.output[s] == sounds);
        CHECK((steps.cells[s].kind == gui::StepKind::Full) == d.hit);
        CHECK(pat.cells[0][s].empty() == ! d.hit);
        if (i < v.wheelSteps)
            CHECK(((v.partMasks[3] >> i) & 1u) == d.hit);
        if (! d.hit)
            continue;
        CHECK(v.stepVel[s] == (sounds ? d.velocity : 0));
        CHECK(pat.cells[0][s].velocity == d.velocity);
        CHECK(v.stepBurst[s] == (sounds ? d.burst : 0));
        const auto* lock = pat.lock(i, 0, model::LockSlot::RetriggerCount);
        CHECK((lock ? static_cast<int>(lock->value) : 0) == d.burst);
    }
}

TEST_CASE_METHOD(GenerateArea, "Woggle scope repeats samples but only marks each edge once", "[app][generative]")
{
    gen.woggle = gen.burst = 100;
    for (int rate = 0; rate < engine::seq::kGenRates; ++rate)
    {
        gen.rate = rate;
        const auto& v = preview();
        const auto spec = engine::seq::specFrom(gen);
        const int width = v.kTraceSamples / v.traceWindowSteps;
        for (int i = 0; i < v.kTraceSamples; ++i)
        {
            CAPTURE(rate, i);
            const auto s = static_cast<std::size_t>(i);
            const auto sample = engine::seq::woggleAt(spec, v.effectiveLength, i / width, 0, 0);
            CHECK(v.traceStepped[s] == sample.stepped);
            CHECK(v.traceWoggled[s] == sample.woggled);
            CHECK(v.traceTick[s] == (i % width == 0 && sample.clockEdge));
            CHECK(v.traceBurst[s] == (i % width == 0 ? sample.burstRatchet : 0));
        }
    }
}

TEST_CASE_METHOD(GenerateArea, "GENERATE rejects step edits outside the displayed loop", "[app][generative]")
{
    pat.length = 12;
    pat.loops.start[0] = 2;
    pat.loops.length[0] = 6;
    pat.cells[0][9].trig = model::Trig::Full;
    pat.setLock({9, 0, model::LockSlot::Volume, 32.0});
    const auto before = pat;
    for (int step : {-1, 0, 1, 8, 9, 14, 128})
        CHECK_FALSE(router.command({"seq.toggleStep", 0, step, 0}));
    CHECK(pat == before);
    REQUIRE(router.command({"seq.toggleStep", 0, 2, 0}));
    CHECK_FALSE(pat.cells[0][2].empty());
}

TEST_CASE_METHOD(GenerateArea, "GENERATE separates the edit from audible notes and shows preset counts",
                 "[app][generative]")
{
    gen.route = model::GenRoute::Add;
    pat.cells[0][1].trig = model::Trig::Full;
    pat.cells[0][1].velocity = 22;
    pat.cells[0][2].trig = model::Trig::Param;
    pat.setLock({0, 0, model::LockSlot::Probability, 0.0});
    pat.setLock({4, 0, model::LockSlot::RetriggerCount, 3.0});
    pat.cells[0][5].trig = model::Trig::Half;
    pat.setLock({5, 0, model::LockSlot::RetriggerCount, 2.0});
    const auto& v = preview();
    CHECK(v.added[0]);
    CHECK_FALSE(v.output[0]);
    CHECK(v.output[1]);
    CHECK(v.stepVel[1] == 22);
    CHECK(v.param[2]);
    CHECK_FALSE(v.output[2]);
    CHECK(v.stepBurst[4] == 3);
    CHECK(v.stepBurst[5] == 2);
    gen.cell = 7; // BEMBE
    const auto& preset = preview();
    const auto* badge = static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    REQUIRE(badge);
    CHECK(preset.cellName == "BEMBE");
    CHECK(preset.liveHits == 7);
    CHECK(preset.effectiveLength == 12);
    CHECK(badge->genCell == preset.cellName);
    CHECK(badge->genHits == preset.liveHits);
    CHECK(badge->genLength == preset.effectiveLength);
    CHECK(preset.added[2]);
    CHECK(preset.output[2]);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE and STEP agree on offsets and repeat overrides", "[app][generative]")
{
    auto& seq = scene.tracks[0].seq;
    seq.offset = 6;
    seq.retriggerCount = 5;
    gen.burst = 100;
    pat.cells[0][0].retrig = 3;
    pat.setLock({0, 0, model::LockSlot::RetriggerSpeed, 1.0});
    pat.setLock({4, 0, model::LockSlot::RetriggerCount, 1.0});
    pat.setLock({4, 0, model::LockSlot::Offset, 0.0});
    const auto& v = preview();
    const auto& step = *static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    CHECK(v.stepBurst[0] == 3);
    CHECK(step.cells[0].retrigCount == 3);
    CHECK(step.cells[0].retrigSpeed == 1);
    CHECK(step.cells[0].offset48 == 6);
    CHECK(v.stepBurst[4] == 0);
    CHECK(step.cells[4].retrigCount == 1);
    CHECK(step.cells[4].offset48 == 0);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE exposes only the selected modules and keeps their edits independent",
                 "[app][generative]")
{
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    const int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    values.setFallback(&router.values());
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    int previews = 0;
    gui::Shell shell({.screens = &screens,
                      .bodies = &bodies,
                      .values = &values,
                      .commands = [&](const gui::UiCommand& c) { return router.command(c); },
                      .views = [&](std::string_view key)
                      {
                          if (key == "generate")
                              ++previews;
                          return router.view(key);
                      }});
    ctx.host = &shell;
    gui::DrawList dl;
    double now = 1000;
    auto frame = [&]
    {
        dl.clear();
        shell.frame(dl, now += 500);
    };
    auto tap = [&](int x, int y)
    {
        hal::ControlEvent e{Kind::Touch, Control::Screen, gui::touch::kDown};
        e.x = static_cast<std::int16_t>(std::lround(static_cast<float>(x) / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(static_cast<float>(y) / gui::touch::kToCanvas));
        shell.dispatch(e, now += 40);
        e.value = gui::touch::kUp;
        shell.dispatch(e, now += 20);
        frame();
    };
    auto turn = [&](Control knob, std::int16_t amount = 1)
    {
        shell.dispatch({Kind::Turn, knob, amount}, now += 40);
        frame();
    };
    auto shift = [&](bool held)
    {
        shell.dispatch({held ? Kind::Press : Kind::Release, Control::Shift, static_cast<std::int16_t>(held)},
                       now += 40);
        frame();
    };
    auto bound = [&](int knob)
    { return shell.strip().model().columns[static_cast<std::size_t>(knob - 1)].spec != nullptr; };
    pat.cells[0][0].trig = model::Trig::Full;
    pat.setLock({0, 0, model::LockSlot::RetriggerCount, 5.0});
    const auto original = std::make_unique<model::Pattern>(pat);
    REQUIRE(shell.open("track.generate"));
    frame();
    frame();
    CHECK(gen.woggle == 0);
    CHECK(preview().output.count() == 4);
    CHECK(preview().stepBurst[0] == 5);
    CHECK(bound(1));
    CHECK(bound(2));
    CHECK(bound(3));
    CHECK_FALSE(bound(4));
    CHECK_FALSE(bound(5));
    CHECK_FALSE(bound(6));

    SECTION("Knobs see the latest controls between frames without rebuilding the rhythm")
    {
        previews = 0;
        frame();
        CHECK(previews == 1);
        previews = 0;
        gen.cell = 7; // fixed rhythm, even before the next frame
        shell.dispatch({Kind::Turn, Control::Knob1, 1}, now += 1);
        CHECK(gen.hits == 4);
        gen.cell = 0;
        for (int i = 0; i < 8; ++i)
            shell.dispatch({Kind::Turn, Control::Knob1, 1}, now += 1);
        CHECK(gen.hits == 12);
        CHECK(previews == 0);
        frame();
        CHECK(previews == 1);
        CHECK(preview().output.count() == 12);
    }

    SECTION("BAR uses the current pattern length before the next surface update")
    {
        pat.length = 32;
        tap(65, 590);
        REQUIRE(shell.state().bars.shown() == 1);
        tap(145, 590);
        CHECK(pat.cells[0][16].trig == model::Trig::Full);
        CHECK(pat.cells[0][0].trig == model::Trig::Full);
        tap(65, 590);
        CHECK(shell.state().bars.shown() == 0);
        REQUIRE(bus.undo());
        pat.length = original->length;
    }

    SECTION("Plain controls and hidden knobs")
    {
        const auto initial = gen;
        turn(Control::Knob4);
        turn(Control::Knob5);
        turn(Control::Knob6);
        shift(true);
        turn(Control::Knob1);
        turn(Control::Knob3);
        turn(Control::Knob6);
        shift(false);
        tap(334, 230); // no hidden CELL arrow
        CHECK(gen == initial);
        CHECK_FALSE(bus.canUndo());
        tap(580, 300);
        tap(386, 387);
        tap(580, 474);
        CHECK(gen.hits == 5);
        CHECK(gen.length == 15);
        CHECK(gen.rotate == 1);
    }

    SECTION("Add Zularic first, combine with modulation, remove each and undo")
    {
        const auto initial = gen;
        tap(835, 290);
        CHECK(bound(4));
        CHECK_FALSE(bound(5));
        CHECK(gen == initial);
        tap(1180, 490); // RANDOM
        CHECK(gen.cell == model::kGenCellRandom);
        shift(true);
        CHECK(bound(5)); // RANDOM has a seed even without Woggle
        CHECK(bound(6));
        turn(Control::Knob5);
        shift(false);
        tap(1180, 355); // BEMBE
        tap(470, 350);  // ECHO
        CHECK(gen.cell == 7);
        CHECK(gen.part == model::GenPart::Echo);
        REQUIRE(shell.strip().model().columns[0].readOnly);
        turn(Control::Knob1);
        CHECK(gen.hits == initial.hits);
        const auto rhythm = gen;
        tap(1170, 234);
        REQUIRE(bound(5));
        REQUIRE(bound(6));
        CHECK(gen == rhythm);
        turn(Control::Knob5);
        shift(true);
        turn(Control::Knob3);
        shift(false);
        const auto combined = gen;
        REQUIRE(gen.woggle > 0);
        REQUIRE(gen.burst > 0);
        tap(1170, 234);
        CHECK(gen == rhythm);
        CHECK_FALSE(bound(5));
        REQUIRE(bus.undo());
        frame();
        CHECK(bound(5));
        CHECK(gen == combined);
        REQUIRE(bus.redo());
        frame();
        CHECK_FALSE(bound(5));
        REQUIRE(bus.undo());
        frame();
        tap(530, 234);
        CHECK_FALSE(bound(4));
        CHECK(bound(5));
        CHECK(gen.cell == 0);
        CHECK(gen.part == model::GenPart::Body);
        CHECK(gen.seed == 1);
        CHECK(gen.woggle == combined.woggle);
        CHECK(gen.burst == combined.burst);
        REQUIRE(bus.undo());
        CHECK(gen == combined);
    }

    SECTION("A project change clears panel choices, and turning through zero keeps the active knob")
    {
        gen.woggle = 1;
        frame();
        turn(Control::Knob5, -1);
        CHECK(gen.woggle == 0);
        CHECK(bound(5));
        turn(Control::Knob5);
        CHECK(gen.woggle == 1);
        tap(530, 234);
        CHECK(bound(4));
        const auto old = bus.replaceProject(model::newProject());
        frame();
        CHECK_FALSE(bound(4));
        CHECK_FALSE(bound(5));
        tap(100, 176);
        const auto& fresh = bus.project().scenes[0].tracks[0].seq.gen;
        CHECK(fresh.enabled);
        CHECK(fresh.woggle == 0);
        CHECK(fresh.burst == 0);
        CHECK(preview().output.count() == 4);
        CHECK(pat == *original);
        return;
    }

    SECTION("Selector opens Woggle first and scope follows the selected track")
    {
        turn(Control::Selector, 3);
        shell.dispatch({Kind::Press, Control::SelectorPush, 1}, now += 40);
        frame();
        CHECK_FALSE(bound(4));
        CHECK(bound(5));
        CHECK_FALSE(bus.canUndo());
        tap(530, 234);
        CHECK(bound(4));
        CHECK(bound(5));
        CHECK_FALSE(bus.canUndo());
        shell.state().selectedTrack = 2;
        frame();
        CHECK_FALSE(bound(4));
        CHECK_FALSE(bound(5));
        auto& saved = scene.tracks[1].seq.gen;
        saved.burst = 63;
        saved.part = model::GenPart::Ghost;
        frame();
        CHECK(bound(4));
        CHECK(bound(5));
        CHECK_FALSE(bus.canUndo());
        tap(1170, 234);
        CHECK(saved.burst == 0);
        CHECK(saved.part == model::GenPart::Ghost);
        CHECK_FALSE(bound(5));
        CHECK(gen.part == model::GenPart::Body);
        CHECK(gen.burst == 0);
    }
    CHECK(pat == *original);
}

TEST_CASE_METHOD(GenerateArea, "FREEZE plays printed steps until PATTERN OFF is released", "[app][generative]")
{
    gen.hits = 1;
    gen.route = model::GenRoute::Play;
    pat.cells[0][7].trig = model::Trig::Full;
    pat.midiFxOff[0] = true;
    CHECK(preview().output[0]); // manually bypassing MIDI FX keeps the generator live
    pat.printedGenerator[0] = true;
    const auto& v = preview();
    REQUIRE(v.frozen);
    const auto* controls = static_cast<const gui::screens::GenerateControls*>(router.view("generate.controls"));
    REQUIRE(controls != nullptr);
    CHECK(controls->frozen);
    CHECK(v.wheelOut == (1u << 7));
    CHECK(v.wheelGated == 0);
    CHECK(v.gated[7]); // WRITE STEPS still previews the edit
    CHECK(v.wheelVel[7] == pat.cells[0][7].velocity);
    CHECK(v.output.count() == 1);
    CHECK(v.output[7]);
    const auto* seq = static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    REQUIRE(seq != nullptr);
    CHECK_FALSE(seq->generative);
    pat.midiFxOff[0] = false;
    CHECK_FALSE(preview().frozen);
    controls = static_cast<const gui::screens::GenerateControls*>(router.view("generate.controls"));
    REQUIRE(controls != nullptr);
    CHECK_FALSE(controls->frozen);
    CHECK(preview().output[0]);
    CHECK_FALSE(preview().output[7]);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE previews the original condition passes after FREEZE expands the pattern",
                 "[app][generative][condition]")
{
    pat.length = 32;
    pat.loops.conditionLength[0] = 16;
    scene.tracks[0].seq.condition = 4; // 2:2
    gen.length = 16;
    gen.hits = 1;
    const auto& v = preview();
    CHECK(v.output.count() == 1);
    CHECK(v.output[16]);
    pat.length = 24; // no longer a whole number of source passes
    CHECK(preview().output.none());
}

TEST_CASE_METHOD(GenerateArea, "GENERATE keeps wheel marks and reads only this step and track's locks",
                 "[app][generative][condition]")
{
    using model::LockSlot;
    gen.hits = 4;
    gen.length = 16;
    gen.route = model::GenRoute::Play;
    pat.cells[0][0].trig = model::Trig::Param;
    pat.cells[0][1].trig = model::Trig::Full; // gated rest
    pat.cells[0][4].trig = model::Trig::Full; // rejected by probability
    pat.setLock({0, 0, LockSlot::Volume, 64.0});
    pat.setLock({0, 0, LockSlot::Condition, 1.0}); // 1ST
    pat.setLock({0, 0, LockSlot::Probability, 100.0});
    pat.setLock({0, 0, LockSlot::RetriggerCount, 5.0});
    pat.setLock({0, 1, LockSlot::Probability, 0.0});
    pat.setLock({0, 1, LockSlot::RetriggerCount, 9.0});
    pat.setLock({1, 0, LockSlot::RetriggerCount, 7.0});
    pat.setLock({4, 0, LockSlot::Probability, 0.0});
    pat.setLock({8, 1, LockSlot::Condition, 2.0}); // !1ST on a different track
    const auto& v = preview();
    CHECK(v.wheelStored == 0x13);
    CHECK(v.wheelGated == 0x02);
    CHECK(v.wheelOut == 0x1101);
    CHECK(v.added[0]);
    CHECK(v.wheelBurst[0] == 5);
    CHECK(v.wheelBurst[1] == 0);
    CHECK(v.wheelBurst[4] == 0);
    CHECK(v.wheelBurst[8] == 0);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE applies conditions and probability before and after WRITE STEPS",
                 "[app][generative][condition]")
{
    using namespace seqtest;
    gen.length = 16;
    gen.hits = 4;
    scene.tracks[0].seq.condition = 2; // !1ST
    pat.setLock({0, 0, model::LockSlot::Condition, 1.0}); // 1ST
    pat.setLock({4, 0, model::LockSlot::Condition, 0.0}); // ALWAYS
    pat.setLock({8, 0, model::LockSlot::Probability, 0.0});
    const auto& v = preview();
    CHECK(v.added.count() == 4);
    CHECK(v.output.count() == 2);
    CHECK(v.output[0]);
    CHECK(v.output[4]);
    CHECK(v.wheelOut == 0x11);
    for (bool write : {false, true})
    {
        if (write)
            REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
        Rig r;
        r.setPattern(0, 0, pat);
        r.seq.setTrackCondition(0, 0, 2);
        if (! write)
            r.seq.setGenerative(0, 0, engine::seq::specFrom(gen));
        r.clock.play();
        r.runUntilPpq(7.95);
        const auto ons = r.of(NoteKind::On, 0);
        REQUIRE(ons.size() == 4);
        CHECK(ons[0].frame == frameOf(0));
        CHECK(ons[1].frame == frameOf(1));
        CHECK(ons[2].frame == frameOf(5));
        CHECK(ons[3].frame == frameOf(7));
    }
}

TEST_CASE_METHOD(GenerateArea, "STEP edits a generated burst from its displayed count and writes the same repeats",
                 "[app][generative]")
{
    using namespace seqtest;
    using model::LockSlot;
    const int patternIndex = 0;
    app::ModelParamSource values(bus, &patternIndex);
    values.setFallback(&router.values());
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens,
                      .bodies = &bodies,
                      .values = &values,
                      .commands = [&](const gui::UiCommand& c) { return router.command(c); },
                      .views = [&](std::string_view key) { return router.view(key); }});
    gen.burst = 100;
    gen.hits = 2;
    gen.rate = 0;
    const auto initial = preview();
    REQUIRE(initial.stepBurst[0] > 1);
    REQUIRE(initial.stepBurst[8] > 1);
    REQUIRE(shell.open("track.sequence"));
    gui::DrawList dl;
    shell.frame(dl, 1000);
    dl.clear();
    shell.frame(dl, 1500);
    const bool held = GENERATE(false, true);
    if (held)
    {
        shell.state().setStepKeyHeld(1, true);
        shell.state().setStepKeyHeld(9, true);
    }
    else
    {
        hal::ControlEvent tap{hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown};
        tap.x = static_cast<std::int16_t>(100 / gui::touch::kToCanvas);
        tap.y = static_cast<std::int16_t>(225 / gui::touch::kToCanvas);
        shell.dispatch(tap, 1600);
        tap.value = gui::touch::kUp;
        shell.dispatch(tap, 1620);
    }
    dl.clear();
    shell.frame(dl, 1700);
    CHECK(shell.strip().model().columns[1].value == initial.stepBurst[held ? 8 : 0]);
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift}, 1710);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, 1720);
    shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift}, 1730);
    REQUIRE(pat.lock(0, 0, LockSlot::Condition));
    CHECK(pat.lock(0, 0, LockSlot::Condition)->value == 1);
    CHECK_FALSE(pat.lock(0, 0, LockSlot::RetriggerCount));
    CHECK(preview().stepBurst[0] == initial.stepBurst[0]);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, 1750);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, 1800);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 1}, 1850);
    const int count = initial.stepBurst[0] + 2;
    REQUIRE(pat.lock(0, 0, LockSlot::RetriggerCount));
    REQUIRE(pat.lock(0, 0, LockSlot::RetriggerSpeed));
    CHECK(pat.lock(0, 0, LockSlot::RetriggerCount)->value == count);
    CHECK(pat.lock(0, 0, LockSlot::RetriggerSpeed)->value == 3);
    CHECK(preview().stepBurst[0] == count);
    CHECK(scene.tracks[0].seq.retriggerCount == 1);
    if (held)
    {
        REQUIRE(pat.lock(8, 0, LockSlot::RetriggerCount));
        CHECK(pat.lock(8, 0, LockSlot::RetriggerCount)->value == initial.stepBurst[8] + 2);
    }
    else
        CHECK_FALSE(pat.lock(8, 0, LockSlot::RetriggerCount));

    const auto before = pat;
    for (bool write : {false, true})
    {
        if (write)
            REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
        Rig r;
        engine::seq::PerfStage perf;
        perf.setSequencer(&r.seq);
        r.perf = &perf;
        r.setPattern(0, 0, pat);
        if (! write)
            r.seq.setGenerative(0, 0, engine::seq::specFrom(gen));
        r.clock.play();
        r.runUntilPpq(1.9);
        const auto ons = r.of(NoteKind::On, 0);
        REQUIRE(ons.size() == static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i)
            CHECK(ons[static_cast<std::size_t>(i)].frame == std::llround(i * 1837.5));
    }
    REQUIRE(bus.undo());
    CHECK(pat == before);
}
