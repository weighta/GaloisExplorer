# Multi-Galois Field Explorer — Mathematical and Technical Specification

Version 0.3. This document is the single source of truth for the computational engine. Code, tests and the
user interface must follow it. When the code and this document disagree, the document wins until it is
deliberately revised.

Changes in 0.3: literal rows. The default mapping is Direct and the numbers you type are the first row of P_0 as
typed (§2.3); the matrix size follows the number of symbols, at most 16 of them are used (§2.2); the encodings ASCII,
UTF-16 and auto were added (§2.1); a galaxy holds the row only when q is larger than its largest symbol, the others
are hidden (§2.5); rows of constants run the identical chain in every solar system of a galaxy (§2.6); a ring of one
planet is called a fixed point (§3.2); numbers are decimal by default, polynomial codes included (§1.4).

Changes in 0.2: §2.3 Spread fills the coefficient slots coefficient by coefficient (0.1 used element-by-element
order, which made many inputs periodic and singular in every solar system), structural singularity is reported for
every mapping and repaired for Spread; §7.3 decomposed umlauts and more Latin letters; §7.4 structure-aware
baselines for MICRO and runes29, per-period counts for periodic streams, the IoC baseline of the stream's own
alphabet, letter-only placements for single words, and the look-elsewhere rule for *notable*; runes29 words start and
end on rune boundaries.

Every statement carries one of these labels:

| Label | Meaning |
|---|---|
| **[PROVEN]** | A proof is given here or the result is a standard theorem. |
| **[VERIFIED]** | Checked exhaustively or on large samples during the research (reference given). Not a proof. |
| **[OBSERVED]** | Seen in samples. Treat as a hypothesis. |
| **[CONVENTION]** | A definition chosen by this project. Changing it changes results. |
| **[CITED]** | From published literature. |

Research references point to the Python research repository
(`github.com/weighta/Galois-Field-Matrix-Research`, files under `scripts/` and `results/`).

---

## 1. Fields — galaxies

### 1.1 Definition
A **galaxy** is a finite field GF(q), q = p^k, p prime, k ≥ 1.
Supported range: 2 ≤ p < 2^32, 1 ≤ k ≤ 128 (`GF_MAX_K`). Fields of the same size are isomorphic, so a galaxy is
one abstract field. **[PROVEN]**

### 1.2 Representations — solar systems
A **solar system** is one representation of the galaxy's field: a monic irreducible polynomial ("IRR")
f(x) = x^k + f_{k−1}x^{k−1} + … + f_0 over GF(p). The field is GF(p)[x]/(f).
- For k = 1 the representation is the integers mod p. The galaxy has exactly **one** solar system, labelled `x`.
  **[CONVENTION]** (all monic linear polynomials give identical arithmetic).
- All IRRs of one degree give isomorphic fields **[PROVEN]**, but the same input digits mean different abstract
  elements under different IRRs, so chains differ. That is the whole reason solar systems differ.
  **[VERIFIED]** (`gf256_chain.py`: 30 polynomials, different outcomes).

### 1.3 Element encoding **[CONVENTION]** (identical to the research)
An element is the polynomial a_0 + a_1x + … + a_{k−1}x^{k−1}, 0 ≤ a_i < p.
Its **canonical integer** is Σ a_i·p^i (constant term = lowest digit).
- GF(27): 1 = 1, 3 = x, 6 = 2x, 9 = x².
- GF(2^8): bit i is the coefficient of x^i; 0x6D = x⁶+x⁵+x³+x²+1.

### 1.4 Polynomial labels **[CONVENTION]**
- Human form: `x^8 + x^4 + x^3 + x + 1`, `x^3 + 2x + 1` (descending powers, coefficient 1 omitted).
- Integer code: Σ f_i·p^i including the leading term, written in **decimal** by default: `283` (AES; `0x11B` in hex),
  `285` (QR / Reed–Solomon, `0x11D`), `34` for x³ + 2x + 1 over GF(3). Hex is a display option (the number format,
  below): with it, codes of p = 2 are written `0x11B`; codes of odd p stay decimal (a base-p code in hex means nothing).
  Codes that do not fit 64 bits get a hash label `f#1A2B3C4D` in every format. Input accepts both: `283` and `0x11B`.
- Enumeration order: increasing integer code. For p = 2, k = 8 this is 283, 285, 299, … , 505 (0x11B … 0x1F9, 30 of
  them).
- **Number format** of math values (field elements, matrix entries, polynomial codes): decimal (default), hex or
  polynomial — one setting, passed explicitly wherever numbers are written (there is no hidden format state). Counts
  (galaxies, planets, solar systems, q in captions) are written with thousands separators (6,635); math values as plain
  digits (70000), so they can be copied back into an input. Explanatory sentences (insights) are always decimal.

### 1.5 Counting IRRs **[PROVEN]** (Gauss)
N_p(k) = (1/k) Σ_{d | k} μ(d) p^{k/d}. N_2(8) = 30, N_3(3) = 8, N_2(4) = 3, N_2(16) = 4080.
For huge fields the count is reported as log10 N (e.g. GF(3301^40): N ≈ 1.392 × 10^139, log10 N = 139.1438).

### 1.6 Irreducibility test **[PROVEN]** (Rabin)
f of degree k is irreducible over GF(p) iff x^{p^k} ≡ x (mod f) and gcd(x^{p^{k/r}} − x mod f, f) = 1 for every
prime r dividing k.

### 1.7 Arithmetic implementations (engineering)
| Kind | When | Element storage | Multiply | Inverse |
|---|---|---|---|---|
| `GF_PRIME` | k = 1 | 1 limb = residue | 64-bit product mod p | table (p ≤ 2^20) or extended Euclid |
| `GF_TABLE` | k ≥ 2, q ≤ 2^20 | 1 limb = canonical integer | log/antilog tables | table |
| `GF_POLY` | otherwise | k limbs = coefficients | schoolbook + reduction mod f | extended Euclid in GF(p)[x] |

Addition: XOR for p = 2; digit-wise mod p otherwise (Zech logarithms allowed for `GF_TABLE`).
A limb is a `uint32_t`. Products use 64-bit intermediates, so any p < 2^32 is exact.

### 1.8 Subfields and confinement **[PROVEN]**
GF(p^d) ⊆ GF(p^k) iff d | k. The matrix inverse and the entrywise inverse never leave the smallest subfield
containing the current entries (both use only field operations), so **a chain is confined to the subfield
generated by its starting entries.** The subfield degree of an element a is the least d | k with a^{p^d} = a.
The UI must show the confinement degree of every solar system's start. Consequence: with the literal (Direct) row a
number below p is a constant of GF(p) inside GF(p^k) (its canonical integer has no x terms), so a row whose numbers
are all below p — bytes in GF(3301^40), "1,0" in GF(97²) — makes every solar system of the galaxy run the *identical*
GF(p) chain (§2.6). The research mapping Spread (§2.3) turns small numbers into polynomial coefficients instead.

---

## 2. From the input string to a starting matrix

### 2.1 Symbols **[CONVENTION]**
The input text is first turned into a list of non-negative integers (symbols) v_0 … v_{m−1} with an alphabet size B:

| Encoding | Symbols | B |
|---|---|---|
| `auto` (default) | `numbers` when the text holds at least one digit and nothing but ASCII digits, white space and `, ; ( ) [ ] { } \| /`; otherwise `utf8`. `1,0`, `{1,6,3,9,0}`, `[300, 1]` → numbers; `-1`, `1.5`, `0x10`, `E8 B5`, `abc` → UTF-8 (a sign, a decimal point or a hex prefix is never guessed). The resolved encoding is always reported | of the resolved |
| `ascii` | the 7-bit code of each character; characters ≥ U+0080 (and invalid UTF-8 bytes) are skipped, counted and named in the note ("héllo" → 104 108 108 111, 1 skipped: é); none left is an error | 128 |
| `utf8` (alias `bytes`) | UTF-8 bytes of the text ("héllo €" → 104 195 169 108 108 111 32 226 130 172) | 256 |
| `utf16` | UTF-16 code units: U+0000 … U+FFFF is one unit (the code point), U+10000 … U+10FFFF a surrogate pair 0xD800 + ((c − 0x10000) >> 10), 0xDC00 + ((c − 0x10000) & 0x3FF), an invalid UTF-8 byte 65533. Byte order does not matter: the symbols are unit values ("héllo €" → 104 233 108 108 111 32 8364) | 65536 |
| `hex` | hex byte pairs, separators ignored ("E8 B5 FC C2") | 256 |
| `numbers` | integers separated by anything non-digit ("{1,6,3,9,0}"), each ≤ 18446744073709551614 | max(v)+1 |
| `A1Z26` | letters A..Z → 1..26, other characters skipped | 27 |
| `A0Z25` | letters A..Z → 0..25, others skipped | 26 |
| `pythagorean` | A..Z → 1..9 cycling (A=1 … I=9, J=1 … R=9, S=1 … Z=8) | 10 |
| `chaldean` | A1 B2 C3 D4 E5 F8 G3 H5 I1 J1 K2 L3 M4 N5 O7 P8 Q1 R2 S3 T4 U6 V6 W6 X5 Y1 Z7 | 9 |
| `runes` | Gematria Primus rune index 0..28 of runic letters or Latin transliterations (F U TH O R C/K G W H N I J EO P X S/Z T B E M L NG/ING OE D A AE Y IA/IO EA), greedy longest match | 29 |

### 2.2 Matrix size n **[CONVENTION]**
Default **"row length"**: n = clamp(m, 2, 16), which reproduces the research (4 bytes → 4×4, 6 bytes → 6×6,
{1,6,3,9,0} → 5×5). One symbol gives the 2×2 row (v, 0), i.e. v times the identity. A fixed n (2 … 16) is an option.
- **The row is the first n symbols** (the literal row of the default mapping, §2.3): with more than 16 symbols (or
  more than the fixed n) only the first n are used and the rest is ignored, never added in; the largest matrix is
  16×16. Fewer symbols than a fixed n are padded with zeros. The ignored symbols play no part in the fit rule (§2.5).
- A text that gives no symbols has no row. (The engine's API still accepts an empty list: the zero row of the size
  above, n ≥ 2, singular in every field.)

### 2.3 Element mapping (per galaxy) **[CONVENTION]**
- **Direct** (the default: literal rows). φ(v) = the element whose canonical integer is v mod q (q = p^k; if q ≥ 2^64
  then v itself). `folded` is set if any v ≥ q.
  - m ≤ n: row_i = φ(v_i) for i < m, and 0 for i ≥ m (`padded` if m < n).
  - m > n: row_i = Σ_{j ≡ i (mod n)} φ(v_j), field addition (`summed`).
  With the cap of §2.2 (the row is the first n symbols) and the fit rule of §2.5 (only galaxies with q > every symbol
  are shown), Direct never sums and never folds: every entry of P_0 is literally an input integer, in every galaxy that
  holds the row — "1,0" is the identity [1 0 / 0 1] everywhere. Summing and folding remain the engine's API behaviour
  (and the CLI's `--fold`).
- **Research mappings** (Spread, Pack, Auto; Settings > Advanced, CLI `--map`): unchanged from 0.2 and described below.
  They build the elements from the symbols, so P_0 differs from galaxy to galaxy (inside one galaxy the start digits do
  not depend on the IRR); they use every symbol (no cap at n).
- **Spread** (requires k > 1; revised in 0.2). The n·k coefficient slots are written coefficient by coefficient:
  slot j = t·n + i (coefficient t of element i: first the constant terms of all n elements, then their x terms, …)
  receives v_{(j + ⌊j/m⌋) mod m} mod p. The string repeats as needed and each repetition starts one symbol later.
  When m ≥ n·k the first n·k symbols are used once each. `folded` if any used symbol ≥ p.
  Consecutive symbols go to different elements: for m ≥ n every coefficient position holds n different symbols, so
  distinct symbols never give two equal elements. **[PROVEN]** (n consecutive slots inside one repetition get
  consecutive symbol indices; across a repetition boundary the two runs cannot meet because n ≤ m.)
  (Version 0.1 numbered the slots element by element, s = i·k + t. That index pattern repeats every m² slots, so
  element i + d equalled element i whenever d·k ≡ 0 (mod m²) for a proper divisor d of n: E8 B5 FC C2 in
  GF(3301^40) became the periodic row (a, b, a, b), singular in every solar system.)
- **Singular in every solar system.** Let a_{i,t} be coefficient t of element i and C_t(T) = Σ_i a_{i,t} T^i
  (independent of the IRR). If G = gcd(T^n − 1, C_0, …, C_{k−1}) over GF(p) has degree ≥ 1, the start is singular
  under every IRR **[PROVEN]**: the row polynomial is c(T) = Σ_t x^t C_t(T), so G divides both c(T) and T^n − 1, and
  det C(c) = ∏_{ω^n = 1} c(ω) = 0. Every row with a proper period d is such a case ((T^n − 1)/(T^d − 1) divides every
  C_t). Any mapping reports this (`singular`, with a note).
- **Spread repair.** A Spread row with G ≠ 1 is repaired: δ is added to coefficient t of element e for the first
  (e, t, δ) in the order e = 0 … n−1, t = 0 … k−1, δ = 1 … min(p−1, n+1) after which G = 1 (`repaired`, with a
  note). Only short or repetitive inputs need it (m < n, repeated symbols); in an exhaustive check of 8,820 such
  rows over p ∈ {2, 3, 5, 7, 13, 257, 3301} the first coefficient with δ ≤ 2 always sufficed **[VERIFIED]**. If no
  candidate works the row is kept and flagged `singular`. Direct and Pack are never changed.
- **Pack.** c = max(1, ⌊log q / log B⌋) symbols per element; element i is the integer Σ_{t<c} v_{i·c+t}·B^t
  (missing symbols = 0), converted to base-p digits. Symbols beyond n·c are ignored (`note` says how many).
- **Auto** (research; the default before 0.3): Spread if k > 1 and B ≤ p; otherwise Direct (summing when m > n in a
  prime field). Under Auto "1,0" became the row (1, x) = [1 97 / 97 1] in GF(97²) — a ring of 9,408 planets — while
  prime fields showed the identity; that is why the literal Direct row is now the default.

The research inputs are reproduced exactly by Direct with n = string length: bytes in GF(256),
{1,6,3,9,0} in GF(27). The GF(3301^40) work used Spread (`--map spread`).

### 2.4 Circulant **[CONVENTION]** (identical to the research)
C(c)[i][j] = c[(j − i) mod n]: each row is the previous row shifted one place to the right.
Product of circulants: C(a)C(b) = C(d), d_j = Σ_k a_k b_{(j−k) mod n}. Inverses of circulants are circulants. **[PROVEN]**

### 2.5 The fit rule and hidden galaxies **[CONVENTION]**
Let max be the largest symbol of the row (the first n symbols under Direct, §2.2). A galaxy GF(q) **holds the row**
iff q > max — then every symbol is an element of its own, exactly as typed. Under the research mapping Spread with
k ≥ 2 each symbol becomes a coefficient mod p, so the rule there is p > max; Pack and Auto use q > max. A field with
q ≥ 2^64 holds every 64-bit symbol. It is the actual values that decide, not the alphabet: ASCII text in UTF-16 has the
same values as in UTF-8 and keeps GF(256); a code unit ≥ 256 ("€" = 8364) hides it.
- Every galaxy of the range is created whatever the row; those that cannot hold it are **hidden**: not drawn, listed,
  searched, picked or opened (opening one is refused). Positions, indices, listings and layouts never depend on the
  row, so a new row only changes visibility.
- Counts (default universe, q ≤ 65,536: 6,635 galaxies): largest 1 → all 6,635 visible; 255 → 6,566; 300 → 6,556
  (GF(307), GF(311), GF(313), GF(317), GF(331) are the smallest that hold it); 8364 → 5,538; 60000 → 487;
  65535 → 1 (GF(2^16)); ≥ 65,536 → none. **[VERIFIED]** (prime-power enumeration; `mgfe_cli fit`.)
- When no galaxy holds the row, the ways out are a larger range (the smallest power of two above max, up to 2^24), the
  prime field GF(P) with P the smallest prime above max, or GF(2^K) with K the bit length of max (70000: q ≤ 131,072,
  GF(70001), GF(2^17)). Added fields are always added; they are hidden when they cannot hold the row.
- The command-line tool refuses a field that cannot hold the row (exit code 2) unless `--fold` asks for the reduction
  mod q of §2.3.

### 2.6 Identical chains **[PROVEN]**
With Direct and every row symbol < p, every entry of P_0 is a constant of GF(p) inside GF(p^k) (§1.8). The matrix
inverse and the entrywise inverse (also x ↦ x^p and x ↦ x^{−p}, which fix GF(p)) never leave GF(p), GF(p) arithmetic
does not depend on the IRR, and a constant has the same stored digits under every IRR of the galaxy. So every solar
system of the galaxy runs the identical chain, element for element, with the same final hash. The engine computes one
chain and copies it (the estimate counts one chain). The condition is "every symbol < p", not "subfield degree 1":
for entries ≥ p the subfield degree depends on the IRR. **[VERIFIED]** by batch runs over every IRR (tests U9, U16).

---

## 3. Chains — planets

### 3.1 The round **[CONVENTION]**
- I = matrix inverse. E = entrywise inverse with **0 ↦ 0** (x ↦ x^{q−2}).
- Round R = E ∘ I. Planet P_0 = starting circulant; P_r = R(P_{r−1}). The intermediate A_r = I(P_{r−1}) is shown in
  the planet inspector ("inverse") but is not itself a planet. det(A_r) = det(P_{r−1})^{-1}. **[PROVEN]**
- Rule variants (selectable; research section 9):

| Rule | Entrywise step | Notes |
|---|---|---|
| `inverse` (default) | x ↦ x^{-1}, 0 ↦ 0 | all research |
| `inverse-strict` | same, but a round whose inverse contains a 0 entry ends the chain (`BLOCKED_ZERO`) | "strict reading" |
| `frobenius` | x ↦ x^p | period divides 2k (§9.1) |
| `inverse-frobenius` | x ↦ x^{-p} (1/x² when p = 2) | same blocks as `inverse`, loops stretch (§9.2) |

### 3.2 Termination **[CONVENTION]** and the injectivity theorem **[PROVEN]**
- **BLOCKED at round r:** P_r is singular. P_r is stored as the last planet (the *dead planet*, flag `PL_DEAD`,
  determinant 0). "Blocked after r rounds" = r. A singular start is blocked after 0 rounds.
- **LOOP (ring) of length L:** P_L = P_0 for the least L ≥ 1. Planets P_0 … P_{L−1} are stored.
  A ring of length 1 is a **fixed point**: R(P_0) = P_0, one planet. **[PROVEN]** The identity I is one under the rule
  `inverse`: I^{−1} = I and the entrywise inverse keeps 1 and 0, so P_1 = P_0 in every field (it is invertible — its
  own inverse — not singular). So is every scalar matrix λI, λ ≠ 0: its inverse λ^{−1}I goes back to λI entrywise.
  (Under `inverse-strict` the zeros of I^{−1} end the chain; under `frobenius` λI maps to λ^{−p}I.) A row is singular in
  every field when it is all zeros or repeats with a proper period (§2.3), e.g. 1,1.
- **CAPPED:** neither happened within the planet limit.
- Theorem: I and E are bijections on their domains, so R is injective; therefore the first repeated planet is
  always P_0. A chain never enters a cycle that excludes its start, and loop detection only compares with P_0.
  (Fails for non-injective variants such as squaring in odd characteristic; those use full cycle detection.)

### 3.3 Backward chains and roots **[PROVEN]**
R^{-1} = I ∘ E. Walking back from P_0 either returns to P_0 (a loop) or reaches a matrix whose entrywise inverse
is singular: the **root**. A blocked chain is a segment root → … → dead planet. The root plus the polynomial
identify a chain; (J, K) do not (§5.3).

### 3.4 Zero-inversion events **[CONVENTION]**
A round r is a zero-inversion event if A_r has a 0 entry (0 ↦ 0 was used). Flag `PL_ZERO_INV` on P_r.

### 3.5 Symmetries **[PROVEN]**
For every invertible circulant c:
- scaling: R(λc) = λR(c) (λ ≠ 0)
- rotation: R(rot c) = rot^{-1} R(c)
- reflection T (c_j ↦ c_{−j}): R(Tc) = T R(c)
- Frobenius (entrywise a ↦ a^p): commutes with R
- multipliers μ_a (c_j ↦ c_{a·j}, gcd(a, n) = 1): commute with R
Let G be the group generated. **If a chain reaches g·P_0 for some g ∈ G, it is a loop** (the orbit lies in the
finite set G·P_0, on which R^k acts injectively). The engine records the first such round ("symmetric copy").
Examples: GF(27) 5×5 {1,6,3,9,0}: round 38 = 2·rot²(start), loop 380 = 38 × 10 **[VERIFIED]**;
GF(256) 4×4 E8 B5 FC C2 under AES: round 46 = λ·rot²(start), loop 1,380 **[VERIFIED]**.

### 3.6 Ring/block geometry in the universe **[CONVENTION]**
Loops are drawn as closed orbits (rings). Blocked chains are drawn as open arcs that end at the dead planet.

---

## 4. Extrapolations — the three streams

For a chain with planets P_0, P_1, … in order (for loops: one full lap; for blocked chains: including the dead
planet). Each planet contributes a fixed number of field elements; streams are concatenated in planet order.

### 4.1 Matrix Inverse Extrapolation — `ROW` stream **[CONVENTION]**
The top row of each planet (n elements). For circulants the top row determines the matrix.

### 4.2 Macro Determinant Extrapolation — `DET` stream **[CONVENTION]**
det(P_r), one element per planet (the dead planet contributes 0).
- 4×4, characteristic 2: det(C(c)) = (c_0 ⊕ c_1 ⊕ c_2 ⊕ c_3)^4 **[PROVEN]** (t⁴−1 = (t−1)⁴, all eigenvalues equal c(1)).
- Any n: det(λ·rot^s(c)) = λ^n·(−1)^{s(n−1)}·det(c) **[PROVEN]**. Hence if a loop reaches λ·rot^s(P_0) at round k,
  det(P_{j+k}) = λ^n(−1)^{s(n−1)} det(P_j) for all j: the DET stream is blocks of k values, each the previous
  times a constant μ. **[PROVEN]** (E8 B5 FC C2 under AES: k = 46, μ = 0x5C, period 690 **[VERIFIED]**.)
- Rule `frobenius`: det(P_{r+1}) = det(P_r)^{-p}. **[PROVEN]**

### 4.3 Micro Determinant Extrapolation — `MICRO` stream **[CONVENTION]**
All 2×2 minors of each planet: for row pairs (r1 < r2) in lexicographic order, and inside each for column pairs
(c1 < c2) in lexicographic order, m = a[r1][c1]·a[r2][c2] − a[r1][c2]·a[r2][c1].
For n = 4: C(4,2)² = **36** minors per planet; index = 6·rowpair + colpair with pairs ordered
(0,1),(0,2),(0,3),(1,2),(1,3),(2,3). This is the second compound matrix C₂(P) read row by row.
(The user's description mentions "the recursion of the full determinant calculation"; a single Laplace recursion
produces only 12 such 2×2 determinants with repeats, while the stated count of 36 is exactly the set of all 2×2
minors, which is what is implemented.)
Properties **[PROVEN]**: C₂(AB) = C₂(A)C₂(B) (Cauchy–Binet); C₂(A^{-1}) = C₂(A)^{-1}; det C₂(A) = det(A)^{n−1};
Jacobi: each 2×2 minor of A^{-1} equals ± det(A)^{-1} × the complementary 2×2 minor of A (n = 4), no sign in
characteristic 2. Circulant symmetry: the minor with rows (r1,r2), columns (c1,c2) equals the one with all four
indices shifted by 1 mod n.

### 4.4 Traceability **[CONVENTION]**
Every stream position maps to (planet index, slot). For MICRO the slot also maps to (r1, r2, c1, c2).

---

## 5. 4×4 invariants in characteristic 2 (J, K)

### 5.1 Definitions **[CONVENTION]**
For a row c_0 c_1 c_2 c_3 over GF(2^k) with p := c_0 ⊕ c_2 ≠ 0 and q := c_1 ⊕ c_3 ≠ 0:
u = c_0c_2 / p², v = c_1c_3 / q², R = (p/q)², **J = u ⊕ v**, **K = (R + R^{-1})u² + u + J²R^{-1}**.
Undefined (shown as "—") when p = 0 or q = 0, when the characteristic is odd, or when n ≠ 4.

### 5.2 Behaviour
- J never changes along a chain; K changes only at zero-inversion events. **[VERIFIED]** (60 GF(256) runs,
  872,318 + 872,318 half-steps, `gf256_invariants.py`; K changed at 15,258 of 15,259 zero events.)
- Curve: (R² + 1)u² + Ru + J² + KR = 0. The matrix inverse keeps R and swaps the two u-roots; the entrywise inverse
  keeps u and swaps the two R-roots: a QRT-type map. **[VERIFIED]**, mechanism derived in the research README §4.
- Integrability of 4×4 cyclic matrices over ℂ is known. **[CITED]** Anglès d'Auriac, Maillard, Viallet,
  math-ph/0503074. The explicit characteristic-2 formulas above were derived in this research and were not found
  in the literature (only partly read).
- R = 1 ⇔ the row XORs to 0 ⇔ the matrix is singular **[PROVEN]**; a zigzag that lands on R = 1 is blocked.

### 5.3 What J and K identify **[VERIFIED]**
Under AES exactly 131,580 four-byte strings share (J, K) = (4, 225). About 32,768 (J, K) pairs occur. J and K are
a "postcode"; a chain is identified by (polynomial, root) or by any member of a loop.

---

## 6. Other sizes — research notes shown in the app

| Statement | Status |
|---|---|
| 3×3: three rounds return the transpose of the start with rows/columns rescaled (any ring) | [CITED] Iyudu–Shkarin; [VERIFIED] 8,635 GF(256) tests |
| 3×3 circulant loop lengths divide 6·(q−1) | [VERIFIED] GF(256) |
| General 5×5 circulants: degree growth λ = (7+3√5)/2 (chaotic) | [CITED] Anglès d'Auriac et al. |
| General 5×5 over GF(27): no conserved quantity up to degree 8 | [VERIFIED] |
| Symmetric 5×5 (a,b,c,c,b): F = U/Y conserved in every characteristic, U = (a²+bc)(b²+bc+c²) − 3abc(b+c), Y = a(b+c)(b²+c²) − 2bc(a²+bc) | [VERIFIED] GF(27), GF(256), GF(125), GF(101) |
| 6×6 in characteristic 2 is invertible iff the 3×3 circulant of pair sums c_r ⊕ c_{r+3} is; in characteristic 3 iff S_0 ≠ ±S_1 (even/odd position sums) | [PROVEN] / [VERIFIED] |
| Symmetric 6×6 (a,b,c,d,c,b), characteristic 2: H₁ = a/d + d/a and H₂ = (ab+cd)³/[ad(a+c)(b+d)(b+c)²] conserved | [VERIFIED] GF(16), GF(64), GF(256) |
| Symmetric 6×6, characteristic 3: F₃ = ((ad)²+(bc)²+(ad+bc)(ab+cd))/(ab−cd)² conserved | [VERIFIED] GF(27), GF(729) |
| Random general 6×6 over GF(256) loop ≈ 1 in 6,000; general 5×5 ≈ 0.2%; mirror strings ≈ 33–38% | [OBSERVED] |
| Most general 5×5 loops pass through two "bounce points" (E(x) or I(x) a symmetric copy of x) | [OBSERVED] 8 of 13 |

---

## 7. Letters, dictionary search and statistics

### 7.1 Letter mapping **[CONVENTION]**
- `mod26` (default): letter = 'A' + (canonical integer mod 26). Computed by Horner's rule on the base-p digits,
  so no big integers are needed.
- `mod26-a1`: 0 ↦ '.', v ↦ 'A' + ((v − 1) mod 26).
- `runes29`: canonical integer mod 29 → Gematria Primus rune → Latin transliteration (1–3 letters).
  Each output letter keeps a link to its source value.

### 7.2 Streams searched
ROW, DET and MICRO letter streams of a solar system, separately. Words may cross planet boundaries
(the streams are contiguous). Loop streams are cyclic: words may wrap from the last planet to the first.

### 7.3 Dictionary **[CONVENTION]**
English and German word lists in `data/` (UTF-8, one word per line). Normalisation: uppercase; Ä→AE, Ö→OE, Ü→UE,
ß→SS, also in decomposed form (A/O/U followed by the combining diaeresis U+0308); other Latin letters → their base
letters (Latin-1, Latin Extended-A/-B, Latin Extended Additional, the ligatures ﬀ–ﬆ, fullwidth letters; digraph
letters such as ǅ → DZ); other combining marks and non-letters removed. A word containing a letter that has no A–Z
reading (Greek, Cyrillic, CJK, Latin tone or click letters, …) is skipped rather than shortened. Default minimum
word length 4. Users may load further lists (plain lists or hunspell `.dic`). Search uses an Aho–Corasick automaton
(all overlapping occurrences).

### 7.4 Statistics — separating signal from noise
A long random stream contains many short dictionary words by chance. For every search the app reports:
- **Expected accidental hits** E = Σ_w (L − |w| + 1)·Π_i f(w_i) (cyclic: L instead of L − |w| + 1), where f is the
  stream's own letter frequency, broken down by word length. **[PROVEN]** (linearity of expectation under an
  i.i.d. model; the model itself is an approximation.) L − |w| + 1 counts the placements of w; in a stream with
  non-letters (mod26-a1 '.') only windows of letters count, also for the expected count of a single word.
- Observed hits by length, the Poisson tail P(X ≥ observed | E), and a shuffle baseline (mean ± sd of hits after
  random permutations of the stream's independent units). The units are the letters, except where the i.i.d. model
  is known to be wrong **[PROVEN]** structure, **[VERIFIED]** effect:
  - MICRO: the C(n,2)² minors of a circulant are only a few distinct polynomials (n = 4: 8 up to sign; §4.3), so
    within a planet letters are forced equal (characteristic 2) or tied by negation. The shuffle permutes whole
    classes of equal minors across planets (random streams have about 9 % fewer hits than E for n = 4).
  - runes29: transliterations are fixed digraphs and never K, Q, V, Z, and a runic reader takes whole runes: a word
    counts only if it starts and ends on rune boundaries (the runes OE D EA read OEDEA, never OEDE). The hits, E (its
    placements are the rune-aligned windows) and the baseline use only such words. The shuffle permutes whole runes
    (random rune streams have about 31 % fewer hits than E; about 40 % of the letter-level matches cut a rune;
    1,000 random streams of 4,000 runes).
  - A loop whose stream repeats exactly R times per lap (a symmetric copy with λ² = 1, §3.5; the DET blocks of
    §4.2) contains every word R times: counts are judged per period, and the shuffle acts on one period.
  For MICRO and runes29 the verdict compares the observed count with the mean of that baseline, not with E.
  Streams of different chains also scatter around any such baseline by a few percent more than its shuffles do (a
  chain's planets share its invariants, §5): over 300 random GF(256) 4×4 starts 2 % (ROW), 9 % (DET), 3.4 % (MICRO)
  of the mean **[OBSERVED]**. Verdicts add this spread to the variance; then about 5 % of random starts get any
  verdict other than "consistent with chance" (without it, 15 % of the MICRO loops did).
- Index of coincidence, compared with the IoC of uniformly random values under the stream's own letter mapping
  (≈ 0.0385 for mod26 over a large field, 1/13 for mod26 over GF(13), ≈ 0.063 for runes29); the language values
  (English ≈ 0.066, German ≈ 0.076) are used only when that baseline is ≈ 0.0385. χ² against English and German
  letter frequencies, and the best Caesar shift for each language.
- A word is flagged *notable* only if its length is at least 6 or its expected count is below 0.01. Implemented
  with the look-elsewhere effect: the expected number of accidental hits of *any* dictionary word of that length in
  the stream is below 0.01 (this implies the per-word condition).
- Verdicts on small counts (fewer than 5 hits per period, observed or expected) use the Poisson tails only.
Word hits are experimental search results, never evidence of an intended message by themselves.

### 7.5 Numerology **[CONVENTION]**, interpretive
Pythagorean, Chaldean and simple (A1Z26) sums, digital roots, master numbers 11/22/33 and traditional keywords.
The app labels all numerology output as interpretive.

---

## 8. Scale, sampling and the GPU

### 8.1 Default universe **[CONVENTION]**
"Explode" creates galaxies for every prime power q = p^k ≤ 2^16 (6,635 fields) plus any user-added fields
(e.g. GF(3301^40)). Nothing heavy is computed until a galaxy is opened. Every q ≤ max_q is created; those that cannot
hold the row are hidden (§2.5), and a new row changes only which ones are shown.

### 8.2 Solar systems per galaxy
- If N_p(k) ≤ the enumeration limit (default 4,096): all IRRs, in increasing code order.
- Otherwise a deterministic sample (seeded random monic polynomials passing Rabin's test), clearly labelled
  "sampled s of N".

### 8.3 Planet limit
Default 200,000 planets per solar system (lower for huge fields; memory is n·w·4 bytes per planet). A chain that
reaches the limit is CAPPED and labelled "unterminated within limit".

### 8.4 Estimates
Before computing a galaxy the app shows: number of IRRs (exact or log10), the number to be computed, planet limit,
expected rounds before a block where known (probability a random circulant is singular), memory, and a time
estimate from **measured** throughput (a short benchmark), labelled as an estimate.
- A galaxy whose row runs identical chains (§2.6) counts one chain.
- The estimate of a row that is not applied yet (a draft being typed) counts every listed solar system — whatever the
  applied row has computed already — and never measures: it uses a rate measured earlier or the cost model. No
  measurement runs while jobs (also jobs being cancelled) still use the cores or the GPU.

### 8.5 GPU
CUDA backend in `mgfe_cuda.dll`, loaded at runtime; CPU multi-threaded fallback with identical results.
Parallelism is across solar systems (one chain per thread); a single chain is sequential by nature.
Every GPU result can be cross-checked against the CPU reference (`mgfe_cli batch --validate`).

---

## 9. Variant rules **[PROVEN]**

### 9.1 Frobenius rule (entrywise x ↦ x^p)
Frobenius commutes with I, so two rounds equal x ↦ x^{p²} entrywise and 2k rounds return to the start. In GF(256)
every invertible start returns within 8 rounds; exactly 8 unless all entries lie in GF(16) (4), GF(4) (1 or 2).
Counts per polynomial for 4×4: 4,278,128,640 / 61,248 / 168 / 24 starts with 8 / 4 / 2 / 1 rounds;
16,777,216 singular. **[VERIFIED]** exhaustively on GF(16)-valued starts.

### 9.2 Inverse-Frobenius rule (x ↦ x^{-p})
Round r equals the `inverse`-rule round r with every entry raised to p^r. Same blocked rounds; a loop of length L
becomes lcm(L, ord) where ord is the order of the Frobenius on the start (8 for generic GF(256) starts).
**[VERIFIED]** (E8 B5 FC C2: AES 1,380 → 2,760).

---

## 10. Visual mapping **[CONVENTION]**

Every visual property is computed from documented numbers. Values are normalised to [0, 1] before use.

| Object | Property | Source |
|---|---|---|
| Galaxy | position | characteristic p sets the direction (its place on the hue wheel); subfield inclusions GF(p^d) ⊂ GF(p^k) drawn as faint filaments. Two layouts, switchable at run time (key L, Settings, script `layout`, `--layout`); a switch changes nothing but the positions and never freezes the app (the galaxies are placed on a worker: about 2.5 ms for the default universe, 0.9 s for clusters and 2.3-3.1 s for the wheel with the 1,078,555 galaxies of q ≤ 2^24 in hidden runs; APP.md 1.3 and 5). **Clusters** (the default): the fields of one p form a cluster; its centre lies in p's direction (golden-angle azimuth and a plastic-number polar sequence over the prime index i of p) at about 1,200 · √i units, pushed outward until it clears the other clusters, and inside it GF(p), GF(p²), … lie on a small outward spiral by k. Here the distance from the centre grows with the prime index of p, not with log q: p = 2 sits at the centre, the extension fields of the small primes form the core and the prime fields fill a ball around it (radius about 97,500 units); the filaments stay inside the clusters. **Colour wheel**: the literal reading, log q sets the distance from the centre: one straight ray per p (azimuth = the hue-wheel angle of p, elevation within ±0.3 rad: a thick disk), distance S · ln q units up to the default range (log-compressed beyond it for added giant fields), S = 2,400 for a universe of q ≤ 65,536 (the default) and 2,400 · (max_q / 65,536)^(1/3) for a larger one, so its rim is about as dense as the default rim (with S fixed at 2,400 the rim of a larger universe piles up into a dense crust that is slow to pack: a standalone copy of the packing code took 2.4 s at max_q 2^18), so GF(p), GF(p²), … lie evenly spaced on the ray and the filaments run along it; the prime fields form the rim (a colour wheel that reads as a torus from afar); a galaxy that would overlap another moves slightly in elevation/azimuth, its distance kept exact. In both layouts galaxies never overlap: (sum of radii) × 1.12 + 4 apart, or × 1.04 + 24 between default galaxies of different clusters (checked by the script command `layoutcheck`) |
| Galaxy | visibility | a galaxy that cannot hold the row (§2.5) is hidden: it fades out (0.25 s) and is not drawn, picked or labelled; its place does not change (positions never depend on the row). The universe overview frames the galaxies that hold the row: the core of extension fields while at least a quarter of them are visible, else every visible galaxy |
| Galaxy | size | proportional to log(q), clamped |
| Galaxy | colour | hue from log p; saturation from k |
| Galaxy | arms | number of spiral arms = min(k, 6) |
| Solar system | star colour | ring (loop) = blue-white, blocked = orange-red, capped = violet, not computed = grey |
| Solar system | star size | log of the planet count |
| Planet | position | on its orbit by chain index (ring = closed, blocked = open arc ending at the dead planet). Implemented: a ring of fewer than 400 planets is one circle, a longer one a closed torus coil; an open chain (blocked, capped) is a spiral from the start outward to its last planet, logarithmic up to 20,000 planets (each turn about 1.76 times as wide as the one inside it, so a few hundred planets make about two widening turns and never look like nested closed orbits), Archimedean with widening turns beyond (a dense disc whose end is the outermost point) |
| Planet | base hue | circular mean of the ROW stream values: mean of angles 2π·v_i/q over the top row |
| Planet | size | multiplicative order of det(P) relative to q−1 when computable, else canonical det mod 997 / 997 |
| Planet | atmosphere | MICRO diversity, ranked within the solar system: key = number of distinct MICRO values (at most the circulant's classes of tied minors, 8 for 4×4 in characteristic 2) + 0.999 · the circular spread of the minors (1 − mean resultant length of the angles 2π·m/q); atmosphere = the key's mid-rank quantile among the planets with MICRO detail (0 = least diverse, 1 = most; equal keys share a value). The raw ratio distinct / C(n,2)² barely moved (7 or 8 of 36 on every planet of a 4×4 chain); the quantile uses the whole range: clear skies on the least diverse 40 %, then denser clouds, fewer visible craters and a brighter rim |
| Planet | bands | MICRO zero count and the four smallest MICRO values (mod 64) seed the band pattern: a 32-bit hash of them gives band[0..3] uniform on [0, 1); band[0] > 2/3 makes a banded giant (a third of the worlds), band[3] > 3/4 polar caps (a quarter of the rocky ones); band frequency, phase, sea level and storms follow the other components |
| Planet | rings | present if the round that produced the planet inverted a 0 (zero-inversion event) |
| Planet | moon | symmetric copy of the start; root; first planet |
| Planet | label | `#0 start`; a ring of one planet reads `#0 start · P_1 = P_0` (a fixed point, §3.2) |
| Planet | dead | black, cracked surface: the singular planet that blocks the chain |
| Planet | glow | gold if it contributes letters to a selected dictionary hit |

Level of detail: far = one point, middle = shaded sphere with hue, near = procedural surface from MICRO data,
selected = full inspector.

---

## 11. Reference test fixtures (must pass)

The fixtures are written as in the research: polynomial codes and byte values in hex. They hold under the 0.3 defaults
with the hex encoding (`--enc hex`; `--fmt hex` prints them as written here, the decimal default prints 283 for 0x11B
and 232 181 252 194 for E8 B5 FC C2). The GF(3301^40) results of the research used `--map spread`.

**Literal rows (0.3)** — "1,0" (auto → numbers, n = 2, Direct) is the identity and a fixed point (loop 1, one planet)
in GF(2), GF(97), GF(97²) under x²+8x+23 and x²+5x+69, and GF(2^8) under 283; "1,1" is blocked after 0 rounds; in
GF(97²) under x²+5x+69, "1,2" rings in 8 and "300,1" in 1,176; in GF(307), "300,1" rings in 612. Under Spread, "1,0" in
GF(97²) is [1 97 / 97 1], a ring of 9,408 under x²+8x+23.

GF(256), 4×4 circulants, inverse rule, all 30 polynomials, "blocked after r" / "loop L":

**E8 B5 FC C2** — 0x11B loop 1380; 0x11D loop 100470; 0x12B loop 4760; 0x12D blocked 106; 0x139 blocked 37;
0x13F blocked 101; 0x14D blocked 67; 0x15F loop 5406; 0x163 blocked 6; 0x165 loop 23460; 0x169 blocked 33;
0x171 blocked 363; 0x177 loop 19210; 0x17B blocked 171; 0x187 blocked 44; 0x18B loop 68850; 0x18D blocked 31;
0x19F blocked 229; 0x1A3 blocked 40; 0x1A9 loop 120; 0x1B1 loop 6426; 0x1BD blocked 115; 0x1C3 loop 22440;
0x1CF loop 22950; 0x1D7 blocked 196; 0x1DD blocked 105; 0x1E7 blocked 236; 0x1F3 loop 79050; 0x1F5 loop 68850;
0x1F9 loop 1955. DET stream under AES begins 35 52 9A 76 8F 22 63 B8; under 0x163 it is exactly
F4 CE 3F 34 27 90 00.

**6D 84 66 67** and **FC C2 30 C5** — the table in the research README §3 (e.g. AES: blocked 239 / loop 60;
0x1E7: loop 204000 / blocked 227). FC C2 30 C5 under AES: round 1 inverse [76, 182, 56, 198], entrywise
[84, 120, 242, 228]; round 30 = [48, 197, 252, 194].

**6×6 E8 B5 FC C2 30 C5** — AES blocked 44; 0x163 blocked 1; 0x1BD blocked 291; 0x177 blocked 252.

**GF(27), 5×5 {1,6,3,9,0}** — x³+2x+1, x³+x²+2, x³+2x+2, x³+2x²+1: loop 380; x³+x²+x+2, x³+x²+2x+1: blocked 20;
x³+2x²+x+1, x³+2x²+2x+2: blocked 15. Under x³+2x+1, round 38 = 2·rot²(start).

**GF(16), 5×5 {1,6,3,9,0}** — x⁴+x+1: round 1 inverse [6,6,10,0,14], entrywise [7,7,12,0,3], blocked 1;
x⁴+x³+1: blocked 1; x⁴+x³+x²+x+1: blocked 0.

**Frobenius rule** — E8 B5 FC C2: loop 8 under all 30 GF(256) polynomials.
**Inverse-Frobenius rule** — E8 B5 FC C2 AES: loop 2760; 0x163 blocked 6.
**AES field** — 0x63² = 0xC2, 0xC2² = 0x35, 0x53 · 0xCA = 0x01.
