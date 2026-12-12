# Deck hardware integration

The unit build pins Deck at `8d3297f4` for the SPI panel and touchscreen. DriftOS maps the panel events and pad
triggers to its own HAL and uses its SP-16 audio, strip, display, storage and standby paths. The local Deck input
notification patch preserves the native idle UI wake on control and touch events. Release source archives include
the Deck source used in the unit build. [Pinned Deck source](https://github.com/freesp16/deck/commit/8d3297f44b15708f442ed833814bceec390c03fd)

The DJS-1000 uses Deck's panel map and stereo S24 codec group. DriftOS maps the second output pair to PHONES and
keeps LINE IN available for sampling. The fader, RANGE, RESET, SYNC, MASTER, FX and LIVE SAMPLING handlers are
adapted from Jérémi Panneton's FreeSP-16 work. FX ON and LEVEL address the first Master FX slot. HOT SLICE is
recognized by the panel map and has no application behavior yet. [Initial DJS-1000 port](https://github.com/freesp16/freesp16/pull/32) · [DJ controls and audio routing](https://github.com/freesp16/freesp16/commit/55ca9ab8)

# LiveSP16 v2 core tracking

DriftOS incorporates selected AGPL-3.0-only core changes from
[LiveSP16](https://github.com/labestiaroot/livesp16) by labestiaroot.

The hardware bring-up review used [LiveSP16 main at `9e6190e5`](https://github.com/labestiaroot/livesp16/commit/9e6190e5fbcb389adbcae0e390c1707c6978b90a).
The December 6, 2026 feature comparison used [LiveSP16 main at `506e3fca`](https://github.com/labestiaroot/livesp16/commit/506e3fcab274fd28136abea13f8e9ef5a6ad1f51).
The common freesp16 v2 baseline is `af377017`.

| LiveSP16 change | Status in DriftOS |
| --- | --- |
| [MIDI queue handoff](https://github.com/labestiaroot/livesp16/commit/3da23791) and [Pro DJ Link test timing](https://github.com/labestiaroot/livesp16/commit/657fcb7c) | Ported. MIDI merge queues are drained before the new writer starts. |
| [Hardware bring-up](https://github.com/labestiaroot/livesp16/pull/2) | Ported ALSA unlink and teardown order, playback prefill, capture gap fade, return polarity and send/return gain, current-page memory locking, UI affinity, GLES2 with software fallback, framebuffer and backlight handling, ribbon REPEAT targeting, and return to boot menu with boot-stick eject protection. |
| [Latency-primed filter crossfade](https://github.com/labestiaroot/livesp16/commit/6a4af079) | Available for continuously connected external loops when their measured latency is configured. The built-in loop uses its existing relay and short dip. |
| Hardware-specific settings traced to stock disassembly | The fixed relay level, replacement strip SPI setup, and stock ALSA silence parameters are pending independent evidence. |
| [Slice pad colors](https://github.com/labestiaroot/livesp16/commit/72274904) and [touch-strip SCRATCH](https://github.com/labestiaroot/livesp16/commit/2bec4919) | Adapted from labestiaroot's LiveSP16. Colors use an unused hdslaveOS field tag alongside stock AREA. The scratch reader supports float, 16-bit PCM and packed 24-bit PCM. |
| [Touch-strip REPEAT settings](https://github.com/labestiaroot/livesp16/commit/72274904) | Adapted. The 4-, 6- and 8-zone layouts share one rate and lamp table. The target-priority setting keeps DriftOS's HOLD behavior. |
| [Silent meter redraw fix](https://github.com/labestiaroot/livesp16/commit/cf870625) | Adapted. Silence stops refreshing stereo peak holds. New meter data wakes the display, and expired peak and clip markers get a final redraw. |
| [Idle UI cadence](https://github.com/labestiaroot/livesp16/commit/4433745a), [indexed GLES2](https://github.com/labestiaroot/livesp16/commit/459930c5), and [inactive LFO gating](https://github.com/labestiaroot/livesp16/commit/63ceb203) | Adapted. Native input interrupts the idle wait. Indexed geometry uses rotating buffers in the existing renderer, and an unrouted LFO keeps advancing while its modulation publishing is skipped. |
| LiveSP16 branding, packaging and fork CI | Outside the v2 core sync. |
| [Archived v1 LV2 adapter](https://github.com/labestiaroot/livesp16/blob/8a437bfd/src/services/plugin/Lv2HostAdapter.cpp) and [DSP admission check](https://github.com/labestiaroot/livesp16/blob/8a437bfd/src/engine/DspBudgetGovernor.cpp) | Adapted to the v2 PLUGIN host. LV2 uses standard bundle metadata. The admission check uses the device's DSP load and plug-in counts for new selections. |

### Optimization roadmap, PR-01 to PR-05

The performance commits behind labestia's hardware optimization roadmap were reviewed up to
[LiveSP16 main at `a4189766`](https://github.com/labestiaroot/livesp16/commit/a4189766). The roadmap's feature items
(PR-06 to PR-09) are not part of this review, and the general sync above stays at `9e6190e5`. Each port gives the same
output bits as the code it replaces unless its row says otherwise. None has been measured on the unit yet.

| LiveSP16 change | Status in DriftOS |
| --- | --- |
| [NEON codec conversions](https://github.com/labestiaroot/livesp16/commit/f457abd6) and [transposed TDM packing](https://github.com/labestiaroot/livesp16/commit/4be2b552) | TDM and S24 playback packing use four-frame SIMD with dither off, the SP-16 default. S24 capture unpacking uses SIMD and applies the return gain during conversion. |
| [Engine output fast path](https://github.com/labestiaroot/livesp16/commit/4be2b552) | Adapted. Whole aligned engine blocks are written straight into the device buffers. |
| [OnDemand FX in the bridge](https://github.com/labestiaroot/livesp16/commit/63a34276) | Instances were already released here. Adapted: the bridge now resends a released FX type as soon as it is chosen again, instead of waiting for its resend guard. |
| [Relaxed join spin](https://github.com/labestiaroot/livesp16/commit/da64a199) | Ported to the core 3 helper's join. |
| [Saved interrupt routing](https://github.com/labestiaroot/livesp16/commit/b8c0a101) | Adapted. Leaving the program gives every moved interrupt the cores it had before. The governor guard, core-3 thread pinning and extra interrupt rules are not taken, because they change nothing on the unit. |
| [Release LTO](https://github.com/labestiaroot/livesp16/commit/10b32bb5) | Enabled by default for SP-16 Release builds. Set `APP_LTO=OFF` to compare the same build without it. |
| [int16 sample storage](https://github.com/labestiaroot/livesp16/commit/5896dd44) | Samples of 8 and 16 bits were already stored as int16 here. Only the NEON int16 read was taken. |
| [Dual-core worker](https://github.com/labestiaroot/livesp16/commit/f7247230) and [greedy balancer](https://github.com/labestiaroot/livesp16/commit/87f3ecea) | Superseded by the Core 3 helper. Its adaptive track split is the default on SP-16 internal audio when scheduling permits. |
| [MMAP transfer](https://github.com/labestiaroot/livesp16/commit/9be11c9e) and [its follow-up](https://github.com/labestiaroot/livesp16/commit/ec2a6b27) | Not taken. On ARM, Linux 3.0's ALSA maps neither the status record nor the control record, so MMAP adds HWSYNC calls instead of saving work. The first commit on its own also left the streams unstarted. |
| [TPDF dither](https://github.com/labestiaroot/livesp16/commit/4be2b552) | Available via `dither=1`. Undithered playback uses the SIMD packing path by default. |
| [Unused input/output gating and LFO mask](https://github.com/labestiaroot/livesp16/commit/63ceb203), [FX silence sleep](https://github.com/labestiaroot/livesp16/commit/2e4c7cde), [silent chain bypass and UI idle tick](https://github.com/labestiaroot/livesp16/commit/4433745a) | Not taken. With the packing vectorized, gating saves little and only when the unit is idle. The -90 dBFS FX sleep cuts off long echoes and resets stateful effects. |
| [clock_gettime gating](https://github.com/labestiaroot/livesp16/commit/3eb6b0a2) | Not taken. It moves the MIDI and clock time base and delays the watchdog heartbeat, to save about 0.1 % of a core. |
| [Targeted mlock](https://github.com/labestiaroot/livesp16/commit/a8b89a46) | Not taken. It gives up prefaulting the whole process. |
| [Temporary path, O_NOATIME and FPSCR guards](https://github.com/labestiaroot/livesp16/commit/bb939719) | Not taken. On the 32-bit build it breaks files of 2 GiB or more. |
| [Cache-line alignment, PLD and converter table](https://github.com/labestiaroot/livesp16/commit/574f1122) | Not taken. No measured gain, and the converter table needs an independent source. |
| [64×3 profile and NEON RGB565](https://github.com/labestiaroot/livesp16/commit/478e99fa) | Not taken. The RGB565 path serves only the software renderer fallback, and the shorter buffer is untested on the unit. |
| [Disk streaming](https://github.com/labestiaroot/livesp16/commit/dff38fb8) | Not taken. It is not connected to playback. |
| [GLES2 VBO ring](https://github.com/labestiaroot/livesp16/commit/ccbc1a07), [split shaders](https://github.com/labestiaroot/livesp16/commit/459930c5), [`/dev/fb0` resize for flipping](https://github.com/labestiaroot/livesp16/commit/20c5ad87) and [`/dev/fb1` overlay](https://github.com/labestiaroot/livesp16/commit/ed1c5fda) | Not taken. No gain has been measured. Resizing `/dev/fb0` at run time and adding a second user of `/dev/fb1` both need a unit test first. |

### Comparison document: hardware, real-time and storage changes

labestia's comparison of freesp16 and LiveSP16 was checked against this tree with LiveSP16 main at
[`21460690`](https://github.com/labestiaroot/livesp16/commit/21460690), which adds no performance code after
`a4189766`. It names no further speed or memory change to port. What it lists beyond the table above is hardening:

| Comparison item | Status in DriftOS |
| --- | --- |
| Playback prefill, capture de-click fade, bounded wait on MAIN, display restore on exit, backlight path guard, write-only GPIO, boot-stick eject protection, EXIT TO BOOTMENU, glibc and float-ABI checks | Already here, some in another form. |
| Skipping the core 3 wake for an empty track set | Covered by the adaptive split: the helper is woken only when it has tracks or had them in the last block. |
| Checked directory sync in the bundle writer | Candidate. The two checks before the install can be taken. The check after the install must not report a failed save as written: a first save's failure path removes the new bundle, which by then is installed. |
| Default-NaN mode beside flush-to-zero | Not taken. On the Cortex-A9 it changes NaN payloads in scalar code only, not speed. |
| Standalone standby and the internal low-space guard | Not taken. Neither is called in LiveSP16, and here the guard would block deleting files when space is low. |
| Strip SPI setup and the backlight device path | Not taken. Their values need an independent source. |
| Touch and strip input filtering, selector acceleration, overcurrent and thermal alerts, telemetry file, optimization-level gate | Behaviour or tooling rather than optimization. Not reviewed for porting. |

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

## freesp16 SP-16 ports

This work incorporates selected changes from [freesp16 main at `dbcbceb6`](https://github.com/freesp16/freesp16/commit/dbcbceb6)
and adapts the SP-16 panel and codec refinements from its pinned [deck revision](https://github.com/freesp16/deck/commit/8d3297f4)
to the existing platform layer. Both sources are distributed under the AGPL-3.0.

The internal codecs use explicit playback start after the first rendered period and a bounded reopen
after MAIN errors, following [deck's SP-16 startup and recovery changes](https://github.com/freesp16/deck/commit/f7f713f).
The 128-frame, three-period default follows [LiveSP16's buffer profile](https://github.com/labestiaroot/livesp16/blob/506e3fca/src/app/Bootstrap.cpp).

The stock LFO word and destination mappings follow [freesp16's importer correction](https://github.com/freesp16/freesp16/commit/64c7ba48).
The SP-16 sidecar carries native LFO destinations and sync divisions that the stock file cannot represent.

The [Sequence Follow port](https://github.com/freesp16/freesp16/pull/60) pauses bar following during physical and touch
step edits. DriftOS adds AUTO to preserve the existing defaults for 4 BARS and 8 BARS.

The standalone [PING PONG DELAY](https://github.com/freesp16/freesp16/commit/992473ad) is available in all native effect slots.
The stock sequencer codec follows the [OFFSET and RETRIGGER SPEED corrections](https://github.com/freesp16/freesp16/commit/4ba6fdc4)
and the shared MIDI and AS-1 lock assignments from the LFO correction. Earlier hdslaveOS sidecars retain the
sequencer reading used by the release that wrote them.

Projects saved by LiveSP16 and freesp16 are read by UNIVERSAL PROJECT LOADING. Their project format is tracked apart
from the core sync, with its own revisions, in [src/services/universal](src/services/universal/README.md).
