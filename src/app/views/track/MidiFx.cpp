// MIDI FX (midifx/Commands.md, gui/screens/midifx/MidiFxView.h; ported from tristantinus's SP-16 APP, its own
// design): view "midiFx.slots" of the selected track in the current scene, and the commands that edit it through
// domain/MidiFxEdits (one undo step each; turns of one slot's knobs coalesce) and run FREEZE TO PATTERN
// (domain/MidiFxFreeze). Every command works on the UI's selection: the current scene, pattern and selected track.
#include "app/views/track/TrackShared.h"

#include "app/UiRouter.h"
#include "domain/MidiFxEdits.h"
#include "domain/MidiFxFreeze.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "gui/screens/midifx/MidiFxView.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "params/MidiFxTarget.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace app::track
{
namespace
{
namespace fxp = params::midifx;
namespace mfx = domain::midifx;
using gui::screens::MidiFxSlotsView;

struct MidiFxPart
{
    explicit MidiFxPart(Shared& s) : sh(s) {}
    Shared& sh;
    MidiFxSlotsView view;
    int selected = 0;

    const model::Track& track() const
    {
        return sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(sh.track())];
    }

    const MidiFxSlotsView* fill()
    {
        const auto& t = track();
        const auto& pat = sh.project().scenes[static_cast<std::size_t>(sh.scene())].patterns[static_cast<std::size_t>(sh.pattern())];
        std::uint32_t h = 2166136261u; // FNV-1a over what the view shows: `changes`
        const auto mix = [&h](int v) {
            h = (h ^ static_cast<std::uint32_t>(v)) * 16777619u;
        };
        for (std::size_t s = 0; s < view.slots.size(); ++s)
        {
            const auto& from = t.midiFx[s];
            auto& to = view.slots[s];
            to.type = fxp::def(from.type) != nullptr ? from.type : 0; // an unknown stored number shows as empty
            to.values = from.values;
            to.bypass = from.bypass;
            mix(to.type);
            mix(to.bypass ? 1 : 0);
            for (const int v : to.values)
                mix(v);
        }
        view.takes = mfx::takesMidiFx(t.type);
        view.freezable = t.type == model::TrackType::Midi || t.type == model::TrackType::As1;
        view.patternOff = pat.midiFxOff[static_cast<std::size_t>(sh.track())];
        view.selected = selected;
        mix(view.takes ? 1 : 0);
        mix(view.freezable ? 1 : 0);
        mix(view.patternOff ? 1 : 0);
        mix(selected);
        mix(sh.scene() << 8 | sh.track());
        view.changes = h;
        return &view;
    }

    bool run(std::unique_ptr<edit::Command> c)
    {
        if (! c)
            return false;
        sh.bus().execute(std::move(c));
        return true;
    }

    bool freeze(bool replace)
    {
        auto& out = view.freeze;
        out = {};
        out.source = sh.pattern();
        if (! mfx::takesMidiFx(track().type))
        {
            out.why = "MIDI / EXTERNAL SYNTH TRACKS ONLY";
            return false;
        }
        auto f = mfx::freezeToPattern(sh.project(), sh.scene(), sh.pattern(), sh.track(), replace, sh.maxSteps());
        if (! f.command)
        {
            out.why = f.why;
            out.noEmptyPattern = f.noEmptyPattern;
            return false;
        }
        sh.bus().execute(std::move(f.command));
        const auto& r = f.report;
        out.target = r.target;
        char line[96];
        const auto add = [&out, &line] { out.lines.emplace_back(line); };
        std::snprintf(line, sizeof line, "TRACK %d TO PATTERN %d%s", sh.track() + 1, r.target + 1,
                      r.target == out.source ? " (REPLACED)" : "");
        add();
        std::snprintf(line, sizeof line, "%d STEPS (%d PASS%s)", r.length, r.passes, r.passes == 1 ? "" : "ES");
        add();
        std::snprintf(line, sizeof line, "%d NOTE%s ON %d STEP%s%s", r.notes, r.notes == 1 ? "" : "S", r.steps,
                      r.steps == 1 ? "" : "S", r.repeats ? "" : " (NEVER REPEATS: ONE TAKE)");
        add();
        if (r.moved + r.merged + r.dropped == 0)
            std::snprintf(line, sizeof line, "EVERY NOTE IN PLACE");
        else
            std::snprintf(line, sizeof line, "%d MOVED, %d MERGED, %d DROPPED", r.moved, r.merged, r.dropped);
        add();
        if (r.shortNotes > 0)
        {
            std::snprintf(line, sizeof line, "%d SHORT NOTE%s PLAY 1/4 STEP", r.shortNotes, r.shortNotes == 1 ? "" : "S");
            add();
        }
        // A target of several passes: what counts the source's passes (domain/MidiFxFreeze.h "Longer").
        if (r.resetBars > 0)
        {
            std::snprintf(line, sizeof line, "RESET %d BAR%s: LOOPS RESTART AS BEFORE", r.resetBars,
                          r.resetBars == 1 ? "" : "S");
            add();
        }
        else if (r.loopsLonger > 0)
        {
            std::snprintf(line, sizeof line, "%d TRACK LOOP%s RESTART EVERY %d STEPS", r.loopsLonger,
                          r.loopsLonger == 1 ? "" : "S", r.length);
            add();
        }
        if (r.followScaled > 0 && r.followLonger > 0)
            std::snprintf(line, sizeof line, "FOLLOW: %d DIVIDED BY %d, %d IN %d-STEP PASSES", r.followScaled, r.passes,
                          r.followLonger, r.length);
        else if (r.followScaled > 0)
            std::snprintf(line, sizeof line, "FOLLOW COUNT%s DIVIDED BY %d", r.followScaled == 1 ? "" : "S", r.passes);
        else if (r.followLonger > 0)
            std::snprintf(line, sizeof line, "%d FOLLOW COUNT%s NOW IN %d-STEP PASSES", r.followLonger,
                          r.followLonger == 1 ? "" : "S", r.length);
        if (r.followChain) // a chain it starts counts cycles of the whole frozen pattern
        {
            const std::size_t n = std::strlen(line);
            std::snprintf(line + n, sizeof line - n, " (CHAIN: %dX SOONER)", r.passes);
        }
        if (r.followScaled + r.followLonger > 0)
            add();
        if (r.swingParity || r.midiFxSwing)
        {
            std::snprintf(line, sizeof line, "%s",
                          ! r.midiFxSwing ? "SWING: OTHER TRACKS DIFFER IN EVEN PASSES"
                          : r.swingParity ? "SWING: OTHER TRACKS DIFFER IN LATER PASSES"
                                          : "MIDI FX SWING MAY DIFFER IN LATER PASSES");
            add();
        }
        std::snprintf(line, sizeof line, "MIDI FX OFF IN PATTERN %d", r.target + 1);
        add();
        return true;
    }
};
} // namespace

void registerMidiFx(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<MidiFxPart>(sh);
    r.addView(gui::screens::kMidiFxView, [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("midiFx.select", [part](const gui::UiCommand& c) {
        if (c.a < 0 || c.a >= fxp::kSlots)
            return false;
        part->selected = c.a;
        return true;
    });
    r.addCommand("midiFx.setType", [part](const gui::UiCommand& c) {
        auto& s = part->sh;
        if (! mfx::takesMidiFx(part->track().type))
            return false;
        return part->run(mfx::setType(s.project(), s.scene(), s.track(), c.a, c.b));
    });
    r.addCommand("midiFx.setValue", [part](const gui::UiCommand& c) {
        auto& s = part->sh;
        if (! part->run(mfx::setValue(s.project(), s.scene(), s.track(), c.a, c.b, c.c)))
            return false;
        const auto type = static_cast<fxp::Type>(part->track().midiFx[static_cast<std::size_t>(c.a)].type);
        if (fxp::assignable(type, c.b))
            s.ctx.rememberStrip(fxp::keyOf({c.a, type, c.b}));
        return true;
    });
    r.addCommand("midiFx.toggleBypass", [part](const gui::UiCommand& c) {
        auto& s = part->sh;
        if (c.a < 0 || c.a >= fxp::kSlots)
            return false;
        const bool now = part->track().midiFx[static_cast<std::size_t>(c.a)].bypass;
        return part->run(mfx::setBypass(s.project(), s.scene(), s.track(), c.a, ! now));
    });
    r.addCommand("midiFx.togglePatternOff", [part](const gui::UiCommand&) {
        auto& s = part->sh;
        const auto& pat = s.project().scenes[static_cast<std::size_t>(s.scene())].patterns[static_cast<std::size_t>(s.pattern())];
        return part->run(mfx::setPatternOff(s.project(), s.scene(), s.pattern(), s.track(),
                                            ! pat.midiFxOff[static_cast<std::size_t>(s.track())]));
    });
    r.addCommand("midiFx.freeze", [part](const gui::UiCommand& c) { return part->freeze(c.a != 0); });
}
} // namespace app::track
