// SEQUENCE (07-ui-design/screens/sequence.md; UI-245…249, UI-345, UID-750…761; v1 ui/screens/sequence). Template
// grid, context bar trackContext, no rail: StepGrid + StepRuler of the selected track's shown bar, then TRIGGER TYPE
// (seq.triggerType), BAR, CLEAR TRIGGERS, QUANTIZE and RANDOMIZE SLICES when the bar has sequenced slices;
// knob strip OFF SET · RETRIGGER CNT · RETRIGGER SPD | SHIFT · SHIFT AREA · TRANSPOSE (separator after column 3).
// With SHIFT held, columns 2 and 3 set CONDITION and PROBABILITY. A held step or selected targets get their
// own locks. With neither selected, the knobs edit the track defaults.
// POLYMETER uses columns 4–6 for RESET · RATE · LENGTH (seq.reset, seq.rate, seq.loopLength).
//   - Step keys toggle target steps (UI-246; cleared on leaving: the targets live in the body). Holding a step key and
//     turning a lockable column still locks (UID-759, the shell's hold + turn); a release after such a turn does not
//     toggle the target. A tap on a cell toggles its target; a long-press (≥ 500 ms) holds the step.
//   - Columns 1–3 act on the targets (UID-755, SEQ-038): while targets exist the columns show the targets' value
//     (`—` when they differ, UID-760) and a turn writes each target's lock (ParamSource::setLock, pattern step 1–128;
//     offsets relative to each target, counts and speeds stepped from the first); with no target the shell edits the
//     track values, which apply to every unlocked step.
//   - SHIFT (column 4, relative) rotates the track's triggers inside SHIFT AREA (BAR = the shown bar, ALL = the
//     pattern) one step per detent (SEQ-036): command `seq.shift`.
//   - CLEAR TRIGGERS asks first (the domain's destructive message, command `seq.confirmClear`); QUANTIZE zeroes the
//     targets' offsets (all steps of the bar when none) without asking, with a toast (UID-758).
//   - POLYMETER (ported from tristantinus's SP-16 APP): SHIFT held shows RESET · RATE · LENGTH on columns 4–6, the
//     pattern's RESET and the selected track's RATE and loop length (commands `seq.reset`, `seq.rate`, `seq.loop`);
//     the steps outside the track's loop are dimmed and the playhead walks the track's own loop.
//   - GENERATE (model/Generative.h): the STEP | GENERATE mode switcher inside the panel, or a tap on the strip tab,
//     opens the dedicated GENERATE screen (track.generate). When GENERATE is active on the track, the grid shows the
//     rhythm that will play and a status pill shows the active Euclidean / Wogglebug patch.
// The pattern's cells and the playing step come from the "sequence" view (SequenceView.h); commands in Commands.md.
// seq.shift and seq.triggerType have no catalogue row (v1 kept them as parameters): screen-local columns / state.
#include "gui/screens/sequence/SequenceView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/StepGrid.h"
#include "gui/widgets/StepRuler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

struct BottomRow
{
    RectF triggerType, bar, clear, quantize;
};
struct BarButtons
{
    int first = 0, count = 0, available = 0;
};
constexpr RectF kModeSwitch{960, 304, 256, 56}; // in the open band between StepGrid (y 288) and StepRuler (y 376)
constexpr BottomRow kBottomRow {{16, 512, 472, 88}, {504, 512, 488, 88}, {1008, 512, 120, 88}, {1144, 512, 120, 88}};
constexpr BottomRow kSliceRow {{16, 512, 400, 88}, {432, 512, 376, 88}, {824, 512, 128, 88}, {968, 512, 128, 88}};
constexpr RectF kRandomize {1112, 512, 152, 88};
constexpr std::string_view kTypes[] = {"FULL", "HALF", "PARAM"};
constexpr std::string_view kLowerBars[] = {"BAR1", "BAR2", "BAR3", "BAR4"};
constexpr std::string_view kUpperBars[] = {"BAR5", "BAR6", "BAR7", "BAR8"};
constexpr std::string_view kAllBars[] = {"1", "2", "3", "4", "5", "6", "7", "8"};
constexpr int kBarsPerBank = base::kBarsPerPattern / 2;
constexpr std::string_view kColumnIds[3] = {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed"};
constexpr std::string_view kShiftColumnIds[3] = {"seq.offset", "seq.condition", "seq.probability"};
constexpr int kTargetColumns = 3, kColCount = 1, kColShift = 3;
constexpr double kLongPressMs = 500;
constexpr std::uint16_t kBarMask = 0xFFFFu; // lint-ok: one bar's step bits

int formatShift(const void*, float, char* buf, int n) noexcept // a relative control: each detent rotates one step
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA");
}
// Column 4: v1's seq.shift (relative; no model value behind it).
const ColumnSpec kShiftColumn = [] {
    ColumnSpec c;
    c.label = "SHIFT";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1000;
    c.maxValue = 1000;
    c.format = &formatShift;
    return c;
}();

// POLYMETER's SHIFT columns (screen-owned: the values live in the pattern, which has no parameter scope).
constexpr const char* kResetNames[] = {"FREE", "PATTERN", "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS"};
constexpr const char* kRateNames[] = {"1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4"};
constexpr int kResets = 7, kRates = 6;
int formatReset(const void*, float v, char* buf, int n) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(v)), 0, kResets - 1);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", kResetNames[i]);
}
int formatRate(const void*, float v, char* buf, int n) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(v)), 0, kRates - 1);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", kRateNames[i]);
}
ColumnSpec ownColumn(std::string_view label, float maxValue, int (*format)(const void*, float, char*, int) noexcept)
{
    ColumnSpec c;
    c.label = label;
    c.kind = format != nullptr ? ColumnSpec::Kind::Enum : ColumnSpec::Kind::Integer;
    c.minValue = format != nullptr ? 0.0f : 1.0f;
    c.maxValue = maxValue;
    c.format = format;
    return c;
}
const ColumnSpec kResetColumn = ownColumn("RESET", kResets - 1, &formatReset);
const ColumnSpec kRateColumn = ownColumn("RATE", kRates - 1, &formatRate);
const ColumnSpec kLoopColumn = ownColumn("LENGTH", base::kStepsPerPattern, nullptr);
const ColumnSpec kStockLoopColumn = ownColumn("LENGTH", base::kStockBarsPerPattern * kStepsPerBar, nullptr); // 4 BARS
bool isLoopColumn(const ColumnSpec* spec) noexcept { return spec == &kLoopColumn || spec == &kStockLoopColumn; }
constexpr const char* kGenPartNames[4] = {"BODY", "ECHO", "GHOST", "HALF"};
constexpr const char* kGenRouteNames[3] = {"PLAY", "GATE", "ADD"};

void drawModeSwitch(DrawList& dl, const UiContext& ctx, RectF r, bool genActive, std::uint32_t trackInk, bool focused)
{
    const auto& p = ctx.palette;
    draw::controlFace(dl, p, r, p.surface2, tk::radiusS, false);
    const float half = r.w * 0.5f;
    // Left: STEP (currently active screen)
    const RectF left {r.x + 3, r.y + 3, half - 6, r.h - 6};
    dl.fill(left, p.accent, tk::radiusXs);
    dl.text(r.x + half * 0.5f, CapMid {r.y + r.h * 0.5f}, Align::Centre, TextStyleId::Label, p.onAccent, "STEP");
    // Right: GENERATE (one tap to open track.generate; lit indicator dot when active)
    const float rx = r.x + half;
    if (genActive)
        dl.fill({rx + 8, r.y + r.h * 0.5f - 4, 8, 8}, trackInk, 4);
    dl.text(rx + half * 0.5f + (genActive ? 4.0f : 0.0f), CapMid {r.y + r.h * 0.5f}, Align::Centre,
            TextStyleId::Label, genActive ? p.text1 : p.text2, "GENERATE");
    if (focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}

int segmentAt(RectF r, int count, float x, float y) noexcept
{
    if (! contains(r, x, y) || count <= 0)
        return -1;
    return std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(count))), 0, count - 1);
}

class SequenceBody final : public Widget, public StripOwner
{
public:
    explicit SequenceBody(const BodyArgs& a) noexcept : host_(a.host) {}

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const_cast<SequenceBody*>(this)->sync(ctx.nowMs);
        const auto& v = view();
        const auto& m = model(ctx.nowMs, v);
        StepGrid::draw(dl, ctx, m);
        const bool showConditions = host_ != nullptr && host_->state().shift;
        if (showConditions)
            drawConditions(dl, ctx, m);
        StepRuler::draw(dl, ctx, m);

        const auto slices = sliceSteps(v);
        drawnSliceCount_ = sliceGridSize();
        drewSliceRow_ = slices != 0;
        const auto& row = slices != 0 ? kSliceRow : kBottomRow;
        const bool canRandomize = v.sliceCount > 1 && (slices & barSteps()) != 0;
        const int genFocus = canRandomize ? 5 : 4;
        if (! showConditions && v.generative)
        {
            char badge[64];
            char mod[28]{};
            if (v.genWoggle > 0)
                std::snprintf(mod, sizeof mod, " \xC2\xB7 WOGGLE %d%%", v.genWoggle);
            else if (v.genBurst > 0)
                std::snprintf(mod, sizeof mod, " \xC2\xB7 BURST %d%%", v.genBurst);
            const auto* part = v.genPart == 0 ? "" : kGenPartNames[std::clamp(v.genPart, 0, 3)];
            std::snprintf(badge, sizeof badge, "%.*s %d/%d%s%s \xC2\xB7 %s%s", static_cast<int>(v.genCell.size()),
                          v.genCell.data(), v.genHits, v.genLength, v.genPart == 0 ? "" : " ", part,
                          kGenRouteNames[std::clamp(v.genRoute, 0, 2)], mod);
            dl.text(kModeSwitch.x - 16, CapMid {kModeSwitch.y + kModeSwitch.h * 0.5f}, Align::Right,
                    TextStyleId::Caption, m.colour, badge);
        }
        if (! showConditions)
            drawModeSwitch(dl, ctx, kModeSwitch, v.generative, m.colour, focus_ == genFocus);

        SegmentedModel type {kTypes, triggerType(), 0, "TRIGGER TYPE", 0, focus_ == 0};
        Segmented::draw(dl, ctx, row.triggerType, type);
        const int count = base::barCount(m.length);
        const int bank = barBankStart();
        const auto items = barLabels(count, bank);
        const auto available = std::max(0, count - bank);
        drawnBars_ = {bank, static_cast<int>(items.size()), available};
        const auto disabled = (1u << items.size()) - (1u << available);
        const bool follow = host_ != nullptr && host_->state().playing && host_->state().bars.following();
        SegmentedModel page {items, bar() - bank, disabled, follow ? "BAR / FOLLOW" : "BAR", 0, focus_ == 1};
        Segmented::draw(dl, ctx, row.bar, page);
        Button::draw(dl, ctx, row.clear, {"CLEAR", ButtonStyle::Plain, false, pressed_ == 2, focus_ == 2, "TRIGGERS"});
        Button::draw(dl, ctx, row.quantize, {"QUANTIZE", ButtonStyle::Plain, false, pressed_ == 3, focus_ == 3});
        if (slices != 0)
            Button::draw(dl, ctx, kRandomize, {"RANDOMIZE", ButtonStyle::Plain, ! canRandomize, pressed_ == 4,
                                              focus_ == 4 && canRandomize, "SLICES"});
    }

    bool dirty(double nowMs) const override
    {
        return touchHoldDue(nowMs) || targets_.any() || (host_ != nullptr && host_->state().playing) ||
               sliceGridSize() != drawnSliceCount_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            stepKey(hal::indexOf(e.control), e.kind == Kind::Press);
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int last = (canRandomizeSlices() ? 5 : 4) - (host_->state().shift ? 1 : 0);
            focus_ = std::clamp(focus_ + e.value, 0, last);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            const int genFocus = canRandomizeSlices() ? 5 : 4;
            if (focus_ == genFocus)
            {
                if (! host_->state().shift)
                    host_->open("track.generate");
            }
            else if (focus_ != 4 || canRandomizeSlices())
                activate(focus_, -1);
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e, ctx);
        return false;
    }

    // --- the knob strip (StripOwner): columns 1–3 on the targets, SHIFT; tab tap opens GENERATE ---
    bool activateStripTab() override
    {
        if (host_ == nullptr)
            return false;
        host_->open("track.generate");
        return true;
    }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        return key == "seq.shift"        ? &kShiftColumn
               : key == "seq.reset"      ? &kResetColumn
               : key == "seq.rate"       ? &kRateColumn
               : key == "seq.loopLength" ? (view().maxBars > kBarsPerBank ? &kLoopColumn : &kStockLoopColumn)
                                         : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (loopColumn(c))
            return;
        if (column >= kTargetColumns || host_ == nullptr)
            return;
        const int held = host_->state().heldPatternStep();
        if (held > 0)
        {
            if (countColumn(column) && ! c.locked)
                c.value = targetValue(column, held - 1, &view());
            return;
        }
        if (targets_.none())
            return;
        const auto* counts = countColumn(column) ? &view() : nullptr;
        float first = 0;
        bool mixed = false;
        int n = 0;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
            if (targets_[i])
            {
                const float v = targetValue(column, i, counts);
                if (n++ == 0)
                    first = v;
                else if (v != first)
                    mixed = true;
            }
        c.value = first;
        if (mixed)
            c.valueText = "\xE2\x80\x94"; // — (UID-760)
        else if (c.spec != nullptr)
        {
            auto& text = columnText_[static_cast<std::size_t>(column)];
            const int len = c.spec->formatValue(first, text.data(), static_cast<int>(text.size()));
            c.valueText = std::string_view(text.data(), static_cast<std::size_t>(std::max(0, len)));
        }
    }
    long long stripSteps(int column, const ColumnSpec& spec, bool) const override
    {
        return column == kColShift && &spec == &kShiftColumn ? 0 : -1; // SHIFT moves the steps one place per detent
    }
    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (loopTurn(spec, detents))
            return true;
        if (host_ == nullptr)
            return false;
        const bool held = host_->state().stepHeld > 0;
        if (held && ! countColumn(column))
            return false; // the shell handles the other held step locks
        const int track = host_->state().selectedTrack - 1;
        if (column == kColShift) // SHIFT (SEQ-036)
        {
            const bool all = std::lround(trackParam(*host_, "seq.shiftArea", track + 1, 1)) != 0;
            host_->command({"seq.shift", track, all ? -1 : bar(), detents});
            return true;
        }
        const auto steps = held ? host_->state().heldPatternSteps() : targets_;
        if (column >= kTargetColumns || steps.none())
            return false; // no target: the shell edits the track value
        // Held steps move from their own sounding counts. Touch targets share the first count or speed.
        const auto* counts = countColumn(column) ? &view() : nullptr;
        const std::string_view key = columnKey(column);
        const auto scope = host_->state().trackScope();
        float first = 0;
        bool seen = false;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
            if (steps[i])
            {
                const float own = targetValue(column, i, counts);
                if (! seen)
                    first = own, seen = true;
                host_->values().setLock(key, scope, i + 1, spec.step(held || column == 0 ? own : first, detents, fine));
            }
        return true;
    }

private:
    std::size_t sliceGridSize() const
    {
        const auto* slices = host_ != nullptr ? host_->viewAs<SliceView>("slices") : nullptr;
        return slices != nullptr ? slices->starts.size() : 0;
    }

    // POLYMETER's SHIFT columns: the value from the view; a turn sends the pattern's new RESET or the track's RATE /
    // loop length.
    bool loopColumn(ParamColumnModel& c) const
    {
        if (c.spec != &kResetColumn && c.spec != &kRateColumn && ! isLoopColumn(c.spec))
            return false;
        const auto& v = view();
        if (c.spec == &kResetColumn)
            c.value = static_cast<float>(v.reset);
        else if (c.spec == &kRateColumn)
            c.value = static_cast<float>(v.rate);
        else
        {
            c.value = static_cast<float>(v.loopLength);
            const int len = v.loopStart > 0 ? std::snprintf(loopText_.data(), loopText_.size(), "%d\xE2\x80\x93%d",
                                                            v.loopStart + 1, v.loopStart + v.loopLength)
                                            : std::snprintf(loopText_.data(), loopText_.size(), "%d", v.loopLength);
            c.valueText = std::string_view(loopText_.data(), static_cast<std::size_t>(std::clamp(len, 0, 23)));
        }
        return true;
    }
    bool loopTurn(const ColumnSpec& spec, int detents)
    {
        if (host_ == nullptr || (&spec != &kResetColumn && &spec != &kRateColumn && ! isLoopColumn(&spec)))
            return false;
        const auto& v = view();
        const int track = host_->state().selectedTrack - 1;
        if (&spec == &kResetColumn)
            host_->command({"seq.reset", track, std::clamp(v.reset + detents, 0, kResets - 1), 0});
        else if (&spec == &kRateColumn)
            host_->command({"seq.rate", track, std::clamp(v.rate + detents, 0, kRates - 1), 0});
        else
            host_->command({"seq.loop", track, v.loopStart,
                            std::clamp(v.loopLength + detents, 1, std::max(1, v.length - v.loopStart))});
        return true;
    }

    const SequenceView& view() const noexcept
    {
        static const SequenceView kEmpty {}; // rt-ok: message-thread constant, the empty pattern
        const auto* v = host_ != nullptr ? host_->viewAs<SequenceView>("sequence") : nullptr;
        return v != nullptr ? *v : kEmpty;
    }
    int barCount() const noexcept { return base::barCount(view().length); }
    // SHIFT shows BAR5–BAR8; not in BAR MODE 4 BARS, whose patterns have four bars at most.
    int barBankStart() const noexcept
    {
        return host_ != nullptr && host_->state().shift && view().maxBars > kBarsPerBank ? kBarsPerBank : 0;
    }
    static std::span<const std::string_view> barLabels(int count, int bank) noexcept
    {
        if (bank != 0)
            return kUpperBars;
        if (count <= kBarsPerBank)
            return kLowerBars;
        return kAllBars;
    }
    int bar() const noexcept
    {
        return host_ != nullptr ? host_->state().bars.shown() : 0;
    }
    int firstStep() const noexcept { return bar() * kStepsPerBar; }
    // TRIGGER TYPE: v1's project parameter seq.triggerType, read through the ParamSource when it knows the key (no
    // catalogue row yet), else kept by the body; the domain hears every change (`seq.triggerType`).
    int triggerType() const
    {
        if (host_ != nullptr && host_->values().spec("seq.triggerType") != nullptr)
            return std::clamp(static_cast<int>(std::lround(host_->values().get("seq.triggerType", 0))), 0, 2);
        return host_ != nullptr ? host_->state().stepEntry : 0;
    }
    void setTriggerType(int type)
    {
        host_->state().stepEntry = type;
        if (host_->values().spec("seq.triggerType") != nullptr)
            host_->values().set("seq.triggerType", 0, static_cast<float>(type));
        host_->command({"seq.triggerType", type, 0, 0});
    }

    // The grid model now.
    const StepGridModel& model(double nowMs, const SequenceView& v) const
    {
        auto& m = model_;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        m.track = t;
        m.length = v.length;
        m.bar = bar() + 1;
        m.colour = padInk(h, t);
        m.muted = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].muted;
        for (int n = 0; n < kStepsPerBar; ++n)
            m.cells[static_cast<std::size_t>(n)] = v.cells[static_cast<std::size_t>(firstStep() + n)];
        m.targets = base::stepKeyBits(targets_, firstStep());
        const bool phase = std::fmod(nowMs, 500.0) < 250.0; // target marks flash at 2 Hz (UID-755)
        m.flashing = phase ? m.targets : 0;
        m.heldSteps = base::stepKeyBits(st.heldPatternSteps(), firstStep());
        m.outside = 0; // POLYMETER: the steps outside a loop of the track's own are dimmed
        if (v.loopStart > 0 || v.loopLength < v.length)
            for (int n = 0; n < kStepsPerBar; ++n)
                if (const int s = firstStep() + n; s < v.loopStart || s >= v.loopStart + v.loopLength)
                    m.outside = static_cast<std::uint16_t>(m.outside | (1u << n));
        m.playStep = 0;
        m.playFraction = 0;
        if (st.playing && v.playStep > 0 && (v.playStep - 1) / kStepsPerBar == bar())
        {
            m.playStep = (v.playStep - 1) % kStepsPerBar + 1;
            m.playFraction = v.playFraction;
        }
        return m;
    }

    bool countColumn(int column) const noexcept
    {
        return column == kColCount && host_ != nullptr && ! host_->state().shift;
    }

    // Column k's key on the page the shell shows (the SHIFT page while SHIFT is held: the strip has a shift tab).
    std::string_view columnKey(int k) const noexcept
    {
        const auto& ids = host_ != nullptr && host_->state().shift ? kShiftColumnIds : kColumnIds;
        return ids[static_cast<std::size_t>(k)];
    }
    // An unlocked generated step starts its first CNT edit from the burst shown in the grid.
    float targetValue(int k, int step, const SequenceView* counts = nullptr) const
    {
        const std::string_view key = columnKey(k);
        const auto scope = host_->state().trackScope();
        float v = 0;
        if (host_->values().lockOf(key, scope, step + 1, v))
            return v;
        if (counts != nullptr && counts->generative)
            return static_cast<float>(counts->cells[static_cast<std::size_t>(step)].retrigCount);
        return host_->values().get(key, scope);
    }

    // The gap above the timing ruler keeps both values legible without hiding slice and repeat labels.
    void drawConditions(DrawList& dl, const UiContext& ctx, const StepGridModel& m) const
    {
        const auto* spec = host_->values().spec("seq.condition");
        if (spec == nullptr)
            return;
        for (int i = 0; i < kStepsPerBar; ++i)
        {
            if (m.cells[static_cast<std::size_t>(i)].kind == StepKind::Empty)
                continue;
            const auto cell = StepGrid::cell(i + 1);
            const float x = cell.x + cell.w / 2;
            const float condition = targetValue(1, firstStep() + i);
            const float chance = targetValue(2, firstStep() + i);
            const bool outside = (m.outside >> i & 1u) != 0;
            char text[24];
            if (condition > 0 && condition <= spec->maxValue)
            {
                spec->formatValue(condition, text, sizeof text);
                dl.text(x, CapMid{cell.bottom() + 26}, Align::Centre, TextStyleId::Label,
                        outside ? ctx.palette.text3 : ctx.palette.text1, text);
            }
            if (chance < 100)
            {
                std::snprintf(text, sizeof text, "%ld%%", std::lround(std::max(chance, 0.0f)));
                dl.text(x, CapMid{cell.bottom() + 54}, Align::Centre, TextStyleId::Caption,
                        outside ? ctx.palette.text3 : ctx.palette.text2, text);
            }
        }
    }

    // --- step keys / cells ---
    void stepKey(int n, bool down)
    {
        const auto key = std::uint32_t{1} << (n - 1);
        if (down)
        {
            pressedStepKeys_ |= key;
            return;
        }
        if ((pressedStepKeys_ & key) == 0)
            return;
        pressedStepKeys_ &= ~key;
        const auto& hold = host_->state().stepKeyHold(n);
        if (hold.step > 0 && ! hold.edited)
            toggleTarget(hold.step); // hold + turn writes locks, so the release leaves the target alone (UID-759)
    }
    void toggleTarget(int step) { targets_.flip(step - 1); }
    void selectBar(int bar)
    {
        auto& bars = host_->state().bars;
        bars.setCount(barCount());
        bars.select(bar);
    }

    // --- bottom row ---
    void activate(int control, int segment)
    {
        switch (control)
        {
        case 0:
            setTriggerType(segment >= 0 ? segment : (triggerType() + 1) % 3);
            break;
        case 1:
        {
            const int bank = barBankStart();
            const int available = barCount() - bank;
            if (available > 0)
            {
                const int current = bar() - bank;
                const int next = current < 0 ? 0 : (current + 1) % available;
                selectBar(bank + next);
            }
            break;
        }
        case 2:
            askClear();
            break;
        case 3:
            quantize();
            break;
        case 4:
            host_->command({"seq.randomizeSlices", host_->state().selectedTrack - 1, bar(), barSteps()});
            break;
        default:
            break;
        }
        focus_ = control;
    }

    // The steps an action works on: the shown bar's targets, else every step of the bar (bit n = step n + 1).
    std::uint16_t barSteps() const noexcept
    {
        const auto shown = base::stepKeyBits(targets_, firstStep());
        return shown != 0 ? shown : kBarMask;
    }

    std::uint16_t sliceSteps(const SequenceView& v) const noexcept
    {
        const int first = firstStep();
        std::uint16_t mask = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
            if (v.cells[static_cast<std::size_t>(first + n)].slice >= 0)
                mask = static_cast<std::uint16_t>(mask | (1u << n));
        return mask;
    }

    bool canRandomizeSlices() const
    {
        const auto& v = view();
        return v.sliceCount > 1 && (sliceSteps(v) & barSteps()) != 0;
    }

    void askClear()
    {
        const auto& v = view();
        const auto mask = barSteps();
        int triggers = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            const bool on = v.generative ? v.programmed[static_cast<std::size_t>(firstStep() + n)]
                                         : v.cells[static_cast<std::size_t>(firstStep() + n)].kind != StepKind::Empty;
            triggers += (mask >> n & 1u) != 0 && on ? 1 : 0;
        }
        if (triggers == 0)
        {
            host_->showToast("No triggers to clear");
            return;
        }
        // The domain asks "Clear N triggers on track T, bar B?" (CANCEL / CLEAR) and clears on CLEAR.
        host_->command({"seq.confirmClear", host_->state().selectedTrack - 1, bar(), mask});
    }

    void quantize()
    {
        const auto& v = view();
        const auto mask = barSteps();
        int moved = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            const auto step = static_cast<std::size_t>(firstStep() + n);
            moved += (mask >> n & 1u) != 0 && v.stepOffsets[step] ? 1 : 0;
        }
        host_->command({"seq.quantize", host_->state().selectedTrack - 1, bar(), mask});
        char text[48];
        std::snprintf(text, sizeof text, "Quantized %d trigger%s", moved, moved == 1 ? "" : "s");
        host_->showToast(text);
    }

    bool touchAt(const hal::ControlEvent& e, UiContext& ctx)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            if (host_->state().sequenceStepTouched)
            {
                if (heldByTouch_)
                    host_->state().setTouchStepHeld(0);
                else if (! touchHoldDue(ctx.nowMs))
                    toggleTarget(touchStep_);
            }
            host_->state().sequenceStepTouched = false;
            touchStep_ = 0;
            heldByTouch_ = false;
            pressed_ = -1;
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        if (const int seg = segmentAt(kModeSwitch, 2, x, y); ! host_->state().shift && seg >= 0)
        {
            if (seg == 1)
                host_->open("track.generate");
            return true;
        }
        if (const int n = StepGrid::stepAt(x, y); n > 0)
        {
            touchStep_ = firstStep() + n;
            host_->state().sequenceStepTouched = true;
            touchAtMs_ = ctx.nowMs;
            heldByTouch_ = false;
            return true;
        }
        const auto& row = drewSliceRow_ ? kSliceRow : kBottomRow;
        // SHIFT and sample loads can change the next frame's buttons before the current frame leaves the display.
        if (const int b = segmentAt(row.bar, drawnBars_.count, x, y); b >= 0)
        {
            if (b < drawnBars_.available)
            {
                selectBar(drawnBars_.first + b);
                focus_ = 1;
            }
            return true;
        }
        const auto& v = view();
        const auto slices = sliceSteps(v);
        // The sample can finish loading between the last frame and a tap. Wait for the new button layout.
        if ((slices != 0) != drewSliceRow_)
            return false;
        if (const int seg = segmentAt(row.triggerType, static_cast<int>(std::size(kTypes)), x, y); seg >= 0)
            activate(0, seg);
        else if (contains(row.clear, x, y))
        {
            pressed_ = 2;
            activate(2, -1);
        }
        else if (contains(row.quantize, x, y))
        {
            pressed_ = 3;
            activate(3, -1);
        }
        else if (slices != 0 && contains(kRandomize, x, y))
        {
            if (v.sliceCount > 1 && (slices & barSteps()) != 0)
            {
                pressed_ = 4;
                activate(4, -1);
            }
        }
        else
            return false;
        return true;
    }

    // --- per frame: long-press hold ---
    bool touchHoldDue(double nowMs) const noexcept
    {
        return host_ != nullptr && host_->state().sequenceStepTouched && ! heldByTouch_ &&
               nowMs - touchAtMs_ >= kLongPressMs;
    }

    void sync(double nowMs)
    {
        if (touchHoldDue(nowMs))
        {
            heldByTouch_ = true;
            host_->state().setTouchStepHeld(touchStep_); // a long-press holds the step
        }
    }

    ScreenHost* host_;
    mutable StepGridModel model_ {};
    base::StepMask targets_; // bit s = pattern step s (0-based) is a target
    int focus_ = 0;             // TRIGGER TYPE has the focus on entry (mockup)
    int pressed_ = -1;
    std::uint32_t pressedStepKeys_ = 0;
    int touchStep_ = 0;
    double touchAtMs_ = 0;
    bool heldByTouch_ = false;
    mutable std::size_t drawnSliceCount_ = 0;
    mutable bool drewSliceRow_ = false;
    mutable BarButtons drawnBars_ {};
    mutable std::array<std::array<char, 24>, kTargetColumns> columnText_ {};
    mutable std::array<char, 24> loopText_ {};
};

std::unique_ptr<Widget> makeSequenceBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SequenceBody>(a);
}
} // namespace

void registerSequence(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("StepGrid", &makeSequenceBody);
    screens.add(ScreenSpec {.id = "track.sequence",
                            .title = "SEQUENCE",
                            .parent = "track.menu",
                            .body = BodyTemplate::Grid,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "StepGrid",
                            .strip = {"SEQUENCE",
                                      {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed", "seq.shift",
                                       "seq.shiftArea", "seq.transpose"},
                                      1u << 3, // separator before column 4 (KnobStrip groupMask)
                                      {"seq.offset", "seq.condition", "seq.probability", "seq.reset", "seq.rate",
                                       "seq.loopLength"},
                                      "SEQUENCE SHIFT"}}); // SHIFT held: the step chance and the track's own loop
}
} // namespace gui::screens
