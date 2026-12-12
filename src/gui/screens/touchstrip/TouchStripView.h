// What TOUCH STRIP SETTING (USER1 / USER2) shows of the project's ribbon settings and the strip (v1 read the project's
// RibbonSettings and ui::m4::stripLive() directly): the view "utility.touchStrip", kept current by the app. The eight
// places of each set name their target parameter by its catalogue key; their BOTTOM / TOP VALUE (0–1 of the target's
// range) are the ParamSource values ribbon.userBottom / ribbon.userTop at scope set × 8 + place. Null = every place
// empty, the strip not touched.
#pragma once
#include "params/Display.h"
#include "params/TouchArpMarks.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens::touchstrip
{
inline constexpr std::string_view kTouchStripView = "utility.touchStrip";
// HOME reads only the active bank, without resolving picker choices on every redraw.
inline constexpr std::string_view kArmedArpView = "utility.armedTouchArp";
inline constexpr int kAftertouchMappingBank = 2; // follows USER1 and USER2
inline constexpr int kPlaces = 8; // the places of a USER set (RIB-004)

struct TouchStripView
{
    struct Place
    {
        std::string target; // the target's catalogue key ("" = empty place)
        std::string path;   // module and control for the selected track
        float bottom = 0, top = 1;
        int curve = 0, smoothMs = 0;
        bool disabled = false, available = true;
        std::string_view status{};
    };
    std::array<std::array<Place, kPlaces>, kAftertouchMappingBank + 1> user {};
    bool contact = false; // a finger on the strip (any mode)
    int position = 0;     // 0 (bottom) … 127 (top) while touched
    // SELECT PARAMETER's choices grouped by module. Only the labels depend on the selected track.
    // ribbon.assignItem's c is the index into it. selectedSet / selectedPlace = the last ribbon.selectPlace.
    struct Target
    {
        std::string_view key;
        std::string label;
        std::string_view group;
    };
    std::vector<Target> targets;
    struct Fx
    {
        std::string key, group, label;
        int code = 0;
    };
    std::vector<Fx> fx;
    std::vector<std::string> recent;
    std::array<params::display::touch::Arp, 2> arp{params::display::touch::defaults, params::display::touch::defaults};
    std::array<int, 2> arpRoot{};
    std::array<int, 16> chord{};
    params::display::TouchArpMarks marks{};
    std::array<int, base::kMidiNotesPerStep> trackChord{};
    int trackNotes = 0;
    std::array<float, kPlaces> live{};
    int track = 1, root = 0, mode = 0, notes = 0, step = -1, effective = -1;
    float play = -1;
    bool targeted = false;
    bool hold = false, noteTrack = false, armed = false, taken = false;
    int selectedSet = 0, selectedPlace = 0;
    bool scratchMode = false;
    bool scrubDirect = false;
};
} // namespace gui::screens::touchstrip
