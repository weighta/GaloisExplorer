# Multi-Galois Field Explorer — Application Design

Companion to `SPEC.md` (the mathematics). This file describes the experience, the views, the controls, the visual
style and the performance budgets. Module interfaces: `src/platform/platform.h`, `src/render/camera.h`,
`src/render/render.h`, `src/ui/ui.h`, `src/audio/synth.h`, `src/universe/universe.h`.

## 1. The experience

1. **Title screen.** Black space, slow starfield drift, a faint galaxy far away, the procedural soundtrack
   fading in. Centre: the title "MULTI-GALOIS FIELD EXPLORER" (Consolas, wide letter-spacing), a large input field
   "Enter a string or numbers…" and one row of options: **Encoding** (auto first: numbers when the text is only digits
   and separators, else UTF-8 bytes; then ASCII, UTF-8, UTF-16, numbers, hex, the letter codes, runes), **Matrix size**
   (the row length by default, or a fixed 2×2 … 16×16) and **Rule**; the element mapping lives in Settings > Advanced
   (direct, the literal numbers, is the default). One preview line under the field says what the text becomes, e.g.
   `2 numbers (auto: numbers): 1, 0 → 2×2 circulant start · largest 1: every galaxy holds it` ("fields with q > 300
   hold it" when some fields are too small). When no field of the chosen range can hold the row it warns in amber and
   offers **Raise the field range to q ≤ 131,072**; Explode stays allowed and leads to the empty state (1.11). A text of
   only white space gives no symbols: Explode stays disabled and the line says why. A row of more than 16 symbols ends
   the line with "only the first 16 are used (7 ignored)", in amber. Below, side by side: the **seed preview** (the
   circulant P_0 of the row, at most 6 lines, 5 when the window is less than 900 px tall: rows 0..3, a dim ⋮, the last
   row; letters with a legend when the numbers do not fit) and the live **numerology card** (simple / Pythagorean /
   Chaldean / Gematria Primus sums, digital roots, master numbers, keywords; labelled "interpretive"). Button
   **Explode** (or Enter).
2. **Explosion.** The camera pulls back while ~6,600 galaxies (every GF(q), q ≤ 65,536) appear from the
   centre outwards in a short animation (≈1.5 s), each fading in at its place, in the active galaxy layout (step 3;
   after a layout switch during the animation the galaxies already shown stay visible at their new places and the
   wave reaches the others there). A toast summarises, for the reference input E8 B5 FC C2 read as hex:
   "6,566 of 6,635 galaxies hold your row · your row as 4 bytes · hex bytes · 4×4 matrices" (every field is created;
   the 69 with q ≤ 252, the row's largest value, are hidden, 1.11).
3. **Universe view.** Galaxies are drawn as procedural spirals (arms = min(k, 6), colour by characteristic,
   size by log q), in one of two layouts (SPEC 10), switched with **L** or in Settings:
   - **Clusters** (default): the galaxies of one characteristic form a cluster; GF(2^k) sits at the centre and the
     clusters of larger primes lie further out (the distance grows with the prime index of p), so the extension
     fields of the small primes form a core that the ~6,500 prime fields surround like a deep field; subfield
     inclusions GF(p^d) ⊂ GF(p^k) are faint filaments inside the clusters. The overview frames that core from slightly
     above (about 15,000 units out for the default universe); from afar the universe is a ball. The close-up view of
     the clusters around GF(2^k) is at about half that distance: hold W from the overview for about 4 s (the flight
     speed follows the distance of the nearest galaxy). The mouse wheel does not zoom there: without a selection it
     changes the flight speed; it zooms toward the cursor once a galaxy is selected (and inside a galaxy or solar
     system).
   - **Colour wheel**: galaxies of the same characteristic lie on one ray from the centre, at distance log q: the
     prime fields form the rim, a colour wheel (a torus from afar), and the extension fields of the small primes are
     its spokes; the filaments run along the rays. The overview shows the whole wheel from 55° above.

   A switch moves nothing but the galaxies (no chain is recomputed, no job stops) and never freezes the app: the
   galaxies are placed on a worker thread, in about 2.5 ms for the default universe (installed in the next frame); a
   much larger one (Settings allows every q up to 16,777,216: 1,078,555 galaxies) took 0.9 s for clusters and 2.3-3.1 s
   for the colour wheel in hidden runs, during which the app keeps running in the old layout, a toast says so after
   0.15 s, the progress bar shows how far it is and its *Cancel* stops it. One switch at a time: until it is done, L (or
   the Settings choice) only shows "Galaxy layout: still placing the colour wheel (40 %) · Cancel in the progress bar
   stops it". Switching back is immediate while no field has been added (the other layout's positions are kept). When
   the new positions are installed: at the universe level the camera flies to the new overview; inside a galaxy, solar system or at a
   planet that galaxy, its stars and its planets keep their place on screen (the camera moves with the galaxy) while
   the other galaxies move. A toast confirms it ("Galaxy layout: clusters" / "Galaxy layout: colour wheel"); a new
   explosion keeps the chosen layout. Hovering shows a label card (name, p, k, q, number of IRRs exact or 10^x,
   state). Clicking selects; double-click or **F** flies in and opens it.
4. **Opening a galaxy.** If the estimate (SPEC 8.4) is above `heavy_seconds` a modal shows the estimate text
   (IRR count, solar systems to compute, sampling, planet cap, memory, measured throughput, estimated time,
   device) with buttons *Compute*, *Use CPU*, *Use GPU*, *Sample fewer*, *Cancel*. Otherwise it starts at once.
   While computing, stars light up one by one as their summaries arrive (progress bar bottom centre). After a row
   change (1.10) the same dialog asks "Recompute GF(2^8) for this row?" and recomputes in place, without a flight.
5. **Galaxy view.** The galaxy fills the view; each solar system is a star placed in the spiral disk.
   Star colour = chain outcome (ring blue-white, blocked orange-red, capped violet, not computed grey), star size
   = log planet count. Left panel: sortable list of solar systems (label, polynomial, outcome, length), filter
   (rings / blocked), and galaxy insights. Clicking a star selects it; double-click flies in and opens it.
6. **Solar system view.** The star in the centre with the planets on their orbit: a **closed coil** for a ring
   (loop; one circle below 400 planets), an **open spiral** from the start (or root) out to the **dead planet** for a
   blocked chain (logarithmic up to 20,000 planets: each turn wider than the one inside it, so the open end reads at a
   glance). Orbit curve drawn faintly. Planets are tiny points from afar and become detailed worlds as you fly close.
   Right panel = inspector (tabs: *Overview* with insights, *Streams*, *Words*, *Planet*, *Math*, *Export*).
7. **Planet inspector.** Identity (galaxy, IRR, index, position in the chain, flags), the full n×n matrix
   (decimal by default; the Numbers combo switches the global number format to hex or polynomials, 3), the
   intermediate inverse, determinant, all 2×2 minors as a grid,
   letters of each stream for this planet, J/K/R/u (4×4, characteristic 2), subfield degree, predecessor and
   successor buttons (PgUp / PgDn), "fly to start", "fly to dead planet / root".
8. **Words.** Per stream: the letter text in a monospace scroller with hits highlighted, a hit list
   (word, language, length, planets, expected count) and the statistics block (observed vs expected,
   Poisson p, shuffle z, IoC, χ² EN/DE, best Caesar shift) with a plain-language verdict
   ("consistent with chance" / "more hits than chance"). Clicking a hit flies to its planets and draws a
   glowing path through them (gold); the letters are traced back to the exact matrix entries / minors.
9. **Suggestions.** Insights (insight.h) appear as toasts when a solar system finishes and in the Overview tab;
   each with a "Fly there" action when it names a planet.
10. **The seed panel and live row editing.** After the explosion the row stays editable at every level. The **seed
    panel** at the top left of the free view (right of the galaxy list, under the top bar) holds the row editor (a
    ▼ / ► chevron that folds the body, the `row›` field, the encoding and matrix-size combos) and the seed disclosure:
    the caption (`seed P_0 · your row`; `seed P_0 in GF(97^2) · x^2+5x+69` inside a galaxy or solar system), the row
    line with what was capped, skipped or padded, the n×n circulant between brackets with "◀ row" at row 0 (numbers,
    or letters - one per distinct value, with a legend - when the numbers do not fit the width; the [123] / [abc]
    chip switches) and short facts: the structure (identity or a scalar matrix: a fixed point in every field under the
    rule inverse; under the strict rule their inverse has 0 entries, so every chain is blocked after 0 rounds; a zero
    or periodic row: singular), how many galaxies hold the row and why the others are hidden, capped or skipped
    symbols, and in a galaxy its outcome. Under a research mapping the galaxy-level row line keeps your row and a dim
    line shows what the mapping builds of it there ("→ spread in GF(97^2): 1, 97"), which the grid shows. In a solar
    system or at a planet the facts fold to one line "► notes (3): ring · 1 hidden · planet" (a click unfolds them;
    remembered per level), and the camera frames the solar system in the part of the free view below the panel.
    **Height rule:** at most the free height minus 140 px at the universe and galaxy levels and at most 35 % of it in
    a solar system or at a planet (1280×720: 218 px). Beyond that, in this order: facts cut to two lines with
    "► k more notes" below them, compact grid rows, facts folded to the notes line, an elided grid (rows 0..r-3, a dim
    ⋮, the last row; a click on ⋮ shows every row) and finally a scrolling body.
    **Editing:** R or F2 (or a click) focuses the field; while it has the focus no key flies the camera or triggers a
    shortcut. A draft shows at once in amber ("seed P_0 · draft (not applied)"); Enter or *Apply* applies it, Esc or
    *Revert* goes back to the applied row. A harmless draft applies by itself 0.7 s after the last keystroke (also when
    the field loses the focus or a combo changes). A draft that would leave the open galaxy (it cannot hold the row),
    that no galaxy could hold, or whose recompute would take longer than "Ask before computing longer than" (3 s)
    waits for Enter and says why; an invalid one (no symbols, a number too large, no ASCII character) says what is
    wrong in red above the body, which keeps showing the applied row ("seed P_0 · your row (the draft cannot be
    applied)").
    **Applying keeps the place and never replays the explosion:** at the universe level the camera stays (it re-frames
    only when the visible galaxies change the overview's distance by more than 20 %); in a galaxy its listed solar
    systems are recomputed in place (a heavy recompute asks with the estimate dialog after Enter; after an automatic
    apply nothing heavy starts and the Compute buttons wait); in a solar system its chain is recomputed and the galaxy
    re-summarised quietly; at a planet the same round is kept ("The new chain is a ring of 8 planets: round 900 is
    planet 4 (900 mod 8)."); when the open galaxy cannot hold the new row the view returns to the universe with a toast
    that says why. The jobs of the old row are cancelled and detached without waiting: they stop at their next cancel
    check and install nothing. The toast "Row applied: 2 numbers → 2×2 · 6,634 of 6,635 galaxies hold it." replaces
    the previous one, and the context toasts of the old row (its insights, the explosion summary) fade.
11. **Hidden galaxies, the overview and the empty state.** Every GF(q) with q up to the field range is created, but a
    galaxy holds the row only when q is larger than every number in it (spread mapping: when p is); the others are
    hidden everywhere: not drawn (they fade out in 0.25 s and back in when a row fits them again), not listed (the
    galaxy list reads "Galaxies · 6,556 of 6,635 fields" and "79 hidden: no field with q ≤ 300 can hold 300."), not
    pickable or openable (a toast says why), counted but not shown by the search ("1 match is in a hidden galaxy"),
    and a field added that cannot hold the row is added hidden with a toast. Positions never depend on the row. The
    overview frames the visible galaxies: the core view, or the whole universe when only large fields remain (row
    60000: 487 of 6,635 hold it). When no galaxy can hold the row, the seed panel shows the empty state with the ways
    out as buttons (the galaxy list says that the seed panel offers them): **Extend the universe to q ≤ 131,072**
    (rebuilds with that field range, added fields kept), **Add GF(70001)** (the next prime) and **Add GF(2^17)**. An
    Extend beyond q ≤ 1,048,576 says what it costs first ("Extending builds 1,078,555 galaxies (now 6,635): about 1 s,
    and every frame draws them all, so the view gets slower.") and comes after the two Add buttons, labelled "(slow)". When the filter of the galaxy list matches
    only hidden galaxies, the list says so ("GF(2^8) matches but is hidden: it holds the numbers 0 to 255; ...").

## 2. Controls

| Input | Action |
|---|---|
| W A S D / arrows | fly (speed × the distance of the nearest object: hold W from the overview to reach the close-up cluster view, 1.3) |
| Q / E | down / up |
| Shift | ×5 speed |
| Right mouse drag | look around (orbit around the selection when one is selected) |
| Mouse wheel | flight speed (×1.2 per notch); zoom toward the cursor in orbit mode (something selected, or inside a galaxy or solar system) |
| Left click | select · double-click: fly in / open |
| F | fly to the selection |
| Backspace / Esc | up one level (planet → solar system → galaxy → universe), Esc also closes dialogs |
| Home | back to the universe overview |
| PgUp / PgDn | previous / next planet in the chain |
| Ctrl+F | search (galaxies, IRRs, planets, words, determinants) |
| R or F2 | edit your row in the seed panel (top left); in the field: Enter or *Apply* applies, Esc or *Revert* reverts; a harmless edit applies by itself 0.7 s after the last keystroke; typing never flies the camera (1.10) |
| L | galaxy layout: clusters / colour wheel (see 1.3; also with the Help overlay open; not while a text field has the focus or the search or another dialog - Settings, Add field, the estimate - is open; Settings > Galaxy layout does the same) |
| M | mute music · F11 fullscreen · H help overlay · F12 screenshot (PNG next to the exe) |

## 3. Visual style

- Background pure black (#000), stars as tiny points with subtle colour temperature variation and parallax.
- Additive glow for stars and galaxy cores; no lens flares. Filmic tone mapping, exposure 1.
- Galaxy palette by characteristic p (hue = golden-ratio walk over log p), desaturated cores.
- UI (console theme): black panels with a 1 px white frame and white text (grey for secondary text, dark grey for
  disabled controls), Consolas in every size, no rounded corners, shadows or gradients. The current tab, a pressed
  button, the current combo item and a dialog's title bar are inverse video (white with black text); a toggle that is
  on has white text, one that is off grey. Bullets, swatches and status chips are squares or outlines; amber marks
  warnings and drafts, gold discoveries. The 3D colours (galaxies, stars, planets, orbits, filaments) are unchanged.
- Numbers: math values (matrix entries, determinants, IRR codes, row values) are decimal by default; one global
  setting (Settings > Display > Numbers, the Planet tab's Numbers combo, `--numfmt`) switches them to hex or
  polynomials. Counts carry thousands separators (6,635 galaxies), math values never do (row 70000). Insight texts are
  always decimal.
- Every colour has a meaning listed in SPEC 10 and in the Help overlay legend.

## 4. Scripted / offscreen mode (verification)

`mgfe.exe --hidden --script "<commands>"` runs without showing the window and executes `;`-separated commands
(or one per line with `--script @file`, UTF-8 with or without a byte order mark; `#` starts a comment line), one per
frame unless they wait. Double quotes keep a `;` inside an argument (`text "a;b"`) but end at the end of their line:
an unclosed quote is reported on standard error and its command (up to the next `;` after the quote, or the end of
the line) is skipped and counted as an error; the commands after it still run. A hidden run whose script ends
without `quit` exits with code 3.

| Command | Meaning |
|---|---|
| `text <string>` | set the input text (in explore mode the row field's draft, shown at once; no debounce) |
| `enc <auto\|ascii\|utf8\|utf16\|numbers\|hex\|a1z26\|a0z25\|pythagorean\|chaldean\|runes>` | encoding (aliases bytes, utf-8, utf-16, num) |
| `n <len\|2..16>` · `map <direct\|spread\|pack\|auto>` · `rule <inv\|strict\|frob\|invfrob>` · `letters <mod26\|a1\|runes>` | options (defaults len, direct, inv, mod26) |
| `explode` | create the universe (in the active galaxy layout); a text that cannot be applied (no symbols, only white space, a parse error) is refused |
| `row [<text>]` | set the text when given, then apply it live exactly like Enter (1.10): no explosion, the place is kept; logs what it did (`recomputing GF(97^2) x^2+5x+69`, `up: GF(97^2) cannot hold the row`, `GF(2^8) is heavy (about 0.01 s): the estimate dialog is open`) |
| `rowinfo` | the applied row (encoding, symbols, n, largest), the fit, P_0, its structure, the note, the place and the draft (`none`, `"..." pending`, `"..." waiting: <reason>`, `"..." invalid: <why>`) |
| `vis <galaxy>` | whether the galaxy holds the applied row (`hidden (it holds the numbers 0 to 255; the row's largest is 300)`) |
| `numfmt <dec\|hex\|poly>` | the number format of every math value |
| `type <text>` | (test tooling) type one code point per frame into the focused field (an ASCII letter or digit also presses its key); waits until typed |
| `extend` | (test tooling) what the empty state's Extend button does |
| `show\|hide seed` · `show\|hide notes` | the seed panel's body / its notes at the current level |
| `field <p> <k>` | add GF(p^k) (a field that cannot hold the row is added hidden, logged) |
| `layout <clusters\|wheel>` | switch the galaxy layout as the key L does; the script goes on once the switch is installed (`key L` does not wait); `layout` alone prints the active one |
| `layoutcheck` | self-check of the active layout: minimum over all galaxy pairs of distance − sum of radii, pairs closer than the documented clearance, non-finite positions, bounding radius, and the round trip to the other layout and back (bit-identical; both switches timed); prints PASS or FAIL |
| `layoutdump <path>` | (test tooling) every galaxy's index, p, k, position (%.17g) and radius |
| `galaxy <name or index>` | open and fly to a galaxy (e.g. `galaxy GF(2^8)`); a hidden galaxy is a script error; repeating it while the estimate dialog is open confirms (in place after a row change) |
| `solar <label or index>` | open and fly to a solar system (e.g. `solar 0x11B`, `solar 283`) |
| `planet <index>` · `select planet\|solar\|galaxy <id>` | select and fly to a planet · select without flying |
| `word <row\|det\|micro> <index>` · `root` | select a word hit (Words tab, gold path) · walk the open chain back to its root |
| `tab <overview\|streams\|words\|planet\|math\|export>` · `stream <row\|det\|micro>` · `helptab <controls\|colours\|concepts>` | inspector tab · stream sub-tab · help tab |
| `show\|hide <help\|search\|settings\|addfield\|left\|inspector\|labels\|orbits\|filaments>` · `search <query>` | panels, dialogs and view toggles · the search popup with a query |
| `set <heavy\|sample\|limit\|cap\|polycap\|seed\|shuffles\|minword\|maxq\|device> <value>` | a setting (device, heavy, sample and limit apply to the next open, the others to the next `explode`) |
| `estimate <galaxy>` | print the galaxy's time estimate (the dialog's numbers and text) without opening it, with the source of its throughput (small-job model, cost model, measured now or earlier, scaled from more chains) and, on the GPU, the chain count, the fixed cost of a call and whether the rate is only a bound |
| `audio [status\|lose [s]\|nodevice <s>\|reset\|mute\|unmute\|volume <v>]` | the music device: its state, a simulated loss or "no device" through the code path of a real one (hidden runs play music only with `--audio`; `MGFE_AUDIO_SIM=nodevice:S`, `lose:T[:S]` or `unclean` simulates it from the start) |
| `wait` | wait until no job is running and no layout switch is being placed (max 120 s) |
| `frames <n>` · `sleep <seconds>` | render n frames · let real time pass while frames keep running |
| `framestat` · `framelog <n>` | (test tooling) real frame durations since the last `framestat` (count, longest, mean, over 50 ms), or of each of the next n frames (a `wait` or `sleep` naps 3 ms per frame, which Windows rounds to a 15.6 ms timer tick: measure without them) |
| `cam <x> <y> <z> <yaw> <pitch>` | place the camera (degrees; yaw 0 looks along −Z) |
| `key <name>` | press a key in the next frame (`L`, `Escape`, `Ctrl+F`, ...; one frame per command) |
| `click\|dblclick <x> <y>` · `clickon\|dblclickon\|hoveron <galaxy\|solar\|planet> <id>` · `hover <x> <y>\|off` | pointer input at a pixel or where an object is on screen |
| `dump [all]` | the numbers of the focused galaxy / solar system in the current number format (fixed points, identical chains, visible or hidden) |
| `shot <path.png>` · `size <w> <h>` · `log <text>` | save a screenshot (scene + UI) · render size · print a line |
| `quit` | exit (code 0) |

The header comment of `src/app/app_script.c` describes every command. Without an audio device the music waits: the
audio thread retries every 2 s and the music fades in when one is connected (the Music button reads "No audio device").

Example: `mgfe.exe --hidden --script "text E8 B5 FC C2;enc hex;explode;frames 90;shot u.png;galaxy GF(2^8);wait;frames 60;shot g.png;solar 0x11B;wait;frames 90;shot s.png;planet 46;frames 60;shot p.png;quit"`

Command line without a script: `mgfe.exe [--text "..."] [--enc auto|ascii|utf8|utf16|numbers|hex|...] [--n len|2..16]
[--map direct|spread|pack|auto] [--rule inv|strict|frob|invfrob] [--letters mod26|a1|runes] [--numfmt dec|hex|poly]
[--layout clusters|wheel] [--fullscreen] [--width W --height H]` (defaults: `--enc auto`, `--n len`, `--map direct`,
`--rule inv`, `--letters mod26`, `--numfmt dec`, `--layout clusters`; `mgfe.exe --help` prints the same list).

## 5. Performance budgets (RTX 3090 class GPU, 1920×1080)

- 60 fps in every view with 6,600 galaxies and a 200,000-planet solar system.
- Galaxies: one instanced draw of billboards (procedural spiral in the fragment shader) for all galaxies;
  only the focused galaxy gets per-star geometry.
- Planets: instanced sphere impostors (ray-sphere in the fragment shader), one draw per solar system;
  per-planet data in one buffer (position, radius, colour, params) uploaded once per `vis_version`, at most
  131,072 planets per frame (the drawn prefix grows; the label grid follows in steps), so no frame waits for a
  whole 2M- or 20M-planet upload. Planets are written into a persistently mapped staging ring allocated at start-up
  and copied on the GPU, so the driver never grows its own staging memory in the middle of a frame.
- No frame waits for the GPU or the driver: hover picks are read back asynchronously (a fence, one frame later), the
  UI reads no GL state back, at most one frame of GL work is in flight, F12 screenshots are encoded on a worker, and
  a new explosion cancels the running jobs without waiting for them. Compute workers run below normal priority.
- A galaxy-layout switch places the galaxies on a worker; the main thread only copies a snapshot (16 bytes per galaxy)
  and installs the result in one pass: 0.1-0.3 ms for the default universe, and for 1,078,555 galaxies (max_q 2^24)
  about 2 ms for the request and 10 ms for the install, in two frames. At the universe level the install frame also
  re-frames the overview: when the row hides some galaxies that is one more pass over all of them for the visible
  extents, 15-16 ms at 2^24 (0.1-1.7 ms when every galaxy is visible). Measured in hidden runs on a GPU that another
  program kept busy, where a frame at 2^24 took 45-60 ms anyway (25-45 ms in earlier runs on a quieter machine).
  Creating a universe (explode) still runs on the main thread: 3-4 ms by default, 1.1-1.2 s (clusters) / 2.4 s (wheel)
  at max_q 2^24.
  LOD by projected size: < 1.5 px → point; < 40 px → lit sphere with base colour, atmosphere rim, ring;
  ≥ 40 px → procedural surface from the MICRO parameters (bands, craters, cloud noise) evaluated in the shader.
- Live row edits (measured with `framestat` and the `row applied in` trace in hidden 1920×1080 runs on an RTX 3090
  that another process kept at about 93 % load; two runs): applying a row takes 0.2-0.3 ms at the universe level of the
  default universe (6,635 galaxies), 0.4-0.5 ms in a galaxy and 1.0-1.3 ms in a solar system (plus the jobs it starts
  on the workers), and 1.4-4.6 ms with max_q 2^20 (82,267 galaxies). Frames while typing in the row field take
  0.5-4.5 ms (default universe; 0.5 ms mean in the quieter run, 2.6 ms in the other, the same as without typing) and
  3-5 ms at 2^20, where a frame takes 3.2-3.5 ms without typing. The draft preview is cached per text and settings and
  never measures; a recompute's throughput benchmark, when no rate is cached, runs as a task (also for an automatic
  apply); the jobs of the old row are detached without waiting. Hidden galaxies fade in 0.25 s; only the changed range
  of the galaxy buffer is uploaded.
- Labels: at most 64 per frame, de-cluttered by importance and screen distance.
- No per-frame allocation in the render loop.
