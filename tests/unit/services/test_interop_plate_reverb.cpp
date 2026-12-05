// A track insert's "Reverb" in a stock-format project is the SP-16 APP plate: FX1/FX2 from the stock node, FX3 (and
// an empty FX1/FX2 his extensions fill) from the Tristan reader, each with its six [name, 0..1] knobs; the Send and
// Master buses keep REVERB. The export writes the plate back under that name, writes hdslaveOS's own insert REVERB
// as Off (its sidecar brings it back), and sidecars hashed under the earlier reading still restore.
#include "base/Sha256.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/store/ModelCodec.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <string>
#include <utility>
#include <vector>

using namespace services::interop::sp16;
using model::EffectType;

namespace
{
using Knobs = std::array<double, base::kKnobs>;

constexpr Knobs kFx1 {0.1, 0.2, 0.3, 0.4, 0.5, 0.6};
constexpr Knobs kFx3 {0.9, 0.75, 0.5, 0.25, 0.125, 1.0};
constexpr Knobs kChorus {0.5, 0.5, 0.5, 0.5, 0.5, 0.5};
constexpr Knobs kSend {0.05, 0.35, 0.45, 0.55, 0.65, 0.85};
constexpr Knobs kMaster {0.15, 0.25, 0.35, 0.45, 0.55, 0.95};

Var knobs(const Knobs& v)
{
    std::vector<Var> pairs;
    for (const double x : v)
        pairs.push_back(Var::ofArray({Var::ofString("None"), Var::ofDouble(x)}));
    return Var::ofArray(std::move(pairs));
}

Node effect(std::string node, std::string type, const Knobs& v, bool bypass = false)
{
    return Node {std::move(node),
                 {{"effectType", Var::ofString(std::move(type))}, {"params", knobs(v)}, {"bBypass", Var::ofBool(bypass)}},
                 {}};
}

// One scene, one track: FX1 "Reverb", FX2 Chorus, his FX3 "Reverb" (bypassed), Send and Master "Reverb".
Node stockTree(std::string fx1 = "Reverb")
{
    Node track {"TrackData0", {}, {effect("InsertFx0", std::move(fx1), kFx1), effect("InsertFx1", "Chorus", kChorus),
                                   effect("InsertFx2", "Reverb", kFx3, true)}};
    Node scene {"SceneData0", {}, {std::move(track), effect("SendFx", "Reverb", kSend),
                                   effect("MasterFx", "FxType_Reverb", kMaster)}};
    return Node {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {std::move(scene)}};
}

std::unique_ptr<model::Project> importOf(const Node& tree, std::string* report = nullptr)
{
    auto r = importTree(tree);
    REQUIRE(r);
    if (report != nullptr)
        *report = r.value().report.toText();
    return std::move(r.value().project);
}

Exported exportOf(const model::Project& p, const Node* original)
{
    auto r = exportTree(p, original);
    INFO((r ? std::string() : r.error().message));
    REQUIRE(r);
    return std::move(r.value());
}

const Node* child(const Node* n, std::string_view type)
{
    if (n == nullptr)
        return nullptr;
    for (const auto& c : n->children)
        if (c.type == type)
            return &c;
    return nullptr;
}

const Node* insertNode(const Node& root, std::string_view name)
{
    return child(child(child(&root, "SceneData0"), "TrackData0"), name);
}

std::string typeOf(const Node* fx)
{
    const auto* v = fx == nullptr ? nullptr : fx->prop("effectType");
    return v != nullptr && v->t == Var::T::String ? v->s : std::string {};
}

std::vector<double> valuesOf(const Node* fx)
{
    std::vector<double> out;
    const auto* v = fx == nullptr ? nullptr : fx->prop("params");
    if (v != nullptr && v->t == Var::T::Array)
        for (const auto& pair : v->a)
            out.push_back(pair.t == Var::T::Array && pair.a.size() == 2 && pair.a[1].isNumber() ? pair.a[1].number()
                                                                                                 : -1.0);
    return out;
}

std::vector<double> asVector(const Knobs& k) { return {k.begin(), k.end()}; }
} // namespace

TEST_CASE("plate import: a track insert's Reverb is the plate on FX1 and FX3; the buses keep REVERB",
          "[services][interop][plate-reverb]")
{
    const auto stock = stockTree();
    std::string report;
    auto p = importOf(stock, &report);
    INFO(report);
    CHECK(report.find("a track insert's Reverb is the SP-16 APP plate") != std::string::npos);
    CHECK(restoreTristanInline(stock, *p) == 1); // FX3 only: the importer already read FX1
    const auto& scene = p->scenes[0];
    const auto& fx = scene.tracks[0].insertFx;
    CHECK(fx[0].type == EffectType::PlateReverb);
    CHECK(fx[0].params == kFx1);
    CHECK_FALSE(fx[0].bypass);
    CHECK(fx[1].type == EffectType::Chorus);
    CHECK(fx[2].type == EffectType::PlateReverb);
    CHECK(fx[2].params == kFx3);
    CHECK(fx[2].bypass);
    CHECK(scene.sendFx.type == EffectType::Reverb);
    CHECK(scene.sendFx.params == kSend);
    CHECK(scene.masterFx.type == EffectType::Reverb);
    CHECK(scene.masterFx.params == kMaster);
}

TEST_CASE("plate import: a Reverb his extensions put in an empty FX2 is the plate", "[services][interop][plate-reverb]")
{
    // The Tristan sidecar adds what the stock node lacks, then reads the merged tree as below.
    auto bare = stockTree();
    auto& fx2 = bare.children[0].children[0].children[1];
    fx2.props.erase(fx2.props.begin()); // no effectType: the importer leaves FX2 Off
    auto p = importOf(bare);
    REQUIRE(p->scenes[0].tracks[0].insertFx[1].type == EffectType::Off);
    auto merged = stockTree();
    merged.children[0].children[0].children[1] = effect("InsertFx1", "Reverb", kChorus, true);
    restoreTristanInline(merged, *p);
    const auto& slot = p->scenes[0].tracks[0].insertFx[1];
    CHECK(slot.type == EffectType::PlateReverb);
    CHECK(slot.params == kChorus);
    CHECK(slot.bypass);
}

TEST_CASE("plate export: an insert plate is written as Reverb with its knobs and reads back",
          "[services][interop][plate-reverb]")
{
    const auto stock = stockTree();
    auto p = importOf(stock);
    restoreTristanInline(stock, *p);

    // Unedited: his FX1 node comes back as it was.
    const auto same = exportOf(*p, &stock);
    REQUIRE(insertNode(same.tree, "InsertFx0") != nullptr);
    CHECK(*insertNode(same.tree, "InsertFx0") == *insertNode(stock, "InsertFx0"));
    CHECK(*child(child(&same.tree, "SceneData0"), "SendFx") == *child(child(&stock, "SceneData0"), "SendFx"));

    // A knob edit is written under the same name and reads back as the plate.
    p->scenes[0].tracks[0].insertFx[0].params[2] = 0.875;
    const auto edited = exportOf(*p, &stock);
    CHECK(typeOf(insertNode(edited.tree, "InsertFx0")) == "Reverb");
    auto expected = asVector(kFx1);
    expected[2] = 0.875;
    CHECK(valuesOf(insertNode(edited.tree, "InsertFx0")) == expected);
    auto back = importOf(edited.tree);
    CHECK(back->scenes[0].tracks[0].insertFx[0].type == EffectType::PlateReverb);
    CHECK(back->scenes[0].tracks[0].insertFx[0].params[2] == 0.875);

    // Turned off, the slot is written Off (not left as the original's Reverb).
    p->scenes[0].tracks[0].insertFx[0].type = EffectType::Off;
    const auto off = exportOf(*p, &stock);
    CHECK(typeOf(insertNode(off.tree, "InsertFx0")) == "Off");
    CHECK(importOf(off.tree)->scenes[0].tracks[0].insertFx[0].type == EffectType::Off);
}

TEST_CASE("plate export: a new project's plates round trip on FX1 and FX2; a bus plate is Off, a bus REVERB stays",
          "[services][interop][plate-reverb]")
{
    auto p = model::newProject();
    auto& scene = p->scenes[0];
    scene.tracks[0].insertFx[0].type = EffectType::PlateReverb;
    scene.tracks[0].insertFx[0].params = kFx1;
    scene.tracks[0].insertFx[1].type = EffectType::PlateReverb;
    scene.tracks[0].insertFx[1].params = kFx3;
    scene.tracks[0].insertFx[1].bypass = true;
    scene.sendFx.type = EffectType::PlateReverb;
    scene.masterFx.type = EffectType::Reverb;
    scene.masterFx.params = kMaster;
    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    CHECK(typeOf(insertNode(e.tree, "InsertFx0")).ends_with("Reverb"));
    CHECK(valuesOf(insertNode(e.tree, "InsertFx0")) == asVector(kFx1));
    CHECK(valuesOf(insertNode(e.tree, "InsertFx1")) == asVector(kFx3));
    CHECK(typeOf(child(child(&e.tree, "SceneData0"), "SendFx")) == "Off");
    CHECK(text.find("PLATE REVERB") != std::string::npos);

    const auto again = importOf(e.tree);
    const auto& back = again->scenes[0];
    CHECK(back.tracks[0].insertFx[0].type == EffectType::PlateReverb);
    CHECK(back.tracks[0].insertFx[0].params == kFx1);
    CHECK(back.tracks[0].insertFx[1].type == EffectType::PlateReverb);
    CHECK(back.tracks[0].insertFx[1].params == kFx3);
    CHECK(back.tracks[0].insertFx[1].bypass);
    CHECK(back.sendFx.type == EffectType::Off);
    CHECK(back.masterFx.type == EffectType::Reverb);
    CHECK(back.masterFx.params == kMaster);
}

TEST_CASE("plate export: hdslaveOS's REVERB on a track insert is written Off; its sidecar brings it back",
          "[services][interop][plate-reverb]")
{
    auto p = model::newProject();
    auto& slot = p->scenes[0].tracks[0].insertFx[0];
    slot.type = EffectType::Reverb;
    slot.params = kSend;
    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    CHECK(typeOf(insertNode(e.tree, "InsertFx0")) == "Off");
    CHECK(text.find("a track insert's Reverb is read as PLATE REVERB") != std::string::npos);

    const auto sidecar = makeProjectSidecar(*p, e.tree);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    auto restored = importOf(e.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), e.tree, *restored));
    CHECK(restored->scenes[0].tracks[0].insertFx[0] == slot);
}

TEST_CASE("plate import: a sidecar hashed while an insert Reverb read as REVERB still restores",
          "[services][interop][plate-reverb]")
{
    namespace cbor = services::store::cbor;
    const auto stock = stockTree();
    auto p = importOf(stock);
    p->scenes[0].tracks[0].name = "KEEP";
    auto made = makeProjectSidecar(*p, stock);
    REQUIRE(made);
    auto decoded = cbor::decode(made.value());
    REQUIRE(decoded);

    // The stock hash as the earlier importer computed it: FX1 read as REVERB.
    auto earlier = importOf(stock);
    earlier->origin = {};
    REQUIRE(earlier->scenes[0].tracks[0].insertFx[0].type == EffectType::PlateReverb);
    earlier->scenes[0].tracks[0].insertFx[0].type = EffectType::Reverb;
    const auto bytes = cbor::encode(services::store::toCbor(*earlier));
    decoded.value().set("stock", base::Sha256::contentId(bytes));
    const auto sidecar = cbor::encode(decoded.value());

    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar, stock, *restored));
    CHECK(restored->scenes[0].tracks[0].name == "KEEP");
    CHECK(restored->scenes[0].tracks[0].insertFx[0].type == EffectType::PlateReverb);
}

TEST_CASE("plate import: a sidecar written before the plate gives a stock insert \"Reverb\" back as REVERB",
          "[services][interop][plate-reverb]")
{
    namespace cbor = services::store::cbor;
    const bool older = GENERATE(false, true);
    CAPTURE(older);
    const auto stock = stockTree(); // as hdslaveOS wrote its insert REVERB then: "Reverb" with its knobs
    auto p = importOf(stock);
    p->scenes[0].tracks[0].name = "KEEP";
    auto made = makeProjectSidecar(*p, stock);
    REQUIRE(made);
    auto decoded = cbor::decode(made.value());
    REQUIRE(decoded);
    if (older)
        decoded.value().set("plateReverb", cbor::Value(false)); // as before the plate was read
    const auto sidecar = cbor::encode(decoded.value());

    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar, stock, *restored));
    CHECK(restored->scenes[0].tracks[0].name == "KEEP");
    const auto& fx1 = restored->scenes[0].tracks[0].insertFx[0];
    CHECK(fx1.type == (older ? EffectType::Reverb : EffectType::PlateReverb));
    CHECK(fx1.params == kFx1);
    CHECK(restored->scenes[0].tracks[0].insertFx[1].type == EffectType::Chorus);
    CHECK(restored->scenes[0].sendFx.type == EffectType::Reverb);
}
