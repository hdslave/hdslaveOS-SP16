// UNIVERSAL PROJECT LOADING (services/universal): the writer mark, which app wrote a chunk, each source app's
// conversions and OPEN's import of a bundle from another app's folder. The foreign bundles are written by hand the way
// freesp16 and LiveSP16 write them (their tags, no writer mark).
#include "model/EnvTime.h"
#include "model/LfoLaw.h"
#include "model/Scales.h"
#include "services/store/Bundle.h"
#include "services/universal/RawTree.h"
#include "services/universal/Universal.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
namespace cbor = services::store::cbor;
namespace store = services::store;
namespace u = services::universal;
using cbor::Value;
using services::universal::raw::tag;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "universal" / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void writeBytes(const fs::path& p, const cbor::Bytes& bytes)
{
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

Value map(std::initializer_list<std::pair<int, Value>> entries)
{
    Value v(cbor::Map {});
    for (const auto& [k, x] : entries)
        v.set(k, x);
    return v;
}
Value ints(std::initializer_list<int> values)
{
    cbor::Array a;
    for (const int x : values)
        a.emplace_back(x);
    return Value(std::move(a));
}

// A bundle as another app writes it: the same manifest, no writer mark (unless the chunk is in `marked`).
void writeBundle(const fs::path& dir, const Value& project, const std::map<int, Value>& scenes,
                 const std::set<int>& marked = {})
{
    fs::create_directories(dir);
    cbor::Array entries;
    const auto put = [&](const std::string& file, int schema, const Value& v, bool mark)
    {
        const auto bytes = cbor::encode(v);
        writeBytes(dir / file, bytes);
        Value e = map({{1, Value(file)},
                       {2, Value(schema)},
                       {3, Value(static_cast<unsigned long long>(bytes.size()))},
                       {4, Value(static_cast<unsigned long long>(store::crc32c(bytes)))}});
        if (mark)
        {
            e.set(store::kEntryWriterKey, Value(store::kWriter));
            e.set(store::kEntryWriterRevisionKey, Value(store::kWriterRevision));
        }
        entries.push_back(std::move(e));
    };
    put("project.cbor", store::kProjectSchema, project, marked.contains(-1));
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto it = scenes.find(s);
        put(store::sceneChunkName(s), store::kSceneSchema, it != scenes.end() ? it->second : Value(cbor::Map {}),
            marked.contains(s));
    }
    writeBytes(dir / "manifest.cbor", cbor::encode(map({{1, Value(store::kBundleFormat)},
                                                        {2, Value(store::kBundleSchema)},
                                                        {3, Value("2")},
                                                        {4, Value(std::move(entries))}})));
}

std::vector<Value> manifestEntries(const fs::path& dir)
{
    std::ifstream in(dir / "manifest.cbor", std::ios::binary);
    const std::string s((std::istreambuf_iterator<char>(in)), {});
    const auto bytes = std::as_bytes(std::span(s.data(), s.size()));
    auto v = cbor::decode(bytes);
    REQUIRE(v);
    return v.value().find(4)->asArray();
}

struct Opened
{
    std::unique_ptr<model::Project> project;
    u::Report report;
};
Opened open(const fs::path& dir, std::optional<u::App> hint = std::nullopt)
{
    u::OpenAdapter adapter(hint);
    auto r = store::openBundle(dir, {.threads = 2, .adapter = &adapter});
    REQUIRE(r);
    return {std::move(r.value().project), adapter.report()};
}

// Scene chunk builders: one track, one pattern, an insert.
Value track(int index, Value t) { return map({{tag<&model::Scene::tracks>(), map({{index, std::move(t)}})}}); }
Value withPattern(Value scene, int index, Value pattern)
{
    scene.set(tag<&model::Scene::patterns>(), map({{index, std::move(pattern)}}));
    return scene;
}
Value padScale(int type, int key, int theirArea) // their AREA at their tag 4
{
    return map({{tag<&model::Track::padScale>(),
                 map({{tag<&model::PadScale::type>(), Value(type)},
                      {tag<&model::PadScale::keyShift>(), Value(key)},
                      {4, Value(theirArea)}})}});
}
// A freesp16 TRACK LENGTH (Pattern 7, an array of 16): the shape that says freesp16 wrote the chunk.
Value freesp16Pattern(int track0Length, int patternLength = 16)
{
    std::initializer_list<int> lengths = {track0Length, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    return map({{tag<&model::Pattern::length>(), Value(patternLength)}, {7, ints(lengths)}});
}

constexpr int kIonian = 1;
} // namespace

TEST_CASE("universal: every chunk a save writes carries this app's mark", "[universal][mark]")
{
    const auto dir = scratch("mark");
    auto p = model::newProject();
    REQUIRE(store::saveBundle(*p, dir / "A.sixteen"));
    for (const auto& e : manifestEntries(dir / "A.sixteen"))
    {
        CHECK(store::writtenByThisApp(e));
        CHECK(e.find(store::kEntryWriterRevisionKey)->asInt() == store::kWriterRevision);
    }

    // An unmarked chunk (another app's) is rewritten even by a save that names no dirty chunk.
    writeBundle(dir / "B.sixteen", Value(cbor::Map {}), {{3, track(0, map({}))}}, {-1, 0, 1, 2});
    auto opened = store::openBundle(dir / "B.sixteen");
    REQUIRE(opened);
    REQUIRE(store::saveBundle(*opened.value().project, dir / "B.sixteen", {.dirty = store::Dirty::none()}));
    int marked = 0;
    for (const auto& e : manifestEntries(dir / "B.sixteen"))
        marked += store::writtenByThisApp(e);
    CHECK(marked == 1 + base::kScenes);
}

TEST_CASE("universal: which app wrote a bundle", "[universal][detect]")
{
    const auto dir = scratch("detect");
    SECTION("a freesp16 shape converts every unmarked chunk")
    {
        writeBundle(dir / "F.sixteen", Value(cbor::Map {}), {{0, withPattern(Value(cbor::Map {}), 0, freesp16Pattern(8))}});
        const auto o = open(dir / "F.sixteen");
        CHECK(o.report.source == u::App::Freesp16);
        CHECK(o.report.convertedChunks == 1 + base::kScenes);
        CHECK(o.project->scenes[5].stockEnvelopeTiming == true); // a scene with no shape of its own follows
    }
    SECTION("a LiveSP16 shape")
    {
        const auto slices = map({{tag<&model::Track::slices>(), map({{4, ints({3, -1, 5})}})}});
        writeBundle(dir / "L.sixteen", Value(cbor::Map {}), {{1, track(2, slices)}});
        const auto o = open(dir / "L.sixteen");
        CHECK(o.report.source == u::App::LiveSp16);
        CHECK_FALSE(o.project->scenes[1].tracks[2].slices.padOffset.has_value());
    }
    SECTION("a member only this app writes: an older bundle of this app's, read as it is")
    {
        auto scene = Value(cbor::Map {});
        scene.set(tag<&model::Scene::stockEnvelopeTiming>(), Value(false));
        scene.set(tag<&model::Scene::tracks>(),
                  map({{0, map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}})}})}}));
        writeBundle(dir / "H.sixteen", Value(cbor::Map {}), {{0, scene}});
        const auto o = open(dir / "H.sixteen");
        CHECK(o.report.source == u::App::HdslaveOs);
        CHECK_FALSE(o.report.converted());
        CHECK(o.project->scenes[0].tracks[0].lfo.speed == 64.0);
    }
    SECTION("nothing shows: read as this app's; the folder's hint converts it")
    {
        const auto lfo = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}})}});
        writeBundle(dir / "N.sixteen", Value(cbor::Map {}), {{0, track(0, lfo)}});
        CHECK_FALSE(open(dir / "N.sixteen").report.converted());
        const auto o = open(dir / "N.sixteen", u::App::Freesp16);
        CHECK(o.report.source == u::App::Freesp16);
        CHECK(o.project->scenes[0].tracks[0].lfo.speed == Catch::Approx(38.5));
        CHECK(open(dir / "N.sixteen", u::App::HdslaveOs).report.converted() == false);
    }
    SECTION("this app saved the bundle, another app rewrote one scene since")
    {
        const auto lfo = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)}})}});
        std::set<int> marked {-1};
        for (int s = 1; s < base::kScenes; ++s)
            marked.insert(s);
        writeBundle(dir / "M.sixteen", Value(cbor::Map {}), {{0, track(0, lfo)}, {1, track(0, lfo)}}, marked);
        u::OpenAdapter adapter;
        auto r = store::openBundle(dir / "M.sixteen", {.adapter = &adapter});
        REQUIRE(r);
        CHECK(adapter.chunkSource(0) == u::App::Freesp16Family);
        CHECK(adapter.chunkSource(1) == u::App::HdslaveOs);
        CHECK(adapter.report().convertedChunks == 1);
        CHECK(r.value().project->scenes[0].tracks[0].lfo.speed == Catch::Approx(38.5));
        CHECK(r.value().project->scenes[1].tracks[0].lfo.speed == 64.0);
    }
    SECTION("their member this app keeps unread does not convert a bundle this app saved since")
    {
        auto scene = track(0, padScale(kIonian, 0, -16));
        writeBundle(dir / "C.sixteen", map({{tag<&model::Project::settings>(),
                                             map({{tag<&model::ProjectSettings::masterKey>(), Value(3)}})}}),
                    {{0, scene}});
        CHECK_FALSE(open(dir / "C.sixteen").report.converted());
        writeBundle(dir / "D.sixteen", Value(cbor::Map {}), {{0, scene}});
        CHECK(open(dir / "D.sixteen").report.source == u::App::Freesp16Family);
    }
}

TEST_CASE("universal: SCALE AREA as this app's page and key", "[universal][scale]")
{
    const auto dir = scratch("scale");
    const auto areaOf = [&](int type, int key, int area)
    {
        writeBundle(dir / "S.sixteen", Value(cbor::Map {}), {{0, track(0, padScale(type, key, area))}});
        auto o = open(dir / "S.sixteen", u::App::Freesp16);
        fs::remove_all(dir / "S.sixteen");
        return std::pair(o.project->scenes[0].tracks[0].padScale, o.report);
    };
    const auto theirPads = [](int type, int key, int area)
    {
        std::array<int, base::kPads> t {};
        for (int p = 0; p < base::kPads; ++p)
            t[static_cast<std::size_t>(p)] = model::scales::degreeSemitones(p + area, model::scales::scaleMask(type)) + key;
        return t;
    };
    const auto ourPads = [](const model::PadScale& s)
    {
        std::array<int, base::kPads> t {};
        for (int p = 0; p < base::kPads; ++p)
            t[static_cast<std::size_t>(p)] =
                model::scales::padSemitones(p, model::scales::scaleMask(s.type), s.keyShift, s.windowOffset);
        return t;
    };

    auto [a, ra] = areaOf(kIonian, 0, -16); // a page down
    CHECK(a.windowOffset == -1);
    CHECK(a.keyShift == 0);
    CHECK(a.unknown.fields.empty());
    CHECK(ourPads(a) == theirPads(kIonian, 0, -16));

    auto [b, rb] = areaOf(kIonian, 0, -7); // an octave of Ionian: the key moves instead
    CHECK(b.windowOffset == 0);
    CHECK(b.keyShift == -12);
    CHECK(ourPads(b) == theirPads(kIonian, 0, -7));
    CHECK(rb.count(u::Severity::Approx) == 0);

    auto [c, rc] = areaOf(kIonian, 0, -12); // no page and key play it: the nearest, reported
    CHECK(rc.count(u::Severity::Approx) == 1);
    CHECK(ourPads(c) != theirPads(kIonian, 0, -12));

    // MIDI AREA: exactly degrees on page 0; their old page value is dropped.
    const auto midi = map({{tag<&model::Track::midiScale>(),
                            map({{tag<&model::MidiScale::type>(), Value(kIonian)}, {2, Value(1)}, {4, Value(-12)}})}});
    writeBundle(dir / "M.sixteen", Value(cbor::Map {}), {{0, track(0, midi)}});
    const auto o = open(dir / "M.sixteen", u::App::LiveSp16);
    const auto& m = o.project->scenes[0].tracks[0].midiScale;
    CHECK(m.position == 0);
    CHECK(m.degreeOffset == -12);
    CHECK(m.drumNotes == model::scales::kDefaultDrumNotes);
    CHECK(model::scales::midiFirstPadDegree(m.position, m.degreeOffset) == -12);
}

TEST_CASE("universal: preset marks, track length and slice colours", "[universal][raw]")
{
    const auto dir = scratch("raw");
    const auto mark = map({{tag<&model::PresetMark::name>(), Value("WIDE")},
                           {tag<&model::PresetMark::origin>(), Value(1)}});
    const auto slot = map({{tag<&model::EffectSlot::type>(), Value(1)},
                           {10, mark},
                           {tag<&model::EffectSlot::memory>(),
                            Value(cbor::Array {map({{tag<&model::EffectSettings::type>(), Value(2)}, {7, mark}})})}});
    auto scene = track(0, map({{tag<&model::Track::insertFx>(), map({{0, slot}})}}));
    scene = withPattern(std::move(scene), 2, freesp16Pattern(12));
    auto longer = withPattern(Value(cbor::Map {}), 0, freesp16Pattern(24));
    writeBundle(dir / "R.sixteen", Value(cbor::Map {}), {{0, scene}, {1, longer}});
    const auto o = open(dir / "R.sixteen");
    REQUIRE(o.report.source == u::App::Freesp16);
    const auto& fx = o.project->scenes[0].tracks[0].insertFx[0];
    CHECK(fx.preset.name == "WIDE");
    CHECK_FALSE(fx.shiftParams.has_value());
    REQUIRE(fx.memory.size() == 1);
    CHECK(fx.memory[0].preset.name == "WIDE");
    CHECK_FALSE(fx.memory[0].shiftParams.has_value());
    CHECK(o.project->scenes[0].patterns[2].loops.length[0] == 12);
    CHECK(o.project->scenes[0].patterns[2].loops.start[0] == 0);
    CHECK(o.project->scenes[0].patterns[2].loops.rate[0] == model::TrackRate::Sixteenth);
    CHECK(o.project->scenes[1].patterns[0].loops.length[0] == 0); // longer than the pattern: reported
    CHECK(o.report.count(u::Severity::Approx) >= 1);
}

TEST_CASE("universal: LFO speed, envelope times and their locks", "[universal][laws]")
{
    const auto dir = scratch("laws");
    namespace env = model::ampenv;
    const auto stored = [](int index) { return env::storedFromIndex(env::EnvStage::Attack, static_cast<std::uint8_t>(index)); };
    auto t = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)},
                                                   {tag<&model::Lfo::destination>(), Value("track.pan")}})},
                  {tag<&model::Track::ampEnv>(), map({{tag<&model::AmpEnvelope::attack>(), Value(stored(60))}})},
                  {tag<&model::Track::motion>(),
                   Value(cbor::Array {map({{tag<&model::MotionLane::param>(), Value("lfo.speed")},
                                           {tag<&model::MotionLane::points>(),
                                            Value(cbor::Array {map({{tag<&model::MotionPoint::value>(), Value(64.0)}})})}})})}});
    auto synced = map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::speed>(), Value(64.0)},
                                                        {tag<&model::Lfo::sync>(), Value(true)}})}});
    auto scene = map({{tag<&model::Scene::tracks>(), map({{0, t}, {1, synced}})}});
    const auto lock = [](int track, model::LockSlot slot, double v)
    {
        return map({{tag<&model::StepLock::step>(), Value(3)},
                    {tag<&model::StepLock::track>(), Value(track)},
                    {tag<&model::StepLock::slot>(), Value(static_cast<int>(slot))},
                    {tag<&model::StepLock::value>(), Value(v)}});
    };
    scene = withPattern(std::move(scene), 0,
                        map({{tag<&model::Pattern::locks>(),
                              Value(cbor::Array {lock(0, model::LockSlot::Attack, 60.0), lock(0, model::LockSlot::LfoSpeed, 64.0),
                                                 lock(1, model::LockSlot::LfoSpeed, 64.0)})}}));
    writeBundle(dir / "E.sixteen", Value(cbor::Map {}), {{0, scene}});
    const auto o = open(dir / "E.sixteen", u::App::Freesp16);
    const auto& s = o.project->scenes[0];

    // LFO 64: 0.01·4000^(64/127) Hz there ≈ 0.654 Hz; here the knob that plays the same rate.
    const double theirHz = 0.01 * std::pow(4000.0, 64.0 / 127.0);
    CHECK(s.tracks[0].lfo.speed == Catch::Approx(38.5));
    CHECK(model::lfo::speedHz(static_cast<float>(s.tracks[0].lfo.speed)) == Catch::Approx(theirHz).epsilon(0.01));
    CHECK(s.tracks[0].motion[0].points[0].value == Catch::Approx(38.5));
    CHECK(s.tracks[1].lfo.speed == 64.0); // SYNC: the same divisions
    // ATTACK 60 played 1.0 s there (8 units of 125 ms); here index 87 plays the nearest time.
    CHECK(env::indexFromStored(env::EnvStage::Attack, s.tracks[0].ampEnv.attack) == 87);
    CHECK(env::envSecondsExact(env::EnvStage::Attack, 87, false, 120.0) == Catch::Approx(1.0).epsilon(0.05));
    CHECK(s.stockEnvelopeTiming == true);
    const auto& locks = s.patterns[0].locks;
    REQUIRE(locks.size() == 3);
    for (const auto& l : locks)
    {
        if (l.slot == model::LockSlot::Attack)
            CHECK(l.value == 87.0);
        if (l.slot == model::LockSlot::LfoSpeed)
            CHECK(l.value == (l.track == 0 ? 38.5 : 64.0));
    }
    // The default SPEED 21 (0.039 Hz there) is slower than this app's slowest: the slowest, reported.
    writeBundle(dir / "D.sixteen", Value(cbor::Map {}),
                {{0, track(0, map({{tag<&model::Track::lfo>(), map({{tag<&model::Lfo::destination>(), Value("track.pan")}})}}))}});
    const auto d = open(dir / "D.sixteen", u::App::Freesp16);
    CHECK(d.project->scenes[0].tracks[0].lfo.speed == 127.0);
    CHECK(d.report.count(u::Severity::Approx) == 1);
}

TEST_CASE("universal: freesp16's effects 15–19", "[universal][fx]")
{
    const auto dir = scratch("fx");
    const auto slot = [](int type, std::initializer_list<double> params)
    {
        cbor::Array a;
        for (const double p : params)
            a.emplace_back(p);
        return map({{tag<&model::EffectSlot::type>(), Value(type)}, {tag<&model::EffectSlot::params>(), Value(std::move(a))}});
    };
    const auto lock = [](int unit, int knob, double v)
    {
        return map({{tag<&model::StepLock::step>(), Value(0)},
                    {tag<&model::StepLock::track>(), Value(0)},
                    {tag<&model::StepLock::slot>(), Value(static_cast<int>(model::fxLockSlot(unit, knob)))},
                    {tag<&model::StepLock::value>(), Value(v)}});
    };
    // FX1 LIMITER (gain 4 dB, ceiling −0.3 dB, release 63 ms, LINK 100 %, CLIP 0), FX2 STEREO IMAGER; MASTER TRANSIENT.
    const auto inserts = map({{0, slot(15, {8.0 / 48, 117.0 / 120, 0.6, 1.0, 0.0, 0.0})}, {1, slot(16, {0.5, 0.5, 0, 0, 0, 0})}});
    auto scene = track(0, map({{tag<&model::Track::insertFx>(), inserts}}));
    scene.set(tag<&model::Scene::masterFx>(), slot(17, {0.75, 0.5, 0.69, 0.75, 0.5, 0.8}));
    scene = withPattern(std::move(scene), 0,
                        map({{tag<&model::Pattern::locks>(),
                              Value(cbor::Array {lock(0, 2, 0.6), lock(0, 3, 0.5), lock(1, 0, 0.2)})}}));
    writeBundle(dir / "X.sixteen", Value(cbor::Map {}), {{0, scene}});
    const auto o = open(dir / "X.sixteen", u::App::Freesp16);
    const auto& s = o.project->scenes[0];

    const auto& lim = s.tracks[0].insertFx[0];
    CHECK(lim.type == model::EffectType::Limiter);
    CHECK(lim.params[0] == Catch::Approx(4.0 / 24));
    CHECK(lim.params[1] == Catch::Approx(117.0 / 120));
    CHECK(lim.params[2] == Catch::Approx((63.0 - 5) / 995)); // 10^(0.03·60) = 63 ms
    CHECK(lim.params[3] == 0.0);
    CHECK(s.tracks[0].insertFx[1].type == model::EffectType::Off);
    const auto& tr = s.masterFx;
    CHECK(tr.type == model::EffectType::Transient);
    CHECK(tr.params[2] == Catch::Approx(0.30)); // TIME 50^0.69 ≈ 14.9 ms → SPEED log10(30/14.9)
    CHECK(tr.params[3] == Catch::Approx(0.7));  // +6 dB
    CHECK(tr.params[4] == 0.0);
    CHECK(tr.params[5] == Catch::Approx(0.8));  // MIX
    CHECK(tr.type1 == 1);                        // CLIP 50 %: ON

    const auto& locks = s.patterns[0].locks; // RELEASE converted, LINK dropped, the imager's dropped
    REQUIRE(locks.size() == 1);
    CHECK(locks[0].slot == model::fxLockSlot(0, 2));
    CHECK(locks[0].value == Catch::Approx((63.0 - 5) / 995));
    CHECK(o.report.count(u::Severity::Lost) >= 2);
}

TEST_CASE("universal: OPEN of a bundle in freesp16's folder", "[universal][import]")
{
    const auto root = scratch("import");
    const auto data = root / "freesp16-data" / "freesp16";
    const auto source = data / "Projects" / "Song.sixteen";
    fs::create_directories(data / "Samples");
    std::ofstream(data / "Samples" / "k.wav") << "RIFF";
    const auto samples = map({{tag<&model::Project::samples>(),
                               Value(cbor::Array {map({{tag<&model::SampleRef::id>(), Value("sha256:aa")},
                                                       {tag<&model::SampleRef::path>(), Value("$Lib/Samples/k.wav")},
                                                       {tag<&model::SampleRef::name>(), Value("k")}}),
                                                  map({{tag<&model::SampleRef::id>(), Value("sha256:bb")},
                                                       {tag<&model::SampleRef::path>(), Value("$Lib/Samples/gone.wav")}})})}});
    writeBundle(source, samples, {{0, track(0, padScale(kIonian, 0, -16))}});
    const auto before = readText(source / "manifest.cbor");

    const std::array roots {root};
    const auto own = root / "hdslaveos-sp16" / "Projects";
    const auto listed = u::otherAppProjects(roots, own);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].name == "Song");
    CHECK(listed[0].app == u::App::Freesp16);
    CHECK(u::appOfFolder(source) == u::App::Freesp16);
    CHECK_FALSE(u::appOfFolder(own / "Song.sixteen").has_value());

    services::library::SampleRoots ours;
    ours.library = root / "hdslaveos-sp16";
    const auto dest = own / "Song.sixteen";
    auto r = u::importBundle(source, dest, {.roots = ours});
    if (! r)
        FAIL(r.error().message + " / " + r.error().detail);
    CHECK(r.value().source == u::App::Freesp16);
    CHECK(readText(source / "manifest.cbor") == before); // the original is never written
    for (const auto& e : manifestEntries(dest))
        CHECK(store::writtenByThisApp(e));
    CHECK(fs::is_regular_file(dest / u::kReportFile));
    CHECK(readText(dest / u::kReportFile).find("SAMPLES: not found") != std::string::npos);

    auto again = store::openBundle(dest);
    REQUIRE(again);
    const auto& p = *again.value().project;
    CHECK(p.scenes[0].tracks[0].padScale.windowOffset == -1);
    CHECK(p.samples[0].path == (data / "Samples" / "k.wav").string()); // where it is (no root of ours holds it)
    CHECK(p.samples[1].path == "$Lib/Samples/gone.wav");
    // Opened again without a hint, the copy reads as this app's: every chunk carries the mark.
    CHECK_FALSE(open(dest).report.converted());
    CHECK_FALSE(u::importBundle(source, dest).ok()); // never over a project
}
