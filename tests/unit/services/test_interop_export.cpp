// The stock exporter: an unedited import exports to the original tree exactly; edits survive export → import while
// everything else of the original (unknown properties and nodes, locks in slots freesp16 does not know, clamped
// values) stays; a project made in freesp16 exports a complete observed-schema tree that imports back the same.
// The property test of plan §11.4: import(export(import(x))) == import(x).
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include "InteropCompare.h"
#include "InteropFixtures.h"
#include "params/MidiFx.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/store/Cbor.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdio>
#include <set>

using namespace services::interop::sp16;
using model::LockSlot;
using interop_test::firstDiff;
using interop_test::sameProject;

namespace
{
constexpr const char* kFixtures[] = {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"};

Node treeOf(const interop_test::Generated& g)
{
    auto t = readContainer(interop_test::bytesOf(g.prj));
    REQUIRE(t);
    return std::move(t.value());
}

std::unique_ptr<model::Project> importOf(const Node& tree)
{
    auto r = importTree(tree);
    REQUIRE(r);
    return std::move(r.value().project);
}

Exported exportOf(const model::Project& p, const Node* original)
{
    auto r = exportTree(p, original);
    INFO((r ? std::string() : r.error().message));
    REQUIRE(r);
    return std::move(r.value());
}

const Node* child(const Node& n, std::string_view type)
{
    for (const auto& c : n.children)
        if (c.type == type)
            return &c;
    return nullptr;
}
} // namespace

TEST_CASE("export: an unedited import gives back the original tree, for every fixture", "[services][interop]")
{
    for (const char* name : kFixtures)
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto tree = treeOf(g);
        const auto p = importOf(tree);
        const auto e = exportOf(*p, &tree);
        const auto diff = firstDiff(tree, e.tree);
        INFO(diff);
        CHECK(diff.empty());
        if (std::getenv("EXPORT_REPORT") != nullptr)
            std::printf("── %s\n%s", name, e.report.toText().c_str());
    }
}

TEST_CASE("export: import(export(import(x))) == import(x) (and the same bytes again)", "[services][interop]")
{
    for (const char* name : kFixtures)
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto tree = treeOf(g);
        const auto p = importOf(tree);
        const auto e = exportOf(*p, &tree);
        const auto again = importOf(e.tree);
        sameProject(*p, *again);
        const auto e2 = exportOf(*again, &e.tree);
        CHECK(writeContainer(e2.tree) == writeContainer(e.tree));
    }
}

TEST_CASE("export: edits survive; unknown properties, nodes and lock slots of the original stay", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto tree = treeOf(g);
    auto p = importOf(tree);
    auto& sc = p->scenes[0];
    p->settings.tempo = 97.5;
    p->settings.swing = 60;
    sc.name = "EDIT";
    sc.tracks[0].volume = 77;
    sc.tracks[0].chokeGroup = 0;
    sc.tracks[0].playback.loop = false;
    sc.tracks[0].insertFx[0].type = model::EffectType::MultiModeFilter;
    sc.tracks[0].insertFx[0].type1 = 2;
    sc.tracks[0].insertFx[0].params[0] = 0.75;
    sc.tracks[4].type = model::TrackType::As1; // a sample track becomes AS-1
    sc.tracks[4].midi.notes[0] = 36;
    sc.tracks[4].midi.length = 2.5;
    auto& pat = sc.patterns[0];
    pat.cells[0][9].trig = model::Trig::Half;
    pat.setLock({9, 0, LockSlot::Pitch, -5.0, model::LockChange::Revert});
    pat.setLock({9, 0, LockSlot::Start, 3'000'000.0, model::LockChange::Revert}); // a high part
    pat.setLock({9, 0, LockSlot::Fx1P2, 1048576.0 / kValueFull, model::LockChange::Revert}); // a 22-bit step
    pat.cells[4][0].trig = model::Trig::Full;
    pat.setLock({0, 4, LockSlot::MidiVelocity, 90.0, model::LockChange::Revert});
    pat.setLock({0, 4, LockSlot::MidiNote, 40.0, model::LockChange::Revert});
    pat.clearLock(4, 0, LockSlot::Volume); // the fixture's step 5 lock

    const auto e = exportOf(*p, &tree);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);
    CHECK(q->scenes[0].tracks[4].type == model::TrackType::As1);
    const auto* velocity = q->scenes[0].patterns[0].lock(0, 4, LockSlot::MidiVelocity);
    REQUIRE(velocity != nullptr);
    CHECK(velocity->value == 90.0);
    CHECK(q->scenes[0].tracks[0].chokeGroup == 0);

    // Kept from the original: the unknown property and node, the clamped monitor volume, the unknown track mode.
    const auto* scene0 = child(e.tree, "SceneData0");
    REQUIRE(scene0 != nullptr);
    const auto* t6 = child(*scene0, "TrackData5");
    REQUIRE(t6 != nullptr);
    REQUIRE(t6->prop("futureField") != nullptr);
    CHECK(t6->prop("futureField")->i == 123456789012);
    CHECK(child(e.tree, "MysteryData") != nullptr);
    REQUIRE(e.tree.prop("monitorVolume") != nullptr);
    CHECK(e.tree.prop("monitorVolume")->i == 300);
    const auto* t2 = child(*scene0, "TrackData1");
    REQUIRE(t2 != nullptr);
    CHECK(t2->prop("trackMode")->s == "Granular");
    // The edited track 1 kept its property spelling and order; the edited value is there.
    const auto* t1 = child(*scene0, "TrackData0");
    REQUIRE(t1 != nullptr);
    CHECK(t1->prop("volume")->i == 77);
    CHECK(t1->prop("chokeGroup")->i == -1);
    // Locks in slots freesp16 does not know survive an edited pattern: the fixture's step 7 slot 16 word (a
    // high part without a low one on a sample track).
    const auto* pd = child(*scene0, "PatternData0");
    REQUIRE(pd != nullptr);
    const auto recs = decodeSteps(pd->prop("Steps")->bin);
    REQUIRE(recs);
    const auto& r7 = recs.value()[recordIndex(6, 2)];
    CHECK_FALSE(r7.slots[16].empty);
    CHECK(r7.slots[16].value22 == 3);
    // The Start lock's high part.
    const auto& r10 = recs.value()[recordIndex(9, 0)];
    CHECK(r10.slots[1].value22 == 3'000'000 % kFrameBase);
    CHECK(r10.slots[16].value22 == 3'000'000 / kFrameBase);
    CHECK(r10.typeFlags == 11);
}

TEST_CASE("export: a project made in freesp16 gives a complete observed-schema tree", "[services][interop]")
{
    auto p = model::newProject();
    auto& sc = p->scenes[2];
    sc.name = "NEW";
    sc.bpm = 133.0;
    sc.tracks[1].type = model::TrackType::Midi;
    sc.tracks[1].midi.program = 0; // a real program, not OFF (I5)
    sc.tracks[1].midi.cc2[3] = {12, 99, true, {}};
    sc.tracks[1].midiScale.degreeOffset = 4;
    sc.tracks[1].chokeGroup = 8;
    sc.tracks[2].type = model::TrackType::Thru;
    sc.tracks[3].lfo.destination = "fx1.p2";
    sc.tracks[3].insertFx[0].type = model::EffectType::Phaser;
    sc.tracks[5].ampEnv.hold = 1.0;
    sc.tracks[5].ampEnv.release = 64.0 / 128.0;
    sc.tracks[6].insertFx[1].type = model::EffectType::Ducker;
    sc.tracks[6].insertFx[1].type1 = 4;
    sc.routing.fxMode = model::FxMode::Send;
    sc.tracks[7].output = model::OutputAssign::Out56;
    auto& pat = sc.patterns[3];
    pat.length = 32;
    pat.trackMutes[2] = true;
    pat.cells[1][0].trig = model::Trig::Full;
    pat.cells[1][0].velocity = 64; // native trigger velocity becomes a stock velocity lock
    pat.cells[1][2].trig = model::Trig::Full;
    pat.setLock({2, 1, LockSlot::MidiVelocity, 0.0, model::LockChange::Revert});
    pat.setLock({0, 1, LockSlot::Cc2P4, 101.0, model::LockChange::Revert});
    pat.setLock({0, 1, LockSlot::MidiLength, 1.5, model::LockChange::Revert});
    pat.cells[0][4].trig = model::Trig::Param;
    pat.setLock({4, 0, LockSlot::Attack, 30.0, model::LockChange::Revert});
    pat.setLock({4, 0, LockSlot::Release, 128.0, model::LockChange::Revert});
    p->settings.patternQuantize = model::QuantizeUnit::Bar;
    p->midi.output.channels[0] = 10;
    p->ribbon.user[0][2].top = 0.5;

    const auto e = exportOf(*p, nullptr);
    INFO(e.report.toText());
    CHECK(e.report.items().empty());
    const auto q = importOf(e.tree);
    pat.cells[1][0].velocity = 127;
    pat.setLock({0, 1, LockSlot::MidiVelocity, 64.0, model::LockChange::Revert});
    sameProject(*p, *q);
    CHECK(q->scenes[2].tracks[1].midi.program == 0);

    pat.clearLock(0, 1, LockSlot::MidiVelocity);
    const auto cleared = importOf(exportOf(*p, &e.tree).tree);
    CHECK(cleared->scenes[2].patterns[3].lock(0, 1, LockSlot::MidiVelocity) == nullptr);

    // Every node and property a real file has (the generator's observed schema), on every track of every scene.
    INTEROP_FIXTURE(g, "observed");
    const auto real = treeOf(g);
    const auto* realScene = child(real, "SceneData15");
    const auto* ourScene = child(e.tree, "SceneData15");
    REQUIRE(realScene != nullptr);
    REQUIRE(ourScene != nullptr);
    std::function<void(const Node&, const Node&, const std::string&)> covers =
        [&](const Node& a, const Node& b, const std::string& w)
    {
        for (const auto& [k, v] : a.props)
        {
            INFO(w << "." << k);
            CHECK(b.prop(k) != nullptr);
        }
        for (const auto& c : a.children)
        {
            INFO(w << " › " << c.type);
            const auto* d = child(b, c.type);
            CHECK(d != nullptr);
            if (d != nullptr)
                covers(c, *d, w + " › " + c.type);
        }
    };
    covers(*realScene, *ourScene, "SceneData15");
    for (const char* node : {"ArrangementData0", "RibbonData", "MidiSettingData"})
    {
        INFO(node);
        REQUIRE(child(real, node) != nullptr);
        REQUIRE(child(e.tree, node) != nullptr);
        covers(*child(real, node), *child(e.tree, node), node);
    }
    for (const auto& [k, v] : real.props)
    {
        INFO("ProjectData." << k);
        CHECK(e.tree.prop(k) != nullptr);
    }
}

TEST_CASE("export: what the stock cannot hold is reported", "[services][interop]")
{
    auto p = model::newProject();
    auto& t = p->scenes[0].tracks[0];
    t.type = model::TrackType::Plugin;
    t.name = "LEAD";
    t.insertFx[0].type = model::EffectType::VintagePitch;
    t.insertFx[1].type = model::EffectType::Plugin;
    t.ampEnv.hold = 127.0 / 128.0;
    t.lfo.destination = "volume";
    p->scenes[0].tracks[1].playback.sample = "sha256:abc";
    p->samples.push_back({"sha256:abc", "$Lib/a.wav", "a.wav", {}});
    auto& pat = p->scenes[0].patterns[0];
    pat.cells[2][0] = {model::Trig::Full, 80, 3, 0};
    pat.setLock({0, 2, LockSlot::LfoSpeed, 10.0, model::LockChange::Revert});
    pat.setLock({0, 2, LockSlot::Volume, 10.0, model::LockChange::Glide});
    p->arrangement.sections.push_back({});
    p->midiLearn.push_back({});

    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    for (const char* rule :
         {"no stock counterpart", "the stock has no track names", "freesp16's own effect", "a hosted CLAP effect",
          "the stock has 127 steps", "no stock destination id", "sample not on the stock disk",
          "no stock slot for this parameter", "value-change field", "per-step velocity", "freesp16's own step settings",
          "MIDI learn"})
    {
        INFO(rule);
        CHECK(text.find(rule) != std::string::npos);
    }

    // The counts are what the file holds, in the importer's terms; a re-import counts the same.
    const auto& n = e.report.counts;
    CHECK(e.report.headline().starts_with("Exported 16 scenes, 256 tracks"));
    CHECK(e.report.toJson().find("\"direction\": \"export\"") != std::string::npos);
    CHECK(n.steps == 1);
    CHECK(n.locks == 1);
    CHECK(n.droppedLocks == 1);
    CHECK(n.samples == 1);
    CHECK(n.samplesMissing == 1);
    const auto again = importTree(e.tree).value();
    const auto& m = again.report.counts;
    CHECK(m.scenes == n.scenes);
    CHECK(m.tracks == n.tracks);
    CHECK(m.sampleTracks == n.sampleTracks + 1); // the PLUGIN track is written as a sample track
    CHECK(m.patterns == n.patterns);
    CHECK(m.steps == n.steps);
    CHECK(m.locks == n.locks);
    CHECK_FALSE(again.report.exported);
}

TEST_CASE("export: native effects are written as Off and reported by name", "[services][interop]")
{
    auto p = model::newProject();
    const model::EffectType ours[] = {model::EffectType::RingMod,   model::EffectType::Tremolo,
                                      model::EffectType::AutoPan,   model::EffectType::AutoWah,
                                      model::EffectType::Limiter,   model::EffectType::ChannelEq,
                                      model::EffectType::Transient, model::EffectType::TapeEcho,
                                      model::EffectType::ParametricEqFour, model::EffectType::AnalogFilterControl};
    for (std::size_t i = 0; i < std::size(ours); ++i)
        p->scenes[0].tracks[i].insertFx[i % 2].type = ours[i];
    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    for (const char* name :
         {"RING MOD", "TREMOLO", "AUTO PAN", "AUTO WAH", "LIMITER", "CHANNEL EQ", "TRANSIENT", "TAPE ECHO", "PARAMETRIC EQ", "ANALOG FILTER CTRL"})
    {
        INFO(name);
        CHECK(text.find(name) != std::string::npos);
    }
    CHECK(text.find("an SP-16 APP effect") != std::string::npos);
    const auto again = importTree(e.tree).value();
    for (std::size_t i = 0; i < std::size(ours); ++i)
        CHECK(again.project->scenes[0].tracks[i].insertFx[i % 2].type == model::EffectType::Off);
}

TEST_CASE("export: arranger rows round trip with scene, pattern, repeats and fixed BPM", "[services][interop][arranger-interop]")
{
    auto p = model::newProject();
    p->settings.playArrangement = true;
    p->arrangement.sections = {{7, 5, 4, 133.5}, {2, 4, 1, {}}, {15, 15, 32, 220}};
    const auto first = exportOf(*p, nullptr);
    const auto decoded = importTree(first.tree).value();
    CHECK(decoded.project->settings.playArrangement);
    CHECK(decoded.project->arrangement == p->arrangement);
    const auto again = exportOf(*decoded.project, &first.tree);
    const auto* a = child(first.tree, "ArrangementData0");
    const auto* b = child(again.tree, "ArrangementData0");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(*a == *b);
}

TEST_CASE("export: stock length distinguishes empty arrangements from an authored first row",
          "[services][interop][arranger-interop]")
{
    const auto p = model::newProject();
    REQUIRE(p->arrangement.sections.empty());
    const auto exported = exportOf(*p, nullptr);
    const auto* arrangement = child(exported.tree, "ArrangementData0");
    REQUIRE(arrangement != nullptr);
    REQUIRE(arrangement->prop("length") != nullptr);
    CHECK(arrangement->prop("length")->i == 0);
    REQUIRE(arrangement->prop("Sections") != nullptr);
    const auto rows = decodeSections(arrangement->prop("Sections")->bin);
    REQUIRE(rows);
    REQUIRE_FALSE(rows.value().empty());
    CHECK(rows.value().front().isDefault());
    CHECK(importOf(exported.tree)->arrangement.sections.empty());

    p->settings.playArrangement = true;
    const auto playing = exportOf(*p, nullptr);
    const auto reopened = importOf(playing.tree);
    CHECK(reopened->arrangement.sections.empty());

    p->settings.playArrangement = false;
    p->arrangement.sections.push_back({});
    const auto deck = exportOf(*p, nullptr);
    const auto* oneRow = child(deck.tree, "ArrangementData0");
    REQUIRE(oneRow != nullptr);
    REQUIRE(oneRow->prop("length") != nullptr);
    CHECK(oneRow->prop("length")->i == 1);
    const auto imported = importOf(deck.tree);
    CHECK_FALSE(imported->settings.playArrangement);
    CHECK(imported->arrangement == p->arrangement);
}

TEST_CASE("stock project sidecar restores extra settings without changing stock fields", "[services][interop][sp16x]")
{
    auto source = model::newProject();
    auto& track = source->scenes[0].tracks[0];
    track.pan = 12;
    track.name = "Drum Top";
    track.send.postFader = true;
    track.slices.gridStart = 120;
    source->settings.swing = 63;
    source->scenes[0].patterns[0].xfadeB[0] = true;
    track.insertFx[2].type = model::EffectType::TapeEcho;
    track.lfo.envelopeDestination = "fx3.p1";
    track.lfo.envelopeDepth = 31;
    track.lfo.sync = true;
    track.lfo.speed = 129;
    source->settings.masterKey = 9;
    source->settings.sendIntoMaster = true;
    source->scenes[1].stockEnvelopeTiming = true;
    source->scenes[0].patterns[0].setLock({0, 0, model::LockSlot::Fx3P1, 0.75});
    source->scenes[0].patterns[0].setLock({1, 0, model::LockSlot::LfoSpeed, 128});
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("long LFO divisions") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    REQUIRE_FALSE(extra.value().empty());
    auto package = packTree(stock.tree, "EXTRAS", {});
    REQUIRE(package);
    package.value().projectSidecar = std::move(extra.value());
    auto zip = writePackage(package.value());
    REQUIRE(zip);
    auto reread = readPackage(zip.value());
    REQUIRE(reread);
    CHECK(reread.value().files.empty());
    auto& archived = reread.value();
    auto project = importOf(archived.project);
    CHECK(project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
    CHECK(project->scenes[0].tracks[0].lfo.speed == 0);
    CHECK(project->settings.swing == 63);
    CHECK(project->scenes[0].tracks[0].name.empty());
    CHECK_FALSE(project->scenes[0].patterns[0].xfadeB[0]);
    REQUIRE(restoreProjectSidecar(archived.projectSidecar, archived.project, *project));
    CHECK(project->scenes[0].tracks[0].name == "Drum Top");
    CHECK(project->scenes[0].patterns[0].xfadeB[0]);
    CHECK(project->scenes[0].tracks[0].lfo.speed == 129);
    const auto* speedLock = project->scenes[0].patterns[0].lock(1, 0, model::LockSlot::LfoSpeed);
    REQUIRE(speedLock != nullptr);
    CHECK(speedLock->value == 128);
    CHECK(project->scenes[0].tracks[0].pan == 12);
    CHECK(project->scenes[0].tracks[0].insertFx[2] == track.insertFx[2]);
    CHECK(project->scenes[0].tracks[0].lfo.envelopeDepth == 31);
    CHECK(project->settings.masterKey == 9);
    CHECK(project->settings.sendIntoMaster);
    CHECK(project->scenes[0].tracks[0].send.postFader);
    CHECK(project->scenes[0].tracks[0].slices.gridStart == 120);
    CHECK_FALSE(project->stockEnvelopeTiming(0));
    CHECK(project->stockEnvelopeTiming(1));
    REQUIRE(project->scenes[0].patterns[0].lock(0, 0, model::LockSlot::Fx3P1) != nullptr);

    track.pan = 42;
    auto changed = exportOf(*source, nullptr);
    auto other = importOf(changed.tree);
    CHECK_FALSE(restoreProjectSidecar(archived.projectSidecar, changed.tree, *other));
    CHECK(other->scenes[0].tracks[0].pan == 42);
    CHECK(other->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
}

TEST_CASE("stock project sidecar: a TIME STRETCH GRAIN track exports as OFF and comes back GRAIN",
          "[services][interop][sp16x][grain]")
{
    auto source = model::newProject();
    auto& track = source->scenes[0].tracks[3];
    track.playback.stretch = model::StretchMode::Grain;
    track.playback.grain = {5, -20, 90, 12, 70, 33};
    track.lfo.destination = "playback.grain.density";
    source->scenes[0].patterns[0].setLock({2, 3, model::LockSlot::GrainSize, 100});   // slot 63
    source->scenes[0].patterns[0].setLock({2, 3, model::LockSlot::GrainSpray, 7});    // slot 65
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("TIME STRETCH GRAIN") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto package = packTree(stock.tree, "GRAIN", {});
    REQUIRE(package);
    package.value().projectSidecar = std::move(extra.value());
    auto zip = writePackage(package.value());
    REQUIRE(zip);
    auto reread = readPackage(zip.value());
    REQUIRE(reread);
    auto& archived = reread.value();
    auto project = importOf(archived.project);
    // The stock file alone: OFF, the knobs at their defaults, no GRAIN lock.
    CHECK(project->scenes[0].tracks[3].playback.stretch == model::StretchMode::Off);
    CHECK(project->scenes[0].tracks[3].playback.grain == model::Track {}.playback.grain);
    CHECK(project->scenes[0].patterns[0].lock(2, 3, model::LockSlot::GrainSize) == nullptr);
    REQUIRE(restoreProjectSidecar(archived.projectSidecar, archived.project, *project));
    CHECK(project->scenes[0].tracks[3].playback.stretch == model::StretchMode::Grain);
    CHECK(project->scenes[0].tracks[3].playback.grain == track.playback.grain);
    CHECK(project->scenes[0].tracks[3].lfo.destination == "playback.grain.density");
    const auto* size = project->scenes[0].patterns[0].lock(2, 3, model::LockSlot::GrainSize);
    REQUIRE(size != nullptr);
    CHECK(size->value == 100);
    REQUIRE(project->scenes[0].patterns[0].lock(2, 3, model::LockSlot::GrainSpray) != nullptr);
    // Other tracks keep OFF.
    CHECK(project->scenes[0].tracks[2].playback.stretch == model::StretchMode::Off);
}

TEST_CASE("stock project sidecar: a TIME STRETCH WAVE track exports as OFF and comes back WAVE",
          "[services][interop][sp16x][wave]")
{
    auto source = model::newProject();
    auto& track = source->scenes[0].tracks[6];
    track.playback.stretch = model::StretchMode::Wave;
    track.playback.wave = {40, 10, 2, 64, 30, 90};
    track.lfo.destination = "playback.wave.morph";
    source->scenes[0].patterns[0].setLock({4, 6, model::LockSlot::WavePosition, 99});
    source->scenes[0].patterns[0].setLock({4, 6, model::LockSlot::WaveDetune, 5});
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("TIME STRETCH WAVE") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto package = packTree(stock.tree, "WAVE", {});
    REQUIRE(package);
    package.value().projectSidecar = std::move(extra.value());
    auto zip = writePackage(package.value());
    REQUIRE(zip);
    auto reread = readPackage(zip.value());
    REQUIRE(reread);
    auto& archived = reread.value();
    auto project = importOf(archived.project);
    // The stock file alone: OFF, the knobs at their defaults, no WAVE lock.
    CHECK(project->scenes[0].tracks[6].playback.stretch == model::StretchMode::Off);
    CHECK(project->scenes[0].tracks[6].playback.wave == model::Track {}.playback.wave);
    CHECK(project->scenes[0].patterns[0].lock(4, 6, model::LockSlot::WavePosition) == nullptr);
    REQUIRE(restoreProjectSidecar(archived.projectSidecar, archived.project, *project));
    CHECK(project->scenes[0].tracks[6].playback.stretch == model::StretchMode::Wave);
    CHECK(project->scenes[0].tracks[6].playback.wave == track.playback.wave);
    CHECK(project->scenes[0].tracks[6].lfo.destination == "playback.wave.morph");
    const auto* position = project->scenes[0].patterns[0].lock(4, 6, model::LockSlot::WavePosition);
    REQUIRE(position != nullptr);
    CHECK(position->value == 99);
    REQUIRE(project->scenes[0].patterns[0].lock(4, 6, model::LockSlot::WaveDetune) != nullptr);
    CHECK(project->scenes[0].tracks[5].playback.stretch == model::StretchMode::Off);
}

TEST_CASE("stock project sidecar keeps the step chance: the track PROBABILITY and its step locks",
          "[services][interop][sp16x][chance]")
{
    auto source = model::newProject();
    source->scenes[0].tracks[3].seq.probability = 40;
    source->scenes[2].tracks[0].seq.probability = 0;
    source->scenes[0].patterns[1].setLock({.step = 5, .track = 3, .slot = model::LockSlot::Probability, .value = 75});
    auto stock = exportOf(*source, nullptr);
    auto project = importOf(stock.tree);
    CHECK(project->scenes[0].tracks[3].seq.probability == 100); // the stock file has no chance
    CHECK(project->scenes[0].patterns[1].lock(5, 3, model::LockSlot::Probability) == nullptr);
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    CHECK(project->scenes[0].tracks[3].seq.probability == 40);
    CHECK(project->scenes[2].tracks[0].seq.probability == 0);
    CHECK(project->scenes[0].tracks[0].seq.probability == 100);
    const auto* lock = project->scenes[0].patterns[1].lock(5, 3, model::LockSlot::Probability);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 75);
}

TEST_CASE("export: third inserts and incompatible bus effects are reported", "[services][interop][fx3]")
{
    auto p = model::newProject();
    auto& scene = p->scenes[0];
    scene.tracks[0].insertFx[0].type = model::EffectType::Chorus;
    scene.tracks[0].insertFx[2].type = model::EffectType::TapeEcho;
    scene.sendFx.type = model::EffectType::InsertDelay;
    scene.masterFx.type = model::EffectType::Ducker;
    const auto e = exportOf(*p, nullptr);
    const auto report = e.report.toText();
    CHECK(report.find("FX3") != std::string::npos);
    CHECK(report.find("TRACK DELAY") != std::string::npos);
    CHECK(report.find("DUCKER") != std::string::npos);
    const auto decoded = importTree(e.tree).value();
    CHECK(decoded.project->scenes[0].tracks[0].insertFx[0].type == model::EffectType::Chorus);
    CHECK(decoded.project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
    CHECK(decoded.project->scenes[0].sendFx.type == model::EffectType::Off);
    CHECK(decoded.project->scenes[0].masterFx.type == model::EffectType::Off);
}

TEST_CASE("export: a version 1 original is written as version 3 (reported), its content the same", "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    auto tree = treeOf(g);
    interop_test::toVersion1(tree);
    const auto p = importOf(tree);
    const auto e = exportOf(*p, &tree);
    INFO(e.report.toText());
    CHECK(e.report.count(Severity::Approx) == 1);
    REQUIRE(e.tree.prop("versionNo") != nullptr);
    CHECK(e.tree.prop("versionNo")->i == 3);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);
    CHECK(q->origin.sourceVersion == 3);
}

TEST_CASE("export: every envelope time and envelope lock comes back exactly (but HOLD / RELEASE 127)",
          "[services][interop]")
{
    auto p = model::newProject();
    // 128 values, one per track over 8 scenes; the locks on steps 1–64 of two patterns of scene 1.
    for (int k = 0; k <= 128; ++k)
    {
        auto& t = p->scenes[static_cast<std::size_t>(k / base::kTracks % base::kScenes)]
                      .tracks[static_cast<std::size_t>(k % base::kTracks)];
        t.ampEnv.attack = std::min(k, 127) / 127.0;
        t.ampEnv.hold = k == 127 ? 0.5 : k / 128.0;
        t.ampEnv.release = k == 127 ? 0.25 : k / 128.0;
        auto& pat = p->scenes[0].patterns[static_cast<std::size_t>(k / base::kStepsPerPattern)];
        const auto step = static_cast<std::uint8_t>(k % base::kStepsPerPattern);
        pat.cells[0][step].trig = model::Trig::Full;
        pat.setLock({step, 0, LockSlot::Attack, static_cast<double>(std::min(k, 127)), model::LockChange::Revert});
        if (k != 127)
        {
            pat.setLock({step, 0, LockSlot::Hold, static_cast<double>(k), model::LockChange::Revert});
            pat.setLock({step, 0, LockSlot::Release, static_cast<double>(k), model::LockChange::Revert});
        }
    }
    const auto e = exportOf(*p, nullptr);
    INFO(e.report.toText());
    CHECK(e.report.count(Severity::Approx) == 0);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);

    auto r = model::newProject();
    r->scenes[0].tracks[0].ampEnv.hold = 127.0 / 128.0;
    r->scenes[0].tracks[0].ampEnv.release = 127.0 / 128.0;
    r->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
    r->scenes[0].patterns[0].setLock({0, 0, LockSlot::Hold, 127.0, model::LockChange::Revert});
    const auto e2 = exportOf(*r, nullptr);
    INFO(e2.report.toText());
    CHECK(e2.report.count(Severity::Approx) == 3);
    const auto q2 = importOf(e2.tree);
    CHECK(q2->scenes[0].tracks[0].ampEnv.hold == 126.0 / 128.0);
    CHECK(q2->scenes[0].patterns[0].lock(0, 0, LockSlot::Hold)->value == 126.0);
}

TEST_CASE("export: a deleted step whose record named another position is written empty", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto tree = treeOf(g);
    auto p = importOf(tree);
    // full.json: scene 1 pattern 1, step 8 of track 4 holds a record naming track 9, step 40.
    auto& cell = p->scenes[0].patterns[0].cells[3][7];
    REQUIRE(cell.trig == model::Trig::Full);
    cell.trig = model::Trig::Off;
    const auto e = exportOf(*p, &tree);
    const auto* scene = child(e.tree, "SceneData0");
    REQUIRE(scene != nullptr);
    const auto* pattern = child(*scene, "PatternData0");
    REQUIRE(pattern != nullptr);
    const auto recs = decodeSteps(pattern->prop("Steps")->bin);
    REQUIRE(recs);
    const auto& rec = recs.value()[recordIndex(7, 3)];
    CHECK_FALSE(rec.programmed());
    CHECK_FALSE(rec.hasLocks());
    CHECK(rec.trigger == StepRecord::emptyRecord().trigger);
    CHECK(rec.value2 == StepRecord::emptyRecord().value2);
    CHECK(importOf(e.tree)->scenes[0].patterns[0].cells[3][7].trig == model::Trig::Off);
}


TEST_CASE("Tristan sidecar restores matching units after a stock edit", "[tristan-sidecar]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"sceneIndex", Var::ofInt(5)}},
        {Node {"SceneData0", {}, {} }}};
    for (int i = 0; i < 2; ++i)
    {
        const auto id = std::to_string(i);
        Node playback {"PlaybackData", {{"audioSourceUrl", Var::ofString("$Int0/%Smp/voice" + id + ".wav")}}, {}};
        stock.children[0].children.push_back({"TrackData" + id, {{"pan", Var::ofInt(10 + i)}}, {std::move(playback)}});
    }
    const auto unit = [](std::string_view name, std::string_view hash) {
        return Node {"U", {{"n", Var::ofString(std::string(name))}, {"h", Var::ofString(std::string(hash))}}, {}};
    };
    const auto fx = [](std::string track) {
        return Node {"N", {{"p", Var::ofString("SceneData0/" + track)}, {"at", Var::ofInt(1)}},
                      {Node {"InsertFx2", {{"effectType", Var::ofString("TapeEcho")}}, {}}}};
    };
    // Canonical version 1 wire fingerprints for the four unmodified units.
    Node sc {"Sp16xSidecar", {{"v", Var::ofInt(1)}},
             {{"Fp", {}, {unit("", "2628cbc2939935d1"), unit("SceneData0", "adbf74e0d69623c9"),
                           unit("SceneData0/TrackData0", "2c8a5bc3b19acbd6"), unit("SceneData0/TrackData1", "2241e6b6e10466d9")}},
              {"Ex", {}, {fx("TrackData0"), fx("TrackData1"),
                            {"P", {{"p", Var::ofString("")}, {"k", Var::ofString("masterKey")},
                                   {"v", Var::ofString("8B")}}, {}}}}}};
    const auto bytes = writeContainer(sc);
    auto project = importOf(stock);
    REQUIRE(restoreProjectSidecar(bytes, stock, *project));
    CHECK(project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::TapeEcho);
    CHECK(project->scenes[0].tracks[1].insertFx[2].type == model::EffectType::TapeEcho);

    CHECK(project->settings.masterKey == 16);
    stock.children[0].children[0].props[0].second = Var::ofInt(43);
    stock.props.emplace_back("projectBpm", Var::ofInt(135));
    auto edited = importOf(stock);
    REQUIRE(restoreProjectSidecar(bytes, stock, *edited));
    CHECK(edited->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
    CHECK(edited->scenes[0].tracks[1].insertFx[2].type == model::EffectType::TapeEcho);
    CHECK(edited->scenes[0].tracks[0].pan == 43);
    CHECK(edited->settings.tempo == 135);
    CHECK(edited->settings.masterKey == 16);

    stock.children[0].children[1].props[0].second = Var::ofInt(42);
    auto unrelated = importOf(stock);
    CHECK_FALSE(restoreProjectSidecar(bytes, stock, *unrelated));
    CHECK(unrelated->scenes[0].tracks[1].insertFx[2].type == model::EffectType::Off);
}

TEST_CASE("Tristan mixer and supported recorded motion import together", "[tristan-sidecar]")
{
    // One disabled volume lane on track 1, with a value of 100 at step position 2.
    const unsigned char wire[] = {'M', 1, 0x80, 30, 0, 0, 0, 1, 0, 16, 0, 1, 0, 0, 0, 0xc8, 0x42};
    const auto bytes = std::as_bytes(std::span(wire));
    Node stock {"ProjectData", {{"sp16BusFx", Var::ofString("BOTH")}}, {
        {"SceneData0", {}, {
            {"TrackData0", {}, {{"SendData", {{"sp16SendMode", Var::ofString("POST")}}, {}}}},
            {"PatternData0", {{"sp16appMotion", Var::ofBinary({bytes.begin(), bytes.end()})}}, {}}
        }}
    }};
    auto p = importOf(stock);
    p->scenes[0].routing.fxMode = model::FxMode::Master;
    CHECK(restoreTristanInline(stock, *p) == 3);
    CHECK(p->settings.sendIntoMaster);
    CHECK(p->scenes[0].routing.fxMode == model::FxMode::Both);
    const auto& tr = p->scenes[0].tracks[0];
    CHECK(tr.send.postFader);
    REQUIRE(tr.motion.size() == 1);
    CHECK(tr.motion.front().param == "track.volume");
    CHECK_FALSE(tr.motion.front().enabled);
    REQUIRE(tr.motion.front().points.size() == 1);
    CHECK(tr.motion.front().points.front().position == 2.0);
    CHECK(tr.motion.front().points.front().value == 100.0);

    auto malformed = stock;
    auto& bin = malformed.children.front().children.back().props.front().second.bin;
    bin.pop_back();
    auto other = importOf(stock);
    CHECK(restoreTristanInline(malformed, *other) == 2);
    CHECK(other->scenes[0].tracks[0].motion.empty());
}

TEST_CASE("Tristan inline envelope and pressure ranges import and round-trip", "[tristan-sidecar]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"RibbonData", {{"modAtDest7", Var::ofInt(31)}, {"modAtBottom7", Var::ofInt(63)},
                         {"modAtTop7", Var::ofInt(-64)}}, {}},
         {"SceneData0", {}, {{"TrackData0", {}, {{"LfoData", {{"ampDecay", Var::ofInt(50)},
                    {"ampSustain", Var::ofInt(70)}, {"atDestination", Var::ofInt(1)}}, {}}}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    CHECK(project->scenes[0].tracks[0].ampEnv.decay == 50);
    CHECK(project->scenes[0].tracks[0].ampEnv.sustain == 70);
    CHECK(project->scenes[0].tracks[0].lfo.useAftertouchMappings);
    CHECK(project->ribbon.aftertouch[7].target == "track.pan");
    CHECK(project->ribbon.aftertouch[7].bottom == 1.0);
    CHECK(project->ribbon.aftertouch[7].top == 0.0);

    auto& pattern = project->scenes[0].patterns[0];
    pattern.setLock({.step = 0, .track = 0, .slot = model::LockSlot::AmpDecay, .value = 88});
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[0].tracks[0].ampEnv == project->scenes[0].tracks[0].ampEnv);
    CHECK(restored->scenes[0].tracks[0].lfo.useAftertouchMappings);
    CHECK(restored->ribbon.aftertouch == project->ribbon.aftertouch);
    CHECK(restored->scenes[0].patterns[0].locks == pattern.locks);
}

TEST_CASE("Tristan inline GRAIN: the flag and the six knobs import; an LFO aimed at a GRAIN knob keeps it",
          "[tristan-sidecar][grain]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"SceneData0", {}, {
            {"TrackData0", {}, {{"LfoData", {{"grainOn", Var::ofInt(3)}, {"grainScatter", Var::ofInt(12)},
                                             {"grainScan", Var::ofInt(-90)}, {"grainSize", Var::ofInt(100)},
                                             {"grainDensity", Var::ofInt(64)}, {"grainSpray", Var::ofInt(300)},
                                             {"destination2", Var::ofInt(39)}}, {}}}},
            {"TrackData1", {}, {{"LfoData", {{"grainOn", Var::ofInt(2)}, {"grainSize", Var::ofInt(7)}}, {}}}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    const auto& t0 = project->scenes[0].tracks[0];
    CHECK(t0.playback.stretch == model::StretchMode::Grain);
    CHECK(t0.playback.grain == std::array<int, model::kGrainKnobs> {12, -64, 100, 64, 127, 0}); // clamped; SPREAD default
    CHECK(t0.lfo.destination2 == "playback.grain.size");
    // Bit 0 clear: the knobs import, the track keeps its stock TIME STRETCH.
    const auto& t1 = project->scenes[0].tracks[1];
    CHECK(t1.playback.stretch == model::StretchMode::Off);
    CHECK(t1.playback.grain[2] == 7);
}

TEST_CASE("Tristan inline WAVE: the flag and the six knobs import; an LFO aimed at a WAVE knob keeps it",
          "[tristan-sidecar][wave]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"SceneData0", {}, {
            {"TrackData0", {}, {{"LfoData", {{"waveOn", Var::ofInt(3)}, {"wavePosition", Var::ofInt(70)},
                                             {"waveScan", Var::ofInt(-90)}, {"waveFrameSize", Var::ofInt(9)},
                                             {"waveDetune", Var::ofInt(20)}, {"waveTone", Var::ofInt(300)},
                                             {"destination2", Var::ofInt(46)}}, {}}}},
            {"TrackData1", {}, {{"LfoData", {{"waveOn", Var::ofInt(2)}, {"waveMorph", Var::ofInt(7)},
                                             {"destination2", Var::ofInt(45)}}, {}}}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) >= 2);
    const auto& t0 = project->scenes[0].tracks[0];
    CHECK(t0.playback.stretch == model::StretchMode::Wave);
    CHECK(t0.playback.wave == std::array<int, model::kWaveKnobs> {70, -64, 5, 127, 20, 127}); // clamped; MORPH default
    CHECK(t0.lfo.destination2 == "playback.wave.morph");
    // Bit 0 clear: the knobs import, the track keeps its stock TIME STRETCH; FRAME SIZE (45) is no LFO target.
    const auto& t1 = project->scenes[0].tracks[1];
    CHECK(t1.playback.stretch == model::StretchMode::Off);
    CHECK(t1.playback.wave[3] == 7);
    CHECK(t1.lfo.destination2.find("playback.wave.") == std::string::npos);
}

TEST_CASE("Tristan inline AT RELEASE imports to the nearest choice and round-trips", "[tristan-sidecar][aftertouch]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"RibbonData", {{"modAtDest2", Var::ofInt(31)}, {"modAtRelease", Var::ofInt(240)},
                         {"modAtRelease2", Var::ofInt(1400)}, {"modAtRelease5", Var::ofInt(0)}}, {}}}};
    auto project = importOf(stock);
    CHECK(project->ribbon.aftertouchRelease == 0); // a stock project alone: AUTO
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    CHECK(project->ribbon.aftertouchRelease == 6);    // 240 ms → 200 ms
    CHECK(project->ribbon.aftertouch[2].release == 11); // 1400 ms → 1.5 s
    CHECK(project->ribbon.aftertouch[5].release == 0);  // 0 = the project's
    CHECK(project->ribbon.aftertouch[2].target == "track.pan");

    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->ribbon.aftertouchRelease == 6);
    CHECK(restored->ribbon.aftertouch == project->ribbon.aftertouch);
}

TEST_CASE("Tristan MIDI mixer preserves unset values, signed pan and disabled CCs", "[tristan-sidecar][midi-mix]")
{
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"Sp16MidiMix", {{"pan", Var::ofInt(-21)}, {"vol", Var::ofInt(0)},
                                           {"ccPan", Var::ofInt(-1)}, {"ccVol", Var::ofInt(11)}}, {}}}},
        {"TrackData1", {}, {}}
    }}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 4);
    const auto& tracks = project->scenes[0].tracks;
    CHECK(tracks[0].midi.mixValue == std::array<int, 3>{0, 43, -1});
    CHECK(tracks[0].midi.mixCc == std::array<int, 3>{11, -1, 91});
    CHECK(tracks[1].midi.mixValue == std::array<int, 3>{-1, -1, -1});
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[0].tracks[0].midi.mixValue == tracks[0].midi.mixValue);
    CHECK(restored->scenes[0].tracks[0].midi.mixCc == tracks[0].midi.mixCc);
}

TEST_CASE("stock project sidecar restores a moved slice 1 start", "[services][interop][sp16x]")
{
    auto source = model::newProject();
    auto& slices = source->scenes[0].tracks[0].slices;
    slices.gridCount = 4;
    slices.grids = {0, 1234}; // slice 1 starts 1234 frames in
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("custom slice grid") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto project = importOf(stock.tree);
    CHECK(project->scenes[0].tracks[0].slices.grids.empty());
    REQUIRE(restoreProjectSidecar(extra.value(), stock.tree, *project));
    CHECK(project->scenes[0].tracks[0].slices == slices);
}

TEST_CASE("POLYMETER: Tristan track loops import; the stock sidecar carries them", "[tristan-sidecar][polymeter]")
{
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"PatternData2", {{"sp16appLength", Var::ofString("12,0,4")}, {"sp16appStart", Var::ofString("0,0,8")},
                          {"sp16appRate", Var::ofString("2,4,1,2,2,2,2,2,2,2,2,2,2,2,2,5")},
                          {"sp16appReset", Var::ofInt(3)}}, {}}
    }}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 1);
    const auto& loops = project->scenes[0].patterns[2].loops;
    CHECK(loops.length[0] == 12);
    CHECK(loops.length[1] == 0);
    CHECK(loops.length[2] == 4);
    CHECK(loops.start[2] == 8);
    CHECK(loops.rate[1] == model::TrackRate::Eighth);
    CHECK(loops.rate[2] == model::TrackRate::SixteenthTriplet);
    CHECK(loops.rate[15] == model::TrackRate::Quarter);
    CHECK(loops.reset == model::PhaseReset::Bars2);
    CHECK(project->scenes[0].patterns[0].loops == model::TrackLoops {}); // untouched patterns keep the defaults

    // The stock export drops them; the sidecar brings them back.
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    auto restored = importOf(stock);
    CHECK(restored->scenes[0].patterns[2].loops == model::TrackLoops {});
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[0].patterns[2].loops == loops);
}

TEST_CASE("FOLLOW ACTIONS: Tristan rules import; the stock sidecar carries them", "[tristan-sidecar][follow]")
{
    const auto packed = [](const model::FollowRule& r) { return Var::ofInt(model::packFollow(r)); };
    model::FollowRule sceneRule {model::FollowAction::Next, 8, 100, 0, true};
    model::FollowRule patternRule {model::FollowAction::Goto, 2, 75, 5, false};
    model::FollowRule bank {model::FollowAction::Goto, 1, 100, 20, false}; // GOTO pattern B5: not here
    std::vector<std::byte> tracks(64);
    const auto putRule = [&tracks](int t, const model::FollowRule& r) {
        const auto u = static_cast<std::uint32_t>(model::packFollow(r));
        for (int b = 0; b < 4; ++b)
            tracks[static_cast<std::size_t>(t * 4 + b)] = static_cast<std::byte>((u >> (8 * b)) & 0xFFu);
    };
    putRule(3, {model::FollowAction::Random, 4, 50, 0, false});
    putRule(4, {model::FollowAction::Stop, 1, 100, 0, false}); // a track has no STOP
    Node stock {"ProjectData", {}, {{"SceneData1", {{"sp16xFollow", packed(sceneRule)}}, {
        {"PatternData2", {{"sp16xFollow", packed(patternRule)}, {"sp16xFollowTracks", Var::ofBinary(tracks)}}, {}},
        {"PatternData3", {{"sp16xFollow", packed(bank)}}, {}}
    }}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 4);
    const auto& scene = project->scenes[1];
    CHECK(scene.follow == sceneRule);
    CHECK(scene.patterns[2].follow == patternRule);
    CHECK(scene.patterns[2].trackFollow[3] == model::FollowRule {model::FollowAction::Random, 4, 50, 0, false});
    CHECK_FALSE(scene.patterns[2].trackFollow[4].on());
    CHECK_FALSE(scene.patterns[3].follow.on());
    CHECK_FALSE(project->scenes[0].follow.on());

    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto restored = importOf(stock);
    CHECK_FALSE(restored->scenes[1].patterns[2].follow.on()); // the stock export drops them
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[1].follow == sceneRule);
    CHECK(restored->scenes[1].patterns[2].follow == patternRule);
    CHECK(restored->scenes[1].patterns[2].trackFollow == scene.patterns[2].trackFollow);
}

TEST_CASE("Tristan MIDI FX and pattern MIDI FX OFF import, and the project sidecar keeps them", "[tristan-sidecar][midi-fx]")
{
    namespace fxp = params::midifx;
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"Sp16MidiFx", {}, {
            {"Slot", {{"index", Var::ofInt(1)}, {"type", Var::ofString("NoteEcho")}, {"p0", Var::ofInt(99)},
                      {"p3", Var::ofInt(-5)}}, {}},
            {"Slot", {{"index", Var::ofInt(0)}, {"type", Var::ofString("Arp")}, {"bBypass", Var::ofInt(1)}}, {}},
            {"Slot", {{"index", Var::ofInt(2)}, {"type", Var::ofString("NoSuchEffect")}}, {}},
            {"Slot", {{"index", Var::ofInt(3)}, {"type", Var::ofString("Gate")}}, {}}}}}},
        {"PatternData0", {{"sp16appMfxOff", Var::ofInt(0x8001)}}, {}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    const auto& fx = project->scenes[0].tracks[0].midiFx;
    CHECK(fx[0].type == static_cast<int>(fxp::Type::Arp));
    CHECK(fx[0].bypass);
    CHECK(fx[0].values == fxp::defaults(fxp::Type::Arp));
    CHECK(fx[1].type == static_cast<int>(fxp::Type::Echo));
    CHECK_FALSE(fx[1].bypass);
    CHECK(fx[1].values[fxp::echo::Repeats] == 16); // clamped to its range
    CHECK(fx[1].values[fxp::echo::Pitch] == -5);
    CHECK(fx[1].values[fxp::echo::Time] == fxp::defaults(fxp::Type::Echo)[fxp::echo::Time]);
    CHECK(fx[2].type == 0); // an unknown effect stays an empty slot
    const auto& off = project->scenes[0].patterns[0].midiFxOff;
    CHECK(off[0]);
    CHECK(off[base::kTracks - 1]);
    CHECK(std::count(off.begin(), off.end(), true) == 2);

    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto plain = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *plain));
    CHECK(plain->scenes[0].tracks[0].midiFx == fx);
    CHECK(plain->scenes[0].patterns[0].midiFxOff == off);
}

TEST_CASE("stock project sidecar: one written before MIDI FX and GRAIN/WAVE leaves SP-16 APP's fields as read",
          "[tristan-sidecar][midi-fx][grain]")
{
    const bool older = GENERATE(false, true);
    CAPTURE(older);
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"Sp16MidiFx", {}, {
            {"Slot", {{"index", Var::ofInt(0)}, {"type", Var::ofString("Arp")}}, {}}}}}},
        {"PatternData0", {{"sp16appMfxOff", Var::ofInt(0x0001)}}, {}}}}}};
    auto exported = importOf(stock); // the sidecar's project: no MIDI FX, GRAIN knobs at their defaults
    exported->scenes[0].tracks[1].seq.probability = 50; // something for the sidecar to carry
    auto sidecar = makeProjectSidecar(*exported, stock);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    if (older)
    {
        auto decoded = services::store::cbor::decode(sidecar.value());
        REQUIRE(decoded);
        decoded.value().set("midiFx", services::store::cbor::Value(false)); // as before the parts existed
        decoded.value().set("grainWave", services::store::cbor::Value(false));
        sidecar = services::store::cbor::encode(decoded.value());
    }
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 2);
    project->scenes[0].tracks[0].playback.grain[0] = exported->scenes[0].tracks[0].playback.grain[0] + 7;
    const auto read = *project;
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *project));
    CHECK(project->scenes[0].tracks[1].seq.probability == 50);
    const auto& t = project->scenes[0].tracks[0];
    CHECK((t.midiFx == read.scenes[0].tracks[0].midiFx) == older);
    CHECK((project->scenes[0].patterns[0].midiFxOff == read.scenes[0].patterns[0].midiFxOff) == older);
    CHECK((t.playback.grain == read.scenes[0].tracks[0].playback.grain) == older);
}

TEST_CASE("lock ends: the stock file reverts LATCH and RING; the project sidecar keeps them on the stock's locks",
          "[services][interop][sp16x][lockend]")
{
    auto source = model::newProject();
    auto& pattern = source->scenes[0].patterns[2];
    pattern.cells[1][0].trig = model::Trig::Full;
    pattern.cells[1][4].trig = model::Trig::Full;
    pattern.setLock({.step = 0, .track = 1, .slot = LockSlot::Volume, .value = 60, .change = model::LockChange::Hold});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx1P2, .value = 0.5, .change = model::LockChange::Ring});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx2P1, .value = 0.25, .change = model::LockChange::Hold});
    pattern.setLock({.step = 0, .track = 1, .slot = LockSlot::Pan, .value = 10});
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("3 LATCH / RING / GLIDE") != std::string::npos);
    auto project = importOf(stock.tree);
    auto& imported = project->scenes[0].patterns[2];
    for (const auto& lock : imported.locks)
        CHECK(lock.change == model::LockChange::Revert); // the stock file has no lock end mode
    REQUIRE(imported.lock(4, 1, LockSlot::Fx2P1) != nullptr);
    imported.clearLock(4, 1, LockSlot::Fx2P1); // a lock the stock file lost stays lost
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    const auto* volume = imported.lock(0, 1, LockSlot::Volume);
    const auto* ring = imported.lock(4, 1, LockSlot::Fx1P2);
    REQUIRE(volume != nullptr);
    REQUIRE(ring != nullptr);
    CHECK(volume->change == model::LockChange::Hold);
    CHECK(volume->value == 60);
    CHECK(ring->change == model::LockChange::Ring);
    CHECK(imported.lock(0, 1, LockSlot::Pan)->change == model::LockChange::Revert);
    CHECK(imported.lock(4, 1, LockSlot::Fx2P1) == nullptr);
}

TEST_CASE("lock ends: SP-16 APP's sp16appLockModes land on the locks read from their words", "[tristan-sidecar][lockend]")
{
    auto source = model::newProject();
    auto& pattern = source->scenes[0].patterns[0];
    pattern.cells[1][2].trig = model::Trig::Full;
    pattern.cells[1][4].trig = model::Trig::Full;
    pattern.setLock({.step = 2, .track = 1, .slot = LockSlot::SendAmount, .value = 90});
    pattern.setLock({.step = 2, .track = 1, .slot = LockSlot::Pitch, .value = 3});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx1P3, .value = 0.5});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx2P1, .value = 0.75});
    auto stock = exportOf(*source, nullptr).tree;
    const auto wordOf = [](LockSlot slot) {
        for (const auto& rule : sampleLockRules())
            if (rule.target == slot)
                return rule.slot + 3; // the record's words 0–2 are the step's own
        return -1;
    };
    REQUIRE(wordOf(LockSlot::SendAmount) > 0);
    REQUIRE(wordOf(LockSlot::Pitch) > 0);
    const auto entry = [](int step, int track, int word, int mode) {
        return static_cast<std::uint32_t>(step << 12 | track << 8 | word << 2 | mode);
    };
    const std::uint32_t entries[] = {
        entry(2, 1, wordOf(LockSlot::SendAmount), 1), // LATCH
        entry(4, 1, 28, 2),                            // FX1 knob 3: RING
        entry(4, 1, 32, 1),                            // FX2 knob 1: LATCH
        entry(2, 1, wordOf(LockSlot::Pitch), 1),       // PITCH has no modes here
        entry(6, 1, 28, 1),                            // no lock on step 7
        entry(2, 1, wordOf(LockSlot::SendAmount), 3),  // not a mode
    };
    std::vector<std::byte> bytes;
    for (const auto e : entries)
        for (int i = 0; i < 4; ++i)
            bytes.push_back(static_cast<std::byte>(e >> (8 * i) & 0xffu));
    auto with = stock;
    Node* scene = nullptr;
    for (auto& c : with.children)
        if (c.type == "SceneData0")
            scene = &c;
    REQUIRE(scene != nullptr);
    Node* target = nullptr;
    for (auto& c : scene->children)
        if (c.type == "PatternData0")
            target = &c;
    REQUIRE(target != nullptr);
    target->props.emplace_back("sp16appLockModes", Var::ofBinary(bytes));

    auto plain = importOf(stock);
    auto project = importOf(with);
    const int base = restoreTristanInline(stock, *plain);
    CHECK(restoreTristanInline(with, *project) == base + 3);
    const auto& p = project->scenes[0].patterns[0];
    CHECK(p.lock(2, 1, LockSlot::SendAmount)->change == model::LockChange::Hold);
    CHECK(p.lock(4, 1, LockSlot::Fx1P3)->change == model::LockChange::Ring);
    CHECK(p.lock(4, 1, LockSlot::Fx2P1)->change == model::LockChange::Hold);
    CHECK(p.lock(2, 1, LockSlot::Pitch)->change == model::LockChange::Revert);
    CHECK(p.lock(6, 1, LockSlot::Fx1P3) == nullptr);

    auto odd = with; // a length that is not whole entries: ignored
    for (auto& c : odd.children)
        if (c.type == "SceneData0")
            for (auto& q : c.children)
                if (q.type == "PatternData0")
                    q.props.back().second.bin.pop_back();
    auto other = importOf(odd);
    CHECK(restoreTristanInline(odd, *other) == base);
}
