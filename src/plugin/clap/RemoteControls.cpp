#include "plugin/clap/RemoteControls.h"

#include <algorithm>
#include <cmath>

namespace plugin::clap
{
namespace
{
template <std::size_t N>
std::string fixedString(const char (&s)[N])
{
    return std::string(s, static_cast<std::size_t>(std::find(s, s + N, '\0') - s));
}
} // namespace

RemoteControls::RemoteControls(Instance& instance) : inst_(instance)
{
    v1_ = screenV1(inst_);
    if (v1_ != nullptr && v1_->knobs == nullptr)
        v1_ = nullptr;
    lastSuggestion_ = inst_.pageSuggestionSerial();
    refresh();
}

RemoteControls::~RemoteControls()
{
    releasePad();
    endGestures();
}

bool RemoteControls::readBank(ControlPage& out) const
{
    if (v1_ == nullptr)
        return false;
    std::array<std::uint32_t, SIXTEEN_SCREEN_V1_KNOB_COUNT> ids;
    ids.fill(SIXTEEN_SCREEN_V1_INVALID_PARAM_ID);
    char tab[SIXTEEN_SCREEN_V1_TAB_NAME_SIZE] = {};
    if (! v1_->knobs(inst_.plugin(), ids.data(), tab))
        return false;
    out = ControlPage();
    out.name = fixedString(tab);
    if (out.name.empty())
        out.name = inst_.info().name; // PR #16 showed the plug-in's name for an empty tab
    out.params.fill(CLAP_INVALID_ID);
    for (std::size_t k = 0; k < ids.size(); ++k)
        out.params[k] = inst_.param(ids[k]) != nullptr ? ids[k] : CLAP_INVALID_ID;
    return true;
}

bool RemoteControls::syncScreenBank()
{
    if (v1_ == nullptr)
        return false;
    ControlPage b;
    const bool offered = readBank(b);
    if (! offered)
    {
        if (! bank_)
            return false;
        bank_ = false;
        refresh(); // the bank is gone: v2's pages
        return true;
    }
    if (bank_ && pages_.size() == 1 && pages_[0].name == b.name && pages_[0].params == b.params)
        return false;
    pages_.assign(1, std::move(b));
    page_ = 0;
    bank_ = pluginPages_ = true;
    return true;
}

void RemoteControls::refresh()
{
    const clap_id keep = page() != nullptr ? page()->pageId : CLAP_INVALID_ID;
    pages_.clear();
    pluginPages_ = false;
    bank_ = false;
    if (ControlPage b; readBank(b))
    {
        pages_.push_back(std::move(b));
        page_ = 0;
        bank_ = pluginPages_ = true;
        return;
    }
    const auto* ext = static_cast<const clap_plugin_remote_controls_t*>(inst_.extension(CLAP_EXT_REMOTE_CONTROLS));
    if (ext != nullptr && ext->count != nullptr && ext->get != nullptr)
    {
        const std::uint32_t n = ext->count(inst_.plugin());
        for (std::uint32_t i = 0; i < n; ++i)
        {
            clap_remote_controls_page_t raw {};
            if (! ext->get(inst_.plugin(), i, &raw))
                continue;
            ControlPage p;
            p.section = fixedString(raw.section_name);
            p.name = fixedString(raw.page_name);
            p.pageId = raw.page_id;
            p.forPreset = raw.is_for_preset;
            for (int s = 0; s < kSlots; ++s)
            {
                const clap_id id = raw.param_ids[s];
                p.params[static_cast<std::size_t>(s)] = inst_.param(id) != nullptr ? id : CLAP_INVALID_ID;
            }
            pages_.push_back(std::move(p));
        }
        pluginPages_ = ! pages_.empty();
    }
    if (! pluginPages_)
        buildFallback();
    page_ = 0;
    for (int i = 0; i < pageCount(); ++i)
        if (pages_[static_cast<std::size_t>(i)].pageId == keep && keep != CLAP_INVALID_ID)
            page_ = i;
}

void RemoteControls::buildFallback()
{
    ControlPage cur;
    int used = 0;
    const auto flush = [&] {
        if (used == 0)
            return;
        cur.pageId = static_cast<clap_id>(pages_.size());
        cur.name = "Page " + std::to_string(pages_.size() + 1);
        pages_.push_back(cur);
        cur = ControlPage {};
        used = 0;
    };
    cur.params.fill(CLAP_INVALID_ID);
    for (const auto& p : inst_.params())
    {
        if (p.hidden() || p.readOnly() || (p.flags & CLAP_PARAM_IS_AUTOMATABLE) == 0)
            continue;
        if (used == 0)
        {
            cur.params.fill(CLAP_INVALID_ID);
            cur.section = p.module;
        }
        cur.params[static_cast<std::size_t>(used++)] = p.id;
        if (used == base::kKnobs)
            flush();
    }
    flush();
}

void RemoteControls::followSuggestion()
{
    const auto serial = inst_.pageSuggestionSerial();
    if (lastSuggestion_ == serial)
        return;
    lastSuggestion_ = serial;
    const clap_id id = inst_.suggestedPage();
    for (int i = 0; i < pageCount(); ++i)
        if (pages_[static_cast<std::size_t>(i)].pageId == id)
        {
            selectPage(i);
            break;
        }
}

void RemoteControls::idle(std::uint32_t nowMs)
{
    flushPad();
    if (inst_.takeRemoteControlsChanged())
        refresh();
    else
        syncScreenBank();
    followSuggestion();
    for (auto& g : gestures_)
        if (g.id != CLAP_INVALID_ID && (g.closing || nowMs - g.lastMs >= kGestureEndMs))
            endGesture(g);
}

const ControlPage* RemoteControls::page() const noexcept
{
    return page_ >= 0 && page_ < pageCount() ? &pages_[static_cast<std::size_t>(page_)] : nullptr;
}

bool RemoteControls::selectPage(int index)
{
    if (index < 0 || index >= pageCount())
        return false;
    lastSuggestion_ = inst_.pageSuggestionSerial(); // explicit selection wins over earlier requests
    if (index != page_)
        endGestures();
    page_ = index;
    return true;
}

int RemoteControls::slotFor(int knob, bool shift) noexcept
{
    if (knob < 0 || knob >= base::kKnobs)
        return -1;
    if (! shift)
        return knob;
    const int s = base::kKnobs + knob;
    return s < kSlots ? s : -1;
}

clap_id RemoteControls::idFor(int knob, bool shift) const noexcept
{
    const int s = slotFor(knob, shift);
    const auto* p = page();
    return s >= 0 && p != nullptr ? p->params[static_cast<std::size_t>(s)] : CLAP_INVALID_ID;
}

const ParamInfo* RemoteControls::paramFor(int knob, bool shift) const noexcept
{
    const clap_id id = idFor(knob, shift);
    return id == CLAP_INVALID_ID ? nullptr : inst_.param(id);
}

bool RemoteControls::turn(int knob, bool shift, int detents, std::uint32_t nowMs, bool fine)
{
    syncScreenBank(); // the knob turns the parameter the plug-in's /1 bank names now (PR #16)
    followSuggestion(); // a screen tap and a turn can arrive before the next frame
    const ParamInfo* p = paramFor(knob, shift);
    if (p == nullptr || p->readOnly() || detents == 0 || ! flushPad())
        return false;
    auto& g = gestures_[static_cast<std::size_t>(knob)];
    if (g.closing || g.id != p->id)
    {
        if (! endGesture(g))
            return false;
        // The finger owns the END until it lifts, including encoder edits to the same control.
        if (std::ranges::find(pad_.open, p->id) == pad_.open.end())
        {
            if (! inst_.hasEditRoom(2) || ! inst_.beginEdit(p->id))
                return false;
            g.id = p->id;
        }
    }
    g.lastMs = nowMs;
    const double range = p->maxValue - p->minValue;
    double step = p->stepped() ? 1.0 : range / kDetentsPerRange;
    if (fine && ! p->stepped())
        step /= kFineFactor;
    double v = inst_.value(p->id) + step * detents;
    v = std::clamp(v, p->minValue, p->maxValue);
    if (p->stepped())
        v = std::round(v);
    return inst_.edit(p->id, v);
}

void RemoteControls::movePad(const std::array<clap_id, 2>& ids, const std::array<double, 2>& values)
{
    if (pad_.released && pad_.pending)
        flushPad();
    if (pad_.pending && ids != pad_.ids)
    {
        const auto reassigned = [&ids](clap_id id) { return std::ranges::find(ids, id) != ids.end(); };
        std::erase_if(pad_.displaced, [&](const ParamValue& v) { return reassigned(v.id); });
        for (std::size_t i = 0; i < ids.size(); ++i)
            if (pad_.ids[i] != CLAP_INVALID_ID && ! reassigned(pad_.ids[i]))
                pad_.displaced.push_back({pad_.ids[i], pad_.values[i]});
    }
    pad_.ids = ids;
    pad_.values = values;
    pad_.pending = true;
    pad_.released = false;
    flushPad();
}

void RemoteControls::releasePad()
{
    pad_.released = true;
    flushPad();
}

base::Result<std::vector<std::byte>> RemoteControls::saveSettledState()
{
    flushPad();
    if (! pad_.pending)
        return inst_.saveSettledState();
    // SAVE, preset capture or a scene change can precede the next audio block. Include the retained
    // point in the snapshot and leave it pending for the live instance.
    auto finalValues = pad_.displaced;
    for (std::size_t i = 0; i < pad_.ids.size(); ++i)
        if (pad_.ids[i] != CLAP_INVALID_ID)
            finalValues.push_back({pad_.ids[i], pad_.values[i]});
    std::erase_if(finalValues, [this](const ParamValue& v) {
        const auto* p = inst_.param(v.id);
        return ! p || p->hidden() || p->readOnly();
    });
    return inst_.saveSettledState(Instance::kSettleWaitMs, finalValues);
}

void RemoteControls::writePadValue(clap_id& open, clap_id id, double value, bool release)
{
    const auto* p = inst_.param(id);
    const bool writable = p && ! p->hidden() && ! p->readOnly();
    if (writable && inst_.value(id) != value)
    {
        if (open == CLAP_INVALID_ID)
        {
            // A just-turned encoder may already own this parameter's gesture.
            const auto prior = std::ranges::find(gestures_, id, &Gesture::id);
            if (prior != gestures_.end())
                *prior = {};
            else if (! inst_.beginEdit(id))
                return;
            open = id;
        }
        inst_.edit(id, value);
    }
    if (open != CLAP_INVALID_ID && (release || ! writable))
    {
        inst_.endEdit(open);
        open = CLAP_INVALID_ID;
    }
}

bool RemoteControls::flushPad()
{
    constexpr clap_id empty = CLAP_INVALID_ID;
    if (! pad_.pending && (! pad_.released || (pad_.open[0] == empty && pad_.open[1] == empty)))
        return true;

    // Controls dropped from the axes still get the point on which they were released.
    std::size_t sent = 0;
    for (const auto& v : pad_.displaced)
    {
        if (! inst_.hasEditRoom(3))
            break;
        auto it = std::ranges::find(pad_.open, v.id);
        clap_id other = empty;
        writePadValue(it != pad_.open.end() ? *it : other, v.id, v.value, true);
        ++sent;
    }
    if (sent)
        pad_.displaced.erase(pad_.displaced.begin(), pad_.displaced.begin() + sent);

    // Reserve a previous END, BEGIN, VALUE and final END per axis. The audio consumer can only free space.
    if (! pad_.displaced.empty() || ! inst_.hasEditRoom(4 * pad_.ids.size()))
        return false;
    for (std::size_t i = 0; i < pad_.open.size(); ++i)
        if (pad_.open[i] != empty && pad_.open[i] != pad_.ids[i])
        {
            inst_.endEdit(pad_.open[i]);
            pad_.open[i] = empty;
        }
    for (std::size_t i = 0; i < pad_.ids.size(); ++i)
    {
        if (pad_.pending)
            writePadValue(pad_.open[i], pad_.ids[i], pad_.values[i], pad_.released);
        else if (pad_.released && pad_.open[i] != empty)
        {
            inst_.endEdit(pad_.open[i]);
            pad_.open[i] = empty;
        }
    }
    pad_.pending = false;
    return true;
}

bool RemoteControls::endGesture(Gesture& g)
{
    if (g.id != CLAP_INVALID_ID)
    {
        const auto* p = inst_.param(g.id);
        if (p && ! p->readOnly() && ! inst_.endEdit(g.id))
        {
            g.closing = true;
            return false;
        }
        g = {};
    }
    return true;
}

void RemoteControls::endGestures()
{
    for (auto& g : gestures_)
        endGesture(g);
}
} // namespace plugin::clap
