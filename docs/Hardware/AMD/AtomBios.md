# AMD ATOM BIOS (AtomBIOS and atomfirmware video BIOS)

Hardware reference for the video BIOS image found on every AMD/ATI GPU from the Radeon X1000 era to the current Radeon and Instinct
parts: where the image lives and how to fetch it, how to validate it, the master command and data tables, the command-table bytecode
and its interpreter (every opcode, operand mode and the indirect-I/O programs), the data tables a driver reads (firmware info, display
object paths, GPIO/I2C, voltage, PowerPlay, VRAM) and the "atomfirmware" (format 3.x) tables of Vega and later chips.

The ATOM BIOS is not a device in its own right: it is a firmware image that every AMD GPU driver must parse, and a small virtual
machine that the driver runs to perform chip-specific sequences (ASIC init, PLL programming, encoder and transmitter control, voltage
changes, memory training) without knowing the registers involved. A driver that implements the interpreter in section 8 and the
calling conventions in sections 7, 12 and 15 can bring up the display and clocks of any ATOM-based chip.

Long generated tables live in the companion files:

- [AtomBios.CommandParams.md](AtomBios.CommandParams.md): the ROM header, the master command table and every command-table parameter
  (PS) structure of the legacy `atombios.h`, with byte offsets and bit fields.
- [AtomBios.DataTables.md](AtomBios.DataTables.md): every data-table structure of the legacy `atombios.h` (firmware info, object
  tables and records, LCD, GPIO/I2C, voltage, VRAM, integrated system info, spread spectrum, VESA timings).
- [AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md): every structure of `atomfirmware.h` (ROM header 2.2, master tables 2.1,
  firmware info 3.x, display object info 1.4/1.5, integrated system info, gfx/smu/umc/vram info, voltage objects v4, the 2.x
  command-table parameters, the ACPI VFCT structures).
- [AtomBios.PowerPlay.md](AtomBios.PowerPlay.md): the PowerPlay table structures (`ATOM_PPLIB_*`) of the legacy images.
- [AtomBios.Constants.md](AtomBios.Constants.md): every constant and enumeration of `atombios.h`, `atomfirmware.h`,
  `atomfirmwareid.h`, `displayobject.h` and `ObjectID.h` (action codes, config bits, scratch-register bits, object IDs, record types).

Related documents: [AmdgpuCore.md](AmdgpuCore.md) and [RadeonKmsCore.md](RadeonKmsCore.md) (the kernel drivers that host the
interpreter), [DisplayCore.md](DisplayCore.md) (the DC display stack that consumes the atomfirmware display tables on Vega and later),
[FirmwarePspSmu.md](FirmwarePspSmu.md) (PSP and SMU firmware, the per-SMU PPTable formats that replace the ATOM PowerPlay table),
[R300.md](R300.md) (R3xx/R4xx, mostly COMBIOS boards), [R600R700.md](R600R700.md), [SouthernSeaIslands.md](SouthernSeaIslands.md),
[VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md), [Vega.md](Vega.md), [Navi1x.md](Navi1x.md) and [Navi4x.md](Navi4x.md) (the chip
documents, which give the register values the ROM-reading sequences below use).

## 1. Scope and identification

### 1.1 Chips covered

The ATOM BIOS format is identified from the image itself, not from the chip family: a driver fetches the ROM (section 7.1), validates
it (section 7.2) and looks for the "ATOM" signature in the ROM header. Images without it on the older Radeons are COMBIOS images
(R100 to R4xx and some R5xx boards), which are out of scope here and handled by the radeon driver's legacy path.

| Generation | Families (Linux names) | Image format | Driver | Display path that uses the tables |
|---|---|---|---|---|
| R4xx/R5xx, RS600/RS690/RS740 | R420 ... R580, RS600, RS690, RS740 (boards with an ATOM image) | atombios (legacy) | radeon | radeon legacy/AVIVO modesetting |
| R6xx, R7xx | R600 ... RV740, RS780/RS880 | atombios | radeon | radeon AVIVO/DCE2-3.2 |
| Evergreen, Northern Islands | CEDAR ... CAYMAN, PALM, SUMO, ARUBA | atombios | radeon | DCE4/DCE5/DCE6.1 |
| Southern Islands | TAHITI, PITCAIRN, VERDE, OLAND, HAINAN | atombios | radeon, amdgpu | DCE6 |
| Sea Islands | BONAIRE, HAWAII, KAVERI, KABINI, MULLINS | atombios | radeon, amdgpu | DCE8 |
| Volcanic Islands, Polaris | TOPAZ, TONGA, FIJI, CARRIZO, STONEY, POLARIS10/11/12, VEGAM | atombios | amdgpu | DCE10/11 (and DC) |
| Vega and later | VEGA10, VEGA12, VEGA20, RAVEN, ARCTURUS, RENOIR, ALDEBARAN, NAVI1x/2x/3x/4x, GC 9.4.3+, APUs | atomfirmware (format 3.x) | amdgpu | DC (bios_parser2) |

amdgpu treats every chip from VEGA10 upward as an atomfirmware image (`is_atom_fw = asic_type >= VEGA10`, decided after a ROM was
found); all earlier chips use the legacy layout. The two formats share the ROM header location, the master-table mechanism, the
command-table format and the interpreter; they differ in the content and revision of the tables (sections 8.9 and 12, 15).

The first row is decided by the image, not by a family list. What the drivers show about it:

- Both Linux radeon and xf86-video-ati 6.14.6 test every chip's ROM for the ATOM signature, whatever its family, and set the
  "ATOM BIOS" flag from that test alone.
- Both drivers contain fixes that only make sense for ATOM images on R4xx chips. radeon corrects the GPIO_I2C_Info clock and data mask
  shifts on R420, R423 and RV410 (section 16). xf86-video-ati refuses to run EnableASIC_StaticPwrMgt with "disable" on R420 and RV410,
  because it hangs some of those chips (`src/radeon_atombios.c`, `atombios_static_pwrmgt_setup`). So ATOM images did ship on some
  R420, R423 and RV410 boards.
- The rest of R3xx/R4xx ships with COMBIOS images.
- On pre-AVIVO chips with an ATOM image (families before RS600), radeon by default reads the ATOM data tables for connectors and
  clocks but programs CRTCs, PLLs and encoders through its legacy register code. It reads the TMDS PLL settings from TMDS_Info and
  the DAC adjustments from CompassionateData (section 12.14). Only with the module option `r4xx_atom=1` does it run the ATOM CRTC and
  encoder command tables on those chips.

### 1.2 Identifying an image

| Item | Where | Meaning |
|---|---|---|
| PCI option ROM signature | bytes 0x00-0x01 = 0x55, 0xAA | standard PCI expansion ROM |
| Image length | byte 0x02 x 512 | length in bytes of the x86 image (used when reading the ROM through an index/data port) |
| ATI signature | 10 bytes at 0x30 = `" 761295520"` (leading space) | AMD/ATI video BIOS |
| ATOM ROM header pointer | u16 at 0x48 | byte offset of the ATOM ROM header (section 8.1) |
| ATOM signature | 4 bytes at header + 4 = `ATOM` (or the byte-reversed `MOTA`, accepted by amdgpu's validity check) | ATOM image |
| ROM header revision | header + 2 (format revision), header + 3 (content revision) | 1.1 legacy; 2.1/2.2 atomfirmware (adds the PSP directory offset) |
| Firmware revision | u32 at FirmwareInfo + 4 (legacy and 3.x) | reported to user space as the VBIOS "version" |
| Part number, version, date, build | ASCII strings, section 7.7 | identification only |

The radeon driver additionally rejects an image whose PCI data structure says it is not x86 code: the u16 at 0x18 points to the PCI
data structure ("PCIR"), and its byte at +0x14 (code type) must be 0.

## 2. Sources

Linux 7.4-rc7 (`drivers/gpu/drm`):

- `amd/amdgpu/atom.c`, `atom.h`: the bytecode interpreter, IIO indexing, image parsing and VBIOS strings.
- `amd/amdgpu/amdgpu_bios.c`: ROM fetching (ATRM, VFCT, SPM, VRAM BAR, ROM BAR, platform ROM, SMUIO port, disabled-ROM reads) and
  validation.
- `amd/amdgpu/amdgpu_atombios.c`, `amdgpu_atomfirmware.c`: data-table parsing for legacy and atomfirmware images, scratch registers,
  FB scratch allocation, ASIC init.
- `amd/amdgpu/atombios_crtc.c`, `atombios_encoders.c`, `atombios_dp.c`, `atombios_i2c.c`: the display command-table protocols.
- `amd/amdgpu/amdgpu_device.c` (post detection), `amdgpu_reg_access.c` (register access path used by the interpreter), `amdgpu_kms.c`
  (VBIOS info query), `cik.c`, `si.c`, `vi.c`, `nv.c`, `soc15.c`, `soc21.c`, `smuio_*.c`, `nbio_*.c`/`nbif_*.c` (ROM index/data
  ports and disabled-ROM sequences).
- `amd/include/atombios.h`, `atomfirmware.h`, `atomfirmwareid.h`, `displayobject.h`, `pptable.h`, `atom-bits.h`, `atom-names.h`,
  `atom-types.h`, `amd/amdgpu/ObjectID.h`: the table and parameter layouts (the companion files are generated from these).
- `amd/include/asic_reg/{bif,dce,smu,smuio,nbio,nbif}/*`: the register offsets quoted in sections 5 and 7.
- `radeon/atom.c`, `atom.h`, `radeon_bios.c`, `radeon_atombios.c`, `radeon_device.c`, `radeon_reg.h`, `r500_reg.h`, `r600_reg.h`:
  the radeon copy of the interpreter and its register callbacks, ROM fetching and the PowerPlay walk.
- `include/uapi/drm/amdgpu_drm.h`: the VBIOS info query.

Also from Linux 7.4-rc7, read to close the earlier gaps:

- `radeon/radeon_display.c` (connector discovery order), `radeon_asic.c` (PLL and MC accessors by family), `atombios_crtc.c`
  (SetCRTC_Timing, PPLL spread spectrum), `atombios_encoders.c` (TV encoder, DIG encoder 1.1), `radeon_encoders.c` (encoder ids
  from SupportedDevicesInfo), `radeon_legacy_encoders.c`, `r100.c`, `rv515.c`.
- `amd/display/dc/bios/bios_parser2.c`, `command_table2.c`, `command_table_helper2.c`, `dce112/command_table_helper2_dce112.c`,
  `dc/link/link_dpms.c`: DC's use of the atomfirmware tables and command tables (sections 12.16, 12.17).
- `amd/pm/powerplay/hwmgr/ppatomctrl.c`, `ppatomfwctrl.c`, `amd/pm/swsmu/smu11/smu_v11_0.c`: ASIC profiling, efuse and SMU clock
  queries (sections 15.7, 15.8).
- `amd/amdgpu/gfx_v8_0.c`: the Polaris10 board quirk.

Other sources. These may disagree with mainline; where they do, both versions are given:

- **xf86-video-ati 6.14.6** (`gitlab.freedesktop.org/xorg/driver/xf86-video-ati`, tag `xf86-video-ati-6.14.6`, shallow clone in
  `reference/xf86-video-ati-6.14.6`). It contains AMD's own AtomBIOS command-table parser, released by AMD in 2006-2007 under the MIT
  licence (parser revision 5.0). The files used:
  - `src/AtomBios/CD_Operations.c`, `Decoder.c`, `hwserv_drv.c` and `includes/CD_Structs.h`, `CD_Opcodes.h`, `Decoder.h`: the vendor
    parser. It is cited below as "the AMD parser".
  - `src/radeon_atombios.c` (the "CAIL" callbacks the parser calls, SupportedDevicesInfo walk), `radeon_atombios.h` (the extra
    `ATOM_SUPPORTED_DEVICES_INFO_HD` layout), `radeon_driver.c` (PLL and MC accessors, option names), `radeon_bios.c`,
    `atombios_output.c` (AUX channel offsets, delay and retry), `src/AtomBios/includes/atombios.h` (AMD's 2007 header).
- The amd-gfx mailing-list patch "drm/amdgpu: fix power distribution issue for Polaris10 XT" (July 2016). Only its title and the
  search-engine summary of its content could be read; the list archive refused the fetch.

Mesa does not parse the video BIOS; no Mesa file was used.

## 3. Hardware overview

### 3.1 The image

```
offset 0x0000  55 AA len  (x86 option ROM header; len = size / 512)
       0x0018  u16 -> PCI data structure ("PCIR")
       0x002F  u8  number of identification strings
       0x0030  " 761295520"
       0x0048  u16 -> ATOM ROM header
       0x0050  date string "MM/DD/YY HH:MM" (14 bytes)
       0x006E  u16 -> identification strings
       ...     x86 code, strings
ATOM ROM header (section 8.1)
       +0x1E  u16 -> master command table  --> u16[] offsets of command tables (bytecode)
       +0x20  u16 -> master data table     --> u16[] offsets of data tables (structures)
command tables: 6-byte header + bytecode
data tables:    4-byte common header + structure
```

All multi-byte values in the image are little-endian. All offsets inside the ATOM structures are byte offsets from the start of the
image (absolute), except where a table says otherwise (object-table sub-offsets, PowerPlay sub-offsets and the relative LCD record
offset: those are relative to the start of their data table). The image is at most 64 KB addressable by the u16 offsets of the
master tables, but full images are larger (up to 256 KB is read by amdgpu) because they also carry the x86 and UEFI GOP code.

### 3.2 The execution model

A command table is a small program in ATOM bytecode. The driver runs it on the host CPU, inside its own interpreter (section 8.5),
with:

- a parameter space (PS): a caller-supplied array of little-endian dwords holding the table's inputs, which the table overwrites with
  its outputs;
- a workspace (WS): a zeroed array of dwords private to that table invocation, plus nine special WS registers that hold interpreter
  state;
- an FB scratch area: a driver-allocated buffer (default 20 KB) that stands in for the "frame buffer scratch" the BIOS used under
  the x86 VBIOS, also used to pass DP AUX and I2C payloads;
- callbacks for register access: MMIO registers by dword index, PLL registers, MC registers, and indirect I/O programs (IIO) stored
  in the image that describe how to reach indexed register spaces;
- data tables, reachable by index through the master data table.

The interpreter has no stack; command tables may call other command tables (CALL_TABLE), passing a sub-window of the caller's PS.
There is no interrupt or asynchronous completion: a table runs to its end (EOT) on the calling thread, with millisecond and
microsecond delays executed by the host.

## 4. Bus resources

The interpreter itself uses only the GPU's MMIO register BAR (and, on radeon, the I/O BAR) through the register callbacks. The
image can be obtained from several places (section 7.1):

| Source | Resource | Notes |
|---|---|---|
| PCI expansion ROM BAR | the device's ROM BAR, mapped and enabled by the OS | the normal source on discrete cards; may be a shadow copy at 0xC0000 on the boot VGA device |
| VRAM BAR copy | BAR 0 (frame buffer aperture), first 256 KB | written by the system BIOS for IGPs when a discrete card is primary, and by the host for SR-IOV virtual functions; only valid on a posted discrete GPU |
| ACPI VFCT table | system firmware table "VFCT" | UEFI systems; holds one or more images keyed by PCI vendor/device and bus/slot/function |
| ACPI ATRM method | `ATRM` method under the GPU's ACPI device | hybrid-graphics laptops; reads the image in 4 KB pieces |
| SPM (SRAT) | memory range found through the ACPI SRAT for GPUs whose VRAM is system memory | amdgpu only, for such virtualization setups |
| Platform ROM | the ROM address/length the PCI core recorded from platform firmware | e.g. images supplied by firmware on non-x86 platforms |
| ROM index/data port | MMIO registers (SI: ROM_INDEX/ROM_DATA; CIK/VI: SMC indirect; SOC15+: SMUIO ROM_INDEX/ROM_DATA) | reads the SPI flash dword by dword; discrete only |

## 5. Register reference

The ATOM BIOS defines no registers of its own. The registers below are the ones a driver touches to fetch the image, to talk to the
BIOS through its scratch registers, or that the BIOS protocol is defined on. Offsets marked "dword" are dword indices (byte offset /
4), as amdgpu uses them; "byte" offsets are as radeon uses them.

### 5.1 BIOS scratch registers

Eight (radeon) or sixteen (amdgpu) 32-bit scratch registers shared between the VBIOS, the system BIOS/ACPI methods and the driver.

| Chip range | Location of BIOS_SCRATCH_0 | Count used |
|---|---|---|
| radeon, before R600 | byte 0x0010 (`RADEON_BIOS_0_SCRATCH`), consecutive dwords | 8 |
| radeon, R600 and later | byte 0x1724 (`R600_BIOS_0_SCRATCH`), consecutive dwords | 8 |
| amdgpu, SI/CIK/VI (legacy images) | dword 0x05C9 (`mmBIOS_SCRATCH_0` of BIF 3.0, 4.1, 5.0, 5.1) | 16 |
| amdgpu, atomfirmware images | dword index from `firmware_info.bios_scratch_reg_startaddr` (firmware info 3.1, offset 0x18) | 16 |

Register n is BIOS_SCRATCH_0 + n. The meanings of the bits (connected devices, active devices, requests, backlight, DPMS, critical
state, init-complete) are listed in [AtomBios.Constants.md](AtomBios.Constants.md), section "BIOS scratch register bits"; the ones a
driver must handle are:

| Register | Bits | Name | Use |
|---|---|---|---|
| S0 | per device | `ATOM_S0_CRT1_MASK`, `ATOM_S0_CRT2_MASK`, `ATOM_S0_CV_MASK(_A)`, `ATOM_S0_TV1_COMPOSITE(_A)`, `ATOM_S0_TV1_SVIDEO(_A)`, LCD1, DFPn | connected-device bits; DAC load detection reports its result here |
| S2 | 15:8 | `ATOM_S2_CURRENT_BL_LEVEL_MASK` (0xFF00), shift 8 | current backlight level, shared with ACPI |
| S2 | 16 | `ATOM_S2_DEVICE_DPMS_STATE` (0x10000) | VBIOS DPMS state; cleared by the driver at init |
| S2 | 29 | `ATOM_S2_VRI_BRIGHT_ENABLE` (0x20000000) | cleared at init so that the BIOS (not VRI) controls the backlight |
| S3 | per device | active-device bits (`ATOM_S3_*_ACTIVE`) | set when the driver enables an output |
| S3 | 29 | `ATOM_S3_ASIC_GUI_ENGINE_HUNG` (0x20000000) | set by the driver while the GPU is hung, cleared after reset |
| S4 | 3:0 | memory vendor | read on atomfirmware images (umc_info 4.0) |
| S4 | 23:16 | VRAM module id | selects the vram_module entry of VRAM_Info |
| S6 | 4 | `ATOM_S6_ACC_MODE` (0x10) | cleared while the driver holds the "critical state" lock |
| S6 | 8 | `ATOM_S6_CRITICAL_STATE` (0x100) | set while the driver programs outputs |
| S6 | 29 | `ATOM_S6_ACC_BLOCK_DISPLAY_SWITCH` (0x20000000) | set at init: the BIOS must not switch displays on hotkeys |
| S6 | per device | `ATOM_S6_ACC_REQ_*` | display-switch request bits, cleared by the driver when it takes the device |
| S7 | 9 | `ATOM_S7_ASIC_INIT_COMPLETE_MASK` (0x200) | set by ASIC_Init; amdgpu uses it as "posted" on Bonaire and later |

### 5.2 ROM access registers

| Chip | Register | Offset | Field | Use |
|---|---|---|---|---|
| SI | ROM_INDEX | dword 0x2A | 31:0 byte address | set to 0, then read ROM_DATA repeatedly (auto-increment) |
| SI | ROM_DATA | dword 0x2B | 31:0 | next dword of the SPI ROM |
| CIK | SMC_IND_INDEX_0 / SMC_IND_DATA_0 | dword 0x80 / 0x81 | | SMC indirect space; ixROM_INDEX = 0xC0600010, ixROM_DATA = 0xC0600014 |
| VI | SMC_IND_INDEX_11 / SMC_IND_DATA_11 | dword 0x1AC / 0x1AD | | same indirect ROM_INDEX/ROM_DATA as CIK |
| SMUIO 9.0.0, 9.0.1, 10.0.0, 10.0.1, 10.0.2 | ROM_INDEX / ROM_DATA | dword 0x28 / 0x29 (SMUIO segment 0) | 31:0 | direct ROM port (auto-increment) |
| SMUIO 11.0.0, 11.0.2, 11.0.3, 11.0.4, 11.0.7, 11.0.8 | ROM_INDEX / ROM_DATA | dword 0xE4 / 0xE5 (SMUIO segment 0) | 31:0 | |
| SMUIO 11.0.6, 11.0.10, 11.0.11, 11.5.0, 11.5.2, 13.0.1, 13.0.2, 13.0.9, 13.0.10 | ROM_INDEX / ROM_DATA | dword 0xE5 / 0xE6 (SMUIO segment 0) | 31:0 | |
| SMUIO 13.0.6, 13.0.8, 14.0.0, 14.0.1, 14.0.2, 15.0.8 | ROM_INDEX / ROM_DATA | dword 0xE4 / 0xE5 (SMUIO segment 0) | 31:0 | |
| SMUIO 13.0.3, 13.0.11, 15.0.0, 15.0.3, 15.0.5 | (none) | | | no ROM port in Linux; these SMUIO versions are used by APU-style parts |
| NBIO 4.3.0/4.3.1, NBIF 6.3.1 (also NBIO 7.11.4), NBIO 6.3.2, NBIF 7.10.0 | REGS_ROM_OFFSET_CTRL | dword 0xCC23 (NBIO segment 5) | 6:0 ROM_OFFSET | start of the VBIOS in the flash, in units of 128 KB (the start address is ROM_OFFSET << 17). On every other NBIO/NBIF version Linux does not read this register and uses start address 0 |
| SI, CIK, VI | BUS_CNTL | dword 0x1508 | 1 BIOS_ROM_DIS | must be 0 for the ROM BAR to decode |
| SI | ROM_CNTL | dword 0x580 | 1 SCK_OVERWRITE | forces the SPI clock source while reading a disabled ROM |
| CIK, VI | ROM_CNTL | SMC indirect 0xC0600000 | 1 SCK_OVERWRITE | same |
| SI, CIK, VI | D1VGA_CONTROL / D2VGA_CONTROL | dword 0xCC / 0xCE | 0 MODE_ENABLE, 8 TIMING_SELECT | VGA mode of display controllers 1 and 2 |
| SI, CIK, VI | VGA_RENDER_CONTROL | dword 0xC0 | 17:16 VSTATUS_CNTL | VGA renderer status |

The radeon register variants used for the same purpose (byte offsets) are listed with the sequences in section 7.1.3.

SOC15-style offsets are dword offsets relative to the IP block's register segment, whose base comes from the IP discovery table
(absolute dword index = segment base + offset; see [AmdgpuCore.md](AmdgpuCore.md)). The IP versions are those reported by IP discovery
for the SMUIO and NBIO blocks. The NBIO 6.3.2 variant adds 1 to the ROM_OFFSET field value before shifting: the register reads 1 while
the image actually starts at 2 x 128 KB (a workaround Linux applies to that NBIO revision only). The NBIO 7.9 register header also
defines REGS_ROM_OFFSET_CTRL (0xCC23, segment 8), but Linux does not use it there. APUs do not support reading the ROM through the
SMUIO port: their VBIOS is part of the system BIOS image.

## 6. Access patterns

### 6.1 Register access from the interpreter

The bytecode addresses registers by **dword index** (the u16 operand plus the current register block, section 8.5.3). The driver's
callbacks implement four spaces:

| Space | Bytecode operand | amdgpu | radeon |
|---|---|---|---|
| MMIO (io mode MM) | REG operand, index = u16 + reg_block | `WREG32/RREG32(index)`; an index beyond the MMIO BAR is routed to the indirect PCIE register space | byte offset = index x 4 through the MMIO BAR |
| Indirect I/O (io mode IIO n) | REG operand while an IIO program is selected | runs IIO program n (section 8.6), whose READ/WRITE ops use the MMIO callback | same, but IIO READ/WRITE go through the I/O BAR when one exists (byte offset index x 4), falling back to MMIO; on RV515 a dummy read of the I/O register precedes each write |
| PLL | PLL operand, u8 index | read returns 0, write does nothing | up to R580: CLOCK_CNTL_INDEX (byte 0x08, index in bits 5:0, bit 7 write enable) / CLOCK_CNTL_DATA (byte 0x0C), with the R100-era PLL errata delays. R600 and later: no accessor; the callback logs an error and takes `BUG_ON` |
| MC | MC operand, u8 index | read returns 0, write does nothing | R420: MC_IND_INDEX/DATA at 0x1F8/0x1FC. RV515 and every later family, R600+ discrete included: MC_IND_INDEX = 0x7F0000 \| index (byte 0x70), data at 0x74, index cleared afterwards. RS400/RS480, RS600, RS690/RS740, RS780/RS880: their own northbridge MC index/data pairs |

The PLL and MC rows for the AMD-era drivers (xf86-video-ati 6.14.6, `radeon_driver.c`, `RADEONINPLL`/`RADEONINMC`):

- The PLL space uses the same CLOCK_CNTL_INDEX/DATA pair (6-bit index) on every family the driver supports, R600+ included.
- The MC space uses R300_MC_IND_INDEX before AVIVO, and AVIVO_MC_INDEX (index | 0x7F0000 to read, | 0xFF0000 to write) on RV515-R580.
  RS600, RS690/RS740 and RS780/RS880 use their own pairs.
- On **every other R600-or-later chip, MC reads return 0 and writes are dropped**, as on amdgpu.

What this means for images:

- radeon takes `BUG_ON` on any PLL operand from R600 on (Evergreen, NI, SI and CIK included). In the many years radeon has driven
  those chips no such crash has been reported, which strongly suggests that their command tables do not use the PLL operand space.
- For the MC space the drivers disagree: radeon forwards to MC_IND_INDEX, while xf86-video-ati and amdgpu answer 0. A native driver
  should follow amdgpu for SI and later and radeon for R6xx-NI, and log any access it sees. Section 19 gives the image scan that would
  settle this.

A write to MMIO dword index 0 (the MM_INDEX register on the chips that have it) is performed with the value shifted left by 2: the
bytecode stores a dword index there, and the hardware wants a byte address. The AMD parser does the same (`PutDataRegister`). Its
CLEAR of MMIO index 0 clears the whole register, whatever the alignment. Like amdgpu, the AMD parser's register callback sends a
dword index beyond the MMIO BAR through MM_INDEX/MM_DATA (`CailReadATIRegister`).

**PCI-configuration and system-I/O spaces** (SET_PCI_PORT, SET_SYSIO_PORT). Neither Linux interpreter implements them: an access in
those modes is skipped and reads return 0. The AMD parser defines them as follows (`CD_Operations.c`, `hwserv_drv.c`,
`radeon_atombios.c` of xf86-video-ati 6.14.6):

| Item | PCI port | System I/O port |
|---|---|---|
| Opcode length | 1 byte: the opcode only. Linux skips one more byte after it (section 8.5.6) | same |
| Address | (u16 operand + reg_block) is a dword index. The callback reads or writes the GPU's own PCI configuration space at byte offset index x 4 | the parser passes the same index to its system-I/O service routine; whether that routine treats it as a port number or as index x 4 is not shown by any source |
| Width | from the instruction's source alignment: [31:0] is 32 bits, any word alignment 16 bits, any byte alignment 8 bits | same |
| Data | reads return the bytes at that offset, zero-extended, and then go through the normal alignment merge. Writes send the low bytes of the merged 32-bit destination value, with no shift for the alignment | same |
| Implementation in the AMD driver build | performed through the host's config-space calls. In 6.14.6 these calls receive a width in bytes but read it as bits, so every PCI-port access logs "Unsupported size" (legacy path) or transfers 0 bytes (libpciaccess path) | stubbed in `hwserv_drv.c`: reads return 0, writes are dropped, and the intended call is left commented out. No public source contains a working system-I/O implementation; the BIOS-side (option ROM) build of the parser is not public |

No open-source host driver has ever performed a PCI-port or system-I/O access for a command table. A native driver should implement
the PCI-port semantics above for the GPU's own function, refuse system I/O (log it and return 0), and record any image that uses
either. The open question of whether any shipped table depends on them is in section 19.

### 6.2 Locking and reentrancy

- One interpreter context exists per GPU. Every top-level table execution takes the context mutex and resets the shared state
  (section 8.5.1). Nested CALL_TABLE executions run under the same lock.
- The FB scratch area is shared by all tables. Users that pass data through it (DP AUX, HW I2C) must hold a lock across "copy in,
  execute, copy out": radeon uses a separate scratch mutex for that, amdgpu relies on the per-channel mutex plus the context mutex.
- Delays: DELAY_MILLISEC may sleep when the caller can sleep, and busy-waits otherwise; DELAY_MICROSEC always busy-waits.
- A table may loop polling a register. The interpreter aborts the table if the same backward jump target is taken continuously for
  more than 20 s (amdgpu) or 5 s (radeon); the execution then returns an error.

### 6.3 Byte order

The PS and FB scratch contents are little-endian dwords. On a big-endian host, the PS words must be converted, and byte payloads
copied into the FB scratch (AUX/I2C) must be swapped per dword with the length rounded up to 4 bytes.

## 7. Initialization

### 7.1 Fetching the image

#### 7.1.1 Order of sources

amdgpu, APU:

1. ACPI VFCT.
2. VRAM BAR (first 256 KB of BAR 0).
3. PCI ROM BAR.
4. Platform ROM.

amdgpu, discrete GPU:

1. ACPI ATRM, only when the device is not removable (not behind a Thunderbolt-style hot-plug bridge). The ATRM method is looked for
   on any PCI display device of class VGA or "other display"; it is called with two integer arguments (offset, length) and returns a
   buffer. The image is read in 4 KB pieces up to 256 KB, stopping at the first short piece.
2. ACPI VFCT.
3. SPM (system memory used as VRAM, located through SRAT), 256 KB.
4. VRAM BAR: only when the GPU does not need posting (section 7.4), and BAR 0 has a non-zero length. Required for SR-IOV virtual
   functions. (With the SR-IOV "dynamic critical region" feature the image comes from a host-provided data table instead.)
5. If the ROM resource is a shadow copy or the device is the boot VGA device: ROM BAR, then platform ROM; otherwise platform ROM,
   then ROM BAR.
6. ROM index/data port (section 7.1.2).
7. Disabled ROM BAR (section 7.1.3).

radeon tries, in this order: ATRM (discrete GPUs only, same 4 KB/256 KB rules; accepted when at least one full piece was read and the
image starts with 0x55 0xAA), VFCT, the VRAM copy (always on IGPs; on discrete GPUs only when the card is already posted, section 7.4),
the ROM BAR, the disabled-ROM sequence of section 7.1.3 (on IGPs this step is the VRAM copy again), and the platform ROM. radeon's
per-source check is only the 0x55 0xAA signature (and a non-zero ROM size); the remaining checks of section 7.2 are made once on the
chosen image, which is dropped (no further source tried) if they fail.

Every amdgpu candidate must pass the validity check of section 7.2; a candidate that fails is discarded and the next source is tried.

VFCT walk: the table starts with the 36-byte ACPI header; `VBIOSImageOffset` (u32 at 0x34) is the offset of the first image. Each
image is a 28-byte `VFCT_IMAGE_HEADER` (PCI bus, device, function as u32; vendor id, device id, subsystem vendor, subsystem id as
u16; revision u32; image length u32) followed by the image bytes. Walk while the offset is inside the table; reject a header or
image that would run past the table length. An image matches when vendor id and device id equal the device's, the device and
function equal its PCI slot and function, and the bus equals the device's bus number as seen by the firmware (amdgpu uses the
upstream bridge's secondary bus number where the OS renumbered buses). See `uefi_acpi_vfct` and `vfct_image_header` in
[AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md).

#### 7.1.2 Reading through the ROM port

1. Read the first 0x3C bytes (enough to cover the 11-byte signature field at 0x30).
2. Check 0x55 0xAA and `" 761295520"` at 0x30.
3. Length = byte 2 x 512, rounded up to 4 bytes.
4. Set the start address and read `length / 4` dwords from the data register:
   - SI: write 0 to ROM_INDEX, read ROM_DATA.
   - CIK, VI: write ixROM_INDEX (0xC0600010) to the SMC index register (CIK: SMC_IND_INDEX_0; VI: SMC_IND_INDEX_11), write 0 to the data
     register, then write ixROM_DATA (0xC0600014) to the index register and read the data register repeatedly. (The interrupt-safe
     lock of the SMC indirect space must be held throughout.)
   - SOC15 and later: write `ROM_OFFSET << 17` (0 on NBIO versions without REGS_ROM_OFFSET_CTRL, section 5.2) to the SMUIO
     ROM_INDEX register, read SMUIO ROM_DATA repeatedly. Not available on APUs or on SMUIO versions without a ROM port.
   - All variants: the data register auto-increments; no delay or status poll is used between reads.
5. Validate the whole image (section 7.2).

#### 7.1.3 Reading a disabled ROM BAR

When the ROM BAR exists but the BIOS left the ROM decode or the SPI clock disabled, the driver temporarily enables it. Each sequence
saves every register it changes and restores them afterwards. amdgpu supports this only on SI, CIK and VI; NV, SOC15 and SOC21 do not
implement it.

SI, CIK, VI (amdgpu, dword offsets):

1. BUS_CNTL (0x1508): clear BIOS_ROM_DIS (bit 1).
2. If the chip has display controllers: D1VGA_CONTROL (0xCC) and D2VGA_CONTROL (0xCE): clear MODE_ENABLE (bit 0) and TIMING_SELECT
   (bit 8); VGA_RENDER_CONTROL (0xC0): clear VSTATUS_CNTL (bits 17:16).
3. ROM_CNTL (SI: 0x580; CIK/VI: SMC indirect 0xC0600000): set SCK_OVERWRITE (bit 1).
4. Map and copy the ROM BAR, validate.
5. Restore the registers.

radeon variants (byte offsets through the MMIO BAR). Every variant reads all the registers it changes first, then writes them, maps and
copies the ROM BAR (accepting it only when it starts with 0x55 0xAA), and finally writes every saved value back. Common pieces:

- AVIVO VGA bits: AVIVO_D1VGA_CONTROL 0x330 and AVIVO_D2VGA_CONTROL 0x338: clear MODE_ENABLE (bit 0) and TIMING_SELECT (bit 8);
  AVIVO_VGA_RENDER_CONTROL 0x300: clear VGA_VSTATUS_CNTL (bits 17:16).
- VIP off: RADEON_VIPH_CONTROL 0xC40: clear VIPH_EN (bit 21).

| Family (selection order) | Sequence |
|---|---|
| IGP (any family) | no register sequence: the "disabled ROM" step reads the VRAM copy again (first 256 KB of BAR 0) |
| BARTS and later (Northern Islands, SI, CIK on radeon) | R600_BUS_CNTL 0x5420: clear BIOS_ROM_DIS (bit 1); AVIVO VGA bits, skipped on chips without a display engine; R600_ROM_CNTL 0x1600: set SCK_OVERWRITE (bit 1). No VIP step |
| RV770 up to Evergreen (R700 path) | VIP off; R600_BUS_CNTL: clear bit 1; AVIVO VGA bits; then R600_ROM_CNTL: set SCK_OVERWRITE, except on RV730, which first sets SPLL_BYPASS_EN (bit 3) in CG_SPLL_FUNC_CNTL 0x600, polls CG_SPLL_STATUS 0x60C until SPLL_CHG_STATUS (bit 1) is 1, and then **clears** SCK_OVERWRITE. On restore RV730 writes CG_SPLL_FUNC_CNTL back first and polls SPLL_CHG_STATUS again. Linux polls without a timeout; a native driver should bound the poll |
| R600 family (R600 up to RV770) | VIP off; R600_BUS_CNTL: clear bit 1; AVIVO VGA bits; R600_ROM_CNTL: SCK_PRESCALE_CRYSTAL_CLK (bits 31:28) = 1 and set SCK_OVERWRITE; R600_GENERAL_PWRMGT 0x618: clear OPEN_DRAIN_PADS (bit 11); clear bit 10 (0x400) in R600_CTXSW_VID_LOWER_GPIO_CNTL 0x718, R600_HIGH_VID_LOWER_GPIO_CNTL 0x71C, R600_MEDIUM_VID_LOWER_GPIO_CNTL 0x720 and R600_LOW_VID_LOWER_GPIO_CNTL 0x724; set bit 10 in R600_LOWER_GPIO_ENABLE 0x710 |
| RS600 up to R600 (AVIVO: RS600, RS690, RS740, R5xx) | RADEON_SEPROM_CNTL1 0x1C0: SCK_PRESCALE (bits 31:24) = 0x0C; RADEON_GPIOPAD_A 0x19C, GPIOPAD_EN 0x1A0, GPIOPAD_MASK 0x198: write 0; VIP off; RV370_BUS_CNTL 0x4C: clear BIOS_DIS_ROM (bit 2); AVIVO VGA bits |
| older (legacy path) | RADEON_SEPROM_CNTL1 0x1C0: SCK_PRESCALE = 0x0C; VIP off; BUS_CNTL: on PCIe RV370_BUS_CNTL 0x4C clear bit 2, otherwise RADEON_BUS_CNTL 0x30 clear BIOS_DIS_ROM (bit 12); RADEON_CRTC_GEN_CNTL 0x50: clear CRTC_EN (bit 25), set CRTC_DISP_REQ_EN_B (bit 26) and CRTC_EXT_DISP_EN (bit 24); on dual-CRTC chips RADEON_CRTC2_GEN_CNTL 0x3F8: clear CRTC2_EN (bit 25), set CRTC2_DISP_REQ_EN_B (bit 26); RADEON_CRTC_EXT_CNTL 0x54: clear CRTC_CRT_ON (bit 15), set CRTC_SYNC_TRISTAT (bit 11) and CRTC_DISPLAY_DIS (bit 10); on the device "QY" (PCI ID 0x5159) also clear FP2_ON (bit 2) in RADEON_FP2_GEN_CNTL 0x288 |

### 7.2 Validating the image

An image is accepted when all of the following hold:

1. At least 0x49 bytes long.
2. Bytes 0-1 are 0x55, 0xAA.
3. The u16 at 0x48 (ROM header offset) is non-zero and the header + 4 lies inside the image.
4. The four bytes at header + 4 are `ATOM` or `MOTA`.

When the image is then parsed (section 7.3), the interpreter also checks the u16 at 0 equals 0xAA55 and the ten characters at 0x30
equal `" 761295520"`. A robust driver should additionally check that every master-table offset and every table it reads, plus the
table's declared size, lies inside the image: the Linux parsers trust the image (section 16).

### 7.3 Parsing

1. Read the ROM header offset (u16 at 0x48). Master command table = u16 at header + 0x1E; master data table = u16 at header + 0x20.
2. Index the IIO programs: the IndirectIOAccess data table is master data entry 23 (u16 at master data table + 0x32); its programs
   start 4 bytes after the table start (section 8.6). Abort the parse if this fails to allocate.
3. If the master data table and its FirmwareInfo entry (entry 4, u16 at master data table + 0x0C) are non-zero, read the firmware
   revision (u32 at FirmwareInfo + 4).
4. Extract the identification strings (section 7.7).

### 7.4 Post detection

"Posting" means running ASIC_Init so that the memory controller and clocks are up; the system BIOS posts the boot GPU, but secondary
GPUs, GPUs after a full reset, and GPUs in some virtualization setups must be posted by the driver.

amdgpu decides as follows, first rule that applies:

1. SR-IOV virtual function: never post.
2. Multi-die (AID) APUs: the VBIOS is skipped entirely, never post. When VRAM is system memory located through SRAT (SPM), or on
   multi-die discrete parts in passthrough, the VBIOS is optional: if none was found, do not post.
3. Passthrough of Fiji: post when the SMC firmware (`amdgpu/fiji_smc.bin`) cannot be loaded or its version (the u32 at byte offset
   276, dword 69, of the file) is below 0x00160E00; older SMC firmware hangs after a VM reboot unless the driver posts.
4. While an XGMI hive reset is pending at init: do not post (the hive reset is done first).
5. If the driver has just reset the ASIC (the reset-on-init done when the chip reports it needs one, for example after an unclean
   driver unload, or an SI/CIK/VI PCI config reset that completed), post.
6. Bonaire and later (legacy) and all atomfirmware chips: the GPU needs posting when BIOS_SCRATCH_7 bit 9
   (`ATOM_S7_ASIC_INIT_COMPLETE_MASK`) is clear.
7. Older amdgpu chips (SI): needs posting when CONFIG_MEMSIZE (dword 0x150A) reads 0 or 0xFFFFFFFF.

The same test runs on resume (section 15.7), so a GPU that lost power is re-posted.

radeon (byte offsets):

1. Bonaire and later running as a virtual machine guest: always post. R5xx and older booted through EFI on an Apple board: always post.
2. Unless the chip has no display engine: DCE4 and later: OR together CRTC_CONTROL (0x6E70 + CRTC offset; offsets 0x0, 0xC00,
   0x9800, 0xA400, 0xB000, 0xBC00 for CRTC0-5, as many as the chip has) and test CRTC_MASTER_EN (bit 0). AVIVO (RS600-R7xx):
   D1CRTC_CONTROL 0x6080 | D2CRTC_CONTROL 0x6880, bit 0 (CRTC_EN). Older: CRTC_GEN_CNTL 0x50 | CRTC2_GEN_CNTL 0x3F8, bit 25
   (CRTC_EN). If set, the card is posted.
3. Otherwise read CONFIG_MEMSIZE (R600 and later 0x5428, older 0xF8): non-zero means posted.
4. Not posted: run ASIC_Init (section 7.6) if a BIOS image was found; otherwise continue without posting.

### 7.5 Scratch-register and FB-scratch setup

Legacy images:

1. BIOS_SCRATCH base = 0x5C9 (amdgpu) or the per-family base (radeon).
2. S2: clear `ATOM_S2_VRI_BRIGHT_ENABLE` and `ATOM_S2_DEVICE_DPMS_STATE` (radeon clears the DPMS bit only on DCE4 and later).
3. S6: set `ATOM_S6_ACC_BLOCK_DISPLAY_SWITCH`.
4. FB scratch size: read VRAM_UsageByFirmware (master data entry 11), first `asFirmwareVramReserveInfo` entry: start address
   (u32, bits 31:30 are operation flags) and size in KB (u16). If the flags equal `ATOM_VRAM_BLOCK_SRIOV_MSG_SHARE_RESERVATION` (2)
   the block is an SR-IOV message area: reserve VRAM at `(start & 0x3FFFFFFF) << 10`, `size << 10` bytes, and use the default scratch
   size. Otherwise the scratch size is `size x 1024`. A size of 0 means the default, 20 KB. Allocate that many zeroed bytes.

atomfirmware images:

1. BIOS_SCRATCH base = `firmware_info.bios_scratch_reg_startaddr` (dword index).
2. Cache `firmware_info.firmware_capability` (u32 at 0x10; bits in [AtomBios.Constants.md](AtomBios.Constants.md), enum
   `atombios_firmware_capability`: bit 0 FIRMWARE_POSTED, bit 1 GPU_VIRTUALIZATION, bit 6 WMI_SUPPORT, bit 7 HWEMU_ENABLE, bit 8
   HWEMU_UMC_CFG, bit 9 SRAM_ECC, bit 10 ENABLE_2STAGE_BIST_TRAINING, bit 15 ENABLE_2ND_USB20PORT, bit 17 DYNAMIC_BOOT_CFG_ENABLE).
3. vram_usagebyfirmware 2.1: `start_address_in_kb` (flags in bits 31:30), `used_by_firmware_in_kb`, `used_by_driver_in_kb`. If the
   flags equal 2 (SR-IOV message share) reserve `used_by_firmware_in_kb` KB at `(start & 0x3FFFFFFF) << 10` and use the default
   scratch; otherwise the scratch size is `used_by_driver_in_kb << 10`.
4. vram_usagebyfirmware 2.2 (and any later crev): on an SR-IOV virtual function, reserve the firmware region
   (`fw_region_start_address_in_kb`, `used_by_firmware_in_kb`) unless its start address has flag bit 30
   (`ATOM_VRAM_BLOCK_NEEDS_NO_RESERVATION << 30`) set, and likewise the driver region 0 (`driver_region0_start_address_in_kb`,
   `used_by_driver_region0_in_kb`). The scratch always gets the default size.
5. Default scratch size 20 KB.

The legacy constant `ATOM_VRAM_RESERVE_SIZE` and the HW icon/DP training/stack addresses near it in `atombios.h` describe where the
x86 VBIOS keeps its own data in VRAM; a native driver only needs to keep that VRAM range (the start address reported by
VRAM_UsageByFirmware) unused while the VBIOS may still run.

### 7.6 ASIC init (posting)

Which form amdgpu uses depends on the graphics core (GC) IP version, not on the image format: GC 9.4.3, 9.4.4, 9.5.0 and GC 11.0
and later use the "v2.1" form; every other chip (SI to Polaris, and also Vega10/12/20, Raven, Arcturus, Renoir, Aldebaran and Navi1x/2x
with atomfirmware images) uses the legacy form. Before either form amdgpu does a per-SoC pre-step: on SOC15 chips with DCN 1.0/1.0.1
it writes back DCHUBBUB_SDPIF_MMIO_CNTRL_0 saved at init (see [Vega.md](Vega.md)); on the others nothing.

Legacy form (command table 0, ASIC_Init):

1. FirmwareInfo / firmwareinfo (master data entry 4): default engine clock = u32 at +8, default memory clock = u32 at +0xC, both in
   10 kHz units (the same offsets as `bootup_sclk_in10khz` / `bootup_mclk_in10khz` of firmware_info 3.1-3.4). Both must be non-zero,
   otherwise do not execute and report failure.
2. The ASIC_Init entry of the master command table (u16 at master command table + 4) must be non-zero.
3. Build a 16-dword zeroed PS; PS[0] = engine clock, PS[1] = memory clock. Execute command table 0 with a PS size of 16.
4. radeon, before R600: then execute SpeedFanControl (command table 0x39), if present, with a **zeroed** 16-dword PS.
5. Success is visible as `ATOM_S7_ASIC_INIT_COMPLETE_MASK` in BIOS_SCRATCH_7.

v2.1 form (GC 9.4.3/9.4.4/9.5.0, GC 11+):

1. Wait for the PSP bootloader to report ready (bare metal only; the PSP-specific poll is in [FirmwarePspSmu.md](FirmwarePspSmu.md)).
   If the VBIOS is optional for this part (section 7.4 rule 2) and none was found, stop here.
2. firmwareinfo (any revision): u32 at 0x08 and u32 at 0x0C, read as `bootup_sclk_in10khz` and `bootup_mclk_in10khz`. Note that
   firmware_info 3.5 renames these two dwords `bootup_clk_reserved[2]`; amdgpu still passes whatever they hold.
3. ASIC_Init must have format revision 2, content revision 1 or higher; otherwise fail.
4. PS = `asic_init_ps_allocation_v2_1` (2 parameter dwords + 16 reserved dwords), zeroed: engine parameter dword = sclk (bits 23:0) |
   `b3NORMAL_ENGINE_INIT` (0) << 24; memory parameter dword = mclk (bits 23:0) | memflag << 24. memflag is
   `b3DRAM_SELF_REFRESH_EXIT` (0x20) when the frame buffer contents are to be kept (VRAM left in self refresh) and 0 when the frame
   buffer was reset. Linux always posts with memflag 0 (it never asks for self-refresh exit). Other engine flags defined:
   `b3SRIOV_SKIP_ASIC_INIT` (0x02), `b3SRIOV_LOAD_UCODE` (0x40); Linux does not use them.
5. Execute command table 0 with the PS size in bytes.

### 7.7 Identification strings

| String | Location | Rule |
|---|---|---|
| Name | count = byte 0x2F; strings at u16 0x6E | skip `count` NUL-terminated strings (part number, ASIC, PCI type, memory type), then skip two bytes (CR LF); the name is the following text up to 63 bytes, with trailing spaces removed. "--N/A--" when count is 0 or the pointers leave the image |
| Part number | the first string at u16 0x6E when count is non-zero, otherwise the text at 0x80 | if empty, search bytes 3-1024 for the prefix `"ATOMBIOS"` and start after it; a single leading NUL is skipped. Copy up to 43 characters (BIOS_STRING_LENGTH) while they are in the range 0x20-0x7A |
| Version | search from u16 0x6E to u16 0x48 (if that range is empty: bytes 3-1024) for `"ATOMBIOSBK-AMD"`; skip 18 characters ("ATOMBIOSBK-AMD VER") | 32 characters |
| Date | 14 bytes at 0x50 in the form `MM/DD/YY HH:MM` | reported as `20YY/MM/DD HH:MM` |
| Build | the ROM header's config file name pointer (u16 at header + 0x0C) points to two NUL-terminated strings (config file, change list) before the ROM header; the build number is the text after them, up to the ROM header, at most 32 bytes | omitted when absent |

amdgpu exposes the part number and the build as sysfs attributes and the name, part number, firmware revision, version and date
through the VBIOS info query (section 17).

## 8. Firmware: the ATOM image format and its interpreter

### 8.1 ROM header

The ATOM ROM header (legacy `ATOM_ROM_HEADER`, atomfirmware `atom_rom_header_v2_2`) starts at the offset stored at 0x48. Its first
four bytes are the common table header (section 8.3). Field offsets are the same in both formats up to 0x22:

| Offset | Size | Legacy name | atomfirmware name | Meaning |
|---|---|---|---|---|
| 0x00 | 4 | sHeader | table_header | size, format revision, content revision |
| 0x04 | 4 | uaFirmWareSignature | atom_bios_string | `ATOM` |
| 0x08 | 2 | usBiosRuntimeSegmentAddress | bios_segment_address | real-mode segment of the BIOS |
| 0x0A | 2 | usProtectedModeInfoOffset | protectedmodeoffset | |
| 0x0C | 2 | usConfigFilenameOffset | configfilenameoffset | -> config file name string (section 7.7) |
| 0x0E | 2 | usCRC_BlockOffset | crc_block_offset | |
| 0x10 | 2 | usBIOS_BootupMessageOffset | vbios_bootupmessageoffset | -> boot banner string |
| 0x12 | 2 | usInt10Offset | int10_offset | |
| 0x14 | 2 | usPciBusDevInitCode | pcibusdevinitcode | |
| 0x16 | 2 | usIoBaseAddress | iobaseaddress | |
| 0x18 | 2 | usSubsystemVendorID | subsystem_vendor_id | |
| 0x1A | 2 | usSubsystemID | subsystem_id | |
| 0x1C | 2 | usPCI_InfoOffset | pci_info_offset | |
| 0x1E | 2 | usMasterCommandTableOffset | masterhwfunction_offset | -> master command table |
| 0x20 | 2 | usMasterDataTableOffset | masterdatatable_offset | -> master data table |
| 0x22 | 1+1 / 2 | ucExtendedFunctionCode, ucReserved | reserved | |
| 0x24 | 4 | (V2_1/V2_2 only) ulPSPDirTableOffset | pspdirtableoffset | offset of the PSP directory in the flash (see [FirmwarePspSmu.md](FirmwarePspSmu.md)) |

The full layouts, including `ATOM_ROM_HEADER_V2_1` and `V2_2`, are in [AtomBios.CommandParams.md](AtomBios.CommandParams.md) and
[AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md).

### 8.2 Master tables

Each master table is a 4-byte common header followed by an array of u16 offsets. Entry i is at `master + 4 + 2 x i`. An offset of 0
means the table does not exist in this image; every user must check this before executing or reading a table. The legacy and
atomfirmware headers give the entries different names (atomfirmware renames unused slots `cmd_functionN` / `sw_datatableN`), but the
indices are the same.

#### 8.2.1 Master command table

Index, byte offset of the entry inside the master table, legacy name, other legacy names for the same slot, atomfirmware v2.1 name.
Generated from `ATOM_MASTER_LIST_OF_COMMAND_TABLES` and the alias `#define`s in `atombios.h`, and
`atom_master_list_of_command_functions_v2_1` in `atomfirmware.h`.

| Index | Byte offset in list | atombios name | other atombios names | atomfirmware v2.1 name |
|-------|---------------------|---------------|---------------------|------------------------|
| 0 (0x00) | 0x04 | ASIC_Init |  | asic_init |
| 1 (0x01) | 0x06 | GetDisplaySurfaceSize |  | cmd_function1 |
| 2 (0x02) | 0x08 | ASIC_RegistersInit |  | cmd_function2 |
| 3 (0x03) | 0x0A | VRAM_BlockVenderDetection |  | cmd_function3 |
| 4 (0x04) | 0x0C | DIGxEncoderControl |  | digxencodercontrol |
| 5 (0x05) | 0x0E | MemoryControllerInit |  | cmd_function5 |
| 6 (0x06) | 0x10 | EnableCRTCMemReq |  | cmd_function6 |
| 7 (0x07) | 0x12 | MemoryParamAdjust |  | cmd_function7 |
| 8 (0x08) | 0x14 | DVOEncoderControl |  | cmd_function8 |
| 9 (0x09) | 0x16 | GPIOPinControl |  | cmd_function9 |
| 10 (0x0A) | 0x18 | SetEngineClock |  | setengineclock |
| 11 (0x0B) | 0x1A | SetMemoryClock |  | setmemoryclock |
| 12 (0x0C) | 0x1C | SetPixelClock |  | setpixelclock |
| 13 (0x0D) | 0x1E | EnableDispPowerGating | DynamicClockGating | enabledisppowergating |
| 14 (0x0E) | 0x20 | ResetMemoryDLL |  | cmd_function14 |
| 15 (0x0F) | 0x22 | ResetMemoryDevice |  | cmd_function15 |
| 16 (0x10) | 0x24 | MemoryPLLInit |  | cmd_function16 |
| 17 (0x11) | 0x26 | AdjustDisplayPll |  | cmd_function17 |
| 18 (0x12) | 0x28 | AdjustMemoryController |  | cmd_function18 |
| 19 (0x13) | 0x2A | EnableASIC_StaticPwrMgt |  | cmd_function19 |
| 20 (0x14) | 0x2C | SetUniphyInstance | ASIC_StaticPwrMgtStatusChange | cmd_function20 |
| 21 (0x15) | 0x2E | DAC_LoadDetection |  | cmd_function21 |
| 22 (0x16) | 0x30 | LVTMAEncoderControl |  | cmd_function22 |
| 23 (0x17) | 0x32 | HW_Misc_Operation | LCD1OutputControl | cmd_function23 |
| 24 (0x18) | 0x34 | DAC1EncoderControl |  | cmd_function24 |
| 25 (0x19) | 0x36 | DAC2EncoderControl |  | cmd_function25 |
| 26 (0x1A) | 0x38 | DVOOutputControl |  | cmd_function26 |
| 27 (0x1B) | 0x3A | CV1OutputControl |  | cmd_function27 |
| 28 (0x1C) | 0x3C | GetConditionalGoldenSetting | SetCRTC_DPM_State | cmd_function28 |
| 29 (0x1D) | 0x3E | SMC_Init | TVEncoderControl | cmd_function29 |
| 30 (0x1E) | 0x40 | PatchMCSetting | TMDSAEncoderControl | cmd_function30 |
| 31 (0x1F) | 0x42 | MC_SEQ_Control | LVDSEncoderControl | cmd_function31 |
| 32 (0x20) | 0x44 | Gfx_Harvesting | TV1OutputControl | cmd_function32 |
| 33 (0x21) | 0x46 | EnableScaler |  | cmd_function33 |
| 34 (0x22) | 0x48 | BlankCRTC |  | blankcrtc |
| 35 (0x23) | 0x4A | EnableCRTC |  | enablecrtc |
| 36 (0x24) | 0x4C | GetPixelClock |  | cmd_function36 |
| 37 (0x25) | 0x4E | EnableVGA_Render |  | cmd_function37 |
| 38 (0x26) | 0x50 | GetSCLKOverMCLKRatio | EnableVGA_Access | cmd_function38 |
| 39 (0x27) | 0x52 | SetCRTC_Timing |  | cmd_function39 |
| 40 (0x28) | 0x54 | SetCRTC_OverScan |  | cmd_function40 |
| 41 (0x29) | 0x56 | GetSMUClockInfo | SetCRTC_Replication | getsmuclockinfo |
| 42 (0x2A) | 0x58 | SelectCRTC_Source |  | selectcrtc_source |
| 43 (0x2B) | 0x5A | EnableGraphSurfaces |  | cmd_function43 |
| 44 (0x2C) | 0x5C | UpdateCRTC_DoubleBufferRegisters |  | cmd_function44 |
| 45 (0x2D) | 0x5E | LUT_AutoFill |  | cmd_function45 |
| 46 (0x2E) | 0x60 | SetDCEClock | EnableHW_IconCursor | setdceclock |
| 47 (0x2F) | 0x62 | GetMemoryClock |  | getmemoryclock |
| 48 (0x30) | 0x64 | GetEngineClock |  | getengineclock |
| 49 (0x31) | 0x66 | SetCRTC_UsingDTDTiming |  | setcrtc_usingdtdtiming |
| 50 (0x32) | 0x68 | ExternalEncoderControl |  | externalencodercontrol |
| 51 (0x33) | 0x6A | LVTMAOutputControl |  | cmd_function51 |
| 52 (0x34) | 0x6C | VRAM_BlockDetectionByStrap |  | cmd_function52 |
| 53 (0x35) | 0x6E | MemoryCleanUp |  | cmd_function53 |
| 54 (0x36) | 0x70 | ProcessI2cChannelTransaction | ReadEDIDFromHWAssistedI2C | processi2cchanneltransaction |
| 55 (0x37) | 0x72 | WriteOneByteToHWAssistedI2C |  | cmd_function55 |
| 56 (0x38) | 0x74 | ReadHWAssistedI2CStatus | HPDInterruptService | cmd_function56 |
| 57 (0x39) | 0x76 | SpeedFanControl |  | cmd_function57 |
| 58 (0x3A) | 0x78 | PowerConnectorDetection |  | cmd_function58 |
| 59 (0x3B) | 0x7A | MC_Synchronization |  | cmd_function59 |
| 60 (0x3C) | 0x7C | ComputeMemoryEnginePLL |  | computegpuclockparam |
| 61 (0x3D) | 0x7E | Gfx_Init | MemoryRefreshConversion | cmd_function61 |
| 62 (0x3E) | 0x80 | VRAM_GetCurrentInfoBlock |  | cmd_function62 |
| 63 (0x3F) | 0x82 | DynamicMemorySettings |  | dynamicmemorysettings |
| 64 (0x40) | 0x84 | MemoryTraining |  | memorytraining |
| 65 (0x41) | 0x86 | EnableSpreadSpectrumOnPPLL |  | cmd_function65 |
| 66 (0x42) | 0x88 | TMDSAOutputControl |  | cmd_function66 |
| 67 (0x43) | 0x8A | SetVoltage |  | setvoltage |
| 68 (0x44) | 0x8C | DAC1OutputControl |  | cmd_function68 |
| 69 (0x45) | 0x8E | ReadEfuseValue | DAC2OutputControl | readefusevalue |
| 70 (0x46) | 0x90 | ComputeMemoryClockParam | SetupHWAssistedI2CStatus | cmd_function70 |
| 71 (0x47) | 0x92 | ClockSource |  | cmd_function71 |
| 72 (0x48) | 0x94 | MemoryDeviceInit |  | cmd_function72 |
| 73 (0x49) | 0x96 | GetDispObjectInfo | EnableYUV | cmd_function73 |
| 74 (0x4A) | 0x98 | DIG1EncoderControl |  | cmd_function74 |
| 75 (0x4B) | 0x9A | DIG2EncoderControl | DPTranslatorControl | cmd_function75 |
| 76 (0x4C) | 0x9C | DIG1TransmitterControl | UNIPHYTransmitterControl | dig1transmittercontrol |
| 77 (0x4D) | 0x9E | DIG2TransmitterControl | LVTMATransmitterControl | cmd_function77 |
| 78 (0x4E) | 0xA0 | ProcessAuxChannelTransaction |  | processauxchanneltransaction |
| 79 (0x4F) | 0xA2 | DPEncoderService |  | cmd_function79 |
| 80 (0x50) | 0xA4 | GetVoltageInfo |  | getvoltageinfo |

#### 8.2.2 Master data table

Generated from `ATOM_MASTER_LIST_OF_DATA_TABLES` in `atombios.h` and `atom_master_list_of_data_tables_v2_1` in `atomfirmware.h`.

| Index | Byte offset in list | atombios name | other atombios names | atomfirmware v2.1 name |
|-------|---------------------|---------------|---------------------|------------------------|
| 0 (0x00) | 0x04 | UtilityPipeLine |  | utilitypipeline |
| 1 (0x01) | 0x06 | MultimediaCapabilityInfo |  | multimedia_info |
| 2 (0x02) | 0x08 | MultimediaConfigInfo |  | smc_dpm_info |
| 3 (0x03) | 0x0A | StandardVESA_Timing |  | sw_datatable3 |
| 4 (0x04) | 0x0C | FirmwareInfo |  | firmwareinfo |
| 5 (0x05) | 0x0E | PaletteData | DAC_Info | sw_datatable5 |
| 6 (0x06) | 0x10 | LCD_Info | LVDS_Info | lcd_info |
| 7 (0x07) | 0x12 | DIGTransmitterInfo | TMDS_Info | sw_datatable7 |
| 8 (0x08) | 0x14 | SMU_Info | AnalogTV_Info | smu_info |
| 9 (0x09) | 0x16 | SupportedDevicesInfo |  | sw_datatable9 |
| 10 (0x0A) | 0x18 | GPIO_I2C_Info |  | sw_datatable10 |
| 11 (0x0B) | 0x1A | VRAM_UsageByFirmware |  | vram_usagebyfirmware |
| 12 (0x0C) | 0x1C | GPIO_Pin_LUT |  | gpio_pin_lut |
| 13 (0x0D) | 0x1E | VESA_ToInternalModeLUT |  | sw_datatable13 |
| 14 (0x0E) | 0x20 | GFX_Info | ComponentVideoInfo | gfx_info |
| 15 (0x0F) | 0x22 | PowerPlayInfo |  | powerplayinfo |
| 16 (0x10) | 0x24 | GPUVirtualizationInfo | CompassionateData | sw_datatable16 |
| 17 (0x11) | 0x26 | SaveRestoreInfo |  | sw_datatable17 |
| 18 (0x12) | 0x28 | PPLL_SS_Info |  | sw_datatable18 |
| 19 (0x13) | 0x2A | OemInfo |  | sw_datatable19 |
| 20 (0x14) | 0x2C | XTMDS_Info |  | sw_datatable20 |
| 21 (0x15) | 0x2E | MclkSS_Info |  | sw_datatable21 |
| 22 (0x16) | 0x30 | Object_Header |  | displayobjectinfo |
| 23 (0x17) | 0x32 | IndirectIOAccess |  | indirectioaccess |
| 24 (0x18) | 0x34 | MC_InitParameter |  | umc_info |
| 25 (0x19) | 0x36 | ASIC_VDDC_Info |  | sw_datatable25 |
| 26 (0x1A) | 0x38 | ASIC_InternalSS_Info |  | sw_datatable26 |
| 27 (0x1B) | 0x3A | TV_VideoMode |  | dce_info |
| 28 (0x1C) | 0x3C | VRAM_Info |  | vram_info |
| 29 (0x1D) | 0x3E | MemoryTrainingInfo |  | sw_datatable29 |
| 30 (0x1E) | 0x40 | IntegratedSystemInfo |  | integratedsysteminfo |
| 31 (0x1F) | 0x42 | ASIC_ProfilingInfo |  | asic_profiling_info |
| 32 (0x20) | 0x44 | VoltageObjectInfo |  | voltageobject_info |
| 33 (0x21) | 0x46 | PowerSourceInfo |  | sw_datatable33 |
| 34 (0x22) | 0x48 | ServiceInfo |  | sw_datatable34 |

Entries read by the Linux drivers on legacy images: amdgpu uses FirmwareInfo (4), LVDS_Info (6), GPIO_I2C_Info (10),
VRAM_UsageByFirmware (11), GPIO_Pin_LUT (12), GFX_Info (14), GPUVirtualizationInfo (16), Object_Header (22), IndirectIOAccess (23),
ASIC_InternalSS_Info (26), VRAM_Info (28), IntegratedSystemInfo (30), VoltageObjectInfo (32) and, in its power-management code,
PowerPlayInfo (15). radeon additionally reads TMDS_Info (7), AnalogTV_Info (8), SupportedDevicesInfo (9), CompassionateData (16),
PPLL_SS_Info (18), XTMDS_Info (20) and ASIC_ProfilingInfo (31). On atomfirmware images amdgpu reads firmwareinfo, smu_info,
smc_dpm_info, vram_usagebyfirmware, gfx_info, powerplayinfo, umc_info, vram_info and integratedsysteminfo (plus what DC reads:
displayobjectinfo, dce_info, lcd_info and others, see [DisplayCore.md](DisplayCore.md)).

### 8.3 Table headers

Every command and data table starts with the 4-byte common header:

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 2 | usStructureSize / structuresize | total size of the table in bytes, header included |
| 2 | 1 | ucTableFormatRevision / format_revision (frev) | major layout revision |
| 3 | 1 | ucTableContentRevision / content_revision (crev) | minor revision; selects the parameter or data layout |

Drivers dispatch on (frev, crev) for every table they use: the same index carries different parameter layouts on different chips
(for example SetPixelClock 1.1 to 1.7, DIGxEncoderControl 1.1 to 1.5, UNIPHYTransmitterControl 1.1 to 1.6). The parameter structure
for each revision is named in [AtomBios.CommandParams.md](AtomBios.CommandParams.md) (`*_PARAMETERS_Vn`, `*_PS_ALLOCATION`) and, for
atomfirmware, in [AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md) (`*_parameters_vX_Y`).

### 8.4 Command table layout

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0x00 | 4 | common header | usStructureSize = length of the whole table including bytecode |
| 0x04 | 1 | WS size | number of workspace dwords the table needs |
| 0x05 | 1 (of a u16 attribute word) | PS size | bits 6:0 = parameter-space size in bytes (used to compute the PS window passed to called tables); bit 15 of the u16 at 0x04 = "updated by utility" |
| 0x06 | n | bytecode | first instruction |

The u16 at 0x04 is `ATOM_TABLE_ATTRIBUTE` (legacy: WS_SizeInBytes bits 7:0, PS_SizeInBytes bits 14:8, UpdatedByUtility bit 15;
atomfirmware `atom_function_attribute` with the same layout). The Linux interpreters read the WS count as the byte at 0x04 and
allocate that many **dwords**, and mask the byte at 0x05 with 0x7F as the PS size in bytes. (The header field name says "bytes"
for the workspace while the interpreter allocates dwords; a native interpreter should allocate dwords to stay compatible with what
the images were tested against.)

### 8.5 The bytecode interpreter

#### 8.5.1 State

| State | Width | Scope | Reset |
|---|---|---|---|
| data_block | 16 | context (shared with called tables) | 0 at each top-level execution |
| reg_block | 16 | context | 0 at each top-level execution |
| fb_base | 32 | context | 0 at each top-level execution |
| io_mode | int | context | MM (0) at each top-level execution |
| divmul[2] (quotient/low, remainder/high) | 2 x 32 | context | 0, 0 at each top-level execution |
| shift | 8 | context | not reset |
| io_attr | 16 | context | not reset |
| cs_equal, cs_above (condition flags) | bool | context | not reset |
| WS | WS-size dwords | per table invocation | zeroed on entry |
| PS | caller's array | per table invocation | supplied by caller |
| last jump target and its time | | per table invocation | none |

Execution of command table i:

1. Look up the offset in the master command table; if 0, fail.
2. (amdgpu) If the nesting depth is already 32, fail; otherwise increment it.
3. Read WS size (byte at +4) and PS size (byte at +5 & 0x7F). ps_shift = PS size / 4.
4. Allocate and zero WS. Instruction pointer = table + 6.
5. Loop: fetch the opcode byte. If the abort flag is set, fail. If the opcode is 0 or not below the opcode count (127 in amdgpu, 123
   in radeon), stop. Otherwise execute it; stop after EOT (91).
6. Free WS, decrement the depth.

All jump and switch targets are relative to the start of the table (the offset from step 1), not to the code start.

#### 8.5.2 Instruction encoding

Most instructions are: opcode byte, attribute byte, destination operand, source operand.

The **attribute byte**:

| Bits | Field | Values |
|---|---|---|
| 2:0 | source operand type | 0 REG, 1 PS, 2 WS, 3 FB, 4 ID, 5 IMM, 6 PLL, 7 MC |
| 5:3 | source alignment | 0 [31:0], 1 [15:0], 2 [23:8], 3 [31:16], 4 [7:0], 5 [15:8], 6 [23:16], 7 [31:24] |
| 7:6 | destination alignment selector | combined with the source alignment through the table below |

The **destination type** is not in the attribute byte: it is part of the opcode (each arithmetic/logic group has six opcodes, one per
destination type REG, PS, WS, FB, PLL, MC).

The **destination alignment** is `dst_align = table[source_alignment][selector]`:

| Source alignment | sel 0 | sel 1 | sel 2 | sel 3 |
|---|---|---|---|---|
| 0 [31:0] | [31:0] | [31:0] | [31:0] | [31:0] |
| 1 [15:0] | [15:0] | [23:8] | [31:16] | [31:0] |
| 2 [23:8] | [15:0] | [23:8] | [31:16] | [31:0] |
| 3 [31:16] | [15:0] | [23:8] | [31:16] | [31:0] |
| 4 [7:0] | [7:0] | [15:8] | [23:16] | [31:24] |
| 5 [15:8] | [7:0] | [15:8] | [23:16] | [31:24] |
| 6 [23:16] | [7:0] | [15:8] | [23:16] | [31:24] |
| 7 [31:24] | [7:0] | [15:8] | [23:16] | [31:24] |

So a word source can be written to any word slot or widened into the whole dword, and a byte source to any byte slot.

Alignment masks and shifts (alignment index 0 to 7): masks 0xFFFFFFFF, 0x0000FFFF, 0x00FFFF00, 0xFFFF0000, 0x000000FF, 0x0000FF00,
0x00FF0000, 0xFF000000; shifts 0, 0, 8, 16, 0, 8, 16, 24.

#### 8.5.3 Operands

Operand bytes follow the attribute byte in the order destination, then source (then any extra immediate, see each opcode).

| Type | Encoding in the stream | Read | Write |
|---|---|---|---|
| REG (0) | u16 index | `index + reg_block` is a dword register index. io_mode MM: MMIO read. io_mode IIO\|n: run IIO program n with index = that value, data = 0, return its result. PCI/SYSIO: not implemented (returns 0, no access) | MM: MMIO write (value x 4 if the index is 0). IIO\|n: run IIO program n with index and data = the merged value. PCI/SYSIO: skipped |
| PS (1) | u8 index | dword PS[index] (little-endian, may be unaligned in memory) | PS[index] = value |
| WS (2) | u8 index | Special indices: 0x40 quotient (divmul[0]), 0x41 remainder (divmul[1]), 0x42 data_block, 0x43 shift, 0x44 1 << shift, 0x45 ~(1 << shift), 0x46 fb_base, 0x47 io_attr, 0x48 reg_block. Any other index: WS[index] | same; 0x44 and 0x45 are read-only (writes ignored) |
| FB (3) | u8 index | FB scratch dword at `fb_base / 4 + index` (fb_base is in bytes) | same |
| ID (4) | u16 index | u32 read from the image at `index + data_block` | not a valid destination |
| IMM (5) | 4, 2 or 1 bytes, sized by the source alignment (dword: 4; any word alignment: 2; any byte alignment: 1) | the immediate value itself, **not** masked or shifted | not a valid destination |
| PLL (6) | u8 index | PLL callback | PLL callback |
| MC (7) | u8 index | MC callback | MC callback |

Reading a source: fetch the full 32-bit value (except IMM), keep it as the "saved" value, then mask and shift it down by the source
alignment. Reading a destination uses the same rule with the destination alignment.

Writing a destination with value v: `merged = ((v << shift[dst_align]) & mask[dst_align]) | (saved & ~mask[dst_align])`, where saved
is the destination's full value read at the start of the instruction. The destination operand bytes are decoded twice: once to read
it and once to write it (the interpreter remembers the operand position).

Bounds: amdgpu and radeon both ignore PS and WS accesses beyond the declared sizes and FB accesses beyond the scratch size (reads
give 0 or 0xCDCDCDCD, writes are dropped) and log them. Two flaws are shared by both drivers and must not be copied: the PS size passed
in is a byte count while the index is a dword index (section 16), and the FB test rejects only `fb_base + idx*4 > scratch_size`, so
an access whose dword starts exactly at the end of the scratch area passes and touches the dword after it. A native interpreter should
require `fb_base + idx*4 + 4 <= scratch_size` (with overflow-safe arithmetic, since fb_base is set by the image through SET_FB_BASE),
and compare PS indices against the PS size in dwords.

#### 8.5.4 Opcode table

"6 dst" means six consecutive opcodes for destinations REG, PS, WS, FB, PLL, MC, in that order.

| Opcodes | Mnemonic | Operands after the opcode | Effect |
|---|---|---|---|
| 0 | (none) | | ends execution (treated as an invalid opcode) |
| 1-6 | MOVE | attr, dst, src | dst = src. If the source alignment is [31:0] the destination is not read first (its operand is skipped and the unchanged-bits value is irrelevant) |
| 7-12 | AND | attr, dst, src | dst = dst & src |
| 13-18 | OR | attr, dst, src | dst = dst \| src |
| 19-24 | SHIFT_LEFT | attr, dst, u8 count | dst = dst << count. Only bits 5:3 of attr are used; the destination alignment is forced to the default for that alignment (see below) |
| 25-30 | SHIFT_RIGHT | attr, dst, u8 count | dst = dst >> count, same attribute rule |
| 31-36 | MUL | attr, dst, src | divmul[0] = (dst x src) mod 2^32; dst unchanged |
| 37-42 | DIV | attr, dst, src | divmul[0] = dst / src, divmul[1] = dst mod src; both 0 when src = 0; dst unchanged |
| 43-48 | ADD | attr, dst, src | dst = dst + src (mod 2^32 before the alignment merge) |
| 49-54 | SUB | attr, dst, src | dst = dst - src |
| 55 | SET_ATI_PORT | u16 port | port 0: io_mode = MM; otherwise io_mode = IIO \| port (0x80 \| port) |
| 56 | SET_PCI_PORT | Linux: u8 (skipped); AMD parser: none | io_mode = PCI. Linux then skips REG accesses; the AMD parser reaches PCI configuration space (section 6.1) |
| 57 | SET_SYSIO_PORT | Linux: u8 (skipped); AMD parser: none | io_mode = SYSIO; REG accesses skipped (Linux) or sent to the AMD parser's system-I/O service routines, which are stubs in every public build (section 6.1) |
| 58 | SET_REG_BLOCK | u16 | reg_block = value |
| 59 | SET_FB_BASE | attr, src | fb_base = src (bytes) |
| 60-65 | COMPARE | attr, dst, src | cs_equal = (dst == src); cs_above = (dst > src), unsigned |
| 66 | SWITCH | attr, src, case list | see below |
| 67 | JUMP | u16 target | always |
| 68 | JUMP_EQUAL | u16 target | if cs_equal |
| 69 | JUMP_BELOW | u16 target | if not (cs_above or cs_equal) |
| 70 | JUMP_ABOVE | u16 target | if cs_above |
| 71 | JUMP_BELOW_OR_EQUAL | u16 target | if not cs_above |
| 72 | JUMP_ABOVE_OR_EQUAL | u16 target | if cs_above or cs_equal |
| 73 | JUMP_NOT_EQUAL | u16 target | if not cs_equal |
| 74-79 | TEST | attr, dst, src | cs_equal = ((dst & src) == 0); cs_above unchanged |
| 80 | DELAY_MILLISEC | u8 count | wait count ms |
| 81 | DELAY_MICROSEC | u8 count | wait count us |
| 82 | CALL_TABLE | u8 index | if command table `index` exists, execute it with PS = caller's PS starting at dword ps_shift (the caller's PS size / 4) and size reduced accordingly; if it fails, the caller aborts too |
| 83 | REPEAT | (none defined) | Linux logs it and continues with no operand consumed. The AMD parser stops the table with status "not implemented" (an error) |
| 84-89 | CLEAR | attr, dst | dst = 0 in the destination alignment; same attribute rule as SHIFT_LEFT |
| 90 | NOP | | |
| 91 | EOT | | end of table |
| 92-97 | MASK | attr, dst, mask immediate, src | dst = (dst & mask) \| src. The mask is an immediate sized by the source alignment (4, 2 or 1 bytes), not masked or shifted |
| 98 | POST_CARD | u8 | POST code output; no effect |
| 99 | BEEP | | Linux logs it and continues. The AMD parser stops the table with "not implemented" |
| 100 | SAVE_REG | (none defined) | as REPEAT: Linux continues, the AMD parser fails the table |
| 101 | RESTORE_REG | (none defined) | as REPEAT |
| 102 | SET_DATA_BLOCK | u8 index | 0: data_block = 0; 255: data_block = start of the current command table; otherwise data_block = master data table entry `index` |
| 103-108 | XOR | attr, dst, src | dst = dst ^ src |
| 109-114 | SHL | attr, dst, src | full saved destination value << src, then reduced to the destination alignment and merged |
| 115-120 | SHR | attr, dst, src | full saved destination value >> src, then reduced and merged |
| 121 | DEBUG | u8 | no effect (amdgpu consumes the byte; radeon logs "unimplemented" and does not consume it) |
| 122 | CTB_DS (process data segment) | u16 length, then `length` bytes | skip the embedded data (amdgpu only) |
| 123 | MUL32 (dst PS) | attr, dst, src | 64-bit product: divmul[0] = low 32 bits, divmul[1] = high 32 bits (amdgpu only) |
| 124 | MUL32 (dst WS) | attr, dst, src | same, WS destination operand (amdgpu only) |
| 125 | DIV32 (dst PS) | attr, dst, src | dividend = divmul[1] << 32 \| dst; divmul[0] = low 32 bits of the quotient, divmul[1] = high 32 bits; both 0 when src = 0 (amdgpu only) |
| 126 | DIV32 (dst WS) | attr, dst, src | same, WS destination operand (amdgpu only) |
| 127-255 | | | end execution. 0x80 (128) is reserved in the AMD parser's opcode list as an "extension" prefix (the next byte would be a second opcode byte), but its parser accepts only 1-122 and fails the table on anything else |

Default destination alignment for SHIFT_LEFT, SHIFT_RIGHT and CLEAR: the attribute byte is rewritten to `(attr & 0x38) |
def[(attr >> 3) & 7] << 6` with `def = {0, 0, 1, 2, 0, 1, 2, 3}`, so the destination slot equals the source-alignment slot (a word
alignment selects the same word, a byte alignment the same byte). These instructions have no real source operand: the alignment bits
describe the destination.

COMPARE, TEST, MUL, DIV and their 32-bit forms read the destination operand but never write it.

**SWITCH**: after the attribute byte and the source operand, a list of cases follows. Each case is the byte 0x63, an immediate of the
size given by the attribute's source alignment, and a u16 target. The list ends with the u16 0x5A5A. The first case whose immediate
equals the (aligned) source value transfers control to `table start + target`. If none matches, execution continues after the 0x5A5A
terminator. A byte that is neither 0x63 nor the start of 0x5A5A ends the instruction ("bad case") with the instruction pointer left on
that byte (Linux behaviour; such images are malformed).

**Loop watchdog**: for every taken jump, if the target equals the previous taken target, measure the time since that target was first
reached; when it exceeds the timeout (amdgpu 20 s, radeon 5 s), set the abort flag; the table fails before the next instruction. A
taken jump to a different target restarts the measurement.

#### 8.5.5 Results

A table "succeeds" when it reaches EOT or an end opcode without aborting. There is no status register: tables report results in the
PS (overwriting the input structure, for example SetPixelClock returning nothing, AdjustDisplayPll returning the adjusted clock,
ComputeMemoryEnginePLL returning dividers, ProcessAuxChannelTransaction returning a reply status), in the BIOS scratch registers (DAC
load detection, init complete) or in the FB scratch (AUX and I2C read data).

#### 8.5.6 The AMD reference parser compared with Linux

AMD's own driver-side parser (revision 5.0, xf86-video-ati 6.14.6 `src/AtomBios`) is the vendor's reference for the bytecode. It
agrees with section 8.5 on operand encoding, the alignment tables, the WS special indices (0x40-0x48), the FB window, the data-block
rule of SET_DATA_BLOCK, CALL_TABLE's PS window, CTB_DS and the IIO walk. It differs in these points; where they differ, follow the
"native driver" column:

| Point | AMD parser | Linux (amdgpu and radeon) | Native driver |
|---|---|---|---|
| Valid opcodes | 1-122 (MUL32/DIV32, 123-126, do not exist in it). 0 and 123-255 stop the table with "invalid opcode", an error | 0 and anything at or above the opcode count end the table successfully | treat 0 and unknown opcodes as an error. Implement 123-126 for all chips |
| REPEAT, BEEP, SAVE_REG, RESTORE_REG | stop the table with "not implemented", an error | logged; execution continues, no operand consumed | fail the table. No source defines what these opcodes should do, and the vendor's own host parser rejects them, so a table that needs them cannot be run correctly by any host driver |
| SET_PCI_PORT, SET_SYSIO_PORT length | 1 byte (opcode only) | 2 bytes (Linux skips a byte after the opcode) | follow the AMD parser; log the opcode, because the two disagree on where the next instruction starts |
| PCI/system-I/O REG access | performed (section 6.1) | skipped | section 6.1 |
| TEST | sets the single comparison state to "equal" or "not equal", so a JUMP_ABOVE or JUMP_BELOW after TEST is never taken | changes only cs_equal; cs_above keeps the value from the last COMPARE | keep one comparison state with four values, as the AMD parser does: Below, Equal, Above (from COMPARE) and NotEqual (from TEST). JUMP takes its branch when the state equals the condition; JUMP_BELOW_OR_EQUAL when the state is Equal or Below; JUMP_ABOVE_OR_EQUAL when it is Equal or Above; JUMP_NOT_EQUAL when it is not Equal. After TEST this differs from Linux only for the ordered jumps, which well-formed tables do not use after TEST |
| DIV by 0 | divides by zero on the host (undefined) | quotient and remainder 0 | 0, 0 |
| SWITCH with a byte that is neither 0x63 nor the start of 0x5A5A | loops for ever on that byte | ends the instruction | fail the table |
| Workspace allocation | WS size byte = bytes, allocated as bytes; WS[i] is the dword at byte i x 4; no bound check | allocates WS size **dwords** (4x too much) and bound-checks against that | allocate the declared size in bytes (rounded up to a dword) and fail on `i x 4 + 4 > size` |
| PS window | PS pointer moves by caller PS size / 4 dwords on CALL_TABLE and back on return; no bound check | same move; byte-count bound (section 16) | same move; bound-check in dwords |
| FB access | callback reads/writes `fb_window + index x 4` in the scratch, or in real VRAM when the driver has mapped one; no bound check | scratch only; loose bound | scratch only; strict bound (section 8.5.3) |
| Nesting / watchdog | neither | amdgpu: depth 32; both: loop timeout | both |
| Table not present (CALL_TABLE of a zero master entry) | instruction skipped, execution continues | same | same |

AMD's parser also contains an "EASF" table format (a different command master table found through `usAsicSetupTable_Offset`, with
the table index taken from bits 7:2 and two attribute bits). It is compiled in only when the build enables it. No ATOM image read by
Linux uses it, and it is not described further here.

### 8.6 Indirect I/O (IIO) programs

The IndirectIOAccess data table (master data entry 23) holds small programs, one per indexed register space, that the REG operand
runs when io_mode is IIO. They are indexed once at parse time:

1. p = IndirectIOAccess table offset + 4.
2. While the byte at p is START (1) and p + 1 is inside the image: n = byte at p + 1; the program body starts at p + 2.
3. Walk the body adding each op's length until the END op (9): lengths by opcode are NOP 1, START 2, READ 3, WRITE 3, CLEAR 3, SET 3,
   MOVE_INDEX 4, MOVE_ATTR 4, MOVE_DATA 4, END 3. An opcode above 9 stops indexing (the stream cannot be resynchronised).
4. Record program n = body start, then p = END position + 3 and continue.

A program has a 32-bit accumulator `temp` (initial value 0xCDCDCDCD) and the inputs `index` (the REG operand plus reg_block) and
`data` (the value to write; 0 for reads), and the context's io_attr.

| Op | Code | Operand bytes | Effect |
|---|---|---|---|
| NOP | 0 | | |
| READ | 2 | u16 reg | temp = MMIO read of dword register reg |
| WRITE | 3 | u16 reg | MMIO write of temp to dword register reg |
| CLEAR | 4 | u8 width, u8 shift | clear `width` bits of temp starting at `shift` |
| SET | 5 | u8 width, u8 shift | set `width` bits of temp starting at `shift` |
| MOVE_INDEX | 6 | u8 width, u8 src_shift, u8 dst_shift | temp bits [dst_shift + width - 1 : dst_shift] = (index >> src_shift) bits [width - 1 : 0] |
| MOVE_ATTR | 7 | u8 width, u8 src_shift, u8 dst_shift | same with io_attr as the source |
| MOVE_DATA | 8 | u8 width, u8 src_shift, u8 dst_shift | same with data as the source |
| END | 9 | (2 bytes, skipped by the indexer) | return temp |

The width mask is `0xFFFFFFFF >> (32 - width)` (width 1 to 32; width 0 is undefined). A typical program writes the index into an
INDEX register with MOVE_INDEX + WRITE, then READs the DATA register (for a read) or MOVE_DATA + WRITE (for a write). Execution stops
with result 0 if an unknown op is met or the program runs off the image.

**Read and write programs are separate entries.** The IIO table holds one program per (port, direction). The START byte's id is
`port` (`INDIRECT_READ` = 0x00) for the read program and `0x80 | port` (`INDIRECT_WRITE` = 0x80) for the write program. For example,
`INDIRECT_IO_PLL_READ` = 0x01 and `INDIRECT_IO_PLL_WRITE` = 0x81; ports 0 MM, 1 PLL, 2 MC, 3 PCIE, 4 PCIEP, 5 NBMISC.

- The AMD parser walks the table for a START whose id equals `CurrentPortID + 0x00` on a read and `CurrentPortID + 0x80` on a write
  (`IndirectInputOutput`, `GetParametersRegister`, `PutDataRegister` in `CD_Operations.c`).
- Both Linux copies keep `io_mode = 0x80 | port` and select `iio[io_mode & 0x7F]` (= port) for reads and `iio[io_mode & 0xFF]`
  (= 0x80 | port) for writes. That is exactly the vendor behaviour, not a defect.
- A native interpreter must do the same: read program at id `port`, write program at id `0x80 | port`, and a 256-entry index.
- If an image has no write program for a port, a write in that mode is dropped and logged. Linux does that, and the AMD parser's walk
  finds no match and returns 0 without any access.

### 8.7 Calling convention summary

To execute a table from a driver:

1. Find its index in the master command table (section 8.2.1) and check the entry is non-zero.
2. Read (frev, crev) from its header and pick the matching parameter structure.
3. Zero a buffer at least as large as the structure's `_PS_ALLOCATION` (the allocation types include room for the table's own outputs
   and for sub-tables' parameters), fill the inputs (little-endian), and execute.
4. Read the outputs from the same buffer.

The Linux drivers pass the parameter buffer size in bytes; the interpreter compares dword PS indices against that byte count, so the
PS bound check is loose by a factor of 4 (section 16). Units used throughout the parameter structures: clocks in 10 kHz units
(SetPixelClock 1.7 uses 100 Hz units, PowerPlay clock entries use 10 kHz with a separate high byte), voltages in mV or as voltage
IDs, sizes in KB.

### 8.8 FB scratch use for payloads

Two command tables exchange byte payloads through the FB scratch rather than the PS:

- ProcessAuxChannelTransaction (command 78): request at scratch byte offset 4 (`lpAuxRequest` = 4), reply data at byte offset 20
  (`lpDataOut` = 20). See section 12.6.
- ProcessI2cChannelTransaction (command 54): read data returned at scratch byte offset 0. See section 12.7.

### 8.9 atomfirmware differences

On Vega10 and later (`atom_rom_header_v2_2`, master tables 2.1):

- Most data tables have new revisions in the 3.x/4.x range (firmware_info 3.1-3.5, smu_info 3.x/4.0, umc_info 3.x/4.0, vram_info
  2.3-2.6/3.0, gfx_info 2.2-3.0, integrated system info 1.11/1.12/2.1-2.3, voltage objects 4.1, display object info 1.4/1.5).
- Many legacy command tables are gone (their master slots are 0 or reused); the remaining ones use new parameter layouts
  (`asic_init_parameters_v2_1`, `set_pixel_clock_parameter_v1_7`, `dig_encoder_control_parameters_v1_5`,
  `dig_transmitter_control_parameters_v1_6`, `select_crtc_source_parameters_v2_3`, `set_dce_clock_parameters_v2_1`,
  `compute_gpu_clock_input_parameter_v1_8`, `set_voltage_parameters_v1_4`, `read_efuse_value_parameters_v3_1`,
  `atom_get_smu_clock_info_parameters_v3_1`, `dynamic_*_settings_parameters_v2_1`, `memory_training_parameters_v2_1`).
- The BIOS scratch base moves to the address given in firmware_info.
- Power management no longer uses the ATOM PowerPlay table: the powerplayinfo entry holds an SMU-specific PPTable described in
  [FirmwarePspSmu.md](FirmwarePspSmu.md), and smc_dpm_info holds board parameters for the SMU.
- The ROM header (2.1/2.2) carries the PSP directory offset used by the PSP bootloader.

The bytecode and the interpreter are unchanged.

## 9. Memory management

The ATOM BIOS describes the memory the GPU has and the part of it the firmware keeps; it does not manage page tables.

### 9.1 VRAM reserved by firmware

- Legacy: VRAM_UsageByFirmware (section 7.5). The start address it reports (in KB, low 30 bits) is where the x86 VBIOS keeps its
  data; the driver must not place buffers there while the VBIOS may still use them (before the driver takes over the display).
- atomfirmware: vram_usagebyfirmware 2.1/2.2 (section 7.5), plus `firmware_info` 3.4/3.5 `fw_reserved_size_in_kb`: the amount of VRAM
  at the top that firmware reserves (bytes = value << 10; 0 for other revisions).

### 9.2 Memory type and width

Legacy images: the memory configuration is in VRAM_Info (`ATOM_VRAM_INFO_V3`, `V4`, `ATOM_VRAM_INFO_HEADER_V2_1/V2_2`, see
[AtomBios.DataTables.md](AtomBios.DataTables.md)); amdgpu on SI to Polaris takes the width and type from the memory controller
registers rather than from the BIOS, except on APUs, where IntegratedSystemInfo crev 8 and 9 give the UMA channel count and the width
is `ucUMAChannelNumber x 64` bits (whether amdgpu uses VRAM_Info for discrete SI-Polaris boards beyond the MC register table of
section 15.6 was not checked).

atomfirmware images:

| Source | Rule |
|---|---|
| integratedsysteminfo 1.11, 1.12, 2.1, 2.2, 2.3 (APUs) | channels = `umachannelnumber` (0 means 1); channel width 32 bits if `memorytype` is LPDDR5 (35), else 64; width = channels x channel width |
| umc_info 4.0 | width = `channel_num` x (1 << `channel_width`); type = `vram_type`; vendor = BIOS_SCRATCH_4 bits 3:0 |
| vram_info 2.3, 2.4, 2.5, 2.6 | module id = BIOS_SCRATCH_4 bits 23:16 (reset to 0 when greater than `vram_module_num`); walk the module array from `vram_module[0]` adding each module's `vram_module_size` (v9 layout for 2.3 and 2.6, v10 for 2.4, v11 for 2.5); width = `channel_num` x (1 << `channel_width`); type = `memory_type`; vendor = `vender_rev_id` bits 3:0 |
| vram_info 3.0 | first module (`atom_vram_module_v3_0`); width = header `channel_num` x 16; type = header `memory_type`; vendor = `dram_vendor_id` bits 3:0 |

Memory type codes: APU (DMI type 17 style, enum `atom_dmi_t17_mem_type_def`): DDR2 19, LPDDR2 28, DDR3 24, LPDDR3 29, DDR4 26, LPDDR4
30, DDR5 34, LPDDR5 35, LPDDR5x 36 (amdgpu maps DDR2/LPDDR2 to DDR2, DDR3/LPDDR3 to DDR3, and has no mapping for LPDDR5x). Discrete
(enum `atom_dgpu_vram_type`): GDDR5 0x50, HBM2 0x60, HBM2E 0x61, GDDR6 0x70, HBM3 0x80, HBM3E 0x81.

### 9.3 ECC and RAS

- umc_info 3.1/3.2: ECC is on by default when `umc_config` has `UMC_CONFIG__DEFAULT_MEM_ECC_ENABLE`.
- umc_info 3.3: ECC capable when that bit is set in `umc_config` or `UMC_CONFIG1__ENABLE_ECC_CAPABLE` in `umc_config1`; default-on
  when the `umc_config` bit is set.
- umc_info 4.0: capable when `umc_config1` has ENABLE_ECC_CAPABLE; default-on per `umc_config`.
- SRAM ECC: firmware capability bit 9.
- RAS EEPROM: firmware_info 3.4 or later, `ras_rom_i2c_slave_addr` non-zero gives the EEPROM I2C address (it carries the 1010b
  device-type qualifier in its top bits).

The umc_config bit names and values are in [AtomBios.Constants.md](AtomBios.Constants.md) (`atom_umc_config_def`,
`atom_umc_config1_def`).

### 9.4 APU UMA carve-out options

integratedsysteminfo 2.3 lists the frame-buffer carve-out sizes the platform offers: `UMACarveoutIndexMax` options (an error if larger
than the table holds), the current index `UMACarveoutIndex`, and per option a size `memoryCarvedGb` (0 means 512 MB, otherwise GB),
a flags byte and a name string. These are read for reporting and for the user-selectable carve-out on newer APUs.

## 11. Rendering and compute state

The BIOS reports the shader-array configuration, which the driver uses before the GC registers are readable or to cross-check them:

| Table | Fields used |
|---|---|
| GFX_Info 2.1 (legacy, master data 14) | max shader engines, tile pipes, CUs per SH, SHs per SE, backends per SE, texture channel caches |
| gfx_info 2.4 and 2.7 | the same plus GPR count, max GS threads, GS table depth, GS primitive buffer depth, double off-chip LDS buffer, wave size, max waves per SIMD, max scratch slots per CU, LDS size |
| gfx_info 3.0 | shader engines, CUs per SH, SHs per SE, backends per SE, texture channel caches |
| gfx_info 2.2-2.7 / 3.0 (Navi and later) | reference clock for the RLC GPU timer (section 15.1) |

Field layouts: [AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md) (`atom_gfx_info_v2_2` ... `v3_0`) and
[AtomBios.DataTables.md](AtomBios.DataTables.md) (`ATOM_GFX_INFO_V2_1`).

## 12. Display

The legacy display path (radeon on all ATOM chips; amdgpu's DCE6-DCE11 drivers) programs the display hardware almost entirely through
command tables. DC on Vega and later reads the atomfirmware display tables and calls a reduced set of command tables; see
[DisplayCore.md](DisplayCore.md) for that stack. This section gives the table contents and the call protocols.

### 12.1 Object IDs

Display objects (GPU, encoders, connectors, routers, generic objects) are identified by a u16:

| Bits | Field | Notes |
|---|---|---|
| 7:0 | object id | connector, encoder or router type (lists in [AtomBios.Constants.md](AtomBios.Constants.md), `ObjectID.h` section) |
| 10:8 | enum id | instance number, 1-based (`GRAPH_OBJECT_ENUM_ID1` = 1); the atomfirmware-era `displayobject.h` defines the field as bits 11:8 |
| 11 | reserved | |
| 14:12 | object type | 0 none, 1 GPU, 2 encoder, 3 connector, 4 router, 6 display path, 7 generic; `displayobject.h` defines the field as bits 15:12 |
| 15 | reserved | |

The legacy `ObjectID.h` masks are 0x00FF / 0x0700 / 0x7000 (with 0x0800 and 0x8000 named as reserved bits); the SoC15
`displayobject.h` uses 0x00FF / 0x0F00 / 0xF000. They agree for every value in use; decode with the narrower masks and treat a set
reserved bit as an invalid id.

### 12.2 Display paths (legacy Object_Header, crev 2 or later)

`ATOM_OBJECT_HEADER` (master data 22) gives, relative to the table start: the connector object table, the router object table, the
encoder object table, the protection object table and the display path table, plus `usDeviceSupport` (a mask of `ATOM_DEVICE_*_SUPPORT`
bits).

Walk:

1. Display path table: `ucNumOfDispPath`, then variable-size `ATOM_DISPLAY_OBJECT_PATH` entries: device tag (u16, one
   `ATOM_DEVICE_*_SUPPORT` bit), size (u16, bytes, header included), connector object id, GPU object id, then `(size - 8) / 2` graphic
   object ids (encoders and routers along the path, in order). Advance by `size`.
2. Skip paths whose device tag is not in `usDeviceSupport`, and the TV1/CV device tags (TV support is obsolete).
3. Connector type: object id (bits 7:0) of the connector, through this table: 0 unknown, 1 DVI-I, 2 DVI-I, 3 DVI-D, 4 DVI-D, 5 VGA,
   6 composite, 7 S-video, 8 unknown, 9 unknown, 10 9-pin DIN, 11 unknown, 12 HDMI-A, 13 HDMI-B, 14 LVDS, 15 9-pin DIN, 16-18 unknown,
   19 DisplayPort, 20 eDP, 21 unknown. Ids outside the table are invalid; "unknown" paths are skipped.
4. For each graphic object of type encoder: find it in the encoder object table (`ATOM_OBJECT`: id, src/dst table offset, record
   offset), walk its records for an encoder-capability record (type 20; `usEncoderCap` bit 0 HBR2 capable, bit 1 HBR2 enabled).
5. For each graphic object of type router: find it in the router table. Its src/dst table (`ucNumberOfSrc`, that many u16 sources,
   `ucNumberOfDst`, that many u16 destinations) gives the position of this path's connector among the destinations; that position
   indexes the mux-state arrays of the router's DDC-path-select (type 14) and data/clock-path-select (type 15) records. An I2C record
   (type 1) gives the router's I2C line and its address (`ucI2CAddr >> 1` as a 7-bit address).
6. For the connector object: walk its records: I2C record (type 1) -> the DDC line (section 12.3); HPD record (type 2) -> the HPD pin
   (section 12.4) and `ucPlugged_PinState`.

Records: each starts with `ucRecordType`, `ucRecordSize` (bytes); the list ends at a record whose type is 0 or above
`ATOM_MAX_OBJECT_RECORD_NUMBER` (0x16) or whose size is 0 (type 0xFF is the formal terminator, `ATOM_RECORD_END_TYPE`). Record types
and layouts: [AtomBios.Constants.md](AtomBios.Constants.md) and [AtomBios.DataTables.md](AtomBios.DataTables.md) (`ATOM_*_RECORD`).

Encoders whose objects have enum id 2 drive link B of their PHY (`linkb`).

**Which table the drivers use first.**

- amdgpu reads only the Object_Header.
- radeon (Linux 7.4, `radeon_setup_enc_conn`) tries **SupportedDevicesInfo first** and uses the object table only when the
  SupportedDevicesInfo master entry is 0. Its object-table walk also refuses Object_Header crev < 2.
- xf86-video-ati 6.14.6 (`radeon_bios.c`) uses the opposite order: the object table first, then SupportedDevicesInfo.

A native driver should prefer the object table (crev >= 2), which describes routers, encoders and HPD records that SupportedDevicesInfo
cannot express, and fall back to SupportedDevicesInfo. Section 19 lists which images carry both tables.

### 12.2.1 SupportedDevicesInfo (master data 9)

Layouts (all byte-packed, after the 4-byte common header):

| frev | Structure | Content |
|---|---|---|
| 1 | `ATOM_SUPPORTED_DEVICES_INFO` | `usDeviceSupport` (u16), then 10 two-byte `ATOM_CONNECTOR_INFO_I2C` entries, one per device index 0-9 |
| 2 (older content revision) | `ATOM_SUPPORTED_DEVICES_INFO_2` | as frev 1, then 10 `ucIntSrcBitmap` bytes |
| 2 (radeon assumes this for every frev > 1) | `ATOM_SUPPORTED_DEVICES_INFO_2d1` | `usDeviceSupport`, 16 `ATOM_CONNECTOR_INFO_I2C`, then 16 `ucIntSrcBitmap` bytes |

The header names the `_2` and `_2d1` layouts but does not say which content revision each carries. radeon reads every frev 2 table as
`_2d1` and uses the interrupt bitmaps only when crev > 1, which implies `_2` is crev 1 and `_2d1` is crev 2 or later. With a crev 1
`_2` table, radeon's 16-entry walk would read the bitmaps as connector entries 10-14, but only where the `usDeviceSupport` bits 10-15
are set. A native driver should take the entry count from the table size: (size - 6) / 2 for frev 1, (size - 6) / 3 for frev 2.

xf86-video-ati 6.14.6 adds two data points (`src/radeon_atombios.h`, `src/radeon_atombios.c`,
`src/AtomBios/includes/atombios.h`):

- Its private header declares a fourth layout, `ATOM_SUPPORTED_DEVICES_INFO_HD`, with the same shape as `_2d1` (16 connector entries,
  then 16 interrupt-source bytes). It does not say which revision carries it.
- Its walk reads all 16 device indices through the frev 1 structure for every revision (so on a 10-entry frev 1 table it reads past the
  array, and on a frev 2 table it never looks at the interrupt bytes), skips CV, and skips TV1 unless the `ATOMTVOut` option is set.
  Linux radeon's walk (below) is the one to follow.
- AMD's header marks the SupportedDevicesInfo master entry "obsolete from R600": R6xx and later images are expected to describe their
  outputs only in the object table.

Device indices (bit n of `usDeviceSupport`): 0 CRT1, 1 LCD1, 2 TV1, 3 DFP1, 4 CRT2, 5 LCD2, 6 DFP6, 7 DFP2, 8 CV, 9 DFP3, 10 DFP4,
11 DFP5, 12-15 reserved. Index 6 was TV2 before it became DFP6: radeon's `atombios.h` still defines `ATOM_DEVICE_TV2_INDEX` = 6
(with `ATOM_S3_TV2_ACTIVE` aliased to the DFP6 bit), and radeon's SupportedDevicesInfo walk treats index 6 as TV2 (steps 3 and 7). Each `ATOM_CONNECTOR_INFO_I2C` entry has two bytes:

- byte 0, bits 3:0: associated DAC (0 none, 1 DAC A, 2 DAC B, 3 external DAC).
- byte 0, bits 7:4: connector type. 0 none, 1 VGA, 2 DVI-I, 3 DVI-D, 4 DVI-A, 5 S-video, 6 composite, 7 LVDS, 8 digital link,
  9 SCART, 10 HDMI-A, 11 HDMI-B, 14 "case 1" (radeon treats it as a 9-pin DIN TV connector), 15 DisplayPort.
- byte 1: the I2C line id (`sucI2cId`, section 12.3).

radeon's walk, for each device index i below the entry count (10 for frev 1, 16 otherwise):

1. Skip it if bit i of `usDeviceSupport` is clear, or if i is CV (8).
2. Map the connector type nibble through: 0 unknown, 1 VGA, 2 DVI-I, 3 DVI-D, 4 DVI-A, 5 S-video, 6 composite, 7 LVDS, 8 unknown,
   9 unknown, 10 HDMI-A, 11 HDMI-B, 12 unknown, 13 unknown, 14 9-pin DIN, 15 DisplayPort. Skip unknown types.
3. DDC: TV1 (index 2) and TV2 (index 6) get no DDC and the pseudo line ids 50 and 51 (CV would get 52, but step 1 has already
   skipped it). Every other device's line id is looked up in GPIO_I2C_Info.
4. HPD: with frev > 1 and crev > 1, the `ucIntSrcBitmap` byte of the device selects the pin: 0x04 is HPD1, 0x0A is HPD2, anything else
   none (0xFF is "no interrupt source mapped"). Otherwise DFP1 gets HPD1, DFP2 gets HPD2, and the rest none.
5. CRT1 and CRT2 are always typed VGA, whatever the table says (a shared DVI-I is recovered in step 8).
6. Apply the board quirks of section 12.15; a quirk may drop the device.
7. Create one encoder per device from the device and its DAC nibble (`radeon_get_encoder_enum`):

   | Device | Pre-AVIVO | AVIVO | Exceptions |
   |---|---|---|---|
   | CRT1, CRT2, TV1, TV2 (index 6), CV with DAC 1 | internal DAC1 | KLDSCP DAC1 | RS300/RS400/RS480: internal DAC2 |
   | same, DAC 2 | internal DAC2 | KLDSCP DAC2 | |
   | same, DAC 3 | internal DVO1 | KLDSCP DVO1 | |
   | LCD1 | internal LVDS | LVTM1 | |
   | DFP1 | internal TMDS1 | KLDSCP TMDS1 | RS300/RS400/RS480: DVO1 |
   | LCD2, DFP2 | internal DVO1 | KLDSCP DVO1 | RS600/RS690/RS740: DDI |
   | DFP3 | LVTM1 | LVTM1 | |
   | DFP4, DFP5 | no encoder | no encoder | |
8. Merge devices that share a line id. If one of the two is an LCD, the LCD gets the pseudo line id 53 and no DDC, and the two are
   not merged. A DFP and a CRT on the same line become one DVI-I connector, which takes the DFP's HPD.
9. Give each remaining connector an object id from a fixed table indexed by the DRM connector type. The one exception: on a discrete
   (non-IGP) board, a DVI-I or DVI-D connector whose devices include DFP2 is dual- or single-link according to the XTMDS_Info table's
   `ucSupportedLink` dual-link bit, when that table exists.

Because index 6 is handled as TV2, a table that sets bit 6 for a real DFP6 would get a DAC encoder and no DDC from radeon. No source
says which images (if any) use bit 6 of SupportedDevicesInfo for DFP6 rather than TV2 (section 19); a native driver should follow
radeon and log any bit-6 entry whose connector type nibble is digital.

### 12.3 DDC and I2C lines (GPIO_I2C_Info)

GPIO_I2C_Info (master data 10) is an array of 27-byte `ATOM_GPIO_I2C_ASSIGMENT` entries after the common header; entry count =
(table size - 4) / 27. Each gives the dword register indices of the clock and data line Mask, Enable, Y (input) and A (output)
registers and the bit shift of each line in them, plus an `sucI2cId` byte:

| sucI2cId bits | Field |
|---|---|
| 3:0 | line mux |
| 6:4 | hardware engine id |
| 7 | hardware capable (the line can be driven by the hardware I2C engine through ProcessI2cChannelTransaction) |

The whole byte is the line's id: I2C records in object tables refer to the line by this byte. The value 0xA0 marks a line served by
the "MM" I2C engine rather than a GPIO pair. An entry is valid when its clock mask register index is non-zero.

Bit-banging a line (amdgpu's software DDC): before a transfer, on hardware-capable lines clear bit 16 of the clock mask register (pads
to DDC mode); clear the line's bit in the A (output value) registers and in the enable registers; then set the line's bit in the
mask registers (GPIO under software control). Driving: to pull a line low set its enable bit (output enabled with A = 0), to release
it clear the enable bit. Sensing: read the Y register and test the line's bit. After the transfer clear the mask bits again. Each
mask is `1 << shift` from the table; the registers are dword indices in the display block's GPIO range.

### 12.4 Hot-plug detect (GPIO_Pin_LUT)

GPIO_Pin_LUT (master data 12): `ATOM_GPIO_PIN_ASSIGNMENT` entries (register dword index, bit shift, GPIO id), (size - 4) / 4 of them.
An HPD record's `ucHPDIntGPIOID` is looked up here. If the register is the display block's HPD GPIO register (DC_GPIO_HPD_A on DCE),
the bit position selects the HPD pin: bit 0 HPD1, bit 8 HPD2, bit 16 HPD3, bit 24 HPD4, bit 26 HPD5, bit 28 HPD6; any other bit or
register means no HPD. Several tables take an "HPD id" that is this pin number plus one (0 = none).

### 12.5 atomfirmware display tables

On atomfirmware images DC reads `displayobjectinfo` (display_object_info_table 1.4 or 1.5): supported-device mask, number of paths and
an array of fixed-size paths (`atom_display_object_path_v2`, 16 bytes: display (connector) object id, its record offset, encoder
object id, external encoder object id, their record offsets, device tag, priority; v3 for table 1.5). Records use the atomfirmware
record layouts (`atom_i2c_record`, `atom_hpd_int_record`, `atom_connector_caps_record`, `atom_connector_speed_record`,
`atom_encoder_caps_record`, `atom_connector_hpdpin_lut_record`, `atom_connector_auxddc_lut_record`, `atom_bracket_layout_record`, ...).
`dce_info` (master data 27, `atom_display_controller_info_v4_x`) gives the display clock and PHY parameters, and `lcd_info` 2.1 the
eDP/LVDS panel. All layouts are in [AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md).

The walk DC's second BIOS parser uses (only the parts read for this document; the rest of DC's use is in
[DisplayCore.md](DisplayCore.md)):

1. Header revision 1.4 selects the v2 path array, 1.5 the v3 array (`atom_display_object_path_v3`, 16 bytes: display object id, record
   offset, encoder object id, three reserved u16, device tag, reserved u16; no external encoder, no encoder record list). Any other
   revision makes the parser fail, and with it DC's use of the BIOS. The table must exist (master data entry non-zero).
2. Paths are searched by display (connector) object id or by encoder object id; a path counts only when its encoder object id is
   non-zero. "Is device X supported" tests the device tag bit against `supporteddevices`.
3. Record lists start at `disp_recordoffset` (or `encoder_recordoffset`) relative to the start of the displayobjectinfo table. Each
   record is `record_type`, `record_size`; stop at type 0xFF or size 0, and after at most 256 records. A record is used only when its
   size is at least the size of the expected structure.
4. I2C record (type 1, `atom_i2c_record`: `i2c_id`, `i2c_slave_addr`): look up `gpio_pin_lut` (content revision must be 1): entries =
   (size - 4) / sizeof(`atom_gpio_pin_assignment`); the matching entry has the same hardware-capable bit (0x80), engine id (bits 6:4)
   and line mux (bits 3:0) in its `gpio_id`. No match is a bad table. The entry's register index and bit shift give the line.
5. HPD record (type 2, `atom_hpd_int_record`): the first one in the display object's list. Table 1.5 has no encoder-caps record (DC
   skips that lookup).

### 12.6 DP AUX through ProcessAuxChannelTransaction

Command 78, parameters `PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS_V2` (layout in
[AtomBios.CommandParams.md](AtomBios.CommandParams.md)).

1. Lock the channel and the FB scratch (see the "Scratch area and AUX/I2C" row of section 16).
2. Build the request at FB scratch byte offset 4 (dword 1): byte 0 = address bits 7:0, byte 1 = address bits 15:8, byte 2 = request
   (bits 7:4) | address bits 19:16, byte 3 = (size - 1) for a non-empty message (0 for an empty one) in bits 3:0, and the total
   transmit size in bits 7:4 (header 4 + payload for writes, 4 for reads; for an address-only transaction, 3). For writes, the payload
   (at most 16 bytes) follows. The request bytes are written even for reads, since the table takes the length from byte 3.
3. PS: `lpAuxRequest` = 4, `lpDataOut` = 20 (16 + 4), `ucDataOutLen` = 0, `ucChannelID` = the line id of the connector's DDC line,
   `ucDelay` = delay in microseconds / 10, so the field counts 10 us steps (xf86-video-ati 6.14.6 `atombios_output.c` labels the
   division "10 usec"; Linux has the same division without a label). xf86-video-ati passes 100 us (10) for the link-status read
   during training and 0 elsewhere; Linux passes 0 always. The two offsets are chosen by the driver, not fixed by the table: Linux
   writes the request 4 bytes into the scratch and passes 4 and 20; xf86-video-ati 6.14.6 writes it at the start of the scratch (or
   of its FB window) and passes 0 and 16. Either works as long as the request and reply areas do not overlap. `ucHPD_ID` = the 0-based HPD pin number (0 = HPD1 ... 5 = HPD6, as the
   header documents; not the "+1" encoding of section 12.4). radeon and xf86-video-ati fill `ucHPD_ID` only on DCE4 and later and use
   the V1 layout (no `ucHPD_ID`, byte 7 reserved) on older chips. Pass only 0-5; what a table does with any other value is not known
   (section 19).
4. Execute. `ucReplyStatus`: 1 = timeout, 2 = "flags not zero" (error), 3 = error; otherwise its bits 7:4 are the AUX reply code
   (ACK/NACK/DEFER for native and I2C-over-AUX). `ucDataOutLen` (same offset in the V1 layout) is the number of reply bytes, which are
   at FB scratch byte offset 20.

amdgpu always passes a delay of 0. Requests longer than 16 bytes are not allowed. xf86-video-ati 6.14.6 retries the transaction up
to 10 times when the reply status is 0x20 and no data came back, and treats any other non-zero status with no data as a failure
(`RADEONProcessAuxCH`); Linux handles DEFER through the reply code in bits 7:4 instead.

### 12.7 Hardware I2C through ProcessI2cChannelTransaction

Command 54, `PROCESS_I2C_CHANNEL_TRANSACTION_PS_ALLOCATION`:

| Field | Value |
|---|---|
| ucI2CSpeed | bus speed in kHz; both Linux drivers pass 50. No header comment gives the unit. It is taken as kHz because radeon's register-level I2C engine code computes its prescaler for the same constant 50 in kHz (`radeon_i2c.c`, `r100_hw_i2c_xfer`: prescale from sclk in kHz / (4 x 127 x 50)) and the table replaces that code. See "Needs a hardware test" in section 19 |
| ucRegIndex | write: first data byte (or 0 for a probe); read: 0 |
| lpI2CDataOut | write: up to 2 further data bytes, little-endian u16; read: 0 |
| ucFlag | `HW_I2C_WRITE` (1) or `HW_I2C_READ` (0) |
| ucTransBytes | write: number of bytes after the first; read: number of bytes to read |
| ucSlaveAddr | 7-bit address << 1 |
| ucLineNumber | the line id (sucI2cId) |
| ucStatus (out) | `HW_ASSISTED_I2C_STATUS_SUCCESS` on success |

Limits imposed by the table (not the hardware): at most 3 bytes per write transaction, at most 255 bytes per read. Read data is
returned at FB scratch byte offset 0. A zero-length single message (a bus probe) is sent as a write with no data. Longer messages
are split into chunks of these sizes (which changes the bus transaction: each chunk is a separate START ... STOP).

amdgpu also has a one-shot register write for board components: `ucRegIndex` = register, `lpI2CDataOut` = value, `ucFlag` = 1,
`ucTransBytes` = 1, speed 50, `ucSlaveAddr` passed as given (already in shifted 8-bit form), no status check. Its only user is a
Polaris10 board quirk (section 16).

### 12.8 DisplayPort link configuration and training

Using the AUX channel above and DIGxEncoderControl/UNIPHYTransmitterControl (section 12.10):

- Link configuration: bpp = 3 x bpc (24 if unknown). For each link rate (1.62, 2.70, 5.40 Gb/s, up to the sink's maximum) and each lane
  count (1, 2, 4, up to the sink's maximum), the first combination with `lanes x rate_kHz x 8 / bpp >= pixel clock (kHz)` wins. Behind
  a NUTMEG DP-to-VGA bridge only 2.70 Gb/s is used. 5.40 Gb/s requires a DP 1.2 capable source path.
- Sink type: DPEncoderService (command 79) with action `ATOM_DP_ACTION_GET_SINK_TYPE`, `ucConfig` = DDC line id, returns the sink
  connector type in `ucStatus`. Its `ucLinkClock` is the link rate / 10.
- Panel mode: DP bridges whose DPCD `EDP_CONFIGURATION_CAP` bit 0 is set, and eDP panels with that bit, use "internal DP2" mode;
  NUTMEG and TRAVIS bridges otherwise use "internal DP1"; everything else "external DP". Passed with
  `ATOM_ENCODER_CMD_SETUP_PANEL_MODE`; DP2 mode also writes `EDP_CONFIGURATION_SET` = 1.
- Training (standard DP 1.1/1.2):
  1. Sink power D0 (DPCD rev >= 1.1), DOWNSPREAD_CTRL = 0.5% if the sink supports downspread, LANE_COUNT_SET (with enhanced framing
     if supported), LINK_BW_SET.
  2. Encoder `ATOM_ENCODER_CMD_DP_LINK_TRAINING_START`; sink TRAINING_PATTERN_SET = disabled.
  3. Clock recovery: encoder pattern 1 (`..._PATTERN1`), sink pattern 1, train set 0 on all lanes (transmitter action
     `ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH` with the lane-set byte, sink TRAINING_LANEx_SET), wait 400 us, then loop: wait the
     clock-recovery delay, read the link status, stop on success; fail when all lanes reached max swing or the same voltage was tried 5
     times; otherwise adopt the highest requested voltage and pre-emphasis across lanes (setting the max-reached flags at level 3) for
     all lanes.
  4. Channel equalization: pattern 3 if the sink supports TPS3, else pattern 2; loop: wait the equalization delay, read the link
     status, stop on success, give up after 6 adjustments, otherwise adjust as above.
  5. Wait 400 us, sink pattern disabled, encoder `ATOM_ENCODER_CMD_DP_LINK_TRAINING_COMPLETE`.
  6. Encoder `ATOM_ENCODER_CMD_DP_VIDEO_ON`.

### 12.9 CRTC tables

| Table (index) | Parameters | Use |
|---|---|---|
| SetCRTC_OverScan (40) | CRTC, top/bottom/left/right overscan | centering: (target - source) / 2 on each side; aspect scaling: the borders that keep the aspect ratio; otherwise the mode's borders |
| EnableScaler (33) | scaler = CRTC, ucEnable = `ATOM_SCALER_EXPANSION` / `CENTER` / `DISABLE` | panel fitting |
| UpdateCRTC_DoubleBufferRegisters (44) | CRTC, enable | 1 locks the double-buffered CRTC registers, 0 releases them |
| EnableCRTC (35) | CRTC, enable | |
| BlankCRTC (34) | CRTC, blanking | |
| EnableDispPowerGating (13) | display pipe, enable; `ATOM_INIT` with no pipe once at init | power-gate a display pipe |
| SetCRTC_UsingDTDTiming (49) | detailed timing | H size = hdisplay - 2 x hborder; H blanking = hblank_end - hdisplay + 2 x hborder; V likewise; H sync offset = hsync_start - hdisplay + hborder; H sync width = hsync_end - hsync_start; V likewise; borders; misc: `ATOM_VSYNC_POLARITY` (negative vsync), `ATOM_HSYNC_POLARITY` (negative hsync), `ATOM_COMPOSITESYNC`, `ATOM_INTERLACE`, `ATOM_DOUBLE_CLOCK_MODE` (double scan) |
| SetCRTC_Timing (39) | `SET_CRTC_TIMING_PARAMETERS`: H total, H display, H sync start, H sync width, V total, V display, V sync start, V sync width, `susModeMiscInfo`, CRTC, overscan right/left/bottom/top (= the mode's borders), `ucReserved` | not used by amdgpu. radeon (`atombios_crtc_set_timing`) uses it in two cases. (1) Pre-AVIVO chips running the ATOM CRTC path (`r4xx_atom=1`): every CRTC gets SetCRTC_Timing, CRTC 0 then also gets SetCRTC_UsingDTDTiming, and radeon afterwards rewrites some CRTC registers itself (`radeon_legacy_atom_fixup`). (2) AVIVO chips before DCE4: for a TV or component output, instead of the DTD table. Fields are the totals and positions of the adjusted mode, not offsets. misc: `ATOM_VSYNC_POLARITY` / `ATOM_HSYNC_POLARITY` for negative syncs, `ATOM_COMPOSITESYNC`, `ATOM_INTERLACE`, `ATOM_DOUBLE_CLOCK_MODE`, and `ATOM_H_REPLICATIONBY2` + `ATOM_V_REPLICATIONBY2` for double scan |

### 12.10 Encoders and transmitters

Encoder mode (`ATOM_ENCODER_MODE_*`): DP for DP/eDP sinks and DP bridges; DVO for the DVO encoder; LVDS for LVDS panels; CRT for VGA and
analog DVI-I; TV for TV connectors; HDMI or DVI for digital DVI/HDMI depending on whether the sink is HDMI and audio is wanted. A link
is dual-link (8 lanes) for DVI when the pixel clock exceeds the single-link limit; otherwise TMDS uses 4 lanes and DP the trained lane
count.

**DIGxEncoderControl** (index 4; `DIG_ENCODER_CONTROL_PARAMETERS_V2` ... `V5`):

| crev | Key fields |
|---|---|
| 1 | action, pixel clock / 10, encoder mode (or panel mode for SETUP_PANEL_MODE), lane count, config = transmitter select (UNIPHY -> TRANSMITTER1, UNIPHY1/LVTMA -> TRANSMITTER2, UNIPHY2 -> TRANSMITTER3) \| link A/B. (Linux sets the 2.70 Gb/s config bit before overwriting the config byte with the transmitter select, so the rate bit is lost; section 16) |
| 2, 3 | as 1, plus DIG select (`acConfig.ucDigSel` = DIG number), bits per colour, DP link rate bit for 2.70 Gb/s |
| 4 | as 3, link rate 1.62/2.70/3.24/5.40 Gb/s encoded in the config, HPD id = HPD pin + 1 (0 = none) |
| 5 | action-specific sub-structures: panel mode (action, panel mode, DIG id); stream setup (action, DIG id, mode, lanes, pixel clock / 10 as u32, bpc, link rate in units of 270 MHz = rate / 27000); simple commands (action, DIG id) for DP training start, patterns 1-4, training complete, video off, video on |

**Transmitter control** (UNIPHYTransmitterControl/DIG1TransmitterControl index 76, LVTMATransmitterControl 77 for the LVTMA PHY,
DVOOutputControl 26 for the DVO). Actions include INIT (pass the connector object id in `usInitInfo`), ENABLE, DISABLE, SETUP_VSEMPH
(lane select and lane-set byte), POWER_ON/OFF (eDP panel power), LCD_BLON/BLOFF, BL_BRIGHTNESS_CONTROL.

| crev | Key fields |
|---|---|
| 1 | pixel clock / 10 (DP: link rate / 10; dual-link: half the pixel clock), config = clock source PPLL, DIG1/DIG2 encoder, link A/B, coherent (always for DP), 8-lane for dual link |
| 2 | config bit-fields: encoder select, link select, transmitter select (UNIPHY 0/1/2), coherent, DP connector, dual-link connector |
| 3 | as 2 plus lane count, encoder select = DIG number & 1, reference clock source = the CRTC's PLL, or 2 (external) for DP when the board has a DP external clock |
| 4 | as 3; DP reference clock = EXTCLK if present, else DCPLL |
| 5 | symbol clock / 10 (u16), PHY id (UNIPHY A-G: UNIPHY link A/B = A/B, UNIPHY1 = C/D, UNIPHY2 = E/F, UNIPHY3 = G), lanes, connector object id, DIG mode, PHY clock source, coherent, HPD select = pin + 1, DIG encoder select = 1 << DIG number, DP lane set |
| 6 | as 5 with a u32 symbol clock; lane set or DIG mode depending on the action |

On DCE6, DCE8 and DCE10 (amdgpu) the DIG-to-PHY mapping is fixed: DIG1 drives UNIPHY0 link A (or A+B), DIG2 UNIPHY0 link B, DIG3
UNIPHY1 A (A+B), DIG4 UNIPHY1 B, DIG5 UNIPHY2 A (A+B), DIG6 UNIPHY2 B, DIG7 UNIPHY3 (link A only). The DIG number passed to the tables
is 0-based (DIG1 = 0).

eDP panel power: transmitter action POWER_ON with no other parameters, then poll the connector's HPD pin every 1 ms for up to 300 ms;
the panel is up when HPD is asserted.

**ExternalEncoderControl** (index 50) for DP bridges (NUTMEG, TRAVIS) and other external encoders: frev 1 has no parameters; 2.1/2.2
carry a DIG-encoder-style structure (action, pixel clock / 10, mode, 2.70 Gb/s bit, lanes); 2.3 (`EXTERNAL_ENCODER_CONTROL_PARAMETERS_V3`)
adds actions ENCODER_INIT (with the connector id), ENCODER_SETUP, DDC_SETUP, DACLOAD_DETECTION, 2.70/5.40 Gb/s config bits, the
external encoder instance (ENCODER1-3 from the encoder's enum id) and bpc.

Enable sequence for a DIG output: SETUP; SETUP_PANEL_MODE; external encoder SETUP; eDP: panel power on; transmitter ENABLE; DP: link
training then VIDEO_ON; LCD: restore the backlight level; external encoder ENABLE. Disable: DP VIDEO_OFF; external encoder DISABLE; LCD
backlight off; DP sink to D3; transmitter DISABLE; eDP panel power off. At driver load every UNIPHY transmitter gets an INIT, and every
external encoder an ENCODER_INIT.

**SelectCRTC_Source** (index 42): crev 1 takes CRTC and an `ATOM_DEVICE_*_INDEX`; crev 2 takes CRTC, encode mode and an encoder id
(`ASIC_INT_DIGn_ENCODER_ID` for DIG n, `ASIC_INT_DVO_ENCODER_ID`, `ASIC_INT_DAC1/DAC2_ENCODER_ID`, `ASIC_INT_TV_ENCODER_ID`); crev 3 adds
the destination bpc.

**DAC encoders**: DAC1EncoderControl/DAC2EncoderControl (24/25) with action and pixel clock; DAC_LoadDetection (21) with DAC A or B,
the device to probe (CRT1, CRT2, CV, TV1) and, for crev 3+, `DAC_LOAD_MISC_YPrPb` for component/TV. The result appears in
BIOS_SCRATCH_0: `ATOM_S0_CRT1_MASK`, `ATOM_S0_CRT2_MASK`, `ATOM_S0_CV_MASK(_A)`, `ATOM_S0_TV1_COMPOSITE(_A)`, `ATOM_S0_TV1_SVIDEO(_A)`.
DP-to-VGA bridges do load detection through ExternalEncoderControl DACLOAD_DETECTION with the same result bits.

**Connection bits**: when the driver detects or enables an output it updates S0 (connected), S3 (active) and clears the S6
ACC_REQ bits for that device, so that ACPI and the BIOS see the same state.

### 12.11 Pixel clock and PLLs

PLL limits from FirmwareInfo (legacy, all versions share the first fields):

| Item | Source | Default |
|---|---|---|
| Pixel PLL reference | `usReferenceClock` (10 kHz) | |
| Pixel PLL output min | `ulMinPixelClockPLL_Output` (1.2+) | 64800 (648 MHz) when 0 |
| Pixel PLL output max | `ulMaxPixelClockPLL_Output` | |
| LCD PLL output min/max | `usLcdMin/MaxPixelClockPLL_Output` x 100 (1.4+) | the normal limits when 0 |
| PLL input min/max | `usMin/MaxPixelClockPLL_Input` | |
| Divider ranges (driver constants) | post 2-0x7F, reference 2-0x3FF, feedback 4-0xFFF, fractional feedback 0-9 | |
| Engine PLL | `usCoreReferenceClock` (2.1+), min/max output and input; reference 2-0xFF, feedback 4-0xFF, post 1 | output min 64800 when 0 |
| Memory PLL | `usMemoryReferenceClock` (2.1+), min/max output and input; same divider ranges | output min 64800 when 0 |
| Default display engine clock | `ulDefaultDispEngineClkFreq` (2.1+) | below 53900 -> 60000; 53900-60000 -> 62500 (for DP) |
| DP external clock | `usUniphyDPModeExtClkFreq` (2.1+) | 0 = none |
| Max pixel clock | `usMaxPixelClock` | 40000 (400 MHz) when 0 |
| Firmware capability flags | `usFirmwareCapability` | backlight control, SS support bits (section 15.3) |

Programming sequence for a mode:

1. Spread spectrum: look up ASIC_InternalSS_Info (section 15.3) for the signal (DP: id `ASIC_INTERNAL_SS_ON_DP` at link rate / 10;
   LVDS: the panel's SS id; DVI: `..._ON_TMDS`; HDMI: `..._ON_HDMI`; at pixel clock / 10).
2. AdjustDisplayPll (index 17), on DCE3 and later. Input clock: the pixel clock, scaled for HDMI deep colour (10 bpc x 5/4, 12 bpc x 3/2,
   16 bpc x 2); the DVO encoder in 12-bit mode doubles it. crev 1/2: pixel clock / 10, transmitter (encoder object) id, encoder mode,
   SS-enable config; returns the adjusted clock / 10. crev 3: as above plus config bits (SS enable, coherent mode for DP and coherent
   DVI, dual link), for DP the link rate instead of the pixel clock, external transmitter id; returns the adjusted PLL frequency / 10
   (u32) and optional recommended reference and post dividers.
3. Compute the dividers for the adjusted clock (fractional feedback allowed; use the recommended dividers when given). The divider
   search itself is driver logic, not part of the BIOS (see [RadeonKmsCore.md](RadeonKmsCore.md) and [DisplayCore.md](DisplayCore.md);
   not described here).
4. Disable spread spectrum on the PLL (unless another enabled CRTC uses the same PLL), then SetPixelClock (index 12):

| crev | Fields |
|---|---|
| 1, 2 | pixel clock / 10, reference div, feedback div, fractional feedback div, post div, PLL, CRTC, reference-divider source 1 |
| 3 | as 1 plus misc (CRTC1/CRTC2 select; reference-divider source when external SS), transmitter id, encoder mode |
| 5 | CRTC, pixel clock / 10, ref div, fb div, fb div fraction x 100000 (u32), post div, misc (HDMI bpp flags, external-SS ref-div source for PLLs below EXT_PLL1), transmitter id, encoder mode, PLL |
| 6 | `ulDispEngClkFreq` = CRTC << 24 \| pixel clock / 10, then as 5 with the 30/36/48 bpp HDMI flags of version 6 |
| 7 | pixel clock in 100 Hz units (u32), misc (DVI dual-link enable when DVI and > 165 MHz), CRTC, deep-colour ratio (disabled, 5:4, 3:2, 2:1 for 8/10/12/16 bpc HDMI), transmitter id, encoder mode, PLL. The table computes the dividers itself |

   For HDMI with more than 8 bpc the clock passed is the adjusted (deep-colour scaled) one.
5. If spread spectrum applies: amount = ((fb_div x 10 + frac_fb_div) x percentage) / (100 x percentage_divider); the SS amount field =
   (amount / 10) in the FBDIV field | (amount - amount / 10) in the NFRAC field (`ATOM_PPLL_SS_AMOUNT_V2_*` masks); step = (k x amount x
   ref_div x rate x 2048) / (125 x 25 x reference_clock / 100) with k = 4 for centre spread and 2 for down spread. Then
   EnableSpreadSpectrumOnPPLL (index 65) crev 3: type = (SS type & centre-spread bit) | PLL select (P1PLL, P2PLL or DCPLL), amount,
   step, enable. Spread spectrum is skipped when the percentage is 0 or the SS is external.

Display engine clock: on DCE5/DCE6, SetPixelClock crev 5 with CRTC = invalid, PPLL = DCPLL and the clock in the pixel clock field, or
crev 6 with `ulDispEngClkFreq` = the clock and PLL = PPLL0 (Tahiti, Pitcairn, Verde, Oland) or EXT_PLL1 (others). On DCE8 and later,
SetDCEClock (index 46) crev 2.1: clock in 10 kHz units, clock type and source; returns the actual frequency (/10 kHz units).

### 12.12 LCD panel (LVDS_Info / LCD_Info)

Legacy `ATOM_LVDS_INFO` / `_V12` (master data 6):

- Native mode from `sLCDTiming` (`ATOM_DTD_FORMAT`): clock = `usPixClk` x 10 kHz; htotal = hactive + H blanking; hsync start = hactive
  + H sync offset; hsync end = start + H sync width; vertical likewise; polarity, composite, interlace and double-scan from the misc
  word; image size in mm.
- `usOffDelayInMs` panel power-off delay, `ucLVDS_Misc`, `ucSS_Id` (spread-spectrum id).
- Mode patch records at `usModePatchTableOffset` (non-zero): absolute image offset when frev 1 and crev < 2, otherwise relative to the
  table. Walk until `ATOM_RECORD_END_TYPE` (0xFF): mode patch records (`ATOM_PATCH_RECORD_MODE`), RTS records, LCD mode control cap
  records, fake EDID records (`ucFakeEDIDLength`: 128 means 128 bytes, any other non-zero value n means n x 128 bytes; an empty fake
  EDID record is 3 bytes long), panel resolution records (`usHSize`, `usVSize` in mm). An unknown record type ends the walk.
- Encoder enum id 2 means link B.

atomfirmware `lcd_info_v2_1`: see [AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md).

### 12.13 Backlight

When the firmware capability `ATOM_BIOS_INFO_BL_CONTROLLED_BY_GPU` is set, the driver owns the backlight: the level is stored in
BIOS_SCRATCH_2 bits 15:8 and applied with transmitter actions BL_BRIGHTNESS_CONTROL then LCD_BLON (level 0: LCD_BLOFF). Otherwise the
platform (ACPI) controls it.

### 12.14 TV, DAC and TMDS tables (pre-DCE4 radeon)

These tables matter only for R4xx-R7xx boards. Linux radeon is their only reader.

**AnalogTV_Info (master data).** Read by radeon for the TV standard and the TV timing:

| crev | Layout (after the 4-byte header) | Timings |
|---|---|---|
| 1 | `ucTV_SupportedStandard`, `ucTV_BootUpDefaultStandard`, `ucExt_TV_ASIC_ID`, `ucExt_TV_ASIC_SlaveAddr`, then 2 `ATOM_MODE_TIMING` (32 bytes each: H total, H display, H sync start, H sync width, V total, V display, V sync start, V sync width, pixel clock in 10 kHz, misc, four overscan values, reserved, internal mode number, refresh rate) | index 0 for NTSC, NTSC-J and PAL-M; index 1 for every other standard |
| 2 | the same four bytes, then 3 `ATOM_DTD_FORMAT` (28 bytes each) | same indices |

The radeon and AMD (xf86-video-ati) headers declare crev 1 with `ATOM_MODE_TIMING`; the amdgpu header declares DTD entries there
(see the note in [AtomBios.DataTables.md](AtomBios.DataTables.md)). radeon follows its own header.

1. Standard codes (`ucTV_BootUpDefaultStandard`, and `ucTvStandard` of TVEncoderControl): 1 NTSC, 2 NTSC-J, 3 PAL, 4 PAL-M, 5 PAL-CN,
   6 PAL-N, 7 PAL-60, 8 SECAM; 16 (`ATOM_TV_CV`) selects component video in TVEncoderControl. An unknown boot default is treated as
   NTSC.
2. Timing (crev 1): the CRTC fields are taken as they are; sync end = sync start + sync width; flags from misc (`ATOM_VSYNC_POLARITY`
   and `ATOM_HSYNC_POLARITY` mean negative, `ATOM_COMPOSITESYNC`, `ATOM_INTERLACE`, `ATOM_DOUBLE_CLOCK_MODE` = double scan); pixel clock
   = value x 10 kHz. For index 1 (PAL) radeon subtracts 1 from both totals, because the PAL entries on shipped images hold totals one
   too large.
3. Timing (crev 2): DTD conversion as for LCD panels: total = active + blanking, sync start = active + sync offset.
4. TVEncoderControl (TV1 or CV device): action (enable/disable), standard as above (CV always `ATOM_TV_CV`), pixel clock / 10.

**CompassionateData (DAC adjustments).** radeon reads it on pre-AVIVO ATOM boards, where its legacy DAC code programs the DACs:

- Primary DAC: `DAC_MACRO_CNTL` adjustment = (`ucDAC1_BG_Adjustment` << 8) | `ucDAC1_DAC_Adjustment`.
- TV DAC (`TV_DAC_CNTL`): for VGA on DAC2 (bg << 16) | (dac << 20) from `ucDAC2_CRT2_*`; for TV in NTSC, NTSC-J, PAL-M or PAL-60 the
  same packing from `ucDAC2_NTSC_*`; for the other TV standards from `ucDAC2_PAL_*`.

The `*_FORCE_Data` and `*_MUX_Register*` fields are not read by any driver.

**TMDS_Info.** Internal TMDS transmitter PLL settings for pre-AVIVO chips:

1. Read `usMaxFrequency` and four `ATOM_MISC_CONTROL_INFO` entries (`usFrequency` in 10 kHz, `ucPLL_ChargePump`, `ucPLL_DutyCycle`,
   `ucPLL_VCO_Gain`, `ucPLL_VoltageSwing`).
2. Each entry's `TMDS_PLL_CNTL` value = (charge pump & 0x3F) | (VCO gain & 0x3F) << 6 | (duty cycle & 0xF) << 12 | (voltage swing &
   0xF) << 16.
3. Stop at the entry whose frequency equals `usMaxFrequency`; that entry's limit becomes "no limit".
4. When setting a mode, use the first entry whose frequency is above the pixel clock (10 kHz units). On R300-class chips and RV280 the
   value replaces the whole register when its bits 31:20 are non-zero, otherwise only bits 19:0; bit 22 reads back inverted.

**XTMDS_Info.** Only `ucSupportedLink` bit 0 (dual link) is read, by the connector walk of section 12.2.1.

### 12.15 Board quirks applied to connector tables (radeon)

radeon corrects known-bad tables after reading them. The quirks apply to both connector paths (object table and SupportedDevicesInfo)
and match on PCI device id and subsystem ids. A native driver for these chips should carry the same list.

GPIO_I2C_Info fix-ups (applied to every entry as it is read):

| Chip | Condition | Fix |
|---|---|---|
| R420, R423, RV410 | `usClkMaskRegisterIndex` is 0x18, 0x19 or 0x1A | clock mask shift = 0x19, data mask shift = 0x18 (the hardware ignores the R4xx mask register, so the legacy bits are patched in) |
| DCE4 | entry index 7, clock mask register 0x1936, line id 0 | line id = 0x97, and the data mask, enable, Y and A shifts = 8 |
| DCE3 | entry index 4, clock mask register 0x1FDA, line id 0x94 | line id = 0x14 (not hardware-capable) |

Connector fix-ups:

| Device | Subsystem | Condition | Fix |
|---|---|---|---|
| 0x791E | 1043:826D | HDMI-A on DFP3 | make it DVI-D |
| 0x7941 | 1849:7941 | HDMI-A on DFP3 | make it DVI-D |
| 0x796E | 1462:7302 | DFP2 or DFP3 | drop the device |
| 0x7941 | 147B:2412 | DVI-I | drop the connector |
| 0x5653 | 1462:0291 | LVDS | no DDC, line id 53 |
| 0x7146 | 17AF:2058 | DFP1 | drop |
| 0x7142 | 1458:2134 | DFP1 | drop |
| 0x71C5 | 106B:0080 (Apple) | CRT1 or DFP2 | drop |
| 0x71C5 | 106B:0080 | CRT2 | line id 0x90 |
| any | any | TV1 typed DVI-I | make it 9-pin DIN, line id 0x310F (7-pin DIN connector object, enum 1) |
| 0x9598 | 1043:01DA, 1043:01E4 | HDMI-A | make it DVI-I |
| 0x95C5 | 1043:01E2 | HDMI-A | make it DVI-I |
| any | any | HDMI-A whose device set includes a CRT | make it VGA, line id 0 |
| 0x95C4, 0x9591 | 1025:013C | DVI-I on DFP1 (a docking-station port sharing the laptop's encoder) | drop |
| 0x9498 | 1682:2452 | no DDC and not TV/CV | use the I2C line with id 0x93 |
| 0x9802, 0x9805, 0x9806 | 1734:11BD | VGA | make it DVI-I, line id 0x3103 |
| same | same | DVI-D | make it DVI-I |

The amdgpu-era board quirk (Polaris10 I2C device) is in section 16.

### 12.16 atomfirmware display tables in detail (DC)

What DC's `bios_parser2.c` reads beyond section 12.5. Field layouts are in [AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md).

**Reference clocks (by firmware_info revision).**

| firmware_info | Crystal (display reference) | DP PHY reference | I2C engine reference | Other |
|---|---|---|---|---|
| 3.1 | dce_info `dce_refclk_10khz` (27 MHz if 0) | dce_info `dpphy_refclk_10khz` | dce_info `i2c_engine_refclk_10khz` | SMU PLL VCO through getsmuclockinfo (section 15.8) on SYSPLL0 |
| 3.2, 3.3 | same | same | same | VCO from SYSPLL3_0 on Vega20; Vega20 smu_info 3.3 gives a 100 MHz crystal |
| 3.4 | dce_info 4.4 or 4.5 | same | same | `dispclk_pll_vco_freq` from dce_info 4.4; default engine clock from smu_info 3.5 `bootup_dcefclk` |
| 3.5 | dce_info 4.5 only | | | |

`board_i2c_feature_id` = 2 marks an OEM I2C bus on GPIO `board_i2c_feature_gpio_id`.

**Spread spectrum for DP, HDMI and DVI.**

- dce_info 4.1: `dvi_ss_percentage`, `hdmi_ss_percentage`, `dp_ss_percentage`, with rates in 10 Hz and a mode byte each; percentage
  divider 1000. XGMI spread comes from smu_info 3.3 `waflclk_ss_percentage`.
- dce_info 4.2-4.4: DP from smu_info 3.1 `gpuclk_ss_percentage` and its mode.
- dce_info 4.5: DP from integrated_info `gpuclk_ss_percentage` when that table exists.

**Latencies (dce_info 4.4, 4.5).** `max_mclk_chg_lat`, `max_sr_enter_exit_lat`, `max_sr_exit_lat`, in 100 ns units, feed DC's bandwidth
calculation.

**Display caps (`display_caps` of dce_info).** 0x02 force display device connected, 0x04 disable DP HBR2 on DFP, 0x08 interlaced timings
allowed, 0x20 LTTPR (link-training repeater) support, 0x40 VBIOS puts LTTPRs in transparent mode.

**Golden display settings.** dce_info 4.4 `dc_golden_table_offset` (relative to dce_info) points to a table whose version must be 1.
It holds `aux_dphy_rx_control0/1`, `aux_dphy_tx_control` and `dc_gpio_aux_ctrl_0`..`5`, the values DC writes to the AUX PHY and GPIO
AUX control registers. In dce_info 4.5 the same fields are in dce_info itself.

**lcd_info 2.1** (frev 2, crev >= 1): the panel timing as a DTD (active, blanking, sync offset and width, borders). The misc word: a set
polarity bit means **negative** sync; H/V replication by 2, composite sync and interlace bits as in the legacy table. `dplvdsrxid` = 2
(`eDP_TO_LVDS_REALTEK_ID`) marks a Realtek eDP-to-LVDS bridge. DC sets no double-clock flag and no spread id from this table.

**Path records.**

| Record (type) | Table versions | Content DC uses |
|---|---|---|
| connector caps (23, `DISP_CONNECTOR_CAPS`) | 1.4 | 0x1 internal display, 0x2 internal display with backlight (eDP), 0x10 DP++ type 2 only |
| connector caps (3, `CONNECTOR_CAP`) | 1.5 | same bits; DC takes bit 0x10 to mean "no DDC pin" (all AUX traffic goes through the AUX instance) |
| connector speed (4, `CONNECTOR_SPEED_UPTO`) | 1.5 | maximum rate in Mbps: >= 5400 HBR2, >= 8100 HBR3, >= 5940 HDMI 6G, >= 10000, 13500, 20000 UHBR10/13.5/20, and FRL rates 8-24 Gb/s |
| encoder caps (20, `ENCODER_CAP`) | 1.4 only | 0x1 HBR2 (MST), 0x2 HBR2 enabled, 0x4 HDMI 6G, 0x8 HBR3, 0x10 DP 2.0, 0x20 UHBR10, 0x40 UHBR13.5, 0x80 UHBR20, 0x100 USB-C; DC also reads 0x200-0x1000 as FRL rate bits |
| bracket layout | 1.4: record with length, width, connector count and per-connector type, position and object id, on generic objects `BRACKET_LAYOUT_ENUM_ID1/2`; 1.5: v2 record with a mini-connector type, at most one slot | used to report slot positions |

Record walks stop at type 0xFF, a size of 0, or after the maximum record count.

**VRAM.** umc_info 4.0 first; otherwise vram_info 2.3, 2.4 or 2.5 (module 0), or 3.0. Channel count = `channel_num`; channel width in
bytes = (1 << `channel_width`) / 8.

**integrated_info (APUs).** Revisions 1.11/1.12 (v11 layout), 2.1, and 2.2/2.3. DC reads:

- `gpucapinfo`, `cpucapinfo`, `memorytype`, `umachannelnumber`, and `system_config`: bit 0 PCIe power gating, bit 1 DDR-PLL shutdown,
  bit 2 DDR-PLL power down.
- The v11 LVDS, HDMI and DVI spread values and `lvds_misc`; `dp_ss_control`.
- `extdispconninfo`: GUID, up to the path count of entries (connector object id, external encoder object id, device tag, ACPI device
  enum, AUX/DDC LUT index, HPD LUT index, channel mapping, caps), a checksum and, in 2.2, `fixdpvoltageswing`.
- `dp0_retimer_set`..`dp3_retimer_set`: HDMI retimer settings per DIG A-D (below).
- 2.x: `edp1_info`/`edp2_info`: backlight PWM frequency (Hz), spread percentage and rate, power on/off delay, power-on delay from
  VARY_BL to BLON, power-down delay from BLOFF to VARY_BL, panel bpc, boot backlight level.
- 2.2+: `gpuclk_ss_percentage` and type.

**HDMI retimer and redriver programming (`link_dpms.c`).** On every HDMI stream enable whose path names the TI SN65DP159 retimer as its
external chip (ext chip code 0x8):

1. If `gpucapinfo` bit 0x20 is set, take the retimer set of the stream's DIG (A-D map to `dp0`-`dp3`): `HdmiSlvAddr` (8-bit; the
   7-bit address is >> 1), `HdmiRegNum` with `HdmiRegSetting[]` ({index, value}), and `Hdmi6GRegNum` with its settings. The set is
   unusable when the address is 0, a count exceeds its array, or any index is above 0x20.
2. With a usable set, write each {index, value} pair as a two-byte I2C write. After writing index 0x0A, 0x0B or 0x0C, write register
   0x0A again with bit 0x04 (apply RX/TX change) set. For 0x0A the value just written is used; for 0x0B and 0x0C register 0x0A is read
   back first.
3. When the TMDS clock is above 340 MHz, then write the 6G pairs the same way.
4. Without a usable set (bit clear or bad set), write the default sequence to slave 0xBA (8-bit): 0A:13, 0A:17, 0B:DA (above 340 MHz)
   or D8, 0A:17, 0C:1D (above 340 MHz) or 91, 0A:17.
5. In both cases, for a 640 x 480 timing also write FF:01, 00:23, FF:00.

For the Pericom PI3EQX1204 redriver (code 0x4) DC writes one 16-byte buffer to slave 0xF0 (8-bit), with bytes 3-5 = 0x4E and byte 6
= 0x4E or 0x4A. Ext chip codes (`ext_disp_conn_info` caps bits 6:1): 0x2 DP fixed VS, 0x4 HDMI 2.0 PI3EQX1204, 0x6 DP early 8b/10b
TPS2, 0x8 HDMI 2.0 SN65DP159RSBT, 0xC HDMI 2.0 Parade PS175. These are the `AMD_EXT_DISPLAY_PATH_CAPS__*` values that DC compares
against. `atomfirmware.h` also keeps an older, conflicting set without the `AMD_` prefix (DP fixed VS 0xE, PI3EQX1204 0x10,
SN65DP159RSBT 0x12) under the same mask 0x7E; DC ignores those, so an image using them gets no retimer or redriver programming.

### 12.17 DC command-table protocols (atomfirmware)

DC's `command_table2.c` calls these tables. When DC has a DMCUB microcontroller and its `dmub_command_table` debug option is set, the
calls marked "DMCUB" are not run by the host interpreter: they are sent to DMCUB as `DMUB_CMD__VBIOS` sub-commands with the same
parameter block, and DMCUB runs the table.

| Table (revision) | Parameters | Notes |
|---|---|---|
| digxencodercontrol (5) | `digid` = DIG engine, `action` (ENABLE, DISABLE, STREAM_SETUP, INIT), for STREAM_SETUP: `pclk_10khz`, `digmode`, `lanenum`, `bitpercolor` | DMCUB. For HDMI the clock is multiplied by 30/24, 36/24 or 48/24 for 10, 12 and 16 bpc |
| dig1transmittercontrol (6, 7) | `phyid`, `action`, `dplaneset` (or `digmode` for enable), `lanenum`, `hpdsel` (HPD1-6 select, 0 none), `digfe_sel` (DC always 0), `connobj_id`, `symclk_10khz`. 1.7 adds `HPO_instance` and the symbol clock in Hz for HDMI FRL | DMCUB. Encoder modes include DP, DVI, HDMI, FRL (4) and DP MST. DC brackets DMCUB PHY transitions with an ACPI interlock |
| setpixelclock (7) | `crtc_id`, `pll_id`, `encoderobjid`, `encoder_mode`, `pixclk_100hz`, `deep_color_ratio`, `miscinfo`: force PPLL programming, program PHY PLL, YUV 4:2:0, reference divider from XTALIN, GENLK, DVI dual link | DMCUB |
| setcrtc_usingdtdtiming (3) | DTD timing; DC includes the borders in the blanking, adds 1 to the V sync offset for interlaced modes, and sets misc 0x100 for horizontal count by two | |
| enablecrtc (1) | CRTC, enable | |
| externalencodercontrol (3) | | **DC never calls the table**: its handler returns success without running anything. External encoders are not driven through ATOM on DC |
| enabledisppowergating (1) | pipe, action ENABLE, DISABLE or INIT | DMCUB |
| setdceclock (2.1) | `dceclksrc`, `dceclktype` (DISPCLK or DPREFCLK), clock in 10 kHz, flags (for DPREFCLK the reference source: GENLK, PCIe, XTALIN, GENERICA) | the actual clock is returned in the same field |
| getsmuclockinfo (3.1) | command `GET_PLLVCO_FREQ`, `syspll_id` | returns `syspllvcofreq_10khz`; section 15.8 |
| lvtmacontrol | panel power and backlight actions | DMCUB only; no host path |

ID mappings used to fill these: CRTC/controller D0-D5 are `ATOM_CRTC1`-`6`; PLL ids are COMBOPHY_PLL0-5, PPLL0, GCK_DFS and DP_DTO.

Memory training on atomfirmware chips is not a command table: amdgpu asks the PSP to run it (`psp_v11_0`/`v13`/`v14` memory training).
Efuse reads use ReadEfuseValue (section 15.8).

## 13. Video and other engines

The legacy images carry MultimediaCapabilityInfo/MultimediaConfigInfo (master data 1 and 2) and TV tables; atomfirmware images carry
multimedia_info 2.1 and camera tables for some APUs. None of these are used by the Linux drivers beyond what is described elsewhere
here; their layouts are in the companion files.

`atom_multimedia_info_v2_1` (atomfirmware.h field names and comments) is a capability description of the video engines, not a
harvesting map:

| Fields | Meaning |
|---|---|
| `uvdip_min_ver`, `uvdip_max_ver` | range of UVD IP versions the image supports |
| `vceip_min_ver`, `vceip_max_ver` | range of VCE IP versions |
| `uvd_enc_max_input_width_pixels`, `uvd_enc_max_input_height_pixels` | largest UVD encoder input |
| `vce_enc_max_input_width_pixels`, `vce_enc_max_input_height_pixels` | largest VCE encoder input |
| `uvd_enc_max_bandwidth`, `vce_enc_max_bandwidth` | encoder throughput in 16 x 16 macroblocks per second |

No driver reads it: amdgpu takes engine presence from IP discovery or the harvest fuses, and codec limits from its own per-chip
tables. A native driver should do the same and treat the table at most as a cross-check.

## 15. Power, clocks, thermal, reset

### 15.1 Boot clocks and reference clocks

- Legacy: FirmwareInfo `ulDefaultEngineClock`, `ulDefaultMemoryClock` (10 kHz) are the boot clocks; engine/memory PLL reference clocks
  as in section 12.11.
- atomfirmware: firmware_info `bootup_sclk_in10khz`, `bootup_mclk_in10khz`; boot voltages `bootup_vddc_mv`, `bootup_vddci_mv`,
  `bootup_mvddc_mv`, `bootup_vddgfx_mv`; smu_info 3.x/4.0 `core_refclk_10khz` = system (engine) PLL reference; umc_info
  `mem_refclk_10khz` = memory PLL reference. On Navi10 and later the GPU timestamp reference comes from gfx_info:
  `golden_tsc_count_lower_refclk` for gfx_info frev 3 or 2.6, `rlc_gpu_timer_refclk` for other 2.2+ revisions.
- Default voltages (legacy): FirmwareInfo 1.4 `usBootUpVDDCVoltage`; 2.2 also `usBootUpVDDCIVoltage`, `usBootUpMVDDCVoltage`.

### 15.2 Clock dividers

ComputeMemoryEnginePLL (index 60):

| crev | Chips | Input | Output |
|---|---|---|---|
| 2, 3, 5 | R6xx-SI | `ulClockParams` = clock type << 24 \| clock (10 kHz); engine uses the V3 layout, memory the V5 layout with optional strobe mode (not used for memory on SI and later) | post div, control flags (post-div enable, fraction disable = no dithering, MPLL VCO mode), feedback div and fraction, reference div |
| 4 | Fusion APUs | clock (10 kHz) | post div, actual clock |
| 6 | CIK/VI | `ulComputeClockFlag` (DEFAULT_GPUCLK or SCLK), clock (10 kHz) | fb div + fraction, ref div, post div, control flags, actual clock, post divider |

ComputeMemoryClockParam (index 70) crev 2.1, SI: clock (10 kHz), strobe-mode flag -> fb div and fraction, post div, DLL speed,
bandwidth control, VCO mode, YCLK select (bypass DQ PLL), QDR, half rate. DynamicMemorySettings (index 63): target engine clock | (engine
PLL param << 24) and memory clock, programs the memory timings for the pair. On atomfirmware images: compute_gpu_clock 1.8,
getsmuclockinfo 3.1 (`atom_get_smu_clock_info_parameters_v3_1`), setengineclock/setmemoryclock 2.1.

### 15.3 Spread spectrum tables

ASIC_InternalSS_Info (master data 26) entries are matched by clock id and `clock <= ulTargetClockRange` (first match):

| frev | Entry | Rate unit | Percentage divider |
|---|---|---|---|
| 1 | `ATOM_ASIC_SS_ASSIGNMENT` | kHz | 100 |
| 2 | `_V2` | 10 Hz (divide by 100 for engine/memory SS when crev 2) | 100 |
| 3 | `_V3` | 10 Hz (divide by 100 for engine/memory SS) | 1000 if the mode has `SS_MODE_V3_PERCENTAGE_DIV_BY_1000_MASK`, else 100 |

Engine and memory spread spectrum are only looked up when FirmwareInfo has the matching `ATOM_BIOS_INFO_ENGINE_CLOCK_SS_SUPPORT` /
`..._MEMORY_CLOCK_SS_SUPPORT` capability. On APUs, IntegratedSystemInfo crev 6-9 override the percentage and rate for TMDS, HDMI and
LVDS (`usDVISSPercentage`/`usDVISSpreadRateIn10Hz`, `usHDMISS...`, `usLvdsSS...`; non-zero values replace the table values).

**PPLL_SS_Info (master data 18)** is the pre-DCE4 spread-spectrum list for the display PLLs (radeon `radeon_atombios_get_ppll_ss_info`,
`atombios_crtc.c`):

1. Entry count = (table size - 4) / 8. Each `ATOM_SPREAD_SPECTRUM_ASSIGNMENT` entry is 8 bytes:

   | Off | Size | Field | Meaning |
   |---|---|---|---|
   | 0 | 2 | usSpreadSpectrumPercentage | spread amount, passed to the table unchanged. The header gives no unit for this table; ASIC_InternalSS_Info uses 0.01 % |
   | 2 | 1 | ucSpreadSpectrumType | bit 0: 1 centre spread, 0 down spread; bit 1: external SS chip; bit 2: PCIe reference clock SS. The header comment names bit 1 for both centre spread and external; the `ATOM_PPLL_SS_TYPE_*` constants (centre 0x01, external 0x02) and radeon's use put centre spread in bit 0 |
   | 3 | 1 | ucSS_Step | step size code |
   | 4 | 1 | ucSS_Delay | delay code |
   | 5 | 1 | ucSS_Id | id the caller matches |
   | 6 | 1 | ucRecommendedRef_Div | reference divider to use with this spread |
   | 7 | 1 | ucSS_Range | range code |

2. The caller looks for the entry whose `ucSS_Id` equals the wanted id (first match; no match means no spread):
   - LVDS: the panel's `ucSS_Id` from LVDS_Info.
   - DP before DCE4: id 0xF1 for a 2.70 Gb/s link and 0xF2 for 1.62 Gb/s, falling back to 0xF1 when 0xF2 is absent. radeon then
     turns spread spectrum off for DP on DCE3 anyway, so only LVDS uses it there.
3. When `ucRecommendedRef_Div` is non-zero and the spread is enabled, the PLL code uses it as the reference divider (radeon sets
   `PLL_USE_REF_DIV`).
4. The entry is applied with EnableSpreadSpectrumOnPPLL (command 21; EnableLVDS_SS is the same index). The parameter layout depends on
   the display generation:

   | Generation | Parameter structure | Fields filled |
   |---|---|---|
   | pre-AVIVO (ATOM CRTC path) | `ENABLE_LVDS_SS_PARAMETERS` | percentage, type, `ucSpreadSpectrumStepSize_Delay` = (step & 3) << 2 \| (delay & 7) << 4, enable |
   | AVIVO (R5xx, R6xx except DCE3) | `ENABLE_LVDS_SS_PARAMETERS_V2` | percentage, type, step, delay, range, enable |
   | DCE3 | `ENABLE_SPREAD_SPECTRUM_ON_PPLL` (v1) | percentage, type, step, delay, range, PPLL (`ucPpll`), enable |
   | DCE4 | `..._V2` | from ASIC_InternalSS_Info instead (above) |
   | DCE5 and later | `..._V3` | from ASIC_InternalSS_Info |

5. Enabling is skipped when the percentage is 0 or the type has the external-SS bit (0x02). Disabling is skipped when another enabled
   CRTC uses the same PLL. How the spread is turned off depends on the generation (`atombios_crtc_program_ss`):
   - DCE3 and later: the table is called with the enable byte 0; no register is touched.
   - AVIVO before DCE3: the table is **not** called. radeon clears bit 0 of `AVIVO_P1PLL_INT_SS_CNTL` (0x458) or
     `AVIVO_P2PLL_INT_SS_CNTL` (0x45C) directly. The same register path is taken when an enable request has percentage 0 or an
     external spread.
   - pre-AVIVO: the table is not called and no register is written (radeon's register helper does nothing for these chips).

   radeon's register helper also has a DCE4 branch (`EVERGREEN_P1PLL_SS_CNTL` 0x414 / `P2PLL_SS_CNTL` 0x454, bit 12), but no DCE4 path
   reaches it.

The meaning of the step, delay and range codes is not documented anywhere; the table passes them through to the PLL unchanged.

### 15.4 PowerPlay table walk (legacy images)

PowerPlayInfo (master data 15), structures in [AtomBios.PowerPlay.md](AtomBios.PowerPlay.md):

- frev 1-3: the original `ATOM_POWERPLAY_INFO` formats (R5xx-R6xx era) with a fixed array of power modes; walk below.
- frev 4 and 5 (`ATOM_PPLIB_POWERPLAYTABLE` .. `5`, "PPLib"): header with `ucNumStates`, `ucStateEntrySize`, `ucClockInfoSize`,
  `ucNonClockSize` and offsets (relative to the table) of the state array, clock-info array and non-clock-info array, the thermal
  controller, platform caps, and (later revisions) offsets of extended tables. State i is at `state_array + i x ucStateEntrySize`: byte
  0 is the non-clock-info index (into the non-clock array, stride `ucNonClockSize`), bytes 1 .. ucStateEntrySize-1 are clock-info
  indices (into the clock array, stride `ucClockInfoSize`), one per DPM level. A state with no clock indices uses the default clocks.
- frev 6 (`StateArray`/`ClockInfoArray`/`NonClockInfoArray`): the state array has `ucNumEntries` variable-length states of
  `nonClockInfoIndex`, `ucNumDPMLevels`, then that many clock-info indices (2 + levels bytes each); the clock array has its own
  `ucEntrySize`; the non-clock array has fixed `ATOM_PPLIB_NONCLOCK_INFO` entries.
- Clock-info entries are chip-specific (`ATOM_PPLIB_R600_CLOCK_INFO`, `_RS780_`, `_EVERGREEN_`, `_SUMO_`, `_SI_`, `_CI_`, `_KV_`,
  `_CZ_`): engine and memory clocks are a u16 low part plus a u8 high part (`clock = low | high << 16`, 10 kHz), followed by voltages
  and flags.
- The first state is usually the default (boot) state; when a state has more than one clock mode the lowest is not usable with
  displays active.
- The extended header (`ATOM_PPLIB_EXTENDEDHEADER`) and the POWERPLAYTABLE3-5 offsets point to the fan table, clock/voltage dependency
  and limit tables, CAC leakage, phase shedding, VCE/UVD/SAMU/ACP clock tables, PowerTune, PPM and VQ budgeting tables, all with their
  own entry counts.
- If no state results from any format, radeon builds one default state from the FirmwareInfo default engine and memory clocks
  (section 7.6), with no voltage control and 16 PCIe lanes.

Pre-PPLib walk (frev 1, 2, 3). radeon selects the entry layout by **format** revision, while the header comments describe V2 as
frev 2 crev 1 and V3 as frev 2 crev 2. Which numbering shipped images use is not known (section 19). A native driver can tell V3
apart without trusting either: `ucSizeOfPowerModeEntry` is 22 for V3 and 21 for V1 and V2. V1 and V2 have the same size and can only
be told apart by revision. Follow radeon's format-revision rule for them, and reject an entry size that matches neither. All
structures are byte-packed:

| Off | Size | Field | Meaning |
|---|---|---|---|
| 0x00 | 4 | common header | |
| 0x04 | 1 | ucOverdriveThermalController | external thermal chip on I2C: 0 none, 1 LM63, 2 ADM1032, 3 ADM1030, 4 MAX6649 (named MUA6649 in the header), 5 LM64 (driven as an LM63), 6 F75375, 7 ASC7512 |
| 0x05 | 1 | ucOverdriveI2cLine | I2C line id of that chip (looked up in GPIO_I2C_Info, section 12.3) |
| 0x06 | 1 | ucOverdriveIntBitmap | 0x01 AUXWIN, 0x02 OVERDRIVE (not used by Linux) |
| 0x07 | 1 | ucOverdriveControllerAddress | 8-bit I2C address; the 7-bit address is this >> 1 |
| 0x08 | 1 | ucSizeOfPowerModeEntry | not used by Linux, which walks with the structure size below |
| 0x09 | 1 | ucNumOfPowerModeEntries | at most 8 (`ATOM_MAX_NUMBEROF_POWER_BLOCK`) are read |
| 0x0A | | asPowerPlayInfo[] | mode entries, lowest performance first |

Mode entry layouts (offsets within an entry):

| Field | V1 (frev 1), 21 bytes | V2 (frev 2), 21 bytes | V3 (frev 3), 22 bytes |
|---|---|---|---|
| ulMiscInfo | 0x00 u32 | 0x00 u32 | 0x00 u32 |
| ulMiscInfo2 | (reserved u32 at 0x04, and another at 0x08) | 0x04 u32 | 0x04 u32 |
| engine clock (10 kHz) | 0x0C u16 | 0x08 u32 | 0x08 u32 |
| memory clock (10 kHz) | 0x0E u16 | 0x0C u32 | 0x0C u32 |
| ucVoltageDropIndex | 0x10 | 0x10 | 0x10 |
| ucSelectedPanel_RefreshRate | 0x11 | 0x11 | 0x11 |
| ucMinTemperature, ucMaxTemperature | 0x12, 0x13 | 0x12, 0x13 | 0x12, 0x13 |
| ucNumPciELanes | 0x14 | 0x14 | 0x14 |
| ucVDDCI_VoltageDropIndex | | | 0x15 |

For each entry:

1. Skip it if the engine or the memory clock is 0.
2. Voltage: if misc has `ATOM_PM_MISCINFO_VOLTAGE_DROP_SUPPORT` (0x4) or `..._VOLTAGE_DROP_ACTIVE_HIGH` (0x8), the voltage is switched by
   a GPIO: `ucVoltageDropIndex` is a GPIO id looked up in GPIO_Pin_LUT (section 12.4), active high when 0x8 is set. Otherwise, if misc
   has `ATOM_PM_MISCINFO_PROGRAM_VOLTAGE` (0x80), `ucVoltageDropIndex` is a VDDC voltage id to program through SetVoltage; on V3 also,
   if misc2 has `ATOM_PM_MISCINFO2_VDDCI_DYNAMIC_VOLTAGE_EN` (0x20), `ucVDDCI_VoltageDropIndex` is a VDDCI voltage id. Otherwise the
   mode has no voltage control.
3. The mode starts as "single display only". Its type is then set by these tests in order, a later match overriding an earlier
   one: misc 0x40000 (POWER_SAVING_MODE) power-save; misc 0x1000 or 0x2000 (DC state entries) battery; misc 0x800 (LOAD_BALANCE_EN)
   balanced; misc 0x08000000 (3D_ACCELERATION_EN) performance, and the "single display only" restriction is dropped; misc2 0x1
   (SYSTEM_AC_LITE_MODE) balanced; misc 0x8000 (DRIVER_DEFAULT_MODE) default, which also makes it the default (boot) state.
4. If the first kept mode is not the default, it is marked usable only with no display active.
5. After the walk, if no mode was flagged as the default, the last kept mode becomes the default, its "single display only"
   restriction is dropped and its misc values are cleared.

Chip-specific use of these tables (DPM state selection, SMC programming) is in
[EvergreenNorthernIslands.Dpm.md](EvergreenNorthernIslands.Dpm.md), [SouthernSeaIslands.md](SouthernSeaIslands.md) and
[VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md). On atomfirmware images `powerplayinfo` holds the SMU PPTable
([FirmwarePspSmu.md](FirmwarePspSmu.md)).

### 15.5 Voltage

- SetVoltage (index 67): crev 2 with type `SET_VOLTAGE_GET_MAX_VOLTAGE` returns the maximum VDDC in `usVoltageLevel`; crev 3 with mode
  `ATOM_GET_VOLTAGE_LEVEL`, a voltage type and a voltage (leakage) id returns the real voltage for that id (used to translate leakage
  ids into millivolts). crev 1 has no query. atomfirmware: setvoltage 1.4 and getvoltageinfo.
- VoltageObjectInfo (master data 32) frev 3 crev 1: a sequence of variable-size voltage objects starting after the header (offset of
  `asVoltageObj[0]`), each beginning with type, mode and size (u16, bytes); walk while inside the table's `usStructureSize`. Objects
  are found by (voltage type, mode): GPIO LUT objects (`ATOM_GPIO_VOLTAGE_OBJECT_V3`: entry count, GPIO mask `ulGpioMaskVal`, phase
  delay, then `VOLTAGE_LUT_ENTRY_V2` entries of voltage id (u32 GPIO pattern) and voltage (mV)); SVID2 objects (`ucSVDGpioId`,
  `ucSVCGpioId`); I2C and phase-shedding objects. Linux rejects a GPIO LUT with more than 32 entries.
- atomfirmware: voltageobject_info 4.1 with `atom_i2c_voltage_object_v4`, `atom_gpio_voltage_object_v4`, `atom_svid2_voltage_object_v4`,
  `atom_merged_voltage_object_v4`.

### 15.6 Memory controller register table (VRAM_Info 2.1)

For dynamic memory reclocking on SI/CIK/VI the BIOS provides per-memory-module register values for clock ranges:

1. VRAM_Info frev 2 crev 1: if the module index (BIOS_SCRATCH_4 bits 23:16) is below `ucNumOfVRAMModule`, the MC register block is at
   `usMemClkPatchTblOffset` (relative to the table).
2. Block (`ATOM_INIT_REG_BLOCK`): `usRegIndexTblSize`, `usRegDataBlkSize`, then the index table of `ATOM_INIT_REG_INDEX_FORMAT`
   entries (register index u16, `ucPreRegDataLength`); the number of registers is index-table size / 3 - 1, ending early at an entry
   with the `ACCESS_PLACEHOLDER` bit (0x80). More than 32 registers (`VBIOS_MC_REGISTER_ARRAY_SIZE`) makes the table invalid.
3. Data blocks follow the index table, each `usRegDataBlkSize` bytes, until a u32 equal to `END_OF_REG_DATA_BLOCK` (0). The first u32
   of a block has the module id in bits 31:24 and the maximum memory clock of the range (10 kHz) in bits 23:0. Blocks for other modules
   are skipped. At most 20 ranges (`VBIOS_MAX_AC_TIMING_ENTRIES`) are kept for the module.
4. Register values start at the second u32 of the block. For each register, if the low nibble of its `ucPreRegDataLength` is 4
   (DATA_FROM_TABLE) the next u32 of the block is its value; if 0 (DATA_EQU_PREV) it repeats the previous register's value (ignored for
   the first register, which then keeps 0).
5. The walk must stop on the end marker: a table that has more than 20 ranges for the module, or that does not end with the marker,
   is invalid.

### 15.7 Fan, thermal and other

- legacy: the PPLib thermal controller entry (type, I2C line, address, fan parameters, min/max RPM, flags) tells the driver which
  internal or external thermal sensor/fan controller is fitted (layout `ATOM_PPLIB_THERMALCONTROLLER`; the type codes are in
  [AtomBios.PowerPlay.md](AtomBios.PowerPlay.md)).
- SpeedFanControl (index 57) is run after ASIC_Init on pre-R600 radeon.
- BIOS_SCRATCH_3 `ATOM_S3_ASIC_GUI_ENGINE_HUNG` is set while a hang is being recovered and cleared after the reset; the GPU must be
  re-posted (section 7.6) after a full ASIC reset that loses the memory controller state. amdgpu runs ASIC_Init on every device of
  the reset group after a full reset without testing the post state, and on resume only when the test of section 7.4 says so.
- ASIC_ProfilingInfo / asic_profiling_info: per-part voltage characterisation for the DPM code (section 15.8).

### 15.8 Per-part voltage data: ASIC_ProfilingInfo, efuses and EVV

These tables let the DPM code turn the "virtual" voltages of the PowerPlay tables into the voltage this particular die needs. Layouts
are in [AtomBios.DataTables.md](AtomBios.DataTables.md) (`ATOM_ASIC_PROFILING_INFO*`) and
[AtomBios.FirmwareTables.md](AtomBios.FirmwareTables.md) (`atom_asic_profiling_info_v4_*`).

**Virtual voltage ids.** A PowerPlay voltage value of 0xFF01-0xFF08 (`ATOM_VIRTUAL_VOLTAGE_ID0`-`7`) is not a voltage but a reference to
be resolved by one of the two methods below. Values below 0xFF01 are millivolts.

**Leakage bins (ASIC_ProfilingInfo 2.1; radeon CI/SI-era DPM, amdgpu powerplay smu7).**

1. Get the die's leakage id. radeon runs SetVoltage (crev 3 or 4) with `ucVoltageType` 0, `ucVoltageMode` = `ATOM_GET_LEAKAGE_ID`
   (8) and `usVoltageLevel` 0; the id is returned in `usVoltageLevel`. smu7 reads it from the efuses instead (below).
2. Read the 2.1 table (frev 2, crev 1; frev 1 has no bins). Header fields: `ucLeakageBinNum`, `usLeakageBinArrayOffset`, `ucElbVDDC_Num`,
   `usElbVDDC_IdArrayOffset`, `usElbVDDC_LevelArrayOffset`, `ucElbVDDCI_Num`, `usElbVDDCI_IdArrayOffset`, `usElbVDDCI_LevelArrayOffset`.
   Offsets are relative to the start of the table and point to arrays of u16.
3. For a virtual id V: find column i with `VDDC_Id[i] == V` (i < ucElbVDDC_Num). Then find the first bin j (j < ucLeakageBinNum) with
   leakage id <= `LeakageBin[j]`. The voltage is `VDDC_Level[j x ucElbVDDC_Num + i]` in mV. VDDCI works the same way with its own arrays.
4. No match leaves the voltage 0, and the caller keeps the virtual id unresolved (smu7 then discards that entry).

**EVV (electronic variable voltage; CI and later).** Run GetVoltageInfo (command index `GetVoltageInfo`) with input
`GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_2`: `ucVoltageType` VDDC, `ucVoltageMode` = `ATOM_GET_VOLTAGE_EVV_VOLTAGE` (9),
`usVoltageLevel` = the virtual id, `ulSCLKFreq` = the engine clock (10 kHz) of the dependency-table entry that carries that id. The
output overlays the input as `GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_2`: `usVoltageLevel` (mV), `usVoltageId` (VID for the
regulator), `usTDP_Current` (0.01 A), `usTDP_Power` (0.1 W). radeon uses only the voltage.

**Efuse reads (ReadEfuseValue command).**

| Format | Input | Output |
|---|---|---|
| legacy (`READ_EFUSE_VALUE_PARAMETER`) | `usEfuseIndex` = byte offset of the dword holding the first bit = (start bit / 32) x 4; `ucBitShift` = start bit mod 32; `ucBitLength` = end - start + 1 | `ulEfuseValue` overlays the input; the caller masks it to the bit length (all 32 bits when the length is 32) |
| atomfirmware 3.1 (`read_efuse_value_parameters_v3_1`) | `efuse_start_index` (u16), reserved u8, `bitslen` (u8) | `efusevalue` (u32) overlays the input |

A table failure means "value 0". smu7 bit ranges it reads include the leakage id, the EVV strap revision, ASIC revision bits 568-579,
bit 547 (powertune), the AVFS enable bits (Fiji) and the ring-oscillator strap (Polaris, VegaM); the exact bit numbers are chip
constants of the powerplay code (`smu7_hwmgr.c`, `polaris10_smumgr.c`, `fiji_smumgr.c`, `vegam_smumgr.c` and their headers).

**AVFS and voltage range.**

- `ATOM_ASIC_PROFILING_INFO_V3_3` (Tonga, Fiji): `ulMaxVddc` and `ulMinVddc` in 0.25 mV units.
- `_V3_6` (Polaris10/11/12, VegaM): `ulMaxVddc` and `ulMinVddc` in 0.01 mV units. It also carries the AVFS coefficients the SMU
  firmware takes unchanged: mean-n-sigma A0-A2, DC tolerance sigma, platform mean and sigma, GB VDROOP CKS-on/off a0-a2, GB fuse
  CKS-on/off m1, m2, b, the enable bytes, `usMaxVoltage_0_25mv`, `usPSM_Age_ComFactor` and `ucEnableApplyAVFS_CKS_OFF_Voltage`.
- `atom_asic_profiling_info_v4_1` (Vega10) and `_v4_2`: the same AVFS coefficient set, plus the display-to-GFX clock fits
  (dispclk/dcefclk/pixclk/phyclk to gfxclk m1, m2, b). 4.2 adds `maxvddc`/`minvddc` and the ACG coefficients. The driver copies them
  into the SMU's AVFS parameter block; their meaning is defined by the SMU firmware, not by the driver.

**SMU clock queries (getsmuclockinfo 3.1, atomfirmware).** Input `atom_get_smu_clock_info_parameters_v3_1`: `syspll_id`, `clk_id`,
`command`, `dfsdid` (0 = use the divider currently in the register). Commands: 0 `GET_CLOCK_FREQ` (needs `clk_id`), 1
`GET_PLLVCO_FREQ`, 2 `GET_PLLREFCLK_FREQ`. The output overlays the input; the frequency is in Hz (`smu_clock_freq_hz`; Vega10 powerplay
and smu11 divide by 10000 to get 10 kHz units), and DC reads `syspllvcofreq_10khz` for the VCO query. Clock ids: SMU9 SYSPLL0: 0
SMNCLK, 1 SOCCLK, 2 MP0CLK, 3 MP1CLK, 4 LCLK, 5 DCLK, 6 VCLK, 7 ECLK, 8 DCEFCLK, 10 DPREFCLK, 11 DISPCLK. SMU11 PLL ids: 0 SYSPLL0, 1-3
SYSPLL1_0-1_2, 4 SYSPLL2, 5 SYSPLL3_0, 6 SYSPLL3_1; SYSPLL0 clocks: 0 ECLK, 1 SOCCLK, 2 MP0CLK, 3 DCLK, 4 VCLK, 5 DCEFCLK; SYSPLL1_0: 0
UCLK_A; SYSPLL1_1: 0 UCLK_B; SYSPLL1_2: 0 FCLK; SYSPLL2: 0 GFXCLK; SYSPLL3_0: 0 WAFCLK, 1 DISPCLK, 2 DPREFCLK; SYSPLL3_1: 0 MP1CLK,
1 SMNCLK, 2 LCLK. SMU12 (APU) PLL ids: 0 SYSPLL0, 1 SYSPLL1, 2 SYSPLL2, 3 SYSPLL3_0, 4 SYSPLL3_1; SYSPLL0 clocks: 0 SMNCLK, 1 SOCCLK,
2 MP0CLK, 3 MP1CLK, 4 MP2CLK, 5 VCLK, 6 LCLK, 7 DCLK, 8 ACLK, 9 ISPCLK, 10 SHUBCLK; SYSPLL1: 0 DISPCLK, 1 DPPCLK, 2 DPREFCLK, 3 DCFCLK;
SYSPLL2: 0 pre-GFXCLK; SYSPLL3_0: 0 FCLK; SYSPLL3_1: 0 UMCCLK. The output dword is one union: `smu_clock_freq_hz`,
`syspllvcofreq_10khz` or `sysspllrefclk_10khz` by command.

**Engine and memory clock tables (atomfirmware).** setengineclock and setmemoryclock 2.1 take one dword: frequency (10 kHz) in bits
23:0 and a flag byte in bits 31:24. DynamicMemorySettings 2.1 (atomfirmware) is a union of two forms. The
memory form is a dword with mclk (10 kHz) in bits 23:0 and a command byte in bits 31:24, then a reserved dword. The engine form
(command `COMPUTE_ENGINE_PLL_PARAM` = 2; the other commands are 1 `COMPUTE_MEMORY_PLL_PARAM` and 3 `ADJUST_MC_SETTING_PARAM`) is a dword with sclk in bits 23:0 and the command byte, then mclk (10 kHz) and a reserved dword.
The legacy `DYNAMICE_MEMORY_SETTINGS_PARAMETER_V2_1` used by smu7 (`atomctrl_set_ac_timing_ai`) holds the clock with the flag
`ADJUST_MC_SETTING_PARAM` and the memory DPM level (`ucMclkDPMState`). The table then programs the MC timing registers for that
memory clock.

## 16. Quirks and workarounds

| Condition | Quirk |
|---|---|
| IIO writes | Both Linux interpreters look up the IIO program with `io_mode & 0xFF` (= 0x80 \| port) for register writes and `io_mode & 0x7F` (= port) for reads. This is correct: images carry a separate write program with START id 0x80 \| port, and AMD's parser looks it up the same way (section 8.6). Do not "fix" it by masking writes with 0x7F; that would run the read program for a write |
| PS bound check | The interpreter's PS index is a dword index but the bound passed in is the buffer size in bytes, so out-of-range PS indices up to 4x the structure size are not caught. CALL_TABLE subtracts ps_shift (dwords) from that byte count. Allocate PS buffers as the full `_PS_ALLOCATION` and bound-check in dwords |
| Workspace size | The header names the WS size in bytes, but the interpreters allocate that many dwords |
| Loop timeout | amdgpu aborts a table that keeps jumping to the same target for more than 20 s; radeon for more than 5 s |
| radeon interpreter | Same PS/WS/FB bound checks as amdgpu, but no nesting limit, no opcodes 122-126, and no check that the WS allocation succeeded; opcode 121 (DEBUG) does not consume its operand byte; its opcode table declares 123 entries but fills 122, so opcode 122 (CTB_DS) would call an empty entry and crash. AMD's own 2007 parser already defines 122 as CTB_DS, so images of the radeon era may contain it; no report of such a crash exists, but no image scan has been done (section 19). A native interpreter implements 122 for every chip |
| FB bound check | Both interpreters accept an FB index whose dword starts exactly at the end of the scratch area (`>` instead of `>=`), so one dword past the scratch buffer is reachable. Check `fb_base + idx*4 + 4 <= size` |
| Scratch area and AUX/I2C | The DP AUX and HW I2C helpers copy data into the FB scratch, run the table and copy the reply out. radeon holds one context-wide scratch lock across the whole sequence (and calls the table through a variant that does not take that lock again). amdgpu holds only the lock of the I2C/AUX channel plus the interpreter lock during the table call, so transactions on two different channels can interleave their scratch contents: channel A copies its request in, channel B copies its own request over it before A takes the interpreter lock, and A's table then sends B's request. Both channels' locks are different, so nothing in amdgpu stops this when two connectors do AUX or I2C at once (for example two DP monitors probed from different threads). Whether DRM's own serialisation makes it rare in practice was not studied; it is a race by construction. A native driver should take one lock around copy-in, execute and copy-out |
| RV730 ROM read | The SPLL bypass poll in the disabled-ROM sequence (section 7.1.3) has no timeout in Linux |
| AUX `ucHPD_ID` | 0-based (HPD1 = 0), unlike the "HPD index + 1" encodings of DIG encoder control 1.4 and transmitter control 1.5. Mixing them up selects the wrong pin |
| PLL/MC callbacks | amdgpu: PLL and MC operands read 0 and ignore writes. radeon: PLL works up to R580 and is a `BUG_ON` from R600 on; MC is forwarded to MC_IND_INDEX/DATA on RV515 and every later family. xf86-video-ati: MC reads 0 on R600+ discrete. Details and advice in section 6.1 |
| PCI/SYSIO port modes | Not implemented by Linux; accesses skipped, and Linux consumes one operand byte that the AMD parser does not define. AMD's parser performs PCI-configuration accesses on the GPU's own function. Section 6.1 |
| REPEAT, SAVE_REG, RESTORE_REG, BEEP | Linux logs them and continues; they consume no operand bytes. AMD's parser fails the table with "not implemented" (section 8.5.6) |
| DIGxEncoderControl 1.1 | amdgpu sets the DP 2.70 Gb/s config bit and then overwrites the config byte with the transmitter select, so the bit never reaches the table. radeon, which drives the DCE3 chips that use DIG1/DIG2EncoderControl 1.1, sets the transmitter and link select first and the rate bit last, so the bit does reach the table there. amdgpu's 1.1 branch is reached only if an SI-or-later image carried a 1.1 DIGxEncoderControl. If one did, the table would be told 1.62 Gb/s (rate bit clear) for a 2.70 Gb/s link; what the encoder then does is not known. A native driver sets the rate bit after the transmitter select, as radeon does |
| SetPixelClock 1.5 HDMI deep colour | The 10 bpc case must use the `PIXEL_CLOCK_V5_MISC_HDMI_32BPP` flag and the 12 bpc case `..._HDMI_30BPP`: the definitions in the header are swapped relative to their meaning |
| Fiji passthrough | Post the GPU when the SMC firmware version (dword 69 of `fiji_smc.bin`) is below 0x00160E00, or when that file cannot be read |
| NBIO 6.3.2 | ROM_OFFSET + 1 before the << 17 shift |
| Polaris10 boards | On device 0x67DF revision 0xC7 with subsystem 1002:0B37, 1043:04A8 or 1680:9480, amdgpu's golden-register setup writes two registers of an on-board I2C device through the HW I2C table (section 12.7): slave 0x10 (8-bit form), line id 0x96, register 0x1E = 0xDD, then register 0x1F = 0xD0. The source code does not name the device. The amd-gfx patch that added this was titled "fix power distribution issue for Polaris10 XT" (July 2016), which suggests that the device is part of the board's power delivery (a voltage regulator controller); its part number and the meaning of the two registers are not public (section 19) |
| vram_info module walk | amdgpu resets the module id to 0 only when it is greater than `vram_module_num`; an id equal to the count walks one module past the array (guard against it) |
| VFCT bus number | Compare with the bus number the firmware assigned (upstream bridge's secondary bus), not the OS-renumbered one |
| ATRM | Only for non-removable GPUs; 4 KB chunks; stops at the first short chunk |
| Image trust | The Linux table parsers do not check that offsets inside data tables stay within the image; a native driver must bound-check every offset, record walk and count read from the image |
| SS disable | Do not disable spread spectrum on a PLL another enabled CRTC uses: it can blank that display |
| Display engine clock defaults | FirmwareInfo default display clock below 539 MHz is raised to 600 MHz, 539-600 MHz to 625 MHz (DP needs it) |

## 17. Kernel-to-user interface

amdgpu:

- `DRM_IOCTL_AMDGPU_INFO` query `AMDGPU_INFO_VBIOS` (0x1B) with sub-queries: `AMDGPU_INFO_VBIOS_SIZE` (1) returns the image size (u32);
  `AMDGPU_INFO_VBIOS_IMAGE` (2) copies the image from a given offset; `AMDGPU_INFO_VBIOS_INFO` (3) returns `struct
  drm_amdgpu_info_vbios`: name[64], vbios_pn[64], version (u32, the FirmwareInfo revision), pad, vbios_ver_str[32], date[32].
- sysfs `vbios_version` (part number) and `vbios_build` (build number, hidden when empty).

radeon has no VBIOS ioctl or info query (its uapi header defines none); the image is reachable only through the generic PCI ROM
interface.

## 18. Implementation checklist

1. **Fetch**: implement the sources of section 7.1 in order for the platform (UEFI: VFCT first on APUs; discrete: ROM BAR / platform
   ROM, then the ROM port). Test: the image validates, the length matches byte 2 x 512, and the strings of section 7.7 match what the
   vendor tool or Linux reports.
2. **Parse**: ROM header, master tables, (frev, crev) of every table, IIO index. Fuzz the parser with truncated and bit-flipped
   images: every offset must be bounds-checked.
3. **Interpreter**: implement section 8.5 exactly, including the alignment merge, SWITCH, the WS specials, CALL_TABLE with the PS
   window, the nesting limit and the loop watchdog. Test against recorded traces: run a table under Linux with ATOM debugging enabled
   and compare every register access, or unit-test each opcode with synthetic tables.
4. **Scratch registers and FB scratch** (section 7.5), post detection (7.4), ASIC_Init (7.6). Test: after ASIC_Init on an un-posted
   secondary GPU, BIOS_SCRATCH_7 bit 9 is set and CONFIG_MEMSIZE is valid.
5. **Data tables** needed by the chip driver: FirmwareInfo / firmware_info (clocks), VRAM/umc info, GFX info, voltage objects,
   PowerPlay (legacy DPM) or the SMU PPTable (atomfirmware).
6. **Display**: object table and GPIO/I2C/HPD (12.2-12.5), bit-banged DDC for EDID, then the CRTC, PLL and encoder/transmitter tables
   in the order of 12.9-12.11. Bring up VGA/DVI first, then HDMI, then DP (AUX 12.6, training 12.8), eDP last (panel power).
7. **Power**: clock dividers, spread spectrum, voltage queries, MC register tables, as the chip DPM code needs them.
8. **Suspend/resume and reset**: on resume run the post-detection test of section 7.4 again and run ASIC_Init when it says the GPU
   is not posted; after a full ASIC reset run ASIC_Init unconditionally (amdgpu does both, always with memflag 0). Restore the BIOS
   scratch registers (radeon saves and restores all eight around suspend). Test: suspend to RAM and resume with a display attached,
   and a forced GPU reset, on both a legacy and an atomfirmware chip.

## 19. Open gaps

Each entry says what is unknown, what was searched, and the experiment that would settle it. "Image scan" means a script that walks
every command table of a set of images with the decoder of section 8.5 (bytecode is data, so this needs no hardware). The script only
decodes and counts opcodes; it never executes them. Sources for images: `linux-firmware` has none for discrete GPUs; images can be
read from cards (sysfs `rom`) or VFCT, or taken from a public ROM collection.

Each entry carries its class in brackets: *no public source* (no public document or driver answers it; an image scan or trace would),
*hardware internal, not needed by a driver* (the document already gives everything a driver does with it), or *needs hardware test*
(a source documents the behaviour, but only a run on hardware can confirm it).

- **Opcodes with no defined behaviour.** *[no public source]* REPEAT (83), SAVE_REG (100) and RESTORE_REG (101) are rejected by AMD's own parser and skipped
  by Linux (section 8.5.6). No source defines their operands or meaning. Searched: Linux, xf86-video-ati 6.14.6 (AMD parser),
  atombios.h comments. Settles it: an image scan for these opcodes. If none occurs, the question is moot; if one does, the BIOS-side
  (x86 option ROM) interpreter's behaviour would have to be traced under an x86 emulator executing the option ROM's own interpreter.
- **PCI-port and system-I/O modes in shipped images.** *[no public source]* Section 6.1 gives AMD's definition, but no host driver ever executed them, and
  Linux and the AMD parser disagree on the opcode length (section 8.5.6). Unknown: whether any shipped table uses SET_PCI_PORT /
  SET_SYSIO_PORT. Settles it: an image scan; for any hit, run the table on the card under Linux with ATOM debugging and compare.
- **PLL and MC operand spaces on R600 and later.** *[no public source]* radeon would crash on a PLL operand from R600 on, and radeon and amdgpu disagree on
  MC (section 6.1). Unknown: whether R6xx-NI images use the MC operand space, and whether SI-and-later images use either. Settles it:
  an image scan by chip family, counting source and destination operands whose operand-space code is 6 (PLL) or 7 (MC) (section 8.5).
- **Opcode 122 (CTB_DS) on radeon-era chips.** *[no public source]* radeon's table has no handler for 122 (section 16). AMD's 2007 parser already defines
  it, so pre-SI images may contain it. Settles it: an image scan of R6xx-CIK images.
- **Inside the command tables.** *[hardware internal, not needed by a driver: a driver runs the tables through the interpreter and never needs to know what they program]* Which registers each table programs is not documented anywhere: the tables are opaque vendor bytecode.
  This document describes their parameters and the interpreter. Settles it: an interpreter trace (every REG, PLL, MC and IIO access)
  per table and chip family, which a native driver's interpreter can log.
- **SupportedDevicesInfo versus object table order.** *[no public source]* radeon prefers SupportedDevicesInfo, xf86-video-ati prefers the object table
  (section 12.2). Unknown: which images carry both tables, and whether they describe the same outputs. Settles it: parse both tables
  from a set of R5xx-R7xx images and compare the connector lists.
- **SupportedDevicesInfo frev 2 crev 1 entry count** *[no public source; a driver avoids the question by taking the count from the table size]* (section 12.2.1). Whether crev 1 tables have 10 or 16 entries is inferred from
  radeon's code, not stated. Settles it: the table sizes of real images.
- **Pre-PPLib PowerPlay V1/V2 numbering** *[no public source]* (section 15.4). Whether images number the mode layouts by format revision (radeon) or by
  content revision (header comment). Searched: Linux radeon, the amdgpu and radeon headers, xf86-video-ati 6.14.6, which has no
  PowerPlay parser. Settles it: the headers and `ucSizeOfPowerModeEntry` of R5xx/R6xx images; V1 and V2 differ in the engine-clock
  field width (u16 at 0x0C versus u32 at 0x08), so the decoded clocks show which layout is right.
- **AUX `ucHPD_ID` out of range** *[hardware internal, not needed by a driver: every driver passes only 0-5]* (section 12.6). What the table does with a value above 5, or with a pin that is not wired, is not
  stated anywhere. Settles it: run ProcessAuxChannelTransaction on a DCE4+ card with values 0-7 and a fixed AUX channel and compare
  the reply status and the HPD registers.
- **firmware_info 3.5 bytes 0x08 and 0x0C.** *[no public source]* Named `bootup_clk_reserved[2]`; DC reads no boot clocks from 3.5; amdgpu still passes
  them to ASIC_Init 2.1 (section 7.6). Unknown: whether 3.5 images fill them and whether the table reads them. Searched: atomfirmware.h,
  amdgpu, DC. Settles it: dump the dwords from 3.5 images (they are data, no execution needed), and an interpreter trace of ASIC_Init
  showing whether PS[0]/PS[1] are read.
- **SupportedDevicesInfo device index 6: TV2 or DFP6** *[no public source]* (section 12.2.1). The current header names bit 6 DFP6,
  the older names (still in radeon's header) TV2, and radeon's walk handles it as TV2. Which meaning any image uses is not stated.
  Searched: Linux radeon, xf86-video-ati 6.14.6 (which treats index 6 like any other device). Settles it: decode SupportedDevicesInfo
  of R4xx-R7xx images and look at the connector-type nibble of any entry with bit 6 set.
- **The Polaris10 board I2C device** *[hardware internal, not needed by a driver: the two writes are fully specified in section 16; only the chip's identity is unknown]* (section 16). Only the patch title ("fix power distribution issue for Polaris10 XT") is known.
  Its part number and register meanings are not public. Searched: Linux, the amd-gfx archive (fetch refused, twice), web mirrors of the
  commit (unreachable); the search summaries add only that a later revision named the helper after "power distribution" registers. Settles it:
  board inspection of a matching card (the chip at 7-bit address 0x08 on the bus with line id 0x96), or the patch's mail text.
- **NV, SOC15 and SOC21 disabled-ROM reads.** *[no public source]* Linux has no sequence for reading a disabled ROM on these chips, and APUs cannot use the
  SMUIO ROM port; no other source was found. Settles it: none from software; the platform must supply the image (VFCT or ACPI). A hardware experiment would be to read the ROM through the PCI ROM BAR with the
  display engine disabled and see whether the bridge returns the image.

### Needs a hardware test *[needs hardware test]*

These are documented by a source, but the source is a comment, an inference or code that never ran:

- `ucDelay` of ProcessAuxChannelTransaction is in 10 us steps (xf86-video-ati comment, section 12.6). Test: a long AUX defer from a
  sink, measured with delay 0 and 10.
- `ucI2CSpeed` is in kHz (inferred from radeon's I2C engine code, section 12.7). Test: scope the DDC clock with values 50 and 100.
- The PCI-port semantics of section 6.1 (dword index, width from the alignment) come from AMD's parser, whose host build could not
  run them. Test: only possible if an image scan finds a table that uses them.
- The amdgpu FB scratch race (section 16) follows from the locking; it was not reproduced. Test: AUX reads on two DP connectors in
  parallel threads, checking each reply against the DPCD.
- The DIGxEncoderControl 1.1 rate-bit loss in amdgpu (section 16) matters only if an SI-or-later image carries revision 1.1. Test: an
  image scan of DIGxEncoderControl revisions.
- Nothing in this document has been checked against real hardware.
