#include "snapshot/Fixture.h"

#include "gui/screens/touchstrip/TouchStripView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>
#include <vector>

#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "params/MidiFxTarget.h"
#include <cmath>

TEST_CASE("snapshot.touchstrip: Classic performance page, picker, assignments and scratch", "[snapshot][ribbon]")
{
    namespace ts = gui::screens::touchstrip;
    namespace fxp = params::midifx;
    namespace arp = params::display::touch;
    ts::TouchStripView v;
    snapshot::ShellFixture fx(false);
    auto& shell = *fx.shell;
    shell.state().reduceMotion = true;
    shell.state().skin = gui::theme::Skin::Classic;
    fx.values.set("ui.theme", 0, 3);
    shell.state().selectedTrack = v.track = 10;
    shell.state().tracks[9].name = "Neon Keys";
    shell.state().stripMode = v.mode = 2;
    v.noteTrack = v.armed = true;
    v.notes = 4;
    v.chord = {60, 63, 67, 70};
    v.arp[0] = arp::preset(0);
    // Second page of a gate sweep at 120 BPM, 44.1 kHz. Note lengths in frames.
    constexpr int lengths[]{2866, 3031, 3197, 3307, 3472, 3638, 3748};
    for (std::size_t i = 0; i < std::size(lengths); ++i)
        v.marks[i] = {v.chord[i % 4], static_cast<float>(lengths[i] / 5512.5)};
    v.step = 22;
    v.effective = 87;
    v.contact = true;
    fx.views[std::string(ts::kTouchStripView)] = &v;
    const auto add = [&](int i, fxp::Type type, int k, float bottom, float top)
    {
        const auto key = fxp::keyOf({0, type, k});
        const auto label = std::string(fxp::def(type)->values[static_cast<std::size_t>(k)].name);
        v.fx.push_back({key, "FX 1 · ARP", label, i});
        v.user[0][static_cast<std::size_t>(i)] = {key, "FX 1 · ARP › " + label, bottom, top};
    };
    add(0, fxp::Type::Arp, fxp::arp::Rate, .5f, 1);
    add(1, fxp::Type::Arp, fxp::arp::Gate, 0, 85.f / 190);
    v.fx.push_back({fxp::keyOf({0, fxp::Type::Arp, fxp::arp::Octaves}), "FX 1 · ARP", "OCTAVES", 2});
    v.fx.push_back({fxp::keyOf({0, fxp::Type::Arp, fxp::arp::Mode}), "FX 1 · ARP", "MODE", 3});
    v.fx.push_back({fxp::keyOf({1, fxp::Type::Echo, fxp::echo::Feedback}), "FX 2 · NOTE ECHO", "FEEDBACK", 10000});
    v.recent.push_back(v.fx.back().key);
    const auto check = [&](const char* name, std::initializer_list<std::string_view> labels)
    {
        const auto& dl = fx.settle();
        for (auto text : labels)
        {
            CAPTURE(name, text);
            CHECK(std::ranges::any_of(dl.commands(), [&](const auto& cmd)
                                      { return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == text; }));
        }
        const auto image = snapshot::render(dl, 800, 480);
        CHECK(image.px.size() == 800 * 480);
        if (std::getenv("DRIFTOS_STRIP_PREVIEWS"))
            snapshot::writePpm(image, std::string(APP_ARTIFACT_DIR) + "/strip-" + name + ".ppm");
    };
    const auto tap = [&](int x, int y)
    {
        for (auto value : {gui::touch::kDown, gui::touch::kUp})
        {
            hal::ControlEvent e{hal::ControlEvent::Kind::Touch, hal::Control::Screen, value};
            e.x = static_cast<decltype(e.x)>(x);
            e.y = static_cast<decltype(e.y)>(y);
            shell.dispatch(e, ++fx.now);
        }
    };
    REQUIRE(shell.open("utility.touchStrip.live"));
    check("play", {"PLAY", "TOUCH ARP     ON", "C5", "D#5", "G5", "A#5", "67", "PITCH", "68%"});
    const auto roll = [&]
    {
        const auto& dl = fx.settle();
        std::vector<gui::RectF> blocks;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.x >= 272 && c.rect.y >= 352 && c.rect.y < 560 &&
                c.rect.h >= 1.6f && c.rect.h <= 16 && c.rect.w > 0 && c.rect.w < 62)
                blocks.push_back(c.rect);
        return blocks;
    };
    CHECK(shell.strip().model().columns[5].value == 2.f); // Minor is third on the panel.
    tap(726, 375);                                        // SCALES
    check("scales", {"C  MINOR", "CHROMATIC", "HARM MIN", "JAPANESE", "MAJ PENTA", "REVERSE", "G5  67"});
    v.root = 1;
    v.arp[0][arp::Scale] = arp::Reverse;
    check("reverse", {"C#  REVERSE CHROMATIC", "C#  C  B  A#  A  G#  G  F#  F  E  D#  D", "G5  67"});
    v.root = 0;
    v.arp[0][arp::Scale] = arp::Japanese;
    check("japanese", {"C  JAPANESE", "C  C#  F  G  G#", "G5  67"});
    CHECK(shell.strip().model().columns[5].value == 10.f);
    v.arpRoot[0] = 3;
    check("root", {"ROOT", "TRACK", "D  JAPANESE", "D  D#  G  A  A#", "G5  67"});
    CHECK(shell.strip().model().columns[4].value == 2.f);
    shell.back();
    check("root-change", {"OCTAVES", "JAPANESE", "67"});
    const auto shifted = roll();
    REQUIRE(shifted.size() == 16);
    CHECK(shifted[0].y > shifted[8].y);
    CHECK(shifted[1].y == shifted[5].y);
    v.arpRoot[0] = 0;
    CHECK(shell.current().id == "utility.touchStrip.live");
    check("scale-change", {"JAPANESE", "67"});
    const auto changed = roll();
    REQUIRE(changed.size() == 16);
    CHECK(changed[1].y == changed[5].y); // historical D#5
    CHECK(changed[5].y != changed[9].y); // forecast F5
    v.arp[0][arp::Scale] = arp::Minor;
    auto blocks = roll();
    REQUIRE(blocks.size() == 16);
    for (std::size_t i = 0; i < blocks.size(); ++i)
    {
        const auto& r = blocks[i];
        CHECK(r.x == 272.f + static_cast<float>(i) * 62);
        const float pitch = static_cast<float>(v.chord[i % 4] - 60);
        CHECK(std::abs(r.y + r.h / 2 - (552.f - pitch * 16.f)) < .01f);
        const float gate = i < std::size(lengths) ? static_cast<float>(lengths[i] / 5512.5) : .68f;
        CHECK(std::abs(r.w - gate * 62) < .001f);
    }
    // On the C5 to C6 piano keyboard, all five accidentals line up with the darker lanes.
    const auto& keys = fx.settle();
    const auto filled = [&](float x, float y, float w, float h)
    {
        return std::ranges::find_if(keys.commands(),
                                    [&](const auto& c)
                                    {
                                        return c.op == gui::DrawCmd::Op::Fill && c.rect.x == x && c.rect.y == y &&
                                               c.rect.w == w && c.rect.h == h;
                                    });
    };
    const auto head = filled(644, 320, 62, 32);
    REQUIRE(head != keys.commands().end());
    const auto accent = head->argb;
    const auto face = filled(224, 352, 48, 208);
    REQUIRE(face != keys.commands().end());
    // Keep Classic's natural keys dark, with enough separation from the accidentals.
    const auto accidental = filled(224, 496, 24, 16);
    REQUIRE(accidental != keys.commands().end());
    const auto brightness = [](std::uint32_t rgb) { return ((rgb >> 16) & 255) + ((rgb >> 8) & 255) + (rgb & 255); };
    CHECK(brightness(face->argb) < 3 * 100);
    CHECK(brightness(face->argb) >= brightness(accidental->argb) + 3 * 45);
    const auto g = filled(224, 424, 48, 32);
    REQUIRE(g != keys.commands().end());
    CHECK(g->argb == accent);
    for (int k : {1, 3, 6, 8, 10})
    {
        const float y = 544.f - 16.f * static_cast<float>(k);
        CHECK(filled(224, y, 24, 16) != keys.commands().end());
        CHECK(filled(272, y, 992, 16) != keys.commands().end());
    }
    // Highlight the sharp itself and preserve its exact onset and length.
    v.marks[6].key = 63;
    check("sharp", {"D#5", "63", "C5", "C6"});
    const auto sharpKey = filled(224, 496, 24, 16);
    REQUIRE(sharpKey != keys.commands().end());
    CHECK(sharpKey->argb == accent);
    // Real random notes survive a pitch/gate edit. No fabricated future notes.
    v.arp[0][arp::Order] = fxp::arp::Random;
    v.arp[0][arp::Pitch] = 7;
    v.effective = 0;
    v.marks[6].key = 63;
    check("random", {"63", "D#5", "?", "10%"});
    const auto random = roll();
    REQUIRE(random.size() == 7);
    CHECK(random[6].y == random[1].y);
    for (std::size_t i = 0; i < random.size(); ++i)
        CHECK(random[i].w == blocks[i].w);
    const auto saved = v;
    v.arp[0] = arp::preset(0);
    v.effective = 87;
    v.step = -1;
    v.notes = 1;
    check("single", {"KEY", "C5"});
    auto single = roll();
    REQUIRE(single.size() == 16);
    for (auto r : single)
        CHECK(std::abs(r.y + r.h / 2 - 456.f) < .01f);
    v.notes = 0;
    v.arp[0][arp::Source] = 1;
    check("waiting", {"Hold keys, then touch the strip.", "C5", "C6"});
    CHECK(roll().empty());
    v.arp[0][arp::Source] = 0;
    v.notes = 4;
    v.arp[0][arp::Scale] = arp::Chromatic; // include F#10 unaltered
    v.chord = {0, 60, 126, 127};
    v.step = 2;
    v.marks[0] = {0, .1f};
    v.marks[1] = {60, .5f};
    v.marks[2] = {126, .95f};
    check("wide", {"F#10", "126", "C0", "C10"});
    auto wide = roll();
    REQUIRE(wide.size() == 16);
    for (std::size_t i = 0; i < wide.size(); ++i)
    {
        const auto r = wide[i];
        CHECK(r.y >= 352);
        CHECK(r.bottom() <= 560);
        CHECK(std::abs(r.y + r.h / 2 - (559.1875f - 1.625f * static_cast<float>(v.chord[i % 4]))) < .001f);
    }
    v = saved;
    v.arp[0] = arp::preset(0);
    v.effective = 87;
    v.marks[6].key = 67;
    fx.settle();
    tap(335, 110);
    check("assign", {"FX 1 · ARP › RATE", "ADD  ·  FEEDBACK", "CURVE", "ACTIVE"});
    tap(195, 271);
    check("picker", {"MIDI FX", "OCTAVES", "CANCEL"});
    shell.back();
    CHECK(shell.current().id == "utility.touchStrip.live");
    fx.settle();
    tap(505, 110);
    check("presets", {"GATE ARP", "RATE ARP", "SCALE ARP", "UP & DOWN"});
    shell.state().stripMode = v.mode = 3;
    v.armed = false;
    v.targeted = true;
    v.live[0] = .75f;
    v.live[1] = .4f;
    v.user[1] = v.user[0];
    check("macro", {"FX 1 · ARP › GATE", "TOUCH ARP     OFF", "CURVE"});
    tap(200, 218);
    fx.settle();
    CHECK(shell.strip().model().columns[0].value == 0.f);
    CHECK(shell.strip().model().columns[1].value == 85.f / 190);
    v.user[1] = {};
    shell.state().stripMode = v.mode = 1;
    fx.values.set("ribbon.repeatZones", 0, 1);
    check("repeat", {"1/4", "1/16T", "1/32"});
    CHECK(shell.strip().model().columns[0].value == 1.f);
    shell.state().stripMode = v.mode = 0;
    check("pitch", {"PITCH RANGE", "POSITION"});
    shell.state().stripMode = v.mode = 4;
    shell.state().selectedTrack = v.track = 5;
    v.noteTrack = v.armed = false;
    gui::screens::SampleViews samples;
    std::array<float, 1024> lo{}, hi{};
    for (std::size_t i = 0; i < lo.size(); ++i)
    {
        const auto amp = (.3f + .62f * std::abs(std::sin(static_cast<float>(i) * .74f))) *
                         std::exp(-.044f * static_cast<float>(i % 64));
        lo[i] = -amp;
        hi[i] = amp;
    }
    const gui::WaveOverview::Level level{lo.data(), hi.data(), 1024, 64};
    gui::WaveOverview wave{};
    wave.frames = 65536;
    wave.levels = {&level, 1};
    samples.tracks[4].overview = &wave;
    samples.tracks[4].frames = wave.frames;
    v.play = .42f;
    fx.views["samples"] = &samples;
    check("scratch", {"VELOCITY", "DIRECT", "PLAYHEAD"});
    shell.state().selectedTrack = v.track = 10;
    REQUIRE(shell.open("utility.touchStrip.user2"));
    check("user2", {"ACTIVATE  USER 2", "+  Assign", "DIRECTION"});
    shell.state().stripMode = v.mode = 2;
    v.arp[0][arp::Source] = 1;
    fx.views[std::string(ts::kArmedArpView)] = &v.arp[0];
    shell.home();
    check("keys", {"TRACK 10 · ARP KEYS"});
}

TEST_CASE("snapshot.touchstrip: AFTERTOUCH SETTING lists each place's RELEASE; encoders 3 and 4 set it",
          "[snapshot][aftertouch]")
{
    using Kind = hal::ControlEvent::Kind;
    namespace ts = gui::screens::touchstrip;
    static ts::TouchStripView view {};
    view.user[ts::kAftertouchMappingBank][0] = {"track.pan", "MIXER \xE2\x80\xBA PAN"};
    snapshot::ShellFixture fx;
    fx.views[std::string(ts::kTouchStripView)] = &view;
    const std::uint16_t place0 = ts::kAftertouchMappingBank * ts::kPlaces;
    fx.values.set("ribbon.atPlaceRelease", place0, 5); // 100 ms
    REQUIRE(fx.shell->open("utility.aftertouch"));
    const auto texts = [&] {
        std::vector<std::string> out;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };
    const auto has = [](const std::vector<std::string>& all, std::string_view t) {
        return std::find(all.begin(), all.end(), t) != all.end();
    };
    auto shown = texts();
    CHECK(has(shown, "RELEASE"));
    CHECK(has(shown, "100 ms"));
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = -5}, fx.now); // → PROJECT
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob4, .value = 3}, fx.now);  // → 25 ms
    shown = texts();
    CHECK(fx.values.get("ribbon.atPlaceRelease", place0) == 0.0f);
    CHECK(fx.values.get("ribbon.atRelease", 0) == 3.0f);
    CHECK(has(shown, "PROJECT"));
    CHECK(has(shown, "25 ms")); // the knob strip's AT RELEASE column
}
