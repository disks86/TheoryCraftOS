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
| PLL | PLL operand, u8 index | read returns 0, write does nothing | chip PLL indirect space (`pll_rreg`/`pll_wreg`) |
| MC | MC operand, u8 index | read returns 0, write does nothing | chip MC indirect space (`mc_rreg`/`mc_wreg`) |

A write to MMIO dword index 0 (the MM_INDEX register on the chips that have it) is performed with the value shifted left by 2: the
bytecode stores a dword index there, and the hardware wants a byte address.

The PCI-configuration and system-I/O port spaces (SET_PCI_PORT, SET_SYSIO_PORT) are not implemented by either Linux interpreter: a
register access in those modes is skipped (reads return 0). Images that rely on them will misbehave (unverified whether any shipped
image does).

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
| 56 | SET_PCI_PORT | u8 | io_mode = PCI (accesses then skipped) |
| 57 | SET_SYSIO_PORT | u8 | io_mode = SYSIO (accesses then skipped) |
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
| 83 | REPEAT | (none consumed) | not implemented by Linux (logged, no operand consumed) |
| 84-89 | CLEAR | attr, dst | dst = 0 in the destination alignment; same attribute rule as SHIFT_LEFT |
| 90 | NOP | | |
| 91 | EOT | | end of table |
| 92-97 | MASK | attr, dst, mask immediate, src | dst = (dst & mask) \| src. The mask is an immediate sized by the source alignment (4, 2 or 1 bytes), not masked or shifted |
| 98 | POST_CARD | u8 | POST code output; no effect |
| 99 | BEEP | | no effect (logged) |
| 100 | SAVE_REG | (none consumed) | not implemented by Linux |
| 101 | RESTORE_REG | (none consumed) | not implemented by Linux |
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
| 127-255 | | | end execution |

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

The interpreter selects program `io_mode & 0x7F` for reads but `io_mode & 0xFF` for writes (both Linux copies); since io_mode is
always 0x80 | port, a write looks up entry 0x80 + port of the 256-entry index instead of entry `port` (section 16). A native
interpreter should use `port & 0x7F` for both (unverified whether shipping images depend on either behaviour).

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

Older images without a usable object table (crev < 2) describe outputs through SupportedDevicesInfo; radeon handles that with its own
per-device-bit table (unverified detail, not covered here).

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
   `ucDelay` = delay / 10 (unit unverified), `ucHPD_ID` = the 0-based HPD pin number (0 = HPD1 ... 5 = HPD6, as the header
   documents; not the "+1" encoding of section 12.4). radeon fills `ucHPD_ID` only on DCE4 and later and uses the V1 layout (no
   `ucHPD_ID`, byte 7 reserved) on older chips. What a table does with an HPD value it does not expect is unverified.
4. Execute. `ucReplyStatus`: 1 = timeout, 2 = "flags not zero" (error), 3 = error; otherwise its bits 7:4 are the AUX reply code
   (ACK/NACK/DEFER for native and I2C-over-AUX). `ucDataOutLen` (same offset in the V1 layout) is the number of reply bytes, which are
   at FB scratch byte offset 20.

amdgpu always passes a delay of 0. Requests longer than 16 bytes are not allowed.

### 12.7 Hardware I2C through ProcessI2cChannelTransaction

Command 54, `PROCESS_I2C_CHANNEL_TRANSACTION_PS_ALLOCATION`:

| Field | Value |
|---|---|
| ucI2CSpeed | 50 (presumably kHz; unit unverified) |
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
| SetCRTC_Timing (39) | full timing | older path, not used by amdgpu (unverified for radeon) |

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

## 13. Video and other engines

The legacy images carry MultimediaCapabilityInfo/MultimediaConfigInfo (master data 1 and 2) and TV tables; atomfirmware images carry
multimedia_info 2.1 (UVD/VCE harvesting hints, unverified) and camera tables for some APUs. None of these are used by the Linux
drivers beyond what is described elsewhere here; their layouts are in the companion files.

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
LVDS (`usDVISSPercentage`/`usDVISSpreadRateIn10Hz`, `usHDMISS...`, `usLvdsSS...`; non-zero values replace the table values). PPLL_SS_Info
(master data 18) holds older per-id PPLL spread-spectrum entries (used by older radeon display code; unverified, not covered).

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

Pre-PPLib walk (frev 1, 2, 3; radeon selects the entry layout by **format** revision, although the header comments describe V2 as
frev 2 crev 1 and V3 as frev 2 crev 2; unverified which images use which numbering). All structures are byte-packed:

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
- ASIC_ProfilingInfo / asic_profiling_info 4.1/4.2: per-part voltage/leakage characterisation data for the chip DPM code (meaning
  of the fields unverified; not covered).

## 16. Quirks and workarounds

| Condition | Quirk |
|---|---|
| IIO writes | Both Linux interpreters look up the IIO program with `io_mode & 0xFF` for register writes but `io_mode & 0x7F` for reads. io_mode is 0x80 \| port, so writes use index entry 0x80 + port. A native interpreter should mask with 0x7F for both (unverified which behaviour images need; IIO writes may effectively be dropped on Linux) |
| PS bound check | The interpreter's PS index is a dword index but the bound passed in is the buffer size in bytes, so out-of-range PS indices up to 4x the structure size are not caught. CALL_TABLE subtracts ps_shift (dwords) from that byte count. Allocate PS buffers as the full `_PS_ALLOCATION` and bound-check in dwords |
| Workspace size | The header names the WS size in bytes, but the interpreters allocate that many dwords |
| Loop timeout | amdgpu aborts a table that keeps jumping to the same target for more than 20 s; radeon for more than 5 s |
| radeon interpreter | Same PS/WS/FB bound checks as amdgpu, but no nesting limit, no opcodes 122-126, and no check that the WS allocation succeeded; opcode 121 (DEBUG) does not consume its operand byte; its opcode table declares 123 entries but fills 122, so opcode 122 would call an empty entry (unverified whether any image uses 122 on radeon-era chips) |
| FB bound check | Both interpreters accept an FB index whose dword starts exactly at the end of the scratch area (`>` instead of `>=`), so one dword past the scratch buffer is reachable. Check `fb_base + idx*4 + 4 <= size` |
| Scratch area and AUX/I2C | The DP AUX and HW I2C helpers copy data into the FB scratch, run the table and copy the reply out. radeon holds one context-wide scratch lock across the whole sequence (and calls the table through a variant that does not take that lock again). amdgpu holds only the lock of the I2C/AUX channel plus the interpreter lock during the table call, so transactions on two different channels could interleave their scratch contents (unverified whether this is reachable in practice). A native driver should take one lock around copy-in, execute and copy-out |
| RV730 ROM read | The SPLL bypass poll in the disabled-ROM sequence (section 7.1.3) has no timeout in Linux |
| AUX `ucHPD_ID` | 0-based (HPD1 = 0), unlike the "HPD index + 1" encodings of DIG encoder control 1.4 and transmitter control 1.5. Mixing them up selects the wrong pin |
| amdgpu PLL/MC callbacks | PLL and MC operands read 0 and ignore writes on amdgpu (the SI+ images reach those spaces through IIO or MMIO instead, unverified) |
| PCI/SYSIO port modes | Not implemented; accesses skipped |
| REPEAT, SAVE_REG, RESTORE_REG | Not implemented; they consume no operand bytes |
| DIGxEncoderControl 1.1 | The DP 2.70 Gb/s config bit is set and then the config byte is overwritten with the transmitter select, so it never reaches the table (Linux behaviour; DCE3.0 era chips, unverified impact) |
| SetPixelClock 1.5 HDMI deep colour | The 10 bpc case must use the `PIXEL_CLOCK_V5_MISC_HDMI_32BPP` flag and the 12 bpc case `..._HDMI_30BPP`: the definitions in the header are swapped relative to their meaning |
| Fiji passthrough | Post the GPU when the SMC firmware version (dword 69 of `fiji_smc.bin`) is below 0x00160E00, or when that file cannot be read |
| NBIO 6.3.2 | ROM_OFFSET + 1 before the << 17 shift |
| Polaris10 boards | On device 0x67DF revision 0xC7 with subsystem 1002:0B37, 1043:04A8 or 1680:9480, amdgpu's golden-register setup writes two registers of an on-board I2C device through the HW I2C table (section 12.7): slave 0x10 (8-bit form), line id 0x96, register 0x1E = 0xDD, then register 0x1F = 0xD0. What the device is, is not stated in the source (unverified) |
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

- PCI-configuration and system-I/O port modes (SET_PCI_PORT, SET_SYSIO_PORT) and the REPEAT, SAVE_REG and RESTORE_REG opcodes are not
  implemented in the reference interpreters; their semantics are unknown.
- The IIO write-index quirk (section 16): which behaviour shipping images rely on is unverified.
- Whether any image uses opcodes 122-126 on chips handled by radeon is unverified.
- What amdgpu-era images expect from the PLL and MC operand spaces (amdgpu answers 0) is unverified.
- The internal behaviour of each command table (which registers it programs) is not documented: the tables are opaque firmware.
- SupportedDevicesInfo-based output discovery, TV/component tables, multimedia tables and the radeon-specific connector quirks and
  TV/LCD parsing of `radeon_atombios.c` are not covered.
- Pre-PPLib PowerPlay: whether images number the V2/V3 mode layouts by format revision (as radeon reads them) or by content revision
  (as the header comments say) is unverified.
- Only the object-path, I2C and HPD parts of DC's atomfirmware display walk (section 12.5) were read; DC's use of `dce_info`,
  `lcd_info`, connector capability records and the integrated-system PHY tuning tables is not covered here (see
  [DisplayCore.md](DisplayCore.md)).
- `ucHPD_ID` of the AUX table: the 0-based encoding is taken from the header and the drivers; what a table does with a wrong value is
  unverified. The `ucDelay` unit and the HW I2C speed unit are unverified.
- firmware_info 3.5 marks the dwords at 0x08/0x0C reserved, but amdgpu still passes them to ASIC_Init; whether 3.5 images fill them is
  unverified.
- amdgpu does not serialise the FB scratch across AUX/I2C channels (section 16); whether that can corrupt a transaction is unverified.
- The device written by the Polaris10 board I2C quirk is not identified.
- The atomfirmware command tables used only by DC (dig_encoder 1.5 stream setup details, external encoder 2.4, memory training,
  efuse reads) are listed with their layouts but their call protocols are not described.
- NV, SOC15 and SOC21 chips have no disabled-ROM read sequence in Linux; APUs cannot use the SMUIO ROM port.
- The marketing-name and first-chip boundaries in section 1.1 (which R4xx/R5xx boards carry ATOM images) are unverified.
- The meaning of the multimedia_info table on atomfirmware images is unverified.
- Nothing in this document has been checked against real hardware.
