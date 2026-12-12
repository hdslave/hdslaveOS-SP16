// The System area's views and commands (app/views/Areas.h): UTILITY and its pages, TOUCH STRIP SETTING; CONTROLLERS
// in app/views/system/Controllers.cpp.
//
//   views     "utility"             version, disk space, the master device, AUDIO INTERFACE's options and the chosen
//                                   interface's rows (app/ExtAudioHost), the MIDI ports (app/MidiHost), the library
//                                   locations (the data root, the removable volumes, the preference library.locations),
//                                   whether CPU TEMP is offered (the platform's sensor answered)
//             "audio.inputs"        what THRU SOURCE can take: the master's LINE IN channels, the chosen USB
//                                   interface's name, state and inputs (app/ExtAudioHost; null without it)
//             "utility.touchStrip"  the project's USER sets, SELECT PARAMETER's targets (the strip targets of the
//                                   catalogue), the place the popups are about
//   commands  audio.selectInterface, library.selectLocation / removeLocation, midi.resetChannels,
//             ribbon.selectPlace / assignItem / deleteItem / pitchRange
//
//   frame     UTILITY › CPU TEMP: the status row's temperature readout (app/TemperatureReadout)
//
// The values of the pages are the settings layer's (app/SettingsValues, domain/SystemSettings), not served here.
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/MidiHost.h"
#include "app/SettingsValues.h"
#include "app/StripLive.h"
#include "app/TemperatureReadout.h"
#include "app/TouchCalibrate.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "app/views/system/SystemViews.h"
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"
#include "base/FxSlot.h"
#include "base/Log.h"
#include "base/os/Time.h"
#include "domain/MidiFxEdits.h"
#include "domain/Recorder.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxModel.h"
#include "fx/Knobs.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/miditrack/MidiCcStrip.h"
#include "gui/screens/touchcal/TouchCalibrationView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/UtilityView.h"
#include "hal/Platform.h"
#include "midi/Profiles.h"
#include "model/Project.h"
#include "params/MidiFxTarget.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>

#ifndef APP_VERSION
#define APP_VERSION "?" // set by src/app/CMakeLists.txt from the project's version
#endif

namespace app
{
void AppContext::rememberStrip(std::string key)
{
    if (! bus)
        return;
    if (stripGeneration != bus->generation())
        stripRecent.clear();
    stripGeneration = bus->generation();
    std::erase(stripRecent, key);
    stripRecent.insert(stripRecent.begin(), std::move(key));
    constexpr std::size_t recentLimit = 6;
    if (stripRecent.size() > recentLimit)
        stripRecent.resize(recentLimit);
}
namespace
{
namespace mfx = params::midifx;

namespace utility = gui::screens::utility;
namespace touchstrip = gui::screens::touchstrip;
namespace calibration = gui::screens::touchcal;

constexpr std::string_view kLocationsPref = "library.locations";
constexpr std::int64_t kRefreshNs = 250'000'000, kDiskNs = 5'000'000'000, kVolumesNs = 2'000'000'000;

std::string rateText(double rate)
{
    char t[32];
    const bool whole = std::fmod(rate, 1000.0) == 0.0; // 48 kHz, not 48.0 kHz
    std::snprintf(t, sizeof t, whole ? "%.0f kHz" : "%.1f kHz", rate / 1000.0);
    return t;
}

std::string stateText(const audio::DeviceStatus& st)
{
    char t[96];
    switch (st.state)
    {
    case audio::DeviceState::Absent: return "NOT CONNECTED";
    case audio::DeviceState::Present:
    case audio::DeviceState::Opening: return "CONNECTING\xE2\x80\xA6";
    case audio::DeviceState::Running:
        std::snprintf(t, sizeof t, "RUNNING  %s \xC2\xB7 in %d / out %d", rateText(st.rate).c_str(), st.inputs,
                      st.outputs);
        return t;
    case audio::DeviceState::Lost: return "DISCONNECTED";
    case audio::DeviceState::Retiring: return "STOPPING";
    }
    return {};
}

// Strip mappings are project-wide. Name each address for the selected track without changing the
// available addresses or their indices when a different track or effect is selected.
touchstrip::TouchStripView::Target stripTarget(const params::ParamSpec& p, const model::Track& selected,
                                               const gui::screens::SynthCcNames* names)
{
    if (const int unit = params::fxParamUnit(p.id); unit >= 0)
    {
        const int k = static_cast<int>(p.id) - static_cast<int>(params::fxParamId(unit, 0));
        const auto& slot = selected.insertFx[static_cast<std::size_t>(unit)];
        const auto effect = engine::fxbank::effectIdOf(slot.type);
        const auto* set = effect.empty() ? nullptr : fx::effectParams(effect, fx::kSlotInsert);
        const auto* knob = set != nullptr ? fx::paramByK(*set, k) : nullptr;
        const auto group = base::effectSlotTab(base::insertFxSlot(unit));
        return {p.key, knob ? std::string(track::FxKeys::knobLabel(*knob, slot.sync)) : "KNOB " + std::to_string(k + 1),
                group};
    }
    if (p.key.starts_with("midi.cc"))
    {
        for (int page : {1, 2})
        {
            const auto& columns = gui::screens::MidiCcStrip::page(page).columns;
            // CC1 starts with pitch bend and aftertouch. Its four CCs occupy columns 3–6.
            const auto it = std::find(columns.begin() + (page == 1 ? 2 : 0), columns.end(), p.key);
            if (it == columns.end())
                continue;
            const auto column = static_cast<std::size_t>(it - columns.begin());
            const auto& m = selected.midi;
            const int cc = page == 1 ? m.cc1[column - 2].cc : m.cc2[column].cc;
            std::string_view name;
            if (names != nullptr)
                name = (*names)[static_cast<std::size_t>(page - 1)][column];
            if (name.empty() && selected.type != model::TrackType::As1)
                name = midi::ccName(midi::genericMidi(), cc);
            std::string label = "CC " + std::to_string(cc);
            if (! name.empty())
                label.append(" · ").append(name);
            return {p.key, std::move(label), page == 1 ? "MIDI CC1" : "MIDI CC2"};
        }
    }
    return {p.key, std::string(p.label), p.group};
}

class SystemArea
{
public:
    explicit SystemArea(AppContext& c) : ctx_(c), temperature_(c.platform != nullptr ? &c.platform->sensors() : nullptr)
    {
        utility_.unitAudio = c.platform != nullptr && c.platform->id() == "imx6";
        utility_.audioOverrides = c.audioOverrides;
        for (const auto& p : params::catalogue())
        {
            if (p.has(params::kStripTarget))
                targets_.push_back(&p);
            if (params::isAftertouchTarget(p))
                pressureTargets_.push_back(&p);
        }
        // Group by module in the catalogue's order of the groups.
        for (auto* targets : {&targets_, &pressureTargets_})
        {
            std::vector<std::string_view> order;
            for (const auto& t : *targets)
                if (std::find(order.begin(), order.end(), t->group) == order.end())
                    order.push_back(t->group);
            std::stable_sort(targets->begin(), targets->end(), [&](const auto& a, const auto& b) {
                return std::find(order.begin(), order.end(), a->group) < std::find(order.begin(), order.end(), b->group);
            });
        }
    }

    const utility::UtilityView* utilityView()
    {
        utility_.noteTracks = noteTracks(); // each time: cheap, and current as soon as a track's TYPE changes
        const auto now = base::os::monotonicNs();
        if (now - utilityAt_ < kRefreshNs && utilityAt_ != 0)
            return &utility_;
        utilityAt_ = now;
        auto& v = utility_;
        v.version = APP_VERSION;
        fillAudio(v);
        if (ctx_.spanteStatus)
            v.spanteStatus = ctx_.spanteStatus();
        v.midiPorts = ctx_.midi != nullptr ? ctx_.midi->portNames() : std::vector<std::string> {};
        v.controllers = controllerCount(ctx_);
        v.keyboard = ctx_.platform == nullptr || ctx_.platform->caps().keyboard;
        v.backlight = ctx_.platform != nullptr && ctx_.platform->caps().backlight;
        v.standby = ctx_.platform != nullptr && ctx_.platform->caps().standby;
        v.touchCalibration = ctx_.platform != nullptr && ctx_.platform->caps().touchCalibration;
        v.temperature = temperature_.available();
        v.bootmenu = static_cast<bool>(ctx_.exitToBootmenu);
        v.files = ctx_.document != nullptr;
        fillLibrary(v, now);
        v.selectedLocation = selectedLocation_;
        if (! v.addLocation && ctx_.settings != nullptr)
            v.addLocation = [this](std::string_view folder) { addLocation(folder); };
        return &v;
    }

    // The current scene's MIDI / AS-1 tracks (CHANNEL MAPPING (MIDI IN)'s warning).
    std::uint16_t noteTracks() const
    {
        if (ctx_.bus == nullptr)
            return 0;
        const auto& project = ctx_.bus->project();
        const auto* st = ctx_.state();
        const int scene = st != nullptr ? (st->scene - 1) & (base::kScenes - 1) : project.settings.currentScene;
        std::uint16_t bits = 0;
        const auto& tracks = project.scenes[static_cast<std::size_t>(scene)].tracks;
        for (std::size_t t = 0; t < tracks.size(); ++t)
            if (tracks[t].type == model::TrackType::Midi || tracks[t].type == model::TrackType::As1)
                bits = static_cast<std::uint16_t>(bits | 1u << t);
        return bits;
    }

    // UTILITY › CPU TEMP (a preference: the settings layer's ui.showCpuTemp) into the status row, once per UI frame.
    void frame(double nowMs)
    {
        if (ctx_.host == nullptr)
            return;
        const bool shown = ctx_.settings != nullptr && ctx_.settings->spec("ui.showCpuTemp") != nullptr &&
                           ctx_.settings->get("ui.showCpuTemp", 0) >= 0.5f;
        temperature_.frame(nowMs, shown, ctx_.host->state());
    }

    const gui::popups::InputSourcesView* inputsView()
    {
        auto* ext = ctx_.extAudio;
        if (ext == nullptr)
            return nullptr;
        const auto now = base::os::monotonicNs();
        if (now - inputsAt_ < kRefreshNs && inputsAt_ != 0)
            return &inputs_;
        inputsAt_ = now;
        using State = gui::popups::InputSourcesView::State;
        auto& v = inputs_;
        v.lineInputs = std::clamp(ext->master().format.inputChannels, 0, 2);
        v.interfaceName = ext->chosenName();
        v.state = v.interfaceName.empty() ? State::None : State::NotConnected;
        v.usbInputs = 0;
        v.usbOutputs = 0;
        if (const auto st = v.interfaceName.empty() ? std::nullopt : ext->status())
            switch (st->state)
            {
            case audio::DeviceState::Running:
                v.state = State::Running;
                v.usbInputs = st->inputs;
                v.usbOutputs = st->outputs;
                break;
            case audio::DeviceState::Present:
            case audio::DeviceState::Opening: v.state = State::Connecting; break;
            default: break;
            }
        return &v;
    }

    const model::touch::Arp* armedArp() const
    {
        const auto* state = ctx_.state();
        if (! state || ! ctx_.bus || ! ctx_.engine || state->stripMode < 2 || state->stripMode > 3)
            return nullptr;
        const auto& arp = ctx_.bus->project().ribbon.arp[static_cast<std::size_t>(state->stripMode - 2)];
        if (! arp[model::touch::Enabled])
            return nullptr;
        const auto feed = ctx_.engine->feed();
        return feed.stripArmed && feed.stripBank == state->stripMode - 2 && feed.stripTrack + 1 == state->selectedTrack
                   ? &arp
                   : nullptr;
    }

    const touchstrip::TouchStripView* stripView()
    {
        static_assert(touchstrip::kAftertouchMappingBank == model::kAftertouchMappings);
        const track::Shared selection(ctx_);
        const auto& scene = selection.project().scenes[static_cast<std::size_t>(selection.scene())];
        const auto& selected = scene.tracks[static_cast<std::size_t>(selection.track())];
        const auto* names = ctx_.host != nullptr
                                ? ctx_.host->viewAs<gui::screens::SynthCcNames>(gui::screens::kSynthCcNamesView)
                                : nullptr;
        auto& v = strip_;
        v.track = selection.track() + 1;
        v.root = selected.midiScale.rootNote % 12;
        v.arp = selection.project().ribbon.arp;
        v.arpRoot = selection.project().ribbon.arpRoot;
        for (auto& a : v.arp)
            a = model::touch::sanitize(a);
        v.noteTrack = domain::midifx::takesMidiFx(selected.type);
        v.fx.clear();
        for (int i = 0; v.noteTrack && i < mfx::kSlots; ++i)
        {
            const auto& slot = selected.midiFx[static_cast<std::size_t>(i)];
            const auto* def = mfx::def(slot.type);
            if (! def)
                continue;
            for (int k = 0; k < def->count; ++k)
            {
                if (! mfx::assignable(def->type, k) || ! mfx::shown(def->type, k, slot.values))
                    continue;
                const auto group = "FX " + std::to_string(i + 1) + " · " + std::string(def->name);
                v.fx.push_back({mfx::keyOf({i, def->type, k}), group,
                                std::string(def->values[static_cast<std::size_t>(k)].name),
                                i * 10000 + slot.type * 100 + k});
            }
        }
        if (ctx_.stripGeneration != ctx_.bus->generation())
            ctx_.stripRecent.clear();
        v.recent = ctx_.stripRecent;
        for (int s = 0; s <= model::kAftertouchMappings; ++s)
            for (int k = 0; k < model::kRibbonItems; ++k)
            {
                auto& place = v.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
                const auto& item =
                    ctx_.bus->project().ribbon.mappings(s)[static_cast<std::size_t>(k)];
                place.target = item.target;
                place.bottom = static_cast<float>(std::clamp(item.bottom, 0., 1.));
                place.top = static_cast<float>(std::clamp(item.top, 0., 1.));
                place.curve = std::clamp(item.curve, 0, 3);
                place.smoothMs = std::clamp(item.smoothMs, 0, 150);
                place.disabled = item.disabled;
                place.available = true;
                place.status = {};
                place.path.clear();
                if (const auto* p = item.target.empty() ? nullptr : params::find(item.target))
                {
                    const auto t = stripTarget(*p, selected, names);
                    place.path.assign(t.group).append(" › ").append(t.label);
                    place.available = s == model::kAftertouchMappings ||
                                      p->key.starts_with("midi.") == (selected.type == model::TrackType::Midi ||
                                                                      selected.type == model::TrackType::As1);
                    if (! place.available)
                        place.status = "TRACK TYPE";
                    else if ((t.group.starts_with("MIDI CC") || t.key.starts_with("midi.cc")) &&
                             ! domain::motionRecordable(selection.project(), selection.scene(), selection.track(),
                                                        p->key))
                    {
                        place.status = "CC INACTIVE";
                        place.available = false;
                    }
                }
                else if (auto fx = mfx::target(item.target))
                {
                    const auto& d = *mfx::def(fx.type);
                    place.path = "FX " + std::to_string(fx.slot + 1) + " · " + std::string(d.name) + " › " +
                                 std::string(d.values[static_cast<std::size_t>(fx.knob)].name);
                    place.available =
                        std::any_of(v.fx.begin(), v.fx.end(), [&](const auto& x) { return x.key == item.target; }) &&
                        ! selected.midiFx[static_cast<std::size_t>(fx.slot)].bypass &&
                        ! scene.patterns[static_cast<std::size_t>(selection.pattern())]
                              .midiFxOff[static_cast<std::size_t>(selection.track())];
                    if (! place.available)
                        place.status =
                            ! v.noteTrack ? "TRACK TYPE"
                            : selected.midiFx[static_cast<std::size_t>(fx.slot)].type != static_cast<int>(fx.type)
                                ? "MISSING FX"
                                : "FX OFF";
                }
                else if (! item.target.empty())
                {
                    place.status = "MISSING";
                    place.path = "UNAVAILABLE › " + item.target;
                    place.available = false;
                }
            }
        v.targets.clear();
        for (const auto* p : set_ == model::kAftertouchMappings ? pressureTargets_ : targets_)
            v.targets.push_back(stripTarget(*p, selected, names));
        v.selectedSet = set_;
        v.selectedPlace = place_;
        v.contact = ctx_.strip != nullptr && ctx_.strip->contact;
        v.position = ctx_.strip != nullptr ? ctx_.strip->position : 0;
        const auto* state = ctx_.state();
        v.mode = state ? state->stripMode : 0;
        v.hold = state && state->stripHold;
        v.notes = 0;
        v.step = -1;
        v.marks = {};
        v.chord = {};
        v.trackNotes = 0;
        v.trackChord = {};
        v.armed = false;
        v.effective = v.contact ? v.position : -1;
        v.play = -1;
        if (ctx_.engine)
        {
            const auto feed = ctx_.engine->feed();
            v.armed = feed.stripArmed && feed.stripTrack == selection.track() && feed.scene == selection.scene() &&
                      feed.stripBank == v.mode - 2 && v.mode >= 2 && v.mode <= 3;
            v.taken = feed.stripTaken;
            v.effective = feed.stripPosition;
            if (v.armed)
            {
                v.step = feed.stripStep;
                v.marks = feed.stripMarks;
                v.chord = feed.stripChord;
                v.notes = feed.stripNotes;
            }
            v.live = feed.stripValues;
            v.targeted = (feed.ribbonTargets & (1u << selection.track())) != 0;
            v.play = feed.position[static_cast<std::size_t>(selection.track())];
        }
        if (v.noteTrack)
        {
            // An inactive bank has no live keys. Match the track MIDI output's pitch limits,
            // disabled intervals, duplicate suppression and single-note AS-1 profile.
            const auto& notes = selected.midi.notes;
            const int root = std::clamp(static_cast<int>(notes[0]), 0, 119);
            v.trackChord[0] = root;
            v.trackNotes = 1;
            for (std::size_t k = 1; ! selected.usesAs1() && k < notes.size(); ++k)
            {
                const int key = root + std::clamp(static_cast<int>(notes[k]), -127, 127);
                const auto end = v.trackChord.begin() + v.trackNotes;
                if (key >= 0 && key <= 127 && std::find(v.trackChord.begin(), end, key) == end)
                    v.trackChord[static_cast<std::size_t>(v.trackNotes++)] = key;
            }
        }
        v.scratchMode = state != nullptr && state->stripScratch;
        v.scrubDirect = ctx_.settings != nullptr && ctx_.settings->get("ribbon.scratchLaw", 0) >= 0.5f;
        return &v;
    }

    bool command(const gui::UiCommand& c)
    {
        namespace sys = domain::system;
        if (c.id == "audio.selectInterface")
            return ctx_.extAudio != nullptr && ctx_.extAudio->select(c.a) && refresh();
        if (c.id == "library.selectLocation")
        {
            selectedLocation_ = c.a;
            return refresh();
        }
        if (c.id == "library.removeLocation")
            return removeLocation(c.a) && refresh();
        if (c.id == "midi.resetChannels")
            return sys::resetMidiChannels(*ctx_.bus, c.a != 0);
        if (c.id == "ribbon.mode" && ctx_.stripMode && c.a >= 0 && c.a <= 4)
        {
            ctx_.stripMode(c.a);
            return true;
        }
        if (c.id == "ribbon.response")
            return c.a >= 0 &&
                   sys::setRibbonResponse(*ctx_.bus, c.a / model::kRibbonItems, c.a % model::kRibbonItems, c.b, c.c);
        if (c.a >= 0 && c.a < model::kRibbonUserSets)
        {
            if (c.id == "ribbon.root")
                return sys::setTouchRoot(*ctx_.bus, c.a, c.b);
            if (c.id == "ribbon.arp" && c.b >= 0 && c.b < model::touch::Count)
            {
                auto arp = ctx_.bus->project().ribbon.arp[static_cast<std::size_t>(c.a)];
                arp[static_cast<std::size_t>(c.b)] = c.c;
                return sys::setTouchArp(*ctx_.bus, c.a, arp, c.b);
            }
            if (c.id == "ribbon.preset" && c.b >= 0 && c.b < 4)
                return sys::setTouchArp(*ctx_.bus, c.a, model::touch::preset(c.b));
            if (c.id == "ribbon.assignFx")
            {
                for (const auto& fx : stripView()->fx)
                    if (fx.code == c.c)
                        return sys::assignRibbonItem(*ctx_.bus, c.a, c.b, fx.key);
                return false;
            }
        }
        if (c.id == "ribbon.selectPlace")
        {
            set_ = std::clamp(c.a, 0, model::kAftertouchMappings);
            place_ = std::clamp(c.b, 0, model::kRibbonItems - 1);
            return true;
        }
        if (c.id == "ribbon.assignItem")
        {
            const auto& targets = c.a == model::kAftertouchMappings ? pressureTargets_ : targets_;
            return c.c >= 0 && c.c < static_cast<int>(targets.size()) &&
                   sys::assignRibbonItem(*ctx_.bus, c.a, c.b, std::string(targets[static_cast<std::size_t>(c.c)]->key));
        }
        if (c.id == "ribbon.deleteItem")
            return sys::deleteRibbonItem(*ctx_.bus, c.a, c.b);
        if (c.id == "ribbon.pitchRange")
            return sys::setPitchRange(*ctx_.bus, c.a, c.b);
        if (c.id == "touch.calibrationPoint")
        {
            if (c.a < 0 || c.a >= static_cast<int>(touched_.size()))
                return false;
            touched_[static_cast<std::size_t>(c.a)] = {static_cast<float>(c.b), static_cast<float>(c.c)};
            return true;
        }
        if (c.id == "touch.calibrate")
            return calibrate();
        if (c.id == "system.exitBootmenu")
        {
            if (! ctx_.exitToBootmenu)
                return false;
            ctx_.exitToBootmenu();
            return true;
        }
        return false;
    }

private:
    // TOUCH PANEL CALIBRATION: the correction of the three points, on top of the calibration in use.
    bool calibrate()
    {
        auto* touch = ctx_.platform != nullptr ? ctx_.platform->touch() : nullptr;
        const auto current = touch != nullptr ? touch->calibration() : std::nullopt;
        if (! current)
            return false;
        std::array<touchcal::Point, 3> targets {};
        for (std::size_t i = 0; i < targets.size(); ++i)
            targets[i] = {static_cast<float>(calibration::kTargets[i].x), static_cast<float>(calibration::kTargets[i].y)};
        const auto next = touchcal::recalibrate(*current, touched_, targets);
        if (! next)
        {
            APP_LOG_INFO("touch", "calibration refused: the touches are too far from the crosses");
            return false;
        }
        touch->setCalibration(*next);
        APP_LOG_INFO("touch", "calibration: x = %.4f·x + %.4f·y + %.2f, y = %.4f·x + %.4f·y + %.2f",
                     static_cast<double>(next->a), static_cast<double>(next->b), static_cast<double>(next->c),
                     static_cast<double>(next->d), static_cast<double>(next->e), static_cast<double>(next->f));
        return true;
    }

    bool refresh()
    {
        utilityAt_ = 0; // the next view is filled again
        return true;
    }

    void fillAudio(utility::UtilityView& v)
    {
        v.audioDevice.clear();
        v.audioFormat.clear();
        v.inputs.clear();
        v.filter.clear();
        v.interfaces.clear();
        v.interfaceKey.clear();
        v.interfaceState.clear();
        v.interfaceLatency.clear();
        v.interfaceDrift.clear();
        v.interfaceDrops.clear();
        v.interfaceRouting.clear();
        auto* ext = ctx_.extAudio;
        if (ext == nullptr)
            return;
        const auto& m = ext->master();
        v.audioDevice = m.name.empty() ? m.id : m.name + " (" + m.id + ")";
        char t[64];
        std::snprintf(t, sizeof t, "%s \xC2\xB7 %d frames", rateText(m.format.rate).c_str(), m.format.periodFrames);
        v.audioFormat = t;
        const int in = m.format.inputChannels;
        v.inputs = in <= 0 ? "NONE" : (in == 1 ? "LINE IN 1" : "LINE IN 1\xE2\x80\x93" "2");
        v.filter = m.analogLoop ? "ANALOG (filter loop)" : "DIGITAL MODEL";
        for (const auto& c : ext->choices())
            v.interfaces.push_back({c.label, c.key, {}, c.connected});
        v.interfaceKey = ext->chosen();
        if (v.interfaceKey.empty())
            return;
        const auto st = ext->status();
        if (! st)
        {
            v.interfaceState = "NOT CONNECTED";
            return;
        }
        v.interfaceState = stateText(*st);
        if (st->state != audio::DeviceState::Running)
            return;
        const auto& b = st->bridge;
        std::snprintf(t, sizeof t, "in %.1f ms \xC2\xB7 out %.1f ms", b.inputLatencyMs, b.outputLatencyMs);
        v.interfaceLatency = t;
        std::snprintf(t, sizeof t, "%+.1f ppm%s", b.ppm, b.pinned ? " (PINNED)" : (b.locked ? "" : " (locking)"));
        v.interfaceDrift = t;
        std::snprintf(t, sizeof t, "%llu", static_cast<unsigned long long>(b.drops + b.playDrops));
        v.interfaceDrops = t;
        v.interfaceRouting = ext->routingText();
    }

    void fillLibrary(utility::UtilityView& v, std::int64_t now)
    {
        namespace fs = std::filesystem;
        const auto root = ctx_.platform != nullptr ? ctx_.platform->storage().paths().data : std::string {};
        if (! root.empty() && now - diskAt_ >= kDiskNs)
        {
            diskAt_ = now;
            std::error_code ec;
            const auto space = fs::space(root, ec);
            v.diskBytes = ec ? -1.0 : static_cast<double>(space.available);
        }
        if (ctx_.platform != nullptr && now - volumesAt_ >= kVolumesNs)
        {
            volumesAt_ = now;
            volumes_ = ctx_.platform->storage().volumes();
        }
        v.libraryLocations.clear();
        if (! root.empty())
            v.libraryLocations.push_back({"LIBRARY ROOT", root, false});
        for (const auto& vol : volumes_)
            if (vol.removable && ! vol.mountPoint.empty())
                v.libraryLocations.push_back({vol.label, vol.mountPoint, false});
        v.savedLocations = ctx_.settings != nullptr ? ctx_.settings->list(kLocationsPref) : std::vector<std::string> {};
        for (const auto& path : v.savedLocations)
        {
            std::error_code ec;
            if (fs::is_directory(path, ec)) // a folder not there now is listed by the page itself (removable)
                v.libraryLocations.push_back({{}, path, true});
        }
    }

    void addLocation(std::string_view folder)
    {
        std::string path(folder);
        while (path.size() > 1 && path.back() == '/')
            path.pop_back();
        auto list = ctx_.settings->list(kLocationsPref);
        if (path.empty() || std::find(list.begin(), list.end(), path) != list.end())
            return;
        list.push_back(path);
        ctx_.settings->setList(kLocationsPref, list);
        refresh();
    }

    bool removeLocation(int index)
    {
        if (ctx_.settings == nullptr)
            return false;
        auto list = ctx_.settings->list(kLocationsPref);
        if (index < 0 || index >= static_cast<int>(list.size()))
            return false;
        list.erase(list.begin() + index);
        ctx_.settings->setList(kLocationsPref, list);
        selectedLocation_ = -1;
        return true;
    }

    AppContext& ctx_;
    TemperatureReadout temperature_;
    utility::UtilityView utility_;
    gui::popups::InputSourcesView inputs_;
    std::int64_t inputsAt_ = 0;
    std::int64_t utilityAt_ = 0, diskAt_ = -kDiskNs - 1, volumesAt_ = -kVolumesNs - 1;
    std::vector<hal::Volume> volumes_;
    int selectedLocation_ = -1;
    touchstrip::TouchStripView strip_;
    std::vector<const params::ParamSpec*> targets_, pressureTargets_;
    int set_ = 0, place_ = 0;
    std::array<touchcal::Point, 3> touched_ {}; // TOUCH PANEL CALIBRATION's touch.calibrationPoint
};
} // namespace

void registerSystemArea(UiRouter& router, AppContext& context)
{
    auto area = std::make_shared<SystemArea>(context);
    router.addView(utility::kUtilityView, [area] { return static_cast<const void*>(area->utilityView()); });
    router.addView(touchstrip::kArmedArpView, [area] { return static_cast<const void*>(area->armedArp()); });
    router.addView(touchstrip::kTouchStripView, [area] { return static_cast<const void*>(area->stripView()); });
    router.addView(gui::popups::kInputSourcesView, [area] { return static_cast<const void*>(area->inputsView()); });
    router.addFrame([area](double nowMs) { area->frame(nowMs); });
    const auto cmd = [area](const gui::UiCommand& c) { return area->command(c); };
    for (const char* id : {"audio.selectInterface", "library.selectLocation", "library.removeLocation",
                           "midi.resetChannels", "system.exitBootmenu"})
        router.addCommand(id, cmd);
    router.addCommand("ribbon.", cmd);
    registerControllerPages(router, context);
    registerFilesApp(router, context);
}
} // namespace app
