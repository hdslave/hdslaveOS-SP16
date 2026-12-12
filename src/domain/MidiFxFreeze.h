// FREEZE TO PATTERN (ported from tristantinus's SP-16 APP, its own design; written here for this sequencer's grid):
// what a MIDI or AS-1 track's MIDI FX chain plays for a pattern, written into real steps.
//
//   Refused (Freeze::why): a PLUGIN or audio track, no MIDI FX on the track (empty or bypassed slots), the pattern's
//   MIDI FX already OFF for the track, no playable notes, no empty pattern in the scene when copying, a
//   combined loop and condition cycle or opening tail longer than BAR MODE allows, or conflicting first and later chords.
//
//   Render  a private Engine (as domain/Render: its own bridge and EngineSync, fed a copy of the project in which the
//           scene's other tracks are silent) plays the pattern on loop at the scene's tempo with the project's SWING,
//           TRANSPOSE and MASTER KEY. A warm-up lets tails carry over as on loop playback. Aim for 16 bars or
//           40 seconds, whichever comes first, aligned to whole cycles (at least one) so the take starts on
//           the same phase as PLAY. With 1ST or !1ST, allow extra warm-up to hear the opening through the
//           BAR MODE limit and one more repeat. Compare it with the warmed take to determine which steps
//           need a condition. FOLLOW ACTIONS are off during rendering.
//   Length  the fewest whole cycles after which the output repeats (each note has its twin one period later,
//           within two samples). One cycle restarts the conditions and their loop together. Extend a repeating
//           take by whole cycles up to the BAR MODE limit when the opening has echoes that cross a boundary.
//           The capture window holds as many whole cycles as fit in four bars, or one longer cycle. For output
//           that never repeats (VELOCITY / ARP RANDOM, RATCHET PROBABILITY, DRUNK), keep the window as one
//           possible take (FreezeReport::repeats = false). Cut where no note is near to take a boundary note once.
//   Fit     notes at the same time (within one OFFSET unit, 1/48 step) with velocities within 2 and lengths within
//           a quarter step share a step as a chord (up to four; one on AS-1); the same key twice at the same time is
//           one note, the louder (merged). The chords take steps in their order, as many as fit and then as near to
//           their notes as possible, each step within its OFFSET range (±47/48 step) of the chord; the range is
//           measured from the swung grid point, as the playback adds SWING again. Step 1 never takes a negative offset
//           (the first pass after PLAY would not play it). A chord that still does not fit joins the nearest one
//           (moved), or is lost when that one holds its key already or is full (dropped).
//   Written the target is a copy of the source pattern (its motion lanes too) with the track's column replaced and
//           its MIDI FX OFF set, so it sounds like the source and the source keeps its MIDI FX. A track with a loop or
//           RATE of its own (POLYMETER) is back on the pattern's grid there: its frozen steps are 1/16 steps. Per step: the trigger
//           with the chord's velocity and offset, and the locks NOTE (less the track's TRANSPOSE, which playback adds
//           again), NOTE2–4 (intervals; OFF where the track's own would add a note), VELOCITY and LENGTH (0.25–64
//           steps: shorter notes play 0.25, counted as short), RETRIGGER CNT 1 and OFF SET where the track's own
//           would change the step, 1ST or !1ST for notes unique to one take, and ALWAYS and PROBABILITY 100
//           where the track defaults would gate the result again. A take made with GENERATE active plays
//           its printed steps while PATTERN OFF is set. Other patterns keep their live generator.
//           A frozen length longer than the source repeats the other tracks' columns and every motion lane, and what
//           counts the source's passes is kept where it can be (Longer).
//   Longer  a frozen pattern of N passes is one pass of the target. Other tracks with conditional triggers keep
//           counting the original passes on both grids. Each motion lane gets its points in every pass,
//           with the value a pass ends with and the next starts with at the pass end (repeatLane). RESET PATTERN, when
//           another track has a loop or RATE of its own that the restart with every pass changes (a pass holds no whole
//           number of its loops, or with SWING an odd number of its grid points), becomes the BARS reset of the
//           source's pass where there is one (1 BAR = 16 steps, 2 BARS = 32), so those loops still restart with every
//           source pass; else they restart with the longer pass (FreezeReport::loopsLonger). A FOLLOW ACTIONS COUNT of
//           the pattern or its tracks that N divides is divided by N (followScaled); one it does not, another
//           pattern's track rule the target's track rules can hand a track to, and the scene's own rule (it counts
//           plays, or bars decided at pass ends, and the scene's bars go on from the patterns played before) now count
//           the longer passes (followLonger). A chain counts its cycles with the rule of its first entry, so the
//           pattern's own divided COUNT fires N times sooner in a chain the target starts (followChain: the report
//           says so; chains are played, not stored). With SWING on an odd length, the other tracks' repeated steps
//           of every second pass sit on steps of the other parity, so they swing where the source's did not
//           (swingParity).
//           Another track's MIDI FX SWING whose pair of grid units, or LAID BACK's 8 steps, the length is no multiple
//           of can swing its steps elsewhere in later passes (midiFxSwing: the slot's period, not each note). The
//           other tracks count by their steps within the source's length. What the other tracks held past the
//           source's length (locks of a pattern made shorter) is
//           dropped where the source's steps repeat, and their loop that did not fit the source (so played it whole)
//           plays the target whole.
//   Target  the next empty pattern of the scene after the source (wrapping): no trigger and no lock; `replace`: the
//           source pattern itself (the track's MIDI FX OFF there then plays the frozen steps dry).
//
// The command is one undo step (FREEZE TO PATTERN). Selecting the target is the caller's (the engine's switch).
// Scenes, patterns and tracks 0-based. Message thread; deterministic for a given project.
#pragma once

#include "base/Limits.h"

#include <memory>
#include <string>

namespace edit
{
class Command;
}

namespace model
{
struct Project;
}

namespace domain::midifx
{
struct FreezeReport
{
    int target = -1;      // the pattern written
    int length = 0;       // its length in steps
    int passes = 0;       // the source's passes it holds
    int notes = 0;        // MIDI notes written
    int steps = 0;        // steps holding them
    int moved = 0, merged = 0, dropped = 0, shortNotes = 0;
    bool repeats = true;  // false: the output never repeated within the capture window
    // A target of several passes (MidiFxFreeze.h "Longer"):
    int resetBars = 0;    // RESET PATTERN became this many BARS
    int loopsLonger = 0;  // other tracks whose own loop now restarts with the longer pass
    int followScaled = 0; // FOLLOW ACTIONS rules whose COUNT was divided by the passes
    bool followChain = false; // the pattern's own was: a chain it starts counts its cycles, so fires `passes`x sooner
    int followLonger = 0; // rules that now count the longer passes
    bool swingParity = false;
    bool midiFxSwing = false; // another track's MIDI FX SWING can fall elsewhere in later passes
};

struct Freeze
{
    std::unique_ptr<edit::Command> command; // null: refused, `why` says why
    std::string why;
    bool noEmptyPattern = false; // refused for want of an empty pattern (`replace` would take the source)
    FreezeReport report;
};

// maxSteps: BAR MODE's longest pattern (model/BarMode.h): in 4 BARS the source plays, and so freezes, as its first 64
// steps, and the target is at most that long.
Freeze freezeToPattern(const model::Project&, int scene, int pattern, int track, bool replace = false,
                       int maxSteps = base::kStepsPerPattern);
} // namespace domain::midifx
