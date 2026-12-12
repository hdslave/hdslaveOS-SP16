#pragma once
#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/mfx/Core.h"
#include "model/TouchArp.h"
#include "params/TouchArpMarks.h"

namespace engine::notes
{
// One monophonic stream. Physical note IDs distinguish repeated keys and their releases.
class TouchArp
{
public:
    void arm(int scene, int track, bool keys, bool plugin) noexcept;
    bool capture(const NoteEvent& e) noexcept;
    void render(const mfx::Ctx&, const model::touch::Arp&, int position, std::uint32_t gesture,
                const std::array<int, base::kMidiNotesPerStep>& notes, int velocity, int root, bool hold,
                int rootChoice = 0) noexcept;
    void interrupt() noexcept
    {
        reset_ = reset_ || active_;
        track_ = -1;
        active_ = false;
        count_ = n_ = 0;
        capture_ = false;
    }
    bool active() const noexcept { return active_; }
    bool enabled() const noexcept { return track_ >= 0; }
    int track() const noexcept { return track_; }
    // Keep the phrase phase across display pages, including chords that do not divide 16.
    int playhead() const noexcept { return active_ && step_ ? static_cast<int>((step_ - 1) & 0x7fffffffu) : -1; }
    int size() const noexcept { return count_; }
    const auto& chord() const noexcept { return chord_; }
    const mfx::Ev& hit() const noexcept { return hit_; }
    const auto& marks() const noexcept { return marks_; }
    bool fired() const noexcept { return fired_; }
    bool cut() const noexcept { return cut_; }
    bool plugin() const noexcept { return plugin_; }
    bool matches(int scene, int track, bool plugin) const noexcept
    {
        return track == track_ && scene == scene_ && plugin == plugin_;
    }

private:
    struct Key
    {
        int id = 0, offset = 0, absolute = -1;
    };
    std::array<Key, 16> keys_{};
    std::array<int, 16> chord_{};
    int track_ = -1, scene_ = -1, n_ = 0, count_ = 0;
    bool capture_ = false, plugin_ = false, active_ = false, fired_ = false, cut_ = false, reset_ = false;
    std::uint32_t step_ = 0, gesture_ = 0;
    double next_ = 0;
    mfx::Rng random_;
    mfx::Ev hit_{};
    params::display::TouchArpMarks marks_{};
    double lastPeriod_ = 0;
    int elapsed_ = 0;
};
} // namespace engine::notes
