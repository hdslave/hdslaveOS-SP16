// MIXER (07-ui-design/screens/mixer.md; UI-270…274, UID-550…563; v1 ui/screens/mixer/MixerScreen.cpp). Template
// rail+content+meters2, context bar menu (MIXER selected): 16 ChannelStrips at 168 + 62·(n−1), the compact SEND /
// MASTER pair at x 1168 (Meter::drawBusPair: bars only) and the 144-wide rail ANALOG FILTER SETTING (OptionSelector
// look) · FX SETTING (a card over rail slots 2–3: MODE and TYPE zones) · XFADER (freesp16) over a shorter OUTPUT
// SETTING (the last slot, shared). The rail is the shell's (RailOwner): the FX SETTING card is two rail items with
// their own rects, drawn by this body as one card (the last slot's two, too); the selectors run this screen's popups. The rotary walks the rail, then past its end the strips (railFocusEnter);
// turning back from strip 1 returns to the rail's last item. Strip columns 1–3 (VOLUME, PAN, SEND AMOUNT) follow
// the selected track, 4–6 (HEADPHONES, SEND, MASTER) are global (separator before column 4). MUTE/SOLO toggle per
// strip; a drag on a strip's meter moves its fader (UID-561, UI-209).
// ANALOG FILTER SETTING (UID-556/557): a SettingPopup over the afs.* values (gui/screens/mixer/Afs.h) — INSERT
// TRACK, INSERT ORDER (disabled while INSERT TRACK = MASTER), ACTIVE, PROCESSOR (EXTERNAL, the analog filter: opens
// `mixer.afs`), DRIVE, HP CUTOFF (LP CUTOFF and RESONANCE are the analog board's own pots). FX MODE is
// routing.fxMode; the bus effects' names come from the "mixer" view.
// Peak readouts (freesp16): above every strip's meter and under the SEND / MASTER captions, the recent peak in dB —
// held 2 s, then falling 20 dB/s (in the engine, over every period: engine::UiFeed::peakHold).
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/popups/OutputButton.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/MidiMix.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/screens/mixer/LiveStrip.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kTracks = base::kTracks;

// The FX SETTING card over rail slots 2–3 and its MODE / TYPE zones.
constexpr float kRailW = L::railNarrowW;
constexpr RectF kFxCard {16, 270, kRailW, 220}, kFxMode {16, 296, kRailW, 72}, kFxType {16, 372, kRailW, 118};
// XFADER (freesp16) and OUTPUT SETTING share the last rail slot, half each.
constexpr RectF kLastSlot = L::railItem(3);
constexpr RectF kXfaderItem {16, kLastSlot.y, kRailW, L::floor4((kLastSlot.h - 8) / 2)};
constexpr RectF kOutputItem {16, kXfaderItem.y + kXfaderItem.h + 8, kRailW, kLastSlot.h - kXfaderItem.h - 8};
constexpr std::string_view kFxModes[] = {"BOTH", "SEND", "MASTER"};
constexpr std::string_view kAnalogValues[] = {"MASTER",   "TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",
                                              "TRACK 6",  "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11",
                                              "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
constexpr std::string_view kAnalogOff[] = {
    "MASTER \xC2\xB7 OFF",   "TRACK 1 \xC2\xB7 OFF",  "TRACK 2 \xC2\xB7 OFF",  "TRACK 3 \xC2\xB7 OFF",
    "TRACK 4 \xC2\xB7 OFF",  "TRACK 5 \xC2\xB7 OFF",  "TRACK 6 \xC2\xB7 OFF",  "TRACK 7 \xC2\xB7 OFF",
    "TRACK 8 \xC2\xB7 OFF",  "TRACK 9 \xC2\xB7 OFF",  "TRACK 10 \xC2\xB7 OFF", "TRACK 11 \xC2\xB7 OFF",
    "TRACK 12 \xC2\xB7 OFF", "TRACK 13 \xC2\xB7 OFF", "TRACK 14 \xC2\xB7 OFF", "TRACK 15 \xC2\xB7 OFF",
    "TRACK 16 \xC2\xB7 OFF"};
enum Zone : int
{
    AnalogFilter = 0,
    FxMode,
    FxType,
    Xfader,
    OutputSetting,
    Strips
};
constexpr int kRailAnalog = 0, kRailMode = 1, kRailType = 2, kRailXfader = 3, kRailOutput = 4;
constexpr int kBusSend = 0, kBusMaster = 1; // the "mixer.busPage" command's slot

constexpr float stockFxTop = 286.4f;
constexpr RectF stockOutput{28.8f, L::stripY - 60.8f, 179.2f, 48.0f},
    stockXfader{28.8f, stockOutput.y - 54.4f, 179.2f, 48.0f},
    stockFilter{28.8f, 172.8f, 179.2f, 102.4f}, stockFx{28.8f, stockFxTop, 179.2f, stockXfader.y - 8 - stockFxTop};
// The Classic rail is laid out in panel pixels (1.6 lpx on the 800-wide display), so its wells keep sharp edges and
// its margins come out even: the FX card's TYPE rows start 59 pixels below its top.
constexpr float stockPx = 1.6f;
constexpr float stockTypeY = stockFx.y + 59 * stockPx;
constexpr RectF stockFxMode{stockFx.x, stockFx.y, stockFx.w, stockTypeY - stockFx.y};
constexpr RectF stockFxType{stockFx.x, stockTypeY, stockFx.w, stockFx.y + stockFx.h - stockTypeY};
constexpr double chipHoldMs = 500;

void stockValue(DrawList& dl, const UiContext& ctx, RectF box, std::string_view text, bool pressed,
                bool compact = false)
{
    const auto& p = ctx.palette;
    if (! pressed)
        draw::readoutWell(dl, p, box);
    else
        dl.fill(box, p.surface3, 3);
    const float room = box.w - 8;
    auto style = TextStyleId::Value;
    for (const auto candidate : {TextStyleId::Value, TextStyleId::ValueS, TextStyleId::Label, TextStyleId::Caption})
    {
        if (compact && candidate == TextStyleId::Value)
            continue;
        style = candidate;
        if (! ctx.measure || ctx.measure(style, text) <= room)
            break;
    }
    char shortened[256];
    const auto fitted = TrackTile::middleTruncate(text, room, style, ctx.measure, shortened, sizeof shortened);
    dl.text(box.x + box.w / 2, CapMid{box.y + box.h / 2}, Align::Centre, style, p.text1, fitted);
}

class MixerBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit MixerBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    ChannelStripModel strip(int t, bool anySolo) const noexcept
    {
        ChannelStripModel m;
        m.track = t;
        m.variant = ChannelStripModel::Variant::Mixer;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& s = h.state().tracks[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        const int colour = padColour(h, t);
        const auto& palette = theme::mixerPalette(h.state().skin);
        m.colour = theme::trackColour(palette, colour);
        m.colourDim = theme::trackColour(palette, colour, true);
        m.hasContent = s.hasContent;
        m.selected = t == h.state().selectedTrack;
        const float volume = trackParam(h, "track.volume", t, 100);
        m.faderDb = volumeDb(volume);
        m.volume01 = volume / 127;
        m.pan = trackParam(h, "track.pan", t) / 64.0f;
        m.send01 = trackParam(h, "send.amount", t) / 127.0f;
        // UiSync also marks solo-excluded tracks muted. The wide mixer gives those their own chip state.
        m.mute = trackFlag(h, "track.mute", t) || (! wideMixer() && s.muted);
        m.solo = trackFlag(h, "track.solo", t) || s.soloed;
        m.otherSolo = anySolo && ! m.solo;
        const int mode = trackMode(h, t);
        m.midi = mode == 1 || mode == 3;
        drawnMidi_[static_cast<std::size_t>(t - 1)] = m.activity = h.feeds().midi(t);
        if (m.midi)
        {
            const float level = trackParam(h, "midi.mix.volume", t, -1);
            const float pan = trackParam(h, "midi.mix.pan", t, -1);
            m.volume01 = (level < 0 ? 100.0f : level) / 127.0f;
            m.faderDb = volumeDb(level < 0 ? 100.0f : level);
            m.pan = pan < 0 ? 0.0f : (pan - 64.0f) / 64.0f;
            const float send = trackParam(h, "midi.mix.send", t, -1);
            m.showMidiSend = send >= 0;
            m.send01 = std::max(0.0f, send) / 127.0f;
        }
        char buf[24];
        auto out = trackLabel(h, "track.output", t, buf, sizeof buf); // the short form (`3-4`) on the strip
        if (out.substr(0, 3) == "OUT")
            out.remove_prefix(3);
        // USB OUT instead (one or the other): `USB3-4` in the accent, warn while the interface does not play it.
        if (const int usb = static_cast<int>(std::lround(trackParam(h, "track.directOut", t))); usb != 0)
        {
            out = popups::usbOutputShort(usb, buf, sizeof buf);
            m.usbOut = true;
            m.usbAbsent =
                ! popups::usbOutputPresent(h.viewAs<popups::InputSourcesView>(popups::kInputSourcesView), usb);
        }
        outText_[static_cast<std::size_t>((t - 1) & (kTracks - 1))].set(out);
        const auto shown = outText_[static_cast<std::size_t>((t - 1) & (kTracks - 1))].view();
        m.outAssign = m.midi || shown.empty() ? std::string_view("--") : shown;
        const auto& lv = h.feeds().track(t);
        for (int ch = 0; ch < 2; ++ch)
        {
            m.levelDb[ch] = lv.db[ch];
            m.peakDb[ch] = lv.peakDb[ch];
        }
        m.showHold = true;
        m.holdDb = lv.holdDb;
        m.motionLane = motionMark(h, t, {"track.volume", "track.pan", "send.amount"}, m.motion);
        drawnHold_[static_cast<std::size_t>((t - 1) & (kTracks - 1))] = lv.holdDb;
        liveStrip(h, t, m); // the heard VOLUME, PAN and SEND (gui/screens/mixer/LiveStrip.h)
        return m;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const bool anySolo = soloCount() != 0;
        const bool classic = wideMixer();
        for (int t = 1; t <= kTracks; ++t)
        {
            const auto model = strip(t, anySolo);
            if (classic)
                ChannelStrip::drawClassic(dl, ctx, model);
            else
                ChannelStrip::draw(dl, ctx, model);
        }
        const auto send = bus(ctx, "send", "project.sendVolume");
        const auto master = bus(ctx, "master", "project.masterVolume");
        if (classic)
            Meter::drawClassicBusPair(dl, ctx, send, master);
        else
            Meter::drawBusPair(dl, ctx, "SEND", send, "MASTER", master);
        if (host_ != nullptr)
        {
            drawnUsbOutputs_ =
                popups::usbOutputCount(host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView));
            drawnLiveSerial_ = liveStripSerial(host_->values());
        }
    }

    const StripSpec* contextualStrip() const override
    {
        if (host_ == nullptr)
            return nullptr;
        const int mode = trackMode(*host_, host_->state().selectedTrack);
        return mode == 1 || mode == 3 ? &kMidiMixStrip : nullptr;
    }

    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (contextualStrip() != nullptr)
            midiMixReadout(*host_, column, c, mixLabels_);
    }

    std::string_view stripTab() const override
    {
        const int count = wideMixer() ? soloCount() : 0;
        if (count == 0)
            return {};
        soloTab_.format("TRACK %d  ·  SOLO ×%d", host_->state().selectedTrack, count);
        return soloTab_.view();
    }

    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        if (popups::usbOutputCount(host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView)) !=
            drawnUsbOutputs_)
            return true;
        const auto& f = host_->feeds();
        if (sendRedraw_.dirty(f.send(), nowMs) || masterRedraw_.dirty(f.master(), nowMs))
            return true;
        // A peak readout changed (still falling after the bars went silent).
        if (f.peakReadoutUpdatePending() || f.send().holdDb != drawnHold_[kTracks] ||
            f.master().holdDb != drawnHold_[kTracks + 1])
            return true;
        for (int t = 1; t <= kTracks; ++t)
            if (f.track(t).peakNeedsRedraw() || f.track(t).holdDb != drawnHold_[static_cast<std::size_t>(t - 1)] ||
                f.midi(t) != drawnMidi_[static_cast<std::size_t>(t - 1)])
                return true;
        return liveStripSerial(host_->values()) != drawnLiveSerial_; // a heard value moved (the strips' live marks)
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        // The body holds the focus on the strips: the rotary walks them, turning back from strip 1 hands the focus to
        // the rail's last item (the shell, on false).
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int t = host_->state().selectedTrack + e.value;
            if (t < 1)
                return false;
            host_->selectTrack(std::min(t, kTracks));
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            trackSettings();
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e, e.timeNs > 0 ? static_cast<double>(e.timeNs) / 1e6 : ctx.nowMs);
        return false;
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float y) override
    {
        if (host_ == nullptr)
            return false;
        if (zoneOf(index) == FxType && y >= 0) // a tap on a TYPE row opens the bus page on that row's slot
        {
            openBusPage(busRowAt(y));
            return true;
        }
        activate(zoneOf(index));
        return true;
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (zoneOf(index) != AnalogFilter)
            return;
        const int k = insertTrack();
        const bool active = afsValue(host_, "afs.active") >= 0.5f;
        st.value = active ? kAnalogValues[k] : kAnalogOff[k];
        st.on = active;
    }
    bool railRect(int index, const RailItemSpec&, RectF& r) const override
    {
        if (wideMixer())
        {
            constexpr RectF controls[] = {stockFilter, stockFxMode, stockFxType, stockXfader, stockOutput};
            r = controls[index];
        }
        else if (index == kRailMode)
            r = kFxMode;
        else if (index == kRailType)
            r = kFxType;
        else if (index == kRailXfader)
            r = kXfaderItem;
        else if (index == kRailOutput)
            r = kOutputItem;
        else
            return false;
        return true;
    }
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (wideMixer())
        {
            drawStockRail(index, st, dl, ctx);
            return true;
        }
        if (index == kRailAnalog)
        {
            drawAnalog(dl, ctx, st);
            return true;
        }
        if (index == kRailXfader || index == kRailOutput) // the last slot, shared (the shell's compact slots differ)
        {
            Button::draw(dl, ctx, index == kRailXfader ? kXfaderItem : kOutputItem,
                         {index == kRailXfader ? std::string_view("XFADER") : std::string_view("OUTPUT SETTING"),
                          ButtonStyle::Plain, st.disabled, st.pressed, st.focused});
            return true;
        }
        if (index != kRailMode && index != kRailType)
            return false;
        if (index == kRailMode)
            drawFxCard(dl, ctx);
        if (st.focused)
            draw::focusRing(dl, ctx.palette, index == kRailMode ? kFxMode : kFxType, tk::radiusM);
        return true;
    }
    bool railFocusEnter(int detents) override
    {
        if (host_ == nullptr)
            return false;
        host_->selectTrack(std::clamp(detents, 1, kTracks)); // past the rail's end: strip 1, then on
        return true;
    }

private:
    bool wideMixer() const noexcept
    {
        return host_ != nullptr; // All themes use the wide mixer when attached to the shell.
    }

    int soloCount() const noexcept
    {
        int count = 0;
        if (host_)
            for (int t = 1; t <= kTracks; ++t)
                count += trackFlag(*host_, "track.solo", t) || host_->state().tracks[t - 1].soloed;
        return count;
    }

    int insertTrack() const noexcept
    {
        return std::clamp(static_cast<int>(std::lround(afsValue(host_, "afs.insertTrack"))), 0, kTracks);
    }
    static int zoneOf(int railIndex) noexcept
    {
        switch (railIndex)
        {
        case kRailAnalog:
            return AnalogFilter;
        case kRailMode:
            return FxMode;
        case kRailType:
            return FxType;
        case kRailXfader:
            return Xfader;
        case kRailOutput:
            return OutputSetting;
        default:
            return Strips;
        }
    }
    // FX SETTING (FX-008, UI-267): the scene's FX mode (routing.fxMode) and the bus slots' effects (the view).
    int fxMode() const noexcept
    {
        if (host_ == nullptr || host_->values().spec("routing.fxMode") == nullptr)
            return 0;
        return std::clamp(static_cast<int>(std::lround(host_->values().get("routing.fxMode", host_->state().trackScope()))),
                          0, 2);
    }
    std::string_view busEffectName(int bus) const noexcept
    {
        const auto* v = host_ != nullptr ? host_->viewAs<MixerView>("mixer") : nullptr;
        const auto name = v == nullptr ? std::string_view {} : (bus == kBusSend ? v->sendFx : v->masterFx);
        return name.empty() ? std::string_view("NONE") : name;
    }
    // The bus a TYPE row stands for: SEND / MASTER in mode BOTH (top / bottom row), the running one otherwise.
    int busRowAt(float y) const noexcept
    {
        const int mode = fxMode();
        if (mode == 1)
            return kBusSend;
        if (mode == 2)
            return kBusMaster;
        const float split = wideMixer() ? stockTypeY + stockFxType.h / 2 : kFxCard.y + 172;
        return y < split ? kBusSend : kBusMaster;
    }
    void openBusPage(int bus)
    {
        const int mode = fxMode(); // a parity mode shows its running bus (the page's segment switches both)
        host_->command({"mixer.busPage", mode == 1 ? kBusSend : mode == 2 ? kBusMaster : bus});
        host_->open("mixer.busFx");
    }

    void drawStockRail(int index, const RailItemState& st, DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        constexpr float cx = stockFx.x + stockFx.w / 2, px = stockPx;
        // A caption by the middle of its capitals, `row` pixels below `top`, in the header captions' size: clear of
        // the card's edges (ANALOG FILTER ran to them a size up).
        const auto caption = [&](float top, float row, std::string_view text)
        { dl.text(cx, CapMid{top + row * px}, Align::Centre, TextStyleId::BodyStrong, p.text2, text); };
        const auto well = [&](float top, float row, float rows, std::string_view value, bool compact = false)
        {
            stockValue(dl, ctx, {stockFx.x + 12.8f, top + row * px, stockFx.w - 25.6f, rows * px}, value, st.pressed,
                       compact);
        };
        const auto cardFill = p.driftos || p.outlined ? p.surface2 : p.surface1;
        RectF focus;
        if (index == kRailAnalog)
        {
            focus = stockFilter;
            draw::controlFace(dl, p, focus, cardFill, 2);
            caption(focus.y, 10, "ANALOG FILTER");
            caption(focus.y, 22, "SETTING");
            const auto k = insertTrack();
            well(focus.y, 31, 26, kAnalogValues[k]);
        }
        else if (index == kRailXfader || index == kRailOutput)
        {
            focus = index == kRailXfader ? stockXfader : stockOutput;
            draw::controlFace(dl, p, focus, st.pressed ? p.surface3 : cardFill, 2);
            dl.text(cx, CapMid{focus.y + focus.h / 2}, Align::Centre, TextStyleId::Label, p.text1,
                    index == kRailXfader ? "XFADER" : "OUTPUT SETTING");
        }
        else if (index == kRailMode)
        {
            focus = stockFxMode;
            draw::controlFace(dl, p, stockFx, cardFill, 2);
            caption(stockFx.y, 12, "FX SETTING");
            caption(stockFx.y, 26, "MODE");
            well(stockFx.y, 34, 22, kFxModes[fxMode()]);
        }
        else
        {
            focus = stockFxType;
            const int mode = fxMode();
            if (mode == 0)
            {
                // Keep both routable effects visible in the same TYPE area when the project enables both buses.
                for (const auto slot : {kBusSend, kBusMaster})
                {
                    const float row = slot == kBusSend ? 65.0f : 106.0f;
                    dl.text(cx, CapMid{stockFx.y + (row + 3) * px}, Align::Centre, TextStyleId::Caption, p.text2,
                            slot == kBusSend ? "SEND" : "MASTER");
                    well(stockFx.y, row + 9, 21, busEffectName(slot), true);
                }
            }
            else
            {
                caption(stockFx.y, 78, "TYPE");
                well(stockFx.y, 87, 26, busEffectName(mode == 1 ? kBusSend : kBusMaster));
            }
        }
        if (st.focused)
            draw::focusRing(dl, p, focus, p.driftos ? tk::radiusS : 2);
    }

    // ANALOG FILTER SETTING on the narrow rail: the OptionSelector look with a short caption, the insert track as the
    // value and `OFF` in place of the chevron while the filter is inactive (`MASTER · OFF` does not fit 144 lpx).
    void drawAnalog(DrawList& dl, const UiContext& ctx, const RailItemState& st) const
    {
        const auto& p = ctx.palette;
        const auto r = L::railItem(kRailAnalog, false, kRailW);
        dl.fill(r, st.pressed ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(r.x + 16, r.y + 18, Align::Left, TextStyleId::Caption, p.text2, "ANALOG FILTER");
        const RectF box {r.x + 12, r.y + r.h - 48, r.w - 24, 36};
        dl.fill(box, p.surface1, tk::radiusS);
        const auto value = kAnalogValues[insertTrack()];
        const float offW = ctx.measure ? ctx.measure(TextStyleId::Caption, "OFF") : 24;
        const float valueW = r.w - 24 - 12 - (st.on ? 32 : offW + 14); // up to the chevron or OFF
        dl.text(r.x + 24, CapMid{box.y + 18}, Align::Left,
                fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Caption}, value, valueW),
                st.on ? p.text1 : p.text2, value);
        if (st.on)
            glyph::draw(dl, glyph::Kind::ChevronDown, r.x + r.w - 38, box.y + 8, 20, p.text3);
        else
            dl.text(r.x + r.w - 22, CapMid{box.y + 18}, Align::Right, TextStyleId::Caption, p.text3, "OFF");
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    void drawFxCard(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        // FX SETTING RailCard (mixer.md "RailCard"): MODE zone + TYPE zone with one row per running bus slot. On the
        // narrow rail a TYPE row is two lines: the bus caption over its effect's name (shrunk to fit when long).
        const auto c = kFxCard;
        dl.fill(c, p.surface2, tk::radiusM);
        dl.text(c.x + 16, c.y + 18, Align::Left, TextStyleId::Caption, p.text2, "FX SETTING");
        dl.text(c.x + 16, c.y + 46, Align::Left, TextStyleId::Caption, p.text2, "MODE");
        dl.fill({c.x + 12, c.y + 56, c.w - 24, 36}, p.surface1, tk::radiusS);
        const int mode = fxMode();
        dl.text(c.x + 24, CapMid{c.y + 74}, Align::Left, TextStyleId::BodyStrong, p.text1, kFxModes[mode]);
        glyph::draw(dl, glyph::Kind::ChevronDown, c.x + c.w - 36, c.y + 66, tk::sizeIconS, p.text3);
        draw::hline(dl, c.x + 12, c.x + c.w - 12, c.y + 102, p.border);
        dl.text(c.x + 16, c.y + 116, Align::Left, TextStyleId::Caption, p.text2, "TYPE");
        dl.text(c.x + c.w - 20, c.y + 116, Align::Centre, TextStyleId::Title, p.text3, "\xE2\x80\xBA");
        const struct
        {
            std::string_view slot, fx;
        } rows[] = {{"SEND", busEffectName(kBusSend)}, {"MASTER", busEffectName(kBusMaster)}};
        const float nameW = c.w - 24 - 16;
        int row = 0;
        for (int i = 0; i < 2; ++i)
        {
            if ((mode == 1 && i == 1) || (mode == 2 && i == 0))
                continue;
            const float yy = c.y + 130 + 42.0f * static_cast<float>(row++);
            dl.fill({c.x + 12, yy, c.w - 24, 36}, p.surface1, tk::radiusS);
            dl.text(c.x + 20, yy + 9, Align::Left, TextStyleId::Caption, p.text3, rows[i].slot);
            auto style = TextStyleId::BodyStrong;
            if (ctx.measure && ctx.measure(style, rows[i].fx) > nameW)
                style = TextStyleId::Caption;
            dl.text(c.x + 20, yy + 25, Align::Left, style, rows[i].fx == "NONE" ? p.text2 : p.text1, rows[i].fx);
        }
    }

    // A bus meter's model with its level parameter's fader marker.
    MeterModel bus(const UiContext& ctx, std::string_view binds, std::string_view level) const
    {
        auto m = Meter::bus(binds, host_ != nullptr ? &host_->feeds() : nullptr,
                            host_ != nullptr ? &host_->state() : nullptr, ctx.nowMs);
        const auto volume = host_ != nullptr ? trackParam(*host_, level, 1, 100) : 100.0f;
        m.faderDb = volumeDb(volume);
        m.volume01 = volume / 127;
        m.showHold = true;
        (binds == "send" ? sendRedraw_ : masterRedraw_).record(m);
        drawnHold_[binds == "send" ? kTracks : kTracks + 1] = m.holdDb;
        return m;
    }

    // Focus order (the shell's rail, then the strips): ANALOG FILTER → MODE → TYPE → XFADER → OUTPUT SETTING → strips 1 … 16.
    void activate(int zone)
    {
        switch (zone)
        {
        case AnalogFilter:
            analogFilterPopup();
            break;
        case FxMode:
        {
            ListRequest req;
            req.title = "FX MODE";
            for (int i = 0; i < 3; ++i)
                req.items.push_back({kFxModes[i], {}, {}, i});
            req.items.push_back({"SEND RETURN ROUTING", {}, {}, -1});
            req.current = fxMode();
            req.onChoose = [this](int, const ListItem& it) // the scene's FX mode (FX-008), undoable
            {
                if (it.value < 0)
                {
                    sendReturnSettings();
                    return;
                }
                if (host_->values().spec("routing.fxMode") != nullptr)
                    host_->values().set("routing.fxMode", host_->state().trackScope(), static_cast<float>(it.value));
            };
            host_->showList(std::move(req));
            break;
        }
        case FxType:
            openBusPage(kBusSend);
            break;
        case Xfader:
            host_->open("xfader");
            break;
        case OutputSetting:
            host_->open("mixer.output");
            break;
        default:
            break;
        }
    }

    void sendReturnSettings()
    {
        auto* h = host_;
        ListRequest req;
        req.title = "SEND RETURN";
        req.items = {{"AFTER MASTER FX", {}, {}, 0}, {"INTO MASTER FX", {}, {}, 1}};
        req.current = h->values().get("project.sendIntoMaster", 0) >= 0.5f ? 1 : 0;
        req.onChoose = [h](int, const ListItem& it) {
            h->values().set("project.sendIntoMaster", 0, static_cast<float>(it.value));
        };
        h->showList(std::move(req));
    }

    void trackSettings()
    {
        auto* h = host_;
        const int track = h->state().selectedTrack;
        const auto scope = h->state().trackScope();
        static constexpr std::string_view audioKeys[] = {"send.postFader", "track.output", "track.mute", "track.solo"};
        static constexpr std::string_view midiKeys[] = {"midi.mix.volume", "midi.mix.pan", "midi.mix.send",
            "midi.mixCc.volume", "midi.mixCc.pan", "midi.mixCc.send", "track.mute", "track.solo"};
        const bool midi = contextualStrip() != nullptr;
        const std::span<const std::string_view> keys = midi ? std::span<const std::string_view>(midiKeys)
                                                            : std::span<const std::string_view>(audioKeys);
        SettingRequest req;
        req.title = midi ? "MIDI MIXER" : "TRACK MIXER";
        for (auto key : keys)
        {
            const auto* spec = h->values().spec(key);
            if (spec == nullptr)
                return;
            SettingRow row;
            row.label = spec->label;
            row.spec = spec;
            row.value = trackParam(*h, key, track);
            req.rows.push_back(std::move(row));
        }
        req.onCommit = [h, scope, keys](int row, int, float value) {
            if (row >= 0 && row < static_cast<int>(std::size(keys)))
                h->values().set(keys[row], scope, value);
        };
        h->showSetting(std::move(req));
    }

    // ANALOG FILTER SETTING (mixer.md "Popups"; UID-556/557): enum rows carry the labels, DRIVE and HP CUTOFF are
    // numeric rows stepped by their columns. Each confirmed row is written through the host's values (project scope);
    // PROCESSOR › EXTERNAL opens the loop's page (`mixer.afs`, AFS-005).
    void analogFilterPopup()
    {
        static constexpr std::string_view kRows[] = {"afs.insertTrack", "afs.insertOrder", "afs.active",
                                                     "afs.processor",   "afs.drive",       "afs.hpCutoff"};
        SettingRequest req;
        req.title = "ANALOG FILTER SETTING";
        const bool master = insertTrack() == 0;
        for (const auto key : kRows)
        {
            const auto* p = afsParam(key);
            SettingRow row;
            row.label = p->column.label;
            const float v = afsValue(host_, key);
            if (! p->labels.empty())
            {
                row.options.assign(p->labels.begin(), p->labels.end());
                row.current = static_cast<int>(std::lround(v - p->column.minValue));
            }
            else
            {
                row.spec = &p->column;
                row.value = v;
            }
            row.disabled = key == std::string_view("afs.insertOrder") && master;
            req.rows.push_back(std::move(row));
        }
        req.onCommit = [this](int row, int option, float value)
        {
            if (row < 0 || row >= static_cast<int>(std::size(kRows)) || host_ == nullptr)
                return;
            const auto* p = afsParam(kRows[row]);
            const bool numeric = p->labels.empty();
            host_->values().set(kRows[row], 0, numeric ? value : p->column.minValue + static_cast<float>(option));
            if (kRows[row] == std::string_view("afs.processor"))
                host_->open("mixer.afs"); // the loop's page: its ports and latency (AFS-005)
        };
        host_->showSetting(std::move(req));
    }

    bool touchAt(const hal::ControlEvent& e, double nowMs)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (pressedChip_ && (e.value == touch::kUp || e.value == touch::kDrag))
        {
            const int track = pressedChip_;
            const bool inside = contains(ChannelStrip::mixerLayout(track, true).mute, x, y);
            if (! inside || e.value == touch::kUp)
                pressedChip_ = 0;
            if (inside && e.value == touch::kUp)
            {
                const auto id = chipShift_ || nowMs - chipDownMs_ >= chipHoldMs ? "track.solo" : "track.mute";
                setTrackParam(*host_, id, track, trackFlag(*host_, id, track) ? 0.0f : 1.0f);
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            dragTrack_ = 0;
            return true;
        }
        if (e.value == touch::kDrag && dragTrack_ > 0)
        {
            setFaderFromY(dragTrack_, y);
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        pressedChip_ = 0;
        dragTrack_ = 0;
        const bool wide = wideMixer();
        for (int t = 1; t <= kTracks; ++t)
        {
            const auto layout = ChannelStrip::mixerLayout(t, wide, true);
            const auto r = layout.strip;
            const float gutter = wide ? 0.8f : 2;
            if (! contains({r.x - gutter, r.y, r.w + 2 * gutter, r.h}, x, y))
                continue;
            host_->selectTrack(t);
            std::uint8_t mark = 0; // an M badge: RECORDED MOTION on its lane, SHIFT = clear it (the app asks)
            if (const int lane = motionMark(*host_, t, {"track.volume", "track.pan", "send.amount"}, mark);
                lane >= 0 && contains(ChannelStrip::motionBadge(t, wide, true), x, y))
                host_->command({"motion.open", t - 1, lane, host_->state().shift ? 1 : 0});
            else if (wide && contains(layout.mute, x, y))
            {
                pressedChip_ = t;
                chipShift_ = host_->state().shift;
                chipDownMs_ = nowMs;
            }
            else if (contains(layout.mute, x, y))
                setTrackParam(*host_, "track.mute", t, trackFlag(*host_, "track.mute", t) ? 0.0f : 1.0f);
            else if (contains(layout.solo, x, y))
                setTrackParam(*host_, "track.solo", t, trackFlag(*host_, "track.solo", t) ? 0.0f : 1.0f);
            else if (contains(layout.meter, x, y))
            {
                dragTrack_ = t; // the fader follows the finger (UID-561)
                setFaderFromY(t, y);
            }
            return true;
        }
        return false;
    }

    void setFaderFromY(int t, float y)
    {
        if (! host_)
            return;
        const int mode = trackMode(*host_, t);
        const auto key = mode == 1 || mode == 3 ? "midi.mix.volume" : "track.volume";
        // Every attached mixer uses the wide strip, in every theme.
        const auto meter = ChannelStrip::mixerLayout(t, true, true).meter;
        const float inset = Meter::kClassicFaderInset;
        const auto volume = std::round(127 * std::clamp((meter.bottom() - inset - y) / (meter.h - 2 * inset), 0.0f, 1.0f));
        setTrackParam(*host_, key, t, volume);
    }

    ScreenHost* host_;
    int dragTrack_ = 0;
    int pressedChip_ = 0;
    bool chipShift_ = false;
    double chipDownMs_ = 0;
    mutable std::array<FixedText<12>, 3> mixLabels_ {};
    mutable FixedText<32> soloTab_;
    mutable std::array<MidiMeter, kTracks> drawnMidi_ {};
    mutable std::array<float, kTracks + 2> drawnHold_ {}; // the readouts last drawn (16 tracks, SEND, MASTER)
    mutable MeterRedraw sendRedraw_, masterRedraw_;
    mutable std::array<FixedText<8>, base::kTracks> outText_ {};
    mutable int drawnUsbOutputs_ = 0;
    mutable std::uint32_t drawnLiveSerial_ = 0; // the live serial the strips' marks were drawn at
};

std::unique_ptr<Widget> makeMixer(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MixerBody>(a);
}

constexpr StripSpec kMixerStrip {"TRACK {track}",
                                 {"track.volume", "track.pan", "send.amount", "project.headphoneVolume",
                                  "project.sendVolume", "project.masterVolume"},
                                 1u << 3};
// The rail: the selectors run this screen's popups (railActivate); FX SETTING's MODE and TYPE zones are two items
// drawn as one card.
constexpr RailItemSpec kMixerRail[] = {{RailItemSpec::Kind::Option, "ANALOG FILTER SETTING"},
                                       {RailItemSpec::Kind::Option, "FX MODE"},
                                       {RailItemSpec::Kind::Button, "FX TYPE"},
                                       {RailItemSpec::Kind::Button, "XFADER", "xfader"},
                                       {RailItemSpec::Kind::Button, "OUTPUT SETTING", "mixer.output"}};
} // namespace

void registerMixer(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ChannelStrip", &makeMixer);
    screens.add(ScreenSpec {.id = "mixer",
                            .title = "MIXER",
                            .parent = "home",
                            .body = BodyTemplate::RailContentMeters2,
                            .contextBar = ContextBarKind::Menu,
                            .rail = kMixerRail,
                            .bodyComponent = "ChannelStrip",
                            .strip = kMixerStrip,
                            .alignToPads = true});
}
} // namespace gui::screens
