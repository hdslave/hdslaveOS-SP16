// AUTOMATION (TRACK MENU › AUTOMATION): step locks and recorded curves for the selected track and pattern.
// Locks sharing a parameter with a recorded curve appear as dots on the same lane. Template full, trackContext.
//   - Header: MOTION RECORD (track.motionRec, red when enabled), the scene / pattern / length.
//   - Lanes (4 visible, the list scrolls with the selection): a touch on a lane's graph selects it and draws — every
//     step the finger crosses gets the value at the finger's height (ParamSource::setLock); a touch on the name
//     selects the lane only. A rotary push zooms the lane or opens MOTION for a recorded-only parameter.
//   - Zoom (only from the rotary push; a touch never zooms): the lane fills the body under the header, with its value
//     scale and step numbers. The rotary moves the cursor step, a push adds the cursor step's point (the value the
//     track plays there) or removes it when it is there, a touch draws. BACK returns to the lanes (LeaveGuard); the
//     zoom also ends when the lane goes (CLEAR, undo) or the track changes.
//   - Knob strip: STEP moves the cursor along the pattern, the lane's parameter writes the cursor step's value.
//   - ADD PARAMETER: popup `motion.addParameter` (the lockable parameters without a lane); CLEAR STEP removes the
//     cursor step's point, CLEAR PARAMETER the lane, CLEAR ALL (asks, the domain's message) every lane. Commands in
//     motion/Commands.md; the lanes come from the "motion" view (MotionView.h).
//   - MOTION (track.motionLanes, MotionLanesScreen.cpp) shows the recorded lanes with ON / OFF and CLEAR.
#include "gui/screens/motion/MotionLanesView.h"
#include "gui/screens/motion/MotionView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/Toggle.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kSlots = MotionView::kSlotBits; // the lock slots MotionView can name (two 64-bit words)
constexpr int kMaxLanes = kSlots + 32;        // lock slots plus recorded-only lanes (e.g. CC3 / CC4)
constexpr int kRecordedBuckets = 8;           // curve samples per step in MotionLanesView
constexpr int kSteps = base::kStepsPerPattern;
constexpr int kVisibleLanes = 4;
constexpr int kBeatSteps = 4, kBarSteps = base::kStepsPerBar;
constexpr float kLaneY = 216, kLaneH = 80, kLaneGap = 0;
constexpr float kNameX = 32, kPlotX = 264, kPlotR = 1240, kPlotPad = 8;
constexpr RectF kRecToggle {968, 152, 296, 56};
constexpr int kButtons = 5, kRecorded = kButtons - 1;
constexpr std::string_view kButtonLabels[kButtons] = {"ADD PARAMETER", "CLEAR STEP", "CLEAR PARAMETER", "CLEAR ALL",
                                                      "MOTION"};
constexpr RectF buttonRect(int i) noexcept
{
    return {16 + 252 * static_cast<float>(i), 552, 240, 64};
}
constexpr RectF laneRect(int row) noexcept
{
    return {16, kLaneY + (kLaneH + kLaneGap) * static_cast<float>(row), 1248, kLaneH - 4};
}
// The zoomed lane: under the header to the bottom of the body; its plot leaves a gutter for the value scale (left)
// and a row for the step numbers (below).
constexpr RectF kZoomRect {16, kLaneY, 1248, L::contentBottom - kLaneY};
constexpr float kZoomScaleW = 120, kZoomStepsH = 32;

// The STEP column (v1's UI-only motion.step: never saved, never sent; the page handles its turns).
const ColumnSpec kStepColumn = [] {
    ColumnSpec c;
    c.label = "STEP";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = 1;
    c.maxValue = base::kStepsPerPattern;
    return c;
}();

// The value `spec` takes at height `y01` (0 = bottom, 1 = top) of a lane: clamped, integral for integer and enum kinds
// (v1 motion::valueAt).
float valueAt(const ColumnSpec& spec, float y01) noexcept
{
    const float v = spec.minValue + std::clamp(y01, 0.0f, 1.0f) * (spec.maxValue - spec.minValue);
    return spec.kind == ColumnSpec::Kind::Continuous ? spec.clamp(v) : spec.clamp(std::round(v));
}

class MotionBody final : public Widget, public StripOwner, public LeaveGuard
{
public:
    explicit MotionBody(const BodyArgs& a) noexcept : host_(a.host)
    {
        if (host_ != nullptr)
            track_ = host_->state().selectedTrack;
    }

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        const auto rows = refresh();
        const auto& p = ctx.palette;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        const auto colour = padInk(h, t);

        // Header.
        header_.format("TRACK %d", t);
        dl.fill({16, 152, 104, 56}, colour, tk::radiusS);
        dl.text(68, CapMid{180}, Align::Centre, TextStyleId::Label, p.onAccent, header_.view());
        dl.text(136, CapMid{180}, Align::Left, TextStyleId::Title, p.text1, "AUTOMATION");
        info_.format("SCENE %02d \xC2\xB7 PATTERN %02d \xC2\xB7 %d STEPS", st.scene, st.pattern, length_);
        dl.text(296, CapMid{180}, Align::Left, TextStyleId::Caption, p.text2, info_.view());
        const bool rec = trackFlag(h, "track.motionRec", t);
        Toggle::draw(dl, ctx, kRecToggle,
                     {rec ? "MOTION RECORD: ON" : "MOTION RECORD: OFF", rec, false, false, focus_ == kRecItem, p.rec},
                     Toggle::Lamp::FullWidth);

        if (const int z = zoomLane(); z >= 0)
        {
            drawZoom(dl, ctx, z, recordedOf(z, rows), colour);
            drawPlayhead(dl, ctx, zoomPlot(), zoomPlot().y, zoomPlot().h);
            return;
        }

        // Lanes.
        if (laneCount_ == 0)
        {
            draw::plotPanel(dl, p, {16, kLaneY, 1248, kLaneH * kVisibleLanes - 4}, tk::radiusM);
            dl.text(640, kLaneY + 130, Align::Centre, TextStyleId::Label, p.text2, "NO AUTOMATION ON THIS TRACK");
            dl.text(640, kLaneY + 162, Align::Centre, TextStyleId::Caption, p.text3,
                    "Enable MOTION RECORD, arm REC and play, then turn a knob \xE2\x80\x94 or ADD PARAMETER and draw");
        }
        for (int row = 0; row < kVisibleLanes; ++row)
        {
            const int lane = top_ + row;
            if (lane >= laneCount_)
                break;
            drawLane(dl, ctx, row, lane, recordedOf(lane, rows), colour);
        }
        // Playhead across the lanes.
        if (laneCount_ > 0)
        {
            const int visible = std::min(kVisibleLanes, laneCount_ - top_);
            drawPlayhead(dl, ctx, listPlot(laneRect(0)), kLaneY, kLaneH * static_cast<float>(visible) - 4);
        }
        // Scroll hint.
        if (laneCount_ > kVisibleLanes)
        {
            scroll_.format("%d\xE2\x80\x93%d / %d", top_ + 1, std::min(laneCount_, top_ + kVisibleLanes), laneCount_);
            dl.text(kRecToggle.x - 16, CapMid{180}, Align::Right, TextStyleId::Caption, p.text3, scroll_.view());
        }

        // Buttons.
        const int sel = selectedLane();
        for (int i = 0; i < kButtons; ++i)
        {
            const bool disabled =
                (i == 1 && (sel < 0 || lane(sel).slot < 0)) || (i > 1 && i != kRecorded && laneCount_ == 0);
            Button::draw(dl, ctx, buttonRect(i),
                         {kButtonLabels[i], i == 3 ? ButtonStyle::Destructive : ButtonStyle::Plain, disabled, false,
                          focus_ == buttonItem(i)});
        }
    }

    bool dirty(double) const override { return host_ != nullptr && host_->state().playing; }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        refresh();
        const int zoom = zoomLane();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (zoom >= 0)
                cursor_ = std::clamp(cursor_ + e.value, 0, length_ - 1);
            else
                moveFocus(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (zoom >= 0)
                togglePoint(zoom);
            else
                activate(focus_);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            const bool drawing = stroke_.lane >= 0;
            stroke_ = {};
            return drawing;
        }
        if (e.value == touch::kDrag)
        {
            if (stroke_.lane < 0)
                return false;
            drawAt(stroke_.lane, x, y);
            return true;
        }
        // A popup can take the previous lift.
        stroke_ = {};
        if (contains(kRecToggle, x, y))
        {
            if (zoom < 0)
                focus_ = kRecItem;
            activate(kRecItem);
            return true;
        }
        if (zoom >= 0) // the zoomed lane: a touch on it draws
        {
            if (! contains(kZoomRect, x, y))
                return contains(bounds(), x, y);
            beginStroke(zoom, x, y);
            return true;
        }
        for (int i = 0; i < kButtons; ++i)
            if (contains(buttonRect(i), x, y))
            {
                activate(buttonItem(i));
                return true;
            }
        for (int row = 0; row < kVisibleLanes && top_ + row < laneCount_; ++row)
        {
            const auto r = laneRect(row);
            if (! contains(r, x, y))
                continue;
            const int lane = top_ + row;
            focus_ = lane;
            if (x >= kPlotX && this->lane(lane).slot >= 0 && this->lane(lane).spec != nullptr)
                beginStroke(lane, x, y);
            return true;
        }
        return contains(bounds(), x, y);
    }

    // ---- knob strip: STEP | the selected lane's parameter ----
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        return key == "motion.step" ? &kStepColumn : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (column == 0)
        {
            stepText_.format("%d / %d", cursor_ + 1, length_);
            c.valueText = stepText_.view();
            c.value = static_cast<float>(cursor_ + 1);
            return;
        }
        const int sel = selectedLane();
        if (column == 1 && sel >= 0 && lane(sel).slot >= 0 && c.spec != nullptr)
        {
            float v = 0;
            c.locked = lockAt(sel, cursor_, v);
            const float value = c.locked ? v : unlockedValue_;
            if (value != c.value)
                c.valueText = {}; // a formatted track value may describe a different position
            c.value = value;
        }
    }
    long long stripSteps(int column, const ColumnSpec&, bool) const override
    {
        return column == 0 ? length_ : -1; // the step cursor
    }
    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override
    {
        refresh();
        if (column == 0)
        {
            cursor_ = std::clamp(cursor_ + detents, 0, length_ - 1);
            return true;
        }
        const int lane = selectedLane();
        if (column != 1 || lane < 0 || this->lane(lane).slot < 0)
            return false;
        float v = 0;
        if (! lockAt(lane, cursor_, v))
            v = unlockedValue_;
        write(lane, cursor_, spec.step(v, detents, fine));
        return true;
    }

    // ---- LeaveGuard: BACK on the zoomed lane returns to the lanes (HOME and the other screens leave) ----
    bool mayLeave(std::string_view target) override
    {
        if (! target.empty() || zoomSlot_ < 0)
            return true;
        zoomSlot_ = -1;
        stroke_ = {};
        return false;
    }

private:
    struct Lane
    {
        int slot = -1;         // lock slot 0–127, or -1 for recorded-only lanes without a lock slot
        int recordedRow = -1;  // index in MotionLanesView::rows, or -1
        int recordedLane = -1; // MotionLaneRow::lane (index in track.motion), or -1
        std::string_view key {};
        const ColumnSpec* spec = nullptr;
    };
    static constexpr int kRecItem = -1;

    const MotionView* view() const noexcept { return host_ != nullptr ? host_->viewAs<MotionView>("motion") : nullptr; }
    const MotionLanesView* lanesView() const noexcept
    {
        return host_ != nullptr ? host_->viewAs<MotionLanesView>("motion.lanes") : nullptr;
    }
    const MotionLaneRow* recordedOf(int i, std::span<const MotionLaneRow> rows) const noexcept
    {
        const int r = lane(i).recordedRow;
        return r >= 0 && r < static_cast<int>(rows.size()) ? &rows[static_cast<std::size_t>(r)] : nullptr;
    }
    int buttonItem(int i) const noexcept { return laneCount_ + i; }
    // The zoomed lane (its index now), -1 on the lanes.
    int zoomLane() const noexcept
    {
        for (int i = 0; zoomSlot_ >= 0 && i < laneCount_; ++i)
            if (lanes_[static_cast<std::size_t>(i)].slot == zoomSlot_)
                return i;
        return -1;
    }
    int selectedLane() const noexcept
    {
        return focus_ >= 0 && focus_ < laneCount_ ? focus_ : (laneCount_ > 0 ? std::min(lastLane_, laneCount_ - 1) : -1);
    }
    const Lane& lane(int i) const noexcept { return lanes_[static_cast<std::size_t>(i)]; }

    // Lanes (step-locked, recorded MOTION RECORD lanes, and added ones), the pattern length, the strip binding;
    // also keeps the focus valid.
    // A provider read rebuilds every curve. Borrow the rows for this draw only.
    std::span<const MotionLaneRow> refresh() const
    {
        auto& h = *host_;
        if (h.state().selectedTrack != track_) // another track: its own lanes
        {
            track_ = h.state().selectedTrack;
            top_ = 0;
            fresh_ = true;
            zoomSlot_ = -1;
        }
        const auto* v = view();
        const auto* lv = lanesView();
        const int rawLen = v != nullptr ? v->length : (lv != nullptr ? lv->length : MotionView {}.length);
        length_ = std::clamp(rawLen, 1, kSteps);
        playStep_ = v != nullptr ? v->playStep : 0;
        cursor_ = std::clamp(cursor_, 0, length_ - 1);
        const std::uint64_t added = v != nullptr ? v->added : 0, addedHi = v != nullptr ? v->addedHi : 0;
        const std::uint64_t mask = v != nullptr ? (v->lanes | added) : 0;
        const std::uint64_t maskHi = v != nullptr ? (v->lanesHi | addedHi) : 0;
        // just added (ADD PARAMETER): the selection moves to it
        const std::uint64_t fresh = added & ~added_, freshHi = addedHi & ~addedHi_;
        added_ = added;
        addedHi_ = addedHi;
        const int previous = selectedLane();
        const int previousSlot = previous >= 0 ? lane(previous).slot : -1;
        const int previousRecLane = previous >= 0 ? lane(previous).recordedLane : -1;
        const int previousCount = laneCount_;
        laneCount_ = 0;

        std::array<int, kSlots> slotToRecRow {};
        slotToRecRow.fill(-1);
        std::array<bool, kMaxLanes> recAttached {};
        const int recRows = lv != nullptr ? std::min(static_cast<int>(lv->rows.size()), kMaxLanes) : 0;
        for (int r = 0; r < recRows; ++r)
        {
            const int s = lv->rows[static_cast<std::size_t>(r)].lockSlot;
            if (s >= 0 && s < kSlots && slotToRecRow[static_cast<std::size_t>(s)] < 0)
                slotToRecRow[static_cast<std::size_t>(s)] = r;
        }

        for (int s = 0; s < kSlots && v != nullptr; ++s)
        {
            const int recRow = slotToRecRow[static_cast<std::size_t>(s)];
            if (! MotionView::bit(mask, maskHi, s) && recRow < 0)
                continue;
            for (const auto& ms : v->slots)
                if (ms.slot == s)
                {
                    if (const auto* spec = h.values().spec(ms.key))
                    {
                        const int recLane = recRow >= 0 ? lv->rows[static_cast<std::size_t>(recRow)].lane : -1;
                        if (recRow >= 0)
                            recAttached[static_cast<std::size_t>(recRow)] = true;
                        if (laneCount_ < kMaxLanes)
                            lanes_[static_cast<std::size_t>(laneCount_++)] = {s, recRow, recLane, ms.key, spec};
                    }
                    break;
                }
        }
        // Recorded lanes without a matching slot in `v->slots` (e.g. CC3 / CC4, or an FX knob whose effect changed).
        for (int r = 0; r < recRows && laneCount_ < kMaxLanes; ++r)
            if (! recAttached[static_cast<std::size_t>(r)])
                lanes_[static_cast<std::size_t>(laneCount_++)] = {-1, r, lv->rows[static_cast<std::size_t>(r)].lane, {},
                                                                  nullptr};

        // Keep the focus on the same lane / button when lanes come and go; on entry: the first lane (or ADD).
        if (fresh_)
        {
            fresh_ = false;
            focus_ = laneCount_ > 0 ? 0 : buttonItem(0);
            lastLane_ = 0;
        }
        else if (focus_ >= previousCount && focus_ != kRecItem)
            focus_ = std::min(laneCount_ + (focus_ - previousCount), laneCount_ + kButtons - 1);
        else if (focus_ >= 0 && focus_ < previousCount && (previousSlot >= 0 || previousRecLane >= 0))
        {
            focus_ = laneCount_ > 0 ? std::min(focus_, laneCount_ - 1) : buttonItem(0);
            for (int i = 0; i < laneCount_; ++i)
                if ((previousSlot >= 0 && lane(i).slot == previousSlot) ||
                    (previousSlot < 0 && previousRecLane >= 0 && lane(i).recordedLane == previousRecLane))
                    focus_ = i;
        }
        for (int i = 0; (fresh | freshHi) != 0 && i < laneCount_; ++i)
            if (lane(i).slot >= 0 && MotionView::bit(fresh, freshHi, lane(i).slot))
                focus_ = i;
        if (const int z = zoomLane(); z >= 0)
            focus_ = z; // the zoomed lane is the selected one (the strip writes it)
        else
            zoomSlot_ = -1; // its lane went (CLEAR PARAMETER, undo)
        if (focus_ >= 0 && focus_ < laneCount_)
            lastLane_ = focus_;
        if (lastLane_ >= laneCount_)
            lastLane_ = std::max(0, laneCount_ - 1);
        const int sel = selectedLane();
        if (sel >= 0)
        {
            if (sel < top_)
                top_ = sel;
            else if (sel >= top_ + kVisibleLanes)
                top_ = sel - kVisibleLanes + 1;
        }
        top_ = std::clamp(top_, 0, std::max(0, laneCount_ - kVisibleLanes));
        // A pad, pattern change or new lane can put a different target under a held finger.
        if (stroke_.lane >= 0 &&
            (stroke_.scope != h.state().trackScope() || stroke_.pattern != h.state().pattern ||
             stroke_.lane >= laneCount_ || lane(stroke_.lane).slot != stroke_.slot || top_ != stroke_.top))
            stroke_ = {};
        const auto rows = lv != nullptr ? lv->rows : std::span<const MotionLaneRow> {};
        // Seed the knob and a new lock from the same value as the cursor readout.
        if (sel >= 0 && lane(sel).spec != nullptr)
        {
            const auto* rec = recordedOf(sel, rows);
            unlockedValue_ = rec != nullptr && rec->on && ! rec->curve.empty()
                                 ? recordedValue(*lane(sel).spec, *rec)
                                 : base(sel);
        }
        bindStrip(sel >= 0 && lane(sel).slot >= 0 ? lane(sel).key : std::string_view {});
        return rows;
    }

    void bindStrip(std::string_view key) const
    {
        if (key == boundKey_ && bound_)
            return;
        boundKey_ = key;
        bound_ = true;
        stripIndex_ ^= 1;
        auto& strip = strips_[static_cast<std::size_t>(stripIndex_)];
        strip = {"AUTOMATION", {"motion.step", key, "", "", "", ""}, 0};
        host_->bindStrip(&strip);
    }

    // MOTION RECORD, the lanes, then the buttons (only ADD PARAMETER and MOTION while there is no lane).
    bool focusable(int f) const noexcept
    {
        if (f == kRecItem || (f >= 0 && f < laneCount_))
            return true;
        const int b = f - laneCount_;
        if (b == 1)
        {
            const int sel = selectedLane();
            return sel >= 0 && lane(sel).slot >= 0;
        }
        return b == 0 || b == kRecorded || (b > 1 && b < kButtons && laneCount_ > 0);
    }
    void moveFocus(int d)
    {
        int f = focus_;
        for (int n = 0; n < std::abs(d); ++n)
        {
            int next = f;
            do
                next += d > 0 ? 1 : -1;
            while (next >= kRecItem && next < laneCount_ + kButtons && ! focusable(next));
            if (next < kRecItem || next >= laneCount_ + kButtons)
                break;
            f = next;
        }
        focus_ = f;
        refresh();
    }

    void activate(int item)
    {
        auto& h = *host_;
        if (item == kRecItem)
        {
            setTrackParam(h, "track.motionRec", track_, trackFlag(h, "track.motionRec", track_) ? 0.0f : 1.0f);
            return;
        }
        if (item >= 0 && item < laneCount_) // a push on a lane zooms it (or opens MOTION for recorded-only)
        {
            if (lane(item).slot >= 0 && lane(item).spec != nullptr)
            {
                zoomSlot_ = lane(item).slot;
                stroke_ = {};
                refresh();
            }
            else if (lane(item).recordedLane >= 0)
                h.command({"motion.open", track_ - 1, lane(item).recordedLane, 0});
            return;
        }
        const int b = item - laneCount_;
        const int sel = selectedLane();
        focus_ = item;
        switch (b)
        {
        case 0:
            addParameter();
            return;
        case 1:
            if (sel >= 0 && lane(sel).slot >= 0)
                h.command({"motion.clearStep", track_ - 1, lane(sel).slot, cursor_});
            return;
        case 2:
            if (sel >= 0)
            {
                h.command({"motion.clear", track_ - 1, lane(sel).slot, lane(sel).recordedLane});
                h.showToast("MOTION CLEARED");
            }
            return;
        case 3:
            if (laneCount_ > 0) // the domain asks "Clear the motion of N parameter(s) on track T, this pattern?"
                h.command({"motion.confirmClearAll", track_ - 1, laneCount_, 0});
            return;
        case kRecorded:
            h.command({"motion.recordedLanes", track_ - 1});
            return;
        default:
            return;
        }
    }

    // The cursor step's point on / off (a push on the zoomed lane).
    void togglePoint(int i)
    {
        if (lane(i).slot < 0 || lane(i).spec == nullptr)
            return;
        float v = 0;
        if (lockAt(i, cursor_, v))
            host_->command({"motion.clearStep", track_ - 1, lane(i).slot, cursor_});
        else
            write(i, cursor_, unlockedValue_);
    }

    void addParameter()
    {
        const auto* v = view();
        std::array<bool, kSlots> present {};
        for (int i = 0; i < laneCount_; ++i)
            if (lane(i).slot >= 0 && lane(i).slot < kSlots)
                present[static_cast<std::size_t>(lane(i).slot)] = true;
        bool any = false;
        for (int i = 0; v != nullptr && i < static_cast<int>(v->slots.size()) && ! any; ++i)
        {
            const auto& ms = v->slots[static_cast<std::size_t>(i)];
            any = (ms.slot < 0 || ms.slot >= kSlots || ! present[static_cast<std::size_t>(ms.slot)]) &&
                  host_->values().spec(ms.key) != nullptr;
        }
        if (! any)
        {
            host_->showToast("EVERY PARAMETER HAS A LANE");
            return;
        }
        host_->open("motion.addParameter"); // grouped list; the choice adds the lane (`motion.addLane`)
    }

    // ---- values ----
    bool lockAt(int i, int step, float& v) const
    {
        return lane(i).slot >= 0 && host_->values().lockOf(lane(i).key, host_->state().trackScope(), step + 1, v);
    }
    float recordedValue(const ColumnSpec& spec, const MotionLaneRow& rec) const
    {
        const auto sample = std::min(static_cast<std::size_t>(cursor_ * kRecordedBuckets), rec.curve.size() - 1);
        return valueAt(spec, rec.curve[sample]);
    }
    float base(int i) const
    {
        return lane(i).slot >= 0 ? host_->values().get(lane(i).key, host_->state().trackScope()) : 0.0f;
    }
    void write(int i, int step, float value) const
    {
        if (lane(i).slot >= 0)
            host_->values().setLock(lane(i).key, host_->state().trackScope(), step + 1, value);
    }

    // ---- geometry ----
    // A lane's plot in the list (right of its name), the zoomed lane's plot (between the value scale and the step
    // numbers), and the plot the finger draws on.
    static constexpr RectF listPlot(const RectF& r) noexcept
    {
        return {kPlotX, r.y + kPlotPad, kPlotR - kPlotX, r.h - 2 * kPlotPad};
    }
    static constexpr RectF zoomPlot() noexcept
    {
        return {kZoomRect.x + kZoomScaleW, kZoomRect.y + 48, kZoomRect.w - kZoomScaleW - 16,
                kZoomRect.h - 48 - kZoomStepsH};
    }
    RectF plotOf(int i) const noexcept { return zoomLane() == i ? zoomPlot() : listPlot(laneRect(i - top_)); }
    float stepX(const RectF& plot, int step) const noexcept
    {
        const float w = plot.w - 2 * kPlotPad;
        return plot.x + kPlotPad + w * (static_cast<float>(step) + 0.5f) / static_cast<float>(length_);
    }
    int stepAtX(const RectF& plot, float x) const noexcept
    {
        const float w = plot.w - 2 * kPlotPad;
        return std::clamp(static_cast<int>((x - plot.x - kPlotPad) / w * static_cast<float>(length_)), 0, length_ - 1);
    }

    // ---- drawing (finger) ----
    void beginStroke(int i, float x, float y)
    {
        const auto& state = host_->state();
        stroke_ = {i, lane(i).slot, top_, state.trackScope(), state.pattern};
        drawAt(i, x, y);
    }

    // The finger at (x, y) on a lane: that step gets the value at the finger's height, and the steps a fast swipe
    // jumped over since the last point get the values on the straight line between the two.
    void drawAt(int i, float x, float y)
    {
        if (i < 0 || i >= laneCount_ || lane(i).slot < 0 || lane(i).spec == nullptr)
            return;
        if (zoomLane() != i && (i < top_ || i >= top_ + kVisibleLanes))
            return;
        const auto plot = plotOf(i);
        const float y01 = 1.0f - (y - plot.y) / plot.h;
        const int step = stepAtX(plot, x);
        const auto& spec = *lane(i).spec;
        const int from = stroke_.lastStep >= 0 && stroke_.lastStep != step ? stroke_.lastStep : step;
        const int dir = step >= from ? 1 : -1;
        for (int s = from == step ? step : from + dir;; s += dir)
        {
            const float t = step == from ? 1.0f : static_cast<float>(s - from) / static_cast<float>(step - from);
            const float v = valueAt(spec, stroke_.lastY + (y01 - stroke_.lastY) * (stroke_.lastStep >= 0 ? t : 1.0f));
            float old = 0;
            if (! lockAt(i, s, old) || old != v) // the same value: nothing to write there
                write(i, s, v);
            if (s == step)
                break;
        }
        cursor_ = step;
        stroke_.lastStep = step;
        stroke_.lastY = y01;
    }

    void drawLane(DrawList& dl, const UiContext& ctx, int row, int i, const MotionLaneRow* rec,
                  std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto r = laneRect(row);
        const auto& l = lane(i);
        const bool selected = i == selectedLane();
        dl.fill(r, selected ? p.surface2 : p.surface1, tk::radiusS);

        // Name and the cursor step's value (or recorded state).
        const std::string_view label = l.spec != nullptr ? l.spec->label : (rec != nullptr ? rec->name : std::string_view {});
        dl.text(kNameX, r.y + 28, Align::Left, TextStyleId::Label,
                rec != nullptr && ! rec->on && l.slot < 0 ? p.text3 : p.text1, label);
        const auto subInk = cursorText(i, rec, valueText_[static_cast<std::size_t>(row)], false, colour, p);
        dl.text(kNameX, r.y + 56, Align::Left, TextStyleId::Caption, subInk,
                valueText_[static_cast<std::size_t>(row)].view());

        if (p.driftos)
            draw::plotPanel(dl, p, listPlot(r), 0);
        drawPlot(dl, ctx, listPlot(r), i, rec, colour, selected, false);
        if (i == focus_)
            draw::focusRing(dl, p, r, tk::radiusS);
    }

    // The zoomed lane: name and cursor value above, the value scale left, the step numbers below the plot.
    void drawZoom(DrawList& dl, const UiContext& ctx, int i, const MotionLaneRow* rec, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto r = kZoomRect;
        const auto& spec = *lane(i).spec;
        dl.fill(r, p.surface2, tk::radiusS);
        dl.text(kNameX, r.y + 24, Align::Left, TextStyleId::Title, p.text1, spec.label);
        const auto subInk = cursorText(i, rec, valueText_[0], true, colour, p);
        dl.text(kNameX + 360, r.y + 24, Align::Left, TextStyleId::Label, subInk == p.text3 ? p.text2 : subInk,
                valueText_[0].view());
        if (laneCount_ > 1)
        {
            scroll_.format("%d / %d", i + 1, laneCount_);
            dl.text(r.right() - 240, r.y + 24, Align::Right, TextStyleId::Caption, p.text3, scroll_.view());
        }
        dl.text(r.right() - 16, r.y + 24, Align::Right, TextStyleId::Caption, p.text3, "BACK: ALL PARAMETERS");

        const auto plot = zoomPlot();
        if (p.driftos)
            draw::plotPanel(dl, p, plot, 0);
        // Value scale: top, middle, bottom of the parameter's range, level with the grid lines of drawPlot.
        for (int k = 0; k < 3; ++k)
        {
            const float y01 = 1.0f - 0.5f * static_cast<float>(k);
            char buf[24];
            const int n = spec.formatValue(valueAt(spec, y01), buf, sizeof buf);
            scaleText_[static_cast<std::size_t>(k)].format("%.*s", std::max(0, n), buf);
            dl.text(plot.x - 12, CapMid{plot.bottom() - y01 * plot.h}, Align::Right, TextStyleId::Caption, p.text2,
                    scaleText_[static_cast<std::size_t>(k)].view());
        }
        // Step numbers: every step up to one bar, else every 4th (the beats).
        const int every = length_ <= kBarSteps ? 1 : kBeatSteps;
        for (int s = 0; s < length_; s += every)
        {
            stepNumbers_[static_cast<std::size_t>(s)].format("%d", s + 1);
            dl.text(stepX(plot, s), CapMid{plot.bottom() + kZoomStepsH / 2}, Align::Centre, TextStyleId::Caption,
                    s == cursor_ ? p.text1 : p.text3, stepNumbers_[static_cast<std::size_t>(s)].view());
        }
        drawPlot(dl, ctx, plot, i, rec, colour, true, true);
        draw::focusRing(dl, p, r, tk::radiusS);
    }

    // "n: value" (zoomed: "STEP n: value") of the cursor step: its step lock, else its recorded motion value/status,
    // else the track's own value; returns the ink for the readout.
    std::uint32_t cursorText(int i, const MotionLaneRow* rec, FixedText<40>& text, bool zoomed,
                             std::uint32_t colour, const tk::Palette& p) const
    {
        const auto& l = lane(i);
        float v = 0;
        const bool locked = lockAt(i, cursor_, v);
        if (locked && l.spec != nullptr)
        {
            char buf[24];
            const int n = l.spec->formatValue(v, buf, sizeof buf);
            if (zoomed)
                text.format("STEP %d: %.*s", cursor_ + 1, std::max(0, n), buf);
            else
                text.format("%d: %.*s", cursor_ + 1, std::max(0, n), buf);
            return colour;
        }
        if (rec != nullptr)
        {
            if (rec->recording)
            {
                text.set("RECORDING");
                return p.rec;
            }
            if (! rec->on)
            {
                text.format("%d POINT%s \xC2\xB7 OFF", rec->points, rec->points == 1 ? "" : "S");
                return p.text3;
            }
            if (l.spec != nullptr && ! rec->curve.empty())
            {
                char buf[24];
                const int n = l.spec->formatValue(recordedValue(*l.spec, *rec), buf, sizeof buf);
                if (zoomed)
                    text.format("STEP %d: %.*s", cursor_ + 1, std::max(0, n), buf);
                else
                    text.format("%d: %.*s", cursor_ + 1, std::max(0, n), buf);
                return colour;
            }
            text.format("%d POINT%s", rec->points, rec->points == 1 ? "" : "S");
            return colour;
        }
        if (l.spec != nullptr)
        {
            char buf[24];
            const int n = l.spec->formatValue(base(i), buf, sizeof buf);
            if (zoomed)
                text.format("STEP %d: %.*s", cursor_ + 1, std::max(0, n), buf);
            else
                text.format("%d: %.*s", cursor_ + 1, std::max(0, n), buf);
        }
        else
            text.set("");
        return p.text3;
    }

    // A lane's plot: bar lines (zoomed: beat lines and a value grid too), the cursor column, the track's own value,
    // any recorded MOTION RECORD curve, and any step-lock motion.
    void drawPlot(DrawList& dl, const UiContext& ctx, const RectF& plot, int i, const MotionLaneRow* rec,
                  std::uint32_t colour, bool cursor, bool zoom) const
    {
        const auto& p = ctx.palette;
        const auto& l = lane(i);
        dl.fill(plot, p.bg, tk::radiusXs);
        const float x0 = plot.x + kPlotPad, w = plot.w - 2 * kPlotPad;
        const float stepW = w / static_cast<float>(length_);
        if (zoom)
        {
            for (int g = 1; g < 4; ++g)
                draw::hline(dl, plot.x, plot.right(), plot.y + plot.h * static_cast<float>(g) / 4, p.border);
            for (int b = kBeatSteps; b < length_; b += kBeatSteps)
                if (b % kBarSteps != 0)
                    draw::vline(dl, x0 + stepW * static_cast<float>(b), plot.y, plot.bottom(), p.border);
        }
        for (int b = kBarSteps; b < length_; b += kBarSteps)
            draw::vline(dl, x0 + stepW * static_cast<float>(b), plot.y, plot.bottom(), p.borderStrong);
        if (cursor)
            dl.fill({x0 + stepW * static_cast<float>(cursor_), plot.y, std::max(2.0f, stepW), plot.h},
                    theme::withOpacity(p.accent, 0.18f));

        if (l.spec != nullptr)
        {
            const float baseY = plot.bottom() - l.spec->normalised(base(i)) * plot.h;
            dl.fill({x0, baseY - 0.5f, w, 1}, theme::withOpacity(p.text3, 0.6f));
        }

        // Recorded MOTION RECORD curve (1/8-step samples, drawn smoothly in 2 lpx columns).
        if (rec != nullptr && rec->curve.size() >= 2)
        {
            const auto ink = rec->recording ? p.rec : (rec->on ? colour : p.text3);
            drawRecordedCurve(dl, x0, w, plot.y, plot.h, rec->curve, ink, zoom ? 3.0f : 2.0f);
        }

        if (l.slot < 0 || l.spec == nullptr)
            return;

        // Step locks: the value each step plays, joined by straight lines (columns of 2 lpx where the line slopes).
        const auto& spec = *l.spec;
        auto yOf = [&](float value) { return plot.bottom() - spec.normalised(value) * plot.h; };
        const float baseY = yOf(base(i));
        std::array<float, kSteps> ys {};
        std::array<bool, kSteps> lk {};
        bool anyLock = false;
        for (int s = 0; s < length_; ++s)
        {
            float lv = 0;
            lk[static_cast<std::size_t>(s)] = lockAt(i, s, lv);
            anyLock = anyLock || lk[static_cast<std::size_t>(s)];
            ys[static_cast<std::size_t>(s)] = lk[static_cast<std::size_t>(s)] ? yOf(lv) : baseY;
        }
        if (! anyLock)
            return;
        const auto dim = theme::withOpacity(p.text3, 0.8f);
        const float thick = zoom ? 3.0f : 2.0f, dot = zoom ? 14.0f : 8.0f;
        for (int s = 0; s + 1 < length_; ++s)
        {
            const bool both = lk[static_cast<std::size_t>(s)] && lk[static_cast<std::size_t>(s + 1)];
            const bool any = lk[static_cast<std::size_t>(s)] || lk[static_cast<std::size_t>(s + 1)];
            if (! any)
                continue; // the track's own value: already the base line
            segment(dl, stepX(plot, s), ys[static_cast<std::size_t>(s)], stepX(plot, s + 1),
                    ys[static_cast<std::size_t>(s + 1)], both ? colour : dim, thick);
        }
        for (int s = 0; s < length_; ++s)
            if (lk[static_cast<std::size_t>(s)])
            {
                const float x = stepX(plot, s), y = ys[static_cast<std::size_t>(s)];
                dl.fill({x - dot / 2, y - dot / 2, dot, dot}, colour, dot / 2);
            }
    }

    void drawRecordedCurve(DrawList& dl, float x0, float w, float y0, float h, std::span<const float> curve,
                           std::uint32_t ink, float thick) const
    {
        const auto at = [&](float x01) {
            const float f = std::clamp(x01, 0.0f, 1.0f) * static_cast<float>(length_ * kRecordedBuckets);
            const auto idx = std::min(static_cast<std::size_t>(f), curve.size() - 2);
            const float k = std::clamp(f - static_cast<float>(idx), 0.0f, 1.0f);
            const float v = curve[idx] + (curve[idx + 1] - curve[idx]) * k;
            return y0 + h * (1.0f - std::clamp(v, 0.0f, 1.0f));
        };
        constexpr float kColumn = 2;
        const int columns = std::max(1, static_cast<int>(w / kColumn));
        float ya = at(0);
        for (int c = 0; c < columns; ++c)
        {
            const float yb = at(static_cast<float>(c + 1) / static_cast<float>(columns));
            dl.fill({x0 + kColumn * static_cast<float>(c), std::min(ya, yb) - thick / 2, kColumn,
                     std::fabs(yb - ya) + thick},
                    ink);
            ya = yb;
        }
    }

    // The playhead over `plot`'s steps, from y0 down h (the list: across the visible lanes).
    void drawPlayhead(DrawList& dl, const UiContext& ctx, const RectF& plot, float y0, float h) const
    {
        if (host_->state().playing && playStep_ > 0 && playStep_ <= length_)
            dl.fill({stepX(plot, playStep_ - 1) - 1, y0, 2, h}, theme::withOpacity(ctx.palette.playhead, 0.7f));
    }

    // A straight line from (xa, ya) to (xb, yb), t lpx thick: one fill when flat, else one column per 2 lpx of rise
    // (bounded by the width), so a slope costs a few fills, not one per pixel.
    static void segment(DrawList& dl, float xa, float ya, float xb, float yb, std::uint32_t c, float t)
    {
        const float dx = xb - xa, dy = yb - ya;
        if (std::fabs(dy) < 1.0f)
        {
            dl.fill({xa, std::min(ya, yb) - t / 2, dx, t}, c);
            return;
        }
        const int n =
            std::clamp(static_cast<int>(std::fabs(dy) / 2.0f) + 1, 1, std::max(1, static_cast<int>(dx / 2.0f)));
        const float cw = dx / static_cast<float>(n);
        for (int k = 0; k < n; ++k)
        {
            const float y0 = ya + dy * static_cast<float>(k) / static_cast<float>(n);
            const float y1 = ya + dy * static_cast<float>(k + 1) / static_cast<float>(n);
            dl.fill({xa + cw * static_cast<float>(k), std::min(y0, y1) - t / 2, cw + 0.5f, std::fabs(y1 - y0) + t}, c);
        }
    }

    ScreenHost* host_;
    mutable int track_ = 1, length_ = MotionView {}.length, cursor_ = 0, focus_ = 0, lastLane_ = 0, top_ = 0;
    mutable int laneCount_ = 0, playStep_ = 0;
    mutable float unlockedValue_ = 0;
    mutable bool fresh_ = true;
    mutable std::array<Lane, kMaxLanes> lanes_ {};
    mutable std::uint64_t added_ = 0, addedHi_ = 0; // the view's added lanes seen last
    mutable std::string_view boundKey_ {};
    mutable bool bound_ = false;
    mutable std::array<StripSpec, 2> strips_ {};
    mutable int stripIndex_ = 0;
    struct Stroke
    {
        int lane = -1, slot = -1, top = 0;
        std::uint16_t scope = 0;
        int pattern = 0;
        int lastStep = -1;
        float lastY = 0;
    };
    mutable Stroke stroke_ {};
    mutable FixedText<24> header_ {}, scroll_ {}, stepText_ {};
    mutable FixedText<64> info_ {};
    mutable std::array<FixedText<40>, kVisibleLanes> valueText_ {};
    mutable std::array<FixedText<24>, 3> scaleText_ {};
    mutable std::array<FixedText<4>, kSteps> stepNumbers_ {};
    mutable int zoomSlot_ = -1; // the zoomed lane's lock slot, -1 on the lanes
};

std::unique_ptr<Widget> makeMotionBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MotionBody>(a);
}
} // namespace

void registerMotionLanes(ScreenRegistry&, BodyRegistry&); // MOTION (MotionLanesScreen.cpp)

void registerMotion(ScreenRegistry& screens, BodyRegistry& bodies)
{
    registerMotionLanes(screens, bodies);
    bodies.add("MotionEditor", &makeMotionBody);
    screens.add(ScreenSpec {.id = "track.motion",
                            .title = "AUTOMATION",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "MotionEditor",
                            .strip = {"AUTOMATION", {"motion.step", "", "", "", "", ""}}});
}
} // namespace gui::screens
