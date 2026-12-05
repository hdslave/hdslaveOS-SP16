# LiveSP16 v2 core tracking

hdslaveOS-SP16 incorporates selected AGPL-3.0-only core changes from
[LiveSP16](https://github.com/labestiaroot/livesp16) by labestiaroot.

Last reviewed: [LiveSP16 main at `9e6190e5`](https://github.com/labestiaroot/livesp16/commit/9e6190e5fbcb389adbcae0e390c1707c6978b90a).
The common freesp16 v2 baseline is `af377017`.

| LiveSP16 change | Status in hdslaveOS-SP16 |
| --- | --- |
| [MIDI queue handoff](https://github.com/labestiaroot/livesp16/commit/3da23791) and [Pro DJ Link test timing](https://github.com/labestiaroot/livesp16/commit/657fcb7c) | Ported. MIDI merge queues are drained before the new writer starts. |
| [Hardware bring-up](https://github.com/labestiaroot/livesp16/pull/2) | Ported ALSA unlink and teardown order, playback prefill, capture gap fade, return polarity and send/return gain, current-page memory locking, UI affinity, GLES2 with software fallback, framebuffer and backlight handling, ribbon REPEAT targeting, and return to boot menu with boot-stick eject protection. |
| [Latency-primed filter crossfade](https://github.com/labestiaroot/livesp16/commit/6a4af079) | Available for continuously connected external loops when their measured latency is configured. The built-in loop uses its existing relay and short dip. |
| Hardware-specific settings traced to stock disassembly | The fixed relay level, replacement strip SPI setup, and stock ALSA silence parameters are pending independent evidence. |
| LiveSP16 branding, packaging and fork CI | Outside the v2 core sync. |
| [Archived v1 LV2 adapter](https://github.com/labestiaroot/livesp16/blob/8a437bfd/src/services/plugin/Lv2HostAdapter.cpp) and [DSP admission check](https://github.com/labestiaroot/livesp16/blob/8a437bfd/src/engine/DspBudgetGovernor.cpp) | Adapted to the v2 PLUGIN host. LV2 uses standard bundle metadata. The admission check uses the device's DSP load and plug-in counts for new selections. |

To review a later snapshot, add a local remote if needed and fetch only its v2 main branch:

```sh
git remote add -t main --no-tags livesp16 https://github.com/labestiaroot/livesp16.git
git remote set-url --push livesp16 disabled://livesp16
git fetch livesp16
git log --first-parent --oneline 9e6190e5..livesp16/main
git diff 9e6190e5..livesp16/main -- src tests
```

Use the last reviewed revision for the next comparison. Apply the relevant changes individually and run the focused
tests, lint, and the ARM/glibc build for unit code. Record what was applied and update the revision above.

Projects saved by LiveSP16 and freesp16 are read by UNIVERSAL PROJECT LOADING. Their project format is tracked apart
from the core sync, with its own revisions, in [src/services/universal](src/services/universal/README.md).
