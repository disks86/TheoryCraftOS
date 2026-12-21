# AMD Southern Islands and Sea Islands: BACO sequences (Bonaire, Hawaii)

Companion of [SouthernSeaIslands.md](SouthernSeaIslands.md), section 15.6. Generated from Linux
`drivers/gpu/drm/amd/pm/powerplay/hwmgr/ci_baco.c` (commit 21eda3ea), with register offsets and field masks resolved from the
amdgpu register headers that file uses (`gmc_7_1`, `bif_4_1`, `dce_8_0`, `smu_7_0_1`, `gfx_7_2` under
`drivers/gpu/drm/amd/include/asic_reg`). Byte offsets are offsets in the register BAR (the headers give 32-bit word indices).

BACO ("bus active, chip off") powers the chip core down while the PCIe interface stays up, and is used by amdgpu as the reset
method of discrete GFX7 boards that support it. Each table is a list of operations executed in order:

- "write": write (value << shift) to the register.
- "read, clear mask, OR": read the register, clear the mask bits, OR in (value << shift), write it back.
- "poll": read the register every 1 ms until (register & mask) equals the value; give up after 5000 reads (about 5 s). The
  per-entry time-out numbers in the source are not used by the poll loop. A failed poll aborts the sequence.
- "wait": sleep the given time.

Accesses to `GCK_SMC_IND_INDEX` (0x200) and `GCK_SMC_IND_DATA` (0x204) are the SMC index/data pair of section 6.2 of the main
document: the "write" to the index register selects the SMC-space register whose address is in the Value column (for example
0xC0500140 = `CG_SPLL_FUNC_CNTL`), and the following data-register operations act on it. 0xC0300024 and 0xC0500170 have no name
in the headers.

Entering BACO: if `BACO_CNTL` (0x5394) already reports `BACO_MODE` (bit 6, mask 0x40), do nothing.
Otherwise run, in order, the GPIO, framebuffer-reject, bypass-clock, PLL-off and enter tables; the operation succeeded when the
enter table completes. Leaving BACO: if `BACO_MODE` is already clear, do nothing; otherwise wait at least 20 ms after the
regulator was switched off, run the exit table and then the clean-up table. Afterwards the chip is in its power-on state and must
be initialised from the start (main document section 7), firmware included.

A board supports BACO when the PowerPlay table of the video BIOS sets the BACO platform capability and
`CC_BIF_BX_FUSESTRAP0` (0x535C) has `STRAP_BIF_PX_CAPABLE` (bit 1) set. amdgpu reads them with the Volcanic Islands `bif_5_0`
definitions; the `bif_4_1` header of these chips gives the same offset and bit.

### GPIO pads (`gpio_tbl`)

| Step | Action | Register | Byte offset | Mask | Shift | Value |
|---|---|---|---|---|---|---|
| 1 | write value << shift | `mmGPIOPAD_EN` | 0x0610 | - | 0 | 0x00000000 |
| 2 | write value << shift | `mmGPIOPAD_PD_EN` | 0x064C | - | 0 | 0x00000000 |
| 3 | write value << shift | `mmGPIOPAD_PU_EN` | 0x0648 | - | 0 | 0x00000000 |
| 4 | write value << shift | `mmGPIOPAD_MASK` | 0x0608 | - | 0 | 0xFF77FFFF |
| 5 | write value << shift | `mmDC_GPIO_DVODATA_EN` | 0x6528 | - | 0 | 0x00000000 |
| 6 | write value << shift | `mmDC_GPIO_DVODATA_MASK` | 0x6520 | - | 0 | 0xFFFFFFFF |
| 7 | write value << shift | `mmDC_GPIO_GENERIC_EN` | 0x6518 | - | 0 | 0x00000000 |
| 8 | read, clear mask, OR value << shift, write | `mmDC_GPIO_GENERIC_MASK` | 0x6510 | 0x00000000 | 0 | 0x3333333 |
| 9 | write value << shift | `mmDC_GPIO_SYNCA_EN` | 0x6598 | - | 0 | 0x00000000 |
| 10 | read, clear mask, OR value << shift, write | `mmDC_GPIO_SYNCA_MASK` | 0x6590 | 0x00000000 | 0 | 0x1111 |

### Reject framebuffer requests (`enable_fb_req_rej_tbl`)

| Step | Action | Register | Byte offset | Mask | Shift | Value |
|---|---|---|---|---|---|---|
| 1 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0300024 |
| 2 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000001 | 0 | 0x1 |
| 3 | write value << shift | `mmBIF_FB_EN` | 0x5490 | - | 0 | 0x00000000 |

### Move engine and memory clocks to the bypass clock (`use_bclk_tbl`)

| Step | Action | Register | Byte offset | Mask | Shift | Value |
|---|---|---|---|---|---|---|
| 1 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500140 |
| 2 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000008 | 3 | 0x1 |
| 3 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500144 |
| 4 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00400000 | 22 | 0x1 |
| 5 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC050015C |
| 6 | poll until (register & mask) == value | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000002 | - | 0x2 |
| 7 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500144 |
| 8 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00400000 | 22 | 0x0 |
| 9 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00800000 | 23 | 0x1 |
| 10 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC050015C |
| 11 | poll until (register & mask) == value | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000002 | - | 0x2 |
| 12 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500144 |
| 13 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00800000 | 23 | 0x0 |
| 14 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500170 |
| 15 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x04000000 | 26 | 0x1 |
| 16 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC050019C |
| 17 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x0000FF00 | 8 | 0x2 |
| 18 | read, clear mask, OR value << shift, write | `mmMPLL_CNTL_MODE` | 0x2BB0 | 0x00000100 | 8 | 0x1 |
| 19 | read, clear mask, OR value << shift, write | `mmMPLL_CNTL_MODE` | 0x2BB0 | 0x00000800 | 11 | 0x0 |

### Turn off the PLLs and memory PHY (`turn_off_plls_tbl`)

| Step | Action | Register | Byte offset | Mask | Shift | Value |
|---|---|---|---|---|---|---|
| 1 | read, clear mask, OR value << shift, write | `mmDISPPLL_BG_CNTL` | 0x04F0 | 0x00000001 | 0 | 0x1 |
| 2 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500204 |
| 3 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000001 | 0 | 0x0 |
| 4 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00001C00 | 10 | 0x0 |
| 5 | read, clear mask, OR value << shift, write | `mmPLL_CNTL` | 0x5C1C | 0x00000001 | 0 | 0x1 |
| 6 | read, clear mask, OR value << shift, write | `mmPLL_CNTL` | 0x5C1C | 0x00000002 | 1 | 0x1 |
| 7 | read, clear mask, OR value << shift, write | `mmPLL_CNTL` | 0x5C1C | 0x00000004 | 2 | 0x1 |
| 8 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500140 |
| 9 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000001 | 0 | 0x1 |
| 10 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000002 | 1 | 0x0 |
| 11 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC0500170 |
| 12 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x02000000 | 25 | 0x1 |
| 13 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x08000000 | 27 | 0x0 |
| 14 | read, clear mask, OR value << shift, write | `mmMPLL_CNTL_MODE` | 0x2BB0 | 0x80000000 | 31 | 0x1 |
| 15 | write value << shift | `mmMPLL_CONTROL` | 0x2BD4 | - | 0 | 0x00000006 |
| 16 | write value << shift | `mmMC_IO_RXCNTL_DPHY0_D0` | 0x2930 | - | 0 | 0x00007740 |
| 17 | write value << shift | `mmMC_IO_RXCNTL_DPHY0_D1` | 0x2948 | - | 0 | 0x00007740 |
| 18 | write value << shift | `mmMC_IO_RXCNTL_DPHY1_D0` | 0x2934 | - | 0 | 0x00007740 |
| 19 | write value << shift | `mmMC_IO_RXCNTL_DPHY1_D1` | 0x294C | - | 0 | 0x00007740 |
| 20 | read, clear mask, OR value << shift, write | `mmMCLK_PWRMGT_CNTL` | 0x2BA0 | 0x00000100 | 8 | 0x0 |
| 21 | read, clear mask, OR value << shift, write | `mmMCLK_PWRMGT_CNTL` | 0x2BA0 | 0x00000200 | 9 | 0x0 |
| 22 | read, clear mask, OR value << shift, write | `mmMC_SEQ_CNTL_2` | 0x2B50 | 0x00000010 | 4 | 0x0 |
| 23 | read, clear mask, OR value << shift, write | `mmMC_SEQ_CNTL_2` | 0x2B50 | 0x00000020 | 5 | 0x0 |
| 24 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC05001A4 |
| 25 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00000008 | 3 | 0x0 |
| 26 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC050019C |
| 27 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x0000FF00 | 8 | 0x4 |
| 28 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC05001AC |
| 29 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x000000FF | 0 | 0x2 |
| 30 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x0000FF00 | 8 | 0x2 |
| 31 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x00FF0000 | 16 | 0x2 |
| 32 | write value << shift | `mmGCK_SMC_IND_INDEX` | 0x0200 | - | 0 | 0xC05001A8 |
| 33 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x000000FF | 0 | 0x2 |
| 34 | read, clear mask, OR value << shift, write | `mmGCK_SMC_IND_DATA` | 0x0204 | 0x0000FF00 | 8 | 0x2 |

### Enter BACO (`enter_baco_tbl`)

| Step | Action | Register | Byte offset | Mask | Shift | Value |
|---|---|---|---|---|---|---|
| 1 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000001 | 0 | 0x1 |
| 2 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000002 | 1 | 0x1 |
| 3 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000002 | - | 0x2 |
| 4 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000004 | 2 | 0x0 |
| 5 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000004 | - | 0x0 |
| 6 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000080 | 7 | 0x0 |
| 7 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000080 | - | 0x0 |
| 8 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000008 | 3 | 0x1 |
| 9 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000008 | - | 0x8 |
| 10 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000040 | - | 0x40 |

### Exit BACO (`exit_baco_tbl`)

| Step | Action | Register | Byte offset | Mask | Shift | Value |
|---|---|---|---|---|---|---|
| 1 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000010 | 4 | 0x1 |
| 2 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000002 | 1 | 0x0 |
| 3 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000008 | 3 | 0x0 |
| 4 | wait | - | - | - | - | 20 ms |
| 5 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000200 | - | 0x200 |
| 6 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000004 | 2 | 0x1 |
| 7 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00001C00 | - | 0x1C00 |
| 8 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000080 | 7 | 0x1 |
| 9 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000010 | 4 | 0x0 |
| 10 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000100 | - | 0x100 |
| 11 | read, clear mask, OR value << shift, write | `mmBACO_CNTL` | 0x5394 | 0x00000001 | 0 | 0x0 |
| 12 | poll until (register & mask) == value | `mmBACO_CNTL` | 0x5394 | 0x00000040 | - | 0x0 |

### Clean-up after exit (`clean_baco_tbl`)

| Step | Action | Register | Byte offset | Mask | Shift | Value |
|---|---|---|---|---|---|---|
| 1 | write value << shift | `mmBIOS_SCRATCH_6` | 0x173C | - | 0 | 0x00000000 |
| 2 | write value << shift | `mmBIOS_SCRATCH_7` | 0x1740 | - | 0 | 0x00000000 |
| 3 | write value << shift | `mmCP_PFP_UCODE_ADDR` | 0xC150 | - | 0 | 0x00000000 |
