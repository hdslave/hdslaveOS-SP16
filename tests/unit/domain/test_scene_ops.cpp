// domain::scenes: the SCENE MANAGER's copy / paste / swap / delete of scenes, patterns, step ranges and tracks, the
// scene name and the selection — each edit one undo step restored bit-exactly, refusals as null.
#include "domain/SceneOps.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>

using namespace domain::scenes;

namespace
{
bool run(edit::CommandBus& bus, std::unique_ptr<edit::Command> c)
{
    if (! c)
        return false;
    bus.execute(std::move(c));
    return true;
}

// A project with some content: scene 1 named, pattern 1 of scene 1 with triggers and a lock on track 3.
std::unique_ptr<model::Project> sample()
{
    auto p = model::newProject();
    auto& s = p->scenes[0];
    s.name = "INTRO";
    s.tracks[2].volume = 77;
    auto& pat = s.patterns[0];
    pat.length = 16;
    for (int st = 0; st < 16; st += 4)
        pat.cells[2][static_cast<std::size_t>(st)].trig = model::Trig::Full;
    pat.setLock(model::StepLock {4, 2, model::LockSlot::Volume, 30.0, model::LockChange::Revert});
    pat.trackMutes[2] = true;
    return p;
}

const model::Pattern& pattern(const edit::CommandBus& b, int s, int p)
{
    return b.project().scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(p)];
}
} // namespace

TEST_CASE("scenes: scene copy / paste / swap / delete and undo")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    CHECK(hasContent(bus.project(), 0));
    CHECK_FALSE(hasContent(bus.project(), 1));

    Clipboard clip;
    CHECK_FALSE(clip.pasteScene(bus.project(), 1)); // empty clipboard
    REQUIRE(clip.copyScene(bus.project(), 0));
    CHECK_FALSE(clip.pastePattern(bus.project(), 1, 0)); // another kind
    CHECK_FALSE(clip.pasteScene(bus.project(), 0));      // no change
    REQUIRE(run(bus, clip.pasteScene(bus.project(), 5)));
    CHECK(bus.project().scenes[5] == original.scenes[0]);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    REQUIRE(run(bus, swapScenes(bus.project(), 0, 3)));
    CHECK(bus.project().scenes[3].name == "INTRO");
    CHECK(bus.project().scenes[0] == original.scenes[3]);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);
    CHECK_FALSE(swapScenes(bus.project(), 1, 1));
}

TEST_CASE("scenes: pattern copy / paste / swap / delete")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    Clipboard clip;
    REQUIRE(clip.copyPattern(bus.project(), 0, 0));
    REQUIRE(run(bus, clip.pastePattern(bus.project(), 2, 7)));
    CHECK(pattern(bus, 2, 7) == original.scenes[0].patterns[0]);
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 0, 1)));
    CHECK(pattern(bus, 0, 1) == original.scenes[0].patterns[0]);
    CHECK(pattern(bus, 0, 0) == model::Pattern {});
    CHECK_FALSE(resetPattern(bus.project(), 0, 0)); // already the default
    REQUIRE(run(bus, resetPattern(bus.project(), 0, 1)));
    CHECK_FALSE(hasContent(pattern(bus, 0, 1)));
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    REQUIRE(run(bus, resetScene(bus.project(), 0)));
    CHECK(bus.project().scenes[0] == defaultScene(0));
    CHECK_FALSE(resetScene(bus.project(), 0));
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);
}

TEST_CASE("scenes: a pattern's motion lanes move with it")
{
    auto proj = sample();
    auto& t3 = proj->scenes[0].tracks[2];
    t3.motion.push_back(model::MotionLane {"filter.cutoff", 0, {{0.0, 0.25}, {8.0, 0.75}}, {}});
    t3.motion.push_back(model::MotionLane {"pan", 3, {{2.0, -10.0}}, {}});
    edit::CommandBus bus(std::move(proj));
    const auto original = bus.project();
    const auto lanes = [&](int s, int t) -> const std::vector<model::MotionLane>& {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].motion;
    };
    const auto count = [&](int s, int t, int pat) {
        return std::count_if(lanes(s, t).begin(), lanes(s, t).end(), [&](const auto& l) { return l.pattern == pat; });
    };

    // Swap in one scene: pattern 1's lane goes to 2, pattern 4's lane stays.
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 0, 1)));
    CHECK(count(0, 2, 0) == 0);
    CHECK(count(0, 2, 1) == 1);
    CHECK(count(0, 2, 3) == 1);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Swap across scenes: the lane goes to the other scene's track.
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 1, 5)));
    CHECK(count(0, 2, 0) == 0);
    REQUIRE(count(1, 2, 5) == 1);
    CHECK(lanes(1, 2).back().points.size() == 2);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Paste brings the lanes, delete drops them.
    Clipboard clip;
    REQUIRE(clip.copyPattern(bus.project(), 0, 0));
    REQUIRE(run(bus, clip.pastePattern(bus.project(), 0, 7)));
    CHECK(count(0, 2, 0) == 1);
    CHECK(count(0, 2, 7) == 1);
    CHECK_FALSE(clip.pastePattern(bus.project(), 0, 7)); // nothing left to change
    REQUIRE(run(bus, resetPattern(bus.project(), 0, 0)));
    CHECK(count(0, 2, 0) == 0);
    CHECK(count(0, 2, 7) == 1);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // A pattern with lanes but no steps still swaps (the lanes are its content).
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 3, 0, 4)));
    CHECK(count(0, 2, 4) == 1);
    CHECK_FALSE(swapPatterns(bus.project(), 0, 5, 0, 6)); // both empty
}

TEST_CASE("scenes: step ranges wrap at the pattern length (EDT-005)")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 2, 4, 4)); // steps 5–8 of track 3: a trigger and a lock on step 5
    CHECK_FALSE(clip.copySteps(bus.project(), 0, 0, 2, base::kStepsPerPattern - 2, 4)); // past the matrix
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 0, 0, 5, 14))); // onto track 6 from step 15: wraps to 15, 16, 1, 2
    const auto& p = pattern(bus, 0, 0);
    CHECK(p.cells[5][14].trig == model::Trig::Full);
    CHECK(p.cells[5][15].empty());
    CHECK(p.cells[5][0].empty());
    REQUIRE(p.lock(14, 5, model::LockSlot::Volume) != nullptr);
    CHECK(p.lock(14, 5, model::LockSlot::Volume)->value == 30.0);
    CHECK(p.lock(4, 2, model::LockSlot::Volume) != nullptr); // the source keeps its lock

    REQUIRE(run(bus, clearSteps(bus.project(), 0, 0, -1, 0, 16)));
    CHECK_FALSE(hasContent(pattern(bus, 0, 0)));
    CHECK(pattern(bus, 0, 0).locks.empty());
    CHECK_FALSE(clearSteps(bus.project(), 0, 0, -1, 0, 16)); // nothing left
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // A 32-step span into a 16-step pattern keeps its matrix positions (EDT-006).
    REQUIRE(clip.copySteps(bus.project(), 0, 0, -1, 0, 32));
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 1, 0, -1, 8)));
    CHECK(pattern(bus, 1, 0).cells[2][8].trig == model::Trig::Full);
    CHECK(pattern(bus, 1, 0).cells[2][20].trig == model::Trig::Full); // step 13 → 21, beyond the length, kept
}

TEST_CASE("scenes: batch range paste keeps locks sorted across a wrap")
{
    auto project = model::newProject();
    constexpr int bar = base::kStepsPerBar;
    auto& source = project->scenes[0].patterns[0];
    auto& target = project->scenes[0].patterns[1];
    source.length = target.length = 2 * bar;
    source.setLock({0, 0, model::LockSlot::Volume, 55.0});
    source.cells[0][bar + 2].trig = model::Trig::Full;
    for (int s = 0; s < bar; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto step = static_cast<std::uint8_t>(s);
            const auto track = static_cast<std::uint8_t>(t);
            source.setLock({static_cast<std::uint8_t>(bar + step), track, model::LockSlot::Volume, 40.0,
                            model::LockChange::Ring});
            target.setLock({step, track, model::LockSlot::Pan, 10.0});
        }

    constexpr int first = 2 * bar - 2;
    edit::CommandBus bus(std::move(project));
    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, -1, bar, bar));
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 0, 1, -1, first)));
    const auto& result = pattern(bus, 0, 1);
    CHECK(std::is_sorted(result.locks.begin(), result.locks.end(), model::StepLock::before));
    CHECK(result.locks.size() == (bar + 2) * base::kTracks);
    CHECK(result.cells[0][0].trig == model::Trig::Full);
    CHECK(result.lock(0, 0, model::LockSlot::Pan) == nullptr);
    const auto* atDestination = result.lock(first, 0, model::LockSlot::Volume);
    REQUIRE(atDestination != nullptr);
    CHECK(atDestination->value == 40.0);
    CHECK(result.lock(bar - 2, 0, model::LockSlot::Pan) != nullptr);
    const auto* wrapped = result.lock(0, base::kTracks - 1, model::LockSlot::Volume);
    REQUIRE(wrapped != nullptr);
    CHECK(wrapped->change == model::LockChange::Ring);
    REQUIRE(run(bus, clearSteps(bus.project(), 0, 1, 0, 0, bar)));
    CHECK(result.lock(0, 0, model::LockSlot::Volume) == nullptr);
    CHECK(result.lock(0, 1, model::LockSlot::Volume) != nullptr);
    REQUIRE(bus.undo());
    CHECK(result.lock(0, 0, model::LockSlot::Volume) != nullptr);
}

TEST_CASE("scenes: pasting into an inactive bar keeps the active bar intact")
{
    auto project = model::newProject();
    project->scenes[0].patterns[0].cells[2][0].trig = model::Trig::Full;
    edit::CommandBus bus(std::move(project));
    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 2, 0, base::kStepsPerBar));
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 0, 1, 2, 2 * base::kStepsPerBar)));
    const auto& destination = pattern(bus, 0, 1);
    CHECK(destination.length == base::kStepsPerBar);
    CHECK(destination.cells[2][0].empty());
    CHECK(destination.cells[2][2 * base::kStepsPerBar].trig == model::Trig::Full);
}

TEST_CASE("scenes: step range no-ops ignore other locks and keep stored cell edits")
{
    auto project = model::newProject();
    auto& target = project->scenes[0].patterns[1];
    target.setLock({1, 3, model::LockSlot::Volume, 30.0}); // inside the wrapped part of the paste
    target.setLock({1, 4, model::LockSlot::Volume, 40.0}); // a different track
    target.setLock({8, 4, model::LockSlot::Volume, 50.0});
    const model::StepCell stored {model::Trig::Off, 50};
    target.cells[3][40] = stored;
    edit::CommandBus bus(std::move(project));

    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 3, 0, 4));
    CHECK_FALSE(clip.pasteSteps(bus.project(), 0, 1, 3, 8));
    CHECK_FALSE(clearSteps(bus.project(), 0, 1, 3, 8, 4));
    CHECK_FALSE(bus.canUndo());

    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 0, 1, 3, 14)));
    const auto& result = pattern(bus, 0, 1);
    CHECK(result.lock(1, 3, model::LockSlot::Volume) == nullptr);
    CHECK(result.lock(1, 4, model::LockSlot::Volume) != nullptr);
    CHECK_FALSE(clip.pasteSteps(bus.project(), 0, 1, 3, 14));
    REQUIRE(bus.undo());
    CHECK(result.lock(1, 3, model::LockSlot::Volume) != nullptr);

    REQUIRE(run(bus, clearSteps(bus.project(), 0, 1, 3, 40, 1)));
    CHECK(result.cells[3][40] == model::StepCell {});
    REQUIRE(bus.undo());
    CHECK(result.cells[3][40] == stored);
}

TEST_CASE("scenes: an oversized paste wraps in the four- or eight-bar sequence grid")
{
    const int grid = GENERATE(64, 128);
    const int destinationLength = grid - 32;
    constexpr int first = base::kStepsPerBar;
    auto project = model::newProject();
    auto& source = project->scenes[0].patterns[0];
    source.length = grid;
    source.cells[0][grid - first].trig = model::Trig::Full;
    source.setLock({static_cast<std::uint8_t>(grid - first), 0, model::LockSlot::Volume, 30.0});
    project->scenes[0].patterns[1].length = destinationLength;
    edit::CommandBus bus(std::move(project));

    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 0, 0, grid));
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 0, 1, 0, first)));
    const auto& pasted = pattern(bus, 0, 1);
    CHECK(pasted.length == destinationLength);
    CHECK(pasted.cells[0][0].trig == model::Trig::Full);
    CHECK(pasted.cells[0][64].empty());
    const auto* lock = pasted.lock(0, 0, model::LockSlot::Volume);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 30.0);
}

TEST_CASE("scenes: wrapped step edits retain only the affected cells and locks for undo")
{
    auto project = model::newProject();
    auto& source = project->scenes[0].patterns[0];
    auto& target = project->scenes[0].patterns[1];
    source.cells[2][0].trig = target.cells[6][14].trig = model::Trig::Full;
    source.cells[2][2].trig = target.cells[6][0].trig = model::Trig::Param;
    source.setLock({0, 2, model::LockSlot::Volume, 30.0});
    source.setLock({2, 2, model::LockSlot::Pan, 20.0});
    target.setLock({14, 6, model::LockSlot::Volume, 30.0});
    target.setLock({0, 6, model::LockSlot::Pan, 20.0});
    target.setLock({15, 6, model::LockSlot::Pan, 40.0}); // extra lock after the clip's last lock
    target.setLock({14, 7, model::LockSlot::Volume, 50.0});
    target.setLock({7, 6, model::LockSlot::Volume, 60.0});
    target.setLock({40, 6, model::LockSlot::Volume, 70.0});
    target.cells[6][40].trig = model::Trig::Half;
    target.trackMutes[6] = true;
    const auto original = target;
    edit::CommandBus bus(std::move(project));

    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 2, 0, 4));
    const auto paste = [&] { return clip.pasteSteps(bus.project(), 0, 1, 6, 14); };
    REQUIRE(run(bus, paste()));
    REQUIRE(bus.history().undoDepth() == 1);
    CHECK(bus.history().bytes() < sizeof(model::Pattern));
    auto pasted = original;
    CHECK(pasted.clearLock(15, 6, model::LockSlot::Pan));
    CHECK(pattern(bus, 0, 1) == pasted);
    CHECK_FALSE(paste());
    REQUIRE(bus.undo());
    CHECK(pattern(bus, 0, 1) == original);
    REQUIRE(bus.redo());
    CHECK(pattern(bus, 0, 1) == pasted);

    REQUIRE(run(bus, clearSteps(bus.project(), 0, 1, 6, 0, 2)));
    REQUIRE(bus.undo());
    CHECK(pattern(bus, 0, 1) == pasted);
    REQUIRE(bus.redo());
    auto cleared = pasted;
    cleared.cells[6][0] = {};
    CHECK(cleared.clearLock(0, 6, model::LockSlot::Pan));
    CHECK(pattern(bus, 0, 1) == cleared);
}

TEST_CASE("scenes: tracks with and without their sequence, the pool check")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    Clipboard clip;
    REQUIRE(clip.copyTrack(bus.project(), 0, 2, true));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, true)));
    const auto& s1 = bus.project().scenes[1];
    CHECK(s1.tracks[9].volume == 77);
    CHECK(s1.patterns[0].cells[9][0].trig == model::Trig::Full);
    CHECK(s1.patterns[0].trackMutes[9]);
    REQUIRE(s1.patterns[0].lock(4, 9, model::LockSlot::Volume) != nullptr);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, false))); // the settings only
    CHECK(bus.project().scenes[1].tracks[9].volume == 77);
    CHECK_FALSE(hasContent(bus.project().scenes[1].patterns[0]));
    REQUIRE(bus.undo());

    REQUIRE(run(bus, resetTrack(bus.project(), 0, 2, true)));
    CHECK(bus.project().scenes[0].tracks[2] == defaultTrack(2));
    CHECK_FALSE(hasContent(pattern(bus, 0, 0)));
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // A track that plays a sample the pool does not know (a clip from another project) is refused.
    auto other = sample();
    other->scenes[0].tracks[2].playback.sample = "sha:unknown";
    Clipboard foreign;
    REQUIRE(foreign.copyTrack(*other, 0, 2, false));
    CHECK_FALSE(foreign.pasteTrack(bus.project(), 0, 4, false));
}

TEST_CASE("scenes: name and selection")
{
    edit::CommandBus bus(sample());
    REQUIRE(run(bus, renameScene(bus.project(), 1, "VERSE")));
    CHECK(bus.project().scenes[1].name == "VERSE");
    CHECK_FALSE(renameScene(bus.project(), 1, "VERSE"));
    REQUIRE(run(bus, renameScene(bus.project(), 1, std::string(40, 'x'))));
    CHECK(bus.project().scenes[1].name.size() == kMaxSceneName);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].name.empty());

    const auto depth = bus.history().undoDepth();
    REQUIRE(run(bus, setCurrent(bus.project(), 4, 2)));
    CHECK(bus.project().settings.currentScene == 4);
    CHECK(bus.project().settings.currentPattern == 2);
    CHECK(bus.history().undoDepth() == depth); // a selection is not an undo step
    CHECK_FALSE(setCurrent(bus.project(), 4, 2));

    // A pattern of a scene with a SCENE BPM sets the tempo; a scene without one keeps it.
    const double tempo = bus.project().settings.tempo;
    REQUIRE(run(bus, setCurrent(bus.project(), 3, 0)));
    CHECK(bus.project().settings.tempo == tempo);
    auto withBpm = sample();
    withBpm->scenes[5].bpm = 93.5;
    edit::CommandBus bpmBus(std::move(withBpm));
    REQUIRE(run(bpmBus, setCurrent(bpmBus.project(), 5, 1)));
    CHECK(bpmBus.project().settings.tempo == 93.5);
}

TEST_CASE("scenes: TRACK NAME (freesp16) — trimmed, at most 16 characters, empty again, one undo step each")
{
    edit::CommandBus bus(sample());
    CHECK(normalizeTrackName("  KICK  ") == "KICK");
    CHECK(normalizeTrackName("ABCDEFGHIJKLMNOPQRS") == "ABCDEFGHIJKLMNOP");
    const std::string turtle = "\xC5\xBC\xC3\xB3\xC5\x82w "; // "żółw ": 5 code points, 8 bytes
    CHECK(normalizeTrackName(turtle + turtle + turtle + turtle) ==
          "\xC5\xBC\xC3\xB3\xC5\x82w \xC5\xBC\xC3\xB3\xC5\x82w \xC5\xBC\xC3\xB3\xC5\x82w \xC5\xBC"); // 16 code points
    CHECK(normalizeTrackName("ABCDEFGHIJKLMNO PQ") == "ABCDEFGHIJKLMNO"); // the cut ends on a space: dropped
    REQUIRE(run(bus, renameTrack(bus.project(), 2, 5, " CLAP ")));
    CHECK(bus.project().scenes[2].tracks[5].name == "CLAP");
    CHECK_FALSE(renameTrack(bus.project(), 2, 5, "CLAP")); // unchanged: nothing
    CHECK_FALSE(renameTrack(bus.project(), 2, 16, "X"));   // no such track
    REQUIRE(run(bus, renameTrack(bus.project(), 2, 5, "")));
    CHECK(bus.project().scenes[2].tracks[5].name.empty()); // the sample's name again
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[2].tracks[5].name == "CLAP");
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[2].tracks[5].name.empty());
}

TEST_CASE("scenes: XFADER groups per pattern (freesp16)")
{
    edit::CommandBus bus(sample());
    const auto& pat = [&]() -> const model::Pattern& { return bus.project().scenes[2].patterns[5]; };
    for (int t = 0; t < base::kTracks; ++t) // a pattern never set: 1–8 in A, 9–16 in B
        CHECK(pat().xfadeB[static_cast<std::size_t>(t)] == (t >= 8));
    REQUIRE(run(bus, setXfadeGroup(bus.project(), 2, 5, 0, true)));
    CHECK(pat().xfadeB[0]);
    CHECK_FALSE(bus.project().scenes[2].patterns[4].xfadeB[0]); // the other patterns keep theirs
    CHECK_FALSE(setXfadeGroup(bus.project(), 2, 5, 0, true));    // no change, no command
    CHECK_FALSE(setXfadeGroup(bus.project(), 2, 5, 16, false));  // out of range
    REQUIRE(bus.undo());                                         // one step
    CHECK_FALSE(pat().xfadeB[0]);
}

TEST_CASE("scenes: POLYMETER's track loop and RATE travel with the track's column", "[polymeter]")
{
    auto p = sample();
    auto& pat = p->scenes[0].patterns[0];
    pat.loops.length[2] = 12;
    pat.loops.conditionLength[2] = 8;
    pat.printedGenerator[2] = true;
    pat.midiFxOff[2] = true;
    pat.loops.start[2] = 2;
    pat.loops.rate[2] = model::TrackRate::Eighth;
    pat.loops.reset = model::PhaseReset::Bar1;
    edit::CommandBus bus(std::move(p));
    const auto original = bus.project();
    Clipboard clip;
    REQUIRE(clip.copyTrack(bus.project(), 0, 2, true));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, true)));
    const auto& pasted = pattern(bus, 1, 0).loops;
    CHECK(pasted.length[9] == 12);
    CHECK(pasted.conditionLength[9] == 8);
    CHECK(pattern(bus, 1, 0).generatorFrozen(9));
    CHECK(pasted.start[9] == 2);
    CHECK(pasted.rate[9] == model::TrackRate::Eighth);
    CHECK(pasted.reset == model::PhaseReset::Free); // RESET belongs to the pattern, not the track
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    REQUIRE(run(bus, exchangeTracks(bus.project(), 0, 2, 5)));
    CHECK(pattern(bus, 0, 0).loops.length[5] == 12);
    CHECK(pattern(bus, 0, 0).loops.conditionLength[5] == 8);
    CHECK(pattern(bus, 0, 0).generatorFrozen(5));
    CHECK_FALSE(pattern(bus, 0, 0).printedGenerator[2]);
    CHECK(pattern(bus, 0, 0).loops.conditionLength[2] == 0);
    CHECK(pattern(bus, 0, 0).loops.length[2] == 0);
    CHECK(pattern(bus, 0, 0).loops.rate[5] == model::TrackRate::Eighth);
    REQUIRE(bus.undo());

    REQUIRE(run(bus, resetTrack(bus.project(), 0, 2, true)));
    CHECK(pattern(bus, 0, 0).loops.length[2] == 0);
    CHECK(pattern(bus, 0, 0).loops.rate[2] == model::TrackRate::Sixteenth);
    CHECK(pattern(bus, 0, 0).loops.conditionLength[2] == 0);
}

TEST_CASE("scenes: FOLLOW ACTIONS' fields, clamps, undo, and a track's rule with its column", "[follow]")
{
    edit::CommandBus bus(sample());
    const auto original = bus.project();
    using F = FollowField;
    using A = model::FollowAction;
    // The scene's rule: STOP, COUNT 4 BARS.
    REQUIRE(run(bus, setFollow(bus.project(), 2, 5, kSceneRule, F::Action, static_cast<int>(A::Stop))));
    REQUIRE(run(bus, setFollow(bus.project(), 2, 5, kSceneRule, F::Count, 4)));
    REQUIRE(run(bus, setFollow(bus.project(), 2, 5, kSceneRule, F::Unit, 1)));
    const auto& sr = bus.project().scenes[2].follow;
    CHECK(sr.action == A::Stop);
    CHECK(sr.count == 4);
    CHECK(sr.bars);
    // A pattern's rule: GOTO 12, CHANCE clamped to 100; COUNT clamped to 64; a pattern's COUNT is in plays only.
    REQUIRE(run(bus, setFollow(bus.project(), 0, 0, kPatternRule, F::Action, static_cast<int>(A::Goto))));
    REQUIRE(run(bus, setFollow(bus.project(), 0, 0, kPatternRule, F::Target, 11)));
    REQUIRE(run(bus, setFollow(bus.project(), 0, 0, kPatternRule, F::Count, 200)));
    CHECK_FALSE(setFollow(bus.project(), 0, 0, kPatternRule, F::Chance, 300)); // already 100
    CHECK_FALSE(setFollow(bus.project(), 0, 0, kPatternRule, F::Unit, 1));
    const auto& pr = bus.project().scenes[0].patterns[0].follow;
    CHECK(pr.action == A::Goto);
    CHECK(pr.target == 11);
    CHECK(pr.count == 64);
    // A track has no STOP (the action stops at GOTO).
    REQUIRE(run(bus, setFollow(bus.project(), 0, 0, 2, F::Action, static_cast<int>(A::Stop))));
    CHECK(bus.project().scenes[0].patterns[0].trackFollow[2].action == A::Goto);
    REQUIRE(run(bus, setFollow(bus.project(), 0, 0, 2, F::Chance, 25)));
    CHECK_FALSE(setFollow(bus.project(), 0, 0, 16, F::Chance, 25)); // no track 17
    CHECK_FALSE(setFollow(bus.project(), 16, 0, kSceneRule, F::Count, 2)); // no scene 17

    // The track's rule travels with its column.
    Clipboard clip;
    REQUIRE(clip.copyTrack(bus.project(), 0, 2, true));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, true)));
    CHECK(pattern(bus, 1, 0).trackFollow[9].chance == 25);
    REQUIRE(bus.undo());
    REQUIRE(run(bus, exchangeTracks(bus.project(), 0, 2, 5)));
    CHECK(pattern(bus, 0, 0).trackFollow[5].action == A::Goto);
    CHECK_FALSE(pattern(bus, 0, 0).trackFollow[2].on());
    REQUIRE(bus.undo());
    while (bus.undo())
    {
    }
    CHECK(bus.project() == original);
}
