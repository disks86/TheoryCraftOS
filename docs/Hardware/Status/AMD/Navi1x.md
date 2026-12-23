# AMD Navi 1x (RDNA 1): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/Navi1x/` (manifest `Driver.unit`, name `AmdNavi1x`, `arch: all`, needs
`AMD/AmdgpuCore` and `AMD/FirmwarePspSmu`; namespace `hardware::amd_navi1x`, prefix `AmdNavi1x`) is written from
[docs/Hardware/AMD/Navi1x.md](../../AMD/Navi1x.md) and its companions. It is **not registered** (no `register:` line, no
`AmdNavi1xRegistration.cpp`), so it is compiled for every architecture but is in no kernel image's driver list and offers nothing
upward yet: there is no `IDriverInstance`, no BAR mapping and no 7.1 sequencer that ends in a working device, and a driver that binds
and then does nothing would hide the adapter from the existing code. **State: incomplete.** The building blocks below (identification,
registers and access patterns, NBIO, golden registers, constants, RLC, CP, MQDs, KIQ, the memory hubs and TLB flushes, SDMA, IH,
submission, resets, gating, the VF mailbox, the PSP register path, the KFD values and debugger sequences) are complete against the
unit's register, CP, SDMA and SMU models. **Nothing has ever run on hardware.**

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| 5.1, 5.3 registers; 7.4 golden tables; 7.6/7.8 clear-state extents; Navi1x.Structures.md layouts | `generate_registers.py` → `AmdNavi1xRegisters.hpp` (703 registers, 3352 fields), `AmdNavi1xGoldenTables.hpp`, `AmdNavi1xStructures.hpp` | all | complete (regenerated in the review: byte-identical; every offset and field checked against the companion) |
| 1.1-1.3, 3, 7.5 GC information, 8 firmware names, 12 display resources, 15.3 CG/PG flags, 15.6 peak clocks and interface versions, 17.1 target versions | `AmdNavi1xChip.hpp/.cpp` | AmdNavi1xChipTest | complete |
| 1.3, 5.1, 7.1 step 1: IP layout from the discovery table or the fixed table | `AmdNavi1xDiscovery.hpp/.cpp` | AmdNavi1xDiscoveryTest (bit flips, truncation) | complete against amd_core's discovery builder |
| 4.1 doorbells | `AmdNavi1xDoorbells.hpp` | AmdNavi1xIhTest, AmdNavi1xMqdTest, AmdNavi1xSdmaTest | complete |
| 4 BAR mapping (BAR 5, 0, 2), the driver instance, registration | none | none | **not implemented** (see the open gaps) |
| 6.1-6.5, 6.7, 6.8 guarded writes, 15.2 clock counter | `AmdNavi1xGc.hpp/.cpp` | AmdNavi1xGcTest (threads, TSan) | complete against the device model |
| 6.6, 10.4 register packets, 10.5 KIQ packets, 10.6 ring test | `AmdNavi1xKiq.hpp/.cpp` | AmdNavi1xKiqTest (threads, TSan) | complete against the CP model |
| 6.8 VF mailbox, access routing, FLR | `AmdNavi1xVf.hpp/.cpp` | AmdNavi1xVfTest (threads, TSan) | complete against the host and RLC models; routing the other classes' writes through it belongs to the missing 7.1 sequencer |
| 7.1 overall order, 7.3 graphics bring-up, 7.8 queue-side allocation and clear-state submission | none | none | **not implemented** |
| 7.2, 15.5 NBIO | `AmdNavi1xNbio.hpp/.cpp` | AmdNavi1xNbioTest | complete (R1 for amd_core's NBIO 2.3 layout) |
| 7.4 golden registers, 10.8 SDMA golden tables | `AmdNavi1xGolden.hpp/.cpp` | AmdNavi1xGoldenTest | complete |
| 7.5, 7.7 constants and TCP harvest | `AmdNavi1xConfig.hpp/.cpp` | AmdNavi1xConfigTest | complete |
| 7.6 RLC, clear-state stream | `AmdNavi1xRlc.hpp/.cpp` | AmdNavi1xRlcTest | complete |
| 7.6 backdoor autoload steps 1, 2, 7 (Navi1x.RlcAutoload.md) | `AmdNavi1xAutoload.hpp/.cpp`, `generate_autoload.py` → `tests/data/AmdNavi1x/AutoloadToc.inc` | AmdNavi1xAutoloadTest (every truncated prefix, every bit flip) | complete; the GTT buffer is the missing sequencer's |
| 7.8 register side, 7.9 legacy ring | `AmdNavi1xCp.hpp/.cpp` | AmdNavi1xCpTest | complete |
| 8 firmware loading (PSP path, direct load, save/restore lists) | none | none | **not implemented** |
| 9.1-9.6 memory hubs, HDP, TLB, faults | `AmdNavi1xGmc.hpp/.cpp` | AmdNavi1xGmcTest (threads, TSan) | complete; allocating the page tables and the dummy page is the missing sequencer's |
| 10.2, 10.3, 10.7 queue resets: MQDs and the KIQ commit | `AmdNavi1xMqd.hpp/.cpp` | AmdNavi1xMqdTest | complete |
| 10.4, 10.6, 11.9 `EVENT_WRITE`, 11.10 barriers: submission | `AmdNavi1xSubmit.hpp/.cpp` | AmdNavi1xSubmitTest (threads, TSan) | complete against the CP model |
| 10.7 soft reset, wait for idle, preemption | `AmdNavi1xGfxReset.hpp/.cpp` | AmdNavi1xGfxResetTest | complete |
| 10.8 SDMA 5.0, 9.5 SDMA GART flush | `AmdNavi1xSdma.hpp/.cpp` | AmdNavi1xSdmaTest (threads, TSan) | complete against the SDMA model |
| 10.9 rings, priorities, cleaner shader | `AmdNavi1xRings.hpp/.cpp` | AmdNavi1xRingsTest | complete except the cleaner program (not in the document) |
| 11.1-11.9, 11.11-11.14 rendering and compute state | none | none | **not implemented** |
| 12 display, 13 VCN/JPEG | none (display counts only, in `AmdNavi1xChip`) | none | **not implemented** (through the DisplayCore and VideoCodecs units) |
| 14 IH | `AmdNavi1xIh.hpp/.cpp` | AmdNavi1xIhTest | complete |
| 14.2 protected IH writes through the PSP, the firmware unit's PSP | `AmdNavi1xPsp.hpp/.cpp` | AmdNavi1xPspRegisterTest, AmdNavi1xResetTest | complete against the firmware unit's PSP model |
| FirmwarePspSmu device over the unit, SMU mailbox | `AmdNavi1xFwDevice.hpp/.cpp` | AmdNavi1xResetTest | complete |
| 15.1 reset | `AmdNavi1xReset.hpp/.cpp` | AmdNavi1xResetTest | complete against the SMU/PSP model |
| 15.4 gating sequences | `AmdNavi1xGating.hpp/.cpp` | AmdNavi1xGatingTest | complete; the SMU side (GFXOFF messages, bracketing) is not implemented |
| 15.6 SMU bring-up and thermal | none | none | **not implemented** |
| 16 quirks | spread over the files above | as above | the kernel-side rows are implemented except those that need the missing parts; user-mode rows need section 11 |
| 17.1 device values, CWSR sizes, trap-handler buffers and registers, debugger sequences 1-5 | `AmdNavi1xKfd.hpp/.cpp` | AmdNavi1xKfdTest (threads, TSan) | complete against the device model (added in the review) |
| 17 the rest (the values a user-mode driver needs through the ioctl interface) | none | none | **not implemented** (needs the driver instance) |
| models | `tests/FakeAmdNavi1xDevice.hpp` (BAR, safe mode, CAM, SE/SA and VMID banks), `tests/FakeAmdNavi1xCp.hpp` (PM4 CP), `tests/FakeAmdNavi1xSdma.hpp`, `tests/FakeAmdNavi1xSmu.hpp` | all | - |

The test descriptions of each file are in "How to check" below.

## Never run on hardware

Everything above has been tried only against the register models, which are a second reading of the same document: they prove the
code agrees with the document, not that the document agrees with the chip. No QEMU machine models a Navi 1x GPU. Because the unit is
not registered, no kernel image of any architecture reaches it today: it is compiled with the kernel flags of x86_64, aarch64,
riscv64 and loongarch64 by the unit check only.

## Open gaps

| Gap | Cause |
|---|---|
| Driver instance, BAR mapping, registration, the 7.1 sequencer (7.3, 7.8 queue side, page tables and dummy page, routing a VF's writes), firmware loading of section 8, the SMU bring-up of 15.6 and the SMU side of 15.4, display and video through their units, section 11, the rest of 17 | Not implemented yet: implementable parts of the document still missing (the unit is incomplete). |
| loongarch64 compile warnings | The check reports two warnings per source on loongarch64, all "triple-implied ABI conflicts with provided target-abi 'lp64s'" from the toolchain flags of the loongarch64 build, none from the unit's code; x86_64, aarch64 and riscv64 compile with 0 warnings. |
| Debugger stall writes the whole `SPI_GDBG_WAVE_CNTL` | 17.1 step 1 says "set `STALL_VMID` = 1 << vmid" and "clear it"; the unit writes the register (`STALL_RA` 0) rather than a read-modify-write. |
| Debugger exception override bits | 17.1 step 3 accepts only the address-watch exception; the unit takes the KFD mask value (`KFD_DBG_TRAP_MASK_DBG_ADDRESS_WATCH`, 0x80, AmdgpuCore.Kfd.md) as the `EXCP_EN` bit, as the mask is passed to the register unchanged. |
| `GRBM_CNTL` and `DB_RING_CONTROL` offsets | Section 7.5 uses both, but `Navi1x.KernelRegisters.md` does not list them. Taken from the GC 10.1 register header of the reference tree as facts: `GRBM_CNTL` = GC segment 0 word `0x0DA0` (MMIO `0x8000`), `READ_TIMEOUT` [7:0]; `DB_RING_CONTROL` = segment 0 word `0x13BB` (MMIO `0x986C`), `COUNTER_CONTROL` [1:0]. They sit in `AmdNavi1xConfig.hpp` by hand; the companion should gain them, and the generator would then emit them. |
| Cyan Skillfish `GB_ADDR_CONFIG` constant decodes to four shader engines | (`NUM_SHADER_ENGINES` [20:19] = 2 in `0x00100044`). The render-backend map of 7.5 step 3 walks the decoded SE count, so on Cyan Skillfish it walks four. The document does not say whether the loops take the SE count from the register or from the GC information; on the discrete chips both agree. Without the Cyan Skillfish `gpu_info` file (document section 19) the layout is unknown, so `layout_from_gc_info` returns false and a caller must supply the discovery table's values. |
| Cyan Skillfish without a discovery table | no GC information (document section 19), no PSP/SMC/VCN images. |
| `PA_SC_BINNER_EVENT_CNTL_3` | is named in 7.4 as a safe-mode register but appears in no Navi 1x golden table and not in the register companion: the generator flags it by name if it ever appears. |
| Thermal probe | no register-level temperature in the companion; an `IGpuProbe` needs the SMU metrics table (15.6). |
| SMN field positions of 15.5 | The document gives the SMN addresses but not the positions of most fields. Taken from the NBIO 2.3 register header of the reference tree as facts: `PCIE_CONFIG_CNTL` `CI_SWUS_MAX_READ_REQUEST_SIZE_MODE` [27], `_PRIV` [29:28]; `CPM_CONTROL` gate enables at bits 0, 1, 5, 6, 7, 8; `PCIE_CNTL2` `SLV/MST/REPLAY_MEM_LS_EN` at 16, 18, 19; `PCIE_LC_CNTL7.LC_NBIF_ASPM_INPUT_EN` [4]; `NBIF_MGCG_CTRL_LCLK.NBIF_MGCG_REG_DIS_LCLK` [12]; `PCIE_LC_CNTL3.LC_DSC_DONT_ENTER_L23_AFTER_PME_ACK` [23]; `DEVICE_CNTL2.LTR_EN` [10]; `PSWUSP0_PCIE_LC_CNTL2` `LC_ALLOW_PDWN_IN_L1` [17], `_L23` [18], `LC_RCV_L0_TO_RCV_L0S_DIS` [21]; `PCIE_LC_CNTL6` `LC_L1_POWERDOWN` [21], `LC_RX_L0S_STANDBY_EN` [31]; `EP_PCIE_TX_LTR_CNTL.LTR_PRIV_MSG_DIS_IN_PM_NON_D0` [14]. The companion should gain an SMN table. |
| `ADDRESS_CLAMP` on all four CP engines | 7.8 says the clamp is set "only on some engines"; the reference sets it on PFP, CE, ME and MEC alike, and so does `cp_load_engine`. |
| Time limits the document does not give | Releasing graphics waits for `CP_STAT` = 0 for at most 100 ms (`kCpIdleTimeoutUs`), the limit 7.6 uses for the same register. |
| A dead device during NBIO init | is recognised only by `PCIE_LC_LINK_WIDTH_CNTL` reading all-ones (the PCIE pair itself cannot tell); the other SMN steps would otherwise "succeed" on a device that is gone. |
| `CP_PQ_WPTR_POLL_CNTL` and `CP_PQ_STATUS` | (10.3 steps 2 and 10) are not in `Navi1x.KernelRegisters.md`. Their offsets (MMIO `0x0C20C`, `EN` [31]; `0x0C2E0`, `DOORBELL_ENABLE` [1]) are taken from the sibling `Navi2x.KernelRegisters.md` (same GC 10 CP block); they sit in `AmdNavi1xMqd.hpp` by hand. The companion should gain them. |
| `GCVM_L2_CNTL3` reset default | 9.3 step 4 modifies the register from its reset value, which the document does not give; the hub reads the register at its first init and keeps that value for every later init (a re-init after a disable starts from it too). |
| VF skips of 9.3 | The document says a VF "skips the system aperture and L2 programming"; the unit reads that as the AGP base/bottom/top, the system-aperture low/high and default address (step 2) and step 4 (L2), and skips the L2 part of the disable. |
| Hubs not through `AmdCoreVmHub` | The core's hub differs from Navi1x.md in four places: the VF skip rules above, `L2_CNTL3` from its reset default, `ENABLE_ADVANCED_DRIVER_MODEL` cleared on disable, and the GFXHUB `REQ` read-back before the ACK poll of GC < 10.3 (9.5). The unit programs the hubs itself and reuses the core's page tables. An optional integration for later: the core could gain the read-back and the VF rules, and the unit would then use it. |
| Per-context fault interrupts | (9.6) are enabled on contexts 0-15 as one block; the document names the bits but not the contexts. |
| The MMHUB semaphore on a VF | is taken as on bare metal (the document gives no VF exception). |
| Ring VM flush semaphore interval | the ring `WAIT_REG_MEM` on the semaphore uses 0x20 (`kSemaphoreWaitInterval`), the interval of 6.6; 9.5 gives none. |
| `WAIT_REG_MEM` reference masking | The split write-then-wait compares against `reference & mask`, since the written TLB request has bits outside the ACK mask; the CP model in `tests/FakeAmdNavi1xCp.hpp` compares `(value & mask) == (reference & mask)`, an assumption about the CP the document does not state. |
| Autoload buffer size | 7.6 step 2 sizes the buffer as the larger of the image sizes' sum and the end of `RLC_SPP_CAM_EXT`. On the Navi 14 TOC that is 0x1A7000 bytes, but the rewritten CP_MEC entry ends at 0x442000 (and CP_MES at 0x800000 + its size); the unit also covers the end of every entry it fills (0x442000 on Navi 14). Whether the RLC reads past the document's size is not known. |
| Autoload TOC copy | The copy is the TOC region as read (header included), truncated to the `RLC_TOC` entry's size (1 KiB of the 1.5 KiB region on every chip), with the CP offset fields rewritten in place; a rewritten entry beyond the truncated copy is not patched. The document's section 19 gap on the TOC header applies. |
| Split write-then-wait polling interval | 6.6 gives the interval of the combined packet (0x20); the split `WAIT_REG_MEM` uses the same value as an assumption. |
| KIQ fence time limits | Navi1x.md gives none; `AmdNavi1xKiq` uses amd_core's (`AmdCoreKiq::kPollUs`, `kSleepUs`, `kRetries`). Queue dequeue/reset waits use 100 ms (`kQueueTimeoutUs`), the limit of 7.6. |
| Graphics queue reset under SE broadcast | 10.7 says `CP_VMID_RESET` is written "with broadcast"; the unit reads that as `GRBM_GFX_INDEX` SE/SA/instance broadcast and restores the full broadcast afterwards. |
| MQD reset defaults | only `CP_HQD_PERSISTENT_STATE` and `CP_HQD_IB_CONTROL` are read back from the hardware (the two 10.2 names); every other field is written from the document. |
| `SET_RESOURCES` word 1 | written as 0 (VMID mask 0, queue type 0) as 10.5 gives it for Navi 1x; amd_core's writer adds `UNMAP_LATENCY` 0xA, so the unit emits the packet itself (`emit_set_resources`). |
| SDMA on a VF | 10.8 says a VF skips "the parts it cannot write"; the unit skips step 1 (`UTCL1_CNTL`) and steps 8-11 (`GFX_IB_CNTL`, `F32_CNTL`, `UTCL1_PAGE`, `CNTL` UTC bit) and keeps the NBIO doorbell range. |
| SDMA limits the document does not give | the freeze and preemption waits use 100 ms (`kSdmaWaitUs`), the limit of 7.6. |
| SDMA reset read pointer | after a reset step 3 writes the saved read pointer into both `RB_RPTR` and `RB_WPTR` (the ring restarts where it stopped); the document gives the saved value but not which step uses it. |
| SDMA GART flush packet | 9.5 says "a job on the SDMA ring" without naming a packet; the unit writes the GFXHUB request through `SRBM_WRITE` and polls the ACK with `POLL_REGMEM` (interval 10, retry 0xFFF), not amd_core's `VM_INVALIDATION` packet. |
| The SDMA model | (`tests/FakeAmdNavi1xSdma.hpp`) assumes the engine runs only un-halted with `RB_ENABLE`, writes its read pointer back in bytes, and sets `FROZEN` on `FREEZE`; the document states the driver side only. |
| Graphics soft reset and wait for idle limits | 10.7 gives no time limit for the idle wait; the unit uses 100 ms (`kIdleTimeoutUs`). |
| Cleaner shader program | 10.9 gives the eligibility rule and the packet but only names the reference header for the 62-dword program, which is not transcribed. `AmdNavi1xCleanerShader::install` takes a program a caller placed in video memory; without one `SET_RESOURCES` gets address 0 and no job emits `RUN_CLEANER_SHADER`. |
| Mode 1 on Navi 1x goes through the PSP | 15.1 says "SMU mode 1 reset", but `Navi1x.Smu.md` lists no `Mode1Reset` message (only EnterBaco 0x18, ExitBaco 0x19, PrepareMp1ForReset 0x33), and the firmware unit's Navi10 back end has none. The reset sends the SMU message when the back end has it and otherwise the PSP's MODE1_RST (FirmwarePspSmu.md 8.12, 500 ms). The PSP must be initialised (its four buffers need the memory layer, `IAmdNavi1xGpuMemory`), so a reset before the memory layer exists can only be the PCI reset. |
| `RCC_BIF_STRAP0` | (15.6, the BACO capability strap, NBIO segment 2 word 0, `STRAP_PX_CAPABLE` [7]) is not in `Navi1x.KernelRegisters.md`; it sits in `AmdNavi1xReset.hpp` by hand (`kRccBifStrap0` = MMIO 0x3480). |
| THM layout reused | The SMU power code of the firmware unit takes a THM layout; it has one only for THM 11.0.2, and the unit passes that one for every Navi 1x chip after checking at compile time that its three registers (`THM_BACO_CNTL`, `THM_THERMAL_INT_ENA`, `THM_THERMAL_INT_CTRL`) are where `Navi1x.KernelRegisters.md` puts them. Cyan Skillfish (no BACO) gets none. |
| Discovery against the generated tables | The register offsets of the unit are absolute (generated from the bases of 5.1), so a discovery table whose bases differ in a segment the unit uses is refused (`kBaseMismatch`) rather than followed; a minor IP revision different from 1.3 is accepted and recorded in `revision_differs`. A real board with other bases would need relocatable register offsets. |
| amd_core's fixed Cyan Skillfish table | has NBIO bases (0x14, 0xD20, 0x10400) other than those of 5.1; the unit uses its own fixed layout from 5.1 and does not call amd_core's. |
| Shared test fakes | `AmdNavi1xDiscoveryTest` includes amd_core's `tests/FakeAmdCoreDiscovery.hpp` and `tests/FakeAmdCoreDevice.hpp` read-only; a change there can break this test. |
| The PSP/SMU model | (`tests/FakeAmdNavi1xSmu.hpp`) answers every SMU message at once, keeps the sOS ready unless a test clears it, and brings the chip back 20 ms after the PSP's 500 ms wait; the document gives no reset duration. |
| `PROG_REG` command body | FirmwarePspSmu.md names `GFX_CMD_ID_PROG_REG` (0xB) and the register ids but not the body; taken from the reference's `psp_gfx_cmd_reg_prog` as a fact: two dwords, the value first, then the id. FirmwarePspSmu.md should gain it. |
| `ACQUIRE_MEM` size high | 10.4 gives `0xFFFFFF`, 11.10 gives `0xFF`; the unit writes `0xFFFFFF` (`kAcquireMemSizeHi`), the 10.4 kernel value, for both. The document should settle it. |
| Barrier wait | 11.10 gives no poll interval or engine for the `WAIT_REG_MEM` after the end-of-pipe event; the unit uses the 10.4 fence-wait interval 4 on the ME (the parser is held by the following `ACQUIRE_MEM`/`PFP_SYNC_ME` of step 4). The end-of-pipe event is taken to make the step-3 shader waits unnecessary ("the event also waits for all shader stages"). |
| Pipeline sync engine | 10.4 gives the `WAIT_REG_MEM` fields but no engine; the unit waits on the PFP of a graphics ring (as amd_core's frame does) and on the ME of a compute ring. |
| Context-save area | 10.4 says the GDS backup address is "the page-aligned tail of the CSA"; the unit takes the end of the area minus the GDS size rounded up to 4 KiB, requires a 4 KiB aligned area that holds the 4 KiB metadata before that, and refuses an area where the rounded tail no longer fits. A fresh buffer writes zeroed records; the saved records of a preempted buffer are the caller's. The CSA size and the GDS size of a chip are not in the document. |
| Submission frame order | 10.4 lists the packets but not one frame's order; `emit_job` follows the 10.4 frame of AmdgpuCore.md that amd_core's `emit_kernel_job` uses, with the context-save records just before the first preemptible buffer. |
| Unsolicited mailbox events | The interrupt half acts on FLR_NOTIFICATION and UNRECOV_ERR_NOTIFICATION only and acknowledges nothing: any other event stays in `RCV_DW0` for the request that waits for it (amd_core's exchange acknowledges what it expects). AmdgpuCore.md 6.7 does not say what a VF does with other unsolicited events (QUERY_ALIVE, the RAS notifications). After an FLR the function is put back into runtime mode and must ask for init access again. |
| The CP model's buffers and memory waits | (`tests/FakeAmdNavi1xCp.hpp`): with `run_ibs` a buffer's packets run at once from memory (no nesting); with `memory_waits` a failed memory `WAIT_REG_MEM` stalls the ring for good; `RELEASE_MEM` writes its value at once. The document states only the driver side. |
| Shared test fakes (PSP) | `AmdNavi1xPspRegisterTest` includes the firmware unit's `tests/FakeAmdFwGpu.hpp` and `tests/FakeAmdFwPsp.hpp` read-only. |
| The open gaps of the document's section 19 | The open gaps of the document's section 19 (minor IP revisions, `SDMA0_CNTL` reset value, gpu_info versus discovery, the RLC autoload TOC header) apply unchanged. |

## Integration requests

### R1: `RCC_DOORBELL_APER_EN` in amd_core's NBIO 2.3 layout
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp (`kNbio23`, the `doorbell_aper_en` and
  `doorbell_aper_en_bif_doorbell_aper_en` members)
- Change: `Reg{2, 0x00C0}` and `Field{0, 1}` in place of `Reg{}` and `Field{}` (AmdgpuCore.Registers.md lists
  `RCC_DEV0_EPF0_0_RCC_DOORBELL_APER_EN` at NBIO segment 2 word `0x00C0`, `BIF_DOORBELL_APER_EN` [0]).
- Why: `AmdCoreNbio::enable_doorbell_aperture` returns `kAbsent` on NBIO 2.3, so Navi 1x (7.2 step 6) cannot use it.
- Without it: `AmdNavi1xNbio::hardware_init` writes the register itself when amd_core reports it absent (tested in
  `AmdNavi1xNbioTest`); once applied, the core's path is taken and the local write is dead code that can be removed.

### R2: `amd_fw::kMode1WaitUs` defined twice
- Files: src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp (line 225) and AmdFwSmuPower.hpp (line 43).
- Change: define the constant once (for example in AmdFwSmuPower.hpp only, and include it from AmdFwPsp.hpp), or give the PSP's its
  own name.
- Why: both headers define `inline constexpr uint64_t kMode1WaitUs` in `hardware::amd_fw`, so one file cannot include both.
- Without it: only `AmdNavi1xPsp.cpp` includes AmdFwPsp.hpp; the rest of the unit sees the PSP through `IAmdNavi1xPspReset`.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi1x --clean
```

One test by name: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi1x` builds and runs every test of the
manifest; a single one is built from its `test:` line (`python3 -I scripts/driver_units.py test-command <Test> --unit <folder>` prints
the sources and flags) with the flags of `tests/run_host_tests.sh`.

Last run (review after pass 6): compile x86_64, aarch64, riscv64: ok (23 sources, 0 warnings); loongarch64: ok (23 sources, only the
toolchain ABI warning above); the twenty-two tests passed under ASan/UBSan. Every test was also built with `-fsanitize=thread` and run
clean (the review fixed a race in the CP model: its memory stores are now atomic, as the device's DMA is). The tests with threads:
AmdNavi1xGcTest, AmdNavi1xKiqTest, AmdNavi1xGmcTest, AmdNavi1xSdmaTest, AmdNavi1xSubmitTest, AmdNavi1xVfTest, AmdNavi1xKfdTest.

On real hardware there is nothing to look at yet: the unit does not bind to a device.

| Test | What it covers |
|---|---|
| `AmdNavi1xChipTest` | Every PCI ID and neighbours, discovery/PSP by device, strap and external revisions with every range edge, GFXOFF and "wks" rules, every firmware name and the images a chip lacks, peak clocks for every PCI revision class, IP versions, limits, display resources, CG/PG flags. |
| `AmdNavi1xGcTest` | Exact write sequences of both selectors, safe mode skipped/acknowledged/timed out (100 ms on the fake clock)/dead device, the CAM in both outcomes and on a VF, guarded writes accepted/refused/timed out, the clock counter with a carry and on Cyan Skillfish, write-on-change, four threads racing both selectors (no thread sees another's selection). |
| `AmdNavi1xGoldenTest` | Table sizes and safe-mode flags, every chip's plan, every row of every table checked against an independent walk, safe mode around the named rows and its time-out, the VF guarded path and its refusal (stops the table), the SPM write sequence and count, masked SPM rows, `with_spm` off. |
| `AmdNavi1xRlcTest` | Each primitive's writes and waits, PSP bring-up (late, never, CP busy, dead device), direct load (dword order, version, truncated image writes nothing), backdoor checks, the VF guarded pointer and its refusal, every word of the clear-state stream and a buffer one word short. |
| `AmdNavi1xCpTest` | Halt/release with a late and a never-idle CP, compute halt, the KIQ's two writes and range checks, direct load of all four engines (kept bits, jump-table stream, cache time-out, bad arguments), the legacy ring's exact 16 writes and the 1 ms wait, argument checks. |
| `AmdNavi1xNbioTest` | Link workarounds per chip and width, write-on-change, ASPM enable/disable, the ASPM programming order with and without LTR, gating bits, `BIF_FB_EN`, the 7.2 sequence on bare metal and on a VF, the self-ring aperture, a dead device. The fake BAR models the SMN space behind the PCIE pair. |
| `AmdNavi1xGatingTest` | The graphics enable order on Navi 10, Navi 12's light sleep and the disable order, the 24/20 workaround registers and `SM_MODE`, idempotence, no 3D coarse-grain, Cyan Skillfish untouched, the RLC time-out, GFXOFF, perfmon, SDMA per instance, ATHUB, MMHUB (and its skip on 2.0.3 and a VF), HDP. |
| `AmdNavi1xIhTest` | Both bring-up orders with hand-computed register values, the protected path refused at each of its five writes, bus-master failure, a bad ring, a dead device, disable, gating, servicing (doorbell write of the read pointer, the overflow pulse on a 4 KiB ring), classification of every source, the source table (full, sealed, VF), every interrupt enable and its range checks. |
| `AmdNavi1xMqdTest` | Every word of the compute MQD (normal, high priority, KIQ without doorbell; nothing outside the 512 dwords), every bad setup refused with the buffer untouched, the graphics MQD, the exact register order of the KIQ commit (idle, dequeued first, a dequeue that never ends, a VF, no doorbells, bad arguments writing nothing), the reset defaults, both queue resets and their time-outs. |
| `AmdNavi1xKiqTest` | Against an independent PM4 command-processor model (`tests/FakeAmdNavi1xCp.hpp`, fed by the KIQ doorbell): every packet word of register write/read, write-then-wait combined and split for each microcode version one short of the limit, the emitters per ring kind, the fence with the interrupt, all KIQ packets and their argument refusals, a dead CP (time-outs with and without sleeping, the read slot kept), a ring not ready, a full ring, no write-back slot, the ring test passing and timing out, four threads sharing the KIQ. |
| `AmdNavi1xGmcTest` | Register offsets and strides of both hubs, page geometry and PTE flags against amd_core, MC location (not ready, placement), the exact init sequence of both hubs on bare metal and on a VF from hand-computed values, the options, refusals writing nothing, disable (VF and bare metal) and the kept `L2_CNTL3` default, fault bits, the enable order and a failing enable, the HDP paths, direct flushes (read-back, ACK and semaphore time-outs, a dead device, four threads on the MMHUB semaphore), the KIQ route against the CP model for new and old firmware (masked split wait), a ring not ready and a stalled KIQ, the SDMA route, every word of the VM-flush and HDP-flush packets and a writer one word short, the engine map, PASID tables and flushes, faults (stale first status read, IV decode, acknowledge). |
| `AmdNavi1xAutoloadTest` | The three companion TOCs (generated) parsed row by row, the header word that looks like an entry, the CP rewrite (CP_CE at 0xD0000), the buffer sizes (0x54F000, 0x442000 on Navi 14), every refusal (size, version, region outside the file, wrap-around offset, header only, cut entry, duplicate, 25-bit overflow, identifier 38), the filled buffer byte by byte with truncation, zero fill and the TOC copy, refusals leaving the buffer untouched, every truncated prefix, every bit flip of the header and the region under ASan, the IC pointers in order, their time-out and a missing entry. |
| `AmdNavi1xSdmaTest` | Against an independent SDMA 5.0 model (`tests/FakeAmdNavi1xSdma.hpp`: doorbells checked against `DOORBELL_OFFSET` and the BIF range, NOP/WRITE/INDIRECT/FENCE/TRAP/POLL_REGMEM/SRBM_WRITE, freeze, halt): the register offsets and quantum, the exact start sequence of both instances on bare metal and the VF order, a ring test that fails (100 ms, instance halted, later calls refused), argument refusals with no writes, microcode load (exact writes, bad images), stop, the reset sequence with the saved read pointer, the `STATUS1` fallback, a freeze time-out, preemption and its time-out, the IB test, the GART flush words, through `AmdNavi1xGmc`, a hub that never acknowledges, the direct path after stop, four threads; a failing ring test on either instance leaves both halted, without rings and with context switching off. |
| `AmdNavi1xGfxResetTest` | The plan for every busy bit 10.7 names and for the others, the exact reset sequence with its waits and read-backs, an idle core, a dead device, a refused guarded write, the wait for idle (late, never, dead), preemption against the CP model (packet words, fence, a preemption that never ends, a dead KIQ, a ring without a doorbell). |
| `AmdNavi1xRingsTest` | Every compute ring position for 1-8 rings, out-of-range rings, the queue masks, the graphics priority, the cleaner-shader rule at each microcode limit and on Cyan Skillfish, its installation checks, the packet and its refusal without room, `SET_RESOURCES` with the shader address. |
| `AmdNavi1xDiscoveryTest` | With amd_core's discovery builder (`tests/FakeAmdCoreDiscovery.hpp`, used read-only): every chip's table accepted with the right layout, Cyan Skillfish "2" with GC 10.1.4 and 10.1.5, the fixed layout without a device access, each required block missing, a minor mismatch and a revision difference, VCN and DCN absent, the wrong chip's table, a base mismatch in each used segment and none in an unused one, too few bases, a VF (no PSP poll), the PSP never ready, no binary, a non-Navi or non-AMD table, bit flips and truncation of the table. |
| `AmdNavi1xResetTest` | Against `tests/FakeAmdNavi1xSmu.hpp` (MP1 mailbox, the PSP `C2PMSG_64` with MODE1_RST taking the chip into reset, a PCI layer logging every step): the firmware device (every block's segment bases, refused IPs and instances, SMN, VRAM size and its all-ones case, buffers with and without a memory layer, the PSP refusing for lack of memory or allocator, an unknown MP0), the SMU setup of every chip, the detection on every chip, the platform BACO rule, every method choice, BACO with and without RAS (exact messages and arguments, THM bit, scratch registers, the doorbell interrupt order), a failing EnterBaco, mode 1 through the PSP (order, 500 ms + 20 ms, the 100 ms time-out, an sOS not ready, save or restore failing, a PSP refusing), the PCI reset and each of its failures, every method without what it needs. |
| `AmdNavi1xSubmitTest` | Every word of `ACQUIRE_MEM` (the 10.4 flush `0xC3B1`, the parser engine), `EVENT_WRITE` and every event index, the barrier plan for CB+DB, CB, DB, bottom of pipe, shader waits, parser only and the L2 cases, the barrier packets word by word, `CONTEXT_CONTROL` in its four cases and the clear-state form, both IB opcodes with `PRE_ENB`/`PRE_RESUME`/`VALID`, the fences (32/64-bit, interrupt), the pipeline sync on each engine, the GDS backup address and its edges (rounding past the end, wrap, alignment), both context-save records fresh and resumed, a whole frame with the `COND_EXEC` skip count, every refusal and a writer one word short; against the CP model with buffers run from memory: submissions and fences, the pipeline sync on the previous job, a hung CP, a full ring, the IB test (graphics, compute, hung, buffer not run, KIQ, buffer too small), a barrier run end to end, four threads on one compute ring. |
| `AmdNavi1xVfTest` | With a model host behind the mailbox and a model RLC: bare metal (no traffic), init/fini/reset access and the capability word, init data, a host that fails, reports the VF unusable or never answers (five attempts, init data unsupported), every route (KIQ in runtime mode against the CP model, its absence, each RLC command, direct), RLC refusal and time-out, no RLCG on the host, the interrupt enable, sources 135/138 and other clients, the FLR (completion and the 10 s time-out), UNRECOV_ERR, four threads routing while exclusive access changes. |
| `AmdNavi1xPspRegisterTest` | With the firmware unit's PSP (MP0 11.0.9 as a VF) and its PSP model (`tests/FakeAmdFwPsp.hpp`, read-only): the `PROG_REG` command and its body for IH_RB_CNTL, its ring 2 and MC_VM_MX_L1_TLB_CNTL, ids out of range sending nothing, a refused command, a lost fence, no ring. |
| `AmdNavi1xConfigTest` | Address-config decoding, full Navi 10 (tile steering `0x00122000`) and harvested Navi 14 maps, Cyan Skillfish's constant, bad layouts and a dead device writing nothing, the VMID apertures and GDS clears, the TCP masks for every single fused-off WGP at W = 5 and 6, the banked TCP writes. |
| `AmdNavi1xKfdTest` | The 17.1 device values per chip and the MEC 145 atomics rule, the CWSR sizes and both worked examples (Navi 10 40 CUs, Navi 14 24 CUs) and the 0x7000 cap, the trap-handler registers of a VMID (banked model) and every refusal writing nothing, every write of the five debugger sequences (stall with its 110 reads, trap enable with and without restore, disable, exception override keeping the saved stall and the other bits, the refused modes and exceptions, launch mode, watch points in both copies and clear), four threads keeping every stall bracket whole. |
