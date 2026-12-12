"""Device rack, new effects, plug-ins, grain/wave and chop pictures."""
import math
import random
import re
from pathlib import Path

from quest_lib import *  # noqa: F401,F403
from quest_lib import BODY, BODY_R, DISPLAY, ICONS, LABEL, frame, glass, kf, n, pill, star, text, wave_points


def icon(name: str, x: float, y: float, size: float, colour: str, extra: str = "") -> str:
    """One of DriftOS's own effect icons (resources/icons/fx, 24-unit stroke drawings)."""
    src = (ICONS / f"{name}.svg").read_text()
    inner = re.search(r"<svg[^>]*>(.*)</svg>", src, re.S).group(1)
    inner = re.sub(r"<title>.*?</title>", "", inner, flags=re.S)
    inner = re.sub(r"\s+", " ", inner).strip()
    return (f'<g transform="translate({n(x)} {n(y)}) scale({n(size / 24)})" color="{colour}" fill="none" stroke="currentColor" '
            f'stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"{extra}>{inner}</g>')


# ── chapter 4: the device rack ─────────────────────────────────────────────────────────────────────────────────────
def rack() -> str:
    D = 10
    pitch, cw, ch = 146, 130, 118
    y = 292
    devices = [("filter", "FILTER", AQUA), ("tapeecho", "TAPE ECHO", "#86c5ff"), ("platereverb", "PLATE REVERB", IRIS),
               ("compressor", "COMPRESSOR", MINT), ("ext", "PLUG-IN", LIME)]
    css = f"""
.d1{{animation:d1 {D}s cubic-bezier(.5,0,.2,1) infinite}}.d2{{animation:d2 {D}s cubic-bezier(.5,0,.2,1) infinite}}
@keyframes d1{{0%,24%{{transform:translate(0,0)}}28%{{transform:translate(0,-16px)}}40%{{transform:translate({pitch}px,-16px)}}44%,80%{{transform:translate({pitch}px,0)}}84%{{transform:translate({pitch}px,-16px)}}94%{{transform:translate(0,-16px)}}98%,100%{{transform:translate(0,0)}}}}
@keyframes d2{{0%,30%{{transform:translateX(0)}}40%,84%{{transform:translateX(-{pitch}px)}}94%,100%{{transform:translateX(0)}}}}
.byp{{animation:byp {D}s linear infinite}}{kf('byp', [(0, 1), (50, 1), (52, .3), (70, .3), (72, 1), (100, 1)])}
.lamp{{animation:lamp {D}s linear infinite}}{kf('lamp', [(0, LIME), (50, LIME), (52, '#52727a'), (70, '#52727a'), (72, LIME), (100, LIME)], 'fill')}
.add{{animation:add 1.8s ease-in-out infinite}}@keyframes add{{50%{{stroke-opacity:.25}}}}
"""
    cards = ""
    for i, (ic, name, col) in enumerate(devices):
        x = 44 + i * pitch
        cls = {1: "d1", 2: "d2", 3: "byp"}.get(i, "")
        lamp = f'<circle class="lamp" cx="{x + cw - 16}" cy="{y + 16}" r="5" fill="{LIME}"/>' if i == 3 else f'<circle cx="{x + cw - 16}" cy="{y + 16}" r="5" fill="{LIME}"/>'
        cards += (f'<g class="{cls}">{glass(x, y, cw, ch, 14, col)}'
                  f'<path d="M{x + 12} {y + 12}h14M{x + 12} {y + 17}h14M{x + 12} {y + 22}h14" stroke="#ffffff" stroke-opacity=".55" stroke-width="1.6" stroke-linecap="round"/>'
                  f'{lamp}{icon(ic, x + cw / 2 - 24, y + 30, 48, col)}'
                  f'{text(LABEL, name, 10, x + cw / 2, y + ch - 14, "#ffffff", "middle", 1)}</g>')
    ax = 44 + 5 * pitch
    cards += (f'<rect class="add" x="{ax}" y="{y}" width="{cw}" height="{ch}" rx="14" fill="none" stroke="url(#liquidH)" stroke-width="1.5" stroke-dasharray="6 7"/>'
              f'{text(DISPLAY, "+", 30, ax + cw / 2, y + 62, "url(#chrome)", "middle")}{text(LABEL, "ADD", 12, ax + cw / 2, y + ch - 20, LIME, "middle", 2)}')
    nums = "".join(text(LABEL, str(i + 1), 11, 44 + i * pitch + cw / 2, y + ch + 22, MUTED, "middle") for i in range(6))
    stock = ""
    for i, name in enumerate(["FX1", "FX2"]):
        x = 44 + i * pitch
        stock += (f'<rect x="{x}" y="128" width="{cw}" height="76" rx="12" fill="#191b25" stroke="#4a4f60" stroke-width="1.2"/>'
                  f'{text(DISPLAY, name, 20, x + cw / 2, 174, STOCK, "middle", 1)}')
    body = f"""
{text(LABEL, "STOCK", 14, 44, 114, STOCK, spacing=2)}{text(BODY_R, "two insert effects on a track", 17, 122, 114, MUTED)}
{stock}{text(DISPLAY, "2", 54, 916, 190, STOCK, "end")}
<path d="M44 236H916" stroke="{LINE}" stroke-dasharray="2 6"/>
{text(LABEL, "DRIFTOS", 14, 44, 274, LIME, spacing=2)}{text(BODY_R, "a rack of six devices on a track", 17, 146, 274, TEXT)}
{cards}{nums}
{text(BODY_R, "Drag a grip to reorder. Tap an indicator to bypass. Tap + ADD for an effect or a plug-in.", 16, 44, 468, MUTED)}
"""
    return frame(960, 540, "04", "Device Rack", "Stock FX1 and FX2 open as the first two devices of the rack.", body, css,
                 desc="Stock shows two effect slots, FX1 and FX2. DriftOS shows a rack of six device places: two devices swap places, one is bypassed, and the sixth place offers ADD.")


# ── chapter 4: effects DriftOS adds ────────────────────────────────────────────────────────────────────────────────
def fxwall() -> str:
    items = [("channeleq", "CHANNEL EQ"), ("transient", "TRANSIENT"), ("tapeecho", "TAPE ECHO"), ("limiter", "LIMITER"),
             ("ringmod", "RING MOD"), ("tremolo", "TREMOLO"), ("autopan", "AUTO PAN"), ("autowah", "AUTO WAH"),
             ("parameq", "PARAM EQ"), ("platereverb", "PLATE REVERB"), ("imager", "STEREO IMAGER"),
             ("freqshift", "FREQ SHIFTER"), ("resonator", "RESONATOR"), ("pingpong", "PING PONG DELAY"),
             ("vpitch", "VINTAGE PITCH"), ("reversereverb", "REVERSE REVERB"), ("afsControl", "ANALOG FILTER CTRL")]
    cols, tw, th, gx, gy = 5, 160, 84, 18, 96
    tiles = ""
    for i, (ic, name) in enumerate(items):
        r, c = divmod(i, cols)
        in_row = min(cols, len(items) - r * cols)
        x0 = (960 - (in_row * tw + (in_row - 1) * gx)) / 2  # each row centred, the short last row too
        x, y = x0 + c * (tw + gx), 90 + r * gy
        col = PADS16[(c * 3 + r * 2) % 16]
        d = (c + r) * .28
        tiles += (f'{glass(x, y, tw, th, 14, LINE)}'
                  f'<rect class="lit" style="animation-delay:{n(d)}s" x="{n(x)}" y="{y}" width="{tw}" height="{th}" rx="14" fill="{col}" fill-opacity=".14" stroke="{col}" stroke-width="1.6"/>'
                  f'{icon(ic, x + tw / 2 - 20, y + 10, 40, col)}'
                  f'{text(LABEL, name, 10, x + tw / 2, y + 70, "#ffffff", "middle", .8)}')
    css = ".lit{opacity:.25;animation:lit 3.6s ease-in-out infinite}@keyframes lit{0%,100%{opacity:.25}18%{opacity:1}45%{opacity:.25}}"
    return frame(960, 540, "04", "Seventeen more effects", "None of these seventeen exists on stock. All but ANALOG FILTER CTRL also load on Send and Master.",
                 tiles, css, desc="A wall of seventeen effect icons that light in a wave: Channel EQ, Transient, Tape Echo, Limiter, Ring Mod, Tremolo, Auto Pan, Auto Wah, Param EQ, Plate Reverb, Stereo Imager, Freq Shifter, Resonator, Ping Pong Delay, Vintage Pitch, Reverse Reverb and Analog Filter Ctrl.")


# ── chapter 5: plug-ins ────────────────────────────────────────────────────────────────────────────────────────────
def plugins() -> str:
    carts = [("ANVIL", "PERCUSSION SYNTH", AQUA, 0), ("CORTEX FILTER", "STEREO FILTER EFFECT", MINT, 1),
             ("KERF", "MONO SUBTRACTIVE SYNTH", "#ff9c33", 0),
             ("MACHINE", "SYNTH AND DRUM KIT", "#ff729c", 0),
             ("REVERIE", "PAD AND CHORD SYNTH", IRIS, 0), ("SLINK", "ACID BASS SYNTH", LIME, 0)]
    D = 3.5 * len(carts)
    slot = 100 / len(carts)
    sock = [172, 342]  # track socket, fx socket (y of the docked cartridge)
    px = 610
    css, out = "", ""
    for i, (name, kind, col, s) in enumerate(carts):
        y = 84 + i * 61
        dx, dy = px - 44 - 232, sock[s] - y
        docked = f"translate({dx}px,{dy}px)"
        rest = "translate(0,0)"
        css += kf(f"c{i}", [(i * slot, rest), ((i + .2) * slot, docked),
                           ((i + .8) * slot, docked), ((i + 1) * slot, rest)], "transform")
        out += (f'<g style="animation:c{i} {D}s cubic-bezier(.6,0,.2,1) infinite">{glass(44, y, 250, 56, 12, col)}'
                f'<rect x="286" y="{y + 13}" width="18" height="30" rx="3" fill="url(#chrome)"/>'
                f'<circle cx="64" cy="{y + 28}" r="7" fill="{col}"/>'
                f'{text(DISPLAY, name, 15, 82, y + 25, "#ffffff", spacing=.8)}{text(LABEL, kind, 9, 82, y + 43, MUTED, spacing=1)}</g>')
    css += ".osc{stroke-dasharray:14 10;animation:osc 1.2s linear infinite}@keyframes osc{to{stroke-dashoffset:-48}}"
    # each trace stays inside its screen (x px+90 to px+286), with a 10px margin either side
    wx = lambda k: n(px + 100 + k * 176 / 49)
    wavep = "M" + "L".join(f"{wx(k)} {n(204 + 20 * math.sin(k / 6) * math.cos(k / 17))}" for k in range(50))
    wavef = "M" + "L".join(f"{wx(k)} {n(374 + 19 * math.sin(k / 3.2) * (.4 + .6 * abs(math.sin(k / 15))))}" for k in range(50))
    body = f"""
{out}
{glass(px, 104, 306, 326, 18, "url(#liquidH)")}
{text(LABEL, "TRACK TYPE", 10, px + 30, 140, MUTED, spacing=1.5)}{text(DISPLAY, "PLUGIN", 18, px + 30, 164, "url(#chrome)", spacing=1)}
<rect x="{px + 22}" y="176" width="54" height="56" rx="8" fill="#01070a" stroke="{LINE}"/>
<rect x="{px + 90}" y="176" width="196" height="56" rx="8" fill="#020c10" stroke="{LINE}"/><path class="osc" d="{wavep}" fill="none" stroke="{AQUA}" stroke-width="2"/>
<path d="M{px + 22} 262H{px + 284}" stroke="{LINE}" stroke-dasharray="2 6"/>
{text(LABEL, "DEVICE, SEND OR MASTER SLOT", 10, px + 30, 296, MUTED, spacing=1.5)}{text(DISPLAY, "PLUGIN FX", 18, px + 30, 322, "url(#chrome)", spacing=1)}
<rect x="{px + 22}" y="346" width="54" height="56" rx="8" fill="#01070a" stroke="{LINE}"/>
<rect x="{px + 90}" y="346" width="196" height="56" rx="8" fill="#020c10" stroke="{LINE}"/><path class="osc" d="{wavef}" fill="none" stroke="{MINT}" stroke-width="2"/>
{pill(px + 174, 120, 52, 24, "CLAP", color=LIME, size=11)}{pill(px + 232, 120, 46, 24, "LV2", color=LIME, size=11)}
{text(BODY_R, "The six plug-ins bundled on the DriftOS stick.", 16, 44, 472, MUTED)}
"""
    return frame(960, 540, "05", "Plug-in tracks", "Stock has no plug-ins. DriftOS hosts CLAP and LV2 instruments and effects.",
                 body, css, desc="Anvil, Kerf, Machine, Reverie and Slink slide into a PLUGIN track. Cortex Filter slides into a PLUGIN FX slot.")


# ── chapter 6: grain and wave ──────────────────────────────────────────────────────────────────────────────────────
def grainwave() -> str:
    rnd = random.Random(16)
    chips, x = "", 44
    for label, new in [("OFF", 0), ("RESAMPLE", 0), ("MASTER TEMPO", 0), ("GRAIN", 1), ("WAVE", 1)]:
        w = LABEL.measure(label, 11, 1) + 28
        chips += pill(x, 98, w, 26, label, fill="#191b25" if not new else INK, stroke="#4a4f60" if not new else "url(#liquidH)",
                      color=STOCK if not new else LIME, size=11)
        x += w + 8
    chips += text(BODY_R, "stock has the first three", 15, x + 8, 116, MUTED)
    # grain cloud
    gx0, gx1, gmid = 60, 452, 262
    grains = ""
    for i in range(30):
        gx = rnd.uniform(gx0 + 10, gx1 - 30)
        w, h = rnd.uniform(8, 22), rnd.uniform(18, 54)
        gy = gmid + rnd.uniform(-58, 58) - h / 2
        grains += (f'<rect class="gr" style="animation-delay:{n(-rnd.uniform(0, 2.4))}s;animation-duration:{n(rnd.uniform(1.4, 2.6))}s" '
                   f'x="{n(gx)}" y="{n(gy)}" width="{n(w)}" height="{n(h)}" rx="{n(w / 2)}" fill="{PADS16[i % 16]}"/>')
    left = (f'{glass(44, 142, 424, 250, 16, LINE)}{text(LABEL, "GRAIN", 14, 64, 172, LIME, spacing=2)}'
            f'{text(BODY_R, "a cloud of short grains", 15, 140, 172, MUTED)}'
            f'<path d="{wave_points(70, 5, gx0, gx1, gmid, 58)}" fill="#ffffff" fill-opacity=".10"/>{grains}'
            f'<rect class="pos" x="{gx0}" y="190" width="2" height="150" fill="#ffffff"/>'
            f'{text(LABEL, "JITTER  SPEED  SIZE  DENSITY  SPRAY  SPREAD", 9.5, 256, 374, MUTED, "middle", 1)}')
    # wavetable stack
    frames = ""
    wx, wy, ww = 520, 330, 280
    N = 9
    for i in range(N):
        m = i / (N - 1)
        pts = []
        for k in range(49):
            t = k / 48
            s = math.sin(2 * math.pi * t)
            sq = math.tanh(6 * s)
            saw = 2 * (t - .5) * -1
            v = (1 - m) * s + m * (0.55 * sq + 0.45 * saw)
            pts.append(f"{n(wx + i * 11 + t * ww)} {n(wy - i * 16 - v * 26)}")
        col = PADS16[(i * 2) % 16]
        frames += f'<path class="wf" style="animation-delay:{n(-(N - i) * .4)}s" d="M{"L".join(pts)}" fill="none" stroke="{col}" stroke-width="2"/>'
    right = (f'{glass(492, 142, 424, 250, 16, LINE)}{text(LABEL, "WAVE", 14, 512, 172, LIME, spacing=2)}'
             f'{text(BODY_R, "the region as a wavetable", 15, 576, 172, MUTED)}{frames}'
             f'{text(LABEL, "POSITION  SCAN  FRAME SIZE  MORPH  DETUNE  TONE", 9.5, 704, 374, MUTED, "middle", 1)}')
    css = f"""
.gr{{opacity:.55;transform-box:fill-box;transform-origin:center;animation:gr 2s ease-in-out infinite}}
@keyframes gr{{0%,100%{{opacity:0;transform:scale(.3)}}50%{{opacity:.95;transform:scale(1)}}}}
.pos{{animation:pos 7s linear infinite alternate}}@keyframes pos{{to{{transform:translateX({gx1 - gx0}px)}}}}
.wf{{stroke-opacity:.5;animation:wf {N * .4}s linear infinite}}
@keyframes wf{{0%{{stroke-opacity:1;stroke-width:3.2}}12%{{stroke-opacity:1;stroke-width:3.2}}26%,100%{{stroke-opacity:.3;stroke-width:1.6}}}}
"""
    body = f"""{text(LABEL, "TIME STRETCH", 10, 44, 88, MUTED, spacing=2)}{chips}{left}{right}
{pill(44, 412, 250, 30, "PLAYBACK: HOLD SHIFT")}{text(BODY_R, "for each mode's six knobs", 16, 306, 433, MUTED)}"""
    return frame(960, 540, "06", "GRAIN and WAVE", "Two more TIME STRETCH modes: play a sample as a grain cloud or as a wavetable oscillator.",
                 body, css, desc="Left, coloured grains pop across a waveform. Right, a stack of single-cycle waves morphs from sine towards square while a highlight scans through the frames.")


# ── chapter 6: chop and slice colours ──────────────────────────────────────────────────────────────────────────────
def chop() -> str:
    x0, x1, mid = 44, 916, 172
    sw_ = (x1 - x0) / 16
    D = 6.4
    slices, pads = "", ""
    for i in range(16):
        col = PADS16[i]
        st = f' style="animation-delay:{n(i * .4)}s"'
        slices += (f'<rect class="sl"{st} x="{n(x0 + i * sw_)}" y="{mid - 64}" width="{n(sw_)}" height="128" fill="{col}"/>'
                   f'<path d="M{n(x0 + i * sw_)} {mid - 70}V{mid + 70}" stroke="{col}" stroke-width="1.5"/>')
        r, c = divmod(i, 8)
        px, py = 44 + c * 109.7, 276 + r * 74
        pads += (f'<rect x="{n(px)}" y="{py}" width="100" height="62" rx="10" fill="#06212a" stroke="{col}" stroke-width="1.2"/>'
                 f'<rect class="sl"{st} x="{n(px)}" y="{py}" width="100" height="62" rx="10" fill="{col}"/>'
                 f'<rect x="{n(px + 3)}" y="{py + 3}" width="94" height="26" rx="8" fill="url(#gloss)" opacity=".45"/>'
                 f'{text(LABEL, f"{i + 1:02d}", 11, px + 10, py + 52, "#ffffff", spacing=.5)}')
    css = f".sl{{opacity:.42;animation:sl {D}s linear infinite}}@keyframes sl{{0%,100%{{opacity:.42}}2%{{opacity:1}}10%{{opacity:.42}}}}"
    body = f"""
<rect x="{x0}" y="{mid - 70}" width="{x1 - x0}" height="140" rx="10" fill="#020c10" stroke="{LINE}"/>
{slices}<path d="{wave_points(170, 11, x0 + 2, x1 - 2, mid, 60)}" fill="#ffffff" fill-opacity=".85"/>
{text(LABEL, "ONE RECORDING, 16 SLICES", 11, x0, 92, MUTED, spacing=2)}
{text(LABEL, "EQUAL  /  BPM GRID  /  TRANSIENT  /  MANUAL", 11, x1, 92, LIME, "end", 1.5)}
{pads}
{pill(44, 432, 110, 30, "MAKE KIT", color=LIME)}{text(BODY_R, "maps the first 16 exported slices to tracks 1 to 16", 16, 166, 453, MUTED)}
"""
    return frame(960, 540, "06", "CHOP and slice colours", "CHOP cuts a recording into slices. In SLICE mode each pad shows its slice colour.", body, css,
                 desc="A waveform is cut into sixteen coloured slices. Sixteen pads below carry the same colours and flash in order as each slice plays.")


def slicedice() -> str:
    """RANDOMIZE SLICES on the SEQUENCE screen: the sequenced slices of the shown bar change, the triggers do not."""
    NS, BAR, LOOP = 8, 3.0, 12.0  # slices in the sample, seconds per bar, seconds per loop (four presses)
    trig = [0, 2, 3, 6, 8, 10, 11, 14]  # the bar's FULL triggers with a slice (0-based steps)
    rnd = random.Random(1607)
    # four states; every step's slice differs from the one before it, as the feature guarantees (also across the loop)
    a = [rnd.randrange(NS) for _ in trig]
    b = [(v + rnd.randint(1, NS - 1)) % NS for v in a]
    c = [(v + rnd.randint(1, NS - 1)) % NS for v in b]
    d = [rnd.choice([v for v in range(NS) if v not in (c[i], a[i])]) for i in range(len(trig))]
    states = [a, b, c, d]
    for i in range(len(trig)):
        assert all(states[k][i] != states[(k + 1) % 4][i] for k in range(4))
    col = [PADS16[i * 2] for i in range(NS)]
    x0, x1 = 44, 916
    sw_ = (x1 - x0) / NS
    sy, sh_ = 104, 80
    mid = sy + sh_ / 2
    strip = ""
    for i in range(NS):
        x = x0 + i * sw_
        strip += (f'<rect x="{n(x)}" y="{sy}" width="{n(sw_)}" height="{sh_}" fill="{col[i]}" opacity=".36"/>'
                  f'<path d="M{n(x)} {sy - 5}V{sy + sh_ + 5}" stroke="{col[i]}" stroke-width="1.5"/>')
    hits, labels = "", ""
    for i in range(NS):
        x = x0 + i * sw_
        labels += (f'<rect x="{n(x + 7)}" y="{sy + sh_ - 24}" width="30" height="17" rx="5" fill="#020c10" fill-opacity=".82"/>'
                   f'{text(LABEL, f"{i + 1:02d}", 11, x + 22, sy + sh_ - 11.5, col[i], "middle", .5)}')
    cw, gy, gh = 48, 224, 76
    pitch = (x1 - x0 - cw) / 15
    grid = ""
    for p_ in range(16):
        x = x0 + p_ * pitch
        beat = p_ % 4 == 0
        grid += (f'<rect x="{n(x)}" y="{gy}" width="{cw}" height="{gh}" rx="9" fill="#06212a" '
                 f'stroke="{"#3f7f8f" if beat else LINE}" stroke-width="1.2"/>')
    layers = ""
    for k, st in enumerate(states):
        cells = ""
        for i, p_ in enumerate(trig):
            x, v = x0 + p_ * pitch, st[i]
            cells += (f'<rect x="{n(x)}" y="{gy}" width="{cw}" height="{gh}" rx="9" fill="{col[v]}"/>'
                      f'<rect x="{n(x + 3)}" y="{gy + 3}" width="{cw - 6}" height="30" rx="7" fill="url(#gloss)" opacity=".5"/>'
                      f'{text(LABEL, f"{v + 1:02d}", 17, x + cw / 2, gy + gh - 14, "#041419", "middle", .5)}')
            delay = k * BAR + p_ * BAR / 16
            hits += (f'<rect class="hit" style="animation-delay:{n(delay)}s" x="{n(x0 + v * sw_)}" y="{sy}" '
                     f'width="{n(sw_)}" height="{sh_}" fill="{col[v]}"/>')
        layers += f'<g class="st s{k}">{cells}</g>'
    pops = "".join(f'<rect class="pop" x="{n(x0 + p_ * pitch)}" y="{gy}" width="{cw}" height="{gh}" rx="9" fill="#ffffff"/>'
                   for p_ in trig)
    bx, by, bw, bh = 736, 352, 180, 88
    facts = [("SAME RHYTHM", LIME, "The triggers and every other lock stay where they are."),
             ("NEW SLICES", IRIS, "Each sequenced slice becomes a different slice."),
             ("ONE UNDO", AQUA, "One press is one undo step.")]
    rows = "".join(text(LABEL, lab, 11, 44, 377 + j * 30, colr, spacing=1.5) + text(BODY_R, body_, 16, 176, 378 + j * 30, TEXT)
                   for j, (lab, colr, body_) in enumerate(facts))
    q = 100 / 4
    css = (
        f".st{{animation-duration:{n(LOOP)}s;animation-timing-function:steps(1,end);animation-iteration-count:infinite}}"
        ".s1,.s2,.s3{opacity:0}"
        + "".join(f".s{k}{{animation-name:s{k}}}" for k in range(4))
        + kf("s0", [(0, 1), (q, 0), (100, 0)])
        + kf("s1", [(0, 0), (q, 1), (2 * q, 0), (100, 0)])
        + kf("s2", [(0, 0), (2 * q, 1), (3 * q, 0), (100, 0)])
        + kf("s3", [(0, 0), (3 * q, 1), (100, 1)])
        + f".hit{{opacity:0;animation:hit {n(LOOP)}s linear infinite}}"
        + kf("hit", [(0, .95), (1.2, .95), (3.4, 0), (100, 0)])
        + f".pop{{opacity:0;animation:pop {n(BAR)}s ease-out infinite}}"
        + kf("pop", [(0, .9), (13, 0), (100, 0)])
        + f".ph{{animation:ph {n(BAR)}s steps(16,end) infinite}}"
        + f"@keyframes ph{{from{{transform:translateX(0)}}to{{transform:translateX({n(16 * pitch)}px)}}}}"
        + f".press{{opacity:0;animation:press {n(BAR)}s linear infinite}}"
        + kf("press", [(0, .75), (7, 0), (88, 0), (93, 1), (100, .75)])
        + f".ring{{opacity:0;transform-box:fill-box;transform-origin:center;animation:ring {n(BAR)}s linear infinite}}"
        "@keyframes ring{0%{opacity:.5;transform:scale(1.25)}8%{opacity:0;transform:scale(1.7)}"
        "86%{opacity:0;transform:scale(.4)}92%{opacity:.95;transform:scale(.7)}100%{opacity:.5;transform:scale(1.25)}}"
        + f".toast{{opacity:0;animation:toast {n(BAR)}s linear infinite}}"
        + kf("toast", [(0, 0), (4, 1), (38, 1), (48, 0), (100, 0)])
    )
    toast_w = BODY.measure("Randomized 8 slices", 15) + 34
    body = f"""
{text(LABEL, "ONE SAMPLE, 8 SLICES", 11, x0, 92, MUTED, spacing=2)}
{text(LABEL, "EACH STEP LIGHTS THE SLICE IT PLAYS", 11, x1, 92, LIME, "end", 1.5)}
<rect x="{x0}" y="{sy - 6}" width="{x1 - x0}" height="{sh_ + 12}" rx="10" fill="#020c10" stroke="{LINE}"/>
{strip}{hits}<path d="{wave_points(150, 23, x0 + 2, x1 - 2, mid, 34)}" fill="#ffffff" fill-opacity=".85"/>{labels}
{text(LABEL, "SEQUENCE: THE SHOWN BAR", 11, x0, 212, MUTED, spacing=2)}
{text(LABEL, "THE NUMBER ON A STEP IS ITS SLICE", 11, x1, 212, MUTED, "end", 1.5)}
{grid}{layers}{pops}
<rect class="ph" x="{x0 - 3}" y="{gy - 3}" width="{cw + 6}" height="{gh + 6}" rx="11" fill="none" stroke="#ffffff" stroke-width="2"/>
{rows}
<g class="toast"><rect x="{n(bx + bw - toast_w)}" y="312" width="{n(toast_w)}" height="28" rx="14" fill="#020c10" stroke="{AQUA}" stroke-width="1"/>
{text(BODY, "Randomized 8 slices", 15, bx + bw - toast_w / 2, 331.5, AQUA, "middle")}</g>
{glass(bx, by, bw, bh, 12, stroke="#3f7f8f")}
<rect class="press" x="{bx}" y="{by}" width="{bw}" height="{bh}" rx="12" fill="url(#liquidH)"/>
{text(BODY, "RANDOMIZE", 21, bx + bw / 2, by + 41, "#ffffff", "middle", 1.2)}
{text(LABEL, "SLICES", 12, bx + bw / 2, by + 65, "#d2eef4", "middle", 2)}
<circle class="ring" cx="{bx + bw - 34}" cy="{by + bh - 24}" r="20" fill="none" stroke="#ffffff" stroke-width="2.5"/>
"""
    return frame(960, 540, "06", "RANDOMIZE SLICES",
                 "One press gives every sequenced slice in the bar a different slice. The triggers do not move.", body, css,
                 desc="A bar of sixteen steps with eight triggers, each showing a slice number. A RANDOMIZE SLICES button is "
                      "pressed once per bar. Every press changes the slice numbers and colours on the eight triggers while "
                      "the triggers stay on the same steps. Above, the sliced sample lights the slice each step plays.")


JOBS = {"device-rack.svg": rack, "fx-wall.svg": fxwall, "plugins.svg": plugins, "grain-wave.svg": grainwave, "chop.svg": chop,
        "slice-randomize.svg": slicedice}
