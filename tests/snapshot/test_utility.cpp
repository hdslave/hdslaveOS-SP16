// UTILITY's list pages against v1's frames (tests/snapshot/v1/utility*.dl): the SettingsList body with v1's rows, the
// UTILITY settings' defaults (gui/screens/utility/SettingsColumns.h) and the device data v1's capture had (no
// providers: no audio device, no MIDI port, no library location — the UtilityView below is empty). The breadcrumb
// differs: a sub-page's parent is now its category (UTILITY › MIDI › MIDI PORTS). UTILITY itself is the category panel
// (SettingsHub.cpp), not v1's single list, so its v1 frame (utility.dl) is not compared; the behaviour cases below
// cover it.
#include "snapshot/Fixture.h"

#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/core/Touch.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/StatusRow.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <catch_amalgamated.hpp>

namespace
{
void checkPage(std::string_view id, std::string_view golden)
{
    static const gui::screens::utility::UtilityView view {}; // v1's capture: every provider empty
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::screens::utility::kUtilityView)] = &view;
    REQUIRE(fx.shell->open(id));
    fx.settle();
    REQUIRE(fx.shell->current().id == id);
    const auto d = fx.against(golden);
    INFO(golden << ": differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1
                << "]");
    CHECK(d.sameBelowStatusRow());
}
} // namespace

TEST_CASE("snapshot.utility: AUDIO DEVICE is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.audioDevice", "utility_audioDevice");
}
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI IN) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.channelMapIn", "utility_channelMapIn");
}
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI OUT) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.channelMapOut", "utility_channelMapOut");
}
TEST_CASE("snapshot.utility: MIDI PORTS is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.midiPorts", "utility_midiPorts");
}
TEST_CASE("snapshot.utility: OUTPUT CHANNEL MAP is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.outputMap", "utility_outputMap");
}
TEST_CASE("snapshot.utility: LIBRARY LOCATIONS is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.library", "utility_library");
}

// ---- behaviour (v1 tests/ui/UtilityTest.cpp's core cases): focus, sub-pages, editing through the ParamSource ----
namespace
{
using Kind = hal::ControlEvent::Kind;
void send(snapshot::ShellFixture& fx, Kind kind, hal::Control c, int value = 0)
{
    hal::ControlEvent e;
    e.kind = kind;
    e.control = c;
    e.value = static_cast<std::int16_t>(value);
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}
void turn(snapshot::ShellFixture& fx, int detents)
{
    send(fx, Kind::Turn, hal::Control::Selector, detents);
}
void push(snapshot::ShellFixture& fx)
{
    send(fx, Kind::Press, hal::Control::SelectorPush);
    send(fx, Kind::Release, hal::Control::SelectorPush);
}
void back(snapshot::ShellFixture& fx)
{
    send(fx, Kind::Press, hal::Control::Back);
    send(fx, Kind::Release, hal::Control::Back);
}
} // namespace

void shiftTurn(snapshot::ShellFixture& fx, int detents)
{
    send(fx, Kind::Press, hal::Control::Shift);
    turn(fx, detents);
    send(fx, Kind::Release, hal::Control::Shift);
}
void tap(snapshot::ShellFixture& fx, float canvasX, float canvasY)
{
    hal::ControlEvent e;
    e.kind = Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(canvasX / gui::touch::kToCanvas);
    e.y = static_cast<std::int16_t>(canvasY / gui::touch::kToCanvas);
    e.value = gui::touch::kDown;
    fx.shell->dispatch(e, fx.now);
    e.value = gui::touch::kUp;
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}

TEST_CASE("snapshot.utility: UTILITY is a panel of categories; BACK returns to the category's tile", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    push(fx); // the first tile
    CHECK(fx.shell->current().id == "utility.playback");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility");
    turn(fx, 3); // PLAYBACK → SYNC → MIDI → PADS & STRIP
    push(fx);
    CHECK(fx.shell->current().id == "utility.pads");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility");
    push(fx); // the remembered tile
    CHECK(fx.shell->current().id == "utility.pads");
    back(fx);
    shiftTurn(fx, 1); // SHIFT + turn: the tile below (PADS & STRIP → INFORMATION)
    push(fx);
    CHECK(fx.shell->current().id == "utility.info");
    back(fx);
    turn(fx, 20); // clamps on the last tile
    push(fx);
    CHECK(fx.shell->current().id == "utility.info");
}

TEST_CASE("snapshot.utility: only the focused overflowing value scrolls within its cell", "[snapshot][utility-marquee]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.audioDevice = "Internal (MAIN, OUT 3-8, PHONES, LINE IN, FILTER LOOP)";
    view.audioFormat = std::string(110, 'X') + " END";
    fx.views[std::string(u::kUtilityView)] = &view;
    fx.values.set("ui.scrollNames", 0, 0);
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->open("utility.audio"));
    fx.settle();
    const auto find = [&](std::string_view text) -> gui::DrawCmd {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text)
                return c;
        FAIL("Missing Utility text " << text);
        return {};
    };
    const auto device = find(view.audioDevice);
    CHECK(device.textClip.left == 664);
    CHECK(device.textClip.right == 1232);
    tap(fx, 700, device.rect.y);
    REQUIRE(find(view.audioDevice).marquee);
    CHECK_FALSE(find(view.audioFormat).marquee);
    const int travel = find(view.audioDevice).scrollTravelPixels;
    REQUIRE(travel > 0);
    for (int i = 0; i < travel + 90 && find(view.audioDevice).scrollPixels != travel; ++i)
    {
        fx.now += 1000.0 / 30;
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now);
    }
    CHECK(find(view.audioDevice).scrollPixels == travel);
    turn(fx, 1);
    CHECK_FALSE(find(view.audioDevice).marquee);
    CHECK(find(view.audioDevice).scrollPixels == 0);
    REQUIRE(find(view.audioFormat).marquee);
    CHECK(find(view.audioFormat).scrollPixels == 0);
    turn(fx, -1);
    CHECK(find(view.audioDevice).scrollPixels == 0);
    CHECK_FALSE(find(view.audioFormat).marquee);
}

TEST_CASE("snapshot.utility: SP-16 audio switches edit machine preferences", "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.unitAudio = true;
    view.audioOverrides.emplace("dither", "0");
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audio"));
    fx.settle();
    shiftTurn(fx, 3); // DEVICE → OUTPUT CHANNEL MAP → NETWORK AUDIO → SP-16 AUDIO
    for (const auto key : {"audio_filter_return_headroom", "audio_aux_headroom", "dsp_threads", "dsp_adaptive"})
    {
        CAPTURE(key);
        REQUIRE(fx.values.get(key, 0) == 1);
        push(fx);
        turn(fx, -1);
        push(fx);
        CHECK(fx.values.get(key, 0) == 0);
        turn(fx, 1);
    }
    push(fx); // the CONFIG dither row is informational, so turning moves to diagnostics
    turn(fx, 1);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("dither", 0) == 0);
    CHECK(fx.values.get("audio_diagnostics", 0) == 1);
}

TEST_CASE("snapshot.utility: a tap on a tile opens its category", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    tap(fx, 16 + 1 * 316 + 150, 216 + 184 + 16 + 92); // second row, second column: DISPLAY
    CHECK(fx.shell->current().id == "utility.display");
    back(fx);
    tap(fx, 16 + 2 * 316 + 150, 216 + 92); // MIDI
    CHECK(fx.shell->current().id == "utility.midi");
    back(fx);
    tap(fx, 640, 170); // the title band: nothing
    CHECK(fx.shell->current().id == "utility");
}

TEST_CASE("snapshot.utility: push on a › row opens its page, BACK returns through the category", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    shiftTurn(fx, 1); // TOUCH STRIP: USER1 SETTING
    turn(fx, 1);      // USER2 SETTING
    push(fx);
    CHECK(fx.shell->current().id == "utility.touchStrip.user2");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility.pads");
    push(fx); // the remembered row (UID-879)
    CHECK(fx.shell->current().id == "utility.touchStrip.user2");
    back(fx);
    back(fx);
    CHECK(fx.shell->current().id == "utility");

    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    back(fx);
    CHECK(fx.shell->current().id == "utility.midi");
}

TEST_CASE("snapshot.utility: every setting is on one category page", "[snapshot]")
{
    namespace u = gui::screens::utility;
    snapshot::TableSource values;
    u::UtilityView view; // a unit with a keyboard: every platform row offered
    view.backlight = view.standby = view.touchCalibration = view.temperature = view.unitAudio = true;
    using List = std::vector<std::string>;
    const std::pair<std::string_view, List> pages[] = {
        {"utility.playback",
         {"PATTERN QUANTIZE", "BAR MODE", "SEQUENCE FOLLOW", "PAD STARTS SEQUENCE", "PATTERN SWITCH", "SCENE BPM", "SONG END",
          "RESTART FX LFOS ON PLAY", "MUTE / SOLO MEMORY", "REC INTO OFF LANE", "MONITOR", "VOLUME", "COUNT IN"}},
        // PRO DJ LINK's and AUDIO IN OFFSET: only while it is the source; AUDIO IN SOURCE (AUDIO INPUT BPM too) always
        {"utility.sync", {"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "LINK SETTING"}},
        {"utility.midi",
         {"CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING", "CHANNEL MAPPING RESET", "SONG POSITION",
          "CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING RESET", "SONG POSITION", "CHANNEL MAPPING",
          "PROGRAM CHANGE", "MIDI OUT MODE (DIN)", "MIDI OUT MODE (USB)", "MIDI PORTS", "CONTROLLERS",
          "MIDI IN TO MIDI TRACKS"}},
        {"utility.pads",
         {"CURVE", "THRESHOLD", "SENSITIVITY", "MODE SELECT RESPONSE", "TRACK MODE",
          "PAD/BUTTON BRIGHTNESS", "MUTE LED BRIGHTNESS", "MOTION STEP LEDS", "AFTERTOUCH SETTING", "USER1 SETTING",
          "USER2 SETTING", "PITCH RANGE", "STRIP ACTS ON", "REPEAT ZONES", "REPEAT PRIORITY", "SCRATCH LAW",
          "AT SENSITIVITY", "AT CURVE", "AT THRESHOLD", "AT ATTACK", "AT RELEASE (PROJECT)"}},
        {"utility.audio",
         {"AUDIO INTERFACE", "HYBRID", "DEVICE", "SAMPLE RATE", "BUFFER SIZE", "INPUT CHANNELS", "FILTER",
          "PARITY MODE", "INPUT LATENCY", "STRETCH ENGINE", "MAIN", "ASSIGN 3/4", "ASSIGN 5/6", "ASSIGN 7/8",
          "HEADPHONES", "AFS SEND", "AFS RETURN", "SPANTE 16 TRACKS", "DESTINATION", "FILTER RETURN HEADROOM",
          "PHONES / SEND HEADROOM", "DSP HELPER", "ADAPTIVE DSP SPLIT", "PLAYBACK DITHER", "AUDIO DIAGNOSTICS"}},
        {"utility.display",
         {"LCD BRIGHTNESS", "SCREEN SAVER", "THEME", "UI SCALE", "AMP ENV AUTO ZOOM", "DSP USAGE", "CPU TEMP",
          "WAVEFORM STYLE", "ANIMATED FX ICONS", "SCROLL NAMES", "TOUCH BUTTON RESPONSE", "TOUCH PANEL CALIBRATION"}},
        {"utility.system",
         {"AUTO STANDBY", "RESUME", "AUTOSAVE", "LIBRARY LOCATIONS", "KEYBOARD MAP", "SIXTEEN EXTENSIONS"}},
        {"utility.info", {"Version No.", "DISK SPACE"}},
    };
    for (const auto& [page, labels] : pages)
    {
        INFO(page);
        CHECK(u::rowLabels(page, values, &view) == labels);
    }
    values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(u::rowLabels("utility.sync", values, &view) ==
          List {"SYNC SOURCE SELECT", "MASTER PLAYER", "PRO DJ LINK SYNC SETTING", "AUDIO IN SOURCE", "LINK SETTING"});
    values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(u::rowLabels("utility.sync", values, &view) ==
          List {"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "AUDIO IN OFFSET", "LINK SETTING"});
    const u::UtilityView desktop {}; // no backlight, standby, touch panel or temperature sensor
    CHECK(u::rowLabels("utility.display", values, &desktop) ==
          List {"THEME", "UI SCALE", "AMP ENV AUTO ZOOM", "DSP USAGE", "WAVEFORM STYLE", "ANIMATED FX ICONS",
                "SCROLL NAMES", "TOUCH BUTTON RESPONSE"});
}

namespace
{
// The status row's texts (y 0–40) as drawn, with their anchor x.
std::vector<std::pair<std::string, float>> statusTexts(const gui::DrawList& dl)
{
    std::vector<std::pair<std::string, float>> out;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && c.rect.y < 40)
            out.emplace_back(std::string(dl.textOf(c)), c.rect.x);
    return out;
}
int count(const std::vector<std::pair<std::string, float>>& texts, std::string_view text)
{
    return static_cast<int>(std::count_if(texts.begin(), texts.end(), [&](const auto& t) { return t.first == text; }));
}
float xOf(const std::vector<std::pair<std::string, float>>& texts, std::string_view text)
{
    for (const auto& t : texts)
        if (t.first == text)
            return t.second;
    return -1;
}
} // namespace

TEST_CASE("snapshot.utility: CPU TEMP is offered with a sensor and switches the status row's temperature", "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view; // a computer with a sensor: THEME, UI SCALE, AMP ENV AUTO ZOOM, DSP USAGE, CPU TEMP
    view.temperature = true;
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.display"));
    fx.settle();
    CHECK(fx.values.get("ui.showCpuTemp", 0) == 0); // OFF by default
    turn(fx, 4);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("ui.showCpuTemp", 0) == 1);

    // The app's readout (app/TemperatureReadout) fills UiState::cpuTemp; the status row shows it on every screen and
    // redraws when it changes.
    const std::string_view deg = "47\xC2\xB0" "C";
    CHECK(count(statusTexts(fx.settle()), "CPU") == 0);
    fx.shell->state().cpuTemp.set(deg);
    CHECK(fx.shell->dirty(fx.now));
    auto texts = statusTexts(fx.settle());
    CHECK(count(texts, "CPU") == 1);
    CHECK(count(texts, deg) == 1);
    CHECK(xOf(texts, "CPU") < xOf(texts, deg));
    REQUIRE(fx.shell->open("home"));
    texts = statusTexts(fx.settle());
    CHECK(count(texts, deg) == 1);
    fx.shell->state().cpuTemp.set("N/A");
    CHECK(count(statusTexts(fx.settle()), "N/A") == 1);
    fx.shell->state().cpuTemp.set({});
    texts = statusTexts(fx.settle());
    CHECK(count(texts, "CPU") == 0);
    CHECK(count(texts, "N/A") == 0);

    view.temperature = false; // no sensor: the row is not offered
    snapshot::TableSource values;
    CHECK(u::rowLabels("utility.display", values, &view) ==
          std::vector<std::string> {"THEME", "UI SCALE", "AMP ENV AUTO ZOOM", "DSP USAGE", "WAVEFORM STYLE",
                                    "ANIMATED FX ICONS", "SCROLL NAMES", "TOUCH BUTTON RESPONSE"});
}

TEST_CASE("snapshot.utility: DSP usage and CPU temperature are independent in the status row", "[snapshot]")
{
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    const gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    const std::string_view deg = "47\xC2\xB0" "C";
    const auto draw = [&](std::string_view load, std::string_view heat) {
        gui::StatusRowModel m;
        m.dsp = load;
        m.cpuTemp = heat;
        gui::StatusRow row;
        row.set(m);
        gui::DrawList dl;
        row.build(dl, ctx);
        return statusTexts(dl);
    };
    const auto none = draw({}, {}), heat = draw({}, deg), load = draw("7%", {}), both = draw("7%", deg),
               wide = draw("100%", deg);
    CHECK(count(none, "CPU") == 0);
    CHECK(count(none, "DSP") == 0);
    CHECK(count(heat, "CPU") == 1);
    CHECK(count(heat, "DSP") == 0);
    CHECK(count(load, "CPU") == 0);
    CHECK(count(load, "DSP") == 1);
    CHECK(count(both, "DSP") == 1);
    CHECK(count(both, "CPU") == 1);
    CHECK(count(heat, deg) == 1);
    CHECK(xOf(both, deg) == Catch::Approx(xOf(heat, deg)));
    CHECK(xOf(wide, deg) == Catch::Approx(xOf(both, deg)));
    CHECK(xOf(wide, "100%") == Catch::Approx(xOf(both, "7%")));
    CHECK(xOf(both, "DSP") < xOf(both, "7%"));
    CHECK(xOf(both, "7%") < xOf(both, "CPU"));
    CHECK(xOf(both, "CPU") < xOf(both, deg));
}

TEST_CASE("snapshot.utility: a preference edits live, BACK restores it and stays on the page", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.outputMap"));
    fx.settle();
    CHECK(fx.values.get("audio.out.main", 0) == 1); // 1/2
    push(fx);                                       // MAIN: edit
    turn(fx, 2);
    CHECK(fx.values.get("audio.out.main", 0) == 3); // 5/6, live
    back(fx);
    CHECK(fx.shell->current().id == "utility.outputMap");
    CHECK(fx.values.get("audio.out.main", 0) == 1);
    push(fx);
    turn(fx, 1);
    push(fx); // commit
    CHECK(fx.values.get("audio.out.main", 0) == 2);
}

TEST_CASE("snapshot.utility: project values are written on commit only", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    turn(fx, 2); // TRACK 3
    CHECK(fx.values.get("midi.in.channel", 2) == 3);
    push(fx);
    turn(fx, -3); // OFF, shown only
    CHECK(fx.values.get("midi.in.channel", 2) == 3);
    push(fx);
    CHECK(fx.values.get("midi.in.channel", 2) == 0);
}

TEST_CASE("snapshot.utility: MOTION STEP LEDS switches on and off in PADS & STRIP", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    turn(fx, 7); // from PAD CURVE to MOTION STEP LEDS, after the two brightness settings
    CHECK(fx.values.get("lamps.motionSteps", 0) == 0);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("lamps.motionSteps", 0) == 1);
    push(fx);
    turn(fx, -1);
    push(fx);
    CHECK(fx.values.get("lamps.motionSteps", 0) == 0);
}

TEST_CASE("snapshot.utility: PITCH RANGE steps the ribbon's symmetric range", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    shiftTurn(fx, 1); // TOUCH STRIP: USER1 SETTING
    turn(fx, 2);      // PITCH RANGE: its list popup opens on ±2
    push(fx);
    CHECK(fx.shell->popupDepth() == 1);
    turn(fx, 2); // ±2 → ±4
    push(fx);
    fx.settle();
    CHECK(fx.values.get("ribbon.pitchTop", 0) == 400);
    CHECK(fx.values.get("ribbon.pitchBottom", 0) == -400);
}

TEST_CASE("snapshot.utility: EXPERIMENTAL tags AUDIO IN sync, an external AUDIO INTERFACE and HYBRID on", "[snapshot]")
{
    namespace u = gui::screens::utility;
    const auto tags = [](snapshot::ShellFixture& fx) {
        int n = 0;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "EXPERIMENTAL")
                ++n;
        return n;
    };
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.interfaces = {{"Scarlett 8i6 USB", "usb:Scarlett 8i6 USB|1235:8213", "", true}};
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audioDevice"));
    CHECK(tags(fx) == 0); // INTERNAL, HYBRID off
    view.interfaceKey = view.interfaces[0].key;
    CHECK(tags(fx) == 1);
    fx.values.set("audio.hybrid", 0, 1);
    CHECK(tags(fx) == 2);
    view.interfaceKey.clear();
    CHECK(tags(fx) == 1); // HYBRID alone

    REQUIRE(fx.shell->open("utility.sync"));
    CHECK(tags(fx) == 0); // INTERNAL
    fx.values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(tags(fx) == 1);
    fx.values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(tags(fx) == 0);
}

TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI IN) names the MIDI / AS-1 track that sends on a row's channel",
          "[snapshot]")
{
    namespace u = gui::screens::utility;
    const auto warnings = [](snapshot::ShellFixture& fx) {
        std::vector<std::string> v;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).ends_with("SENDS HERE"))
                v.emplace_back(dl.textOf(c));
        return v;
    };
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.noteTracks = 1u; // track 1 is a MIDI track: it sends on CH1 (the default map, track n ↔ CHn)
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    CHECK(warnings(fx).empty()); // its own IN channel is not a warning (the feedback guard's case)
    fx.values.set("midi.in.channel", 1, 1); // track 2 listens where track 1 sends
    const auto one = warnings(fx);
    REQUIRE(one.size() == 1);
    CHECK(one[0] == "TRACK 1 SENDS HERE");
    fx.values.set("midi.out.channel", 0, 0); // track 1's MIDI OUT off
    CHECK(warnings(fx).empty());
    fx.values.set("midi.out.channel", 0, 1);
    view.noteTracks = 0; // track 1 a SAMPLE track: no notes go out
    CHECK(warnings(fx).empty());
    view.noteTracks = 1u;
    CHECK(warnings(fx).size() == 1);
    fx.values.set("midi.in.channel", 1, 0); // OFF listens nowhere
    CHECK(warnings(fx).empty());
}

TEST_CASE("snapshot.utility: SYSTEM offers TRASH AUTO-EMPTY under FILES, OFF by default", "[snapshot]")
{
    namespace u = gui::screens::utility;
    snapshot::TableSource values;
    u::UtilityView view;
    view.backlight = view.standby = view.touchCalibration = view.temperature = true;
    view.files = true;
    CHECK(u::rowLabels("utility.system", values, &view) ==
          std::vector<std::string> {"AUTO STANDBY", "RESUME", "AUTOSAVE", "LIBRARY LOCATIONS", "FILES",
                                    "TRASH AUTO-EMPTY", "KEYBOARD MAP", "SIXTEEN EXTENSIONS"});
    const auto* s = u::findSetting("files.trashAutoEmpty");
    REQUIRE(s != nullptr);
    CHECK(s->defaultValue == 0.0f);
    char text[16];
    for (const auto& [v, label] : {std::pair {0.0f, "OFF"}, {1.0f, "7 DAYS"}, {2.0f, "30 DAYS"}})
    {
        s->column.format(s->column.ctx, v, text, sizeof text);
        CHECK(std::string(text) == label);
    }
}
