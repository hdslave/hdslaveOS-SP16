// Touch strip performance, mapping and presets. All edits travel through the same project commands as UTILITY.
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchStripView.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "params/MidiFxTarget.h"

#include <cmath>

namespace gui::screens::touchstrip
{
namespace
{
namespace a = params::display::touch;
namespace law = params::display::ribbon;
namespace fx = params::midifx;
using View = TouchStripView;
using Style = TextStyleId;
using SV = std::string_view;
using std::to_string;
using Kind = hal::ControlEvent::Kind;

constexpr SV modes[] = {"PITCH", "REPEAT", "USER 1", "USER 2", "SCRATCH"};
constexpr SV axes[] = {"GATE", "RATE", "PITCH"};
constexpr SV curves[] = {"LINEAR", "SLOW", "FAST", "8 STEPS"};
struct ScaleChoice
{
    a::ScaleId id;
    SV label;
    SV title;
};
// Read across each row. Keep this order independent of the saved IDs.
constexpr ScaleChoice scales[]{{a::Chromatic, "CHROMATIC", "CHROMATIC"},
                               {a::Major, "MAJOR", "MAJOR"},
                               {a::Minor, "MINOR", "MINOR"},
                               {a::HarmonicMinor, "HARM MIN", "HARMONIC MINOR"},
                               {a::MelodicMinor, "MELO MIN", "MELODIC MINOR"},
                               {a::Dorian, "DORIAN", "DORIAN"},
                               {a::Phrygian, "PHRYGIAN", "PHRYGIAN"},
                               {a::Lydian, "LYDIAN", "LYDIAN"},
                               {a::Exotic1, "EXOTIC 1", "EXOTIC 1"},
                               {a::Exotic2, "EXOTIC 2", "EXOTIC 2"},
                               {a::Japanese, "JAPANESE", "JAPANESE"},
                               {a::MinorPenta, "MIN PENTA", "MINOR PENTATONIC"},
                               {a::MajorPenta, "MAJ PENTA", "MAJOR PENTATONIC"},
                               {a::Reverse, "REVERSE", "REVERSE CHROMATIC"}};
static_assert(std::size(scales) == a::ScaleCount);

constexpr int scaleIndex(int id)
{
    for (int i = 0; i < a::ScaleCount; ++i)
        if (scales[i].id == id)
            return i;
    return 0;
}
constexpr SV order[] = {"UP", "DOWN", "UP / DOWN", "RANDOM", "PLAYED"};
constexpr SV groups[] = {"RECENT", "MIDI FX", "MIDI CC", "MIDI NOTE", "MIXER", "AUDIO FX", "PLAYBACK"};
constexpr SV presets[] = {"GATE ARP", "RATE ARP", "SCALE ARP", "UP & DOWN"};
constexpr SV descriptions[] = {"Short plucks to sustained notes", "Six divisions from 1/4 to 1/32",
                               "Move seven scale degrees either way", "Two octaves with gate control"};
constexpr SV acts = "ribbon.applyTo", scratch = "ribbon.scratchLaw", zones = "ribbon.repeatZones",
             priority = "ribbon.repeatPriority";
constexpr StripSpec playSpec{"TOUCH ARP", {"arp.0", "arp.1", "arp.2", "arp.3", "arp.4", "arp.5"}};
constexpr StripSpec scaleSpec{"TOUCH ARP", {"arp.0", "arp.1", "arp.2", "arp.3", "arp.root", "arp.5"}};
constexpr ColumnSpec rootColumn{"ROOT", ColumnSpec::Kind::Enum, 0, 11};
constexpr StripSpec assignSpec{"ASSIGN", {"map.0", "map.1", "map.2", "map.3", "map.4", "map.5"}};
constexpr StripSpec scratchSpec{"SCRATCH", {scratch, acts, "", "", "", ""}};
constexpr StripSpec repeatSpec{"REPEAT", {zones, priority, "", "", "", ""}};
constexpr StripSpec pitchSpec{"PITCH", {"ribbon.pitchBottom", "ribbon.pitchTop", acts, "", "", ""}};
constexpr StripSpec pickerSpec{"ASSIGN PARAMETER", {}};
constexpr ColumnSpec playCols[] = {{"PITCH", ColumnSpec::Kind::Integer, -7, 7, false, true},
                                   {"RATE", ColumnSpec::Kind::Integer, 0, 5},
                                   {"GATE", ColumnSpec::Kind::Integer, 10, 95},
                                   {"ORDER", ColumnSpec::Kind::Enum, 0, 4},
                                   {"OCTAVES", ColumnSpec::Kind::Integer, 1, 4},
                                   {"SCALE", ColumnSpec::Kind::Enum, 0, a::ScaleCount - 1}};
constexpr ColumnSpec mapCols[] = {{"BOTTOM"},
                                  {"TOP"},
                                  {"CURVE", ColumnSpec::Kind::Enum, 0, 3},
                                  {"SMOOTH", ColumnSpec::Kind::Integer, 0, 150},
                                  {"DIRECTION", ColumnSpec::Kind::Bool},
                                  {"ACTIVE", ColumnSpec::Kind::Bool}};
std::size_t ix(int i)
{
    return static_cast<std::size_t>(i);
}
float px(int i)
{
    return static_cast<float>(i);
}
constexpr SV pitchNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
std::string note(int key)
{
    return key < 0 || key > 127 ? "–" : std::string(pitchNames[key % 12]) + to_string(key / 12);
}
std::string value(const a::Arp& arp, int field)
{
    const int n = arp[ix(field)];
    switch (field)
    {
    case a::Rate:
        return std::string(fx::syncName(a::syncIndex[n]));
    case a::Gate:
        return to_string(n) + "%";
    case a::Order:
        return std::string(order[n]);
    case a::Scale:
        return std::string(scales[scaleIndex(n)].label);
    default:
        return (field == a::Pitch && n > 0 ? "+" : "") + to_string(n);
    }
}

enum Page
{
    Play,
    Assign,
    Presets,
    Scales,
    Picker
};
enum Action
{
    Mode,
    Tab,
    Enable,
    Source,
    Axis,
    SetScale,
    SetRoot,
    Focus,
    Cell,
    Choose,
    Group,
    Slot,
    PageBy,
    Remove,
    Undo,
    Add,
    Preset,
    Pref,
    Range,
    Activate,
    Owner,
    OpenMidiFx
};
struct Button
{
    RectF r;
    Action action;
    int arg;
};
struct Choice
{
    std::string key, label, group;
    int category, code;
    bool midi;
};

// A hit area is recorded from the same rectangle that draws it.
struct Paint
{
    DrawList& dl;
    const UiContext& ctx;
    std::vector<Button>& buttons;
    const tokens::Palette& p;
    void label(RectF r, SV text, Style style, std::uint32_t colour, Align align = Align::Centre) const
    {
        if (ctx.measure && ctx.measure(style, text) > r.w - 16)
            style = ctx.measure(Style::Body, text) <= r.w - 16 ? Style::Body : Style::Caption;
        const float x = align == Align::Centre ? r.x + r.w / 2 : align == Align::Left ? r.x + 12 : r.x + r.w - 12;
        dl.text(x, CapMid{r.y + r.h / 2}, align, style, colour, text, 0, {r.x + 6, r.x + r.w - 6});
    }
    void panel(RectF r, bool on = false) const
    {
        dl.fill(r, on ? p.accentWeak : p.surface1, tokens::radiusXs);
        dl.stroke(r, on ? p.accent : p.border, on ? 2.0f : 1.0f, tokens::radiusXs);
        if (on)
            dl.fill({r.x + 2, r.y + 2, r.w - 4, 3}, p.accent);
    }
    void button(RectF r, SV text, Action action, int arg = 0, bool on = false) const
    {
        panel(r, on);
        if (! on)
            dl.fill({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, p.surface2, tokens::radiusXs);
        label(r, text, Style::Title, p.text1);
        buttons.push_back({r, action, arg});
    }
    void meter(RectF r, float t) const
    {
        dl.fill({r.x, r.y + r.h / 2 - 4, r.w, 8}, p.surface3);
        if (t < 0)
            return;
        const float w = r.w * std::clamp(t, 0.f, 1.f);
        dl.fill({r.x, r.y + r.h / 2 - 4, w, 8}, p.accent);
        dl.fill({r.x + w - 2, r.y + r.h / 2 - 11, 4, 22}, p.text1);
    }
};

// A single pitch transform keeps the keyboard, semitone lanes and generated notes aligned.
struct RollRange
{
    static constexpr float top = 352, bottom = 560;
    int low = 128, high = -1;
    void include(int key)
    {
        if (key >= 0 && key <= 127)
        {
            low = std::min(low, key);
            high = std::max(high, key);
        }
    }
    static bool accidental(int key)
    {
        constexpr bool black[] = {false, true, false, true, false, false, true, false, true, false, true, false};
        return black[key % 12];
    }
    void fit()
    {
        // Give even a single note one octave of context. Prefer C-to-C for chords,
        // but avoid two mostly empty octaves when a small interval crosses C.
        const int lowerC = low / 12 * 12;
        const int upperC = std::min(127, ((high + 11) / 12) * 12);
        constexpr int halfOctave = 6;
        if (high - low >= halfOctave && (low - lowerC) + (upperC - high) <= halfOctave)
        {
            low = lowerC;
            high = upperC;
        }
        if (high - low < 12)
        {
            low = std::clamp((low + high - 12) / 2, 0, 115);
            high = low + 12;
        }
        // End on whole white keys so the end accidentals always have a white key behind them.
        if (accidental(low))
            --low;
        if (accidental(high))
            ++high;
    }
    float height() const { return (bottom - top) / px(high - low + 1); }
    float centre(int key) const { return top + (px(high - key) + .5f) * height(); }
};

void drawPianoRoll(const Paint& b, RollRange range, const params::display::TouchArpMarks& marks, int current,
                   bool random, std::uint32_t colour)
{
    constexpr float left = 224, keyWidth = 48, blackWidth = 24, grid = left + keyWidth;
    constexpr float width = 1040 - keyWidth, column = width / base::kStepsPerBar;
    constexpr float top = RollRange::top, bottom = RollRange::bottom;
    const auto& p = b.p;
    auto& dl = b.dl;
    range.fit();
    const float h = range.height();
    const int now = current < 0 ? -1 : marks[ix(current)].key;
    const auto keyFace = p.outlined ? p.surface1 : theme::mix(p.surface2, p.text1, .23f);
    const auto ebony = p.outlined ? p.text1 : p.bg;
    const auto natural = theme::mix(p.surface1, p.surface2, .65f);
    const auto sharp = theme::mix(p.surface1, p.bg, .55f);

    // Each black key straddles the two adjacent white keys. Keep the octave labels
    // at the long ends of the white keys, clear of the black key faces.
    dl.fill({left, top, keyWidth, bottom - top}, keyFace);
    for (int key = range.low; key <= range.high; ++key)
    {
        const float y = range.centre(key);
        const bool black = RollRange::accidental(key);
        const auto lane = black ? sharp : natural;
        dl.fill({grid, y - h / 2, width, h}, key == now ? theme::mix(lane, colour, .18f) : lane);
        if (black)
            continue;
        const float above = key < range.high && RollRange::accidental(key + 1) ? h : h / 2;
        const float below = key > range.low && RollRange::accidental(key - 1) ? h : h / 2;
        if (key == now)
            dl.fill({left, y - above, keyWidth, above + below}, colour);
        if (key != range.low)
            dl.fill({left, y + below - .75f, keyWidth, 1.5f}, p.outlined ? p.borderStrong : p.surface1);
        if (key % 12 == 0 && key != range.low)
            dl.fill({grid, y + h / 2 - .75f, width, 1.5f}, p.border);
    }
    for (int key = range.low; key <= range.high; ++key)
    {
        const float y = range.centre(key);
        if (RollRange::accidental(key))
            dl.fill({left, y - h / 2, blackWidth, h}, key == now ? colour : ebony, 1);
        if (key % (h < 3 ? 24 : 12) == 0)
        {
            const float mid = std::clamp(y, top + 9, bottom - 9);
            const float labelWidth = keyWidth - blackWidth;
            if (h < 12)
                dl.fill({left + blackWidth, mid - 9, labelWidth, 18}, key == now ? colour : keyFace);
            dl.text(grid - labelWidth / 2, CapMid{mid}, Align::Centre, Style::Caption,
                    key == now ? p.onAccent : p.text1, note(key));
        }
    }

    // Every fourth trigger is a stronger guide. Only the current column carries a playhead.
    dl.fill({left, 320, grid + width - left, top - 320}, p.surface2);
    if (now < 0)
        b.label({left, 320, keyWidth, top - 320}, "KEY", Style::Label, p.text2);
    else
    {
        const auto pitch = note(now);
        const auto keyStyle = pitch.size() > 3 ? Style::Caption : Style::Label;
        dl.text(left + keyWidth / 2, CapMid{328}, Align::Centre, keyStyle, colour, pitch);
        dl.text(left + keyWidth / 2, CapMid{344}, Align::Centre, Style::Caption, p.text1, to_string(now));
    }
    for (int i = 0; i < base::kStepsPerBar; ++i)
    {
        const float x = grid + px(i) * column;
        const bool group = i % 4 == 0;
        const bool head = i == current;
        if (head)
        {
            dl.fill({x, top, column, bottom - top}, theme::withOpacity(colour, .13f));
            dl.fill({x, 320, column, top - 320}, colour);
        }
        dl.fill({x, 320, group ? 2.f : 1.f, bottom - 320}, group ? p.borderStrong : p.border);
        if (head)
            dl.fill({x, top, 2, bottom - top}, colour);
        b.label({x, 320, column, top - 320}, to_string(i + 1), Style::Label,
                head    ? p.onAccent
                : group ? p.text1
                        : p.text2);
        const auto& mark = marks[ix(i)];
        if (mark.key < 0)
        {
            if (random && i > current)
                b.label({x, top, column, bottom - top}, "?", Style::Body, p.text3);
            continue;
        }
        const auto ink = head ? p.text1 : i > current && current >= 0 ? theme::mix(p.surface1, colour, .55f) : colour;
        const float bar = std::max(1.6f, h - std::min(2.f, h * .17f));
        dl.fill({x, range.centre(mark.key) - bar / 2, column * std::clamp(mark.gate, 0.f, 1.f), bar}, ink, 1);
    }
}

class Performance final : public Widget, public StripOwner, public LeaveGuard
{
    ScreenHost* host_;
    mutable int mode_ = 0, seenMode_ = 0;
    mutable Page page_ = Play;
    mutable int place_ = 0, cursor_ = 0, group_ = 1, slot_ = 0;
    mutable std::vector<Button> hits_;
    mutable std::vector<Choice> choices_;
    mutable std::array<std::string, base::kKnobs> text_;
    mutable bool moving_ = false, mapping_ = false;
    mutable const View* columns_ = nullptr;
    int bank() const { return mode_ == 3 ? 1 : 0; }
    int actual() const { return host_ ? std::clamp(host_->state().stripMode, 0, 4) : 0; }
    void follow() const
    {
        const int live = actual();
        if (live == seenMode_)
            return;
        seenMode_ = mode_ = live;
        page_ = Play;
        place_ = 0;
        select();
    }
    void select() const
    {
        if (host_)
            host_->command({"ribbon.selectPlace", bank(), place_});
    }
    const View& view() const
    {
        static const View empty;
        const auto* v = host_ ? host_->viewAs<View>(kTouchStripView) : nullptr;
        return v ? *v : empty;
    }
    const View::Place& row(const View& v, int i) const { return v.user[ix(bank())][ix(i)]; }
    int find(const View& v, SV key) const
    {
        for (int i = 0; i < kPlaces; ++i)
            if (row(v, i).target == key)
                return i;
        return kPlaces;
    }
    int position(const View& v) const { return mode_ == actual() ? v.effective : -1; }
    int rootNote(const View& v) const { return a::rootNote(v.root, v.arpRoot[ix(bank())]); }
    a::Arp liveArp(const View& v) const
    {
        const auto& arp = v.arp[ix(bank())];
        return position(v) >= 0 && arp[a::Enabled] ? a::effective(arp, position(v)) : arp;
    }
    std::string format(const View::Place& r, float t) const
    {
        char s[64]{};
        if (const auto dest = fx::target(r.target))
        {
            const auto& d = fx::def(dest.type)->values[ix(dest.knob)];
            if (dest.type == fx::Type::Arp && dest.knob == fx::arp::Rate)
                t = 1 - t;
            fx::format(s, sizeof s, dest.type, dest.knob, d.lo + static_cast<int>(std::lround(t * px(d.hi - d.lo))));
        }
        else if (const auto* spec = host_->values().spec(r.target))
        {
            const float num = spec->minValue + t * (spec->maxValue - spec->minValue);
            spec->formatValue(spec->kind == ColumnSpec::Kind::Continuous ? num : std::round(num), s, sizeof s);
        }
        return *s ? std::string(s) : to_string(static_cast<int>(std::lround(t * 100))) + "%";
    }
    // These preferences are global. A normal shell column is scoped to the selected track.
    SV preference(int col) const
    {
        if (mode_ == 1 && col < 2)
            return col == 0 ? zones : priority;
        if (mode_ == 4 && col < 2)
            return col == 0 ? scratch : acts;
        return mode_ == 0 && col == 2 ? acts : SV{};
    }
    std::string setting(SV key) const
    {
        char s[48]{};
        if (const auto* spec = host_->values().spec(key))
            spec->formatValue(host_->values().get(key, 0), s, sizeof s);
        return s;
    }
    void gather(const View& v) const
    {
        choices_.clear();
        auto add = [&](Choice c)
        {
            if (group_ != 0 && group_ != c.category)
                return;
            if (group_ == 1 && c.code / 10000 != slot_)
                return;
            if (group_ == 0 && std::find(v.recent.begin(), v.recent.end(), c.key) == v.recent.end())
                return;
            choices_.push_back(std::move(c));
        };
        for (const auto& f : v.fx)
            add({f.key, f.label, f.group, 1, f.code, true});
        int index = 0;
        for (const auto& t : v.targets)
        {
            const int group = (t.key.starts_with("midi.cc") || t.group.starts_with("MIDI CC")) ? 2
                              : t.key.starts_with("midi.")                                     ? 3
                              : t.group == "MIXER"                                             ? 4
                              : t.key.starts_with("fx")                                        ? 5
                                                                                               : 6;
            add({std::string(t.key), t.label, std::string(t.group), group, index++, false});
        }
        if (! group_)
            std::sort(choices_.begin(), choices_.end(),
                      [&](const auto& x, const auto& y)
                      {
                          return std::find(v.recent.begin(), v.recent.end(), x.key) <
                                 std::find(v.recent.begin(), v.recent.end(), y.key);
                      });
    }
    void picker(const View& v)
    {
        page_ = Picker;
        cursor_ = 0;
        group_ = v.fx.empty() ? (v.noteTrack ? 2 : 4) : 1;
        slot_ = v.fx.empty() ? 0 : v.fx.front().code / 10000;
        const auto& key = row(v, place_).target;
        if (! key.empty())
        {
            for (int g = 1; g < static_cast<int>(std::size(groups)); ++g)
            {
                group_ = g;
                if (const auto target = fx::target(key))
                    slot_ = target.slot;
                gather(v);
                for (int i = 0; i < static_cast<int>(choices_.size()); ++i)
                    if (choices_[ix(i)].key == key)
                    {
                        cursor_ = i;
                        return;
                    }
            }
            group_ = v.noteTrack ? 1 : 4;
        }
        gather(v);
    }
    void choose(const View& v, Choice c)
    {
        const int existing = find(v, c.key);
        if (existing != kPlaces)
            place_ = existing;
        else if (! host_->command({c.midi ? "ribbon.assignFx" : "ribbon.assignItem", bank(), place_, c.code}))
        {
            host_->showToast("Target changed. Choose again.");
            return;
        }
        page_ = Assign;
        select();
    }

public:
    Performance(const BodyArgs& args, int set) : host_(args.host)
    {
        seenMode_ = actual();
        mode_ = set < 0 ? seenMode_ : set + 2;
        page_ = set < 0 ? Play : Assign;
        select();
    }
    bool mayLeave(SV destination) override
    {
        if (! destination.empty() || (page_ != Picker && page_ != Scales))
            return true;
        page_ = page_ == Scales ? Play : Assign;
        return false;
    }
    RectF bounds() const noexcept override { return {16, 152, 1248, 480}; }
    bool dirty(double) const override
    {
        if (seenMode_ != actual())
            return true;
        const auto& v = view();
        return moving_ || v.contact || v.step >= 0 || (mode_ == 4 && v.play >= 0);
    }
    const StripSpec* contextualStrip() const override
    {
        follow();
        if (mode_ == 0)
            return &pitchSpec;
        if (mode_ == 1)
            return &repeatSpec;
        if (mode_ == 4)
            return &scratchSpec;
        const bool enabled = view().arp[ix(bank())][a::Enabled] != 0;
        if (page_ == Scales && ! enabled)
            page_ = Play;
        mapping_ = page_ == Assign || (page_ == Play && ! enabled);
        if (page_ == Scales)
            return &scaleSpec;
        return page_ == Picker ? &pickerSpec : mapping_ ? &assignSpec : &playSpec;
    }
    SV stripTab() const override
    {
        if (mode_ != 2 && mode_ != 3)
            return {};
        if (page_ == Picker)
            return "ASSIGN PARAMETER";
        if (page_ == Assign)
            return bank() ? "USER 2 · ASSIGN" : "USER 1 · ASSIGN";
        if (mapping_)
            return bank() ? "USER 2 · MAPPINGS" : "USER 1 · MAPPINGS";
        return bank() ? "USER 2 · TOUCH ARP" : "USER 1 · TOUCH ARP";
    }
    const ColumnSpec* stripSpec(SV key) const override
    {
        if (key == "arp.root")
            return &rootColumn;
        if (key.size() != 5 || key.back() < '0' || key.back() > '5')
            return nullptr;
        return key.starts_with("arp.")   ? &playCols[key.back() - '0']
               : key.starts_with("map.") ? &mapCols[key.back() - '0']
                                         : nullptr;
    }
    void stripColumn(int col, ParamColumnModel& c) const override
    {
        if (mode_ != 2 && mode_ != 3)
        {
            if (auto key = preference(col); ! key.empty())
                c.value = host_->values().get(key, 0);
            return;
        }
        // The shell fills the strip left to right. Resolve its six controls from the same engine snapshot.
        if (col == 0 || ! columns_)
            columns_ = &view();
        const auto& v = *columns_;
        auto& text = text_[ix(col)];
        c.locked = false;
        c.disabled = false;
        if (mapping_)
        {
            const auto& r = row(v, place_);
            const float values[] = {
                r.bottom, r.top, px(r.curve), px(r.smoothMs), r.bottom > r.top ? 1.f : 0.f, r.disabled ? 0.f : 1.f};
            c.value = values[col];
            c.disabled = r.target.empty();
            if (c.disabled)
                text = "–";
            else if (col < 2)
                text = format(r, c.value);
            else if (col == 2)
                text = curves[r.curve];
            else if (col == 3)
                text = to_string(r.smoothMs) + " ms";
            else if (col == 4)
                text = r.bottom > r.top ? "DOWN" : "UP";
            else
                text = r.disabled ? "OFF" : "ON";
        }
        else if (page_ == Scales && col == 4)
        {
            const int root = rootNote(v);
            c.value = px(root);
            text = pitchNames[root];
            if (v.arpRoot[ix(bank())] == 0)
                c.subReadout = "TRACK";
        }
        else
        {
            const auto arp = liveArp(v);
            const int field = col + a::Pitch;
            c.value = px(field == a::Scale ? scaleIndex(arp[a::Scale]) : arp[ix(field)]);
            text = value(arp, field);
            if (arp[a::Enabled] && field == a::Gate - arp[a::Axis])
            {
                c.subReadout = "STRIP";
                c.readOnly = position(v) >= 0;
            }
        }
        c.valueText = text;
    }
    long long stripSteps(int col, const ColumnSpec&, bool fine) const override
    {
        return mapping_ && mode_ >= 2 && mode_ <= 3 && col < 2 ? (fine ? 1000 : 100) : -1;
    }
    bool stripTurn(int col, const ColumnSpec& column, int n, bool fine) override
    {
        if (mode_ != 2 && mode_ != 3)
        {
            const auto key = preference(col);
            if (key.empty())
                return false;
            auto& values = host_->values();
            values.set(key, 0, column.step(values.get(key, 0), n, fine));
            return true;
        }
        const auto& v = view();
        if (mapping_)
        {
            const auto& r = row(v, place_);
            if (r.target.empty())
                return true;
            const int scope = bank() * kPlaces + place_;
            if (col < 2)
            {
                float step = fine ? .001f : .01f;
                if (auto dest = fx::target(r.target))
                {
                    const auto& spec = fx::def(dest.type)->values[ix(dest.knob)];
                    step = 1.f / px(std::max(1, spec.hi - spec.lo));
                    if (! fine && spec.hi - spec.lo > 100)
                        step *= 5;
                }
                else if (const auto* spec = host_->values().spec(r.target); spec && spec->maxValue > spec->minValue)
                {
                    step = (fine ? spec->fineStep : spec->coarseStep) / (spec->maxValue - spec->minValue);
                }
                host_->values().set(col ? "ribbon.userTop" : "ribbon.userBottom", static_cast<std::uint16_t>(scope),
                                    std::clamp((col ? r.top : r.bottom) + px(n) * step, 0.f, 1.f));
            }
            else
            {
                const int next = col == 2   ? std::clamp(r.curve + n, 0, 3)
                                 : col == 3 ? std::clamp(r.smoothMs + n * (fine ? 1 : 10), 0, 150)
                                 : n > 0    ? 1
                                            : 0;
                host_->command({"ribbon.response", scope, col, next});
            }
        }
        else if (page_ == Scales && col == 4)
        {
            const int root = (rootNote(v) + n % 12 + 12) % 12;
            host_->command({"ribbon.root", bank(), root + 1});
        }
        else if (page_ != Picker)
        {
            const auto& arp = v.arp[ix(bank())];
            const int field = col + a::Pitch;
            if (field == a::Scale)
                turnScale(arp[a::Scale], n);
            else
                host_->command({"ribbon.arp", bank(), field, arp[ix(field)] + n});
        }
        return true;
    }
    void turnScale(int id, int steps)
    {
        const int next = std::clamp(scaleIndex(id) + steps, 0, a::ScaleCount - 1);
        host_->command({"ribbon.arp", bank(), a::Scale, scales[next].id});
    }
    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (! host_)
            return false;
        follow();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (page_ == Scales)
                turnScale(view().arp[ix(bank())][a::Scale], e.value);
            else if (page_ == Picker)
                cursor_ = std::clamp(cursor_ + e.value, 0, std::max(0, static_cast<int>(choices_.size()) - 1));
            else if (page_ == Assign)
            {
                place_ = std::clamp(place_ + e.value, 0, kPlaces - 1);
                select();
            }
            else if (page_ == Presets)
                cursor_ = std::clamp(cursor_ + e.value, 0, 3);
            else
                return false;
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (page_ == Scales)
                page_ = Play;
            else if (page_ == Play && (mode_ == 2 || mode_ == 3) && view().arp[ix(bank())][a::Enabled])
                page_ = Scales;
            else if (page_ == Picker)
                press(Choose, cursor_);
            else if (page_ == Assign)
            {
                const auto& v = view();
                place_ = std::min(place_, find(v, ""));
                select();
                picker(v);
            }
            else if (page_ == Presets)
                press(Preset, cursor_);
            else
                return false;
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const auto x = touch::x(e), y = touch::y(e);
            for (const auto& hit : hits_)
            {
                const auto r = hit.r;
                if (x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h)
                {
                    press(hit.action, hit.arg);
                    return true;
                }
            }
        }
        return false;
    }
    void press(Action action, int arg)
    {
        const auto& v = view();
        const auto arp = v.arp[ix(bank())];
        switch (action)
        {
        case Owner:
            host_->open(arg == 0 ? "xfader" : "xyfx");
            break;
        case OpenMidiFx:
            host_->open("track.midiFx");
            break;
        case Mode:
        case Activate:
            mode_ = arg;
            host_->command({"ribbon.mode", mode_});
            seenMode_ = actual();
            if (action == Mode)
            {
                place_ = 0;
                page_ = Play;
            }
            select();
            break;
        case Tab:
            page_ = static_cast<Page>(arg);
            cursor_ = 0;
            break;
        case SetRoot:
            host_->command({"ribbon.root", bank(), arg});
            break;
        case SetScale:
            host_->command({"ribbon.arp", bank(), a::Scale, arg});
            break;
        case Enable:
        case Source:
        case Axis:
        {
            int field = action == Enable ? a::Enabled : action == Source ? a::Source : a::Axis;
            host_->command({"ribbon.arp", bank(), field, (arp[ix(field)] + 1) % (a::maximum[ix(field)] + 1)});
            break;
        }
        case Focus:
            place_ = arg;
            select();
            break;
        case Cell:
        {
            const int at = std::min(arg, find(v, ""));
            const bool open = place_ == at || row(v, at).target.empty() || row(v, arg).target.empty();
            place_ = at;
            select();
            if (open)
                picker(v);
            break;
        }
        case Group:
        case Slot:
            if (action == Group)
            {
                group_ = arg;
                slot_ = v.fx.empty() ? 0 : v.fx.front().code / 10000;
            }
            else
                slot_ = arg;
            cursor_ = 0;
            gather(v);
            break;
        case PageBy:
            cursor_ = std::clamp(cursor_ + arg, 0, std::max(0, static_cast<int>(choices_.size()) - 1));
            break;
        case Choose:
            if (arg >= 0 && arg < static_cast<int>(choices_.size()))
                choose(v, choices_[ix(arg)]);
            break;
        case Add:
            group_ = 0;
            gather(v);
            if (choices_.empty())
            {
                if (find(v, "") == kPlaces)
                {
                    host_->showToast("Select a row and choose CHANGE.");
                    return;
                }
                place_ = find(v, "");
                select();
                picker(v);
            }
            else
            {
                const int empty = find(v, "");
                if (empty == kPlaces && find(v, choices_.front().key) == kPlaces)
                {
                    host_->showToast("Bank full. Select a row and choose CHANGE.");
                    return;
                }
                if (empty != kPlaces)
                    place_ = empty;
                choose(v, choices_.front());
            }
            break;
        case Remove:
            if (! row(v, place_).target.empty())
            {
                select();
                host_->open("utility.touchStrip.delete");
            }
            break;
        case Undo:
            host_->command({"edit.undo"});
            break;
        case Preset:
            host_->command({"ribbon.preset", bank(), arg});
            page_ = Play;
            break;
        case Pref:
        {
            if (arg >= 4)
            {
                host_->values().set(scratch, 0, px(arg - 4));
                break;
            }
            const SV keys[] = {acts, scratch, zones, priority};
            const auto key = keys[arg];
            if (const auto* spec = host_->values().spec(key))
            {
                const float now = host_->values().get(key, 0);
                host_->values().set(key, 0, now >= spec->maxValue ? spec->minValue : now + 1);
            }
            break;
        }
        case Range:
            host_->open("utility.touchStrip.pitchRange");
            break;
        }
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (! host_)
            return;
        follow();
        const auto& v = view();
        hits_.clear();
        moving_ = v.contact || v.step >= 0 || (mode_ == 4 && v.play >= 0);
        const auto& p = ctx.palette;
        Paint b{dl, ctx, hits_, p};
        if (page_ == Picker)
        {
            drawPicker(b, v);
            return;
        }
        for (int i = 0; i < 5; ++i)
        {
            const RectF r{16, 152 + 98 * px(i), 192, 88};
            const bool current = mode_ == i;
            const auto colour = p.classic ? theme::trackColour(p, v.track) : p.accent;
            const auto ink = current ? colour : p.text2;
            dl.fill(r, current ? p.surface3 : p.surface2, tokens::radiusXs);
            dl.stroke(r, current ? p.text1 : p.border, current ? 2.f : 1.f, tokens::radiusXs);
            if (actual() == i)
                dl.fill({r.x + 4, r.y + 5, 5, r.h - 10}, colour);
            const float x = r.x + 22, y = r.y + 44;
            if (i == 0)
            {
                for (int j = 0; j < 7; ++j)
                    dl.fill({x + 4 * px(j), y + std::clamp(12 - 4 * px(j), -8.f, 8.f), 5, 3}, ink);
            }
            else if (i == 1)
            {
                for (int j = 0; j < 4; ++j)
                {
                    dl.fill({x + 7 * px(j), y - 9, 2, 20}, ink);
                    dl.fill({x + 7 * px(j), y + (j % 2 ? 9 : -9), 7, 2}, ink);
                }
            }
            else if (i == 4)
            {
                constexpr float heights[] = {5, 16, 29, 14, 21, 8};
                for (int j = 0; j < static_cast<int>(std::size(heights)); ++j)
                    dl.fill({x + 5 * px(j), y - heights[j] / 2, 2, heights[j]}, ink);
            }
            else if (v.arp[ix(i - 2)][a::Enabled])
            {
                for (int j = 0; j < 4; ++j)
                    dl.fill({x + 7 * px(j), y + 8 - 6 * px(j), 6, 4}, ink);
            }
            else
            {
                for (int j = 0; j < 3; ++j)
                {
                    dl.fill({x, y - 10 + 10 * px(j), 26, 2}, ink);
                    dl.fill({x + (j % 2 ? 18.f : 6.f), y - 13 + 10 * px(j), 4, 8}, ink);
                }
            }
            b.label({r.x + 50, r.y, 142, r.h}, modes[i], Style::Title, p.text1, Align::Left);
            hits_.push_back({r, Mode, i});
        }
        const auto* owners = host_->viewAs<gui::TouchStripView>(gui::kTouchStripView);
        if (owners && owners->count > 0 && (page_ == Play || page_ == Scales))
        {
            const auto owner = owners->owners.front();
            const auto name = std::string(owner);
            b.label({224, 258, 1040, 72}, name + " is using the strip", Style::Title, p.text1);
            b.button({520, 358, 448, 86}, "OPEN " + name, Owner, owner == "XFADER" ? 0 : 1);
            if (mode_ == 2 || mode_ == 3)
                b.button({520, 460, 448, 78}, "EDIT ASSIGNMENTS", Tab, Assign);
            return;
        }
        if (mode_ != 2 && mode_ != 3)
        {
            drawOther(b, v);
            return;
        }
        b.button({224, 152, 196, 70}, "PLAY", Tab, Play, page_ == Play || page_ == Scales);
        b.button({428, 152, 250, 70}, "ASSIGN   " + to_string(find(v, "")) + " / 8", Tab, Assign, page_ == Assign);
        b.button({686, 152, 224, 70}, "PRESETS", Tab, Presets, page_ == Presets);
        const bool on = v.arp[ix(bank())][a::Enabled] != 0;
        if (mode_ != actual())
        {
            b.button({922, 152, 194, 70}, "ACTIVATE  " + std::string(modes[mode_]), Activate, mode_);
            b.button({1124, 152, 140, 70}, on ? "ARP ON" : "ARP OFF", Enable, 0, on);
        }
        else
            b.button({928, 152, 336, 70}, on ? "TOUCH ARP     ON" : "TOUCH ARP     OFF", Enable, 0, on);
        if (page_ == Assign)
            drawAssign(b, v);
        else if (page_ == Presets)
        {
            for (int i = 0; i < 4; ++i)
            {
                const RectF r{224 + 524 * px(i % 2), 236 + 157 * px(i / 2), 516, 149};
                b.panel(r, cursor_ == i);
                b.label({r.x, r.y + 18, r.w, 55}, presets[i], Style::Title, p.text1);
                b.label({r.x, r.y + 74, r.w, 50}, descriptions[i], Style::Body, p.text2);
                hits_.push_back({r, Preset, i});
            }
            b.label({224, 554, 810, 78}, "Changes only the arp. Your assignments stay in place.", Style::Body, p.text2,
                    Align::Left);
            b.button({1040, 558, 224, 74}, "UNDO", Undo);
        }
        else if (on)
        {
            if (page_ == Scales)
                drawScales(b, v);
            else
                drawArp(b, v);
            drawAxis(b, v);
        }
        else
            drawMacro(b, v);
    }
    void drawAssign(const Paint& b, const View& v) const
    {
        const auto& p = b.p;
        for (int i = 0; i < kPlaces; ++i)
        {
            const RectF r{224 + 524 * px(i / 4), 236 + 81 * px(i % 4), 516, 74};
            const auto& item = row(v, i);
            b.panel(r, i == place_);
            b.label({r.x, r.y, 56, r.h}, "0" + to_string(i + 1), Style::Body, p.text2);
            if (item.target.empty())
                b.label({r.x + 48, r.y, 440, r.h}, "+  Assign", Style::Title, p.text2, Align::Left);
            else
            {
                b.label({r.x + 48, r.y + 2, 452, 36}, item.path, Style::BodyStrong, p.text1, Align::Left);
                const SV hint = item.disabled ? "OFF" : item.status;
                b.label({r.x + 48, r.y + 36, 150, 34}, hint, Style::Caption, p.text2, Align::Left);
                b.label({r.x + 164, r.y + 34, 344, 38},
                        position(v) >= 0 && v.targeted && item.available && ! item.disabled
                            ? format(item, v.live[ix(i)])
                            : format(item, item.bottom) + "  →  " + format(item, item.top),
                        Style::Title, p.classic ? theme::trackColour(p, v.track) : p.text1, Align::Right);
            }
            hits_.push_back({r, Cell, i});
        }
        group_ = 0;
        gather(v);
        b.button({224, 566, 348, 66}, choices_.empty() ? "+   ASSIGN" : "ADD  ·  " + choices_.front().label, Add);
        b.button({580, 566, 220, 66}, "CHANGE", Cell, place_);
        b.button({808, 566, 222, 66}, "REMOVE", Remove);
        b.button({1038, 566, 226, 66}, "UNDO", Undo);
    }
    void drawPicker(const Paint& b, const View& v) const
    {
        const auto& p = b.p;
        gather(v);
        const int n = static_cast<int>(choices_.size());
        cursor_ = std::clamp(cursor_, 0, std::max(n - 1, 0));
        for (int i = 0; i < static_cast<int>(std::size(groups)); ++i)
            b.button({16, 152 + 69 * px(i), 196, 63}, groups[i], Group, i, group_ == i);
        if (group_ == 1)
        {
            for (int i = 0; i < fx::kSlots; ++i)
            {
                auto it = std::find_if(v.fx.begin(), v.fx.end(), [&](const auto& f) { return f.code / 10000 == i; });
                b.button({224 + 282 * px(i), 152, 274, 68},
                         it != v.fx.end() ? it->group : "FX " + to_string(i + 1) + " · EMPTY", Slot, i, i == slot_);
            }
        }
        else
            b.label({224, 152, 826, 68},
                    "ASSIGN PARAMETER    /    " + std::string(modes[mode_]) + "    /    0" + to_string(place_ + 1),
                    Style::Title, p.text1, Align::Left);
        b.button({1070, 152, 194, 68}, "CANCEL", Tab, Assign);
        if (! n)
            b.label({224, 245, 1040, 270},
                    group_ == 1 ? "Choose a MIDI FX slot on a MIDI, AS-1 or plug-in track."
                                : "Turn an assignable control on its own page first.",
                    Style::Body, p.text2);
        if (! n && group_ == 1 && v.noteTrack)
            b.button({500, 440, 480, 76}, "OPEN MIDI FX", OpenMidiFx);
        constexpr int perPage = 9;
        const int start = cursor_ / perPage * perPage;
        for (int i = start; i < std::min(n, start + perPage); ++i)
        {
            const auto& c = choices_[ix(i)];
            const RectF r{224 + 349 * px(i % 3), 232 + 110 * px((i - start) / 3), 342, 102};
            b.panel(r, i == cursor_);
            const int at = find(v, c.key);
            b.label({r.x + 6, r.y + 8, r.w - 12, 36}, c.group + (at < kPlaces ? "    /    0" + to_string(at + 1) : ""),
                    Style::Caption, p.text2, Align::Left);
            b.label({r.x + 6, r.y + 44, r.w - 12, 44}, c.label, Style::Title, p.text1, Align::Left);
            hits_.push_back({r, Choose, i});
        }
        b.label({224, 568, 660, 64},
                group_ == 1 ? "Controls the track chain. Touch Arp plays separately."
                            : "Select a control to assign it to " + std::string(modes[mode_]) + ".",
                Style::Body, p.text2, Align::Left);
        if (n > perPage)
        {
            b.button({892, 568, 118, 64}, "PREV", PageBy, -perPage);
            b.label({1010, 568, 132, 64},
                    to_string(1 + start / perPage) + " / " + to_string((n + perPage - 1) / perPage), Style::Body,
                    p.text1);
            b.button({1142, 568, 122, 64}, "NEXT", PageBy, perPage);
        }
    }
    void drawMacro(const Paint& b, const View& v) const
    {
        const auto& p = b.p;
        const int count = find(v, "");
        if (count == 0)
        {
            b.label({224, 262, 1040, 62}, "What should the strip do?", Style::Title, p.text1);
            b.button({278, 354, 448, 104}, "+  ASSIGN A PARAMETER", Tab, Assign);
            b.button({752, 354, 448, 104}, "PLAY AN ARP", Tab, Presets);
            b.label({224, 484, 1040, 62}, "Turn a control on its page first to add it here in one tap.", Style::Body,
                    p.text2);
            return;
        }
        for (int i = 0; i < count; ++i)
        {
            const auto& item = row(v, i);
            const RectF r{224 + 524 * px(i / 4), 236 + 81 * px(i % 4), 516, 74};
            b.panel(r, i == place_);
            hits_.push_back({r, Focus, i});
            b.label({r.x, r.y + 3, 360, 38}, item.path, Style::Label, p.text1, Align::Left);
            const float t = position(v) >= 0 && v.targeted ? v.live[ix(i)] : -1.f;
            b.label({r.x + 350, r.y + 3, 166, 38},
                    item.disabled      ? "OFF"
                    : ! item.available ? std::string(item.status)
                    : t < 0            ? "–"
                                       : format(item, t),
                    Style::Body, p.text1, Align::Right);
            b.meter({r.x + 18, r.y + 36, r.w - 36, 34}, item.disabled || ! item.available ? -1.f : t);
        }
        b.button({224, 568, 500, 64}, "ACTS ON    " + setting(acts), Pref, 0);
        b.label({740, 568, 524, 64},
                position(v) >= 0 && ! v.targeted ? "Check ACTS ON or hold a pad"
                : v.hold                         ? "HOLD"
                : position(v) < 0                ? "Touch the strip to play"
                                                 : "LIVE",
                Style::Body, p.text2, Align::Right);
    }
    void drawArp(const Paint& b, const View& v) const
    {
        const auto& p = b.p;
        const auto arp = liveArp(v);
        const int axis = arp[a::Axis];
        b.button({224, 236, 340, 72}, arp[a::Source] ? "NOTES    HELD KEYS" : "NOTES    TRACK CHORD", Source);
        b.button({996, 236, 268, 72}, "STRIP     " + std::string(axes[axis]) + "   ›", Axis);
        std::vector<int> keys, seq;
        const auto colour = p.classic ? theme::trackColour(p, v.track) : p.accent;
        const bool live = mode_ == actual() && v.armed;
        const int count = live ? v.notes : arp[a::Source] ? 0 : v.trackNotes;
        for (int i = 0; i < count; ++i)
        {
            const int key = live ? v.chord[ix(i)] : v.trackChord[ix(i)];
            if (i < 5)
            {
                const float x = 572 + 41 * px(5 - std::min(count, 5)) + 82 * px(i);
                const RectF tile{x + 3, 246, 76, 52};
                b.dl.fill(tile, p.surface2, tokens::radiusXs);
                b.label(tile, i == 4 && count > 5 ? "+" + to_string(count - 4) : note(key), Style::Title, colour);
            }
            const int n = a::playKey(key, v.root, v.arpRoot[ix(bank())], arp[a::Pitch], arp[a::Scale]);
            if (n >= 0 && n <= 127)
                keys.push_back(n);
        }
        if (arp[a::Order] != fx::arp::Played)
            std::sort(keys.begin(), keys.end());
        for (int o = 0; o < arp[a::Octaves]; ++o)
            for (int key : keys)
                if (key + 12 * o <= 127)
                    seq.push_back(key + 12 * o);
        if (arp[a::Order] == fx::arp::Down)
            std::reverse(seq.begin(), seq.end());
        if (arp[a::Order] == fx::arp::UpDown)
            for (int j = static_cast<int>(seq.size()) - 2; j > 0; --j)
                seq.push_back(seq[ix(j)]);
        // Only predict future columns. A held chord, a strip movement and a new random draw
        // must never change the pitches or gate lengths already played in this page.
        const int step = live ? v.step : -1;
        const int current = step % base::kStepsPerBar;
        const int start = step - current;
        auto marks = step < 0 ? params::display::TouchArpMarks{} : v.marks;
        RollRange range;
        for (int i = 0; i < base::kStepsPerBar; ++i)
        {
            auto& mark = marks[ix(i)];
            if (i > current)
            {
                mark = {};
                if (! seq.empty() && arp[a::Order] != fx::arp::Random)
                    mark = {seq[ix(start + i) % seq.size()], px(arp[a::Gate]) / 100};
            }
            range.include(mark.key);
        }
        const bool random = arp[a::Order] == fx::arp::Random;
        // Fit the whole phrase so a change of page does not move the keyboard.
        for (int key : seq)
            range.include(key);
        if (v.taken || ! v.noteTrack)
        {
            b.panel({224, 320, 1040, 240});
            b.label({224, 350, 1040, 164},
                    v.taken ? "Release the strip in XFADER or XY FX first."
                            : "Select a MIDI, AS-1 or plug-in track above.",
                    Style::BodyStrong, p.text1);
        }
        else if (range.high < 0)
        {
            drawPianoRoll(b, {60, 72}, {}, -1, false, colour);
            constexpr RectF hint{484, 426, 600, 60};
            b.panel(hint);
            b.label(hint,
                    count > 0        ? "Outside MIDI range. Move pitch toward zero."
                    : arp[a::Source] ? "Hold keys, then touch the strip."
                                     : "Choose a note on the track.",
                    Style::BodyStrong, p.text1);
        }
        else
            drawPianoRoll(b, range, marks, current, random && ! seq.empty(), colour);
    }

    void drawScales(const Paint& b, const View& v) const
    {
        const auto& p = b.p;
        const auto colour = p.classic ? theme::trackColour(p, v.track) : p.accent;
        const auto& active = scales[scaleIndex(v.arp[ix(bank())][a::Scale])];
        const int root = rootNote(v);
        const int last = v.step >= 0 && mode_ == actual() ? v.marks[ix(v.step % base::kStepsPerBar)].key : -1;
        const auto mask = a::scaleMasks[active.id];
        b.panel({224, 236, 1040, 58});
        b.label({232, 236, 350, 58}, std::string(pitchNames[root]) + "  " + std::string(active.title), Style::Title,
                colour, Align::Left);
        std::string tones;
        for (int n = 0; n < 12; ++n)
        {
            const int offset = active.id == a::Reverse ? (12 - n) % 12 : n;
            if (mask & (1u << offset))
            {
                if (! tones.empty())
                    tones += "  ";
                tones += pitchNames[(root + offset) % 12];
            }
        }
        b.label({580, 236, 510, 58}, tones, Style::Body, p.text1);
        b.label({1090, 236, 166, 58}, last < 0 ? "K5 / K6" : note(last) + "  " + to_string(last), Style::Title, p.text1,
                Align::Right);

        b.button({224, 302, 104, 62}, "TRACK", SetRoot, 0, v.arpRoot[ix(bank())] == 0);
        for (int k = 0; k < 12; ++k)
        {
            const RectF key{336 + 78 * px(k), 302, 70, 62};
            const bool selected = k == root;
            const auto face = RollRange::accidental(k) ? p.bg : p.surface3;
            b.dl.fill(key, selected ? colour : face, tokens::radiusXs);
            b.dl.stroke(key, selected ? colour : p.borderStrong, 1, tokens::radiusXs);
            b.label(key, pitchNames[k], Style::Title, selected ? p.onAccent : p.text1);
            hits_.push_back({key, SetRoot, k + 1});
        }

        constexpr int perRow = a::ScaleCount / 2;
        for (int i = 0; i < a::ScaleCount; ++i)
        {
            const auto& item = scales[i];
            const bool chosen = item.id == active.id;
            const RectF r{224 + 150 * px(i % perRow), 374 + 98 * px(i / perRow), 140, 88};
            const auto ink = chosen ? colour : p.text2;
            b.dl.fill(r, chosen ? theme::mix(p.surface2, colour, .16f) : p.surface2, tokens::radiusXs);
            b.dl.stroke(r, chosen ? colour : p.border, chosen ? 2.f : 1.f, tokens::radiusXs);
            b.label({r.x, r.y + 2, r.w, 26}, (i < 7 ? "0" : "") + to_string(i + 3), Style::Label, ink);
            b.label({r.x, r.y + 26, r.w, 32}, item.label, Style::BodyStrong, chosen ? colour : p.text1);
            for (int k = 0; k < 12; ++k)
            {
                const bool inScale = (a::scaleMasks[item.id] & (1u << k)) != 0;
                const bool sounding = inScale && chosen && last >= 0 && (last - root + 12) % 12 == k;
                b.dl.fill({r.x + 11 + 10 * px(k), r.y + 64, 7, 13}, sounding ? p.text1 : inScale ? ink : p.bg, 1);
            }
            hits_.push_back({r, SetScale, item.id});
        }
    }

    void drawAxis(const Paint& b, const View& v) const
    {
        const auto& p = b.p;
        const auto colour = p.classic ? theme::trackColour(p, v.track) : p.accent;
        const auto arp = liveArp(v);
        const int axis = arp[a::Axis], pos = position(v);
        b.panel({224, 568, 818, 64});
        constexpr int fields[] = {a::Gate, a::Rate, a::Pitch};
        constexpr SV ends[][2] = {{"10%", "95%"}, {"1/4", "1/32"}, {"-7", "+7"}};
        b.label({224, 568, 122, 64}, axes[axis], Style::Title, p.text1);
        b.label({344, 568, 120, 64}, value(arp, fields[axis]), Style::Value, colour);
        b.label({464, 568, 76, 64}, ends[axis][0], Style::Body, p.text2);
        b.meter({548, 568, 292, 64}, pos < 0 ? -1.f : px(pos) / 127);
        b.label({848, 568, 76, 64}, ends[axis][1], Style::Body, p.text2);
        b.label({924, 568, 118, 64},
                mode_ != actual() ? "PREVIEW"
                : v.hold          ? "HOLD"
                : pos < 0         ? "READY"
                                  : "LIVE",
                Style::Label, p.text1);
        const bool open = page_ == Scales;
        b.button({1052, 568, 212, 64}, open ? "‹  PIANO ROLL" : "SCALES  ›", Tab, open ? Play : Scales, open);
    }
    void drawOther(const Paint& b, const View& v) const
    {
        const auto& p = b.p;
        b.label({224, 152, 540, 76}, modes[mode_], Style::Title, p.text1, Align::Left);
        if (mode_ == 1)
        {
            b.button({772, 152, 492, 76}, "PRIORITY   " + setting(priority), Pref, 3);
            b.button({224, 242, 496, 76}, "REPEAT ZONES    " + setting(zones), Pref, 2);
            const auto z = law::repeatZonesOf(static_cast<int>(host_->values().get(zones, 0)));
            const int n = law::repeatZone(127, z) + 1;
            const float width = 1048 / px(n);
            for (int i = 0; i < n; ++i)
            {
                const RectF r{224 + px(i) * width, 340, width - 8, 184};
                b.panel(r, v.effective >= 0 && law::repeatZone(v.effective, z) == i);
                b.label(r, law::repeatName(i, z), Style::Value, p.text1);
            }
        }
        else
        {
            b.button({772, 152, 492, 76}, "ACTS ON    " + setting(acts), Pref, 0);
            if (mode_ == 4)
            {
                b.button({224, 242, 202, 76}, "VELOCITY", Pref, 4, ! v.scrubDirect);
                b.button({434, 242, 202, 76}, "DIRECT", Pref, 5, v.scrubDirect);
                b.label({650, 242, 614, 76},
                        v.scrubDirect ? "Strip position sets the playhead" : "Faster movements scrub faster",
                        Style::Body, p.text2, Align::Right);
                const auto sample = sampleOf(*host_, v.track);
                const RectF r{224, 332, 1040, 216};
                if (sample.empty())
                {
                    b.panel(r);
                    b.label(r, "Select a loaded sample track and start a pad.", Style::BodyStrong, p.text1);
                }
                else
                {
                    WaveformModel wave;
                    wave.overview = sample.overview;
                    wave.frames = wave.end = sample.frames;
                    wave.play = v.play < 0 ? -1
                                           : static_cast<std::int64_t>(static_cast<double>(v.play) *
                                                                       static_cast<double>(sample.frames));
                    wave.colour = p.accent;
                    WaveformEditor::drawOverview(b.dl, b.ctx, r, wave);
                    if (v.play >= 0)
                        b.dl.fill({r.x + 24 + v.play * (r.w - 48), r.y, 3, r.h}, p.text1);
                }
            }
            else
            {
                b.button({224, 242, 496, 76}, "PITCH RANGE", Range);
                b.panel({224, 332, 1040, 216});
                for (int i = 0; i <= 32; ++i)
                    b.dl.fill({264 + px(i) * 30, 380, 2, i % 4 ? 30.f : 60.f}, p.text2);
                b.label({240, 446, 288, 70}, setting("ribbon.pitchBottom"), Style::Value, p.text1, Align::Left);
                b.label({642, 446, 204, 70}, "0", Style::Value, p.text1);
                b.label({964, 446, 288, 70}, setting("ribbon.pitchTop"), Style::Value, p.text1, Align::Right);
            }
        }
        b.panel({224, 560, 1040, 72});
        b.label({224, 560, 220, 72}, mode_ == 4 ? "PLAYHEAD" : "POSITION", Style::Label, p.text1);
        const float t = mode_ == 4 ? v.play : px(v.effective) / 127;
        b.label({444, 560, 140, 72},
                t < 0 ? (mode_ == 4 ? "START PAD" : "–") : to_string(static_cast<int>(std::lround(t * 100))) + "%",
                Style::Value, p.text1);
        b.meter({600, 560, 434, 72}, t);
        b.label({1048, 560, 216, 72}, v.hold ? "HOLD" : mode_ == 4 ? "SHIFT + MODE" : "", Style::Body, p.text2);
    }
};
} // namespace
std::unique_ptr<Widget> performance(const BodyArgs& args, int set)
{
    return std::make_unique<Performance>(args, set);
}
} // namespace gui::screens::touchstrip
