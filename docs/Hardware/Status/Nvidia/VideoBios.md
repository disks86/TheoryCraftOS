# NVIDIA video BIOS: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios` (manifest `Driver.unit`, name `NvVbios`, namespace
`hardware::nv_vbios`) is a **library unit**: it has no `register` line and binds to no device. The VBIOS is not a device but a ROM image
that the NVIDIA family units (wave 2: NV30NV40, NV50Tesla, NVC0Fermi, NVE0Kepler, MaxwellPascal, TuringAndLater) and the wave 1 units
DisplayEvo, Falcon and GspRm read; they copy the image and hand the unit a view of it (and, for the parts that touch the GPU, an
`IRegisterSpace` over BAR0 and an `ITimeSource`). It is built for every kernel image (`arch: all`): discrete NVIDIA GPUs sit on PCIe on
every architecture, and the unit is integer-only (no floating point, so it is valid for the AArch64 `-mgeneral-regs-only` kernel). It is
written from [docs/Hardware/Nvidia/VideoBios.md](../../Nvidia/VideoBios.md) and its companions `VideoBios.InitOpcodes.md`,
`VideoBios.PerfTables.md` and `VideoBios.DevinitSpec.md`. **It has never run on hardware and has never read a real VBIOS dump**: every
parser is checked against synthetic images built by the tests from the document's layouts.

Implementation pass 4 is finished, and every checklist item is done or recorded as an open gap with its cause. Done: sections A (image,
directories, tokens, init table), B (shadowing: PROM, PRAMIN, ACPI, PCI ROM and platform copies, scoring and choice), C (the DCB and every
table it points to, the quirk list, MXM), D (GPIO registers, GPIO reset, bit-banged I2C, hot-plug and power GPIOs), E (the init script
interpreter: every opcode of the specification's set), F (PLL limits, algorithms and programming), G (IED, DP and DAC load tables), H
(legacy flat panels, LVDS and TMDS), I (initialization, with the boot-script sequence and the IED script 0 run), J (falcon applications,
PMU devinit, FWSEC), K (the performance, power and thermal tables, P-state building and the memory tables) and L (engine fuses, suspend
rule).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 6 Reading the ROM image, image chain, relocation, checksum | `NvVbiosRom.hpp/.cpp` | `NvVbiosRomTest` | complete against synthetic images |
| 6 BIT directory, 3 BMP structure, 1 version | `NvVbiosDirectory.hpp/.cpp` | `NvVbiosRomTest` | complete against synthetic images |
| 6 Tokens ('i', 'A', 'C', 'D', 'L', 'T', 'U', 'd', 'p', 'x'), init tables, embedded EDID | `NvVbiosTokens.hpp/.cpp` | `NvVbiosTokensTest` | complete against synthetic images |
| PerfTables 1 - 12 (perf, voltage, vmap, thermal, fan, cstep, boost, vpstate, power budget, iccsense, P0260) | `NvVbiosPerf.hpp/.cpp`, `NvVbiosPower.hpp/.cpp` | `NvVbiosPerfTest` | complete against synthetic tables |
| 6 DCB header and outputs (1.5 - 4.1), merge, hasht/hashm, connector table, made-up connectors, quirks (16) | `NvVbiosDcb.hpp/.cpp` | `NvVbiosDcbTest` | complete against synthetic images |
| 6 GPIO, XPIO, CCB (I2C), external device, spread spectrum, HDTV, switched-output tables | `NvVbiosDcbTables.hpp/.cpp` | `NvVbiosDcbTest` | complete against synthetic images |
| 6 MXM: SOR/DDC maps, built-in maps, SIS parse and fetch, DCB sanitising | `NvVbiosMxm.hpp/.cpp` | `NvVbiosMxmTest` | complete against synthetic images; platform sources through `NvVbiosMxmPlatform` |
| 6 GPIO registers per generation, GPIO reset, hot-plug and power-missing functions | `NvVbiosGpio.hpp/.cpp` | `NvVbiosGpioTest` | complete on `RegisterModel` |
| 6 Bit-bang I2C (NV04 CRTC, NV4E, NV50, GF119+), 14 timing | `NvVbiosI2c.hpp/.cpp` | `NvVbiosGpioTest` (with `tests/FakeNvVbiosI2c.hpp`) | complete on `RegisterModel` with an open-drain device model |
| 12 PLL limits table, algorithms, pll_set programming | `NvVbiosPll.hpp/.cpp` | `NvVbiosPllTest` | complete on synthetic tables and `RegisterModel`; NV04 - NV4x two-stage register sequences belong to NV30NV40.md |
| chip ranges used by the rules below | `NvVbiosChip.hpp` | (all) | one place for every chipset-range predicate |
| 5/6 shadowing: PROM window (IFR v1 - v3), PRAMIN, ACPI fast/slow, PCI ROM and platform copies, scoring and choice | `NvVbiosShadow.hpp/.cpp` | `NvVbiosShadowTest` (with `tests/FakeNvVbiosBar0.hpp`) | complete on a BAR0 model with flash and VRAM windows |
| 7 VGA ports (PCIO/PVIO per head, mono remap), extended lock, NV11 owner rules, CR57/CR58 scratch | `NvVbiosVga.hpp/.cpp` | `NvVbiosBootTest` | complete on a BAR0 model with VGA index/data register files |
| 7/13/15 engine fuses, display presence, posted test, pre-init, resume rule, GFW wait, NV17 HWSQ, NV04 - NV20 memory sizing | `NvVbiosBoot.hpp/.cpp` | `NvVbiosBootTest` | complete on a BAR0 model and a framebuffer model that wraps or drops accesses |
| 12 IED, DP (0x20 - 0x42), SOR protocol registers, DP script order and drive levels, DAC load | `NvVbiosDisplayTables.hpp/.cpp` | `NvVbiosDisplayTablesTest` | complete against synthetic tables |
| 11/12/14 flat-panel strap, FP modes, LVDS (0x0a/0x30/0x40) and its operation sequence, TMDS, made-up outputs | `NvVbiosPanel.hpp/.cpp` | `NvVbiosPanelTest` | complete; scripts run through `INvVbiosScriptRunner`, which `NvVbiosScriptInterpreter` implements |
| 7/8 falcon application table, PMU apps and devinit on the PMU, FWSEC v2/v3 layout, signature, DMEM image, post-run checks | `NvVbiosFirmware.hpp/.cpp` | `NvVbiosFirmwareTest` | complete on a PMU model with DMEM; running FWSEC belongs to Falcon.md/GspRm.md |
| PerfTables 13: BIT 'M', ramcfg rule, M0203, M0205/M0209, GK104 training upload, rammap 0x10/0x11, perf 0x3x ramcfg, GK104 rammap scripts, timing 0x10/0x20 | `NvVbiosMemory.hpp/.cpp` | `NvVbiosMemoryTest` | complete against synthetic tables and `RegisterModel` |
| PerfTables 14: P-states (perf 0x40 + boost clamp of the core domains), clock states (cstep + vmap reachability), vpstate graphics limits | `NvVbiosPstate.hpp/.cpp` | `NvVbiosPstateTest` | complete against synthetic tables |
| InitOpcodes / DevinitSpec: opcode table (generated), interpreter (flags, modifiers, VGA, I2C, AUX, data buffer, XMEMSEL, PLL, GPIO, PMU), boot scripts, IED script 0 after a POST | `generate_opcodes.py`, `NvVbiosInitOpcodes.generated.hpp`, `NvVbiosScript.hpp/.cpp` | `NvVbiosScriptTest` | complete on a BAR0 model with VGA register files and a recording I2C/AUX host |
| concurrency (contract 7.3): six threads share one image; ROM chain, BIT, DCB, shadow scoring and a script run each | (all, no shared state) | `NvVbiosThreadsTest` (real threads; also clean under `-fsanitize=thread`) | complete |
| everything else | | | see the checklist |

The unit is the document's parser and decision logic, written to be independent of the pre-existing `Nvkm/NvBios*` code (see "Gap list
against the existing code" for why). It allocates nothing: every parser works on a `ConstByteView` of the image that the caller owns and
fills fixed-size result structures. It keeps no shared mutable state (no statics, no caches), so any number of threads may use it at
once as long as each has its own interpreter, register space and result buffers. The callback interfaces (`INvVbiosRomSource`,
`INvVbiosAcpiRom`, `INvVbiosScriptHost`, `INvVbiosScriptRunner`, `INvVbiosScriptCall`, `INvVbiosFalconControl`,
`INvVbiosFramebuffer`) have protected non-virtual destructors, so no deleting destructor (and no `operator delete`) is emitted.

## Gap list against the existing code

Contract row: "EXISTING: NVIDIA/Nvkm/NvBios, NvBiosTables, NvBiosDp, NvInitScript, NvDevinit, NvPll, NvBoardInitHooks, NvGpio". What the
existing code already does, and what the document has beyond it:

| Area | Existing (`Nvkm/`) | Beyond it (the unit's work) |
|---|---|---|
| Shadowing | `NvBiosShadow::fetch`: PRAMIN, PROM (IFR), ACPI fast/slow, PCI ROM BAR, legacy shadow; nouveau's scoring | OpenFirmware source (not on these machines); kept as is, the unit takes the copied image |
| Image chain, relocation | `NvBios` constructor, `rd08/16/32` with nvbios_addr | 1 MiB scan limit, 512-byte alignment of the next image, NPDE override of the last flag; arch-independent copy in the unit (below) |
| BIT | `NvBios::bit_entry`: 6-byte tokens from +12, no checksum | header checksum, 8-byte tokens (u32 offset), NOP tokens (offset 0, id 'N'), header size, the 512-byte search for prefixed ROM files |
| BMP | offset and version only | checksum, version validity, usable length per version, every field with its "absent" rule, defaults, embedded EDID, NV17 HWSQ block |
| Version | 'i' bytes | patch byte, BMP fall-back order |
| DCB | 2.x - 4.1 outputs, 1.5 header only, I2C, GPIO, connectors | DCB 1.5 entries and the merge below 2.1, header flags and the other header pointers, full word-1 decode (TV, TMDS slave, DFP fields), DCB 2.2 GPIO pointer and fixed TV-DAC GPIO, made-up connectors, the quirk list, GPIO 4.1 full fields, CCB 4.0/4.1 decode, extdev, XPIO, spread spectrum, HDTV, switched outputs, MXM |
| Init scripts | `NvInitScript`: nouveau's opcode set with nouveau's behaviour | the specification's behaviour where nouveau deviates (MACRO index table, CONDITION_TIME units, I2C_CONDITION address shift and failed read, condition flag saved across SUB, GENERIC_CONDITION ids 5 - 7 and the size rule, bus 0xfe, head 0 for head-less INIT_IO, the 0x5a reading), and the 143-opcode specification set (data buffer, XMEMSEL, PLLID, flow control, DPCD, GPIO include, ...) |
| Display tables | `NvBiosDp`: IED and DP lookups (nouveau's match rule) | the specification's match at POST (any shared bit), the strictly-lower clock-compare rule, DP 4.2 header fields, drive-level index and clamping, the DP script order, TPS3/TPS4 gating, DAC load-detect tables |
| Devinit | `NvDevinit`: posted test, NV50+ scripts, PMU devinit, GFW wait; pre-NV50 refused | NV04 - NV4x pre-init, VGA owner (NV11), CRTC lock/unlock, BMP-era memory sizing (NV04, NV05, NV10, NV20), IED script 0 link fix |
| PLL | limits, nv04/gt215 algorithms, pll_set | the C51 reference-clock quirk and BMP VCO fall-back (to verify against `NvPll.cpp`), version 0x20 field-order disagreement recorded |
| Legacy panels | none | flat-panel strap, FP mode table, LVDS table and operation sequence, TMDS table, no-DCB made-up outputs |
| Firmware | `find_pmu_app` (PMU devinit) | open RM table header, FWSEC selection (0x05/0x45/0x85, debug fuse), descriptor v2/v3, signature choice, interface table, DMEM mapper, FRTS/SB command buffers, post-run checks |
| Perf companion | none | every table of VideoBios.PerfTables.md and its use rules |
| Engines | none | the engine-disable fuse table (section 13), power-missing GPIO check |

Why the unit does not build on `nv::NvBios`: the `Nvkm` sources are compiled into the x86-64 image only, while this unit is `arch: all`;
and `NvBios`'s BIT walk differs from the document (no checksum, no 8-byte tokens). The unit therefore carries its own small,
bounds-checked reader (`NvVbiosRom`), and the integration request R1 asks to move the `Nvkm` callers onto it.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented and tested by a host
test, `[ ]` = not done yet, `[gap]` = cannot be done, with the cause under "Open gaps".

### A. Image and directories (sections 1, 6; checklist 1, 3)

- [x] A1 bounds-checked little-endian reads over the image; raw and relocated forms (relocation only when a type 0xE0 image exists)
- [x] A2 image chain: signatures 0xAA55/0xBB77/0x4E56, PCIR/RGIS/NPDS, PCIR fields, NPDE (16-byte aligned, length and last flag
      override), type 0x70 always last, next image aligned to 512, 1 MiB stop; image0 size, first 0xE0 image, FWSEC section length
- [x] A3 8-bit checksum of a PC-AT image; the expansion ROM search at 512-byte boundaries for files with data in front
- [x] A4 BIT: signature, BCD version, header size, token size 6 or 8, token count, header checksum; token walk with NOP tokens
      (offset 0, id 'N'); lookup by id (and by id and version)
- [x] A5 BMP: signature, 8-byte checksum, version validity (major < 5 needs minor 1, major 0 useless, major > 5 invalid), usable
      length per version, every field of the BMP table with its "absent beyond the length" rule and defaults, old-style init flag
- [x] A6 version "major.chip.minor.micro.patch" from BIT 'i' (length >= 4, patch at +4 when length >= 5) else BMP
- [x] A7 BIT 'i' feature byte, 'A' (major 0x60+, exact length), 'C' v1/v2, 'D'/'L'/'T' (exact lengths), 'U' flags and SLI table,
      'd', 'p' v2, 'x' module/configuration flags decode
- [x] A8 embedded EDID search (header + 128-byte block with zero sum)
- [x] A9 init table (BIT 'I' fields +0x00 - +0x20 with the length rule; BMP 5.10+ at +75)

### B. Shadowing (section 6; checklist 2)

- [x] B1 PROM window reader over `IRegisterSpace` (config-mirror enable bit per generation, IFR v1/v2/v3 with RFRD, 1 MiB bound)
- [x] B2 PRAMIN reader (display fuse per generation, VGA window register 0x619f04/0x625f04, address-0 fall-back, save/restore 0x001700)
- [x] B3 source scoring and choice (thresholds, read-write bonus, checksum rule, ties), ACPI fast/slow through an interface
- [x] B4 PCI ROM BAR and platform copy through interfaces (`NvVbiosViewSource` over the bytes the platform PCI layer copied)

### C. DCB and its tables (section 6; checklist 4)

- [x] C1 DCB header by version (0x15 - 0x41), signature, DEV_REC, entry count rules, header pointers and flags
- [x] C2 output entries 2.0+ (word 0 and word 1 by type, DCB 4.1 pad fields, DP rate/lanes, dual link rule), iteration rules, TV I2C quirk
- [x] C3 output entries 1.5 and the merge below 2.1
- [x] C4 hasht / hashm keys
- [x] C5 connector table (header, entries, hot-plug GPIO function, types) and made-up connectors
- [x] C6 GPIO table (versions < 0x30, 0x30 - 0x41 entry formats, GPIO 4.1 full fields), DCB 2.2 pointer at DCB - 0x0f, fixed TV-DAC GPIO
- [x] C7 XPIO master and specific tables
- [x] C8 CCB (I2C) table: locations, defaults (CCB 3.0/4.0 nibbles, 4.1 bytes, below 3.0), entry formats by version and type, CCB 4.0
      and 4.1 field decode, BMP fall-back
- [x] C9 external device table (versions 0x30/0x40/0x41, skip-probe flag)
- [x] C10 spread spectrum, HDTV translation, switched outputs tables
- [x] C11 the DCB quirk list (section 16), with the PCI IDs given by the caller
- [x] C12 MXM: BIT 'x', SOR map, DDC map, built-in maps, SIS parse (checksum, descriptors), DCB sanitising

### D. GPIO and I2C (section 6; checklist 5)

- [x] D1 GPIO drive/sense/interrupt registers per generation (NV10, NV50, G94, GF119, GK104, GA102), log[] use
- [x] D2 GPIO reset (NV50 v0x40 and GF119+ v0x41 forms)
- [x] D3 bit-bang I2C per CCB type (NV04 CRTC, NV4E, NV50 ports, GF119+), timing and clock stretching through `ITimeSource`
- [x] D4 hot-plug and power-missing GPIO functions

### E. Init script interpreter (InitOpcodes, DevinitSpec; checklist 6)

- [x] E1 `generate_opcodes.py`: opcode table (name, length, arrays, flag behaviour) generated from VideoBios.DevinitSpec.md
- [x] E2 interpreter state, execute flags, flag save/restore across SUB/SUB_DIRECT, address modifiers, GT215 partition filter
- [x] E3 VGA port mapping (head rules, CR44 head switch, mono remap: done in `NvVbiosVga`), condition tables, macro tables (index
      table), XLAT, TMDS selection
- [x] E4 the opcodes of section 3 (nouveau's set, the specification's behaviour)
- [x] E5 the opcodes of section 5 (data buffer, XMEMSEL, PLLID, flow control, I2C/DPCD/GPIO/PMU), with real errors where the document
      says the opcode cannot be carried out (0x35, 0x8b, 0xaf, display-method opcodes)
- [x] E6 parse-only walk of every script; boot-script sequence (section 4)

### F. PLL (section 12; checklist 7)

- [x] F1 PLL limits table (versions 0x10 - 0x50, BMP pointer, fixed maps, fix-ups, crystal from the straps)
- [x] F2 single-stage, two-stage and GT215 algorithms
- [x] F3 PLL programming per generation (pll_set table)

### G. Display tables (section 12; checklist 8)

- [x] G1 IED table: header, output entries, configurations, matching (specification rule at POST), clock-compare lists
- [x] G2 DP table: versions 0x20 - 0x42, output entries, link-compare list, drive levels (index, clamp), 4.2 header fields
- [x] G3 script order around link training, TPS3/TPS4 gating, supervisor script table
- [x] G4 DAC load-detect tables ('i' +13, 'A')

### H. Legacy panels (section 12)

- [x] H1 flat-panel strap, FP mode table (0x05, 0x10, 0x20)
- [x] H2 LVDS table (0x0a, 0x30, 0x40), record index, operation sequence
- [x] H3 TMDS table, clock-compare walk
- [x] H4 no-DCB made-up outputs (and the iMac G4 case)

### I. Initialization (section 7)

- [x] I1 posted test per generation
- [x] I2 NV04 - NV4x pre-init, VGA owner (NV11 rules), CRTC unlock/lock
- [x] I3 boot-script run (`run_boot_scripts`: the script table in order, then the private boot script) and IED script 0 per output
      (`run_ied_post_scripts`: OR index and link mask, not nouveau's 0/1; outputs with no OR, no entry, the driver-skip flag or no
      script are counted and passed over)
- [x] I4 BMP-era memory sizing: NV04, NV05, NV10, NV20 sequences through a framebuffer-access interface
- [x] I5 NV17 HWSQ block load
- [x] I6 GM20x - GV100 PMU devinit (descriptor, upload sequence, argument slots, 2 s poll, PRE_OS); on the time-out the PMU is reset
      again so the unfinished program does not keep running
- [x] I7 TU102+ GPU firmware wait

### J. Firmware (section 8; checklist 10)

- [x] J1 falcon application table ('p' v2), open RM header form, application types
- [x] J2 PMU application descriptor and derived load parameters
- [x] J3 FWSEC selection (0x05 / 0x45 debug / 0x85) with the debug fuse
- [x] J4 FWSEC descriptor v2 and v3, load layout, signature selection and patch
- [x] J5 application interface table and DMEM mapper, FRTS and SB command buffers
- [x] J6 post-run checks (scratch 0x0e / 0x15, WPR2 bounds); the SB PRIV-level-mask check is an open gap

### K. Perf, power, thermal (PerfTables; checklist 9)

- [x] K1 BIT 'P' pointers (v1, v2, minimum lengths, beyond-length = absent), BMP perf pointer
- [x] K2 perf table: header forms, entries of every version, v0x40 sub-entries, PCIe speed, fan PWM divisor
- [x] K3 voltage table: versions 0x12 - 0x50, ranged form, entries; GPIO VID choice and mask; PWM period/duty/readback
- [x] K4 vmap table and evaluation (modes 0 - 3, links, minimum voltage), speedo validity
- [x] K5 thermal table: sections, thresholds, calibration, fan items, defaults and clamps; temperature formula
- [x] K6 fan table; fan mode choice; trip-point, linear and "other" duty; PWM duty/period with inversion; step limits
- [x] K7 cstep, boost (clamp with and without percent), vpstate (base from +0x11), power budget, iccsense (rails, power formula),
      P0260 write list
- [x] K8 building P-states (perf + boost + cstep + vmap reachability)
- [x] K9 BIT 'M', ramcfg index, M0203, M0205, M0209 decode, GK104 training upload sequence
- [x] K10 rammap (0x10, 0x11) and its ramcfg sub-entries, perf 0x3x ramcfg, GK104 rammap scripts
- [x] K11 memory timing table (0x10, 0x20)

### L. Other engines and power (sections 13 - 15)

- [x] L1 engine-disable fuse decode per generation
- [x] L2 suspend rule (re-post / GFW wait) exposed to the family units

## Never run on hardware

Nothing in this unit has run on a GPU or read a real VBIOS: the document's own section 19 says nothing in it was checked on hardware
either. The parsers are exercised with images that the tests build from the document's byte layouts (`tests/FakeNvVbiosImage.hpp`),
with every truncated prefix and every single-bit flip of each table. The unit is not registered, so no kernel image calls it until a
family unit (wave 2) or the integrator wires it in.

## Open gaps

| Gap | Cause |
|---|---|
| Real VBIOS dumps | None available in this environment (checklist 1 asks for "real dumps"): all tests use synthetic images built from the document. |
| Open RM's "not the last image" NPDE rule (section 8, IFR and EFI) | The document's wording leaves the comparison ambiguous; the unit follows the main rule (NPDE last flag, type 0x70 last). |
| Voltage table 0x50 PWM frequency unit, power budget unit | Document section 19 [hardware test]: the unit follows nouveau (Hz, microwatts). |
| vpstate base clock index | The unit follows the specification (+0x11), not nouveau (+0x0f); both indexes are reported. Needs a hardware test (section 19). |
| loongarch64 compile notices | The unit check counts 40 "warnings" on loongarch64 (two per source): every one is LLVM's `triple-implied ABI conflicts with provided target-abi 'lp64s'` notice, printed once per compiler run from the shared loongarch64 build flags (not the unit's code; the unit may not edit `cmake/`; integration request R2). x86_64, aarch64 and riscv64 report 0 warnings. |
| PLL limits 0x20/0x21 input-frequency order | Document section 19 [hardware test]. The unit follows the document's main table (nouveau's order: +12 VCO1 input min, +14 VCO2 input min, +16 VCO1 input max, +18 VCO2 input max), not envytools'. |
| PLL limits in the BMP form for versions 0x20 - 0x50 | The document says the BMP pointer form reads only the version byte (header 1, one 0x18-byte entry); the unit applies that to every version, so a 0x2x table reached through the BMP is read from +1 with no reference clock. Not seen on a real image. |
| NV04 - NV4x two-stage PLL writes, GT215+ non-display PLLs | Section 12 sends the two-stage sequences (0x680580, 0xc040, 0x001584, 0x4020/0x4038/0x4600) to NV30NV40.md and gives no pll_set row for GT215+ core/memory PLLs; `program_pll` returns `Unsupported` for them so the family unit programs them from its own document. The coefficients are still computed here. |
| MXM SIS cooling and thermal descriptor sizes | Not in the document; 4 bytes each taken from the reference driver. Real SIS images untested. |
| MXM sanitising details | Three rules are not stated by the document and follow the reference: a matched SIS descriptor is consumed (one DCB entry per descriptor); a DP output on connector type 6 with no TMDS partner is offered again as TMDS; connector retyping is done only for SIS 3.0. |
| MXM SIS EEPROM header read | The document says the first 6 bytes are read to learn the length; the unit reads the 8-byte header (signature, version, length and checksum fields it checks together), then the whole structure. |
| MSI DCB quirk "head 1" | Read as a heads mask value of 1 (head 0), as written in the document's quirk list. Needs a real MSI image. |
| GA100 (0x170) GPIO registers | The document lists GK104 and GA102 forms; GA100 has no display and is mapped to the GK104 form. |
| XPIO expander pins | The XPIO tables are parsed, but pins on an I2C GPIO expander are not driven: the PCA95xx register layout is not in the document. `NvVbiosGpio` drives only the GPU's own lines (a line number beyond the generation's range is `BadLine`). |
| GPIO reset outside the 0x40/0x41 forms | The document gives reset only for NV50/G94 with table 0x40 and GF119+ with table 0x41; `reset_entry()` returns `Unsupported` for any other pairing (NV10, older tables). |
| DCB 2.x entry count | Taken as the document states it (the count includes the header bytes rule given there); not checked on a real 2.x image. |
| CCB without a 3.0 header | Uses the document's defaults of 2 for the primary and secondary indexes. |
| CR28/CR33 owner rules on NV11 and NV40+ head mapping | Implemented as the document states; not seen on a real NV11. |
| FP strap translation with an LVDS 0x30/0x40 table | The document says the record index is the strap itself for these versions, but not where the FP mode table's translation lives. The unit reads it from the LVDS records (`table + header length + 1`, one record per strap), a fact taken from the reference driver (nouveau's `parse_fp_mode_table`). Unverified on a real NV4x/G80 image. |
| PFB_BOOT_0 memory type mask on NV04 | The document gives the type field as "bits 5,3 (mask 0x28)" but lists values 0x10, 0x18 and 0x20 that use bit 4. The unit writes the type under the mask 0x28 as stated; envytools did not settle it. Needs a real NV04. |
| SOR control registers on G84 - G92 and GF100 - GF11x | The document names the NV50 and the G94+ forms; the unit uses the NV50 form for G84 - G92 and the G94 form for GF100 - GF11x (up to GF119, 0xd9). Unverified. |
| GT200 (0xa0) engine fuses | Read with the G84 form, as the document's chip list for that form ends at 0xa0. |
| Ada (0x190 - 0x19f) boot path | The document lists FSP for GH100 and GB10x; Ada is treated as FWSEC-booting (GFW wait, no FSP). The PROM config mirror 0x92000 is used for GH100 only. |
| FWSEC v2 secure IMEM part | Placed at image offset `IMEMSecBase - IMEMVirtBase` and loaded to `+ IMEMPhysBase`, following open RM; nouveau loads it from offset 0 of the secure section. Needs a real v2 image (Turing). |
| SB PRIV level mask check | Section 8 names the check (secure scratch group 05 read level 0) but no register; `check_fwsec_sb` checks only scratch 0x15 and the boot progress, and says so. GspRm.md owns the check. |
| IED "Post" match when a DCB field is 0 | The unit lets a zero OR, link or head field of the DCB key match anything (DCB below 4.0 has no link field). The document's "any shared bit" rule is silent about it. |
| DP output script 2 / 3 length thresholds | The unit uses the document's thresholds (version 0x20 - 0x30: scripts 2 and 3 at +0x0c/+0x0e from length 0x0f; 0x40+: script 3 at +0x0d from length 0x0f). With an entry of exactly that length the last byte of the field lies one byte past the entry (still inside the ROM, so the read is bounded); a real image would show whether the threshold is off by one. |
| LVDS 0x0a EDID record index | Given by the document only for NV17 - NV24, NV25 - NV28 (record 0, "pidt" table not public) and NV31/NV34; other chips return `Invalid`. |
| Panel re-binding and TV encoder probing | Section 11 sends them to NV30NV40.md; `make_up_outputs` takes the probe result from the caller. |
| Display presence on NV50 (0x50) | No fuse form is given for NV50's display; the unit assumes it is present. |
| Opcodes a driver cannot carry out | FUNCTION 0x35 (the function routines are not documented), BREAK 0x8b, DISPLAY_METHOD 0x1e/0x2e/0x95 (never in driver scripts; no method encoding given), the virtual-strap opcodes 0xa0 - 0xa4 (the BIT 'V' table layouts are not in the document), NV_REG_ARRAY_REITERATE 0xaf (PMU engine only), TSOSC 0xb0 (no formula) and the NV1 opcodes 0x64/0x70 stop a running script with `Unsupported` at that opcode; a skipped or parse-only walk passes over them. SPREAD 0x92 and VDT 0xaa are skipped and counted (`skipped_reserved`), as section 3 says. |
| Services the interpreter takes from the family unit | I2C and AUX transfers, the framebuffer of COMPUTE_MEM, PLLs that `program_pll` refuses (NV04 - NV4x two-stage, GT215+ core), the PMU mutex/routine opcodes 0x9b - 0x9d and the privilege-level opcodes 0xad/0xae go through `INvVbiosScriptHost`; its defaults return `Unavailable`, which stops the script with `Unsupported` (never a pretended success). `NvVbiosBitBangScriptHost` provides I2C over the CCB with `NvVbiosI2cBitBang`. The PMU and privilege calls belong to Falcon.md / GspRm.md. |
| Data-buffer details | The buffer opcodes address the 256-byte buffer from the stream's current byte once the stream has moved (the document's "uncoupled" offset is read relative to it); the buffer starts zero-filled for every script, as no preload table is described. 0xb3 / 0xb4 take 16-bit values most significant byte first. Unverified on a real image. |
| CONFIGURE_MEM record | BIOS 2 and below: one 66-byte record (6 header bytes, 15 data words) per CR3C configuration; a sequence with more data registers than that is a `BadOperand`. On later BIOSes CONFIGURE_MEM/CLK/PREINIT end the script, as the document says. |
| PLLID opcodes | The PLL id goes to the limits table as a type without nouveau's retry over groups of 16. Unverified on a real image. |
| Poll intervals | CONDITION_TIME, POLL, POLL_NV_COND and POLL_I2C poll every 1 ms, POLL_DPCD_REG every 100 us, up to the opcode's time-out (100 ms, 100 ms, 100 ms, 10 ms and 1 ms units). |
| ramcfg in scripts | Cached from BIOS major 0x70 (the strap is read once per run), recomputed before; MEM_INFO 0x9e fills the cache. |
| GK104 rammap scripts | The script count is a 4-bit field: a count above 16 is `Invalid` before any script runs. |
| P-states | A cstep entry whose vmap voltage cannot be evaluated is dropped (counted in `dropped_unknown`), like one above the regulator's maximum. Core domains to clamp with the boost table are given for GK104 and later (mask 0x17); GF100 and GT215 have none, so their P-states are not clamped. |

## Integration requests

### R1: move the Nvkm VBIOS callers onto the unit
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBios.cpp, NvInitScript.cpp, NvDevinit.cpp, NvBiosDp.cpp, NvPll.cpp
- Change: the unit's interpreter (E) and display tables (G) are complete: replace `NvBios::bit_entry` with `NvVbiosBit::find`
  (checksum, 8-byte tokens) and route script runs through the unit's interpreter; until then nothing changes.
- Why: the existing code reads the BIT without its checksum and 8-byte tokens and follows nouveau where the document says to follow the
  specification.
- Without it: the existing x86-64 driver keeps working as today; the unit's parsers are tested on their own.

### R2: stop the loongarch64 ABI notice from counting as unit warnings
- File: cmake/loongarch64.cmake (the `--target=loongarch64-unknown-elf ... -mabi=lp64s` flags) or scripts/driver-unit-check.sh (the
  `grep -c 'warning:'` count)
- Change: either give clang a triple whose implied ABI is the soft-float `lp64s` (so LLVM no longer prints `triple-implied ABI conflicts
  with provided target-abi 'lp64s', using target-abi` twice per compiler run), or have the check script leave that one line out of the
  warning count.
- Why: every unit built for loongarch64 reports 2 "warnings" per source that come from the shared flags, not from its code; the check
  output cannot show "0 warnings" for loongarch64 until then.
- Without it: the unit compiles and passes; loongarch64 shows 40 notices (2 per source), x86_64, aarch64 and riscv64 show 0.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios --test NvVbiosRomTest
```

Tests: `NvVbiosRomTest` (image chain, relocation, BIT, BMP, version), `NvVbiosTokensTest` (small tokens, init table, embedded EDID),
`NvVbiosPerfTest` (the performance, power and thermal tables, with the PWM-voltage and P0260 writes checked on `tests/RegisterModel.hpp`),
`NvVbiosDcbTest` (DCB 1.5 - 4.1, merge, quirks, connector/GPIO/XPIO/CCB/extdev/SS/HDTV/switched tables, truncation and bit flips),
`NvVbiosMxmTest` (maps, SIS parse with bit flips, fetch through a fake platform, DCB sanitising), `NvVbiosGpioTest` (GPIO registers of
every generation, reset, I2C over every bus type against an open-drain device model with clock stretching), `NvVbiosPllTest` (limits
versions 0x10 - 0x50, BMP form, fall-back, C51, the three searches checked against an exhaustive search, pll_set writes per generation,
truncation and bit flips), `NvVbiosShadowTest` (scores, thresholds, ties, ACPI chunking, PROM IFR v1 - v3 and the shadow bit, PRAMIN
with its fall-back and 0x001700 restore, truncation and bit flips), `NvVbiosBootTest` (VGA mapping and NV11 owner rules, fuses of every
form, posted tests, pre-init, resume, GFW wait ordering, HWSQ, NV04 - NV20 memory sizing), `NvVbiosDisplayTablesTest` (IED and DP of
every version, SOR registers, script order, TPS gating, drive levels, DAC load, truncation and bit flips), `NvVbiosPanelTest` (strap, FP
modes, LVDS by strap and EDID, the LVDS operation sequence, TMDS, made-up outputs, truncation and bit flips) and `NvVbiosFirmwareTest`
(falcon table through the FWSEC relocation, PMU devinit on a DMEM model, FWSEC v2/v3, the DMEM image for FRTS and SB, post-run checks,
truncation and bit flips), `NvVbiosMemoryTest` (BIT 'M' v1/v2, ramcfg rule, M0203/M0205/M0209, the GK104 training upload write by
write, rammap, perf ramcfg, rammap scripts, timing tables, truncation and bit flips), `NvVbiosPstateTest` (P-states, clock states with
vmap reachability, vpstate limits, truncation and bit flips) and `NvVbiosScriptTest` (register, condition, flow, modifier, VGA, I2C,
AUX, PMU, buffer, XMEMSEL/XLAT/RESTRICT, time-out, CONFIGURE and reset opcodes write by write; boot scripts; the IED POST run; unknown and
unsupported opcodes, missing services, nesting and step limits; every truncated prefix and single-bit flip of a script area). All of these are single-threaded (`tests/KernelStubs.cpp`). `NvVbiosThreadsTest` (`tests/HostThreads.cpp`, `-pthread`) runs six threads
over one shared image (ROM chain, BIT, DCB, shadow scoring, a boot-script run on each thread's own BAR0 model) and compares every
result and register write with a single-threaded run; it was also built with `-fsanitize=thread` (all unit sources,
`build/hosttmp/NvVbios/tsan/`) and reported no race. On real hardware, look first at the version string
and the BIT token list the family unit logs from `NvVbiosBit`.

Last check output (review pass, 2026-12-22):

```
compile x86_64: ok (20 sources, 0 warnings)
compile aarch64: ok (20 sources, 0 warnings)
compile riscv64: ok (20 sources, 0 warnings)
compile loongarch64: ok (20 sources, 40 warnings)
test NvVbiosRomTest: passed
test NvVbiosPerfTest: passed
test NvVbiosTokensTest: passed
test NvVbiosDcbTest: passed
test NvVbiosMxmTest: passed
test NvVbiosGpioTest: passed
test NvVbiosPllTest: passed
test NvVbiosShadowTest: passed
test NvVbiosBootTest: passed
test NvVbiosDisplayTablesTest: passed
test NvVbiosPanelTest: passed
test NvVbiosFirmwareTest: passed
test NvVbiosMemoryTest: passed
test NvVbiosPstateTest: passed
test NvVbiosScriptTest: passed
test NvVbiosThreadsTest: passed
driver-unit-check: NvVbios passed
```
