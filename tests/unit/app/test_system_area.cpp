// app/views/SystemArea: the views "utility" and "utility.touchStrip" and their commands. TOUCH STRIP SETTING's
// SELECT PARAMETER lists the catalogue's strip targets and assigns / deletes places in the project (undoable); MIDI
// channel mapping reset; the library locations preference (ADD LOCATION, REMOVE); AUDIO INTERFACE without an external
// audio host refuses. Without platform, MIDI or audio hosts the view shows its empty state. The strip's live marker,
// KEYBOARD MAP from the platform's bindings.
#include "app/Document.h"
#include "app/GuiHost.h"
#include "app/SettingsValues.h"
#include "app/StripLive.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "domain/LibraryFiles.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/UtilityView.h"
#include "hal/Input.h"
#include "model/Project.h"
#include "params/MidiFxTarget.h"
#include "params/Params.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <filesystem>
#include <fstream>

namespace
{
using gui::screens::touchstrip::TouchStripView;
using gui::screens::utility::UtilityView;

struct Fixture
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext context;
    app::UiRouter router;
    Fixture()
    {
        settings.attachProject(&bus);
        context.bus = &bus;
        context.settings = &settings;
        app::registerSystemArea(router, context);
    }
    const TouchStripView& strip() const
    {
        return *static_cast<const TouchStripView*>(router.view(gui::screens::touchstrip::kTouchStripView));
    }
    const UtilityView& utility() const
    {
        return *static_cast<const UtilityView*>(router.view(gui::screens::utility::kUtilityView));
    }
};
} // namespace

TEST_CASE("SystemArea: TOUCH STRIP SETTING assigns and deletes the USER places")
{
    Fixture f;
    const auto& v0 = f.strip();
    REQUIRE_FALSE(v0.targets.empty());
    for (const auto& t : v0.targets)
        CHECK(params::find(t.key)->has(params::kStripTarget));
    // Grouped: a group never comes back after another one started.
    for (std::size_t i = 1; i < v0.targets.size(); ++i)
        if (v0.targets[i].group != v0.targets[i - 1].group)
            for (std::size_t j = 0; j < i; ++j)
                CHECK(v0.targets[j].group != v0.targets[i].group);

    CHECK(f.router.command({"ribbon.selectPlace", 1, 3}));
    CHECK(f.strip().selectedSet == 1);
    CHECK(f.strip().selectedPlace == 3);

    const int pick = 0;
    const auto key = std::string(v0.targets[pick].key);
    CHECK(f.router.command({"ribbon.assignItem", 1, 0, pick}));
    CHECK(f.bus.project().ribbon.user[1][0].target == key);
    const auto& place = f.strip().user[1][0];
    CHECK(place.target == key);
    CHECK(place.path.find(std::string(v0.targets[pick].label)) != std::string::npos);
    CHECK_FALSE(f.router.command({"ribbon.assignItem", 1, 1, static_cast<int>(v0.targets.size())})); // no such target

    CHECK(f.router.command({"ribbon.deleteItem", 1, 0}));
    CHECK(f.strip().user[1][0].target.empty());
    f.bus.undo();
    CHECK(f.strip().user[1][0].target == key);

    // The live marker follows the strip's events.
    CHECK_FALSE(f.strip().contact);
    app::StripLive live;
    f.context.strip = &live;
    live.observe({hal::ControlEvent::Kind::Touch, hal::Control::Strip, 90});
    CHECK(f.strip().contact);
    CHECK(f.strip().position == 90);
    live.observe({hal::ControlEvent::Kind::Value, hal::Control::Strip, 200});
    CHECK(f.strip().position == 127);
    live.observe({hal::ControlEvent::Kind::Press, hal::Control::Play});
    live.observe({hal::ControlEvent::Kind::Release, hal::Control::Strip, 127});
    CHECK_FALSE(f.strip().contact);
}

TEST_CASE("SystemArea: TOUCH STRIP SETTING names the selected track's controls in the picker and assignments")
{
    edit::CommandBus bus;
    auto project = model::newProject();
    auto& tracks = project->scenes[1].tracks;
    tracks[1].insertFx[0].type = model::EffectType::MultiModeFilter;
    tracks[1].insertFx[5].type = model::EffectType::InsertDelay;
    tracks[1].insertFx[5].sync = true;
    tracks[2].insertFx[0].type = model::EffectType::InsertDelay;
    tracks[3].type = model::TrackType::Midi;
    tracks[3].midi.guideLabels.push_back({2, model::MidiControlMode::Cc7, 7, "Synth level"});
    project->ribbon.user[0][0].target = "fx1.p1";
    project->ribbon.user[1][0].target = "midi.cc1.p3";
    project->ribbon.aftertouch[0].target = "fx6.p1";
    bus.replaceProject(std::move(project));
    app::GuiHost app(bus, nullptr, "");
    auto& shell = app.shell();
    shell.state().reduceMotion = true;
    shell.state().scene = 2;
    shell.state().selectedTrack = 2;
    double now = 1000;
    const auto hasText = [&](std::string_view text) {
        gui::DrawList draw;
        shell.frame(draw, ++now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == text;
        });
    };

    const auto push = [&] {
        shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, now += 50);
        shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush}, now += 50);
    };
    REQUIRE(shell.open("utility.touchStrip.user1"));
    CHECK(hasText("FX1 › CUT OFF"));
    push();
    REQUIRE(shell.topPopup() == nullptr); // inline picker
    CHECK(hasText("CUT OFF"));
    CHECK(hasText("GAIN"));
    CHECK_FALSE(hasText("FX PARAM"));
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, ++now);
    push();
    CHECK(bus.project().ribbon.user[0][0].target == "fx1.p2");
    CHECK(hasText("FX1 › GAIN"));

    shell.state().selectedTrack = 3;
    CHECK(hasText("FX1 › FEEDBACK"));
    shell.state().selectedTrack = 1;
    CHECK(hasText("FX1 › KNOB 2"));
    shell.state().selectedTrack = 2;
    REQUIRE(shell.open("utility.aftertouch"));
    CHECK(hasText("FX6 › DIV"));
    shell.state().selectedTrack = 4;
    REQUIRE(shell.open("utility.touchStrip.user2"));
    CHECK(hasText("MIDI CC1 › CC 7 · Synth level"));
    push();
    CHECK(hasText("CC 7 · Synth level"));
    CHECK(hasText("CC 1 · Modulation"));
}

TEST_CASE("SystemArea: MIDI channel mapping reset, library locations, the empty state")
{
    Fixture f;
    namespace sys = domain::system;
    const sys::MidiTarget in3 {false, sys::MidiField::Channel, 3};
    REQUIRE(sys::setMidiValue(f.bus, in3, 9));
    CHECK(f.router.command({"midi.resetChannels", 0}));
    CHECK(sys::midiValue(f.bus.project(), in3) != 9);

    const auto& u = f.utility();
    CHECK_FALSE(u.version.empty());
    CHECK(u.audioDevice.empty());     // no external audio host
    CHECK(u.interfaceState.empty());  // AUDIO DEVICE's interface rows hidden
    CHECK(u.midiPorts.empty());
    CHECK_FALSE(f.router.command({"audio.selectInterface", 1}));

    REQUIRE(u.addLocation);
    const auto here = std::filesystem::current_path().string();
    u.addLocation(here + "/");
    u.addLocation(here); // already listed
    u.addLocation("/no/such/folder/anywhere");
    CHECK(f.settings.list("library.locations") == std::vector<std::string> {here, "/no/such/folder/anywhere"});
    const auto& u2 = f.utility();
    CHECK(u2.savedLocations.size() == 2);
    REQUIRE(u2.libraryLocations.size() == 1); // the missing folder is not offered
    CHECK(u2.libraryLocations[0].path == here);
    CHECK(u2.libraryLocations[0].removable);

    CHECK(f.router.command({"library.selectLocation", 1}));
    CHECK(f.utility().selectedLocation == 1);
    CHECK(f.router.command({"library.removeLocation", 1}));
    CHECK(f.settings.list("library.locations") == std::vector<std::string> {here});
    CHECK(f.utility().selectedLocation == -1);
    CHECK_FALSE(f.router.command({"library.removeLocation", 4}));
}

TEST_CASE("SystemArea: the current scene's MIDI / AS-1 tracks, for CHANNEL MAPPING (MIDI IN)'s warning")
{
    Fixture f;
    CHECK(f.utility().noteTracks == 0); // the new project: SAMPLE tracks
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Midi;
    p->scenes[0].tracks[3].type = model::TrackType::As1;
    p->scenes[0].tracks[5].type = model::TrackType::Plugin; // its notes go to the plug-in, not to MIDI OUT
    p->scenes[1].tracks[2].type = model::TrackType::Midi;
    f.bus.replaceProject(std::move(p));
    CHECK(f.utility().noteTracks == 0b1001);
    auto q = model::newProject();
    *q = f.bus.project();
    q->settings.currentScene = 1;
    f.bus.replaceProject(std::move(q));
    CHECK(f.utility().noteTracks == 0b100);
}

namespace
{
// Two rows; capture binds "K" at once (the platform would wait for the key).
class FakeKeys final : public hal::KeyBindings
{
public:
    std::vector<Row> rows() const override
    {
        return {{hal::pad(1), padKey, padKey != "Z"}, {hal::Control::Play, "SPACE", false}};
    }
    bool capture(hal::Control c) override
    {
        capturing_ = c;
        return true;
    }
    void cancelCapture() override { capturing_ = hal::Control::Count; }
    hal::Control capturing() const override { return capturing_; }
    void reset(hal::Control c) override
    {
        if (c == hal::pad(1))
            padKey = "Z";
    }
    std::string save() const override { return {}; }
    void restore(std::string_view) override {}
    std::uint64_t revision() const noexcept override { return 0; }
    std::string padKey = "K";
    hal::Control capturing_ = hal::Control::Count;
};
} // namespace

TEST_CASE("SystemArea: KEYBOARD MAP from the platform's key bindings; CONTROLLERS without a controller layer")
{
    Fixture f;
    using gui::screens::controllers::KeyboardMapView;
    const auto map = [&] { return *static_cast<const KeyboardMapView*>(f.router.view("utility.keyboardMap")); };
    CHECK(map().rows.empty()); // no keyboard
    CHECK_FALSE(f.router.command({"keyboard.capture", 0}));
    CHECK_FALSE(f.router.command({"controllers.setRole", 0, 1}));
    CHECK(f.utility().controllers == -1);

    FakeKeys keys;
    f.context.keys = &keys;
    auto v = map();
    REQUIRE(v.rows.size() == 2);
    CHECK(v.rows[0].control == "pad.1");
    CHECK(v.rows[0].key == "K");
    CHECK(v.changed == 1);
    CHECK(v.capturing == -1);
    CHECK(f.router.command({"keyboard.capture", 1}));
    CHECK(map().capturing == 1);
    CHECK(f.router.command({"keyboard.cancel"}));
    CHECK(map().capturing == -1);
    CHECK(f.router.command({"keyboard.reset", 0}));
    CHECK(map().changed == 0);
    CHECK_FALSE(f.router.command({"keyboard.reset", 5}));
}

TEST_CASE("SystemArea: EXIT TO BOOTMENU visibility and system.exitBootmenu command")
{
    {
        Fixture f;
        CHECK_FALSE(f.utility().bootmenu);
        CHECK_FALSE(f.router.command({"system.exitBootmenu"}));
    }

    Fixture f;
    int exits = 0;
    f.context.exitToBootmenu = [&exits] { ++exits; };
    CHECK(f.utility().bootmenu);
    CHECK(f.router.command({"system.exitBootmenu"}));
    CHECK(exits == 1);
}

TEST_CASE("SystemArea: aftertouch mappings are independently editable and undoable")
{
    Fixture f;
    constexpr auto bank = model::kAftertouchMappings;
    CHECK(f.router.command({"ribbon.selectPlace", bank, 7}));
    const auto& choices = f.strip().targets;
    const auto pick = std::find_if(choices.begin(), choices.end(), [](const auto& t) { return t.key == "env.attack"; });
    REQUIRE(pick != choices.end());
    REQUIRE(f.router.command({"ribbon.assignItem", bank, 7, static_cast<int>(pick - choices.begin())}));
    CHECK(f.strip().user[bank][7].target == "env.attack");
    CHECK(f.strip().user[bank][0].target.empty());
    CHECK(f.bus.project().ribbon.user[0][0].target.empty());
    REQUIRE(domain::system::setRibbonRange(f.bus, bank, 7, false, 0.5));
    CHECK(f.bus.project().ribbon.aftertouch[7].bottom == 0.5);
    REQUIRE(f.router.command({"ribbon.deleteItem", bank, 7}));
    CHECK(f.strip().user[bank][7].target.empty());
    f.bus.undo();
    CHECK(f.bus.project().ribbon.aftertouch[7].bottom == 0.5);
}

TEST_CASE("FILES protects System through the UI and BACK walks up to locations", "[files-ui]")
{
    namespace fs = std::filesystem;
    const auto root = fs::absolute(fs::path(APP_ARTIFACT_DIR) / "app" / "files-protected-library");
    fs::create_directories(root / "System");
    const auto sample = root / "System" / "protected.wav";
    std::ofstream(sample) << "fixture";
    std::ofstream(sample.string() + ".dat") << "sidecar";
    std::ofstream(root / "System" / ".hidden.wav") << "hidden";
    fs::create_directories(root / "System" / "Hidden.sixteen");
    app::Document document({.dataDir = root, .resume = false, .autosave = false});
    app::AppContext context;
    context.document = &document;
    app::GuiHost app(document.bus(), nullptr, "", {}, context);
    auto& shell = app.shell();
    shell.state().reduceMotion = true;
    double now = 1000;
    const auto hasText = [&](std::string_view text) {
        gui::DrawList draw;
        shell.frame(draw, ++now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == text;
        });
    };
    REQUIRE(app.router().command({"system.files"}));
    REQUIRE(hasText("LIBRARY"));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(shell.textKey(gui::TextKey::End));
    REQUIRE(hasText("System/"));
    REQUIRE(hasText("SYSTEM"));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (! hasText("SYSTEM  1") && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        app.router().frame(++now);
    }
    REQUIRE(hasText("SYSTEM  1"));
    REQUIRE(shell.textKey(gui::TextKey::Return)); // System
    REQUIRE(hasText("PROTECTED: WHY?"));
    CHECK_FALSE(hasText("NEW FOLDER"));
    REQUIRE(shell.textKey(gui::TextKey::End));
    REQUIRE(shell.textKey(gui::TextKey::Return)); // protected.wav
    REQUIRE(hasText("MARK FOR COPY"));
    CHECK_FALSE(hasText("RENAME"));
    CHECK_FALSE(hasText("MOVE TO TRASH"));
    CHECK_FALSE(app.context().trashSample(sample, {})); // BROWSE shares the guard
    REQUIRE(fs::exists(sample));
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, ++now);
    REQUIRE(hasText("protected.wav"));
    REQUIRE(shell.textKey(gui::TextKey::Escape));
    REQUIRE(hasText("NEW FOLDER"));
    shell.back();
    REQUIRE(hasText("LIBRARY"));
    shell.home();
    CHECK(shell.topPopup() == nullptr);
    fs::remove_all(root);
}

TEST_CASE("FILES: TRASH AUTO-EMPTY (UTILITY > SYSTEM) empties old Trash entries on the FILES worker", "[files-ui]")
{
    namespace fs = std::filesystem;
    namespace files = domain::libraryFiles;
    using namespace std::chrono;
    const auto root = fs::absolute(fs::path(APP_ARTIFACT_DIR) / "app" / "files-trash-auto-empty");
    fs::remove_all(root);
    fs::create_directories(root / "Samples");
    for (const char* name : {"old.wav", "new.wav"})
    {
        std::ofstream(root / "Samples" / name) << "fixture";
        REQUIRE(files::trash(root, root / "Samples" / name));
    }
    const auto clock = system_clock::now();
    const auto items = files::trashed(root);
    REQUIRE(items);
    for (const auto& item : items.value())
        fs::last_write_time(item.entry / "original-path",
                            file_clock::from_sys(clock - hours {24 * (item.original.filename() == "old.wav" ? 10 : 3)}));
    app::Document document({.dataDir = root, .resume = false, .autosave = false});
    app::AppContext context;
    context.document = &document;
    app::GuiHost app(document.bus(), nullptr, "", {}, context);
    auto& settings = *app.context().settings;
    REQUIRE(settings.spec("files.trashAutoEmpty") != nullptr);
    CHECK(settings.get("files.trashAutoEmpty", 0) == 0); // OFF by default
    double now = 1000;
    const auto count = [&] { return files::trashed(root).value().size(); };
    const auto settle = [&](std::size_t want) {
        const auto deadline = steady_clock::now() + seconds(2);
        while (count() != want && steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(milliseconds(1));
            app.router().frame(++now);
        }
        for (int i = 0; i < 20; ++i) // let the pass finish and its completion run
        {
            std::this_thread::sleep_for(milliseconds(1));
            app.router().frame(++now);
        }
        return count();
    };
    REQUIRE(app.router().command({"system.files"}));
    CHECK(settle(2) == 2); // OFF: nothing goes
    settings.set("files.trashAutoEmpty", 0, 1); // 7 DAYS
    REQUIRE(app.router().command({"system.files"}));
    CHECK(settle(1) == 1);
    REQUIRE(files::trashed(root).value().size() == 1);
    CHECK(files::trashed(root).value().front().original.filename() == "new.wav");
    REQUIRE(app.router().command({"system.files"})); // a second pass keeps the recent one
    CHECK(settle(1) == 1);
    fs::remove_all(root);
}

TEST_CASE("SystemArea: the strip preview omits duplicate and out-of-range pitches and respects AS-1 mono", "[ribbon]")
{
    Fixture f;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.type = model::TrackType::Midi;
    track.midi.notes = {119, 8, 8, 9};
    f.bus.replaceProject(std::move(project));
    const auto& view = f.strip();
    CHECK(view.trackNotes == 2);
    CHECK(view.trackChord[0] == 119);
    CHECK(view.trackChord[1] == 127);
    track.midi.notes = {0, -1, 0, 7};
    CHECK(f.strip().trackNotes == 2);
    CHECK(view.trackChord[1] == 7);
    track.type = model::TrackType::As1;
    track.midi.synthPreset = model::kAs1SynthPreset;
    CHECK(f.strip().trackNotes == 1);
    track.midi.synthPreset = model::kGenericSynthPreset;
    CHECK(f.strip().trackNotes == 2);
}

TEST_CASE("SystemArea: Touch Arp, MIDI FX and strip response survive save, undo and slot changes", "[ribbon]")
{
    namespace fx = params::midifx;
    Fixture f;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.type = model::TrackType::Midi;
    auto& slot = track.midiFx[0];
    slot.type = static_cast<int>(fx::Type::Arp);
    slot.values = fx::defaults(fx::Type::Arp);
    f.bus.replaceProject(std::move(project));
    const auto key = fx::keyOf({0, fx::Type::Arp, fx::arp::Rate});
    f.context.rememberStrip(key);
    const auto& choices = f.strip().fx;
    REQUIRE(f.strip().recent == std::vector<std::string>{key});
    const auto it = std::find_if(choices.begin(), choices.end(), [&](const auto& choice) { return choice.key == key; });
    REQUIRE(it != choices.end());
    const int code = it->code;
    REQUIRE(f.router.command({"ribbon.assignFx", 1, 0, code}));
    const auto& bank = f.bus.project().ribbon;
    CHECK(bank.user[1][0].target == key);
    CHECK(bank.user[1][0].bottom == .5);
    REQUIRE(f.router.command({"ribbon.response", 8, 2, 3}));
    REQUIRE(f.router.command({"ribbon.response", 8, 3, 80}));
    REQUIRE(f.router.command({"ribbon.response", 8, 4, 1}));
    REQUIRE(f.router.command({"ribbon.response", 8, 5, 0}));
    CHECK(bank.user[1][0].disabled);
    REQUIRE(f.router.command({"ribbon.preset", 1, 3}));
    CHECK(bank.arp[1] == model::touch::preset(3));
    CHECK(bank.arp[0] == model::touch::defaults);
    CHECK(bank.user[1][0].top == .5);
    CHECK(bank.user[1][0].curve == 3);
    CHECK(bank.user[1][0].smoothMs == 80);
    REQUIRE(f.router.command({"ribbon.arp", 1, model::touch::Scale, model::touch::Japanese}));
    CHECK(bank.arp[1][model::touch::Scale] == model::touch::Japanese);
    model::RibbonSettings result;
    services::store::DecodeReport report;
    const auto legacy = services::store::toCbor(bank);
    REQUIRE(f.router.command({"ribbon.root", 1, 7}));
    CHECK(bank.arpRoot[0] == 0);
    CHECK(bank.arpRoot[1] == 7);
    CHECK_FALSE(f.router.command({"ribbon.root", 1, 13}));
    services::store::fromCbor(services::store::toCbor(bank), result, report);
    CHECK(result.arpRoot == bank.arpRoot);
    model::RibbonSettings old;
    services::store::fromCbor(legacy, old, report);
    CHECK(report.warnings.empty());
    CHECK(old.arpRoot[1] == 0);
    CHECK(old.arp == bank.arp);
    f.bus.undo();
    CHECK(bank.arpRoot[1] == 0);
    CHECK(result.arp == bank.arp);
    CHECK(result.user == bank.user);
    f.bus.undo();
    CHECK(bank.arp[1] == model::touch::preset(3));
    f.bus.undo();
    CHECK(bank.arp[1] == model::touch::defaults);
    CHECK(bank.user[1][0].disabled);
    f.bus.replaceProject(model::newProject());
    CHECK_FALSE(f.router.command({"ribbon.assignFx", 0, 0, code}));
    CHECK(f.strip().recent.empty());
}

TEST_CASE("SystemArea: touch-strip tiles, knob bindings, preset and duplicate focus", "[ribbon]")
{
    edit::CommandBus bus;
    auto project = model::newProject();
    auto& t = project->scenes[0].tracks[0];
    t.type = model::TrackType::Midi;
    t.midiFx[0].type = static_cast<int>(params::midifx::Type::Arp);
    t.midiFx[0].values = params::midifx::defaults(params::midifx::Type::Arp);
    bus.replaceProject(std::move(project));
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    shell.state().stripMode = 2;
    gui::DrawList draw;
    double now = 1000;
    const auto frame = [&]
    {
        draw.clear();
        shell.frame(draw, now += 300);
    };
    const auto tap = [&](int x, int y)
    {
        host.touch({hal::TouchEvent::Kind::Down, x, y}, now++);
        host.touch({hal::TouchEvent::Kind::Up, x, y}, now++);
        frame();
    };
    REQUIRE(shell.open("utility.touchStrip.user1"));
    frame();
    tap(205, 170);
    tap(443, 175); // rate
    const auto& settings = bus.project().ribbon;
    REQUIRE(settings.user[0][0].target == "strip.mfx.0.5.1");
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 2}, ++now);
    CHECK(settings.user[0][0].curve == 2);
    tap(188, 220);
    tap(443, 175);
    CHECK(settings.user[0][1].target.empty());
    tap(510, 114); // Presets
    tap(595, 190); // Rate arp
    CHECK(settings.arp[0] == model::touch::preset(1));
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob1, 2}, ++now);
    CHECK(settings.arp[0][model::touch::Pitch] == 2);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob1, 1}, ++now);
    CHECK(settings.arp[0][model::touch::Pitch] == 3);
    bus.undo();
    CHECK(settings.arp[0][model::touch::Pitch] == 0);
    CHECK(settings.arp[0] == model::touch::preset(1));
    CHECK(settings.user[0][0].target == "strip.mfx.0.5.1");
    namespace a = model::touch;
    constexpr int ids[] = {2, 1, 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
    frame();
    const auto turn = [&](hal::Control knob, std::int16_t delta)
    {
        shell.dispatch({hal::ControlEvent::Kind::Turn, knob, delta}, ++now);
        frame();
    };
    turn(hal::Control::Knob6, -2);
    for (int i = 0; i < a::ScaleCount; ++i)
    {
        CAPTURE(i);
        if (i)
            turn(hal::Control::Knob6, 1);
        CHECK(settings.arp[0][a::Scale] == ids[i]);
        CHECK(shell.strip().model().columns[5].value == static_cast<float>(i));
    }
    tap(726, 375);
    const int octaves = settings.arp[0][a::Octaves];
    for (int k = 0; k < 12; ++k)
    {
        CAPTURE(k);
        tap((371 + 78 * k) * 5 / 8, 208);
        CHECK(settings.arpRoot[0] == k + 1);
        CHECK(shell.strip().model().columns[4].value == static_cast<float>(k));
    }
    turn(hal::Control::Knob5, 1);
    CHECK(settings.arpRoot[0] == 1);
    turn(hal::Control::Knob5, -2);
    CHECK(settings.arpRoot[0] == 11);
    CHECK(settings.arp[0][a::Octaves] == octaves);
    CHECK(settings.arpRoot[1] == 0);
    CHECK(bus.project().scenes[0].tracks[0].midiScale.rootNote == 60);
    tap(172, 208);
    CHECK(settings.arpRoot[0] == 0);
    for (int i = 0; i < a::ScaleCount; ++i)
    {
        CAPTURE(i);
        tap((294 + 150 * (i % 7)) * 5 / 8, (418 + 98 * (i / 7)) * 5 / 8);
        CHECK(settings.arp[0][a::Scale] == ids[i]);
    }
    turn(hal::Control::Selector, -3);
    CHECK(settings.arp[0][a::Scale] == a::Japanese);
    const auto pressSelector = [&]
    {
        shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, ++now);
        frame();
    };
    pressSelector();
    pressSelector();
    turn(hal::Control::Selector, 1);
    CHECK(settings.arp[0][a::Scale] == a::MinorPenta);
    shell.back();
    frame();
    CHECK(shell.current().id == "utility.touchStrip.user1");
    turn(hal::Control::Knob5, 1);
    CHECK(settings.arp[0][a::Octaves] == octaves + 1);
    CHECK(settings.arpRoot[0] == 0);
    CHECK(settings.arp[1] == a::defaults);
}
