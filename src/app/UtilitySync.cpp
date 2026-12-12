#include "app/UtilitySync.h"

#include "app/SettingsValues.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/Ribbon.h"
#include "model/AftertouchLaw.h"
#include "model/RibbonLaw.h"
#include "params/Params.h"

#include <cmath>

namespace app
{
using engine::bridge::ControlId;

UtilitySync::Config UtilitySync::wanted() const
{
    Config c;
    if (bus_ != nullptr)
    {
        const auto& r = bus_->project().ribbon;
        c.arp = r.arp;
        c.arpRoot = r.arpRoot;
        for (int s = 0; s <= model::kAftertouchMappings; ++s)
            for (int k = 0; k < model::kRibbonItems; ++k)
            {
                const auto& item = r.mappings(s)[static_cast<std::size_t>(k)];
                auto& p = c.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
                if (s != model::kAftertouchMappings)
                {
                    if (item.disabled)
                        continue;
                    p.fx = params::midifx::target(item.target);
                    p.curve = item.curve;
                    p.smoothMs = item.smoothMs;
                }
                const auto* spec = item.target.empty() ? nullptr : params::find(item.target);
                p.target = spec != nullptr && (s == model::kAftertouchMappings ? params::isAftertouchTarget(*spec)
                                                                              : spec->has(params::kStripTarget))
                               ? static_cast<int>(spec->id) : -1;
                p.bottom = static_cast<float>(item.bottom);
                p.top = static_cast<float>(item.top);
            }
        c.atReleaseMs = model::aftertouch::releaseMs(r.aftertouchRelease);
        for (std::size_t k = 0; k < c.atPlaceReleaseMs.size(); ++k)
            c.atPlaceReleaseMs[k] = model::aftertouch::releaseMs(r.aftertouch[k].release);
    }
    c.atAttackMs = model::aftertouch::attackMs(static_cast<int>(std::lround(settings_.get("pads.atAttack", 0))));
    c.applyTo = static_cast<int>(std::lround(settings_.get("ribbon.applyTo", model::ribbon::kDefaultApplyTo)));
    c.repeatZones = static_cast<int>(std::lround(settings_.get("ribbon.repeatZones", 0)));
    c.repeatPriority = static_cast<int>(std::lround(settings_.get("ribbon.repeatPriority", 0)));
    c.scratchDirect = settings_.get("ribbon.scratchLaw", 0) >= 0.5f;
    c.metronomeVolume = static_cast<int>(std::lround(settings_.get("transport.metronomeVolume", 0)));
    c.restartLfos = settings_.get("fx.restartLfoOnPlay", 0) >= 0.5f;
    return c;
}

void UtilitySync::frame()
{
    const auto c = wanted();
    if (applied_ && *applied_ == c)
        return;
    const bool all = ! applied_;
    const Config old = applied_.value_or(Config {});
    bool ok = true;
    const auto post = [&](ControlId id, float value, bool flag = false, int a = 0, int b = 0) {
        ok = bridge_.control(id, value, flag, a, b) && ok;
        ++posts_;
    };
    // One install per bank. A gesture can never start on half of a preset or an old range.
    for (std::size_t i = 0; i < c.arp.size(); ++i)
    {
        if (! all && c.arp[i] == old.arp[i] && c.arpRoot[i] == old.arpRoot[i] && c.user[i] == old.user[i])
            continue;
        auto bank = std::make_unique<engine::mod::RibbonBank>();
        bank->arp = c.arp[i];
        bank->arpRoot = c.arpRoot[i];
        for (std::size_t k = 0; k < bank->items.size(); ++k)
        {
            const auto& p = c.user[i][k];
            auto& item = bank->items[k];
            if (p.target >= 0)
                item.target = static_cast<params::ParamId>(p.target);
            item.bottom01 = p.bottom;
            item.top01 = p.top;
            item.fx = p.fx;
            item.curve = p.curve;
            item.smoothMs = p.smoothMs;
        }
        ok = bridge_.install(engine::bridge::InstallKind::RibbonBank, static_cast<int>(i), 0, std::move(bank)) && ok;
        ++posts_;
    }
    {
        constexpr int s = model::kAftertouchMappings;
        for (int k = 0; k < model::kRibbonItems; ++k)
        {
            const auto& p = c.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
            const auto& o = old.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
            if (all || p.target != o.target)
                post(ControlId::RibbonItemTarget, static_cast<float>(p.target), false, s, k);
            if (all || p.bottom != o.bottom)
                post(ControlId::RibbonItemRange, p.bottom, false, s, k);
            if (all || p.top != o.top)
                post(ControlId::RibbonItemRange, p.top, true, s, k);
        }
    }
    if (all || c.applyTo != old.applyTo)
        post(ControlId::RibbonApplyTo, static_cast<float>(c.applyTo));
    if (all || c.repeatZones != old.repeatZones)
        post(ControlId::RibbonRepeatZones, static_cast<float>(c.repeatZones));
    if (all || c.repeatPriority != old.repeatPriority)
        post(ControlId::RibbonRepeatPriority, static_cast<float>(c.repeatPriority));
    if (all || c.scratchDirect != old.scratchDirect)
        post(ControlId::RibbonScratchLaw, 0, c.scratchDirect);
    if (all || c.metronomeVolume != old.metronomeVolume)
        post(ControlId::MetronomeVolume, static_cast<float>(c.metronomeVolume));
    if (all || c.restartLfos != old.restartLfos)
        post(ControlId::FxRestartLfos, 0, c.restartLfos);
    if (all || c.atAttackMs != old.atAttackMs)
        post(ControlId::AftertouchAttack, static_cast<float>(c.atAttackMs));
    if (all || c.atReleaseMs != old.atReleaseMs)
        post(ControlId::AftertouchRelease, static_cast<float>(c.atReleaseMs));
    for (std::size_t k = 0; k < c.atPlaceReleaseMs.size(); ++k)
        if (all || c.atPlaceReleaseMs[k] != old.atPlaceReleaseMs[k])
            post(ControlId::AftertouchPlaceRelease, static_cast<float>(c.atPlaceReleaseMs[k]), false, 0,
                 static_cast<int>(k));
    if (ok)
        applied_ = c;
    else
        applied_.reset(); // the bridge was full: everything again next frame
}
} // namespace app
