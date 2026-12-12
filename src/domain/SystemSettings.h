// The project-stored UTILITY settings (plan §12.2; v1 ProjectSettings and RibbonData): the MIDI IN / OUT switches and
// channel maps (Appendix A.1, model::MidiSettings) and the touch strip's user sets (TOUCH STRIP SETTING,
// model::RibbonSettings). Every edit goes through the CommandBus as one undo step; consecutive edits of the same value
// coalesce (an encoder turned through a range is one step). The GUI reaches them by the UTILITY keys of
// gui/screens/utility/SettingsColumns.h (projectSetting / setProjectSetting); the rest of the UTILITY keys are machine
// preferences (app::SettingsValues).
#pragma once
#include "model/TouchArp.h"

#include <optional>
#include <string>
#include <string_view>

namespace edit
{
class CommandBus;
}

namespace model
{
struct Project;
}

namespace domain::system
{
// ---- MIDI settings ----
enum class MidiField : unsigned char
{
    Clock,
    StartStop,
    NoteCc,
    SongPosition,
    Channel, // per track: IN 0 = OFF / 1–16, OUT 1–16 (A p.48: no OFF)
    ProgramPerPattern, // OUT only
};

struct MidiTarget
{
    bool output = false;
    MidiField field = MidiField::Clock;
    int track = 0; // Channel only
};

int midiValue(const model::Project& p, const MidiTarget& t) noexcept;
// Clamps, does nothing when the value is already set; true when an edit was made.
bool setMidiValue(edit::CommandBus& bus, const MidiTarget& t, int value);
// CHANNEL MAPPING RESET: track n receives (sends) on channel n — one undo step.
bool resetMidiChannels(edit::CommandBus& bus, bool output);

// ---- touch strip user sets (USER1 / USER2 × 8 places) ----
// The places in use are the front of the set (an empty target ends the list).
int ribbonItems(const model::Project& p, int set) noexcept;
double ribbonRange(const model::Project& p, int set, int place, bool top) noexcept;
// BOTTOM / TOP VALUE 0–1 of a place in use; true when changed.
bool setRibbonRange(edit::CommandBus& bus, int set, int place, bool top, double value);
// Puts `target` (a catalogue key) on `place`; a place past the list's end appends; a new target starts at the full
// range. An empty target deletes. True when changed.
bool setTouchArp(edit::CommandBus&, int set, model::touch::Arp, int field = -1);
bool setTouchRoot(edit::CommandBus&, int set, int choice);
bool setRibbonResponse(edit::CommandBus&, int set, int place, int column, int value);
bool assignRibbonItem(edit::CommandBus& bus, int set, int place, const std::string& target);
// Removes the item; the later ones move up. True when there was one.
bool deleteRibbonItem(edit::CommandBus& bus, int set, int place);
// TOUCH STRIP SETTING (PITCH RANGE): ±cents as one undo step.
bool setPitchRange(edit::CommandBus& bus, int bottomCents, int topCents);

// ---- AT RELEASE (model/AftertouchLaw.h choices): the project's (place −1, 0 = AUTO) or an AFTERTOUCH SETTING
// place's own (0 = the project's). The UTILITY keys ribbon.atRelease and ribbon.atPlaceRelease (scope 2 × 8 + place).
int aftertouchRelease(const model::Project& p, int place) noexcept;
bool setAftertouchRelease(edit::CommandBus& bus, int place, int choice);

// ---- the UTILITY keys stored in the project ----
bool isProjectSetting(std::string_view key) noexcept;
std::optional<float> projectSetting(const model::Project& p, std::string_view key, unsigned scope) noexcept;
// False when `key` is not a project setting.
bool setProjectSetting(edit::CommandBus& bus, std::string_view key, unsigned scope, float value);
} // namespace domain::system
