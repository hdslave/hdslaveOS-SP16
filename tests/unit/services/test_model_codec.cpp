// The native model codec: round trips of random projects, sparse defaults, unknown fields kept, damaged values
// reported with their paths.
#include "model/EnvTime.h"
#include "model/LfoLaw.h"
#include "model/MuteLayers.h"
#include "model/RibbonLaw.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <random>
#include <utility>

using namespace services::store;
namespace cbor = services::store::cbor;

// Spellings a compiler prints differently from the model's: an unscoped enum at global scope (its Count_ has no "::"),
// one in an anonymous namespace ("(anonymous namespace)::…" on Clang), names that end in digits.
enum EnumValuesUnscoped : std::uint8_t { kUnscopedA, kUnscopedB, Count_ };
namespace
{
enum class EnumValuesAnonymous : std::uint8_t { A, B2, C_3 };
}

// Nested lists for the codec, which no model type has with an enum yet.
namespace codec_probe
{
enum class Kind : std::uint8_t { A, B, C };
struct Inner
{
    Kind kind = Kind::A;
    model::LockChange change = model::LockChange::Revert; // only describes its entry
    int x = 0;
    Kind also = Kind::A;
    model::Unknown unknown {};
    friend bool operator==(const Inner&, const Inner&) = default;
};
struct Outer
{
    Kind kind = Kind::A;
    std::array<Kind, 2> pair {};
    std::vector<Inner> inner {};
    friend bool operator==(const Outer&, const Outer&) = default;
};
struct Top
{
    std::vector<Outer> outers {};
    std::vector<Kind> plain {};
    Kind solo = Kind::A;
    friend bool operator==(const Top&, const Top&) = default;
};
} // namespace codec_probe

template <>
struct model::Reflect<codec_probe::Inner>
{
    using S = codec_probe::Inner;
    static constexpr std::string_view name = "Inner";
    static constexpr auto fields = std::make_tuple(Field<S, codec_probe::Kind> {&S::kind, 1, "kind", ""},
                                                   Field<S, model::LockChange> {&S::change, 2, "change", ""},
                                                   Field<S, int> {&S::x, 3, "x", ""},
                                                   Field<S, codec_probe::Kind> {&S::also, 4, "also", ""}, FieldsEnd {});
};
template <>
struct model::Reflect<codec_probe::Outer>
{
    using S = codec_probe::Outer;
    static constexpr std::string_view name = "Outer";
    static constexpr auto fields = std::make_tuple(Field<S, codec_probe::Kind> {&S::kind, 1, "kind", ""},
                                                   Field<S, std::array<codec_probe::Kind, 2>> {&S::pair, 2, "pair", ""},
                                                   Field<S, std::vector<codec_probe::Inner>> {&S::inner, 3, "inner", ""},
                                                   FieldsEnd {});
};
template <>
struct model::Reflect<codec_probe::Top>
{
    using S = codec_probe::Top;
    static constexpr std::string_view name = "Top";
    static constexpr auto fields = std::make_tuple(Field<S, std::vector<codec_probe::Outer>> {&S::outers, 1, "outers", ""},
                                                   Field<S, std::vector<codec_probe::Kind>> {&S::plain, 2, "plain", ""},
                                                   Field<S, codec_probe::Kind> {&S::solo, 3, "solo", ""}, FieldsEnd {});
};

namespace
{
// Sets random values in a share of the fields of the whole tree (reflection-driven, so every field is covered).
struct Randomizer
{
    std::mt19937 rng;
    double density;

    bool pick() { return std::uniform_real_distribution<double>(0, 1)(rng) < density; }
    int number(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

    template <typename T>
    void fill(T& v)
    {
        if constexpr (std::is_same_v<T, bool>)
            v = number(0, 1) == 1;
        else if constexpr (std::is_enum_v<T>)
        {
            int n = number(0, 3); // one of the enum's values (the codec resets a number the enum does not name)
            while (n > 0 && ! model::namesValue<T>(n))
                --n;
            v = static_cast<T>(n);
        }
        else if constexpr (std::is_integral_v<T>)
            v = static_cast<T>(number(std::is_signed_v<T> ? -100 : 0, 120));
        else if constexpr (std::is_floating_point_v<T>)
            v = static_cast<T>(number(-1000, 1000)) / static_cast<T>(number(1, 64));
        else if constexpr (std::is_same_v<T, std::string>)
            v = "s" + std::to_string(number(0, 99999));
        else if constexpr (codec::IsOptional<T>::value)
        {
            if (number(0, 2) == 0)
                v.reset();
            else
                fill(v.emplace());
        }
        else if constexpr (codec::IsStdArray<T>::value)
        {
            for (auto& e : v)
                if (pick())
                    fill(e);
        }
        else if constexpr (codec::IsVector<T>::value)
        {
            v.resize(static_cast<std::size_t>(number(0, 3)));
            for (auto& e : v)
                fill(e);
        }
        else
            model::forEachField<T>([&](const auto& f) { if (pick()) fill(v.*(f.member)); });
    }
};

std::unique_ptr<model::Project> randomProject(unsigned seed, double density)
{
    auto p = model::newProject();
    Randomizer r {std::mt19937(seed), density};
    r.fill(*p);
    for (auto& s : p->scenes)
        for (auto& pattern : s.patterns)
            for (auto& track : pattern.cells)
                for (auto& cell : track)
                    if (r.number(0, 40) == 0)
                        cell = {model::Trig::Full, static_cast<std::uint8_t>(r.number(1, 127)), 0, 0};
    return p;
}

// How many values from 0 enum E names with no gap, and whether any other number (below 0, or past them) is named too.
template <typename E>
std::pair<int, bool> namedRun()
{
    int n = 0;
    while (n < 256 && model::namesValue<E>(n))
        ++n;
    bool stray = model::namesValue<E>(-1);
    for (int v = n; v <= 256; ++v)
        stray = stray || model::namesValue<E>(v);
    return {n, stray};
}

std::unique_ptr<model::Project> roundTrip(const model::Project& p, DecodeReport& report)
{
    const auto bytes = cbor::encode(toCbor(p));
    auto decoded = cbor::decode(bytes);
    REQUIRE(decoded.ok());
    // Match the bundle loader's defaults for fields omitted by the sparse encoding.
    auto out = std::make_unique<model::Project>();
    fromCbor(decoded.value(), *out, report);
    return out;
}
} // namespace

TEST_CASE("model codec: a new project is almost empty on disk", "[services][codec]")
{
    // Every value at its member's default: an empty map.
    const auto empty = std::make_unique<model::Project>();
    CHECK(cbor::encode(toCbor(*empty)).size() == 1);
    // A new project differs only by the palette colours of its 16 scenes and 256 tracks.
    const auto p = model::newProject();
    const auto bytes = cbor::encode(toCbor(*p));
    CHECK(bytes.size() < 1200);
    auto back = std::make_unique<model::Project>();
    DecodeReport report;
    fromCbor(cbor::decode(bytes).value(), *back, report, "project");
    CHECK(report.warnings.empty());
    CHECK(*back == *p);
}

TEST_CASE("model codec: plain Euclidean defaults and legacy Woggle depth", "[services][codec][generative]")
{
    DecodeReport report;
    model::SequencerSettings seq;
    fromCbor(cbor::Value(cbor::Map{}), seq, report);
    CHECK(seq.gen.woggle == 0);
    CHECK(toCbor(seq).find(7) == nullptr);

    // Before plain Euclidean became the default, a saved GEN ON with WOGGLE at 40% omitted tag 6.
    cbor::Value legacy(cbor::Map{});
    legacy.map().emplace_back(1, cbor::Value(true));
    fromCbor(legacy, seq.gen, report);
    CHECK(seq.gen.enabled);
    CHECK(seq.gen.woggle == 40);

    for (int depth : {0, 40, 79})
    {
        seq.gen.woggle = depth;
        const auto saved = toCbor(seq);
        REQUIRE(saved.find(7) != nullptr);
        REQUIRE(saved.find(7)->find(6) != nullptr);
        CHECK(saved.find(7)->find(6)->asInt() == depth);
        model::SequencerSettings copy;
        fromCbor(saved, copy, report);
        CHECK(copy == seq);
    }
    CHECK(report.warnings.empty());
}

TEST_CASE("model codec: random projects round-trip exactly and deterministically", "[services][codec]")
{
    for (unsigned seed = 1; seed <= 6; ++seed)
    {
        INFO("seed " << seed);
        const auto p = randomProject(seed, seed <= 3 ? 0.05 : 0.4);
        DecodeReport report;
        const auto back = roundTrip(*p, report);
        CHECK(report.warnings.empty());
        CHECK(report.unknownFields == 0);
        CHECK(*back == *p);
        CHECK(cbor::encode(toCbor(*back)) == cbor::encode(toCbor(*p)));
    }
}

TEST_CASE("model codec: a PLUGIN FX slot's plug-in round-trips (EffectSlot tag 9)", "[services][codec][plugin]")
{
    auto p = model::newProject();
    auto& fx = p->scenes[3].tracks[7].insertFx[1];
    fx.type = model::EffectType::Plugin;
    fx.params[5] = 0.4;
    fx.bypass = true;
    fx.plugin = {"org.example.gain", "Gain", "/media/usb/Plugins/gain.clap", "sha256:0123", {}, {}};
    p->scenes[0].masterFx.type = model::EffectType::Chorus; // a PLUGIN kept while the slot holds another type
    p->scenes[0].masterFx.plugin.id = "org.example.verb";
    DecodeReport report;
    const auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(back->scenes[3].tracks[7].insertFx[1] == fx);
    CHECK(back->scenes[3].tracks[7].insertFx[1].type == model::EffectType::Plugin);
    CHECK(back->scenes[3].tracks[7].insertFx[1].plugin.path == "/media/usb/Plugins/gain.clap");
    CHECK(back->scenes[0].masterFx.plugin.id == "org.example.verb");
    CHECK(*back == *p);
    const auto slot = toCbor(fx);
    REQUIRE(slot.find(9) != nullptr);
    CHECK(slot.find(9)->find(4)->asText() == "sha256:0123");
    CHECK(slot.find(9)->find(7) == nullptr); // an older project has no XY assignments
    CHECK(slot.find(9)->find(8) == nullptr);
    CHECK(back->scenes[3].tracks[7].insertFx[1].plugin.xyParams == std::array<std::uint32_t, 2>{UINT32_MAX, UINT32_MAX});
    fx.plugin.xyParams = {0xF1234567u, 0};
    CHECK(roundTrip(*p, report)->scenes[3].tracks[7].insertFx[1].plugin.xyParams == fx.plugin.xyParams);
    CHECK(toCbor(fx).find(9)->find(8) == nullptr);
    fx.plugin.id = "lv2:urn:example:gain";
    fx.plugin.xyParams = {UINT32_MAX, 4};
    fx.plugin.xySymbols = {"", "gain"};
    const auto lv2 = roundTrip(*p, report);
    CHECK(lv2->scenes[3].tracks[7].insertFx[1] == fx);
    CHECK(report.warnings.empty());
}

TEST_CASE("old native scenes keep their rack, send and master fields at their original tags", "[services][codec][device-rack]")
{
    using model::EffectType;
    const auto device = [](int index, EffectType type) -> cbor::Value {
        return cbor::Map{{index, cbor::Map{{1, static_cast<int>(type)}}}};
    };
    const cbor::Value saved = cbor::Map{
        {12, device(2, EffectType::Distortion)}, {13, device(0, EffectType::Chorus)},
        {14, device(2, EffectType::Compressor)}, {15, device(4, EffectType::Flanger)}};
    auto scene = std::make_unique<model::Scene>();
    DecodeReport report;
    fromCbor(saved, *scene, report);
    REQUIRE(report.warnings.empty());
    CHECK(scene->rackFx[2].type == EffectType::Distortion);
    CHECK(scene->sendFxExtra[0].type == EffectType::Chorus);
    CHECK(scene->sendBFx[2].type == EffectType::Compressor);
    CHECK(scene->masterFxExtra[4].type == EffectType::Flanger);
    CHECK(cbor::encode(toCbor(*scene)) == cbor::encode(saved));
}

TEST_CASE("model codec: a PLUGIN FX slot's preset reference round-trips (PluginFx tag 5), left out when empty",
          "[services][codec][plugin]")
{
    auto p = model::newProject();
    auto& fx = p->scenes[2].sendFx;
    fx.type = model::EffectType::Plugin;
    fx.plugin.id = "org.example.verb";
    fx.plugin.state = "sha256:89ab";
    fx.plugin.preset = "file:/usr/share/verb/Hall.vstpreset#hall";
    CHECK(toCbor(fx).find(9)->find(5)->asText() == "file:/usr/share/verb/Hall.vstpreset#hall");
    DecodeReport report;
    const auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(back->scenes[2].sendFx.plugin.preset == fx.plugin.preset);
    CHECK(*back == *p);
    fx.plugin.preset.clear(); // a user preset, INIT or none: not on disk
    REQUIRE(toCbor(fx).find(9) != nullptr);
    CHECK(toCbor(fx).find(9)->find(5) == nullptr);
    CHECK(toCbor(fx).find(9)->find(4) != nullptr);
}

TEST_CASE("model codec: a value equal to its own default is left out, not the type's default", "[services][codec]")
{
    model::MidiTrack m;
    CHECK(cbor::encode(toCbor(m)).size() == 1);
    m.cc1[0].cc = 0; // the default is CC 7: 0 must be written
    const auto v = toCbor(m);
    REQUIRE(v.find(9) != nullptr);
    CHECK(v.find(9)->find(0)->find(1)->asInt() == 0);
    DecodeReport report;
    model::MidiTrack back;
    fromCbor(v, back, report);
    CHECK(back == m);
}

TEST_CASE("model codec: fields of a newer build are kept and written back", "[services][codec]")
{
    auto v = toCbor(model::Track {});
    v.set(4, 90);                                       // volume
    v.set(200, cbor::Map {{1, "future"}, {2, 3.5}});    // an unknown member
    v.set(16, cbor::Map {{1, 1000}, {99, true}});       // playback with an unknown member
    DecodeReport report;
    model::Track t;
    fromCbor(v, t, report);
    CHECK(t.volume == 90);
    CHECK(t.playback.start == 1000);
    CHECK(report.unknownFields == 2);
    CHECK(t.unknown.fields.size() == 1);
    CHECK(t.playback.unknown.fields.size() == 1);
    CHECK(toCbor(t) == v); // written back as read
}

TEST_CASE("model codec: damaged values keep their defaults and are reported by path", "[services][codec]")
{
    cbor::Value scene(cbor::Map {});
    scene.set(1, 42);                                         // name: not text
    scene.set(4, cbor::Map {{2, cbor::Map {{4, "loud"}}},    // tracks[2].volume: not an integer
                            {99, cbor::Map {}}});             // track 99: no such track
    scene.set(5, cbor::Map {{0, cbor::Map {{2, cbor::Array {true, false}}}}}); // mutes: 2 of 16
    scene.set(2, 1LL << 40);                                  // colour: out of int range
    DecodeReport report;
    model::Scene s;
    fromCbor(scene, s, report, "scenes[3]");
    CHECK(s.name.empty());
    CHECK(s.tracks[2].volume == 100);
    CHECK(s.colour == -1);
    CHECK(s.patterns[0].trackMutes[0]);
    REQUIRE(report.warnings.size() == 5);
    CHECK(report.damaged == 5);
    CHECK(report.warnings[0] == "scenes[3].name: not text");
    bool sawVolume = false;
    for (const auto& w : report.warnings)
        sawVolume = sawVolume || w == "scenes[3].tracks[2].volume: not an integer";
    CHECK(sawVolume);
}

TEST_CASE("model enums: every named value is accepted, and no other number", "[services][codec][enum-values]")
{
    // Every enum names 0…n−1 (Enums.h appends values and never renumbers them): at least up to the last value this test
    // knows, so an append needs no change here, and no number past them, so a check that accepts too much shows. An enum
    // given a gap on purpose would need its own line.
    const auto check = [](auto last, std::string_view name)
    {
        const auto [n, stray] = namedRun<decltype(last)>();
        INFO(name << ": " << n << " named");
        CHECK(n > static_cast<int>(last));
        CHECK(n < 256);
        CHECK_FALSE(stray);
    };
    check(model::TrackType::Plugin, "TrackType");
    check(model::TriggerMode::Toggle, "TriggerMode");
    check(model::MuteMode::Steps, "MuteMode");
    check(model::StretchMode::TwoBand, "StretchMode");
    check(model::GenPart::Half, "GenPart");
    check(model::GenRoute::Add, "GenRoute");
    check(model::EnvelopeCurve::Curve, "EnvelopeCurve");
    check(model::EffectType::ReverseReverb, "EffectType");
    check(model::LfoShape::Pulse12, "LfoShape");
    check(model::LfoTriggerMode::OneShot, "LfoTriggerMode");
    check(model::LfoTriggerOn::Both, "LfoTriggerOn");
    check(model::Trig::Param, "Trig");
    check(model::LockChange::Ring, "LockChange");
    check(model::QuantizeUnit::Pattern, "QuantizeUnit");
    check(model::FxMode::Master, "FxMode");
    check(model::AssignMode::EightChannel, "AssignMode");
    check(model::OutputAssign::Mono8, "OutputAssign");
    check(model::DirectOut::Ch8, "DirectOut");
    check(model::AfsRouteMode::Master, "AfsRouteMode");
    check(model::LockSlot::Condition, "LockSlot");
    check(model::TrackRate::Quarter, "TrackRate");
    check(model::PhaseReset::Bars16, "PhaseReset");
    check(model::FollowAction::Stop, "FollowAction");
    check(model::PresetOrigin::Init, "PresetOrigin");
    check(model::MidiControlMode::Nrpn, "MidiControlMode");
    check(model::ampenv::EnvStage::Release, "ampenv::EnvStage");
    check(model::lfo::SyncTable::Musical, "lfo::SyncTable");
    check(model::mutes::Memory::Scene, "mutes::Memory");
    check(model::ribbon::Mode::Scratch, "ribbon::Mode");
    check(model::ribbon::RepeatZones::Eight, "ribbon::RepeatZones");
    check(model::ribbon::RepeatPriority::ModeOnly, "ribbon::RepeatPriority");
    check(model::ribbon::ApplyTo::AllTracks, "ribbon::ApplyTo");
    // A Count_ that closes a list is not a value.
    CHECK(namedRun<model::LockSlot>() == std::pair {model::kLockSlotCount, false});
    CHECK(namedRun<EnumValuesUnscoped>() == std::pair {2, false});
    CHECK(namedRun<EnumValuesAnonymous>() == std::pair {3, false});
}

TEST_CASE("model codec: a number its enum does not name keeps the default and is reported by path",
          "[services][codec][enum-values]")
{
    // What a damaged file, a hand edit or a newer build's added value puts in a project. Encoded as numbers as they
    // are, so the file holds exactly those.
    auto p = model::newProject();
    auto& sc = p->scenes[2];
    sc.afs.emplace().routeMode = static_cast<model::AfsRouteMode>(7);    // OFF … MASTER are 0–3
    sc.tracks[5].insertFx[1].type = static_cast<model::EffectType>(200);
    sc.tracks[3].triggerMode = static_cast<model::TriggerMode>(200);
    sc.tracks[3].muteMode = static_cast<model::MuteMode>(250);
    sc.tracks[3].seq.gen.part = static_cast<model::GenPart>(200);
    sc.tracks[3].seq.gen.route = static_cast<model::GenRoute>(250);
    sc.tracks[4].output = static_cast<model::OutputAssign>(13);          // one past MONO 8
    sc.patterns[1].loops.rate[3] = static_cast<model::TrackRate>(6);     // an array element, one past 1/4
    // The last named values stay.
    sc.tracks[6].output = model::OutputAssign::Mono8;
    sc.tracks[7].type = model::TrackType::Plugin;
    sc.tracks[5].insertFx[0].type = model::EffectType::PingPong;

    DecodeReport report;
    const auto back = roundTrip(*p, report);
    const auto& b = back->scenes[2];
    REQUIRE(b.afs);
    CHECK(b.afs->routeMode == model::AfsRouteMode::Off);
    CHECK(b.tracks[5].insertFx[1].type == model::EffectType::Off);
    CHECK(b.tracks[3].triggerMode == model::TriggerMode::OneShot);
    CHECK(b.tracks[3].muteMode == model::MuteMode::Sound);
    CHECK(b.tracks[3].seq.gen.part == model::GenPart::Body);
    CHECK(b.tracks[3].seq.gen.route == model::GenRoute::Play);
    CHECK(b.tracks[3].seq.gen.woggle == 0);
    CHECK(b.tracks[4].output == model::OutputAssign::Master);
    CHECK(b.patterns[1].loops.rate[3] == model::TrackRate::Sixteenth);
    CHECK(b.patterns[1].loops.rate[2] == model::TrackRate::Sixteenth);
    CHECK(b.tracks[6].output == model::OutputAssign::Mono8);
    CHECK(b.tracks[7].type == model::TrackType::Plugin);
    CHECK(b.tracks[5].insertFx[0].type == model::EffectType::PingPong);

    std::vector<std::string> got = report.warnings, want {
        "scenes[2].tracks[3].triggerMode: unknown value: 200",
        "scenes[2].tracks[3].muteMode: unknown value: 250",
        "scenes[2].tracks[3].seq.gen.part: unknown value: 200",
        "scenes[2].tracks[3].seq.gen.route: unknown value: 250",
        "scenes[2].tracks[4].output: unknown value: 13",
        "scenes[2].tracks[5].insertFx[1].type: unknown value: 200",
        "scenes[2].patterns[1].loops.rate[3]: unknown value: 6",
        "scenes[2].afs.routeMode: unknown value: 7",
    };
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    CHECK(report.unknownValues == 8);
    CHECK(report.damaged == 0);
}

TEST_CASE("model codec: a number outside an enum's 8 bits is damage, not a newer build's value",
          "[services][codec][enum-values]")
{
    // No build writes one (every model enum is 8 bits): like any integer out of range, it keeps the default and counts
    // as damage, so a sidecar holding one is refused and the library does not trust the project.
    using codec_probe::Kind;
    cbor::Value top(cbor::Map {});
    top.set(3, -1);                                // solo
    top.set(2, cbor::Array {0, 300, 2});           // plain: the entry keeps its default, as damage does elsewhere
    top.set(1, cbor::Array {cbor::Map {{1, 256}}}); // outers[0].kind
    DecodeReport report;
    codec_probe::Top back;
    fromCbor(top, back, report);
    CHECK(back.solo == Kind::A);
    CHECK(back.plain == std::vector {Kind::A, Kind::A, Kind::C});
    REQUIRE(back.outers.size() == 1);
    CHECK(back.outers[0].kind == Kind::A);
    std::vector<std::string> got = report.warnings, want {
        "solo: out of range: -1",
        "plain[1]: out of range: 300",
        "outers[0].kind: out of range: 256",
    };
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    CHECK(report.damaged == 3);
    CHECK(report.unknownValues == 0);
}

TEST_CASE("model codec: damaged control and lock identifiers cannot activate CC or volume", "[services][codec][enum-values]")
{
    DecodeReport report;
    model::MidiControl control;
    fromCbor(cbor::Map {{1, 300}, {2, 121}, {4, true}}, control, report);
    CHECK(control == model::MidiControl {});
    auto pattern = std::make_unique<model::Pattern>();
    fromCbor(cbor::Map {{5, cbor::Array {cbor::Map {{3, -1}, {4, 0.5}}, cbor::Map {{3, "broken"}, {4, 0.2}}}}},
             *pattern, report);
    CHECK(pattern->locks.empty());
    CHECK(report.damaged == 3);
    CHECK(report.unknownValues == 0);
}

TEST_CASE("model codec: a MIDI control of an unknown mode goes back to its default (off) as a whole",
          "[services][codec][enum-values]")
{
    // Its slot cannot be left out. Kept as a CC7 it would send its number clamped (300 as CC 127) on every step.
    auto p = model::newProject();
    auto& midi = p->scenes[1].tracks[3].midi;
    midi.cc3[0] = {static_cast<model::MidiControlMode>(3), 300, 5000, true}; // CC7, CC14, NRPN are 0–2
    midi.cc3[1] = {model::MidiControlMode::Nrpn, 1030, 613, true};
    midi.cc4[2] = {static_cast<model::MidiControlMode>(200), 7, 64, true};
    midi.cc4[3] = {model::MidiControlMode::Cc14, 1, 9000, false};

    DecodeReport report;
    const auto back = roundTrip(*p, report);
    const auto& b = back->scenes[1].tracks[3].midi;
    CHECK(b.cc3[0] == model::MidiControl {});
    CHECK_FALSE(b.cc3[0].active);
    CHECK(b.cc3[1] == midi.cc3[1]);
    CHECK(b.cc4[2] == model::MidiControl {});
    CHECK(b.cc4[3] == midi.cc4[3]);
    std::vector<std::string> got = report.warnings, want {
        "scenes[1].tracks[3].midi.cc3[0].mode: unknown value: 3",
        "scenes[1].tracks[3].midi.cc3[0]: reset (it holds an unknown value)",
        "scenes[1].tracks[3].midi.cc4[2].mode: unknown value: 200",
        "scenes[1].tracks[3].midi.cc4[2]: reset (it holds an unknown value)",
    };
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    CHECK(report.unknownValues == 2);
    CHECK(report.damaged == 0);
}

TEST_CASE("model codec: a list entry is left out when the enum that says what it is holds an unknown number",
          "[services][codec][enum-values]")
{
    // Such an entry has no default to fall back on: a step lock reset to VOLUME would play, a remembered effect reset to
    // OFF or a guide label reset to CC would name the wrong thing. An enum that only describes the entry (how a lock
    // changes, a preset's origin) keeps its default, and the entry stays.
    auto p = model::newProject();
    auto& pat = p->scenes[1].patterns[4];
    pat.locks = {
        {0, 3, model::LockSlot::Pitch, -5.0, model::LockChange::Revert},
        {0, 3, model::LockSlot::Count_, 0.5, model::LockChange::Hold}, // not a slot (the list's end)
        {0, 3, static_cast<model::LockSlot>(200), 0.5, model::LockChange::Hold},
        {1, 3, model::LockSlot::Fx6P6, 0.25, model::LockChange::Ring},         // the last FX slot: kept
        {2, 3, model::LockSlot::Pan, 0.25, static_cast<model::LockChange>(4)}, // one past RING: kept as REVERT
    };
    auto& slot = p->scenes[1].tracks[2].insertFx[0];
    slot.memory = {{.type = static_cast<model::EffectType>(99)},
                   {.type = model::EffectType::Phaser,
                    .preset = {.name = "P", .origin = static_cast<model::PresetOrigin>(9)}}};
    auto& midi = p->scenes[1].tracks[9].midi;
    midi.guideLabels = {{.slot = 1, .mode = static_cast<model::MidiControlMode>(3), .number = 5, .name = "A"},
                        {.slot = 2, .mode = model::MidiControlMode::Nrpn, .number = 300, .name = "B"}};

    DecodeReport report;
    const auto back = roundTrip(*p, report);
    const auto& b = back->scenes[1];
    const auto& locks = b.patterns[4].locks;
    REQUIRE(locks.size() == 3);
    CHECK(locks[0] == pat.locks[0]);
    CHECK(locks[1] == pat.locks[3]);
    auto reverting = pat.locks[4];
    reverting.change = model::LockChange::Revert;
    CHECK(locks[2] == reverting);
    CHECK(std::is_sorted(locks.begin(), locks.end(), model::StepLock::before));
    const auto& memory = b.tracks[2].insertFx[0].memory;
    REQUIRE(memory.size() == 1);
    CHECK(memory[0].type == model::EffectType::Phaser);
    CHECK(memory[0].preset.name == "P");
    CHECK(memory[0].preset.origin == model::PresetOrigin::None);
    REQUIRE(b.tracks[9].midi.guideLabels.size() == 1);
    CHECK(b.tracks[9].midi.guideLabels[0].name == "B");

    const std::string at = "scenes[1].patterns[4].locks", fx = "scenes[1].tracks[2].insertFx[0].memory";
    std::vector<std::string> got = report.warnings, want {
        at + "[1].slot: unknown value: " + std::to_string(model::kLockSlotCount),
        at + "[1]: left out (it holds an unknown value)",
        at + "[2].slot: unknown value: 200",
        at + "[2]: left out (it holds an unknown value)",
        at + "[4].change: unknown value: 4",
        fx + "[0].type: unknown value: 99",
        fx + "[0]: left out (it holds an unknown value)",
        fx + "[1].preset.origin: unknown value: 9",
        "scenes[1].tracks[9].midi.guideLabels[0].mode: unknown value: 3",
        "scenes[1].tracks[9].midi.guideLabels[0]: left out (it holds an unknown value)",
    };
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    CHECK(report.unknownValues == 6);
    CHECK(report.damaged == 0);
}

TEST_CASE("model codec: an entry is left out at the depth of the value that says what it is",
          "[services][codec][enum-values]")
{
    using codec_probe::Kind;
    const auto bad = [](int v) { return static_cast<Kind>(v); };
    codec_probe::Top t;
    t.solo = bad(9); // in no list: the default
    t.outers = {
        {bad(7), {}, {{Kind::B, {}, 1}, {bad(8), {}, 2}}},                                  // its own and an inner one
        {Kind::C, {}, {{bad(5), {}, 3, bad(6)}, {Kind::C, static_cast<model::LockChange>(9), 4}}}, // inner ones only
        {Kind::B, {bad(3), bad(4)}, {{Kind::A, {}, 5}}},                                    // two in one entry
        {Kind::B, {Kind::C, Kind::C}, {{Kind::B, {}, 6}}},                                  // none
    };
    t.plain = {Kind::A, bad(3), Kind::C, bad(200)};

    DecodeReport report;
    codec_probe::Top back;
    fromCbor(toCbor(t), back, report);
    CHECK(back.solo == Kind::A);
    REQUIRE(back.outers.size() == 2);
    CHECK(back.outers[0] == codec_probe::Outer {Kind::C, {}, {{Kind::C, model::LockChange::Revert, 4}}});
    CHECK(back.outers[1] == t.outers[3]);
    CHECK(back.plain == std::vector {Kind::A, Kind::C});

    std::vector<std::string> got = report.warnings, want {
        "solo: unknown value: 9",
        "outers[0].kind: unknown value: 7",
        "outers[0].inner[1].kind: unknown value: 8",
        "outers[0].inner[1]: left out (it holds an unknown value)",
        "outers[0]: left out (it holds an unknown value)",
        "outers[1].inner[0].kind: unknown value: 5",
        "outers[1].inner[0].also: unknown value: 6",
        "outers[1].inner[0]: left out (it holds an unknown value)",
        "outers[1].inner[1].change: unknown value: 9",
        "outers[2].pair[0]: unknown value: 3",
        "outers[2].pair[1]: unknown value: 4",
        "outers[2]: left out (it holds an unknown value)",
        "plain[1]: unknown value: 3",
        "plain[1]: left out (it holds an unknown value)",
        "plain[3]: unknown value: 200",
        "plain[3]: left out (it holds an unknown value)",
    };
    std::sort(got.begin(), got.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    CHECK(report.unknownValues == 10);
    CHECK(report.damaged == 0);
}

TEST_CASE("model codec: a PLUGIN track's BYPASS is written as plugin field 4 and read back; older files read OFF",
          "[services][codec][plugin]")
{
    model::Track t;
    t.type = model::TrackType::Plugin;
    t.plugin.id = "org.example.synth";
    t.plugin.bypass = true;
    const auto v = toCbor(t);
    const auto* plugin = v.find(26); // Track::plugin
    REQUIRE(plugin != nullptr);
    REQUIRE(plugin->find(4) != nullptr);
    CHECK(plugin->find(4)->asBool());
    DecodeReport report;
    model::Track back;
    fromCbor(v, back, report);
    CHECK(report.warnings.empty());
    CHECK(back.plugin.bypass);
    CHECK(back == t);

    t.plugin.bypass = false; // the default: left out, so a file of a build before BYPASS reads the same
    const auto off = toCbor(t);
    CHECK(off.find(26)->find(4) == nullptr);
    model::Track older;
    fromCbor(off, older, report);
    CHECK_FALSE(older.plugin.bypass);
}

TEST_CASE("model codec: a PLUGIN track's preset reference is plugin field 5; none is left out",
          "[services][codec][plugin]")
{
    model::Track t;
    t.type = model::TrackType::Plugin;
    t.plugin.id = "org.example.synth";
    t.plugin.state = "sha256:abc";
    t.plugin.preset = "plugin:pad";
    const auto v = toCbor(t);
    const auto* plugin = v.find(26); // Track::plugin
    REQUIRE(plugin != nullptr);
    REQUIRE(plugin->find(5) != nullptr);
    CHECK(plugin->find(5)->asText() == "plugin:pad");
    DecodeReport report;
    model::Track back;
    fromCbor(v, back, report);
    CHECK(report.warnings.empty());
    CHECK(back == t);
    t.plugin.preset.clear();
    CHECK(toCbor(t).find(26)->find(5) == nullptr); // a file of a build before presets reads the same
}


TEST_CASE("model codec: FX SHIFT settings are sparse and survive native project round trips", "[services][codec][fx-shift]")
{
    auto p = model::newProject();
    auto& slot = p->scenes[0].tracks[0].insertFx[0];
    slot.type = model::EffectType::ChannelEq;
    slot.params = {0.0, 0.5, 0.5, 0.5, 0.5, 0.5};
    DecodeReport report;
    auto old = roundTrip(*p, report);
    const auto& oldSlot = old->scenes[0].tracks[0].insertFx[0];
    CHECK_FALSE(oldSlot.shiftParams);
    CHECK(oldSlot.preset.origin == model::PresetOrigin::None);
    CHECK(*old == *p);

    slot.type = model::EffectType::ParametricEqFour;
    slot.shiftParams.emplace(); // an explicit all-zero page must not become the effect defaults
    model::EffectSettings savedChannelEq;
    savedChannelEq.type = model::EffectType::ChannelEq;
    savedChannelEq.shiftParams = std::array<double, base::kKnobs>{0.25, 0.50, 0.75, 0.60, 0, 0};
    savedChannelEq.preset = {"Stored EQ", model::PresetOrigin::User, "fx-v1;effect=channeleq;hicut=25", {}};
    slot.preset = {"Four bands", model::PresetOrigin::User, "fx-v1;effect=parameq", {}};
    slot.memory.push_back(savedChannelEq);
    auto saved = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(*saved == *p);
}


TEST_CASE("model codec: FX3 settings and locks and expanded bus types round trip", "[services][codec][fx3]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    auto& controller = scene.tracks[1].insertFx[0];
    controller.type = model::EffectType::AnalogFilterControl;
    controller.params = {0.25, 0.75, 1.0};
    scene.tracks[1].lfo.destination = "fx1.p1";
    scene.tracks[0].insertFx[2].type = model::EffectType::TapeEcho;
    scene.tracks[0].insertFx[2].params[5] = 0.25;
    scene.patterns[0].setLock({0, 0, model::LockSlot::Fx3P6, 0.9, model::LockChange::Revert});
    scene.sendFx.type = model::EffectType::ChannelEq;
    scene.sendFx.shiftParams.emplace();
    scene.masterFx.type = model::EffectType::InsertDelay;
    DecodeReport report;
    auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(*restored == *project);
}

TEST_CASE("model codec: an LFO's second destination and signed depth round trip", "[services][codec][lfo2]")
{
    auto project = model::newProject();
    auto& lfo = project->scenes[0].tracks[0].lfo;
    lfo.destination = "playback.pitch";
    lfo.destination2 = "fx3.p1";
    lfo.depth2 = -64;
    DecodeReport report;
    auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(restored->scenes[0].tracks[0].lfo == lfo);
}

TEST_CASE("model codec: envelope routing and aftertouch settings round trip", "[services][codec][mod-routes]")
{
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.lfo.envelopeDestination = "fx3.p5";
    track.lfo.envelopeDepth = 38;
    track.lfo.envelopeAttack = 53;
    track.lfo.envelopeHold = 18;
    track.seq.condition = 2;
    project->scenes[0].patterns[0].loops.conditionLength[0] = 8;
    project->scenes[0].patterns[0].printedGenerator[0] = true;
    project->scenes[0].patterns[0].midiFxOff[0] = true;
    track.seq.probability = 70;
    project->scenes[0].patterns[0].setLock({15, 0, model::LockSlot::Condition, 37});
    project->scenes[0].patterns[0].setLock({15, 0, model::LockSlot::Probability, 45});
    track.lfo.envelopeDecay = 0;
    track.lfo.aftertouchDestination = "track.pan";
    track.lfo.aftertouchDepth = -33;
    project->scenes[0].tracks[1].midi.padAftertouchMode = 2;
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(*restored == *project);
}

TEST_CASE("model codec: a TIME STRETCH GRAIN track, its knobs and their locks round trip", "[services][codec][grain]")
{
    auto project = model::newProject();
    auto& playback = project->scenes[2].tracks[5].playback;
    playback.stretch = model::StretchMode::Grain;
    playback.grain = {17, -40, 127, 3, 99, 64};
    auto& pattern = project->scenes[2].patterns[1];
    pattern.setLock({4, 5, model::LockSlot::GrainSize, 90, model::LockChange::Hold});      // slot 63
    pattern.setLock({6, 5, model::LockSlot::GrainSpread, 12, model::LockChange::Revert});  // slot 66
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(restored->scenes[2].tracks[5].playback.stretch == model::StretchMode::Grain);
    CHECK(restored->scenes[2].tracks[5].playback.grain == playback.grain);
    REQUIRE(restored->scenes[2].patterns[1].lock(4, 5, model::LockSlot::GrainSize) != nullptr);
    CHECK(restored->scenes[2].patterns[1].lock(4, 5, model::LockSlot::GrainSize)->value == 90);
    REQUIRE(restored->scenes[2].patterns[1].lock(6, 5, model::LockSlot::GrainSpread) != nullptr);
    CHECK(*restored == *project);
    // A project without the field (written before GRAIN) reads the knobs' defaults.
    CHECK(model::newProject()->scenes[0].tracks[0].playback.grain
          == std::array<int, model::kGrainKnobs> {0, 32, 40, 80, 0, 0});
}

TEST_CASE("model codec: TWO BAND and TIME STRETCH step locks round trip", "[services][codec][stretch]")
{
    auto project = model::newProject();
    project->scenes[2].tracks[5].playback.stretch = model::StretchMode::TwoBand;
    project->scenes[2].patterns[1].setLock({4, 5, model::LockSlot::Stretch, 5, model::LockChange::Hold});
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(*restored == *project);
}

TEST_CASE("model codec: a TIME STRETCH WAVE track, its knobs and their locks round trip", "[services][codec][wave]")
{
    auto project = model::newProject();
    auto& playback = project->scenes[1].tracks[9].playback;
    playback.stretch = model::StretchMode::Wave;
    playback.wave = {64, -12, 3, 0, 90, 40};
    auto& pattern = project->scenes[1].patterns[2];
    pattern.setLock({1, 9, model::LockSlot::WavePosition, 120, model::LockChange::Hold});
    pattern.setLock({5, 9, model::LockSlot::WaveTone, 30, model::LockChange::Revert});
    DecodeReport report;
    const auto restored = roundTrip(*project, report);
    CHECK(report.warnings.empty());
    CHECK(restored->scenes[1].tracks[9].playback.stretch == model::StretchMode::Wave);
    CHECK(restored->scenes[1].tracks[9].playback.wave == playback.wave);
    REQUIRE(restored->scenes[1].patterns[2].lock(1, 9, model::LockSlot::WavePosition) != nullptr);
    CHECK(restored->scenes[1].patterns[2].lock(1, 9, model::LockSlot::WavePosition)->value == 120);
    REQUIRE(restored->scenes[1].patterns[2].lock(5, 9, model::LockSlot::WaveTone) != nullptr);
    CHECK(*restored == *project);
    // A project without the field (written before WAVE) reads the knobs' defaults.
    CHECK(model::newProject()->scenes[0].tracks[0].playback.wave
          == std::array<int, model::kWaveKnobs> {0, 0, 0, 127, 0, 127});
}

TEST_CASE("model codec: MIDI FX slots and per-pattern MIDI FX OFF round trip; empty ones are left out",
          "[services][codec][midi-fx]")
{
    auto p = model::newProject();
    const auto newSize = cbor::encode(toCbor(*p)).size();
    auto& slot = p->scenes[2].tracks[5].midiFx[1];
    slot.type = 5;
    slot.values = {4, 0, 3, 120, 1, 0, 0, 0, 0, 0, 0, 0};
    slot.bypass = true;
    p->scenes[2].tracks[5].midiFx[2].type = 8;
    p->scenes[2].tracks[5].midiFx[2].values[0] = -24;
    p->scenes[2].patterns[7].midiFxOff[5] = true;
    const auto bytes = cbor::encode(toCbor(*p));
    CHECK(bytes.size() > newSize);
    DecodeReport report;
    auto back = roundTrip(*p, report);
    CHECK(report.warnings.empty());
    CHECK(*back == *p);
    CHECK(back->scenes[2].tracks[5].midiFx[0] == model::MidiFxSlot {});
    CHECK(back->scenes[2].tracks[5].midiFx[1].bypass);
    CHECK(back->scenes[2].patterns[7].midiFxOff[5]);

    // Older files (no MIDI FX fields) read empty slots and no MIDI FX OFF.
    auto old = model::newProject();
    auto fromOld = roundTrip(*old, report);
    CHECK(fromOld->scenes[2].tracks[5].midiFx == std::array<model::MidiFxSlot, model::kMidiFxSlots> {});
    CHECK(cbor::encode(toCbor(*old)).size() == newSize);
}
