// The physical UI in the application: GuiHost::control → app::SurfaceHost → surface::InputRouter, with the real GUI
// shell and its screens. The chords open the real screens (with their breadcrumb parent), the capture masks hand the
// screens their keys, and the status row follows REC and the MUTE key.
#include "app/GuiHost.h"
#include "app/EngineHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"

#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/ScaleMap.h"
#include "model/BarMode.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>

using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    double now = 1000.0;
    void ev(Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10;
    }
    void tap(Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    }
    void shiftTap(Control c)
    {
        ev(Kind::Press, Control::Shift);
        tap(c);
        ev(Kind::Release, Control::Shift, 0);
    }
    void screenTouch(float x, float y, int phase)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = Control::Screen;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        e.value = static_cast<std::int16_t>(phase);
        gui.control(e, now);
    }
    void touch(float x, float y)
    {
        screenTouch(x, y, gui::touch::kDown);
        now += 10;
        screenTouch(x, y, gui::touch::kUp);
    }
    std::string_view screen() { return gui.shell().current().id; }
    bool frame() { return gui.surface().frame(now, nullptr); }
};
} // namespace

TEST_CASE("surface in the app: chords open the screens, BACK returns to their parent")
{
    Rig r;
    r.frame();
    CHECK(r.screen() == "home");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "sceneManager");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "home");
    r.shiftTap(Control::PadModeTrack);
    CHECK(r.screen() == "sampling.live");
    r.tap(Control::Back);
    CHECK(r.screen() == "track.menu");
    r.tap(Control::Home);
    r.tap(Control::PadModeScale);
    r.shiftTap(Control::PadModeScale);
    CHECK(r.screen() == "track.playback.setScale");
    r.tap(Control::Back);
    CHECK(r.screen() == "track.playback");
    r.shiftTap(Control::StripHold); // SHIFT + HOLD toggles GENERATE from any screen
    CHECK(r.screen() == "track.generate");
    r.shiftTap(Control::StripHold);
    CHECK(r.screen() == "track.playback");
}

TEST_CASE("surface in the app: pads select and mute, REC and the MUTE key reach the status row")
{
    Rig r;
    r.tap(Control::Pad4);
    CHECK(r.gui.shell().state().selectedTrack == 4);
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    CHECK(r.bus.project().scenes[0].tracks[1].mute);
    CHECK(r.frame()); // input since the last frame: GuiHost draws
    CHECK_FALSE(r.frame());
    CHECK(r.gui.shell().state().padMuteView == gui::UiState::PadMuteView::Mute);
    r.tap(Control::Rec);
    r.frame();
    CHECK(r.gui.shell().state().recArmed);
}

// No engine here: the silence and the missing hit flash are test_input_router's ([track-select]), over a real engine.
TEST_CASE("surface in the app: TRACK MODE SILENT: TRACK + pad selects and keeps the screen and the pad mode; "
          "SAMPLING/EDIT records nothing",
          "[track-select]")
{
    Rig r;
    const auto mode = [&r] { return r.gui.surface().router().pads().mode(); };
    CHECK_FALSE(r.gui.surface().router().options().silentTrack); // UTILITY › PADS › TRACK MODE: STANDARD
    r.ev(Kind::Press, Control::PadModeTrack);
    CHECK(mode() == domain::PadMode::Track); // the stock TRACK key: on its press
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.tap(Control::PadModeTrack);
    REQUIRE(mode() == domain::PadMode::Play);
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("pads.trackMode") != nullptr);
    values.set("pads.trackMode", 0, 1); // SILENT
    r.now += 1000;                      // the settings are read every 250 ms
    r.frame();
    REQUIRE(r.gui.surface().router().options().silentTrack);
    REQUIRE(r.gui.shell().open("track.menu"));
    r.tap(Control::PadModeScale);
    REQUIRE(mode() == domain::PadMode::Scale);
    r.ev(Kind::Press, Control::PadModeTrack);
    r.tap(Control::Pad7);
    r.tap(Control::Pad9);
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.frame();
    CHECK(r.screen() == "track.menu");
    CHECK(r.gui.shell().state().selectedTrack == 9);
    CHECK(mode() == domain::PadMode::Scale);

    // SAMPLING/EDIT: a pad records into its track; TRACK + pad only selects.
    const auto sampling = [&r] {
        return static_cast<const gui::screens::SamplingView*>(r.gui.router().view("sampling"));
    };
    REQUIRE(r.gui.shell().open("sampling.edit"));
    r.frame();
    r.ev(Kind::Press, Control::PadModeTrack);
    r.tap(Control::Pad3);
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.frame();
    CHECK(r.screen() == "sampling.edit");
    CHECK(r.gui.shell().state().selectedTrack == 3);
    CHECK(mode() == domain::PadMode::Scale);
    r.ev(Kind::Press, Control::PadModeTrack);
    r.ev(Kind::Press, Control::Pattern); // PATTERN + pad leaves this screen its pad; TRACK still only selects
    r.tap(Control::Pad4);
    r.ev(Kind::Release, Control::Pattern, 0);
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.frame();
    CHECK(r.gui.shell().state().selectedTrack == 4);
    CHECK((sampling() == nullptr || sampling()->hub == nullptr)); // no REC: the ring is allocated by the first one
    r.tap(Control::PadModeScale); // PLAY
    r.tap(Control::Pad5); // the control: a plain pad records into track 5
    r.frame();
    CHECK(r.gui.shell().state().selectedTrack == 5);
    REQUIRE(sampling() != nullptr);
    CHECK(sampling()->hub != nullptr);
}

TEST_CASE("surface in the app: panel pad pressure reaches the audio engine and clears on release", "[mod-routes]")
{
    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    app::GuiHost gui(bus, &engine, {});
    const auto pad = [&](Kind kind, std::int16_t value) {
        gui.control({.kind = kind, .control = Control::Pad1, .value = value, .source = hal::kSourcePanel}, 1000.0);
        engine.engine().processBlock();
    };
    pad(Kind::Press, 110);
    pad(Kind::Pressure, 83);
    CHECK(engine.engine().router().padPressure()[0] == 83);
    pad(Kind::Release, 0);
    CHECK(engine.engine().router().padPressure()[0] == 0);
}

TEST_CASE("surface in the app: a pad plays at its hit's velocity, on both pad paths; there is no machine-wide PAD VELOCITY")
{
    // As on the stock unit (OS 1.6), each track decides with its TRACK SETTING VELOCITY whether its sound follows the
    // hit; the pads always pass the hit's velocity on. A pads.velocity saved by an older DriftOS changes nothing.
    const bool direct = GENERATE(false, true);
    CAPTURE(direct);
    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    app::GuiHost gui(bus, &engine, {});
    double now = 1000.0;
    gui.surface().frame(now, nullptr); // reads the UTILITY settings
    gui.surface().router().setDirectPads(direct);
    const auto hit = [&](std::int16_t velocity) {
        if (direct)
            engine.triggers().padHit(base::PadIndex::fromNumber(1), velocity, 0);
        gui.control({.kind = Kind::Press, .control = Control::Pad1, .value = velocity, .source = hal::kSourcePanel},
                    now += 10.0);
        engine.engine().processBlock();
        int played = -1;
        for (const auto& e : engine.engine().router().blockEvents())
            if (e.kind == engine::notes::NoteKind::On && e.source == engine::notes::NoteSource::Pad && e.track == 0)
                played = e.velocity;
        if (direct)
            engine.triggers().padRelease(base::PadIndex::fromNumber(1), 0);
        gui.control({.kind = Kind::Release, .control = Control::Pad1, .value = 0, .source = hal::kSourcePanel},
                    now += 10.0);
        engine.engine().processBlock();
        return played;
    };

    auto& values = gui.shell().values();
    CHECK(values.spec("pads.velocity") == nullptr); // no UTILITY row
    CHECK(hit(40) == 40);
    CHECK(hit(120) == 120);

    values.set("pads.velocity", 0, 0); // what an older DriftOS saved for PAD VELOCITY OFF
    gui.surface().frame(now += 1000.0, nullptr);
    CHECK(hit(40) == 40);
}

TEST_CASE("surface in the app: UTILITY's MUTE LED BRIGHTNESS lights a muted pad at its level")
{
    Rig r;
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2); // mute track 2
    r.frame();
    const auto pad2 = [&r] {
        surface::LampFrame f;
        r.gui.surface().router().lamps(f, {}, r.now);
        return f[Control::Pad2];
    };
    CHECK(r.gui.surface().router().options().mutedPadLevel == 0); // OFF by default: the muted pad is dark
    CHECK(pad2().mode == surface::LampMode::Off);
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.mutedBrightness") != nullptr);
    values.set("lamps.mutedBrightness", 0, 3); // MEDIUM
    r.now += 1000;                             // the settings are read every 250 ms
    r.frame();
    CHECK(r.gui.surface().router().options().mutedPadLevel == surface::mutedPadLevel(3));
    CHECK(pad2().mode == surface::LampMode::Level);
    CHECK(pad2().level == surface::mutedPadLevel(3));
    values.set("lamps.mutedBrightness", 0, 0);
    r.now += 1000;
    r.frame();
    CHECK(pad2().mode == surface::LampMode::Off);
}

TEST_CASE("surface in the app: MOTION STEP LEDS only switches the dim white step markers", "[motion]")
{
    Rig r;
    auto& host = r.gui.surface();
    auto& values = r.gui.shell().values();
    const auto lamps = [&](int play = -1) {
        surface::LampFrame f;
        host.router().lamps(f, {.playing = play >= 0, .playStep = play}, r.now);
        return f;
    };
    using surface::LampMode;
    constexpr auto white = surface::lampcolour::white;
    REQUIRE(host.performer().setPatternLength(0, 0, 32));
    values.set("track.motionRec", 0, 1);
    REQUIRE(host.recorder().recordMotion(0, 0, 0, "track.pan", 0.875, 10));
    REQUIRE(host.recorder().recordMotion(0, 0, 0, "track.pan", 3, 20));
    REQUIRE(host.recorder().recordMotion(0, 0, 0, "track.pan", 31.5, 30));
    REQUIRE(host.recorder().recordMotion(0, 1, 0, "track.pan", 6, 40)); // another pattern
    r.frame();
    values.set("track.motionRec", 0, 0); // the recording remains
    const auto recorded = r.bus.project().scenes[0].tracks[0].motion;
    values.setLock("playback.pitch", 0, 2, -4);
    REQUIRE(host.performer().setStepTrigger(0, 0, 0, 2, true, 3)); // PARAM
    r.tap(Control::Step4); // recorded movement and a FULL trigger
    REQUIRE(host.performer().setStepTrigger(0, 0, 0, 4, true, 2)); // HALF
    r.tap(Control::Step6);
    values.setLock("playback.pitch", 0, 6, 2); // a locked trigger pulses
    r.bus.checkpoint();

    REQUIRE(values.spec("lamps.motionSteps") != nullptr);
    CHECK(values.get("lamps.motionSteps", 0) == 0);
    const auto off = lamps();
    for (auto key : {Control::Step1, Control::Step2, Control::Step3})
        CHECK(off[key].mode == LampMode::Off);
    CHECK(off[Control::Step4].mode == LampMode::On);
    CHECK(off[Control::Step4].rgb != white);
    CHECK(off[Control::Step5].mode == LampMode::Dim);
    CHECK(off[Control::Step6].mode == LampMode::Pulse);
    CHECK(lamps(0)[Control::Step1] == surface::LampState {LampMode::On, white});

    values.set("lamps.motionSteps", 0, 1);
    r.frame();
    const auto on = lamps();
    for (auto key : {Control::Step1, Control::Step2, Control::Step3})
        CHECK(on[key] == surface::LampState {LampMode::Dim, white});
    for (int k = 4; k <= 16; ++k)
        CHECK(on[hal::step(k)] == off[hal::step(k)]);
    CHECK(lamps(0)[Control::Step1] == surface::LampState {LampMode::On, white});
    CHECK_FALSE(r.bus.dirty());

    r.tap(Control::Bar2);
    CHECK(lamps()[Control::Step1].mode == LampMode::Off);
    CHECK(lamps()[Control::Step16].mode == LampMode::Dim);
    r.tap(Control::Pad2); // the same bar on a track with no motion
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    r.tap(Control::Pad1);
    REQUIRE(host.performer().setPatternLength(0, 0, 31));
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    REQUIRE(r.bus.undo());
    CHECK(lamps()[Control::Step16].mode == LampMode::Dim);
    REQUIRE(r.gui.shell().command({"motion.lanes.toggle", 0, 0}));
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    REQUIRE(r.bus.undo());
    CHECK(lamps()[Control::Step16].mode == LampMode::Dim);
    values.set("lamps.motionSteps", 0, 0);
    r.frame();
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    CHECK(r.bus.project().scenes[0].tracks[0].motion == recorded);
}

TEST_CASE("surface in the app: REPEAT ZONES changes the lamps for the current strip position", "[ribbon]")
{
    Rig r;
    r.tap(Control::StripMode);
    r.ev(Kind::Touch, Control::Strip, 112);
    r.frame();
    const auto& performer = r.gui.surface().performer();
    CHECK(performer.stripLeds() == 0xc0);
    r.gui.shell().values().set("ribbon.repeatZones", 0, 2);
    r.frame();
    CHECK(performer.stripLeds() == 0x80);
}

TEST_CASE("surface in the app: SEQUENCE takes the step keys; HOME's step keys enter triggers")
{
    Rig r;
    r.tap(Control::Step3); // HOME: step entry on the selected track 1
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
    r.gui.shell().open("track.sequence");
    CHECK(r.screen() == "track.sequence");
    r.tap(Control::Step3); // the screen's step editor, not the surface's
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
}

TEST_CASE("surface in the app: eight-bar selection follows playback and shares step-lock targets with SEQUENCE")
{
    Rig r;
    r.shiftTap(Control::Pattern);
    r.shiftTap(Control::Bar4);
    r.tap(Control::Back);
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.sequence"));

    engine::UiFeed feed;
    feed.playing = true;
    feed.ppq = feed.heardPpq = 16.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(shell.state().bars.shown() == 4);
    r.ev(Kind::Press, Control::Step1);
    CHECK(shell.state().heldPatternStep() == 65);

    r.shiftTap(Control::Bar4); // pin bar 8
    feed.ppq = feed.heardPpq = 20.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(shell.state().bars.shown() == 7);
    r.ev(Kind::Press, Control::Step16);
    CHECK(shell.state().heldPatternStep() == 128);
    r.ev(Kind::Turn, Control::Knob1, 2);
    const auto& pattern = r.bus.project().scenes[0].patterns[0];
    REQUIRE(pattern.lock(64, 0, model::LockSlot::Offset) != nullptr);
    REQUIRE(pattern.lock(127, 0, model::LockSlot::Offset) != nullptr);
    CHECK(pattern.lock(0, 0, model::LockSlot::Offset) == nullptr);

    r.ev(Kind::Release, Control::Step16, 0);
    CHECK(shell.state().heldPatternStep() == 65);
    r.ev(Kind::Release, Control::Step1, 0);
    r.shiftTap(Control::Bar4); // return to the currently playing bar 6
    CHECK(shell.state().bars.shown() == 5);

    gui::DrawList draw;
    const auto paint = [&] {
        draw.clear();
        shell.frame(draw, r.now);
    };
    paint();
    r.touch(780, 550); // BAR 5 on the touch screen
    CHECK(shell.state().bars.shown() == 4);
    r.touch(780, 550);
    CHECK(shell.state().bars.shown() == 5);

    r.ev(Kind::Press, Control::Shift);
    r.touch(570, 550); // the last painted frame still shows BAR2 here
    CHECK(shell.state().bars.shown() == 1);
    paint();
    r.touch(570, 550); // the first on-screen button now selects BAR5
    CHECK(shell.state().bars.shown() == 4);
    r.touch(900, 550); // the fourth one selects BAR8
    CHECK(shell.state().bars.shown() == 7);
    r.touch(570, 550);
    REQUIRE(shell.state().bars.shown() == 4);
    paint();
    r.ev(Kind::Release, Control::Shift, 0);
    r.touch(900, 550); // BAR8 is still visible until the next frame
    CHECK(shell.state().bars.shown() == 7);
    paint();
    r.touch(530, 550);
    CHECK(shell.state().bars.shown() == 0);
}

TEST_CASE("surface in the app: Follow stays on the audible bar through wrap and redraws on external STOP")
{
    Rig r;
    REQUIRE(r.gui.surface().router().performer().setPatternLength(0, 0, 128));
    auto& state = r.gui.shell().state();
    r.frame();

    engine::UiFeed feed;
    feed.playing = true;
    feed.blocks = 100;
    feed.ppq = 32.04;
    feed.heardPpq = 31.96;
    feed.patternStartPpq = 32.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 7); // the render wrapped while the output was still in bar 8
    feed.heardPpq = 32.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 0);

    feed.heardPpq = 49.0;
    feed.ppq = 49.08;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 4);
    feed.playing = false;
    CHECK(r.gui.surface().frame(r.now, &feed)); // external STOP has no UI input to request a redraw
    CHECK(state.bars.shown() == 0);

    feed.playing = true;
    feed.ppq = 50.04;
    feed.heardPpq = 49.98;
    feed.patternStartPpq = 46.0;
    feed.runStartPpq = 50.0; // CONTINUE switched on bar 2 of the new pattern
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 0);
    feed.heardPpq = 50.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 1);
}

TEST_CASE("surface in the app: Sequence Follow overrides either bar mode", "[sequence-follow][bar-mode]")
{
    const auto mode = GENERATE(model::BarMode::Four, model::BarMode::Eight);
    Rig r;
    auto& surface = r.gui.surface();
    auto& shell = r.gui.shell();
    auto& values = shell.values();
    auto& bars = shell.state().bars;
    REQUIRE(surface.performer().setPatternLength(0, 0, 128));
    values.set("seq.barMode", 0, static_cast<float>(mode));
    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::Off));

    engine::UiFeed feed;
    feed.playing = true;
    const auto playBar = [&](int bar) {
        feed.ppq = feed.heardPpq = 4.0 * (bar - 1);
        return surface.frame(r.now, &feed);
    };
    const int lastBar = model::maxBars(mode);
    CAPTURE(lastBar);
    playBar(lastBar);
    CHECK(bars.shown() == 0);
    r.tap(Control::Bar2);
    r.tap(Control::Bar2);
    CHECK(bars.shown() == 1);
    CHECK_FALSE(bars.following());

    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::On));
    CHECK(playBar(lastBar));
    CHECK(bars.shown() == lastBar - 1);
    CHECK(bars.following());
    r.tap(Control::Bar1);
    playBar(3);
    CHECK(bars.shown() == 0);
    CHECK_FALSE(bars.following());
    r.tap(Control::Bar1);
    CHECK(bars.shown() == 2);
    CHECK(bars.following());
    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::Off));
    playBar(1);
    CHECK(bars.shown() == 2);
    CHECK(surface.performer().patternLength(0, 0) == lastBar * base::kStepsPerBar);
    CHECK(r.bus.project().scenes[0].patterns[0].length == 128);

    const auto other = mode == model::BarMode::Four ? model::BarMode::Eight : model::BarMode::Four;
    values.set("seq.barMode", 0, static_cast<float>(other));
    playBar(model::maxBars(other));
    CHECK_FALSE(bars.following());
    CHECK(bars.shown() == 2);
    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::On));
    playBar(model::maxBars(other));
    CHECK(bars.following());
    CHECK(bars.shown() == model::maxBars(other) - 1);
}

TEST_CASE("surface in the app: Sequence Follow waits for physical and touch steps to release", "[sequence-follow]")
{
    const auto mode = GENERATE(model::BarMode::Four, model::BarMode::Eight);
    Rig r;
    auto& surface = r.gui.surface();
    auto& shell = r.gui.shell();
    auto& state = shell.state();
    REQUIRE(surface.performer().setPatternLength(0, 0, 128));
    shell.values().set("seq.barMode", 0, static_cast<float>(mode));
    shell.values().set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::On));
    REQUIRE(shell.open("track.sequence"));

    engine::UiFeed feed;
    feed.playing = true;
    const auto playBar = [&](int bar) {
        feed.ppq = feed.heardPpq = 4.0 * (bar - 1);
        surface.frame(r.now, &feed);
    };
    playBar(2);
    REQUIRE(state.bars.shown() == 1);
    r.ev(Kind::Press, Control::Step1);
    playBar(3);
    CHECK(state.bars.shown() == 1);
    CHECK(state.heldPatternStep() == 17);
    surface::LampFrame lamps;
    surface.router().lamps(lamps, {.playing = true, .playStep = 32}, r.now);
    CHECK(lamps[Control::BarPosition3].mode == surface::LampMode::On);
    r.ev(Kind::Turn, Control::Knob1, 2);
    const auto& pattern = r.bus.project().scenes[0].patterns[0];
    CHECK(pattern.lock(16, 0, model::LockSlot::Offset) != nullptr);
    CHECK(pattern.lock(32, 0, model::LockSlot::Offset) == nullptr);

    r.screenTouch(100, 240, gui::touch::kDown); // step 17, before the long-press threshold
    REQUIRE(state.sequenceStepTouched);
    r.ev(Kind::Release, Control::Step1, 0);
    CHECK(state.heldPatternStep() == 0);
    playBar(4);
    CHECK(state.bars.shown() == 1);
    gui::DrawList draw;
    r.now += 550;
    shell.frame(draw, r.now);
    CHECK(state.heldPatternStep() == 17);
    r.screenTouch(100, 240, gui::touch::kUp);
    CHECK(state.heldPatternStep() == 0);
    playBar(4);
    CHECK(state.bars.shown() == 3);

    r.screenTouch(100, 240, gui::touch::kDown);
    playBar(1);
    CHECK(state.bars.shown() == 3);
    r.tap(Control::Home); // navigation cancels the pending touch
    playBar(1);
    CHECK(state.bars.shown() == 0);
}

TEST_CASE("surface in the app: an idle SEQUENCE touch reaches long-press and a popup cancels it", "[sequence-follow]")
{
    Rig r;
    auto& shell = r.gui.shell();
    auto& state = shell.state();
    REQUIRE(shell.open("track.sequence"));
    gui::DrawList draw;
    r.now += 1000;
    shell.frame(draw, r.now);

    r.screenTouch(100, 240, gui::touch::kDown);
    shell.frame(draw, r.now);
    REQUIRE(state.sequenceStepTouched);
    CHECK(state.heldPatternStep() == 0);
    CHECK_FALSE(shell.dirty(r.now + 450.0));
    r.now += 550;
    REQUIRE(shell.dirty(r.now));
    shell.frame(draw, r.now);
    CHECK(state.heldPatternStep() == 1);

    gui::MessageRequest message;
    message.title = "Confirm";
    shell.showMessage(std::move(message));
    REQUIRE(shell.topPopup() != nullptr);
    CHECK_FALSE(state.sequenceStepTouched);
    CHECK(state.heldPatternStep() == 0);
    r.screenTouch(100, 240, gui::touch::kUp);
    CHECK(state.heldPatternStep() == 0);

    r.tap(Control::Back);
    REQUIRE(shell.topPopup() == nullptr);
    r.screenTouch(100, 240, gui::touch::kDown);
    r.now += 550;
    r.screenTouch(100, 240, gui::touch::kUp); // lift after the deadline, before another paint
    r.ev(Kind::Turn, Control::Knob1, 2);
    CHECK(r.bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Offset) == nullptr);
}

TEST_CASE("surface in the app: BAR still selects an edit page while PATTERN takes the step keys")
{
    Rig r;
    REQUIRE(r.gui.surface().router().performer().setPatternLength(0, 0, 128));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.sequence"));
    r.tap(Control::Pattern);
    r.shiftTap(Control::Bar3);
    CHECK(shell.state().bars.shown() == 6);
    CHECK(r.gui.surface().router().steps().mode() == surface::KeyMode::Pattern);
    r.tap(Control::Pattern);
    CHECK(shell.state().bars.shown() == 6);
}

TEST_CASE("surface in the app: overlapping step taps enter each trigger")
{
    Rig r;
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];

    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step3);
    r.ev(Kind::Press, Control::Step5);
    CHECK(steps[0].trig == model::Trig::Full);
    CHECK(steps[2].trig == model::Trig::Full);
    CHECK(steps[4].trig == model::Trig::Full);
    r.ev(Kind::Release, Control::Step3, 0);
    r.ev(Kind::Release, Control::Step5, 0);
    r.ev(Kind::Release, Control::Step1, 0);
    CHECK(steps[0].trig == model::Trig::Full);
    CHECK(steps[2].trig == model::Trig::Full);
    CHECK(steps[4].trig == model::Trig::Full);
    CHECK(r.gui.shell().state().stepHeld == 0);
}

TEST_CASE("surface in the app: an encoder locks every held step at its original bar")
{
    Rig r;
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.playback"));
    REQUIRE(r.gui.surface().router().performer().setPatternLength(0, 0, 32));
    auto& values = shell.values();
    constexpr std::string_view pitch = "playback.pitch";
    values.setLock(pitch, 0, 3, -4);
    float value = 0;

    r.ev(Kind::Press, Control::Step3);
    r.tap(Control::Bar2);
    r.ev(Kind::Press, Control::Step7);
    CHECK(shell.state().heldPatternStep() == 23);
    r.ev(Kind::Turn, Control::Knob1, 2);
    REQUIRE(values.lockOf(pitch, 0, 3, value));
    CHECK(value == -2);
    REQUIRE(values.lockOf(pitch, 0, 23, value));
    CHECK(value == 2);
    CHECK_FALSE(values.lockOf(pitch, 0, 19, value));

    r.ev(Kind::Release, Control::Step7, 0);
    CHECK(shell.state().heldPatternStep() == 3);
    r.ev(Kind::Turn, Control::Knob1, 1);
    REQUIRE(values.lockOf(pitch, 0, 3, value));
    CHECK(value == -1);
    REQUIRE(values.lockOf(pitch, 0, 23, value));
    CHECK(value == 2);

    r.tap(Control::Step8); // a new tap can still enter a trigger after a turn on the other held steps
    r.ev(Kind::Release, Control::Step3, 0);
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];
    CHECK(steps[2].trig == model::Trig::Full);
    CHECK(steps[22].trig == model::Trig::Full);
    CHECK(steps[23].trig == model::Trig::Full);
    CHECK(shell.state().stepHeld == 0);
}

TEST_CASE("surface in the app: SEQUENCE selects overlapping taps and holds steps for locks")
{
    Rig r;
    REQUIRE(r.gui.shell().open("track.sequence"));
    auto& values = r.gui.shell().values();
    constexpr std::string_view count = "seq.retriggerCount";
    float value = 0;

    r.ev(Kind::Press, Control::Step2);
    r.ev(Kind::Press, Control::Step4);
    r.ev(Kind::Release, Control::Step2, 0);
    r.ev(Kind::Release, Control::Step4, 0);
    r.ev(Kind::Turn, Control::Knob2, 2); // targets selected on release
    REQUIRE(values.lockOf(count, 0, 2, value));
    CHECK(value == 3);
    REQUIRE(values.lockOf(count, 0, 4, value));
    CHECK(value == 3);
    CHECK(values.get(count, 0) == 1);
    r.tap(Control::Step2); // deselect both targets
    r.tap(Control::Step4);

    r.ev(Kind::Press, Control::Step6);
    r.ev(Kind::Press, Control::Step8);
    r.ev(Kind::Turn, Control::Knob2, 3); // both steps are held
    r.ev(Kind::Release, Control::Step8, 0);
    r.ev(Kind::Release, Control::Step6, 0);
    REQUIRE(values.lockOf(count, 0, 6, value));
    CHECK(value == 4);
    REQUIRE(values.lockOf(count, 0, 8, value));
    CHECK(value == 4);
    r.ev(Kind::Turn, Control::Knob2, 1);
    CHECK(values.get(count, 0) == 2); // locking did not select either step as a target
}

TEST_CASE("surface in the app: SEQUENCE's SHIFT page turns PROBABILITY: the track's, a target's, a held step's",
          "[chance]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("track.sequence"));
    auto& values = r.gui.shell().values();
    constexpr std::string_view prob = "seq.probability", speed = "seq.retriggerSpeed";
    float value = 0;
    CHECK(values.get(prob, 0) == 100);
    const float speed0 = values.get(speed, 0);

    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob3, -3); // no target, no held step: the track's default
    CHECK(r.gui.shell().strip().model().tab == "SEQUENCE SHIFT");
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(values.get(prob, 0) == 97);
    CHECK(r.bus.project().scenes[0].tracks[0].seq.probability == 97);
    CHECK(values.get(speed, 0) == speed0);
    r.ev(Kind::Turn, Control::Knob3, 1); // without SHIFT: RETRIGGER SPD as before
    CHECK(values.get(prob, 0) == 97);
    CHECK(values.get(speed, 0) != speed0);

    r.tap(Control::Step2); // a target
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob3, -10);
    r.ev(Kind::Release, Control::Shift, 0);
    REQUIRE(values.lockOf(prob, 0, 2, value));
    CHECK(value == 87); // from the target's value (the track's 97)
    CHECK(values.get(prob, 0) == 97);
    r.tap(Control::Step2); // deselected

    r.ev(Kind::Press, Control::Step6); // a held step
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob3, -50);
    r.ev(Kind::Release, Control::Shift, 0);
    r.ev(Kind::Release, Control::Step6, 0);
    REQUIRE(values.lockOf(prob, 0, 6, value));
    CHECK(value == 47);
    const auto* lock = r.bus.project().scenes[0].patterns[0].lock(5, 0, model::LockSlot::Probability);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 47);
}

TEST_CASE("surface in the app: PATTERN and SCENE keys work from a MIDI sequence in SCALE")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Midi;
    r.bus.replaceProject(std::move(p));
    REQUIRE(r.gui.shell().open("track.sequence"));
    r.tap(Control::PadModeScale);
    r.tap(Control::Play);
    auto& perf = r.gui.surface().router().performer();

    r.ev(Kind::Press, Control::Step3);
    CHECK(r.gui.shell().state().stepHeld == 3);
    r.tap(Control::Pattern);
    r.ev(Kind::Release, Control::Step3, 0);
    CHECK(r.gui.shell().state().stepHeld == 0);
    r.tap(Control::Step4);
    CHECK(perf.pendingScene() == 0);
    CHECK(perf.pendingPattern() == 3);
    CHECK(r.gui.shell().state().stepHeld == 0);

    r.tap(Control::PadModeTrack);
    r.tap(Control::Scene);
    r.tap(Control::Step2);
    r.tap(Control::Step5);
    CHECK(perf.pendingScene() == 1);
    CHECK(perf.pendingPattern() == 4);
    CHECK(r.screen() == "track.sequence");
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][3].trig == model::Trig::Off);

    r.tap(Control::Scene);
    r.shiftTap(Control::Pattern);
    r.tap(Control::Bar3);
    CHECK(perf.patternLength(0, 0) == 48);
}

TEST_CASE("surface in the app: HOME shows note controls for MIDI and AS-1")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[1].type = model::TrackType::Midi;
    p->scenes[0].tracks[2].type = model::TrackType::As1;
    r.bus.replaceProject(std::move(p));
    gui::DrawList dl;
    auto& shell = r.gui.shell();
    const auto label = [&shell](int i) {
        const auto* spec = shell.strip().model().columns[static_cast<std::size_t>(i)].spec;
        return spec != nullptr ? spec->label : std::string_view {};
    };
    r.tap(Control::PadModeTrack);
    r.tap(Control::Pad2);
    shell.frame(dl, r.now);
    CHECK(label(0) == "NOTE 1");
    CHECK(label(1) == "VELOCITY");
    CHECK(label(2) == "LENGTH");
    CHECK(label(5) == "NOTE 4");

    r.tap(Control::Pad3);
    shell.frame(dl, r.now);
    CHECK(label(1) == "VELOCITY");
    CHECK(label(2) == "LENGTH");
    CHECK(label(3).empty());
    CHECK(label(5).empty());

    r.tap(Control::Pad1);
    shell.frame(dl, r.now);
    CHECK(label(0) == "VOLUME");
}

TEST_CASE("surface in the app: MIDI SCALE AREA moves by four degrees and keeps the old page")
{
    Rig r;
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[0];
    track.type = model::TrackType::Midi;
    track.midiScale.position = -1;
    track.midiScale.rootNote = 63;
    r.bus.replaceProject(std::move(p));

    auto& shell = r.gui.shell();
    gui::DrawList dl;
    REQUIRE(shell.open("track.setScaleMidi"));
    shell.frame(dl, r.now);
    const auto& area = shell.strip().model().columns[0];
    CHECK(area.value == -16.0f);
    r.ev(Kind::Turn, Control::Knob1, 2);
    shell.frame(dl, r.now);

    CHECK(area.value == -8.0f);
    const auto& scale = r.bus.project().scenes[0].tracks[0].midiScale;
    CHECK(scale.position == -1);
    CHECK(scale.degreeOffset == 8);
    auto& performer = r.gui.surface().router().performer();
    CHECK_FALSE(performer.scaleRoot(0, 0, 0));
    CHECK(performer.scaleRoot(0, 0, 8));
    REQUIRE(r.bus.undo());
    CHECK(scale.degreeOffset == 0);
}

TEST_CASE("surface in the app: SET SCALE selector moves the note and confirms the SCALE list", "[scale-selector]")
{
    Rig r;
    const auto type = GENERATE(model::TrackType::Sample, model::TrackType::Midi, model::TrackType::As1);
    const bool midi = type != model::TrackType::Sample;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = type;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    shell.state().skin = gui::theme::Skin::Classic;
    shell.state().reduceMotion = true;
    REQUIRE(shell.open(midi ? "track.setScaleMidi" : "track.playback.setScale"));
    gui::DrawList dl;
    const auto selected = gui::theme::palette(gui::theme::Skin::Classic).text1;
    const auto padSelected = [&](int pad) {
        dl.clear();
        shell.frame(dl, r.now);
        const auto cell = gui::PadMap::cell(pad);
        return std::ranges::any_of(dl.commands(), [&](const gui::DrawCmd& cmd) {
            return cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == selected && cmd.rect.x == cell.x &&
                   cmd.rect.y == cell.y && cmd.rect.w == cell.w && cmd.rect.h == cell.h;
        });
    };

    CHECK(padSelected(0));
    r.ev(Kind::Turn, Control::Selector, 1);
    CHECK(padSelected(1));
    CHECK_FALSE(padSelected(0));
    r.ev(Kind::Turn, Control::Selector, -100);
    CHECK_FALSE(padSelected(0));
    const auto& map = gui::ScaleMap::kPanel;
    CHECK(std::ranges::count_if(dl.commands(), [&](const gui::DrawCmd& cmd) {
        return cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == selected && cmd.rect.w == gui::ScaleMap::kCellW &&
               cmd.rect.h == gui::ScaleMap::kCellH && cmd.rect.x > map.x && cmd.rect.right() < map.right();
    }) == 1);
    r.ev(Kind::Turn, Control::Selector, 24);
    CHECK(padSelected(0));

    r.tap(Control::SelectorPush);
    CHECK_FALSE(shell.popupOpen());
    r.touch(96, gui::layout::contentTop + 45);
    REQUIRE(shell.popupOpen());
    r.ev(Kind::Turn, Control::Selector, 1);
    r.tap(Control::SelectorPush);
    const auto& track = r.bus.project().scenes[0].tracks[0];
    CHECK((midi ? track.midiScale.type : track.padScale.type) == 1);
    CHECK(padSelected(0));
    r.ev(Kind::Turn, Control::Selector, 1);
    CHECK(padSelected(1));
    if (! midi)
    {
        shell.values().set("playback.stretch", shell.state().trackScope(),
                           static_cast<float>(model::StretchMode::MasterTempo));
        r.ev(Kind::Turn, Control::Selector, 100);
        CHECK(padSelected(7)); // the octave above the root in Ionian
        shell.values().set("playback.stretch", shell.state().trackScope(),
                           static_cast<float>(model::StretchMode::Resample));
        r.ev(Kind::Turn, Control::Selector, 1);
        CHECK(padSelected(0));
    }
}

TEST_CASE("surface in the app: a held step edits the bar shown on the panel")
{
    Rig r;
    auto p = model::newProject();
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 32;
    pat.cells[0][16] = {model::Trig::Full, 80, -2, 3};
    r.bus.replaceProject(std::move(p));
    r.tap(Control::Bar2);
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Turn, Control::Knob1, -1);
    r.ev(Kind::Release, Control::Step1, 0);
    const auto& result = r.bus.project().scenes[0].patterns[0];
    CHECK(result.lock(0, 0, model::LockSlot::Volume) == nullptr);
    REQUIRE(result.lock(16, 0, model::LockSlot::Volume) != nullptr);
    CHECK(result.cells[0][16] == model::StepCell {model::Trig::Full, 80, -2, 3});
    r.tap(Control::Step1);
    surface::LampFrame lamps;
    r.gui.surface().router().lamps(lamps, {}, r.now);
    CHECK(lamps[Control::Step1].mode == surface::LampMode::Off); // the lock remains after removing the note
    REQUIRE(result.lock(16, 0, model::LockSlot::Volume) != nullptr);
    r.gui.shell().values().set("lamps.motionSteps", 0, 1);
    r.frame();
    r.gui.surface().router().lamps(lamps, {}, r.now);
    CHECK(lamps[Control::Step1].mode == surface::LampMode::Dim);
    CHECK(lamps[Control::Step1].rgb == surface::lampcolour::white);
    r.tap(Control::Step1);
    CHECK(result.cells[0][16] == model::StepCell {model::Trig::Full, 80, -2, 3});
}

TEST_CASE("surface in the app: two TRACK SETTING taps move track data and steps")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Midi;
    p->scenes[0].patterns[0].cells[0][8].trig = model::Trig::Full;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic);
    CAPTURE(static_cast<int>(skin));
    shell.state().skin = skin;
    REQUIRE(shell.open("trackSetting"));
    for (const int t : {1, 2})
    {
        const auto b = gui::layout::trackTile(t);
        // Near the lower edge of the pad, below both of the old Track Setting grids.
        r.touch(b.x + b.w / 2, b.bottom() - 2 * gui::touch::kToCanvas);
    }
    const auto& sc = r.bus.project().scenes[0];
    CHECK(sc.tracks[0].type == model::TrackType::Sample);
    CHECK(sc.tracks[1].type == model::TrackType::Midi);
    CHECK(sc.patterns[0].cells[0][8].trig == model::Trig::Off);
    CHECK(sc.patterns[0].cells[1][8].trig == model::Trig::Full);
}

TEST_CASE("surface in the app: ARRANGER knobs append and edit the focused song row", "[arranger]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("arranger"));
    gui::DrawList dl;
    r.gui.shell().frame(dl, r.now);

    r.ev(Kind::Turn, Control::Knob3, 1);
    const auto& rows = r.bus.project().arrangement.sections;
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].repeats == 2);

    r.touch(500, 267); // END OF ARRANGEMENT after the first row
    r.tap(Control::SelectorPush);
    REQUIRE(rows.size() == 2);
    r.touch(500, 267); // second row
    r.ev(Kind::Turn, Control::Knob1, 2);
    r.ev(Kind::Turn, Control::Knob2, 3);
    r.ev(Kind::Turn, Control::Knob4, 1);
    CHECK(rows[1].scene == 2);
    CHECK(rows[1].pattern == 3);
    CHECK(rows[1].bpm == 120.0);

    const auto rail = gui::layout::railItem(0);
    r.touch(rail.x + rail.w / 2, rail.y + rail.h / 2);
    CHECK(r.bus.project().settings.playArrangement);
}

TEST_CASE("surface in the app: SHIFT + selector starts or queues the focused arranger row", "[arranger]")
{
    enum class StartState { Stopped, Paused, PauseQueued, Playing };
    const auto state = GENERATE(StartState::Stopped, StartState::Paused, StartState::PauseQueued, StartState::Playing);
    CAPTURE(static_cast<int>(state));
    auto project = model::newProject();
    project->settings.tempo = 130.0;
    project->settings.playArrangement = true;
    project->scenes[0].patterns[0].length = 4;
    project->arrangement.sections = {{0, 0, 3, {}}, {0, 1, 1, {}}, {1, 2, 2, 125.0}};
    edit::CommandBus bus;
    bus.replaceProject(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    engine.sync().installProject(bus.project());
    app::GuiHost gui(bus, &engine, {});
    const auto run = [&](int blocks) {
        engine.engine().process({.frames = blocks * engine::kBlockFrames});
        engine.collect();
    };
    run(16);
    REQUIRE(gui.shell().open("arranger"));
    gui::DrawList dl;
    gui.shell().frame(dl, 1000.0);
    const auto send = [&](Kind kind, Control control, std::int16_t value = 0) {
        gui.control({.kind = kind, .control = control, .value = value, .source = hal::kSourcePanel}, 1010.0);
    };
    if (state != StartState::Stopped)
    {
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
        run(100);
        REQUIRE(engine.feed().arrangerRow == 0);
    }
    if (state == StartState::Paused || state == StartState::PauseQueued)
    {
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Pause));
        if (state == StartState::Paused)
        {
            run(1);
            REQUIRE_FALSE(engine.feed().playing);
        }
    }
    send(Kind::Turn, Control::Selector, 3); // END OF ARRANGEMENT, even when a previous screen remembered a row.
    send(Kind::Turn, Control::Selector, -1);
    send(Kind::Press, Control::Shift);
    send(Kind::Press, Control::SelectorPush);
    send(Kind::Release, Control::SelectorPush);
    send(Kind::Release, Control::Shift);
    if (state == StartState::Playing)
    {
        run(260); // One completed pass into the three-repeat row.
        REQUIRE(engine.feed().arrangerRow == 0);
        CHECK(engine.feed().arrangerRemaining == 2);
        run(620);
    }
    else
    {
        run(1);
        CHECK(engine.feed().patternStep == 0);
    }
    CHECK(engine.feed().playing);
    CHECK(engine.feed().arrangerRow == 2);
    CHECK(engine.feed().arrangerRemaining == 2);
    CHECK(engine.feed().scene == 1);
    CHECK(engine.feed().pattern == 2);
    CHECK(engine.feed().bpm == 125.0f);
}

TEST_CASE("surface in the app: TRACK pads sound and repeat independently while the strip is held", "[track-repeat]")
{
    const bool playing = GENERATE(false, true);
    const bool direct = GENERATE(false, true);
    const auto firstMode = GENERATE(model::TriggerMode::OneShot, model::TriggerMode::Toggle);
    CAPTURE(playing, direct, static_cast<int>(firstMode));
    constexpr int clipFrames = 256;
    std::array<std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>, 2> samples;
    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        samples[i].reset(dsp::allocateSampleBuffer(clipFrames, 1, 44100.0));
        REQUIRE(samples[i]);
        std::fill_n(dsp::writableChannel(samples[i].get(), 0), clipFrames, i == 0 ? 0.5f : -0.4f);
    }
    auto project = model::newProject();
    project->scenes[0].tracks[0].triggerMode = firstMode;
    project->scenes[0].tracks[1].output = model::OutputAssign::Out34;
    edit::CommandBus bus(std::move(project));
    app::EngineHost host(4, 0, 44100.0);
    app::GuiHost gui(bus, &host, {});
    host.sync().installProject(bus.project());
    REQUIRE(host.bridge().installSample(0, 0, samples[0].get()));
    REQUIRE(host.bridge().installSample(0, 1, samples[1].get()));
    gui.surface().router().setDirectPads(direct);

    double now = 1000.0;
    const auto event = [&](Control c, Kind kind, std::int16_t value) {
        if (direct && hal::isPad(c))
        {
            const auto pad = base::PadIndex::fromNumber(hal::indexOf(c));
            if (kind == Kind::Press)
                host.triggers().padHit(pad, value, 0);
            else if (kind == Kind::Release)
                host.triggers().padRelease(pad, 0);
        }
        gui.control({.kind = kind, .control = c, .value = value, .source = hal::kSourcePanel}, now += 10.0);
    };
    const auto tap = [&](Control c) {
        event(c, Kind::Press, 100);
        event(c, Kind::Release, 0);
    };
    constexpr int channels = 4;
    std::array<std::array<float, engine::kBlockFrames>, channels> audio {};
    std::array<float*, channels> out {audio[0].data(), audio[1].data(), audio[2].data(), audio[3].data()};
    struct Heard
    {
        unsigned audio = 0;
        unsigned repeats = 0;
    };
    const auto run = [&](int blocks) {
        Heard heard;
        for (int i = 0; i < blocks; ++i)
        {
            host.process({.inputs = {}, .outputs = out, .frames = engine::kBlockFrames});
            host.collect();
            for (int side : {0, 2})
                if (std::any_of(audio[static_cast<std::size_t>(side)].begin(), audio[static_cast<std::size_t>(side)].end(),
                                [](float v) { return std::abs(v) > 0.001f; }))
                    heard.audio |= 1u << (side / 2);
            for (const auto& e : host.engine().router().blockEvents())
                if (e.source == engine::notes::NoteSource::Repeat)
                    heard.repeats |= 1u << e.track;
        }
        return heard;
    };

    run(16);
    tap(Control::PadModeTrack);
    event(Control::Pad1, Kind::Press, 110);
    REQUIRE(run(16).audio == 1u);
    REQUIRE(host.engine().router().padState().mode == engine::notes::PadMode::Track);
    if (playing)
        tap(Control::Play);
    tap(Control::StripMode);
    event(Control::Strip, Kind::Touch, 127);
    CHECK(run(100).repeats == 1u);

    event(Control::Pad2, Kind::Press, 115);
    CHECK(gui.shell().state().selectedTrack == 2);
    const auto both = run(100);
    CHECK(both.repeats == 3u);
    CHECK(both.audio == 3u);
    event(Control::Pad1, Kind::Release, 0);
    run(16);
    const auto second = run(100);
    CHECK(second.repeats == 2u);
    CHECK((second.audio & 2u) != 0u);

    event(Control::Pad2, Kind::Release, 0);
    run(16);
    CHECK(run(100).repeats == 0u);
    event(Control::Pad2, Kind::Press, 115);
    CHECK(run(100).repeats == 2u);
    event(Control::Strip, Kind::Release, 0);
    run(16);
    CHECK(run(100).repeats == 0u);
    event(Control::Pad2, Kind::Release, 0);
    CHECK(gui.shell().current().id == "home");
}

TEST_CASE("surface in the app: MUTE / SOLO MEMORY is PATTERN by default and SCENE from UTILITY", "[mutes]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    const auto& sc = r.bus.project().scenes[0];
    CHECK(values.get("seq.muteMemory", 0) == 0); // PATTERN
    r.frame(); // the surface reads the settings
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    CHECK(sc.patterns[0].trackMutes[1]);
    CHECK_FALSE(sc.tracks[1].mute);
    CHECK(values.get("track.mute", 1) == 1); // read as it plays: the MIXER's chip shows it
    CHECK(r.gui.surface().router().performer().track(0, 1).muted); // the pad lamps
    gui::UiState shown;
    app::fillUiState(shown, r.bus.project(), nullptr, nullptr); // the screens' track states
    CHECK(shown.tracks[1].muted);
    values.set("track.mute", 1, 0); // the MIXER's chip: back on in this pattern
    CHECK_FALSE(sc.patterns[0].trackMutes[1]);
    values.set("track.solo", 4, 1);
    CHECK(sc.patterns[0].trackSolos[4]);
    CHECK_FALSE(sc.tracks[4].solo);
    values.set("track.solo", 4, 0);

    values.set("seq.muteMemory", 0, 1); // SCENE: the tracks' own mutes, as before the setting
    r.now += 2000;
    r.frame();
    r.tap(Control::Pad3);
    CHECK(sc.tracks[2].mute);
    CHECK_FALSE(sc.patterns[0].trackMutes[2]);
    values.set("track.mute", 3, 1);
    CHECK(sc.tracks[3].mute);
}

TEST_CASE("surface in the app: REC INTO OFF LANE is TURN ON by default and LEAVE OFF from UTILITY", "[motion]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    CHECK(values.get("motion.recOffLane", 0) == 0); // TURN ON
    r.frame();
    CHECK(r.gui.surface().recorder().offLaneTurnsOn());
    values.set("motion.recOffLane", 0, 1); // LEAVE OFF
    r.now += 2000;
    r.frame();
    CHECK_FALSE(r.gui.surface().recorder().offLaneTurnsOn());
    values.set("motion.recOffLane", 0, 0);
    r.now += 2000;
    r.frame();
    CHECK(r.gui.surface().recorder().offLaneTurnsOn());
}

TEST_CASE("surface in the app: BAR MODE is 8 BARS by default and 4 BARS from UTILITY", "[bar-mode]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    CHECK(values.get("seq.barMode", 0) == 1); // 8 BARS
    r.frame();
    auto& perf = r.gui.surface().performer();
    CHECK(perf.barMode() == model::BarMode::Eight);
    CHECK(r.gui.surface().recorder().maxPatternSteps() == base::kStepsPerPattern);
    REQUIRE(perf.setPatternLength(0, 0, base::kStepsPerPattern));

    values.set("seq.barMode", 0, 0); // 4 BARS
    r.now += 2000;
    r.frame();
    CHECK(perf.barMode() == model::BarMode::Four);
    CHECK(r.gui.surface().recorder().maxPatternSteps() == 64);
    CHECK(perf.patternLength(0, 0) == 64);
    r.shiftTap(Control::Bar2); // no SHIFT page in 4 BARS: bar 2
    CHECK(r.gui.shell().state().bars.shown() == 1);
    CHECK_FALSE(r.gui.shell().state().bars.following());

    values.set("seq.barMode", 0, 1);
    r.now += 2000;
    r.frame();
    CHECK(perf.barMode() == model::BarMode::Eight);
    CHECK(perf.patternLength(0, 0) == base::kStepsPerPattern);
    r.shiftTap(Control::Bar2); // bar 6
    CHECK(r.gui.shell().state().bars.shown() == 5);
}

TEST_CASE("surface in the app: the mute latch's MUTE + TRACK gesture shows MUTE LATCH in the status row")
{
    Rig r;
    using View = gui::UiState::PadMuteView;
    r.ev(Kind::Press, Control::PadModeMute);
    r.ev(Kind::Press, Control::PadModeTrack);
    r.frame();
    CHECK(r.gui.shell().state().padMuteView == View::Latch);
    r.tap(Control::Pad6);
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.ev(Kind::Release, Control::PadModeMute, 0);
    r.frame();
    // No engine: at once, in the playing pattern (the frame read UTILITY's MUTE / SOLO MEMORY, PATTERN by default).
    CHECK(r.bus.project().scenes[0].patterns[0].trackMutes[5]);
    CHECK_FALSE(r.bus.project().scenes[0].tracks[5].mute);
    CHECK(r.gui.shell().state().padMuteView == View::None);
}


TEST_CASE("surface in the app: the selected HALF and PARAM trigger types enter on press")
{
    Rig r;
    auto& shell = r.gui.shell();
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];
    REQUIRE(shell.command({"seq.triggerType", 1}));
    r.ev(Kind::Press, Control::Step1);
    CHECK(steps[0].trig == model::Trig::Half);
    r.ev(Kind::Release, Control::Step1, 0);
    REQUIRE(shell.command({"seq.triggerType", 2}));
    r.ev(Kind::Press, Control::Step2);
    CHECK(steps[1].trig == model::Trig::Param);
    r.ev(Kind::Release, Control::Step2, 0);
    CHECK(steps[1].trig == model::Trig::Param);
}

TEST_CASE("surface in the app: saving blocks step edits and undo while transport still responds")
{
    Rig r;
    auto& shell = r.gui.shell();
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];
    r.tap(Control::Step1);
    REQUIRE(steps[0].trig == model::Trig::Full);
    gui::ProgressRequest saving;
    saving.title = "SAVING";
    auto* progress = shell.showProgress(std::move(saving));
    REQUIRE(progress != nullptr);
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "home");
    r.tap(Control::Step2);
    r.tap(Control::ExtUndo);
    CHECK(steps[0].trig == model::Trig::Full);
    CHECK(steps[1].trig == model::Trig::Off);
    r.tap(Control::Play);
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Playing);
    r.tap(Control::Stop);
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Stopped);
    progress->done();
    r.tap(Control::ExtUndo);
    CHECK(steps[0].trig == model::Trig::Off);
}

TEST_CASE("surface in the app: the feed's chain next pattern blinks its key until it plays", "[chain]")
{
    Rig r;
    r.frame();
    r.tap(Control::Pattern);
    r.ev(Kind::Press, Control::Step2);
    r.tap(Control::Step5); // chain 2…5
    r.ev(Kind::Release, Control::Step2, 0);
    auto& perf = r.gui.surface().performer();
    REQUIRE(perf.hasChain());
    engine::UiFeed f {};
    f.blocks = 1000;
    f.pattern = 1;
    f.chainActive = true;
    f.chainNext = 3;
    r.gui.surface().frame(r.now, &f);
    CHECK(perf.chainNextIs(0, 3));
    f.blocks += 1000;
    f.pattern = 3;
    f.chainNext = -1;
    r.gui.surface().frame(r.now += 10, &f);
    CHECK_FALSE(perf.chainNextIs(0, 3));
    CHECK(perf.hasChain());
}

TEST_CASE("surface: SHIFT on SEQUENCE edits CONDITION separately from chance and retrigger count", "[condition]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("track.sequence"));
    auto& values = r.gui.shell().values();
    const auto& track = r.bus.project().scenes[0].tracks[0];
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob2, 1);
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(track.seq.condition == 1);
    CHECK(track.seq.retriggerCount == 1);
    r.tap(Control::Step2);
    r.tap(Control::Step3);
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob2, 3);
    r.ev(Kind::Release, Control::Shift, 0);
    float v = 0;
    for (int i : {2, 3})
    {
        REQUIRE(values.lockOf("seq.condition", 0, i, v));
        CHECK(v == 4); // 2:2
    }
    r.ev(Kind::Press, Control::Step6);
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob2, -1);
    r.ev(Kind::Turn, Control::Knob3, -40);
    r.ev(Kind::Release, Control::Shift, 0);
    r.ev(Kind::Release, Control::Step6, 0);
    REQUIRE(values.lockOf("seq.condition", 0, 6, v));
    CHECK(v == 0); // ALWAYS overrides the track
    REQUIRE(values.lockOf("seq.probability", 0, 6, v));
    CHECK(v == 60);
    CHECK(track.seq.condition == 1);
    CHECK(track.seq.probability == 100);
    CHECK(track.seq.retriggerCount == 1);
}

TEST_CASE("surface: AMP routes to filter cutoff and SHIFT edits a separate envelope", "[envmod]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::MultiModeFilter;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.ampEnvelope"));
    const auto& track = r.bus.project().scenes[0].tracks[0];
    const auto amp = track.ampEnv;
    const auto* list = shell.viewAs<gui::screens::LfoTargetsView>("lfo.envelopeTargets");
    REQUIRE(list != nullptr);
    const auto cutoff = std::find_if(list->targets.begin(), list->targets.end(),
                                     [](const auto& row) { return row.name.ends_with("CUT OFF"); });
    REQUIRE(cutoff != list->targets.end());
    r.ev(Kind::Turn, Control::Knob6, static_cast<int>(cutoff - list->targets.begin()));
    CHECK(track.lfo.envelopeDestination == "fx1.p1");
    CHECK(track.lfo.destination.empty());
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob1, 14);
    r.ev(Kind::Turn, Control::Knob2, 25);
    r.ev(Kind::Turn, Control::Knob5, -10);
    r.ev(Kind::Turn, Control::Knob6, -42);
    CHECK(shell.strip().model().tab == "MOD ENVELOPE");
    CHECK(track.lfo.envelopeAttack == 14);
    CHECK(track.lfo.envelopeHold == 25);
    CHECK(track.lfo.envelopeDecay == 54);
    CHECK(track.lfo.envelopeDepth == -42);
    CHECK(track.ampEnv == amp);
    const auto rail = gui::layout::railItem(0);
    r.touch(rail.x + rail.w / 2, rail.y + rail.h / 2);
    CHECK(shell.popupOpen());
    r.tap(Control::Back);
    r.ev(Kind::Release, Control::Shift, 0);
    r.ev(Kind::Turn, Control::Knob6, -100);
    CHECK(track.lfo.envelopeDestination.empty());
    CHECK(track.lfo.envelopeDepth == -42);
    CHECK(r.bus.undo());
    CHECK(track.lfo.envelopeDestination == "fx1.p1");
}
