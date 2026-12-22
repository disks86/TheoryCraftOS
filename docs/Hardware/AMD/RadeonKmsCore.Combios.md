# Radeon KMS core: the legacy COMBIOS ROM tables

Companion to [RadeonKmsCore.md](RadeonKmsCore.md) section 7.2. R100 to RS480 boards (and RV515 to R580 boards made before AtomBIOS)
carry a "COMBIOS" ROM: a header of 16-bit table pointers, data tables in fixed layouts, and small byte-code scripts that the driver
runs to bring up memory and clocks. This document gives the pointer list, every table layout the mainline driver reads, the script
formats, the defaults used when a table is missing, and the per-board quirks. ATOM ROMs are in [AtomBios.md](AtomBios.md).

Source: Linux 7.4-rc7 `drivers/gpu/drm/radeon/radeon_combios.c` and `radeon_bios.c`, read in full. All offsets are byte offsets
from the start of the named table unless stated; "word" is 16-bit little-endian, "dword" 32-bit.

## 1. Locating the ROM header

1. The ROM starts with 0x55 0xaa. The word at 0x18 points to the PCI data structure; its byte at +0x14 (code type) must be 0 (x86
   image), otherwise the image is not used.
2. The word at 0x48 is the BIOS header offset H. A zero value means no usable ROM.
3. If the four bytes at H + 4 are "ATOM" or "MOTA" the ROM is AtomBIOS; otherwise it is COMBIOS.
4. The byte at H + 6 is the header size S. A table pointer at H + p is only read when p < S.

## 2. Table pointers

Absolute tables: the word at H + p, where p is:

| p | Table | p | Table |
|---|---|---|---|
| 0x0c | ASIC_INIT_1 (MMIO script) | 0x4c | HARDCODED_EDID |
| 0x14 | BIOS_SUPPORT | 0x4e | ASIC_INIT_2 (MMIO script) |
| 0x2a | DAC_PROGRAMMING | 0x50 | CONNECTOR_INFO |
| 0x2c | MAX_COLOR_DEPTH | 0x52 | DYN_CLK_1 (PLL script) |
| 0x2e | CRTC_INFO | 0x54 | RESERVED_MEM |
| 0x30 | PLL_INFO | 0x58 | EXT_TMDS_INFO |
| 0x32 | TV_INFO | 0x5a | MEM_CLK_INFO |
| 0x34 | DFP_INFO | 0x5c | EXT_DAC_INFO |
| 0x36 | HW_CONFIG_INFO | 0x5e | MISC_INFO |
| 0x38 | MULTIMEDIA_INFO | 0x60 | CRT_INFO |
| 0x3e | TV_STD_PATCH | 0x62 | INTEGRATED_SYSTEM_INFO |
| 0x40 | LCD_INFO | 0x64 | COMPONENT_VIDEO_INFO |
| 0x42 | MOBILE_INFO | 0x66 | FAN_SPEED_INFO |
| 0x46 | PLL_INIT (PLL script) | 0x68 | OVERDRIVE_INFO |
| 0x48 | MEM_CONFIG | 0x6a | OEM_INFO |
| 0x4a | SAVE_MASK | 0x6c | DYN_CLK_2 |
| | | 0x6e | POWER_CONNECTOR_INFO |
| | | 0x70 | I2C_INFO |

Relative tables (a pointer inside another table; 0 means absent):

| Table | Found at |
|---|---|
| ASIC_INIT_3 (MMIO script) | word at MISC_INFO + 3, when the MISC_INFO revision byte (+0) is above 0 |
| ASIC_INIT_4 (MMIO script) | word at MISC_INFO + 5, revision above 0 |
| DETECTED_MEM | word at MISC_INFO + 7, revision above 0 |
| ASIC_INIT_5 | word at MISC_INFO + 9, revision exactly 2 |
| RAM_RESET (script) | skip the NUL-terminated string that starts at MEM_CONFIG, then 2 more bytes |
| POWERPLAY | word at MOBILE_INFO + 0x11 |
| GPIO | word at MOBILE_INFO + 0x13 |
| LCD_DDC_INFO | word at MOBILE_INFO + 0x15 |
| TMDS_POWER | word at MOBILE_INFO + 0x17 |
| TMDS_POWER_ON (script) | word at TMDS_POWER + 2 |
| TMDS_POWER_OFF (script) | word at TMDS_POWER + 4 |

## 3. DDC lines and I2C buses

COMBIOS names a DDC line with a small number:

| Value | Name | GPIO register used |
|---|---|---|
| 0 | none | - |
| 1 | MONID | GPIO_MONID 0x68; RS300, RS400, RS480: the GPIOPAD set; R300 and R350: DVI_DDC (and the id becomes DVI) |
| 2 | DVI | GPIO_DVI_DDC 0x64 |
| 3 | VGA | GPIO_VGA_DDC 0x60 |
| 4 | CRT2 | R200, R300, R350: DVI_DDC; RS300, RS400, RS480, RV350 and later: GPIO_MONID; others GPIO_CRT2_DDC 0x6c |
| 5 | LCD | the GPIOPAD set (or the MM I2C engine where a table says so) |
| 6 | GPIO | the MDGPIO set |

Register sets: the DDC GPIO registers (0x60 to 0x6c) hold all four functions in one register: A (output value) clock bit 1, data bit
0; Y (input) clock 0x200, data 0x100; EN (output enable) clock 0x20000, data 0x10000; MASK clock 0x2000000, data 0x1000000. The GPIOPAD
set is GPIOPAD_MASK 0x198, GPIOPAD_A 0x19c, GPIOPAD_EN 0x1a0, GPIOPAD_Y 0x1a4; the MDGPIO set is MDGPIO_MASK 0x1a8, MDGPIO_A 0x1ac,
MDGPIO_EN 0x1b0, MDGPIO_Y 0x1b4. On those two sets the default bits are clock 0x2000 and data 0x80, unless a table gives others. The
bus id the driver keeps is the DDC number; the MM I2C engine bus has id 0xa0.

Buses created at start-up: DVI_DDC, VGA_DDC and the MM engine always. Then R300 and R350: nothing more. RS300, RS400, RS480: a MONID bus
named "monid" (DDC number 4) and, from the I2C_INFO table, a GPIOPAD bus. Other R200 and R300-and-later chips: MONID. Remaining older
chips: MONID and CRT2_DDC.

I2C_INFO table: byte +2 is a block count; blocks of 5 bytes start at +3. A block with id 136 (0x88) describes a GPIOPAD bus: its byte
+3 is the clock bit number, +4 the data bit number (masks 1 << n in all four GPIOPAD registers). That bus is used as the DDC line of
connector-table entries whose DDC number is 5 (section 9).

## 4. Clock and memory tables

### 4.1 PLL_INFO

| Offset | Size | Field |
|---|---|---|
| +0 | byte | revision |
| +0x08 | word | default memory clock (10 kHz) |
| +0x0a | word | default engine clock (10 kHz) |
| +0x0e | word | pixel PLL reference frequency (10 kHz) |
| +0x10 | word | pixel PLL reference divider |
| +0x12 | dword | pixel PLL minimum VCO output |
| +0x16 | dword | pixel PLL maximum VCO output; also the maximum pixel clock |
| +0x1a, +0x1c | word | engine PLL reference frequency and divider |
| +0x1e, +0x22 | dword | engine PLL minimum and maximum output |
| +0x26, +0x28 | word | memory PLL reference frequency and divider |
| +0x2a, +0x2e | dword | memory PLL minimum and maximum output |
| +0x36, +0x3a | dword | pixel PLL minimum and maximum input (revision above 9; otherwise 40 and 500) |
| +0x48, +0x4c | dword | engine PLL minimum and maximum input (revision above 10) |
| +0x5a, +0x5e | dword | memory PLL minimum and maximum input (revision above 10) |

P2PLL uses the same values as P1PLL. A zero default memory or engine clock is replaced by 20000 (200 MHz). The maximum pixel clock
is the dword at +0x16, or 35000 when that dword is 0. With no table at all the driver uses the defaults in `radeon_legacy_get_*` of the main document's PLL section.

### 4.2 INTEGRATED_SYSTEM_INFO

On IGP chips other than RS400, a non-zero word at +4 means sideport memory is present.

### 4.3 MEM_CONFIG, DETECTED_MEM and memory size

Video memory size, written to CONFIG_MEMSIZE (0xf8); skipped on IGP chips:

1. If DETECTED_MEM exists and its revision (+0) is below 3: on chips before R200 that are not RN50, write the dword at +1 to MEM_CNTL;
   the size in MiB is the word at +5.
2. Else (no size yet), if MEM_CONFIG exists: its revision is the byte just before the table start.
   - Revision 0, chips before R200 other than RN50: probe. The table starts with pairs (size byte in MiB, MEM_CNTL address-mapping
     byte), ended by a zero size byte. For each pair: the size is doubled unless the mapping is 0x25; then halved when MEM_CNTL has
     RV100_HALF_MODE (bit 3) set; the mapping goes into MEM_CNTL bits 15:8 (write, read back); then, from the top MiB down, write
     0xdeadbeef at the start of each MiB through the indexed aperture (MM_INDEX with bit 31) and read it back. The first pair whose
     every MiB verifies gives the size; a mismatch moves to the next pair.
   - Revision 0, other chips: the first byte is the size in MiB.
   - Revision 1 and up: first byte * 2 MiB.
3. Write the size (in bytes) to CONFIG_MEMSIZE.

## 5. Output-device tables

### 5.1 CRT_INFO: primary DAC adjust

revision = byte +0 & 3. Revision below 2: bandgap = byte +2 & 0xf, DAC adjust = (byte +2 >> 4) & 0xf. Otherwise bandgap = byte +2 &
0xf, DAC adjust = byte +3 & 0xf. The value used is bandgap << 8 | DAC adjust, or the default when either part is 0. Defaults: 0 on
RS300, RS400 and RS480; 0x808 on all other chips. Two boards are forced to the default: device 0x5159 with subsystem 174b:7c28 and
device 0x514d with subsystem 174b:7149.

### 5.2 TV_INFO

The TV standard is read (and, on chips other than R100 and R200, an S-video connector added; section 9) only when byte +6 is the character 'T'. The
TV DAC adjust values below are read by revision alone, without that check.

| Offset | Field |
|---|---|
| +3 | revision |
| +7 bits 3:0 | default TV standard: 1 NTSC, 2 PAL, 3 PAL-M, 4 PAL-60, 5 NTSC-J, 6 SCART-PAL; anything else NTSC |
| +9 bits 3:2 | TV reference clock (only reported) |
| +0x0c to +0x11 | TV DAC adjust values (below) |

TV DAC adjust values, each stored as bandgap << 16 | DAC adjust << 20 (the layout of TV_DAC_CNTL):

| Source | PS/2 (CRT) value | PAL value | NTSC value |
|---|---|---|---|
| TV_INFO revision above 4 | bandgap byte +0xc, DAC byte +0xd | +0xe, +0xf | +0x10, +0x11 |
| TV_INFO revision 2 to 4 | low nibble / high nibble of +0xc | nibbles of +0xd | nibbles of +0xe |
| CRT_INFO (no usable TV_INFO), revision below 2 | nibbles of +3 | same as PS/2 | same |
| CRT_INFO, revision 2 and up | bandgap +4 & 0xf, DAC +5 & 0xf | same | same |

Defaults when no table gives a value (PS/2, PAL and NTSC alike):

| Family | Value | Family | Value |
|---|---|---|---|
| R100, RS100, RS200, R200 | 0 | R300 | 0x780000 |
| RV100 | 0x280000 | R350 | 0x770000 |
| RV200 | 0x880000 | RV350, RV380 | 0x780000 |
| RV250 | 0x770000 (mobility: 0x880000) | R420, R423, RV410 | 0x1080000 |
| RS300 | 0x290000 | RS400, RS480 | 0x780000 |
| RV280 | 0x560000 | | |

### 5.3 LCD_INFO: the internal panel

| Offset | Size | Field |
|---|---|---|
| +0x01 | 24 bytes | panel name |
| +0x19 | word | width (pixels) |
| +0x1b | word | height (lines) |
| +0x24 | byte | panel power delay (ms) |
| +0x2c | word | VCC delay (ms), at most 2000 |
| +0x2e | word | pixel PLL reference divider |
| +0x30 | byte | post divider |
| +0x31 | word | feedback divider |
| +0x38 | byte | bits 3:0 digital-on delay, bits 7:4 backlight-on delay (LVDS_SS_GEN_CNTL units) |
| +0x39 | dword | panel set-up flags |
| +0x40 | 32 words | pointers to panel timing records |

The BIOS dividers are used when the reference divider is non-zero and the feedback divider is above 3.

LVDS_GEN_CNTL value built from the set-up flags: start with 0xff00 (full backlight); bit 0 → PANEL_FORMAT (0x8); bit 4 → PANEL_TYPE
(0x4); bits 10:8: 0 no frame modulation, 1 2-grey (0x10), 2 4-grey (0x20); bit 16 → FP_POL_LOW, bit 17 → LP_POL_LOW, bit 18 →
DTM_POL_LOW, bit 23 → BL_CLK_SEL; bits 31:28 copied into bits 31:28.

Panel timing records: walk the 32 pointers; stop at a zero pointer. Pick the record whose words at +0 and +2 equal the panel width and
height. With w(n) the word and b(n) the byte at offset n of the record:

| Mode field | Value |
|---|---|
| htotal | width + (w(17) - w(19)) * 8 |
| hsync_start | width + s, with s = (w(21) - w(19) - 1) * 8, replaced by 72 when it exceeds the width (computed unsigned, so a negative difference also becomes 72) |
| hsync_end | hsync_start + b(23) * 8 |
| vtotal | height + (w(24) - w(26)) |
| vsync_start | height + ((w(28) & 0x7ff) - w(26)) |
| vsync_end | vsync_start + ((w(28) & 0xf800) >> 11) |
| pixel clock | w(9) * 10 kHz |

Panel without LCD_INFO (registers left by the firmware): power delay 200 ms, VCC delay 2000 ms then 200, digital-on and backlight
delays from LVDS_SS_GEN_CNTL bits 19:16 and 23:20, LVDS_GEN_CNTL read as it is. Size: from FP_HORZ_STRETCH and FP_VERT_STRETCH
panel-size fields when stretching is on, else from the CRTC display registers; at least 640x480. Dividers: from the PPLL divider
register that CLOCK_CNTL_INDEX bits 9:8 select, unless (value & 0x707ff) is 0x1bb (the firmware's default value).

LCD_DDC_INFO (relative to MOBILE_INFO): byte +2 is the DDC number of the panel's EDID bus; for LCD (5) and GPIO (6) the dword at +3 is
the clock mask and the dword at +7 the data mask.

### 5.4 DFP_INFO: internal TMDS PLL settings

Revision byte +0.

| Revision | Count | Entry i value (dword) | Entry i frequency (word, 10 kHz) |
|---|---|---|---|
| 3 | byte +5 plus 1, at most 4 | +0x08 + 10i | +0x10 + 10i |
| 4 | byte +5 plus 1, at most 4 | +0x08 + d(i) | +0x10 + d(i) |

For revision 4, d(0) = 0 and d(i) = 10 + 6(i - 1) for i above 0: the first entry is 10 bytes long and the later ones 6. Other
revisions are ignored (the defaults apply). Without a usable table the per-family defaults of [RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md)
section 8.1 apply.

## 6. External TMDS (DVO) and its scripts

Transmitter location:

- IGP chips: SiI 164 at 7-bit address 0x38 on the MONID bus.
- Others: EXT_TMDS_INFO byte +6 is the 8-bit slave address (shift right by 1); byte +7 is the DDC number, where LCD (5) means the MM
  I2C engine. Without the table nothing is configured.
- PowerPC Macs without a table: SiI 164 at 0x38 on MONID.

Initialisation script, IGP (TMDS_POWER_ON, used only when its own revision byte, +0, is above 1): byte +3 is the entry count; entries
start at +4. Each entry starts with a word whose bits 15:13 are the command and bits 12:0 the argument:

| Command | Meaning | Following data |
|---|---|---|
| 0 | MMIO write of register (argument * 4) | dword value |
| 2 | MMIO read-modify-write of register (argument * 4) | dword AND mask, dword OR mask |
| 3 | delay in microseconds | word |
| 4 | delay in milliseconds | word |
| 6 | I2C write: slave (argument & 0xff) >> 1 | one skipped byte, register byte, value byte |

Initialisation script, other boards: entries from EXT_TMDS_INFO + 10, ended by the word 0xffff, same word layout, with these
commands:

| Command | Meaning | Following data |
|---|---|---|
| 0 | MMIO write of register (argument * 4) | dword value; the reference driver does not step over it, so it then reads the next command word from the first half of that dword (a driver bug; a correct parser skips 4 bytes) |
| 2 | MMIO read-modify-write of register (argument * 4) | dword AND mask, dword OR mask |
| 4 | delay in microseconds | word |
| 5 | PLL register (argument) read-modify-write | dword AND mask, dword OR mask |
| 6 | I2C write to the transmitter at its configured address: register = argument | value byte |

Other command values (1, 3, 7) are skipped without consuming data. When the script exists it replaces the built-in SiI 164 sequence of
[RadeonKmsCore.LegacyDisplay.md](RadeonKmsCore.LegacyDisplay.md) section 8.2.

Dual link: on IGP chips the DVO link is single. Otherwise an EXT_TMDS_INFO revision of 3 or more means dual link; else bit 0 of byte +9
of the table decides.

## 7. BIOS scratch registers

BIOS_0_SCRATCH to BIOS_7_SCRATCH are at 0x10, 0x14, ..., 0x2c. Driver start-up: BIOS_0 clear DRIVER_BRIGHTNESS_EN (0x4000000);
BIOS_6 set DISPLAY_SWITCHING_DIS (0x40000000) and ACC_MODE_CHANGE (0x4); BIOS_7 set DRV_LOADED (0x1000). Around every mode set BIOS_6
DRIVER_CRITICAL (0x8000000) is set (and cleared in commit by most encoders).

| Register | Bit | Meaning |
|---|---|---|
| BIOS_4 | 0x3 (colour 0x2) | CRT 1 attached |
| BIOS_4 | 0x4 | LCD 1 attached |
| BIOS_4 | 0x8 | DFP 1 attached |
| BIOS_4 | 0x30 (composite 0x10, S-video 0x20) | TV 1 attached |
| BIOS_4 | 0x300 (colour 0x200) | CRT 2 attached |
| BIOS_4 | 0x800 | DFP 2 attached |
| BIOS_5 | 0x1, 0x2, 0x4, 0x8, 0x20, 0x40, 0x80 | output active: LCD 1, CRT 1, TV 1, DFP 1, CRT 2, component video 1, DFP 2 |
| BIOS_5 | bits 8 to 14 | output driven by CRTC 2: LCD 1, CRT 1, TV 1, DFP 1, CRT 2, component video 1, DFP 2 |
| BIOS_5 | 0x10000, 0x20000, 0x40000, 0x80000, 0x200000, 0x400000, 0x800000 | accelerator mode request: LCD 1, CRT 1, TV 1, DFP 1, CRT 2, TV 2, DFP 2 |
| BIOS_6 | 0x100000, 0x200000, 0x400000, 0x800000 | DPMS on request: LCD, CRT, TV, DFP |

Connected state is recorded in BIOS_4, active state in BIOS_5, CRTC assignment in BIOS_5 bits 14:8, in that order, after every
detection and mode set.

## 8. Board-initialisation scripts

Run at driver load on boards whose firmware did not post the chip (secondary cards, resume on some laptops).

### 8.1 MMIO script (ASIC_INIT_1 to ASIC_INIT_4)

A list of entries ended by a zero word. Each starts with a word: bits 15:13 command, bits 12:0 register offset (bytes).

| Command | Action | Following data |
|---|---|---|
| 0, 1 | write | dword |
| 2, 3 | read-modify-write | dword AND mask, dword OR mask |
| 4 | delay | word, microseconds |
| 5 | wait | word count; the offset field selects what to wait for: 8 = read PLL CLK_PWRMGT_CNTL (0x14) up to count times until MC_BUSY (0x10000) is clear; 9 = read MC_STATUS (0x150) up to count times until MC_IDLE (0x4) is set. There is no delay between reads and no error on time-out |

### 8.2 PLL script (PLL_INIT, DYN_CLK_1)

A list of entries ended by a zero byte. Each starts with a byte: bits 7:6 command, bits 5:0 PLL register.

| Command | Action | Following data |
|---|---|---|
| 0 | write | dword |
| 1 | byte read-modify-write | shift byte (in bytes), AND byte, OR byte: the register's byte at that position is ANDed and ORed, the others kept |
| 2, 3 | wait, by the register field: 1 = 150 µs; 2 = 1 ms; 3 = poll up to 1000 times for CLK_PWRMGT_CNTL MC_BUSY to clear; 4 = poll up to 1000 times for CLK_PWRMGT_CNTL DLL_READY (0x80000) to be set; 5 = if CLK_PWRMGT_CNTL CG_NO1_DEBUG_0 (0x1000000) is set, clear it and wait 10 ms | none |

### 8.3 RAM reset script

A list of entries ended by the byte 0xff. Each starts with a byte:

- 0x0f: wait for memory power-up: poll MEM_STR_CNTL (0x150) up to 20000 times until (value & mask) == mask, with mask 3 (0xf on R300
  class).
- Any other byte b: read MEM_SDRAM_MODE_REG (0x158); write (value & 0xffff0000) | the following word; then write (value & 0x6fffffff)
  | (b << 24).

### 8.4 Order

1. ASIC_INIT_1 (MMIO), PLL_INIT (PLL), ASIC_INIT_2 (MMIO).
2. Not IGP: ASIC_INIT_4 (MMIO), RAM_RESET, ASIC_INIT_3 (MMIO), memory size (section 4.3).
3. DYN_CLK_1 (PLL script), except on resume of these laptops, where it hangs: RS480 with subsystem 103c:308b, 103c:30a4, 103c:30ae or
   103c:280a, and RS400 with subsystem 1179:ff31.

## 9. Connector table (CONNECTOR_INFO)

Byte +0 is the revision; entries are words starting at +2, at most 4, ended by a zero word. Each word:

| Bits | Field |
|---|---|
| 15:12 | connector type: 0 none, 1 proprietary (treated as DVI-D), 2 VGA, 3 DVI-I, 4 DVI-D, 5 composite TV, 6 S-video TV, 7 unsupported |
| 11:8 | DDC line (section 3; 5 means the I2C_INFO bus) |
| 4 | DVI: the digital side uses the external TMDS (DFP 2) and HPD 2; clear: internal TMDS (DFP 1) and HPD 1 |
| 0 | VGA and DVI-I: the analogue side uses the TV DAC (CRT 2); clear: primary DAC (CRT 1) |

Object ids given to the connectors: type 1 single-link DVI-D; VGA; DVI-I and DVI-D with bit 4 clear: single-link DVI-I (also for
DVI-D); with bit 4 set: dual-link DVI-I or DVI-D when the external-TMDS dual-link test of section 6 says so (never on IGP chips), else
single-link; types 5 and 6 the S-video object. Types 0 and 7 are skipped. HPD: types 1, 3 and 4 use HPD 2 when bit 4 is set, else
HPD 1; all others none.

Per-board corrections in the driver:

- Device 0x515e with subsystem vendor 0x1014 (IBM server ES1000): a VGA entry on the CRT2 DDC line is dropped (no second VGA port).
- Device 0x5b60 with subsystem 17af:201e: the DVI-I entry at index 2 is dropped (no DVI port).
- Device 0x5159 with subsystem 1014:029a: bit 4 is cleared (internal TMDS).

Mobility and IGP boards with LCD_INFO get an LVDS connector (index 5) whose DDC bus comes from LCD_DDC_INFO. Chips other than R100 and
R200 with a valid TV_INFO get an S-video connector (index 6), except these boards with no TV port: 0x5975 with 1025:009f, 0x5974 with
103c:280a, 0x5955 with 1462:0131. TV connectors have no DDC.

Without CONNECTOR_INFO: if DFP_INFO exists, one DVI-I connector (primary DAC and internal TMDS, DVI DDC, HPD 1); else if CRT_INFO
exists, one VGA connector (primary DAC, VGA DDC); else the generic table below.

### 9.1 Built-in tables for boards without a usable ROM

The driver chooses a built-in table on PowerPC Macs (by the Open Firmware machine name), on other machines identified by PCI id or OF
node, and as the generic fallback:

| Match | Table |
|---|---|
| PowerBook3,3 | POWERBOOK_VGA |
| PowerBook3,4, PowerBook3,5 | POWERBOOK_INTERNAL |
| PowerBook5,1 to PowerBook5,9 | POWERBOOK_EXTERNAL |
| PowerBook4,1, 4,2, 4,3, 6,3, 6,5, 6,7 | IBOOK |
| PowerMac3,5 | MAC_G4_SILVER |
| PowerMac4,4 | EMAC |
| PowerMac10,1 | MINI_INTERNAL |
| PowerMac10,2 | MINI_EXTERNAL |
| PowerMac12,1 | IMAC_G5_ISIGHT |
| device 0x4a48, subsystem 1002:4a48 | MAC_X800 |
| PowerMac7,2 or 7,3 with device 0x4150, subsystem 1002:4150 | MAC_G5_9600 |
| device 0x4c66, subsystem 1002:4c66 | SAM440EP (RV250 embedded board) |
| RN50 on a 64-bit PowerPC | RN50_POWER |
| Open Firmware node name starting "SUNW,XVR-300" | SUN_XVR300 |
| anything else | GENERIC |

The Mac matches apply only to kernels built for PowerPC Macs; the RN50 match only to 64-bit PowerPC kernels.

GENERIC: single-CRTC chips: one VGA (primary DAC, VGA DDC). Mobility chips: LVDS (no DDC line) and VGA (primary DAC, VGA DDC). Others: DVI-I (TV DAC and internal TMDS, DVI DDC, HPD 1) and VGA (primary DAC, VGA DDC). Chips other than R100 and
R200 also get S-video.

The named tables (generated from `radeon_combios.c` by the scratch script `extract_tables.py`; devices are the encoder bits: LCD1 the
LVDS, CRT1 the primary DAC, CRT2 the TV DAC, TV1 the TV encoder, DFP1 the internal TMDS, DFP2 the external TMDS):

| Table | Connector id | Type | Devices | DDC line | HPD | Object id |
|---|---|---|---|---|---|---|
| IBOOK | 0 | LVDS | LCD1 | DVI | NONE | LVDS |
| IBOOK | 1 | VGA | CRT2 | VGA | NONE | VGA |
| IBOOK | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| POWERBOOK_EXTERNAL | 0 | LVDS | LCD1 | DVI | NONE | LVDS |
| POWERBOOK_EXTERNAL | 1 | DVII | DFP2+CRT1 | VGA | 2 | DUAL_LINK_DVI_I |
| POWERBOOK_EXTERNAL | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| POWERBOOK_INTERNAL | 0 | LVDS | LCD1 | DVI | NONE | LVDS |
| POWERBOOK_INTERNAL | 1 | DVII | DFP1+CRT1 | VGA | 1 | SINGLE_LINK_DVI_I |
| POWERBOOK_INTERNAL | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| POWERBOOK_VGA | 0 | LVDS | LCD1 | DVI | NONE | LVDS |
| POWERBOOK_VGA | 1 | VGA | CRT1 | VGA | NONE | VGA |
| POWERBOOK_VGA | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| MINI_EXTERNAL | 0 | DVII | DFP2+CRT2 | CRT2 | 2 | SINGLE_LINK_DVI_I |
| MINI_EXTERNAL | 1 | SVIDEO | TV1 | none | NONE | SVIDEO |
| MINI_INTERNAL | 0 | DVII | DFP1+CRT2 | CRT2 | 1 | SINGLE_LINK_DVI_I |
| MINI_INTERNAL | 1 | SVIDEO | TV1 | none | NONE | SVIDEO |
| IMAC_G5_ISIGHT | 0 | DVID | DFP1 | MONID | 1 | SINGLE_LINK_DVI_D |
| IMAC_G5_ISIGHT | 1 | VGA | CRT2 | DVI | NONE | VGA |
| IMAC_G5_ISIGHT | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| EMAC | 0 | VGA | CRT1 | VGA | NONE | VGA |
| EMAC | 1 | VGA | CRT2 | CRT2 | NONE | VGA |
| EMAC | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| RN50_POWER | 0 | VGA | CRT1 | VGA | NONE | VGA |
| RN50_POWER | 1 | VGA | CRT2 | CRT2 | NONE | VGA |
| MAC_X800 | 0 | DVII | DFP1+CRT1 | DVI | 1 | SINGLE_LINK_DVI_I |
| MAC_X800 | 1 | DVII | DFP2+CRT2 | MONID | 2 | DUAL_LINK_DVI_I |
| MAC_G5_9600 | 0 | DVII | DFP2+CRT2 | DVI | 1 | SINGLE_LINK_DVI_I |
| MAC_G5_9600 | 1 | DVII | DFP1+CRT1 | VGA | 2 | SINGLE_LINK_DVI_I |
| MAC_G5_9600 | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| SAM440EP | 0 | LVDS | LCD1 | none | NONE | LVDS |
| SAM440EP | 1 | DVII | DFP1+CRT2 | DVI | 1 | SINGLE_LINK_DVI_I |
| SAM440EP | 2 | VGA | CRT1 | VGA | NONE | VGA |
| SAM440EP | 3 | SVIDEO | TV1 | none | NONE | SVIDEO |
| MAC_G4_SILVER | 0 | DVII | DFP1+CRT2 | DVI | 1 | SINGLE_LINK_DVI_I |
| MAC_G4_SILVER | 1 | VGA | CRT1 | VGA | NONE | VGA |
| MAC_G4_SILVER | 2 | SVIDEO | TV1 | none | NONE | SVIDEO |
| SUN_XVR300 | 0 | DVII | DFP1+CRT2 | DVI | 1 | SINGLE_LINK_DVI_I |
| SUN_XVR300 | 1 | DVII | DFP2+CRT1 | VGA | 2 | SINGLE_LINK_DVI_I |

## 10. Mobility power states (POWERPLAY)

Relative to MOBILE_INFO; byte +0 is the revision. The driver reads only the first state (the battery state).

| Offset | Size | Field |
|---|---|---|
| +5 | word | misc flags: bit 2 = voltage is switched by a GPIO, bit 3 = the GPIO is active high |
| +7 | dword | memory clock (10 kHz) |
| +0x0b | dword | engine clock (10 kHz) |
| +0x10 | word | revision below 6: GPIO register (multiply by 4) |
| +0x12 | byte | revision below 6: GPIO bit number |
| +0x10 | byte | revision 6 and up: entry count |
| +0x11 | word | revision 6 and up: pointer to a GPIO record: word register (multiply by 4), byte +2 bit number |
| +0x13 | word | revision above 4: misc2 flags; bits 10:8 select the voltage settle delay: 0 none, 1 33 µs, 2 66 µs, 3 99 µs, 4 132 µs |
| +0x15 | byte | revision above 6: PCIe lane count |

The state from the table is marked "battery, single display only"; the driver adds the default state (boot clocks, 16 lanes) as the
performance state.

## 11. Thermal chip (OVERDRIVE_INFO)

| Revision | Controller byte | DDC number | I2C address | Clock/data bits |
|---|---|---|---|---|
| 0 | +3 | +4 & 0x3f | +5 | - |
| 1 | +4 | +5 & 0x3f | +6 | - |
| 2 | +4 | +5 & 0x3f | +6 | +0xa, +0xb: bit numbers, used when the DDC number is GPIO (6, the MDGPIO set) |

Controllers: 1 = LM63, 2 = ADM1032; other values mean no chip. The I2C address byte is the 8-bit form (shift right by 1 for the 7-bit
address). A DDC number of LCD (5) means the MM I2C engine. The Asus 9600XT (device 0x4152, subsystem
1043:c002) has no table entry; the driver adds an F75375 at address 0x28 on the MONID bus.

## 12. Hard-coded EDID

HARDCODED_EDID points at an EDID block; its size is 128 * (byte +0x7e + 1), and it is used only if it passes the EDID checksum and
header checks. On COMBIOS boards (servers with KVMs) any connector whose DDC read returns nothing uses it, and the VGA and DVI
detection report "connected" (DVI as digital) when every other test said disconnected
([RadeonKmsCore.Platform.md](RadeonKmsCore.Platform.md) section 5). On ATOM boards the same table is only used for LVDS and eDP panels.
