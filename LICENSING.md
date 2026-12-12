# Licensing

The application source, documentation, and project-owned artwork and design files are licensed under the
GNU Affero General Public License, version 3 only (AGPL-3.0-only). See [LICENSE](LICENSE) for the license text.

The [app icon](resources/icons/app-icon.png) and [DRIFTOS backdrop](resources/theme/driftos-flare.png) are
available under AGPL-3.0-only. The backdrop is copyright © 2026 hdslave. The PNGs in this repository are the
artwork used by the build.

The project started from the v2 line of [freesp16](https://github.com/freesp16/freesp16) under its AGPL option.
Earlier upstream releases keep the licenses under which they were published. See the license in the matching
source revision for an older release.

- The plug-in SDK under [`sdk/sp16-clap`](sdk/sp16-clap) is [MIT](sdk/sp16-clap/LICENSE).
- The [VHS boot-menu patch](tools/launch-transition/bootmenu-v1.3.0.patch) contains AGPL-3.0-only additions
  and context from the [GPL-3.0-or-later boot menu](https://github.com/freesp16/bootmenu/blob/v1.3.0/LICENSE).
  The stick package installs that patched menu as `autoexec.bin`, with the [GPL text](licenses/BOOTMENU-LICENSE.txt)
  and a `BOOTMENU.txt` that links its corresponding source archive. Each release carries that archive.
- Third-party components keep the licenses listed in [THIRD_PARTY.md](THIRD_PARTY.md).
- The bundled CLAP plug-ins are separate programs. Anvil, Cortex Filter, Machine, Reverie and Slink use the
  [hdslave Plug-in License](LICENSE-hdslave-plugins.txt). Kerf's code is MIT licensed. Its
  [license file](https://github.com/hdslave/kerf/blob/v0.6.6/release-docs/LICENSES.txt) also covers the Inter font.

Each sampler release includes the corresponding DriftOS source archive, with the build scripts, editable
resources, and license notices. See [LICENSE](LICENSE) for source obligations when distributing
modified builds or offering network access to a modified version.
