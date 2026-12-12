// surface::InputRouter with PadModes, StepKeys, KeyChords and the encoder acceleration, over a real engine and a fake
// shell: what each control does in each mode, what reaches the shell, and the chords of plan §12.3 / A p.89.
// Covers PAD-001/004/006/007, SCN-011/020/021/027, SEQ-040, UI-104, A p.23, p.89.
#include "surface/InputRouter.h"

#include "base/rt/RealtimeContract.h"
#include "domain/PadTriggers.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/BarMode.h"
#include "model/Project.h"
#include "params/Params.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
using domain::PadMode;
using surface::Destination;

namespace
{
struct FakeShell final : surface::ShellPort
{
    std::vector<hal::ControlEvent> forwarded;
    std::vector<Destination> opened;
    int backs = 0, ejects = 0, bootmenuExits = 0, selected = 0;
    std::uint32_t capture = 0;
    long long steps = 0;
    Destination showingNow = Destination::SetSlice;
    bool showingAny = false;
    std::vector<int> hits, slices;

    void forward(const hal::ControlEvent& e, double) override { forwarded.push_back(e); }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    void trackHit(int t, double) override { hits.push_back(t); }
    void slicePadHit(int pad) override { slices.push_back(pad); }
    bool showing(Destination d) const override { return showingAny && showingNow == d; }
    void open(Destination d) override
    {
        opened.push_back(d);
        showingAny = true;
        showingNow = d;
    }
    void back() override
    {
        ++backs;
        showingAny = false;
    }
    std::uint32_t captures() const override { return capture; }
    long long knobSteps(int) const override { return steps; }
    void safeEject() override { ++ejects; }
    void exitToBootmenu() override { ++bootmenuExits; }
    bool forwardedControl(Control c) const
    {
        for (const auto& e : forwarded)
            if (e.control == c)
                return true;
        return false;
    }
};

void runBlocks(engine::Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

struct Rig
{
    std::unique_ptr<engine::Engine> engine = [] {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    domain::Performer perf {bus, &bridge};
    FakeShell shell;
    surface::InputRouter router {perf, shell};
    double now = 1000.0;

    void ev(Kind k, Control c, int value = 100, std::uint8_t source = hal::kSourceKeyboard)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = source;
        router.handle(e, now);
    }
    void press(Control c, int v = 100) { ev(Kind::Press, c, v); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void tap(Control c, int v = 100)
    {
        press(c, v);
        release(c);
    }
    // The On notes the engine applied in one block.
    std::vector<int> playedTracks()
    {
        runBlocks(*engine, 1);
        std::vector<int> out;
        for (const auto& n : engine->router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
                out.push_back(n.track);
        return out;
    }
    const model::Track& track(int t) const { return bus.project().scenes[0].tracks[static_cast<std::size_t>(t)]; }
    // UTILITY › PADS › TRACK MODE: SILENT (true) or STANDARD (false, the default).
    void silent(bool on = true)
    {
        auto o = router.options();
        o.silentTrack = on;
        router.setOptions(o);
    }
};
} // namespace

TEST_CASE("surface: holding strip MODE opens the editor and preserves the current gesture", "[ribbon]")
{
    Rig r;
    r.tap(Control::StripMode);
    r.tap(Control::StripMode);
    r.tap(Control::StripHold);
    r.ev(Kind::Touch, Control::Strip, 83);
    r.ev(Kind::Release, Control::Strip, 83);
    r.press(Control::StripMode);
    r.router.frame(r.now += 499);
    CHECK(r.shell.opened.empty());
    r.router.frame(r.now += 1);
    CHECK(r.shell.opened == std::vector<Destination>{Destination::TouchStrip});
    r.router.frame(r.now += 500);
    r.release(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.shell.opened.size() == 1);
    CHECK(r.engine->ribbon().effectivePosition() == 83);
    CHECK(r.perf.stripHold());
    CHECK(r.engine->ribbon().hold());
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::User1);
}

TEST_CASE("surface: strip MODE tap and hold work between frames and leave SHIFT + HOLD for GENERATE", "[ribbon]")
{
    Rig r;
    r.press(Control::StripMode);
    r.now += 499;
    r.release(Control::StripMode);
    CHECK(r.perf.stripMode() == 1);
    r.press(Control::StripMode);
    r.now += 501;
    r.release(Control::StripMode);
    CHECK(r.perf.stripMode() == 1);
    CHECK(r.shell.showing(Destination::TouchStrip));
    r.press(Control::Shift);
    r.tap(Control::StripHold);
    r.release(Control::Shift);
    CHECK(r.shell.showing(Destination::Generate));
    CHECK_FALSE(r.perf.stripHold());
}

TEST_CASE("surface: SHIFT + strip MODE selects SCRATCH and plain MODE returns to PITCH", "[scratch]")
{
    Rig r;
    r.press(Control::Shift);
    r.tap(Control::StripMode);
    r.release(Control::Shift);
    runBlocks(*r.engine, 1);
    using engine::mod::RibbonMode;
    CHECK(r.engine->ribbon().mode() == RibbonMode::Scratch);
    r.ev(Kind::Touch, Control::Strip, 112);
    surface::LampFrame lamps;
    r.router.lamps(lamps, {}, r.now);
    CHECK(lamps[Control::StripModePitch].mode == surface::LampMode::BlinkFast);
    CHECK(lamps[Control::StripLed8].mode == surface::LampMode::On);
    CHECK(lamps[Control::StripLed1].mode == surface::LampMode::Off);
    surface::LampFeed engineLamps;
    engineLamps.scratchStripLeds = 0; // another strip owner cancelled the audio engine's scratch
    r.router.lamps(lamps, engineLamps, r.now);
    CHECK(lamps[Control::StripLed8].mode == surface::LampMode::Off);
    r.tap(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().mode() == RibbonMode::Pitch);
    r.tap(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().mode() == RibbonMode::Repeat);
}

TEST_CASE("surface: SLICE pads show each slice's colour and turn unused pads off", "[slice][colour]")
{
    Rig r;
    r.tap(Control::PadModeSlice);
    surface::LampFeed feed;
    feed.sliceColours[0] = 7;
    feed.sliceColours[1] = 2;
    surface::LampFrame lamps;
    r.router.lamps(lamps, feed, r.now);
    CHECK(lamps[Control::Pad1].rgb == surface::ledColour(7));
    CHECK(lamps[Control::Pad2].rgb == surface::ledColour(2));
    CHECK(lamps[Control::Pad3].mode == surface::LampMode::Off);
    r.tap(Control::Pad2);
    CHECK(r.shell.slices == std::vector<int> {1});
}

TEST_CASE("key chords: the first matching row in its context")
{
    using surface::ChordAction;
    using surface::ChordContext;
    const auto find = [](Control c, std::uint8_t held, PadMode m = PadMode::Play, std::uint32_t cap = 0) {
        ChordContext ctx;
        ctx.held = held;
        ctx.mode = m;
        ctx.captures = cap;
        const auto* ch = surface::findChord(c, ctx);
        return ch != nullptr ? static_cast<int>(ch->action) : -1;
    };
    CHECK(find(Control::Scene, surface::kHeldShift) == int(ChordAction::SceneManager));
    CHECK(find(Control::StripHold, surface::kHeldShift) == int(ChordAction::Generate));
    CHECK(find(Control::StripHold, surface::kHeldNone) == -1);
    CHECK(find(Control::Scene, surface::kHeldNone) == -1);
    CHECK(find(Control::PadModeScale, surface::kHeldShift) == -1); // SHIFT + an unlit SCALE: the mode key
    CHECK(find(Control::PadModeScale, surface::kHeldShift, PadMode::Scale) == int(ChordAction::SetScale));
    CHECK(find(Control::PadModeSlice, surface::kHeldShift, PadMode::Slice) == int(ChordAction::SetSlice));
    CHECK(find(Control::PadModeTrack, surface::kHeldShift) == int(ChordAction::LiveSampling));
    CHECK(find(Control::Rec, surface::kHeldShift) == int(ChordAction::UndoRecordingPass));
    CHECK(find(Control::Rec, surface::kHeldShift, PadMode::Play, surface::kCaptureRec) == -1);
    CHECK(find(Control::Pad3, surface::kHeldShift) == int(ChordAction::PauseTrack));
    CHECK(find(Control::Pad3, surface::kHeldShift, PadMode::Mute) == int(ChordAction::MuteOthers));
    CHECK(find(Control::Pad3, surface::kHeldMute) == int(ChordAction::Solo));
    CHECK(find(Control::Pad3, surface::kHeldMute | surface::kHeldShift) == int(ChordAction::MuteOthers));
    CHECK(find(Control::Pad3, surface::kHeldPattern) == int(ChordAction::ClearTriggers));
    CHECK(find(Control::Pad3, surface::kHeldTrack) == int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack, PadMode::Mute) == int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack, PadMode::Play, surface::kCapturePads) ==
          int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack | surface::kHeldShift) == int(ChordAction::SelectTrack));
    CHECK(find(Control::Pad3, surface::kHeldTrack | surface::kHeldPattern) == int(ChordAction::ClearTriggers));
    CHECK(find(Control::Pad3, surface::kHeldTrack | surface::kHeldMute) == int(ChordAction::Solo));
    CHECK(find(Control::Step3, surface::kHeldTrack) == -1); // TRACK modifies the pads only
    CHECK(find(Control::Pad3, surface::kHeldNone) == -1);
    CHECK(find(Control::Pattern, surface::kHeldShift) == int(ChordAction::PatternLength));
    CHECK(find(Control::Home, surface::kHeldShift) == int(ChordAction::Shell));
    CHECK(find(Control::UsbStop, surface::kHeldShift) == int(ChordAction::ExitToBootmenu));
    CHECK(find(Control::UsbStop, surface::kHeldNone) == int(ChordAction::SafeEject));
    for (const auto& ch : surface::kChords)
        CHECK_FALSE(ch.source.empty()); // every row names its source
}

TEST_CASE("PLAY mode: a pad plays and selects its track; releases always reach the engine")
{
    Rig r;
    r.press(Control::Pad5, 90);
    CHECK(r.shell.selected == 4);
    CHECK(r.playedTracks() == std::vector<int> {4});
    CHECK(r.shell.hits == std::vector<int> {4});
    r.release(Control::Pad5);
    CHECK(r.bridge.dropped() == 0);
    CHECK(r.shell.forwarded.empty()); // the pads are the surface's
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 4);
}

TEST_CASE("TRACK mode plays and selects; MUTE toggles mutes; the lit key turns its mode off (UI-104)")
{
    Rig r;
    r.tap(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.press(Control::Pad3);
    CHECK(r.shell.selected == 2);
    CHECK(r.playedTracks() == std::vector<int> {2});
    r.release(Control::Pad3);
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Mute);
    r.tap(Control::Pad7);
    CHECK(r.track(6).mute);
    r.tap(Control::Pad7);
    CHECK_FALSE(r.track(6).mute);
    r.press(Control::Shift);
    r.tap(Control::Pad2); // SHIFT + pad in MUTE mode: the others
    r.release(Control::Shift);
    CHECK_FALSE(r.track(1).mute);
    CHECK(r.track(0).mute);
    CHECK(r.track(15).mute);
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Play);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().mode == engine::notes::PadMode::Play);
}

TEST_CASE("MUTE held: the pads toggle solos and the release restores the mode the press found")
{
    Rig r;
    r.tap(Control::PadModeTrack);
    r.press(Control::PadModeMute);
    CHECK(r.router.pads().muteHeld());
    r.tap(Control::Pad4);
    CHECK(r.track(3).solo);
    CHECK(r.playedTracks().empty());
    r.release(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Track);
    // MUTE pressed and released alone: a mode key press
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Mute);
}

TEST_CASE("SLICE is refused on a MIDI track and ends when one becomes selected (manual p.49)")
{
    Rig r;
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {2}), 2.0));
    r.shell.selected = 2;
    r.tap(Control::PadModeSlice);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.shell.selected = 0;
    r.tap(Control::PadModeSlice);
    CHECK(r.router.pads().mode() == PadMode::Slice);
    // The bridge drains live notes before messages: the pad state reaches the engine a block before the pad (the
    // frame tick posts the selection made on the screen long before a hit in practice).
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    r.press(Control::Pad9); // SLICE: the pad plays the selected track, the selection stays
    CHECK(r.shell.selected == 0);
    CHECK(r.playedTracks() == std::vector<int> {0});
    r.release(Control::Pad9);
    r.shell.selected = 2; // selected on the screen
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("PAD MODE SELECT RESPONSE OVER 1sec: a mode key must be held (PAD-007)")
{
    Rig r;
    surface::SurfaceOptions o;
    o.modeHoldMs = 1000;
    r.router.setOptions(o);
    r.press(Control::PadModeTrack);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.release(Control::PadModeTrack); // too short: nothing
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.release(Control::PadModeTrack);
}

namespace
{
// Every pad event the engine applied in one block (notes, chokes, pressure): none = the pads were silent.
int padEvents(Rig& r)
{
    runBlocks(*r.engine, 1);
    int n = 0;
    for (const auto& e : r.engine->router().blockEvents())
        n += e.source == engine::notes::NoteSource::Pad ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("TRACK + pad selects that track silently and keeps the pad mode, in every mode", "[track-select]")
{
    const auto start = GENERATE(PadMode::Play, PadMode::Track, PadMode::Mute, PadMode::Slice, PadMode::Scale);
    Rig r;
    r.silent();
    const Control key[] = {Control::Count, Control::PadModeTrack, Control::PadModeMute, Control::PadModeSlice,
                           Control::PadModeScale};
    if (start != PadMode::Play)
        r.tap(key[static_cast<int>(start)]);
    REQUIRE(r.router.pads().mode() == start);
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);

    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().trackHeld());
    CHECK(r.router.pads().mode() == start); // nothing switches on the press
    r.press(Control::Pad6, 120);
    CHECK(r.shell.selected == 5);
    CHECK(padEvents(r) == 0); // no note (PLAY, TRACK, SCALE; MUTE and SLICE by the checks below)
    CHECK(r.shell.hits.empty()); // no HOME flash
    CHECK(r.shell.slices.empty());
    r.release(Control::Pad6);
    r.tap(Control::Pad11);
    CHECK(r.shell.selected == 10);
    r.release(Control::PadModeTrack);
    CHECK_FALSE(r.router.pads().trackHeld());
    CHECK(r.router.pads().mode() == start); // the release after a pad is not the mode key
    CHECK(padEvents(r) == 0);
    for (int t = 0; t < 16; ++t)
        CHECK_FALSE(r.track(t).mute); // MUTE mode: TRACK + pad does not toggle a mute
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 10);
    CHECK(static_cast<int>(r.engine->router().padState().mode) == static_cast<int>(start));

    // Let go: the pads are the mode's again.
    r.press(Control::Pad3);
    if (start == PadMode::Play || start == PadMode::Track)
        CHECK(r.shell.selected == 2);
    r.release(Control::Pad3);
}

TEST_CASE("TRACK alone is still the mode key, on its release; another mode key in the hold decides", "[track-select]")
{
    Rig r;
    r.silent();
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.tap(Control::PadModeTrack); // the lit key turns its mode off (UI-104)
    CHECK(r.router.pads().mode() == PadMode::Play);

    r.press(Control::PadModeTrack);
    r.tap(Control::PadModeScale);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale); // SCALE was the last key pressed: TRACK's release is no tap

    r.press(Control::Shift); // SHIFT + TRACK opens LIVE SAMPLING; its release is no tap either
    r.press(Control::PadModeTrack);
    r.release(Control::Shift);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.opened == std::vector<Destination> {Destination::LiveSampling});
    CHECK(r.router.pads().mode() == PadMode::Scale);
    CHECK_FALSE(r.router.pads().trackHeld());

    r.press(Control::PadModeTrack); // a chord in the hold (SHIFT + lit SCALE: SET SCALE): TRACK's release is no tap
    r.press(Control::Shift);
    r.tap(Control::PadModeScale);
    r.release(Control::Shift);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.opened.back() == Destination::SetScale);
    CHECK(r.router.pads().mode() == PadMode::Scale);

    r.press(Control::PadModeTrack); // any other key in the hold
    r.tap(Control::Play);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale);
}

TEST_CASE("TRACK + pad: SHIFT, PATTERN and MUTE held with it; SLICE still ends on a MIDI track (manual p.49)",
          "[track-select]")
{
    Rig r;
    r.silent();
    r.press(Control::PadModeTrack);
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    r.tap(Control::Pad4); // not SHIFT + pad's pause: TRACK makes the pads select
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    r.release(Control::Shift);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);

    r.perf.toggleStep(0, 0, 6, 0);
    REQUIRE(r.perf.stepTrig(0, 0, 6, 0) == 1);
    r.press(Control::Pattern);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad7); // PATTERN + pad clears, and TRACK stays a modifier
    r.release(Control::PadModeTrack);
    r.release(Control::Pattern);
    CHECK(r.perf.stepTrig(0, 0, 6, 0) == 0);
    CHECK(r.router.pads().mode() == PadMode::Play);
    CHECK(r.shell.selected == 3);

    r.press(Control::PadModeTrack);
    r.press(Control::PadModeMute);
    r.tap(Control::Pad5); // MUTE held: the pad solos (the MUTE row comes first)
    r.release(Control::PadModeMute);
    r.release(Control::PadModeTrack);
    CHECK(r.track(4).solo);
    CHECK(r.shell.selected == 3);
    CHECK(r.router.pads().mode() == PadMode::Play); // the solo gesture puts back the mode; TRACK's release is no tap

    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {8}), 2.0));
    r.tap(Control::PadModeSlice);
    REQUIRE(r.router.pads().mode() == PadMode::Slice);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad2); // an audio track: SLICE stays
    CHECK(r.router.pads().mode() == PadMode::Slice);
    r.tap(Control::Pad9); // the MIDI track: SLICE cannot be used there
    CHECK(r.shell.selected == 8);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("TRACK + pad under OVER 1sec: a pad cancels the pending switch, and undoes one already made",
          "[track-select]")
{
    Rig r;
    r.silent();
    surface::SurfaceOptions o = r.router.options(); // TRACK MODE SILENT kept
    o.modeHoldMs = 1000;
    r.router.setOptions(o);
    r.press(Control::PadModeScale);
    r.now += 1000;
    r.router.frame(r.now);
    REQUIRE(r.router.pads().mode() == PadMode::Scale);
    r.release(Control::PadModeScale);

    r.press(Control::PadModeTrack);
    r.now += 500;
    r.router.frame(r.now);
    r.tap(Control::Pad3);
    CHECK(r.shell.selected == 2);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Scale); // the pad cancelled the switch
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale);

    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Track); // held long enough: the mode key
    r.tap(Control::Pad5);
    CHECK(r.shell.selected == 4);
    CHECK(r.router.pads().mode() == PadMode::Scale); // a pad after it: back to the mode the press found
    CHECK(padEvents(r) == 0);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Scale);

    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track); // no pad: the switch stays

    r.tap(Control::PadModeTrack); // too short under OVER 1sec: TRACK stays on
    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    REQUIRE(r.router.pads().mode() == PadMode::Play); // the held TRACK turned its lit mode off
    r.press(Control::PadModeSlice);
    r.now += 1000;
    r.router.frame(r.now);
    r.release(Control::PadModeSlice);
    REQUIRE(r.router.pads().mode() == PadMode::Slice);
    r.tap(Control::Pad6); // SLICE switched after TRACK did: the pad does not undo it
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Slice);
}

TEST_CASE("TRACK + pad on a screen that takes the pads selects without the screen's pad; SCENE MANAGER follows",
          "[track-select]")
{
    Rig r;
    r.silent();
    r.shell.capture = surface::kCapturePads; // SAMPLING/EDIT: its pad would record
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad12);
    CHECK(r.shell.selected == 11);
    r.press(Control::Pattern); // PATTERN + pad and MUTE + pad leave a pad-taking screen its pad: TRACK still selects
    r.tap(Control::Pad13);
    r.release(Control::Pattern);
    CHECK(r.shell.selected == 12);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off); // the pad was the PATTERN hold's too: no mode change
    r.press(Control::PadModeMute);
    r.tap(Control::Pad14);
    r.release(Control::PadModeMute);
    CHECK(r.shell.selected == 13);
    CHECK_FALSE(r.track(13).solo);
    CHECK(r.router.pads().mode() == PadMode::Play); // the same for MUTE: its release is not the mode key
    for (const auto& e : r.shell.forwarded)
        CHECK(e.kind != Kind::Press); // the screen gets the releases only (it ends nothing of its own)
    CHECK(r.shell.forwarded.size() == 3);
    r.release(Control::PadModeTrack);

    r.shell.forwarded.clear();
    r.shell.capture = surface::kSharePads; // SCENE MANAGER's track tab sees the pads too
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad2);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.selected == 1);
    REQUIRE(r.shell.forwarded.size() == 2);
    CHECK(r.shell.forwarded[0].control == Control::Pad2);
    CHECK(r.shell.forwarded[0].kind == Kind::Press);
    CHECK(r.shell.forwarded[1].kind == Kind::Release);
    CHECK(padEvents(r) == 0);
}

TEST_CASE("direct pads: TRACK held silences the fast path's pads; its release lets them sound", "[track-select]")
{
    Rig r;
    r.silent();
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    r.press(Control::PadModeTrack);
    CHECK(r.perf.padsSilent());
    runBlocks(*r.engine, 1); // the silence reaches the engine before the next pad
    pad(4, true);
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    pad(4, false);
    r.release(Control::PadModeTrack);
    CHECK_FALSE(r.perf.padsSilent());
    CHECK(r.router.pads().mode() == PadMode::Play);
    runBlocks(*r.engine, 1);
    pad(4, true);
    CHECK(r.playedTracks() == std::vector<int> {3});
    pad(4, false);
}

namespace
{
bool choked(Rig& r, int track)
{
    runBlocks(*r.engine, 1);
    for (const auto& e : r.engine->router().blockEvents())
        if (e.source == engine::notes::NoteSource::Pad && e.kind == engine::notes::NoteKind::Choke && e.track == track)
            return true;
    return false;
}
} // namespace

TEST_CASE("TRACK MODE STANDARD (the default): TRACK switches on its press and TRACK + pad plays", "[track-select]")
{
    Rig r;
    CHECK_FALSE(r.router.options().silentTrack);
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track); // the stock mode key: on its press (IMMEDIATELY)
    CHECK_FALSE(r.router.pads().trackHeld());
    r.press(Control::Pad6);
    CHECK(r.shell.selected == 5);
    CHECK(r.playedTracks() == std::vector<int> {5}); // no TRACK + pad: the pad plays as in TRACK mode
    r.release(Control::Pad6);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track);

    r.tap(Control::PadModeScale);
    r.tap(Control::PadModeScale); // the lit key off: to PLAY, not back to TRACK
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("TRACK MODE SILENT: TRACK mode's pads only select; SHIFT + pad still pauses; MUTE held still solos",
          "[track-select]")
{
    Rig r;
    r.silent();
    r.tap(Control::PadModeTrack);
    REQUIRE(r.router.pads().mode() == PadMode::Track);
    CHECK(r.router.pads().padsSelectOnly());
    runBlocks(*r.engine, 1);
    r.press(Control::Pad4);
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    CHECK(r.shell.hits.empty()); // no HOME flash
    r.release(Control::Pad4);
    CHECK(padEvents(r) == 0);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 3);

    r.press(Control::Shift);
    runBlocks(*r.engine, 1); // SHIFT reaches the engine before the pad
    r.press(Control::Pad7);
    CHECK(choked(r, 6)); // SHIFT + pad: the engine pauses that track (A p.89)
    CHECK(r.shell.selected == 3);
    r.release(Control::Pad7);
    r.release(Control::Shift);
    runBlocks(*r.engine, 1); // SHIFT's release reaches the engine before the next pad

    r.press(Control::PadModeMute);
    r.tap(Control::Pad5);
    r.release(Control::PadModeMute);
    CHECK(r.track(4).solo);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.press(Control::PadModeMute);
    r.tap(Control::Pad5); // the solo off again
    r.release(Control::PadModeMute);
    REQUIRE_FALSE(r.track(4).solo);

    r.tap(Control::PadModeTrack); // TRACK off: PLAY plays again
    REQUIRE(r.router.pads().mode() == PadMode::Play);
    r.press(Control::Pad2);
    CHECK(r.playedTracks() == std::vector<int> {1});
    r.release(Control::Pad2);

    r.silent(false); // back to STANDARD: TRACK mode plays
    r.tap(Control::PadModeTrack);
    REQUIRE(r.router.pads().mode() == PadMode::Track);
    CHECK_FALSE(r.router.pads().padsSelectOnly());
    r.press(Control::Pad3);
    CHECK(r.playedTracks() == std::vector<int> {2});
    r.release(Control::Pad3);
}

TEST_CASE("TRACK MODE SILENT: MUTE, SLICE or SCALE turned off returns to the TRACK or PLAY it came from",
          "[track-select]")
{
    Rig r;
    r.silent();
    const auto mode = [&r] { return r.router.pads().mode(); };
    r.tap(Control::PadModeTrack);
    r.tap(Control::PadModeScale);
    CHECK(mode() == PadMode::Scale);
    r.tap(Control::PadModeSlice); // one temporary mode to another keeps the base
    CHECK(mode() == PadMode::Slice);
    r.tap(Control::PadModeSlice);
    CHECK(mode() == PadMode::Track);
    r.tap(Control::PadModeMute);
    CHECK(mode() == PadMode::Mute);
    r.tap(Control::PadModeMute);
    CHECK(mode() == PadMode::Track);

    r.tap(Control::PadModeTrack); // TRACK off: PLAY becomes the base
    CHECK(mode() == PadMode::Play);
    r.tap(Control::PadModeScale);
    r.tap(Control::PadModeScale);
    CHECK(mode() == PadMode::Play);

    // SLICE ended by a MIDI track (manual p.49) returns to the base too.
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {8}), 2.0));
    r.tap(Control::PadModeTrack);
    r.tap(Control::PadModeSlice);
    REQUIRE(mode() == PadMode::Slice);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad9);
    r.release(Control::PadModeTrack);
    CHECK(r.shell.selected == 8);
    CHECK(mode() == PadMode::Track);

    // OVER 1sec: a pad in the TRACK hold puts back the mode and the base the press found.
    r.tap(Control::PadModeTrack);
    REQUIRE(mode() == PadMode::Play);
    auto o = r.router.options();
    o.modeHoldMs = 1000;
    r.router.setOptions(o);
    r.press(Control::PadModeTrack);
    r.now += 1100;
    r.router.frame(r.now);
    REQUIRE(mode() == PadMode::Track);
    r.tap(Control::Pad2);
    r.release(Control::PadModeTrack);
    CHECK(mode() == PadMode::Play);
    r.press(Control::PadModeScale);
    r.now += 1100;
    r.router.frame(r.now);
    r.release(Control::PadModeScale);
    r.press(Control::PadModeScale);
    r.now += 1100;
    r.router.frame(r.now);
    r.release(Control::PadModeScale);
    CHECK(mode() == PadMode::Play); // the base is PLAY again, not the TRACK the undone switch made
}

TEST_CASE("TRACK MODE SILENT: the fast path's pads are silent in TRACK mode but for SHIFT + pad", "[track-select]")
{
    Rig r;
    r.silent();
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    CHECK_FALSE(r.perf.padsSilent());
    r.tap(Control::PadModeTrack);
    CHECK(r.perf.padsSilent());
    runBlocks(*r.engine, 1); // the silence reaches the engine before the next pad
    pad(4, true);
    CHECK(r.shell.selected == 3);
    CHECK(padEvents(r) == 0);
    pad(4, false);
    CHECK(padEvents(r) == 0);

    r.press(Control::Shift);
    CHECK_FALSE(r.perf.padsSilent());
    runBlocks(*r.engine, 1);
    pad(6, true);
    CHECK(choked(r, 5));
    pad(6, false);
    r.release(Control::Shift);
    CHECK(r.perf.padsSilent());

    r.silent(false); // STANDARD while TRACK mode is on: the pads sound at once
    CHECK_FALSE(r.perf.padsSilent());
    runBlocks(*r.engine, 1);
    pad(2, true);
    CHECK(r.playedTracks() == std::vector<int> {1});
    pad(2, false);
}

TEST_CASE("TRACK MODE back to STANDARD during a TRACK hold ends the hold", "[track-select]")
{
    Rig r;
    r.silent();
    r.press(Control::PadModeTrack);
    REQUIRE(r.router.pads().trackHeld());
    r.silent(false);
    CHECK_FALSE(r.router.pads().trackHeld());
    r.press(Control::Pad6);
    CHECK(r.playedTracks() == std::vector<int> {5}); // no TRACK + pad left
    r.release(Control::Pad6);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("transport keys drive the performer; a screen that takes REC gets it")
{
    Rig r;
    r.tap(Control::Play);
    CHECK(r.perf.transport() == domain::TransportState::Playing);
    r.tap(Control::Stop);
    CHECK(r.perf.transport() == domain::TransportState::Stopped);
    r.tap(Control::Rec);
    CHECK(r.perf.recArmed());
    r.shell.capture = surface::kCaptureRec;
    r.tap(Control::Rec);
    CHECK(r.perf.recArmed());
    CHECK(r.shell.forwardedControl(Control::Rec));
    CHECK_FALSE(r.shell.forwardedControl(Control::Play));
}

TEST_CASE("SHIFT chords open screens; SHIFT + SCENE again closes SCENE MANAGER")
{
    Rig r;
    r.press(Control::Shift);
    CHECK(r.shell.forwardedControl(Control::Shift)); // the shell's FINE
    r.tap(Control::Scene);
    REQUIRE(r.shell.opened.size() == 1);
    CHECK(r.shell.opened[0] == Destination::SceneManager);
    r.tap(Control::Scene);
    CHECK(r.shell.backs == 1);
    r.tap(Control::PadModeTrack);
    CHECK(r.shell.opened.back() == Destination::LiveSampling);
    CHECK(r.router.pads().mode() == PadMode::Play); // the chord is not a mode key press
    r.tap(Control::Home);
    CHECK(r.shell.forwardedControl(Control::Home)); // SHIFT + HOME: the shell's UTILITY
    r.release(Control::Shift);
    r.tap(Control::PadModeScale);
    r.press(Control::Shift);
    r.tap(Control::PadModeScale); // SHIFT + lit SCALE
    CHECK(r.shell.opened.back() == Destination::SetScale);
    CHECK(r.router.pads().mode() == PadMode::Scale);
    r.release(Control::Shift);
    CHECK_FALSE(r.engine->router().padState().shift);
}

TEST_CASE("SHIFT + pad pauses that track: the note goes to the engine with SHIFT held, nothing is selected")
{
    Rig r;
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().shift);
    r.press(Control::Pad6);
    CHECK(r.shell.selected == 0);
    r.release(Control::Pad6);
    r.release(Control::Shift);
}

TEST_CASE("PATTERN mode selects patterns; PATTERN + pad clears a track and keeps the mode (A p.23)")
{
    Rig r;
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Pattern);
    r.tap(Control::Step4);
    runBlocks(*r.engine, 2);
    const auto f = r.engine->uiFeed();
    r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
    CHECK(r.perf.currentPattern() == 3);
    CHECK(r.shell.forwarded.empty()); // the step keys were PATTERN mode's
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);

    r.perf.toggleStep(0, 3, 5, 0);
    REQUIRE(r.perf.stepTrig(0, 3, 5, 0) == 1);
    r.press(Control::Pattern);
    r.tap(Control::Pad6);
    r.release(Control::Pattern);
    CHECK(r.perf.stepTrig(0, 3, 5, 0) == 0);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off); // a clear gesture, not a mode change
    CHECK(r.playedTracks().empty());
}

TEST_CASE("PATTERN mode CHAIN: hold a pattern key, press another; the patterns between play in turn and loop",
          "[chain]")
{
    Rig r;
    std::vector<int> heard; // the patterns in the order they started to play
    auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k)
        {
            runBlocks(*r.engine, 1);
            const auto f = r.engine->uiFeed(); // followed as SurfaceHost does
            r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
            r.perf.observeQueued(f.pendingScene, f.pendingPattern);
            r.perf.observeChain(f.chainActive, f.chainNext);
            if (f.playing && (heard.empty() || heard.back() != f.pattern))
                heard.push_back(f.pattern);
        }
    };
    auto runUntil = [&](std::size_t passes) {
        for (int k = 0; k < 40000 && heard.size() < passes; ++k)
            run(1);
    };
    auto chainKeys = [&](Control held, Control pressed) {
        r.press(held);
        r.press(pressed);
        r.release(pressed);
        r.release(held);
    };
    auto shiftKey = [&](Control key) {
        r.press(Control::Shift);
        r.tap(key);
        r.release(Control::Shift);
    };
    r.tap(Control::Pattern);

    SECTION("stopped: the chain selects its first pattern at once and the keys show it; PLAY plays it in turn")
    {
        chainKeys(Control::Step6, Control::Step3); // 3…6, the higher key held first
        REQUIRE(r.perf.hasChain());
        for (int q = 0; q < 16; ++q)
            CHECK(r.perf.chained(0, q) == (q >= 2 && q <= 5));
        run(40);
        CHECK(r.perf.currentPattern() == 2);
        CHECK(r.engine->chain().active());
        CHECK(r.perf.hasChain()); // the engine reports it: kept
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step3].mode == surface::LampMode::On);
        for (const auto c : {Control::Step4, Control::Step5, Control::Step6})
        {
            CHECK(f[c].mode == surface::LampMode::Dim);
            CHECK(f[c].rgb == surface::lampcolour::white);
        }
        CHECK(f[Control::Step2].mode == surface::LampMode::Off);
        CHECK(f[Control::Step7].mode == surface::LampMode::Off);
        r.perf.play();
        runUntil(6);
        CHECK(heard == std::vector<int> {2, 3, 4, 5, 2, 3});
    }
    SECTION("playing: the chain's first pattern replaces the first key's; a single key ends the chain")
    {
        r.perf.play();
        run(100);
        REQUIRE(heard == std::vector<int> {0});
        chainKeys(Control::Step6, Control::Step3); // the press of 6 queued it; the chain queues 3 instead
        CHECK(r.perf.pendingPattern() == 2);
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step3].mode == surface::LampMode::BlinkSlow); // pending
        CHECK(f[Control::Step6].mode == surface::LampMode::Dim);
        runUntil(5);
        CHECK(heard == std::vector<int> {0, 2, 3, 4, 5});
        r.tap(Control::Step9);
        CHECK_FALSE(r.perf.hasChain());
        runUntil(6);
        REQUIRE(heard.size() == 6);
        CHECK(heard.back() == 8);
        CHECK_FALSE(r.engine->chain().active());
        run(3000); // more than a pass: 9 stays
        CHECK(heard.size() == 6);
    }
    SECTION("a switch from elsewhere (SCENE MANAGER, MIDI) ends the chain; the keys stop showing it")
    {
        chainKeys(Control::Step2, Control::Step4); // 2…4
        r.perf.play();
        runUntil(2);
        REQUIRE(heard == std::vector<int> {1, 2});
        engine::bridge::SwitchMsg other;
        other.pattern = 11;
        REQUIRE(r.bridge.post(other));
        runUntil(3);
        CHECK(heard.back() == 11);
        run(40);
        CHECK_FALSE(r.engine->chain().active());
        CHECK_FALSE(r.perf.hasChain());
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step3].mode == surface::LampMode::Off);
    }
    SECTION("playing, SHIFT + a key of the chain: that pattern next, and the chain goes on from it")
    {
        chainKeys(Control::Step2, Control::Step5); // 2…5
        r.perf.play();
        runUntil(1);
        REQUIRE(heard == std::vector<int> {1});
        shiftKey(Control::Step4);
        CHECK(r.perf.hasChain());
        surface::LampFrame f;
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step4].mode == surface::LampMode::BlinkSlow); // next
        run(60); // the engine's feed says so too
        REQUIRE(heard == std::vector<int> {1});
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step4].mode == surface::LampMode::BlinkSlow);
        runUntil(5);
        CHECK(heard == std::vector<int> {1, 3, 4, 1, 2});
        CHECK(r.engine->chain().active());
        r.router.lamps(f, {}, r.now);
        CHECK(f[Control::Step4].mode == surface::LampMode::Dim); // played: one of the chain again
    }
    SECTION("playing, SHIFT + a key outside the chain: it plays once, then the chain resumes")
    {
        chainKeys(Control::Step2, Control::Step5); // 2…5
        r.perf.play();
        runUntil(1);
        shiftKey(Control::Step10);
        runUntil(6);
        CHECK(heard == std::vector<int> {1, 9, 2, 3, 4, 1});
        CHECK(r.perf.hasChain());
    }
    SECTION("stopped, SHIFT + a key: selected at once, the chain kept; one outside plays once from PLAY")
    {
        chainKeys(Control::Step3, Control::Step6); // 3…6
        run(40);
        shiftKey(Control::Step5);
        run(40);
        CHECK(r.perf.currentPattern() == 4);
        CHECK(r.perf.hasChain());
        shiftKey(Control::Step12);
        run(40);
        CHECK(r.perf.currentPattern() == 11);
        CHECK(r.engine->chain().active());
        r.perf.play();
        runUntil(4);
        CHECK(heard == std::vector<int> {11, 5, 2, 3}); // then the entry after 4, where the chain was
    }
}

TEST_CASE("SCENE mode: a scene key shows its patterns, a pattern key commits (SCN-027)")
{
    Rig r;
    r.tap(Control::Scene);
    CHECK(r.router.steps().mode() == surface::KeyMode::Scene);
    r.tap(Control::Step3);
    CHECK(r.router.steps().mode() == surface::KeyMode::ScenePatterns);
    CHECK(r.router.steps().shownScene() == 2);
    r.tap(Control::Step2);
    CHECK(r.perf.pendingScene() == 2);
    CHECK(r.perf.pendingPattern() == 1);
    r.tap(Control::Scene);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
}

TEST_CASE("SHIFT + PATTERN: pattern-length mode on the step and BAR keys (SCN-011)")
{
    Rig r;
    r.press(Control::Shift);
    r.tap(Control::Pattern);
    r.release(Control::Shift);
    CHECK(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Bar2);
    CHECK(r.perf.patternLength(0, 0) == 32);
    r.tap(Control::Step4); // the last bar of 2: 16 + 4
    CHECK(r.perf.patternLength(0, 0) == 20);
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
}

TEST_CASE("LENGTH fills new bars with the active pattern on every track")
{
    const int targetBars = GENERATE(4, 5, 6, 7, 8);
    const int sourceBars = targetBars == 4 ? 1 : 4;
    const int sourceLength = sourceBars * base::kStepsPerBar;
    const int targetLength = targetBars * base::kStepsPerBar;
    CAPTURE(sourceBars, targetBars);

    Rig r;
    auto project = model::newProject();
    auto& pat = project->scenes[0].patterns[0];
    pat.length = sourceLength;
    for (int bar = 0; bar < sourceBars; ++bar)
    {
        const int step = bar * base::kStepsPerBar + bar + 1;
        pat.cells[bar][step] = {bar == 0 ? model::Trig::Full : model::Trig::Half, 93, -3, 2};
        pat.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(bar),
                     model::LockSlot::Volume, 70.0 + bar, model::LockChange::Hold});
    }
    pat.setLock({static_cast<std::uint8_t>(sourceLength), 0, model::LockSlot::Volume, 18.0});
    pat.cells[0][127].trig = model::Trig::Full;
    pat.setLock({127, 0, model::LockSlot::Volume, 13.0});
    const auto before = pat;
    r.bus.replaceProject(std::move(project));

    r.press(Control::Shift);
    r.tap(Control::Pattern);
    REQUIRE(r.router.steps().mode() == surface::KeyMode::Length);
    if (targetBars == 4)
        r.release(Control::Shift);
    constexpr Control buttons[] = {Control::Bar1, Control::Bar2, Control::Bar3, Control::Bar4};
    r.tap(buttons[(targetBars - 1) % 4]);

    const auto& filled = r.bus.project().scenes[0].patterns[0];
    REQUIRE(filled.length == targetLength);
    for (std::size_t track = 0; track < before.cells.size(); ++track)
        for (int step = 0; step < targetLength; ++step)
            CHECK(filled.cells[track][step] == before.cells[track][step % sourceLength]);
    CHECK(filled.lock(sourceLength, 0, model::LockSlot::Volume) == nullptr);
    for (int bar = sourceBars; bar < targetBars; ++bar)
    {
        const int from = bar % sourceBars;
        const auto* lock = filled.lock(bar * base::kStepsPerBar + from + 1, from, model::LockSlot::Volume);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == 70.0 + from);
        CHECK(lock->change == model::LockChange::Hold);
    }
    if (targetLength < base::kStepsPerPattern)
    {
        CHECK(filled.cells[0][127] == before.cells[0][127]);
        const auto* lock = filled.lock(127, 0, model::LockSlot::Volume);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == 13.0);
    }
    else
        CHECK(filled.lock(127, 0, model::LockSlot::Volume) == nullptr);
    REQUIRE(r.bus.undo());
    CHECK(r.bus.project().scenes[0].patterns[0] == before);
}

TEST_CASE("BAR and SHIFT + BAR set length, pin a page, and return to Follow")
{
    Rig r;
    r.press(Control::Shift);
    r.tap(Control::Bar1); // bar 5 is outside the initial length
    CHECK(r.shell.barSelection().following());
    CHECK(r.router.steps().shownBar() == 1);

    r.tap(Control::Pattern);
    r.tap(Control::Bar2);
    CHECK(r.perf.patternLength(0, 0) == 96);
    r.tap(Control::Bar4);
    CHECK(r.perf.patternLength(0, 0) == 128);
    r.release(Control::Shift);
    r.tap(Control::Step15);
    CHECK(r.perf.patternLength(0, 0) == 127);
    r.tap(Control::Back);

    r.router.setPlayStep(63);
    CHECK(r.router.steps().shownBar() == 4);
    r.router.setPlayStep(64);
    CHECK(r.router.steps().shownBar() == 5);
    r.press(Control::Shift);
    r.tap(Control::Bar4);
    r.release(Control::Shift);
    CHECK(r.router.steps().shownBar() == 8);
    r.router.setPlayStep(0);
    CHECK(r.router.steps().shownBar() == 8);
    r.tap(Control::Step15);
    CHECK(r.perf.stepTrig(0, 0, 0, 126) == 1);
    CHECK(r.perf.stepTrig(0, 0, 0, 14) == 0);
    r.tap(Control::Step16);
    CHECK(r.perf.stepTrig(0, 0, 0, 127) == 0);

    r.press(Control::Shift);
    r.tap(Control::Bar4);
    r.release(Control::Shift);
    CHECK(r.shell.barSelection().following());
    CHECK(r.router.steps().shownBar() == 1);
    r.tap(Control::Bar2);
    r.router.setPlayStep(100);
    CHECK(r.router.steps().shownBar() == 2);
    r.tap(Control::Bar2);
    CHECK(r.router.steps().shownBar() == 7);
}

TEST_CASE("BAR MODE 4 BARS: BAR keys reach bars 1-4, LENGTH stops at 64 and the page stays where it was put",
          "[bar-mode]")
{
    Rig r;
    REQUIRE(r.perf.setPatternLength(0, 0, 128)); // made in 8 BARS
    r.perf.setBarMode(model::BarMode::Four);
    CHECK(r.perf.patternLength(0, 0) == 64); // plays the first four bars
    CHECK(r.bus.project().scenes[0].patterns[0].length == 128);

    r.press(Control::Shift);
    r.tap(Control::Bar2); // no SHIFT page: bar 2, not bar 6
    r.release(Control::Shift);
    CHECK(r.router.steps().shownBar() == 2);
    CHECK_FALSE(r.shell.barSelection().following());
    r.router.setPlayStep(40); // bar 3 plays: the page does not follow
    CHECK(r.router.steps().shownBar() == 2);
    r.tap(Control::Bar2); // the same bar again stays on it
    CHECK(r.router.steps().shownBar() == 2);
    r.tap(Control::Step16);
    CHECK(r.perf.stepTrig(0, 0, 0, 31) == 1);

    r.press(Control::Shift);
    r.tap(Control::Pattern); // LENGTH
    REQUIRE(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Bar4); // four bars are already played: the stored eight stay
    CHECK(r.bus.project().scenes[0].patterns[0].length == 128);
    r.release(Control::Shift);
    r.tap(Control::Step16); // bar 4, step 16 at most
    CHECK(r.perf.patternLength(0, 0) == 64);
    CHECK_FALSE(r.perf.setPatternLength(0, 0, 96));
    r.tap(Control::Bar2);
    CHECK(r.bus.project().scenes[0].patterns[0].length == 32);
    r.tap(Control::Back);

    r.perf.setBarMode(model::BarMode::Eight); // back to 8 BARS: SHIFT + BAR reaches bars 5-8 again
    REQUIRE(r.perf.setPatternLength(0, 0, 128));
    r.press(Control::Shift);
    r.tap(Control::Bar2);
    r.release(Control::Shift);
    CHECK(r.router.steps().shownBar() == 6);
}

TEST_CASE("step entry: press sets a trigger; hold + turn keeps the trigger; a screen may take the keys")
{
    Rig r;
    r.shell.selected = 2;
    r.tap(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.shell.forwardedControl(Control::Step5)); // the shell sees it too (UID-166)
    r.press(Control::Step6);
    r.ev(Kind::Turn, Control::Knob1, 1);
    r.release(Control::Step6);
    CHECK(r.perf.stepTrig(0, 0, 2, 5) == 1);
    r.shell.capture = surface::kCaptureSteps;
    r.tap(Control::Step7);
    CHECK(r.perf.stepTrig(0, 0, 2, 6) == 0);
    r.shell.capture = 0;
    r.tap(Control::Step16); // beyond the shown bar's length: nothing
    r.tap(Control::Bar2);   // the pattern has one bar: the shown bar stays 1
    CHECK(r.router.steps().shownBar() == 1);
}

TEST_CASE("encoders: the panel's fast turns accelerate, capped by the column; other sources never")
{
    Rig r;
    r.shell.steps = 1000;
    int total = 0;
    for (int i = 0; i < 40; ++i)
    {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = Control::Knob2;
        e.value = 1;
        e.source = hal::kSourcePanel;
        e.timeNs = static_cast<std::int64_t>(i) * 10'000'000; // 10 ms per detent
        r.router.handle(e, r.now);
        total += r.shell.forwarded.back().value;
    }
    CHECK(total > 40);
    r.shell.forwarded.clear();
    for (int i = 0; i < 40; ++i)
        r.ev(Kind::Turn, Control::Knob2, 1, hal::kSourceKeyboard);
    for (const auto& e : r.shell.forwarded)
        CHECK(e.value == 1);
    r.shell.steps = 0; // an enum column
    r.shell.forwarded.clear();
    for (int i = 0; i < 40; ++i)
    {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = Control::Knob3;
        e.value = 1;
        e.source = hal::kSourcePanel;
        e.timeNs = static_cast<std::int64_t>(i) * 10'000'000;
        r.router.handle(e, r.now);
    }
    for (const auto& e : r.shell.forwarded)
        CHECK(e.value == 1);
}

TEST_CASE("USB STOP held 2 s asks for the safe eject once; the other keys go to the shell")
{
    Rig r;
    r.press(Control::UsbStop);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.shell.ejects == 0);
    r.now += 1000;
    r.router.frame(r.now);
    r.router.frame(r.now + 500);
    CHECK(r.shell.ejects == 1);
    r.release(Control::UsbStop);
    r.tap(Control::Back);
    r.tap(Control::SelectorPush);
    CHECK(r.shell.forwardedControl(Control::Back));
    CHECK(r.shell.forwardedControl(Control::SelectorPush));
}

TEST_CASE("ext keys: undo / redo, TAP, NUDGE")
{
    Rig r;
    r.perf.toggleMute(0, 0);
    r.tap(Control::ExtUndo);
    CHECK_FALSE(r.track(0).mute);
    r.tap(Control::ExtRedo);
    CHECK(r.track(0).mute);
    r.tap(Control::ExtTap);
    r.now += 600;
    r.tap(Control::ExtTap);
    CHECK(r.bus.project().settings.tempo == Catch::Approx(100.0));
    r.press(Control::ExtNudgeUp);
    CHECK(r.perf.nudging() == 1);
    r.release(Control::ExtNudgeUp);
    CHECK(r.perf.nudging() == 0);
}

TEST_CASE("pads released after screen capture still stop ribbon repeats", "[ribbon]")
{
    Rig r;
    r.tap(Control::PadModeTrack);
    r.tap(Control::StripMode); // from PITCH to REPEAT
    r.tap(Control::StripHold);
    r.ev(Kind::Touch, Control::Strip, 112);
    r.ev(Kind::Release, Control::Strip, 112);
    r.press(Control::Pad1);
    r.press(Control::Pad2);
    CHECK(r.playedTracks() == std::vector<int> {0, 1});
    REQUIRE(r.engine->ribbon().heldTracks() == 0x3);
    r.shell.capture = surface::kCapturePads;
    r.release(Control::Pad1);
    r.release(Control::Pad2);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.forwardedControl(Control::Pad1));
    CHECK(r.shell.forwardedControl(Control::Pad2));
    CHECK(r.engine->ribbon().heldTracks() == 0);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->ribbon().repeating());
}

TEST_CASE("direct pads: the fast path sounds the pad, the surface only selects; PATTERN held or a capturing screen "
          "silence the engine's pads")
{
    Rig r;
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    r.tap(Control::PadModeTrack);
    // A panel pad: the reader thread's hit first, then the event through the UI loop.
    const auto pad = [&](int n, bool down) {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    pad(5, true);
    CHECK(r.playedTracks() == std::vector<int> {4}); // once: the surface posted nothing of its own
    CHECK(r.shell.selected == 4);
    CHECK(r.shell.hits == std::vector<int> {4}); // the HOME flash still comes from the surface
    pad(5, false);
    CHECK(r.playedTracks().empty());

    r.press(Control::Pattern);
    runBlocks(*r.engine, 1); // the silence reaches the engine before the next pad
    CHECK(r.perf.padsSilent());
    CHECK(r.perf.padMode() == PadMode::Track);
    pad(2, true);
    CHECK(r.playedTracks().empty());
    pad(2, false);
    r.release(Control::Pattern);
    CHECK_FALSE(r.perf.padsSilent());

    r.shell.capture = surface::kCapturePads;
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    pad(3, true);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.forwardedControl(Control::Pad3)); // the screen's
    pad(3, false);
    r.shell.capture = 0;
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);

    // A MIDI controller's pad never takes the fast path: the surface posts its note.
    r.ev(Kind::Press, Control::Pad7, 100, hal::kSourceMidi);
    CHECK(r.playedTracks() == std::vector<int> {6});
    r.ev(Kind::Release, Control::Pad7, 0, hal::kSourceMidi);

    r.router.setDirectPads(false);
    r.press(Control::Pad8);
    CHECK(r.playedTracks() == std::vector<int> {7});
    r.release(Control::Pad8);
}

TEST_CASE("touch strip: MODE cycles and cancels HOLD, the strip reaches the engine's ribbon, HOLD keeps the LEDs "
          "(RIB-001/005/006)")
{
    Rig r;
    const auto strip = [&](Kind k, int position) { r.ev(k, Control::Strip, position, hal::kSourceKeyboard); };
    strip(Kind::Touch, 100);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().contact());
    CHECK(r.engine->ribbon().position() == 100);
    CHECK(r.perf.stripLeds() == r.engine->ribbon().ledMask()); // the lamps and the engine agree
    CHECK(r.perf.stripLeds() == 0x7F);                          // PITCH: up to the touched segment
    strip(Kind::Value, 20);
    strip(Kind::Release, 0);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->ribbon().contact());
    CHECK(r.perf.stripPosition() == -1); // no HOLD: springs back, LEDs off
    CHECK(r.perf.stripLeds() == 0);

    r.tap(Control::StripHold);
    strip(Kind::Touch, 40);
    strip(Kind::Release, 0);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().hold());
    CHECK(r.perf.stripPosition() == 40); // HOLD keeps the value
    CHECK(r.perf.stripLeds() == r.engine->ribbon().ledMask());

    r.tap(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.perf.stripMode() == 1);
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::Repeat);
    CHECK_FALSE(r.perf.stripHold()); // MODE cancels HOLD
    CHECK_FALSE(r.engine->ribbon().hold());
    for (int k = 0; k < 3; ++k)
        r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 0); // USER2 → PITCH

    surface::LampFrame f {};
    strip(Kind::Touch, 127);
    r.router.lamps(f, surface::LampFeed {}, r.now);
    CHECK(f[Control::StripModePitch].mode == surface::LampMode::On);
    CHECK(f[Control::StripModeRepeat].mode == surface::LampMode::Off);
    CHECK(f[Control::StripLed8].mode == surface::LampMode::On);
    strip(Kind::Release, 0);
    CHECK(r.shell.forwarded.empty()); // the strip is the surface's

    r.ev(Kind::Value, Control::MainVolume, 700);
    r.ev(Kind::Value, Control::MainVolume, 2000); // clamped
    CHECK(r.bridge.dropped() == 0);
    CHECK_FALSE(r.shell.forwardedControl(Control::MainVolume));
}

TEST_CASE("analog filter: ACTIVE and the pots go to the app's handler, not the shell; the lamps follow the feed")
{
    Rig r;
    std::vector<hal::ControlEvent> seen;
    r.router.analogFilter = [&seen](const hal::ControlEvent& e) { seen.push_back(e); };
    r.tap(Control::AfsActive);
    r.ev(Kind::Value, Control::AfsDrive, 512);
    r.ev(Kind::Value, Control::AfsHpCutoff, 40);
    REQUIRE(seen.size() == 4); // ACTIVE press + release, DRIVE, HP CUTOFF
    CHECK(seen[0].control == Control::AfsActive);
    CHECK(seen[0].kind == Kind::Press);
    CHECK(seen[2].control == Control::AfsDrive);
    CHECK(seen[2].value == 512);
    CHECK_FALSE(r.shell.forwardedControl(Control::AfsActive));
    CHECK_FALSE(r.shell.forwardedControl(Control::AfsDrive));

    surface::LampFrame f {};
    r.router.lamps(f, surface::LampFeed {}, r.now);
    CHECK(f[Control::AfsActive].mode == surface::LampMode::Off);
    CHECK(f[Control::AfsOver].mode == surface::LampMode::Off);
    surface::LampFeed feed;
    feed.afsActive = true;
    feed.afsOver = true;
    r.router.lamps(f, feed, r.now);
    CHECK(f[Control::AfsActive].mode == surface::LampMode::On);
    CHECK(f[Control::AfsOver].mode == surface::LampMode::On);
}

TEST_CASE("SHIFT + USB STOP held 1.5 s calls exitToBootmenu once without safeEject; early release cancels")
{
    Rig r;
    // Releasing USB STOP before 1500 ms cancels without triggering exitToBootmenu or safeEject.
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::Shift);

    // Releasing SHIFT before 1500 ms also cancels without triggering exitToBootmenu or safeEject.
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::Shift);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);

    // Holding SHIFT + USB STOP for >= 1500 ms calls exitToBootmenu() exactly once and never safeEject().
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    r.now += 100;
    r.router.frame(r.now);
    r.router.frame(r.now + 500);
    CHECK(r.shell.bootmenuExits == 1);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);
    r.release(Control::Shift);
}

TEST_CASE("mute latch: MUTE + TRACK picks pads without sound or solo; stopped, the release mutes at once", "[latch]")
{
    Rig r;
    r.press(Control::PadModeMute);
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().latching());
    CHECK(r.engine->router().padState().mode == engine::notes::PadMode::Play); // posted at the next drain
    r.tap(Control::Pad3);
    r.tap(Control::Pad5);
    r.tap(Control::Pad5); // a tap again drops the pad
    CHECK(r.router.pads().latchPicked() == (1u << 2));
    CHECK(r.playedTracks().empty());
    CHECK_FALSE(r.track(2).solo); // not the MUTE + pad solo chord
    CHECK_FALSE(r.track(2).mute);
    // Lamps: MUTE and TRACK blink fast, the picked pad blinks fast.
    surface::LampFrame f;
    r.router.lamps(f, {}, r.now);
    CHECK(f[Control::PadModeMute].mode == surface::LampMode::BlinkFast);
    CHECK(f[Control::PadModeTrack].mode == surface::LampMode::BlinkFast);
    CHECK(f[Control::Pad3].mode == surface::LampMode::BlinkFast);
    r.release(Control::PadModeTrack);
    CHECK(r.router.pads().latching()); // MUTE still held
    r.release(Control::PadModeMute);
    CHECK_FALSE(r.router.pads().latching());
    CHECK(r.track(2).mute); // stopped: at once
    CHECK(r.router.pads().mode() == PadMode::Play); // the gesture is no mode change
}

TEST_CASE("mute latch: MUTE released first ends the gesture with TRACK; playing, the picked tracks are armed",
          "[latch]")
{
    Rig r;
    r.perf.play();
    runBlocks(*r.engine, 20);
    r.press(Control::PadModeMute);
    r.press(Control::PadModeTrack);
    r.tap(Control::Pad8);
    r.release(Control::PadModeMute);
    CHECK(r.router.pads().latching());
    r.tap(Control::Pad9); // still picking while TRACK is held
    r.release(Control::PadModeTrack);
    CHECK_FALSE(r.router.pads().latching());
    CHECK(r.perf.armedToMute() == ((1u << 7) | (1u << 8)));
    CHECK_FALSE(r.track(7).mute); // waits for the pass end
    surface::LampFrame f;
    r.router.lamps(f, {}, r.now);
    CHECK(f[Control::Pad8].mode == surface::LampMode::BlinkSlow);
    CHECK(f[Control::Pad1].mode != surface::LampMode::BlinkSlow);
    // A new gesture starts from the armed set: tapping pad 8 drops it.
    r.press(Control::PadModeMute);
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().latchPicked() == ((1u << 7) | (1u << 8)));
    r.tap(Control::Pad8);
    r.release(Control::PadModeTrack);
    r.release(Control::PadModeMute);
    CHECK(r.perf.armedToMute() == (1u << 8));
}

TEST_CASE("SHIFT + PATTERN twice: TRACK LENGTH sets the selected track's loop; BACK leaves", "[polymeter]")
{
    Rig r;
    r.shell.selected = 3;
    r.press(Control::Shift);
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Pattern);
    r.release(Control::Shift);
    CHECK(r.router.steps().mode() == surface::KeyMode::TrackLength);
    r.tap(Control::Step12); // a loop of steps 1–12
    CHECK(r.perf.trackLoop(0, 0, 3) == std::pair {0, 12});
    CHECK(r.perf.patternLength(0, 0) == 16); // the pattern keeps its length
    r.press(Control::Step5); // held + pressed: steps 5–8
    r.tap(Control::Step8);
    r.release(Control::Step5);
    CHECK(r.perf.trackLoop(0, 0, 3) == std::pair {4, 4});
    CHECK(r.perf.trackLoop(0, 0, 2) == std::pair {0, 16}); // other tracks untouched
    r.tap(Control::Step16); // the whole pattern again: stored as "no loop of its own"
    CHECK(r.bus.project().scenes[0].patterns[0].loops.length[3] == 0);
    const auto forwarded = r.shell.forwarded.size();
    r.tap(Control::Back);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
    CHECK(r.shell.backs == 0);
    CHECK(r.shell.forwarded.size() == forwarded + 1); // the release only: the press left the mode
    r.tap(Control::Back);
    CHECK(r.shell.forwardedControl(Control::Back));
}
