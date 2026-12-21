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

Conditions do not nest: a false condition stays false until RESUME, NOT, or the end of the script. A sub-script (SUB, SUB_DIRECT,
REPEAT body) shares the execute byte of its caller.

### Register address modifiers (NV50 and later)

Before every 32-bit register access the interpreter rewrites the address:

1. Clear bits 1:0 (all chips).
2. NV50 and later only: if bit 31 is set, clear it and add `head * 0x800` (the script's head; a script without a head is an
   error and adds 0).
3. NV50 and later only: if bit 30 is set, clear it and add `or * 0x800`; then, if bit 29 is set, clear it and add `0x80` when the
   output uses SOR link B (link mask 2), else 0.
4. Any bit still set outside `0x00fffffc` is reported as suspicious; the address is used as it is.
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
| 0xff | Primary, or secondary if the script's output has its "I2C upper default" flag (DCB conf bit 20). |

Address operands in I2C opcodes are 8-bit write addresses; the 7-bit address is `byte >> 1`, except in I2C_IF (0x5e), where the
byte is used as the 7-bit address unchanged (observed behaviour of the reference implementation (unverified whether the VBIOS
means a shifted address there)). A register access is a one-byte register number write followed by a one-byte read or write.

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

The init table lists a macro index table (+2) and a macro table (+4). INIT_MACRO uses only the macro table: entry `n` is 8 bytes,
`+0 reg u32`, `+4 data u32`. No opcode the reference implements uses the macro index table (its purpose is unverified).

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
byte +0 of version 2), and `m` the `num` operand of 0x8f. Opcodes 0x00 - 0x31, 0x35, 0x3d - 0x46, 0x55, 0x5d, 0x60, 0x61, 0x64,
0x6a, 0x6c, 0x70, 0x7b - 0x86, 0x88 - 0x8b, 0x93 - 0x95, 0x9b - 0xa8 and 0xab - 0xff are not defined.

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
| 1 | USE_SPPLL0 | The DP output entry that matches the output (type DP, `or | link << 6`) does not have flag bit 0. |
| 2 | USE_SPPLL1 | As 1, flag bit 1. If there is no output or no matching DP entry, the condition is left unchanged. |
| 5 | ASSR_SUPPORT | DPCD register 0x00d (eDP configuration capability) bit 0 is clear. |
| 7 | NO_PANEL_SEQ_DELAYS | Always false. |
| other | | Not evaluated; skip `size` bytes. |

The opcode length is 3, plus `size` only for unknown conditions (the known conditions carry no extra bytes; `size` is 0 for them in
every VBIOS the reference was tested with (unverified for all VBIOSes)).

### 0x3b IO_MASK_OR and 0x3c IO_OR

`+1 index`. With the output's OR number `or`: IO_MASK_OR clears bit `or` of CR[index]; IO_OR sets it.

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

`+1 cond`, `+2 retry`. Only when the access test passes: poll condition-table entry `cond` up to `min(retry * 50, 100)` times,
20 ms apart; stop when it becomes true. If it never does, set false. The 100-iteration cap (2 s) is the reference behaviour;
whether the VBIOS intends a longer wait for large `retry` values is unverified.

### 0x57 LTIME

`+1 ms u16`. Wait `ms` milliseconds (if the access test passes).

### 0x58 ZM_REG_SEQUENCE

`+1 base u32`, `+5 count`, then `count` u32 values: value `i` is written to `R[base + 4 * i]` (consecutive registers). Compare
ZM_REG_GROUP (0x91), which writes every value to the same register.

### 0x59 PLL_INDIRECT

`+1 reg u32`, `+5 pointer u16`. `kHz = rom16(pointer) * 1000` (the ROM word is in MHz). pll_set(reg, kHz).

### 0x5a ZM_REG_INDIRECT

`+1 reg u32`, `+5 pointer u16`. Reads `data = rom32(pointer)`. The intended effect is `R[reg] = data`. The reference writes
`data` to the register numbered by `pointer` instead of `reg`, which looks like a bug (unverified: no hardware trace was
available). Implement `R[reg] = data` and log it.

### 0x5b SUB_DIRECT

`+1 address u16`. If the access test passes, run the script at `address` as a nested run (it ends at its DONE), then continue
after this opcode. A failed nested run aborts the caller.

### 0x5c JUMP

`+1 address u16`. If the access test passes, continue at `address`; otherwise continue after the opcode.

### 0x5e I2C_IF

| Offset | Size | Field |
|---|---|---|
| +1 | 1 | bus index |
| +2 | 1 | address (used unshifted, see section 1) |
| +3 | 1 | reg |
| +4 | 1 | mask |
| +5 | 1 | data |

Force on; read `I2C[bus][addr][reg]`; if `(value & mask) != data`, set false; force off. A failed read should count as "false".
(The reference stores the result in 8 bits, so a failed read's negative error code is truncated and compared as a byte, which can
match by accident; do not copy that.)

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

(0x614100 and 0x614900 are the VPLL control registers of heads 0 and 1.) The reference carries this sequence without knowing
why it is needed; it presumably matches what the x86 VBIOS does for its VGA-enable I/O write (unverified).

### 0x6b SUB

`+1 index`. If the script table has a non-zero pointer at `index` and the access test passes, run that script nested; continue
after the opcode.

### 0x6d RAM_CONDITION

`+1 mask`, `+2 value`. If `(R[0x100000] & mask) != value` (PFB_BOOT_0 low byte), set false.

### 0x6e NV_REG

`+1 reg u32`, `+5 mask u32`, `+9 data u32`: `R[reg] = (R[reg] & mask) | data`.

### 0x6f MACRO

`+1 macro`. `R[rom32(macro_table + macro * 8)] = rom32(macro_table + macro * 8 + 4)`.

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
