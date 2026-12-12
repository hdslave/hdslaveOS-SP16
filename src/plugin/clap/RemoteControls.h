// The six encoders on a PLUGIN track (plan §10.2): the CLAP remote-controls extension's pages of 8 (encoders 1–6 =
// slots 1–6, SHIFT + encoders 1–2 = slots 7–8), or, for a plug-in without it, the host's own pages of six over its
// automatable, visible, writable parameters. Turning an encoder edits the parameter as one gesture that ends after
// a short pause. Main thread only.
//
// A plug-in hosted through org.sixteen.screen/1 (ScreenExt.h) may name the encoders' parameters itself: while its
// knobs() offers a bank, that bank is the one page (slots 1–6, its tab as the page name, pageId CLAP_INVALID_ID,
// usesScreenBank()); it is read again every idle() (and by turn() and syncScreenBank()), as PR #16 read it every UI
// frame and after each screen input. Without a bank, the pages above.
#pragma once

#include "plugin/clap/Instance.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/clap/ScreenExt.h"

#include "base/Limits.h"

#include <clap/ext/params.h>
#include <clap/ext/remote-controls.h>

#include <array>
#include <string>
#include <vector>

namespace plugin::clap
{
struct ControlPage
{
    std::string section, name;
    clap_id pageId = CLAP_INVALID_ID;
    std::array<clap_id, CLAP_REMOTE_CONTROLS_COUNT> params {}; // CLAP_INVALID_ID = an empty slot
    bool forPreset = false;
};

class RemoteControls
{
public:
    static constexpr int kSlots = CLAP_REMOTE_CONTROLS_COUNT;
    static constexpr std::uint32_t kGestureEndMs = 400; // an encoder pause this long ends its edit gesture
    static constexpr int kDetentsPerRange = 100;        // a continuous parameter's range in coarse detents
    static constexpr int kFineFactor = 10;              // fine turns (SHIFT on a slot that has no SHIFT page)

    explicit RemoteControls(Instance& instance);
    ~RemoteControls(); // ends open gestures

    // Reads the pages again (after a rescan); keeps the current page by its id where it still exists.
    void refresh();
    // The UI frame: the plug-in's changed / suggest_page notifications, gesture timeouts.
    void idle(std::uint32_t nowMs);

    // The pages come from the plug-in: its remote-controls pages, or its /1 screen's knob bank.
    bool usesPluginPages() const noexcept { return pluginPages_; }
    // The one page is the plug-in's org.sixteen.screen/1 knob bank (page()->name = its tab).
    bool usesScreenBank() const noexcept { return bank_; }
    // Reads the /1 bank now (idle() does it every frame; after a screen input it shows the change at once). True when
    // the pages changed.
    bool syncScreenBank();
    int pageCount() const noexcept { return static_cast<int>(pages_.size()); }
    int pageIndex() const noexcept { return page_; }
    const ControlPage* page() const noexcept;
    bool selectPage(int index);
    bool stepPage(int delta) { return selectPage(page_ + delta); }

    // The slot an encoder (0 .. base::kKnobs-1) controls, -1 for none; the parameter there (null = none).
    static int slotFor(int knob, bool shift) noexcept;
    const ParamInfo* paramFor(int knob, bool shift) const noexcept;
    // Turns encoder `knob` by `detents` (one step of a stepped parameter, 1/kDetentsPerRange of a continuous one,
    // 1/kFineFactor of that when fine). False when the encoder has no parameter or the edit was refused.
    bool turn(int knob, bool shift, int detents, std::uint32_t nowMs, bool fine = false);
    void endGestures();
    // The device XY surface edits both axes as one contact, independent of the encoder page.
    void movePad(const std::array<clap_id, 2>& ids, const std::array<double, 2>& values);
    void releasePad();
    bool hasPendingPad() const noexcept { return pad_.pending; }
    base::Result<std::vector<std::byte>> saveSettledState();

private:
    struct Gesture;
    bool endGesture(Gesture& gesture);
    bool flushPad();
    void writePadValue(clap_id& open, clap_id id, double value, bool release);
    struct Pad
    {
        std::array<clap_id, 2> ids{CLAP_INVALID_ID, CLAP_INVALID_ID}, open{CLAP_INVALID_ID, CLAP_INVALID_ID};
        std::array<double, 2> values{};
        // Only used if the axes change before the previous contact reached the audio queue.
        std::vector<ParamValue> displaced;
        bool pending = false, released = true;
    } pad_;
    void buildFallback();
    void followSuggestion();
    bool readBank(ControlPage& out) const; // the /1 bank the plug-in offers now (false: none)
    clap_id idFor(int knob, bool shift) const noexcept;

    Instance& inst_;
    const sixteen_plugin_screen_v1_t* v1_ = nullptr;
    std::vector<ControlPage> pages_;
    int page_ = 0;
    bool pluginPages_ = false, bank_ = false;
    std::uint32_t lastSuggestion_ = 0;
    struct Gesture
    {
        clap_id id = CLAP_INVALID_ID;
        std::uint32_t lastMs = 0;
        bool closing = false;
    };
    std::array<Gesture, base::kKnobs> gestures_ {};
};
} // namespace plugin::clap
