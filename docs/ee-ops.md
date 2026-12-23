# EE runtime helpers (part D)

The R5900 semantics lifted code calls (`qilin::rt::ee::<op>`), all header-only and inline:

| Header | Contents |
|---|---|
| `runtime/include/qilin/rt/vu_float.hpp` | the PS2 float model (`qilin::rt::vuf`), shared by the FPU, COP2 macro mode and **part E's VU microcode runtime** |
| `runtime/include/qilin/rt/ee_muldiv.hpp` | mult/multu/div/divu/madd/maddu, the pipeline-1 forms, hi/lo moves |
| `runtime/include/qilin/rt/ee_mmi.hpp` | every MMI instruction, the SA register, qfsrv |
| `runtime/include/qilin/rt/ee_fpu.hpp` | COP1 |
| `runtime/include/qilin/rt/ee_cop2.hpp` | VU0 macro mode (upper and lower ops), cfc2/ctc2/qmfc2/qmtc2, vcallms(r) |

`qilin_rt` (STATIC, `cmake/parts/20-runtime.cmake`) holds `runtime/src/ee.cpp` (`misaligned`) and links `qilin_report` (00-base) for `rt::fatal`; it adds `-ffp-contract=off` PUBLIC for GCC/Clang.

## Names and signatures (the lifter's contract)

Helper name = the mnemonic with `.` replaced by `_` (`add.s` → `add_s`, `pmfhl.lw` → `pmfhl_lw`, `c.eq.s` → `c_eq_s`); broadcast forms drop the field letter and add `bc` (`vaddx`/`vaddy`/... → `vaddbc(..., bc)`, `vmaddax` → `vmaddabc`, `vmaxx` → `vmaxbc`, `vminix` → `vminibc`). Arguments are register **indices** (`unsigned`), after `Cpu& c`. This matches what `recomp/src/ee_lift.cpp` emits today (checked against `QILIN_EE_OPS`: every op it routes to a helper exists).

| Group | Signature |
|---|---|
| mult, multu, madd, maddu, mult1, multu1, madd1, maddu1 | `(c, rd, rs, rt)` (rd = 0: lo/hi only) |
| div, divu, div1, divu1, pdivw, pdivuw, pdivbw | `(c, rs, rt)` |
| mfhi, mflo, mfhi1, mflo1, mfsa, pmfhi, pmflo, pmfhl_{lw,uw,slw,lh,sh} | `(c, rd)` |
| mthi, mtlo, mthi1, mtlo1, mtsa, pmthi, pmtlo, pmthl_lw | `(c, rs)` |
| mtsab, mtsah | `(c, rs, imm)` |
| MMI three-operand (padd*, psub*, pcgt*, pceq*, pmax*, pmin*, pand/por/pxor/pnor, padsbh, pext[lu][whb], ppac[whb], pcpyld/ud, pinth, pinteh, psllvw/psrlvw/psravw, pmult*/pmadd*/pmsub*/phmadh/phmsbh, qfsrv) | `(c, rd, rs, rt)` (also the variable shifts: rs holds the amounts) |
| pabsw, pabsh, pext5, ppac5, pcpyh, pexeh, pexch, prevh, pexew, pexcw, prot3w | `(c, rd, rt)` |
| plzcw | `(c, rd, rs)` |
| psllh, psrlh, psrah, psllw, psrlw, psraw | `(c, rd, rt, sa)` |
| add_s sub_s mul_s div_s madd_s msub_s max_s min_s rsqrt_s | `(c, fd, fs, ft)` |
| adda_s suba_s mula_s madda_s msuba_s c_eq_s c_lt_s c_le_s | `(c, fs, ft)`; `c_f_s(c)` |
| sqrt_s | `(c, fd, ft)` |
| abs_s neg_s mov_s cvt_s_w cvt_w_s | `(c, fd, fs)` |
| mfc1, mtc1 | `(c, rt, fs)`; `uint32_t cfc1(c, fs)`, `ctc1(c, fs, value)`; `bool fpu_cond(c)` for bc1t/f |
| v{add,sub,mul,madd,msub} | `(c, dest, fd, fs, ft)`; `…bc(c, dest, fd, fs, ft, bc)`; `…q`/`…i(c, dest, fd, fs)` |
| v{add,sub,mul,madd,msub}a | `(c, dest, fs, ft)`; `…abc(c, dest, fs, ft, bc)`; `…aq`/`…ai(c, dest, fs)` |
| vmax, vmini / vmaxbc, vminibc / vmaxi, vminii | `(c, dest, fd, fs, ft)` / `(…, bc)` / `(c, dest, fd, fs)` |
| vabs, vftoi{0,4,12,15}, vitof{0,4,12,15}, vmove, vmr32 | `(c, dest, ft, fs)` |
| vopmula `(c, fs, ft)`, vopmsub `(c, fd, fs, ft)`, vclip `(c, fs, ft)`, vnop/vwaitq `(c)` | |
| vdiv, vrsqrt `(c, fs, fsf, ft, ftf)`; vsqrt `(c, ft, ftf)` | |
| viadd visub viand vior `(c, id, is, it)`; viaddi `(c, it, is, int32_t imm5)` | |
| vmfir `(c, dest, ft, is)`; vmtir `(c, it, fs, fsf)` | |
| vlqi, vlqd `(c, dest, ft, is)`; vsqi, vsqd `(c, dest, fs, it)`; vilwr, viswr `(c, dest, it, is)` | |
| vrinit, vrxor `(c, fs, fsf)`; vrget, vrnext `(c, dest, ft)` | |
| qmfc2, qmtc2 `(c, rt, fd)`; `uint32_t cfc2(c, rd)`; `ctc2(c, rd, value)`; `vcallms(c, start)`; `vcallmsr(c)` | |

`dest` is the 4-bit mask in encoding order (x = 8, y = 4, z = 2, w = 1); `bc`, `fsf`, `ftf` are 0 = x … 3 = w.
Writes to gpr 0, vf0 and vi0 are dropped inside the helpers (hi/lo, flags and memory are still updated).

## Integer semantics

Sources: the R5900 (EE Core) instruction set as publicly documented (Sony's *EE Core Instruction Set Manual* descriptions, MIPS III for the base), binutils' R5900 opcode table as a tool for encodings. Nothing from emulators.

- **mult/multu/madd/maddu (+1 forms)**: 32×32 → 64; lo and hi get the low/high 32 bits, each sign-extended to 64 (also for the unsigned forms). madd adds to `hi[31:0]:lo[31:0]`. rd gets lo (low 64 bits of rd only, as every non-MMI op). The 1 forms use `lo.d[1]`/`hi.d[1]`.
- **div**: lo = quotient, hi = remainder (C truncating division), sign-extended. **Divide by zero**: lo = −1 if rs ≥ 0, +1 if rs < 0; hi = rs. **INT_MIN / −1**: lo = INT_MIN, hi = 0. **divu by zero**: lo = 0xFFFFFFFF (sign-extended: −1), hi = rs. These are the values the R5900's divider produces (the MIPS architecture leaves them undefined); the same rules apply to pdivw/pdivuw (words 0 and 2) and pdivbw.
- **No dmult/dmultu/ddiv/ddivu**: the R5900 does not implement them (reserved instruction); nothing is provided and the decoder treats them as invalid.
- 64-bit shifts and arithmetic need no helper (the lifter emits them inline).
- **MMI** (all lanes little-endian, element 0 lowest):
  - padd/psub w/h/b wrap; `s` forms saturate signed, `u` forms saturate unsigned (psubu* clamp at 0). pcgt signed `>`, pceq: all ones / zero. pmax/pmin signed. pabsw/pabsh saturate (−2^31 → 0x7FFFFFFF, −32768 → 0x7FFF). padsbh: halves 0–3 = rs − rt, 4–7 = rs + rt.
  - plzcw: for words 0 and 1 of rs, the number of bits after bit 31 equal to bit 31 (0..31), to rd words 0, 1.
  - pextlw: rd = {rt.w0, rs.w0, rt.w1, rs.w1} (element 0 first); pextuw the same with words 2, 3; pextl/uh, pextl/ub interleave halfwords/bytes the same way (rt even, rs odd). ppacw: {rt.w0, rt.w2, rs.w0, rs.w2}; ppach/ppacb take the even elements of rt then of rs.
  - pext5: each word's 1-5-5-5 colour (bits 4:0, 9:5, 14:10, 15) → bytes 0, 1, 2 bits 7:3 and bit 31. ppac5 the reverse (bits 7:3 of bytes 0–2 and bit 31).
  - pcpyld: {rt.d0, rs.d0}; pcpyud: {rs.d1, rt.d1}; pcpyh: rt.h0 ×4, rt.h4 ×4. pinth: rd.h[2i] = rt.h[i], rd.h[2i+1] = rs.h[i+4]. pinteh: rd.h[2i] = rt.h[2i], rd.h[2i+1] = rs.h[2i].
  - pexeh swaps h0↔h2 (and h4↔h6); pexch h1↔h2 (h5↔h6); prevh reverses each doubleword's halves; pexew w0↔w2; pexcw w1↔w2; prot3w: {w1, w2, w0, w3}.
  - psll/psrl/psra h (sa & 15), w (sa & 31). psllvw/psrlvw/psravw: words 0 and 2 of rt shifted by the low 5 bits of rs's words 0 and 2, each result sign-extended to 64 bits into rd's doublewords.
  - pmultw/pmaddw/pmsubw/pmultuw/pmadduw: words 0 and 2, 64-bit product (± `hi.w[2i]:lo.w[2i]`), whole result to rd.d[i], split into lo.d[i]/hi.d[i] sign-extended.
  - pmulth/pmaddh/pmsubh: the 8 halfword products go to lo.w0, lo.w1, hi.w0, hi.w1, lo.w2, lo.w3, hi.w2, hi.w3 (added to / subtracted from them for madd/msub); rd = {lo.w0, hi.w0, lo.w2, hi.w2}. phmadh/phmsbh: pair sums (h1·h1 + h0·h0; msb: odd − even) to lo.w0, hi.w0, lo.w2, hi.w2 and rd; **lo/hi words 1 and 3 are left unchanged** (the manual calls them undefined; to be checked on hardware).
  - pmfhl.lw {lo.w0, hi.w0, lo.w2, hi.w2}; .uw {lo.w1, hi.w1, lo.w3, hi.w3}; .slw: `hi.w[2i]:lo.w[2i]` saturated to 32 bits, sign-extended into rd.d[i]; .lh {lo.h0, lo.h2, hi.h0, hi.h2, lo.h4, lo.h6, hi.h4, hi.h6}; .sh: lo.w0, lo.w1, hi.w0, hi.w1, lo.w2, lo.w3, hi.w2, hi.w3 each saturated to 16 bits. pmthl.lw: lo.w0 = rs.w0, hi.w0 = rs.w1, lo.w2 = rs.w2, hi.w2 = rs.w3.
  - **SA**: kept as a bit count (0..127). mtsab: ((rs ^ imm) & 15) · 8; mtsah: ((rs ^ imm) & 7) · 16; mtsa copies rs & 127; mfsa returns it. qfsrv: rd = low 128 bits of (rs:rt) >> SA. (The hardware's internal encoding of SA is not observable except through mfsa→mtsa round trips, which this keeps.)

## Float model (`vu_float.hpp`)

The EE FPU and the VUs share one non-IEEE single format. All of it is done in **integer arithmetic**: no host float operation, so rounding modes, FTZ/DAZ, contraction into fma, x87 excess precision and compile-time folding cannot change a bit, and it is identical on x86-64 and ARM64. (The one host float use is `std::sqrt` on a double as a first guess for an integer square root, corrected exactly in integers.)

| Rule | Choice | Source / confidence |
|---|---|---|
| Exponent 255 | An ordinary exponent: no Inf/NaN; values up to 2^128·(2 − 2^−23) | EE Core manual (FPU: "no Inf/NaN"); well established |
| Denormal operands | Treated as zero of their sign | EE Core manual; well established |
| Rounding | Truncation (toward zero) for add, sub, mul, div, sqrt and the conversions | EE Core manual: the FPU rounds toward zero only |
| Add/sub alignment | Smaller operand shifted to the larger's ulp, **shifted-out bits discarded** (no guard/sticky), then exact add, normalize, truncate | Chosen: hardware without guard bits. Differs from "exact then truncate" only for subtraction with alignment loss (e.g. 1.0 − tiny = 1.0, not the value below). **Unverified on hardware** |
| Exact zero from add/sub | +0 (−0 only for (−0) + (−0)) | IEEE round-to-zero convention; unverified |
| Overflow | ±0x7FFFFFFF (exponent 255, mantissa all ones), O flag | **Note:** the brief said 0x7F7FFFFF; the EE Core manual's Fmax is exponent 255 with a full mantissa, i.e. 0x7FFFFFFF (0x7F7FFFFF is an artefact of emulating on IEEE hosts). One constant (`vuf::kMax`) if this must change |
| Underflow | ±0 (sign of the exact result), U flag | EE Core manual |
| Multiply | Exact 48-bit product truncated | Truncation rule. The real multiplier is known to differ by 1 ulp in rare cases; not modeled (no public description) |
| Divide | Truncated quotient; x/0 → ±kMax (sign xor) with D; 0/0 → ±kMax with I; 0/x → ±0 | EE Core manual (D/I) |
| sqrt | sqrt(\|x\|) truncated; x < 0 sets I; sqrt(±0) = +0 | EE Core manual (uses \|x\|); sign of sqrt(−0) unverified |
| rsqrt | fs / sqrt(\|ft\|), each step truncated (two roundings); I if ft < 0; D if ft = 0 (I if fs = 0 too) | Two-step truncation is a choice; unverified |
| madd/msub (FPU and VU) | Product truncated/clamped first, then the add. FPU: O/U from either step. VU (macro and micro mode alike): O from either step, U from the sum only (an underflowed product is a zero added; the sum is the accumulator) | Choice (hardware is two-step); unverified in corner cases. The two VU modes disagreed on U until 2026-12 |
| cvt.w.s / vftoiN | value · 2^N truncated toward zero; ≥ 2^31 → 0x7FFFFFFF, ≤ −2^31 → 0x80000000; denormal → 0 | EE Core manual (saturation) |
| cvt.s.w / vitofN | int · 2^−N, truncated to 24 bits (toward zero) | EE has only round-to-zero; ints ≥ 2^24 lose low bits by truncation |
| max/min (FPU, VU) | Compare the raw bits as sign-magnitude integers (−0 < +0, denormals compared as they are), return one operand's bits unchanged | Hardware compares bit patterns; ties are identical bits |
| Compares, vclip | Numeric: denormals are zero, +0 == −0, exponent 255 is a number | |

### FPU flags (FCR31)

C bit 23; I 17, D 16, O 15, U 14; sticky SI 6, SD 5, SO 4, SU 3. add/sub/mul/adda/suba/mula/madd/msub/madda/msuba clear O and U, then set O/SO, U/SU from the result. div/sqrt/rsqrt clear I, D, O, U and set them (and the sticky copies) from the result. abs/neg/max/min clear O and U (manual); mov changes nothing; compares only C; conversions no flag. cfc1 $0 returns 0x00002E00 (implementation 0x2E, revision 0: **unverified**); other control registers are `rt::fatal`.

### VU (COP2 macro mode)

Same float core. MAC flag (16 bits): for each field written, Z (bits 3..0 = x..w), S (7..4), U (11..8), O (15..12); fields not in `dest` read 0. Z when the result's magnitude bits are zero, S from the result's sign bit (so −0 sets S and Z), U/O from the clamp. Status: Z 0, S 1, U 2, O 3 = OR of the MAC groups (replaced by every flag-setting upper op), I 4, D 5 (from div/sqrt/rsqrt only, replaced by each), sticky ZS..DS at 6..11 (ORed). vmax/vmini/vabs/vftoi/vitof/moves set no flags. vdiv/vsqrt/vrsqrt: Q = the result; they set only I/D in the status (not O/U).

- vopmula: acc.xyz = fs.yzx · ft.zxy; vopmsub: fd.xyz = acc.xyz − fs.yzx · ft.zxy (w untouched; MAC over xyz).
- vclip: bits +x, −x, +y, −y, +z, −z (bit 0..5) for fs.xyz > |ft.w| / < −|ft.w|, shifted into the 24-bit clip flag (CF = (CF << 6 | new) & 0xFFFFFF).
- VU0 data memory is reached through the bus at 0x11004000 + (vi & 0xFF)·16 (4 KiB, wraps). vlqi/vsqi post-increment, vlqd/vsqd pre-decrement (address vi − 1, also for vi0 which stays 0). vilwr: it = low 16 bits of the first field in `dest`; viswr: each field in `dest` = it zero-extended. Stores read-modify-write the quadword.
- R: vrinit R = 0x3F800000 | (fs.fsf & 0x7FFFFF); vrxor R = 0x3F800000 | ((R ^ fs.fsf) & 0x7FFFFF); vrnext: 23-bit LFSR, new bit = bit 22 ^ bit 4, shifted in at bit 0 (public description, **unverified** polynomial); vrget writes R to the fields.
- cfc2/ctc2: 0–15 vi; 16 status (ctc2 writes only the sticky bits 6–11); 17 MAC (read only, write ignored); 18 clip (24 bits); 20 R; 21 I; 22 Q; 27 CMSAR0 (kept in `cop2::g_cmsar0`, used by vcallmsr); 28 FBRST (reads 0, writes ignored: VU0 is idle between calls); 29 VPU-STAT (cfc2 only: reads 0, VU0 is never busy because vcallms runs the translated program to its end). Anything else is `rt::fatal`.
- vwaitq is a no-op (Q is computed at once). vcallms/vcallmsr call `Bus::vu0_callms`.

### For part E (VU microcode runtime)

Use `qilin::rt::vuf` from `vu_float.hpp` for every VU float operation: `add`, `sub`, `mul` return `Res{v, flags}` (`kO`, `kU`); `div`, `sqrt`, `rsqrt` also give `kD`/`kI`; `to_int(x, frac)`, `from_int(i, frac)` for ftoi/itof; `max`/`min` (bit order); `num_key` for clip-style compares. MAC/status bit packing is in `ee_cop2.hpp` (`cop2::mac_bits`, `set_mac`, `set_div`) — copy the rules (above) or include it. madd/msub: product first, then add; the product's O carried into the sum, its U not (as `cop2::arith` and `vu_ops.hpp`). Micro mode's extras (P register, EFU ops: eatan/eexp/esin/esqrt/ersqrt/elength/...) are not here: if E needs them on this model, ask and they go into `vu_float.hpp`.

## Verification: `qilin_ee_difftest` (ctest `ee_difftest`)

`recomp/tests/ee_difftest/ref.cpp` is a reference interpreter written from this document, not from the helpers: integer ops on generic lane accessors, float ops in host doubles where every step is exact (see its header comment: add aligns on the ulp grid in doubles, products of 24-bit mantissas are exact, div/sqrt are rounded by the host and corrected with an exact back-multiplication). It includes only `ee.hpp`. `run.cpp` runs each of the **225 helpers** on random states biased to the edges (float specials: ±0, denormals, 0x7F800000, 0x7FFFFFFF, 0x7F7FFFFF, powers of two, values one ulp apart, opposite signs for cancellation, exponents near 0 and 255; integer extremes; registers 0..3 often, so aliasing and the zero register come up) and compares the whole Cpu state, VU0 memory and CMSAR0.

- ctest runs 2,000 cases per op: 450,000 cases, 0 mismatches (MSVC Release, ~7 s).
- Also run: 20,000 per op (4,500,000 cases) with two seeds, MSVC and zig Clang -O2: 0 mismatches.
- The test found two faults while being written (both in the reference's div/sqrt truncation), so it bites.
- Built warning-free with MSVC /W4 /WX and zig Clang (x86_64-linux-gnu, aarch64-macos) -Wall -Wextra -Wpedantic -Wshadow -Werror. Not built with GCC (none here).

What this does **not** verify: agreement with the hardware. The open points marked "unverified" above (add/sub alignment, multiplier 1-ulp cases, rsqrt two-step, sqrt(−0), madd corner cases, FCR0 value, LFSR polynomial, phmadh's odd lo/hi words) need a hardware test or a trustworthy hardware description.
