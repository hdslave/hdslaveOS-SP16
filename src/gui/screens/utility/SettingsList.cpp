// The UTILITY lists (07-ui-design/screens/utility.md "Layout — UTILITY", UID-875…880, UI-326, SET-011/014; v1
// ui/screens/utility/SettingsList.cpp, Utility.cpp, SubPages.cpp): one body, "SettingsList", for every category page
// of the UTILITY panel (Categories.h, SettingsHub.cpp) and every sub-page (UID-880: CHANNEL MAPPING, MIDI PORTS, AUDIO
// DEVICE, OUTPUT CHANNEL MAP, LIBRARY LOCATIONS reuse the layout with the page name in the title band and the
// breadcrumb).
//
// Layout (template full): PanelTitle 16, 152, 1248, 48 (page name; right: "n sections" / the page's note); the list
// from y 200 to 608: section headers 36 tall (surface-3, caption, not focusable), rows 44 (zebra per section, name at
// x 56, value at x 664, a 1 lpx border divider at x 640 on value rows, › at x 1232 on rows that open a page), only
// whole rows drawn; Scrollbar 1256, 204, 4, 400. Editing (UID-877): the focused row's value cell becomes the inset
// box (ListRow editing: 648, y+4, 600 × 36, accent border, ‹ ›, value body-strong).
//
// Rows: v1's registrations (1.60 rows and Sixteen's, UID-220) regrouped by category, as tables here (v2 has no
// settings registry), and for the pages whose rows are data (CHANNEL MAPPING: 16 tracks;
// MIDI PORTS: one group per port; LIBRARY LOCATIONS: one row per location) from the UtilityView. A value row binds a
// key of the host's ParamSource (the UTILITY settings of SettingsColumns.h, or a catalogue parameter); the composite
// SYNC SOURCE (midi.syncSource + midi.syncPort), the value lists of a parameter (MIDI OUT MODE (DIN) / (USB) of
// midi.portMode, PATTERN QUANTIZE's STEP / BAR / PATTERN of project.patternQuantize), PITCH RANGE (ribbon.pitchTop /
// ribbon.pitchBottom) and AUDIO INTERFACE (the view's options) are resolved here. A row whose key the ParamSource does
// not know is disabled and shows "—".
//
// Input: turn = row focus (headers and disabled rows skipped); SHIFT + turn = first row of the next / previous section
// (UID-170); push on a value = edit: turn = change, live for preferences (BACK restores the value), shown only for
// project values (written on commit, one undo step); push = commit; BACK = cancel (a LeaveGuard: BACK stays on the
// page). v1 opened a ListPopup for a list of more than eight values (UID-878); PITCH RANGE opens its popup by id
// (utility.touchStrip.pitchRange), the other long lists edit inline until the popup layer takes list requests. Push on
// a › row opens its page (the focus is remembered: BACK returns to that row, UID-879); on an action row asks the
// popup layer (Commands.md); on an info row does nothing. Touch: tap a row = focus; tap the focused row = push; in
// editing, tap ‹ / › = step, elsewhere = commit.
#include "gui/screens/utility/SettingsList.h"

#include "base/BarSelection.h"
#include "gui/screens/utility/Categories.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/popups/SourcePicker.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace gui::screens
{
namespace utility
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kSyncProDjLink = -1; // syncPorts_ of the PRO DJ LINK option (midi.syncSource 2)
constexpr int kSyncLink = -3;      // syncPorts_ of the ABLETON LINK option (midi.syncSource 4)
constexpr int kSyncAudioIn = -2;   // syncPorts_ of the AUDIO IN option (midi.syncSource 3, v2)
constexpr float kX = 16, kW = 1240, kTitleW = 1248, kListY = 200, kListBottom = 608, kRowH = 44, kHeaderH = 36;
constexpr float kValueX = 664, kDividerX = 640, kCellX = 648, kCellW = 600;
constexpr int kInlineMax = 8;  // UID-878: more values than this open a ListPopup
constexpr int kMaxPorts = 8;   // MIDI ports (DIN + USB on the unit; 8 is v1's)
constexpr int kUsbPort = 1;    // port 2 = USB (v1 core::midi::kUsbPort)
constexpr std::string_view kDash = "\xE2\x80\x94";

bool startsWith(std::string_view s, std::string_view p) noexcept
{
    return s.substr(0, p.size()) == p;
}

// ---- the pages' rows (v1 Utility.cpp / SubPages.cpp registrations, in their order keys' order) ----------------------
struct RowSpec
{
    enum class Kind : std::uint8_t
    {
        Value,
        Action,
        Info
    } kind;
    std::string_view label;
    std::string_view binds {}; // Value: the key ("id" or "id#scope", or a composite "settings.*")
    std::string_view opens {}; // Action: a screen id, or "action:<name>"
    std::string_view info {};  // Action / Info: the value source, or "needs:<condition>"
};
struct SectionSpec
{
    std::string_view title; // empty: no header
    std::span<const RowSpec> rows;
    bool unitAudio = false;
};
constexpr auto kValue = RowSpec::Kind::Value;
constexpr auto kAction = RowSpec::Kind::Action;
constexpr auto kInfo = RowSpec::Kind::Info;

// The category pages (Categories.h), regrouped from v1's PROJECT SETTING / MACHINE SETTING / SYSTEM / INFORMATION
// sections. Every v1 row is on exactly one page; a row's label drops the words its section header already says.
constexpr RowSpec kSequence[] = {
    {kValue, "PATTERN QUANTIZE", "settings.patternQuantize"},
    {kValue, "BAR MODE", "seq.barMode"},
    {kValue, "SEQUENCE FOLLOW", base::BarSelection::kFollowSetting},
    {kValue, "PAD STARTS SEQUENCE", "project.padStartsSequence"},
    {kValue, "PATTERN SWITCH", "scene.switchMode"},
    {kValue, "SCENE BPM", "scene.bpmPolicy"},
    {kValue, "SONG END", "arrangement.loop"},
    {kValue, "RESTART FX LFOS ON PLAY", "fx.restartLfoOnPlay"},
    {kValue, "MUTE / SOLO MEMORY", "seq.muteMemory"},
    {kValue, "REC INTO OFF LANE", "motion.recOffLane"},
};
constexpr RowSpec kMetronome[] = {
    {kValue, "MONITOR", "transport.metronomeMonitor"},
    {kValue, "VOLUME", "transport.metronomeVolume"},
    {kValue, "COUNT IN", "transport.preCount"},
};
constexpr SectionSpec kPlayback[] = {{"SEQUENCE", kSequence}, {"METRONOME", kMetronome}};

constexpr RowSpec kSyncRows[] = {
    {kValue, "SYNC SOURCE SELECT", "settings.syncSource"},
    // PRO DJ LINK's own settings (A p.72–73), listed while it is the SYNC SOURCE.
    {kValue, "MASTER PLAYER", "pdjl.master", {}, "needs:sync.pdjl"},
    {kValue, "PRO DJ LINK SYNC SETTING", "pdjl.syncMode", {}, "needs:sync.pdjl"},
    // AUDIO IN SOURCE (v2): the input AUDIO INPUT BPM and the AUDIO IN sync hear, whatever the SYNC SOURCE (push:
    // the SOURCE picker, inputs only). AUDIO IN OFFSET is listed while AUDIO IN is the SYNC SOURCE.
    {kAction, "AUDIO IN SOURCE", {}, "action:sync.audioSource", "sync.audioSource"},
    {kValue, "AUDIO IN OFFSET", "sync.audioOffset", {}, "needs:sync.audio"},
    {kValue, "LINK SETTING", "settings.linkStartStop", {}, "needs:sync.link"},
};
constexpr SectionSpec kSync[] = {{{}, kSyncRows}};

constexpr RowSpec kMidiIn[] = {
    {kValue, "CLOCK", "midi.in.clock"},
    {kValue, "START/STOP/CONTINUE", "midi.in.startStop"},
    {kValue, "NOTE/CC", "midi.in.noteCc"},
    {kAction, "CHANNEL MAPPING", {}, "utility.channelMapIn"},
    {kAction, "CHANNEL MAPPING RESET", {}, "action:reset.midiIn"},
    {kValue, "SONG POSITION", "midi.in.songPosition"},
};
constexpr RowSpec kMidiOut[] = {
    {kValue, "CLOCK", "midi.out.clock"},
    {kValue, "START/STOP/CONTINUE", "midi.out.startStop"},
    {kValue, "NOTE/CC", "midi.out.noteCc"},
    {kAction, "CHANNEL MAPPING RESET", {}, "action:reset.midiOut"},
    {kValue, "SONG POSITION", "midi.out.songPosition"},
    {kAction, "CHANNEL MAPPING", {}, "utility.channelMapOut"}, // MID-011, appended
    {kValue, "PROGRAM CHANGE", "midi.out.programScope"},
};
constexpr RowSpec kMidiConnections[] = {
    {kValue, "MIDI OUT MODE (DIN)", "settings.midiOutModeDin"},
    {kValue, "MIDI OUT MODE (USB)", "settings.midiOutModeUsb"},
    {kAction, "MIDI PORTS", {}, "utility.midiPorts", "midi.count"},
    {kAction, "CONTROLLERS", {}, "utility.controllers", "controllers"},
};
// The machine's own MIDI IN behaviour (not saved with the project).
constexpr RowSpec kMidiMachine[] = {
    {kValue, "MIDI IN TO MIDI TRACKS", "midi.inToMidiTracks"},
};
constexpr SectionSpec kMidi[] = {
    {"PROJECT SETTING (MIDI IN)", kMidiIn},
    {"PROJECT SETTING (MIDI OUT)", kMidiOut},
    {"PORTS", kMidiConnections},
    {"MACHINE SETTING", kMidiMachine},
};

constexpr RowSpec kPadRows[] = {
    {kValue, "CURVE", "pads.velocityCurve"},
    {kValue, "THRESHOLD", "pads.threshold"},
    {kValue, "SENSITIVITY", "pads.sensitivity"},
    {kValue, "MODE SELECT RESPONSE", "pads.modeSelectResponse"},
    {kValue, "TRACK MODE", "pads.trackMode"}, // own: STANDARD, or SILENT (the pads only select in TRACK mode)
    {kValue, "PAD/BUTTON BRIGHTNESS", "lamps.brightness"},
    {kValue, "MUTE LED BRIGHTNESS", "lamps.mutedBrightness"}, // own: how bright a muted pad stays (OFF = dark)
    {kValue, "MOTION STEP LEDS", "lamps.motionSteps"},
    {kAction, "AFTERTOUCH SETTING", {}, "utility.aftertouch"},
};
constexpr RowSpec kStripRows[] = {
    {kAction, "USER1 SETTING", {}, "utility.touchStrip.user1"},
    {kAction, "USER2 SETTING", {}, "utility.touchStrip.user2"},
    {kValue, "PITCH RANGE", "settings.pitchRange"},
    {kValue, "STRIP ACTS ON", "ribbon.applyTo"},
    {kValue, "REPEAT ZONES", "ribbon.repeatZones"},
    {kValue, "REPEAT PRIORITY", "ribbon.repeatPriority"},
    {kValue, "SCRATCH LAW", "ribbon.scratchLaw"},
};
// Own design (model/AftertouchLaw.h): how pad pressure feels; RELEASE is the project's (saved with it).
constexpr RowSpec kAftertouchFeelRows[] = {
    {kValue, "AT SENSITIVITY", "pads.atSensitivity"},
    {kValue, "AT CURVE", "pads.atCurve"},
    {kValue, "AT THRESHOLD", "pads.atThreshold"},
    {kValue, "AT ATTACK", "pads.atAttack"},
    {kValue, "AT RELEASE (PROJECT)", "ribbon.atRelease"},
};
constexpr SectionSpec kPads[] = {
    {"PADS", kPadRows}, {"TOUCH STRIP", kStripRows}, {"AFTERTOUCH FEEL", kAftertouchFeelRows}};

constexpr RowSpec kDisplayRows[] = {
    {kValue, "LCD BRIGHTNESS", "system.lcdBrightness", {}, "needs:backlight"},
    {kValue, "SCREEN SAVER", "system.screenSaver", {}, "needs:screen"},
    {kValue, "THEME", "ui.theme"},
    {kValue, "UI SCALE", "ui.scale"},
    {kValue, "AMP ENV AUTO ZOOM", "ui.envAutoZoom"},
    {kValue, "DSP USAGE", "ui.showDsp"},
    {kValue, "CPU TEMP", "ui.showCpuTemp", {}, "needs:temperature"}, // v2: where the platform reads a temperature
    {kValue, "WAVEFORM STYLE", "ui.waveStyle"},
    {kValue, "ANIMATED FX ICONS", "ui.fxIconAnim"},
    {kValue, "SCROLL NAMES", "ui.scrollNames"},
    {kValue, "TOUCH BUTTON RESPONSE", "ui.touchRelease"},
    {kAction, "TOUCH PANEL CALIBRATION", {}, "utility.touchCalibration", "needs:touchCalibration"},
};
constexpr SectionSpec kDisplay[] = {{{}, kDisplayRows}};

constexpr RowSpec kSystemRows[] = {
    {kValue, "AUTO STANDBY", "system.autoStandby", {}, "needs:standby"},
    {kValue, "RESUME", "project.resume"},
    {kValue, "AUTOSAVE", "settings.autosave"},
    {kAction, "LIBRARY LOCATIONS", {}, "utility.library", "library.count"},
    {kAction, "FILES", {}, "action:system.files", "needs:files"},
    {kValue, "TRASH AUTO-EMPTY", "files.trashAutoEmpty", {}, "needs:files"},
    {kAction, "KEYBOARD MAP", {}, "utility.keyboardMap", "needs:keyboard"},
    {kValue, "SIXTEEN EXTENSIONS", "ext.enabled"}, // lint-ok: v1's preference key of SIXTEEN EXTENSIONS
    {kAction, "EXIT TO BOOTMENU", {}, "action:system.exitBootmenu", "needs:bootmenu"},
};
constexpr SectionSpec kSystem[] = {{{}, kSystemRows}};

// INFORMATION (UI-328, UID-887): focusable, push does nothing.
constexpr RowSpec kInformation[] = {{kInfo, "Version No.", {}, {}, "version"},
                                   {kInfo, "DISK SPACE", {}, {}, "diskSpace"}};
constexpr SectionSpec kInfoPage[] = {{{}, kInformation}};
// The extension sections (EXTENSIONS, MIDI LEARN, v1 ext/ExtSettings.cpp) carry the feature flag ext.enabled, off by
// default: with SIXTEEN EXTENSIONS off they are empty and not shown (v1's plain UTILITY), so they are not listed here.

constexpr RowSpec kAllPorts[] = {
    {kValue, "CLOCK LOSS", "midi.clockLoss"},
    {kValue, "CLOCK WHILE STOPPED", "midi.clockWhileStopped"},
    {kValue, "OUTPUT LATENCY", "midi.outLatency"},
};
constexpr SectionSpec kMidiPorts[] = {{"ALL PORTS", kAllPorts}};

constexpr RowSpec kDevice[] = {
    {kValue, "AUDIO INTERFACE", "settings.audioInterface"},
    // The chosen interface (plan §8.5), listed while one is chosen.
    {kInfo, "INTERFACE STATE", {}, {}, "audio.usb.state"},
    {kInfo, "LATENCY", {}, {}, "audio.usb.latency"},
    {kInfo, "DRIFT", {}, {}, "audio.usb.drift"},
    {kInfo, "DROPS", {}, {}, "audio.usb.drops"},
    {kInfo, "USB ROUTING", {}, {}, "audio.usb.routing"},
    {kValue, "HYBRID", "audio.hybrid"},
    {kInfo, "DEVICE", {}, {}, "audio.device"},
    {kInfo, "SAMPLE RATE", {}, {}, "audio.format"},
    {kValue, "BUFFER SIZE", "audio.bufferSize"},
    {kInfo, "INPUT CHANNELS", {}, {}, "audio.inputs"},
    {kInfo, "FILTER", {}, {}, "audio.filter"},
    {kValue, "PARITY MODE", "audio.parityMode"},
    {kValue, "INPUT LATENCY", "live.inputLatency"},
    {kValue, "STRETCH ENGINE", "audio.stretchBackend"},
};
constexpr RowSpec kInternalAudio[] = {
    {kValue, "FILTER RETURN HEADROOM", "audio_filter_return_headroom"},
    {kValue, "PHONES / SEND HEADROOM", "audio_aux_headroom"},
    {kValue, "DSP HELPER", "dsp_threads"},
    {kValue, "ADAPTIVE DSP SPLIT", "dsp_adaptive"},
    {kValue, "PLAYBACK DITHER", "dither"},
    {kValue, "AUDIO DIAGNOSTICS", "audio_diagnostics"},
};
constexpr SectionSpec kInternalSection {"SP-16 AUDIO (AFTER RELAUNCH)", kInternalAudio, true};
constexpr RowSpec kSpante[] = {
    {kValue, "SPANTE 16 TRACKS", "spante.mode"},
    {kInfo, "DESTINATION", {}, {}, "spante.status"},
    {kValue, "MAC IP 1", "spante.ip1"},
    {kValue, "MAC IP 2", "spante.ip2"},
    {kValue, "MAC IP 3", "spante.ip3"},
    {kValue, "MAC IP 4", "spante.ip4"},
};
constexpr SectionSpec kNetworkSection {"NETWORK AUDIO", kSpante, true};
constexpr SectionSpec kAudioDevice[] = {{{}, kDevice}, kNetworkSection, kInternalSection};

constexpr RowSpec kPorts[] = {
    {kValue, "MAIN", "audio.out.main"},           {kValue, "ASSIGN 3/4", "audio.out.assign34"},
    {kValue, "ASSIGN 5/6", "audio.out.assign56"}, {kValue, "ASSIGN 7/8", "audio.out.assign78"},
    {kValue, "HEADPHONES", "audio.out.phones"},   {kValue, "AFS SEND", "audio.out.afsSend"},
    {kValue, "AFS RETURN", "audio.in.afsReturn"},
};
constexpr SectionSpec kOutputMap[] = {{{}, kPorts}};
// AUDIO: the AUDIO DEVICE and OUTPUT CHANNEL MAP rows on one page (both pages stay for a direct open).
constexpr SectionSpec kAudio[] = {{"DEVICE", kDevice}, {"OUTPUT CHANNEL MAP", kPorts}, kNetworkSection, kInternalSection};

std::span<const SectionSpec> categorySections(std::string_view page) noexcept
{
    if (page == "utility.playback")
        return kPlayback;
    if (page == "utility.sync")
        return kSync;
    if (page == "utility.midi")
        return kMidi;
    if (page == "utility.pads")
        return kPads;
    if (page == "utility.audio")
        return kAudio;
    if (page == "utility.display")
        return kDisplay;
    if (page == "utility.system")
        return kSystem;
    if (page == "utility.info")
        return kInfoPage;
    return {};
}

// MIDI OUT MODE (DIN) / (USB), manual 1.60 p.12 (midi.portMode: A = the DIN input "MIDI IN", B = USB IN).
struct ValueChoice
{
    int value;              // the parameter value
    std::string_view label; // what the row shows
};
constexpr ValueChoice kDinOutModes[] = {
    {0, "OUT"}, {1, "OUT+MIDI IN"}, {2, "OUT+USB IN"}, {3, "THRU (MIDI IN)"}, {4, "THRU (USB IN)"}};
constexpr ValueChoice kUsbOutModes[] = {{0, "OUT"}, {1, "OUT+MIDI IN"}};
// PATTERN QUANTIZE (UI-327): STEP / BAR / PATTERN of project.patternQuantize (OFF, STEP, BEAT, BAR, PATTERN); OFF and
// BEAT show as STEP (as v1's SceneSync mapped them).
constexpr ValueChoice kPatternQuantize[] = {{1, "STEP"}, {3, "BAR"}, {4, "PATTERN"}};
// PITCH RANGE (RIB-002): N Bipolar Semitones, N = 1…12, 24.
constexpr int kPitchOptions[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 24};
constexpr std::string_view kPitchRangePopup = "utility.touchStrip.pitchRange";

int legalPortMode(int port, int mode) noexcept // v1 core::midi::legalPortMode
{
    mode = std::clamp(mode, 0, 4);
    if (port != kUsbPort)
        return mode;
    return mode == 1 || mode == 3 ? 1 : 0;
}

// Values the project holds (saved with it, undoable: v1's ProjectSettings fields): written on commit, not while
// turning.
bool projectStored(std::string_view key) noexcept
{
    return startsWith(key, "midi.in.") || startsWith(key, "midi.out.") || startsWith(key, "project.patternQuantize") ||
           startsWith(key, "project.padStartsSequence") || startsWith(key, "ribbon.pitch") ||
           startsWith(key, "ribbon.atRelease");
}

// ---- rows -----------------------------------------------------------------------------------------------------------
struct Binding
{
    enum class Store : std::uint8_t
    {
        None,
        Param,     // a ParamSource key (+ scope)
        Choice,    // the value list `choices` of a ParamSource key
        Sync,      // SYNC SOURCE: midi.syncSource + midi.syncPort
        Pitch,     // PITCH RANGE: ribbon.pitchTop / ribbon.pitchBottom
        Interface  // AUDIO INTERFACE: the view's options, the preference "audio.interface"
    } store = Store::None;
    std::string key; // the ParamSource key ("midi.portMode")
    const ColumnSpec* spec = nullptr;
    std::uint16_t scope = 0;
    std::span<const ValueChoice> choices {};
};

struct SettingsRow
{
    enum class Kind : std::uint8_t
    {
        Header,
        Value,
        Action,
        Info
    } kind = Kind::Info;
    std::string label;
    Binding bind {};
    std::string opens;  // Action: the screen it opens
    std::string action; // Action without a screen: "reset.midiIn" / "reset.midiOut" / "library.add" /
                        // "library.remove:<path>"
    std::string info;   // Info / Action value source: "version", "diskSpace", "audio.device", … or a fixed "=…"
    std::string needs {}; // "sync.link": disabled unless SYNC SOURCE = LINK
    int track = 0;        // CHANNEL MAPPING: the track colour tick
};

Binding resolve(std::string_view binds, ParamSource& values)
{
    Binding b;
    if (binds.empty())
        return b;
    if (binds == "settings.midiOutModeDin" || binds == "settings.midiOutModeUsb")
    {
        const bool usb = binds == "settings.midiOutModeUsb";
        b.key = "midi.portMode";
        b.spec = values.spec(b.key);
        if (b.spec == nullptr)
            return b;
        b.store = Binding::Store::Choice;
        b.scope = static_cast<std::uint16_t>(usb ? kUsbPort : 0); // DIN = port 1, USB = port 2
        b.choices = usb ? std::span<const ValueChoice>(kUsbOutModes) : std::span<const ValueChoice>(kDinOutModes);
        return b;
    }
    if (binds == "settings.patternQuantize")
    {
        b.key = "project.patternQuantize";
        b.spec = values.spec(b.key);
        if (b.spec != nullptr)
        {
            b.store = Binding::Store::Choice;
            b.choices = kPatternQuantize;
        }
        return b;
    }
    if (binds == "settings.audioInterface")
    {
        b.store = Binding::Store::Interface;
        return b;
    }
    if (binds == "settings.syncSource")
    {
        b.key = "midi.syncSource";
        b.spec = values.spec(b.key);
        if (b.spec != nullptr && values.spec("midi.syncPort") != nullptr)
            b.store = Binding::Store::Sync;
        return b;
    }
    if (binds == "settings.pitchRange")
    {
        b.key = "ribbon.pitchTop";
        b.spec = values.spec(b.key);
        if (b.spec != nullptr && values.spec("ribbon.pitchBottom") != nullptr)
            b.store = Binding::Store::Pitch;
        return b;
    }
    std::string_view base = binds;
    if (const auto hash = binds.find('#'); hash != std::string_view::npos)
    {
        b.scope = static_cast<std::uint16_t>(std::atoi(std::string(binds.substr(hash + 1)).c_str()));
        base = binds.substr(0, hash);
    }
    b.key = std::string(base);
    b.spec = values.spec(base);
    if (b.spec != nullptr)
        b.store = Binding::Store::Param;
    return b; // None: shown disabled
}

SettingsRow valueRow(std::string label, std::string_view binds, ParamSource& values)
{
    SettingsRow r;
    r.kind = SettingsRow::Kind::Value;
    r.label = std::move(label);
    r.bind = resolve(binds, values);
    return r;
}

SettingsRow header(std::string label)
{
    SettingsRow r;
    r.kind = SettingsRow::Kind::Header;
    r.label = std::move(label);
    return r;
}

// midi.syncSource: 0 INTERNAL, 1 MIDI CLOCK, 2 PRO DJ LINK, 3 AUDIO IN, 4 ABLETON LINK (−1: no such setting).
int syncSourceValue(ParamSource& values)
{
    if (values.spec("midi.syncSource") == nullptr)
        return -1;
    return static_cast<int>(std::lround(values.get("midi.syncSource", 0)));
}

void addSections(std::span<const SectionSpec> sections, std::vector<SettingsRow>& out, ParamSource& values,
                 const UtilityView* view)
{
    for (const auto& s : sections)
    {
        if (s.unitAudio && (view == nullptr || ! view->unitAudio))
            continue;
        std::vector<SettingsRow> rows;
        for (const auto& spec : s.rows)
        {
            if (startsWith(spec.binds, "spante.ip") && view != nullptr &&
                (view->audioOverrides.contains("spante.mode") || values.get("spante.mode", 0) >= 0.5f))
                continue; // edit a complete destination only while the route is off
            if (spec.info == "needs:keyboard" && view != nullptr && ! view->keyboard)
                continue; // KEYBOARD MAP on a platform without a keyboard (the hardware)
            if (spec.info == "needs:backlight" && (view == nullptr || ! view->backlight))
                continue; // LCD BRIGHTNESS: only where the platform drives the backlight (the unit)
            if (spec.info == "needs:screen" && (view == nullptr || ! (view->backlight || view->standby)))
                continue; // SCREEN SAVER: the unit's (a desktop has its own)
            if (spec.info == "needs:standby" && (view == nullptr || ! view->standby))
                continue; // AUTO STANDBY: only where the platform has a standby (the unit)
            if (spec.info == "needs:touchCalibration" && (view == nullptr || ! view->touchCalibration))
                continue; // TOUCH PANEL CALIBRATION: the unit's touch panel (a desktop pointer needs none)
            if (spec.info == "needs:temperature" && (view == nullptr || ! view->temperature))
                continue; // CPU TEMP: only where the platform's sensor answered
            if (spec.info == "needs:bootmenu" && (view == nullptr || ! view->bootmenu))
                continue; // EXIT TO BOOTMENU: only when launched from the bootmenu
            if (startsWith(spec.info, "audio.usb.") && (view == nullptr || view->interfaceState.empty()))
                continue; // the interface rows: only while an interface is chosen
            if (spec.info == "needs:sync.pdjl" && syncSourceValue(values) != 2)
                continue;
            if (spec.info == "needs:sync.audio" && syncSourceValue(values) != 3)
                continue;
            if (spec.info == "needs:files" && (view == nullptr || ! view->files))
                continue;
            SettingsRow r;
            r.label = std::string(spec.label);
            if (s.unitAudio)
            {
                const auto it = view->audioOverrides.find(spec.binds);
                if (it != view->audioOverrides.end())
                {
                    r.kind = SettingsRow::Kind::Info;
                    const auto& value = it->second;
                    r.info = "=CONFIG " + (value == "1" ? "ON" : value == "0" ? "OFF" : value);
                    rows.push_back(std::move(r));
                    continue;
                }
            }
            switch (spec.kind)
            {
            case RowSpec::Kind::Value:
                r.kind = SettingsRow::Kind::Value;
                r.bind = resolve(spec.binds, values);
                if (spec.info == "needs:sync.link")
                    r.needs = "sync.link";
                break;
            case RowSpec::Kind::Action:
                r.kind = SettingsRow::Kind::Action;
                if (startsWith(spec.opens, "action:"))
                    r.action = std::string(spec.opens.substr(7));
                else
                    r.opens = std::string(spec.opens);
                if (! startsWith(spec.info, "needs:")) // a condition, not a value to show
                    r.info = std::string(spec.info);
                break;
            case RowSpec::Kind::Info:
                r.kind = SettingsRow::Kind::Info;
                r.info = std::string(spec.info);
                break;
            }
            rows.push_back(std::move(r));
        }
        if (rows.empty())
            continue;
        if (! s.title.empty())
            out.push_back(header(std::string(s.title)));
        for (auto& r : rows)
            out.push_back(std::move(r));
    }
}

// The rows of a page (a category or a sub-page), headers included.
std::vector<SettingsRow> buildRows(std::string_view page, ParamSource& values, const UtilityView* view)
{
    std::vector<SettingsRow> out;
    if (page == "utility.channelMapIn" || page == "utility.channelMapOut")
    {
        const bool in = page == "utility.channelMapIn";
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto r = valueRow("TRACK " + std::to_string(t + 1), in ? "midi.in.channel" : "midi.out.channel", values);
            r.bind.scope = static_cast<std::uint16_t>(t);
            r.track = t + 1;
            out.push_back(std::move(r));
        }
        return out;
    }
    if (page == "utility.midiPorts")
    {
        addSections(kMidiPorts, out, values, view);
        const auto ports =
            view != nullptr ? std::span<const std::string>(view->midiPorts) : std::span<const std::string>();
        if (ports.empty())
        {
            SettingsRow r;
            r.kind = SettingsRow::Kind::Info;
            r.label = "NO MIDI PORT";
            r.info = "=connect a MIDI device";
            out.push_back(header("PORTS"));
            out.push_back(std::move(r));
        }
        for (std::size_t p = 0; p < ports.size() && p < static_cast<std::size_t>(kMaxPorts); ++p)
        {
            const auto n = std::to_string(p);
            out.push_back(header(ports[p].empty() ? "PORT " + std::to_string(p + 1) : ports[p]));
            out.push_back(valueRow("IN", "midi.portIn#" + n, values));
            // DIN and USB: MACHINE SETTING's MIDI OUT MODE rows (the manual's values); further ports: every mode.
            out.push_back(valueRow("OUT MODE",
                                   p == 0   ? std::string("settings.midiOutModeDin")
                                   : p == 1 ? std::string("settings.midiOutModeUsb")
                                            : "midi.portMode#" + n,
                                   values));
            out.push_back(valueRow("CLOCK OFFSET", "midi.portOffset#" + n, values));
        }
        return out;
    }
    if (page == "utility.library")
    {
        int n = 0;
        if (view != nullptr)
            for (const auto& l : view->libraryLocations)
            {
                SettingsRow r;
                r.label = n == 0 ? std::string("LIBRARY ROOT")
                                 : (l.label.empty() ? "LOCATION " + std::to_string(n) : l.label);
                r.info = "=" + l.path;
                if (l.removable)
                {
                    r.kind = SettingsRow::Kind::Action;
                    r.action = "library.remove:" + l.path;
                }
                else
                    r.kind = SettingsRow::Kind::Info;
                out.push_back(std::move(r));
                ++n;
            }
        if (n == 0)
        {
            SettingsRow r;
            r.kind = SettingsRow::Kind::Info;
            r.label = "LIBRARY ROOT";
            r.info = "=" + std::string(kDash);
            out.push_back(std::move(r));
        }
        // Extra locations of the preference list that the view did not list (not mounted now).
        if (view != nullptr)
            for (const auto& path : view->savedLocations)
                if (std::none_of(view->libraryLocations.begin(), view->libraryLocations.end(),
                                 [&](const LibraryLocation& l) { return l.path == path; }))
                {
                    SettingsRow r;
                    r.kind = SettingsRow::Kind::Action;
                    r.label = "LOCATION " + std::to_string(n++);
                    r.info = "=" + path;
                    r.action = "library.remove:" + path;
                    out.push_back(std::move(r));
                }
        SettingsRow add;
        add.kind = SettingsRow::Kind::Action;
        add.label = "ADD LOCATION\xE2\x80\xA6";
        add.action = "library.add";
        out.push_back(std::move(add));
        return out;
    }
    if (page == "utility.audioDevice")
        addSections(kAudioDevice, out, values, view);
    else if (page == "utility.outputMap")
        addSections(kOutputMap, out, values, view);
    else
        addSections(categorySections(page), out, values, view);
    return out;
}

std::string_view pageNote(std::string_view page)
{
    if (page == "utility.channelMapIn")
        return "track \xE2\x86\x90 receive channel";
    if (page == "utility.channelMapOut")
        return "track \xE2\x86\x92 send channel";
    if (page == "utility.outputMap")
        return "interface channel pairs";
    return {};
}

// ---- the remembered focus (UI-009, UID-879), per host and page ------------------------------------------------------
std::map<std::pair<const void*, std::string>, int>& memory()
{
    static std::map<std::pair<const void*, std::string>, int> m; // rt-ok: message thread
    return m;
}

class SettingsBody final : public Widget, public LeaveGuard
{
public:
    SettingsBody(const ScreenSpec& screen, const BodyArgs& a) : host_(a.host), page_(screen.id), title_(screen.title)
    {
        if (host_ == nullptr)
            return;
        rows_ = buildRows(page_, host_->values(), view());
        numberRows();
        makeSyncOptions();
        if (isCategory(page_))
            for (const auto& r : rows_)
                settings_ += r.kind == SettingsRow::Kind::Header ? 0 : 1;
        focus_ = next(-1, 1);
        if (auto it = memory().find({host_, page_}); it != memory().end() && focusable(it->second))
            focus_ = it->second; // BACK from a sub-page lands on the row that opened it (UID-879)
        if (focus_ < 0)
            focus_ = 0;
        scroll();
    }
    ~SettingsBody() override
    {
        if (host_ != nullptr)
            memory()[{host_, page_}] = focus_;
    }

    RectF bounds() const noexcept override { return {kX, L::contentTop, kTitleW, L::contentH}; }
    bool dirty(double) const override
    {
        const auto* v = view();
        // DISK SPACE arrives from a worker; the interface's LATENCY / DRIFT / DROPS change while it runs.
        return v != nullptr &&
               (v->diskBytes != drawnDisk_ || liveText(*v) != drawnLive_ || v->noteTracks != drawnNoteTracks_);
    }
    static std::string liveText(const UtilityView& v)
    {
        return v.interfaceState + v.interfaceLatency + v.interfaceDrift + v.interfaceDrops + v.interfaceRouting;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        if (const auto* v = view())
        {
            drawnDisk_ = v->diskBytes;
            drawnLive_ = liveText(*v);
            drawnNoteTracks_ = v->noteTracks;
        }
        // PanelTitle (project.md): the page name; right: "n settings" (a category) or the page's note. The name and the
        // values are set in Value in every theme; SP-16 CLASSIC's title band is in the accent wash (others: surface-2).
        const auto titleFill = p.classic && ! p.driftos ? p.accentWeak : p.surface2;
        dl.fill({kX, 152, kTitleW, 48}, titleFill, p.classic ? 1 : tk::radiusM);
        dl.fill({kX, 192, kTitleW, 8}, titleFill);
        draw::hline(dl, kX, kX + kTitleW, 200, p.border);
        dl.text(kX + 24, CapMid{176}, Align::Left, TextStyleId::Value, p.text1, title_);
        if (isCategory(page_))
            note_.format("%d setting%s", settings_, settings_ == 1 ? "" : "s");
        else
            note_.set(pageNote(page_));
        dl.text(kX + kTitleW - 24, CapMid{176}, Align::Right, TextStyleId::Body, p.text2, note_.view());
        float y = kListY;
        int shown = 0;
        for (int i = first_; i < static_cast<int>(rows_.size()); ++i)
        {
            const auto& row = rows_[static_cast<std::size_t>(i)];
            const bool head = row.kind == SettingsRow::Kind::Header;
            const float h = head ? kHeaderH : kRowH;
            if (y + h > kListBottom + 0.5f)
                break;
            const RectF r {kX, y, kW, h};
            ListRowModel m;
            m.label = row.label;
            m.header = head;
            m.zebra = zebra_[static_cast<std::size_t>(i)]; // per section, so a row keeps its fill while scrolling
            m.focused = i == focus_;
            m.disabled = ! head && ! available(row);
            m.opens = row.kind == SettingsRow::Kind::Action && ! row.opens.empty();
            m.labelX = 40;
            m.valueX = kCellX + 8 - kX; // the editing cell starts 8 lpx before this (x 648)
            const bool editingHere = editing_ && i == focus_;
            const float setting = editingHere ? editValue_ : (head ? 0 : currentValue(row));
            const auto formatValue = [&] {
                return valueText(row, setting, valueBuffer_.data(), static_cast<int>(valueBuffer_.size()));
            };
            const int len = head ? 0 : std::max(0, formatValue());
            if (len >= static_cast<int>(valueBuffer_.size()))
            {
                valueBuffer_.resize(static_cast<std::size_t>(len) + 1);
                formatValue();
            }
            const std::string_view value(valueBuffer_.data(), static_cast<std::size_t>(len));
            char senderText[32]{};
            std::string_view warning;
            if (! head && experimental(row, setting))
                warning = "EXPERIMENTAL";
            else if (const int sender = head ? 0 : sendsHere(row, setting); sender > 0)
            {
                std::snprintf(senderText, sizeof senderText, "TRACK %d SENDS HERE", sender);
                warning = senderText;
            }
            if (! warning.empty())
                m.trailingValueWidth = 16 + (ctx.measure ? ctx.measure(TextStyleId::Caption, warning)
                                                         : 12.0f * static_cast<float>(warning.size()));
            m.scrollValue = true;
            if (editingHere)
            {
                m.editing = true;
                m.value = value;
            }
            ListRow::draw(dl, ctx, r, m);
            if (p.driftos && ! m.focused && ! editingHere && ! value.empty()) // the value sits in a darker cell
                dl.fill({kDividerX + 1, y + 1, r.right() - kDividerX - 2, h - 3}, theme::withOpacity(p.bg, 0.28f));
            if (row.kind == SettingsRow::Kind::Value || row.kind == SettingsRow::Kind::Info)
                if (! editingHere)
                    draw::vline(dl, kDividerX, y + 8, y + h - 8, p.border);
            if (! editingHere && ! value.empty())
                ListRow::drawValue(dl, ctx, kValueX, r.right() - (m.opens ? 48 : 24) - m.trailingValueWidth, y + h / 2,
                                   TextStyleId::Value,
                                   m.disabled ? p.text3 : (m.focused ? p.text1 : p.text2), value, m.focused);
            if (! warning.empty())
                dl.text(r.right() - (editingHere ? 44 : 24), CapMid{y + h / 2}, Align::Right, TextStyleId::Caption,
                        p.warn, warning);
            if (row.track > 0) // the track's PAD COLOR
                dl.fill({kX + 24, y + 12, 4, 20}, theme::trackColour(p, padColour(*host_, row.track)), 2);
            y += h;
            ++shown;
        }
        ScrollbarModel sm;
        sm.total = static_cast<float>(rows_.size());
        sm.visible = static_cast<float>(shown);
        sm.first = static_cast<float>(first_);
        Scrollbar::draw(dl, ctx, {1256, 204, 4, 400}, sm);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        const bool shift = host_->state().shift;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (editing_)
                editTurn(e.value, shift);
            else if (shift)
                jumpSection(e.value);
            else
                moveFocus(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (editing_)
                editCommit();
            else
                push();
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            if (editing_)
            {
                editTouch(touch::x(e), touch::y(e));
                return true;
            }
            const int i = rowAt(touch::y(e));
            if (i < 0 || ! focusable(i))
                return false;
            if (i == focus_)
                push(); // a tap on the focused row = push (on its value: enter editing)
            else
            {
                focusRow(i);
                scroll();
            }
            return true;
        }
        return false;
    }

    // LeaveGuard: BACK while editing cancels the edit and stays (v1's EditCapture took BACK); HOME / another screen
    // cancels it and leaves.
    bool mayLeave(std::string_view target) override
    {
        if (! editing_)
            return true;
        editCancel();
        return ! target.empty();
    }

private:
    const UtilityView* view() const { return host_ != nullptr ? host_->viewAs<UtilityView>(kUtilityView) : nullptr; }
    ParamSource& values() const { return host_->values(); }
    // The EXPERIMENTAL tag (v2) at the right of the value, in the warning colour, also while the value is edited:
    // SYNC SOURCE SELECT on AUDIO IN, an external AUDIO INTERFACE, HYBRID on.
    bool experimental(const SettingsRow& row, float v) const
    {
        if (row.kind != SettingsRow::Kind::Value)
            return false;
        const int o = static_cast<int>(std::lround(v));
        switch (row.bind.store)
        {
        case Binding::Store::Sync:
            return o >= 0 && o < static_cast<int>(syncPorts_.size()) &&
                   syncPorts_[static_cast<std::size_t>(o)] == kSyncAudioIn;
        case Binding::Store::Interface: return o != 0;
        default: return o != 0 && row.bind.key == "audio.hybrid";
        }
    }
    // CHANNEL MAPPING (MIDI IN), the rule follows tristantinus's SP-16 APP (its own design): a track listening on the
    // channel another track sends MIDI / AS-1 notes on gets that track's number (1–16; 0 = none, OFF never warns).
    // The track's own OUT channel does not count: what it sends and gets back is the feedback guard's (MidiStage).
    int sendsHere(const SettingsRow& row, float v) const
    {
        const auto* view = this->view();
        if (view == nullptr || view->noteTracks == 0 || row.kind != SettingsRow::Kind::Value ||
            row.bind.key != "midi.in.channel")
            return 0;
        const int channel = static_cast<int>(std::lround(v));
        if (channel <= 0)
            return 0;
        for (int m = 0; m < base::kTracks; ++m)
        {
            if (m == row.bind.scope || (view->noteTracks >> m & 1u) == 0)
                continue;
            const float out = values().get("midi.out.channel", static_cast<std::uint16_t>(m));
            if (static_cast<int>(std::lround(out)) == channel)
                return m + 1;
        }
        return 0;
    }
    // AUDIO IN SOURCE's code (L+R summed is not offered to an input tap: LINE IN).
    int audioInSource() const
    {
        if (values().spec("sync.audioSource") == nullptr)
            return popups::kSourceLine;
        const int code = popups::clampSource(static_cast<int>(std::lround(values().get("sync.audioSource", 0))));
        return code == popups::kSourceLineSum ? popups::kSourceLine : code;
    }

    // SYNC SOURCE SELECT (manual 1.60 p.13): INTERNAL / PRO DJ LINK / AUDIO IN / DIN MIDI / USB MIDI whatever is
    // connected (SYNC PORT 1 = DIN, 2 = USB), then any further port by name (ours), and a SYNC PORT saved for a port
    // that is not there now. PRO DJ LINK (midi.syncSource 2) and AUDIO IN (3, v2: the beat of the monitored input)
    // are offered where the setting has those values, as is ABLETON LINK (4).
    void makeSyncOptions()
    {
        syncOptions_ = {"INTERNAL"};
        syncPorts_ = {0};
        if (const auto* spec = values().spec("midi.syncSource"); spec != nullptr && spec->maxValue >= 2)
        {
            syncOptions_.push_back("PRO DJ LINK");
            syncPorts_.push_back(kSyncProDjLink);
        }
        if (const auto* spec = values().spec("midi.syncSource"); spec != nullptr && spec->maxValue >= 3)
        {
            syncOptions_.push_back("AUDIO IN");
            syncPorts_.push_back(kSyncAudioIn);
        }
        if (const auto* spec = values().spec("midi.syncSource"); spec != nullptr && spec->maxValue >= 4)
        {
            syncOptions_.push_back("ABLETON LINK");
            syncPorts_.push_back(kSyncLink);
        }
        for (int p = 1; p <= 2; ++p)
        {
            syncOptions_.push_back(p == 1 ? "DIN MIDI" : "USB MIDI");
            syncPorts_.push_back(p);
        }
        const auto* v = view();
        int saved = 0;
        if (values().spec("midi.syncPort") != nullptr)
            saved = static_cast<int>(std::lround(values().get("midi.syncPort", 0)));
        for (int p = 3; p <= kMaxPorts; ++p)
        {
            const auto i = static_cast<std::size_t>(p - 1);
            const bool named = v != nullptr && i < v->midiPorts.size() && ! v->midiPorts[i].empty();
            if (! named && p != saved)
                continue;
            syncOptions_.push_back("MIDI CLOCK (" + (named ? v->midiPorts[i] : "PORT " + std::to_string(p)) + ")");
            syncPorts_.push_back(p);
        }
    }

    // AUDIO INTERFACE (external USB audio interface plan §4.1): INTERNAL, the connected interfaces by name, and the
    // saved one when it is not connected.
    int interfaceCount() const
    {
        const auto* v = view();
        if (v == nullptr || v->interfaces.empty())
            return 1;
        return static_cast<int>(v->interfaces.size()) + (v->interfaces.front().key.empty() ? 0 : 1);
    }
    std::string_view interfaceLabel(int i) const
    {
        const auto* v = view();
        if (v == nullptr || v->interfaces.empty())
            return "INTERNAL";
        const int offset = v->interfaces.front().key.empty() ? 0 : 1;
        if (i < offset)
            return "INTERNAL";
        const int last = static_cast<int>(v->interfaces.size()) - 1;
        return v->interfaces[static_cast<std::size_t>(std::clamp(i - offset, 0, last))].label;
    }
    int interfaceIndex() const
    {
        const auto* v = view();
        if (v == nullptr || v->interfaces.empty())
            return 0;
        const int offset = v->interfaces.front().key.empty() ? 0 : 1;
        for (std::size_t i = 0; i < v->interfaces.size(); ++i)
            if (v->interfaces[i].key == v->interfaceKey)
                return static_cast<int>(i) + offset;
        return 0;
    }

    bool available(const SettingsRow& row) const
    {
        switch (row.kind)
        {
        case SettingsRow::Kind::Header:
            return false;
        case SettingsRow::Kind::Info:
            return true;
        case SettingsRow::Kind::Action:
            return ! row.opens.empty() || ! row.action.empty();
        case SettingsRow::Kind::Value:
            if (row.bind.store == Binding::Store::Interface)
                return true;
            if (row.bind.store == Binding::Store::None || row.bind.spec == nullptr)
                return false;
            if (row.needs == "sync.link")
                return syncSourceValue(values()) == 4;
            return true;
        }
        return false;
    }
    bool focusable(int i) const
    {
        if (i < 0 || i >= static_cast<int>(rows_.size()))
            return false;
        return available(rows_[static_cast<std::size_t>(i)]);
    }

    // PITCH RANGE: the option of a symmetric ±N range, −1 for an asymmetric one (an imported project).
    int pitchOption() const
    {
        const long top = std::lround(values().get("ribbon.pitchTop", 0));
        const long bottom = std::lround(values().get("ribbon.pitchBottom", 0));
        if (top != -bottom || top % 100 != 0)
            return -1;
        for (int i = 0; i < static_cast<int>(std::size(kPitchOptions)); ++i)
            if (kPitchOptions[i] * 100 == top)
                return i;
        return -1;
    }

    float currentValue(const SettingsRow& row) const
    {
        const auto& b = row.bind;
        switch (b.store)
        {
        case Binding::Store::None:
            return 0;
        case Binding::Store::Interface:
            return static_cast<float>(interfaceIndex());
        case Binding::Store::Param:
            return values().get(b.key, b.scope);
        case Binding::Store::Pitch:
            return static_cast<float>(pitchOption());
        case Binding::Store::Choice:
        {
            int v = static_cast<int>(std::lround(values().get(b.key, b.scope)));
            if (b.key == "midi.portMode") // a value the port cannot take shows as what it means
                v = legalPortMode(b.scope, v);
            for (std::size_t o = 0; o < b.choices.size(); ++o)
                if (b.choices[o].value == v)
                    return static_cast<float>(o);
            return 0;
        }
        case Binding::Store::Sync:
        {
            const float source = values().get(b.key, 0);
            if (source < 0.5f)
                return 0;
            const int pi = source > 3.5f   ? kSyncLink
                           : source > 2.5f ? kSyncAudioIn
                           : source > 1.5f ? kSyncProDjLink
                                           : static_cast<int>(std::lround(values().get("midi.syncPort", 0)));
            const auto it = std::find(syncPorts_.begin(), syncPorts_.end(), pi);
            return it != syncPorts_.end() ? static_cast<float>(it - syncPorts_.begin()) : 1.0f;
        }
        }
        return 0;
    }

    int optionCount(const SettingsRow& row) const
    {
        const auto& b = row.bind;
        switch (b.store)
        {
        case Binding::Store::Sync:
            return static_cast<int>(syncOptions_.size());
        case Binding::Store::Interface:
            return interfaceCount();
        case Binding::Store::Choice:
            return static_cast<int>(b.choices.size());
        case Binding::Store::Pitch:
            return static_cast<int>(std::size(kPitchOptions));
        case Binding::Store::Param:
        {
            const bool list = b.spec->kind == ColumnSpec::Kind::Enum || b.spec->kind == ColumnSpec::Kind::Bool ||
                              b.key == "midi.in.channel" || b.key == "midi.out.channel";
            return list ? static_cast<int>(std::lround(b.spec->maxValue - b.spec->minValue)) + 1 : 0;
        }
        case Binding::Store::None:
            break;
        }
        return 0;
    }

    float stepValue(const SettingsRow& row, float v, int detents, bool fine) const
    {
        const auto& b = row.bind;
        if (b.store == Binding::Store::Param)
            return b.spec->step(v, detents, fine);
        if (b.store == Binding::Store::Pitch && v < 0)
            v = 0; // an imported asymmetric range: the first turn lands on ±2 (option 1)
        return static_cast<float>(std::clamp(static_cast<int>(std::lround(v)) + detents, 0, optionCount(row) - 1));
    }

    int valueText(const SettingsRow& row, float v, char* buf, int n) const
    {
        buf[0] = 0;
        const auto size = static_cast<std::size_t>(n);
        if (row.kind == SettingsRow::Kind::Info || row.kind == SettingsRow::Kind::Action)
            return infoText(row.info, buf, n);
        if (row.kind != SettingsRow::Kind::Value)
            return 0;
        const auto& b = row.bind;
        auto put = [&](std::string_view s) {
            return std::snprintf(buf, size, "%.*s", static_cast<int>(s.size()), s.data());
        };
        switch (b.store)
        {
        case Binding::Store::Interface:
            return put(interfaceLabel(static_cast<int>(std::lround(v))));
        case Binding::Store::None:
            return put(kDash);
        case Binding::Store::Sync:
        {
            const auto i = static_cast<std::size_t>(
                std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(syncOptions_.size()) - 1));
            return put(syncOptions_[i]);
        }
        case Binding::Store::Choice:
        {
            const int last = static_cast<int>(b.choices.size()) - 1;
            return put(b.choices[static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, last))].label);
        }
        case Binding::Store::Pitch:
        {
            const int o = static_cast<int>(std::lround(v));
            if (o >= 0)
            {
                const int semis = kPitchOptions[std::clamp(o, 0, static_cast<int>(std::size(kPitchOptions)) - 1)];
                return std::snprintf(buf, size, semis == 1 ? "%d Bipolar Semitone" : "%d Bipolar Semitones", semis);
            }
            // An imported asymmetric range (utility.md): "−200 / +700 cents".
            return std::snprintf(buf, size, "\xE2\x88\x92%ld / +%ld cents",
                                 -std::lround(values().get("ribbon.pitchBottom", 0)),
                                 std::lround(values().get("ribbon.pitchTop", 0)));
        }
        case Binding::Store::Param:
            return std::max(0, b.spec->formatValue(v, buf, n));
        }
        return 0;
    }

    int infoText(const std::string& source, char* buf, int n) const
    {
        const auto size = static_cast<std::size_t>(n);
        const auto* v = view();
        auto put = [&](std::string_view s) {
            if (s.empty())
                s = kDash;
            return std::snprintf(buf, size, "%.*s", static_cast<int>(s.size()), s.data());
        };
        if (source.empty())
            return 0;
        if (source[0] == '=')
            return put(std::string_view(source).substr(1));
        if (source == "version")
            return put(v != nullptr ? std::string_view(v->version) : std::string_view());
        if (source == "diskSpace") // "212.4 GB", "850 MB", "—"
        {
            const double bytes = v != nullptr ? v->diskBytes : -1;
            if (bytes < 0)
                return put(kDash);
            return bytes >= 1e9 ? std::snprintf(buf, size, "%.1f GB", bytes / 1e9)
                                : std::snprintf(buf, size, "%.0f MB", bytes / 1e6);
        }
        if (source == "spante.status")
            return put(v != nullptr ? std::string_view(v->spanteStatus) : std::string_view());
        if (source == "audio.device")
            return put(v != nullptr ? std::string_view(v->audioDevice) : std::string_view());
        if (source == "audio.format")
            return put(v != nullptr ? std::string_view(v->audioFormat) : std::string_view());
        if (source == "audio.inputs")
            return put(v != nullptr ? std::string_view(v->inputs) : std::string_view());
        if (source == "audio.filter")
            return put(v != nullptr ? std::string_view(v->filter) : std::string_view());
        if (source == "audio.usb.state")
            return put(v != nullptr ? std::string_view(v->interfaceState) : std::string_view());
        if (source == "audio.usb.latency")
            return put(v != nullptr ? std::string_view(v->interfaceLatency) : std::string_view());
        if (source == "audio.usb.drift")
            return put(v != nullptr ? std::string_view(v->interfaceDrift) : std::string_view());
        if (source == "audio.usb.drops")
            return put(v != nullptr ? std::string_view(v->interfaceDrops) : std::string_view());
        if (source == "audio.usb.routing")
            return put(v != nullptr ? std::string_view(v->interfaceRouting) : std::string_view());
        if (source == "sync.audioSource") // "LINE IN", "USB 3/4 · Scarlett 8i6 USB", "… (NOT CONNECTED)"
        {
            const int code = audioInSource();
            const auto* inputs = host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView);
            char shortText[24];
            popups::sourceShort(code, shortText, sizeof shortText, popups::SourceUse::Monitor);
            const bool usb = popups::decodeSource(code).usb;
            const bool present = popups::sourcePresent(inputs, code, popups::SourceUse::Monitor);
            const std::string_view device = usb && inputs != nullptr ? std::string_view(inputs->interfaceName) : "";
            return std::snprintf(buf, size, "%s%s%.*s%s", shortText, device.empty() ? "" : " \xC2\xB7 ",
                                 static_cast<int>(device.size()), device.data(), present ? "" : " (NOT CONNECTED)");
        }
        if (source == "controllers")
        {
            const int c = v != nullptr ? v->controllers : -1;
            return c < 0 ? put(kDash) : std::snprintf(buf, size, "%d connected", c);
        }
        if (source == "library.count")
        {
            const auto l = v != nullptr ? v->libraryLocations.size() : 0;
            return std::snprintf(buf, size, "%zu location%s", l, l == 1 ? "" : "s");
        }
        if (source == "midi.count")
        {
            const auto l = v != nullptr ? v->midiPorts.size() : 0;
            return std::snprintf(buf, size, "%zu port%s", l, l == 1 ? "" : "s");
        }
        return 0;
    }

    void write(const SettingsRow& row, float v)
    {
        const auto& b = row.bind;
        switch (b.store)
        {
        case Binding::Store::None:
            return;
        case Binding::Store::Interface: // the app switches the device (an option not connected falls back to INTERNAL)
            host_->command(
                {"audio.selectInterface", std::clamp(static_cast<int>(std::lround(v)), 0, interfaceCount() - 1)});
            rows_ = buildRows(page_, values(), view()); // the interface's rows follow the choice (after this row)
            numberRows();
            return;
        case Binding::Store::Pitch:
        {
            const int last = static_cast<int>(std::size(kPitchOptions)) - 1;
            const int o = std::clamp(static_cast<int>(std::lround(v)), 0, last);
            const float cents = static_cast<float>(kPitchOptions[o] * 100);
            values().set("ribbon.pitchTop", 0, cents);
            values().set("ribbon.pitchBottom", 0, -cents);
            return;
        }
        case Binding::Store::Param:
            values().set(b.key, b.scope, b.spec->clamp(v));
            if (b.key == "ui.theme") // UID-051: the palette follows at once
                host_->state().skin = theme::skinFromPreference(b.spec->clamp(v));
            return;
        case Binding::Store::Choice:
        {
            const auto o = static_cast<std::size_t>(
                std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(b.choices.size()) - 1));
            values().set(b.key, b.scope, static_cast<float>(b.choices[o].value));
            return;
        }
        case Binding::Store::Sync:
        {
            const int option = static_cast<int>(std::lround(v));
            const int port = option > 0 && option < static_cast<int>(syncPorts_.size())
                                 ? syncPorts_[static_cast<std::size_t>(option)]
                                 : 0;
            const float was = values().get(b.key, 0);
            const float source = port == kSyncLink        ? 4.0f
                                 : port == kSyncAudioIn ? 3.0f
                                 : port == kSyncProDjLink ? 2.0f
                                 : port > 0               ? 1.0f
                                                          : 0.0f;
            values().set(b.key, 0, source);
            if (port > 0)
                values().set("midi.syncPort", 0, static_cast<float>(port));
            if ((was > 1.5f || source > 1.5f) && std::lround(was) != std::lround(source))
            {
                rows_ = buildRows(page_, values(), view()); // PRO DJ LINK's / AUDIO IN's rows follow (after this row)
                numberRows();
            }
            return;
        }
        }
    }
    // Shown only while turning, written on commit (project values: one undo step; AUDIO INTERFACE: one switch).
    static bool commitOnly(const SettingsRow& row) noexcept
    {
        return row.bind.store == Binding::Store::Interface || row.bind.store == Binding::Store::Pitch ||
               projectStored(row.bind.key);
    }

    // ---- editing ----
    void editTurn(int detents, bool fine)
    {
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        editValue_ = stepValue(row, editValue_, detents, fine);
        host_->restartTextScroll();
        if (! commitOnly(row))
            write(row, editValue_); // live preview (BACK restores)
    }
    void editCommit()
    {
        editing_ = false;
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        if (editValue_ != savedValue_ || ! commitOnly(row))
            write(row, editValue_);
    }
    void editCancel()
    {
        editing_ = false;
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        if (! commitOnly(row))
            write(row, savedValue_);
    }
    // A touch while editing: ‹ / › step, anywhere else commits.
    void editTouch(float x, float y)
    {
        const int i = rowAt(y);
        if (i == focus_ && x >= kCellX && x < kCellX + 40)
            editTurn(-1, false);
        else if (i == focus_ && x >= kCellX + kCellW - 40 && x < kCellX + kCellW)
            editTurn(1, false);
        else
            editCommit();
    }

    // ---- navigation ----
    int next(int from, int dir) const
    {
        for (int i = from + dir; i >= 0 && i < static_cast<int>(rows_.size()); i += dir)
            if (focusable(i))
                return i;
        return -1;
    }
    void focusRow(int row)
    {
        if (focus_ != row)
            host_->restartTextScroll();
        focus_ = row;
    }
    void moveFocus(int detents)
    {
        const int dir = detents > 0 ? 1 : -1;
        for (int k = 0; k < std::abs(detents); ++k)
        {
            const int n = next(focus_, dir);
            if (n < 0)
                break;
            focusRow(n);
        }
        scroll();
    }
    bool isHeader(int i) const { return rows_[static_cast<std::size_t>(i)].kind == SettingsRow::Kind::Header; }
    void jumpSection(int detents)
    {
        // The first focusable row of the next (previous) section.
        const int dir = detents > 0 ? 1 : -1;
        for (int k = 0; k < std::abs(detents); ++k)
        {
            int h = focus_;
            if (dir < 0)
            {
                // the header of the focused row's section, then the one before it
                while (h >= 0 && ! isHeader(h))
                    --h;
                if (next(h, 1) != focus_ && h >= 0)
                {
                    focusRow(next(h, 1));
                    continue;
                }
                --h;
                while (h >= 0 && ! isHeader(h))
                    --h;
                const int n = next(std::max(-1, h), 1);
                if (n >= 0)
                    focusRow(n);
            }
            else
            {
                ++h;
                while (h < static_cast<int>(rows_.size()) && ! isHeader(h))
                    ++h;
                const int n = next(h, 1);
                if (n >= 0)
                    focusRow(n);
            }
        }
        scroll();
    }
    void numberRows()
    {
        zebra_.assign(rows_.size(), 0);
        int z = 0;
        for (std::size_t i = 0; i < rows_.size(); ++i)
            z = rows_[i].kind == SettingsRow::Kind::Header ? 0 : (zebra_[i] = z, z + 1);
    }
    float heightOf(int i) const { return isHeader(i) ? kHeaderH : kRowH; }
    // Keeps the focused row (and its section header, when it fits) in view.
    void scroll()
    {
        if (rows_.empty())
            return;
        if (focus_ < first_)
            first_ = focus_;
        if (first_ > 0 && first_ == focus_ && isHeader(first_ - 1))
            --first_;
        for (;;)
        {
            float y = kListY;
            for (int i = first_; i <= focus_; ++i)
                y += heightOf(i);
            if (y <= kListBottom + 0.5f || first_ >= focus_)
                break;
            ++first_;
        }
    }
    int rowAt(float y) const
    {
        float top = kListY;
        for (int i = first_; i < static_cast<int>(rows_.size()); ++i)
        {
            const float h = heightOf(i);
            if (top + h > kListBottom + 0.5f)
                break;
            if (y >= top && y < top + h)
                return i;
            top += h;
        }
        return -1;
    }

    void push()
    {
        if (! focusable(focus_))
            return;
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        switch (row.kind)
        {
        case SettingsRow::Kind::Header:
        case SettingsRow::Kind::Info:
            return; // info rows: push does nothing (utility.md)
        case SettingsRow::Kind::Action:
            if (! row.opens.empty())
            {
                memory()[{host_, page_}] = focus_;
                host_->open(row.opens);
            }
            else
                runAction(row);
            return;
        case SettingsRow::Kind::Value:
            break;
        }
        // UID-878: a list of more than kInlineMax values is a ListPopup. PITCH RANGE's is the popup layer's
        // (utility.touchStrip.pitchRange); the others edit inline until the popup layer takes list requests.
        if (optionCount(row) > kInlineMax && row.bind.store == Binding::Store::Pitch && host_->open(kPitchRangePopup))
            return;
        // Inline editing: the value cell becomes the inset box (UID-877).
        savedValue_ = editValue_ = currentValue(row);
        editing_ = true;
        host_->restartTextScroll();
    }

    // Actions ask the popup layer (their questions are its popups) and the domain (Commands.md).
    void runAction(const SettingsRow& row)
    {
        if (row.action == "reset.midiIn" || row.action == "reset.midiOut") // SET-002: asks first
        {
            host_->open(row.action == "reset.midiIn" ? "utility.channelMapReset.in" : "utility.channelMapReset.out");
            return;
        }
        if (row.action == "sync.audioSource")
        {
            popups::openSourcePicker(*host_, {popups::SourceUse::Monitor, audioInSource(), "AUDIO IN SOURCE",
                                              [host = host_](int code) {
                                                  host->values().set("sync.audioSource", 0, static_cast<float>(code));
                                              }});
            return;
        }
        if (row.action == "system.exitBootmenu" || row.action == "system.files")
        {
            host_->command({row.action});
            return;
        }
        if (row.action == "library.add")
        {
            host_->open("utility.library.add");
            return;
        }
        if (startsWith(row.action, "library.remove:"))
        {
            const auto* v = view();
            int index = 0;
            if (v != nullptr)
                for (std::size_t i = 0; i < v->savedLocations.size(); ++i)
                    if (row.action.substr(15) == v->savedLocations[i])
                        index = static_cast<int>(i);
            host_->command({"library.selectLocation", index});
            host_->open("utility.library.remove");
        }
    }

    ScreenHost* host_;
    std::string page_, title_;
    std::vector<SettingsRow> rows_;
    std::vector<int> zebra_; // the zebra index of each row within its section
    std::vector<std::string> syncOptions_; // SYNC SOURCE values, read on entry
    std::vector<int> syncPorts_;           // the SYNC PORT of each SYNC SOURCE value (0 = INTERNAL)
    int settings_ = 0, focus_ = -1, first_ = 0;
    bool editing_ = false;
    float editValue_ = 0, savedValue_ = 0;
    mutable double drawnDisk_ = -1;
    mutable std::string drawnLive_;
    mutable std::uint16_t drawnNoteTracks_ = 0;
    mutable std::string valueBuffer_ = std::string(96, '\0'); // DrawList copies each formatted value
    mutable FixedText<48> note_;
};

std::unique_ptr<Widget> makeSettingsList(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<SettingsBody>(s, a);
}

constexpr ScreenSpec page(std::string_view id, std::string_view title, std::string_view tab,
                          std::string_view parent = "utility")
{
    return ScreenSpec {.id = id,
                       .title = title,
                       .parent = parent,
                       .body = BodyTemplate::Full,
                       .contextBar = ContextBarKind::Menu,
                       .rail = {},
                       .bodyComponent = "SettingsList",
                       .strip = {tab, {}}};
}
} // namespace

void forgetUtilityFocus() noexcept
{
    memory().clear();
    forgetHubFocus();
}

std::vector<std::string> rowLabels(std::string_view page, ParamSource& values, const UtilityView* view)
{
    std::vector<std::string> out;
    for (const auto& r : buildRows(page, values, view))
        if (r.kind != SettingsRow::Kind::Header)
            out.push_back(r.label);
    return out;
}
} // namespace utility

void registerUtility(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SettingsList", &utility::makeSettingsList);
    bodies.add("SettingsHub", &utility::makeSettingsHub);
    screens.add(ScreenSpec {.id = "utility",
                            .title = "UTILITY",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "SettingsHub",
                            .strip = {"UTILITY", {}}});
    for (const auto& c : utility::kCategories)
        screens.add(utility::page(c.id, c.title, c.title));
    screens.add(utility::page("utility.channelMapIn", "CHANNEL MAPPING (MIDI IN)", "CHANNEL MAPPING", "utility.midi"));
    screens.add(utility::page("utility.channelMapOut", "CHANNEL MAPPING (MIDI OUT)", "CHANNEL MAPPING", "utility.midi"));
    screens.add(utility::page("utility.midiPorts", "MIDI PORTS", "MIDI PORTS", "utility.midi"));
    screens.add(utility::page("utility.audioDevice", "AUDIO DEVICE", "AUDIO DEVICE", "utility.audio"));
    screens.add(utility::page("utility.outputMap", "OUTPUT CHANNEL MAP", "OUTPUT CHANNEL MAP", "utility.audio"));
    screens.add(utility::page("utility.library", "LIBRARY LOCATIONS", "LIBRARY LOCATIONS", "utility.system"));
}
} // namespace gui::screens
