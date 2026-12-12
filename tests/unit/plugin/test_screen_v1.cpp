// PR #16's org.sixteen.screen/1 on v2's host (plugin/clap/ScreenExt.h): the fixed 780 x 285 canvas through
// PluginScreen at v2's cadence, one whole-canvas dirty rectangle per changed render, input, the values the plug-in
// changes on its own screen taken in (superseding a queued encoder edit), /2 preferred when a plug-in has both, and
// the knobs() bank as RemoteControls' page (re-read every frame, the host's pages without a bank).
#include "PluginTestUtil.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"

#include "fixtures/clap/Screen1Introspect.h"

#include <clap/ext/remote-controls.h>

#include <catch_amalgamated.hpp>

using plugin::clap::PluginScreen;
using plugin::clap::RemoteControls;
using plugintest::Hosted;

namespace
{
std::string screen1Fixture()
{
    return plugintest::fixture("clap_screen1_fixture.clap");
}

Screen1Introspect& info(const plugin::clap::Instance& i)
{
    return *static_cast<Screen1Introspect*>(const_cast<void*>(i.extension(SCREEN1_EXT_INTROSPECT)));
}

constexpr clap_id kCutoff = 10, kMode = 13, kPan = 15, kDelay = 16, kMeter = 17;
} // namespace

TEST_CASE("screen v1: the fixed canvas at v2's cadence, a changed render is the whole canvas", "[plugin][screen][v1]")
{
    Hosted h(screen1Fixture(), "test.screen1");
    auto& fx = info(*h.inst);
    fx.reset();
    PluginScreen screen(*h.inst);
    REQUIRE(screen.available());
    CHECK(screen.version() == 1);
    CHECK_FALSE(screen.open(SIXTEEN_SCREEN_V1_WIDTH - 1, SIXTEEN_SCREEN_V1_HEIGHT)); // its canvas does not fit
    CHECK(fx.opens == 0);
    REQUIRE(screen.open());
    CHECK(fx.opens == 1);
    CHECK(screen.width() == SIXTEEN_SCREEN_V1_WIDTH);
    CHECK(screen.height() == SIXTEEN_SCREEN_V1_HEIGHT);

    auto d = screen.frame(1000); // the first frame: everything
    REQUIRE(d.size() == 1);
    CHECK((d[0].x == 0 && d[0].y == 0 && d[0].width == SIXTEEN_SCREEN_V1_WIDTH &&
           d[0].height == SIXTEEN_SCREEN_V1_HEIGHT));
    CHECK(fx.fullRenders == 1);
    CHECK(fx.width == SIXTEEN_SCREEN_V1_WIDTH);
    CHECK(fx.height == SIXTEEN_SCREEN_V1_HEIGHT);
    CHECK(fx.stride == SIXTEEN_SCREEN_V1_WIDTH);
    CHECK(fx.nowMs == 1000u);
    CHECK(screen.pixels()[0] == 0xff000001u);
    const auto serial = screen.serial();

    // No request_redraw in /1: every due frame renders, at most every kMinFrameMs; unchanged = nothing to upload.
    CHECK(screen.frame(1000 + PluginScreen::kMinFrameMs - 1).empty());
    CHECK(fx.renders == 1);
    CHECK(screen.frame(1000 + PluginScreen::kMinFrameMs).empty());
    CHECK(fx.renders == 2);
    CHECK(fx.fullRenders == 1);
    CHECK(screen.serial() == serial);

    fx.animate = true; // a meter, a playhead: each render changes
    std::uint32_t t = 2000;
    REQUIRE(screen.frame(t).size() == 1);
    CHECK(screen.serial() == serial + 1);
    CHECK(screen.pixels()[SIXTEEN_SCREEN_V1_WIDTH * SIXTEEN_SCREEN_V1_HEIGHT - 1] == 0xff000002u);
    CHECK(screen.frame(t + PluginScreen::kMinFrameMs, true).empty()); // under audio load: kLoadedFrameMs
    CHECK(screen.frame(t + PluginScreen::kLoadedFrameMs, true).size() == 1);
    CHECK(fx.renders == 4);

    screen.invalidate(); // a lost surface: at once and full, throttle or not
    t += PluginScreen::kLoadedFrameMs + 1;
    REQUIRE(screen.frame(t).size() == 1);
    CHECK(fx.fullRenders == 2);
    CHECK(fx.renders == 5);

    screen.close();
    CHECK(fx.closes == 1);
    CHECK(screen.frame(t + 1000).empty());
    CHECK(fx.renders == 5);
    CHECK_FALSE(screen.touch(SIXTEEN_TOUCH_DOWN, 1, 1)); // closed: no input
    CHECK(fx.touches == 0);
    CHECK(h.inst->hostThreadViolations() == 0);
}

TEST_CASE("screen v1: input, and the values the plug-in changes on its own screen", "[plugin][screen][v1]")
{
    Hosted h(screen1Fixture(), "test.screen1");
    auto& fx = info(*h.inst);
    fx.reset();
    PluginScreen screen(*h.inst);
    REQUIRE(screen.open());
    REQUIRE(screen.frame(0).size() == 1);
    h.inst->clearDirty();

    // The fixture's touch sets Cutoff and Meter and tells the host nothing: the host reads them back.
    REQUIRE(screen.touch(SIXTEEN_TOUCH_V1_DOWN, SIXTEEN_SCREEN_V1_WIDTH - 1, 0));
    CHECK(h.inst->value(kCutoff) == 1.0);
    CHECK(h.inst->value(kMeter) == 0.0);
    REQUIRE(screen.touch(SIXTEEN_TOUCH_V1_MOVE, 0, SIXTEEN_SCREEN_V1_HEIGHT - 1));
    CHECK(h.inst->value(kCutoff) == 0.0);
    CHECK(h.inst->value(kMeter) == 1.0); // read-only: the cache follows, nothing is sent
    CHECK(h.inst->stateDirty());
    CHECK_FALSE(screen.touch(SIXTEEN_TOUCH_V1_UP, 0, 0)); // not consumed
    CHECK(fx.touches == 3);
    REQUIRE(screen.selectorPush());
    CHECK(h.inst->value(kMode) == 1.0);
    // Consumed input changed the picture: the next due frame shows it.
    REQUIRE(screen.frame(PluginScreen::kMinFrameMs).size() == 1);

    // An encoder edit still queued when a touch moves the same parameter: the touch wins (PR #16).
    RemoteControls rc(*h.inst);
    REQUIRE(rc.usesScreenBank());
    REQUIRE(rc.turn(0, false, 50, 100)); // Cutoff 0 → 0.5, queued for the audio thread
    REQUIRE(h.inst->editsPending());
    REQUIRE(screen.touch(SIXTEEN_TOUCH_V1_DOWN, 194, 0)); // Cutoff = 194 / 779 on the plug-in's own screen
    const double touched = 194.0 / (SIXTEEN_SCREEN_V1_WIDTH - 1);
    CHECK(h.inst->value(kCutoff) == touched);
    h.block();
    CHECK(fx.values[0] == touched);
    CHECK(fx.valueEvents[0] >= 2); // the turn, then the touch
    CHECK(h.inst->value(kCutoff) == touched);
    const int touches = fx.touches;
    screen.close(); // /1 receives a final UP even when the page goes away while the finger is down
    CHECK(fx.touches == touches + 1);
    REQUIRE(screen.open());
    CHECK_FALSE(screen.touch(SIXTEEN_TOUCH_V1_MOVE, 430, 5));
    CHECK_FALSE(screen.touch(SIXTEEN_TOUCH_V1_UP, 430, 5));
    CHECK(fx.touches == touches + 1);
    rc.endGestures();
    h.block();
    CHECK(h.inst->hostThreadViolations() == 0);
}

TEST_CASE("screen v1: a plug-in with /1 and /2 is hosted through /2", "[plugin][screen][v1]")
{
    Hosted h(screen1Fixture(), "test.screen12");
    auto& fx = info(*h.inst);
    fx.reset();
    PluginScreen screen(*h.inst);
    CHECK(screen.version() == 2);
    REQUIRE(screen.open());
    REQUIRE(screen.frame(0).size() == 1);
    CHECK(fx.renders2 == 1);
    CHECK(fx.renders == 0);
    CHECK(fx.opens == 0);
    RemoteControls rc(*h.inst);
    CHECK_FALSE(rc.usesScreenBank()); // /2 has no bank: the host's pages
    CHECK(fx.knobReads == 0);
    CHECK(rc.pageCount() == 2);
}

TEST_CASE("remote controls: repeated page requests follow a manual change or a track switch", "[plugin][remote]")
{
    Hosted h(screen1Fixture(), "test.screen12");
    const auto* host = h.inst->host();
    const auto* remote = static_cast<const clap_host_remote_controls_t*>(
        host->get_extension(host, CLAP_EXT_REMOTE_CONTROLS));
    REQUIRE(remote != nullptr);
    {
        RemoteControls rc(*h.inst);
        REQUIRE(rc.pageCount() == 2);
        remote->suggest_page(host, 1);
        rc.idle(1);
        REQUIRE(rc.pageIndex() == 1);
        REQUIRE(rc.selectPage(0));
        rc.idle(2);
        CHECK(rc.pageIndex() == 0);
        remote->suggest_page(host, 1);
        rc.idle(3);
        CHECK(rc.pageIndex() == 1);
        remote->suggest_page(host, 1);
        REQUIRE(rc.selectPage(0)); // a newer manual selection takes precedence
        rc.idle(4);
        CHECK(rc.pageIndex() == 0);
    }
    RemoteControls reopened(*h.inst);
    reopened.idle(5);
    CHECK(reopened.pageIndex() == 0);
    remote->suggest_page(host, 1);
    REQUIRE(reopened.turn(0, false, 1, 6)); // before idle()
    CHECK(reopened.paramFor(0, false)->id == kDelay);
}

TEST_CASE("screen v1: the knobs() bank is the encoders' page, its tab the page name", "[plugin][remote][v1]")
{
    Hosted h(screen1Fixture(), "test.screen1");
    auto& fx = info(*h.inst);
    fx.reset();
    RemoteControls rc(*h.inst);
    PluginScreen screen(*h.inst);
    REQUIRE(screen.open());
    REQUIRE(rc.usesScreenBank());
    CHECK(rc.usesPluginPages());
    REQUIRE(rc.pageCount() == 1);
    CHECK(rc.page()->name == "FILTER");
    for (int k = 0; k < base::kKnobs; ++k)
    {
        REQUIRE(rc.paramFor(k, false) != nullptr);
        CHECK(rc.paramFor(k, false)->id == kCutoff + static_cast<clap_id>(k));
    }
    CHECK(rc.paramFor(5, false)->name == "Pan");
    CHECK(rc.paramFor(0, true) == nullptr); // the bank has six knobs, no SHIFT slots
    CHECK_FALSE(rc.stepPage(1));
    CHECK_FALSE(rc.syncScreenBank()); // unchanged
    REQUIRE(rc.turn(5, false, -50, 0));
    CHECK(h.inst->value(kPan) == Catch::Approx(-1.0));

    // The plug-in changes its tab: re-read after the input, and every idle().
    REQUIRE(screen.selectorTurn(1));
    CHECK(rc.syncScreenBank());
    CHECK(rc.page()->name == "FX");
    CHECK(rc.paramFor(0, false)->id == kDelay);
    CHECK(rc.paramFor(1, false) == nullptr);
    CHECK(rc.paramFor(3, false) == nullptr); // an id the plug-in does not have: an empty knob
    CHECK_FALSE(rc.turn(1, false, 1, 10));

    // No bank (knobs() false): v2's own pages of six over the automatable, writable parameters.
    REQUIRE(screen.selectorTurn(1));
    rc.idle(20);
    CHECK_FALSE(rc.usesScreenBank());
    CHECK_FALSE(rc.usesPluginPages());
    REQUIRE(rc.pageCount() == 2);
    CHECK(rc.page()->name == "Page 1");
    CHECK(rc.paramFor(0, false)->id == kCutoff);
    REQUIRE(rc.stepPage(1));
    CHECK(rc.paramFor(0, false)->id == kDelay);

    // Back to tab 0 without an idle(): a turn reads the bank first and moves the knob the plug-in names.
    REQUIRE(screen.selectorTurn(1));
    REQUIRE(rc.turn(0, false, 10, 30));
    CHECK(rc.usesScreenBank());
    CHECK(rc.page()->name == "FILTER");
    CHECK(h.inst->value(kCutoff) == Catch::Approx(0.6));
    rc.endGestures();
    h.block();
    CHECK(h.inst->hostThreadViolations() == 0);
}
