# Multi-Galois Field Explorer

The Multi-Galois Field Explorer (MGFE) turns a string into an explorable 3D universe of finite-field
mathematics. Every finite field GF(p^k) is a **galaxy**, every irreducible polynomial that represents it is a
**solar system**, and the **planets** are the matrices of an inverse chain started from your string. Three
streams of numbers taken along each chain are read as letters and searched for English and German words, with
the statistics needed to tell an accidental word from a real excess.

It is a research instrument for decoding and numerology experiments. The mathematics comes first: every colour,
size and position on screen is computed from documented numbers, and every number in the app can be reproduced
with the command-line tool. It is written in C11 for Windows with OpenGL 4.5+, uses no third-party code, and can
use an NVIDIA GPU through an optional CUDA backend.

![The solar system 283 (0x11B) of GF(2^8) for the input E8 B5 FC C2: a ring of 1,380 planets](docs/screenshots/04_ring.png)

*The input `E8 B5 FC C2` (hex) in the solar system 283 = 0x11B (x^8 + x^4 + x^3 + x + 1, the AES polynomial) of
GF(2^8): the chain returns to its start after 1,380 rounds, so the planets lie on a closed coil. The inspector on the
right shows why: planet 46 is a symmetric copy of the start, `P_46 = 93 * rot^2(P_0)`, and 1,380 = 46 x 30. The seed
panel at the top shows your row and its 4 x 4 circulant P_0.*

## Contents

- [What the explorer shows](#what-the-explorer-shows)
- [Quick start](#quick-start)
- [Your row: the row bar and the seed panel](#your-row-the-row-bar-and-the-seed-panel) (encodings, the fit rule,
  the matrix-size cap, live editing, numbers, fixed points)
- [The universe: two galaxy layouts](#the-universe-two-galaxy-layouts) (clusters, colour wheel, the close-up view)
- [Running the app](#running-the-app) (command line, script mode)
- [Controls](#controls)
- [A tour of the views and panels](#a-tour-of-the-views-and-panels)
- [How to read rings, blocks, roots and J/K](#how-to-read-rings-blocks-roots-and-jk) (and the colours and shapes)
- [Word statistics: why accidental words are expected](#word-statistics-why-accidental-words-are-expected)
- [GPU and big fields](#gpu-and-big-fields)
- [The command-line tool](#the-command-line-tool)
- [Tests](#tests)
- [Project layout](#project-layout)
- [Status labels and the specification](#status-labels-and-the-specification)
- [Credits and provenance](#credits-and-provenance)
- [Known limitations](#known-limitations)

## What the explorer shows

**Galaxies are finite fields.** A galaxy is GF(q), q = p^k (p prime, k >= 1). Pressing *Explode* creates one
galaxy for every prime power q <= 65,536 (6,635 fields); you can add others, such as GF(3301^40), and raise the
range up to q <= 16,777,216 in Settings. Fields of the same size are isomorphic, so each galaxy is one abstract field.
Supported range: 2 <= p < 2^32, 1 <= k <= 128.

**Solar systems are irreducible polynomials (IRRs).** A solar system is one representation of its galaxy's
field: a monic irreducible polynomial f of degree k over GF(p), the field being GF(p)[x]/(f). All IRRs of a degree
give isomorphic fields, but the same input numbers mean different field elements under different IRRs, so their
chains differ. That is the whole reason the solar systems of one galaxy look different. GF(2^8) has 30 of them;
a prime field (k = 1) has exactly one, labelled `x`. Every IRR has an integer code, written in decimal by default:
`283` = 0x11B = x^8 + x^4 + x^3 + x + 1 (the AES polynomial), `34` = x^3 + 2x + 1 over GF(3). In the view and in
the lists a solar system is named by its polynomial (`x^8+x^4+x^3+x+1`, with `code 283` under it), or by `c` and
its code when the polynomial is longer than 22 characters (`c505` = x^8 + x^7 + x^6 + x^5 + x^4 + x^3 + 1); with
the hex number format, codes of p = 2 read `0x11B`; a code that does not fit in 64 bits gets a hash label such as
`f#9E103F39`.

**Planets are the matrices of the inverse chain.** Your string becomes a row of numbers (the
[row bar](#your-row-the-row-bar-and-the-seed-panel) below): digits and separators are read as numbers (`1,0`), any
other text as its UTF-8 bytes; ASCII, UTF-16, hex bytes and letter codes can be chosen. The numbers are the matrix
entries in every galaxy that can hold them: a galaxy GF(q) holds the row only when q is larger than its largest
number, and the others are hidden (SPEC 2.5). The row length gives the matrix size n (2 to 16; only the first 16
symbols are used), and the row becomes an n x n circulant matrix P_0 (each row is the previous one shifted one place
to the right). One round is

```
P_r = E(I(P_(r-1)))      I = matrix inverse,   E = entrywise inverse x -> 1/x, with 0 staying 0
```

and every P_r is a planet. The chain ends in one of three ways:

| Outcome | Meaning | Drawn as |
|---|---|---|
| **ring** (loop) | P_L = P_0: the chain returns to its start after L rounds and repeats forever; a ring of 1 planet is a **fixed point** | a closed orbit (a torus coil from 400 planets on); blue-white star |
| **blocked** | P_r is singular, so it has no inverse; it is kept as the black, cracked *dead planet* | an open spiral from the start out to the dead planet; orange-red star |
| **capped** | neither happened within the planet limit (200,000 per chain; 5,000 for very large fields) | violet star, "unterminated within limit" |

The round is injective, so the first repeated planet is always P_0: a chain never falls into a cycle that
excludes its start (SPEC 3.2, proven). Other rules can be chosen (inverse-strict, Frobenius x -> x^p,
inverse-Frobenius x -> x^-p).

**Three extrapolations turn a chain into numbers.** Along each chain (one full lap for a ring; up to and including
the dead planet for a blocked chain) three streams are collected:

| Stream | Name | Values per planet | 4 x 4 |
|---|---|---|---|
| `ROW` | Matrix Inverse Extrapolation | the top row (for a circulant the top row determines the matrix) | 4 |
| `DET` | Macro Determinant Extrapolation | det(P_r); the dead planet contributes 0 | 1 |
| `MICRO` | Micro Determinant Extrapolation | all 2 x 2 minors, row pairs then column pairs in lexicographic order: C(n,2)^2 values | 36 |

**Letters and dictionary decoding.** Each value becomes a letter, by default `'A' + (canonical integer mod 26)`
(alternatives: `mod26-a1`, where 0 is `.`, and `runes29`, the Gematria Primus runes transliterated to Latin).
For example the DET stream of `E8 B5 FC C2` under 0x163 is `F4 CE 3F 34 27 90 00` (244 206 63 52 39 144 0 in
decimal), read as `KYLANOA`. The three letter streams are searched for every English and German word of at least 4
letters (word lists in `data\`), across planet boundaries and, for rings, around the end of the lap. Every letter
traces back to its planet and matrix entry (or minor). Every search is reported with the expected number of
accidental hits, a Poisson tail, a shuffle baseline and a plain-language verdict, because a long random stream
contains many short words by chance ([details](#word-statistics-why-accidental-words-are-expected)).

**Numerology is interpretive.** The title screen shows traditional letter sums of your text: simple (A1Z26),
Pythagorean, Chaldean and Gematria Primus, with digital roots, master numbers 11/22/33 and traditional keywords.
They are labelled *interpretive*, never feed the mathematics, and only choose the key and scale of the procedural
soundtrack.

The mathematics is specified in [docs/SPEC.md](docs/SPEC.md) and the application in [docs/APP.md](docs/APP.md).

## Quick start

### Requirements

- Windows 10 or 11, 64-bit.
- Visual Studio 2019 (16.8 or later, the first with `/std:c11`) or Visual Studio 2022 with the *Desktop
  development with C++* workload; built and tested with Visual Studio 2022 17.13 (MSVC 19.43). `build.bat` finds
  the newest installation with `vswhere`; nothing else is needed.
- A graphics card and driver with OpenGL 4.5 core profile (the app asks for 4.6).
- Optional: an NVIDIA GPU (compute capability 7.5 or newer) and the CUDA Toolkit (`nvcc` on the `PATH`; tested
  with CUDA 12.4) to build the GPU backend `bin\mgfe_cuda.dll`. Without it everything runs on the CPU threads
  with identical results.

### Build

From the project root, in a command prompt or PowerShell:

```
.\build.bat              core library, tests, CLI, app, and the CUDA DLL if nvcc is found
.\build.bat app          one target: core | tests | cli | app (each rebuilds the core first) | cuda
.\build.bat debug cli    the same with debug flags (/Od /Zi)
```

Write the `.\`: it also works when `NoDefaultCurrentDirectoryInExePath` is set, where a bare `build.bat` is not
found. From other shells use `cmd /c ".\build.bat"`. The build uses `/W4` (0 warnings) and produces:

| File | What it is |
|---|---|
| `bin\mgfe.exe` | the explorer |
| `bin\mgfe_cli.exe` | the command-line research tool (the reference for numbers) |
| `bin\mgfe_tests.exe` | the core test suite |
| `bin\mgfe_utests.exe` | the universe tests |
| `bin\mgfe_cuda.dll` | the optional GPU backend |
| `bin\data\` | the word lists, copied from `data\` |
| `build\mgfe_core.lib` | the engine as a static library |

A full build from empty object folders (all targets, CUDA DLL included) took 124 s on the development machine
(Ryzen 9 5900X), most of it for the CUDA DLL.

### Run

```
bin\mgfe.exe
```

Type a string or numbers (`1,0`, `300,1`), choose the encoding, matrix size and rule, and press **Enter** (or
*Explode*). Then double-click a galaxy, a star, a planet. Your row stays editable in the row bar at the top
(**R** or **F2**), at every level. **H** (or the *Help* button) shows the controls and the colour legend.

## Your row: the row bar and the seed panel

Everything starts from one row of numbers. On the title screen it is the big input field; after the explosion it
lives in the **seed panel** at the top of the view (right of the galaxy list, under the top bar), whose first line is
the **row bar**: a ▼ / ► chevron that folds the panel, the `row›` field, and the encoding and matrix-size combos.
Under it the panel discloses the **seed matrix** P_0 of the row.

![Live row editing in the solar system 283: the draft E8 B5 FC C3 in amber](docs/screenshots/13_row_edit.png)

*Live editing inside the solar system 283 of GF(2^8): R focused the row field and the last byte was changed to C3.
The draft shows at once in amber with its circulant ("seed P_0 · draft (not applied)"); Enter or Apply applies it, Esc
or Revert goes back, and this harmless draft would apply by itself 0.7 s after the last keystroke.*

### Encodings

The text becomes symbols (SPEC 2.1); the combo lists the encodings in this order:

| Encoding | Symbols | Example |
|---|---|---|
| `auto` (default) | numbers when the text holds at least one digit and nothing but digits, white space and `, ; ( ) [ ] { } \| /`; otherwise UTF-8 bytes. The combo shows what it resolved to (`auto: numbers`, `auto: UTF-8`) | `1,0` and `[300, 1]` are numbers; `-1`, `1.5`, `0x10`, `abc` are UTF-8 bytes |
| `ascii` | the 7-bit code of each character; a character above U+007F is skipped, counted and named | `€uro` -> 117 114 111, "skipped 1 non-ASCII character (€)" |
| `utf8` (alias `bytes`) | the UTF-8 bytes of the text | `€uro` -> 226 130 172 117 114 111 |
| `utf16` | UTF-16 code units (a character above U+FFFF is a surrogate pair, 2 symbols); byte order does not matter | `€uro` -> 8364 117 114 111 |
| `numbers` | integers separated by anything that is not a digit | `{1,6,3,9,0}` -> 1 6 3 9 0 |
| `hex` | hex byte pairs; separators and 0x prefixes are ignored | `E8 B5 FC C2` -> 232 181 252 194 |
| `a1z26`, `a0z25`, `pythagorean`, `chaldean`, `runes` | letter codes (A=1, A=0, the numerology tables, Gematria Primus rune indices) | `HELLO` in a1z26 -> 8 5 12 12 15 |

It is the values that count, not the alphabet: ASCII text in UTF-16 has the same values as in UTF-8, but one code
unit of 256 or more (`€` = 8364) hides every galaxy with q <= 8364.

### The fit rule: hidden galaxies

A galaxy holds the row only when it can hold every symbol: q larger than the largest number of the row (with the
research mapping Spread: p larger, SPEC 2.5). Every GF(q) of the range is still created, but the galaxies that cannot
hold the row are **hidden**: not drawn (they fade out in 0.25 s), not labelled, not listed, not pickable, not
openable, and counted but not shown by the search. Positions never depend on the row, so a new row only
changes which galaxies are visible. For the reference input `E8 B5 FC C2` (largest 252) 6,566 of the 6,635 galaxies
hold the row; the galaxy list says "69 hidden: no field with q ≤ 252 can hold 252.", and `vis GF(2^7)` in a script
gives the reason for one galaxy. `1,0` fits all 6,635, `300,1` 6,556 (GF(307) is the smallest field that holds it),
`60000` 487, and `70000` none: then the seed panel shows the ways out as buttons, *Extend the universe to
q ≤ 131,072*, *Add GF(70001)* and *Add GF(2^17)*, and the galaxy list points there (`mgfe_cli fit` prints the same
counts).

### The matrix size, its cap and the warnings

By default n is the number of symbols, clamped to 2..16 (one symbol v gives the 2 x 2 row v, 0); a fixed n from 2
to 16 can be chosen. Only the first n symbols are used; the rest is **ignored, never added in**, so the largest matrix
is 16 x 16 and every entry of P_0 is literally one of your numbers. The app says so wherever it matters:

- the title preview line ends with "only the first 16 are used (7 ignored)" for a row of 23 numbers;
- the seed panel shows a chip `capped 16 of 23`, the ignored tail (`+7 ignored: 17, 18, 19, 20 …`) and the note
  "Only the first 16 numbers are used (the largest matrix is 16×16): 7 more are ignored.", plus "16×16: every round
  inverts a 16×16 matrix; large galaxies take long and ask first.";
- ASCII shows a chip `1 skipped` and "1 character is not ASCII and was skipped: é. UTF-8 or UTF-16 keeps them.";
- when no field of the range can hold the row, the title preview turns amber ("Largest 70000: no field of this range
  (q ≤ 65,536) can hold it.") and offers *Raise the field range to q ≤ 131,072*; an *Extend* beyond q ≤ 1,048,576
  says what it costs first (about 1 s to build 1,078,555 galaxies, and slower frames);
- a draft that cannot be applied (no symbols, a number above 18,446,744,073,709,551,614, no ASCII character) is
  explained in red, and the panel keeps showing the applied row;
- a draft that would leave the open galaxy, that no galaxy could hold, or whose recompute is estimated above the
  threshold of the estimate dialog (3 s) waits for Enter and says why;
- Settings warns in red when one opened solar system at the chosen planet limit would need more than a quarter of the
  computer's memory.

### Live editing at every level

**R** or **F2** (or a click) puts the cursor in the row field; while it has the focus no key flies the camera or
triggers a shortcut. A harmless draft applies by itself 0.7 s after the last keystroke (also when the field loses the
focus or a combo changes); Enter or *Apply* applies at once. Applying never replays the explosion and keeps your place:

- **universe**: the camera stays (it re-frames only when the visible galaxies change the overview's distance by
  more than 20 %);
- **galaxy**: its solar systems are recomputed in place (a heavy recompute asks with the estimate dialog, titled
  "Recompute GF(2^8) for this row?");
- **solar system**: its chain is recomputed and the galaxy re-summarised quietly;
- **planet**: the same round is kept ("The new chain is a ring of 8 planets: round 900 is planet 4 (900 mod 8).");
- a galaxy that cannot hold the new row takes you back to the universe with a toast that says why.

The jobs of the old row are cancelled and detached without waiting, and a toast such as "Row applied: 2 numbers → 2×2
· 6,635 of 6,635 galaxies hold it." replaces the previous one. The script command `row <text>` does the same as
typing and Enter. In the default universe applying a row took 0.17 to 0.54 ms on the main thread in our runs, 0.9 ms
inside a solar system (the recompute itself runs on the worker threads).

### The seed panel: the seed matrix disclosed

Under the row bar the panel discloses what the row becomes: the caption (`seed P_0 · your row`, or
`seed P_0 in GF(97^2) · x^2+5x+69` inside a galaxy or solar system), the row line with what was capped, skipped or
padded, the n x n circulant between brackets with "◀ row" at row 0, and short facts: the structure of the row, how
many galaxies hold it and why the others are hidden, and inside a galaxy its outcome. Numbers that do not fit the width
are drawn as letters, one per distinct value, with a legend (the `[123]` / `[abc]` chip switches); under a research
mapping the matrix of the open galaxy is shown (for GF(3301^40) with Spread, a 4 x 4 pattern of letters, each a whole
element of 40 coefficients). In a solar system or at a planet the facts fold to one line,
"► notes (3): ring · 69 hidden · planet", which a click unfolds; the ▼ chevron folds the whole panel to the row bar.
A very tall matrix is shown compact, then elided (rows 0 .. r-3, a dim ⋮, the last row; a click on ⋮ shows every row).

### Numbers: decimal by default

Every math value (matrix entries, determinants, IRR codes, row values) is written in **decimal** by default: 283, not
0x11B; 232 181 252 194, not E8 B5 FC C2. One global number format switches all of them to hex or to polynomials:
*Settings > Display > Numbers*, the *Numbers* combo on the Planet tab, `--numfmt dec|hex|poly` on the command line,
the script command `numfmt`. Counts carry thousands separators (6,635 galaxies), math values never do (row 70000), so
they can be copied back into an input. Insight texts are always decimal. The command-line tool has the same default
(`--fmt dec`; `--fmt hex` writes 0x11B and E8 B5 FC C2, the notation of the research).

### Fixed points

A ring of 1 planet is a **fixed point**: P_1 = P_0. The row `1,0` is the 2 x 2 identity matrix, and the identity is
its own inverse while the entrywise inverse keeps 1 and 0: one round gives it back, in every field (SPEC 3.2). The same
holds for every scalar row (`70000` is the scalar matrix 70000·I). The seed panel says so before anything is computed,
the solar system list reads `fixed point`, and the planet is labelled `#0 start · P_1 = P_0`. Under the strict rule
the zeros of the inverse end the chain instead: the identity is blocked after 0 rounds.

![The row 1,0 in GF(97^2): the identity is a fixed point in every solar system](docs/screenshots/14_fixed_point.png)

*The row `1,0` in GF(97^2), solar system x^2+5x+69, planet 0: the seed panel shows the identity and its notes (a fixed
point; all 4,656 solar systems of GF(97^2) run the same chain because 1 and 0 are constants of GF(97), SPEC 2.6, so
one chain is computed), and every one of the 64 sampled solar systems in the list reads `fixed point`.*

## The universe: two galaxy layouts

![The universe in the clusters layout, with the hover card of GF(2^8)](docs/screenshots/02_universe.png)

*The overview after Explode (clusters, the default): GF(2^k) in the centre with GF(2^8) hovered, the clusters of the
small primes around it, the prime fields as a deep field behind. Top left: the galaxy list and the seed panel.*

Every galaxy is a procedural spiral: hue from the characteristic p, saturation from the degree k, min(k, 6) arms,
size growing with log q. Where the galaxies sit depends on the **galaxy layout** (SPEC 10):

- **Clusters** (the default): the fields of one characteristic p form a cluster. GF(2^k) sits at the centre and the
  clusters of larger primes lie further out, at about 1,200 x sqrt(i) units for the i-th prime: the distance grows with
  the prime index of p, not with log q. The extension fields of the primes below 256 form the core (the GF(2^k),
  GF(3^k), GF(7^k), GF(11^k), GF(13^k) ... clusters), the 6,542 prime fields surround it like a deep field (a ball of
  radius about 97,500 units), and faint filaments inside each cluster link GF(p^d) to GF(p^k) when d divides k. Added
  fields join the cluster of their p (GF(3301^40) the cluster of GF(3301)). The overview frames the core from slightly
  above.
- **Colour wheel**: each characteristic p is a ray from the centre: its direction is p's place on the hue wheel and
  the distance from the centre is log q, so GF(p), GF(p^2), GF(p^3), ... lie evenly spaced along the ray and fields
  of the same size are equally far out (GF(2^8) beside GF(251)). The prime fields form the rim, a colour wheel that
  piles up into a ring (a torus) seen from afar; the extension fields of the primes below 256 are the spokes, and the
  filaments run along the rays. Added giants such as GF(3301^40) sit further out on their rays (log-compressed). In a
  universe larger than the default one the distance unit grows with the cube root of the largest q, so the rim stays
  about as dense as the default rim.

![The colour wheel layout](docs/screenshots/11_wheel.png)

*The same universe in the colour wheel layout, seen from its overview 55° above the disk (the seed panel folded to the
row bar).*

**Switching** changes nothing but the positions: no chain is recomputed and no job stops. Four ways:

- **L** (in the universe, galaxy, solar system and planet views, also with the Help overlay open; not while a text
  field has the focus or the search, Settings, Add field or the estimate dialog is open). One switch per key press.
- **Settings > Galaxy layout** (*Clusters* / *Colour wheel*, applied without rebuilding).
- **`--layout clusters|wheel`** on the command line: the universe is created in that layout.
- **`layout clusters|wheel`** in a script (`layout` alone prints the active one); the script goes on once the switch is
  installed.

The galaxies are placed on a worker thread: 2.5 ms for the 6,635 galaxies of the default universe, so the switch shows
in the next frame. A much larger universe (every q up to 16,777,216: 1,078,555 galaxies) took 0.9 s for clusters and
2.3 to 3.1 s for the colour wheel in our runs; meanwhile the app keeps running in the old layout, a toast appears and the
progress bar shows how far it is (its *Cancel* stops it). One switch at a time: until it is done, L only shows a toast
("Galaxy layout: still placing the colour wheel (40 %) · Cancel in the progress bar stops it"). Switching back is
immediate as long as no field was added. When the new positions are installed, at the universe level
the camera flies to the new overview; inside a galaxy, a solar system or at a planet, that galaxy, its stars and its
planets keep their place on screen while the other galaxies move. A toast confirms it ("Galaxy layout: clusters" /
"Galaxy layout: colour wheel"), and a new explosion keeps the chosen layout.

**The close-up cluster view.** The overview shows the whole core from about 15,000 units. To get close to the
clusters, **hold W** (or the up arrow) from the overview: the camera flies straight ahead, at a speed proportional to
the distance of the nearest galaxy (Shift: 5 x faster), and after about 4 seconds it is at half the overview distance,
where GF(2^k) fills the centre and the GF(3^k), GF(7^k), GF(11^k), GF(13^k) and GF(5^k) clusters surround it. The
**mouse wheel** does not zoom there: with nothing selected it changes the flight speed (x 1.2 per notch). It zooms
toward the cursor only once something is selected (click a galaxy first) and inside a galaxy or solar system. The
script equivalent of the picture below is `cam 0 3039 7235 0 -22.78`.

![The close-up cluster view: hold W for about 4 s from the overview](docs/screenshots/12_clusters_close.png)

*From the overview, W held for 250 frames (about 4 s): GF(2^8) to GF(2^16) in the centre, the GF(3^k) cluster at the
top left, GF(11^k), GF(13^k), GF(7^k), GF(5^k) around (seed panel folded).*

Hovering a galaxy shows a card (name, p, k, q, number of IRRs exact or as 10^x, state); a click selects, a
double-click (or F on the selection) flies in and opens the galaxy. The left panel is the galaxy browser: a filter box
(`GF(2^8)`, `2^8`, `256`, `3301`), *all fields / computed only / added (custom)*, and every visible field sorted by q
with its IRR count and, once computed, its outcomes. When the filter matches only hidden galaxies, the list says so
("GF(2^8) matches but is hidden: it holds the numbers 0 to 255; ...").

## Running the app

### Command line

```
bin\mgfe.exe [--text "..."] [--enc E] [--n N] [--map M] [--rule R] [--letters L] [--numfmt F]
             [--layout clusters|wheel] [--fullscreen] [--width W --height H]
bin\mgfe.exe --hidden --script "<commands>" [--width W --height H] [--audio]
```

| Option | Meaning |
|---|---|
| `--text "..."` | preset the input string (it is exploded with Enter / *Explode*) |
| `--enc E` | `auto` (default), `ascii`, `utf8` (alias `bytes`), `utf16`, `numbers`, `hex`, `a1z26`, `a0z25`, `pythagorean`, `chaldean`, `runes` (SPEC 2.1) |
| `--n N` | matrix size: `len` (default: the row length, 2 to 16; only the first 16 symbols are used, the rest is ignored) or a fixed `2`..`16` (SPEC 2.2) |
| `--map M` | `direct` (default: the numbers of the row are the matrix entries in every field), or the research mappings `spread`, `pack`, `auto` (SPEC 2.3) |
| `--rule R` | `inv` (default), `strict`, `frob`, `invfrob` (SPEC 3.1) |
| `--letters L` | `mod26` (default), `a1`, `runes` (SPEC 7.1) |
| `--numfmt F` | how math values are written: `dec` (default, also polynomial codes: 283 for 0x11B), `hex`, `poly` (SPEC 1.4) |
| `--layout clusters\|wheel` | galaxy layout: `clusters` (default) or the colour `wheel` (SPEC 10; L switches it at run time) |
| `--fullscreen` | start in fullscreen (F11 toggles) |
| `--width W --height H` | window size (in hidden mode the render size, default 1920 x 1080) |
| `--hidden` | offscreen run: the window is never shown, no music unless `--audio` |
| `--script "..."`, `--script @file` | run script commands (below) |
| `--help` | print the usage (exit code 2) |

Options also accept `--name=value`. Exit code: 0 normally (and after a script `quit`), 1 when start-up failed
(for example no OpenGL 4.5), 2 for a bad command line or `--help`, 3 when a hidden script ended without `quit`.

Example: `bin\mgfe.exe --text "E8 B5 FC C2" --enc hex` opens the title screen with the reference input of the
research; press Enter.

### Script mode

Script mode drives the app from a list of commands, for verification, screenshots and reproducible tours.
Commands are separated by `;` or new lines, lines starting with `#` are comments, and double quotes keep a `;`
inside an argument. A script file (`--script @file`) is read as UTF-8, with or without a byte order mark. One
command runs per frame; `wait`, `frames`, `sleep`, `type` and `layout` span frames. In hidden runs the clock advances
exactly 1/60 s per frame, so animations, flights and screenshots are reproducible. Every command is echoed to standard
output (with the app's own messages and insights); errors go to standard error and the script continues. When the app
is started from a console, both streams appear there.

| Command | Meaning |
|---|---|
| `text <string>` | set the input text (after the explosion: the row field's draft, shown at once) |
| `enc`, `n`, `map`, `rule`, `letters` `<value>` | the options of the title screen and the row bar (values as on the command line) |
| `explode` | create (or re-create) the universe, in the active galaxy layout; a text that cannot be applied is refused |
| `row [<text>]` | the row editor: set the text when given, then apply it live exactly like Enter (no explosion; the galaxy, solar system and planet are kept; a galaxy that cannot hold the row goes back to the universe) |
| `rowinfo` | print the applied row (encoding, symbols, n, largest), how many galaxies hold it, P_0, its structure, the place and the draft |
| `vis <galaxy>` | whether a galaxy holds the applied row, and why not |
| `numfmt <dec\|hex\|poly>` | the number format of every math value (decimal by default) |
| `show\|hide seed`, `show\|hide notes` | the seed panel's body, and its notes at the current level |
| `type <text>`, `extend` | (test tooling) type into the focused field one code point per frame; what the empty state's *Extend* button does |
| `field <p> <k>` | add GF(p^k), for example `field 3301 40` (a field that cannot hold the row is added hidden) |
| `estimate <galaxy>` | print the estimate dialog's numbers for a galaxy without opening it, with the source of the rate |
| `audio [status] \| lose [s] \| nodevice <s> \| reset \| mute \| unmute \| volume <0..100>` | the music device: its state, a simulated loss or absence (the code path of a real failure), mute and volume |
| `layout <clusters\|wheel>` | switch the galaxy layout as the key L does; the script goes on once the switch is installed; `layout` alone prints the active one |
| `layoutcheck` | self-check of the active layout (galaxy pairs against the documented clearance, non-finite positions, bounding radius, round trip to the other layout and back); prints PASS or FAIL |
| `layoutdump <path>` | (test tooling) every galaxy's index, p, k, position and radius |
| `galaxy <name or index>` | open and fly to a galaxy (`GF(2^8)`, `2^8`); a heavy galaxy opens the estimate dialog: repeat the command to confirm, `key Escape` to cancel; a hidden galaxy is an error |
| `solar <label or index>` | open and fly to a solar system of the focused galaxy (`0x11B`, `283`, `x^3+2x+1`, or the list index) |
| `planet <i>` | select and fly to planet i of the open solar system; `select planet\|solar\|galaxy <id>` selects without flying |
| `word <row\|det\|micro> <i>` | select word hit i of a stream (Words tab, gold path) |
| `root` | walk the open (blocked or capped) chain back to its root |
| `tab <overview\|streams\|words\|planet\|math\|export>`, `stream <row\|det\|micro>`, `helptab <controls\|colours\|concepts>` | inspector tab, stream sub-tab, help tab |
| `show\|hide <help\|search\|settings\|addfield\|left\|inspector\|labels\|orbits\|filaments>` | panels, dialogs and view toggles |
| `search <query>` | open the search popup with a query |
| `set <name> <value>` | a setting: `heavy`, `sample`, `limit`, `cap`, `polycap`, `seed`, `shuffles`, `minword`, `maxq`, `device` (device, heavy, sample and limit apply to the next open, the others to the next `explode`) |
| `wait` | wait until no job is running and no layout switch is being placed (at most 120 s) |
| `frames <n>` | render n frames |
| `sleep <seconds>` | let real time pass while frames keep running |
| `framestat`, `framelog <n>` | (test tooling) real frame durations: since the last `framestat`, or each of the next n frames |
| `cam <x> <y> <z> <yaw> <pitch>` | place the camera (angles in degrees; yaw 0 looks along -Z) |
| `key <name>` | press a key in the next frame (`H`, `F`, `L`, `Escape`, `PgDn`, `Ctrl+F`, ...); one frame per command |
| `click`, `dblclick`, `hover <x> <y>`; `clickon`, `dblclickon`, `hoveron <galaxy\|solar\|planet> <id>` | pointer input at a pixel or on an object; `hover off` releases it |
| `shot <path.png>` | save the last frame (scene and UI) as a PNG |
| `size <w> <h>` | render size |
| `dump [all]` | print the numbers of the focused galaxy / solar system in the CLI's format |
| `log <text>` | print a line |
| `quit` | exit with code 0 |

The full reference is the comment at the top of `src\app\app_script.c`. Example (relative `shot` paths are relative
to the current folder):

```
bin\mgfe.exe --hidden --script "text E8 B5 FC C2;enc hex;explode;frames 90;shot u.png;galaxy GF(2^8);wait;frames 60;shot g.png;solar 0x11B;wait;frames 90;shot s.png;planet 46;frames 60;shot p.png;quit"
```

```
[mgfe] 0.1.0 | 4.6.0 NVIDIA 591.74 - NVIDIA GeForce RTX 3090/PCIe/SSE2 | GPU: NVIDIA GeForce RTX 3090 | dictionary 11990 EN + 11146 DE words | 23 threads | dpi 1.00
[script] 17 commands
[script] #1 (frame 1, t 0.02 s, real 0.00 s): text E8 B5 FC C2
[script] #2 (frame 2, t 0.03 s, real 0.01 s): enc hex
[script] #3 (frame 3, t 0.05 s, real 0.01 s): explode
[app] explode: 6635 galaxies (max_q 65536, layout clusters) ready in 3.4 ms
[app] 6,566 of 6,635 galaxies hold your row · your row as 4 bytes · hex bytes · 4×4 matrices
...
[script] saved u.png (1920x1080; camera 0 5061.17775 12050.4232, near_dist 2568)
...
[app] GF(2^8): 30 solar systems · 14 rings · 16 blocked · 3 ms on the CPU
...
[app] GF(2^8) x^8+x^4+x^3+x+1: ring of 1,380 planets · symmetric copy at round 46
...
[script] saved p.png (1920x1080; camera -44.0773565 -11.6436578 521.736187, near_dist 0.4316; planet 46 at -44.4585148 -12.1680645 521.779208)
[script] #17 (frame 313, t 5.22 s, real 0.78 s): quit
[script] finished: 17 commands, 0 errors, 0.8 s
```

That run took 1.3 s from start to exit (3.5 s in an earlier run while the machine was busier) and wrote four
1920 x 1080 screenshots; the script clock (`t`) advanced 5.22 s, 1/60 s per frame. The screenshots in this README
were made the same way from the scripts in [docs/screenshots](docs/screenshots): run
`bin\mgfe.exe --hidden --script @docs\screenshots\tour_main.txt` and
`bin\mgfe.exe --hidden --script @docs\screenshots\tour_big_field.txt` from the project root (13 s and 5 s).

## Controls

| Input | Action |
|---|---|
| W A S D / arrow keys | fly (speed proportional to the distance of the nearest object) |
| Q / E | down / up |
| Shift | x5 speed |
| Right mouse drag | look around (orbit around the selection when one is selected) |
| Mouse wheel | flight speed; with a selection, or inside a galaxy or solar system, zoom toward the cursor |
| Left click | select a galaxy, star or planet |
| Double-click | fly in and open (galaxy, solar system) or fly to a planet |
| F | fly to the selection (opens a selected galaxy or solar system) |
| Backspace / Esc | up one level: planet -> solar system -> galaxy -> universe; Esc also closes dialogs |
| Home | back to the universe overview |
| PgUp / PgDn | previous / next planet in the chain (wraps around a ring) |
| Ctrl+F | search: galaxies, IRRs, planets, words, determinants |
| R or F2 | edit your row in the row bar: Enter or *Apply* applies, Esc or *Revert* reverts; a harmless edit applies by itself 0.7 s after the last key; typing never flies the camera |
| L | switch the galaxy layout: clusters / colour wheel (also with the Help overlay open; not while a text field, the search or another dialog has the keyboard) |
| M | mute / unmute the music |
| F11 | fullscreen |
| H | help overlay (controls, colour legend, concepts) |
| F12 | screenshot (PNG next to the exe, `mgfe_<date>_<time>.png`) |

The breadcrumbs at the top left (`Universe > GF(2^8) > x^8+x^4+x^3+x+1 > planet 46`) can be clicked as well.

## A tour of the views and panels

### Title screen

![Title screen with the input E8 B5 FC C2](docs/screenshots/01_title.png)

A starfield, a far galaxy, the procedural soundtrack fading in, and one input field. Under it: how the text is
read (`4 bytes (hex bytes): 232, 181, 252, 194 → 4×4 circulant start · largest 252: fields with q > 252 hold it`), the
three options (encoding, matrix size, rule), the seed P_0 (at most 6 lines: rows 0 to 3, a dim ⋮ and the last row;
letters with a legend when the numbers do not fit) and the live numerology card, labelled *interpretive, not
mathematics*. A row of more than 16 symbols says how many are ignored, a row that no field of the range can hold turns
the line amber and offers a larger range, and a text of only white space keeps *Explode* disabled. **Explode** (or
Enter) creates the universe: the camera pulls back while the galaxies appear from the centre outwards, and a toast sums
up: "6,566 of 6,635 galaxies hold your row · your row as 4 bytes · hex bytes · 4×4 matrices".

### Galaxy

![GF(2^8): 30 solar systems, 14 rings and 16 blocked](docs/screenshots/03_galaxy.png)

Opening a galaxy lists its solar systems and computes a summary of every chain (on the GPU or the CPU threads);
stars light up as results arrive. Star colour is the outcome (blue-white ring, orange-red blocked, violet capped,
grey not computed) and star size the log of the planet count. For `E8 B5 FC C2`, GF(2^8) has 14 rings and 16
blocked chains with 427,223 planets in all, computed in 3 ms on the CPU. The left panel lists the solar systems
(name, code or polynomial, outcome such as `ring 1,380` or `blocked 6`), with a filter (*all outcomes / rings /
blocked / capped*), a sort (*by label / by outcome / by length*) and the galaxy's insights. The seed panel shows P_0
in this galaxy and a fact line with the outcomes; the inspector on the right describes the galaxy: field,
characteristic, number of IRRs, state, outcomes, planets, subfields.

### Solar system: a ring

The picture at the top of this page. A double-click on a star (or a row of the list) computes the full chain with
its three streams, the dictionary search, the statistics and the insights, then flies in. The star sits in the
centre; the planets lie on their orbit by chain index: one closed circle for a ring (a torus coil from 400
planets on), labelled `#0 start`. The camera frames the solar system in the part of the view the panels leave free.
The **Overview** tab of the inspector shows the identity (field, IRR, primitive or not, weight), the start (row P_0,
mapping, subfield degree), the chain (outcome, rounds, zero-inversion events, symmetric copy with a *Fly to the copy*
button, DET blocks, J and K, root) and the insights, each with a *Fly there* button when it names a planet. The most
important insights also appear as toasts.

### Planet close-up and the inspector

![Planet 46 of 283 (0x11B), the symmetric copy of the start, with the Planet tab](docs/screenshots/05_planet.png)

Planets are points from afar, lit spheres closer in, and procedural worlds up close (banded giants, rocky worlds,
ice caps, clouds), every feature seeded from the planet's own numbers (SPEC 10). A ring around a planet marks a
zero-inversion event; a moon marks the start, the root or a symmetric copy of the start (planet 46 above). The
**Planet** tab shows the planet's index and flags, *Prev / Next / Start / Fly to* buttons (PgUp / PgDn), the full
n x n matrix with the *Numbers* combo (decimal, hex or polynomial: the global number format), its inverse I(P) whose
entrywise inverse is the next planet, the determinant with its multiplicative order, J / K / R / u, the subfield
degree, the letters this planet contributes to each stream, and the grid of all 2 x 2 minors. The other tabs:
**Streams** (the letter text of ROW, DET and MICRO, one row per planet, with every word hit in gold), **Words**
(below), **Math** (the field, the IRR, the theorems used for this chain with their status labels, and the research
notes of SPEC 6) and **Export** (a text report, a CSV with one line per planet, the streams to the clipboard, and the
`mgfe_cli` commands that reproduce the numbers of this solar system).

### A blocked chain and its dead planet

![x^8+x^6+x^5+x^4+1 (369 = 0x171): blocked after 363 rounds, the dead planet selected](docs/screenshots/06_blocked.png)

The solar system 369 = 0x171 (x^8 + x^6 + x^5 + x^4 + 1) is blocked after 363 rounds: planet 363 is singular. A
blocked chain is an open spiral whose turns widen from `#0 start` out to `#363 dead`. Here the dead planet is selected
(marker ring at the end of the spiral); up close (F, or the *Dead* button) it is black and cracked. The inspector
shows its matrix (row 107 13 252 154, in hex 6B 0D FC 9A, which XORs to 0, so det = 0 in characteristic 2) and the
message that the chain ends here. Planets wearing rings are the zero-inversion events (6 in this chain). The Overview
tab offers *Walk back to the root* (see [roots](#how-to-read-rings-blocks-roots-and-jk)).

### Words and a word path

![The word TEASE in the DET stream of c505 (0x1F9), spanning planets 947 to 951](docs/screenshots/07_word_path.png)

The **Words** tab has one sub-tab per stream with its hit count (`ROW (30)`, `DET (7)`, `MICRO (241)` for
505 = 0x1F9, shown as `c505`). Each shows the verdict (*consistent with chance* here), observed against expected hits,
the Poisson tail and the shuffle baseline, then the details (hits by length, index of coincidence, chi-squared against
English and German with the best Caesar shift, the null model) and the hit list (word, language, length, planets,
expected count; a star marks a *notable* hit). Clicking a hit flies along its planets and draws a gold path through
them; its letters turn gold in the Planet tab grids, and hovering a hit shows the trace letter <- matrix entry / minor.
Above, the DET stream of 0x1F9 (one letter per planet) contains `TEASE` on planets 947 to 951: the expected count of
that particular word is 0.00013, yet the stream as a whole has 7 hits against 6.68 expected, just what chance predicts
([why](#word-statistics-why-accidental-words-are-expected)).

### Big fields: the estimate dialog and a sampled galaxy

![The estimate dialog for GF(3301^40)](docs/screenshots/08_estimate.png)

Before a galaxy is computed the app estimates the work: number of IRRs (exact, or as 10^x), how many solar systems
it will compute (all of them, or a deterministic sample), the planet limit, the probability that a random
circulant is singular and so the expected rounds before a block, memory, and the time from a short **measured**
benchmark (or a cost model for small jobs). If the estimate is above the threshold (3 s by default, *Settings >
Ask before computing longer than*), this dialog asks first: *Compute*, *Use CPU*, *Use GPU*, *Sample fewer*, *Cancel*.
The two screenshots use the research mapping Spread, as the research runs did (*Settings > Advanced: element
mapping*; with the default Direct mapping the four bytes are constants of GF(3301) and every solar system runs the
identical chain, SPEC 2.6). For the dialog the galaxy batches were set to the CPU and the sample raised to 1,024 solar
systems: 5.12 million rounds at a measured 549,403 rounds/s give an estimate of 9.32 s, above the threshold.

Numbers from real runs (hidden runs on the development machine, Ryzen 9 5900X and RTX 3090; another program kept the
GPU busy during all of them, between 24 and 100 % in the samples taken, so GPU times vary a lot). Each run is a fresh
process that measures its own rate, then computes the batch with *Compute*:

| GF(3301^40), Spread, 1,024 solar systems | estimate (measured rate) | actual job |
|---|---|---|
| CPU, run 1 | 9.08 s (564,095 rounds/s) | 7.00 s = listing 0.17 s + batch 6.83 s |
| CPU, run 2 | 7.47 s (685,768 rounds/s) | 7.02 s = listing 0.17 s + batch 6.85 s |
| GPU, run 1 (GPU about 100 % busy with another program) | 12.7 s (406,802 rounds/s with 1,024 chains; fixed cost 0.103 s per call) | 13.43 s = listing 0.17 s + batch 13.25 s |
| GPU, run 2 (GPU shared, 24-99 % busy) | 8.15 s (629,781 rounds/s with 1,024 chains; fixed cost 0.022 s per call) | 6.62 s = listing 0.17 s + batch 6.45 s |
| default settings: 64 solar systems, device auto | 0.50-0.58 s (no dialog) | 0.44-0.45 s on the CPU |

![GF(3301^40): a deterministic sample of 64 solar systems, all capped](docs/screenshots/09_big_field.png)

GF(3301^40) has about 1.39 x 10^139 IRRs, so the galaxy shows a deterministic sample of 64 (seed 3301), labelled with
hash codes. A random 4 x 4 circulant over this field is singular with probability 7.18 x 10^-141, so no block is
expected: every chain runs to the planet limit of 5,000 for such large elements and all 64 stars are violet
(`capped 4,999`). The seed panel draws P_0 as letters (each letter one element of 40 coefficients, listed above the
grid). See [GPU and big fields](#gpu-and-big-fields).

### Help

![The help overlay, colour legend](docs/screenshots/10_help.png)

**H** opens the help overlay: *Controls*, *Colours* (the legend of every colour, size and shape, SPEC 10; the
*position* and *filaments* rows describe the active galaxy layout) and *Concepts* (your row and its seed, the theorems
behind rings, blocks, roots, confinement, DET blocks, J and K, and the word statistics, each with its status label).

### The console theme

The interface is a console: black panels with a 1 px white frame and white text, grey for secondary text and dark grey
for disabled controls, Consolas in every size, no rounded corners, shadows or gradients. The current tab, a pressed
button, the current combo item and a dialog's title bar are inverse video (white with black text); a toggle that is on
has white text, one that is off grey. Bullets, swatches and status chips are squares or outlines. Amber marks warnings
and drafts, gold discoveries, red errors, green proven statements and finished galaxies. The 3D scene (galaxies,
stars, planets, orbits, filaments) keeps its colours.

### Music

The procedural soundtrack starts on the title screen; its key and scale come from the numerology of your text. The
*Music* button in the top bar mutes it (or **M**), with a volume slider next to it. The audio device is owned by an
audio thread: when there is no playback device, the button reads *No audio device* in amber and a toast says "No audio
device: the music starts when one is connected"; the thread looks for a device every 2 s and the music fades in from
silence as soon as one appears ("Audio device connected: the music fades in"). A device that goes away is closed and
looked for again ("Audio device lost: the music starts again when one is connected"), and the music resumes, fading
in, when a device is back. Mute and volume carry over, and you can mute in advance while no device is there.

### Other panels

- **Top bar**: the breadcrumbs at the top left; at the top right the toggles *Orbits*, *Filaments*, *Labels*, *Music*
  (with the volume slider), *Settings*, *Help*, and a badge with the compute device (`GPU · RTX 3090`, or
  `CPU · 24 threads` without CUDA). At the bottom: the status line, a progress bar while jobs run (with *Cancel*),
  and the frame rate.
- **Search** (Ctrl+F): galaxies (`GF(2^8)`, `3301`), IRRs (`0x11B`, `283`, `x^3+2x+1`), planets (`planet 46`),
  determinant values (`det 53`) and the words found in opened solar systems; a result flies there. Matches in hidden
  galaxies are counted but not listed ("1 match is in a hidden galaxy").
- **Settings**, one scrolling dialog: *Galaxy layout* (applies without rebuilding); *Display* (the number format,
  applies at once); *Row and chain* (encoding, matrix size, rule, letters, and under *Advanced: element mapping* the
  research mappings; Apply applies them to the open universe at once, keeping your place); *Limits and sampling*
  (planet limit for small fields 200,000 and for large fields 5,000, with the memory per opened solar system;
  *Enumerate all IRRs up to* 4,096, sample size 64, seed 3301, *Universe: every q up to* 65,536); *Words* (minimum
  length 4, 8 shuffles, languages); *Compute* (galaxy batches on *auto / CPU / GPU* and the threshold of the estimate
  dialog, both at once); *Dictionary* (*Load word list...*: a plain list or a hunspell `.dic`, searched as the *user*
  list); *Fields* (*Add field GF(p^k)...*). A new field range or new sampling rebuilds the universe: the button then
  reads *Apply (rebuilds: new field range)* or *Apply (rebuilds: new sampling)*; the explosion plays and added fields
  are kept.
- **Add field**: a prime p and a degree k (presets GF(3301^40), GF(2^32), GF(65537), GF(7^20), GF(2^128)); *Add and
  fly there*. Added fields have gold names; one that cannot hold the row is added hidden, with a note.

## How to read rings, blocks, roots and J/K

**Rings.** A ring (loop) of length L means P_L = P_0. Because a round is injective, the chain never enters a
cycle that does not contain its start. Many rings are explained by a **symmetric copy**: if some planet equals
g·P_0 for a symmetry g of the round (scaling by λ, rotation, reflection, multipliers, Frobenius), the chain must be
a ring, and its length is a multiple of the first round at which such a copy appears (SPEC 3.5, proven). Under
283 = 0x11B, `P_46 = 93 * rot^2(P_0)` (93 = 0x5D) and the ring has 1,380 = 46 x 30 planets; in GF(27) the 5 x 5 start
`{1,6,3,9,0}` under x^3 + 2x + 1 gives `P_38 = 2 * rot^2(P_0)` and a ring of 380 = 38 x 10.

**DET blocks.** After a symmetric copy at round k the determinant stream comes in blocks of k values, each block
the previous one times a constant μ (SPEC 4.2, proven). Under 0x11B: blocks of 46 values, μ = 92 (0x5C), period 690,
so the DET stream repeats exactly twice per lap. In characteristic 2 a 4 x 4 circulant has
det = (c0 + c1 + c2 + c3)^4, so a planet is singular exactly when its row XORs to 0.

**Blocks and the dead planet.** *Blocked after r rounds* means P_r is singular; it is stored as the last planet
(black, cracked, determinant 0, a grey marker ring). A singular start is blocked after 0 rounds. A start can be
singular under *every* IRR of a galaxy (for example a periodic row such as `1,1`, or the zero row); the seed panel
says so before anything is computed.

**Fixed points.** A ring of 1 planet: P_1 = P_0. The identity row `1,0` and every scalar row are fixed points in every
field under the inverse rule ([above](#fixed-points)).

**Capped.** Neither a ring nor a block within the planet limit: the chain is *unterminated within limit*, which
says nothing about how it would end.

**Roots.** Walking backwards (R^-1 = I ∘ E) from P_0 either returns to P_0 (a ring has no root) or reaches a
matrix whose entrywise inverse is singular: the **root**, where the chain begins. A blocked chain is a segment
root -> ... -> dead planet, and (polynomial, root) identifies it. In the app: *Walk back to the root* on the
Overview tab (script `root`); in the CLI: `--back`. Example: under 0x163 the start `E8 B5 FC C2` is blocked after
6 rounds, and its root `13 92 AC C9` (hex; 19 146 172 201) lies 210 rounds before it, so the whole chain has 217
planets.

**Zero-inversion events.** A round whose inverse I(P) contains a 0 entry: the entrywise step keeps that 0. The
planet it produces wears a ring (SPEC 3.4).

**Confinement.** The inverses never leave the smallest subfield containing the starting entries, so a chain is
confined to the subfield its start generates (SPEC 1.8, proven). The inspector shows that *subfield degree* for
every start. With the default Direct mapping, a row whose numbers are all below p lies in GF(p) inside every
GF(p^k): every solar system of that galaxy runs the identical chain, and the app computes it once (SPEC 2.6). The
research mapping Spread turns the numbers into polynomial coefficients instead, so the start uses the whole field.

**J and K** (4 x 4 circulants in characteristic 2 only). For a row c0 c1 c2 c3 with p = c0 + c2 != 0 and
q = c1 + c3 != 0: u = c0c2/p², v = c1c3/q², R = (p/q)², **J = u + v**, **K = (R + 1/R)u² + u + J²/R**. J never
changes along a chain and K changes only at zero-inversion events (verified on 60 GF(256) runs, SPEC 5.2). J and K
are a postcode, not an identity: under AES 131,580 four-byte strings share (J, K) = (4, 225). R = 1 exactly when
the row XORs to 0, that is, on a singular matrix (the dead planet of 0x171 has R = 1). Where J and K are not
defined (p or q is 0, odd characteristic, n other than 4) the app shows "—".

**Colours and shapes** (SPEC 10; the help overlay has the same legend):

| Object | Property | Meaning |
|---|---|---|
| Galaxy | hue, saturation | characteristic p (a golden-ratio walk over the primes), degree k (prime fields are the palest) |
| Galaxy | arms, size | min(k, 6) arms; size grows with log q |
| Galaxy | position | clusters (the default): one cluster per characteristic p, in p's direction (its hue), the distance from the centre growing with the prime index of p, GF(p^k) on a small spiral by k inside the cluster. Colour wheel: one ray per p (direction = its hue), distance from the centre = log q. The help overlay shows the active layout's rows |
| Galaxy | filaments | subfield inclusions GF(p^d) ⊂ GF(p^k): inside the cluster of p (clusters), along the ray of p (colour wheel) |
| Galaxy | gold name / dashed ring | a field you added / a galaxy you have opened or computed |
| Galaxy | hidden | a field too small for your row (q at most its largest number) is not drawn; it comes back when a row fits it |
| Star | colour | blue-white ring (a fixed point is a ring of 1 planet), orange-red blocked, violet capped, grey not computed |
| Star | size | log of the planet count |
| Orbit | shape | a ring lies on one closed circle (a torus coil from 400 planets on); a blocked chain is an open spiral whose turns widen toward the dead planet |
| Planet | base hue | circular mean of the top-row values (angles 2πv/q) |
| Planet | size | multiplicative order of det(P) relative to q - 1 (else det mod 997) |
| Planet | atmosphere | diversity of the 2 x 2 minors, ranked within the solar system: clear skies on the least diverse planets, thick clouds on the most diverse |
| Planet | bands, caps | seeded by the MICRO zero count and the four smallest minors (mod 64): a third banded giants, the rest rocky, a quarter of those with ice caps |
| Planet | ring | zero-inversion event |
| Planet | moon | symmetric copy of the start, the start itself, or the root |
| Planet | black, cracked | the dead planet (grey marker ring) |
| Planet | gold glow and path | contributes letters to the selected word hit |
| Interface | white / grey | text, numbers and frames, the current tab and a pressed button in inverse video / captions, hints, zero entries, inactive toggles |
| Interface | gold / amber | discoveries (word hits, striking insights, master numbers) / warnings, a row draft waiting for Enter, interpretive content |
| Interface | red / green | errors, a row that cannot be used, singular matrices / [PROVEN] statements, finished galaxies, the start P_0 |

## Word statistics: why accidental words are expected

A stream of random letters contains short words by chance, and a long one contains many. The DET stream of a
ring of 1,955 planets has 1,955 letters, so a given 4-letter word has 1,955 places to occur, each with a
probability of roughly (1/26)^4 = 1 in 457,000. With about 1,600 distinct four-letter words in the two lists,
about 6 accidental 4-letter hits are expected. Finding words is therefore not a discovery; finding **more** words than
chance predicts would be one. For every stream the app and the CLI report:

- **Expected accidental hits** E = Σ_w (L − |w| + 1) · Π f(letters of w), where L is the stream length and f the
  stream's own letter frequencies (cyclic streams use L placements). This is exact under an i.i.d. letter model
  (linearity of expectation), broken down by word length.
- **Observed hits** and the Poisson tail P(X >= observed | E).
- **A shuffle baseline**: the mean ± sd of the hits after random permutations of the stream (8 shuffles in the
  app, 20 in the CLI by default) and the z-score. Where the i.i.d. model is known to be wrong, the shuffle keeps the
  structure and the verdict uses it: MICRO shuffles whole classes of equal minors (the 36 minors of a 4 x 4
  circulant take only 8 distinct values per planet, up to sign), runes shuffle whole runes (fixed digraphs, never
  K, Q, V, Z), and a stream that repeats exactly R times per lap (such as the DET blocks above) is judged per
  period. In a runes stream a word must also start and end on rune boundaries (the runes OE D EA never read OEDE);
  hits, E and the shuffles count only such words.
- **Chain spread**: streams of different chains scatter around any baseline by a few percent more than shuffles do
  (2 % ROW, 9 % DET, 3.4 % MICRO, observed on 300 random GF(256) starts); this is added to the variance.
- **Index of coincidence** against the value for random letters in the stream's own alphabet (about 0.0385 for
  mod26 over a large field; English is about 0.066, German 0.076), **chi-squared** against English and German
  letter frequencies, and the best **Caesar shift** for each language.
- **A verdict**: *more hits than chance* (P(X >= observed) < 0.001, and z > 3 where the shuffle is usable),
  *somewhat more hits than chance* (P < 0.01, or z > 2 with P < 0.05), *fewer hits than chance*, or *consistent
  with chance*. Small counts (fewer than 5 hits per period) use the Poisson tails only. Even a significant excess
  is reported as "still not evidence of a message".
- **Notable** (★) is reserved for words whose length is at least 6 or that are unlikely *anywhere*: the expected
  number of accidental hits of any dictionary word of that length in the stream must be below 0.01 (the
  look-elsewhere effect).

A worked example from the CLI, the DET stream of 0x1F9 (the word path in the screenshot above):

```
> bin\mgfe_cli.exe words 2 8 0x1F9 "E8 B5 FC C2" --enc hex --stream det
MGFE 0.1.0 - words
Galaxy        GF(2^8) = GF(256), log/antilog tables (GF_TABLE), generator 3, 1 limb per element
Solar system  505  x^8 + x^7 + x^6 + x^5 + x^4 + x^3 + 1  (one of 30)
Input         "E8 B5 FC C2" -> 4 symbols (hex, alphabet 256)
Start         4x4 circulant, map direct: 232 181 252 194
...
Status        LOOP (a ring): P_1955 = P_0, loop length 1955 rounds   [0.000 s]

DET stream - Macro Determinant (mod26 letters)
  1955 letters (cyclic); index of coincidence 0.0388 (random values in this alphabet 0.0385, English 0.066, German 0.076)
  chi2 vs English 12566.0 (best Caesar shift 5: 9037.3), vs German 33582.5 (best shift 17: 20308.0)
  hits: 7 observed, 6.68 expected by chance (i.i.d. letters, Poisson P(X >= observed) = 0.501); 20 shuffles of letters: 6.85 +- 2.60 (z = +0.06)
  by length:  4: 6 / 6.27  5: 1 / 0.39  6: 0 / 0.02   (observed / expected)
  verdict: consistent with chance
  word                  len  lists     count  first at         expected  note
  TEASE                   5  EN            1  P947:0             0.0001
  THEY                    4  EN            1  P918:0             0.0023
  POPE                    4  EN            1  P1596:0            0.0026
  EASE                    4  EN            1  P948:0             0.0034
  PEAR                    4  EN            1  P1598:0            0.0038
  JADE                    4  EN            1  P418:0             0.0054
  BIND                    4  EN            1  P1309:0            0.0055
...
Word hits are experimental search results: a long stream contains many short words by chance (SPEC 7.4).
Compare observed with expected counts; a hit is never evidence of an intended message by itself.
```

`TEASE` alone was roughly a 1-in-10,000 event, but about 0.39 five-letter hits of *some* word were expected, and the
stream has 7 hits against 6.68 expected: consistent with chance. The same holds for the reference input in
0x11B: ROW 20 hits against 20.5 expected, MICRO 189 hits against a class-shuffle baseline of 170.6 ± 12.0 (the app's
numbers, 8 shuffles). Word hits are experimental search results, never evidence of an intended message by themselves.

## GPU and big fields

**The GPU backend.** `bin\mgfe_cuda.dll` is loaded at run time. Parallelism is across solar systems: one GPU
thread runs one chain (a single chain is sequential by nature). Galaxy summaries run on the GPU or on all CPU
threads (Settings: *auto / CPU / GPU*; *auto* picks the GPU when the measured break-even for that kind of field
says it is faster); opening a solar system (full chain, streams, words) runs on the CPU. Without the DLL or a CUDA
device everything runs on the CPU with identical results, and `mgfe_cli galaxy ... --validate` runs both and
compares every solar system. The HUD badge shows which device is in use. Measured with `mgfe_cli bench 2 16 --n 4`
(GF(2^16), 4 x 4) on the development machine (Ryzen 9 5900X with 24 logical processors, RTX 3090): one chain
2 x 10^7 rounds/s and the CPU batch 4.1 to 4.2 x 10^8; the GPU batch gave 5.0 to 6.5 x 10^8 in two runs while another
program kept the GPU busy, so an idle GPU is likely faster than that ([output below](#the-command-line-tool)).

**Arithmetic.** Prime fields compute residues directly; fields with k >= 2 and q <= 2^20 use log/antilog tables;
larger fields store k coefficients per element and multiply polynomials with reduction (SPEC 1.7). Products use
64-bit intermediates, so any p < 2^32 is exact.

**Estimates, sampling and caps** (SPEC 8):

- A galaxy with at most 4,096 IRRs is enumerated completely, in increasing code order; a larger one gets a
  deterministic sample (64 solar systems, seed 3301; Settings), labelled "sampled 64 of N".
- The planet limit is 200,000 per chain for fields with one-word elements and 5,000 for large-element fields such
  as GF(3301^40) (Settings: *Planet limit (small fields)* / *(large fields)*). An opened solar system needs a few
  hundred bytes per 4 x 4 planet; the Settings dialog shows the memory per opened solar system at the chosen limit
  (82.6 MB at 200,000 planets of 4 x 4) and warns when it exceeds a quarter of the computer's memory. When more than 8
  opened solar systems or 2,000,000 planets are loaded, the app releases the full data of all but the focused one
  (their summaries stay).
- The estimate (dialog above) uses a short measured benchmark per field size, device and chain count, cached for the
  session; small jobs use a cost model instead of measuring. On the GPU the benchmark separates the fixed cost of a call
  from the time per round; when it cannot (at most 2 s of measuring), the dialog gives an upper bound ("up to"). A row
  whose numbers are all below p counts one chain (SPEC 2.6). It is labelled as an estimate; the script command
  `estimate <galaxy>` prints its numbers and where the rate came from.

**Example: GF(3301^40).** Add it with *Settings > Add field GF(p^k)...* (p = 3301, k = 40) or the script command
`field 3301 40`. q is about 5.57 x 10^140 and there are about 1.39 x 10^139 IRRs (log10 N = 139.1438). With the
default Direct mapping the 4 bytes are constants of GF(3301) inside GF(3301^40): every solar system runs the identical
chain (SPEC 2.6), so one chain is computed for the whole galaxy. The research runs use the **Spread** mapping
(*Settings > Advanced: element mapping*, `--map spread`, script `map spread`): the 4 input bytes are spread over all
4 x 40 coefficient slots, so the start is not confined to GF(3301). Under Spread a galaxy holds the row when p is
larger than the largest symbol, so GF(3301^40) holds `E8 B5 FC C2` while GF(2^8) does not. With the default settings
the galaxy shows 64 sampled solar systems; each chain runs to the 5,000-planet limit (`capped 4,999`); the whole galaxy
took 0.44-0.45 s. The CLI does the same kind of run (its sampler seed defaults to 1, the app's to 3301), here with a planet
limit of 300:

```
> bin\mgfe_cli.exe galaxy 3301 40 "E8 B5 FC C2" --enc hex --map spread --sample 64 --max 300 --quiet
MGFE 0.1.0 - galaxy GF(3301^40) (q = 10^140.75)
Solar systems 1.39e139 monic irreducible polynomials; sampled 64 of 1.39e139 (deterministic, seed 1, SPEC 8.2)
Input         "E8 B5 FC C2" -> 4 symbols (hex), 4x4 start, map spread: [232,181,252,194,232,181,252,194,232,181,252,194,232,181,252,194,232,181,252,194,232,181,252,194,232,181,252,194,232,181,252,194,232,181,252,194,232,181,252,194]_3301 [181,252,194,232,181,252,194,232,181,252,194,232,181,252,194,232,181,252, ... (667 characters; the planet table shows all)
Start note    4 symbols repeat over 160 slots (coefficient-major, shifted per pass)
Confinement   subfield degree 40 of 40 in the first solar system
Rule          inverse: matrix inverse, then x -> x^-1 entrywise (0 stays 0); planet limit 300
GPU           NVIDIA GeForce RTX 3090 (compute 8.6, 82 SMs, 25.8 GB)

Totals for 64 solar systems (CPU threads, 0.03 s, 6.72e+05 rounds/s)
  capped              64   unterminated within 300 planets
  rounds           19136
```

## The command-line tool

`bin\mgfe_cli.exe` computes everything the app shows, as text. It is the reference for numbers: the app formats
its values the same way (decimal by default; `--fmt hex` matches the app's hex format, `--fmt poly` its polynomials),
its Export tab prints the matching CLI commands, and the script command `dump` prints the app's numbers in the CLI's
format. It has the app's defaults: `--enc auto`, `--n len`, `--map direct`, `--fmt dec`. A field that cannot hold the
row (q not larger than its largest symbol, SPEC 2.5) is refused with exit code 2, unless `--fold` reduces the symbols
mod q as earlier versions did.

| Command | What it does |
|---|---|
| `irr <p> <k>` | list the solar systems (monic IRRs) of GF(p^k) |
| `chain <p> <k> <irr\|first> <text>` | one chain: status, symmetries, invariants, planets, root (`--back`) |
| `streams <p> <k> <irr\|first> <text>` | the ROW, DET and MICRO streams as values and letters |
| `words <p> <k> <irr\|first> <text>` | the dictionary search with its statistics |
| `galaxy <p> <k> <text>` (or `batch`) | the chains of every solar system of GF(p^k), or a sample, on the CPU threads or the GPU |
| `fit <text>` | which fields can hold the row: how many of the prime powers q <= `--max-q` (default 65,536) do, the smallest ones, the ways out when none does, and the structure of the row |
| `bench <p> <k>` | chain throughput: one chain, the CPU batch, the GPU batch |
| `numerology <text>` | the traditional (interpretive) numerology values |
| `help [command]` | the overview, or the options of one command |

The `<irr>` argument is `first`, `sample[:SEED]`, a code (`0x11B`, `283`), a polynomial (`"x^8 + x^4 + x^3 + x + 1"`)
or coefficients constant first (`1,1,0,1,1,0,0,0,1`). The options (`--enc`, `--n`, `--map`, `--fold`, `--rule`,
`--max`, `--rows`, `--back`, `--fmt`, `--nosym`, `--stream`, `--letters`, `--count`, `--min`, `--shuffles`, `--lang`,
`--data`, `--dict`, `--limit`, `--sample`, `--seed`, `--device`, `--validate`, `--threads`, `--quiet`, `--seconds`,
`--max-values`, `--max-q`) are listed by `mgfe_cli help`. Exit codes: 0 ok, 1 runtime error, 2 usage error or a field
that cannot hold the row, 3 interrupted (Ctrl+C), 4 CPU/GPU mismatch (`--validate`). The outputs below are from real
runs of the final build on the development machine (shortened where marked with `...`; timings vary). The GF(2^8)
examples pass `--fmt hex`, the notation of the research.

**The solar systems of GF(2^8):**

```
> bin\mgfe_cli.exe irr 2 8 --fmt hex
GF(2^8) = GF(256): 30 monic irreducible polynomials of degree 8 over GF(2) (Gauss, SPEC 1.5)

     #  label                weight  primitive  polynomial
     1  0x11B                     5  no         x^8 + x^4 + x^3 + x + 1
     2  0x11D                     5  yes        x^8 + x^4 + x^3 + x^2 + 1
     3  0x12B                     5  yes        x^8 + x^5 + x^3 + x + 1
...
    30  0x1F9                     7  no         x^8 + x^7 + x^6 + x^5 + x^4 + x^3 + 1
```

**One chain** (the ring of the screenshot at the top):

```
> bin\mgfe_cli.exe chain 2 8 0x11B "E8 B5 FC C2" --enc hex --rows 8 --fmt hex
MGFE 0.1.0 - chain
Galaxy        GF(2^8) = GF(256), log/antilog tables (GF_TABLE), generator 3, 1 limb per element
Solar system  0x11B  x^8 + x^4 + x^3 + x + 1  (one of 30)
Input         "E8 B5 FC C2" -> 4 symbols (hex, alphabet 256)
Start         4x4 circulant, map direct: E8 B5 FC C2
Confinement   the chain stays inside GF(2^8): subfield degree 8 of 8 (SPEC 1.8)
Rule          inverse: matrix inverse, then x -> x^-1 entrywise (0 stays 0)
Status        LOOP (a ring): P_1380 = P_0, loop length 1380 rounds   [0.000 s]
Zero events   0 rounds inverted a 0 (0 stays 0, SPEC 3.4)
Sym. copy     round 46: P_46 = 5D * rot^2(P_0)
              lambda 5D, rotation 2 right, multiplier 1, Frobenius power 0; a symmetric copy of the start forces a loop (SPEC 3.5)
DET blocks    46 values per block, each block = previous * 5C; the DET stream repeats every 690 values (SPEC 4.2)
J, K          J = 41, K = 90 at P_0 (R = 4A, u = F8; SPEC 5)
              J is conserved; K takes 1 value along the chain (it changes only at zero-inversion events)

  planet  top row      det  inverse I(P) (first row)  flags
       0  E8 B5 FC C2  35   C4 36 BE 9F               start
       1  DA 66 86 9A  52   9A 4A 7E 55
       2  9F AB 81 24  9A   06 EE BD 3F
       3  7B 1E BC 19  76   F5 30 3E F0
       4  46 2C 59 5B  8F   D2 07 FA DB
       5  AE D1 7D D5  22   E9 CD 67 A9
       6  4E FC 43 C8  63   6C 86 94 4B
       7  33 BE D8 13  B8   61 3C 3C 94
          (8 of 1380 planets shown; --rows N shows more)

Insights
  notable   A ring of 1,380 planets: the chain returns to your matrix after 1,380 rounds (P_1380 = P_0) and then repeats forever.
  STRIKING  Planet 46 is a symmetric copy of your start: P_46 = 93 * rot^2(P0). Proven (SPEC 3.5): such a copy forces a ring whose length is a multiple of 46, and indeed 1,380 = 46 x 30.  (planet 46)
  STRIKING  Macro (DET) stream in blocks of 46: det(P_(j+46)) = mu * det(P_j) for every j of the ring, mu = 92 (checked). It repeats every 690 values, 2 times per lap. This follows from the symmetric copy at planet 46: mu = 93^4 (SPEC 4.2).  (planet 46)
...
```

The insights explain in decimal in every number format (93 = 0x5D, 92 = 0x5C). Without `--fmt hex`, decimal:

```
> bin\mgfe_cli.exe chain 2 8 283 "E8 B5 FC C2" --enc hex --rows 4
...
Solar system  283  x^8 + x^4 + x^3 + x + 1  (one of 30)
Input         "E8 B5 FC C2" -> 4 symbols (hex, alphabet 256)
Start         4x4 circulant, map direct: 232 181 252 194
...
Sym. copy     round 46: P_46 = 93 * rot^2(P_0)
...
  planet  top row          det  inverse I(P) (first row)  flags
       0  232 181 252 194  53   196 54 190 159            start
       1  218 102 134 154  82   154 74 126 85
       2  159 171 129 36   154  6 238 189 63
       3  123 30 188 25    118  245 48 62 240
...
```

**A fixed point** (the identity row `1,0`; numbers are read as numbers by `auto`):

```
> bin\mgfe_cli.exe chain 97 2 x^2+8x+23 1,0
MGFE 0.1.0 - chain
Galaxy        GF(97^2) = GF(9409), log/antilog tables (GF_TABLE), generator 97, 1 limb per element
Solar system  10208  x^2 + 8x + 23  (one of 4,656)
Input         "1,0" -> 2 symbols (numbers (auto), alphabet 2)
Start         2x2 circulant, map direct: 1 0
Confinement   the chain stays inside GF(97^1): subfield degree 1 of 2 (SPEC 1.8)
              the entries are constants of GF(97): every solar system of this galaxy runs the identical chain (SPEC 2.6)
Rule          inverse: matrix inverse, then x -> x^-1 entrywise (0 stays 0)
Status        LOOP (a ring): P_1 = P_0, loop length 1 rounds - a fixed point (SPEC 3.2)   [0.000 s]
Zero events   1 round inverted a 0 (0 stays 0, SPEC 3.4), first in round 1
...
  planet  top row  det  inverse I(P) (first row)  flags
       0  1 0      1    1 0                       start zero-inv
       1  = P_0: the ring closes

Insights
  notable   Fixed point: P_1 = P_0 (a ring of 1 planet). Your matrix maps to itself under the round (inverse rule).  (planet 0)
...
```

**A blocked chain and its root:**

```
> bin\mgfe_cli.exe chain 2 8 0x163 "E8 B5 FC C2" --enc hex --rows 8 --back --fmt hex
...
Status        BLOCKED after 6 rounds: planet 6 is singular (the dead planet)   [0.000 s]
Zero events   0 after P_0 (as the galaxy list counts) | 6 before P_0 | 6 in the whole chain root -> dead planet, the first at planet -195 (0 stays 0, SPEC 3.4)
Sym. copy     none (a copy would force a loop)
J, K          J = 73, K = 5B at P_0 (R = C7, u = C8; SPEC 5)
              J is conserved; K takes 4 values along the whole chain from the root, 1 from P_0 on (it changes only at zero-inversion events)

  planet  top row      det  inverse I(P) (first row)  flags
       0  E8 B5 FC C2  F4   D4 D2 EA F7               start
       1  99 5C 33 DC  CE   A7 AD 81 91
       2  42 B6 78 57  3F   3B 77 BD 3B
       3  E5 1F 2F E5  34   84 08 34 28
       4  E2 C5 15 E0  27   50 88 42 C6
       5  70 7F A7 BC  90   8C 9D E7 55
       6  07 8F 0F 87  00   singular                  dead

Root          13 92 AC C9  after 210 backward rounds (planet -210); its entrywise inverse is singular (SPEC 3.3)
Whole chain   root -> dead planet: 216 rounds, 217 planets; (polynomial, root) identifies this chain
...
```

**The research example in GF(27)** (5 x 5; `auto` reads `{1,6,3,9,0}` as numbers and n follows the row length):

```
> bin\mgfe_cli.exe chain 3 3 "x^3 + 2x + 1" "{1,6,3,9,0}" --rows 4
...
Solar system  34  x^3 + 2x + 1  (one of 8)
Input         "{1,6,3,9,0}" -> 5 symbols (numbers (auto), alphabet 10)
Start         5x5 circulant, map direct: 1 6 3 9 0
...
Status        LOOP (a ring): P_380 = P_0, loop length 380 rounds   [0.000 s]
Zero events   100 rounds inverted a 0 (0 stays 0, SPEC 3.4), first in round 8
Sym. copy     round 38: P_38 = 2 * rot^2(P_0)
              lambda 2, rotation 2 right, multiplier 1, Frobenius power 0; a symmetric copy of the start forces a loop (SPEC 3.5)
DET blocks    38 values per block, each block = previous * 2; the DET stream repeats every 76 values (SPEC 4.2)
J, K          defined only for 4x4 circulants in characteristic 2
...
```

**A stream as values and letters:**

```
> bin\mgfe_cli.exe streams 2 8 0x163 "E8 B5 FC C2" --enc hex --stream det --fmt hex
...
DET stream - Macro Determinant: 1 value per planet x 7 planets = 7 values, 7 letters (mod26)
  values: F4 | CE | 3F | 34 | 27 | 90 | 00
  letters:
    KYLANOA
```

**A whole galaxy, CPU and GPU cross-checked:**

```
> bin\mgfe_cli.exe galaxy 2 8 "E8 B5 FC C2" --enc hex --validate --fmt hex
MGFE 0.1.0 - galaxy GF(2^8) = GF(256)
Solar systems 30 monic irreducible polynomials; computing all 30 in code order
Input         "E8 B5 FC C2" -> 4 symbols (hex), 4x4 start, map direct: E8 B5 FC C2
Confinement   subfield degree 8 of 8 in the first solar system
Rule          inverse: matrix inverse, then x -> x^-1 entrywise (0 stays 0); planet limit 200000
GPU           NVIDIA GeForce RTX 3090 (compute 8.6, 82 SMs, 25.8 GB)

      #  solar system       result               zero ev.  polynomial
------------------------------------------------------------------------------
      1  0x11B              loop 1380                   0  x^8 + x^4 + x^3 + x + 1
      2  0x11D              loop 100470              1530  x^8 + x^4 + x^3 + x^2 + 1
      3  0x12B              loop 4760                   0  x^8 + x^5 + x^3 + x + 1
      4  0x12D              blocked 106                 2  x^8 + x^5 + x^3 + x^2 + 1
...
     30  0x1F9              loop 1955                   0  x^8 + x^7 + x^6 + x^5 + x^4 + x^3 + 1

Totals for 30 solar systems (CPU threads, 0.00 s, 1.46e+08 rounds/s)
  loops               14   min 120, median 22440, max 100470
  blocked             16   min 6, median 105, max 363
  rounds          427207

Validation    30 of 30 solar systems agree between CPU (0.00 s) and GPU (0.26 s): identical results
```

**Which fields hold a row** (the app hides the others), and how the encoding changes it:

```
> bin\mgfe_cli.exe fit 300,1
Input   "300,1" -> 2 symbols (numbers (auto)): 300 1; n = 2 (row length); map direct
Fit     a field holds the row when q > 300
        6,556 of the 6,635 prime powers q <= 65,536 hold it; 79 do not
        the smallest that hold it: GF(307), GF(311), GF(313), GF(317), GF(331)

> bin\mgfe_cli.exe fit "€uro"
Input   "€uro" -> 6 symbols (utf8 (auto)): 226 130 172 117 114 111; n = 6 (row length); map direct
        note: UTF-8: 4 characters -> 6 bytes
Fit     a field holds the row when q > 226
        6,573 of the 6,635 prime powers q <= 65,536 hold it; 62 do not
        the smallest that hold it: GF(227), GF(229), GF(233), GF(239), GF(241)

> bin\mgfe_cli.exe fit "€uro" --enc utf16
Input   "€uro" -> 4 symbols (utf16): 8364 117 114 111; n = 4 (row length); map direct
Fit     a field holds the row when q > 8364
        5,538 of the 6,635 prime powers q <= 65,536 hold it; 1,097 do not
        the smallest that hold it: GF(8369), GF(8377), GF(8387), GF(8389), GF(8419)

> bin\mgfe_cli.exe fit "€uro" --enc ascii
Input   "€uro" -> 3 symbols (ascii): 117 114 111; n = 3 (row length); map direct
        note: skipped 1 non-ASCII character (€)
Fit     a field holds the row when q > 117
        6,595 of the 6,635 prime powers q <= 65,536 hold it; 40 do not
        the smallest that hold it: GF(11^2), GF(5^3), GF(127), GF(2^7), GF(131)

> bin\mgfe_cli.exe fit 70000
Input   "70000" -> 1 symbol (numbers (auto)): 70000; n = 2 (row length); padded with 1 zero; map direct
Fit     a field holds the row when q > 70000
        0 of the 6,635 prime powers q <= 65,536 hold it; 6,635 do not
        none holds it: raise the universe to q <= 131,072 | add GF(70001) | add GF(2^17)
Row     structure: scalar 70000 (P_1 = P_0 under the rule inverse: a fixed point in every field)
```

A field that cannot hold the row is refused; `--fold` runs it with the symbols reduced mod q:

```
> bin\mgfe_cli.exe chain 97 1 first 300,1
mgfe_cli chain: error: GF(97) cannot hold the row: its largest symbol is 300, so it needs a field with q > 300 (SPEC 2.5). Choose a larger field (e.g. GF(307) or GF(2^9)), or add --fold to reduce the symbols mod q (the earlier behaviour).
(exit code 2)

> bin\mgfe_cli.exe chain 97 1 first 300,1 --fold
...
Input         "300,1" -> 2 symbols (numbers (auto), alphabet 301)
Start         2x2 circulant, map direct: 9 1
              folded, 2 symbols used; symbols >= q reduced mod q
...
Status        LOOP (a ring): P_32 = P_0, loop length 32 rounds   [0.000 s]
...
```

More than 16 symbols: only the first 16 are used (here the row is also periodic mod 17, so it is singular everywhere):

```
> bin\mgfe_cli.exe chain 17 1 first 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18 --rows 2
...
Input         "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18" -> 18 symbols (numbers (auto), alphabet 19); capped: the first 16 of 18 symbols used
Start         16x16 circulant, map direct: 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
              16 symbols used; singular in every solar system (common factor with t^16 - 1)
...
Status        BLOCKED after 0 rounds: the start itself is singular   [0.000 s]
...
```

**Throughput** (machine-dependent; this run shared the GPU with another program, which slowed the GPU batch):

```
> bin\mgfe_cli.exe bench 2 16 --n 4
MGFE 0.1.0 - benchmark GF(2^16) = GF(65536), 4x4 circulants, rule inverse, about 1.0 s per measurement
Solar system  65579 (first in code order); one limb per element

  single chain, 1 thread, planets stored : 1.99e+07 rounds/s (9869155 rounds)
  batch on the CPU, 24 logical processors : 4.09e+08 rounds/s
  batch on the GPU (NVIDIA GeForce RTX 3090), galaxy-sized : 6.48e+08 rounds/s

Estimate      4080 solar systems (4,080 IRRs in all) on the GPU (--device auto): about 1.26 s if every chain runs to 200000 planets, about 0.0629 s at 10,000 rounds per chain (measured throughput; an estimate, SPEC 8.4)
```

**Numerology** (interpretive):

```
> bin\mgfe_cli.exe numerology "HELLO WORLD"
Numerology of "HELLO WORLD" - traditional and interpretive (SPEC 7.5), not mathematics
  letters counted                          10
  simple (A1Z26)                          124  ->  7  introspection, mystery
  Pythagorean                              52  ->  7  introspection, mystery
  Chaldean                                 45  ->  9  completion, compassion
  soul urge (vowels, Pythagorean)          17  ->  8  power, abundance
  personality (consonants, Pythag.)        35  ->  8  power, abundance
  Gematria Primus (runic reading)         442  ->  1  independence, beginnings
  digital roots: simple 7, Pythagorean 7, Chaldean 9, vowels 8, consonants 8, Gematria Primus 1
```

The `words` example (the DET stream of 0x1F9) is under
[Word statistics](#word-statistics-why-accidental-words-are-expected), the GF(3301^40) galaxy under
[GPU and big fields](#gpu-and-big-fields).

## Tests

```
> bin\mgfe_tests.exe
MGFE core tests, version 0.1.0, data ...\bin\data, 24 logical processors

== 1. fields and polynomials ==
...
== fields: 0 failed, 0.2 s ==
== chains: 0 failed, 0.4 s ==
== props: 0 failed, 0.1 s ==
== encode: 0 failed, 0.2 s ==
== dict: 0 failed, 0.9 s ==
== batch: 0 failed, 7.5 s ==
== literal: 0 failed, 0.1 s ==

SUMMARY: 417 passed, 0 failed, 0 skipped (9.3 s)

> bin\mgfe_utests.exe
MGFE universe tests, version 0.1.0, 24 logical processors
...
SUMMARY: 12 passed, 0 failed (0.3 s)

> bin\mgfe_utests.exe --big
...
PASS [universe] big: max_q 2^24, 1078555 galaxies (create 1016 ms): set_row 300,1 17.4 ms (1078476 visible), set_row 60000 16.8 ms (1072407 visible), count_fitting 6.9 ms, visible_extent 0.00 ms first / 0.0000 ms cached (593 of 684 core visible)
SUMMARY: 13 passed, 0 failed (1.4 s)
```

(The section lines are shortened; each section prints one PASS, FAIL or SKIP line per check.)

`bin\mgfe_utests.exe` tests the universe layer (the fit rule and hidden galaxies, live row changes that keep the
listings, identical chains, estimates of a row not applied yet, visible extents, exports in every number format,
jobs detached by a row change); `--big` adds a timing at max_q 2^24 (1,078,555 galaxies). Two GPU timing checks of
the core suite measure a miss once more and report SKIP instead of FAIL when both tries miss on a GPU that another
program keeps busy (the benchmark reports a bound, or its numbers change between the tries).

The suite checks the core library against the reference fixtures of SPEC 11 (all 30 GF(256) polynomials for
`E8 B5 FC C2`, `6D 84 66 67`, `FC C2 30 C5`, the 6 x 6 and GF(27) / GF(16) research examples, the variant rules, the
literal rows of 0.3), exhaustive and random properties (field arithmetic and axioms, IRR counts by the Gauss formula,
circulant inverses and determinants, the symmetries of a round, Cauchy-Binet and Jacobi for the minors, J/K
conservation), encodings, the dictionary and its statistics, and CPU/GPU agreement for every GPU kernel family.
Options: `--quick` (skip slow checks), `--only fields,chains,props,encode,dict,batch,literal`, `--data DIR`,
`--verbose`. The exit code is the number of failed checks; GPU comparisons are skipped (not failed) when no CUDA
backend is available.

## Project layout

```
build.bat                 build script (MSVC; targets core, tests, cli, app, cuda; "debug")
README.md                 this file
docs/SPEC.md              the mathematics (v0.3): the single source of truth for the engine
docs/APP.md               the experience: views, controls, style, script mode, performance budgets
docs/screenshots/         the screenshots of this README and the scripts that made them
data/                     words_en.txt, words_de.txt (copied to bin\data by the build)
src/core/                 the engine, no UI: fields (gf), polynomials (poly), matrices (mat), chains (chain),
                          encodings (encode), streams (extrap), dictionary and statistics (dict), numerology,
                          insights (insight), galaxy batches (batch), threads, GPU loader (gpu_loader)
src/gpu/mgfe_cuda.cu      the optional CUDA backend (bin\mgfe_cuda.dll)
src/platform/             Win32 window, OpenGL context, input, audio output (its own thread), timing
src/render/               OpenGL 4.6 loader (gl.h), camera, renderer and shaders, PNG writer
src/ui/                   immediate-mode UI toolkit (the console theme), GDI font atlas
src/audio/                procedural music synthesizer
src/universe/             data model, the two galaxy layouts, background jobs, estimates, export
src/app/                  entry point, frame loop, panels (seed panel, left panel, inspector, dialogs), script mode
tests/test_core.c         the core test suite (bin\mgfe_tests.exe)
tests/test_universe.c     the universe tests (bin\mgfe_utests.exe)
tools/mgfe_cli.c          the command-line tool (bin\mgfe_cli.exe)
tools/cc1.bat             compile-check one or more files with the project flags
bin/                      build output: exes, the CUDA DLL, data\
build/                    object files and mgfe_core.lib
```

Every module documents its interface in its header (`src\core\*.h`, `src\platform\platform.h`,
`src\render\render.h`, `src\ui\ui.h`, `src\audio\synth.h`, `src\universe\universe.h`, `src\app\app.h`).

## Status labels and the specification

[docs/SPEC.md](docs/SPEC.md) is the single source of truth for the mathematics: when the code and the document
disagree, the document wins until it is deliberately revised. Every statement in it, in the help overlay and in
the Math tab carries one of these labels:

| Label | Meaning |
|---|---|
| **[PROVEN]** | a proof is given or the result is a standard theorem |
| **[VERIFIED]** | checked exhaustively or on large samples during the research; not a proof |
| **[OBSERVED]** | seen in samples; treat it as a hypothesis |
| **[CONVENTION]** | a definition chosen by this project; changing it changes the results |
| **[CITED]** | from published literature |

The research the SPEC refers to (scripts and results) is the Python repository
`github.com/weighta/Galois-Field-Matrix-Research`. [docs/APP.md](docs/APP.md) describes the experience, the
controls, the visual style, script mode and the performance budgets.

## Credits and provenance

- All code in this repository was written for this project in C11 (and CUDA C++ for the optional backend). There
  is no third-party code and no third-party library: the OpenGL loader, the UI toolkit, the PNG writer and the
  synthesizer are part of the project. The program links only Windows system libraries (OpenGL, user32, gdi32,
  winmm, shell32, comdlg32, ole32); the CUDA backend links the CUDA runtime statically.
- The English and German word lists in `data\` were authored for this project from general knowledge (roughly in
  order of frequency) and are not copies of any published dictionary.
- The music is original and procedural: it is generated in real time from oscillators, FM and noise, with no
  samples, recordings or pre-composed melodies.
- Text is drawn with the Windows system fonts through GDI: Consolas everywhere (the console theme), with Lucida
  Console, Segoe UI Symbol, Segoe UI Historic (runes), Segoe UI and Cambria Math for glyphs Consolas lacks; no fonts
  are shipped.
- The mathematics follows the research cited in [docs/SPEC.md](docs/SPEC.md); published results are marked
  [CITED] there (for example Anglès d'Auriac, Maillard and Viallet on the integrability of 4 x 4 cyclic matrices,
  and Iyudu and Shkarin on 3 x 3 matrices).

## Known limitations

**Platform and scope**

- Windows only (Win32, WGL and GDI), built with MSVC; there is no software renderer, so OpenGL 4.5 is required.
- The CUDA backend needs an NVIDIA GPU of compute capability 7.5 or newer; other GPUs use the CPU path. The GPU
  only computes galaxy summaries; opening a solar system always runs on the CPU, and a single chain is sequential.
- J and K exist only for 4 x 4 circulants in characteristic 2.
- Huge fields are sampled and their chains usually end *capped*: whether a capped chain would ring or block is not
  decided. The planet limits keep memory bounded; raising them costs memory (Settings shows how much).
- The letter streams of an opened solar system stop after 16,777,216 values (4,194,304 with runes29 letters), at
  a whole planet, to keep memory bounded; the Planet tab says when a planet lies outside a stream.
  `mgfe_cli ... --max-values N` applies the same bound (the Export tab adds it when a stream was cut). With 4 x 4
  matrices this only matters for chains of more than 466,000 planets; with larger n much sooner (n = 16 has 14,400
  minors per planet).

**Words and statistics**

- The built-in word lists are compact (about 12,000 words per language), not exhaustive dictionaries; load larger
  lists in Settings or with `mgfe_cli --dict`. Only English and German are built in. *Load word list...* is
  disabled while a job runs and in hidden mode.
- The statistics rest on an i.i.d. letter model, shuffle baselines and an empirical chain spread; the verdicts
  are approximate screening tools, and with many streams and solar systems some "more than chance" verdicts are
  expected by chance alone.
- The app's shuffle baseline uses 8 shuffles and seed 3301, the CLI's 20 shuffles and seed 1, so baseline means
  differ slightly between them; the Export tab prints the CLI command with the app's parameters, which reproduces
  the app's numbers.

**Estimates**

- Time estimates come from a short benchmark (or a cost model for small jobs) and vary with the load of the machine.
  In the runs above the CPU estimate was 1.06 to 1.3 times the actual job and the GPU estimate 0.95 to 1.26 times the
  batch, on a GPU that another program kept busy (earlier measurements on an idle GPU were within 0.83 to 1.41 times
  the batch). Short GPU benchmarks run faster per round than long batches, so GPU estimates of long batches tend to be
  slightly optimistic on an idle GPU. When the GPU benchmark (at most 2 s) cannot separate the fixed cost of a call
  from the time per round, the dialog gives an upper bound ("up to").
- The time to list a large sample is not in the estimate (0.17 s for 1,024 sampled IRRs of GF(3301^40), about 4 s
  for 16,384).
- *Sample fewer* can run a CPU benchmark of about 0.1 s on the main thread when halving the sample makes *auto* switch
  to the CPU and no CPU rate is cached yet; and *auto* picks the CPU for GF(3301^40) with 512 chains although the GPU
  would probably be as fast as with 1,024 (the device threshold of the batch code).
- The estimate shown while you type a draft uses the cost model and never measures, so it can differ from the
  dialog's measured estimate (for example "about 0.03 s" against 0.01 s).

**Large universes and performance**

- Creating a universe runs on the main thread (Explode, *Apply (rebuilds: ...)* in Settings, and *Extend*): 3 to
  4 ms for the default universe, but 1.15 s (clusters) and 2.41 s (colour wheel) with every q up to 16,777,216
  (1,078,555 galaxies, the largest range Settings allow), during which the window does not respond. Every frame then
  draws all those galaxies: 45 to 63 ms per frame on average in our hidden runs at 1280 x 720 while another program
  kept the GPU busy (25 to 45 ms at 1920 x 1080 in earlier runs on a quieter machine).
- A layout switch at that size is placed in the background (0.9 s for clusters, 2.3 to 3.1 s for the colour wheel),
  but installing it costs about 10 ms of main-thread time in one frame, and at the universe level another 15 to 16 ms
  when the row hides some galaxies (the overview is re-framed on the visible galaxies, one pass over all of them).
  Switching back to cached positions costs 9 to 11 ms.
- A live row edit at that size took 22 to 32 ms on a loaded machine (16 ms for the row change itself on an idle one).
- The colour wheel of a universe larger than the default one is scaled by (max_q / 65,536)^(1/3); these positions
  have no reference implementation to compare with, and `layoutcheck` (a brute-force pair check) cannot run at 2^24.
- Added fields such as GF(3301^40) are not part of the overview framing; in the clusters overview GF(3301^40) lies
  outside the picture until you fly out.

**Interface**

- Everything was tested in hidden runs with simulated keys and clicks, plus one short visible run: real mouse and
  keyboard input, keyboard auto-repeat of L, IME input, Ctrl+V into the row field, 144 dpi and frame times with vsync
  were not checked.
- The music was checked only with the simulated device (`audio nodevice`, `audio lose`, `MGFE_AUDIO_SIM`), muted and at
  volume 0: unplugging a real device, sleep and resume, and the fade-in by ear were not tested.
- A toast issued in the galaxy, solar system or planet view (for example the layout toast) slides in behind the
  inspector for its first frames.
- For about the first second after an explosion, before the other panels fade in, the seed panel is drawn at the very
  top-left corner of the window (its left edge cut off for the first frames), and it jumps to its place right of the
  galaxy list when the left panel and the top bar appear.
- The camera frames a solar system in the free part of the view when it is opened or re-framed, not after a panel is
  toggled; at 1280 x 720 a tall seed panel (an 11 x 11 row takes about 380 px) can still cover part of the view until
  you fold it with the chevron.
- Insight texts stay decimal in the hex and polynomial number formats; the console log prints some status lines twice;
  the dim ⋮ of the title screen's elided seed grid is faint against the starfield.
- Two GPU timing checks of `bin\mgfe_tests.exe` depend on the GPU being free. On a shared GPU they can report SKIP
  (so a regression that coincided with heavy GPU load would only show as SKIP in that run), and the short-batch check
  can still fail: of three full runs during the final checks, all with another program keeping the GPU busy, the
  first gave 415 passed, 1 failed, 1 skipped (the GPU benchmark for a short batch took as long with the early stop as
  without it, 0.186 s, because each of its runs was slow); the two runs after the clean rebuild passed 417 of 417.
