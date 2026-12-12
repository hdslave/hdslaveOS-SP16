// The SCENE MANAGER's edits (EDT-001…012, SCN-021; v1 core/edit/EditOps + EditCommands ported): copy / paste / swap /
// delete of scenes, patterns, step ranges and tracks, the scene name, and the current scene / pattern. Edits are one
// undo step, grouped where they touch several slots. Whole slots use edit::Exchange; step ranges exchange the selected
// cells and locks. domain::EngineSync re-installs what each exchange names.
//
// The session's one clipboard (EDT-010) holds the last COPY of any kind; a paste of another kind is refused. A scene or
// track clip carries sample references by id: it pastes only where the project's pool knows those ids (EDT-011).
// Delete = back to the defaults of that slot (the slots always exist, EDT-003 / EDT-012). A factory returns null when
// the edit is refused or changes nothing. Message thread only.
#pragma once

#include "base/Limits.h"
#include "edit/Command.h"
#include "model/Project.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace domain::scenes
{
// The slots a new project has (track n and scene n take palette colour n).
model::Scene defaultScene(int scene);
model::Track defaultTrack(int track);
bool hasContent(const model::Pattern&) noexcept;            // any trigger
bool hasContent(const model::Project&, int scene) noexcept; // any pattern with content, a sample or a name

// The track's column of a pattern: its cells, locks and per-pattern track settings.
struct Column
{
    model::TrackSteps cells {};
    std::vector<model::StepLock> locks {}; // track = 0 (re-targeted on paste)
    bool mute = false, solo = false, xfadeB = false;
    // POLYMETER: the track's own loop and RATE (model::TrackLoops) travel with its column.
    std::uint8_t loopStart = 0, loopLength = 0, conditionLength = 0;
    model::TrackRate rate = model::TrackRate::Sixteenth;
    model::FollowRule follow {}; // FOLLOW ACTIONS: the track's rule in the pattern
    bool midiFxOff = false; // the pattern's MIDI FX OFF for the track (FREEZE TO PATTERN)
    bool printedGenerator = false;
    model::PatternMidiProgram midiProgram {};
};
Column columnOf(const model::Pattern&, int track);
void putColumn(model::Pattern&, int track, const Column&);

class Clipboard
{
public:
    enum class Kind : std::uint8_t
    {
        None,
        Scene,
        Pattern,
        Steps,
        Track
    };
    Kind kind() const noexcept { return kind_; }
    void clear();

    bool copyScene(const model::Project&, int scene);
    bool copyPattern(const model::Project&, int scene, int pattern);
    // `track` −1 = every track; steps [first, first + count) of the pattern (count ≥ 1).
    bool copySteps(const model::Project&, int scene, int pattern, int track, int first, int count);
    // `track` −1 copies all tracks. Paste requires the same selection size.
    bool copyTrack(const model::Project&, int scene, int track, bool withSequence);

    // Pattern: each track's copied motion lanes, to change before pastePattern (FREEZE TO PATTERN lays them over its
    // passes).
    std::vector<std::vector<model::MotionLane>>& patternLanes() noexcept { return motion_; }

    std::unique_ptr<edit::Command> pasteScene(const model::Project&, int scene) const;
    std::unique_ptr<edit::Command> pastePattern(const model::Project&, int scene, int pattern) const;
    // Source step first + i goes to `first` + i, wrapping at the active length if the span fits and starts in it,
    // otherwise in the four- or eight-bar grid. `track` −1 = the copied tracks as they were; a
    // single-track clip pastes onto `track` (any track when −1: its own). maxSteps: BAR MODE's longest pattern
    // (model/BarMode.h): in 4 BARS the active length is the one that plays and the grid is four bars, and a clip longer
    // than that (copied in 8 BARS) is not pasted.
    std::unique_ptr<edit::Command> pasteSteps(const model::Project&, int scene, int pattern, int track, int first,
                                              int maxSteps = base::kStepsPerPattern) const;
    std::unique_ptr<edit::Command> pasteTrack(const model::Project&, int scene, int track, bool withSequence) const;

private:
    Kind kind_ = Kind::None;
    std::unique_ptr<model::Scene> scene_;
    std::unique_ptr<model::Pattern> pattern_;
    std::vector<model::Track> tracks_;
    std::vector<Column> columns_; // Track with sequence: per pattern, then per track
    std::vector<std::vector<model::MotionLane>> motion_; // Pattern: each track's lanes of the copied pattern
    std::vector<model::StepCell> stepCells_; // Steps: only the selected range, track-major
    std::vector<model::StepLock> stepLocks_; // Steps: step offsets within the range, in StepLock order
    int stepsTrack_ = -1, stepsCount_ = 0;
    bool withSequence_ = false;
};

std::unique_ptr<edit::Command> swapScenes(const model::Project&, int a, int b);
std::unique_ptr<edit::Command> swapPatterns(const model::Project&, int sceneA, int patternA, int sceneB, int patternB);
// TRACK SETTING's swap (v1 EDT-002 with sequences): tracks `a` and `b` of `scene` exchange their whole settings and
// motion lanes and, in all 16 patterns, their columns (cells, locks, pattern mute / solo); the analog filter's INSERT
// TRACK follows its track (a scene that shares the project's settings takes its own copy). One undo step whose changes
// carry an edit::TrackExchange record, so the engine moves what is sounding and the hosts move what they hold instead
// of reloading. Null when it changes nothing.
std::unique_ptr<edit::Command> exchangeTracks(const model::Project&, int scene, int a, int b);
std::unique_ptr<edit::Command> resetScene(const model::Project&, int scene);
std::unique_ptr<edit::Command> resetPattern(const model::Project&, int scene, int pattern);
std::unique_ptr<edit::Command> clearSteps(const model::Project&, int scene, int pattern, int track, int first, int count);
// `track` −1 resets all tracks in one undo step.
std::unique_ptr<edit::Command> resetTrack(const model::Project&, int scene, int track, bool withSequence);
// SCENE NAME (one undo step; at most kMaxSceneName bytes are kept).
inline constexpr std::size_t kMaxSceneName = 32; // lint-ok: a text length, not a count
std::unique_ptr<edit::Command> renameScene(const model::Project&, int scene, std::string_view name);
// TRACK NAME (freesp16; one undo step): the track's own name, shown instead of its sample's (HOME's tiles, TRACK
// MENU). Spaces at the ends are dropped and at most kMaxTrackName characters (UTF-8 code points) kept; empty = the
// sample's name again. Null = nothing changes.
inline constexpr int kMaxTrackName = 16;
std::string normalizeTrackName(std::string_view name);
std::unique_ptr<edit::Command> renameTrack(const model::Project&, int scene, int track, std::string_view name);
// XFADER GROUP (freesp16; one undo step): track's crossfader group in a pattern (true = B). Null = nothing changes.
std::unique_ptr<edit::Command> setXfadeGroup(const model::Project&, int scene, int pattern, int track, bool groupB);
// MOTION RECORD (one point of a lane): `value` at `step` (its 1/8 step) of the lane (track, key, pattern), made ON when
// new. An existing lane that is OFF is turned ON with the point when `turnOn` (UTILITY's REC INTO OFF LANE: TURN ON),
// else it stays OFF and keeps the point for when it is turned ON. Null = MOTION RECORD is off on the track, an unknown
// key, or the point is there already.
std::unique_ptr<edit::Command> recordMotionPoint(const model::Project&, int scene, int pattern, int track,
                                                std::string_view key, double step, double value, bool turnOn = true);
std::unique_ptr<edit::Command> setMotionLane(const model::Project&, int scene, int pattern, int track, std::string_view key,
                                            bool clear);
// MOTION RECORD (one undo step with the pass): the points of the lane (track, key, pattern) at positions in [from, to)
// steps go, where a move passed over them. Null = MOTION RECORD is off on the track or nothing is there.
std::unique_ptr<edit::Command> eraseMotionSpan(const model::Project&, int scene, int pattern, int track,
                                              std::string_view key, double from, double to);
// RECORDED MOTION's CLEAR ALL (one undo step): every lane of the track in the pattern goes. Null = none is there.
std::unique_ptr<edit::Command> clearMotionLanes(const model::Project&, int scene, int pattern, int track);
// TRACK TYPE (ported from tristantinus's SP-16 APP, its own design): the track's new type and, as one undo step, its
// MOTION RECORD lanes dropped in every pattern of the scene (they hold the old type's parameters). `dropped` = how
// many lanes went. Entering SAMPLE or PLUGIN also sets its velocity default. Null for a plain TRACK TYPE edit.
std::unique_ptr<edit::Command> changeTrackType(const model::Project&, int scene, int track, double type, int& dropped);
// The selection the project keeps (ProjectSettings::currentScene / currentPattern, saved with it and read when no
// engine runs): not an undo step and not an edit the engine hears (the engine made the switch).
std::unique_ptr<edit::Command> setCurrent(const model::Project&, int scene, int pattern);
// FOLLOW ACTIONS (ported from tristantinus's SP-16 APP; one undo step, turns of one field coalesce): one field of the
// scene's rule (`track` kSceneRule), the pattern's (kPatternRule) or a track's of the pattern. Values are clamped
// (COUNT 1–64, CHANCE 1–100, GOTO 0–15); a track has no STOP and only the scene's COUNT may be in bars (UNIT 1).
// Null = nothing changes.
inline constexpr int kSceneRule = -2, kPatternRule = -1;
enum class FollowField : std::uint8_t { Action, Count, Chance, Target, Unit };
std::unique_ptr<edit::Command> setFollow(const model::Project&, int scene, int pattern, int track, FollowField field,
                                         int value);
} // namespace domain::scenes
