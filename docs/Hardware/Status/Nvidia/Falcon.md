# NVIDIA Falcon microcontrollers: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon` (manifest `Driver.unit`, name `NvFalcon`, namespace `hardware::nv_falcon`) is a
**library unit**: it has no `register` line, no `<Prefix>Registration.cpp` and binds to no device, because a falcon is not a PCI function
but a block inside the BAR0 window of an NVIDIA GPU. It offers upward the falcon core (`NvFalcon`), the firmware containers and loaders,
the WPR/ACR secure boot, the RTOS and legacy PMU protocols, FECS/GPCCS, VPR, FWSEC/Booter, FSP and the power sequences. The wave 2 family
units (NV50Tesla, NVC0Fermi, NVE0Kepler, MaxwellPascal, TuringAndLater, Tegra) and GspRm own BAR0 and hand the unit a `driver::IRegisterSpace`
over it (code that holds the existing `nv::INvRegisters` of `NVIDIA/Nvkm/NvRegisters.hpp` wraps it with `driver::RegisterSpaceOverNv`,
contract 3.2), a `driver::ITimeSource` and, where needed, the memory and the `IFirmwareSource` the loads read from. It is built into every
kernel image (`arch: all`): discrete GPUs sit on PCIe on every architecture, and the Tegra falcons (GK20A, GM20B, GP10B) are AArch64. It
is written from [docs/Hardware/Nvidia/Falcon.md](../../Nvidia/Falcon.md) and its companions `Falcon.Registers.md`, `Falcon.Structures.md`
and `Falcon.Isa.md`, and is complete against register and firmware models written from the same documents. **It has never run on
hardware.**

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 1, 4, companions | `generate_tables.py` -> `NvFalconRegisters.hpp`, `NvFalconStructures.hpp` (generated, not edited by hand) | (used by every test) | complete |
| 1, 4, 7.1, 16 | `NvFalconChip.hpp/.cpp`: chip table, generations, per-engine `NvFalconConfig` | NvFalconCoreTest (chip table, engine configs) | complete |
| 3, 5, 6, 7.1, 7.2, 7.5, 14 | `NvFalcon.hpp/.cpp`: the falcon core | NvFalconCoreTest | complete against `tests/FakeNvFalcon.hpp` |
| 8.2, 8.3 | `NvFalconFirmware.hpp/.cpp`: containers, signature selection, fuse read, patching | NvFalconFirmwareTest (every truncated prefix and every single-bit flip of each format) | complete |
| 8.1 | `NvFalconFirmwareNames.hpp/.cpp`: signed firmware paths per chip (with the `-1` SEC2 variants), external GR images, legacy `nouveau/nvXX_fucYYY[d\|c]` and VUC names, reading through `IFirmwareSource` | NvFalconLoaderTest, NvFalconLegacyTest | complete |
| 7.3, 7.4, 8.3 | `NvFalconHsLoader.hpp/.cpp`: BL DMEM descriptors (original, v1, v2), HS v1 runs (bootloader or direct PIO, physical or bound), HS v2 runs on GA102+ (fuse version, DMA, BROM parameters) | NvFalconLoaderTest (with a boot ROM model that fails a wrong signature index) | complete against the boot ROM model |
| 7.6, 10, 13.1, 13.3 | `NvFalconLegacyEngine.hpp/.cpp`: SEC, CE, MSVLD/MSPDEC/MSPPP bring-up (boot-ROM wait, self-bootstrap DMA, PIO), dispatch-error decode, VUC preparation | NvFalconLegacyTest (VUC with truncation and bit-flip runs) | complete against `tests/FakeNvFalcon.hpp` |
| 7.7, 8.9, 8.10 | `NvFalconLegacyPmu.hpp/.cpp`: legacy PMU bring-up, FIFO with the DMEM mutex, interrupts, MEMX, I2C, memx script builder, TRAIN result | NvFalconLegacyTest with `tests/FakeNvFalconPmu.hpp` (a model of the fuc firmware's host side) | complete against `tests/FakeNvFalconPmu.hpp` |
| 7.8 | `NvFalconDevinit.hpp/.cpp`: PMU application table lookup (BIT 'p' falcon data), application descriptor, BIT 'I' DEVINIT tables, upload (boot non-secure, main secure, data), DEVINIT double indirection, MAILBOX0 0x5000 start and bit-13 poll, PRE_OS start | NvFalconDevinitTest (a DEVINIT model that checks code, tags, tables and start state; ROM parsers with every truncation and single-bit flip) | complete against the DEVINIT model |
| 8.4-8.6 | `NvFalconAcr.hpp/.cpp`: LSF IDs, LS loader kind and LSB flags per falcon and chip, ACR chip table, `NvFalconWprBuilder` (header lists V0/V1/V2 with terminator, sub-WPR area, LSB headers v0/v1/v2 with hs_fmc_params, 256/4096 alignment, BL descriptors per loader kind, patching by the WPR start), ACR descriptor v0/v1/Tegra, WPR allocation and region, WPR bounds (0x100cd4, 0x1fa81c/0x1fa820), Tegra carve-out check, HS load (one or two steps) and unload | NvFalconAcrTest (byte layouts worked out from the document; HS ACR models that read the descriptor where the hardware does and program the WPR registers; GM200, GM20B, GP102, TU102, GA102) | complete against the HS ACR models |
| 7.9, 8.7, 8.8 | `NvFalconRtos.hpp/.cpp`: queue registers by chip, `NvFalconRtos` (init message PMU / SEC2 / SEC2 v1, sequence numbers, free space and REWIND, doorbell, receive with wrap and size checks, late and unsolicited replies, SWGEN0 clear), PMU and SEC2 ACR commands, SEC2 start/stop (suspend and resume), Tegra PMU start with `nv_pmu_args` | NvFalconRtosTest with `tests/FakeNvFalconRtos.hpp` (the firmware side of the queues, DMEM or EMEM); six threads sending while a seventh drains | complete against `tests/FakeNvFalconRtos.hpp` |
| 8.11 | `NvFalconGr.hpp/.cpp`: FECS/GPCCS reset (GF100..TU1xx, GA102+, unk260 on GF100..GK1xx), start with external firmware and with the built-in fuc firmware (csdata hub/GPC/TPC/PPC lists), every FECS method of the generated table, INTR_UP error decode | NvFalconGrTest with `tests/FakeNvFalconGr.hpp` (the host side of the FECS/GPCCS firmware) | complete against `tests/FakeNvFalconGr.hpp` |
| 13.2, 8.12 | `NvFalconVpr.hpp/.cpp`: VPR scrub query (GP102 0x100cd0, TU102+ 0x1fa80c), the scrubber run on NVDEC (HS v1 PIO, HS v2 DMA), the re-query | NvFalconVprTest | complete; NVDEC/NVENC decode firmware is an open gap |
| 8.12, GspRm.md 8.2/8.3 | `NvFalconGspBoot.hpp/.cpp`: FWSEC descriptor (V2/V3), application interface table and DMEMMAPPER, FRTS and SB commands, the Turing generic-bootloader run and the GA102+ boot-ROM run, WPR2 check; Booter TLV and run (PIO before GA102, boot ROM after); generic bootloader TLV | NvFalconGspBootTest (bootloader and boot ROM models that check what they would find; every parser with truncation and bit flips) | complete against the bootloader and boot ROM models |
| 13.4, GspRm.md 8.8 | `NvFalconFsp.hpp/.cpp`: boot wait (0x0200bc / 0xad00bc), EMEM queue send and receive, MCTP/NVDM framing, FSP_RESPONSE check | NvFalconFspTest with `tests/FakeNvFalconFsp.hpp`; four threads sharing one FSP | complete against `tests/FakeNvFalconFsp.hpp` |
| 15 | `NvFalconPower.hpp/.cpp`: recovery of a hung falcon (trace, exception, external error, IRQMCLR, reset, reload kind), GK20A DVFS sampling and decision, PGOB on GK104 (fuse check, War00C800) and GK110/GK208 (generated table) | NvFalconPowerTest | complete |
| 8.11, 15.3 | `generate_tables.py` -> `NvFalconSequences.hpp`: FECS method numbers and the GK110 PGOB table | NvFalconGrTest, NvFalconPowerTest | complete |
| - | (all of the above on threads) | NvFalconThreadsTest: SEC2, GSP, NVDEC and PMU of a TU104 reset, loaded, read back and booted by four threads at once (fails without the PMC_ENABLE lock) | complete, also under TSan |
| - | `NvFalconStatus.hpp`: the unit's status codes | - | complete |
| - | Models the tests rely on: `tests/FakeNvFalcon.hpp` (register model of one falcon, with an "Assumptions of this model" block), `FakeNvFalconPmu.hpp`, `FakeNvFalconRtos.hpp`, `FakeNvFalconGr.hpp`, `FakeNvFalconFsp.hpp` | every test | written from the document |

Structural decisions a reader needs first: the unit allocates no memory itself (the WPR blob, the HS image copies and the DMA buffers are
the owner's, from its video memory or `IAllocator`; `nv_falcon_wpr_allocation` only computes size, alignment and placement), so the
contract's allocation-failure runs (7.3) have no allocation index to fail in this unit. Every wait polls; nothing depends on interrupt
delivery (`service_interrupts()` and `NvFalconRtos::receive()` are what an owner's interrupt routine calls). Suspend and resume are the
SEC2 RTOS stop/start of 7.9 and the reset/reload of 15.1; the owner calls them.

### Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented and tested by a host test,
`[gap]` = cannot be done, with the cause under "Open gaps".

**A. Tables and chip description (sections 1, 4, companions)**

- [x] A1 `generate_tables.py` writes `NvFalconRegisters.hpp` from Falcon.Registers.md (falcon window, bit fields, interrupt bits, PFALCON2,
      queue registers, PMU I/O registers, engine bases, fuse registers, system registers)
- [x] A2 the same script writes `NvFalconStructures.hpp` from Falcon.Structures.md (every structure: size, field offsets, array strides)
- [x] A3 chip classification from the chipset number (PMC_BOOT_0): generation of section 1, version 0 parts, which falcons exist
- [x] A4 per-falcon configuration (base, PFALCON2, PMC enable bit, engine reset, FBIF base, debug register, scrub style, interrupt bit
      in PMC_INTR) for every engine of section 1/4 and the Engine falcon bases table, by chip

**B. Falcon core library (checklist 1; sections 5, 6, 7.1, 7.2, 7.5)**

- [x] B1 capabilities: HWCFG1 version, security model, sub-version, ports; HWCFG IMEM/DMEM sizes; version 0 on old chips
- [x] B2 reset preparation (GA102 reset_ready, 150 us, no error), engine reset (0x3c0 pulse), PMC enable bit, wait for scrubbing in its
      three forms (DMACTL 10 ms, legacy 2 s, HWCFG2 20 ms), RM = PMC_BOOT_0; nouveau's disable/enable sequence
- [x] B3 GA102 core select (BCR_CTRL), RISC-V running status (TU102 0x240, GA102 0x388), GSP reset into RISC-V (0x111), locked BCR
- [x] B4 IMEM PIO upload v3+ (tags per block, secure bit, padding, alignment) and pre-v3 upload (0xff8/0xff4)
- [x] B5 DMEM PIO write and read (partial trailing word both ways), EMEM PIO (DMEM addresses >= 0x01000000)
- [x] B6 DMA: physical DMA set-up, 256-byte chunks, idle poll (2 s), queue-full poll, DMATRFBASE1, SET_DMTAG
- [x] B7 boot and wait (7.5): mailboxes, BOOTVEC, CPUCTL or CPUCTL_ALIAS, halt poll 2 s, mailbox result, IRQSCLR mask
- [x] B8 PC trace dump, SCTL, EXCI and EXTERRADDR/EXTERRSTAT decode
- [x] B9 instance bind (7.2): generic sequence with bind-state polls, the PMU variant (PWR_FBIF_TRANSCFG, PMU_NEW_INSTBLK, ICD RSTAT 3),
      physical loading without an instance

**C. Interrupts (checklist 2; section 14)**

- [x] C1 host-pending formula, SWGEN0 / HALT / other bits, INTR_RETRIGGER on GA100+, IRQMSET/IRQMCLR, IRQDEST programming
- [x] C2 RISC-V routing (PFALCON2 IRQMASK/IRQDEST, TU102 and GA102 offsets), priv-blocked reads (0xbadf41xx)
- [x] C3 PMC_INTR bits of each falcon (pre-Volta), GA102 SEC2 vector (falcon + 0x3e0)

**D. Firmware formats (checklist 4; sections 8.1-8.3)**

- [x] D1 `nvfw_bin_hdr`, both magics
- [x] D2 HS v1 header and load header; derived layout (non-secure, secure, data, signature location)
- [x] D3 HS v2 header, metadata, load header v2
- [x] D4 HS bootloader (`nvfw_bl_desc`) and the GA102 net bootloader file
- [x] D5 LS descriptor images v0/v1/v2 and their derived sizes; LS split images; `lsf_signature` v0/v1/v2; GA102 `hs_bl_sig.bin`
- [x] D6 VBIOS falcon ucode descriptors V2 and V3
- [x] D7 TLV containers (`NVFW`, VERS mandatory, padded blocks)
- [x] D8 signature selection: debug bit (pre-GA102), fuse version (HS v2, fls of 16 registers per engine), FWSEC v3 bit count; patching
- [x] D9 firmware file names of 8.1 (signed images per chip, legacy `nvXX_fucYYY`, `-1` SEC2 variants)

**E. HS image loading (sections 7.3, 7.4)**

- [x] E1 GM200..TU1xx: HS bootloader PIO at IMEM_size - size with start_tag, BL DMEM descriptor (original, v1, v2), or direct PIO of
      non-secure / secure / data; BOOTVEC
- [x] E2 GA102+: DMA of app 0 and data, boot-ROM parameters in PFALCON2, BOOTVEC = app 0 offset

**F. Legacy engine falcons (sections 7.6, 10, 13.1, 13.3)**

- [x] F1 bring-up: boot-ROM wait (v0 IRQSTAT bit 4, v1..3 IMEMC bit 31), DMA self-bootstrap (0x618 value by generation) or PIO with
      DMEM zero fill, start (DMACTL, BOOTVEC, CPUCTL, ITFEN), per-engine IRQMSET/IRQDEST, CE instance number, stop
- [x] F2 SEC and CE SWGEN0 dispatch-error decode (status, method, subchannel, channel from CURCTX)
- [x] F3 VP3/VP4 VUC microcode preparation (size checks, used size, prefix word)
- [x] F4 CE on chipset 0xaf disabled

**G. Legacy PMU with nouveau's fuc firmware (checklist 3; sections 7.7, 8.9, 8.10)**

- [x] G1 bring-up and stop (running check, GT215 / GF100 reset, data then code upload, start, queue registers, interrupt enables)
- [x] G2 FIFO send / receive with the DMEM mutex, process IDs, UAS fault and MMIO trap handling
- [x] G3 MEMX INFO / EXEC, I2C RD08 / WR08 messages
- [x] G4 memx script builder (batching rule, ENTER, LEAVE, WR32, WAIT, DELAY, VBLANK head choice, TRAIN) and the TRAIN result read

**H. VBIOS DEVINIT on the PMU (section 7.8)**

- [x] H1 PMU application entries, boot/main/data upload (tags, padding, secure main code), DEVINIT double indirection with BIT 'I'
      data, run and completion poll, PRE_OS start

**I. WPR and ACR (checklist 5, 6; sections 8.4-8.6)**

- [x] I1 WPR builder: header list v0/v1/v2 with terminator, shared sub-WPR area, LSB header v0/v1/v2 (flags per falcon, hs_fmc_params),
      image alignment, BL DMEM descriptors per falcon kind, patching by the WPR start
- [x] I2 ACR descriptor v0/v1 (regions, shadow, Tegra blob)
- [x] I3 ACR chip table (load and unload images, falcon, MAILBOX0 success value, IRQSCLR mask, bootstrap owner, lazy bootstrap)
- [x] I4 WPR allocation (GM200 size, GP102+ shadow half, Tegra ordinary memory) and the WPR location check (0x100cd4, 0x1fa81c/0x1fa820)
- [x] I5 HS ACR load and unload flows; GM200 direct boot of FECS/GPCCS

**J. RTOS queues and ACR commands (checklist 7; sections 7.9, 8.7, 8.8)**

- [x] J1 init message (PMU, SEC2 v0 and v1), queue set-up, partial last word
- [x] J2 command send (sequence numbers, free space, rewind, doorbell) and message receive (wrap, size limit, dispatch)
- [x] J3 PMU ACR commands (INIT_WPR_REGION, BOOTSTRAP_FALCON, BOOTSTRAP_MULTIPLE_FALCONS), `nv_pmu_args`
- [x] J4 SEC2 ACR commands (BOOTSTRAP_FALCON v0/v1, UNLOAD), unit numbers per generation
- [x] J5 SEC2 RTOS bring-up and teardown (7.9), suspend and resume

**K. FECS / GPCCS (section 8.11)**

- [x] K1 reset (GF100..TU1xx, GA102+), start with external firmware, start with nouveau's fuc and csdata lists
- [x] K2 methods (bind pointer, halt pipeline, WFI/golden save, size queries, watchdog, register list, start/stop ctxsw), error decode

**L. Later chains (checklist 8-11; sections 8.12, 13.2, 13.4)**

- [x] L1 Turing ACR: AHESASC on SEC2 then ASB on GSP
- [x] L2 GA102 PKC loading end to end (wrong signature index fails with MAILBOX0 != 0)
- [x] L3 VPR scrubber on NVDEC (GP102 query, TU102+ query, HS v1 PIO / HS v2 DMA)
- [x] L4 FWSEC: application interface table, DMEMMAPPER, FRTS and SB commands, PIO on Turing / DMA on GA102+
- [x] L5 Booter (mailboxes, BROM_PARAADDR = PLOC - DAOF, load per generation) and the generic falcon bootloader
- [x] L6 FSP: boot wait, EMEM queue send and receive, MCTP/NVDM framing, FSP_RESPONSE check
- [gap] NVDEC/NVENC decode and encode firmware on discrete GPUs without GSP-RM (13.2): no public source (Open gaps)

**M. Power (section 15)**

- [x] M1 reset and recovery of a hung falcon (15.1)
- [x] M2 GK20A PMU DVFS sampling and level decision (15.2)
- [x] M3 PGOB on GK104 (fuse check, sequence, War00C800) and GK110/GK208 (table) (15.3)

**N. Unit as a whole**

- [x] N1 several threads driving different falcons at once (TSan run: NvFalconThreadsTest, NvFalconFspTest, NvFalconRtosTest, see How to check)
- [gap] N2 `driver-unit-check.sh --clean` passes with no warnings: it passes, with 0 warnings on x86_64, aarch64 and riscv64; the 30
  loongarch64 warnings come from the build's flags, not from the unit's code (Open gaps, R2)

## Never run on hardware

No NVIDIA GPU was driven, and QEMU models no NVIDIA GPU on any architecture. Every sequence is checked against register models written
from the document (`tests/FakeNvFalcon.hpp`, whose "Assumptions of this model" block lists what the model takes where the document is
open) and against firmware-side models (`FakeNvFalconPmu.hpp`, `FakeNvFalconRtos.hpp`, `FakeNvFalconGr.hpp`, `FakeNvFalconFsp.hpp` and the
boot ROM, bootloader, DEVINIT and HS ACR models inside the tests). No real NVIDIA firmware file was parsed: the firmware tests build their
files from the document's layouts. The kernel of each architecture reaches the unit only through a family unit (wave 2) or GspRm, which
finds the GPU on PCIe (on AArch64 also the Tegra host1x platform device), maps BAR0 and constructs `NvFalcon` objects with
`nv_falcon_chip` / `nv_falcon_config`; until those units exist, nothing in a kernel image calls this one.

## Open gaps

| Gap | Cause |
|---|---|
| NVDEC/NVENC firmware loading and protocol on discrete GPUs without GSP-RM (13.2) | No public source (document section 19); the unit runs only the VPR scrubber on NVDEC and offers no decode or encode entry point; the video units must take this from GSP-RM or a future MMIO trace |
| N2: loongarch64 compiles print "triple-implied ABI conflicts with provided target-abi 'lp64s'" twice per source | The compiler driver warns about the `build-loongarch64` flags in `cmake/`, which a unit may not edit (R2). The unit's code compiles without warnings on the other three architectures |
| The TSan runs of the threaded tests are made by hand | `driver-unit-check.sh` builds tests with ASan and UBSan only (R1); the commands are under How to check, last run clean on 2026-12-22 |
| Points the document lists under "Needs a hardware test" (19): IRQDEST reset value and RTOS programming it, IRQMODE reset value, WPR header order, SET_DMTAG, IMEMC bits 29..31, MINION's LSF ID, GA102 SEC2 LSB flags, PGOB on GK104/GK106 notebooks | Need hardware. The unit follows the document's choice for each (RTOS falcons' IRQDEST left to their firmware, nouveau's append order, RM's MINION ID 9, SEC2 flags 0) |
| Poll intervals and performance | Never measured; the intervals are the unit's choice (Decisions below) |

### Decisions taken by the unit

| Decision | Why |
|---|---|
| Poll intervals: 10 us for waits of 10 to 20 ms (DMACTL / HWCFG2 scrubbing, BCR_CTRL, bind state), 100 us for 2 s waits (legacy scrubbing, halt, DMA), 1 us for reset_ready (150 us) | The document gives only the timeouts |
| A register read of 0xffffffff during any wait ends it with DeviceLost, 0xbadfxxxx (where checked) with PrivBlocked | A falcon register never reads all-ones; treating it as data would let a dead GPU pass a wait |
| GT215-class PMU (reset through 0x022210): chipsets 0xa3, 0xa5, 0xa8, 0xaf; MCP77/MCP79 (0xaa, 0xac) and G98 are version-0 parts without a PMU | NV50Tesla.md chip table |
| GA100 and AD10x are `GspRmOnly`: the unit configures no PMU there and leaves the falcons to GSP-RM | Falcon.md section 16 |
| PMU ticks per microsecond: 203 on GT21x/GF10x, 324 on GF119..GM107 | Falcon.md 8.9 |
| A secure DMEM DMA load and a SET_DMTAG IMEM load are refused (BadArgument) | DMATRFCMD bit 2 marks IMEM blocks secure; SET_DMTAG applies to DMEM only |
| EMEM accesses are limited to the 64 KiB that EMEMC's 16-bit offset can address | HWCFG does not report the EMEM size |
| TLV: a tag may appear once; the last block may end without its padding | The document does not say what a duplicate tag means; a file that ends inside padding still has its whole payload |
| The legacy PMU waits 2 s for the queue registers after start, for a FIFO slot, for the DMEM mutex and for a reply | The document gives no timeouts for the fuc protocol |
| The legacy PMU interrupt service looks at IRQSTAT & IRQMASK; a UAS fault (0x20 with 0x16c bit 31) is reported and 0x16c cleared, the other bits are acknowledged through IRQSCLR | Section 7.7 lists the bits; the masking is the falcon's own rule (14) |
| The legacy PMU runs on the Unsecured generations and on GM200/GM204/GM206 (0x120..0x126), never on GA100 | 7.7: GM20x parts boot nouveau's fuc PMU when no signed PMU image is used |
| The memx TRAIN result is read under mutex owner 3 (memx) through DMEMC auto-increment from the INFO train base | 8.10 names the owner IDs; the read is the same DMEM PIO as the script upload |
| HS v2 runs need app 0 and data offsets on 256-byte boundaries (BadImage otherwise) | The DMA moves 256-byte blocks tagged with their offset |
| HS v1 direct PIO needs a 256-byte aligned non-secure offset (BadImage) | IMEM tags are block numbers |
| The legacy fuc PMU, SEC, CE and video firmware images are not part of the unit: the owner passes the code and data (legacy names `nouveau/nvXX_fucYYY`) | nouveau builds them from its own fuc sources; the document does not contain them |
| `interrupt_pending()` considers interrupt lines 0..15 only | Lines above 15 route through IRQDEST2, which GPU falcons do not use (Falcon.Registers.md) |
| DEVINIT / PRE_OS: IMEM addresses of the boot and main code must be 256-byte aligned (BadImage), the main code is tagged per block from its IMEM address, the BIT 'I' tables must lie inside DMEM (OutOfRange) and the DEVINIT pointers must be 4-byte aligned and must not wrap (BadImage) | IMEM tags are block numbers; the pointers are read as words by the firmware |
| PMU `loader_config` and the original `flcn_bl_dmem_desc` need 256-byte aligned code and data addresses (BadImage) | Their bases hold address >> 8 |
| The WPR builder takes at most the header slots less one (10 images on V0/V1, 20 on V2), each LSF ID once, a signature whose version matches the chip's format and names the same falcon, and (V2) a PKC signature of at most 512 bytes for a secure bootloader; the PMU loader needs a DMEM size of at least 44 bytes | The terminator needs a slot; the HS ACR finds each falcon by its ID |
| Allocating the WPR memory belongs to the family unit: `nv_falcon_wpr_allocation` only computes size, alignment (GM200 0x40000 rounding; GP102+ doubled with the shadow half first) and where the WPR starts | The unit has no video memory allocator |
| After an HS load the WPR bounds are read back; on discrete GPUs they must equal the requested region exactly (FirmwareError otherwise) | A mismatch means the HS ACR protected something else |
| RTOS: one `kernel::Mutex` covers the queues, DMEM port 0 and the sequence table and is released while waiting; a sender waiting for its reply drains the message queue itself, so the protocol works with no interrupt; replies to a command that timed out free its sequence number; messages that answer no waiter are counted (`unsolicited()`) and dropped | The document leaves the threading open; a late reply must not be taken for the next command's |
| RTOS: a malformed message (size under 4 or over 128, past the head) resynchronises the message tail to the head (Protocol); a head outside the queue is reported without touching the tail | The queue cannot be parsed past a bad header |
| `receive()` (the SWGEN0 path) clears IRQSTAT bit 6 before draining rather than after | A message posted between the last read and a late clear would otherwise wait for the next interrupt |
| `nv_falcon_sec2_rtos_stop` disables the falcon even when UNLOAD or the halt wait fails and returns the first failure | Suspend must leave SEC2 stopped either way |
| PMC_ENABLE updates (`pmc_enable`) are serialized by one unit-wide `kernel::Mutex` | Every falcon's reset changes its own bits of the shared register with a read-modify-write; NvFalconThreadsTest loses an engine without the lock |
| FECS unk260 (0x409260) is written only on chipsets 0xc0..0xf1 | Falcon.md says GF100..GK1xx; NVE0Kepler.md says it is not written on GK208 |
| csdata lists: the end pointer is the address of the last word + 4 | NVC0Fermi.md (NVE0Kepler.md words it differently) |
| Every FECS method poll ends early with FirmwareError when INTR_UP bit 0 is raised; `read_error` acknowledges only bits 0 and 19 | The document names those two error bits |
| VPR on GV100 uses the GP102 query | GV100 belongs to the SecureBootSec2 generation, which the document puts with GP102 |
| PGOB: a War00C800 poll timeout or a GK110 table poll timeout is counted (`timeouts`) and the sequence goes on, returning Ok | nouveau's sequence carries on; stopping half-way would leave the power gates in a mixed state |
| DVFS: a zero total count makes no decision; the busy share is capped at 100% | A divide by zero, and counters read at slightly different times |
| Recovery: Host reload for host-loaded falcons, AcrBootstrap or AcrLoadThenBootstrap for LS falcons; FECS/GPCCS go through NvFalconGr | 15.1 |
| FWSEC: the DMEM image starts at `imem_load_size` of the stored image; V3 signatures must lie inside the descriptor from 0x2c; the Turing bootloader goes to the last IMEM blocks (IMEM size - padded size) with its start tag; GA102+ DMA uses tag `imem_virt_base`, secure, boot vector 0; FRTS needs a nonzero, 4 KiB-aligned region below 2^44 | Falcon.md 8.12 and GspRm.md 8.2 (GspRm V2 names a separate DMEM offset field) |
| FWSEC succeeds only with MAILBOX0 0, a zero status field (FRTS 0x001438 bits 31:16, SB 0x001454 bits 15:0) and, for FRTS, WPR2 present at the requested address | A run that leaves no WPR2 did not do what was asked |
| V2 FWSEC whose non-secure and secure code overlap in IMEM is refused (BadImage) | The mirror image would overwrite one with the other |
| The Booter before GA102 is loaded by PIO with the first production signature; its code parts must start on 256-byte blocks | IMEM tags are block numbers |
| FSP: a reply that does not fit (size not a multiple of 4, over 1 KiB, over the buffer, tail below head) is released anyway and reported as Protocol; one mutex makes a command and its reply one exchange | FSP waits for the message queue to be empty; a reply must go to the thread that sent the command |

### Facts the document leaves open, settled from nouveau (read-only reference, not copied)

| Fact | Used in |
|---|---|
| The bind-state polls are the same for the PMU variant; the "with interrupt" condition (IRQSTAT bit 3) applies to SEC2 (GP102, TU102) and GSP (GV100, TU102, GA100), not to the PMU | `NvFalconConfig::bind_interrupt`, `bind_instance` |
| GM200 PMU reads the bind state through ICD RSTAT 3; GP102+ PMU binds through the PMU registers but reads the state from 0x0dc | `NvFalconConfig::bind_state` |
| Reset kinds: PMU GM200 = PMC only, PMU GP102+ = engine reset only (debug register 0x10ac08); SEC2 GP102/TU102/GA102 = PMC and engine reset (debug falcon + 0x408; GA102 adds the reset preparation); GSP GV100..GA102 = engine reset only (GA102 adds the preparation); NVDEC GM107 = PMC (debug + 0xd00); NVDEC GA102 = PMC with the preparation, no engine reset | `nv_falcon_config` |
| The bind sequence writes NXTCTX before DEBUG1 bit 16 and ENGCTL bit 3; the request takes effect with ENGCTL | `bind_instance`, model assumption A6 |
| The VBLANK wait of a memx script picks the head with the largest active area (width x height); memx exists only below chipset 0xd0; TRAIN only on GT215 | `NvFalconMemx::vblank`, `train` |
| The SEC2 `-1` firmware variants exist for GP102..GP107 (0x132..0x137) and are tried first | `nv_falcon_firmware_names` |
| GP108 and later use `flcn_bl_dmem_desc_v2`; GM20B and GP10B the original descriptor with 256-byte shifted bases | `nv_falcon_bl_desc_kind` |
| HS signatures (`sig_prod_offset`, `sig_dbg_offset`, `sig_prod_offset` v2) are file offsets; the patch location is an offset into the image (`data_offset` region) | `nv_falcon_parse_hs_v1/v2` |
| `lsf_signature_v2` is the `signature` member of `lsb_header_v2`: its fields are at the LSB header's offsets less 8 (falcon_id 0x08, prd/dbg present 0x0c/0x0d, depmap_count 0x878, ls_ucode_version 0x880) | `nv_falcon_parse_lsf_signature` |
| The GM200 FECS/GPCCS BL descriptor bases are those of the document; SEC2 `code_entry_point` is the app IMEM entry for both the original (`-1`) and later images | `NvFalconWprBuilder` descriptors |
| HS steps: Tegra MAILBOX0 0 / IRQSCLR 0x10; GP10x unload MAILBOX0 0x1d; GV100 unload 0 / 0; TU1xx and GA10x steps 0 / 0 | `nv_falcon_acr_chip` |
| The V2 generic headers carry version 2 and the structure size; `lsb_header_v2` is {4, 2, 4944} | `NvFalconWprBuilder::write` |
| Tegra reads its WPR carve-out before the load (the blob must fit) and its ACR descriptor gets only the blob's base and size | `nv_falcon_acr_load`, `nv_falcon_write_acr_desc` |
| Only the first load step (load or AHESASC) gets the ACR descriptor; ASB and the unload image run with their data as shipped | `nv_falcon_acr_load`, `nv_falcon_acr_unload` |
| The blob is written at the start of the allocation (the shadow half on GP102+); the WPR proper starts at its middle | `nv_falcon_wpr_allocation`, `nv_falcon_acr_region` |
| The VBIOS falcon ucode descriptor header: bit 0 = valid (required), version in bits 15:8, size in bits 31:16 | `nv_falcon_parse_vbios_ucode_desc` (from GspRm.md 8.2.1, not a reference) |
| The FSP boot status register of GB100/GB102 is 0x0200bc, as on GH100 (the document names only GH100 and GB202); checked in `nvidia-open-gpu-kernel-modules` 570.144 `gb100/dev_therm.h` | `nv_falcon_fsp_boot_register` |

## Integration requests

### R1: a ThreadSanitizer run of `test:` lines in the check script
- File: `scripts/driver-unit-check.sh` and `scripts/driver_units.py` (the `test:` line parser)
- Change: accept a trailing `tsan` flag on a `test:` line of `Driver.unit`; for such a test, build it a second time with `-fsanitize=thread`
  instead of `-fsanitize=address,undefined` (into `build/hosttmp/<unit>/tests/<Name>Tsan`) and run it as part of the tests stage. This
  unit would then mark `NvFalconThreadsTest`, `NvFalconFspTest` and `NvFalconRtosTest` with `tsan`.
- Why: contract 7.3 and 8.6 ask for the threaded tests to pass under TSan; the check builds with ASan and UBSan only.
- Without it: the unit passes the check; the TSan runs are made by hand with the commands under How to check (clean on 2026-12-22).

### R2: loongarch64 build flags make the compiler driver warn on every source
- File: `cmake/` (the toolchain or flag setup that `build-loongarch64` is configured with: the target triple and `-mabi`/`-target-abi`)
- Change: make the target triple and the requested ABI agree (pick a triple whose implied ABI is `lp64s`, or stop passing the ABI
  separately where the triple already gives the one the kernel needs), so that the compiler driver no longer prints
  "warning: triple-implied ABI conflicts with provided target-abi 'lp64s', using target-abi".
- Why: contract 8.6 requires a compile without warnings on every architecture; the warning is printed twice for each of this unit's
  15 sources (30 in all), and for every other unit's too.
- Without it: the unit compiles and links its code for loongarch64 correctly (the driver uses `lp64s`, as intended); x86_64, aarch64 and
  riscv64 compile with 0 warnings.

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon --clean
```

compiles the 15 sources with the kernel flags of x86_64, aarch64, riscv64 and loongarch64 and runs the 13 host tests with ASan and UBSan.
One test by name:

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon --no-compile --test NvFalconRtosTest
```

Tests: NvFalconCoreTest, NvFalconFirmwareTest, NvFalconLegacyTest, NvFalconLoaderTest, NvFalconDevinitTest, NvFalconAcrTest,
NvFalconRtosTest, NvFalconGrTest, NvFalconPowerTest, NvFalconVprTest, NvFalconGspBootTest, NvFalconFspTest, NvFalconThreadsTest.
NvFalconThreadsTest (four falcons on four threads), NvFalconRtosTest (six senders and a drainer) and NvFalconFspTest (four threads on one
FSP) run threads, and were also run under ThreadSanitizer (the check builds with ASan and UBSan only, R1). For T in Threads, Fsp and Rtos
(Fsp adds `NvFalconFsp.cpp`, Rtos `NvFalconRtos.cpp`):

```bash
TMPDIR=$PWD/build/hosttmp g++ -std=c++20 -O1 -g -fsanitize=thread -pthread -I src -I tests -o build/hosttmp/NvFalcon${T}TestTsan \
    tests/NvFalcon${T}Test.cpp tests/HostThreads.cpp src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.cpp \
    src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.cpp
```

All three ran clean on 2026-12-22. `generate_tables.py` rewrites the three generated headers in place; running it must leave them
unchanged (checked on 2026-12-22).

On real hardware, the unit logs nothing of its own (a library: its owner reports). Look first at the `NvFalconStatus` its owner's first
call returns: `probe()` of the PMU (DeviceLost or PrivBlocked means the falcon's PMC bit or PRIV mask is not open), then `reset()`
(Timeout in the scrubbing wait), then the HS ACR load's MAILBOX0 (`NvFalconBootResult`) and the WPR bounds read back. On a halt,
`read_trace()` and `read_exception()` give the PC trace and the exception cause name (`nv_falcon_exception_name`).
