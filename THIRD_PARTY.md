# Third-party components

The application is AGPL-3.0-only ([LICENSE](LICENSE)). The plug-in SDK (`sdk/sp16-clap`) is MIT. Add any
new dependency and its license to this list when it is added to the project.

| Component | Version / pin | Licence | Where | Used for |
|---|---|---|---|---|
| zlib | 1.3.2, the copy the stock firmware deflates with (so exports are byte-identical); library sources only (no `gz*`, `infback.c`, minizip); unchanged except include guards in `inflate.h` / `inftrees.h` | zlib licence (`third_party/zlib/LICENSE`) | `third_party/zlib` → linked | stock `.prj` container and step/section blobs (inflate on import, deflate byte-identical on export) |
| CLAP C headers | 1.2.9 (`include/clap/**`, unchanged; taken from the PR #16 vendoring) | MIT (`third_party/clap/LICENSE`) | `third_party/clap/include` (header-only) | the PLUGIN track's plug-in ABI (`src/plugin/clap`), the SDK example and the test fixtures |
| LV2 C headers | [1.18.10](https://github.com/lv2/lv2/tree/v1.18.10), selected extensions | ISC (`third_party/lv2/LICENSE`) | `third_party/lv2/include` (header-only) | LV2 instance, Atom/MIDI, options, state and worker ABI |
| Serd | [0.32.4](https://github.com/drobilla/serd/tree/v0.32.4), library sources | ISC (`third_party/serd/LICENSE`) | `third_party/serd` → linked | Read LV2 Turtle metadata without loading plug-in code |
| dr_flac and dr_mp3 | [dfbebc3](https://github.com/mackron/dr_libs/tree/dfbebc36e7a17a0f9511798c1bd77d96f0e74413), decoder headers | MIT-0 option (license in the source directory) | `third_party/dr_libs` → linked | Read FLAC and MP3 samples |
| Ableton Link | [4.1.1, 5ba907a](https://github.com/Ableton/link/tree/5ba907ae027a8c2ec8824463e37296dcefc5e9be) | GPL-2.0-or-later, combined with the application under GPLv3/AGPLv3 §13 (notice and license in the source directory) | `third_party/ableton-link` → linked | Network tempo, beat phase and optional transport sync |
| Asio standalone | 1.38.2, Ableton's [8806a68](https://github.com/chriskohlhoff/asio/tree/8806a6803cde7054c3049d3666d3ec36786568c5) pin | BSL-1.0 | `third_party/ableton-link/modules/asio-standalone` → linked | Ableton Link networking |
| Catch2 | v3.7.1, amalgamated (`catch_amalgamated.{hpp,cpp}`, `extras/Catch*.cmake`) | BSL-1.0 (`third_party/catch2/LICENSE.txt`) | `third_party/catch2` | unit tests (host only, not shipped) |
| DejaVu Sans (symbol subset) | 2.37 (SHA-256 `abdc775b21b1bc470d50c97e790d276f2054b7504e56e5bd3e64f48d68582322`; only the subset is in the repository) | Bitstream Vera + public-domain changes (`resources/fonts/DEJAVU-LICENSE.txt`) | `resources/fonts/DejaVuSans-Symbols.subset.ttf` | atlas fallback for the 11 UI symbols Inter lacks (✕ ⟲ ▸ ▾ ⌂ …) |
| Inter | 4.1, `Inter-4.1.zip` from github.com/rsms/inter/releases/tag/v4.1, SHA-256 `9883fdd4a49d4fb66bd8177ba6625ef9a64aa45899767dde3d36aa425756b11e` | SIL OFL 1.1, no Reserved Font Name (`resources/fonts/INTER-LICENSE.txt`) | `resources/fonts/Inter-{Light,Regular,Medium,SemiBold}.subset.ttf`, rasterised into the glyph atlas (`resources/atlas/`) | UI font in the token weights 300/400/500/600; subsets (Latin-1, Latin Extended-A, UI symbols; Light/Medium with tnum+ss01 frozen) made by `resources/fonts/subset.py` |
| JetBrains Mono | 2.304, `JetBrainsMono-2.304.zip` from github.com/JetBrains/JetBrainsMono/releases/tag/v2.304, SHA-256 `6f6376c6ed2960ea8a963cd7387ec9d76e3f629125bc33d1fdcd7eb7012f7bbf` | SIL OFL 1.1, no Reserved Font Name (`resources/fonts/JETBRAINSMONO-LICENSE.txt`) | `resources/fonts/JetBrainsMono-Regular.subset.ttf` | debug readouts (02-tokens.md font.family.mono) |
| fontTools | 4.55.0 (pip, developer tool only, not shipped) | MIT | — | `resources/fonts/subset.py` (font subsetting, run by hand) |
| Khronos EGL/GLES headers | Debian bookworm `libegl-dev`/`libgles-dev` (toolchain image), the desktop's packages | MIT / Apache-2.0 (Khronos) | toolchain sysroot, the developer's system | compiling the GLES2 renderer (`src/hal/Gles2.h`, the EGL surfaces); no Khronos code is linked, EGL/GLES are loaded at run time |
| Linux desktop system libraries (libasound, libX11, libXext, libXi; Wayland: libwayland-client, libwayland-egl, libxkbcommon; Mesa / libglvnd EGL + GLES2; JACK) | the desktop's packages (Ubuntu: `libasound2-dev`, `libx11-dev`, `libxext-dev`, `libxi-dev`, `libegl-dev`, `libgles-dev`; Wayland: `libwayland-dev`, `libxkbcommon-dev`, `wayland-protocols`) | LGPL-2.1 (alsa-lib, JACK's libjack) / MIT (X11, Wayland, xkbcommon, Mesa, libglvnd) | the developer's system | the `linux` platform: libasound, the X11 and Wayland libraries are linked; EGL/GLES and libjack are loaded at run time (no GL or JACK library is linked); not redistributed |
| Debian wheezy armel sysroot (eglibc 2.13, libasound, libX11, fontconfig, …) | archive.debian.org, built in `toolchain/Dockerfile` | LGPL / MIT / various (Debian) | toolchain image | cross-linking against the device's libraries; not redistributed |
| GCC 11.4 + binutils 2.40 | built in `toolchain/Dockerfile` | GPLv3 + GCC Runtime Library Exception | toolchain image | cross compiler; libstdc++/libgcc statically linked under the runtime exception |
| QEMU user mode (`qemu-arm`) | Debian bookworm `qemu-user` (toolchain image only) | GPLv2 | toolchain image | runs the armel unit tests and a boot in the armel check (`scripts/armel-check.sh`); a build tool, never linked or shipped |
| FreeType | 2.13.3 (build tool only: `tools/gen/gen_atlas.py`) | FreeType License (BSD-style) or GPLv2 | developer system / toolchain image | rasterising the glyph atlas at build time; not linked into the app |
| fdlibm `logf` / `log10f` / `powf` / `tanf` (float versions, as in glibc ≤ 2.27) | the public algorithm (Sun Microsystems 1993, float conversion by Ian Lance Taylor, Cygnus Support), ported in C++ from the research's MIT transliteration `tools/fx/fdlibm_powf.py` at `8901c97` | fdlibm notice (permissive) ([notice](licenses/FDLIBM-LICENSE.txt)) | `src/dsp/kernels/filter_fdlibm.h`, `src/dsp/kernels/phaser_tanf.h` → linked | filter and EQ glide timing, EQ and phaser frequency calculations |
| Design tokens and mockups | Sixteen spec, `07-ui-design/tokens.json`, `mockups/*.svg` (pinned copies listed with their SHA-256 in `resources/design/SPEC_VERSION`) | AGPL-3.0-only for the copy used by this project | `resources/design/` | theme generation, snapshot test |
| MIDI Guide by Pencil Research and contributors | [215c64e8](https://github.com/pencilresearch/midi/tree/215c64e8d3b33e0b248f62f75531b409a002ea2f) | [CC BY-SA 4.0](resources/midi-guide/LICENSE.txt) | [bundled preset data and attribution](resources/midi-guide/NOTICE.txt) | External Synth controller presets |
| freesp16 boot menu | [v1.3.0, 6c3b071](https://github.com/freesp16/bootmenu/tree/v1.3.0) with [the VHS patch](tools/launch-transition/bootmenu-v1.3.0.patch); the prebuilt image and its source archive are pinned by SHA-256 in `tools/bundled-bootmenu.tsv` | GPL-3.0-or-later (`licenses/BOOTMENU-LICENSE.txt`); the VHS additions AGPL-3.0-only; its Inter subsets SIL OFL 1.1 (notice in the source archive) | the stick ZIP's `autoexec.bin`: a separate program, not linked, not in this repository | starts the app from the stick, plays the launch transition, unmounts the stick before power-off |

Time-stretch: no third-party library. The MASTER TEMPO backends are the project's own code
in `src/dsp/stretch/`. They include `pvoc` (phase vocoder), `wsola` (time domain), `none` (resample only)
and `two-band` (a streaming implementation of tristantinus's SP-16 APP transient-locked two-band WSOLA design,
ported with the author's permission).
Signalsmith Stretch (MIT) and Rubber Band (GPLv2+ or a commercial licence from its authors, R2 engine) stay candidates should the device bench and a
listening test reject the own backends; either would then be vendored at a pinned release and listed above.

Research inputs used only to generate test data, never shipped: the research repository's `docs/` (CC BY 4.0) and
`tools/fx/` Python models (MIT; `glibc_expf.py` LGPL-2.1-or-later; fdlibm notices). No firmware.
The cases under `tests/golden/` were generated from them (by v1's `tools/golden-gen/`, from a separate checkout at the
spec's pinned commit `8901c97`; not vendored, not linked). Each case lists the model files it ran with their licence and
SHA-256. Committed goldens are
generated signals run through those models; nothing firmware-derived is loaded (the table loaders are stubbed out).

## Bundled SP-16 plug-ins

Anvil, Cortex Filter, Machine, Reverie and Slink use the [hdslave Plug-in License](LICENSE-hdslave-plugins.txt).
Kerf's code uses the MIT license and its Inter font uses the SIL Open Font License 1.1.
The stick ZIP keeps Kerf's [original notices](https://github.com/hdslave/kerf/blob/v0.6.5/release-docs/LICENSES.txt)
in `PluginDocs/hdslave Kerf-docs/LICENSES.txt`.

Each plug-in runs as a separate CLAP module. The original binaries go in `Plugins/` and their manuals and
licenses go in `PluginDocs/`. The release assets and their SHA-256 pins are in
[tools/bundled-plugins.tsv](tools/bundled-plugins.tsv).
