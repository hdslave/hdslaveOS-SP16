// The application's GUI glue: the UTILITY settings store (defaults, persistence, unknown keys), the ParamSource over the
// command bus (catalogue reads, undoable writes, the settings fallback) and the HOME summaries from the model.
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/PowerHost.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"

#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("glue-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("SettingsValues: defaults, clamping, persistence")
{
    const auto file = scratch("settings") / "settings.txt";
    {
        app::SettingsValues s(file);
        REQUIRE(s.spec("midi.portMode") != nullptr);
        CHECK(s.spec("no.such.key") == nullptr);
        CHECK(s.get("audio.bufferSize", 0) == 2.0f); // the table's default
        s.set("audio.bufferSize", 0, 1.0f);
        s.set("midi.portMode", 3, 1.0f);
        s.set("no.such.key", 0, 5.0f); // ignored
        CHECK(s.get("audio.bufferSize", 0) == 1.0f);
        CHECK(s.get("midi.portMode", 3) == 1.0f);
        CHECK(s.get("midi.portMode", 2) == 0.0f); // other scopes keep the default
        CHECK(s.size() == 2);
        CHECK(s.get("lamps.motionSteps", 0) == 0);
        s.set("lamps.motionSteps", 0, 1);
        CHECK(s.get("sequence.follow", 0) == 0); // AUTO on older settings files
        s.set("sequence.follow", 0, 2); // ON
    }
    REQUIRE(fs::exists(file));
    {
        std::ofstream(file, std::ios::app) << "garbage line\nno.such.key 0 3\npads.velocity 0 0\n";
        app::SettingsValues s(file); // the bad lines are skipped
        CHECK(s.spec("pads.velocity") == nullptr);
        CHECK(s.get("pads.velocityCurve", 0) == 3.0f); // LINEAR even with the old global switch saved OFF
        CHECK(s.get("audio.bufferSize", 0) == 1.0f);
        CHECK(s.get("midi.portMode", 3) == 1.0f);
        CHECK(s.get("lamps.motionSteps", 0) == 1);
        CHECK(s.get("sequence.follow", 0) == 2);
        CHECK(s.size() == 4);
        s.set("audio.bufferSize", 0, 1e9f); // clamped into range
        CHECK(s.get("audio.bufferSize", 0) <= s.spec("audio.bufferSize")->maxValue);
    }
}

TEST_CASE("GuiHost: THEME starts as saved, SP-16 CLASSIC when nothing is saved")
{
    edit::CommandBus bus;
    {
        app::GuiHost fresh {bus, nullptr, ""}; // no settings file: the defaults
        CHECK(fresh.shell().state().skin == gui::theme::Skin::Classic);
    }
    const auto file = scratch("theme") / "settings.txt";
    {
        app::SettingsValues s(file);
        s.set("ui.theme", 0, 2.0f); // DRIFTOS, the previous default, explicitly saved
    }
    app::GuiHost saved {bus, nullptr, "", file};
    CHECK(saved.shell().state().skin == gui::theme::Skin::DriftOS);
}

TEST_CASE("GuiHost: quiet meters stop redrawing and wake on new audio", "[meter-redraw]")
{
    const std::string_view screen = GENERATE("home", "mixer", "mixer.output");
    CAPTURE(screen);
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    gui::MeterSnapshot meters;
    const bool send = screen == "mixer";
    auto& input = send ? meters.sendPeak : meters.masterPeak;
    const auto level = [&]() -> const gui::EngineFeeds::Level& { return send ? feeds.send() : feeds.master(); };
    const auto draw = [&](double nowMs)
    {
        feeds.supply(meters, {});
        return host.frame(surface, nowMs);
    };
    constexpr float floor = gui::EngineFeeds::kSilenceFloorDb;

    if (screen != "home")
        REQUIRE(host.shell().open(screen));
    REQUIRE(draw(1000));
    const auto quietFrames = surface.frames();
    CHECK_FALSE(draw(2000));
    input[1] = 5e-7f;
    CHECK_FALSE(draw(2010));
    CHECK(surface.frames() == quietFrames);

    input[1] = 1.0f;
    REQUIRE(draw(2020));
    CHECK(level().peakDb[0] == floor);
    CHECK(level().peakDb[1] == 0.0f);
    CHECK(level().clipAtMs[1] == 2020);

    input[1] = 0.0f;
    REQUIRE(draw(2120));
    CHECK(level().peakDb[1] == 0.0f);
    for (int elapsed = 200; elapsed <= 1900; elapsed += 100)
        draw(2020 + elapsed);
    CHECK(level().db[1] == floor);
    CHECK(level().peakDb[1] == floor);
    CHECK(level().peakAtMs[1] == 2020);
    CHECK_FALSE(draw(3970));

    CHECK(draw(5000)); // the clip indicator still clears after a delayed display frame
    CHECK_FALSE(draw(5020));
}

TEST_CASE("GuiHost: hidden meters do not redraw Utility", "[meter-redraw]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    REQUIRE(host.shell().open("utility"));
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 2000));
    const auto quietFrames = surface.frames();

    gui::MeterSnapshot meters;
    for (int frame = 1; frame <= 60; ++frame)
    {
        const float peak = frame % 2 == 0 ? 0.2f : 0.1f;
        meters.trackPeak[0][0] = meters.masterPeak[0] = meters.sendPeak[0] = peak;
        meters.masterHold[0] = peak;
        feeds.supply(meters, {});
        CHECK_FALSE(host.frame(surface, 2000.0 + frame * (1000.0 / 60.0)));
    }
    CHECK(surface.frames() == quietFrames);

    REQUIRE(host.shell().open("home"));
    REQUIRE(host.frame(surface, 3100));
    CHECK(feeds.master().db[0] > gui::EngineFeeds::kSilenceFloorDb);
}

TEST_CASE("GuiHost: held peak readouts wake only Mixer", "[meter-redraw]")
{
    const std::string_view screen = GENERATE("home", "mixer", "mixer.output");
    CAPTURE(screen);
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    if (screen != "home")
        REQUIRE(host.shell().open(screen));
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 2000));

    gui::MeterSnapshot meters;
    meters.trackHold[0][0] = 0.5f;
    meters.masterHold[0] = 0.5f;
    meters.sendHold[0] = 0.5f;
    feeds.supply(meters, {});
    CHECK(host.frame(surface, 2010) == (screen == "mixer"));
    CHECK_FALSE(host.frame(surface, 2030));
}

TEST_CASE("GuiHost: Track Menu wakes for its selected audio meter", "[meter-redraw]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    REQUIRE(host.shell().open("track.menu"));
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 2000));

    gui::MeterSnapshot meters;
    meters.trackPeak[1][0] = 0.5f; // the other track's meter is off screen
    feeds.supply(meters, {});
    CHECK_FALSE(host.frame(surface, 2010));
    meters.trackPeak[0][0] = 0.5f;
    feeds.supply(meters, {});
    CHECK(host.frame(surface, 2030));
}

TEST_CASE("GuiHost: a blank screen can idle with text scrolling pending")
{
    edit::CommandBus bus;
    auto project = model::newProject();
    project->samples.push_back({"sha256:tone", "$Lib/Samples/tone.wav", "Wavetable Synthesizer Performance Edition", {}});
    project->scenes[0].tracks[0].playback.sample = "sha256:tone";
    bus.replaceProject(std::move(project));
    app::SettingsValues settings;
    app::PowerHost power {nullptr, &settings, 0};
    app::AppContext context;
    context.power = &power;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, context};
    platform::shared::MemorySurface surface({800, 480});

    REQUIRE(host.frame(surface, 1000));
    REQUIRE(host.shell().textScrollPending());
    CHECK_FALSE(host.canIdle());

    REQUIRE(host.frame(surface, 301000));
    REQUIRE(power.dimmed());
    CHECK(host.shell().textScrollPending());
    CHECK(host.canIdle());

    CHECK_FALSE(power.operation(302000));
    REQUIRE(host.frame(surface, 302000));
    CHECK_FALSE(host.canIdle());
}

TEST_CASE("ModelParamSource: catalogue values through the bus, settings through the fallback")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    app::SettingsValues settings;
    src.setFallback(&settings);

    const std::uint16_t track3 = 2; // scene 1, track 3
    REQUIRE(src.spec("track.volume") != nullptr);
    const float before = src.get("track.volume", track3);
    src.set("track.volume", track3, 42.0f);
    CHECK(src.get("track.volume", track3) == 42.0f);
    CHECK(src.get("track.volume", 3) == before); // another track is unchanged
    CHECK(bus.dirty());
    bus.undo();
    CHECK(src.get("track.volume", track3) == before);

    REQUIRE(src.spec("audio.bufferSize") != nullptr); // not in the catalogue: the fallback answers
    src.set("audio.bufferSize", 0, 0.0f);
    CHECK(settings.get("audio.bufferSize", 0) == 0.0f);
    CHECK(src.get("audio.bufferSize", 0) == 0.0f);
}

TEST_CASE("ModelParamSource: setting a sample track to LOOP turns its VELOCITY OFF, back to one-shot ON",
          "[velocity]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    const std::uint16_t track3 = 2, track4 = 3; // scene 1

    CHECK(src.get("env.velocitySensitive", track3) == 1.0f); // a one-shot: ON, as stock
    src.set("playback.loop", track3, 1.0f);
    CHECK(src.get("playback.loop", track3) == 1.0f);
    CHECK(src.get("env.velocitySensitive", track3) == 0.0f); // a loop: OFF
    CHECK(src.get("env.velocitySensitive", track4) == 1.0f); // another track is unchanged

    src.set("env.velocitySensitive", track3, 1.0f); // the user's own choice on the loop stays
    src.set("playback.loop", track3, 1.0f); // no mode change
    CHECK(src.get("env.velocitySensitive", track3) == 1.0f);
    bus.undo();
    bus.undo(); // LOOP and its VELOCITY in one step
    CHECK(src.get("playback.loop", track3) == 0.0f);
    CHECK(src.get("env.velocitySensitive", track3) == 1.0f);

    src.set("env.velocitySensitive", track3, 0.0f);
    src.set("playback.loop", track3, 1.0f);
    src.set("playback.loop", track3, 0.0f); // back to one-shot: ON
    CHECK(src.get("env.velocitySensitive", track3) == 1.0f);

    // A PLUGIN track has no loop mode: LOOP leaves its VELOCITY alone.
    src.set("track.type", track4, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(src.get("track.type", track4) == static_cast<float>(model::TrackType::Plugin));
    src.set("playback.loop", track4, 1.0f);
    CHECK(src.get("env.velocitySensitive", track4) == 1.0f);
}

TEST_CASE("ModelParamSource: changing a loop to PLUGIN enables velocity in the same undo step", "[velocity]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    constexpr auto plugin = static_cast<float>(model::TrackType::Plugin);
    constexpr auto sample = static_cast<float>(model::TrackType::Sample);
    constexpr std::uint16_t scope = 0x13; // scene 2, track 4
    src.set("playback.loop", scope, 1);
    REQUIRE(src.get("env.velocitySensitive", scope) == 0);
    src.set("track.type", scope, plugin);
    REQUIRE(src.get("env.velocitySensitive", scope) == 1);
    REQUIRE(bus.undo());
    CHECK(src.get("track.type", scope) == sample);
    CHECK(src.get("env.velocitySensitive", scope) == 0);
    REQUIRE(bus.redo());
    CHECK(src.get("env.velocitySensitive", scope) == 1);
    src.set("track.type", scope, sample);
    CHECK(src.get("env.velocitySensitive", scope) == 0);
    REQUIRE(bus.undo());
    CHECK(src.get("track.type", scope) == plugin);
    src.set("env.velocitySensitive", scope, 0);
    src.set("track.type", scope, plugin); // reselecting the same type preserves an explicit OFF
    CHECK(src.get("env.velocitySensitive", scope) == 0);
    CHECK(src.get("env.velocitySensitive", 3) == 1);
}

TEST_CASE("MIDI Program Change mode edits the current pattern or scene", "[midi-program-scope]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    app::SettingsValues settings;
    settings.attachProject(&bus);
    values.setFallback(&settings);
    gui::UiState state;
    state.scene = 2;
    state.selectedTrack = 3;
    const auto track = state.trackScope();

    CHECK(values.get("midi.out.programScope", 0) == 0);
    values.set("midi.program", track, 37);
    values.set("midi.out.programScope", 0, 1);
    REQUIRE(bus.project().midi.output.programPerPattern);
    CHECK(values.get("midi.program", track) == 37);
    values.set("midi.program", track, 0);
    CHECK(values.get("midi.program", track) == 0);
    CHECK(bus.project().scenes[1].tracks[2].midi.program == 37);
    const auto pinned = state.patternTrackScope();
    pattern = 1;
    CHECK(values.get("midi.program", track) == 37);
    CHECK(values.get("midi.program", pinned) == 0);
    values.set("midi.bankLsb", pinned, 7);
    CHECK(values.get("midi.bankLsb", track) == 0);
    CHECK(values.get("midi.bankLsb", pinned) == 7);
    bus.undo();
    CHECK(values.get("midi.bankLsb", pinned) == 0);

    values.set("midi.out.programScope", 0, 0);
    CHECK(values.get("midi.program", track) == 37);
    CHECK(values.get("midi.program", pinned) == 0); // a picker still addresses the mode it opened in
    bus.undo();
    CHECK(values.get("midi.program", pinned) == 0);

    values.set("midi.program", pinned, -1); // USE SCENE
    CHECK(values.get("midi.program", pinned) == 37);
    values.set("midi.program", pinned, 37); // explicitly pin the current scene value
    values.set("midi.out.programScope", 0, 0);
    values.set("midi.program", track, 18);
    values.set("midi.out.programScope", 0, 1);
    CHECK(values.get("midi.program", pinned) == 37);
    CHECK(values.get("midi.program", track) == 18);
}

TEST_CASE("fillUiState: HOME summaries from the model")
{
    edit::CommandBus bus;
    gui::UiState st;
    app::fillUiState(st, bus.project(), nullptr);
    CHECK(st.tracks[0].typeBadge == "SMPL");
    CHECK(st.bpm.view() == "120.0");
    CHECK(st.scene == 1);
    CHECK(st.pattern == 1);
    CHECK_FALSE(st.playing);
}

TEST_CASE("fillUiState: a THRU track whose SOURCE the running devices lack is missing")
{
    edit::CommandBus bus;
    auto p = bus.project();
    auto& scene = p.scenes[0];
    scene.tracks[2].type = model::TrackType::Thru;
    scene.tracks[2].inputSource = 0; // LINE IN L/R
    scene.tracks[3].type = model::TrackType::Thru;
    scene.tracks[3].inputSource = gui::popups::usbPairCode(3); // USB 3/4
    gui::UiState st;
    app::fillUiState(st, p, nullptr); // nothing known: nothing marked
    CHECK_FALSE(st.tracks[2].missing);
    CHECK_FALSE(st.tracks[3].missing);

    gui::popups::InputSourcesView inputs;
    inputs.lineInputs = 2;
    inputs.interfaceName = "Scarlett 8i6 USB";
    inputs.state = gui::popups::InputSourcesView::State::NotConnected;
    app::fillUiState(st, p, nullptr, &inputs);
    CHECK_FALSE(st.tracks[2].missing);
    CHECK(st.tracks[3].missing);
    CHECK_FALSE(st.tracks[0].missing); // a SAMPLE track: its sample decides

    inputs.state = gui::popups::InputSourcesView::State::Running;
    inputs.usbInputs = 4;
    inputs.lineInputs = 0; // a desktop device without inputs
    app::fillUiState(st, p, nullptr, &inputs);
    CHECK(st.tracks[2].missing);
    CHECK_FALSE(st.tracks[3].missing);
}

TEST_CASE("fillUiState: a track's own name (freesp16) replaces its sample's on the tiles")
{
    edit::CommandBus bus;
    auto p = bus.project();
    auto& tr = p.scenes[0].tracks;
    tr[4].name = "KICK"; // no sample: the tile shows the name (dimmed by the tile, hasContent false)
    tr[5].type = model::TrackType::Midi;
    tr[5].name = "BASS SYNTH";
    gui::UiState st;
    app::fillUiState(st, p, nullptr);
    CHECK(st.tracks[4].name == "KICK");
    CHECK(st.tracks[4].ownName == "KICK");
    CHECK(st.tracks[4].sampleName.empty());
    CHECK_FALSE(st.tracks[4].hasContent);
    CHECK(st.tracks[5].name == "BASS SYNTH");
    CHECK(st.tracks[0].name.empty()); // nothing named, no sample
    CHECK(st.tracks[0].ownName.empty());
}
