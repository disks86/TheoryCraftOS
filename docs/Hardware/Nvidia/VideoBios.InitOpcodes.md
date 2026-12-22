# NVIDIA video BIOS: init script opcodes

Companion to [VideoBios.md](VideoBios.md). This file gives the byte layout and the exact effect of every opcode of the NVIDIA
video BIOS init script language ("devinit scripts"), the state the interpreter keeps, and the helper tables the opcodes refer to.
The scripts are found through the init table (section 7 of the main document); the same interpreter also runs the output scripts
of the LVDS, TMDS, display (IED) and DisplayPort tables.

All multi-byte operands are little-endian and unaligned. Offsets in the layout column are from the opcode byte (+0). "Length" is
the number of bytes the opcode occupies, including variable parts. A script ends at opcode 0x71 (DONE); an unknown opcode is a
fatal parse error (abort the script and report it; the scripts have no length field, so parsing cannot resume).

## 1. Interpreter state

| State | Width | Meaning |
|---|---|---|
| offset | 16 bits (ROM address; images beyond the first are reached through the relocation in main section 6) | Address of the next opcode. 0 stops the current (nested) run. |
| execute | 8 bits | Execution flags, below. Starts at 1 for a normal run, 0 for a parse-only walk. |
| repeat / repend | 16 bits each | Start of the body of the innermost REPEAT and the address after its END_REPEAT. |
| nested | counter | Depth of SUB / SUB_DIRECT / REPEAT nesting. |
| outp | DCB entry or none | The output the script runs for (display scripts). Gives OR, link, I2C index, connector, DP flags. |
| head | -1 or 0..3 | Head the script runs for. -1 for the boot scripts. |
| or, link | -1 / 0 or value | Output resource index (-1 = none) and SOR link mask (1 = A, 2 = B, 3 = both; 0 = none) given by the caller. A script that uses the OR or link modifier without them is in error (the reference logs it and uses 0). |
| ramcfg | 32 bits | Cached memory-configuration index, bit 31 = valid. |

### Execute flags

| Bit | Value | Meaning |
|---|---|---|
| 0 | 0x01 | Running (set at start of a real run). |
| 1 | 0x02 | Condition false: register, port, I2C and AUX accesses are suppressed. |
| 2 | 0x04 | Forced: accesses happen even while bit 1 is set (used by opcodes that must always act). |

An access takes effect when `execute == 0x01`, or when `(execute & 0x05) == 0x05` (running and forced, whatever bit 1 says).
Every register/port/I2C/AUX read helper returns 0 (I2C/AUX: an error) when the access does not take effect, and every write is
dropped. Delays (TIME, LTIME, CONDITION_TIME) also obey the test.

- "Condition false" (`set false`) ORs 0x02 into execute. RESUME (`set true`) clears bit 1. NOT XORs bit 1.
- "Force on" ORs 0x04; "force off" clears it. Forced opcodes bracket their work with force on/off.

Conditions do not nest: a false condition stays false until RESUME, NOT, or the end of the script. In nouveau a sub-script (SUB,
SUB_DIRECT, REPEAT body) shares the execute byte of its caller. The NVIDIA devinit specification records that engines differ: the
x86 VBIOS, the PMU devinit engine and the UEFI driver save the condition flag before SUB / SUB_DIRECT and restore it afterwards
(the sub-script starts with its caller's flag, and whatever it does to the flag is undone on return), while NVIDIA's own driver
(RM) shares it as nouveau does. Since the scripts are written for the VBIOS engine, save and restore it. REPEAT ignores the flag
itself; the repeated opcodes use it normally. The specification also says DONE should be preceded by RESUME if the flag may be
"skip", and that an engine must run the opcodes as written instead of recognising and replacing sequences.

### Register address modifiers (NV50 and later)

Before every 32-bit register access the interpreter rewrites the address:

1. Clear bits 1:0 (all chips).
2. NV50 and later only: if bit 31 is set, clear it and add `head * 0x800` (the script's head; a script without a head is an
   error and adds 0).
3. NV50 and later only: if bit 30 is set, clear it and add `or * 0x800`; then, if bit 29 is set, clear it and add `0x80` when the
   output uses SOR link B (link mask 2), else 0.
4. Any bit still set outside `0x00fffffc` is reported as suspicious; the address is used as it is.

The NVIDIA devinit specification names the three bits DEVINIT_USE_DPIPE (bit 31, head x 0x800), DEVINIT_USE_DEVICE (bit 30,
output resource x 0x800) and DEVINIT_USE_SUBLINK (bit 29, sublink index x 0x80, valid only together with bit 30), all from core6
(G80). It defines the bit 29 input as the sublink index (0 = link A, 1 = link B), which is what nouveau's display code derives
from the link mask; see VideoBios.md section 7 for the devinit run that passes it wrongly. The display-method opcodes (0x1e, 0x2e,
0x95) have their own flag bits in the top nibble of the method offset (use head, use DAC, use SOR, use PIOR); the specification
does not give their bit positions.
5. The chip-specific filter (GT215 partitions, below) may turn the address into 0xffffffff, which means "no access" (reads return
   0, writes are dropped).

On GT215, GT216 and GT218 (chipsets 0xa3, 0xa5, 0xa8) some ranges are per memory partition; an access in these ranges to a
partition that does not exist (fused off) must be skipped: on some boards (Quadro 400) the scripts' RAM_RESTRICT_ZM_REG_GROUP
writes to absent partitions upset the register interface for a while. Read 0x001540 once and cache it. The partition count
is `popcount((read32(0x001540) >> 16) & 0xff)`; the partition
of an address is `(addr / step) & 7`, and an address (inclusive range below) whose partition is at or above the count is turned
into "no access". (The count assumes the enabled partitions are the lowest-numbered ones.)

| Range | Step |
|---|---|
| 0x100720 - 0x1008bc | 4 |
| 0x100a20 - 0x100adc | 4 |
| 0x100d80 - 0x100ddc | 4 |
| 0x110000 - 0x110f9c | 4 |
| 0x111000 - 0x11103c | 8 |
| 0x111080 - 0x1110fc | 4 |
| 0x111120 - 0x1111fc | 4 |
| 0x111300 - 0x1114bc | 4 |

### VGA port and indexed register access

- `port` operands are 16-bit legacy VGA I/O port numbers (0x3c0 - 0x3df). The interpreter does not use x86 I/O: on NV50 and
  later the port is at BAR0 `0x601000 + port`; before NV50, CRTC (0x3d4/0x3d5), attribute (0x3c0/0x3c1) and input status
  (0x3da) ports are at `0x601000 + head * 0x2000 + port` (PCIO), and misc (0x3c2/0x3cc), sequencer (0x3c4/0x3c5) and graphics
  (0x3ce/0x3cf) ports are at `0x0c0000 + head * 0x2000 + port` (PVIO). Before NV40 head is always 0 for PVIO.
- A non-indexed port access (INIT_IO) also uses the script's head; with no head (-1, the boot scripts) the reference computes a
  negative head offset before NV50, which is a bug: use head 0.
- Port numbers are written for colour mode (0x3d4, 0x3da). The NVIDIA devinit specification requires an engine to move them to
  the monochrome addresses (0x3b4, 0x3ba) when the VGA misc output register selects mono, and to keep track of the attribute
  controller's index/data flip-flop (on standard VGA hardware a read of the input status register puts it back to "index").
- An indexed access (`port`, `index`) writes the index byte to `port` and reads or writes the data byte at `port + 1`.
  0x3d4 is CRTC (CRxx), 0x3c4 the sequencer (SRxx), 0x3ce the graphics controller (GRxx).
- The head used for an indexed access is the script's head (0 when the script has none). Before NV50, a write to CR44 (the
  head-owner register, present only on head 0) first sets the script's head to 0, and a write of value 3 to CR44 then sets it to
  1; the change persists for the rest of the script and happens even when the write itself is suppressed.
- The extended CRTC registers must be unlocked before a script runs: write 0x57 to CR1F (pre-NV50; CR3F on the NV50 VGA
  emulation), and on NV11 also on head 1 unless `0x001084` bit 28 is set. Lock again with 0x99 afterwards.

### I2C bus index operand

| Value | Bus |
|---|---|
| 0x00 - 0x7f | That entry of the I2C (CCB) table. |
| 0x80 | The primary bus (DCB I2C default index 0, from the DCB header). |
| 0x81 | The secondary bus (DCB I2C default index 1). |
| 0xfe | The DDC (EDID) bus of the script's output, DCB word 0 bits 7:4 (NVIDIA devinit specification; nouveau does not handle it). |
| 0xff | Primary, or secondary if the script's output has its "I2C upper default" flag (DCB conf bit 20). |

NVIDIA's devinit specification names these USE_PRIMARY_I2C (0x80), USE_SECONDARY_I2C (0x81), USE_DCB_DDC (0xfe, from core6) and
USE_DCB_I2C (0xff: the external-device bus of the output being worked on; the specification says the opcode does nothing when no
output is selected).

Address operands in every I2C opcode are 8-bit write addresses; the 7-bit address is `byte >> 1`. The NVIDIA devinit
specification states this for all I2C opcodes, I2C_CONDITION (0x5e) included, with the examples SiI178 = 0x70 and CX871 = 0x88.
Nouveau uses the 0x5e byte unshifted, which addresses the wrong device: shift it as for the other opcodes. A register access is a
one-byte register number write followed by a one-byte read or write. While the condition flag says "skip", an I2C opcode must not
put any traffic on the bus (specification), though an engine may still claim and release the bus.

### Shift operand

A shift byte below 0x80 shifts right by that amount; a byte of 0x80 or more shifts left by `0x100 - byte`.

### Condition tables

All three tables are found through the init table (main document section 7).

| Table | Entry size | Layout | True when |
|---|---|---|---|
| Condition | 12 | +0 reg u32, +4 mask u32, +8 value u32 | `(read32(reg) & mask) == value` (reg goes through the address modifiers) |
| IO condition | 5 | +0 port u16, +2 index u8, +3 mask u8, +4 value u8 | `(vga_read(port, index) & mask) == value` |
| IO flag condition | 9 | +0 port u16, +2 index, +3 mask, +4 shift, +5 data u16 (ROM pointer), +7 dmask, +8 value | `rom8(data + ((vga_read(port, index) & mask) >> shift)) & dmask == value` |

The `shift` of the IO flag condition is a plain right shift (not the signed shift operand).

### Macro tables

The init table lists a macro index table (+2) and a macro table (+4). The macro table holds 8-byte `{+0 reg u32, +4 data u32}`
register writes. The macro index table holds 2-byte entries, one per macro number: `+0` index of the first macro-table entry,
`+1` number of entries (envytools `nvbios`, which prints the two bytes as "index x count"). The NVIDIA devinit specification
says INIT_MACRO `m` takes the index from macro-index entry `m` and starts at `macro_table + index * 8`. So INIT_MACRO `m`:

1. `i = rom8(macro_index + 2m)`, `n = rom8(macro_index + 2m + 1)`.
2. For `k` in 0..n-1: `R[rom32(macro_table + (i + k) * 8)] = rom32(macro_table + (i + k) * 8 + 4)`.

Nouveau skips the index table and writes only macro-table entry `m` (one register). The two agree only when the index table maps
every macro to itself with a count of 1. A driver should follow the specification.

### Script table and SUB

The script table is an array of u16 ROM pointers, terminated by 0. INIT_SUB `n` runs the script whose pointer is at
`script_table + n * 2`. On BMP-only VBIOSes older than BMP 5.10 there is no script table: the two scripts are the u16 pointers at
BMP +14 (BMP major version below 2) or BMP +18 (major 2 and later) and the word after it; indexes above 1 are invalid there.

### XLAT table

INIT_XLAT reads `xlat_table + index * 2` (u16 pointer to a byte array, 0 = invalid) and returns `rom8(pointer + value)`.

### TMDS register selection (opcodes 0x4f and 0x50)

The `tmds` operand selects a pair of RAMDAC registers (control at R, data at R + 4) on NV17 through NV4x:

| tmds | Control register |
|---|---|
| 0x00 | 0x6808b0 (head 0, TMDS output A) |
| 0x01 | 0x6808b8 (head 0, output B) |
| 0x02 | 0x6828b0 (head 1, output A) |
| 0x03 | 0x6828b8 (head 1, output B) |
| 0x04 - 0x7f | invalid (no access) |
| 0x80 | `0x6808b0 + off[or]`, off = {0, 0, 8, 0, 0x2000, 0, 0, 0, 0x2008, 0, 0, 0, 0x2000} indexed by the output's OR bit mask |
| 0x81 | as 0x80, then XOR 8 (the other output of the pair) |

0x80 and 0x81 need an output; without one the opcode does nothing.

## 2. Opcode list

| Op | Name | Length | Forced | Condition opcode |
|---|---|---|---|---|
| 0x32 | IO_RESTRICT_PROG | 11 + 4 n | | |
| 0x33 | REPEAT | 2 | | |
| 0x34 | IO_RESTRICT_PLL | 12 + 2 n | | |
| 0x36 | END_REPEAT | 1 | | |
| 0x37 | COPY | 11 | | |
| 0x38 | NOT | 1 | | yes |
| 0x39 | IO_FLAG_CONDITION | 2 | | yes |
| 0x3a | GENERIC_CONDITION | 3 (+ size when unknown) | | yes |
| 0x3b | IO_MASK_OR | 2 | | |
| 0x3c | IO_OR | 2 | | |
| 0x47 | ANDN_REG | 9 | | |
| 0x48 | OR_REG | 9 | | |
| 0x49 | INDEX_ADDRESS_LATCHED | 18 + 2 n | | |
| 0x4a | IO_RESTRICT_PLL2 | 11 + 4 n | | |
| 0x4b | PLL2 | 9 | | |
| 0x4c | I2C_BYTE | 4 + 3 n | | |
| 0x4d | ZM_I2C_BYTE | 4 + 2 n | | |
| 0x4e | ZM_I2C | 4 + n | | |
| 0x4f | TMDS | 5 | | |
| 0x50 | ZM_TMDS_GROUP | 3 + 2 n | | |
| 0x51 | CR_INDEX_ADDRESS_LATCHED | 5 + n | | |
| 0x52 | CR | 4 | | |
| 0x53 | ZM_CR | 3 | | |
| 0x54 | ZM_CR_GROUP | 2 + 2 n | | |
| 0x56 | CONDITION_TIME | 3 | | yes |
| 0x57 | LTIME | 3 | | |
| 0x58 | ZM_REG_SEQUENCE | 6 + 4 n | | |
| 0x59 | PLL_INDIRECT | 7 | | |
| 0x5a | ZM_REG_INDIRECT | 7 | | |
| 0x5b | SUB_DIRECT | 3 | | |
| 0x5c | JUMP | 3 | | |
| 0x5e | I2C_IF | 6 | yes (for the read) | yes |
| 0x5f | COPY_NV_REG | 22 | | |
| 0x62 | ZM_INDEX_IO | 5 | | |
| 0x63 | COMPUTE_MEM | 1 | yes | |
| 0x65 | RESET | 13 | yes | |
| 0x66 | CONFIGURE_MEM | 1 | yes | |
| 0x67 | CONFIGURE_CLK | 1 | yes | |
| 0x68 | CONFIGURE_PREINIT | 1 | yes | |
| 0x69 | IO | 5 | | |
| 0x6b | SUB | 2 | | |
| 0x6d | RAM_CONDITION | 3 | | yes |
| 0x6e | NV_REG | 13 | | |
| 0x6f | MACRO | 2 | | |
| 0x71 | DONE | 1 | | |
| 0x72 | RESUME | 1 | | yes |
| 0x73 | STRAP_CONDITION | 9 | | yes |
| 0x74 | TIME | 3 | | |
| 0x75 | CONDITION | 2 | | yes |
| 0x76 | IO_CONDITION | 2 | | yes |
| 0x77 | ZM_REG16 | 7 | | |
| 0x78 | INDEX_IO | 6 | | |
| 0x79 | PLL | 7 | | |
| 0x7a | ZM_REG | 9 | | |
| 0x87 | RAM_RESTRICT_PLL | 2 + 4 g | | |
| 0x8c | RESET_BEGUN | 1 | | |
| 0x8d | RESET_END | 1 | | |
| 0x8e | GPIO | 1 | | |
| 0x8f | RAM_RESTRICT_ZM_REG_GROUP | 7 + 4 g m | | |
| 0x90 | COPY_ZM_REG | 9 | | |
| 0x91 | ZM_REG_GROUP | 6 + 4 n | | |
| 0x92 | RESERVED | 1 | | |
| 0x96 | XLAT | 17 | | |
| 0x97 | ZM_MASK_ADD | 13 | | |
| 0x98 | AUXCH | 6 + 2 n | | |
| 0x99 | ZM_AUXCH | 6 + n | | |
| 0x9a | I2C_LONG_IF | 7 | | yes |
| 0xa9 | GPIO_NE | 2 + n | | |
| 0xaa | RESERVED | 4 | | |

`n` is a count operand of the opcode, `g` the RAM configuration group count (main section 9: byte +2 of BIT 'M' version 1, or
byte +0 of version 2), and `m` the `num` operand of 0x8f. The opcodes above are the ones nouveau implements; it rejects every
other value. NVIDIA's devinit specification defines 143 opcodes in all, among them 0x10 - 0x2e (data-buffer opcodes), 0x31,
0x35, 0x55, 0x5d, 0x61, 0x6a, 0x6c, 0x70, 0x7b - 0x86, 0x88 - 0x8b, 0x95, 0x9b - 0x9e, 0xa0 - 0xa4, 0xa6 - 0xa8, 0xab - 0xb4
(not 0xb2) and 0xff, which nouveau lacks. Their layouts are in the generated table [VideoBios.DevinitSpec.md](VideoBios.DevinitSpec.md)
and their effects in section 5 below. Nouveau's 0x92 (1 byte) is the specification's SPREAD (program spread spectrum for every
non-pixel clock whose DCB entry enables it; deprecated) and its 0xaa (4 bytes) is VDT (`+1` voltage-device-table entry, `+2` s16
temperature in signed 11.5 fixed point, reserved; asks the PMU to set NVVDD from that entry); the lengths agree.

## 3. Opcode reference

Notation: `R[x]` is a 32-bit register (after the address modifiers), `VGA[port][index]` an indexed VGA register, `rom8/16/32(a)`
a ROM read, `I2C[bus][addr][reg]` a one-byte I2C register, `AUX[addr]` a one-byte DisplayPort AUX (DPCD) access through the
output's AUX channel. "pll_set(id, kHz)" programs a PLL (main document section 12) where `id` is a register address (or, for
0x87, a PLL type); frequencies are in kHz.

### 0x32 IO_RESTRICT_PROG

| Offset | Size | Field |
|---|---|---|
| +1 | 2 | port |
| +3 | 1 | index |
| +4 | 1 | mask |
| +5 | 1 | shift |
| +6 | 1 | count |
| +7 | 4 | reg |
| +11 | 4 x count | values |

`sel = (VGA[port][index] & mask) >> shift`. If `sel < count`, `R[reg] = values[sel]`. The selector is normally a strap value
held in a CRTC scratch register.

### 0x33 REPEAT and 0x36 END_REPEAT

REPEAT: `+1 count`. The body is the opcodes between REPEAT and the matching END_REPEAT (1 byte). The interpreter runs the body
`count` times as a nested run: END_REPEAT, when inside a REPEAT, records the address after itself and ends the nested run (sets
offset 0). After the last iteration execution continues after END_REPEAT. REPEATs nest; the outer repeat state is saved and
restored.

Edge case: with `count == 0` the body is not run as a nested run, and execution continues right after the REPEAT opcode, so the
body then runs once at the outer level and its END_REPEAT is a no-op when there is no enclosing REPEAT. A driver that wants to
match the reference behaviour must reproduce this.

### 0x34 IO_RESTRICT_PLL

| Offset | Size | Field |
|---|---|---|
| +1 | 2 | port |
| +3 | 1 | index |
| +4 | 1 | mask |
| +5 | 1 | shift |
| +6 | 1 | iofc (signed) |
| +7 | 1 | count |
| +8 | 4 | reg (PLL register) |
| +12 | 2 x count | frequencies, u16, units of 10 kHz |

`sel = (VGA[port][index] & mask) >> shift`; for the entry `sel`, `kHz = freq * 10`; if `iofc > 0` and IO flag condition `iofc`
is true, double it; then pll_set(reg, kHz).

Disagreement: the NVIDIA devinit specification (core3 - core4r2, deprecated) makes the PLL register a u16 at +8, so the frequencies
start at +10 and the length is `10 + 2n`; nouveau and envytools read a u32 at +8 (`12 + 2n`). The specification also says a
register of 0 means "do not program". Mainline uses the 32-bit form. The opcode only occurs in pre-NV40 images.

### 0x37 COPY

| Offset | Size | Field |
|---|---|---|
| +1 | 4 | reg |
| +5 | 1 | shift (shift operand) |
| +6 | 1 | smask |
| +7 | 2 | port |
| +9 | 1 | index |
| +10 | 1 | mask |

`VGA[port][index] = (VGA[port][index] & mask) | (shift(R[reg]) & smask)`.

### 0x38 NOT

Inverts the condition flag (execute XOR 0x02).

### 0x39 IO_FLAG_CONDITION

`+1 cond`. If IO flag condition `cond` is false, set false.

### 0x3a GENERIC_CONDITION

| Offset | Size | Field |
|---|---|---|
| +1 | 1 | cond |
| +2 | 1 | size (bytes of extra data that follow, for unknown conditions) |

| cond | Name | False when |
|---|---|---|
| 0 | INT_DP | The output's connector (DCB connector table) is not eDP (0x47). |
| 1 | USE_SPPLL0 | The DP output entry that matches the output (type DP, `or \| link << 6`) does not have flag bit 0. |
| 2 | USE_SPPLL1 | As 1, flag bit 1. If there is no output or no matching DP entry, the condition is left unchanged. |
| 3, 4 | (reserved for more SPPLLs) | Unknown: skip `size` bytes. |
| 5 | ASSR_SUPPORT | DPCD register 0x00d (eDP configuration capability) bit 0 is clear. |
| 6 | FINISH_VCO_CAL_IN_DEVINIT | (specification only) True when the script itself must finish the TMDS VCO calibration. Nouveau does not know this id and skips `size` bytes, leaving the flag unchanged. |
| 7 | NO_PANEL_SEQ_DELAYS | Nouveau: always false. Specification: true when the panel will not lose power (in self refresh, or when the driver captures supervisor scripts), so the IED script may take its variant without panel-sequencer delays. |
| 0xff | INVALID | Condition switched off: skip `size` bytes, flag unchanged. |
| other | | Not evaluated; skip `size` bytes. |

The `size` operand is the length of a condition-specific data block that follows the opcode. The NVIDIA devinit specification
added it so that an engine that does not know a condition id can step over its block; none of the defined ids 0 - 7 has a data
block, so for them the opcode is 3 bytes long. Rule for a driver: known id, length 3; unknown or 0xff, length 3 + `size`. (The
specification lists the opcode for core70 and later and as "ignores the condition flag" for its own execution; it still sets
"skip" when the condition is false.)

### 0x3b IO_MASK_OR and 0x3c IO_OR

`+1 index`. With the output's OR number `or`: IO_MASK_OR clears bit `or` of CR[index]; IO_OR sets it. The NVIDIA devinit
specification names them RESETBIT_CRTC_OUTDEV and SETBIT_CRTC_OUTDEV (core70 and later; e.g. bit 0 for SOR 0).

### 0x47 ANDN_REG and 0x48 OR_REG

`+1 reg u32`, `+5 mask u32`. ANDN_REG: `R[reg] &= ~mask`. OR_REG: `R[reg] |= mask`.

### 0x49 INDEX_ADDRESS_LATCHED

| Offset | Size | Field |
|---|---|---|
| +1 | 4 | creg (control register) |
| +5 | 4 | dreg (data register) |
| +9 | 4 | mask |
| +13 | 4 | data |
| +17 | 1 | count |
| +18 | 2 x count | pairs {address byte, data byte} |

For each pair: `R[dreg] = data_byte`; then `R[creg] = (R[creg] & mask) | data | address_byte`.

### 0x4a IO_RESTRICT_PLL2

As IO_RESTRICT_PROG (same 11-byte header), but the values are u32 frequencies in kHz and the selected one is passed to
pll_set(reg, kHz).

### 0x4b PLL2

`+1 reg u32`, `+5 freq u32` (kHz). pll_set(reg, freq).

### 0x4c I2C_BYTE

| Offset | Size | Field |
|---|---|---|
| +1 | 1 | bus index |
| +2 | 1 | address (8-bit; 7-bit = >> 1) |
| +3 | 1 | count |
| +4 | 3 x count | {reg, mask, data} |

For each triplet: read `I2C[bus][addr][reg]`; if the read fails skip the triplet; else write `(value & mask) | data`.

### 0x4d ZM_I2C_BYTE

As I2C_BYTE but the entries are {reg, data} pairs and each is written without reading.

### 0x4e ZM_I2C

`+1 bus`, `+2 address`, `+3 count`, then `count` bytes. Sends one I2C write message of `count` bytes (no register number:
the first byte is whatever the device expects). Only if the access takes effect.

### 0x4f TMDS

| Offset | Size | Field |
|---|---|---|
| +1 | 1 | tmds selector (section 1) |
| +2 | 1 | address (TMDS register index) |
| +3 | 1 | mask |
| +4 | 1 | data |

With control register `C`: `R[C] = address | 0x10000` (latch for read); `R[C + 4] = data | (R[C + 4] & mask)`; `R[C] = address`
(commit write). If the selector does not give a register, nothing happens.

### 0x50 ZM_TMDS_GROUP

`+1 tmds`, `+2 count`, then `count` pairs {address, data}: for each, `R[C + 4] = data`, then `R[C] = address`.

### 0x51 CR_INDEX_ADDRESS_LATCHED

| Offset | Size | Field |
|---|---|---|
| +1 | 1 | addr0 (CR index of the address latch) |
| +2 | 1 | addr1 (CR index of the data register) |
| +3 | 1 | base (first address) |
| +4 | 1 | count |
| +5 | count | data bytes |

Save CR[addr0]; for each data byte: CR[addr0] = base++, CR[addr1] = data; then restore CR[addr0].

### 0x52 CR

`+1 index`, `+2 mask`, `+3 data`: `CR[index] = (CR[index] & mask) | data`.

### 0x53 ZM_CR

`+1 index`, `+2 data`: `CR[index] = data`.

### 0x54 ZM_CR_GROUP

`+1 count`, then `count` pairs {index, data}: `CR[index] = data`.

### 0x56 CONDITION_TIME

`+1 cond`, `+2 timeout`. The NVIDIA devinit specification (name POLL_NV) defines `timeout` as the longest time the opcode may
take, in units of 100 ms; the poll rate is the engine's choice and is normally faster. Poll condition-table entry `cond` until it
is true or `timeout x 100` ms have passed; on timeout set false, otherwise leave the flag as it was (so a script usually follows
it with RESUME).

Nouveau instead polls up to `min(timeout * 50, 100)` times, 20 ms apart, which waits up to `timeout` seconds but never more than
2 s. The two agree only for `timeout` 20 (2 s). Follow the specification.

### 0x57 LTIME

`+1 ms u16`. Wait `ms` milliseconds (if the access test passes).

### 0x58 ZM_REG_SEQUENCE

`+1 base u32`, `+5 count`, then `count` u32 values: value `i` is written to `R[base + 4 * i]` (consecutive registers). Compare
ZM_REG_GROUP (0x91), which writes every value to the same register.

### 0x59 PLL_INDIRECT

`+1 reg u32`, `+5 pointer u16`. `kHz = rom16(pointer) * 1000` (the ROM word is in MHz). pll_set(reg, kHz). envytools reads it the
same way.

The NVIDIA devinit specification gives 0x59 a different, variable-length layout, IO_RESTRICT_PROG_WM (core5, core6): `+1 port u16`,
`+3 index`, `+4 mask`, `+5 shift`, `+6 count`, `+7 reg u32`, `+11 and-mask u32`, then `count` u32 values. Effect: `sel =
(VGA[port][index] & mask) >> shift`; `R[reg] = (R[reg] & and-mask) | values[sel]`; no write when `reg` is 0; while skipping, only
the final read-modify-write is suppressed. Mainline follows the 7-byte reading. The two cannot both be right for one image, and a
wrong length derails the rest of the script; which one real images use is listed under "Needs a hardware test" in VideoBios.md.

### 0x5a ZM_REG_INDIRECT

The sources disagree on what this 7-byte opcode is:

| Source | Name | Layout | Effect |
|---|---|---|---|
| nouveau | ZM_REG_INDIRECT | +1 reg u32, +5 pointer u16 | reads `rom32(pointer)` and writes it to the register numbered `pointer` (not `reg`) |
| envytools `nvbios` (disassembler) | ZM_REG_INDIRECT | same | prints it as `R[reg] = rom32(pointer)` |
| NVIDIA devinit specification (core5, core6) | POLL_I2C | +1 I2C bus index, +2 device address (8-bit), +3 register, +4 mask, +5 compare value, +6 timeout in 10 ms units | read the I2C register until `(value & mask) == compare` or the timeout passes; on timeout or a failed read set false |

Both layouts are 7 bytes long, so a parse-only walk is not affected. Mainline (nouveau) follows its own reading; its write to
`pointer` is a bug even by that reading. No VBIOS dump was available to tell which reading the images use (see VideoBios.md,
"Needs a hardware test"). Until then: if the byte at +1 is a valid I2C bus index (below the CCB entry count, or 0x80, 0x81, 0xfe,
0xff) and the u16 at +5 does not point into the image, treat it as POLL_I2C; otherwise as `R[reg] = rom32(pointer)`; log which.

### 0x5b SUB_DIRECT

`+1 address u16`. If the access test passes, run the script at `address` as a nested run (it ends at its DONE), then continue
after this opcode. A failed nested run aborts the caller.

### 0x5c JUMP

`+1 address u16`. If the access test passes, continue at `address`; otherwise continue after the opcode.

### 0x5e I2C_IF

| Offset | Size | Field |
|---|---|---|
| +1 | 1 | bus index |
| +2 | 1 | address (8-bit; 7-bit = >> 1, see section 1) |
| +3 | 1 | reg |
| +4 | 1 | mask |
| +5 | 1 | data |

Force on; read `I2C[bus][addr >> 1][reg]`; if `(value & mask) != data`, set false; force off. The NVIDIA devinit specification
(I2C_CONDITION) says a failed read sets "skip" like a failed compare. (Nouveau stores the result in 8 bits, so a failed read's
negative error code is truncated and compared as a byte, which can match by accident, and it uses the address unshifted; do not
copy either.)

### 0x5f COPY_NV_REG

| Offset | Size | Field |
|---|---|---|
| +1 | 4 | sreg |
| +5 | 1 | shift (shift operand) |
| +6 | 4 | smask |
| +10 | 4 | sxor |
| +14 | 4 | dreg |
| +18 | 4 | dmask |

`R[dreg] = (R[dreg] & dmask) | ((shift(R[sreg]) & smask) ^ sxor)`.

### 0x62 ZM_INDEX_IO

`+1 port u16`, `+3 index`, `+4 data`: `VGA[port][index] = data`.

### 0x63 COMPUTE_MEM

Forced. Runs the chip's memory sizing/initialisation routine (NV04-family only; main section 9): on the chips where the boot
scripts use it, it detects the memory type, width and amount and programs PFB. Does nothing on chips without such a routine.

### 0x65 RESET

| Offset | Size | Field |
|---|---|---|
| +1 | 4 | reg |
| +5 | 4 | data1 |
| +9 | 4 | data2 |

Forced. `save = R[0x00184c]`; `R[0x00184c] &= ~0xf00` (PCI config shadow register 0x4c, bits 11:8); `R[reg] = data1`; wait 10 us;
`R[reg] = data2`; `R[0x00184c] = save`; `R[0x001850] &= ~1` (PCI config shadow 0x50 bit 0: ROM shadow enable off).

### 0x66 CONFIGURE_MEM

Only for BIOS major version 2 and below; on later versions it acts as DONE (ends the script). Forced.

1. `m = BMP memory init table + (CR3C >> 4) * 66` (66-byte records selected by the strap the PREINIT opcode stored in CR3C).
2. The sequence table is the BMP SDR sequence table, or the DDR sequence table if `rom8(m) & 1`.
3. `m += 6` (the data words follow a 6-byte record header: +0 flags, +2 MPLL u16 x10 kHz, +4 NVPLL u16 x10 kHz).
4. `SR01 |= 0x20` (screen off).
5. For each u32 register address in the sequence table until 0xffffffff: if the address is 0x10021c (CKE_NORMAL), 0x1002d0
   (CMD_REFRESH) or 0x1002d4 (CMD_PRECHARGE), write 1; otherwise take the next u32 from the record (`m += 4`), and write it unless
   it is 0xffffffff.

### 0x67 CONFIGURE_CLK

Major version 2 and below only (else DONE). Forced. With the record `m` of CONFIGURE_MEM step 1: pll_set(0x680500 (NVPLL),
`rom16(m + 4) * 10`); MPLL = `rom16(m + 2) * 10`, doubled if `rom8(m) & 1` (DDR); pll_set(0x680504, MPLL).

### 0x68 CONFIGURE_PREINIT

Major version 2 and below only (else DONE). Forced. `s = R[0x101000]` (PEXTDEV_BOOT_0 straps);
`CR3C = ((s << 2) & 0xf0) | ((s & 0x40) >> 6)` (low byte).

### 0x69 IO

| Offset | Size | Field |
|---|---|---|
| +1 | 2 | port |
| +3 | 1 | mask |
| +4 | 1 | data |

`port = (port & mask) | data` (8-bit, non-indexed). The reference reads mask and data as 16-bit values and keeps the low byte,
which gives the same bytes.

NV50 and later, when `port == 0x3c3` and `data == 1` (the VGA enable sequence): first perform this fixed sequence, then the write:

1. `R[0x614100] = (R & ~0xf0800000) | 0x00800000`; `R[0x00e18c] |= 0x00020000`; `R[0x614900] = (R & ~0xf0800000) | 0x00800000`.
2. `R[0x000200] &= ~0x40000000` (disable PDISPLAY); wait 10 ms.
3. `R[0x00e18c] &= ~0x00020000`; `R[0x000200] |= 0x40000000`.
4. `R[0x614100] = 0x00800018`; `R[0x614900] = 0x00800018`; wait 10 ms.
5. `R[0x614100] = 0x10000018`; `R[0x614900] = 0x10000018`.

(0x614100 and 0x614900 are the VPLL control registers of heads 0 and 1.) No source explains the sequence. The NVIDIA devinit
specification defines INIT_IO (0x69) as a plain read-modify-write of the port and says engines must run scripts as written rather
than interpret them, so the sequence is a nouveau workaround, not part of the opcode. What it works around is not recorded; see
VideoBios.md, "Needs a hardware test".

### 0x6b SUB

`+1 index`. If the script table has a non-zero pointer at `index` and the access test passes, run that script nested; continue
after the opcode.

### 0x6d RAM_CONDITION

`+1 mask`, `+2 value`. If `(R[0x100000] & mask) != value` (PFB_BOOT_0 low byte), set false.

### 0x6e NV_REG

`+1 reg u32`, `+5 mask u32`, `+9 data u32`: `R[reg] = (R[reg] & mask) | data`.

### 0x6f MACRO

`+1 macro`. Runs the register writes that macro-index entry `macro` names (section 1, "Macro tables"). Nouveau writes only
`R[rom32(macro_table + macro * 8)] = rom32(macro_table + macro * 8 + 4)`.

### 0x71 DONE

Ends the current run (offset = 0).

### 0x72 RESUME

Clears the condition flag (set true).

### 0x73 STRAP_CONDITION

`+1 mask u32`, `+5 value u32`. If `(R[0x101000] & mask) != value`, set false.

### 0x74 TIME

`+1 us u16`. Wait `us` microseconds; values of 1000 and above may be rounded to milliseconds as `(us + 900) / 1000`.

### 0x75 CONDITION

`+1 cond`. If condition-table entry `cond` is false, set false.

### 0x76 IO_CONDITION

`+1 cond`. If IO-condition entry `cond` is false, set false.

### 0x77 ZM_REG16

`+1 reg u32`, `+5 data u16`: `R[reg] = data` (zero-extended).

### 0x78 INDEX_IO

| Offset | Size | Field |
|---|---|---|
| +1 | 2 | port |
| +3 | 1 | index |
| +4 | 1 | mask |
| +5 | 1 | data |

`VGA[port][index] = (VGA[port][index] & mask) | data`. The reference reads `index` with a 16-bit read and keeps the low byte.

### 0x79 PLL

`+1 reg u32`, `+5 freq u16` (10 kHz units): pll_set(reg, freq * 10).

### 0x7a ZM_REG

`+1 reg u32`, `+5 data u32`: `R[reg] = data`. When `reg` is 0x000200 (PMC_ENABLE), bit 0 is forced on in the written value (keeps
the PMC itself enabled).

### 0x87 RAM_RESTRICT_PLL

`+1 type`, then `g` u32 frequencies (kHz), one per RAM configuration group. pll_set(PLL of `type`, frequency[ramcfg]) where
`type` is a PLL limits type (main section 12) and `ramcfg` the memory configuration index (main section 9).

### 0x8c RESET_BEGUN, 0x8d RESET_END

Markers; no effect.

### 0x8e GPIO

If the access test passes, reset every GPIO in the DCB GPIO table to its default state (main section 6, "GPIO reset").

### 0x8f RAM_RESTRICT_ZM_REG_GROUP

| Offset | Size | Field |
|---|---|---|
| +1 | 4 | addr |
| +5 | 1 | incr |
| +6 | 1 | num |
| +7 | 4 x g x num | values |

For `i` in 0..num-1: among the `g` values of row `i`, write the one at index `ramcfg` to `R[addr]`; then `addr += incr`.

The `ramcfg` index is read once and cached when the BIOS major version is 0x70 or later (re-reading the strap on later chips
disturbs the memory controller); before that it is recomputed at every use.

### 0x90 COPY_ZM_REG

`+1 sreg u32`, `+5 dreg u32`: `R[dreg] = R[sreg]`.

### 0x91 ZM_REG_GROUP

`+1 reg u32`, `+5 count`, then `count` u32 values, all written to `R[reg]` (a FIFO-style data port).

### 0x92 RESERVED (1 byte), 0xaa RESERVED (4 bytes)

Skipped.

### 0x96 XLAT

| Offset | Size | Field |
|---|---|---|
| +1 | 4 | saddr |
| +5 | 1 | sshift (shift operand) |
| +6 | 1 | smask |
| +7 | 1 | index (XLAT table) |
| +8 | 4 | daddr |
| +12 | 4 | dmask |
| +16 | 1 | shift (left shift) |

`v = shift(R[saddr], sshift) & smask`; `v = xlat(index, v) << shift`; `R[daddr] = (R[daddr] & dmask) | v`.

### 0x97 ZM_MASK_ADD

`+1 reg u32`, `+5 mask u32`, `+9 add u32`: `d = R[reg]`; `R[reg] = (d & mask) | ((d + add) & ~mask)`.

### 0x98 AUXCH

`+1 addr u32` (DPCD address), `+5 count`, then `count` pairs {mask, data}: each `AUX[addr] = (AUX[addr] & mask) | data` (the
same address each time). Needs an output with an AUX channel.

### 0x99 ZM_AUXCH

`+1 addr u32`, `+5 count`, then `count` data bytes, each written to `AUX[addr]`.

### 0x9a I2C_LONG_IF

| Offset | Size | Field |
|---|---|---|
| +1 | 1 | bus |
| +2 | 1 | address (>> 1) |
| +3 | 1 | reg low |
| +4 | 1 | reg high |
| +5 | 1 | mask |
| +6 | 1 | data |

I2C transfer: write two bytes {reg high, reg low}, then read one byte. If the transfer succeeds and `(byte & mask) == data`, the
condition is unchanged; otherwise set false.

### 0xa9 GPIO_NE

`+1 count`, then `count` GPIO function bytes. For every DCB GPIO entry whose function is not 0xff (unused) and not in the list,
reset that GPIO to its default (if the access test passes).

## 4. Running the boot scripts

1. Find the script table (init table +0). On BMP-only images older than 5.10, only the scripts at BMP +14/+18 exist.
2. Run script 0, 1, 2, ... in order until a zero pointer, each with execute = 1, no output, head -1.
3. Then run the "unknown" script at init table +0x0e if the init table is at least 16 bytes long.
4. A parse error in any script aborts the sequence.

A parse-only walk (execute = 0) runs the same code with every access suppressed; the reference uses it to validate scripts and
to find the end of tables.

## 5. Opcodes defined by the NVIDIA specification that nouveau lacks

Source: NVIDIA's published devinit opcode specification (`nvidia-open-gpu-doc`, `Devinit/devinit.xml`). Byte layouts are in the
generated table [VideoBios.DevinitSpec.md](VideoBios.DevinitSpec.md); this section gives what each one does. A driver that meets
one of these in a script and does not implement it must stop the script (section "Opcode list"), not skip it.

### Data buffer (core6 and later)

Some scripts are run with a data buffer: 256 bytes, zero-filled, read-write. Unless a script type defines its own buffer, the
engine supplies such a zeroed buffer. For the boot scripts the buffer is also zero-filled first and then its start is loaded from
a table the BIT points at (the specification leaves that table's name open). Two families of opcodes use it:

- **UNCOUPLED** (0x20 - 0x2e): the data value comes from the buffer at a byte offset given in the opcode (u32 for register
  opcodes, u8 for CRTC and I/O opcodes); the offset is from the start of the buffer, or, once STREAM opcodes have advanced the
  stream, from the stream's current byte (the bit position inside that byte is ignored and left unchanged).
- **STREAM** (0x10 - 0x1e): the value comes from a bit stream read from the buffer. For an opcode with an AND mask, one stream bit
  is taken for every zero bit of the mask, starting with the lowest zero bit of the mask and the lowest unused bit of the current
  stream byte; the bits under ones in the mask are 0 in the value. Opcodes without a mask take 32 bits (register) or 8 bits (CRTC).
  The stream position advances even when the condition flag suppresses the write. Example from the specification's own numbers:
  mask 0x0f with stream byte 0x12 at bit 0 gives value 0x20 and advances 4 bits.

| Op | Effect |
|---|---|
| 0x10 NV_REG_STREAM | `R[addr] = (R[addr] & mask) \| stream bits under ~mask` |
| 0x11 ZM_REG_STREAM | `R[addr] = 32 stream bits` |
| 0x12 / 0x13 SETBITS / RESETBITS_NV_REG_STREAM | `R[addr] \|= s32` / `R[addr] &= ~s32` |
| 0x14 CRTC_STREAM | `CR[index] = (CR[index] & mask) \| stream bits under ~mask` |
| 0x15 INDEX_IO_STREAM | the same for `VGA[port][index]` |
| 0x16 ZM_CRTC_STREAM | `CR[index] = 8 stream bits` |
| 0x18 / 0x19 SETBITS / RESETBITS_CRTC_STREAM | `CR[index] \|= s8` / `&= ~s8` |
| 0x1a IO_STREAM | `port = (port & mask) \| stream bits under ~mask` |
| 0x1b CRTC_READ_SPAN_STREAM | append `count` CRTC registers from `index` upward to the stream, 8 bits each |
| 0x1c SKIP_STREAM | move the stream position by a signed number of bits (negative = backwards) |
| 0x1d CRTC_SPAN_STREAM | write `count` CRTC registers from `index` upward with 8 stream bits each |
| 0x1e DISPLAY_METHOD_STREAM | send a display-class method (offset in the opcode, 32-bit data from the stream) |
| 0x20 NV_REG_UNCOUPLED | `R[addr] = (R[addr] & mask) \| buf32[offset]` |
| 0x21 ZM_REG_UNCOUPLED | `R[addr] = buf32[offset]` |
| 0x22 / 0x23 SETBITS / RESETBITS_NV_REG_UNCOUPLED | `R[addr] \|= buf32[offset]` / `&= ~buf32[offset]` |
| 0x24 CRTC_UNCOUPLED | `CR[index] = (CR[index] & mask) \| buf8[offset]` |
| 0x25 INDEX_IO_UNCOUPLED | the same for `VGA[port][index]` |
| 0x26 ZM_CRTC_UNCOUPLED | `CR[index] = buf8[offset]` |
| 0x28 / 0x29 SETBITS / RESETBITS_CRTC_UNCOUPLED | `CR[index] \|= buf8[offset]` / `&= ~buf8[offset]` |
| 0x2c NV_REG_READ | `buf32[offset] = R[addr]` (ignores the flag) |
| 0x2d CRTC_READ | `buf8[offset] = CR[index]` (ignores the flag) |
| 0x2e DISPLAY_METHOD_UNCOUPLED | send a display-class method with data `buf32[offset]` |
| 0x7b / 0x7c / 0x7d AND / OR / XOR | `buf32[offset] op= value` |
| 0x7e SHIFT | `buf32[offset]` shifted right by a signed count (negative = left) |
| 0x7f / 0x80 / 0x81 AND_BYTE / OR_BYTE / XOR_BYTE | `buf8[offset] op= value` |
| 0x82 SHIFT_BYTE | `buf8[offset]` shifted by a signed count |

Together these let a script read registers, combine the values and write them elsewhere. The display-method opcodes (0x1e, 0x2e,
0x95) are, by the specification, never placed in scripts that a driver sees.

### Other register and port opcodes

| Op | Effect |
|---|---|
| 0x31 RESTRICT_PROG | `sel = (R[cond_reg] & mask) >> shift`; `R[reg] = values[sel]` for `sel < count`; no write when `reg` is 0. |
| 0x47 / 0x48 | nouveau's ANDN_REG / OR_REG are the specification's RESETBITS_NV_REG / SETBITS_NV_REG. |
| 0x61 ZM_IO | `port = data` (non-indexed). |
| 0x83 / 0x84 RESETBITS_CRTC / SETBITS_CRTC | `CR[index] &= ~data` / `\|= data`. |
| 0x85 XMEMSEL_SCREEN_ZM_NV_REG | `i = strap translation[memory strap]`; if bit `i` of the screen bytes is set (and the flag allows), `R[reg] = values[i]`. The screen is `ceil(N / 8)` bytes and the value array has `N` entries, where `N` is the BIT 'M' memory strap data count. No write when `reg` is 0. |
| 0x86 XMEMSEL_SCREEN_NV_REG | as 0x85 but `R[reg] = (R[reg] & and-mask) \| values[i]`. |
| 0xab NOP | no effect (used to patch opcodes out of an image). |
| 0xac NV_REG_CONDITION_DIRECT | set "skip" unless `(R[addr] & mask) == value` (a condition without the condition table). |
| 0xad / 0xae NV_PRIVLEVEL_DOWNGRADE / RESTORE | lower the privilege level of the following register transactions to 0 / restore it to 3 (the level of the transactions only, not of the engine); used around patch writes. |
| 0xaf NV_REG_ARRAY_REITERATE | a set of `count` registers is written `reiterate` times, each time with a new set of values. The layout records a `{addr u32, data u32}` array; the exact split of addresses and data between the passes is not spelled out. The specification's audit (2014) lists only the PMU devinit engine as implementing it; the x86 VBIOS, NVIDIA's own driver (RM) and FCode do not. It is therefore meant for the boot scripts that the PMU devinit application or the GPU's firmware runs (GM20x and later, section 7 of VideoBios.md), not for the display scripts a driver interprets; a driver that meets it must stop the script. |

The memory strap used by the XMEMSEL opcodes (0x85, 0x86, 0x87, 0x8f) is the "MEMSEL" virtual strap field; it is translated through
the strap translation table that BIT 'M' points to, and the number of values per row is BIT 'M' byte +0 ("memory strap data
count"). This is the same `ramcfg` index and group count that nouveau uses (VideoBios.md section 9).

### PLL opcodes

PLL IDs (one byte) name a PLL instead of its register. The specification says IDs of 0x80 and above come in groups of 16 that
share limits (the VBIOS looks them up with the low nibble cleared), and that the list itself is in an unpublished "Core 6"
document; nouveau's PLL limits types (VideoBios.md section 12: 0x01 core, 0x02 shader, 0x04 memory, 0x80 - 0x83 VPLL) are the
values seen so far. From core6, PLL opcodes only compute and store the coefficients; they do not switch the PLL on.

| Op | Effect |
|---|---|
| 0x88 PLLID | program PLL `id` to a u32 frequency in kHz. |
| 0x8a IO_RESTRICT_PLLID | `sel = (VGA[port][index] & mask) >> shift`; program PLL `id` to `freqs[sel]` (u32 kHz); no action for id 0. |
| 0x87 | nouveau's RAM_RESTRICT_PLL is the specification's XMEMSEL_PLLID: one u32 kHz frequency per memory strap value. |
| 0x4a / 0x4b | nouveau's IO_RESTRICT_PLL2 / PLL2 are IO_RESTRICT_PLL32 / PLL32 (kHz). |
| 0xa0 FREQ_CONDITION_XLAT_VFIELD | read a virtual strap field, translate it through a translation table, use the result to pick a `{low, high}` pair (u16, 10 kHz units) and set "skip" unless the current frequency of PLL `pllcode` lies in that range. |
| 0xa1 RESTRICT_XLAT_VFIELD | as above, but pick a u32 value and do `R[reg] = (R[reg] & mask) \| value`; no write when `reg` is 0. |
| 0xa2 RESTRICT_XLAT_VFIELD_BYTE | the same with a byte value shifted left by `shift`. |
| 0xa3 / 0xa4 RESTRICT_XLAT_VFIELD_PLL / PLL32 | program PLL `pllcode` to the chosen frequency (u16 in 10 kHz units / u32 in kHz). |

The virtual strap field table and its translation table are reached through BIT 'V' (VideoBios.md section 6).

### Flow control

| Op | Effect |
|---|---|
| 0x35 FUNCTION | call VBIOS routine `n`, then continue: the function table (init table +0x0c) holds one u16 offset per routine (`table + 2n`). No source documents what the routines do, so a driver cannot carry out this opcode and must stop the script and report it. |
| 0x55 POLL | like POLL_NV (0x56) but tests IO-condition entry `n`; timeout in 100 ms units; on timeout set "skip". An IO-condition entry with index byte 0xff means a direct (non-indexed) port. |
| 0x5d DONE_CONDITION | end the current script if the flag says "perform". |
| 0x6a JUMP | continue at script-table entry `n` and do not return (not run while skipping). |
| 0x6c EOS | end of script (older form of DONE). |
| 0x89 JUMP_REL | jump by a signed 8-bit displacement counted from the byte after the displacement. |
| 0x8b BREAK | debugger breakpoint; never in production images. |
| 0x9e MEM_INFO | look up the memory information table (BIT 'M' +3, M0203) from the memory strap and memory ID now and cache the result for later opcodes. |
| 0xff EOL | NV1 end of script. |

### I2C, DisplayPort, GPIO, PMU

| Op | Effect |
|---|---|
| 0x5a POLL_I2C | see section 3 (0x5a). |
| 0x9a | nouveau's I2C_LONG_IF is I2C16_CONDITION: I2C_CONDITION with a 16-bit register number. |
| 0xa6 POLL_DPCD_REG | read DPCD `addr` until `(value & mask) == compare` or the timeout (1 ms units) passes; timeout or read failure sets "skip". |
| 0xa7 DPCD_CONDITION | set "skip" unless `(DPCD[addr] & mask) == compare` (a failed read also sets it). |
| 0xa8 GPIO_INCLUDE_ARRAY | reset only the listed GPIO functions to their DCB defaults; may appear several times. |
| 0xa9 | nouveau's GPIO_NE is GPIO_EXCLUDE_ARRAY; the specification allows it only once per devinit. |
| 0xb3 ZM_ALTERNATING16_I2CREG | write `count` 16-bit values to I2C registers, one message per `{register, value}` pair. |
| 0xb4 I2C_WORD_CONDITION | I2C condition on a 16-bit value with a 16-bit mask and compare. |
| 0x9b OBTAIN_HW_MUTEX | take PMU hardware mutex `addr`; the VBIOS uses owner id 2 (ids 1 - 3 are reserved for it), a driver takes an id from the PMU's next-available-id register; failure sets "skip". |
| 0x9c RELEASE_HW_MUTEX | release it (only if held by this engine); follow with RESUME. |
| 0x9d EXEC_PMU_ROUTINE | run PMU routine `param & 0xff` with argument `param >> 8` through the PMU post-box: take the post-box mutex, write the argument and the routine id, release; leaves the flag alone. |
| 0xaa VDT | see the note above the opcode reference. |
| 0xb0 TSOSC | read the temperature-oscillator calibration fuses, compute and program the TSOSC coefficients (no operands). |
| 0xb1 POLL_NV_COND | POLL_NV that is skipped when the preceding CONDITION was false. |

### Display and legacy opcodes

| Op | Effect |
|---|---|
| 0x95 DISPLAY_METHOD | send method `offset` with `data` to the display class (EVO); not in driver-visible scripts. |
| 0x64 DAC_REG | NV1: read-modify-write of a DAC register. |
| 0x70 PLL_REG | NV1: program a DAC PLL with explicit M, N, O, P. |
