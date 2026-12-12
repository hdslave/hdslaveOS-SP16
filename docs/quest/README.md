<p align="center"><img src="img/driftos-poster.webp" alt="The DriftOS poster. A chrome DriftOS wordmark and the line SP-16 SAMPLER SYSTEM sit above a curved sheet of clear glass and a lime brush stroke. Below, a TORAIZ SP-16 with its pads lit violet, blue and lime." width="420"></p>

# DriftOS Quest

**How DriftOS differs from the stock SP-16 software**

The **TORAIZ SP-16** ships with Pioneer DJ's stock software. **DriftOS** is an open-source sampler and groovebox app for the same instrument, and it runs from a USB stick. Ten short chapters show what changes when you launch it. A list of smaller changes and a summary table follow.

**Before you start**

- **Stock starts first.** You launch DriftOS from the boot menu on the stick, after the stock software has started.
- **Your projects come along.** DriftOS opens projects and samples made with the stock software.
- **It is independent, and unfinished.** DriftOS is a work in progress, maintained independently of Pioneer DJ and AlphaTheta.

> On this page, *stock* means Pioneer DJ firmware 1.60 (October 2019). Pictures marked *illustration* are drawings of an idea. Pictures marked *screenshot* show DriftOS itself, most of them in its SP-16 CLASSIC theme.

The same manual is also a web page, with a switch that shows the stock and DriftOS figures side by side: [`index.html`](index.html).

## Contents

| Part | Chapters |
| --- | --- |
| **Part 1 · Boot up** | [01 Start from a stick](#chapter-01-start-from-a-stick) · [02 Pick a theme](#chapter-02-pick-a-theme) |
| **Part 2 · Build the beat** | [03 Longer patterns](#chapter-03-longer-patterns) · [04 Build the rack](#chapter-04-build-the-rack) · [05 Add instruments](#chapter-05-add-instruments) · [06 Bend the sample](#chapter-06-bend-the-sample) |
| **Part 3 · Move and connect** | [07 Speak MIDI](#chapter-07-speak-midi) · [08 Move everything](#chapter-08-move-everything) · [09 Leave the box](#chapter-09-leave-the-box) · [10 The way back](#chapter-10-the-way-back) |
| **Smaller changes** | [Small things that add up](#smaller-changes) |
| **Summary** | [Stock vs DriftOS](#summary) |

Each chapter compares stock and DriftOS on one topic, then shows you the buttons to press. Read them in order or jump to the one you came for.

- **Stock vs DriftOS:** the difference in two short answers
- **Try it:** where it is on the instrument
- **Also new:** smaller extras from the same area

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>PART 1 · BOOT UP</b><br><sub>Chapters 01 and 02</sub></p>

## Chapter 01: Start from a stick

> Launch DriftOS from a USB stick.

<img src="img/boot-stick.svg" alt="A USB stick slides into the SP-16. The screen goes from the stock software to a boot menu with DriftOS selected, through a burst of VHS tracking, to the DriftOS home screen." width="100%">

*Illustration.* The boot menu on the stick is what launches DriftOS.

| Stock | DriftOS |
| --- | --- |
| Built into the instrument. It starts when you switch on. | Lives on a FAT32 USB stick, next to its boot menu, your projects, your samples and your plug-ins. |

**Try it · DriftOS Setup (recommended)**

1. Download DriftOS Setup from the [DriftOS releases](https://github.com/hdslave/DriftOS/releases). Every new release includes all three downloads:

   | Computer | Download |
   | --- | --- |
   | Mac (Intel or Apple Silicon) | `DriftOS-Setup-macOS-universal.zip` |
   | Windows (x64) | `DriftOS-Setup-Windows-x64.exe` |
   | Linux (x64, compatible desktop) | `DriftOS-Setup-Linux-x64.tar.gz` |

2. Insert a FAT32 USB stick in the computer. Back up its contents first if it holds music or other important files. Setup never formats a drive.
3. Open Setup (extract the Mac ZIP or Linux archive first). Select your USB stick; the latest release is selected automatically. Choose **Review changes**, read the preview, then **Install now** or **Update now** and confirm. Existing projects, samples and settings are kept; overwritten release files are backed up on both your computer and the stick. No Python or terminal is required.
4. Wait for verification to finish, then safely eject the stick. If Setup reports that an unknown boot menu or conflicting files were kept, check compatibility before booting. If a copy was interrupted, reconnect the stick and choose **Recover update** before using it on the SP-16.
5. Switch the SP-16 on *without* the stick and wait for the stock home screen.
6. Insert the stick. When the boot menu appears, turn <kbd>SELECT</kbd> to DriftOS and press it. The first start makes your library folders on the stick.
7. To finish, press the rear <kbd>POWER</kbd> button. DriftOS saves the session, the boot menu unmounts the stick, and the unit switches off.

**Offline or manual setup:** If you have the official stick ZIP and its matching `.sha256` file, choose **Use a downloaded ZIP** in Setup. For manual copies, follow the [installation and upgrade guide](../../README.md#run-on-the-sp-16). Never replace whole folders on an existing stick, especially with Finder on Mac. Setup backs up overwritten files, not the entire library, so keep a separate backup of your music.

**The stick, folder by folder**

```text
USB stick/
├── autoexec.bin            the boot menu, with the VHS launch
├── driftos                 the DriftOS app
├── driftos.conf            optional launch settings, one key=value per line
├── driftos-data/
│   ├── driftos/            your library
│   │   ├── Projects/       saved projects
│   │   ├── Samples/        your WAV and AIFF files, in any folders you like
│   │   ├── Recordings/     what you sample
│   │   ├── RenderedAudio/  what RENDER AUDIO writes
│   │   ├── MIDI/Guides/    your own midi.guide files, one folder per maker
│   │   ├── System/         settings and autosaves
│   │   └── Scenes/, Profiles/
│   └── driftos-docs/       documentation and licences
├── Plugins/                CLAP plug-ins and LV2 bundles
├── PluginDocs/             the bundled plug-ins' manuals and licences
└── Presets/Plugins/        your plug-in presets
```

Add samples on a computer: copy WAV or AIFF files into `driftos-data/driftos/Samples/` and find them in <kbd>BROWSE</kbd>. A second stick works too. If it has a `PIONEER DJ SAMPLER/Samples` folder, DriftOS shows that folder. If not, it shows the whole stick. <kbd>SAVE TO USB</kbd> writes projects to `driftos-projects/` on the stick you choose.

**Also new**

- **VHS launch.** The bundled boot menu plays rolling VHS tracking and static, then fades into HOME.
- **POWER saves your session.** The rear POWER button saves the open project for the next start, then shuts down. It needs boot menu 1.3.0 or later.
- **A way back to the menu.** UTILITY › SYSTEM › EXIT TO BOOTMENU, or hold <kbd>SHIFT</kbd> + <kbd>USB STOP</kbd> for 1.5 seconds.
- **Apps side by side.** Each app on a stick keeps its own projects and settings, so DriftOS and freesp16 can share one.
- **Coming from hdslaveOS-SP16.** Back up the stick and use Setup. The bundled boot menu can reuse your old library and settings; Setup keeps an unrecognized boot menu unless you explicitly choose to replace it. See the [upgrade guide](../../README.md#upgrade-an-hdslaveos-sp16-stick).
- **Updates.** Reopen DriftOS Setup with the stick connected, review and confirm the newer release. Setup will skip files that already match and keep custom files by default.
- **Plug-ins on the stick.** Put a plug-in's ARM build in `Plugins/`, a `.clap` file or a whole `.lv2` bundle. Six hdslave plug-ins come with the ZIP.
- **Stock work comes along.** FILES opens the SP-16's internal sampler folder, so projects and samples made with the stock software open in DriftOS.
- **No sleep with the stick in.** The boot stick counts as a connected USB device, so AUTO STANDBY waits while it is inserted.
- **Keep a spare.** Your projects, samples and settings live on the stick. Copy the whole stick to a computer from time to time.
- **If something goes wrong.** The boot menu writes `bootmenu.log` on the stick, with the app's output in it. Attach it to a bug report.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 02: Pick a theme

> Pick how your screen looks.

<img src="img/home-themes.gif" alt="The DriftOS Home screen cycling through its four themes: DARK, LIGHT, DRIFTOS and SP-16 CLASSIC." width="100%">

*Screenshots.* The DriftOS Home screen in DARK, LIGHT, DRIFTOS and SP-16 CLASSIC.

| Stock | DriftOS |
| --- | --- |
| One look. | Four themes. DriftOS starts in SP-16 CLASSIC unless you've saved another theme. |

**Try it.** <kbd>UTILITY</kbd> › <kbd>DISPLAY</kbd> › <kbd>THEME</kbd>

**Also new**

- **Touch that answers at once.** TOUCH BUTTON RESPONSE is ON TOUCH by default. ON RELEASE acts when you lift your finger, as the stock firmware does.
- **Mute and solo from the Mixer.** Tap a track number to mute it. Hold it, or tap it with SHIFT, to solo it.
- **Icons that move.** ANIMATED FX ICONS makes a track's effect icons on TRACK MENU move with the effect while it plays.
- **Names that scroll.** SCROLL NAMES scrolls a sample or plug-in name that is too long for its place.
- **One colour, every theme.** Each PAD COLOR, RED to ROSE, is the same named colour in all four themes. Only its shade changes.

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>PART 2 · BUILD THE BEAT</b><br><sub>Chapters 03 to 06</sub></p>

## Chapter 03: Longer patterns

> Make a pattern that does not repeat every four bars.

<img src="img/sequencer-bars.svg" alt="Two step grids. The stock grid fills four bars, 64 steps. The DriftOS grid fills eight bars, 128 steps. A playhead sweeps each one." width="100%">

*Illustration.* Twice the pattern length on the same sixteen step keys.

| Stock | DriftOS |
| --- | --- |
| A pattern holds up to 64 steps: four bars. | A pattern runs for up to 128 steps: eight bars. Each track can also loop its own steps, and each step can have a chance of playing. |

**Try it · From five bars back to four**

Use <kbd>BAR 1–4</kbd> to select bars 1 to 4 for editing, or <kbd>SHIFT</kbd> + <kbd>BAR 1–4</kbd> for bars 5 to 8. In LENGTH mode, the same buttons set the pattern length.

1. If you’re still in LENGTH mode after setting five bars with <kbd>SHIFT</kbd> + <kbd>BAR 1</kbd>, go straight to step 2. Otherwise, press <kbd>SHIFT</kbd> + <kbd>PATTERN</kbd> once to enter LENGTH mode.
2. **Release <kbd>SHIFT</kbd>**, then press the <kbd>BAR 4</kbd> button on the panel. The pattern now loops after four bars (64 steps).
3. Press <kbd>BACK</kbd> to exit LENGTH mode.

### Polymeter, conditions and probability

POLYMETER gives each track its own loop and rate. CONDITION picks which passes can play a step. PROBABILITY sets the chance it plays on those passes.

<img src="img/polymeter.svg" alt="Three rings with 16, 12 and 7 dots turn on one clock, beside three lanes of 16, 12 and 7 steps whose playheads wrap at different times." width="100%">

*Illustration.* POLYMETER: three tracks, three loop lengths.

<img src="img/probability.svg" alt="Eight steps labelled with chances from 25 to 100 percent. Sure steps always flash. The others sometimes flash and sometimes miss." width="100%">

*Illustration.* STEP PROBABILITY: some steps only play sometimes.

**Try it.** In TRACK MENU › SEQUENCE, hold a step and <kbd>SHIFT</kbd>. Turn knob 2 to 4:4 and knob 3 to 50%. The step now has a 50% chance of playing on every fourth pass. You can also select several steps first. With no held or selected steps, the knobs set the track defaults. Knobs 4–6 set RESET, RATE and LENGTH.

<img src="img/shot-sequence.webp" alt="The DriftOS SEQUENCE screen with SHIFT held, on an eight-bar pattern. Eight of the sixteen steps hold triggers, each showing a slice number. The bar buttons read BAR5, BAR6, BAR7 and BAR8. The six knobs read OFFSET 0, RETRIGGER CNT 1, PROBABILITY 100, RESET FREE, RATE 1/16 and LENGTH 128." width="100%">

*Screenshot.* An earlier SEQUENCE screen with SHIFT held. Knob 2 now shows CONDITION beside PROBABILITY.

**Also new**

- **POLYMETER rates.** A track's own rate runs from 1/32 to 1/4, with triplets.
- **CONDITION.** Choose 1ST for the first pass after pressing PLAY or starting a new pattern, !1ST for later passes, or A:B for pass A of every B passes (2–8). ALWAYS lets a step ignore the track condition. A short track loop still counts passes of the whole pattern.
- **STEP PROBABILITY.** From 0 to 100 % for each step, plus a default for the track. A step that loses plays nothing.
- **PATTERN CHAIN.** In PATTERN mode, hold one pattern key and press another. Those two and the patterns between them play in turn and loop.
- **FOLLOW ACTIONS.** After COUNT plays, and with CHANCE, a scene, pattern or track moves on: NEXT, PREV, FIRST, LAST, RANDOM, OTHER or GOTO. Scenes and patterns can also STOP.
- **Lock end modes.** Hold a step and tap a locked knob column. The lock ends at the next step (STEP) or holds (LATCH). On an FX1 to FX3 knob, a third tap gives RING: the effect's tail keeps ringing.
- **Longer on demand.** Raising LENGTH fills the new space by repeating the pattern's steps and their locks.
- **Four bars, if you prefer.** UTILITY › PLAYBACK › SEQUENCE › BAR MODE at 4 BARS works like the stock unit: up to four bars, and BAR 1–4 select the edit bar without following playback. Bars 5 to 8 stay saved and come back at 8 BARS, the default.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 04: Build the rack

> Stack more than two effects on one track.

<img src="img/device-rack.svg" alt="Stock shows two effect slots, FX1 and FX2. DriftOS shows a rack of six device places: two devices swap places, one is bypassed, and the sixth place offers ADD." width="100%">

*Illustration.* The Device Rack takes the place of the insert cards on TRACK MENU.

| Stock | DriftOS |
| --- | --- |
| Two insert effects on a track: FX1 and FX2. | A Device Rack of six devices on a track. Reorder them by dragging. Each device keeps its step locks, motion and modulation when it moves. |

**Try it.** On TRACK MENU: drag a device by its grip to move it, tap its indicator to bypass it, tap its name to edit it, tap <kbd>+ ADD</kbd> to choose an effect.

<img src="img/shot-track-menu.webp" alt="The DriftOS TRACK MENU for a sample track. Between AMP ENVELOPE and MIXER sits a panel titled DEVICE CHAIN and marked 4 / 6. It holds four device cards: 1 TAPE ECHO, 2 LO-FI, 3 PLATE REVERB and 4 LIMITER. Each card has a grip and a lit dot. Below are the SEQUENCE strip and a MOTION strip that reads 1 PARAM, 64 STEPS." width="100%">

*Screenshot.* TRACK MENU with four of the six places in use. The screen labels the rack DEVICE CHAIN. Each card has its grip at the top left and its indicator at the top right.

### Seventeen more effects

Six places need something to fill them. DriftOS adds seventeen effects to the stock set.

<img src="img/fx-wall.svg" alt="A wall of seventeen effect icons that light in a wave: Channel EQ, Transient, Tape Echo, Limiter, Ring Mod, Tremolo, Auto Pan, Auto Wah, Param EQ, Plate Reverb, Stereo Imager, Freq Shifter, Resonator, Ping Pong Delay, Vintage Pitch, Reverse Reverb and Analog Filter Ctrl." width="100%">

*Illustration.* Drawn with DriftOS's own effect icons.

<img src="img/shot-select-fx-groups.webp" alt="The SELECT FX window for device 1 of track 1. Three cards read STOCK, 11 EFFECTS; NEW, 17 EFFECTS, ticked because the device holds one of them; and PLUGIN." width="100%">

*Screenshot.* SELECT FX opens on its three groups. NEW holds 17 effects.

<img src="img/shot-select-fx.webp" alt="The NEW group of SELECT FX, page 1 of 2: NONE, CHANNEL EQ, PARAM EQ, ANALOG FILTER CTRL, AUTO PAN, AUTO WAH, FREQ SHIFTER, LIMITER, PING PONG DELAY, PLATE REVERB, RESONATOR, REVERSE REVERB, RING MOD, STEREO IMAGER and TAPE ECHO, which is ticked. BACK and the page arrows sit at the foot." width="100%">

*Screenshot.* Page 1 of NEW: the EQs first, then A to Z. TRANSIENT, TREMOLO and VINTAGE PITCH are on page 2.

<img src="img/shot-device-chain.webp" alt="The DEVICE CHAIN editor for track 1. A row of buttons reads TRACK, SEND, MASTER, MOVE left, MOVE right, FX and DEL. The chain reads 1 TAPE ECHO, 2 LO-FI, 3 PLATE REVERB, 4 LIMITER, then + ADD. TAPE ECHO is selected. Below a SYNC button, a graph shows its echoes fading. Six drawn knobs sit under the graph, above six readouts: DIV 1/8D, FEEDBACK 44, TONE 60, DRIVE 30, FLUTTER 30 and MIX RATIO 30 %." width="100%">

*Screenshot.* The rack editor with TAPE ECHO selected, one of the seventeen. TRACK, SEND and MASTER switch between the racks, and + ADD follows the last device. In SP-16 CLASSIC the six knobs are drawn above their readouts.

**Also new**

- **Seventeen effects stock does not have.** From TAPE ECHO and PLATE REVERB to RING MOD and REVERSE REVERB. The stock effects are all still there.
- **REVERSE REVERB.** Its reflections swell up to the set TIME, 80 to 1200 ms after the sound, then stop, like a reverb played backwards. Knobs: TIME, SHAPE, TONE, WIDTH and MIX RATIO.
- **SELECT FX in three groups.** STOCK holds the eleven recreations of the SP-16's own effects, NEW holds the seventeen DriftOS adds, and PLUGIN opens the effect plug-in picker. Each card says how many it holds.
- **Two more for XY FX.** FREQ SHIFTER and RESONATOR are also in XY FX.
- **ANALOG FILTER CTRL.** Puts the SP-16's analog filter on a track's LFO and step locks: HP CUTOFF, DRIVE and ACTIVE.
- **An XY pad for plug-ins.** On a plug-in device, XY PAD opens a touch pad. Assign one control to X and one to Y.
- **Racks for Send and Master too.** The rack editor switches between Track, Send and Master. Send has four slots and a fader for the track's send amount. Master has six slots.
- **ADD EFFECT or ADD PLUG-IN.** In the rack editor an empty device offers ADD EFFECT and, where the track can take one, ADD PLUG-IN.
- **Knobs over their encoders.** In the SP-16 CLASSIC theme, an effect's knobs sit above the encoders that turn them.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 05: Add instruments

> Play a synth instead of a sample.

<img src="img/plugins.svg" alt="Anvil, Kerf, Machine, Reverie and Slink slide into a PLUGIN track. Cortex Filter slides into a PLUGIN FX slot." width="100%">

*Illustration.* Plug-ins are files in a folder on the stick, not cartridges. The idea is the same.

| Stock | DriftOS |
| --- | --- |
| No plug-ins. | Hosts CLAP and LV2 plug-ins. Instruments go on PLUGIN tracks. Effects go in a track's rack and in Send and Master slots. |

**Try it**

1. Set a track's type to <kbd>PLUGIN</kbd>.
2. In TRACK MENU, use <kbd>SELECT PLUGIN</kbd>, then <kbd>OPEN UI</kbd>.
3. For an effect, choose ADD PLUG-IN in the rack editor, or the <kbd>PLUGIN</kbd> group in SELECT FX.

<img src="img/shot-track-type.webp" alt="The TRACK TYPE list open over TRACK MENU. It offers SAMPLE, THRU, MIDI, EXTERNAL SYNTH and PLUGIN. SAMPLE is ticked." width="100%">

*Screenshot.* The TRACK TYPE list, with PLUGIN and EXTERNAL SYNTH after the three types DriftOS shares with stock.

**Six plug-ins bundled on the stick**

| Plug-in | What it is |
| --- | --- |
| **Anvil** | Percussion synth |
| **Cortex Filter** | Stereo filter effect |
| **Kerf** | Monophonic subtractive synth |
| **Machine** | 18-engine synthesizer and drum kit |
| **Reverie** | Pad and chord synth |
| **Slink** | Acid bass synth and step sequencer |

- **Knobs just work.** A plug-in's parameters land on the six encoders. Some plug-ins also draw their own touch panel.
- **Presets travel.** SAVE PRESET stores a sound once. It then shows under USER in every project on the stick.
- **Notes like a MIDI track.** Steps on a PLUGIN track play NOTE plus up to three more notes, with a LENGTH.
- **PLUGIN velocity.** VELOCITY starts ON. Turn knob 2 on the NOTE card to switch it OFF for full velocity before MIDI FX. REC keeps your dynamics either way.
- **Add your own.** Put a compatible CLAP plug-in's ARM build, or a whole `.lv2` bundle, in `Plugins/` at the root of the stick.
- **A DSP budget.** On the SP-16, a new plug-in is checked against the audio load and a limit of eight active plug-ins.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 06: Bend the sample

> Turn one recording into a cloud, an oscillator and a drum kit. Then give a bar new slices with one press.

<img src="img/grain-wave.svg" alt="Left, coloured grains pop across a waveform. Right, a stack of single-cycle waves morphs from sine towards square while a highlight scans through the frames." width="100%">

*Illustration.* GRAIN and WAVE are two of the six TIME STRETCH modes.

| Stock | DriftOS |
| --- | --- |
| TIME STRETCH is OFF, RESAMPLE or MASTER TEMPO. Samples are WAV or AIFF. | Adds GRAIN for granular playback, WAVE for wavetable synthesis and TWO BAND for tempo-synced loops. Also loads FLAC and MP3. |

**Try TWO BAND.** On HOME, turn <kbd>TIME STRETCH</kbd> past WAVE to <kbd>TWO BAND</kbd>. Change the tempo on a loop with drums and bass. The two bands use different grain lengths and line up at each detected hit. Adjust pitch up or down by up to an octave. The project remembers this choice for the track.

To use it for all <kbd>MASTER TEMPO</kbd> tracks, set <kbd>UTILITY</kbd> → <kbd>AUDIO</kbd> → <kbd>STRETCH ENGINE</kbd> to <kbd>TWO BAND</kbd>. That setting lives on the machine and applies to RENDER AUDIO too. The default is WSOLA.

**Try it.** Set a sample track's <kbd>TIME STRETCH</kbd> to <kbd>GRAIN</kbd> or <kbd>WAVE</kbd>. On PLAYBACK, hold <kbd>SHIFT</kbd> for that mode's six knobs.

<img src="img/shot-grain.webp" alt="The DriftOS PLAYBACK screen with SHIFT held on a track set to GRAIN. Under the waveform of a drum break, the six knobs read JITTER 0, SPEED 32, SIZE 40, DENSITY 80, SPRAY 0 and SPREAD 0." width="100%">
<img src="img/shot-wave-knobs.webp" alt="The knob row of the same screen on a track set to WAVE: POSITION 0, SCAN 0, FRAME SIZE AUTO, MORPH 127, DETUNE 0 and TONE 127." width="100%">

*Screenshots.* PLAYBACK with SHIFT held on a GRAIN track. The strip under it is the same knob row on a WAVE track, cut from a second screenshot.

### Chop

CHOP cuts a long recording into slices. Open it from FILES or BROWSE. LOAD TO TRACK puts the slices on one track, where the pads play them in SLICE mode. MAKE KIT spreads the first sixteen over tracks 1 to 16.

<img src="img/chop.svg" alt="A waveform is cut into sixteen coloured slices. Sixteen pads below carry the same colours and flash in order as each slice plays." width="100%">

*Illustration.* The colours here are for show. On the instrument you choose each slice's PAD COLOR, or let AUTO cycle them.

<img src="img/shot-chop.webp" alt="The CHOP list open over BROWSE. Its rows read CUT MODE EQUAL, EQUAL PARTS 16, SOURCE / GRID BPM 120, BEATS PER SLICE 1, FIRST CUT (SECONDS) 0, TRANSIENT SENSITIVITY 50, MANUAL CUT TIMES, ZERO SNAP OFF, NORMALIZE EACH SLICE OFF, EXPORT TO SAMPLES, EDIT SLICES, AFTER EXPORT FILES ONLY and DESTINATION TRACK 1." width="100%">

*Screenshot.* CHOP, opened from BROWSE › SAMPLE ACTIONS › OPEN IN CHOP. CUT MODE chooses how to cut. AFTER EXPORT chooses FILES ONLY, LOAD TO TRACK or MAKE KIT.

<img src="img/shot-set-slice.webp" alt="The DriftOS SET SLICE screen. The waveform of a two-bar drum break is divided into sixteen numbered slices, and slice 1 is selected. Four buttons on the left read ADD SLICE, DELETE SLICE, GRID SLICE and AUTO SLICE." width="100%">

*Screenshot.* SET SLICE, with a two-bar break in sixteen slices. These are the numbers the steps show in the next section. AUTO SLICE is the fourth button on the left.

### Randomize slices

Once slices are on the steps, one button deals them again.

<img src="img/shot-randomize-slices.webp" alt="The DriftOS SEQUENCE screen, shown five times in a loop. Eight triggers sit on steps 1, 3, 5, 7, 9, 11, 13 and 15 and show slices 09, 13, 07, 12, 09, 15, 11 and 11. After a press of RANDOMIZE SLICES they show 16, 07, 06, 02, 08, 08, 05 and 09. After a second press, 03, 04, 01, 06, 12, 04, 04 and 06. After a third, 01, 13, 09, 01, 13, 10, 11 and 10. The triggers never move, and a message at the top reads Randomized 8 slices." width="100%">

*Screenshots.* Three presses of RANDOMIZE SLICES on one bar, then the loop starts again. The eight triggers stay on their steps and every slice number changes. The line at the top reads “Randomized 8 slices”.

| Stock | DriftOS |
| --- | --- |
| No randomize for sequenced slices. You set the slice on each step yourself. | RANDOMIZE SLICES swaps the slice on every sequenced step in the shown bar for a different one, in one press. The triggers and every other lock stay as set. Great for techno: the groove holds while the hits change. |

**Try it**

1. Put triggers on the steps you want. FULL triggers are the ones that count here.
2. Give those steps a slice: <kbd>TRACK MENU</kbd> › <kbd>AUTOMATION</kbd> › <kbd>ADD PARAMETER</kbd> › <kbd>SLICE</kbd>. In the SLICE lane, pick a step and set its slice. The lane counts from 0, so its 15 is slice 16. Or record them: in SLICE pad mode, arm <kbd>REC</kbd> and play the pads. Each recorded step keeps the slice its pad played.
3. Open SEQUENCE. Each of those steps shows its slice number, and <kbd>RANDOMIZE SLICES</kbd> joins the bottom row. Tap it, or turn <kbd>SELECT</kbd> to it and press.
4. To change only some steps, select them with the step keys first. Each press is one undo step.

<img src="img/shot-motion-slice.webp" alt="The DriftOS MOTION screen for track 1 with one lane, SLICE. Dots mark a value on every second step. The STEP knob reads 15 / 128 and the SLICE knob reads 15. Buttons along the bottom read ADD PARAMETER, CLEAR STEP, CLEAR PARAMETER, CLEAR ALL and RECORDED LANES." width="100%">

*Screenshot.* The SLICE lane on AUTOMATION. This older screenshot shows the previous screen name, MOTION. Step 15 holds 15 here, which SEQUENCE shows as slice 16.

<img src="img/slice-randomize.svg" alt="A bar of sixteen steps with eight triggers, each showing a slice number. A RANDOMIZE SLICES button is pressed once per bar. Every press changes the slice numbers and colours on the eight triggers while the triggers stay on the same steps. Above, the sliced sample lights the slice each step plays." width="100%">

*Illustration.* The same idea with the sample drawn above the bar: each step plays the slice whose number it shows.

**Also new**

- **Four ways to CHOP.** Equal parts, a BPM grid, transients, or slices you place by hand.
- **Edit each slice.** In CHOP's EDIT SLICES, apply reverse, pitch, gain, fades or mono to one slice, the marked ones, or all.
- **AUTO SLICE.** Finds the transients for you in SET SLICE and proposes a grid to confirm.
- **RANDOMIZE SLICES.** Changes steps that have a FULL trigger and a slice. The sample needs at least two slices.
- **RETRO sampling.** With RETRO ON, REC keeps the phrase that has just played.
- **OVERDUB.** Layer new passes onto a looping take. UNDO LAYER steps back through up to eight versions.
- **SAMPLE velocity.** Turning LOOP on sets VELOCITY to OFF for a fixed level. Turning LOOP off restores velocity response. You can override either choice in TRACK SETTING.
- **SCRATCH on the touch strip.** <kbd>SHIFT</kbd> + touch-strip <kbd>MODE</kbd> turns the strip into a platter for the playing sample.
- **More samples in memory.** 16-bit files at the project's sample rate stay 16-bit in memory, and 24-bit files stay 24-bit. That is half or three quarters of the RAM, with the same sound.

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>PART 3 · MOVE AND CONNECT</b><br><sub>Chapters 07 to 10</sub></p>

## Chapter 07: Speak MIDI

> Make an outboard synth do more than you played.

<img src="img/midi-fx.svg" alt="One held key enters three MIDI FX slots, Arp, Note Echo and Velocity, and comes out as a climbing and falling run of notes with quieter echoes." width="100%">

*Illustration.* One key in, a phrase out.

| Stock | DriftOS |
| --- | --- |
| MIDI tracks, plus a track type made for one synth, the TORAIZ AS-1. Two CC pages: CC1 and CC2. | External Synth tracks with more than 470 device profiles, three MIDI FX slots, and two more CC pages that also speak 14-bit CC and NRPN. |

**Try it.** Set <kbd>TRACK TYPE</kbd> to <kbd>EXTERNAL SYNTH</kbd>, then choose <kbd>SYNTH PRESET</kbd> in TRACK MENU and type part of your synth's name.

<img src="img/shot-midi-fx.webp" alt="The DriftOS MIDI FX screen for an External Synth track. Three slots read FX1 ARP UP, FX2 NOTE ECHO x3 and FX3 VELOCITY 100%. FX1 is selected, with MODE UP, RATE 1/16, OCTAVES 1, GATE 50% and LATCH OFF. Buttons on the left read SLOT FX1, SELECT FX ARP, BYPASS, PATTERN OFF and FREEZE TO PATTERN." width="100%">

*Screenshot.* MIDI FX on an External Synth track: ARP, then NOTE ECHO, then VELOCITY. PATTERN OFF and FREEZE TO PATTERN sit on the left.

**Also new**

- **Eight MIDI FX.** GATE, VELOCITY, SHIFT, NOTE ECHO, ARP, RATCHET, SWING and PITCH. On MIDI and External Synth tracks, FREEZE TO PATTERN writes what they play into the next empty pattern. Freeze keeps 1ST and !1ST notes on their intended passes. A 4:4 fill still plays on the fourth pass. Other tracks keep counting their original passes. Freeze leaves the pattern unchanged if the loop, conditions or first-pass echoes need more bars than BAR MODE allows, or if first and later chords conflict on one step. When Freeze captures GENERATE, the frozen track plays the written rhythm until you re-enable MIDI FX.
- **Play it from a keyboard.** A keyboard on a track's MIDI IN channel plays MIDI, External Synth and PLUGIN tracks. REC records the chords.
- **MIDI and External Synth velocity.** Pads and steps default to 100. Set the track’s NOTE velocity to OFF to use the played velocity. An OFF lock on a step silences its notes.
- **A MIDI mixer.** On MIDI and External Synth tracks, the first three MIXER encoders send volume, pan and send as CC 7, 10 and 91 by default.
- **Drum Maps.** Give each pad a MIDI note and a sound name from a GM or device map.
- **INSTRUMENT GUIDE.** On the CC3 and CC4 pages it searches the bundled device profiles and assigns one control at a time. Your own midi.guide CSVs load too.
- **PATTERN OFF.** On the MIDI FX page, it plays the current pattern's steps without the effects.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 08: Move everything

> Record a knob twist and hear it come back.

<img src="img/modulation.svg" alt="A scrolling sine wave feeds two knobs that swing in opposite directions by different amounts. Below, a lane of recorded knob values plays under a moving playhead." width="100%">

*Illustration.* One LFO, two destinations, and a lane of recorded motion.

| Stock | DriftOS |
| --- | --- |
| An LFO on each track, with one destination. Stock projects have no place for recorded knob motion. | A second LFO destination with its own depth. Routes for the envelope and aftertouch. Knob moves that record into the pattern as motion lanes. |

**Try it.** Turn on <kbd>MOTION RECORD</kbd> for a track, arm <kbd>REC</kbd> and play. On LFO, hold <kbd>SHIFT</kbd> for <kbd>DESTINATION 2</kbd> and <kbd>DEPTH 2</kbd>.

<img src="img/shot-lfo.webp" alt="The DriftOS LFO screen with SHIFT held. A sine wave runs across a graph from 0 to past 3 seconds. The six knobs read SPEED 2.0 Hz, DEPTH 63, PHASE OFFSET 0°, DESTINATION 2 VELO, DEPTH 2 24 and SHAPE SINE. Buttons on the left read DESTINATION 2 VELO, SHAPE SINE, SETTING and SYNC." width="100%">

*Screenshot.* LFO with SHIFT held. Knobs 4 and 5 are DESTINATION 2 and DEPTH 2.

**Also new**

- **Recorded motion.** VOLUME, PAN, SEND, PITCH and the insert FX knobs record as lanes, and so do touch-strip moves. An M badge marks anything that has one.
- **Modulation envelope.** On a sample track, add a filter, open AMP ENVELOPE and select its CUT OFF with ENV DEST or knob 6. Hold <kbd>SHIFT</kbd> to see the second envelope. Use knobs 1, 2 and 5 or drag A, H and D to shape its attack, hold and decay. Turn knob 6 right for positive depth or left for negative depth. At zero the filter stays put. Set ENV DECAY to AMP to follow the volume envelope.
- **Envelope and aftertouch routes.** On audio tracks, ENV DEST and AT DEST live under LFO › SETTING, each with its own depth.
- **See what you hear.** When something modulates a knob, a dot or tick marks the value in use right now.
- **Master Key.** One key change on BPM/QUANTIZE moves the scale root of every track set to follow it.
- **MOTION.** Tap an M badge or open AUTOMATION › MOTION to see recorded lanes as they play, with ON / OFF and CLEAR.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 09: Leave the box

> Jam in time with a laptop, then open the same app on one.

<img src="img/link-sync.svg" alt="An SP-16 running DriftOS, a laptop and a phone blink together around a four-beat ring. A row of six sync sources has Ableton Link highlighted." width="100%">

*Illustration.* The SYNC SOURCE SELECT list in UTILITY › SYNC, with Ableton Link chosen.

| Stock | DriftOS |
| --- | --- |
| Syncs over MIDI clock and PRO DJ LINK. Runs on the instrument only. Closed source. | Adds Ableton Link for tempo and phase over the network. The same app also runs on a Linux desktop. Open source. |

**Try it.** <kbd>UTILITY</kbd> › <kbd>SYNC</kbd>, select <kbd>ABLETON LINK</kbd>, then turn on start/stop sync if you want it.

<img src="img/shot-sync-link.webp" alt="The DriftOS SYNC settings in UTILITY. SYNC SOURCE SELECT reads ABLETON LINK. AUDIO IN SOURCE reads LINE IN (NOT CONNECTED). LINK SETTING reads START/STOP SYNC OFF." width="100%">

*Screenshot.* UTILITY › SYNC with ABLETON LINK chosen. LINK SETTING, below it, holds START/STOP SYNC.

**Also new**

- **USB OUT.** Send a track to a channel or pair on a USB audio interface, in MIXER › OUTPUT SETTING.
- **SAVE TO USB.** PROJECT › SAVE AS writes the project to a stick in the background.
- **RENDER AUDIO.** PROJECT › RENDER AUDIO exports each of the four stereo output pairs, with plug-ins as they play.
- **A desktop build.** On Linux x86-64 the app opens in an 800 × 480 window. Your keyboard is the panel and your mouse is the touch screen.
- **Yours to read and change.** The app is AGPL-3.0-only. The plug-in SDK is MIT.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 10: The way back

> Take a project to DriftOS and bring it home again.

<img src="img/round-trip.svg" alt="A project file travels from a stock project card to a DriftOS project card, then back again with a small sidecar file riding along. A list names what a stock export changes." width="100%">

*Illustration.* What a project keeps on the trip, and what it leaves behind.

| Going in | Coming back |
| --- | --- |
| DriftOS opens the projects and samples you made with the stock software. Arranger rows come across too. | SAVE AS PACKAGE keeps the original project's unfamiliar fields. DriftOS restores its own extras when the stock settings still match. |

**Try it.** <kbd>PROJECT</kbd> › <kbd>OPEN</kbd> lists stock projects too, and projects saved by freesp16 and LiveSP16, badged with that app's name. Opening one of those saves a converted copy in DriftOS's Projects folder and leaves the original as it was. <kbd>PROJECT</kbd> › <kbd>SAVE AS PACKAGE</kbd> writes a package the stock software can open, and reports what the stock format could not hold.

**Know before you export to stock**

- **Stock plays the first four bars.** DriftOS keeps bars 5 to 8 in the package, including their steps and locks.
- **TWO BAND becomes MASTER TEMPO.** DriftOS restores TWO BAND from the package.
- **GRAIN and WAVE switch off.** The stock software plays those tracks as TIME STRETCH OFF.
- **FLAC and MP3 become WAV.** The export converts them.
- **Most extra effects switch off.** An effect with no stock counterpart, or a plug-in effect, is written as Off. A PLUGIN track is written as a Sample track.
- **Keep a native copy.** DriftOS saves extra bars, devices and settings inside the project and in a matching sidecar. If another app already uses the sidecar, DriftOS keeps that file unchanged. Saving in stock can then erase DriftOS extras.
- **Opening a newer DriftOS project.** Unrecognized settings use defaults. SAVE reports replacements in the parts it rewrites. Use SAVE AS with a new name to keep the original.

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>MORE · AFTER THE TEN CHAPTERS</b></p>

## Smaller changes

> Twenty-five small things DriftOS adds, in four groups.

<img src="img/small-changes.svg" alt="Twelve small animated tiles: several held steps taking one knob's lock, a soloed pad, a motion lane being drawn, a slow LFO wave beside 256 and 512, a start marker moving past silence, tape reels with fading echoes, an EQ curve dragged by a handle, a touch strip with four, six and eight zones, headphones beside a crossed-out speaker, a file going to a bin and coming back, a two-tone waveform, and a temperature meter." width="100%">

*Illustration.* Twelve of the twenty-five, drawn small.

**Sequence and play**

- **Lock many steps at once.** Hold several step keys and turn a knob. Every held step takes the lock.
- **Solo from the pads.** Hold MUTE and hit a pad to solo that track.
- **MUTE MODE.** Per track, a mute either stops the sound or stops the steps.
- **MUTE / SOLO MEMORY.** Mutes and solos stay with each pattern, or with the whole scene.
- **Swap two tracks.** TRACK SETTING swaps two tracks of a scene, with their pattern columns, in one undo step and without a break in what plays.
- **Six or eight REPEAT rates.** REPEAT ZONES gives the touch strip the original four rates, six with triplets, or eight from 1/2 to 1/64.
- **Pick a track without a sound.** With TRACK MODE at SILENT (UTILITY › PADS & STRIP), a pad in TRACK mode selects its track silently, and holding TRACK while you press a pad does the same from any pad mode.

**Samples and files**

- **Slice 1 can start later.** In SET SLICE, move slice 1's START past silence or a count-in.
- **AUTO TRIM and REVERSE SELECTION.** In SAMPLING/EDIT, cut the quiet ends off a selection or render it backwards to a new file.
- **Preview in the headphones only.** With PREVIEW MONITOR at HEADPHONES, a preview never reaches MAIN or a resample.
- **Trash with a way back.** Trash entries can be put back where they were. TRASH AUTO-EMPTY can delete entries older than 7 or 30 days.
- **FIND UNUSED SAMPLES.** Checks the open project, your saved projects and stock projects on mounted storage.
- **A MIDI file onto a track.** IMPORT TO TRACK in FILES puts a MIDI file on the selected track.

**Sound and effects**

- **DECAY and SUSTAIN.** Hold SHIFT on AMP ENVELOPE and turn knobs 3 and 4. AMP DECAY OFF keeps the original attack, hold and release.
- **REVERSE while it plays.** PLAYBACK's REVERSE changes direction mid-sample, with TIME STRETCH at OFF or RESAMPLE.
- **TAPE delay.** Set a delay's MODE to TAPE. Changing TIME bends the echo's pitch, and each repeat gets darker.
- **Drag the EQ curve.** Touch a band's handle on 2 BAND EQ, PARAM EQ or CHANNEL EQ and drag it.
- **Pre or post sends.** Press the selector on an audio track in MIXER to choose a pre- or post-fader send. FX MODE sets where the send return enters.
- **Longer LFO SYNC.** Two more synced lengths: 256 and 512 steps.

**Screen and system**

- **TWO TONE waveforms.** WAVEFORM STYLE draws peaks in a muted tone and loudness in a strong one.
- **Draw motion with a finger.** On AUTOMATION, turn the rotary to scroll through four visible lanes. Tap a name to select a lane or drag across its graph to draw step locks. Push the rotary to zoom a lockable lane. ADD PARAMETER opens a lane for a parameter that has no motion yet.
- **CPU TEMP and DSP USAGE.** Two optional readouts in the status row: processor temperature, where there is a sensor, and audio load.
- **MUTE LED BRIGHTNESS.** A muted track's pad can stay lit, at a level you choose.
- **MOTION STEP LEDS.** Turn this on in UTILITY › PADS & STRIP to see dim white lights for recorded motion, PARAM steps and locks on steps without notes. It starts off. The playhead stays bright white either way.
- **Send hint.** When something modulates SEND AMOUNT but the send cannot be heard, a toast names the reason.
- **Aftertouch, tuned.** AFTERTOUCH FEEL sets sensitivity, curve, threshold and attack for pad pressure. Aftertouch mappings add up to eight destinations.

Each of these is in the DriftOS README or source code. Several are also on freesp16's own list of what is new compared to the stock software.

<img src="img/divider.svg" alt="" width="100%">

## Summary

The ten chapters in one table, with three rows from the smaller changes.

| What | Stock 1.60 | DriftOS |
| --- | --- | --- |
| Where it runs from | Built into the instrument | A USB stick, launched from its boot menu |
| Source code | Closed | **Open**, AGPL-3.0-only |
| Steps in a pattern | 64 (four bars) | **128** (eight bars) |
| Insert effects on a track | 2 (FX1, FX2) | **6** devices in a rack |
| Effect types | The stock set | The stock set **plus 17 more** |
| Plug-ins | None | **CLAP and LV2** instruments and effects |
| Track types | Sample, Thru, MIDI, TORAIZ AS-1 | Sample, Thru, MIDI, **External Synth**, **PLUGIN** |
| TIME STRETCH modes | OFF, RESAMPLE, MASTER TEMPO | Those plus **GRAIN**, **WAVE** and **TWO BAND** |
| Sample files | WAV, AIFF | Those plus **FLAC** and **MP3** |
| Randomize sequenced slices | Not available | **RANDOMIZE SLICES**: one press, new slices, same triggers |
| LFO destinations on a track | 1 | **2** |
| Longest LFO SYNC cycle | 128 steps | **512** steps |
| Amp envelope stages | Attack, hold, release | Those plus **DECAY** and **SUSTAIN** |
| Touch-strip REPEAT rates | 4 | 4, **6** or **8** |
| MIDI CC pages | CC1, CC2 | Those plus **CC3** and **CC4** (7-bit CC, 14-bit CC or NRPN) |
| Step conditions, probability, polymeter, follow actions, MIDI FX | Not available | **Included** |
| Recorded motion lanes | Not available | **Included** |
| Sync | MIDI clock, PRO DJ LINK | Adds **Ableton Link** |
| Screen themes | 1 | **4** |
| Runs on a computer | No | **Linux** desktop build |

<img src="img/divider.svg" alt="" width="100%">

## Get DriftOS

Download a stick ZIP and extract it to a FAT32 USB stick. Chapter 01 has the steps. The README goes deeper on setup, features and settings.

[Get DriftOS](https://github.com/hdslave/DriftOS/releases) ·
[Stick setup](../../README.md#run-on-the-sp-16) ·
[Full README](../../README.md) ·
[Report a bug](https://github.com/hdslave/DriftOS/issues)

Builds from `main` are on the [Actions page](https://github.com/hdslave/DriftOS/actions/workflows/ci.yml?query=branch%3Amain) as a `stick-package` artifact. GitHub asks you to sign in for that download. Releases published before the rename carry the older name, hdslaveOS-SP16.

## Contributors

- [hdslave](https://github.com/hdslave) (maintainer)
- [tristantinus](https://github.com/tristantinus)
- [Labestia](https://github.com/labestiaroot)
- [technopop47](https://github.com/technopop47)

## Where these facts come from

- DriftOS side: the project's [README](../../README.md) and source code, as of 9 December 2026.
- Stock side: DriftOS's stock import and export code, the pages of Pioneer's manual that its source cites, and Pioneer DJ's [firmware 1.60 notes](https://www.pioneerdj.com/en/news/2019/toraiz-sp-16-firmware-update-ver-160).
- Smaller changes: the same README and source code, and freesp16's list of what is [new compared to the stock software](https://github.com/freesp16/freesp16.github.io/blob/main/src/content/docs/features.mdx).
- Screenshots: chapter 02's come from the DriftOS repository. The others were taken for this guide from DriftOS's Linux desktop build at commit `9604b5a`, which runs the same app, in its SP-16 CLASSIC theme, with test sounds generated for the purpose.
- DriftOS changes often. Where this page and the app disagree, the app is right.

## About these pictures

The drawings in `img/` are generated: `tools/make_images.py` writes every SVG, with the lettering outlined so it
looks the same wherever GitHub shows it. To change one, edit the Python and run:

```bash
docs/quest/tools/fetch-fonts.sh        # once: DM Serif Display, Michroma and Titillium Web from npm (SIL OFL 1.1)
pip install fonttools
python3 docs/quest/tools/make_images.py
```

The effect icons come from `resources/icons/fx/`. `img/driftos-poster.webp` is the DriftOS poster, an image file the
tools do not generate. `img/caustics.svg`, `img/wave.svg` and `img/wave-lime.svg` are the water textures of the web page.

### The screenshots

`img/home-themes.gif` is a copy of `.github/screenshots/home-themes.gif`. The `img/shot-*.webp` files are frames from
DriftOS's Linux desktop build, which draws the same 800 × 480 screen as the instrument. TRACK MENU, both SELECT FX
screens, SEQUENCE, RANDOMIZE SLICES and TRACK TYPE come from commit `8935218`; the others from commit `9604b5a`. Four
of those, taken again at `8935218`, showed the same screen. They are 1280 × 768 because the window ran at 1.6 times that
size, and they show the SP-16 CLASSIC theme, chosen under UTILITY › DISPLAY › THEME. To take them again:

```bash
python3 docs/quest/tools/make_test_sounds.py <library>/Samples/Quest   # six computed test sounds, no recordings
driftos --window_scale=1.6 --console=1                                 # the desktop build, see the main README
shot sequence.ppm                                                      # typed at its console: saves the frame on screen
python3 docs/quest/tools/make_shots.py <folder with the frames as PNG>
```

`make_shots.py` stores each frame as lossless WebP and compares the result with the frame, pixel for pixel. Nothing is
retouched. `shot-wave-knobs.webp` is the knob row cut from one frame. `shot-randomize-slices.webp` shows five frames
in turn: the bar before, the frame after each of three presses of RANDOMIZE SLICES, and the last one again once its
message has gone.

TORAIZ and SP-16 are Pioneer DJ / AlphaTheta trademarks and identify the compatible hardware. DriftOS is independently maintained.

This manual and the drawings its tools generate are part of DriftOS and share its licence, AGPL-3.0-only. Lettering inside the drawings is set in DM Serif Display, Michroma and Titillium Web, each under the SIL Open Font License.
