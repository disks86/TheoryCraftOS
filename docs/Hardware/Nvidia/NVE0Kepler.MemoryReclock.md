# NVE0 Kepler: memory reclock (GDDR5 and DDR3)

Companion of [NVE0Kepler.md](NVE0Kepler.md), section 15.3. It gives the whole memory-clock change that the Linux driver performs on
every Kepler chip (the gk104 RAM code is used by GK104 to GK208B), step by step and with every condition, plus the VBIOS inputs it
reads and what NVIDIA's published table specifications say about those inputs.

Sources:

- Linux `drivers/gpu/drm/nouveau/nvkm/subdev/fb/ramgk104.c`, `ramfuc.h`, `gddr5.c`, `sddr3.c`; `nvkm/subdev/bios/rammap.c`,
  `timing.c`, `ramcfg.c`; `nvkm/subdev/pmu/fuc/memx.fuc`, `macros.fuc` (commit 21eda3ea).
- NVIDIA "Memory Clock Table Specifications" and "Memory Tweak Table Specifications" (`nvidia-open-gpu-doc`,
  `MemoryClockTable/MemoryClockTable.html`, `MemoryTweakTable/MemoryTweakTable.html`, both last updated 2018-01-26). Marked
  "NVIDIA spec" below.
- envytools `rnndb/memory/gf100_pbfb.xml` (PBFB register names, GF100 to GP100). Marked "envytools" below.

Names such as `ramcfg_11_07_08` are the Linux driver's: table version 0x11, byte 0x07, bit mask 0x08 of that byte. Where NVIDIA's
specification names a field, the name is given beside it.

## 1. How the script is built and run

The reclock is not executed by the CPU. The driver records a list of register operations into a MEMX script (main document,
section 8.3) and the PMU runs it, because VRAM cannot be used while the memory clock changes.

- Every register the script touches has a shadow value. A "masked write" (written below as `reg[mask] = value`) reads the shadow
  (taken from the hardware the first time the register is used in a script), computes `(old & ~mask) | value` and emits a WR32
  only if the result differs from the shadow. The value is not limited to the mask: value bits outside the mask are ORed in
  too, which several steps below rely on. A register can be marked "forced" so that its next masked write is emitted even
  if nothing changes. A plain write (`reg = value`) is always emitted.
- `wait(reg, mask, value, t)` emits WAIT with a timeout of t ns; `delay(t)` emits DELAY.
- BLOCK and UNBLOCK are the MEMX ENTER and LEAVE opcodes. In nouveau's PMU firmware (the variant for every chip after GT215), ENTER clears bits 0xaa2 and
  then bit 0 of 0x001620, clears bit 0 of 0x0026f0, sets the PMU output FB_PAUSE (PMU I/O 0x7e0 OUTPUT_SET bit 2) and waits until
  PMU I/O 0x7c0 OUTPUT bit 2 reads 1, then records the start time. LEAVE clears FB_PAUSE (I/O 0x7e4 OUTPUT_CLR bit 2), waits for
  OUTPUT bit 2 to read 0, sets bit 0 of 0x0026f0 and of 0x001620, then sets bits 0xaa2 of 0x001620. envytools names 0x0026f0
  bit 0 nothing more specific than PFIFO FB_IFACE (`rnndb/fifo/gf100_pfifo.xml`); 0x001620 is not named.
- "nuts" writes: when the memory partitions are not all configured alike (see 2.3), some writes are also sent to the individual
  partitions that differ, at 0x110000 + (register & 0xfff) + p*0x1000 for each partition p in the "pnuts" mask, with a read of
  the current per-partition value at script-build time: new = (current & ~(mask | copy)) | (value & mask) | (broadcast shadow &
  copy).
- Training (`train(mask, data)`): masked write of 0x10f910 and of 0x10f914 with (mask, data); if data bit 31 is set, then for
  each partition i below the partition count that is not disabled in 0x022554, wait up to 500 us for 0x110974 + i*0x1000 bits
  3:0 to read 0.

A reclock may need two scripts. The driver compares the current and the target configuration; if they differ in the fields the
transition cares about, it first runs a "transition" configuration, then the target (2.5). After a script, `prog_0` writes the
rammap fields outside the script (2.6).

## 2. Inputs

### 2.1 VBIOS tables

| Table (Linux name) | NVIDIA spec name | Version the gk104 code accepts | Selected by |
|---|---|---|---|
| rammap | Memory Clock Table | 0x11, entry length at least 0x12 | the entry whose frequency range (MHz, inclusive) holds the target |
| rammap sub-entry ("ramcfg") | Memory Clock Table Strap Entry | 0x11, length at least 0x0a | the RAM configuration index (strap 0x101000 bits 5:2, translated through BIT 'M', [VideoBios.md](VideoBios.md)) |
| timing | Memory Tweak Table | 0x20, entry length at least 0x33 | ramcfg byte 0 (0xff = no timing entry) |
| M0205 / M0209 | (not published) | | link-training data, 2.4 |
| PLL table entries 0x0c and 0x04 | | | reference PLL and memory PLL limits |
| DCB GPIO functions 0x18 and 0x2e | | | memory voltage ("MV") line and a second line ("2E") switched with the voltage class |

Memory Clock Table header (NVIDIA spec; the Linux driver reads the same five size bytes): byte 0 version (0x11), byte 1 header
size (26), byte 2 base entry size (20), byte 3 strap entry size (26), byte 4 strap entry count, byte 5 entry count, bytes 6-25
reserved. Each entry is one base entry followed by "strap entry count" strap entries.

### 2.2 Fields used

Rammap base entry, version 0x11:

| Byte / bits | Linux field | NVIDIA spec | Used for |
|---|---|---|---|
| 0x00 u16, bits 13:0 | rammap_min | Min Frequency (MHz); bits 15:14 reserved | entry selection |
| 0x02 u16, bits 13:0 | rammap_max | Max Frequency (MHz) | entry selection |
| 0x08 bit 0 | rammap_11_08_01 | (reserved in the spec) | 0x10f200 bit 11 after the script |
| 0x08 bits 3:2 | rammap_11_08_0c | (reserved) | 0x10f808 bits 5 and 2 |
| 0x08 bit 4 | rammap_11_08_10 | (reserved) | final GDDR5 training value |
| 0x09 u32 bits 8:0 | rammap_11_09_01ff | Read/Write Config0 bits 8:0 "Read Setting0" | 0x10f468 bits 8:0 |
| 0x09 u32 bits 17:9 | rammap_11_0a_03fe | Config0 bits 17:9 "Write Settings0" | 0x10f468 bits 20:12 |
| 0x09 u32 bit 18 | rammap_11_0a_0400 | Config0 bit 18 (reserved) | 0x10f420 bit 0 |
| 0x09 u32 bit 19 | rammap_11_0a_0800 | Config0 bit 19 (reserved) | 0x10f430 bit 0 |
| 0x09 u32 bits 24:20 | rammap_11_0b_01f0 | Config0 bits 24:20 "ReadSettings1" | 0x10f400 bits 4:0 |
| 0x09 u32 bit 25 | rammap_11_0b_0200 | Config0 bits 31:25 reserved | 0x10f410 bit 9 |
| 0x09 u32 bit 26 | rammap_11_0b_0400 | (reserved) | 0x10f444 bit 5 |
| 0x09 u32 bit 27 | rammap_11_0b_0800 | (reserved) | 0x10f444 bit 7 |
| 0x0d | rammap_11_0d | Read/Write Config1 bits 7:0: Read Settings0 (3:0), Write Settings0 (7:4) | 0x10f440 bits 23:16 |
| 0x0e | rammap_11_0e | Config1 bits 15:8: Read Settings1, Write Settings1 | 0x10f444 bits 15:8 |
| 0x0f | rammap_11_0f | Config1 bits 23:16: Read Settings2, Write Settings2 | 0x10f440 bits 15:8 |
| 0x11 bits 3:2 | rammap_11_11_0c | (reserved) | 0x10f65c = value * 0x11 |

The spec places Read/Write Config0 at bytes 9-12 and Config1 at bytes 13-16 of the 20-byte base entry (after 40 reserved bits at
bytes 4-8), which agrees with the Linux offsets. Byte 0x10 is Config1 bits 31:24 "Timing Settings0", which the Linux driver does
not use. The spec marks byte 8 and byte 0x11 reserved although the Linux driver uses them.

Strap entry (ramcfg), version 0x11:

| Byte / bits | Linux field | NVIDIA spec | Used for |
|---|---|---|---|
| 0x00 | ramcfg_timing | MemTweak Index | timing entry (0xff = none) |
| 0x01 bit 0 | ramcfg_11_01_01 | Flags0 (bits 6:0 reserved) | 0x10f614 bit 8, 0x100778 bit 31 |
| 0x01 bit 1 | ramcfg_11_01_02 | | 0x10f610 bit 8 |
| 0x01 bit 2 | ramcfg_11_01_04 | | 0x10f808 bits 29, 21 |
| 0x01 bit 3 | ramcfg_11_01_08 | | 0x10f200 bit 12 (GDDR5) |
| 0x01 bit 4 | ramcfg_11_01_10 | | 0x10f604 bits 30:28, 0x100770 bit 2 |
| 0x01 bit 5 | ramcfg_DLLoff | | DLL off (GDDR5 MR1 bit 7 = DLL on; DDR3 MR1 bit 0) |
| 0x01 bit 6 | ramcfg_11_01_40 | | GDDR5 MR7 bit 3 |
| 0x01 bit 7 | ramcfg_11_01_80 | Flags0 bit 7 "Alignment Mode": 0 phase detector, 1 pin | GDDR5 MR6 bit 0 |
| 0x02 bits 1:0 | ramcfg_11_02_03 | (reserved) | 0x10f604 bits 9:8, 0x100770 bits 1:0 |
| 0x02 bit 2 | ramcfg_11_02_04 | | GDDR5 MR7 bits 9:8; selects the MV GPIO level |
| 0x02 bit 3 | ramcfg_11_02_08 | | selects the 2E GPIO level ("vc") |
| 0x02 bit 4 | ramcfg_11_02_10 | | GDDR5 MR7 bit 7 |
| 0x02 bit 6 | ramcfg_11_02_40 | | 0x10f824 bit 13; 0x132040 bit 16 |
| 0x02 bit 7 | ramcfg_11_02_80 | | 0x10f824 bits 25:24 |
| 0x03 bits 3:0 | ramcfg_11_03_0f | | 0x10f870 = value * 0x11111111 |
| 0x03 bits 5:4 | ramcfg_11_03_30 | | 0x10f824 bit choice, 0x1373ec bits 17:16, 0x10f800 bits 5:4 |
| 0x03 bits 7:6 | ramcfg_11_03_c0 | | 0x10f824 bit choice, 0x10f800 bits 5:4 |
| 0x03 bits 7:4 | ramcfg_11_03_f0 | | 0x10f808 path choice |
| 0x04 | ramcfg_11_04 | | 0x10f698/0x10f69c, 0x10f694 |
| 0x06 | ramcfg_11_06 | | GDDR5 MR6 bits 11:4 (0 = keep the current value) |
| 0x07 bit 1 | ramcfg_11_07_02 | | GDDR5 MR5 bit 2 (inverted), extra training at the end |
| 0x07 bit 2 | ramcfg_11_07_04 | | 0x10f698 choice, 0x10f978, final training |
| 0x07 bit 3 | ramcfg_11_07_08 | | many choices below |
| 0x07 bit 4 | ramcfg_11_07_10 | | 0x10f824 bit 14; 0x132040 bit 16 |
| 0x07 bit 6 | ramcfg_11_07_40 | | 0x10f670 bit 31 |
| 0x07 bit 7 | ramcfg_11_07_80 | | 0x10f808 bits 28, 25, 23 and bit 5 |
| 0x08 bit 0 | ramcfg_11_08_01 | Flags4 (bits 6:0 reserved) | 0x10f82c bit 20 |
| 0x08 bit 1 | ramcfg_11_08_02 | | 0x10f830 bit 14 |
| 0x08 bit 2 | ramcfg_11_08_04 | | 0x10f830 bit 12 |
| 0x08 bit 3 | ramcfg_11_08_08 | | 0x10f830 bit 13 |
| 0x08 bit 4 | ramcfg_11_08_10 | | 0x10f60c bit 7; retraining (GDDR5, mode 2) |
| 0x08 bit 5 | ramcfg_11_08_20 | | 0x10f200 bit 24 |
| 0x08 bit 7 | (not parsed) | Flags4 bit 7 "MRS7 GDDR5": 0 disable, 1 enable | |
| 0x09 | ramcfg_11_09 | (reserved) | 0x10f6b8/0x10f6bc = value * 0x01010101 |
| 0x0a bit 6 | (not parsed) | Flags5 bit 6: GDDR5X internal VrefC (not relevant to Kepler) | |

Timing entry (Memory Tweak Table), version 0x20:

| Bytes | Linux | NVIDIA spec | Used for |
|---|---|---|---|
| 0x00 | timing[0] | CONFIG0: RC 7:0, RFC 16:8, RAS 23:17, RP 30:24 | 0x10f290 |
| 0x04 | timing[1] | CONFIG1: CL 6:0, WL 13:7, RD_RCD 19:14, WR_RCD 25:20 | 0x10f294; CL = bits 4:0 and WL = bits 11:7 for the mode registers |
| 0x08 | timing[2] | CONFIG2: RPRE 3:0, WPRE 7:4, CDLR 14:8, WR 22:16, W2R_BUS 27:24, R2W_BUS 31:28 | 0x10f298; WR = bits 22:16 |
| 0x0c | timing[3] | CONFIG3: PDEX 4:0, PDEN2PDEX 8:5, FAW 16:9, AOND 23:17, CCDL 27:24, CCDS 31:28 | 0x10f29c |
| 0x10 | timing[4] | CONFIG4: REFRESH_LO 2:0, REFRESH 14:3, RRD 20:15, DELAY0 26:21 | 0x10f2a0 |
| 0x14 | timing[5] | CONFIG5: ADR_MIN 2:0, WRCRC 10:4, OFFSET0 17:12, DELAY0_MSB 19:18, OFFSET1 23:20, OFFSET2 27:24, DELAY0 31:28 | 0x10f2a4 |
| 0x18-0x28 | timing[6]..timing[10] | reserved in the spec | 0x10f2a8, 0x10f2ac, 0x10f2cc, 0x10f2e8, 0x10f248 |
| 0x2c u16 bits 5:0 | timing_20_2c_003f | reserved | 0x10f250 bits 9:4 |
| 0x2c u16 bits 12:6 | timing_20_2c_1fc0 | reserved | lower bound for 0x10f24c bits 30:24 |
| 0x2e bits 1:0 | timing_20_2e_03 | reserved | GDDR5 MR1 bits 3:2 (termination) |
| 0x2e bits 5:4 | timing_20_2e_30 | reserved | GDDR5 MR1 bits 5:4 on differing partitions |
| 0x2e bits 7:6 | timing_20_2e_c0 | reserved | GDDR5 MR1 bits 5:4 (address termination) |
| 0x2f bits 1:0 | timing_20_2f_03 | "Drive Strength": GDDR5 MR1[1:0] | GDDR5 MR1 bits 1:0 |
| 0x30 bits 2:0 | timing_20_30_07 | Voltage2 bits 2:0 (the spec gives no meaning) | 0x10f614/0x10f610 bits 30:28, 0x100778 bits 10:8 |
| 0x30 bits 7:3 | timing_20_30_f8 | R2P: minimum read-to-precharge cycles (same bank) | 0x10f224 bits 20:16 |
| 0x31 u16 bits 2:0, 6:3, 10:7, 11, 14:12, 15 | timing_20_31_* | spec: Voltage3, reserved, Voltage4, reserved, Voltage5, ... (the boundaries do not match the Linux fields) | 0x10fec4, 0x10fec8 |

The NVIDIA spec's bit fields after CONFIG5 start at byte 0x2f, after 184 reserved bits: Drive Strength (2 bits), Voltage0 (3),
Voltage1 (3), Voltage2 (3), R2P (5), Voltage3 (3), reserved (1), Voltage4 (3), reserved (1), Voltage5 (3), reserved (5), RDCRC
(4), reserved (36), then TIMING22 at byte 0x38 (RFCSBA bits 9:0, RFCSBR bits 17:10). The byte positions above assume the bits are
packed from bit 0 of byte 0x2f upward, as the other multi-bit fields of the spec are; with that assumption the Drive Strength and
R2P positions coincide with the Linux fields and their use. The spec's base entry is 76 bytes.

Field names of the PBFB timing registers in envytools differ from the NVIDIA spec for CONFIG0: envytools names 0x10f290 tRC 7:0,
tRFC 15:8, tRAS 23:17, tRCD 31:24 and 0x10f294 tCL 3:0, tCWL 13:7, 0x10f298 tWTR 15:8, tWR 23:15. The NVIDIA spec (RFC 16:8,
RP 30:24, CL 6:0, WL 13:7, WR 22:16) is the authoritative one for the VBIOS values that are copied into those registers; the Linux
driver copies the words unchanged, so the difference does not change what a driver writes.

### 2.3 Values gathered once at start

1. parts = 0x022438 (FBP count); pmask = 0x022554 (disabled partitions).
2. pnuts: walk the partitions i that are not disabled; the first one's 0x110204 + i*0x1000 (envytools: PBFB CFG1, column, row and
   bank bit counts) is the reference; every later partition whose value differs is set in pnuts.
3. Read every rammap entry (with its ramcfg sub-entry for the board's RAM configuration and its timing entry) into a list. For
   each pair of consecutive entries record whether these fields differ anywhere in the table: rammap_11_0a_03fe, 09_01ff,
   0a_0400, 0a_0800, 0b_01f0, 0b_0200, 0d, 0f, 0e, 0b_0800, 0b_0400, ramcfg_11_01_01, 01_02, 01_10, 02_03, 08_20 and
   timing_20_30_07. A field that never differs is never written ("don't touch"; the Linux driver found the binary driver
   behaves so).
4. PLL limits from VBIOS PLL entries 0x0c (reference PLL, 0x132020) and 0x04 (memory PLL, 0x132000).
5. GPIO MV (function 0x18) and 2E (function 0x2e): register 0x00d610 + line*4; the two output values are
   ((logic level for state s) XOR 2) << 12 for s = 0, 1; the trigger register is 0x00d604.

### 2.4 Training data upload (at FB init, not during reclock)

For i = 0 .. 0xff: find M0205 entry i; if its type is one of 0x00, 0x01, 0x04, 0x06, 0x07, 0x08, 0x09, take the M0205 sub-entry
for the RAM configuration; its data byte names an M0209 entry m. If M0209 entry m has byte 2 bits 6:0 ("v02_07") = 2, its values
are indices into the M0209 entry named by its byte 3, and are replaced by that entry's values; if it is 1 the values are used
directly; any other value is an error. GDDR5 needs all of types 0, 1, 4, 6, 7, 8 and 9 (mask 0x3d3). The register upload is in
the main document, section 7.4 step 3.1.4.

### 2.5 Choosing the transition configuration

1. former = configuration for the current memory clock (read from the clock code), target = configuration for the new one.
2. The transition configuration is a copy of whichever of the two is the slower, with three fields taken from the faster one:
   ramcfg_11_02_04, ramcfg_11_02_03 and timing_20_30_07.
3. If the transition configuration equals the former one in every VBIOS field, the script goes directly to the target. Otherwise
   it goes to the transition configuration first (at the target frequency), and the caller runs the reclock again for the
   target.

### 2.6 Rammap fields written outside the script (prog_0)

Before running the script, these are written for the rammap entry of 1 MHz (that is, the lowest entry); after the script, for the
target entry. Only fields marked as differing in 2.3 are included; each register gets one masked write:

| Register | Bits | Field |
|---|---|---|
| 0x10f468 | 20:12 | rammap_11_0a_03fe |
| 0x10f468 | 8:0 | rammap_11_09_01ff |
| 0x10f420 | 0 | rammap_11_0a_0400 |
| 0x10f430 | 0 | rammap_11_0a_0800 |
| 0x10f400 | 4:0 | rammap_11_0b_01f0 |
| 0x10f410 | 9 | rammap_11_0b_0200 |
| 0x10f440 | 23:16 | rammap_11_0d |
| 0x10f440 | 15:8 | rammap_11_0f |
| 0x10f444 | 15:8 | rammap_11_0e |
| 0x10f444 | 7 | rammap_11_0b_0800 |
| 0x10f444 | 5 | rammap_11_0b_0400 |

If no entry covers the frequency, nothing is written.

## 3. PLL settings

mode = 2 if the new frequency is above the reference PLL's VCO1 maximum, else 1. from = 0x1373f4 bits 3:0 (1: memory clock from
the reference PLL, 2: from the memory PLL).

- mode 1: the reference PLL 0x132020 alone produces the memory clock. Its N, fN, M, P come from the gt215 PLL search
  (`pllgt215.c`) with the reference PLL's VBIOS limits and the target frequency.
- mode 2 ("hiclk"): reference PLL M1 = 1, memory PLL M2 = 1 and P2 = 1. The PLL formula is out = (in * N + ((fN + 4096) &
  0xffff) * in >> 13) / (M * P). For P1 = 7, 6, 5 and N1 = 0x25 .. 0x2b: ref = the formula with fN = 0, that is (crystal * N1 +
  crystal / 2) / P1; N2 = target / ref; candidate errors are target - out(N2) and out(N2 + 1) - target, where out(N) is the
  formula with fN = 0xf000, M = P = 1, and (0xf000 + 4096) wraps to 0, so out(N) = ref * N. Keep the smallest error, and remember
  whether it was the N2 + 1 case. Then fN1 = ((err / N2 * P2) * (P1 * M1) << 13) / crystal, truncated to 16 bits, or
  (1 - that) truncated to 16 bits for the N2 + 1 case. The reference output is (crystal * N1 + ((fN1 + 4096) & 0xffff) * crystal
  >> 13) / P1.
- PLL coefficient words: reference 0x132024 = P1 << 16 | N1 << 8 | M1, fractional 0x132030 bits 31:16 = fN1 and 0x132034 bits
  15:0 = fN1; memory 0x132004 (mask 0x103fffff) = (P2 - 1) << 28 | N2 << 8 | M2. So the memory PLL's P field is bit 28 alone:
  P = 1 or 2 (main document, 15.1).
- The Linux driver notes that this is not what NVIDIA's driver does: NVIDIA picks one of two reference frequencies listed in the
  VBIOS for the memory PLL, by a rule that is not known.

### 3.1 Clock-source switch ("r1373f4" sequence)

Init:

1. If from = 2: 0x1373f4 |= 0x00001100, then |= 0x00000010. Otherwise 0x1373f4 |= 0x00010010.
2. 0x1373f4 bits 1:0 = 0; bit 4 = 0.
3. If 0x132024 differs from the new reference coefficients or 0x132034 bits 15:0 from fN1: clear 0x132000 bit 0 and 0x132020
   bit 0; 0x137320 = 0; 0x132030 bits 31:16 = fN1; 0x132034 bits 15:0 = fN1; 0x132024 = coefficients; set 0x132028 bit 19; set
   0x132020 bit 0; wait up to 64 us for 0x137390 bit 17 (reference PLL lock); clear 0x132028 bit 19.
4. mode 2: clear 0x1373f4 bit 16; set 0x132000 bit 31; clear 0x132000 bit 0; 0x132004 (mask 0x103fffff) = memory coefficients;
   set 0x132000 bit 0; wait up to 64 us for 0x137390 bit 1 (memory PLL lock); 0x1373f4 |= 0x00001100.
   mode 1: 0x1373f4 |= 0x00010100.
5. 0x1373f4 |= 0x00000010.

Fini (v0 = ramcfg_11_03_c0, v1 = ramcfg_11_03_30):

1. 0x1373ec = (0x1373ec & ~0x00030000) | v1 << 16 (plain write).
2. 0x1373f0: clear the bits of (~mode & 3).
3. mode 2: 0x1373f4 bits 1:0 = 2, clear bits 0x00001100. mode 1: bits 1:0 = 1, clear bit 16.
4. 0x10f800 bits 5:4 = v0 XOR v1.

## 4. Mode register values

GDDR5 (inputs: the current MR0-MR8 read from 0x10f300, 0x10f330-0x10f348, 0x10f354, and MR15 0x10f34c; WL = timing[1] bits 11:7,
CL = bits 4:0, WR = timing[2] bits 22:16; valid ranges WL 1..7, CL 5..36, WR 4..35, else the reclock is refused; CL -= 5, WR -= 4;
rq = 1 when the frequency is below 1 GHz):

| Register | Bits set |
|---|---|
| MR0 | bits 11:8 = WR & 0xf; bits 6:3 = CL & 0xf; bits 2:0 = WL (clearing mask 0xf7f) |
| MR1 | bit 7 = DLL on (not ramcfg_DLLoff); bits 5:4 = timing_20_2e_c0; bits 3:2 = timing_20_2e_03; bits 1:0 = timing_20_2f_03. For the partitions in pnuts the value is kept separately ("mr1_nuts") while the broadcast MR1 gets bits 5:4 = timing_20_2e_30 |
| MR3 | bit 5 = rq |
| MR5 | bit 2 = NOT ramcfg_11_07_02 |
| MR6 | bits 11:4 = ramcfg_11_06 (or the current value if that is 0); bit 0 = ramcfg_11_01_80, forced to 1 if MR6 bit 0 was already set (the Linux driver copies this from NVIDIA's driver and suspects a bug) |
| MR7 | bits 9:8 = ramcfg_11_02_04; bit 7 = ramcfg_11_02_10; bit 3 = ramcfg_11_01_40 |
| MR8 | bit 1 = WR bit 4; bit 0 = CL bit 4 |

DDR3 (MR0 0x10f300, MR1 0x10f304, MR2 0x10f320; CWL = timing[1] bits 11:7, CL = bits 4:0, WR = timing[2] bits 22:16):

| Value | Encodings (cycles -> code) |
|---|---|
| CL | 5->2, 6->4, 7->6, 8->8, 9->10, 10->12, 11->14, 12->1, 13->3, 14->5 |
| WR | 5->1, 6->2, 7->3, 8->4, 10->5, 12->6, 14->7, 15->7, 16->0 |
| CWL | 5->0, 6->1, 7->2, 8->3, 9->4, 10->5 |

A value outside the tables refuses the reclock. MR0: bits 11:9 = WR code, bits 6:4 = CL code bits 3:1, bit 2 = CL code bit 0
(clearing mask 0xf74). MR1: ODT is taken from the current MR1 (bit 2 -> ODT bit 0, bit 6 -> bit 1, bit 9 -> bit 2) and written
back at bits 2, 6, 9; bit 0 = DLL off (clearing mask 0x245). MR2: bits 5:3 = CWL code.

## 5. GDDR5 script

Notation: vc = NOT ramcfg_11_02_08, mv = NOT ramcfg_11_02_04. "If 2E" / "if MV" means the GPIO exists. A GPIO switch is: masked
write of the GPIO register bits 13:12 with the chosen value; if that changed the register, write 0x00d604 = 1 and delay.

1. 0x10f808 bit 30 = 1 (outside the blocked part). BLOCK.
2. If a display exists: 0x62c000 = 0x0f0f0000.
3. If MR1 bits 5:2 (mask 0x03c) of the new value are not 0x030: MR1[0x03c] = new value; nuts write of MR1 with mr1_nuts & 0x03c.
4. If vc = 1 and 2E: GPIO 2E switch to state 1, delay 20 us.
5. 0x10f200 bit 11 = 0.
6. train(0x01020000, 0x000c0000).
7. 0x10f210 = 0 (auto refresh off); delay 1 us; 0x10f310 = 1 (refresh); delay 1 us.
8. 0x10f200 bit 31 = 1; 0x10f314 = 1 (precharge); 0x10f200 bit 31 = 0; 0x10f090 = 0x00000061; 0x10f090 = 0xc000007f; delay 1 us.
9. 0x10f698 = 0; 0x10f69c = 0.
10. 0x10f824: mask = 0x800f07e0; data = 0x00030000, plus 0x00040000 if 0x10f978 bit 23 is set; data |= 0x800807e0; then clear
    one bit chosen by ramcfg_11_03_c0 (3: bit 6, 2: bit 8, 1: bit 31, 0: bit 10) and one by ramcfg_11_03_30 (3: bit 5, 2: bit 7,
    1: bit 19, 0: bit 9). Extend the mask: ramcfg_11_02_80 -> 0x03000000; 02_40 -> 0x00002000; 07_10 -> 0x00004000; 07_08 ->
    0x00000003, else 0x34000000 and, if 0x10f978 bit 23, 0x40000000. Masked write.
11. 0x132040 bit 16 = 0.
12. Clock switch, first part:
    - from = 2 and mode != 2: 0x10f808 bit 19 = 0; 0x10f200 bits 0x18008000 = 0x00008000; 0x10f800 |= 0x4; 0x10f830 (mask
      0x00008000) = 0x01040010; 0x10f830 bit 24 = 0; r1373f4 init; 0x1373f0 (mask 0x2) = 0x1; r1373f4 fini; 0x10f830 (mask
      0x00c00000) = 0x00240001.
    - from != 2 and mode != 2: r1373f4 init; r1373f4 fini.
13. If MV: GPIO MV switch to state mv, delay 64 us.
14. If ramcfg_11_02_40 or 07_10: 0x132040 bit 16 = 1; delay 20 us.
15. Clock switch, second part:
    - from != 2 and mode = 2: 0x10f800 bit 2 = 0; 0x1373f0 |= 0x2; 0x10f830 (mask 0x00800001) = 0x00408010; r1373f4 init;
      r1373f4 fini; 0x10f808 |= 0x00080000; 0x10f200 (mask 0x00808000) = 0x00800000. (The Linux source has a disabled extra
      step for GK110 boards, 0x10f200 bits 28:27 = 3.)
    - from = 2 and mode = 2: 0x10f800 bit 2 = 0; r1373f4 init; r1373f4 fini.
16. mode != 2 and ramcfg_11_07_40: 0x10f670 bit 31 = 1.
17. 0x10f65c = 0x11 * rammap_11_11_0c; 0x10f6b8 = 0x10f6bc = 0x01010101 * ramcfg_11_09.
18. If neither ramcfg_11_07_08 nor 07_04: 0x10f698 = 0x10f69c = 0x01010101 * ramcfg_11_04. Else if not 07_08: both = 0.
19. mode != 2: force 0x10f694, then 0x10f694 (mask 0xff00ff00) = 0x01000100 * ramcfg_11_04.
20. 0x10f60c bit 7 = 1 if mode = 2 and ramcfg_11_08_10, else 0.
21. 0x10f824 (mask 0x00070000) = data, where data has 0x03000000 if not 02_80, 0x00002000 if not 02_40, 0x00004000 if not 07_10,
    0x00000003 if not 07_08 else 0x74000000. The write clears bits 18:16 and ORs in the data bits.
22. 0x10f200 bit 12 = 0 if ramcfg_11_01_08, else 1.
23. If 0x10f670 bit 31 reads set (shadow): delay 10 us; clear it.
24. 0x10f82c bit 20 = ramcfg_11_08_01.
25. 0x10f830 bits 14:12 = (08_02 << 14) | (08_08 << 13) | (08_04 << 12).
26. Timings (masked, full words): 0x10f248 = timing[10]; 0x10f290..0x10f2ac = timing[0..7]; 0x10f2cc = timing[8]; 0x10f2e8 =
    timing[9].
27. If ramcfg_11_08_20 differs in the table: 0x10f200 bit 24 = ramcfg_11_08_20.
28. 0x10f604: if 02_03 differs: bits 9:8 = ramcfg_11_02_03; if 01_10 differs: bits 30:28 = 7 if ramcfg_11_01_10 else 0.
29. 0x10f614: if timing_20_30_07 differs: bits 30:28 = timing_20_30_07; if 01_01 differs: bit 8 = ramcfg_11_01_01.
30. 0x10f610: as 29 with ramcfg_11_01_02 for bit 8.
31. 0x10f808: mask 0x33f00000; data 0x20200000 if not 01_04, plus 0x12800000 if not 07_80. If ramcfg_11_03_f0 is non-zero: when
    rammap_11_08_0c is non-zero, add bit 5 to the mask if not 07_80 (else set bit 5 in data) and add bit 2 to the mask. If
    03_f0 is zero: mask |= 0x40000020, data |= 0x00000004. Masked write.
32. 0x10f870 = 0x11111111 * ramcfg_11_03_0f.
33. 0x100770: if 02_03 differs: bits 1:0 = ramcfg_11_02_03; if 01_10 differs: bit 2 = ramcfg_11_01_10. If bit 2 changed by this
    write: 0x100750 bit 3 = 1; 0x100710 = 0; wait up to 200 us for 0x100710 bit 31.
34. 0x100778 (mask 0x700) = timing_20_30_07 << 8, plus bit 31 if ramcfg_11_01_01 (bit 31 is outside the mask, so it can be
    set but is never cleared by this write).
35. 0x10f250 bits 9:4 = timing_20_2c_003f. 0x10f24c bits 30:24 = max(timing[10] bits 30:24, timing_20_2c_1fc0). 0x10f224 bits
    20:16 = timing_20_30_f8 (R2P).
36. 0x10fec4 (mask 0x041e0f07) = 31_0800 << 26 | 31_0780 << 17 | 31_0078 << 8 | 31_0007. 0x10fec8 (mask 0x27) = 31_8000 << 5 |
    31_7000.
37. 0x10f090 = 0x4000007e; delay 2 us; 0x10f314 = 1 (precharge); 0x10f310 = 1 (refresh); 0x10f210 = 0x80000000 (auto refresh
    on).
38. If ramcfg_11_08_10 and mode = 2: 0x10f294 bits 31:24 = 0x24 (remember the old value); train(0xbc0e0000, 0xa4010000); delay
    1 us; restore 0x10f294.
39. Mode registers: MR3 bits 11:0; MR0 (plain write); MR8 bits 11:0; delay 1 us; MR1 bits 11:0; MR5 bits 11:0 with bit 2
    cleared (LP3 is set later); MR6 bits 11:0; MR7 bits 11:0.
40. If vc = 0 and 2E: GPIO 2E switch to state 0, delay 20 us.
41. 0x10f200 bit 31 = 1; 0x10f318 = 1; 0x10f200 bit 31 = 0; delay 1 us.
42. nuts write of 0x10f200 with mask 0x18808800, value 0, copy 0x18808800.
43. 0x10f978 = (current & ~0x00046144) | 0x0000000b, plus 0x0000200c if neither 07_08 nor 07_04, or 0x00040044 if 07_08.
44. mode = 1: 0x10f830 |= 1 (plain write of the shadow value with bit 0 set).
45. Final training: data = 0x88020000 (+0x10000000 if 07_04, +0x00080000 if not rammap_11_08_10) when not 07_08, else
    0xa40e0000; train(0xbc0f0000, data); delay 1 us.
46. mode = 2: 0x10f800 bit 2 = 1.
47. MR5 bit 2 = new value's bit 2 (LP3); if that changed MR5: delay 1 us.
48. mode != 2: 0x10f830 bit 24 = 1, then 0.
49. If ramcfg_11_07_02: train(0x80020000, 0x01000000).
50. UNBLOCK.
51. If a display exists: 0x62c000 = 0x0f0f0f00.
52. 0x10f200 bit 11 = rammap_11_08_01; nuts write of 0x10f200 with mask 0x18808800, value (bit 11 as just set), copy
    0x18808800.

## 6. DDR3 script

1. 0x10f808 bit 30 = 1. BLOCK. If a display exists: 0x62c000 = 0x0f0f0000.
2. If vc = 1 and 2E: GPIO 2E switch to state 1, delay 20 us.
3. 0x10f200 bit 11 = 0. If ramcfg_11_03_f0 is non-zero: 0x10f808 bit 26 = 1.
4. 0x10f314 = 1 (precharge).
5. If ramcfg_DLLoff: if MR1 bit 0 is 0, set it and delay 1 us (DLL disable).
6. 0x10f210 = 0; 0x10f310 = 1; 0x10f200 bit 31 = 1; 0x10f310 = 1; 0x10f200 bit 31 = 0; delay 1 us.
7. 0x10f090 = 0x00000060; 0x10f090 = 0xc000007e.
8. 0x10f824: mask and data both start at 0x00010000 | 0x800807e0; clear one data bit by ramcfg_11_03_c0 and one by 03_30 as in
   GDDR5 step 10; extend the mask by 02_80 -> 0x03000000, 02_40 -> 0x00002000, 07_10 -> 0x00004000, 07_08 -> 0x00000003, else
   0x14000000. Masked write.
9. 0x132040 bit 16 = 0.
10. 0x1373f4 |= 0x00010010; 0x1373ec = (0x1373ec & ~0x30000) | ramcfg_11_03_30 << 16; 0x1373f4 bits 1:0 = 0; bit 4 = 0.
11. Reference PLL reprogramming exactly as in 3.1 init step 3.
12. 0x1373f4 bit 4 = 1; bits 1:0 = 1; bit 16 = 0. (DDR3 always runs from the reference PLL.)
13. If MV: GPIO MV switch to state mv, delay 64 us.
14. If ramcfg_11_02_40 or 07_10: 0x132040 bit 16 = 1; delay 20 us.
15. mode != 2 and 07_40: 0x10f670 bit 31 = 1.
16. 0x10f65c = 0x11 * rammap_11_11_0c; 0x10f6b8 = 0x10f6bc = 0x01010101 * ramcfg_11_09.
17. 0x10f824 (mask 0x00010000) = data built as in GDDR5 step 21 but with 0x14000000 for 07_08 (bit 16 is cleared and the data
    bits are ORed in); delay 1 us.
18. 0x10f82c bit 20 = ramcfg_11_08_01.
19. Timings as GDDR5 step 26.
20. 0x10f808: mask 0x33f00000; data 0x20200000 if not 01_04, plus 0x12800000 if not 07_80. If 03_f0 is non-zero: when
    rammap_11_08_0c is non-zero, bit 5 into the mask (not 07_80) or into the data (07_80), and 0x08000004 into the mask; then
    data |= 0x04000000. If 03_f0 is zero: mask |= 0x44000020, data |= 0x08000004. Masked write.
21. 0x10f870 = 0x11111111 * ramcfg_11_03_0f.
22. 0x10f250, 0x10f24c, 0x10f224 as GDDR5 step 35.
23. 0x10f090 = 0x4000007f; delay 1 us.
24. 0x10f314 = 1; 0x10f310 = 1; 0x10f210 = 0x80000000; delay 1 us.
25. If the DLL is on (not DLLoff): MR1 bit 0 = 0; DLL reset (force MR0, set MR0 bit 8, clear MR0 bit 8).
26. MR2 bits 11:0 = new; MR1 = new (all bits); MR0 = new (plain write); delay 1 us.
27. If the DLL is on: DLL reset again; delay 1 us.
28. If vc = 0 and 2E: GPIO 2E switch to state 0, delay 20 us.
29. mode != 2: 0x10f830 bit 24 = 1, then 0.
30. 0x10f200 bit 31 = 1; 0x10f318 = 1; 0x10f200 bit 31 = 0; delay 1 us.
31. UNBLOCK. If a display exists: 0x62c000 = 0x0f0f0f00.
32. 0x10f200 bit 11 = rammap_11_08_01.

## 7. Register names known from other sources

| Register | Name and fields | Source |
|---|---|---|
| 0x10f200 | CFG0: bit 2 RANKS (0 rank A, 1 ranks A and B) | envytools |
| 0x10f204 / 0x110204 + p*0x1000 | CFG1: bits 15:12 COLBITS, 19:16 ROWBITSA (row bits - 8), 23:20 ROWBITSB, 25:24 BANKBITS | envytools |
| 0x10f20c | MEM_AMOUNT (MiB) | envytools |
| 0x10f210 | REFCTRL: bits 7:0 PUT, 15:8 GET, bit 31 AUTO_REFRESH | envytools; the Linux comments agree on bit 31 |
| 0x10f280 | SLCG (GK110 and later; a guess in envytools) | envytools |
| 0x10f290-0x10f2a8, 0x10f2ac, 0x10f2cc, 0x10f2e8 | MEM_TIMINGS_0-6, MEM_TIMINGS_7-9 (the last three GK104 and later) | envytools |
| 0x10f300 + 0x30*n | RAM chip mode registers (MR0, EMR1 at +4, EMR2 at +0x20 for DDR types) | envytools `nv_pfb.xml` |
| 0x10f310 / 0x10f314 / 0x10f318 | REFRESH / PRECHARGE triggers / unknown ("NOP?" in Linux) | Linux comments |
| 0x10f65c | FBIO_DELAY: bits 3:0 SRC, bits 7:4 PRIV (GK104 and later) | envytools |
| 0x10f8e0 | FBIO_CMD_DELAY: bits 3:0 SRC, bits 7:4 PRIV (GK104 and later) | envytools |
| 0x10f000 / 0x110000 + p*0x1000 | PBFB broadcast / per-partition copies (16 partitions), GF100 to GP100 | envytools |

So the init-time loop of the main document (section 7.4 step 3.1.2) that runs one VBIOS script per value of 0x10f65c bits 7:4
steps through the FBIO_DELAY PRIV field, and the reclock writes 0x11 * rammap_11_11_0c, that is the same 2-bit value into both
SRC and PRIV. What the FBIO delay selects is not described in any source.

Everything else in 0x10f4xx-0x10f9xx, 0x100710-0x100778, 0x1373ec-0x1373f4, 0x132028/0x132040 and 0x62c000 has no name in any
available source; the sequences above are what the Linux driver copied from traces of NVIDIA's driver.
