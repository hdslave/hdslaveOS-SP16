// app/UtilitySync: the touch strip's USER sets (targets, BOTTOM / TOP VALUE), STRIP ACTS ON, METRONOME VOLUME and
// RESTART FX LFOS ON PLAY reach the engine; only the differences are posted, undo included (RIB-004, SET-*).
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UtilitySync.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

TEST_CASE("UtilitySync: ribbon user sets and the engine-side preferences")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    CHECK(settings.get("ribbon.applyTo", 0) == 0.0f);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };
    step();
    const auto& ribbon = engine.engine().ribbon();
    CHECK(ribbon.item(0, 0).target == engine::mod::kNoDest);

    namespace sys = domain::system;
    REQUIRE(sys::assignRibbonItem(bus, 1, 0, "playback.pitch"));
    REQUIRE(sys::assignRibbonItem(bus, 1, 1, "no.such.key")); // unknown targets stay empty in the engine
    settings.set("ribbon.userTop", 8, 0.75f);                 // USER2 place 1, through the settings layer
    sys::setRibbonRange(bus, 1, 0, false, 0.25);
    const auto before = sync.posts();
    step();
    CHECK(sync.posts() - before == 1); // target and both ends in one bank install
    CHECK(ribbon.item(1, 0).target == params::find("playback.pitch")->id);
    CHECK(ribbon.item(1, 0).bottom01 == 0.25f);
    CHECK(ribbon.item(1, 0).top01 == 0.75f);
    CHECK(ribbon.item(1, 1).target == engine::mod::kNoDest);

    bus.undo(); // the bottom
    step();
    CHECK(ribbon.item(1, 0).bottom01 == 0.0f);

    settings.set("ribbon.applyTo", 0, 2);
    settings.set("transport.metronomeVolume", 0, 64);
    CHECK_FALSE(ribbon.scratchDirect());
    settings.set("ribbon.scratchLaw", 0, 1);
    step();
    CHECK(ribbon.scratchDirect());
    const auto idle = sync.posts();
    step();
    CHECK(sync.posts() == idle);
    CHECK(sync.wanted().applyTo == 2);
    CHECK(sync.wanted().metronomeVolume == 64);
}

TEST_CASE("UtilitySync: REPEAT settings reach the engine", "[ribbon]")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    app::UtilitySync sync(engine.bridge(), settings, nullptr);
    using engine::bridge::ControlId;
    using Priority = model::ribbon::RepeatPriority;
    REQUIRE(engine.bridge().control(ControlId::RibbonMode, 1));
    REQUIRE(engine.bridge().control(ControlId::RibbonStrip, 80, true));
    sync.frame();
    engine.engine().processBlock();
    const auto& ribbon = engine.engine().ribbon();
    CHECK(ribbon.ledMask() == 0x30);
    CHECK(ribbon.repeatPriority() == Priority::HeldFirst);

    settings.set("ribbon.repeatZones", 0, 2);
    settings.set("ribbon.repeatPriority", 0, 1);
    const auto before = sync.posts();
    sync.frame();
    engine.engine().processBlock();
    CHECK(sync.posts() - before == 2);
    CHECK(ribbon.ledMask() == 0x20);
    CHECK(ribbon.repeatPriority() == Priority::ModeOnly);
}

TEST_CASE("REPEAT targets a track selected in the same audio block as a pad press", "[ribbon]")
{
    app::EngineHost host(2, 0, 44100.0);
    app::SettingsValues settings;
    app::UtilitySync sync(host.bridge(), settings, nullptr);
    using engine::bridge::ControlId;
    auto& audio = host.engine();
    settings.set("ribbon.applyTo", 0, 1);
    settings.set("ribbon.repeatPriority", 0, 1);
    sync.frame();
    REQUIRE(host.bridge().control(ControlId::RibbonMode, 1));
    REQUIRE(host.bridge().control(ControlId::RibbonStrip, 0, true));
    audio.transport().command({engine::TransportCmd::Play, 0.0});
    for (int i = 0; i < 32; ++i)
        audio.processBlock();

    REQUIRE(host.bridge().control(ControlId::SelectedTrack, 0, false, 3));
    REQUIRE(host.bridge().postNote({.pad = 3, .track = 3, .velocity = 100}));
    audio.processBlock();
    CHECK(audio.ribbon().heldTracks() == (1u << 3));
    CHECK(std::ranges::none_of(audio.router().blockEvents(), [](const auto& e) {
        return e.track == 3 && e.kind == engine::notes::NoteKind::On && e.source == engine::notes::NoteSource::Pad;
    })); // the note waits for its REPEAT grid line
}

TEST_CASE("UtilitySync: AT ATTACK and the AT RELEASE times reach the engine's pressure follower", "[aftertouch]")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };
    step();
    const auto& follow = engine.engine().pressureFollow();
    CHECK(follow.attackMs() == 0.0f); // the defaults: OFF, AUTO, the project's
    CHECK(follow.releaseMs() == -1.0f);
    CHECK(follow.placeReleaseMs(4) == -1.0f);
    settings.set("pads.atAttack", 0, 3);                                 // 20 ms
    settings.set("ribbon.atRelease", 0, 5);                              // 100 ms, the project's
    settings.set("ribbon.atPlaceRelease", model::kAftertouchMappings * model::kRibbonItems + 4, 1); // INSTANT
    CHECK(bus.project().ribbon.aftertouchRelease == 5);
    step();
    CHECK(follow.attackMs() == 20.0f);
    CHECK(follow.releaseMs() == 100.0f);
    CHECK(follow.placeReleaseMs(4) == 0.0f);
    bus.undo(); // the place's
    step();
    CHECK(follow.placeReleaseMs(4) == -1.0f);
}

TEST_CASE("UtilitySync: XY FX takes over a latched arp until a fresh touch", "[ribbon]")
{
    using engine::bridge::ControlId;
    app::EngineHost engine(2, 0, 44100);
    auto& audio = engine.engine();
    auto& bridge = engine.bridge();
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    audio.ribbon().setBank(0, bank);
    audio.ribbon().setMode(model::ribbon::Mode::User1);
    const int strip = static_cast<int>(engine::fxbank::XyField::Strip);
    REQUIRE(bridge.control(ControlId::RibbonHold, 0, true));
    REQUIRE(bridge.control(ControlId::RibbonStrip, 90, true));
    REQUIRE(bridge.control(ControlId::Xy, 1, false, strip));
    REQUIRE(bridge.control(ControlId::RibbonStrip, 80, false));
    REQUIRE(bridge.control(ControlId::Xy, 0, false, strip));
    audio.processBlock();
    CHECK(audio.ribbon().effectivePosition() == -1);
    REQUIRE(bridge.control(ControlId::RibbonMode, 0));
    REQUIRE(bridge.control(ControlId::RibbonStrip, 72, true));
    audio.processBlock();
    CHECK(audio.ribbon().effectivePosition() == 72);
}

TEST_CASE("UtilitySync: a scale change and undo preserve the latched gesture", "[ribbon]")
{
    namespace a = model::touch;
    using engine::bridge::ControlId;
    app::EngineHost host(2, 0, 44100);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::UtilitySync sync(host.bridge(), settings, &bus);
    auto& audio = host.engine();
    audio.router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    auto arp = a::preset(0);
    REQUIRE(domain::system::setTouchArp(bus, 0, arp));
    sync.frame();
    REQUIRE(host.bridge().control(ControlId::RibbonMode, 2));
    audio.processBlock();
    REQUIRE(host.bridge().control(ControlId::RibbonHold, 0, true));
    REQUIRE(host.bridge().control(ControlId::RibbonStrip, 87, true));
    REQUIRE(host.bridge().control(ControlId::RibbonStrip, 87, false));
    audio.processBlock();
    const auto& ribbon = audio.ribbon();
    REQUIRE(ribbon.effectivePosition() == 87);
    const auto gesture = ribbon.gesture();
    for (int id : {a::Japanese, a::MinorPenta, a::HarmonicMinor})
    {
        arp[a::Scale] = id;
        REQUIRE(domain::system::setTouchArp(bus, 0, arp, a::Scale));
        const auto before = sync.posts();
        sync.frame();
        CHECK(sync.posts() == before + 1);
        audio.processBlock();
        CHECK(ribbon.arp()[a::Scale] == id);
        CHECK(ribbon.gesture() == gesture);
        CHECK(ribbon.effectivePosition() == 87);
    }
    bus.undo();
    sync.frame();
    audio.processBlock();
    CHECK(ribbon.arp()[a::Scale] == a::Minor);
    for (int choice : {3, 12, 5})
    {
        REQUIRE(domain::system::setTouchRoot(bus, 0, choice));
        sync.frame();
        audio.processBlock();
        CHECK(ribbon.arpRoot() == choice);
        CHECK(ribbon.gesture() == gesture);
        CHECK(ribbon.effectivePosition() == 87);
    }
    bus.undo();
    sync.frame();
    audio.processBlock();
    CHECK(ribbon.arpRoot() == 0);
    CHECK(ribbon.gesture() == gesture);
    CHECK(ribbon.effectivePosition() == 87);
}
