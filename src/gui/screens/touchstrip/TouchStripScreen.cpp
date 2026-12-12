// TOUCH STRIP SETTING (USER1 / USER2) (07-ui-design/screens/utility.md "Layout — TOUCH STRIP SETTING"; UI-331…333,
// UID-881…885 as constraints; RIB-004/006/011; v1 ui/screens/touchstrip/TouchStripScreen.cpp). Template rail+content,
// context bar menu (UTILITY lit), breadcrumb HOME › UTILITY › TOUCH STRIP SETTING (USER1). Rail DELETE; body:
// PanelTitle `USER1` + `n of 8 assigned`, the column header (# · PARAMETER · BOTTOM VALUE · TOP VALUE), the eight places
// (`MODULE › NAME`, BOTTOM, TOP, ›; an empty place says "— empty · push to assign"), and the StripPreview of the
// focused place. Strip tab `USER1 · n`, columns 1–2 BOTTOM VALUE / TOP VALUE of the focused place in the target
// parameter's range and format (disabled on an empty place).
//   - The rotary moves over the eight places (UI-331); past place 1 it reaches DELETE, past DELETE the places again.
//   - Push (or a tap on the focused place) opens SELECT PARAMETER (the popup layer's list of strip targets; choosing
//     assigns the target, NONE removes it). DELETE (disabled on an empty place) asks first (UI-332, UI-296) and removes
//     the item (the later items move up). Both name the place with "ribbon.selectPlace" first (Commands.md).
//   - Encoders 1–2: BOTTOM / TOP in the target's steps (coarse / SHIFT fine) over its range, written as the
//     ParamSource values ribbon.userBottom / ribbon.userTop (0–1) at scope set × 8 + place; BOTTOM may exceed TOP (an
//     inverted strip).
//   - AFTERTOUCH SETTING adds a RELEASE column (own design, model/AftertouchLaw.h): encoder 3 = the focused place's
//     own RELEASE (ribbon.atPlaceRelease at its scope; PROJECT = the project's), encoder 4 = the project's AT RELEASE
//     (ribbon.atRelease).
#include "gui/screens/touchstrip/TouchStripView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/StripPreview.h"
#include "gui/widgets/TrackTile.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace gui::screens
{
namespace touchstrip
{
std::unique_ptr<Widget> performance(const BodyArgs&, int);
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr float kListX = 224, kListW = 808, kRowsY = 236, kRowH = 44;
constexpr const char* kAtPlaceRelease = "ribbon.atPlaceRelease";
constexpr const char* kAtRelease = "ribbon.atRelease";
// The value columns' x in a row: USER1 / USER2 (BOTTOM, TOP), AFTERTOUCH (BOTTOM, TOP, RELEASE).
struct Columns
{
    float bottom, top, release;
};
// AFTERTOUCH's three value columns: BOTTOM VALUE's heading keeps 24 lpx to TOP VALUE's (at 440 / 560 it kept 8).
constexpr Columns kUserColumns {520, 672, 0}, kAtColumns {420, 556, 680};

#define APP_PLACE(SET, N) StripSpec{ #SET " \xC2\xB7 " #N, {"ribbon.userBottom", "ribbon.userTop", "", "", "", ""}}
// AFTERTOUCH SETTING: knob 3 = the place's own RELEASE, knob 4 = the project's AT RELEASE (model/AftertouchLaw.h).
#define APP_AT_PLACE(N)                                                                                                \
    StripSpec                                                                                                          \
    {                                                                                                                  \
        "PRESSURE \xC2\xB7 " #N, { "ribbon.userBottom", "ribbon.userTop", kAtPlaceRelease, kAtRelease, "", "" }      \
    }
constexpr StripSpec kPlaceStrips[kAftertouchMappingBank + 1][kPlaces] = {
    {APP_PLACE(USER1, 1), APP_PLACE(USER1, 2), APP_PLACE(USER1, 3), APP_PLACE(USER1, 4), APP_PLACE(USER1, 5), APP_PLACE(USER1, 6),
     APP_PLACE(USER1, 7), APP_PLACE(USER1, 8)},
    {APP_PLACE(USER2, 1), APP_PLACE(USER2, 2), APP_PLACE(USER2, 3), APP_PLACE(USER2, 4), APP_PLACE(USER2, 5), APP_PLACE(USER2, 6),
     APP_PLACE(USER2, 7), APP_PLACE(USER2, 8)},
    {APP_AT_PLACE(1), APP_AT_PLACE(2), APP_AT_PLACE(3), APP_AT_PLACE(4), APP_AT_PLACE(5), APP_AT_PLACE(6),
     APP_AT_PLACE(7), APP_AT_PLACE(8)}};
#undef APP_PLACE
#undef APP_AT_PLACE

class TouchStripBody final : public Widget, public RailOwner, public StripOwner
{
public:
    TouchStripBody(const BodyArgs& a, int set) noexcept : host_(a.host), set_(set) { bind(); }
    RectF bounds() const noexcept override { return {kListX, L::contentTop, 1040, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        // Resolve the selected track's labels once for all rows and the preview.
        const auto* v = view();
        std::array<const ColumnSpec*, kPlaces> specs {};
        int count = 0;
        for (int i = 0; i < kPlaces; ++i)
        {
            specs[i] = targetOf(v, i);
            count += specs[i] != nullptr ? 1 : 0;
        }
        // PanelTitle (project.md): USER1, right "n of 8 assigned".
        dl.fill({kListX, 152, kListW, 48}, p.surface1, tk::radiusM);
        dl.fill({kListX, 192, kListW, 8}, p.surface1);
        draw::hline(dl, kListX, kListX + kListW, 200, p.border);
        dl.text(kListX + 24, CapMid{176}, Align::Left, p.driftos ? TextStyleId::Value : TextStyleId::Title, p.text1,
                set_ == kAftertouchMappingBank ? "AFTERTOUCH" : (set_ == 0 ? "USER1" : "USER2"));
        if (v != nullptr && v->scratchMode && set_ != kAftertouchMappingBank)
        {
            const std::string_view badge =
                v->scrubDirect ? "SCRATCH \xC2\xB7 DIRECT" : "SCRATCH \xC2\xB7 VELOCITY";
            const float textW =
                ctx.measure ? ctx.measure(TextStyleId::Caption, badge) : 8.0f * static_cast<float>(badge.size());
            const RectF pill {kListX + 220.0f, 164.0f, textW + 20.0f, 24.0f};
            dl.fill(pill, p.accentWeak, tk::radiusXs);
            dl.stroke(pill, p.accent, 1.0f, tk::radiusXs);
            dl.text(pill.x + pill.w * 0.5f, CapMid{176}, Align::Centre, TextStyleId::Caption, p.text1, badge);
        }
        char buf[32];
        std::snprintf(buf, sizeof buf, "%d of %d assigned", count, kPlaces);
        dl.text(kListX + kListW - 24, CapMid{176}, Align::Right, TextStyleId::Body, p.text2, buf);
        dl.fill({kListX, 200, kListW, 36}, p.surface3);
        const bool at = set_ == kAftertouchMappingBank;
        const Columns& cols = at ? kAtColumns : kUserColumns;
        // One size for the row of headings: DRIFTOS's is a size up where the widest of them clears the next column
        // (AFTERTOUCH's three value columns stand closer than USER's two).
        const auto caption = p.driftos ? fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption},
                                                  "BOTTOM VALUE", cols.top - cols.bottom - 16)
                                       : TextStyleId::Caption;
        dl.text(kListX + 24, CapMid{218}, Align::Left, caption, p.text2, "#");
        dl.text(kListX + 72, CapMid{218}, Align::Left, caption, p.text2, "PARAMETER");
        dl.text(kListX + cols.bottom, CapMid{218}, Align::Left, caption, p.text2, "BOTTOM VALUE");
        dl.text(kListX + cols.top, CapMid{218}, Align::Left, caption, p.text2, "TOP VALUE");
        if (at)
            dl.text(kListX + cols.release, CapMid{218}, Align::Left, caption, p.text2, "RELEASE");
        const bool bodyFocus = ctx.focus.focused < 0;
        for (int i = 0; i < kPlaces; ++i)
        {
            const RectF row {kListX, kRowsY + kRowH * static_cast<float>(i), kListW, kRowH};
            const float cy = row.y + kRowH / 2;
            dl.fill(row, i % 2 == 0 ? p.surface2 : p.surface1);
            const bool focused = bodyFocus && i == place_;
            if (focused)
            {
                draw::selectedRow(dl, p, row);
                dl.fill({row.x, row.y, 3, kRowH}, p.accent);
            }
            char n[4];
            std::snprintf(n, sizeof n, "%d", i + 1);
            dl.text(row.x + 28, CapMid{cy}, Align::Centre, TextStyleId::Body, p.text2, n);
            if (const auto* spec = specs[i])
            {
                const auto& item = place(v, i);
                const auto style = focused ? TextStyleId::BodyStrong : TextStyleId::Body;
                char fitted[160];
                const auto name = TrackTile::middleTruncate(item.path, cols.bottom - 72 - 16, style, ctx.measure,
                                                            fitted, sizeof fitted);
                dl.text(row.x + 72, CapMid{cy}, Align::Left, style, p.text1, name);
                format(*spec, item.target, bottomOf(i), buf, sizeof buf);
                dl.text(row.x + cols.bottom, CapMid{cy}, Align::Left, TextStyleId::Body, focused ? p.text1 : p.text2,
                        buf);
                format(*spec, item.target, topOf(i), buf, sizeof buf);
                dl.text(row.x + cols.top, CapMid{cy}, Align::Left, TextStyleId::Body, focused ? p.text1 : p.text2, buf);
                if (at && releaseText(i, buf, sizeof buf))
                    dl.text(row.x + cols.release, CapMid{cy}, Align::Left, TextStyleId::Body,
                            focused ? p.text1 : p.text2, buf);
            }
            else
                dl.text(row.x + 72, CapMid{cy}, Align::Left, TextStyleId::Body, p.text3,
                        "\xE2\x80\x94 empty \xC2\xB7 push to assign");
            dl.text(row.x + kListW - 24, cy, Align::Centre, TextStyleId::Title, p.text3, "\xE2\x80\xBA");
        }
        // StripPreview of the focused place.
        StripPreviewModel pm;
        char top[24] = "\xE2\x80\x94", bottom[24] = "\xE2\x80\x94";
        if (const auto* spec = specs[place_])
        {
            const auto& item = place(v, place_);
            format(*spec, item.target, topOf(place_), top, sizeof top);
            format(*spec, item.target, bottomOf(place_), bottom, sizeof bottom);
            pm.top01 = topOf(place_);
            pm.bottom01 = bottomOf(place_);
            pm.empty = false;
        }
        // The finger on the strip, whatever the strip's mode and whether the place has a target (hardware feedback:
        // the preview stayed dark while the strip was in PITCH mode or the place was empty).
        if (set_ != kAftertouchMappingBank && v != nullptr && v->contact)
            pm.livePosition = v->position;
        shownContact_ = pm.livePosition >= 0;
        pm.topText = top;
        pm.bottomText = bottom;
        StripPreview::draw(dl, ctx, pm);
    }

    bool dirty(double) const override // the finger, and the frame after release
    {
        const auto* v = view();
        return (set_ != kAftertouchMappingBank && v != nullptr && v->contact) || shownContact_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (ctx.focus.focused >= 0)
                return false; // the rail holds the focus (DELETE): the shell moves it
            if (place_ == 0 && e.value < 0)
                return false; // past place 1: the rail (DELETE)
            place_ = std::clamp(place_ + e.value, 0, kPlaces - 1);
            bind();
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            openSelect();
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            if (x < kListX || x >= kListX + kListW || y < kRowsY || y >= kRowsY + kPlaces * kRowH)
                return false;
            const int i = static_cast<int>((y - kRowsY) / kRowH);
            ctx.focus.focused = -1;
            if (i == place_)
                openSelect(); // a tap on the focused place = push
            place_ = i;
            bind();
            return true;
        }
        return false;
    }

    // --- rail: DELETE ---
    bool railFocusEnter(int) override
    {
        return true; // past DELETE: the places
    }
    void railState(int, const RailItemSpec&, RailItemState& st) const override
    {
        st.disabled = targetOf(place_) == nullptr;
    }
    bool railActivate(int, const RailItemSpec&, float, float) override
    {
        if (targetOf(place_) == nullptr || host_ == nullptr)
            return true; // disabled on an empty place
        host_->command({"ribbon.selectPlace", set_, place_});
        host_->open("utility.touchStrip.delete"); // "Remove FX1 › CUT OFF from USER1?" → ribbon.deleteItem
        return true;
    }

    // --- strip: BOTTOM / TOP VALUE in the target's format ---
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (set_ == kAftertouchMappingBank && column == 2) // the place's RELEASE: its own scope, an empty place none
        {
            c.value = host_ != nullptr ? host_->values().get(kAtPlaceRelease, scope(place_)) : 0.0f;
            c.disabled = targetOf(place_) == nullptr;
            return;
        }
        if (set_ == kAftertouchMappingBank && column == 3) // the project's AT RELEASE (one value, scope 0)
        {
            c.value = host_ != nullptr ? host_->values().get(kAtRelease, 0) : 0.0f;
            return;
        }
        if (column > 1)
            return;
        const auto* v = view();
        const auto* spec = targetOf(v, place_);
        if (spec == nullptr)
        {
            c.disabled = true;
            c.valueText = "\xE2\x80\x94";
            return;
        }
        c.value = column == 0 ? bottomOf(place_) : topOf(place_);
        format(*spec, place(v, place_).target, c.value, colText_[column], sizeof colText_[column]);
        c.valueText = colText_[column];
        c.locked = false;
        c.disabled = false;
    }
    long long stripSteps(int column, const ColumnSpec&, bool fine) const override
    {
        if (column > 1)
            return -1;
        const auto* spec = targetOf(place_);
        if (spec == nullptr)
            return 0;
        const float step = fine ? spec->fineStep : spec->coarseStep; // BOTTOM / TOP step in the target's steps
        return step > 0 ? std::llround((spec->maxValue - spec->minValue) / step) : 0;
    }
    bool stripTurn(int column, const ColumnSpec& columnSpec, int detents, bool fine) override
    {
        if (set_ == kAftertouchMappingBank && (column == 2 || column == 3) && host_ != nullptr)
        {
            if (column == 2 && targetOf(place_) == nullptr)
                return true; // disabled on an empty place
            const auto key = column == 2 ? std::string_view(kAtPlaceRelease) : std::string_view(kAtRelease);
            const std::uint16_t at = column == 2 ? scope(place_) : 0;
            host_->values().set(key, at, columnSpec.clamp(host_->values().get(key, at) + static_cast<float>(detents)));
            return true;
        }
        if (column > 1)
            return false;
        const auto* spec = targetOf(place_);
        if (spec == nullptr)
            return true; // disabled
        const double span = std::max(1e-6, static_cast<double>(spec->maxValue - spec->minValue));
        const double step = static_cast<double>(fine ? spec->fineStep : spec->coarseStep) / span * detents;
        const auto key = column == 0 ? std::string_view("ribbon.userBottom") : std::string_view("ribbon.userTop");
        const double now = static_cast<double>(column == 0 ? bottomOf(place_) : topOf(place_));
        host_->values().set(key, scope(place_), static_cast<float>(std::clamp(now + step, 0.0, 1.0)));
        return true;
    }

private:
    const TouchStripView* view() const
    {
        return host_ != nullptr ? host_->viewAs<TouchStripView>(kTouchStripView) : nullptr;
    }
    const TouchStripView::Place& place(const TouchStripView* v, int i) const
    {
        static const TouchStripView::Place empty {}; // rt-ok: message thread
        if (v == nullptr)
            return empty;
        return v->user[static_cast<std::size_t>(set_)][static_cast<std::size_t>(std::clamp(i, 0, kPlaces - 1))];
    }
    std::uint16_t scope(int i) const noexcept { return static_cast<std::uint16_t>(set_ * kPlaces + i); }
    float bottomOf(int i) const { return host_->values().get("ribbon.userBottom", scope(i)); }
    float topOf(int i) const { return host_->values().get("ribbon.userTop", scope(i)); }
    // An AFTERTOUCH SETTING place's RELEASE as the list shows it ("PROJECT", "250 ms").
    bool releaseText(int i, char* buf, int n) const
    {
        const auto* spec = host_->values().spec(kAtPlaceRelease);
        return spec != nullptr && spec->formatValue(host_->values().get(kAtPlaceRelease, scope(i)), buf, n) > 0;
    }
    const ColumnSpec* targetOf(int i) const { return targetOf(view(), i); }
    const ColumnSpec* targetOf(const TouchStripView* v, int i) const
    {
        if (host_ == nullptr || i < 0 || i >= kPlaces)
            return nullptr;
        const auto& p = place(v, i);
        return p.target.empty() ? nullptr : host_->values().spec(p.target);
    }
    // A normalised item value in the target's units and format ("0.0 st": the catalogue's unit after the value).
    static void format(const ColumnSpec& spec, std::string_view key, float v01, char* buf, int n)
    {
        const float v = spec.minValue + v01 * (spec.maxValue - spec.minValue);
        int len = spec.formatValue(spec.kind == ColumnSpec::Kind::Continuous ? v : std::round(v), buf, n);
        if (len <= 0)
            buf[0] = 0, len = 0;
        const auto* p = params::find(key);
        const std::string_view unit = p != nullptr ? p->unit : std::string_view();
        if (! unit.empty() && len > 0 && len + 1 + static_cast<int>(unit.size()) < n)
            std::snprintf(buf + len, static_cast<std::size_t>(n - len), " %.*s", static_cast<int>(unit.size()),
                          unit.data());
    }
    void bind()
    {
        if (host_ != nullptr)
            host_->bindStrip(&kPlaceStrips[set_][place_ & (kPlaces - 1)]);
    }
    void openSelect()
    {
        if (host_ == nullptr)
            return;
        host_->command({"ribbon.selectPlace", set_, place_});
        host_->open("utility.touchStrip.select"); // SELECT PARAMETER → ribbon.assignItem / ribbon.deleteItem
    }

    ScreenHost* host_;
    int set_ = 0, place_ = 0;
    mutable char colText_[2][24] {};
    mutable bool shownContact_ = false; // the last frame drew a finger (one more frame after release clears it)
};

std::unique_ptr<Widget> makeTouchStrip(const ScreenSpec& s, const BodyArgs& a)
{
    if (s.id == "utility.aftertouch")
        return std::make_unique<TouchStripBody>(a, kAftertouchMappingBank);
    return performance(a, s.id == "utility.touchStrip.live" ? -1 : s.id == "utility.touchStrip.user2" ? 1 : 0);
}

constexpr RailItemSpec kStripRail[] = {{RailItemSpec::Kind::Button, "DELETE"}};
} // namespace
} // namespace touchstrip

void registerTouchStrip(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TouchStripSetting", &touchstrip::makeTouchStrip);
    for (const auto id : {"utility.touchStrip.user1", "utility.touchStrip.user2", "utility.touchStrip.live"})
        screens.add(ScreenSpec{.id = id,
                               .title = "TOUCH STRIP",
                               .parent = std::string_view(id) == "utility.touchStrip.live" ? "home" : "utility.pads",
                               .body = BodyTemplate::Full,
                               .contextBar = ContextBarKind::TrackContext,
                               .rail = {},
                               .bodyComponent = "TouchStripSetting",
                               .strip = {.tab = "TOUCH STRIP", .columns = {}}});
    screens.add(ScreenSpec {.id = "utility.aftertouch",
                            .title = "AFTERTOUCH SETTING",
                            .parent = "utility.pads",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::Menu,
                            .rail = touchstrip::kStripRail,
                            .bodyComponent = "TouchStripSetting",
                            .strip = {"AFTERTOUCH", {"ribbon.userBottom", "ribbon.userTop", touchstrip::kAtPlaceRelease,
                                                     touchstrip::kAtRelease, "", ""}}});
}
} // namespace gui::screens
