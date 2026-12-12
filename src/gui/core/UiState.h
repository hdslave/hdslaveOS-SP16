// The shell's view state: what the frame shows and every screen reads (selected track UI-205/UID-502, transport
// indicators, context-bar readouts, SHIFT and step-hold state UID-161/166, master meter, the track summaries HOME
// draws). The shell owns it, fills it from the engine feeds once per frame, and hands a pointer to every body widget
// (WidgetArgs::state). Strings are fixed buffers or views of storage that outlives the frame: reading it never
// allocates.
#pragma once

#include "base/BarSelection.h"
#include "base/Compiler.h"
#include "base/FxSlot.h"
#include "base/StepMask.h"
#include "gui/theme/Skin.h"

#include <array>
#include <bit>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace gui
{
struct TrackSummary
{
    std::string_view name{};                     // the track's own name, else the sample / source name; empty = none
    std::string_view ownName{};                  // the track's own name (TRACK NAME, freesp16); empty = none
    std::string_view sampleName{};               // the sample / source name (shown after an own name)
    std::string_view pluginName{};               // the assigned instrument's name on HOME
    std::string_view typeBadge = "SMPL";         // SMPL / THRU / MIDI / SYNTH / PLUG
    std::string_view stretchBadge = "OFF";       // OFF / RSMPL / M.TMP / GRAIN / WAVE / 2BAND
    std::string_view loopGlyph = "\xE2\x86\x92"; // → one shot (home.md "Tile status glyphs")
    bool hasContent = false;
    bool muted = false, soloed = false, missing = false;
    bool unsavedTake = false; // plays a recorded take not saved yet: the tile's UNSAVED TAKE badge (sampling.md W3)
    double lastHitMs = -1e9; // trigger flash start (pad hit or meter feed)
    // SET SCALE's selected key (the manual's 1.6: the key last selected by pressing a pad, drawn white): the pitch that
    // pad played, as semitones over the track's PITCH (SAMPLE) or the MIDI note (MIDI / AS-1); kNoKey = none yet.
    static constexpr int kNoKey = -10000;
    int scaleKey = kNoKey;
    float levelDb = -120.0f; // mini level
    float loading = -1.0f;   // 0–1 while the pool loads the track's sample (UI-410), < 0 = not loading
    // MOTION RECORD's M badge (MotionMark): 1 a recorded lane plays in the current pattern, 2 all its lanes there are
    // OFF, 3 a move records one now, 4 a control took one over (REC off); 0 none.
    std::uint8_t motion = 0;
};

// A short fixed text (BPM "120.0", position "001:01:01"): set with printf-style formatting, read as a view.
template <std::size_t N> struct FixedText
{
    char text[N]{};
    int length = 0;
    FixedText() = default;
    FixedText(std::string_view s) { set(s); } // NOLINT: implicit from literals in fixtures
    void set(std::string_view s) noexcept
    {
        length = static_cast<int>(s.size() < N - 1 ? s.size() : N - 1);
        for (int i = 0; i < length; ++i)
            text[i] = s[static_cast<std::size_t>(i)];
        text[length] = 0;
    }
    APP_PRINTF_FORMAT(2, 3) void format(const char* fmt, ...) noexcept
    {
        std::va_list args;
        va_start(args, fmt);
        const int n = std::vsnprintf(text, N, fmt, args);
        va_end(args);
        length = n < 0 ? 0 : (n < static_cast<int>(N) ? n : static_cast<int>(N) - 1);
    }
    std::string_view view() const noexcept { return {text, static_cast<std::size_t>(length)}; }
};

struct UiState
{
    struct StepKeyHold
    {
        int step = 0; // pattern step (1–128), or zero when released
        bool edited = false;
    };

    int selectedTrack = 1; // 1–16, persists across screens (UID-502)
    base::FxSlot rackSlot = base::FxSlot::Fx1; // stable address of the device open in the chain editor
    int scene = 1, pattern = 1;
    bool playing = false, recArmed = false, dirty = false;
    bool shift = false; // SHIFT held: fine steps or the strip's SHIFT page (UID-161)
    int stepHeld = 0;   // 1–16 for the held step shown in the knob strip, 0 = none
    bool sequenceStepTouched = false; // from touch down, including before the long-press threshold
    base::BarSelection bars;
    int stepEntry = 0; // FULL, HALF, PARAM for physical step entry
    // BYPASS mode (UI-221): lit by the context bar's BYPASS; while on, a tap or push on a bypassable module toggles
    // its bypass instead of focusing or opening it. Ends with a second BYPASS tap or when the screen changes.
    bool bypassMode = false;
    FixedText<12> bpm{"120.0"}, quantize{"1/16"}, position{"001:01:01"};
    std::string_view syncBadge{}; // empty = INTERNAL (hidden); "MIDI" / "LINK"
    bool syncLost = false;
    // UTILITY › CPU TEMP ON: the CPU / SoC temperature for the status row ("47°C", "N/A" while the sensor fails);
    // empty = hidden. Set by the composition root (app/TemperatureReadout).
    FixedText<12> cpuTemp{};
    double midiInAtMs = -1e9, midiOutAtMs = -1e9;
    float masterDb[2] = {-120.0f, -120.0f}, masterPeakDb[2] = {-120.0f, -120.0f};
    double masterPeakAtMs[2] = {0, 0};
    float masterGain = 1.0f;
    std::array<TrackSummary, base::kTracks> tracks{};
    theme::Skin skin = theme::Skin::Dark; // UID-051 (THEME preference): the shell applies the saved one when it starts
    std::uint32_t popupSerial = 0; // incremented whenever a modal popup opens (cancels active body drags behind it)
    bool reduceMotion = false; // UID-066
    // The SCENE | PATTERN context item is greyed (UI-206): set by the body each frame while switching is
    // blocked (SAMPLING/EDIT open, SMP-008; the song plays, ARR-007); the shell clears it on every screen entry.
    bool sceneLocked = false;
    // The sampler records / waits (SAMPLING/EDIT, LIVE SAMPLING: UID-777) — the status-row REC shows it too;
    // set by the body each frame (blinking in standby), cleared on every screen entry.
    bool samplerRec = false;
    // The pads' MUTE key, for the status row's MUTE / SOLO badge: Mute = MUTE pad mode (pads toggle mutes), Solo = the
    // MUTE key held (pads toggle solos); Latch = the mute latch's MUTE + TRACK gesture is open, Armed = tracks are
    // armed to change at the pattern end (freesp16). Set by the composition root every frame from the pad controller.
    bool stripScratch = false;
    enum class PadMuteView : std::uint8_t { None, Mute, Solo, Latch, Armed } padMuteView = PadMuteView::None;
    // Which THRU / sampling SOURCE the running devices deliver: the view "audio.inputs" (gui/popups/InputSourcesView.h);
    // a THRU track's `missing` is set by the app from it.

    int heldPatternStep() const noexcept { return focusedStep_; }
    base::StepMask heldPatternSteps() const noexcept
    {
        base::StepMask steps;
        if (touchStep_ > 0)
            steps[touchStep_ - 1] = true;
        for (const auto& hold : stepKeys_)
            if (hold.step > 0)
                steps[hold.step - 1] = true;
        return steps;
    }
    const StepKeyHold& stepKeyHold(int key) const noexcept { return stepKeys_[static_cast<std::size_t>(key - 1)]; }
    void setStepKeyHeld(int key, bool held) noexcept
    {
        auto& hold = stepKeys_[static_cast<std::size_t>(key - 1)];
        if (held)
        {
            if (hold.step == 0)
            {
                hold.step = bars.shown() * base::kStepsPerBar + key;
                focusStep(hold.step);
            }
            return;
        }
        const int released = hold.step;
        hold = {};
        if (released == focusedStep_)
            focusStep(lastHeldStep());
    }
    void markStepKeysEdited() noexcept
    {
        for (auto& hold : stepKeys_)
            if (hold.step > 0)
                hold.edited = true;
    }
    void setTouchStepHeld(int step) noexcept
    {
        const int released = touchStep_;
        touchStep_ = step;
        if (step > 0)
            focusStep(step);
        else if (released == focusedStep_)
            focusStep(lastHeldStep());
    }
    const TrackSummary& selected() const noexcept { return tracks[static_cast<std::size_t>((selectedTrack - 1) & (base::kTracks - 1))]; }
    // engine::ParamChange scope of a track parameter of the selected track in the current scene.
    std::uint16_t trackScope(int track1Based = 0) const noexcept
    {
        const int t = track1Based > 0 ? track1Based : selectedTrack;
        return static_cast<std::uint16_t>(((scene - 1) & (base::kScenes - 1)) << 4 | ((t - 1) & (base::kTracks - 1)));
    }
    // A picker can pin its target even if playback advances while it is open.
    std::uint16_t patternTrackScope() const noexcept
    {
        const int pat = ((pattern - 1) & (base::kPatterns - 1)) + 1;
        return static_cast<std::uint16_t>(pat << 8 | trackScope());
    }

private:
    int lastHeldStep() const noexcept
    {
        int last = touchStep_;
        for (const auto& hold : stepKeys_)
            if (hold.step > last)
                last = hold.step;
        return last;
    }
    void focusStep(int step) noexcept
    {
        focusedStep_ = step;
        stepHeld = step > 0 ? (step - 1) % base::kPads + 1 : 0;
    }

    std::array<StepKeyHold, base::kPads> stepKeys_{};
    int focusedStep_ = 0;
    int touchStep_ = 0;
};
} // namespace gui
