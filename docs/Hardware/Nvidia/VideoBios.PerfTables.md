# NVIDIA video BIOS: performance, power, thermal and memory tables

Companion to [VideoBios.md](VideoBios.md). This file gives the byte layouts of the tables reached through the BIT 'P'
(performance) and 'M' (memory) tokens, and through BMP +0x94 on older boards: performance levels, voltage, voltage maps, thermal
and fan settings, clock steps, boost limits, virtual P-states, power budget, current sensors, and the memory configuration,
timing and training tables. It also says how a driver uses each one.

All values are little-endian. Every table begins with a version byte at +0; a table of an unknown version must be ignored, not
guessed at. Frequencies are converted to kHz in the "kHz" column; voltages to microvolts (uV). Fields called "unknown" are read
by the reference implementation but their meaning has not been worked out; drivers that program memory reclocking pass them to
registers whose meaning is equally unknown (see [MemoryAndFifo.md](MemoryAndFifo.md) and the per-generation documents).

## 1. Where the tables are

### BIT 'P' (performance) token

The token's data is an array of u32 ROM pointers; the offsets differ between token versions 1 and 2. Offsets:

| Offset (v1) | Offset (v2) | Width | Table |
|---|---|---|---|
| +0x00 | +0x00 | u32 | Performance (perf) table |
| | +0x04 | u32 | Memory clock map (rammap) |
| +0x04 | +0x08 | u32 | Memory timing table |
| +0x0c | +0x10 | u32 | Thermal table |
| +0x10 | +0x0c | u32 | Voltage table |
| | +0x20 | u32 | Voltage map (vmap) |
| | +0x28 | u32 | Current sensor (iccsense) table |
| | +0x2c | u32 | Power budget table (token length must be at least 0x30) |
| | +0x30 | u32 | Boost table |
| | +0x34 | u32 | Clock step (cstep) table |
| | +0x38 | u32 | Virtual P-state (vpstate) table |
| | +0x58 | u32 | Fan table |
| | +0x60 | u32 | P0260 table (GM107 graphics init) |

NVIDIA's BIT specification (`nvidia-open-gpu-doc`, `BIOS-Information-Table`) names every u32 of the version 2 token. Its names
for the slots nouveau uses, and for the others, in order from +0x00 in steps of 4: performance; memory clock (nouveau's rammap);
memory tweak (timing); power control (+0x0c, which nouveau reads as the voltage table); thermal control (+0x10, the thermal table);
thermal device; thermal coolers; performance settings script (+0x1c); continuous virtual binning (+0x20, nouveau's vmap); Ventura;
power sensors (+0x28, iccsense); power policy (+0x2c, nouveau's power budget); P-state clock range (+0x30, boost); voltage
frequency (+0x34, cstep); virtual P-state (+0x38); power topology; power leakage; performance test specifications; thermal
channel; thermal adjustment; thermal policy; P-state memory clock frequency (+0x54); fan cooler (+0x58, nouveau's fan table); fan
policy; DI/DT (+0x60, nouveau's P0260); fan test; voltage rail (+0x68); voltage device (+0x6c); voltage policy (+0x70); low-power,
low-power PCIe, low-power PCIe platform, low-power GR, low-power MS, low-power DI, low-power GC6, low-power PSI (+0x74 - +0x90);
thermal monitor (+0x94); overclocking (+0x98); low-power NVLink (+0x9c). Version 1 (deprecated) holds performance, memory tweak,
drive/slew, board temperature control, GPIO voltage select, an 8-bit AGP/PCIe clock in MHz, and NVCLK performance pointers. The
performance settings script is a devinit script that may be parsed for the register values of a P-state: it reads no hardware
apart from the memory strap, and parsing stops at DONE.

The perf pointer at +0 is used for token versions 1 and 2. A pointer of 0 means the table is absent. The reference requires these
minimum token lengths (version 2): current sensor 0x2c, power budget 0x30, boost 0x34, clock step 0x38, vpstate 0x3c, fan 0x5c,
P0260 0x64. It does not check the length for the perf, rammap, timing, thermal, voltage and vmap pointers; a driver should treat any
pointer field beyond the token's length as absent.

### BMP boards (before BIT)

BMP version x.25 and later (minor byte at BMP +6 >= 0x25): u16 perf table pointer at BMP +0x94. That table has the header byte
order `+0 header length`, `+1 version`, `+2 entry count`, `+3 entry length`, and no sub-entries.

### BIT 'M' (memory) token

| Version | Offset | Width | Field |
|---|---|---|---|
| 1 (length >= 5) | +0x02 | u8 | RAM configuration count |
| 1 | +0x03 | u16 | Strap translation table (16 bytes, strap -> ramcfg index) |
| 2 (length >= 3) | +0x00 | u8 | RAM configuration count |
| 2 | +0x01 | u16 | Strap translation table |
| 2 (length >= 5) | +0x03 | u16 | M0203 table (memory type and strap groups) |
| 2 (length >= 9) | +0x05 | u32 | M0205 table (training patterns) |
| 2 (length >= 13) | +0x09 | u32 | M0209 table (training value packing) |
| 2 | +0x0d | u32 | memory partition information table (BIT specification) |
| 2 | +0x11 | u32 | memory script list: u32 pointers to devinit scripts that program the framebuffer registers (BIT specification) |

The BIT specification names version 2 byte +0 the "memory strap data count" (the number of values per row in the XMEMSEL init
opcodes), +1 the strap translation table and +3 the memory information table (nouveau's M0203), and marks +0x05 - +0x0c reserved;
nouveau reads the M0205 and M0209 pointers there. Version 1 (deprecated): +0 u16 memory reset script, +2 strap data count, +3 u16
strap translation table, then u16 scripts for data VREF on, data DQS on, data DLCELL on and DLCELL off.

## 2. Performance table (perf)

### Header

| Version | Header length | Entry count | Entry length | Sub-entry count | Sub-entry size |
|---|---|---|---|---|---|
| 0x20 - 0x3f | +1 | +2 | +3 | +4 | +5 |
| 0x40 | +1 | +5 | +2 | +4 | +3 |
| BMP (0x12 - 0x14) | +0 | +2 | +3 | 0 | 0 |

Entry `i` is at `table + header_length + i * (entry_length + sub_count * sub_size)`; its sub-entries follow its main part.
Versions 0x20 - 0x3f with a header longer than 6 bytes carry a u16 fan PWM divisor at +6 (used when the thermal and fan tables do
not give a PWM frequency: the divisor is the PWM period count).

### Entries

Byte +0 of every entry is the P-state id; 0xff marks an unused entry.

| Version | Field | Offset | Width | kHz / value |
|---|---|---|---|---|
| 0x12 - 0x14 | core clock | +0x01 | u32 | value x 10 |
| | memory clock | +0x05 | u32 | value x 20 |
| | fan duty (%) | +0x37 | u8 | |
| | voltage id | +0x38 | u8 | only if the entry is longer than 0x38 bytes |
| 0x21, 0x23, 0x24 | fan duty | +0x04 | u8 | |
| | voltage id | +0x05 | u8 | |
| | shader clock | +0x06 | u16 | MHz x 1000 |
| | core clock | +0x08 | s8 | shader + (signed byte) x 1000 |
| | memory clock | +0x0b | u16 | MHz x 2000; x 1000 on chipsets 0x49 and 0x4b |
| 0x25 | fan duty | +0x04 | u8 | |
| | voltage id | +0x05 | u8 | |
| | core | +0x06 | u16 | MHz x 1000 |
| | shader | +0x0a | u16 | MHz x 1000 |
| | memory | +0x0c | u16 | MHz x 1000 |
| 0x30 | script | +0x02 | u16 | init script to run when entering the level, then the 0x35 fields |
| 0x35 (and 0x30) | fan duty | +0x06 | u8 | |
| | voltage id | +0x07 | u8 | |
| | core | +0x08 | u16 | MHz x 1000 |
| | shader | +0x0a | u16 | MHz x 1000 |
| | memory | +0x0c | u16 | MHz x 1000 |
| | video decoder | +0x10 | u16 | MHz x 1000 |
| | display | +0x14 | u16 | MHz x 1000 |
| 0x40 | voltage id | +0x02 | u8 | |
| | PCIe link speed | +0x0b bits 1:0 | | 0 = 5.0 GT/s, 1 or 3 = 2.5 GT/s, 2 = 8.0 GT/s |
| | PCIe width | | | not in the table (any) |

Version 0x40 clocks are in the sub-entries: sub-entry `d` belongs to clock domain `d` (the domain's VBIOS index, below), and its
frequency is `(u16 at +0 & 0x3fff) x 1000` kHz.

Clock domain indexes of the version 0x40 sub-entries (and of the boost table):

| Index | GF100 family | GK104 and later (to Pascal) | GT215 family |
|---|---|---|---|
| 0x00 | hub clock "hubk06" | graphics (GPC) clock, core, boostable | core |
| 0x01 | hub "hubk01" | hub "hubk07", core | shader |
| 0x02 | copy engine | ROP, core | memory |
| 0x03 | graphics (GPC), boostable | memory | video decoder |
| 0x04 | ROP | hub "hubk06", core | display |
| 0x05 | memory | hub "hubk01" | host |
| 0x06 | video decoder | video decoder | core intermediate |
| 0x07 | | PMU | |
| 0x0a | PMU | | |
| 0x0b | hub "hubk07" | | |

The "hubkNN" names are nouveau's labels for hub-side clock domains; no available source (nouveau, the NVIDIA BIT and table
specifications, open-gpu-kernel-modules) says which unit each drives, so they stay unnamed here (see Open gaps in VideoBios.md).

### Building P-states (reference behaviour)

1. For each perf entry whose id is not 0xff: take voltage id, fan duty, PCIe speed, and the clocks.
2. Version 0x40: for each clock domain with a sub-entry, take its frequency; for the domains marked "core", clamp it with the
   boost table (section 7) for this P-state.
3. Look up the cstep entry for this P-state (section 7). If one exists, add one "clock state" for each cstep extra entry from
   the entry's index down to 0, keeping only those whose voltage the voltage regulator can reach (the vmap minimum of the
   voltage id must not exceed the regulator maximum); core domains take the cstep frequency (clamped by boost, section 8).
4. The vpstate table (section 9) gives the base and boost clocks; a driver may cap the graphics clock at the boost clock.

## 3. Voltage table

### Header

| Version | Header length | Entry count | Entry length | Other header fields |
|---|---|---|---|---|
| 0x12 | 5 (fixed) | +2 | +1 | VID mask +4 |
| 0x20 | +1 | +2 | +3 | VID mask +5 |
| 0x30 | +1 | +3 | +2 | VID mask +4 |
| 0x40 | +1 | +3 | +2 | base u32 +4 (uV), step s16 +8 (uV), VID mask +0x0b, max u32 +0x0e (optional) |
| 0x50 | +1 | +3 | +2 | see below |

Version 0x40: the voltages are "ranged": VID `v` gives `base + v * step`. min = min(base, base + step x mask), max = max of the
same two values, or the u32 at +0x0e if it is non-zero.

Version 0x50:

| Offset | Width | Field |
|---|---|---|
| +0x04 | u8 | flags: bit 0 = PWM regulator (else GPIO VID), bit 1 = ranged (GPIO mode) |
| +0x05 | u32 | PWM mode: PWM frequency; nouveau treats it as Hz and divides by 1000 to get kHz. No NVIDIA document for this table (the BIT specification calls the slot "power control table") was found to confirm the unit. |
| +0x06 | u8 | GPIO mode: VID mask |
| +0x0a | u32 | minimum voltage (uV) |
| +0x0e | u32 | maximum voltage (uV) |
| +0x12 | u32 | bits 23:0 base voltage (uV) |
| +0x16 | u32 / s16 | PWM mode: range (uV) between duty 0 and duty 100%; GPIO mode: step (s16, uV) |

### Entries (non-ranged tables)

| Version | Voltage | VID |
|---|---|---|
| 0x12, 0x20 | byte +0 x 10000 uV | byte +1 |
| 0x30 | byte +0 x 10000 uV | byte +1 >> 2 |
| 0x50 | u32 bits 20:0 (uV) | u32 bits 30:23 |

### Using it

- GPIO regulators: the VID is output on the GPIOs with functions VID0..VID7 (0x04, 0x05, 0x06, 0x1a, 0x73, 0x74, 0x75, 0x76):
  bit `i` of the VID goes to function VIDi, only for the bits set in the VID mask, and only for functions present in the GPIO
  table (a mask bit without a GPIO is dropped). To set a voltage, choose the table VID whose voltage is the smallest one at or
  above the request.
- PWM regulators (GK104 and later, GPIO function 0x81 "VID PWM" present and table version 0x50 with flag bit 0):
  `period = 27648000 / frequency` (a 27.648 MHz PWM clock); `duty = ceil((uV - base) * period / range)`. Write
  `0x020340 = period`, then `0x020344 = 0x80000000 | duty` (bit 31 latches the update). The current voltage is
  `base + range * read(0x020344) / read(0x020340)`. If the table says PWM but the GPIO is missing, fall back to GPIO mode.

## 4. Voltage map (vmap)

Maps a voltage id (as used by perf entries, cstep entries and the boost/max fields) to a voltage computed from the chip's speedo
(process corner) and temperature. If there is no vmap table, id `n` means `n x 10000` uV.

| Version | Header length | Entry count | Entry length | Extra header |
|---|---|---|---|---|
| 0x10 | +1 | +3 | +2 | |
| 0x20 | +1 | +3 | +2 | max0 id +7, max1 id +8, max2 id +0x0c (if header >= 0x0d) |

The max ids name the entries that give the absolute voltage limits (0xff = none).

| Version | Offset | Width | Field |
|---|---|---|---|
| 0x10 | +0x00 | u32 | min (uV) |
| | +0x04 | u32 | max (uV) |
| | +0x08, +0x0c, +0x10 | s32 | arg[0..2] |
| 0x20 | +0x00 | u8 | mode |
| | +0x01 | u8 | link (another vmap id whose result is added; 0xff = none) |
| | +0x02 | u32 | min (uV) |
| | +0x06 | u32 | max (uV) |
| | +0x0a ... +0x1e | s32 x 6 | arg[0..5] |

Evaluation with `S` = speedo and `T` = temperature (degrees C):

- Version 0x10, or 0x20 mode 0: `uV = arg0 / 10 + arg1 * S / 10 + arg2 * S * S / 100000`.
- Version 0x20 mode 1 (fixed point, 15625 / 2^18 = 1/16.777...):
  `uV = (arg0 * 15625 >> 18) + (arg1 * S * 15625 >> 18) + (arg2 * T * 15625 >> 10) + (arg3 * S * T * 15625 >> 18)
  + (arg4 * S * S * 15625 >> 30) + (arg5 * T * T * 15625 >> 18)` (64-bit signed arithmetic).
- Mode 2 (and unknown modes): `uV = min`. Mode 3: `uV = (min + max) / 2`.
- Clamp to [min, max], then add the result of the linked entry if any.
- The "minimum voltage" of an id (used to drop unreachable clock states) is `min` plus the linked entry's minimum.

The speedo value is a fuse: GF100 family reads fuse offset 0x1cc (FUSE block, see [NVC0Fermi.md](NVC0Fermi.md)); GK104 and later
write `0x122634 = 0`, read fuse offset 0x3a8, then write `0x122634 = 0x41`. A speedo of 0 or less means voltage scaling is not
possible.

## 5. Thermal table

Pointer at BIT 'P' v1 +0x0c or v2 +0x10. Header: `+0 version`, `+1 header length`, `+2 entry length`, `+3 entry count`; entries
start at `table + header length`. Each entry: `+0 id u8`, `+1 value s16`.

The table is a sequence of sections. Threshold items (0x04, 0x07, 0x08, 0x32) belong to the current "threshold section": an id
0x00 entry sets it to its value; section 0 is the core GPU, and a non-zero value starts an ambient (board) section, where the
reference stops parsing. Calibration items (0x10 - 0x13) belong to a "sensor section": each id 0x01 entry starts the next sensor
section, and only the first (section 0, which belongs to the core sensor) is used; its byte +2 (signed) divided by 2 is the
temperature offset constant. Fan items (0x22 - 0x46) are read from the whole table regardless of sections.

| Id | Field | Value encoding |
|---|---|---|
| 0x00 | section header | 0 = core, else ambient (stop) |
| 0x01 | sensor section | offset constant = (s8 at +2) / 2 |
| 0x04 | critical threshold | temperature = bits 11:4 (C), hysteresis = bits 3:0 |
| 0x07 | down-clock threshold | same |
| 0x08 | fan-boost threshold | same |
| 0x10 | offset numerator | s16 |
| 0x11 | offset denominator | s16 |
| 0x12 | slope multiplier | s16 |
| 0x13 | slope divisor | s16 |
| 0x22 | fan duty limits | low byte = min duty %, high byte = max duty % |
| 0x24 | fan trip point | temperature bits 11:4, hysteresis bits 3:0, duty = LUT[bits 15:12] |
| 0x25 | override duty of the last trip point | low byte (%) |
| 0x26 | fan PWM frequency | Hz |
| 0x32 | shutdown threshold | temperature bits 11:4, hysteresis bits 3:0 |
| 0x3b | fan bump period | ms |
| 0x3c | fan slow-down period | ms |
| 0x46 | linear fan mode | byte +1 = min temperature, byte +2 = max temperature |

Duty LUT for id 0x24: `{0, 0, 25, 0, 40, 0, 50, 0, 75, 0, 85, 0, 100, 0, 100, 0}` (%).

Defaults when an item is absent: offset constant 0; fan-boost 90 C / 3; down-clock 95 C / 3; critical 105 C / 5; shutdown 135 C /
5; fan min 0 %, max 100 %, PWM frequency 0 (use the perf table divisor), bump period 500 ms, slow-down period 2000 ms, linear
range 40 - 85 C. Every hysteresis is raised to at least 2. A duty above 100 is clamped to 100 and min is clamped to max.

### Temperature formula (on-die sensor, NV40 to Tesla)

`T = raw * slope_mult / slope_div + offset_num / offset_den + offset_constant - 8`, negative results clamped to 0. If any of the
four calibration values is 0, the sensor is unusable. `raw`:

- NV40 "new style" sensors: write `0x0015b0 = 0x80003fff`, read `0x0015b4 & 0x3fff`. Setup: clear bit 31 of 0x0015b8 first, and
  wait 20 ms after the first write. "Old style": write `0x0015b0 = 0xff`, read `0x0015b4 & 0xff`. Which style a chip has is given
  in [NV30NV40.md](NV30NV40.md).
- NV50 family: read `0x020014 & 0x3fff`.
- G84 and later have a calibrated sensor and hardware alarms; see [NV50Tesla.md](NV50Tesla.md) and
  [NVC0Fermi.md](NVC0Fermi.md). G84-style alarm registers: `0x020000 = 0x3ff` (enable rising/falling interrupts), shutdown
  temperature at 0x020480 and hysteresis at 0x020484, fan-boost at 0x0204c4, critical at 0x0204c0, down-clock at 0x020414; status
  at 0x020100 (bit 1 down-clock, bit 2 shutdown, bit 3 fan-boost, bit 4 critical; write 0xffffffff to acknowledge, then write
  0x10000 to PBUS interrupt status 0x001100). The hardware compares only temperatures; the driver emulates hysteresis by
  reprogramming a threshold when it is crossed.

### External sensors

The extdev table (main document section 12) can list an LM89 (type 0x02) or ADT7473 (type 0x70) on the primary I2C bus, at the
listed 8-bit address. Without such an entry, and unless the extdev table's "skip probe" flag is set, the reference probes this
list on the primary bus (7-bit addresses): w83l785ts 0x2d, w83781d 0x2d, adt7473 0x2e/0x2d/0x2c, f75375 0x2e, lm99 0x4c,
lm90 0x4c/0x4d, adm1021 0x18/0x19/0x1a/0x29/0x2a/0x2b/0x4c/0x4d/0x4e, lm63 0x18/0x4e. The offset constant also applies to
the external sensor.

### Threshold actions

| Threshold | Action when the temperature rises past it |
|---|---|
| fan boost | fan to 100 %, automatic fan mode |
| down-clock | drop to a lower performance level |
| critical | pause the GPU (engines halted) |
| shutdown | power the system off |

## 6. Fan table

BIT 'P' v2 +0x58, version 0x10 only. Header: `+1 header length`, `+2 entry length`, `+3 entry count`. Only entry 0 is used:

| Offset | Width | Field |
|---|---|---|
| +0x00 | u8 | type: 0 = on/off toggle; 1, 2 = PWM (others unknown) |
| +0x02 | u8 | minimum duty (%) |
| +0x03 | u8 | maximum duty (%) |
| +0x0b | u32 | bits 23:0: PWM frequency (Hz) |

If the fan table is missing or unparseable, the fan items of the thermal table are used. A fan table, when present, selects
linear fan control. Fan type values other than 0, 1 and 2 are unknown.

### Automatic fan control

- Trip-point mode: the current trip point is the last one (in table order) whose temperature is at or below the current
  temperature. Hysteresis: if the previously chosen trip point P satisfies `P.temp - P.hysteresis < T <= P.temp`, keep P. The duty
  is the trip point's duty, or 0 when no trip point applies.
- Linear mode: below the minimum temperature use the minimum duty; above the maximum use the maximum duty; in between,
  `duty = min_duty + (T - Tmin) * (max_duty - min_duty) / (Tmax - Tmin)` (integer arithmetic).
- "Other" mode: use the duty requested by the current performance level if one is set, else linear mode between 30 C and the
  fan-boost threshold temperature.

### Driving the fan

1. Find GPIO function 0x09 (fan). If its line is not 16 and its GPIO entry marks it as an input (log bit 1), there is no fan.
2. If the fan type is not "toggle" and the chip can read a PWM on that line, use PWM mode: the period is the PWM source clock
   divided by the frequency (fan table / thermal 0x26), or the perf table divisor when no frequency is given;
   `duty = (period * percent + 99) / 100`. On NV40 and earlier, and when the GPIO's log[0] bit 0 is set, the PWM is inverted:
   program `period - duty`. Reading back: `percent = duty * 100 / period` with the same inversion.
3. Otherwise drive the fan GPIO as a software PWM (nouveau `therm/fantog.c`; there is no on/off threshold): a period of 100 ms
   (10 Hz); at each timer event invert the line; after switching it on, wait `percent x period / 100`, after switching it off
   wait the rest of the period. At 0 % or 100 % the line stays in the matching state and no timer is set. The starting duty is
   100 %. The PWM output of the GPIO pin is switched off first, where the chip has one.
4. A tachometer is GPIO function 0x3d (fan sense).
5. Unless an immediate change is requested, move the duty towards the target in steps of at most 3 %, waiting the bump period
   (thermal 0x3b, ms) between raising steps and the slow-down period (0x3c, ms) between lowering steps.
6. An item 0x26 PWM frequency is taken only from the first 0x26 entry. Item 0x25 overrides the duty of the most recent 0x24
   trip point. The fan mode is "trip points" if any 0x24 item exists, else "linear" if a 0x46 item exists (trip points take
   precedence over linear), else "other".

## 7. Clock step (cstep) table

BIT 'P' v2 +0x34, version 0x10.

| Header offset | Field |
|---|---|
| +1 | header length |
| +2 | entry length |
| +3 | entry count |
| +4 | extra entry size |
| +5 | extra entry count |

Entries: u16 at +0, bits 8:5 = P-state id; byte +3 = index of the highest extra entry this P-state may use. Extra entries follow
the main entries (`table + header + count * length + x * size`): `+0 u16` frequency (MHz, x 1000 = kHz), `+2`, `+3` unknown,
`+4 u8` voltage id.

## 8. Boost table

BIT 'P' v2 +0x30, version 0x11.

| Header offset | Field |
|---|---|
| +1 | header length |
| +2 | entry length |
| +3 | sub-entry size |
| +4 | sub-entry count |
| +5 | entry count |

Entry: u16 at +0 bits 8:5 = P-state id; +2 u16 min (MHz), +4 u16 max (MHz). Sub-entries: +0 clock domain index, +1 percent,
+2 u16 min (MHz), +4 u16 max (MHz). Applying it to a requested frequency `f` of domain `d` in P-state `p`: clamp `f` to the
entry's [min, max]; then for the sub-entry with domain `d`, optionally scale by percent / 100 (the reference does this only when
"adjusting", not when building P-states), and clamp to the sub-entry's [min, max].

## 9. Virtual P-state (vpstate) table

BIT 'P' v2 +0x38, version 0x10.

| Header offset | Field |
|---|---|
| +1 | header length |
| +2 | entry length |
| +3 | sub-entry length |
| +4 | sub-entry count |
| +5 | entry count |
| +0x0f | base clock entry index |
| +0x10 | boost clock entry index (if header > 0x10) |
| +0x11 | TDP clock entry index (if header > 0x11) |

Entry: +0 P-state, +5 u16 graphics clock (MHz). The "base" and "boost" clocks are those of the entries named in the header (0xff
= none).

NVIDIA's virtual P-state table specification (version 0x10, GF11x - GM20x; Pascal changes it) gives: header 20 bytes (`+1` header
size 20, `+2` base entry size 5, `+3` domain frequency entry size 2, `+4` domain frequency count, `+5` entry count, `+0x11` index
of the "rated TDP" vP-state, which it calls the base clock; its field list (six bytes, 11 reserved, the index, 5 reserved) adds up
to 23 bytes although it gives the header size as 20, so locate entries with the header's own size byte); entry `+0` P-state (0xff = skip entry), `+1` - `+4` reserved, then one
u16 frequency (MHz, 0 = no limit) per clock domain, indexed by the clock domain enumeration; the non-zero one is the GPC clock.
Entry `i` is at `table + header size + i x (base size + count x domain size)`. Disagreement: the specification takes the base
clock from header +0x11, which nouveau calls the TDP index, while nouveau takes "base" from +0x0f (a byte the specification marks
reserved). Mainline follows its own reading; use +0x11 for the base clock.

## 10. Power budget table

BIT 'P' v2 +0x2c (token length at least 0x30), versions 0x20 and 0x30. Header: `+1 header length`, `+2 entry length`, `+3
entry count`, and the "cap" entry index at +0x09 (v0x20) or +0x0a (v0x30); 0xff = none; an index at or above the count is
invalid. Entry: `+0x02 u32 min`, `+0x06 u32 average`, `+0x0a u32 max`. The reference reports average as the power cap and max as
the critical power, in the unit Linux hwmon uses for power (microwatts), so nouveau treats the table values as uW. The BIT
specification calls this slot the "power policy table" but no NVIDIA layout of it is published; the unit stays nouveau's
assumption (see Open gaps in VideoBios.md).

## 11. Current sensor (iccsense) table

BIT 'P' v2 +0x28, versions 0x10 and 0x20. Header: `+1 header length`, `+2 entry length`, `+3 entry count`. Each entry is a
power rail:

| Version | Mode | Extdev | Resistors start |
|---|---|---|---|
| 0x10 | 1 if `(byte +1 & 0xf8) == 0xf8`, else 0 | byte +2 | +3 |
| 0x20 | byte +0 | byte +1 | +5 |

Only mode 1 rails are measured. The extdev index selects an extdev entry (INA209 0x4d, INA219 0x4c: one shunt; INA3221 0x4e:
three). Per shunt: `byte` shunt resistance in milliohms, then a byte whose bit 6 set means disabled. After the shunts, a u16
configuration value to write to the sensor's register 0 (16-bit, big-endian on the I2C bus) before reading.

Power of a shunt (uW): `vbus * vshunt * lsb / mohm` with 16-bit big-endian I2C register reads:

| Sensor | Shunt register (shift) | Bus register (shift) | lsb |
|---|---|---|---|
| INA209 | 3 (0) | 4 (3) | 40 |
| INA219 | 1 (0) | 2 (3) | 40 |
| INA3221, channel c | 1 + 2c (3) | 2 + 2c (3) | 320 |

The register values are shifted right by the given amount first.

GM107 graphics: if the iccsense table is version 0x20 with a header of at least 8 bytes, the u32 at table +4 is an init script
that must run during graphics init; save register 0x619444 before and restore it after (see [MaxwellPascal.md](MaxwellPascal.md)).

## 12. P0260 table (GM107 graphics)

BIT 'P' v2 +0x60, version 0x10. Header: `+1 header length`, `+2 entry count`, `+3 extra entry count`; entries and extra entries
are 4 bytes (u32), the extra entries following the entries. For entry `i` (only `i` below 5): write its value to the control
register of pair `i`, then write every extra entry, in order, to the data register of pair `i` (the same extra list for every
pair):

| Pair | Control | Data |
|---|---|---|
| 0 | 0x419ed8 | 0x419ee0 |
| 1 | 0x419ad0 | 0x419ad4 |
| 2 | 0x419ae0 | 0x419ae4 |
| 3 | 0x419af0 | 0x419af4 |
| 4 | 0x419af8 | 0x419afc |

Header +1 is the header length; entry length 4 and extra-entry size 4 are fixed. Entries beyond the fifth are ignored. The meaning
of the registers is not known.

## 13. Memory configuration

### RAM configuration index ("ramcfg")

1. `strap = (read32(0x101000) >> 2) & 0xf` (PEXTDEV_BOOT_0 bits 5:2).
2. If BIT 'M' is version 2 with length >= 7, and the M0203 table has an entry whose strap equals `strap`, the index is that
   entry's group.
3. Otherwise, if the 'M' token has a strap translation table, `index = table[strap]`; else `index = strap`.

The count of RAM configurations (`g` in the init opcodes) is the 'M' count byte.

### M0203 (memory types by strap), version 0x10

The BIT specification calls this the "memory information table" (BIT 'M' v2 +3); the MEM_INFO init opcode (0x9e) looks its entry
up from the memory strap and memory ID. Header: `+1 header length`, `+2 entry length`, `+3 entry count`, `+4 type` (0 = RAM
configuration), `+5 u16 pointer` (nouveau reads it but no source says what it points to). Entry: byte 0 bits 3:0 = memory type, bits 7:4 = strap; byte 1 bits 3:0 = group.

| Type | Memory |
|---|---|
| 0x0 | DDR2 |
| 0x1 | DDR3 |
| 0x2 | GDDR3 |
| 0x3 | GDDR5 |
| 0x6 | HBM2 |
| 0x8 | GDDR5X |
| 0x9 | GDDR6 |
| 0xf | skip (unused entry) |

### M0205 (training patterns), version 0x10

Header: `+1 header length`, `+2 entry length`, `+3 sub-entry size`, `+4 sub-entry count`, `+5 entry count`, `+6 u16 frequency`
(unknown use). Entry: byte 0 bits 3:0 = type. Sub-entry `r` (one per RAM configuration) holds data bytes; byte 0 of the
sub-entry for the current ramcfg is the M0209 entry index used for this entry.

### M0209 (training value packing), version 0x10

Header: `+1 header length`, `+2 entry length`, `+3 sub-entry size`, `+4 entry count`; one sub-entry per entry. Entry:

| Offset | Field |
|---|---|
| +0 bit 6 | flag "v00_40" (unknown) |
| +0 bits 5:0 | bits per value |
| +1 | modulo (values repeat every `modulo`) |
| +2 bit 6 | flag "v02_40" (unknown) |
| +2 bits 2:0 | remap mode: 1 = values are direct, 2 = values index entry `v03` |
| +3 | remap entry index (`v03`) |

The sub-entry is a bit-packed array: value `i` (0..511) is `(u32 at sub + (b / 8)) >> (b % 8) & ((1 << bits) - 1)` with
`b = (i % modulo) * bits`.

### GK104 GDDR5 training pattern upload

1. For each M0205 entry `e` (0..255, stop at the first missing one): its type selects a slot: 0, 1, 4, 6, 7, 8 or 9 (other types
   are ignored). Read the M0205 sub-entry for the current ramcfg; its byte 0 names an M0209 entry `m`. Decode 256 values from `m`
   into `t[slot]`. If `m`'s remap mode is 2, replace each value `v` by value `v` of M0209 entry `v03`; if the mode is neither 1
   nor 2, fail.
2. Slots 0, 1, 4, 6, 7, 8 and 9 must all be present (mask 0x3d3); otherwise fail.
3. For `i` in 0..0x2f and `j` in {0, 4}: `0x10f968 + j = i << 8`; `0x10f920 + j = t8[i] << 4 | t6[i]`; `0x10f918 + j = t0[i]`;
   `0x10f920 + j = 0x100 | t9[i] << 4 | t7[i]`; `0x10f918 + j = t1[i]`.
4. For `j` in {0, 4} and `i` in 0..0xff: `0x10f968 + j = i`; `0x10f900 + j = t4[i]`.

### GK104 rammap scripts

If the rammap table header is at least 0x15 bytes: byte +0x14 is a script count `n`, and the u32 at +0x10 points to `n` u32
script pointers. For each `i` other than the current RAM configuration field (`0x10f65c` bits 7:4): set `0x10f65c` bits 7:4 to `i`
and run script `i`. Then restore the field. Afterwards: clear bits 0x11000000 of 0x10f584, write `0x10ecc0 = 0xffffffff`, set
bit 4 of 0x10f160.

### Memory clock map (rammap), versions 0x10 and 0x11

Header: `+1 header length`, `+2 entry length`, `+3 sub-entry size`, `+4 sub-entry count`, `+5 entry count`. Entry `i` is at
`table + header + i * (length + subcount * subsize)`; its sub-entries (one per RAM configuration: "ramcfg" data) follow it.
Choose the entry with `min <= MHz <= max`.

Entry fields (names are offset_mask in hex; meanings unknown unless named):

| Version | Offset | Field |
|---|---|---|
| both | +0x00 u16 | min MHz |
| both | +0x02 u16 | max MHz |
| 0x10 | +0x04 | bit 1 "10_04_02", bit 3 "10_04_08" |
| 0x11 | +0x08 | bit 0 "11_08_01", bits 3:2 "11_08_0c", bit 4 "11_08_10" |
| 0x11 | +0x09 u32 | bits 8:0 "09_01ff", bits 17:9 "0a_03fe", bit 18 "0a_0400", bit 19 "0a_0800", bits 24:20 "0b_01f0", bit 25 "0b_0200", bit 26 "0b_0400", bit 27 "0b_0800" |
| 0x11 | +0x0d, +0x0e, +0x0f | bytes |
| 0x11 | +0x11 | bits 3:2 |

Sub-entry (ramcfg) fields:

| Version | Offset | Field |
|---|---|---|
| 0x10 | +0x01 | timing table index |
| 0x10 | +0x02 | bits 0..5 unknown flags; bit 6 = DLL off |
| 0x10 | +0x03 | bits 3:0 unknown |
| 0x10 | +0x04 | bit 0 unknown; bit 3 = FBVDDQ (raise memory voltage) |
| 0x10 | +0x05 .. +0x08 | bytes, unknown |
| 0x10 | +0x09 | bits 3:0, bits 7:4 unknown |
| 0x11 | +0x00 | timing table index |
| 0x11 | +0x01 | bits 0..4, 6, 7 unknown; bit 5 = DLL off |
| 0x11 | +0x02 | bits 1:0, 2, 3, 4, 6, 7 unknown |
| 0x11 | +0x03 | bits 3:0, bits 5:4, bits 7:6, bits 7:4 unknown |
| 0x11 | +0x04, +0x06 | bytes |
| 0x11 | +0x07 | bits 1, 2, 3, 4, 6, 7 |
| 0x11 | +0x08 | bits 0..5 |
| 0x11 | +0x09 | byte |

NVIDIA's memory clock table specification (version 0x11, the table nouveau calls rammap 0x11) names some of these fields. Header:
26 bytes; `+2` base entry size (20), `+3` strap entry size (26), `+4` strap entries per entry, `+5` entry count. Base entry:

| Offset | Field (NVIDIA) | Nouveau name |
|---|---|---|
| +0x00 u16 | bits 13:0 minimum frequency (MHz), bits 15:14 reserved | min MHz |
| +0x02 u16 | bits 13:0 maximum frequency (MHz), bits 15:14 reserved | max MHz |
| +0x04 - +0x08 | reserved | +0x08 flags "11_08_*" |
| +0x09 u32 | read/write config 0: bits 8:0 read setting 0, bits 17:9 write setting 0, bits 24:20 read setting 1; bits 19:18 and 31:25 reserved | "09_01ff", "0a_03fe", "0b_01f0"; nouveau also reads bits 18, 19, 25, 26, 27 |
| +0x0d u32 | read/write config 1: bits 3:0 read setting 0, 7:4 write setting 0, 11:8 read setting 1, 15:12 write setting 1, 19:16 read setting 2, 23:20 write setting 2, 31:24 timing setting 0 | bytes +0x0d - +0x10 |
| +0x11 - +0x13 | reserved | +0x11 bits 3:2 |

Strap entry (one per RAM configuration; nouveau's ramcfg 0x11):

| Offset | Field (NVIDIA) |
|---|---|
| +0x00 | memory tweak (timing) table index |
| +0x01 | bit 7: alignment mode, 0 = phase detector (default), 1 = pin; bits 6:0 reserved |
| +0x02 - +0x07 | reserved |
| +0x08 | bit 7: GDDR5 MRS7 enable; bits 6:0 reserved |
| +0x09 | reserved |
| +0x0a | bit 6: GDDR5X internal VrefC, 0 = 70 % (default), 1 = 50 % |
| +0x0b - +0x19 | reserved |

The specification marks as reserved several bits that nouveau reads and programs (for example ramcfg 0x11 +0x01 bit 5, "DLL
off"). Mainline keeps using them; the published specification simply does not describe them.

Older boards without a rammap table (perf version 0x3x) carry a "ramcfg" inside each perf entry (size at least 11 bytes; entry
`+0x16` bits 5 and 6, `+0x17` bit 1 act as rammap flags):

| Offset | Field |
|---|---|
| +0x01 | timing index |
| +0x03 | bit 0, bit 1 unknown; bit 2 = DLL off; bit 3 unknown; bit 4 (as value 2) = RON; bit 7 = FBVDDQ |
| +0x04 | bits 1, 2, 5 unknown |
| +0x05 .. +0x09 | bytes |
| +0x0a | bits 3:0, 7:4 |

### Memory timing table

Pointer at BIT 'P' v1 +0x04 or v2 +0x08 (both u32).

| Version | Header length | Entry count | Entry length | Sub-entry count | Sub-entry size |
|---|---|---|---|---|---|
| 0x10 | +1 | +2 | +3 | 0 | 0 |
| 0x20 | +1 | +5 | +2 | +4 | +3 |

Version 0x10 entry (memory clocks in cycles):

| Offset | Field | Present when entry length >= |
|---|---|---|
| +0x00 | tWR | always |
| +0x01 | tWTR | always |
| +0x02 | CL | always |
| +0x03 | tRC | always |
| +0x05 | tRFC | always |
| +0x07 | tRAS | always |
| +0x09 | tRP | always |
| +0x0a | tRCD (read) | always |
| +0x0b | tRCD (write) | always |
| +0x0c | tRRD | always |
| +0x0d | unknown "13" | always |
| +0x0e bits 2:0 | ODT; also RON when the ramcfg version is 0x10 or later | always |
| +0x10 | unknown "16" | 17 |
| +0x12 | unknown "18" | 19 |
| +0x13 | CWL | 20 |
| +0x14 | unknown "20" | 21 |
| +0x15 | unknown "21" | 22 |
| +0x18 | unknown "24" (default 0xff) | 25 |

Absent optional fields are 0 (field "24": 0xff).

Version 0x20 entry: eleven u32 values at +0x00 ... +0x28. On GK104 they are written unchanged to the memory controller timing
registers: values 0 - 7 to 0x10f290 - 0x10f2ac, value 8 to 0x10f2cc, value 9 to 0x10f2e8, value 10 to 0x10f248 (see
[NVE0Kepler.md](NVE0Kepler.md) and [MemoryAndFifo.md](MemoryAndFifo.md)). Value 1 bits 4:0 = CL and bits 11:7 = CWL, value 2
bits 22:16 = WR (used to build GDDR3/GDDR5 mode registers). Then: u16 at +0x2c bits 5:0 and 12:6; byte +0x2e bits 1:0, 5:4,
7:6; byte +0x2f bits 1:0; byte +0x30 bits 2:0 and 7:3; u16 at +0x31 bits 2:0, 6:3, 10:7, 11, 14:12, 15. Nouveau has no names for
these.

NVIDIA's memory tweak table specification (version 0x20; header 6 bytes: `+2` base entry size 76, `+3` extended entry size 12,
`+4` extended entries per entry, `+5` entry count; the extended entries are all reserved) names the base entry fields. Bit
positions within +0x2f - +0x37 count from the least significant bit of byte +0x2f, in the order the specification lists them:

| Offset | Fields (bits) |
|---|---|
| +0x00 CONFIG0 | RC 7:0, RFC 16:8, RAS 23:17, RP 30:24 |
| +0x04 CONFIG1 | CL 6:0, WL 13:7, RD_RCD 19:14, WR_RCD 25:20 |
| +0x08 CONFIG2 | RPRE 3:0, WPRE 7:4, CDLR 14:8, WR 22:16, W2R_BUS 27:24, R2W_BUS 31:28 |
| +0x0c CONFIG3 | PDEX 4:0, PDEN2PDEX 8:5, FAW 16:9, AOND 23:17, CCDL 27:24, CCDS 31:28 |
| +0x10 CONFIG4 | REFRESH_LO 2:0, REFRESH 14:3, RRD 20:15, DELAY0 26:21 |
| +0x14 CONFIG5 | ADR_MIN 2:0, WRCRC 10:4, OFFSET0 17:12, DELAY0_MSB 19:18, OFFSET1 23:20, OFFSET2 27:24, DELAY0 31:28 |
| +0x18 - +0x2e | reserved |
| +0x2f - +0x37 | drive strength 1:0 (DDR2: MR1 bit 1 output impedance; DDR3: unused; GDDR3 and GDDR5: MR1 bits 1:0), Voltage0 4:2, Voltage1 7:5, Voltage2 10:8, R2P 15:11 (minimum read-to-precharge cycles, same bank), Voltage3 18:16, Voltage4 22:20, Voltage5 26:24, RDCRC 35:32; the rest reserved |
| +0x38 TIMING22 | RFCSBA 9:0, RFCSBR 17:10 |
| +0x3c - +0x4b | reserved |

Nouveau's CL (value 1 bits 4:0), CWL (value 1 bits 11:7) and WR (value 2 bits 22:16) fall inside CONFIG1 CL, WL and CONFIG2 WR;
its byte +0x2f bits 1:0 is the drive strength and its byte +0x30 fields are Voltage2 and R2P. Its other fields at +0x2c - +0x32
do not line up with named fields (the specification calls +0x2c - +0x2e reserved).
