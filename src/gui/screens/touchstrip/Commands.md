# Touch strip controls

Hold strip **MODE** for half a second to open `utility.touchStrip.live` without interrupting HOLD.
A short tap cycles modes on release. SHIFT + MODE selects Scratch and SHIFT + HOLD keeps its
GENERATE shortcut. On desktop, hold F11 to open the editor. The two Utility shortcuts
`utility.touchStrip.user1` and `utility.touchStrip.user2` open ASSIGN for the indicated bank. Opening
either shortcut leaves the hardware mode unchanged. A mode button or ACTIVATE uses `ribbon.mode` with
the new mode in a. Aftertouch keeps its own editor and popup.

## Performance

Both USER banks start with the generator off. The order of fields in `model::touch::Arp` is part of the
file format. `ribbon.arp` sets field b to value c in bank a. `ribbon.preset` replaces that bank's arp settings
with preset b in one undo step. Presets 0 through 3 are Gate, Rate, Scale and Up & Down.

- The PLAY knobs set pitch, rate, gate, order, octaves and scale. The active strip axis overrides one knob
  during a gesture. The six rate zones go from a quarter to a thirty-second and include two triplets.
- Track Chord reads the selected track's notes. Held Keys takes live note IDs from the selected instrument.
  Its incoming notes are available to live recording. Generated notes bypass recording and the track chain.
  While running, ticks follow the transport grid. While stopped the first touch sets the phase.
- HOLD retains the current position and chord. Stop, a track change, a source change or strip takeover
  cancels the gesture. A finger already on the strip must lift before playing again. MODE cancels HOLD.
- XFADER and XY FX keep priority. The editor links to the active owner.

### Live scales

With Touch Arp on, turn knob 6 on PLAY to move through the scales. Tap **SCALES** or push the
selector to open the grid. Tap a root or turn knob 5 by semitones. Tap a scale tile, turn
knob 6 or turn the selector to change scales. **PIANO ROLL**, BACK or another selector push
returns to PLAY and gives knob 5 back to octaves.

**TRACK** follows the selected track's MIDI root. Tap C through B to move the whole arp phrase
to that root in the same octave. For example, changing C minor to D minor moves C, E♭ and G to
D, F and A. Tap **TRACK** to follow the track root again without changing the selected scale.
Each USER bank saves its own root choice across presets. The command `ribbon.root` takes
bank a and choice b (0 follows the track, 1 through 12 select C through B). Older projects open in TRACK mode.

The hardware **SCALE** button and pads stay available with the editor or grid open.
With **NOTES › TRACK CHORD**, play the pads normally over the arp. They keep the track's
own tuning. With **NOTES › HELD KEYS**, the pads supply the arp chord. Touch the strip
to hear it, or use HOLD to free a hand. The pads do not double the generated notes.

The pad layout always follows the track. For example, hold pad 3 on a C natural minor
track with the standard pad layout and pitch at zero. The input stays E♭. The arp plays
E♭ in C minor, F in D minor and F♯ in D major. TRACK returns the root to C and leaves
the chosen scale on Major, so the arp plays E. Switch back to Minor to hear E♭ again.

The two rows follow the printed [volca modular panel](https://cdn.korg.com/jp/support/download/files/a6239268f4cb238b09bd87d9872b5777.pdf#page=3)
from left to right. The numbers identify panel positions. Each tile shows the twelve semitones
starting at the selected root. The header shows the full scale name, available notes and
the latest generated pitch. A white mark in the selected tile follows that pitch.

| Panel | Scale | Panel | Scale |
|---|---|---|---|
| 03 | Chromatic | 10 | Lydian |
| 04 | Major | 11 | Exotic 1 |
| 05 | Natural minor | 12 | Exotic 2 (whole tone) |
| 06 | Harmonic minor | 13 | Japanese |
| 07 | Melodic minor | 14 | Minor pentatonic |
| 08 | Dorian | 15 | Major pentatonic |
| 09 | Phrygian | 16 | Reverse chromatic |

Harmonic minor uses the raised seventh. Melodic minor uses the ascending form in both directions.
Reverse changes the sign of the chromatic pitch offset. ORDER still controls the chord sequence.

The next trigger uses the original input chord with the new root and scale. Existing gates, the playhead
and a held gesture carry on. At zero pitch, off-scale notes now snap to the nearest available
scale tone, preferring the higher one on a tie. With TRACK selected, CHROMATIC preserves the input pitches. Knob 1
or the PITCH axis then moves by scale degrees, so five steps span a pentatonic octave. A shift
past either end of MIDI range omits that note. The saved IDs of Minor, Major and Chromatic
remain 0, 1 and 2. The pad scale and the other USER bank stay independent.

### Reading the piano roll

Each column represents one arp trigger at its own rate. The 16-column display follows the
phrase across pages. The top tiles show the chord going in. Above the narrow keyboard, the
latest pitch appears over its MIDI number. DriftOS labels note 60 as C5. The keyboard lights
that key, and the highlighted column shows its step. Each lane is one semitone. Dark lanes line up
with the black keys. The roll fits the whole phrase and keeps at least an octave visible.
The bright block marks the latest trigger. Played notes keep their pitch and gate when you move
the strip. Dim blocks forecast upcoming pitches. Random shows a question mark until each draw.
A block starts at the column edge and spans the note duration as a fraction of that interval.
The grid describes the generator, before any output port, channel or instrument behavior.

## Mapping

The picker uses `ribbon.selectPlace`, `ribbon.assignItem` and `ribbon.deleteItem` below. A MIDI FX tile
instead sends `ribbon.assignFx` with bank a, place b and the view's code c. The app validates it against
the selected track's current effect and visible knobs. Stored targets use
`strip.mfx.<zero-based slot>.<type>.<zero-based knob>`. Replacing the effect with another type leaves the
address dormant. A live sweep only changes a block's parameter copy. It cannot rewrite a preset.

`ribbon.response` addresses a place as bank × 8 + place in a, with zero-based knob b and value c.
Knob 2 selects a linear, slow, fast or eight-step curve. Knob 3 sets smoothing in milliseconds from 0 to 150.
Knob 4 swaps endpoints for direction. Knob 5 enables or disables the place. The six recent addresses are
session state. Opening a different project clears them.

## Range, delete and aftertouch

BOTTOM / TOP VALUE are ParamSource values (`ribbon.userBottom` / `ribbon.userTop`, 0–1, scope = set × 8 + place).

- `ribbon.selectPlace` — a = the set (0 USER1, 1 USER2), b = the place 0–7: the place the next popup is about.
- `ribbon.assignItem` / `ribbon.deleteItem` — sent by the popups below (a = set, b = place): assign the chosen target
  (a place past the list's end appends), remove the item (the later items move up). One undo step each.
  `ribbon.assignItem`'s c = the index into the view's `targets` (TouchStripView.h).

Popups opened by id (the popup layer's; v1 built them inline):

- `utility.touchStrip.select` opens SELECT PARAMETER with NONE first, followed by targets grouped by module.
  The picker marks the current target and opens on the first PLAYBACK row for an empty place.
  FX1–FX6 show the selected track's knob names, falling back to a knob number for an empty slot or unused knob.
  MIDI CC1 and CC2 show the controller number and its name when available. Changing tracks updates the displayed
  names while preserving the project's assignments.
- `utility.touchStrip.delete` — DELETE: "Remove <MODULE › NAME> from USER<n>?" CANCEL / DELETE (destructive).
