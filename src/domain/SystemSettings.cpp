#include "domain/SystemSettings.h"

#include "domain/ModelSlots.h"

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/AftertouchLaw.h"
#include "model/Project.h"
#include "params/MidiFxTarget.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace domain::system
{
namespace
{
using edit::Command;
using edit::CommandKind;
using edit::Structure;

model::MidiPortSettings& portOf(model::Project& p, bool output) noexcept
{
    return output ? p.midi.output : p.midi.input;
}
const model::MidiPortSettings& portOf(const model::Project& p, bool output) noexcept
{
    return output ? p.midi.output : p.midi.input;
}

int trackOf(int track) noexcept
{
    return std::clamp(track, 0, base::kTracks - 1);
}

int clampMidi(const MidiTarget& t, int v) noexcept
{
    if (t.field != MidiField::Channel)
        return v != 0 ? 1 : 0;
    return std::clamp(v, t.output ? 1 : 0, base::kMidiChannels);
}

void writeMidi(model::Project& p, const MidiTarget& t, int v) noexcept
{
    auto& port = portOf(p, t.output);
    switch (t.field)
    {
    case MidiField::Clock: port.clock = v != 0; break;
    case MidiField::StartStop: port.startStop = v != 0; break;
    case MidiField::NoteCc: port.noteCc = v != 0; break;
    case MidiField::SongPosition: port.songPosition = v != 0; break;
    case MidiField::Channel: port.channels[static_cast<std::size_t>(trackOf(t.track))] = v; break;
    case MidiField::ProgramPerPattern: port.programPerPattern = v != 0; break;
    }
}

edit::StructuralChange midiChange() noexcept
{
    return {Structure::MidiSettings, base::Scope::project(), {}};
}
edit::StructuralChange ribbonChange() noexcept
{
    return {Structure::Ribbon, base::Scope::project(), {}};
}

// The domain commands' undo labels. Merging is dispatched on the kind (edit/Command.h), and every command here is of
// kind Other: a command is recognised by the address of its label (these literals, owned by this file).
constexpr std::string_view kMidiChannelLabel = "MIDI CHANNEL", kMidiSettingLabel = "MIDI SETTING";
constexpr std::string_view kTopLabel = "TOP VALUE", kBottomLabel = "BOTTOM VALUE";
constexpr std::string_view kReleaseLabel = "AT RELEASE";
bool labelled(const Command& c, std::string_view a, std::string_view b) noexcept
{
    return c.kind() == CommandKind::Other && (c.label().data() == a.data() || c.label().data() == b.data());
}

// One MIDI switch or channel of the project (coalescing on the same target).
class SetMidi final : public Command
{
public:
    SetMidi(MidiTarget t, int value) noexcept : Command(CommandKind::Other), t_(t), value_(value) {}
    std::string_view label() const override
    {
        return t_.field == MidiField::Channel ? kMidiChannelLabel : kMidiSettingLabel;
    }
    void apply(model::Project& p) override { writeMidi(p, t_, value_); }
    std::unique_ptr<Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetMidi>(t_, midiValue(before, t_));
    }
    bool absorbs(const Command& newer) const override
    {
        if (! labelled(newer, kMidiChannelLabel, kMidiSettingLabel))
            return false;
        const auto* o = static_cast<const SetMidi*>(&newer);
        return o->t_.output == t_.output && o->t_.field == t_.field &&
               (t_.field != MidiField::Channel || o->t_.track == t_.track);
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(midiChange()); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    MidiTarget t_;
    int value_;
};

// A turn edits just one number. Group adjacent ticks on the same bank, row and control into one undo.
constexpr std::string_view kStripTurnLabel = "STRIP CONTROL";
constexpr int kRootField = -1;
class StripTurn final : public Command
{
public:
    StripTurn(int bank, int place, int field, int value) noexcept
        : Command(CommandKind::Other), bank_(bank), place_(place), field_(field), value_(value)
    {
    }
    std::string_view label() const override { return kStripTurnLabel; }
    void apply(model::Project& p) override { at(p) = value_; }
    std::unique_ptr<Command> inverse(const model::Project& p) const override
    {
        return std::make_unique<StripTurn>(bank_, place_, field_, at(p));
    }
    bool absorbs(const Command& next) const override
    {
        if (! labelled(next, kStripTurnLabel, kStripTurnLabel))
            return false;
        const auto& other = static_cast<const StripTurn&>(next);
        return bank_ == other.bank_ && place_ == other.place_ && field_ == other.field_;
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(ribbonChange()); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int bank_, place_, field_, value_;
    template <class Project> auto& fieldValue(Project& p) const
    {
        const auto i = static_cast<std::size_t>(bank_);
        if (place_ < 0 && field_ == kRootField)
            return p.ribbon.arpRoot[i];
        if (place_ < 0)
            return p.ribbon.arp[i][static_cast<std::size_t>(field_)];
        auto& r = p.ribbon.user[i][static_cast<std::size_t>(place_)];
        return field_ == 2 ? r.curve : r.smoothMs;
    }
    int& at(model::Project& p) const { return fieldValue(p); }
    int at(const model::Project& p) const { return fieldValue(p); }
};

// BOTTOM / TOP VALUE of a ribbon place (coalescing on the same place and end).
class SetRibbonRange final : public Command
{
public:
    SetRibbonRange(int set, int place, bool top, double value) noexcept
        : Command(CommandKind::Other), set_(set), place_(place), top_(top), value_(value)
    {
    }
    std::string_view label() const override { return top_ ? kTopLabel : kBottomLabel; }
    void apply(model::Project& p) override
    {
        auto& item = p.ribbon.mappings(set_)[static_cast<std::size_t>(place_)];
        (top_ ? item.top : item.bottom) = value_;
    }
    std::unique_ptr<Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetRibbonRange>(set_, place_, top_, ribbonRange(before, set_, place_, top_));
    }
    bool absorbs(const Command& newer) const override
    {
        if (! labelled(newer, kTopLabel, kBottomLabel))
            return false;
        const auto* o = static_cast<const SetRibbonRange*>(&newer);
        return o->set_ == set_ && o->place_ == place_ && o->top_ == top_;
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(ribbonChange()); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int set_, place_;
    bool top_;
    double value_;
};

// AT RELEASE of the project (place −1) or of an AFTERTOUCH SETTING place (coalescing on the same one).
class SetAftertouchRelease final : public Command
{
public:
    SetAftertouchRelease(int place, int value) noexcept : Command(CommandKind::Other), place_(place), value_(value) {}
    std::string_view label() const override { return kReleaseLabel; }
    void apply(model::Project& p) override
    {
        if (place_ < 0)
            p.ribbon.aftertouchRelease = value_;
        else
            p.ribbon.aftertouch[static_cast<std::size_t>(place_)].release = value_;
    }
    std::unique_ptr<Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetAftertouchRelease>(place_, aftertouchRelease(before, place_));
    }
    bool absorbs(const Command& newer) const override
    {
        return labelled(newer, kReleaseLabel, kReleaseLabel) &&
               static_cast<const SetAftertouchRelease*>(&newer)->place_ == place_;
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(ribbonChange()); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int place_, value_;
};

edit::ExchangeSlot<model::MidiSettings> midiSlot() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::MidiSettings& { return p.midi; },
            midiChange()};
}
bool validPlace(int set, int place) noexcept
{
    return set >= 0 && set <= model::kAftertouchMappings && place >= 0 && place < model::kRibbonItems;
}

struct KeyRow
{
    std::string_view key;
    bool output;
    MidiField field;
};
constexpr KeyRow kMidiKeys[] = {
    {"midi.in.clock", false, MidiField::Clock},          {"midi.in.startStop", false, MidiField::StartStop},
    {"midi.in.noteCc", false, MidiField::NoteCc},        {"midi.in.songPosition", false, MidiField::SongPosition},
    {"midi.in.channel", false, MidiField::Channel},      {"midi.out.clock", true, MidiField::Clock},
    {"midi.out.startStop", true, MidiField::StartStop},  {"midi.out.noteCc", true, MidiField::NoteCc},
    {"midi.out.songPosition", true, MidiField::SongPosition}, {"midi.out.channel", true, MidiField::Channel},
    {"midi.out.programScope", true, MidiField::ProgramPerPattern},
};
constexpr std::string_view kRibbonBottom = "ribbon.userBottom", kRibbonTop = "ribbon.userTop";
constexpr std::string_view kAtRelease = "ribbon.atRelease", kAtPlaceRelease = "ribbon.atPlaceRelease";

const KeyRow* midiKey(std::string_view key) noexcept
{
    for (const auto& r : kMidiKeys)
        if (r.key == key)
            return &r;
    return nullptr;
}
} // namespace

int midiValue(const model::Project& p, const MidiTarget& t) noexcept
{
    const auto& port = portOf(p, t.output);
    switch (t.field)
    {
    case MidiField::Clock: return port.clock ? 1 : 0;
    case MidiField::StartStop: return port.startStop ? 1 : 0;
    case MidiField::NoteCc: return port.noteCc ? 1 : 0;
    case MidiField::SongPosition: return port.songPosition ? 1 : 0;
    case MidiField::Channel: return port.channels[static_cast<std::size_t>(trackOf(t.track))];
    case MidiField::ProgramPerPattern: return port.programPerPattern ? 1 : 0;
    }
    return 0;
}

bool setMidiValue(edit::CommandBus& bus, const MidiTarget& t, int value)
{
    const int v = clampMidi(t, value);
    if (midiValue(bus.project(), t) == v)
        return false;
    bus.execute(std::make_unique<SetMidi>(t, v));
    return true;
}

bool resetMidiChannels(edit::CommandBus& bus, bool output)
{
    if (portOf(bus.project(), output).channels == model::kDefaultChannels)
        return false;
    auto next = std::make_unique<model::MidiSettings>(bus.project().midi);
    (output ? next->output : next->input).channels = model::kDefaultChannels;
    bus.execute(edit::makeExchange("CHANNEL MAPPING RESET", midiSlot(), std::move(next)));
    return true;
}

int ribbonItems(const model::Project& p, int set) noexcept
{
    if (set < 0 || set > model::kAftertouchMappings)
        return 0;
    const auto& items = p.ribbon.mappings(set);
    int n = 0;
    while (n < model::kRibbonItems && ! items[static_cast<std::size_t>(n)].target.empty())
        ++n;
    return n;
}

double ribbonRange(const model::Project& p, int set, int place, bool top) noexcept
{
    if (! validPlace(set, place))
        return top ? 1.0 : 0.0;
    const auto& item = p.ribbon.mappings(set)[static_cast<std::size_t>(place)];
    return top ? item.top : item.bottom;
}

bool setRibbonRange(edit::CommandBus& bus, int set, int place, bool top, double value)
{
    if (! validPlace(set, place) || ! std::isfinite(value) ||
        bus.project().ribbon.mappings(set)[static_cast<std::size_t>(place)].target.empty())
        return false;
    const double v = std::clamp(value, 0.0, 1.0);
    if (ribbonRange(bus.project(), set, place, top) == v)
        return false;
    bus.execute(std::make_unique<SetRibbonRange>(set, place, top, v));
    return true;
}

bool setTouchRoot(edit::CommandBus& bus, int set, int choice)
{
    if (set < 0 || set >= model::kRibbonUserSets || choice < 0 || choice > 12 ||
        bus.project().ribbon.arpRoot[static_cast<std::size_t>(set)] == choice)
        return false;
    bus.execute(std::make_unique<StripTurn>(set, -1, kRootField, choice));
    return true;
}

bool setTouchArp(edit::CommandBus& bus, int set, model::touch::Arp arp, int field)
{
    if (set < 0 || set >= model::kRibbonUserSets)
        return false;
    arp = model::touch::sanitize(arp);
    const auto i = static_cast<std::size_t>(set);
    if (bus.project().ribbon.arp[i] == arp)
        return false;
    if (field >= model::touch::Pitch && field < model::touch::Count)
    {
        bus.execute(std::make_unique<StripTurn>(set, -1, field, arp[static_cast<std::size_t>(field)]));
        return true;
    }
    auto next = std::make_unique<model::RibbonSettings>(bus.project().ribbon);
    next->arp[i] = arp;
    bus.execute(edit::makeExchange("TOUCH ARP", ribbonValue(), std::move(next)));
    return true;
}

bool setRibbonResponse(edit::CommandBus& bus, int set, int place, int column, int value)
{
    if (! validPlace(set, place) || set == model::kAftertouchMappings)
        return false;
    const auto& before = bus.project().ribbon.mappings(set)[static_cast<std::size_t>(place)];
    if (before.target.empty())
        return false;
    if (column == 2 || column == 3)
    {
        const int next = std::clamp(value, 0, column == 2 ? 3 : 150);
        if (next == (column == 2 ? before.curve : before.smoothMs))
            return false;
        bus.execute(std::make_unique<StripTurn>(set, place, column, next));
        return true;
    }
    auto next = std::make_unique<model::RibbonSettings>(bus.project().ribbon);
    auto& item = next->mappings(set)[static_cast<std::size_t>(place)];
    switch (column)
    {

    case 4:
        if ((item.bottom > item.top) == (value != 0) || item.bottom == item.top)
            return false;
        std::swap(item.bottom, item.top);
        break;
    case 5:
        if (item.disabled == (value == 0))
            return false;
        item.disabled = value == 0;
        break;
    default:
        return false;
    }
    bus.execute(edit::makeExchange("STRIP RESPONSE", ribbonValue(), std::move(next)));
    return true;
}

bool assignRibbonItem(edit::CommandBus& bus, int set, int place, const std::string& target)
{
    if (target.empty())
        return deleteRibbonItem(bus, set, place);
    if (! validPlace(set, place))
        return false;
    if (set == model::kAftertouchMappings)
    {
        const auto* spec = params::find(target);
        if (spec == nullptr || ! params::isAftertouchTarget(*spec))
            return false;
    }
    const int at = set == model::kAftertouchMappings ? place : std::min(place, ribbonItems(bus.project(), set));
    if (at >= model::kRibbonItems)
        return false;
    auto next = std::make_unique<model::RibbonSettings>(bus.project().ribbon);
    auto& item = next->mappings(set)[static_cast<std::size_t>(at)];
    if (item.target == target)
        return false;
    const int release = item.release; // an AFTERTOUCH SETTING place keeps its own RELEASE for its new target
    item = model::RibbonItem {};
    item.target = target;
    namespace fx = params::midifx;
    if (const auto x = fx::target(target))
    {
        if (x.type == fx::Type::Arp && x.knob == fx::arp::Rate)
            item.bottom = .5; // 1/8 to 1/32
        if (x.type == fx::Type::Arp && x.knob == fx::arp::Gate)
            item.top = 85. / 190.; // 10 to 95%
        if (x.type == fx::Type::Echo && x.knob == fx::echo::Feedback)
            item.top = .75;
    }
    if (set == model::kAftertouchMappings)
        item.release = release;
    bus.execute(edit::makeExchange("ASSIGN", ribbonValue(), std::move(next)));
    return true;
}

bool deleteRibbonItem(edit::CommandBus& bus, int set, int place)
{
    if (! validPlace(set, place) || bus.project().ribbon.mappings(set)[static_cast<std::size_t>(place)].target.empty())
        return false;
    auto next = std::make_unique<model::RibbonSettings>(bus.project().ribbon);
    auto& items = next->mappings(set);
    if (set == model::kAftertouchMappings)
        items[static_cast<std::size_t>(place)] = {};
    else
    {
        std::rotate(items.begin() + place, items.begin() + place + 1, items.end()); // the later ones move up
        items.back() = {};
    }
    bus.execute(edit::makeExchange("DELETE", ribbonValue(), std::move(next)));
    return true;
}

bool setPitchRange(edit::CommandBus& bus, int bottomCents, int topCents)
{
    const auto* top = params::find("ribbon.pitchTop");
    const auto* bottom = params::find("ribbon.pitchBottom");
    if (top == nullptr || bottom == nullptr)
        return false;
    const auto& r = bus.project().ribbon;
    if (r.pitchTopCents == topCents && r.pitchBottomCents == bottomCents)
        return false;
    bus.beginGroup("PITCH RANGE");
    bus.execute(std::make_unique<edit::SetParam>(top->id, base::Scope::project(), topCents, edit::Coalesce::No));
    bus.execute(std::make_unique<edit::SetParam>(bottom->id, base::Scope::project(), bottomCents, edit::Coalesce::No));
    bus.endGroup();
    return true;
}

int aftertouchRelease(const model::Project& p, int place) noexcept
{
    if (place < 0)
        return p.ribbon.aftertouchRelease;
    if (place >= model::kRibbonItems)
        return 0;
    return p.ribbon.aftertouch[static_cast<std::size_t>(place)].release;
}

bool setAftertouchRelease(edit::CommandBus& bus, int place, int choice)
{
    if (place >= model::kRibbonItems)
        return false;
    const int v = model::aftertouch::clampIndex(choice, model::aftertouch::kReleaseChoices);
    const int p = place < 0 ? -1 : place;
    if (aftertouchRelease(bus.project(), p) == v)
        return false;
    bus.execute(std::make_unique<SetAftertouchRelease>(p, v));
    return true;
}

bool isProjectSetting(std::string_view key) noexcept
{
    return midiKey(key) != nullptr || key == kRibbonBottom || key == kRibbonTop || key == kAtRelease ||
           key == kAtPlaceRelease;
}

std::optional<float> projectSetting(const model::Project& p, std::string_view key, unsigned scope) noexcept
{
    if (const auto* k = midiKey(key))
        return static_cast<float>(midiValue(p, {k->output, k->field, static_cast<int>(scope & (base::kTracks - 1))}));
    if (key == kRibbonBottom || key == kRibbonTop)
    {
        const int set = static_cast<int>(scope / model::kRibbonItems), place = static_cast<int>(scope % model::kRibbonItems);
        return static_cast<float>(ribbonRange(p, set, place, key == kRibbonTop));
    }
    if (key == kAtRelease)
        return static_cast<float>(aftertouchRelease(p, -1));
    if (key == kAtPlaceRelease)
        return static_cast<float>(aftertouchRelease(p, static_cast<int>(scope % model::kRibbonItems)));
    return std::nullopt;
}

bool setProjectSetting(edit::CommandBus& bus, std::string_view key, unsigned scope, float value)
{
    if (const auto* k = midiKey(key))
    {
        setMidiValue(bus, {k->output, k->field, static_cast<int>(scope & (base::kTracks - 1))},
                     static_cast<int>(std::lround(value)));
        return true;
    }
    if (key == kRibbonBottom || key == kRibbonTop)
    {
        const int set = static_cast<int>(scope / model::kRibbonItems), place = static_cast<int>(scope % model::kRibbonItems);
        setRibbonRange(bus, set, place, key == kRibbonTop, static_cast<double>(value));
        return true;
    }
    if (key == kAtRelease || key == kAtPlaceRelease)
    {
        setAftertouchRelease(bus, key == kAtRelease ? -1 : static_cast<int>(scope % model::kRibbonItems),
                             static_cast<int>(std::lround(value)));
        return true;
    }
    return false;
}
} // namespace domain::system
