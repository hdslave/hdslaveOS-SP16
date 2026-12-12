// The UTILITY settings the engine follows besides MIDI (app/MidiHost has those): the touch strip's USER sets (the
// project's RibbonSettings: each place's target and BOTTOM / TOP VALUE, TOUCH STRIP SETTING), STRIP ACTS ON
// (ribbon.applyTo), the two REPEAT settings, METRONOME VOLUME, RESTART FX LFOS ON PLAY and
// the aftertouch's time stages (AT ATTACK pads.atAttack; the project's AT RELEASE and each place's).
// Like MidiHost: every frame the wanted state is derived from the settings and the project and only the differences
// are posted to the engine bridge (so undo and a project open take the same path). Message thread.
#pragma once

#include "model/Project.h"
#include "params/MidiFxTarget.h"

#include <array>
#include <cstdint>
#include <optional>

namespace edit
{
class CommandBus;
}
namespace engine::bridge
{
class EngineBridge;
}

namespace app
{
class SettingsValues;

class UtilitySync
{
public:
    UtilitySync(engine::bridge::EngineBridge& bridge, const SettingsValues& settings, const edit::CommandBus* bus)
        : bridge_(bridge), settings_(settings), bus_(bus)
    {
    }
    void frame();

    struct Place
    {
        int target = -1; // ParamId, −1 = empty
        float bottom = 0.0f, top = 1.0f;
        params::midifx::Target fx{};
        int curve = 0, smoothMs = 0;
        friend bool operator== (const Place&, const Place&) = default;
    };
    struct Config
    {
        std::array<std::array<Place, model::kRibbonItems>, model::kRibbonUserSets + 1> user {};
        std::array<model::touch::Arp, 2> arp{model::touch::defaults, model::touch::defaults};
        std::array<int, model::kRibbonUserSets> arpRoot{};
        int applyTo = 1, metronomeVolume = 100;
        int repeatZones = 0, repeatPriority = 0;
        bool restartLfos = true, scratchDirect = false;
        // AT ATTACK (machine) and AT RELEASE (the project's, each AFTERTOUCH SETTING place's) in ms: −1 = AUTO / the
        // project's (model/AftertouchLaw.h).
        int atAttackMs = 0, atReleaseMs = -1;
        std::array<int, model::kRibbonItems> atPlaceReleaseMs {-1, -1, -1, -1, -1, -1, -1, -1};
        friend bool operator== (const Config&, const Config&) = default;
    };
    Config wanted() const;
    std::uint64_t posts() const noexcept { return posts_; }

private:
    engine::bridge::EngineBridge& bridge_;
    const SettingsValues& settings_;
    const edit::CommandBus* bus_;
    std::optional<Config> applied_;
    std::uint64_t posts_ = 0;
};
} // namespace app
