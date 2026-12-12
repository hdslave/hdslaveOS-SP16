// HOME (07-ui-design/screens/home.md; 03-ui/screens.md UI-210…217; UID-500…504; v1 ui/screens/home/HomeScreen.cpp):
// template content+meter, context bar menu, the TrackTile grid and the MASTER meter, knob strip VOLUME, PAN, PITCH,
// TIME STRETCH, LOOP, TRIGGER MODE of the selected sample track. THRU has no playback columns. MIDI and AS-1 show
// note, velocity and length, with the chord intervals available on MIDI tracks. A PLUGIN track shows VOLUME, PAN and
// TRANSPOSE, then VELOCITY (the track's ON/OFF switch). The last two knobs stay empty.
#include "gui/screens/home/TrackGrid.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/miditrack/SynthPresetView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kTracks = base::kTracks;

constexpr StripSpec kHomeStrip {
    "TRACK {track}",
    {"track.volume", "track.pan", "playback.pitch", "playback.stretch", "playback.loop", "track.triggerMode"}};
constexpr StripSpec kHomeThruStrip {"TRACK {track}", {"track.volume", "track.pan", "", "", "", "track.triggerMode"}};
constexpr StripSpec kHomeMidiStrip {
    "TRACK {track}",
    {"midi.note", "midi.velocity", "midi.length", "midi.note2", "midi.note3", "midi.note4"}};
constexpr StripSpec kHomeAs1Strip {"TRACK {track}", {"midi.note", "midi.velocity", "midi.length", "", "", ""}};
constexpr StripSpec kHomePluginStrip {
    "TRACK {track}",
    {"track.volume", "track.pan", "seq.transpose", "env.velocitySensitive", "", ""}};

constexpr std::string_view kNumbers[] = {"#01", "#02", "#03", "#04", "#05", "#06", "#07", "#08",
                                         "#09", "#10", "#11", "#12", "#13", "#14", "#15", "#16"};
static_assert(std::size(kNumbers) == kTracks);
} // namespace

TrackGrid::TrackGrid(const BodyArgs& a, TrackTileModel::Variant v) noexcept : host_(a.host), variant_(v) {}

RectF TrackGrid::bounds() const noexcept
{
    return {16, L::contentTop, 1144, L::contentH};
}

TrackTileModel TrackGrid::model(int t, const UiContext& ctx) const noexcept
{
    TrackTileModel m;
    m.track = t;
    m.variant = variant_;
    if (host_ == nullptr)
        return m;
    const auto& state = host_->state();
    const auto& s = state.tracks[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
    const auto& feeds = host_->feeds();
    m.summary = &s;
    m.selected = t == state.selectedTrack;
    m.focused = m.selected && ctx.focus.focused < 0;
    const double since = ctx.nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t));
    if (since >= 0 && since < tk::motionPadFlashMs)
        m.flash = static_cast<float>(1.0 - since / tk::motionPadFlashMs);
    m.levelDb = feeds.live() ? std::max(feeds.track(t).db[0], feeds.track(t).db[1]) : s.levelDb;
    m.loading = s.loading;
    m.colour = padColour(*host_, t);
    if (variant_ == TrackTileModel::Variant::Setting)
    {
        auto& vel = vel_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        auto& choke = choke_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        char vb[24], cbuf[24];
        const auto v = trackLabel(*host_, "env.velocitySensitive", t, vb, sizeof vb); // v1 track.padVelocity
        const auto c = trackLabel(*host_, "track.choke", t, cbuf, sizeof cbuf);
        std::snprintf(vel, sizeof vel, "VEL %.*s", static_cast<int>(v.size()), v.data());
        std::snprintf(choke, sizeof choke, "CHOKE %.*s", c.empty() ? 2 : static_cast<int>(c.size()),
                      c.empty() ? "--" : c.data());
        m.velBadge = vel;
        m.chokeBadge = choke;
        m.colourBadge = kNumbers[static_cast<std::size_t>((m.colour - 1) & (kTracks - 1))];
    }
    return m;
}

std::string_view TrackGrid::stripTab() const
{
    namespace a = params::display::touch;
    if (! host_ || variant_ != TrackTileModel::Variant::Home || host_->state().stripMode < 2 ||
        host_->state().stripMode > 3)
        return {};
    if (const auto* arp = host_->viewAs<a::Arp>(touchstrip::kArmedArpView))
        return (*arp)[a::Source] ? "TRACK {track} · ARP KEYS" : "TRACK {track} · ARP";
    return {};
}

// Selection and an encoder turn can arrive before the next draw. Resolve the selected track at input time too.
const StripSpec* TrackGrid::contextualStrip() const
{
    if (host_ == nullptr || variant_ != TrackTileModel::Variant::Home)
        return nullptr;
    switch (trackMode(*host_, host_->state().selectedTrack))
    {
    case 1: return &kHomeMidiStrip;
    case 2: return &kHomeThruStrip;
    case 3: return usesAs1(*host_) ? &kHomeAs1Strip : &kHomeMidiStrip;
    case 4: return &kHomePluginStrip;
    default: return nullptr;
    }
}

void TrackGrid::build(DrawList& dl, const UiContext& ctx) const
{
    for (int t = 1; t <= kTracks; ++t)
        TrackTile::draw(dl, ctx, L::trackTile(t), model(t, ctx));
}

bool TrackGrid::dirty(double nowMs) const
{
    if (host_ == nullptr)
        return false;
    const auto& state = host_->state();
    const auto& feeds = host_->feeds();
    for (int t = 1; t <= kTracks; ++t)
    {
        const auto& s = state.tracks[static_cast<std::size_t>(t - 1)];
        if (nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t)) < tk::motionPadFlashMs + 20)
            return true;
        if (feeds.track(t).levelNeedsRedraw() || s.loading >= 0)
            return true;
    }
    return false;
}

void TrackGrid::swapSelection(int picked)
{
    auto& state = host_->state();
    const int sceneIndex = state.scene - 1;
    host_->selectTrack(picked);
    if (sourceTrack_ == 0 || sourceScene_ != sceneIndex)
    {
        sourceTrack_ = picked;
        sourceScene_ = sceneIndex;
        host_->showToast("Tap the destination track");
        return;
    }
    const int source = sourceTrack_ - 1;
    const int destination = picked - 1;
    sourceTrack_ = 0;
    if (source == destination)
        return;
    if (state.tracks[static_cast<std::size_t>(source)].unsavedTake ||
        state.tracks[static_cast<std::size_t>(destination)].unsavedTake)
    {
        host_->showToast("Save the temporary take before swapping tracks");
        return;
    }
    host_->command({"track.exchange", sceneIndex, source, destination});
}

bool TrackGrid::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    if (host_ == nullptr)
        return false;
    auto& state = host_->state();
    const bool home = variant_ == TrackTileModel::Variant::Home;
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn) // selection follows the rotary, wraps 1 → 16
    {
        host_->selectTrack(((state.selectedTrack - 1 + e.value) % kTracks + kTracks) % kTracks + 1);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        // push = TRACK MENU of the selected track (UI-401); SHIFT + push = its BROWSE (UI-403; a track without
        // BROWSE — THRU, MIDI — opens its TRACK MENU)
        if (home)
            host_->open(state.shift && trackMode(*host_, state.selectedTrack) == 0 ? "track.browse" : "track.menu");
        else
            swapSelection(state.selectedTrack);
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
        for (int t = 1; t <= kTracks; ++t)
            if (const auto pad = L::trackTile(t); contains(pad, touch::x(e), touch::y(e)))
            {
                const auto& summary = state.tracks[static_cast<std::size_t>(t - 1)];
                if (home && summary.motion != 0 && summary.loading < 0 &&
                    contains(TrackTile::motionBadge(pad, ctx.palette, summary), touch::x(e), touch::y(e)))
                    host_->command({"motion.open", t - 1, -1, state.shift ? 1 : 0}); // SHIFT: clear (the app asks)
                else if (! home)
                    swapSelection(t);
                else if (state.selectedTrack == t)
                    host_->open("track.menu");
                else
                    host_->selectTrack(t);
                return true;
            }
    return false;
}

std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<TrackGrid>(a, s.id == "trackSetting" ? TrackTileModel::Variant::Setting
                                                                 : TrackTileModel::Variant::Home);
}

void registerHome(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TrackTile", &makeTrackTileGrid);
    screens.add(ScreenSpec {.id = "home",
                            .title = "HOME",
                            .parent = {},
                            .body = BodyTemplate::ContentMeter,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "TrackTile",
                            .strip = kHomeStrip,
                            .meter = "master",
                            .alignToPads = true});
}
} // namespace gui::screens
