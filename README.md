# DriftOS

> **Work in progress.**

DriftOS, formerly hdslaveOS-SP16, is an open-source sampler and groovebox for the Pioneer DJ TORAIZ SP-16
and Linux. The application and its artwork are AGPL-3.0-only. On the SP-16 it runs from a USB stick through
the [boot menu](https://github.com/freesp16/bootmenu). It continues the v2 code from
[hdslaveOS-16](https://github.com/hdslave/hdslaveOS-16) and [freesp16](https://github.com/freesp16/freesp16).

[Releases](https://github.com/hdslave/DriftOS/releases) ·
[USB flash drive setup](#run-on-the-sp-16) ·
[Issues](https://github.com/hdslave/DriftOS/issues) · [Contributing](CONTRIBUTING.md) ·
[LiveSP16 core tracking](UPSTREAM.md) · [Quest manual: DriftOS vs stock](docs/quest/README.md)

The i.MX6 build also has an experimental DJS-1000 profile. The boot menu selects it automatically. It uses
stereo MAIN, PHONES and LINE IN, with the DJS-1000 panel and DJ controls. See the [Deck integration notes](UPSTREAM.md#deck-hardware-integration) for the supported controls.

![Home screen cycling through every theme: DARK, LIGHT, DRIFTOS and SP-16 CLASSIC](.github/screenshots/home-themes.gif)

| SP-16 Classic Mixer (normal playback) | SP-16 Classic Mixer (solo view) |
| --- | --- |
| ![Classic Mixer during playback](.github/screenshots/classic-mixer.png) | ![Classic Mixer with tracks 2 and 11 soloed and track 6 muted](.github/screenshots/classic-mixer-solo.png) |

In the solo view, tracks **2** and **11** are soloed. Track **6** is muted, and a pale outline marks the other unmuted tracks.

- Sixteen tracks: Sample, Thru (the audio input through the track's effects), MIDI and External Synth tracks.
- A step sequencer with parameter locks, retriggers, micro-offsets, swing and real-time recording.
- 16 scenes of 16 patterns, pattern chains and an arranger.
- A mixer with sends, separate outputs, headphone cue and the analog-filter loop.
- Three insert effects per track plus send and master effects (chorus, flanger, phaser, EQ, filter, delay, reverb,
  lo-fi, compressor, distortion, ducker), an LFO per track, sampling and time-stretch.
- Opens the projects and samples made with the instrument's own software.

## Plug-in tracks, effects, and workflow

- **PLUGIN tracks and PLUGIN FX** (hdslave's v2 port, on freesp16's `feat/plugin-tracks`): CLAP instruments on tracks
  and CLAP effects in FX1, FX2, FX3, SEND and MASTER, their parameters on the encoders, PRESETS with user presets, and
  RENDER AUDIO with the plug-ins as they play. Plug-ins and user presets live in folders named after no app
  ([below](#plug-in-presets)).
- **LV2 hosting and plug-in DSP budget**: adapted from labestiaroot's
  [LiveSP16](https://github.com/labestiaroot/livesp16). LV2 instruments and effects appear in the existing PLUGIN
  selectors. On the SP-16, new assignments are checked against the audio load and active plug-in limit.
- **[Themes](#themes)** include SP-16 CLASSIC (the default), DRIFTOS, DARK and LIGHT.
- **Nine more insert effects** from tristantinus's EMBER16, ported with the author's permission: CHANNEL EQ,
  TRANSIENT, TAPE ECHO, LIMITER, RING MOD, TREMOLO, AUTO PAN, AUTO WAH and PARAM EQ. Find them under SELECT FX › NEW
  in FX1, FX2, FX3, SEND, or MASTER. Hold SHIFT in CHANNEL EQ for HI CUT, LO FREQ, MID Q and HI FREQ, or in PARAM EQ
  for bands 3 and 4. Both pages are saved in native projects.
- **PLATE REVERB** from tristantinus's EMBER16, ported with the author's permission: a plate reverb beside REVERB
  in FX1, FX2, FX3, SEND and MASTER. Its knobs are PRE DELAY, ROOM SIZE, DECAY, DAMPING, TONE and MIX. ROOM SIZE
  glides, and the plate goes quiet on its own once its input and tail fall silent. An EMBER16 project's track insert
  REVERB opens as PLATE REVERB.
- **ANALOG FILTER CTRL** in FX1, FX2 or FX3 controls the SP-16’s existing analog filter route. Its knobs are
  **HP CUTOFF**, **DRIVE** and **ACTIVE**. Select any of the three on that track’s LFO destination page, or hold
  steps to lock a knob. ACTIVE switches on at the midpoint. The lowest-numbered track and then insert takes
  priority when several controllers are enabled. The mixer’s DRIVE and HP CUTOFF encoders edit the manual
  settings. Bypassing or removing all controllers returns the filter to those settings. The FX page shows which
  insert controls the board and flags a missing send/return loop.
- **STEREO IMAGER, FREQ SHIFTER and RESONATOR** from freesp16 are available in FX1, FX2, FX3, SEND and MASTER with
  factory presets. The shifter and resonator are also available in XY FX.
- **XY FX → TRACKS** lets you tap pads to process a group together. The first tap from **FULL MIX** picks just
  that track. Tap more to add or remove them, then press **DONE** to play the pad. **XFADER A** and **XFADER B**
  follow the playing pattern’s groups without moving the fader. Tap **BYPASS** to hear the dry mix. Tap it again
  to resume the same assignment, or choose a new one. DriftOS remembers the assignment and bypass state across
  effects and restarts. On MASTER, selected tracks pass through XY after their faders and before
  Master FX, leaving sends and the input monitor separate. On an output pair or jack, only the selected tracks
  already feeding that output are affected. **FULL MIX** restores the original whole-output effect.
- **PING PONG DELAY** is available in FX1, FX2, FX3, SEND and MASTER. Its repeats alternate stereo sides in
  PING PONG or CROSS mode. It includes tempo sync, feedback, hi and lo cuts, width, mix and four factory presets.
- **REVERSE REVERB** is available in FX1, FX2, FX3, SEND and MASTER. Its reflections grow louder up to the set TIME,
  80 to 1200 ms after the sound, and then stop, like a reverb played backwards. Its knobs are TIME, SHAPE, TONE,
  WIDTH and MIX RATIO.
- **USB OUT** in MIXER › OUTPUT SETTING routes a track to a channel or pair on the selected USB audio interface.
  If those channels are unavailable, the track uses its internal OUT ASSIGN.
- **SAVE TO USB** in PROJECT › SAVE AS writes the project to the selected stick in the background. OPEN lists those
  projects with the stick’s label.
- **Device Rack** replaces the audio insert cards on TRACK MENU. It spans the former FX1–3 positions, with Mixer and LFO on its right.
  Swipe the chain to see more devices. A touch becomes a swipe or a drag only after it moves 25 pixels, so a tap
  that wanders a little on the SP-16's screen still reaches its device. Drag a device by its grip to reorder it
  in one undo step. Tap its name to edit,
  its indicator to bypass, or **+ ADD** to choose an effect. In the rack editor an empty device offers **ADD EFFECT**
  and, where the track can take one, **ADD PLUG-IN**. A track holds six devices. The move arrows change
  playback order while each device keeps its step locks, motion, modulation and MIDI address. A device moves past its
  neighbour and never into the empty places after the chain, so the devices stay together. An empty place between
  devices, from an imported project or an effect chosen on a later FX page, stays open to add a device until a
  device moves. Stock FX1 and FX2
  open as the first two devices. An EMBER16 project with a third insert opens it as device three. MIDI CC 110–115
  still control that insert after a move.
  A plug-in with a touch panel opens inside the chain. Tap the outward arrows at its upper-right corner for the full-size view, the plug icon
  to choose another plug-in, or **×** to remove it. **XY PAD** opens a touch pad for this device. Tap **X PARAMETER**
  or **Y PARAMETER** to assign a control. Each device saves its own assignments with the project. BACK returns from the full-size panel to the same device.
  In SP-16 CLASSIC an effect's knobs sit above the encoders that turn them, on the editor and the effect pages.
  The rack editor offers Track, Send and Master. To adjust the selected track’s send, drag the fader beside the four Send slots or tap the amount for precise entry. Master has six slots.
  Older projects retain their separate scene rack settings when saved. Those devices are inactive during playback.
  Incoming channel and
  poly pressure on held MIDI notes feed the track's aftertouch routes.
- **Sample editing and CHOP**: SAMPLING/EDIT can normalize the whole file or selection, snap playback markers to zero
  crossings, and trim to a new copy with rebased slices and region locks. Open CHOP from FILES or BROWSE to export
  equal, BPM-grid, transient, or manually timed cuts to the Samples library. CHOP retains 16-bit and 24-bit PCM and
  exports MP3 slices as 24-bit WAV. In **EDIT SLICES → WAVEFORM**, tap SELECT and touch a slice, or turn the selector.
  START and END let you drag a boundary or nudge it one frame per detent. SPLIT inserts a cut in the selected slice.
  Pads 1–16 audition and select slices. Knob 5 moves the pad window one slice per detent. SHIFT + pad marks a slice.
  AUDITION plays up to 30 seconds of the processed result. STOP or BACK ends the preview. In EDIT, choose THIS SLICE,
  MARKED or ALL to apply reverse, pitch (−24 to +24 semitones), gain, fades or mono. Set SOURCE / GRID BPM before
  opening the editor, then enable TIME STRETCH to match the project tempo. Pitch preserves duration and tempo changes
  preserve pitch. TRIM SILENCE removes quiet ends below or at −60 dBFS after mono conversion and before reverse, pitch
  or tempo processing. Export one slice, the marked set or all slices. Set AFTER EXPORT to LOAD TO TRACK and choose a
  destination to join the exported slices with a playable SET SLICE grid (up to 64 slices and 64 seconds). MAKE KIT maps
  the first 16 exported slices, in order, to tracks 1–16 of the current scene. It skips non-sample tracks and slices
  longer than 64 seconds. Both actions ask before replacing samples and support one-step undo. The individual WAV files
  stay in the Samples library. FILES can normalize a long mono or stereo recording to a fresh 24-bit WAV at −0.1 dBFS.
  BACK cancels the operation. SAMPLING/EDIT blends gain across the edges of a normalized selection.
- **FILES** opens the internal sampler folder or the whole USB stick. BACK returns to the parent folder or the list of
  locations. FILES and BROWSE count the visible contents of each folder in the background.
  SYSTEM marks protected entries. Open one for the reason or to copy a file into a writable folder.
- **MIDI mixer**. On MIDI and External Synth tracks, the first three MIXER encoders send volume, pan and send over MIDI.
  They default to CC 7, 10 and 91. Hold SHIFT to reassign a CC or turn it OFF. Each scene recalls its own settings.
  A control showing `--` stays silent until its first edit. The TRACK MENU tile and MIXER strip show note velocity and
  active pitches. Mirrored DIN and USB output counts once. The note bar turns red after four seconds held while stopped.
- **MIDI Program Change per pattern**. Under UTILITY › MIDI › PROJECT SETTING (MIDI OUT), set PROGRAM CHANGE to
  PATTERN. Use BANK SELECT and PROG CHANGE in TRACK MENU to set a MIDI or External Synth track's patch for the pattern.
  Unedited values use the scene settings. Choose USE SCENE in either picker to restore inheritance. The patch is
  recalled on pattern entry or when you press PLAY. SCENE is the default, and the choice is saved with the project.
- **Mix routing**: press the selector on an audio MIXER track to choose a pre- or post-fader send, output, mute, or
  solo. Muting a MIDI or External Synth track in STOP SOUND mode ends its external notes immediately, as does soloing another
  track. The FX MODE menu also sets where the send return enters. RENDER AUDIO exports each of the four stereo output
  pairs. SELECT FX offers one DELAY per slot.
- **SELECT FX groups**: SELECT FX opens on STOCK, NEW and PLUGIN, each card showing how many it holds. STOCK
  holds the recreations of the SP-16's own effects, the same eleven in every slot, REVERB and DUCKER included, in the
  SP-16's insert order with REVERB after DELAY. NEW holds every effect DriftOS adds, its EQs first and then A to Z,
  and PLUGIN opens the effect plug-in picker. BACK, or the BACK key at the foot of the grid, returns to the groups.
- **TRACK MENU › AUTOMATION** shows four lanes at a time. Turn the rotary to scroll, tap a name to select a lane,
  or draw step locks directly on its graph. Push the rotary to zoom a lockable lane and press BACK to return.
  Open MOTION to switch individual recordings on or off without losing their curves.
- **Recorded motion** from tristantinus's EMBER16, ported with the author's permission: turn on MOTION RECORD for a
  track, arm REC and play. Moves of VOLUME, PAN, SEND, PITCH, AMP ENVELOPE, GRAIN and WAVE controls and the insert FX knobs
  record as lanes. WAVE FRAME SIZE is excluded. On a MIDI or External Synth track, PITCH BEND, AFTER TOUCH and
  CC1–CC4 rows record while ACTIVE. The touch strip records too: PITCH
  writes PITCH (PITCH BEND on a MIDI track), USER1 and USER2 write their items' parameters, HOLD included, and on
  release the lane returns to the parameter's own value. Each 1/8 step keeps the first value of a move, and the lane
  rests while you move the control, so you hear what you play. On a MIDI or External Synth track a PITCH BEND, AFTER TOUCH or CC
  row goes out with the track's triggers: a turn is heard at the next trigger, and the strip's moves on those rows only
  when the lane plays back. An M badge in the theme's accent marks anything with a lane in the current pattern: knob
  columns, HOME tiles, and MIXER and OUTPUT SETTING strips. It is grey when the lane is OFF and red while recording. Tap
  a badge to open MOTION on that lane, or SHIFT + tap to clear after a question: a knob column's lane, every
  lane of a HOME tile's track in the pattern, a MIXER strip's VOLUME lane (else PAN, else SEND), an OUTPUT SETTING
  strip's VOLUME lane (else PAN). MOTION (also AUTOMATION › MOTION) pictures each lane as it plays, with
  ON / OFF, CLEAR and CLEAR ALL, each one undo step; during a recording pass they join the pass, which SHIFT + REC
  undoes as one. Recording into a lane that is OFF turns it ON; with UTILITY › PLAYBACK › SEQUENCE › REC INTO OFF
  LANE at LEAVE OFF it stays OFF and keeps what you recorded for when you turn it ON. A new TRACK TYPE drops the
  track's lanes in that scene.
- **Eight-bar sequencer.** Patterns can run for up to 128 steps. BAR 1–4 selects bars 1–4, and SHIFT + BAR 1–4 selects
  bars 5–8. The numbered indicators show bars 1–4 and the lights inside the buttons show bars 5–8. The edit bar lights
  steadily and the playing bar flashes. Press the same bar again to follow playback. In LENGTH mode (SHIFT + PATTERN),
  use the same buttons to set the pattern length. Increasing LENGTH fills the added space by repeating the current
  pattern's steps and their parameter locks. Native projects and packages save all eight bars. Stock plays the first four.
  UTILITY › PLAYBACK › SEQUENCE › BAR MODE switches between 8 BARS (the default)
  and 4 BARS, which works like the stock unit: patterns have up to four bars, BAR 1–4 select the edit bar without
  following playback, and SHIFT + BAR, the bar 5–8 lights and the BAR5–BAR8 page are gone. A longer pattern plays and
  shows its first four bars there; bars 5–8 stay saved and come back in 8 BARS.
- **POLYMETER** from tristantinus's EMBER16, ported with the author's permission: each track can loop its own steps
  at its own rate. In TRACK MENU › SEQUENCE, hold SHIFT for RESET (knob 4: FREE, PATTERN, 1/2/4/8/16 BARS), RATE
  (knob 5: 1/32 to 1/4, with triplets) and LENGTH (knob 6). Hold a step and press another to set the loop. SHIFT +
  PATTERN works the same on every page: the first press shows LENGTH, the second TRACK LENGTH, and BACK leaves. A
  pattern still ends on its own length; each track wraps on its own. Saved in native projects.
- **PATTERN CHAIN** after tristantinus's EMBER16: in PATTERN mode, hold a pattern key and press another. The
  patterns from the lower key to the higher one play in turn and loop, starting with the lower one: at once when
  stopped, at PATTERN QUANTIZE while playing. The chain's keys light dim white. SHIFT + a pattern key keeps the
  chain: that pattern plays next, at the end of the current one (at once when stopped), and its key blinks until
  then. One of the chain goes on from there; one outside it plays once, then the chain resumes with the entry after
  the one that was playing. A single pattern key, a switch from SCENE MANAGER or MIDI, another scene or opening a
  project ends the chain, stopped or playing. Song mode does not take a chain, as it takes no pattern switch.
- **FOLLOW ACTIONS** from tristantinus's EMBER16, ported with the author's permission: after COUNT plays, with
  CHANCE, a scene, a pattern or a single track moves on by NEXT, PREV, FIRST, LAST, RANDOM, OTHER or GOTO; scenes and
  patterns can also STOP. In SCENE MANAGER, hold SHIFT on the PATTERN tab to edit the focused scene's or pattern's rule
  on knobs 3–6. A scene counts plays or bars. On the TRACK tab, knobs 3–6 edit the chosen track's rule. Switches land
  on the pass end. A pattern chain counts as one pattern, and the action ends it. Song mode and your own scene or
  pattern choices go first. RENDER AUDIO repeats the same choices every time. Saved in native projects.
- **Conditional trigs** on SEQUENCE. Hold SHIFT and turn knob 2 for CONDITION. Hold a step or select targets to
  edit just those steps. With no selection, you set the track default. ALWAYS overrides a track condition.
  Pick 1ST for the first pass after PLAY or a pattern change, !1ST for every later pass, or A:B for pass A of
  each B passes (2–8). A fill on 4:4 at 50% has a one-in-two chance on every fourth pass. SHIFT shows the
  conditions and chances under the triggers. These settings travel with the project and the stock sidecar.
- **STEP PROBABILITY** from tristantinus's EMBER16, ported with the author's permission: each step can have a chance
  to play, from 0 to 100 %, and each track has a default (100 %, always). On SEQUENCE, hold SHIFT and turn knob 3.
  With a step held, it sets that step's PROBABILITY. With target steps it sets those steps; otherwise it sets the
  track's default. A step that loses plays nothing: no note, locks or ratchets. This works on sample, THRU, MIDI, External Synth
  and PLUGIN tracks, and on a POLYMETER track's own steps. Every start rolls again. RENDER AUDIO rolls the same way on
  every render, so stems match the mix. Native projects and exported packages keep both values for DriftOS.
- **Lock end modes** from tristantinus's EMBER16, ported with the author's permission: hold a step and tap a locked
  column in the knob strip to change how the lock ends. STEP ends at the next step without a lock of that parameter.
  LATCH holds the value until the next lock of it, a transport start or stop, or another pattern or scene. On an
  FX1–FX3 knob a third tap gives RING: at the next step the effect's input goes back to the knob value while its tail
  keeps ringing with the locked values, so a delay throw keeps echoing. The mode is shown under the value. VOLUME, PAN,
  SEND AMOUNT and MUTE take STEP and LATCH; the FX1–FX3 knobs take all three (PLUGIN FX and ANALOG FILTER CTRL end as
  STEP). A value edit keeps the mode, and each tap is one undo step. When an insert knob's lock ends, a continuous knob
  glides back over about 11 ms instead of jumping.
- **MUTE / SOLO MEMORY** in UTILITY, from tristantinus's EMBER16, ported with the author's permission: PATTERN, the
  default, keeps mutes and solos with the playing pattern. SCENE keeps them for the whole scene. Saved projects play
  the same in both modes; the setting only decides where the next mute or solo is stored. In SCENE, unmuting a track
  also clears its pattern mutes in that scene. Mute and solo show what actually plays.
- **MIDI IN to MIDI and External Synth tracks** from tristantinus's EMBER16, ported with the author's permission. A keyboard on
  a MIDI or External Synth track's MIDI IN channel plays the synth through that track: the track's NOTE plus the key's distance
  from note 60, at the key's velocity, held until you let go. Turn it off in UTILITY › MIDI › MACHINE SETTING › MIDI IN
  TO MIDI TRACKS. With REC on, the keys you play on a step are recorded as its chord, with the loudest velocity and the
  length you held them, and they follow QUANTIZE. A key whose NOTE would fall outside C0–B9 plays but is not recorded.
  SHIFT + REC undoes the take. Mutes, STOP SOUND and solo silence live keys too, and a key's note-off always reaches the
  note it started. A CC or key that a synth echoes straight back is ignored. A key you let go and play again at the same
  velocity plays, unless it comes within about 50 ms of the last press (longer at a large audio buffer) or MIDI FX held
  that press back past its release. CHANNEL MAPPING (MIDI IN) shows "TRACK n SENDS HERE" when a track listens where a
  MIDI track sends.
- **MIDI IN to PLUGIN tracks.** A keyboard on a PLUGIN track's MIDI IN channel plays its instrument: keys 0–127,
  pitch bend, sustain and the other CCs, channel and poly pressure, and program changes, with the
  transport stopped or playing. Enable the keyboard's input in **MIDI PORTS** and give it the **INSTRUMENT** role
  under **CONTROLLERS**. In **UTILITY → MIDI → PROJECT SETTING (MIDI IN)** turn **NOTE/CC** on and set the track's
  **CHANNEL MAPPING** to the keyboard's channel: track 1 defaults to channel 1, track 2 to channel 2, and so on, and
  OFF stops it. The instrument decides how many voices sound. On such a channel notes 0–15 trigger no track and CC0 /
  CC32 select no scene or pattern; a SAMPLE, MIDI or External Synth track on the same channel still gets its own notes. A held
  key keeps playing through a scene switch until you let go, and the sustain pedal is lifted on the instrument you
  leave. A key plays from the track's NOTE: at its default of 60 it plays itself.
- **Notes on PLUGIN tracks.** Set NOTE, LENGTH and up to three extra notes (NOTE2–4) on the **NOTE** card in
  TRACK MENU. Hold a step and turn a knob to edit that step's notes or length. NOTE defaults to 60 and sets the
  root for steps, pads and keys. Pads play the chord and MIDI IN keys play individually. REC saves the chord you
  play on each step with its loudest velocity and the length you held it. SCALE pads record their pitch too.
  Steps imported from a MIDI file play the same way.
- **PLUGIN velocity** starts ON. Use knob 4 on HOME, knob 2 on TRACK MENU › NOTE or knob 1 on TRACK SETTING.
  OFF sends steps, pads and keys at 127 before MIDI FX. REC keeps the velocities you played either way, so turning
  VELOCITY back ON restores the dynamics.
- **SAMPLE velocity** starts ON for one-shots. DriftOS uses the track's LOOP setting to choose the default.
  Turning LOOP on sets VELOCITY to OFF for a fixed level set by AMP ENVELOPE. Turning LOOP off sets VELOCITY to
  ON. One UNDO restores both settings. You can override VELOCITY in TRACK SETTING. Loading another sample leaves
  that choice alone. Old machine-wide PAD VELOCITY settings are ignored. PAD CURVE still shapes the pads.
- **MIDI and External Synth velocity** defaults to 100 for pads and steps. Set the track's NOTE velocity to OFF
  to follow the pad or step velocity. Set a step's own VELOCITY lock to OFF to silence its notes.
- **MIDI FX** from tristantinus's EMBER16, ported with the author's permission: three slots in series on MIDI, External Synth
  and PLUGIN tracks, kept per scene: GATE, VELOCITY, SHIFT, NOTE ECHO, ARP, RATCHET, SWING and PITCH. On the TRACK
  MENU, the first tap on a MIDI FX tile puts its values on the knobs. The second opens the MIDI FX page with SLOT,
  SELECT FX, BYPASS, PATTERN OFF and FREEZE TO PATTERN. Hold SHIFT for values past the sixth. PATTERN OFF plays the
  current pattern's steps dry. FREEZE TO PATTERN (MIDI and External Synth tracks) writes what the effects play into the next
  empty pattern as steps and locks, and queues it. UNDO in its report restores both. With no empty pattern, or with
  SHIFT held, it asks before replacing the shown pattern. Freeze captures whole A:B cycles starting on pass one.
  If the combined cycle exceeds the BAR MODE limit, Freeze leaves the pattern unchanged. Other tracks keep
  counting their original passes. Live MIDI IN keys on a MIDI or External Synth track play through its effects too.
  REC records the keys as you played them. Native projects and exported packages keep MIDI FX for DriftOS.
  EMBER16's MIDI FX load with its projects.
- **TIME STRETCH → TWO BAND** adapts tristantinus's EMBER16 master tempo algorithm for streaming playback.
  On HOME, turn TIME STRETCH past WAVE to use it on one sample track. Longer grains carry the bass, shorter grains
  carry the highs, and both line up at detected hits. Pitch stays independent of tempo over ±12 semitones.
  For all MASTER TEMPO tracks, choose **UTILITY → AUDIO → STRETCH ENGINE → TWO BAND**. WSOLA remains the default.
  Playback and RENDER AUDIO use the sample’s saved BPM, then its bar count, and estimate the tempo from length if neither is available.
  The track mode saves with the project. The engine preference stays on the machine and also applies to RENDER AUDIO.
  A stock SP-16 reads TWO BAND as MASTER TEMPO. DriftOS restores TWO BAND from its saved settings in the package.
- **TIME STRETCH GRAIN and WAVE** from tristantinus's EMBER16, ported with the author's permission. Set TIME STRETCH
  on a sample track to GRAIN to play its sample as a cloud of short grains, or to WAVE to play its region as a
  wavetable oscillator at the pad's pitch. Hold SHIFT on PLAYBACK for each mode's knobs: GRAIN has JITTER, SPEED,
  SIZE, DENSITY, SPRAY and SPREAD; WAVE has POSITION, SCAN, FRAME SIZE, MORPH, DETUNE and TONE. Every knob except
  FRAME SIZE can be step-locked and chosen as an LFO, envelope or aftertouch destination. The waveform shows the live
  grains, or the frame WAVE is playing. Both modes are saved in native projects; a stock export plays them as TIME
  STRETCH OFF.
- **16- and 24-bit sample memory** (the idea from tristantinus's EMBER16): mono and stereo 8- and 16-bit WAV, AIFF
  and FLAC files at the project's sample rate stay 16-bit in memory, and 24-bit ones stay 24-bit. They use half (16-bit)
  or three quarters (24-bit) of the RAM and sound bit for bit as before. Playback, GRAIN and WAVE, CHOP, waveforms,
  render, preview and sample edits all read them. 32-bit, float, MP3, resampled and multichannel files stay float. The
  memory meter shows the smaller size.
- **Slice 1 can start later** (the idea from tristantinus's EMBER16): in SET SLICE, select slice 1 and turn knob 3
  START to skip silence or a count-in. A detent moves 1/128 of the sample; SHIFT moves one frame. GRID SLICE keeps
  the moved start and divides only what follows. Pads and slice step locks play from it. Native projects and exported
  packages keep it for DriftOS. In CHOP's **EDIT SLICES → WAVEFORM**, knob 1 selects a slice and knobs 3
  START and 4 END move its lines (1/128 of the view a detent, SHIFT one frame). A touch on the selected line holds it
  in place; drag to move it. **AUTO SLICE** in EDIT SLICES cuts again with the CHOP settings between slice 1's start
  and the end.
- **Slice pad colors** from LiveSP16. In SLICE mode each pad shows its slice color. On SET SLICE, select a slice
  with knob 1 or hit its pad, then turn knob 6 for PAD COLOR. AUTO cycles the palette in slice order.
  Colors are saved in the project and follow the slice when cuts are moved.
- **AUTO SLICE** in SET SLICE detects transients from the current first slice to the end. Confirm the proposed grid
  to replace it and remap slice step locks as one undo. In SAMPLING/EDIT, **AUTO TRIM** removes quiet ends from the
  selection and **REVERSE SELECTION** renders it backwards to a new file.
- **LIVE SAMPLING overdub** is in LAST TAKE after a take is looping. Select an input source, then arm OVERDUB. The
  pass starts at the next loop wrap. UNDO LAYER recalls the previous mix from up to eight saved layer versions.
- **LIVE SAMPLING RETRO**. Turn knob 5 to RETRO ON, and REC takes the REC LENGTH that ends at the next PATTERN
  QUANTIZE boundary instead of starting there, so a phrase can be kept after it happened. LIVE SAMPLING keeps its
  input from when RETRO goes on with the screen open (or the screen opens with RETRO on), or from the first REC; the
  part of a take from before that is silent. The ring view draws every pending take where PATTERN QUANTIZE will put
  it, with a RETRO tag while RETRO is on. Quantized RETRO follows both ends of the phrase across internal tempo
  changes. A loop keeps the recorded duration. With quantization OFF, a steering clock, or missing timing history,
  the length uses the tempo at the end of the take. A length over 64 seconds is halved until it fits.
  Changing SOURCE, opening a project or creating one starts fresh history. Missing audio is silent and the take
  still ends on the selected beat. The WAV in `Recordings/` keeps a beat on either side for NUDGE. Pads and saved
  projects use the selected window. LOOP AFTER REC is canceled if its track is in another scene.
  Before changing projects, save or unload pending live takes. LAST TAKE › SAVE keeps the latest take.
  LAST TAKE › SAVE ALL LIVE TAKES keeps outstanding live takes across scenes.
- **Touch-strip SCRATCH** from LiveSP16. Press SHIFT + touch-strip MODE to enter or leave SCRATCH. Start a sample and
  move along the strip to scrub its playback region. HOLD keeps the platter in place when you lift. Under
  UTILITY › PADS › TOUCH STRIP, SCRATCH LAW switches between VELOCITY and DIRECT position, and STRIP ACTS ON
  chooses held pads, the selected track or all tracks. XFADER and XY FX take priority when assigned to the strip.
- **Touch strip and MIDI FX**. Hold strip **MODE** for half a second to open the editor. Tap USER 1 or USER 2,
  select a MIDI, AS-1 or plug-in track, then choose **PRESETS › GATE ARP**. Set the track's NOTE and NOTE2–4
  to a chord, or switch NOTES to HELD KEYS and hold scale pads or keys on the track's MIDI input. Touch the
  strip to start. Slide up for longer notes, turn knob 1 to move the phrase in scale, and press HOLD to keep
  it playing after lift. Tap STRIP to change between gate, rate and pitch. Touch Arp plays directly to the
  selected track without using a chain slot. With HELD KEYS selected, live keys supply the chord while that
  bank is armed. HOME shows **ARP KEYS** over the knobs while keys feed the arp. Switch Touch Arp off
  to play those keys normally. Record captures the input notes. The generated phrase is live only.
- **Live root and scale**. Tap **SCALES** on PLAY. Tap a root and one of 14 scales, or turn knob 5 for
  root and knob 6 for scale. The next arp trigger uses the new key, even under HOLD. Each USER bank
  remembers its own root. Tap **TRACK** to follow the track again. Tap **PIANO ROLL** or press BACK
  to return to PLAY, where knob 5 controls octaves. You can press the hardware **SCALE** button and
  play pads with either screen open. Choose **NOTES › HELD KEYS** to feed them to the arp.
  [Scale order and controls](src/gui/screens/touchstrip/Commands.md#live-scales)
- **ASSIGN** gives each USER bank eight simultaneous controls. Turn a parameter on its usual page, then use
  hold strip MODE, choose a USER bank and tap **ASSIGN › ADD** with its name. Or tap an empty place, then
  a group, slot and control. To sweep a running MIDI FX chain, leave Touch Arp off, set ACTS ON to the selected
  track on PLAY and assign the chain's ARP rate or NOTE ECHO feedback. Check that CC rows are active. The six
  ASSIGN knobs set bottom, top, curve, smoothing, direction and active state. Tap the selected place again
  to replace it. With Touch Arp off, tap a meter on PLAY to edit that mapping with the same six knobs.
  Presets leave mappings intact. The two banks are saved with the project.
- **Touch-strip REPEAT layouts** from LiveSP16. In UTILITY › PADS › TOUCH STRIP, REPEAT ZONES offers the original
  four rates, six rates with 1/8 and 1/16 triplets, or eight rates from 1/2 to 1/64. REPEAT PRIORITY defaults to
  HELD PADS. Choose STRIP ACTS ON to give the configured target precedence. HOLD keeps the rate for held pads.
- **Aftertouch feel** from tristantinus's EMBER16, ported with the author's permission: UTILITY › PADS › AFTERTOUCH
  FEEL sets AT SENSITIVITY, AT CURVE, AT THRESHOLD and AT ATTACK for the machine. AT RELEASE, set per project (a
  UTILITY row, or AFTERTOUCH SETTING encoder 4) and per AFTERTOUCH SETTING place (RELEASE, encoder 3), sets how a
  pressed sound settles back after a lift. MIDI channel and poly pressure out follow the same times. The defaults
  play as before.
- **Live modulation on the knobs**: when an LFO, envelope, aftertouch, touch strip row, step lock or motion lane moves
  an FX1–FX3 knob, the knob shows a dot at the value the effect hears now, a lock's return glide included. FX page and
  TRACK MENU columns show a tick, and the effect pictures follow it. VOLUME, PAN, SEND and PITCH show their heard
  values as a tick on the HOME dock, TRACK MENU's MIXER card, PLAYBACK and the MIXER dock, and the MIXER and OUTPUT
  SETTING strips mark the heard volume on the meter and the heard send and pan on the S and P rings. The readout
  stays the set value.
- **Send hint**: when LFO DEST, DEST 2, ENV DEST, AT DEST, an aftertouch place or a touch strip USER row targets SEND
  AMOUNT but the send cannot be heard, a caution toast names the reason for 3 s. The reasons are FX MODE MASTER, no SEND
  FX, SEND return 0, or POST with VOLUME 0. It shows once per change and after a project opens; tracks that fall silent
  together share one toast. The log keeps it.
- **WAVEFORM STYLE** (UTILITY › DISPLAY): STANDARD, the default, or TWO TONE from tristantinus's EMBER16. TWO TONE
  draws the peaks in a muted tone and the loudness in a strong tone. It applies to every sample waveform in
  PLAYBACK, SET SLICE, SAMPLING/EDIT, CHOP, the TRACK MENU thumbnail and LIVE SAMPLING, in every theme.
- **ANIMATED FX ICONS** (UTILITY › DISPLAY, ON by default, from tristantinus's EMBER16): while a track plays or has
  just sounded, its FX cards in TRACK MENU move with their effect at the rate and depth set on the effect's page.
  Modulation effects sweep, TREMOLO swells, delays and reverbs echo, and dynamics move with the level. Bypassed
  effects stay still; choose OFF for still icons.
- **SCROLL NAMES** (UTILITY › DISPLAY, ON by default, in every theme): a name too long for its place, such as a
  track's sample or plug-in name, scrolls after a short hold. The PLUGIN card keeps its caption in place.
  Long encoder values, including plug-in filter names, scroll within their own column. OFF shortens long names
  in the middle instead. REDUCE MOTION holds them at
  their start.
- **TOUCH BUTTON RESPONSE** (UTILITY › DISPLAY, from tristantinus's EMBER16): ON TOUCH, the default, makes the
  header keys, the side buttons and a message's buttons act as soon as you touch them. ON RELEASE lights them on the
  touch and acts when you lift your finger on the same button, as the stock firmware does; sliding off before lifting
  cancels. Screens, lists, tiles and drags respond to the touch either way.
- **PREVIEW MONITOR** (BROWSE › SETTING, from tristantinus's EMBER16): MASTER + HEADPHONES, the default, or
  HEADPHONES to hear the preview only in the headphones, so it never reaches MAIN or a resample. Without a headphone
  output (the desktop builds) the preview plays on MAIN either way. PREVIEW MONITOR and PREVIEW VOLUME are kept after a
  power-off, and FILES uses the same choices (its PREVIEW SETTING).
- **1.60 LFO speed and volume knob** (measured on the stock firmware by tristantinus for EMBER16): a free-running
  LFO's SPEED runs as on 1.60, where a higher value is slower: 16 Hz at 0, about 2 Hz at 21 (the default) and one cycle
  in 16 s at 127. Projects keep their SPEED values, so an LFO set earlier now plays at the 1.60 rate. The MAIN VOLUME
  knob sets PHONES and OUT 3-8 on 1.60's curve: about −7 dB at three quarters, −14 dB at half, −25 dB at a quarter and
  −44 dB just above the stop. MAIN itself only goes silent at the stop.
- **TRASH AUTO-EMPTY** (UTILITY › SYSTEM, OFF by default, from tristantinus's EMBER16): choose 7 DAYS or 30 DAYS to
  delete older Trash entries for good each time FILES opens. This covers the library and every writable volume, skips
  read-only ones, and never runs while the clock is unset.
- **Second LFO destination** shares the same waveform and has its own bipolar depth. Hold SHIFT on LFO for
  DESTINATION 2 and DEPTH 2.
- **Modulation envelope** on sample tracks. On AMP ENVELOPE, tap ENV DEST or turn knob 6 to choose a target
  such as a filter's CUT OFF. Hold SHIFT to see the second envelope. Drag A, H and D or turn knobs 1, 2 and 5
  for attack, hold and decay. Knob 6 sets signed depth (−64 to +63). Zero depth or NONE switches it off.
  Set ENV DECAY to AMP to follow the volume envelope instead.
- **Envelope and aftertouch routing** is also available under LFO → SETTING. Audio tracks have ENV DEST and AT DEST
  with independent bipolar depths.
  MIDI and External Synth tracks offer live pad pressure under AT MODE (OFF, CHANNEL, or POLY).
- **TRACK MENU MIXER** shows the track meter and puts VOLUME, PAN and SEND on the encoders. Tap the focused
  card to open MIXER.
- **Master Key** is on BPM/QUANTIZE. Each track can use AUTO, FOLLOW or OFF in SET SCALE. A key change updates
  following tracks' scale roots together as one undoable edit.
- **Amp decay and sustain** stay on AMP ENVELOPE with SHIFT held, knobs 3 and 4. AMP DECAY OFF keeps the original attack, hold,
  and release. The Playback REVERSE control changes direction while a sample plays in OFF or RESAMPLE stretch mode.
- **Aftertouch mappings** in UTILITY → PADS let you assign up to eight destinations with independent bottom
  and top values. Enable AT MAPPINGS in the sample track's LFO settings to use the mappings during play.
  Pressure fades back to the track's normal settings on release. Scene import keeps the destination project's
  mappings and leaves conflicting imported mappings off.
- **Stock arranger rows** come across on import and export, including scene, pattern, repeats and fixed tempo.
- **Project exchange** has partial support for SP-16 Shared Standard draft 0.1. SAVE AS PACKAGE carries forward the
  imported project tree, including unfamiliar properties and nodes. DriftOS stores bars 5–8, track names, extra
  effects, modulation, Master Key, Drum Maps and CC3/CC4 in the project's `driftosExtrasV1` property and, when
  available, its `.prj.sp16x` sidecar. DriftOS restores these settings only when the stock fingerprint matches.
  When you reopen a matching package, settings you switched off in DriftOS stay off even if the imported
  project still contains the other app's original values.
  If another app owns the sidecar, the package keeps that file byte-for-byte. DriftOS then stores its extras only
  inside the project. **Keep a native copy before saving in stock**, which can strip those inline settings.
  After edits, the other app may reject its original sidecar if its fingerprint no longer matches. The shared
  multi-app sidecar format is still open for agreement.
  **Keep a native `.sixteen` copy when moving between DriftOS versions.** Older builds read only the first four
  bars of a package. Saving a package again in `v0.0.5-alpha` also drops per-pattern MIDI programs.
  Builds without TWO BAND open that mode in a package as MASTER TEMPO and skip its stretch locks.
  Re-saving a package in a build that predates GENERATE drops its generator settings.
- **Opening a native project from a newer build.** If the file format is supported, you can keep editing.
  DriftOS uses defaults for unfamiliar settings and skips locks it cannot identify. SAVE tells you how many
  values it replaced in the parts it rewrote. Use SAVE AS with a new name to keep the original intact.
- **FLAC and MP3** can be browsed, previewed, and loaded alongside WAV and AIFF. Stock package export converts
  these compressed samples to WAV.
- **Ableton Link** is in UTILITY → SYNC. Select it for network tempo and phase, then enable start/stop sync if wanted.
- **External Synth presets**. Set TRACK TYPE to EXTERNAL SYNTH, then choose SYNTH PRESET in TRACK MENU. The offline
  catalog includes 473 device profiles sourced from MIDI Guide and Access Virus controller tables. New External
  Synth tracks start with the dedicated TORAIZ AS-1 profile. Search for `Access Virus` to find the A, B, Classic,
  C, Rack, Rack XL, Indigo, TI, TI2 and Snow families and their keyboard and limited editions. The Virus presets
  use standard MIDI CC. Set MIDI CONTROL LoPage to CONTR on older models or Page A to Controller Data on the TI series.
  Type any part of the manufacturer or device name on the on-screen keyboard. Separate terms with spaces to
  narrow the results. The app uses a bundled search index and highlights the best match while you type. Press ENTER
  to select it. Turn the selector to highlight another result, or hold SHIFT while turning it to jump between
  manufacturers with the search field empty.
  A preset fills CC1–CC4 and names the assigned controls. Tap a CC page in TRACK MENU to put its controls on the
  bottom strip. Tap it again for controller settings and ACTIVE switches. To change an assignment, use SHIFT plus
  the selector (or tap a focused parameter card) and choose SYNTH PARAMETERS. CC3 and CC4 also take 14-bit CC and
  NRPN. Stock AS-1 tracks open with their existing mappings, monophonic notes, and bank/program behavior. Other synth
  presets support chords and standard bank/program messages. The selected preset and addresses save with the track.

  A possible future extension would let device profiles specify RPN, other MIDI 1.0 channel messages, and
  manufacturer-specific SysEx parameter writes. Encode these on the MIDI writer thread, budget DIN traffic
  alongside notes and clock, and measure CPU use and MIDI timing on the SP-16 under dense automation.
- **MIDI CC3 and CC4** each have six assignable controls for 7-bit CC, 14-bit CC, or NRPN. Press the selector with
  SHIFT or tap a focused card to configure it. INSTRUMENT GUIDE searches the bundled device profiles and assigns one
  control at a time. For custom [midi.guide](https://midi.guide) CSVs, choose LIBRARY / USB GUIDES and place the files in
  `MIDI/Guides/<Maker>/` in the app library or under `PIONEER DJ SAMPLER` on a stick.
- **Drum Maps** are available in MIDI SET SCALE. MAP lists GM and device trigger CSVs in the MIDI guide folders.
  The project keeps each pad's note and sound name. Choose a pad with encoder 1 or touch, then set its MIDI note
  with encoder 3. In SCALE pad mode it plays the assigned note.
- **Files** in UTILITY → SYSTEM browses the library and removable storage. Mark files to copy or move them
  together. Rename and move show the affected native projects before relinking samples. Trash entries can
  be put back at their original paths. FIND UNUSED SAMPLES checks the open project, saved projects, and
  stock projects on mounted storage. IMPORT TO TRACK inserts a MIDI file into the selected track.
- **EMBER16 version 1 sidecars** are read beside stock projects and inside stock packages. Supported FX,
  modulation, key and MIDI extensions are restored from matching units after a stock edit.
- **Delays**: in DIGITAL, turning TIME crossfades to the new time instead of fading the echo out and back in; a new
  MODE option offers TAPE, where the read head glides to the new time, so the echo bends in pitch, and each repeat
  gets darker.
- **Track swap**: TRACK SETTING swaps two tracks of a scene, with their patterns' columns, as one undo step and
  without a break in what plays; PLUGIN instruments and inserts move with their tracks.
- **Pads and keys**: every track's pad lights, empty or not, and a muted one is off (MUTE LED BRIGHTNESS in
  UTILITY › PADS & STRIP keeps it lit at a level you choose); the STOP key is lit while the transport is stopped;
  TRACKS goes back to HOME from any other screen.
- **MOTION STEP LEDS** in UTILITY › PADS & STRIP defaults to OFF. Turn it ON to light steps dim white for
  recorded points on enabled lanes, PARAM steps and parameter locks. FULL and HALF triggers keep their track
  colour, and the playhead stays bright white. This setting only changes the step lights.
- **TRACK MODE** (UTILITY › PADS & STRIP): STANDARD, the default, keeps TRACK as it always was. At **SILENT**:
  - in TRACK mode a pad selects its track without a sound, and the screen stays. SHIFT + pad still pauses a track,
    and SAMPLING/EDIT still records from the pads;
  - hold TRACK and press a pad to select that track without a sound from any mode. The screen and the pad mode stay
    as they are: on SAMPLING/EDIT nothing records, and a running take or a plug-in page keeps its track. TRACK on its
    own still switches TRACK mode, when you let go of it or after the hold time with PAD MODE SELECT RESPONSE at
    OVER 1sec;
  - turning MUTE, SLICE or SCALE off takes you back to TRACK or PLAY, whichever you came from, instead of always to
    PLAY. Moving from one of them to another keeps that.
- **CPU TEMP** (UTILITY › DISPLAY) shows the CPU temperature in the status row, where the platform has a sensor.
- **TRACK MENU**: the envelope thumbnail keeps each knob on its own scale, so it no longer jumps while you turn.
- **Live takes**: an edit, undo, swap or OPEN that would replace the track of an unsaved take or one still recording
  is refused, with a message, and UNLOAD puts back the track's sample from before the take.
- **MIDI**: the clock follower (technopop47's, from freesp16 PR 13) keeps the clock's tempo through late, lost and
  catch-up ticks and pauses in the clock; a MIDI port that stops taking data no longer plays its queued notes all at
  once when it comes back, and its Stop and Note-Offs still go out.
- **LiveSP16 v2 core**: labestiaroot's audio and display fixes, touch-strip REPEAT targeting, MIDI queue
  handoff, and return to the boot menu, adapted for DriftOS.
  [LiveSP16](https://github.com/labestiaroot/livesp16) · [Core tracking](UPSTREAM.md)
- **Shutdown through the boot menu**: rear POWER saves the open project for the next start, checks the writes, and
  lets the boot menu unmount the stick before cutting power ([below](#run-on-the-sp-16)).
- **VHS launch transition**: the VHS boot menu plays rolling VHS tracking, static, and a fade into HOME
  when the sampler's first frame is ready. The stick package installs it. [Set up a stick](#run-on-the-sp-16).
- **For developers**: `tools/quick-tests.py` builds and runs only the tests a change touches, and CI also makes the
  unit build and its stick package.

## Themes

Switch themes in **UTILITY › DISPLAY › THEME**. The header keys, touch targets, wide Mixer, encoder scales
and tempo controls stay in the same places. The slideshow above shows Home in each theme.

- **SP-16 CLASSIC** is the default on a fresh start. It keeps the coloured track strips and horizontal pad meters.
- **DRIFTOS** pairs rounded aubergine keys and recessed readouts with lilac highlights over hdslave's flare backdrop.
- **DARK** uses charcoal keys on a black panel with blue highlights.
- **LIGHT** uses white keys with defined edges and high-contrast labels.

On Home in DRIFTOS, DARK and LIGHT, filled track numbers mark loaded pads and outlines mark empty pads.

DriftOS keeps saved theme selections and displays the former HDSLAVE theme as DRIFTOS.

In all four themes, tap a Mixer track number to mute it. Hold the number or tap it with
**SHIFT** to solo it. Soloed channels are highlighted; other unmuted channels dim and their number chips are outlined.

The DRIFTOS backdrop and app icon are licensed under AGPL-3.0-only. See [LICENSING.md](LICENSING.md).

## Run on the SP-16

**DriftOS Setup** (macOS, Windows and Linux) is a guided installer for fresh or
existing FAT32 USB sticks. It checks the release, previews file replacements,
backs up files before writing, and preserves user libraries. Use the desktop
installer included with every new versioned release: one universal ZIP for Intel and Apple
Silicon Macs, one Windows executable, or one Linux archive. Open it, choose your
USB stick and review changes. No Python installation needed. [Setup guide and
source build instructions](tools/driftos-setup/README.md).
Never format a stick containing your library; keep an independent backup.


For a DriftOS build from `main`, open a successful GitHub Actions run and download its `stick-package` artifact.
GitHub requires sign-in for the download. Inside it, use `driftos-*-stick.zip`. The sampler releases published
before the rename use the hdslaveOS-SP16 name.
[Sampler releases](https://github.com/hdslave/DriftOS/releases) · [Builds on main](https://github.com/hdslave/DriftOS/actions/workflows/ci.yml?query=branch%3Amain) · [Build the stick ZIP](#build)

For manual installation on an empty backed-up FAT32 stick, extract the stick ZIP to its root. It contains the sampler, the VHS boot menu
(`autoexec.bin`), and the bundled plug-ins. For an existing stick, back up `autoexec.bin` before replacing it.
Other boot menus can launch DriftOS with their usual splash. The VHS transition uses the menu bundled
with DriftOS, and rear **POWER** shutdown needs boot menu v1.3.0 or later.
[Boot menu releases](https://github.com/freesp16/bootmenu/releases)

```text
USB stick/
├── autoexec.bin               the VHS boot menu
├── driftos
├── driftos.conf               optional boot-menu settings
├── driftos-data/
│   ├── driftos/               projects, samples, and app settings
│   └── driftos-docs/          app documentation
├── Plugins/                   optional CLAP plug-ins
├── PluginDocs/                shared plug-in manuals and licenses
└── Presets/Plugins/           shared plug-in user presets
```

Use DriftOS Setup to update a stick that already holds your library. If updating manually, back up the entire stick and add the new files to the stick's folders. Do not swap the folders. On a Mac, Finder's **Replace** on a folder deletes that folder on the stick and everything in it. Never
choose it for `driftos-data/`, which holds your projects, samples and settings, or for `Plugins/`. Extract with
`unzip` in Terminal instead. It adds and overwrites files and removes none. Use the stick's name as it appears
under `/Volumes`:

```bash
unzip -o driftos-<version>-stick.zip -d "/Volumes/<stick name>"
```

On any platform, a manual copy can overwrite same-name files; check the destination and preserve custom boot menus, plug-ins and presets. Setup is recommended because it previews and backs up replacements.

1. Start the SP-16 without the stick and wait for the stock software to reach its home screen.
2. Insert the stick. When the boot menu appears, turn **SELECT** to **DriftOS** and press it to launch.

The boot menu uses the executable's filename as the app ID, so `freesp16` and `driftos` can sit side by
side on one stick and open separate projects and settings. It reads `driftos.conf` as `key=value` lines
and passes those settings as `DRIFTOS_<KEY>` environment variables. The ELF note supplies the displayed
name, version, and icon. The boot menu documentation covers multi-app setup and per-app options.
[Boot menu app documentation](https://github.com/freesp16/bootmenu/blob/main/docs/apps.md)

Press the rear **POWER** button to save the current session and shut down. The boot menu unmounts the stick
before asking the panel to cut power.
If a save or the unmount fails, the unit stays on and reports the reason. The boot stick counts as a connected
USB device, so **AUTO STANDBY** is inhibited while the stick is inserted. To save and return to the boot menu,
choose **UTILITY › SYSTEM › EXIT TO BOOTMENU**
or hold **SHIFT + USB STOP** for 1.5 seconds. **USB STOP** still ejects other removable media and protects the
stick the app is running from.

### Upgrade an hdslaveOS-SP16 stick

1. Back up the stick with the SP-16 off. Use DriftOS Setup to review and install the newest release. If the existing boot menu is unrecognized, Setup keeps it by default; to use the bundled menu intentionally, select the boot-menu replacement under **Other options**, review and confirm its backup. For manual updates use `unzip` as shown above, not Finder's **Replace**.
2. Launch **DriftOS**. The bundled boot menu reuses `hdslaveos-sp16-data/hdslaveos-sp16/` when the new data tree
   contains only the bundled files. It uses `hdslaveos-sp16.conf` when `driftos.conf` is absent. If you already have
   a DriftOS library on the stick, the menu opens that library.
3. Verify your projects and settings. Move the old `hdslaveos-sp16` executable off the stick when you no longer
   need its separate boot menu entry. The bundled menu resolves a saved `hdslaveos-sp16` selection to `driftos`
   once the old executable is absent. Shared plug-ins and user presets stay under `Plugins/` and `Presets/Plugins/`.

If you keep an older boot menu, copy the old projects, samples and settings into `driftos-data/driftos/` and
copy `hdslaveos-sp16.conf` to `driftos.conf` before launching. Open the copied project again in DriftOS if
it was set to resume from the old path. Keep externally linked samples in place, or relink them after copying.

An older boot menu can also use the library and settings in place. Create `driftos.ini` alongside the `driftos`
executable with these settings.

```ini
data=hdslaveos-sp16-data
conf=hdslaveos-sp16.conf
args=--data_dir=/root/data/hdslaveos-sp16
```

If your previous configuration uses a custom `data_dir`, put that path in the `args` line.

For later updates, reopen DriftOS Setup. It downloads the full stick ZIP and replaces only selected, changed files. Advanced manual app-only updates can replace `driftos` on the stick after backup. New **SAVE TO USB** exports go to
`driftos-projects/` on the destination drive. **OPEN** also lists exports in `hdslaveos-sp16-projects/`.

Earlier hdslaveOS-SP16 releases keep their original filenames. The v0.0.2 stick ZIP takes a separate
`autoexec.bin`, and the refreshed v0.0.3 stick ZIP bundles Reverie 0.4.4-sp16.25.
[v0.0.2 VHS boot menu](https://github.com/hdslave/DriftOS/releases/download/v0.0.2/hdslaveos-sp16-vhs-bootmenu.zip) · [Refreshed v0.0.3 stick ZIP](https://github.com/hdslave/DriftOS/releases/download/v0.0.3/hdslaveos-sp16-0.0.3-reverie-sp16.25-stick.zip)

### Move projects from hdslaveOS-16

With the instrument off, back up the stick. Copy v2 projects and samples from `freesp16-data/freesp16/` into
`driftos-data/driftos/`. Copy any boot-menu settings you want to reuse from `freesp16.conf` into
`driftos.conf`. Export v1 projects as SP-16 `.prj` files from the old app and import them here. If a project
uses externally linked samples, keep those files in place or relink them after copying.

Plug-ins and their presets can stay in the shared `Plugins/` and `Presets/Plugins/` at the stick root. For an
older stick layout, copy `freesp16-data/freesp16/Plugins/` and `freesp16-data/freesp16/Presets/Plugins/` to
those shared locations.

### SP-16 audio optimization defaults

MAIN and LINE IN default to 64 frames × 2 periods at 44.1 kHz. FILTER RETURN requests at least four capture
periods and is read every period. PHONES and FILTER SEND also request at least four periods. Playback on
those two routes starts with two silent periods and one rendered period queued. At 64 × 3 MAIN gains 1.45 ms of buffer capacity at the
same callback interval. The optional 128 × 3 profile gives MAIN about 8.7 ms of capacity. MAIN starts after the first rendered period is
queued. If the stream underruns or stalls, the app reopens the codecs and retries the rendered period
after priming the new streams.

Internal audio defaults to adaptive Core 3 track scheduling and undithered SIMD playback packing. The
adaptive split activates only when the audio and helper threads get their separate cores and real-time
priorities. The helper uses the alternating split if either thread cannot qualify. Hosted plug-ins, the
analog filter track, SEND, and MASTER run on the audio thread. SP-16 Release builds enable link-time
optimization (LTO).

For a comparison, change one option at a time and repeat the same project and workload.

| Setting | What to compare |
| --- | --- |
| `audio_period=64` and `audio_periods=3` | Check MAIN queue margin at the same callback interval. LINE IN also requests three periods. FILTER RETURN still requests four. |
| `audio_filter_return_headroom=0` | Compare FILTER RETURN capture at the configured period count. Headroom is ON by default and requests at least four periods. |
| `audio_period=128` and `audio_periods=3` | Try a 128-frame period and three periods on MAIN and LINE IN. FILTER RETURN, PHONES and FILTER SEND still request at least four periods with headroom enabled. |
| `audio_aux_headroom=0` | Use the configured period count on PHONES and FILTER SEND (64 × 2 with the defaults) for comparison. |
| `dsp_adaptive=0` | Restore the alternating track split to check for dropouts or scheduling problems. `dsp_threads=0` also allows a one-core comparison. |
| `dither=1` | Restore dithered playback packing to check changes in playback noise or output conversion. |
| `-DAPP_LTO=OFF` | Rebuild without LTO to isolate a SP-16 Release build or runtime issue. Pass the option to `cmake --preset unit-armel` in the cross-toolchain container before building. |

On the unit, open **UTILITY → AUDIO → SP-16 AUDIO (AFTER RELAUNCH)**. FILTER RETURN HEADROOM, PHONES / SEND
HEADROOM, DSP HELPER and ADAPTIVE DSP SPLIT default to ON. PLAYBACK DITHER and AUDIO DIAGNOSTICS default to OFF.
Press the selector on a row, turn it to ON or OFF, and press to save. Relaunch DriftOS to apply the selection.
A row marked **CONFIG** shows an explicit launch setting. Remove that key from the stick configuration, command
line or environment and relaunch to edit the row in UTILITY. Buffer sizes remain available in `driftos.conf`. If the stick
still uses `hdslaveos-sp16.conf`, copy it to `driftos.conf` before changing its settings.
When reusing a CMake build directory with LTO disabled in its cache, pass `-DAPP_LTO=ON` to enable it.

Set `audio_diagnostics=1` for both runs in a comparison. On exit the log reports period timing,
MAIN queue depth before writes, MAIN errors and recovery counts, and the number of tracks rendered
by the helper. It also reports the codec thread's page faults, the engine's message drain and the
most messages applied in one block once the start-up project is applied, and when, and each hosted
plug-in's process time. The `gui` lines cover the screen: frames drawn, late frames and the
display refreshes they missed, the frame interval, build, raster, present and total times, and the
texture and vertex bytes each frame handed the GPU.
PHONES and FILTER SEND each report the negotiated ring, frames queued at the last
successful start, fallback starts, incomplete writes and underruns. A fallback uses the original
full-ring start when the requested headroom is unavailable. LINE IN and FILTER RETURN each report
gaps, overruns and skipped frames. Use the same project and codec buffer when
comparing DSP modes. Run `python3 tests/bench/bench_sp16_codec.py BASELINE.log CANDIDATE.log`
to compare the MAIN period budget, worst render-to-write times, queue depth and recovery counts.
Use logs from the physical SP-16 for timing. The [comparison guide](docs/core3-ab.md), profiles and log reader ship in
`driftos-data/driftos-docs/audio-check/`. Use `--all-runs` for an appended log.

A persistent I/O failure on a previously opened PHONES, LINE IN, FILTER SEND or FILTER RETURN
stream schedules that route for reopen. Other routes keep playing. The device worker spaces
repeated attempts up to five seconds apart. If the analog filter loses send or return I/O for
two engine blocks, the insert fades to its driven dry signal over 128 samples and keeps sending
audio to the board. A continuous run of good I/O fills the loop before the return fades back in.
Quiet audio on a working return stays filtered.

Each track silences individual non-finite channel samples from its source or inserts before they
reach the mix or the analog filter send. The exit log identifies affected tracks and sample counts.
Active SEND and MASTER effects also report and silence invalid samples before their output joins the next bus.
Changing SEND RETURN between AFTER MASTER FX and INTO MASTER FX fades the return over 10 ms.

For an arranger performance with AS-1 tracks, `as1_scene_program=changed` is the default.
Scenes that select the same bank and program on the same output port and channel keep the synth playing.
A different bank or program is scheduled at the scene boundary. To keep the current external patch
even across scenes that request different sounds, set `as1_scene_program=hold` in the stick config.
Opening a project and the first transport start still recall its programs. Use `always` for a recall
on every scene change. In PATTERN mode, the same AS-1 policy applies to pattern switches.
A THRU track that changes inputs crossfades the two routes over 2 ms.

With `audio_diagnostics=1`, the exit log keeps the first and three most recent fault windows on
each route. Each window covers up to 16 periods ending at the fault. Faults fewer than 16 periods
after the last saved fault on that route are counted as suppressed. The log counts overwritten
windows and reports stage times, total elapsed time (`wall_us`), codec-thread CPU time (`cpu_us`,
−1 when unavailable), MAIN queue depth in frames (−1 when unavailable), a fault mask
(MAIN 1, PHONES 2, FILTER SEND 4, LINE IN 8, FILTER RETURN 16), and the codec thread's minor and
major page faults in that period (`page_minor`, `page_major`, −1 when unavailable). Elapsed time
includes device waits. CPU time covers the codec thread alone.

For a short digital recording, set `audio_pcm_trace=<existing USB directory>`. The recorder keeps
a rolling window in RAM, freezes it eight periods after the first fault, and exports it at normal
audio stop to a new `codec-trace-*` directory. A fault-free run exports the last window.
Each used route gets a stereo WAV of the samples ALSA accepted. MAIN stores 32-bit integer PCM
from the configured TDM slots. An even slot and the following slot form one DAC word. An explicitly
mapped odd slot is a single 16-bit channel, left-aligned. `periods.tsv` maps each accepted
fragment to its period and WAV offset and marks silence primes and MAIN retries. Sample offsets
are local to each route. A missing write contributes no samples. The manifest distinguishes evicted pre-trigger history and recorder overflow from codec
faults. Leaving the setting unset disables PCM capture.

On the native SP-16 display, the UI checks for updates at 12 Hz after a quiet half-second.
The panel, touch screen and touch strip wake it immediately. Held controls, playback, animated panel lamps and
visible text scrolling keep the normal cadence. Set `ui_idle=0` to keep the UI at its normal cadence during an idle
comparison.

### Spante network audio to a Mac

Spante sends 16 post-fader mono tracks over Ethernet. Use a trusted
network. Any local Mac can request a connection and audio is unencrypted.

1. Install [Spante for Mac](https://github.com/hdslave/Spante/releases) and restart
   once for the bundled **Spante 16** CoreAudio device.
2. Connect both endpoints to the same wired IPv4 subnet. Open Spante, allow
   local network access and choose the SP-16 under **Auto**.
3. Choose **Spante 16** as the DAW input at 48 kHz. Assign mono inputs 1–16
   to separate tracks. Keep the DAW output on the monitoring interface.

**UTILITY › AUDIO › NETWORK AUDIO** defaults to **AUTO**. While available,
the SP-16 sends a short discovery broadcast once a second to UDP 52167.
The sender starts only after the selected Mac returns the unicast challenge.
Stopping the app releases the stream. Four seconds without renewals also
release it. Select **OFF** to disable both discovery and audio. The menu
saves changes in the machine preferences. **DESTINATION** shows the route
status. Only the Mac can confirm reception. See the [recording guide](https://github.com/hdslave/Spante/blob/main/mac/README.md) for channel mapping and latency checks.

Auto uses the system address on `eth0`. With no usable address after five
seconds, a unit with BusyBox `udhcpc` can request a temporary DHCP address
on `eth0:spante`. This leaves the link-local address, default route and DNS
alone. Exiting Auto removes that lease address. Without a DHCP client or
server the two devices need addresses on the same subnet.

If your network blocks broadcast discovery, choose **OFF** and enter the
Mac's Ethernet address in **MAC IP 1–4**. Select **MAC IP** for a
single receiver or **MULTICAST** on both ends for 239.16.0.16. Manual routes
start after the selector settles. **OFF** stops immediately. An explicit
`spante=auto`, `spante=off` or `spante=<receiver IPv4>` in `driftos.conf` or
the launch options locks the menu. Remove it to return control to UTILITY.
Set `spante_interface=<name>` to select a preconfigured interface.

Tracks 1–8 use UDP 5004 and tracks 9–16 use UDP 5006. Both flows use RTP payload
type 96 and L24 at 48 kHz with 48 frames per packet. The tap averages left and
right, follows global mute, and excludes send returns and master processing.
The engine queues audio without waiting for the network. On the unit the sender
requests FIFO priority 60 on cores 2 and 3, below the DSP helper and away
from the display and codec callback. Direct unicast sends both halves of
each millisecond together so the Mac can play all 16 tracks without waiting
for a second scheduled wake. Multicast and external clock modes keep the
half-millisecond spacing. Both packets share one timestamp. Check the exit
log for the actual scheduling grant, deadline error, socket errors, dropped
blocks, resets, startup trimming and pacing changes.

In direct mode the sender paces packets with the raw monotonic clock so
system time adjustments do not change the send rate. It falls back to the
regular monotonic clock if raw time is unavailable. The exit report shows
the clock and how many pairs were ready without an extra preparation wake.
Only set `spante_tai_offset` when an external PTPv2 service already
disciplines system UTC. Enter the TAI minus UTC offset
in seconds. DriftOS does not configure PTP or verify clock lock.

## Install CLAP plug-ins

Stick packages built from this revision install the five SP-16 CLAP plug-ins below in `Plugins/`. You can also install an individual release on an existing stick.

| Plug-in | SP-16 release | Type |
|---|---|---|
| Anvil | [0.11.5](https://github.com/hdslave/hdslave-Anvil-Synth/releases/tag/v0.11.5) | Percussion synth |
| Cortex Filter | [0.3.10](https://github.com/hdslave/hdslave-Cortex-Filter/releases/tag/v0.3.10) | Stereo filter effect |
| Kerf | [0.6.4](https://github.com/hdslave/kerf/releases/tag/v0.6.4) | Monophonic subtractive synth |
| Reverie | [0.4.4-sp16.29](https://github.com/hdslave/hdslave-Reverie-Synth/releases/tag/sp16-v0.4.4-sp16.29) | Pad and chord synth |
| Slink | [0.9.28](https://github.com/hdslave/hdslave-Slink-Synth/releases/tag/v0.9.28) | Acid bass synth and step sequencer |

The stick ZIP puts each plug-in's documentation and licenses in its own folder under `PluginDocs/`.
[Kerf](https://github.com/hdslave/kerf/blob/v0.6.4/release-docs/LICENSES.txt) uses the MIT license for its code.
The other four use the [hdslave Plug-in License](LICENSE-hdslave-plugins.txt).
The pickers discover plug-ins under `Plugins/`.
`driftos-data/driftos-docs/PLUGINS.txt` lists the bundled versions and license paths.
To add a compatible SP-16 plug-in, install its ARM build in `Plugins/` at the root of the stick. On Linux,
install the CLAP build for your desktop architecture.

Choose **PLUGIN** as the track type for an instrument, then use **SELECT PLUGIN** and **OPEN UI** in TRACK
MENU. For an effect, choose **PLUGIN** in an insert, send, or master slot and select the effect.

### Install LV2 plug-ins

Place an entire `.lv2` bundle, including its `manifest.ttl`, in `Plugins/`. On Linux, the scanner also looks
in `LV2_PATH`, `~/.lv2`, `/usr/local/lib/lv2`, and `/usr/lib/lv2`. Choose a bundle's instrument or effect from the
same selectors as CLAP. LV2 uses the encoders for control ports and the project's existing plug-in save, user
preset, and RENDER AUDIO paths. This host accepts mono and stereo audio, Atom MIDI input, tempo and transport
events, and LV2 Worker. Project saves keep control values and portable in-memory LV2 state. Use binaries for the
host's architecture and, on the SP-16, armel soft-float with glibc 2.13 compatibility. The encoders provide the LV2
interface. Bundles that require external-file state or unsupported ports or extensions are excluded from the selectors.

On the SP-16, `plugin_dsp_ceiling=80` (percent of one audio period) and `plugin_max_active=8` are the defaults
for new assignments. Set either to `0` to disable that check. Both default to disabled on Linux. Existing projects,
scene transitions, undo, presets, and offline renders use their saved plug-in assignments.

## Plug-in presets

Open **PRESETS** on a PLUGIN track or a PLUGIN FX slot. **SAVE PRESET…** saves the plug-in's sound under a name; it
is listed under **USER** for the same plug-in in every project on the stick, and insert, send and master slots share
one library. User presets are kept in `Presets/Plugins/` at the root of the stick, beside `Plugins/`. Neither folder
is named after an app, so any app on the stick that hosts CLAP plug-ins the same way finds the same plug-ins and
presets; copy `Presets/Plugins/` to another stick, with the matching plug-ins, to take the library along. A project
keeps its own copy of its plug-ins' settings when it is saved, so changing a preset later leaves saved projects as
they were.

## Run on the Linux desktop

The same app runs natively on Linux x86-64 in an 800 × 480 window, with ALSA audio (PipeWire and PulseAudio work
through `default`), the computer keyboard laid out like the panel and the mouse as the touch screen. See the
[Linux guide](https://freesp16.github.io/install/linux/) for the key map and settings.

### Analog filter switching

On the SP-16, open the low-pass cutoff, turn down resonance and high-pass cutoff, and leave **ACTIVE** on.
Run **MEASURE** under **MIXER › ANALOG FILTER SETTING › PROCESSOR › EXTERNAL**. The measurement briefly
interrupts the filter's audio. A successful measurement enables primed ACTIVE crossfades at the same route
for the current audio session. Route changes use the short fade and let the new route fill the loop before
its return is heard. Other mixer paths stay at their usual latency.
Very short ACTIVE pulses can end before the loop finishes priming.

For a fixed external loop or to override the session measurement, set `afs_loop_latency_frames` to the device's
round-trip lag in 44.1 kHz frames. If using the mixer's MEASURE readout for this setting, subtract 64 frames for
the input block the engine adds itself.

## Build

Requirements: CMake 3.25 or newer, Ninja, Python 3, a C++20 compiler, and Docker for the hardware build. For the
desktop build on Debian / Ubuntu: `libasound2-dev libx11-dev libxext-dev libxi-dev libegl-dev libgles-dev` (Wayland:
also `libwayland-dev libxkbcommon-dev wayland-protocols`).

```bash
git clone https://github.com/hdslave/DriftOS.git
cd DriftOS
cmake --preset linux-gcc
cmake --build --preset linux-gcc -j8
ctest --preset linux-gcc -j8
deliverables/linux-gcc/driftos
```

For an existing checkout, run `git remote set-url origin https://github.com/hdslave/DriftOS.git` to update
its GitHub remote.

Build and package for the SP-16 with the cross-toolchain image described in [toolchain/Dockerfile](toolchain/Dockerfile).

```bash
scripts/unit-build.sh
scripts/stick-package.sh
```

Every build copies its programs (the app and `sixteen-dump`) to `deliverables/<build>/` (`deliverables/linux-gcc`,
`deliverables/unit-armel`, …); Release builds copy them stripped, and `build/<build>/` keeps the originals with their
debug info.

The hardware build runs in a Docker cross toolchain (`toolchain/Dockerfile`: GCC 11, Debian wheezy armel sysroot) and
checks that the binary needs nothing newer than glibc 2.13. CI runs lint, Linux and headless tests, an SDK
build, and the unit package. A version tag creates a draft release with the stick package, the executable,
the boot menu's own ZIP and source archive, the exact tagged source archive, and SHA-256 checksums.
**Every versioned release must include DriftOS Setup:** `DriftOS-Setup-macOS-universal.zip`,
`DriftOS-Setup-Windows-x64.exe`, `DriftOS-Setup-Linux-x64.tar.gz`, and `driftos-setup.sha256`.
CI requires all three platform builds and their smoke tests, including the same Mac app on Intel,
before creating the draft. Keep both versions of the [Quest manual](docs/quest/README.md) current.
Tags ending in `-alpha` or `-experimental` create draft prereleases. The app and package filenames carry
the tag's version. For example, to reproduce `v0.0.5-alpha` locally, export `SP16_RELEASE_SUFFIX=-alpha`
before running the unit build and stick packager. The stick uses the `driftos` executable and paths.

### Desktop settings

Use `--key=value`, environment variables such as `DRIFTOS_WINDOW_SCALE=1.6`, or a settings file
passed as `--config=/path/to/driftos.conf`. Run `driftos --help` for the full list. Desktop
projects and settings use the `driftos` subdirectory of the corresponding XDG data and config paths.
If the new subdirectory does not exist, DriftOS uses an existing `hdslaveos-sp16` data or config subdirectory.
Existing `HDSLAVEOS_SP16_*` variables also work. A `DRIFTOS_*` setting takes precedence over its old name.
The default JACK and ALSA sequencer client name is `driftos`. Set `jack_client=hdslaveos-sp16` to keep JACK
connections that use the old client name.

| Setting | Values |
|---|---|
| `display` | `x11`, `wayland` (the default when `WAYLAND_DISPLAY` is set), `none` |
| `window_scale` | `1` (800 × 480) or `1.6` (1280 × 768); by default the largest that fits the screen |
| `render` | `soft` (default) or `gles2` (OpenGL ES 2 through EGL) |
| `audio_device` | a device id from `--list_audio`, `jack`, or `file:<path.wav>` to record the output in real time |
| `screenshot` | write the last frame (PPM) when the app quits |

On the desktop, **Ctrl + mouse wheel** plays the touch strip (releasing Ctrl lifts the finger), **F11** is the strip's
MODE and **F12** its HOLD. **Hold F11** for half a second to open the strip editor. **Shift + F12** opens GENERATE.

## Source layout

| Folder | What's in it |
|---|---|
| `src/base` | threads, real-time helpers, OS wrappers, logging |
| `src/model`, `src/params`, `src/edit` | the data model, the parameter catalogue, commands and undo |
| `src/dsp`, `src/fx`, `src/engine` | DSP kernels, the effects and the real-time audio engine (voices, mixer, sequencer) |
| `src/midi`, `src/sync`, `src/audio` | MIDI ports, PRO DJ LINK, USB audio interfaces |
| `src/domain`, `src/services` | the instrument's operations; sample library, projects, stock import / export, rendering |
| `src/surface`, `src/gui` | the panel's controls; screens, popups, widgets and the renderers |
| `src/plugin` | the CLAP host |
| `src/hal`, `src/platform` | the hardware interfaces and their implementations: `imx6` (the instrument), `linux` (the desktop), `headless` |
| `src/app` | the composition root |
| `tests/` | unit, snapshot, golden audio and benchmark tests |
| `sdk/sp16-clap` | the plug-in SDK (MIT) |
| `toolchain/`, `cmake/`, `scripts/`, `tools/`, `packaging/` | build, packaging and checks |

`src/` is the include root. Modules register themselves, so new screens, effects and controllers don't require
editing shared files; `tools/lint/check-deps.py` and `tools/lint/rt-lint.py` enforce the dependency rules between modules and the
real-time rules of the audio thread.

## Contributing

Report bugs and propose changes in [this project's issues](https://github.com/hdslave/DriftOS/issues).
Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a pull request.

## Contributors

- [technopop47](https://github.com/technopop47) wrote the [freesp16](https://github.com/freesp16/freesp16) v2 rewrite that this project builds on and the MIDI clock follower.
- [Labestia (labestiaroot)](https://github.com/labestiaroot) developed the LiveSP16 audio and display fixes, LV2 hosting, and plug-in DSP budget checks adapted for DriftOS. See [LiveSP16 core tracking](UPSTREAM.md) for the individual changes.
- [Tristan (Tristantinus)](https://github.com/Tristantinus) designed EMBER16 and gave permission for its features to be ported to DriftOS: its ten effects, including CHANNEL EQ, TRANSIENT, TAPE ECHO and PLATE REVERB; POLYMETER, FOLLOW ACTIONS, STEP PROBABILITY, lock end modes and MUTE / SOLO MEMORY; MIDI FX and MIDI IN on MIDI tracks; GRAIN, WAVE and TWO BAND time stretch; recorded motion; the aftertouch feel; and its waveform, icon and Trash ideas.
- [hdslave](https://github.com/hdslave) created the DRIFTOS theme and original app artwork.

## License

The application is [AGPL-3.0-only](LICENSE) and the [plug-in SDK](sdk/sp16-clap) is MIT. See
[LICENSING.md](LICENSING.md) and [THIRD_PARTY.md](THIRD_PARTY.md) for source and dependency licenses.

TORAIZ and SP-16 are Pioneer DJ / AlphaTheta trademarks and identify the compatible hardware. This project is
independently maintained.
