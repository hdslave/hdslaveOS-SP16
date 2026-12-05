// UNIVERSAL PROJECT LOADING › SP-16 APP: its TRANSIENT keeps MIX as knob 5 and CLIP (0 / 1) as knob 6; here MIX is
// knob 6 and CLIP the option (type1), and a step lock on its MIX follows MIX.
#include "services/interop/sp16/Importer.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

using namespace services::interop::sp16;

namespace
{
Var knobs(const std::array<double, base::kKnobs>& v)
{
    std::vector<Var> pairs;
    for (const double x : v)
        pairs.push_back(Var::ofArray({Var::ofString("None"), Var::ofDouble(x)}));
    return Var::ofArray(std::move(pairs));
}
} // namespace

TEST_CASE("sp16app: TRANSIENT's MIX and CLIP", "[universal][sp16app]")
{
    // ATTACK +50, SUSTAIN 0, SPEED 50, OUTPUT 0 dB, MIX 40 %, CLIP ON on FX3.
    const Node fx {"InsertFx2",
                   {{"effectType", Var::ofString("Sp16Transient")}, {"params", knobs({0.75, 0.5, 0.5, 0.5, 0.4, 1.0})}},
                   {}};
    Node stock {"ProjectData",
                {{"versionNo", Var::ofInt(3)}},
                {Node {"SceneData0", {}, {Node {"TrackData0", {}, {fx}}}}}};
    auto imported = importTree(stock);
    REQUIRE(imported);
    auto& p = *imported.value().project;
    // A lock on its MIX (knob 5) and one on its CLIP (knob 6), as the stock steps carry them.
    p.scenes[0].patterns[0].setLock({2, 0, model::fxLockSlot(2, 4), 0.25, {}});
    p.scenes[0].patterns[0].setLock({2, 0, model::fxLockSlot(2, 5), 1.0, {}});
    REQUIRE(restoreTristanInline(stock, p) >= 1);

    const auto& slot = p.scenes[0].tracks[0].insertFx[2];
    CHECK(slot.type == model::EffectType::Transient);
    CHECK(slot.params[0] == Catch::Approx(0.75));
    CHECK(slot.params[4] == 0.0);
    CHECK(slot.params[5] == Catch::Approx(0.4));
    CHECK(slot.type1 == 1);
    const auto& locks = p.scenes[0].patterns[0].locks;
    REQUIRE(locks.size() == 1);
    CHECK(locks[0].slot == model::fxLockSlot(2, 5));
    CHECK(locks[0].value == Catch::Approx(0.25));
}
