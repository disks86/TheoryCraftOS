# Intel GuC, HuC and GSC microcontroller firmware

The graphics microcontroller (GuC), the HEVC/media authentication microcontroller firmware (HuC) and the graphics security
controller (GSC) of Intel integrated and discrete GPUs: firmware image formats, upload, the GuC parameter block and ADS, the
MMIO and CT-buffer message transports, GuC submission, SLPC frequency control, the GuC log, HuC authentication and the GSC
proxy.

Long constant lists (every action code, error code, load status, KLV key, SLPC parameter, hwconfig key) are in the generated
companion [GuCHuC.Abi.md](GuCHuC.Abi.md).

## 1. Scope and identification

### 1.1 What is covered

| Block | What it is | Present on |
|-------|------------|------------|
| GuC | An embedded x86 ("MIA") core inside the GT. Runs a signed firmware that schedules contexts on the engines, controls GT frequency (SLPC) and RC6, authenticates the HuC, handles TLB invalidation and page-fault delivery | Skylake (Gen9) and later. Mandatory for command submission on Alder Lake-P, DG1, DG2, Meteor Lake and everything later |
| HuC | A second firmware image loaded into the same microcontroller memory (WOPCM), executed by the media engines for HEVC/AV1 bitrate control and stream processing. The driver only loads and authenticates it | Skylake and later with media |
| GSC | A separate security processor (CSME derivative) inside the GT, reached through a command streamer (the GSCCS, engine class "other", instance 6) and two HECI register blocks. Loaded by the driver on Meteor Lake, Arrow Lake, Lunar Lake, Panther Lake, Nova Lake; pre-loaded from flash on DG1/DG2/Battlemage | Gen12.7 and later, DG1, DG2 |

Display DMC firmware is not a GT microcontroller and is described in [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md).
The engines, logical ring contexts and execlists that the GuC drives are in [MemoryAndSubmission.md](MemoryAndSubmission.md) and
the per-generation documents ([Gen9Skylake.md](Gen9Skylake.md), [Gen11IceLake.md](Gen11IceLake.md),
[Gen12XeLP.md](Gen12XeLP.md), [XeHPG.md](XeHPG.md), [Xe2Xe3.md](Xe2Xe3.md)).

### 1.2 Identification

There is no GuC ID register. The driver decides from the platform (PCI device ID, see the per-generation documents) which
firmware files to request, then reads versions from the files (section 8) and, after boot, capabilities from the GuC
(hwconfig table, section 8.9).

Two version numbers matter:

| Version | Where it is | Use |
|---------|-------------|-----|
| Release version `major.minor.patch` | CSS header `sw_version` (GuC, old HuC) or GSC manifest `fw_version` (new HuC, GSC) | Selecting the file; gating workaround KLVs and features (`70.44`, `70.47`, `70.53`, `70.62`, `70.66`, `70.69`, `70.73` below) |
| Submission (compatibility) version `major.minor.patch` | CSS header `submission_version` (GuC); MKHI query after load (GSC) | The host/GuC interface version. Feature gates below: 1.1.0 scheduling-policy KLVs, 1.7.0 extended CAT error, 1.14.0 page reclaim, 1.18.0 uncorrectable error notification, 1.18.4 dynamic inhibit-context-switch, 1.26.0 indirect ring state fix |

The xe driver refuses any GuC older than release 70.29.2.

The CSS header carries the submission version only from release 70.6.0. For older files i915 derives it from the release:

| Release | Submission version |
|---------|--------------------|
| 70.6 and later | from the CSS header |
| 70.3 .. 70.5 | 1.1.0 |
| 70.0 .. 70.2 | 1.0.0 |
| 69.x | 0.10.0 (the v69 interface, 10.9) |
| older | 0.1.0 |

A submission version below 1.0.0 selects the v69 interface of 10.9.

The device identity passed to the GuC at boot is `(pci_device_id << 16) | pci_revision_id` (parameter 5, section 7.3).

### 1.3 Two driver generations

The Linux i915 driver supports Gen9 through Meteor Lake; the xe driver supports Tiger Lake and later. Both speak the same
"v70" GuC interface. Where they differ (buffer sizes, timeouts, which registers carry the MMIO transport on Gen9) both are
given. i915 also keeps a fallback for the older v69 interface (context descriptor pool, per-property priority actions),
described in 10.9.

Companions: [GuCHuC.Abi.md](GuCHuC.Abi.md) (generated constant lists), [GuCHuC.SrIov.md](GuCHuC.SrIov.md) (physical and
virtual functions: provisioning, VF bootstrap, relay, FLR, memory-based interrupts, LMTT, migration) and
[GuCHuC.GscServices.md](GuCHuC.GscServices.md) (PXP sessions, HDCP 2.x messages, late binding, the system-controller
mailbox).

## 2. Sources

Linux (commit `21eda3ea`, 7.4-rc7), under `drivers/gpu/drm/`:

- `xe/regs/xe_guc_regs.h`, `xe/regs/xe_gsc_regs.h`, `xe/regs/xe_irq_regs.h`, `xe/regs/xe_gt_regs.h` (GDRST, RPNSWREQ,
  PMINTRMSK, MAIN_GAMCTRL_MODE), `i915/gt/uc/intel_guc_reg.h`
- `xe/abi/uc_fw_abi.h`, `i915/gt/uc/intel_uc_fw_abi.h`, `i915/gt/uc/intel_gsc_binary_headers.h` (image formats)
- `xe/xe_uc_fw.c`, `xe/xe_uc_fw.h`, `i915/gt/uc/intel_uc_fw.c` (file tables, validation, DMA upload)
- `xe/xe_uc.c`, `xe/xe_guc.c`, `i915/gt/uc/intel_uc.c`, `i915/gt/uc/intel_guc.c`, `i915/gt/uc/intel_guc_fw.c`
- `xe/xe_wopcm.c`, `i915/gt/intel_wopcm.c`
- `xe/xe_guc_fwif.h`, `i915/gt/uc/intel_guc_fwif.h`, `xe/xe_guc_ads.c`, `i915/gt/uc/intel_guc_ads.c`
- `xe/abi/guc_messages_abi.h`, `guc_communication_mmio_abi.h`, `guc_communication_ctb_abi.h`, `guc_actions_abi.h`,
  `guc_errors_abi.h`, `guc_klvs_abi.h`, `guc_scheduler_abi.h`, `guc_capture_abi.h`, `guc_log_abi.h`, `guc_lfd_abi.h`,
  `guc_lic_abi.h`, `guc_actions_slpc_abi.h`, `guc_actions_sriov_abi.h`, `guc_relay_actions_abi.h` (and the i915 copies in
  `i915/gt/uc/abi/`)
- `xe/xe_guc_ct.c`, `i915/gt/uc/intel_guc_ct.c`
- `xe/xe_guc_submit.c`, `xe/xe_guc_submit_types.h`, `xe/xe_guc_id_mgr.c`, `xe/xe_guc_db_mgr.c`,
  `i915/gt/uc/intel_guc_submission.c`
- `xe/xe_guc_pc.c`, `xe/xe_guc_rc.c`, `i915/gt/uc/intel_guc_slpc.c`, `i915/gt/uc/intel_guc_rc.c`
- `xe/xe_guc_log.c`, `xe/xe_guc_log.h`, `xe/xe_guc_capture.c`, `i915/gt/uc/intel_guc_log.c`, `i915/gt/uc/intel_guc_capture.c`
- `xe/xe_guc_hwconfig.c`, `xe/xe_guc_tlb_inval.c`, `xe/xe_guc_pagefault.c`, `xe/xe_guc_engine_activity.c`
- `xe/xe_huc.c`, `i915/gt/uc/intel_huc.c`, `i915/gt/uc/intel_huc_fw.c`, `i915/pxp/intel_pxp_huc.c`
- `xe/xe_gsc.c`, `xe/xe_gsc_submit.c`, `xe/xe_gsc_proxy.c`, `xe/abi/gsc_*_abi.h`, `xe/instructions/xe_gsc_commands.h`,
  `i915/gt/uc/intel_gsc_fw.c`, `intel_gsc_proxy.c`, `intel_gsc_uc_heci_cmd_submit.c`
- `xe/xe_irq.c` (interrupt routing for GuC and GSC), `xe/xe_heci_gsc.h`, `xe/xe_pci.c` (per-platform feature flags)
- `xe/xe_wa_oob.rules`, `xe/xe_device_wa_oob.rules` (where each workaround applies), `xe/regs/xe_regs.h` (frequency caps)
- `xe/xe_lrc.c` (parallel scratch offset), `xe/xe_tlb_inval_types.h` (invalid seqno)
- `i915/gt/uc/intel_guc_submission.c`, `intel_guc_fwif.h`, `intel_uc_fw.c` (the v69 interface and the submission-version
  fallback, 1.2 and 10.9), `i915/gt/uc/intel_guc_ads.c` (`generic_gt_sysinfo`, the i915 workaround KLV list)
- `xe/tests/xe_guc_g2g_test.c` (G2G self-test, 8.7), `xe/tests/xe_pci.c` (GMD_ID values per platform, 16.2)
- `xe/xe_nvm.c` (`FWSTS2` NVM bit) and, outside the GPU drivers, `drivers/misc/mei/hw-me-regs.h`, `hw-me.c`, `gsc-me.c`
  (the mei driver's view of the GSC HECI status registers, 5.3)
- SR-IOV and GSC-service sources are listed in the companions.

Older Linux, fetched from the `v6.8` tag of the kernel repository because the local tree has no history:

- `drivers/gpu/drm/xe/xe_gt_pagefault.c`: the only driver code that ever decoded `ACCESS_COUNTER_NOTIFY` (9.2); removed
  later.
- `drivers/gpu/drm/xe/xe_guc_pc.c`: the last xe version that sent the SLPC shutdown event (15.1); the event was dropped in
  2024 ("drm/xe/guc: Remove explicit shutdown of SLPC", intel-xe mailing list, March 2024).

Mesa (commit `3a97c266`, 27.0.0-devel): `src/intel/dev/intel_hwconfig.c`, `src/intel/dev/intel_hwconfig_types.h` (the keys of
the hardware configuration table the GuC returns). Mesa has no other code that touches these microcontrollers.

## 3. Hardware overview

```
                 host CPU (driver)
        MMIO |        | GGTT-mapped shared memory        | HECI (CSME, outside GT)
             v        v                                  v
   +------------------------------+              +----------------+
   | GuC shim: GUC_STATUS, DMA,   |              | mei / CSME     |
   | SOFT_SCRATCH, WOPCM regs     |              +----------------+
   +------------------------------+                      ^ proxy messages
   | GuC core (MIA) + boot ROM    |                      | relayed by the driver
   |  WOPCM: [HuC image][GuC image]                      v
   +------------------------------+              +----------------+
     | schedules contexts (ELSP)   <- GSCCS ---->| GSC            |
     v                                           | HECI1 / HECI2  |
   render / copy / video / VE / compute engines  +----------------+
```

- **WOPCM** ("write once protected content memory") is a region at the bottom of the global GTT address space that belongs
  to the microcontroller. Firmware images are copied into it by a DMA engine in the GuC shim; the host can never map it.
  Global-GTT addresses below the WOPCM size are therefore unusable for anything the GuC must read. Addresses at or above
  `0xFEE00000` (`GUC_GGTT_TOP`) are also not reachable by the GuC.
- **Boot ROM**: after the image is copied, an on-chip ROM verifies the RSA signature and jumps into the firmware. Progress and
  failure are reported in `GUC_STATUS`.
- **Shared memory**: everything the running GuC reads or writes from the host (ADS, CT buffers, log buffer, SLPC data, work
  queues, hwconfig copy, capture lists) is ordinary memory mapped in the global GTT; the GuC is given 32-bit GGTT addresses.
- **HuC** shares the WOPCM with the GuC. It is copied with the same DMA engine and then authenticated either by the GuC
  (action `AUTHENTICATE_HUC`) or by the GSC (PXP command), or both.
- **GSC** receives its firmware and all later messages through commands placed in a batch on the GSC command streamer. Its
  state is visible in the HECI1 firmware-status registers. HECI2 carries the interrupt used for proxy requests.

Each GT has its own GuC. On Meteor Lake and later the media engines form a second ("media") GT at register offset
`0x380000` with its own GuC, HuC and the GSC; the main GT has only a GuC.

## 4. Bus resources

All registers are in the GT MMIO BAR (BAR 0). Offsets below are relative to the GT's MMIO base (0 for the primary GT, add
`0x380000` for a standalone-media GT).

| Resource | Detail |
|----------|--------|
| Forcewake | GuC shim registers (`0xc000`..`0xcfff`), `GDRST`, the DMA registers and `SOFT_SCRATCH` need the **GT** forcewake domain. The GSC HECI registers need the **GSC** forcewake domain. Loading and resetting are done with all domains held |
| Interrupt (Gen11+) | GuC-to-host interrupt: GT interrupt DW0 bit 25 (primary GuC) or bit 24 (media GuC); identity class "other" (4), instance 0 (GuC) or 16 (media GuC); vector bits in section 14 |
| Interrupt (Gen9) | GuC-to-host arrives through the PM interrupt register set, GT IIR(2): the 16-bit GuC vector occupies bits 31:16, so `GUC2HOST` is bit 31 |
| Interrupt (GSC) | Class "other" instance 6 (GSCCS engine interrupts, incl. `GSC_ER_COMPLETE` bit 5) and instance 3 (HECI2, proxy request) |
| MSI-X (xe, where used) | Vector 0 is reserved for GuC-to-host |
| Reset | `GDRST` (`0x941c`) bit 3 resets the GuC on Gen11+ (bit 5 on Gen9) |
| Memory | WOPCM carved from the bottom of the GGTT; all shared buffers pinned in the GGTT between WOPCM size and `0xFEE00000` |

## 5. Register reference

All registers are 32 bits wide. "M" in the access column marks a masked register: bits 31:16 are a write-enable mask for
bits 15:0.

### 5.1 GuC shim

| Offset | Name | Access | Fields |
|--------|------|--------|--------|
| `0xc000` | `GUC_STATUS` | RO | 31:30 `AUTH_STATUS` (1 = bad signature, 2 = good); 18:16 `MIA` state bits (bit 16 core state, bit 17 halt requested, bit 18 ISR entry); 15:8 `UKERNEL` load status (Abi section 3; `0xF0` = ready); 7:1 `BOOTROM` status (Abi section 4; `0x76` = jump passed, `0x50` = RSA failed); 0 `MIA_IN_RESET` |
| `0xc010` | `BOOT_HASH_CHK` | RO | 31 `UKERNEL_VALID` (a firmware image is currently loaded and valid) |
| `0xc014` | `GUC_HEADER_INFO` | RO | Copy of the CSS `header_info` of the loaded image (diagnostic) |
| `0xc050` | `GUC_WOPCM_SIZE` | RW, write-once | 31:12 size of the GuC part of WOPCM (bytes, 4 KiB granular); 0 `LOCKED` |
| `0xc064` | `GUC_SHIM_CONTROL` | RW | 27:24 `MOCS_INDEX` (MOCS entry the GuC uses for its own memory accesses; Xe2+ and PVC); 21 `WC_ENABLE`; 15 `ENABLE_MIA_CLOCK_GATING`; 10 `READ_CACHE_FOR_WOPCM_DATA`; 9 `READ_CACHE_FOR_SRAM_DATA`; 4 `MSGCH_ENABLE`; 2 `ENABLE_MIA_CACHING`; 1 `ENABLE_READ_CACHE_LOGIC`; 0 `DISABLE_SRAM_INIT_TO_ZEROES` |
| `0xc068` | `GUC_SHIM_CONTROL2` | RW | 30 `GSC_LOADS_HUC` (RO fuse: on DG2 the GSC, not the DMA engine, loads the HuC); 29 `GUC_IS_PRIVILEGED` (RO: WOPCM registers are still writable although locked values are present); 11 `ENABLE_DEBUG_REG` |
| `0xc180 + 4n`, n = 0..15 | `SOFT_SCRATCH(n)` | RW | Boot parameters (section 7.3). On Gen9 also the MMIO message transport (n = 0..3). `SOFT_SCRATCH(15)` holds GuC-to-host event bits set before the CT channel exists: bit 1 crash dump posted, bit 30 exception |
| `0xc1dc` | `HUC_KERNEL_LOAD_INFO` | RO | 0 `HUC_LOAD_SUCCESSFUL` (HuC authenticated by the GuC; Gen11+) |
| `0xc200 + 4i`, i = 0..63 | `UOS_RSA_SCRATCH(i)` | RW | The 256-byte RSA signature of the GuC image, or (if the signature is larger than 256 bytes) dword 0 holds a GGTT address of the signature |
| `0xc300` | `DMA_ADDR_0_LOW` | RW | Source address bits 31:0 |
| `0xc304` | `DMA_ADDR_0_HIGH` | RW | 15:0 source address bits 47:32; 20:16 address space (8 = GGTT) |
| `0xc308` | `DMA_ADDR_1_LOW` | RW | Destination offset |
| `0xc30c` | `DMA_ADDR_1_HIGH` | RW | 20:16 address space (7 = WOPCM) |
| `0xc310` | `DMA_COPY_SIZE` | RW | Bytes to copy |
| `0xc314` | `DMA_CTRL` | RW, M | 9 `HUC_UKERNEL` (image is a HuC); 4 `UOS_MOVE` (image is a GuC); 0 `START_DMA` (self-clearing when the copy is done) |
| `0xc340` | `DMA_GUC_WOPCM_OFFSET` | RW, write-once | 31:14 offset of the GuC part of WOPCM (16 KiB granular); 1 `HUC_LOADING_AGENT` (1 = GuC DMA loads the HuC, 0 = VCR); 0 `VALID` |
| `0xc398` | `GUC_SRAM_STATUS` | RO | 8:7 `SRAM_HANDLING` (non-zero while the GuC is saving/restoring its SRAM) |
| `0xc3e4` | `GUC_MAX_IDLE_COUNT` | RW | 31 `IDLE_FLOW_DISABLE` |
| `0xc3e8`, `0xc3ec` | `GUC_PMTIMESTAMP_LO/HI` | RO | 64-bit GuC power-management timestamp (used for engine busyness) |
| `0xc4c8` | `GUC_SEND_INTERRUPT` | WO | 0 `TRIGGER`: host-to-GuC interrupt on Gen9 |
| `0xc50c` | `GUC_INTR_CHICKEN` | RW | 1 `DISABLE_SIGNALING_ENGINES` |
| `0xc550` | `GUC_BCS_RCS_IER` | RW | Engine interrupts routed to the GuC: copy (31:16) and render (15:0) |
| `0xc554` | `GUC_VCS2_VCS1_IER` | RW | Same for the two video engines |
| `0xc558` | `GUC_WD_VECS_IER` | RW | Same for watchdog / video-enhance |
| `0xc55c` | `GUC_PM_P24C_IER` | RW | Same for PM events |
| `0xc71c` | `GUC_SEM_INTR_ENABLES` (Gen12) | RW | 31 `ROUTE_TO_GUC`; 7:0 enable mask |
| `0xa178` | `GUC_ARAT_C6DIS` | RW | ARAT timer / C6 disable; written with `0x1FF` on Gen9 before load |
| `0x13816c` | `GT_PM_CONFIG` (`0x138140` on Gen9 LP: Broxton, Gemini Lake) | RW | 0 `DOORBELL_ENABLE` |
| `0x1901f0` | `GUC_HOST_INTERRUPT` | WO | Any write raises the host-to-GuC interrupt (Gen11+, primary GT). The driver writes 0 |
| `0x190304` | `MED_GUC_HOST_INTERRUPT` | WO | Same for the media GT's GuC |
| `0x190240 + 4n`, n = 0..3 | `VF_SW_FLAG(n)` (i915: `GEN11_SOFT_SCRATCH`) | RW | MMIO message transport, Gen11+, primary GT |
| `0x190310 + 4n`, n = 0..3 | `MED_VF_SW_FLAG(n)` | RW | MMIO message transport, media GT |

### 5.2 Doorbells and TLB

| Offset | Name | Fields |
|--------|------|--------|
| `0xd08` | `DIST_DBS_POPULATED` | 23:16 doorbells per SQIDI minus one; 15:0 mask of SQIDIs that have doorbells |
| `0x1000 + 8x` | `DRBREGL(x)`, x = 0..255 | 0 `VALID`; upper bits: doorbell cacheline address low |
| `0x1004 + 8x` | `DRBREGU(x)` | Doorbell cacheline address high |
| `0x4274` | `GTCR` | 0 `INVALIDATE`: flush the GGTT TLB of the engines (Gen8+) |
| `0xcee8` | `GUC_TLB_INV_CR` | 0 `INVALIDATE`: flush the GuC's own GGTT TLB (Gen12 up to Xe-HPG) |
| `0xcf7c` | `PVC_GUC_TLB_INV_DESC0` | 0 `VALID` (PVC and Xe2+) |
| `0xcf80` | `PVC_GUC_TLB_INV_DESC1` | 6 `INVALIDATE` (PVC and Xe2+) |
| `0xef00` | `MAIN_GAMCTRL_MODE` | 0 `QUEUE_SELECT`: page-fault queues are owned by the main GAM controller (Xe3p) |

A doorbell is a 64-byte cacheline the hardware monitors: dword 0 `db_status` (0 disabled, 1 enabled), dword 1 `cookie`,
14 reserved dwords. There are 256 doorbells. The xe and current i915 host drivers do not use doorbells for their own
submission (they notify through CT messages); doorbells are only provisioned to virtual functions.

### 5.3 GSC

`base` is `0x116000` (HECI1) or `0x117000` (HECI2) on Meteor Lake and later integrated parts; `0x373000`/`0x374000`
(HECI1/HECI2) on DG2 and Battlemage; `0x259000` HECI2 on DG1; `0x285000` HECI2 on PVC.

| Offset | Name | Fields |
|--------|------|--------|
| `base + 0x4` | `HECI_H_CSR` | 0 `IE` interrupt enable; 1 `IS` interrupt status (write 1 to clear); 2 `IG` interrupt generate; 3 `RDY`; 4 `RST` |
| `base + 0xc40` | `HECI_FWSTS1` | HECI1: 3:0 `CURRENT_STATE` (0 = reset, 5 = normal: proxy initialisation finished); 9 `INIT_COMPLETE` (firmware loaded and running); 31 D0i3 supported (the HECI device has the D0i3 low-power control register; mei `hw-me.c`, read for every HECI kind including the GSC) |
| `base + 0xc48` | `HECI_FWSTS2` | HECI2 of DG1, DG2, Battlemage, PVC: 3 `NVM_ACCESS_MODE` (0 = flash write protection overridden by the board jumper, NVM writable; xe `xe_nvm.c`). 7 power-gating block: while set the firmware asks the host to keep the HECI device out of low power (mei `hw-me.c` reads it on every interrupt and at reset for all HECI kinds, GSC included, and holds off runtime suspend). Other bits not documented in any source |
| `base + 0xc4c` | `HECI_H_GS1` | 0 `ER_PREP` (prepare for engine reset) |
| `base + 0xc60`, `0xc64` | `HECI_FWSTS3`, `HECI_FWSTS4` | Not documented for the GSC in any source (mei defines CSME-only SKU fields in `FWSTS3`) |
| `base + 0xc68` | `HECI_FWSTS5` | HECI1: 19 `HUC_AUTH_DONE` (HuC fully authenticated by the GSC). 1:0 boot type, 3 = the GSC booted in PXP mode (mei `hw-me-regs.h`, used for GSC devices in `hw-me.c`) |
| `base + 0xc6c` | `HECI_FWSTS6` | Not documented for the GSC in any source |
| `0x11ca28` | `GSCI_TIMER_STATUS` | 1:0: 0 reset in progress, 1 timer expired, 2 reset complete, 3 out of reset |
| `0xd3b0` | `HUC_STATUS2` | 7 `HUC_FW_VERIFIED` (HuC authenticated by the GuC; Gen9 only) |

The mei GSC driver reads these registers as `base + 0xc00 +` the CSME PCI-config status offsets (`0x40` = `FWSTS1`,
`0x48`, `0x60`, `0x64`, `0x68`, `0x6c` = `FWSTS6`); see [GuCHuC.GscServices.md](GuCHuC.GscServices.md) section 5.

### 5.4 Interrupt and reset registers used

| Offset | Name | Fields |
|--------|------|--------|
| `0x941c` | `GDRST` | 3 `GRDOM_GUC` on Gen11+ (5 on Gen9): write 1, self-clears when the reset is done |
| `0xa168` | `PMINTRMSK` | 9 `ARAT_EXPIRED_INTRMSK`: must be cleared before loading the GuC |
| `0x9424` | `MISCCPCTL` (Gen9) | 4 `DOP_CLOCK_GATE_GUC_ENABLE`: must be set on Gen9 before load |
| `0x190018 + 4x` | `GT_INTR_DW(x)` | DW0: 25 `GUC`, 24 `MGUC` (media GuC); DW1: 31 `GSC` |
| `0x190038` | `GUC_SG_INTR_ENABLE` | 31:16 and 15:0: 16-bit GuC interrupt vector enables (section 14) |
| `0x1900e8` | `GUC_SG_INTR_MASK` | Same split, 1 = masked |
| `0x190044` | `GUNIT_GSC_INTR_ENABLE` | GSCCS engine interrupt enables plus HECI2 (bit 14) |
| `0x1900f4` | `GUNIT_GSC_INTR_MASK` | GSCCS mask |
| `0x1900e4` | `HECI2_RSVD_INTR_MASK` | 31:16 HECI2 mask |
| `0x190060 + 4x` | `INTR_IDENTITY_REG(x)` | 31 valid; 25:20 instance; 18:16 class; 15:0 vector |

## 6. Access patterns

### 6.1 Masked register write

`DMA_CTRL` is masked: to set bits write `(bits << 16) | bits`; to clear write `(bits << 16)`.

### 6.2 MMIO message transport

Used before the CT buffers exist (CT registration, hwconfig query, soft reset) and whenever CT is down. A message is at most
4 dwords in HXG format (section 8.5).

Registers: `VF_SW_FLAG(0..3)` (media GT: `MED_VF_SW_FLAG(0..3)`) on Gen11+; `SOFT_SCRATCH(0..3)` on Gen9. Notification:
write 0 to `GUC_HOST_INTERRUPT` / `MED_GUC_HOST_INTERRUPT` on Gen11+; write `GUC_SEND_TRIGGER` to `GUC_SEND_INTERRUPT` on
Gen9. Only one request may be in flight: serialise senders.

1. Write request dword `i` to transport register `i` for every dword; read back the last register (posting read).
2. Raise the host-to-GuC interrupt.
3. Poll transport register 0 until bit 31 (`ORIGIN`) reads 1 (message from GuC). xe: 50 ms timeout. i915: 10 µs busy
   poll then 10 ms sleeping poll. If the register still reads 0 the request was lost (the GuC went through a function-level
   reset): sleep 256 ms and resend, at most 2 times (xe).
4. Decode `TYPE` (bits 30:28) of that dword:
   - `NO_RESPONSE_BUSY` (3): the GuC is working on it. Poll until `TYPE` becomes a response (`SUCCESS` or `FAILURE`;
     the xe driver waits for bits 30 and 29 both set). Timeout: 2 s (xe), 1 s (i915).
   - `NO_RESPONSE_RETRY` (5): sleep (exponential back-off starting at 1 ms, capped at 256 ms) and resend from step 1.
   - `RESPONSE_FAILURE` (6): bits 15:0 error code (Abi section 2), bits 27:16 hint. Error `0x107` means the virtual function
     was migrated.
   - `RESPONSE_SUCCESS` (7): bits 27:0 are `DATA0`; further response dwords are in transport registers 1..3.
   - anything else: protocol error.

### 6.3 CT buffers

Section 8.6. Shared-memory rings; the host writes the H2G ring and its `tail`, reads the G2H ring and writes its `head`.
Always issue a write memory barrier between writing message dwords and publishing the new `tail`, then raise the host-to-GuC
interrupt.

### 6.4 GSC messages

Section 8.12. Built in GGTT memory, submitted with a `GSC_HECI_CMD_PKT` command on the GSC command streamer, reply read from
the output buffer after the request completes.

### 6.5 Polling summary

| Wait | Condition | Timeout |
|------|-----------|---------|
| GuC reset | `GDRST` bit 3 clear | 5 ms |
| DMA copy | `DMA_CTRL` bit 0 clear | 100 ms |
| GuC boot | `GUC_STATUS` ukernel field = `0xF0` or an error value | 3 s polled every 10 ms (xe); 3 attempts of 1 s (i915); debug builds 20 s / 20 attempts |
| HuC authentication | status bit set (5.1, 5.3) | 100 ms (xe); 1 s per attempt, up to 3 attempts (20 in debug builds), on i915 |
| GSC firmware init | `HECI_FWSTS1` bit 9 set | 500 ms |
| GSC proxy init | `HECI_FWSTS1` state = 5 | 1 s |
| SLPC start | shared data `global_state` = 3 (running) | 5 ms, then a further 1 s |
| CT blocking request | response with matching fence | 1 s per wait; `BUSY` restarts the wait |
| CT context enable/disable | matching `SCHED_CONTEXT_MODE_DONE` | 5 s, then GT reset |

## 7. Initialization

### 7.1 Overall order (per GT)

1. **Fetch and parse** the GuC, HuC and GSC firmware files (section 8.1 to 8.3). Copy each into a GGTT-pinned buffer (on
   discrete cards later moved to device memory). A missing GuC file is fatal on platforms that need GuC submission; a missing
   HuC or GSC file is not.
2. Allocate the shared objects: log buffer (8.10), ADS (8.4), CT buffers (8.6), state-capture lists, SLPC shared data (15.1).
3. **Program the WOPCM layout** (7.2). Do this once; the registers lock.
4. **Minimal load** to read the hardware configuration: fill a minimal ADS (policies, system info with an all-invalid
   mapping table, golden context addresses, doorbell count, private data pointer), write boot parameters with only the log,
   debug, ADS and device-id words set (feature and workaround words 0), upload and boot the GuC (7.4), query the hwconfig
   table over MMIO (8.9), enable CT (8.6).
5. Use the hwconfig result to finish engine discovery. Then **reset and sanitize**: mark firmware as not loaded, stop CT,
   reset the GuC through `GDRST` (7.4 step 1).
6. **Full load**, in this order:
   1. Upload the HuC image (7.5), if present and loadable by DMA.
   2. Fill the full ADS (8.4). If the GT uses the main GAM controller queues, write `MAIN_GAMCTRL_MODE = QUEUE_SELECT`
      and set `FEATURE` bit 9 (7.3). That is the case when the GT's IP version is 35 or later, except on a media GT of
      media version 35: there `GMD_ID` (`0xd8c`) bits 13:6 ("sub-IP flag") decide: 0 means the GuC and command
      streamers are Xe3p and use the queues, 1 means they are still Xe3 and do not (other values are unknown; xe treats
      them as "no").
   3. Upload and boot the GuC with the full parameter block (7.3, 7.4).
   4. Enable the GuC-to-host interrupt (section 14) and the CT channel (8.6). Read and clear `SOFT_SCRATCH(15)`.
   5. Record a default ("golden") context image for every engine class by running a context once; copy the images into the
      ADS golden-context area (the GuC accepts this after boot).
   6. Send opt-in feature KLVs (8.8) and the global scheduling policy KLVs (10.6). Submission is now enabled.
   7. Start SLPC (15.1) and hand RC6 control to the GuC (15.2).
   8. Register engine-activity buffers (15.4).
   9. Ask the GuC to authenticate the HuC (7.5).
   10. Queue the GSC firmware load and proxy initialisation on a worker (7.6); it runs asynchronously.

### 7.2 WOPCM layout

Constants: reserved head `16 KiB`; GuC reserved `16 KiB`; GuC stack reserved `8 KiB`; GuC offset alignment `16 KiB`
(`1 << 14`); hardware context reserved at the top: `36 KiB` (Gen11+), `24 KiB` (Gen9 LP: Broxton, Gemini Lake), 0 (other
Gen9).

WOPCM total size:

| Platform | Size |
|----------|------|
| Gen9 | 1 MiB |
| Gen11, Gen12 integrated (Tiger Lake .. Alder Lake) | 2 MiB |
| Meteor Lake, Arrow Lake, discrete before Battlemage (DG1, DG2) | 4 MiB |
| Lunar Lake and every later platform (Battlemage, Panther Lake, Nova Lake), integrated or discrete | 8 MiB |

xe picks the size by platform order: Lunar Lake or later first, then "discrete", then Meteor Lake, else 2 MiB, so
Battlemage gets 8 MiB, not the discrete 4 MiB.

If the registers were already locked (by firmware or an earlier driver load) xe assumes the maximum the platform
allows (8 MiB; 16 MiB on Nova Lake-P) and only validates the locked values. i915 assumes 8 MiB in that case only on a
platform where the GuC is deprivileged (`SHIM_CONTROL2.GUC_IS_PRIVILEGED` clear), and otherwise keeps the table size.

The "upload size" of an image is `128 + ucode_size` (CSS header plus code, without signature).

1. Read `DMA_GUC_WOPCM_OFFSET` and `GUC_WOPCM_SIZE`. If `VALID` and `LOCKED` are both set, take
   `guc_base = offset & 0xFFFFC000`, `guc_size = size & 0xFFFFF000` and go to step 3.
2. Otherwise compute:
   - `guc_base = align_up(huc_upload_size + 16 KiB, 16 KiB)`, clamped to `wopcm_size - ctx_reserved`;
   - `guc_size = (wopcm_size - ctx_reserved - guc_base) & 0xFFFFF000`.
3. Validate; fail (the GuC cannot be used) unless all hold:
   - `guc_base < wopcm_size - ctx_reserved` and `guc_size <= wopcm_size - ctx_reserved - guc_base`;
   - `guc_size >= guc_upload_size + 16 KiB + 8 KiB`;
   - `guc_base >= huc_upload_size + 16 KiB`;
   - Gen9 only: `guc_base + 144 KiB` must leave at least 4 bytes inside `guc_size`, and
     `huc_upload_size <= guc_size - 16 KiB`.
4. If not locked: write `GUC_WOPCM_SIZE = guc_size | LOCKED` and read back to verify (size and lock bits); write
   `DMA_GUC_WOPCM_OFFSET = guc_base | HUC_LOADING_AGENT_GUC (if a HuC image is available) | VALID` and verify.

The GGTT must not hand out addresses below `wopcm_size`.

### 7.3 Boot parameters

Before every GuC upload write `SOFT_SCRATCH(0) = 0` and `SOFT_SCRATCH(1 + i) = params[i]` for i = 0..13 (unused words 0).

| Index | Name | Layout |
|-------|------|--------|
| 0 | `LOG_PARAMS` | 0 `VALID`; 1 `NOTIFY_ON_HALF_FULL`; 2 capture-size unit (0 = 4 KiB, 1 = 1 MiB); 3 log-size unit (same, applies to crash and event sections); 5:4 crash-dump section size minus one unit; 9:6 event-data section size minus one unit; 11:10 state-capture section size minus one unit; 31:12 GGTT page number of the log buffer |
| 1 | `WA` | Workaround flags, table below |
| 2 | `FEATURE` | 1 `ENABLE_GUC_PXP_CTL` (i915, PXP platforms before Meteor Lake); 2 `ENABLE_SLPC`; 4 `ENABLE_LITE_RESTORE` (xe always sets it); 7 `ENABLE_PSMI_LOGGING`; 9 `MAIN_GAMCTRL_QUEUES`; 14 `DISABLE_SCHEDULER` (GuC loaded only for HuC authentication, host uses execlists); 15 `ENABLE_L2FLUSH_OPT` (media GT of L2-flush-optimised devices); 24 `DISABLE_MULTI_QUEUE` (firmware older than 70.66 when multi-queue is off) |
| 3 | `DEBUG` | 1:0 log verbosity (0 low .. 3 ultra); 5:4 log destination; 6 `LOG_DISABLED`; 7 `PROFILE_ENABLED` |
| 4 | `ADS` | 21:1 GGTT page number of the ADS (address >> 12, shifted left by 1) |
| 5 | `DEVID` | 31:16 PCI device id; 15:0 PCI revision id |

Log level to `DEBUG` word: level 0 or 1 (disabled / non-verbose) sets `LOG_DISABLED`; level n >= 2 sets verbosity n - 2.

`WA` word flags:

| Bit | Name | Set when |
|-----|------|----------|
| 10 | `GAM_CREDITS` | (defined, not set by current drivers) |
| 11 | `DUAL_QUEUE` | Wa_22011391025 (DG2), or the GT has compute engines and graphics IP >= 12.70 |
| 13 | `RCS_RESET_BEFORE_RC6` | (defined, not set by current drivers) |
| 14 | `PRE_PARSER` | graphics IP < 12.70 (xe); i915: where Wa_22011802037 applies |
| 15 | `CONTEXT_ISOLATION` | Wa_22012727170 or Wa_22012727685 (DG2-G11) |
| 16 | `RCS_CCS_SWITCHOUT` | i915: graphics IP 12.70 to 12.74 |
| 17 | `HOLD_CCS_SWITCHOUT` | Wa_14014475959 (DG2, early Meteor Lake) |
| 18 | `POLLCS` | Wa_22012773006: Gen11 up to (not including) IP 12.55 |
| 19 | `RENDER_RST_RC6_EXIT` | (defined, not set by current drivers) |
| 21 | `RCS_REGS_IN_CCS_REGS_LIST` | Wa_18020744125 and the GT has no render engine |
| 22 | `ENABLE_TSC_CHECK_ON_RC6` | Wa_14018913170 (xe); i915: any GuC >= 70.7.0 |
| 25 | `SAVE_RESTORE_MCFG_REG_AT_MC6` | Wa_16023683509 |

### 7.4 GuC upload and boot

Hold forcewake (all domains). Raise the GT frequency request to maximum first: booting at the lowest frequency is slow
enough to hit the timeout.

1. **Reset**: write `GDRST = GRDOM_GUC`; wait up to 5 ms for the bit to clear; then `GUC_STATUS` must have `MIA_IN_RESET`
   set, otherwise fail.
   Wa_14025883347 (before the reset, if `GUC_STATUS` is not in reset and `BOOT_HASH_CHK.UKERNEL_VALID` is set): set
   `GUC_MAX_IDLE_COUNT.IDLE_FLOW_DISABLE`, wait up to 100 ms for the ukernel status to read `0xF0`, then up to 5 ms for
   `GUC_SRAM_STATUS` bits 8:7 to read 0.
2. Write the boot parameters (7.3).
3. **Prepare**: write `GUC_SHIM_CONTROL` = `READ_CACHE_LOGIC | READ_CACHE_FOR_SRAM_DATA | READ_CACHE_FOR_WOPCM_DATA |
   MIA_CLOCK_GATING` (`0x8602`), plus `DISABLE_SRAM_INIT_TO_ZEROES | ENABLE_MIA_CACHING` (`0x5`) on graphics IP below 12.50
   (12.55 in i915), plus `MOCS_INDEX` = the uncached-for-µC MOCS entry on Xe2+ and PVC. Write
   `GT_PM_CONFIG = DOORBELL_ENABLE`. Clear `PMINTRMSK.ARAT_EXPIRED_INTRMSK`. Gen9 only: set bit 4 (GuC DOP clock gate enable) in
   `MISCCPCTL` and write `GUC_ARAT_C6DIS = 0x1FF`. IP 12.50+ (i915): set `GUC_SHIM_CONTROL2.ENABLE_DEBUG_REG`.
4. **Signature**: if the RSA signature is 256 bytes, write its 64 dwords to `UOS_RSA_SCRATCH(0..63)`. If it is larger, write
   the GGTT address of the signature (inside the firmware buffer, at `css_offset + 128 + ucode_size`) to
   `UOS_RSA_SCRATCH(0)`.
5. **DMA copy**:
   - `DMA_ADDR_0_LOW` = low 32 bits of the GGTT address of the CSS header;
   - `DMA_ADDR_0_HIGH` = high bits | `8 << 16` (GGTT space);
   - `DMA_ADDR_1_LOW` = `0x2000` (destination offset inside the GuC WOPCM part);
   - `DMA_ADDR_1_HIGH` = `7 << 16` (WOPCM space);
   - `DMA_COPY_SIZE` = `128 + ucode_size`;
   - `DMA_CTRL` = masked set of `UOS_MOVE | START_DMA`;
   - wait up to 100 ms for `START_DMA` to clear;
   - `DMA_CTRL` = masked clear of `UOS_MOVE`.
6. **Wait for boot**: poll `GUC_STATUS` every 10 ms. Success when the ukernel field is `0xF0`. Stop with failure when the
   ukernel field is one of `0x02, 0x03, 0x04, 0x07, 0x08, 0x60, 0x70, 0x71, 0x73, 0x74, 0x75, 0x76`, or the boot ROM field is
   one of `0x13, 0x2B, 0x50, 0x73, 0x74, 0x75, 0x77, 0x79, 0x7A, 0x7E` (names in Abi sections 3 and 4). Overall timeout 3 s.
   A boot normally takes well under 200 ms; longer usually means the GT frequency was low.

Meaning of common failures: boot ROM `0x50` = signature check failed (wrong or corrupt file, or production/pre-production
key mismatch); `0x13` = no key found; ukernel `0x02`/`0x04` = firmware not built for this device id; `0x71` = ADS content
rejected; `0x74` = save/restore register list rejected; `0x75` = workaround KLV list rejected; `0x76` = feature flag
rejected.

### 7.5 HuC upload and authentication

Three schemes, by platform:

| Platform | Image format | Load | Authentication |
|----------|--------------|------|----------------|
| Gen9 .. Alder Lake, DG1 | CSS | DMA | By the GuC. Status: `HUC_STATUS2` bit 7 (Gen9), `HUC_KERNEL_LOAD_INFO` bit 0 (Gen11+) |
| DG2 | GSC CPD, code only | By the GSC (`GUC_SHIM_CONTROL2.GSC_LOADS_HUC` is set). The driver sends PXP command `START_HUC_AUTH` (`0x3A`) through the mei PXP interface with the DMA address of the image | By the GSC. Status: `HUC_KERNEL_LOAD_INFO` bit 0 |
| Meteor Lake and later | GSC CPD containing a CSS image | DMA | Two steps: by the GuC first (enough for clear-media use), then by the GSC over the GSCCS for protected content. Status: `HUC_KERNEL_LOAD_INFO` bit 0 (GuC), `HECI_FWSTS5` bit 19 on HECI1 (GSC) |

DMA load (before the GuC is uploaded, GuC held in reset): same as 7.4 step 5 with source = buffer address + `css_offset`,
destination offset 0, flag `HUC_UKERNEL` instead of `UOS_MOVE`.

Authentication by the GuC (after CT is up):

1. If the status bit is already set, nothing to do.
2. Send action `AUTHENTICATE_HUC` (`0x4000`) with one parameter: the GGTT address of the HuC RSA signature
   (`buffer + css_offset + 128 + ucode_size`). Blocking request.
3. Wait up to 100 ms for the status bit.

Authentication by the GSC (Meteor Lake+; after the GSC firmware is loaded, and only if GuC authentication succeeded):

1. Use an 8 KiB GGTT buffer: input message in the first 4 KiB, output in the second.
2. Input = GSC header (8.12) with client id 17 (PXP), no session, followed by a PXP 4.3 command: `api_version = 0x00040003`,
   `command_id = 0x3F` (`NEW_HUC_AUTH`), `status = 0`, `buffer_len = 12`, then `huc_base_address` (u64, GGTT address of the
   whole HuC firmware buffer) and `huc_size` (u32, size of the buffer).
3. Submit (8.12). If the reply header has `MSG_PENDING` set, copy the reply's `gsc_message_handle` into the request, sleep
   50 ms and resubmit; at most 5 attempts.
4. The reply's PXP `status` must be 0 (success) or `0x4013` (operation not permitted: already authenticated).
5. Wait up to 100 ms for `HECI_FWSTS5` bit 19.

On DG2 the HuC can only be loaded once the mei GSC and PXP drivers are bound; i915 waits up to 10 s for the GSC and 5 s for
PXP and loads the HuC from a completion callback.

### 7.6 GSC firmware load and proxy start

Done on a worker after the GuC is running, with a kernel context on the GSCCS and the GSC forcewake domain held.

1. If `HECI_FWSTS1` (HECI1) bit 9 is already set the firmware is loaded: skip to step 6 (state is "running" if the proxy
   state is 5, otherwise "transferred").
2. Copy the whole firmware file into a 4 MiB buffer allocated from stolen memory and mapped in the GGTT; zero the rest.
   From this point the GSC holds a reference to that memory until the next function-level reset, so the driver must trigger
   an FLR when it unloads.
3. Wa_14018094691 (graphics IP 20.01, 20.02 and 20.04, i.e. Lunar Lake/Battlemage-class Xe2, tested on the primary GT,
   so it applies to the media GT's GSC load): before the upload, write bit 31 (`LOCK`) to the multicast register
   `EU_SYSTOLIC_LIC_THROTTLE_CTL_WITH_LOCK` (`0xe534`) on the primary GT. It does not apply to Meteor Lake.
4. Submit a 4-dword batch on the GSCCS: `GSC_FW_LOAD` (`0x40400002`), buffer GGTT address low, high,
   `(buffer_size / 4096) | (1 << 31)` (limit valid). Wait for the request (1 s; 500 ms in i915).
5. Wait up to 500 ms for `HECI_FWSTS1` bit 9.
6. Query the compatibility version: GSC header with client id 7 (MKHI) followed by a 4-byte MKHI header
   `{group_id = 0x30, command = 0x42, reserved, result}`. The reply is the MKHI header followed by u16 `proj_major`, u16
   `compat_major`, u16 `compat_minor`, 5 reserved u16. Expected `proj_major`/`compat_major`: Meteor Lake 102/1, Lunar Lake
   104/1, Panther Lake 105/1, Nova Lake-S 108/1.
7. If the GuC had authenticated the HuC, run the GSC authentication step (7.5).
8. Proxy start (8.13): enable the HECI2 interrupt (`HECI_H_CSR.IE`), run one proxy exchange, then require the
   `HECI_FWSTS1` state to be 5.

i915 additionally checks the release version: Meteor Lake needs major 102; Arrow Lake-S at least 102.0.10.1878;
Arrow Lake-H/U at least 102.1.15.1926.

## 8. Firmware

### 8.1 Files

Paths are relative to the firmware directory. GuC files carry the major version only on released platforms; the driver
checks the major version in the file and warns if minor/patch are below the recommended ones.

xe driver:

| Platform | GuC | Recommended | HuC | GSC (compat major) |
|----------|-----|-------------|-----|--------------------|
| Nova Lake-S | `xe/nvl_guc_70.bin` | 70.71.0 | - | `xe/nvl_gsc_1.bin` (108.1) |
| Panther Lake | `xe/ptl_guc_70.bin` | 70.54.0 | `xe/ptl_huc.bin` | `xe/ptl_gsc_1.bin` (105.1) |
| Battlemage | `xe/bmg_guc_70.bin` | 70.54.0 | `xe/bmg_huc.bin` | - (flash) |
| Lunar Lake | `xe/lnl_guc_70.bin` | 70.53.0 | `xe/lnl_huc.bin` | `xe/lnl_gsc_1.bin` (104.1) |
| Meteor Lake (and Arrow Lake) | `i915/mtl_guc_70.bin` | 70.53.0 | `i915/mtl_huc_gsc.bin` | `i915/mtl_gsc_1.bin` (102.1) |
| DG2 | `i915/dg2_guc_70.bin` | 70.53.0 | - (not supported by xe) | - (flash) |
| DG1 | `i915/dg1_guc_70.bin` | 70.44.1 | `i915/dg1_huc.bin` | - |
| Alder Lake-P | `i915/adlp_guc_70.bin` | 70.44.1 | `i915/tgl_huc.bin` | - |
| Alder Lake-N, Alder Lake-S, Rocket Lake, Tiger Lake | `i915/tgl_guc_70.bin` | 70.44.1 | `i915/tgl_huc.bin` (not Alder Lake-N) | - |

i915 driver (first match that exists on disk wins; entries are tried in this order):

| Platform | GuC candidates | HuC candidates |
|----------|----------------|----------------|
| Meteor Lake | `i915/mtl_guc_70.bin` | `i915/mtl_huc_gsc.bin` |
| DG2 | `i915/dg2_guc_70.bin` | `i915/dg2_huc_gsc.bin` |
| Alder Lake-P | `i915/adlp_guc_70.bin`, `adlp_guc_70.1.1.bin`, `adlp_guc_69.0.3.bin` | `i915/tgl_huc.bin`, `tgl_huc_7.9.3.bin` |
| Alder Lake-S | `i915/tgl_guc_70.bin`, `tgl_guc_70.1.1.bin`, `tgl_guc_69.0.3.bin` | `i915/tgl_huc.bin`, `tgl_huc_7.9.3.bin` |
| DG1 | `i915/dg1_guc_70.bin` | `i915/dg1_huc.bin` |
| Rocket Lake, Tiger Lake | `i915/tgl_guc_70.1.1.bin` | `i915/tgl_huc_7.9.3.bin` |
| Jasper Lake, Elkhart Lake | `i915/ehl_guc_70.1.1.bin` | `i915/ehl_huc_9.0.0.bin` |
| Ice Lake | `i915/icl_guc_70.1.1.bin` | `i915/icl_huc_9.0.0.bin` |
| Comet Lake (rev >= 5) | `i915/cml_guc_70.1.1.bin` | `i915/cml_huc_4.0.0.bin` |
| Comet Lake (rev < 5), Coffee Lake, Kaby Lake | `i915/kbl_guc_70.1.1.bin` | `i915/kbl_huc_4.0.0.bin` |
| Gemini Lake | `i915/glk_guc_70.1.1.bin` | `i915/glk_huc_4.0.0.bin` |
| Broxton | `i915/bxt_guc_70.1.1.bin` | `i915/bxt_huc_2.0.0.bin` |
| Skylake | `i915/skl_guc_70.1.1.bin` | `i915/skl_huc_2.0.0.bin` |

i915's recommended GuC versions for the major-only file names: Meteor Lake and DG2 70.53.0, Alder Lake-P and Alder Lake-S
70.12.1, DG1 70.5.1. Files with a full version in the name (`_70.1.1`, `_69.0.3`) must match that version exactly.

The GSC file name carries the compatibility *minor* field of the table entry (`_1`), i.e. the compatibility major the driver
expects after the project number.

### 8.2 CSS image format (all GuC images; HuC up to DG1; embedded inside newer HuC images)

```
+------------+----------+-----------------+----------+----------+
| CSS header |  uCode   |  RSA signature  | modulus  | exponent |
|  128 bytes |          |  key_size_dw*4  | optional | optional |
+------------+----------+-----------------+----------+----------+
```

All fields are little-endian 32-bit.

| Offset | Field | Meaning |
|--------|-------|---------|
| `0x00` | `module_type` | `0x6` |
| `0x04` | `header_size_dw` | Dwords of everything that is not uCode: header + signature + modulus + exponent |
| `0x08` | `header_version` | |
| `0x0C` | reserved | |
| `0x10` | `module_vendor` | `0x8086` |
| `0x14` | `date` | 7:0 day, 15:8 month, 31:16 year |
| `0x18` | `size_dw` | Dwords of uCode + `header_size_dw` |
| `0x1C` | `key_size_dw` | RSA signature size in dwords (64 for a 2048-bit key) |
| `0x20` | `modulus_size_dw` | |
| `0x24` | `exponent_size_dw` | |
| `0x28` | `time` | 7:0 hour, 15:8 minute, 31:16 second |
| `0x2C` | reserved (5 dwords) | |
| `0x40` | `sw_version` | 23:16 major, 15:8 minor, 7:0 patch (release version) |
| `0x44` | `submission_version` | Same packing (GuC: host interface version) |
| `0x48` | reserved (11 dwords) | |
| `0x74` | `header_info` | 7:0 security version number; 31 copy valid |
| `0x78` | `private_data_size` | Bytes of private memory the GuC needs appended to the ADS |
| `0x7C` | `ukernel_info` | 31:16 device id; 15:8 production key; 3:2 build type (0 production, 1 pre-production, 2 debug); 1 encrypted; 0 copy valid |

Validation:

1. File size >= 128.
2. `(header_size_dw - key_size_dw - modulus_size_dw - exponent_size_dw) * 4 == 128`.
3. `ucode_size = (size_dw - header_size_dw) * 4`; `rsa_size = key_size_dw * 4`.
4. File size >= `128 + ucode_size + rsa_size` (modulus and exponent may be absent: a "truncated" image).
5. i915 additionally checks `module_type == 6` and `module_vendor == 0x8086` for the CSS inside a HuC CPD.

The signature starts at file offset `128 + ucode_size`. Only header + uCode are copied to the WOPCM.

### 8.3 GSC-style image formats

**Code partition directory (CPD)**: used at the start of new-style HuC files and inside the GSC image.

CPD header (20 bytes): u32 `header_marker` = `0x44504324` ("$CPD"); u32 `num_of_entries`; u8 `header_version` (2); u8
`entry_version` (1); u8 `header_length` (bytes, >= 20); u8 `flags`; u32 `partition_name`; u32 `crc32`.

CPD entries start at `header_length` and are 24 bytes each: char `name[12]` (NUL terminated); u32 `offset` (24:0 offset from
the start of the CPD, 25 huffman compressed); u32 `length`; 4 reserved bytes.

Manifest header (128 bytes), found through a CPD entry:

| Offset | Field |
|--------|-------|
| `0x00` | `header_type` (4 = manifest) |
| `0x04` | `header_length` (dwords) |
| `0x08` | `header_version` |
| `0x0C` | `flags` |
| `0x10` | `vendor` |
| `0x14` | `date` |
| `0x18` | `size` (dwords, header + extensions) |
| `0x1C` | `header_id` |
| `0x20` | `internal_data` |
| `0x24` | `fw_version`: u16 major, u16 minor, u16 hotfix, u16 build |
| `0x2C` | `security_version` |
| `0x30` | `meu_kit_version` (4 x u16) |
| `0x38` | `meu_manifest_version` |
| `0x3C` | `general_data[4]` |
| `0x40` | reserved (56 bytes) |
| `0x78` | `modulus_size` (dwords) |
| `0x7C` | `exponent_size` (dwords) |

**HuC file (DG2, Meteor Lake and later)**: the file starts with a CPD. Entry `"HUCP.man"` points to the manifest (release
version = `fw_version` major.minor.hotfix). Entry `"huc_fw"` points to the code: on Meteor Lake and later this is a complete
CSS image (parse it as in 8.2; its offset is the `css_offset` used for DMA and for locating the signature); on DG2 it is bare
code that only the GSC can load. A file that does not start with the CPD marker is parsed as a plain CSS image.

**GSC file**: starts with layout pointers (80 bytes):

| Offset | Field |
|--------|-------|
| `0x00` | `rom_bypass_vector[16]` |
| `0x10` | u16 `size` (of this structure without the bypass vector) |
| `0x12` | u8 `flags` (bit 0: a backup copy exists) |
| `0x13` | u8 reserved |
| `0x14` | u32 `crc32` |
| `0x18` | `datap` {u32 offset, u32 size} |
| `0x20` | `boot1` {offset, size} |
| `0x28`..`0x47` | `boot2` .. `boot5` |
| `0x48` | `temp_pages` |

At `boot1.offset` is a boot partition descriptor table: header (24 bytes): u32 `signature` = `0x000055AA`; u16
`descriptor_count`; u8 `version`; u8 `configuration`; u32 `crc32`; u32 `build_version`; 4 x u16 `tool_version`. Then
`descriptor_count` entries of 12 bytes: u32 `type` (15:0 type, 18 code sub-partition); u32 `sub_partition_offset` (from the
BPDT header); u32 `sub_partition_size`. The entry with type `1` (`GSC_RBE`) points to a CPD whose `"RBEP.man"` entry is the
manifest: release version major.minor.hotfix.build and the security version. The driver never needs to find the code: the
GSC ROM parses the image itself.

Bounds to check: file >= 80 bytes; `boot1.offset + boot1.size` inside the file; `boot1.size` >= BPDT header + entries; the
RBE offset inside `boot1`; the CPD header, its entry table and the manifest inside the remaining bytes.

A third layout ("late binding", flash partition table: marker `0x54504624` "$FPT", entries of 32 bytes with a 4-character
name, entry `"LTES"` -> CPD -> `"LTES.man"`) is used for fan-control and voltage-regulator firmware pushed through the mei
late-binding interface; it is outside this document.

### 8.4 ADS (additional data structure)

One GGTT buffer the GuC reads at boot (address in boot parameter 4). The xe layout is:

| Offset | Size | Part |
|--------|------|------|
| `0x0000` | `0x11DC` | `guc_ads` |
| `0x11DC` | `0x60` | `guc_policies` |
| `0x123C` | `0x280` | `guc_gt_system_info` |
| `0x14BC` | `0x4000` | `guc_engine_usage` (legacy busyness records, 16 x 32 records of 32 bytes; zero) |
| `0x54BC` | `0x80` | `guc_um_init_params` |
| `0x553C` | variable | save/restore register entries (`guc_mmio_reg`, 16 bytes each) |
| page aligned | | golden context images, one per used engine class, each page aligned |
| page aligned | 4 KiB | workaround KLV list |
| page aligned | variable | state-capture register lists (first page holds an empty "null" list) |
| page aligned | `private_data_size` (page aligned) | GuC private data (zero) |

The parts after the fixed structures may be laid out differently as long as the pointers in `guc_ads` are right. Zero the
whole buffer before filling. Allocate at least 256 KiB of slack for golden contexts (the size is not known before hwconfig).

`guc_ads` (indices: 16 engine classes x 32 instances):

| Offset | Field | Content |
|--------|-------|---------|
| `0x0000` | `reg_state_list[16][32]` | Per class and *physical* instance: {u32 GGTT address of that engine's register entries, u16 count, u16 reserved} |
| `0x1000` | reserved | |
| `0x1004` | `scheduler_policies` | GGTT address of `guc_policies` |
| `0x1008` | `gt_system_info` | GGTT address of `guc_gt_system_info` |
| `0x100C` | reserved | |
| `0x1010` | `control_data` | 0 |
| `0x1014` | `golden_context_lrca[16]` | Per class: GGTT address of the golden context image |
| `0x1054` | `eng_state_size[16]` | Per class: size in bytes of the engine-state part of the context image, i.e. the replayable context image size minus the size of its leading register-state block |
| `0x1094` | `private_data` | GGTT address of the private data area |
| `0x1098` | `um_init_data` | GGTT address of `guc_um_init_params` (only with unified shared memory / page faults) |
| `0x109C` | `capture_instance[2][16]` | Per owner (0 PF, 1 VF) and capture class: GGTT address of the engine-instance register list |
| `0x111C` | `capture_class[2][16]` | Same for engine-class lists |
| `0x119C` | `capture_global[2]` | Global list per owner |
| `0x11A4` | `wa_klv_addr_lo` | GGTT address of the workaround KLV list (only if non-empty) |
| `0x11A8` | `wa_klv_addr_hi` | |
| `0x11AC` | `wa_klv_size` | Bytes used |
| `0x11B0` | reserved (11 dwords) | |

`guc_policies`:

| Offset | Field | Value |
|--------|-------|-------|
| `0x00` | `submission_queue_depth[16]` | 0 |
| `0x40` | `dpc_promote_time` | 500000 (µs) |
| `0x44` | `is_valid` | 1 |
| `0x48` | `max_num_work_items` | 15 |
| `0x4C` | `global_flags` | bit 0 `DISABLE_ENGINE_RESET` (set only when the driver wants hangs left untouched for debugging) |
| `0x50` | reserved (4 dwords) | |

To change policies at run time, write a fresh `guc_policies` into GGTT memory and send `GLOBAL_SCHED_POLICY_CHANGE`
(`0x506`) with its GGTT address.

`guc_gt_system_info`:

| Offset | Field | Content |
|--------|-------|---------|
| `0x000` | u8 `mapping_table[16][32]` | Indexed by GuC class and *logical* instance; value = physical instance; unused entries = 32 |
| `0x200` | u32 `engine_enabled_masks[16]` | Per GuC class: bit mask of physical instances present |
| `0x240` | u32 `generic_gt_sysinfo[16]` | [0] number of enabled slices; [1] VDBOX-SFC support mask; [2] doorbells per SQIDI = `DIST_DBS_POPULATED[23:16] + 1` (Gen12+ integrated only); rest 0. i915 fills [0] and [1] as described below; xe leaves both 0 |

`generic_gt_sysinfo` [0] and [1] as i915 computes them (`intel_guc_ads.c`):

- [0]: population count of the slice mask from the fuse registers (the same count user space sees as the number of
  slices).
- [1]: one bit per *physical* video-decode (VDBOX) instance that has access to a scaler/format-converter (SFC):
  1. Gen11: every even *logical* VDBOX instance.
  2. Gen12: every even physical instance; an odd instance also gets the bit when the even instance before it is fused
     off (the SFC is shared by each pair).
  3. Media IP 12.55 and later: in addition, the SFC of pair `p` (instance / 2) must be present: bit `p` of the SFC
     enable field, bits 27:24 of `0x911c`.

  The VDBOX enable mask comes from `0x9140` bits 7:0 (VEBOX from bits 19:16); below media IP 12.55 those fields are
  disable masks and are inverted first.

GuC engine classes: 0 render, 1 video decode, 2 video enhance, 3 copy (blitter), 4 compute, 5 GSC/other, 6 paging (copy
engines reserved for page-fault servicing; Nova Lake with firmware >= 70.69, logical instances renumbered from 0).

Save/restore register entry (`guc_mmio_reg`, 16 bytes): u32 `offset`; u32 `value` (0 in the ADS; filled by the GuC); u32
`flags`; u32 `mask` (0). Flags: 0 `MASKED` (register is a masked register); 1 `STEERING_NEEDED`; 2 `MASKED_WITH_VALUE`; 3
`RESTORE_ONLY`; 16:12 steering group; 23:20 steering instance (for multicast/replicated registers). Per engine the list
holds: every register the driver's workaround/tuning tables program for that engine (so the GuC restores them after an
engine reset), `RING_HWS_PGA`, `RING_IMR`, `CCS_MODE` (on one render/compute-reset-domain engine when compute dispatch mode
is enabled), the `LNCFCMOCS` registers on the render engine where Wa_1607983814 applies, and `RING_IDLEDLY` where
Wa_16023105232 or Wa_14025941587 applies.

`guc_um_init_params` (128 bytes): u64 `page_response_timeout_in_us` (all ones = no timeout); 6 reserved dwords; then three
queue descriptors of 32 bytes each (0 page fault, 1 page fault response, 2 access counter): u64 `base_dpa` (physical address,
0 when the main GAM controller owns the queues), u32 `base_ggtt_address`, u32 `size_in_bytes` (64 KiB), 4 reserved dwords.
The three queues are consecutive 64 KiB pieces of one physically contiguous, uncached GGTT buffer.

Workaround KLV list: a packed sequence of KLVs (key in bits 31:16, value length in dwords in bits 15:0, then the values).
Section 16.3 lists which to include.

State-capture lists: each list is u32 `info` (15:0 number of entries) followed by `guc_mmio_reg` entries (offset and flags
filled, value 0). Section 15.5.

### 8.5 HXG message format

Every message (over MMIO or inside a CT message) starts with one header dword:

| Bits | Field | Values |
|------|-------|--------|
| 31 | `ORIGIN` | 0 host, 1 GuC |
| 30:28 | `TYPE` | 0 request, 1 event, 2 fast request, 3 no-response-busy, 5 no-response-retry, 6 response failure, 7 response success |
| 27:0 | `AUX` | type dependent |

| Type | AUX layout | Following dwords |
|------|------------|------------------|
| Request (0), event (1), fast request (2) | 27:16 `DATA0`; 15:0 `ACTION` | action parameters |
| Busy (3) | 27:0 counter | none |
| Retry (5) | 27:0 reason (0 unspecified) | none |
| Failure (6) | 27:16 hint; 15:0 error | none |
| Success (7) | 27:0 `DATA0` | response data |

- **Request**: the GuC answers with success, failure, retry or (first) busy. The sender waits.
- **Fast request**: the GuC does not answer on success; it sends a failure response (with the request's fence) on error. Used
  for all non-blocking host commands.
- **Event**: no answer in either direction. All unsolicited GuC-to-host notifications are events.

### 8.6 CT buffers

Two rings, one per direction, each with a 64-byte descriptor.

Descriptor: u32 `head` (dword index, written by the reader); u32 `tail` (written by the writer); u32 `status` (0 ok; bit 0
overflow; bit 1 underflow; bit 2 mismatch; bit 3 disabled); 13 reserved dwords.

The GuC takes the four addresses separately, so the layout is the driver's choice. The two drivers differ:

| Driver | Allocation | Offsets |
|--------|------------|---------|
| i915 | one GGTT allocation | H2G descriptor 0, G2H descriptor 2048, H2G ring 4096 (4 KiB), G2H ring 8192 (16 KiB) |
| xe | two allocations, both in system memory, GGTT-mapped | H2G: descriptor 0, ring 4096 (16 KiB). G2H: descriptor 2048, ring 4096 (128 KiB); the first 2 KiB is unused |

On discrete devices xe moves only the H2G allocation to device memory once the hwconfig table has been read; the G2H
allocation stays in system memory. Ring sizes must be multiples of 4 KiB. The host keeps half (xe) or a quarter (i915) of
the G2H ring as reserve for unsolicited events and only promises the rest as "credits".

Interrupt-less fallback: when the PCI device has no MSI/MSI-X enabled, xe also polls the G2H ring every 100 ms from a
worker ("safe mode"), so that a lost legacy interrupt cannot stall the channel.

**Registration** (over MMIO, after the GuC booted; zero both rings and descriptors first):

1. `HOST2GUC_SELF_CFG` (`0x0508`), 4 dwords: header (request, action `0x0508`); `(key << 16) | len`; value low; value high.
   The response `DATA0` is the number of keys accepted and must be 1. Send six of them, in this order:

   | Key | len | Value |
   |-----|-----|-------|
   | `0x0903` | 2 | GGTT address of the H2G descriptor |
   | `0x0902` | 2 | GGTT address of the H2G ring |
   | `0x0904` | 1 | H2G ring size in bytes |
   | `0x0906` | 2 | GGTT address of the G2H descriptor |
   | `0x0905` | 2 | GGTT address of the G2H ring |
   | `0x0907` | 1 | G2H ring size in bytes |

2. `HOST2GUC_CONTROL_CTB` (`0x4509`), 2 dwords: header; 1 = enable (0 = disable). Response `DATA0` must be 0.

**CT message**: one CT header dword followed by an HXG message:

| Bits | Field |
|------|-------|
| 31:16 | `FENCE`: sender's sequence number, echoed in the response |
| 15:12 | `FORMAT`: 0 = HXG |
| 11:8 | reserved, 0 |
| 7:0 | `NUM_DWORDS`: length of the HXG message that follows (1..255) |

**Sending** (host, under a lock):

1. `needed = len + 1`. Free space = `circ_space(tail, head, size)` using a cached `head`; if not enough, re-read `head`
   from the descriptor (a `head` beyond the ring size is corruption: set status overflow and stop using the channel).
2. If the message expects a G2H reply or completion event, also require that many dwords of G2H credit (section 10 gives the
   length per action; a blocking request reserves the maximum, 256 dwords). No room: back off and retry, processing G2H
   meanwhile; after about 1 s without progress declare the channel dead and reset the GT.
3. If the message would cross the end of the ring, zero-fill from `tail` to the end, set `tail = 0`, publish and start
   again (a zero dword is a CT header with length 0, which the GuC skips).
4. Write the CT header with the fence, then the HXG header: type request (blocking) or fast request (non-blocking), action
   in bits 15:0, then the parameters.
5. `tail = (tail + needed) % size`; memory barrier; write `tail` to the descriptor; raise the host-to-GuC interrupt.

Fence: a 16-bit counter. xe uses bits 14:0 as the sequence number and sets bit 15 on messages for which no response is
tracked, so a failure response for a fast request can be told apart.

**Blocking request**: send as type request, sleep until a response with the same fence arrives (1 s). Busy: wait again.
Retry: sleep `5 ms x attempt` and resend, up to 50 attempts. Failure: error and hint from the response. Success: `DATA0` or
the whole response (at most 255 dwords).

**Receiving** (on the GuC-to-host interrupt, and opportunistically while waiting):

1. If the G2H descriptor `status` is non-zero (other than a stale "disabled" bit) the channel is broken.
2. `avail = tail - head` (modulo size); 0 means empty.
3. Read the CT header at `head`; `len = NUM_DWORDS + 1`; if `len > avail` the channel is broken.
4. Copy the message, wrapping at the ring end; `head = (head + len) % size`; write `head` to the descriptor.
5. The HXG origin must be 1. Dispatch by type: responses go to the waiter with that fence (and release its G2H credit unless
   it was a busy indication); events are dispatched by action (section 10.7) and, for completion events, release the credit
   the sender reserved.

Page-fault and TLB-invalidation-done events are latency critical: xe handles them directly in the interrupt handler.

A broken channel (bad status, impossible indices, response to an untracked fence, timeouts) is recovered by a full GT
reset with a GuC reload.

### 8.7 Action reference: transport and housekeeping

Parameters are the dwords after the HXG header. "B" = blocking request, "F" = fast request, "M" = sent over MMIO.

| Action | Code | Kind | Parameters | Notes |
|--------|------|------|------------|-------|
| `HOST2GUC_SELF_CFG` | `0x0508` | M | `(key << 16) | len`, value lo, value hi | 8.6 |
| `HOST2GUC_CONTROL_CTB` | `0x4509` | M | 0 disable / 1 enable | 8.6 |
| `GET_HWCONFIG` | `0x4100` | M | GGTT address lo, hi, size | 8.9 |
| `CLIENT_SOFT_RESET` | `0x5507` | M | none | Sent before suspend/unload: the GuC forgets all host state |
| `AUTHENTICATE_HUC` | `0x4000` | B | GGTT address of the HuC signature | 7.5 |
| `OPT_IN_FEATURE_KLV` | `0x550E` | B | KLV buffer GGTT address lo, hi, number of dwords | 8.8 |
| `GLOBAL_SCHED_POLICY_CHANGE` | `0x0506` | F | GGTT address of a `guc_policies` | 8.4 |
| `UPDATE_SCHEDULING_POLICIES_KLV` | `0x0509` | B | inline KLVs | 10.6 |
| `REGISTER_G2G` | `0x4507` | B | `(dev << 16) | (tile << 12) | (type << 8) | (size / 4096 - 1)` (bit 16 device, 15:12 tile, 11:8 type, 7:0 size), descriptor GGTT address, ring GGTT address | GuC-to-GuC channel between the GTs of a device; type 0 in, 1 out. Slot layout below. Not enabled by current drivers |
| `DEREGISTER_G2G` | `0x4508` | B | `(dev << 16) | (tile << 12) | (type << 8)` | |
| `ENTER_S_STATE` / `EXIT_S_STATE` | `0x0501` / `0x0502` | | | Defined; current drivers use soft reset instead |

**G2G channel memory** (as xe would lay it out; the code exists but `xe_guc_g2g_wanted()` keeps it off): each GuC gets one
GGTT allocation of a 4 KiB descriptor area (64-byte descriptors) followed by one 4 KiB ring per slot. With `n` GuCs in the
device there are `n(n-1)/2` channels and two slots (in and out) per channel. "dev" is 0 for the primary GT, 1 for the media
GT; it is folded into the id only when the device has more GTs than tiles. Slot of the channel from GuC `near` to GuC `far`:

1. `a = near_tile`, `b = far_tile`; if GTs outnumber tiles, `a = (a << 1) | near_dev`, `b = (b << 1) | far_dev`. No slot if
   `a == b`.
2. If `b > a`: `x = b`, `y = a`, `dir = type`; else `x = a`, `y = b`, `dir = 1 - type`.
3. `idx = sum over i = y down to 1 of (n - i)`, plus `x - 1 - y`; then `slot = idx * 2 + dir`, with `n` the GT count.
4. Descriptor at `base + slot * 64`, ring at `base + 4096 + slot * 4096`; register with ring size 4096.

Every GuC registers both slots (type 0 and 1) for every other GuC of the device. xe's KUnit self-test
(`tests/xe_guc_g2g_test.c`) exercises this layout in three placements (the driver's own allocation, one buffer in system
memory shared by all GuCs, one buffer in one tile's local memory shared by all GuCs) with two test-only actions:

| Action | Code | Direction | Content |
|--------|------|-----------|---------|
| `TEST_G2G_SEND` | `0xF001` | host to GuC | far tile, far device, payload length in dwords, payload (opaque to the GuC) |
| `TEST_G2G_RECV` | `0xF002` | GuC to host (event, at the far GuC) | sender tile, sender device, payload length, payload |

The test sends 15 rounds of sequence numbers from each GuC to every other GuC, waiting (up to 100 ms, 1 ms polls) for the
previous number to arrive before sending the next, and checks that each arrives at the right GuC, in order. That the test
exists in the tree shows the layout is the intended one; whether a given firmware build implements the test actions
(they look like debug-firmware actions) is not stated.

### 8.8 Opt-in features

After every boot, build a list of zero-length KLVs (just the header dword `key << 16`) in GGTT memory and send
`OPT_IN_FEATURE_KLV` with its address and dword count (skip the message if the list is empty):

| Key | Feature | Condition |
|-----|---------|-----------|
| `0x4001` | Extended CAT (memory catastrophic) error: the notification carries a second dword with the error type | submission version >= 1.7.0 |
| `0x4004` | Uncorrectable local error notification | submission version >= 1.18.0 and the GT supports it |
| `0x4003` | Dynamic inhibit-context-switch | submission version >= 1.18.4, primary GT, Xe2+ or PVC, at most one compute engine exposed |

### 8.9 Hardware configuration table

Available on Alder Lake-P and graphics IP 12.55 and later, from the primary GT's GuC only.

1. Send `GET_HWCONFIG` with address 0 and size 0 over MMIO: the response `DATA0` is the table size in bytes (must be non-zero
   and at most 4 KiB in xe).
2. Allocate that much GGTT memory, send `GET_HWCONFIG` with its address and size.
3. The table is a sequence of {u32 key, u32 length in dwords, values}. Keys are in Abi section 8 (slices, EUs per subslice,
   memory sizes, cache sizes, URB limits, engine counts and so on). The driver passes the blob unmodified to user space,
   where Mesa parses it.

### 8.10 GuC log

One GGTT buffer, address and section sizes in boot parameter 0:

| Offset | Size | Content |
|--------|------|---------|
| 0 | 4 KiB | Three `guc_log_buffer_state` headers, in the order event data (debug), crash dump, state capture |
| 4 KiB | event size | Event-data ring (xe: 64 KiB; 8 MiB in a debug build; 16 MiB in a GuC-debug build) |
| after | crash size | Crash dump (xe: 16 KiB; 1 MiB in either debug build) |
| after | capture size | State-capture ring (xe: 1 MiB; 2 MiB in a GuC-debug build) |

Each section size must be expressible as (field + 1) x unit with the field widths of parameter 0 (crash 2 bits, event 4
bits, capture 2 bits; unit 4 KiB or 1 MiB).

`guc_log_buffer_state` (36 bytes): u32 `marker[2]`; u32 `read_ptr` (host-owned); u32 `write_ptr` (GuC-owned, changes at any
time); u32 `size`; u32 `sampled_write_ptr` (snapshot taken by the GuC when it raises the flush event; read this, not
`write_ptr`); u32 `wrap_offset`; u32 `flags` (bit 0 flush-to-file requested, bits 4:1 buffer-full count); u32 `version`.

Reading a section (on `NOTIFY_FLUSH_LOG_BUFFER_TO_FILE`, event `0x8003`, sent when a section is half full):

1. Copy the state header. `rd = read_ptr`, `wr = sampled_write_ptr`.
2. If the buffer-full count changed since last time, or `rd`/`wr` exceed the section size, treat the whole section as valid
   (`rd = 0`, `wr = size`).
3. Valid bytes are `[rd, wr)`, or `[rd, size)` plus `[0, wr)` when `rd > wr`.
4. Write `read_ptr = wr` and clear the flush flag in the shared header.
5. After all three sections are handled send `LOG_BUFFER_FILE_FLUSH_COMPLETE` (`0x30`) with parameter 0 (the debug buffer
   id) as a fast request.

Other log actions: `FORCE_LOG_BUFFER_FLUSH` (`0x302`, parameter 0); `UK_LOG_ENABLE_LOGGING` (`0x40`, one parameter: bit 0
logging enabled, bits 7:4 verbosity, bit 8 default logging).

The event data is an opaque binary stream that only Intel's decoder understands. xe can wrap a dump in a "log format
descriptor" stream for that decoder: file header {u64 magic `0x8086AAAA474C5346`, u32 version (major 1 in 31:16, minor 0)},
then records {u32 header (31:16 type, 15:0 magic `0x8086`), u32 dword count, data}. Record types are in Abi section 7. The
start of each section inside the raw buffer is recognised by marker pairs: log `0xCABBA9E6`/`0xDEADFEED`, crash dump
`0xCABBA9E6`/`0x8086DEAD`, state capture `0xCABBA9F7`/`0xBEEFFEED`. A "log init config" block (magic `0x8086900D`, version
1.0, then KLV-like items: firmware version, device id, TSC frequency, GMD id, build platform id) precedes them.

A crash is reported by event `NOTIFY_CRASH_DUMP_POSTED` (`0x8004`) or `NOTIFY_EXCEPTION` (`0x8005`), or by the same bits in
`SOFT_SCRATCH(15)` when CT is not up; the response is a GT reset and GuC reload.

### 8.11 Run-time states of a firmware

The drivers track each image through: not supported, disabled, selected, missing, error, available (file parsed and copied),
loadable (shared objects ready), load failed, transferred (DMA done), running (boot/authentication confirmed). After any GuC
reset both GuC and HuC fall back to "loadable" and must be transferred again.

### 8.12 GSC message transport

Every message to or from the GSC firmware starts with a 36-byte header:

| Offset | Field | Content |
|--------|-------|---------|
| 0 | u32 `validity_marker` | `0xA578875A` |
| 4 | u8 `heci_client_id` | 7 MKHI, 10 proxy, 17 PXP |
| 5 | u8 reserved | |
| 6 | u16 `header_version` | 1 |
| 8 | u64 `host_session_handle` | 0 for kernel messages without a session; otherwise a random 56-bit value with the client id in bits 63:56 |
| 16 | u64 `gsc_message_handle` | 0 in a new request; copied from a "pending" reply when resubmitting |
| 24 | u32 `message_size` | Header + payload, bytes |
| 28 | u32 `flags` | bit 0 (out) message pending: resubmit later; bit 1 (in) session cleanup |
| 32 | u32 `status` | 0 = ok (reply) |

Submission: a batch on the GSCCS (kernel context, GGTT addresses) with 8 dwords:

| Dword | Content |
|-------|---------|
| 0 | `GSC_HECI_CMD_PKT` = `0x40000006` (command type 2 in bits 31:29, opcode 0 in bits 28:22, length field 6) |
| 1, 2 | Input buffer GGTT address low, high |
| 3 | Input size in bytes |
| 4, 5 | Output buffer GGTT address low, high |
| 6 | Output buffer size in bytes |
| 7 | 0 |

Wait for the request to complete (1 s). Then check the reply: marker correct, `status` 0, `message_size` >= 36 + expected
payload. Poison the output header before submitting so a stale reply is not mistaken for a new one. The maximum PXP packet
is 64 KiB.

`GSC_FW_LOAD` = `0x40400002` (opcode 1, length field 2); see 7.6.

### 8.13 GSC proxy

The GSC cannot talk to the platform's CSME directly; the driver relays messages between the GSC (over the GSCCS) and CSME
(over the mei bus, component interface with `send(buf, size)` and `recv(buf, size)`). This must complete once after every
GSC firmware load, and again whenever the GSC raises the HECI2 interrupt.

Proxy header (16 bytes, after the GSC header): u32 `hdr` (7:0 type, 31:16 payload length in bytes); u32 `source`; u32
`destination`; u32 `status`. Addresses: `0x10000` driver, `0x20000` GSC, `0x30000` CSME. Types: 0 invalid, 1 query, 2
payload, 3 end, 4 notification.

Buffers: one 64 KiB GGTT buffer split into 32 KiB to-GSC and 32 KiB from-GSC; two 32 KiB system buffers for CSME.

Exchange (hold a mutex; clear the HECI2 interrupt first by writing `IS` to `HECI_H_CSR` of HECI2, never writing `RST`):

1. Build GSC header (client 10) + proxy header {type query, length 0, source driver, destination GSC, status 0}.
2. Send to the GSC (8.12); read the reply's proxy header.
3. If its type is "end": validate (source GSC, destination driver, status 0) and finish.
4. Otherwise validate (source GSC, destination CSME, header + length fits, a payload message has non-zero length, type not
   invalid), then send proxy header + payload to CSME and receive CSME's reply (at least 16 bytes; source CSME, destination
   GSC).
5. Wrap CSME's reply in a new GSC header (client 10) and go to step 2.

Interrupt handling: `HECI_H_CSR` writes must always keep `RST` clear; enable with `IE`, acknowledge with `IS`. If the mei
component is not bound yet when a request arrives, wait for it up to 20 s.

Engine reset interaction (Wa_14015076503, Meteor Lake): before resetting the GSC engine while the firmware is loaded, set
`HECI_H_GS1.ER_PREP` on HECI2, then in `HECI_H_CSR` clear `RST` and set `IG`, and wait 200 ms; clear `ER_PREP` afterwards.
The `GSC_ER_COMPLETE` interrupt follows; if `GSCI_TIMER_STATUS` then reads 1 (timer expired) the GSC is dead and only a bus
reset recovers it.

## 9. Memory management

- Every address given to the GuC is a 32-bit global-GTT address in `[wopcm_size, 0xFEE00000)`. Objects must stay pinned
  while the GuC knows about them, and their PTEs must be valid before the address is sent.
- After changing GGTT PTEs that the GuC may have cached, invalidate its TLB: through action `TLB_INVALIDATION` with type
  `GUC` (below) when CT and submission are up; otherwise by MMIO: write `GUC_TLB_INV_CR = 1` (Gen12 .. Xe-HPG), or
  `PVC_GUC_TLB_INV_DESC1 = INVALIDATE` then `PVC_GUC_TLB_INV_DESC0 = VALID` (PVC, Xe2+).
- Wa_22016122933 (the standalone media GT of media IP 13.00, the Meteor Lake media GT): every buffer shared with
  that GT's GuC (CT, ADS, log, ...) is mapped uncached on the CPU side. The primary GT is not affected.

### 9.1 TLB invalidation through the GuC

With GuC submission the host must not touch the engines' TLB registers; it asks the GuC. Each request carries a host-chosen
sequence number that the GuC returns in `TLB_INVALIDATION_DONE` (`0x7001`, one dword). Reserve 3 dwords of G2H credit per
request.

Operation word: `type | (mode << 8) | (flush_cache << 31)`; type 0 full, 1 page selective (by address-space id), 2 page
selective by context, 3 GuC's own TLB; mode 0 heavy, 1 lite. The drivers use heavy mode and set the flush-cache bit.

| Purpose | Message |
|---------|---------|
| Everything on every engine | `TLB_INVALIDATION_ALL` (`0x7002`), seqno, op(full) |
| GGTT, GuC's view | `TLB_INVALIDATION` (`0x7000`), seqno, op(type 3) |
| GGTT, full | `TLB_INVALIDATION` (`0x7000`), seqno, op(full) |
| A range of one address space | `TLB_INVALIDATION` (`0x7000`), seqno, op(type 1), ASID, start low, start high, `log2(length) - 12` |
| A range, per context (type 2) | `TLB_INVALIDATION` (`0x7000`), seqno, op(type 2), GuC context id, start low, start high, `log2(length) - 12`: one message per registered context of the address space on that GT; only the last one carries the real seqno, the others the invalid seqno `0x100000`. With 8 or more exec queues of that address space on the GT a single full invalidation is sent instead; with none, nothing is sent if no invalidation is in flight (the request completes as cancelled), otherwise a GGTT invalidation carries the seqno to keep the done events in order |
| Fallback when range invalidation is unavailable, or the length exceeds the largest power of two that fits | `TLB_INVALIDATION` (`0x7000`), seqno, op(full) |

xe selects the per-context form through a per-device flag (`has_ctx_tlb_inval`, taken from the graphics IP description)
that no graphics IP in the reference tree sets yet; every current platform uses the address-space form. The per-context
form is therefore only known from the ABI header and xe's code; it is on the hardware-test list in section 19.

Range normalisation (the hardware takes a power-of-two sized, size-aligned range):

1. `length = max(end - start, 4 KiB)`; `align = roundup_pow_of_two(length)`.
2. `start = align_down(start, align)`; `end = align_up(end, align)`; `length = align`.
3. While `start + length < end`: `length <<= 1`; `start = align_down(original_start, length)`.
4. If `length >= 2 MiB`: `length = max(length, 16 MiB)`; `start = align_down(original_start, length)` (ranges between 2 MiB
   and 16 MiB are not supported).

`PAGE_RECLAMATION` (`0x7003`: seqno, GGTT address low/high of a page-reclaim list) follows a range invalidation on hardware
with page-reclaim assist (submission version >= 1.14.0); the preceding invalidation is then sent with an invalid seqno and
without the flush-cache bit, and `PAGE_RECLAMATION_DONE` (`0x7004`, one dword seqno) completes the pair.

### 9.2 Page faults

On devices with recoverable page faults the GuC forwards each fault as event `REPORT_PAGE_FAULT_REQ_DESC` (`0x6002`) with a
4-dword descriptor:

| Dword | Bits | Field |
|-------|------|-------|
| 0 | 2:0 | fault level |
| 0 | 10:3 | source id |
| 0 | 18 | TRVA fault (Xe2: fault must be NACKed) |
| 0 | 24:19 | engine instance |
| 0 | 27:25 | engine class |
| 0 | 31:28 | pdata low |
| 1 | 11:0 | pdata high (value = low | high << 4) |
| 1 | 31:12 | ASID |
| 2 | 1:0 | access type (0 read, 1 write, 2 atomic) |
| 2 | 3:2 | fault type |
| 2 | 9:4 | VF id |
| 2 | 11 | prefetch |
| 2 | 31:12 | virtual address bits 31:12 |
| 3 | 31:0 | virtual address bits 63:32 |

After servicing, reply with fast request `PAGE_FAULT_RES_DESC` (`0x6003`) and 2 dwords:

| Dword | Bits | Field |
|-------|------|-------|
| 0 | 0 | valid = 1 |
| 0 | 1 | "success": the drivers set this bit when servicing **failed** (non-zero error) |
| 0 | 4:2 | reply type: 0 access |
| 0 | 11:10 | descriptor type: 1 fault response (0 = TLB invalidation) |
| 0 | 31:12 | ASID |
| 1 | 5:0 | VF id |
| 1 | 6 | prefetch (echoed only on failure) |
| 1 | 12:7 | engine instance |
| 1 | 15:13 | engine class |
| 1 | 31:16 | pdata |

Replies may be batched: xe writes up to 16 replies into the H2G ring before publishing the tail once.

`ACCESS_COUNTER_NOTIFY` (`0x6004`) delivers an access-counter descriptor on hardware with access counters (layout from
`xe_guc_fwif.h`; no driver in the reference tree handles the event, but xe in Linux 6.8 did, in `xe_gt_pagefault.c`,
and the units below come from that version):

| Dword | Bits | Field |
|-------|------|-------|
| 0 | 0 | type: 0 trigger, 1 notify |
| 0 | 31:1 | sub-granularity bits 30:0 |
| 1 | 0 | sub-granularity bit 31 |
| 1 | 8:3 | engine instance |
| 1 | 11:9 | engine class |
| 1 | 31:12 | ASID |
| 2 | 5:0 | VF id |
| 2 | 10:8 | granularity |
| 2 | 31:17 | virtual address range, low part |
| 3 | 31:0 | virtual address range, high part |

Decoding (Linux 6.8 xe):

1. Granularity code (dword 2 bits 10:8): 0 = 128 KiB, 1 = 2 MiB, 2 = 16 MiB, 3 = 64 MiB.
2. Base address = dword 3 as bits 63:32 and dword 2 bits 31:17 in place (bits 16:0 zero), i.e. `(dw3 << 32) | (dw2 &
   0xFFFE0000)`.
3. Sub-granularity is a 32-bit mask (bits 30:0 from dword 0 bits 31:1, bit 31 from dword 1 bit 0); each bit stands for
   one 1/32 of the granule (4 KiB for 128 KiB granules up to 2 MiB for 64 MiB granules).
4. xe 6.8 handled only type 0 (trigger) descriptors, rejecting notify ones; it took the lowest set sub-granularity bit `b` and serviced the address `base + b * granule / 32` only.
5. The event needs no reply.
## 10. Command submission

With GuC submission the host never writes the execlist submit port. It registers each context with the GuC under a small
integer id, updates the context's ring tail in the context image, and tells the GuC the context has work. The context image
(LRC), ring and per-process HWSP formats are in [MemoryAndSubmission.md](MemoryAndSubmission.md).

### 10.1 Context ids

`guc_id` is a 16-bit number, 0..65534 (`0xFFFFFFFF` = unknown in notifications). A parallel (multi-LRC) context of width N
uses N consecutive ids; the first is the id used in messages.

### 10.2 Registering a context

Fast request `REGISTER_CONTEXT` (`0x4502`), 11 parameters:

| # | Parameter |
|---|-----------|
| 1 | flags: bit 0 kernel-mode-driver context (always 1); bits 2:1 type (0 normal, 1 compression save, 2 compression restore) |
| 2 | `guc_id` |
| 3 | GuC engine class |
| 4 | engine submit mask: bit per *logical* instance the context may run on (more than one bit = virtual engine, the GuC load-balances) |
| 5, 6 | work-queue descriptor GGTT address low, high (0 for a normal context) |
| 7, 8 | work-queue base GGTT address low, high (0) |
| 9 | work-queue size in bytes (0) |
| 10, 11 | context descriptor low, high (the LRC GGTT address with the usual descriptor flag bits, as would be written to the submit port) |

Parallel contexts use `REGISTER_CONTEXT_MULTI_LRC` (`0x4601`): parameters 1..9 as above (with a real work queue), then the
number of contexts N, then N descriptors (low, high each), parent first.

Right after registering, set the scheduling policies (10.5).

### 10.3 Scheduling a context

State per context on the host: registered, enabled (the GuC may run it), pending enable, pending disable, destroyed,
suspended, reset, killed, banned.

| Step | Message | G2H credit |
|------|---------|------------|
| First submission (or after a disable) | Write the ring tail into the context image. `SCHED_CONTEXT_MODE_SET` (`0x1001`): `guc_id`, 1 (enable). For a parallel context follow with `SCHED_CONTEXT` | 4 dwords |
| Later submissions | Write the ring tail into the context image, then `SCHED_CONTEXT` (`0x1000`): `guc_id` | none |
| Stop running it | `SCHED_CONTEXT_MODE_SET`: `guc_id`, 0 (disable) | 4 dwords |
| Forget it | `DEREGISTER_CONTEXT` (`0x4503`): `guc_id`. Only after scheduling is disabled | 3 dwords |

Completions:

- `SCHED_CONTEXT_MODE_DONE` (`0x1002`): `guc_id`, runnable state (1 enabled, 0 disabled). Until it arrives no other mode
  change may be sent for that context. If it does not arrive within 5 s, ban the context and reset the GT.
- `DEREGISTER_CONTEXT_DONE` (`0x4600`): `guc_id`. Only now may the id and the context memory be reused.

A context whose job has completed needs no message: the GuC sees the ring go idle. Job completion is detected by the host
from the usual user interrupt / seqno in the HWSP.

Preempting or killing a context immediately: first set its preemption timeout to 1 µs with a policy update (10.5), then
disable scheduling.

`SCHED_CONTEXT` wakes the GuC for that context and is all that is needed when new commands were appended to an already
enabled context. With "ULLS" chained jobs xe skips even that and releases a semaphore in the context instead.

### 10.4 Parallel submission work queue

A parallel context has a scratch area in the parent's context object. xe: 2 KiB at byte 2048 of the parent's per-process
hardware status page (the second half of that page; the same space holds the "ULLS" data of non-parallel contexts).
i915: a whole 4 KiB page appended after the context image, with every offset below past 192 doubled (work queue at 2048,
2048 bytes).

| Offset (xe) | Size | Content |
|-------------|------|---------|
| 0 | 128 | work-queue descriptor: u32 `head` (bytes, written by the GuC), u32 `tail` (bytes, written by the host), u32 `error_offset`, u32 `wq_status` (1 active, 2 suspended, 3 command error, 4 engine id not used, 5 suspended from reset), 28 reserved dwords |
| 128 | 64 | "go" semaphore: one u32 in its own cache line, written by the parent to release the children |
| 192 | 9 x 64 | "join" semaphores, one cache line per child (up to 9), written by each child when it reaches the sync point |
| 768 | 256 | unused |
| 1024 | 1024 | work queue ring (bytes; items are dword-granular) |

Before registering, zero the first 1024 bytes and set `wq_status = 1`. A work item for a context of width N is `N + 3`
dwords:

| Dword | Content |
|-------|---------|
| 0 | 7:0 type = 5 (multi-LRC); 26:16 length in dwords after this one (`N + 2`) |
| 1 | parent context descriptor, low 32 bits |
| 2 | 15:0 `guc_id`; 28:18 parent ring tail in qwords |
| 3 | 0 (fence id) |
| 4.. | child ring tails in qwords, one per child |

Appending:

1. If the item does not fit before the end of the ring, first write a no-op item at `tail` (type 4, length = remaining
   dwords minus one) and set `tail = 0`.
2. Wait for space (`circ_space(tail, head, 1024)`, re-reading `head` from the descriptor), backing off up to 2 s; then
   reset the GT.
3. Write the item, advance `tail`, memory barrier, write `tail` to the descriptor, then send `SCHED_CONTEXT`.

### 10.5 Per-context policies

Fast request `HOST2GUC_UPDATE_CONTEXT_POLICIES` (`0x100B`): `guc_id`, then one or more 2-dword KLVs
`{(key << 16) | 1, value}`:

| Key | Policy | Value |
|-----|--------|-------|
| `0x2001` | execution quantum | time slice in µs |
| `0x2002` | preemption timeout | µs; 1 forces immediate preemption on disable |
| `0x2003` | scheduling priority | 0 kernel-high, 1 high, 2 kernel-normal, 3 normal (0 is the most urgent) |
| `0x2004` | preempt to idle on quantum expiry | boolean |
| `0x2005` | SLPC frequency request | flags; bit 28 = compute (low-latency) context: SLPC ramps frequency aggressively |

xe maps its priorities: low -> 3, normal -> 2, high -> 1, kernel -> 0, and sends priority, quantum, preemption timeout and
the SLPC word at registration.

### 10.6 Global scheduling policy KLVs

After every boot (submission version >= 1.1.0), if the GT has compute engines, send blocking request
`UPDATE_SCHEDULING_POLICIES_KLV` (`0x0509`) with inline KLV `0x1001` (render/compute yield), length 2: yield duration 80 ms,
yield ratio 20 %. (Render and compute engines share hardware; this makes a busy compute context yield to render.)

### 10.7 GuC-to-host events

| Event | Code | Payload | Host action |
|-------|------|---------|-------------|
| `SCHED_CONTEXT_MODE_DONE` | `0x1002` | `guc_id`, state | 10.3 |
| `DEREGISTER_CONTEXT_DONE` | `0x4600` | `guc_id` | 10.3 |
| `SCHED_ENGINE_MODE_DONE` | `0x1004` | | ignore |
| `CONTEXT_RESET_NOTIFICATION` | `0x1008` | `guc_id` | The GuC reset the engine because this context hung. Ban the context, collect error state, complete its jobs with an error |
| `ENGINE_FAILURE_NOTIFICATION` | `0x1009` | GuC class, instance, reason | An engine reset failed: full GT reset |
| `NOTIFY_MEMORY_CAT_ERROR` | `0x6000` | `guc_id` (or `0xFFFFFFFF`), optional error type | Unrecoverable page fault in this context: ban it |
| `NOTIFY_UNCORRECTABLE_LOCAL_ERROR` | `0x6005` | `guc_id` | Ban the context |
| `STATE_CAPTURE_NOTIFICATION` | `0x8002` | status (7:0: 0 ok, 1 no space) | Read the state-capture log section (15.5) |
| `NOTIFY_FLUSH_LOG_BUFFER_TO_FILE` | `0x8003` | | 8.10 |
| `NOTIFY_CRASH_DUMP_POSTED`, `NOTIFY_EXCEPTION` | `0x8004`, `0x8005` | | GuC died: GT reset |
| `TLB_INVALIDATION_DONE`, `PAGE_RECLAMATION_DONE` | `0x7001`, `0x7004` | seqno | 9.1 |
| `REPORT_PAGE_FAULT_REQ_DESC` | `0x6002` | 4 dwords | 9.2 |
| `NOTIFY_MULTI_QUEUE_CONTEXT_CGP_SYNC_DONE` | `0x4604` | primary `guc_id` | 10.8 |
| `NOTIFY_MULTI_QUEUE_CGP_CONTEXT_ERROR` | `0x4605` | 6 dwords; dword 2 = `guc_id` | Ban that queue |

### 10.8 Multi-queue groups (Xe3 and later)

A group of contexts sharing one address space and one hardware context slot. The first ("primary") queue is registered with
`REGISTER_CONTEXT_MULTI_QUEUE` (`0x4602`): flags, primary `guc_id`, engine class, submit mask, 0, then the GGTT address
(low, high) of a "context group page" (CGP). Reserve 3 dwords of G2H credit; completion is the CGP-sync-done event.

CGP layout (4 KiB, dwords): [0] version (major in bits 15:8 = 1); [16], [17] 64-bit bitmap of queue positions whose entries
changed; from dword 32, two dwords per queue position `p`: [32 + 2p] low 32 bits of that queue's context descriptor,
[33 + 2p] the primary's `guc_id`.

Adding or changing a secondary queue: wait until no sync is pending (1 s, else ban the group and reset), write the queue's
entry, set only its bit in the bitmap, then send `MULTI_QUEUE_CONTEXT_CGP_SYNC` (`0x4603`) with the primary's `guc_id`.
Secondary queues are never registered, enabled or deregistered individually; all scheduling messages name the primary.

### 10.9 The v69 interface (i915 fallback)

GuC release 69 (submission version 0.10.0, see 1.2) predates the register-by-value scheme of 10.2. i915 still lists
`adlp_guc_69.0.3.bin` and `tgl_guc_69.0.3.bin` as last-resort files for Alder Lake-P and Alder Lake-S. Boot, ADS, CT,
SLPC and the scheduling messages `SCHED_CONTEXT_MODE_SET`, `SCHED_CONTEXT`, `DEREGISTER_CONTEXT` and their done events are
as in v70. What differs:

**Context descriptor pool.** One GGTT allocation of 65535 descriptors of 128 bytes each (page-aligned size), indexed by
`guc_id`. Before registering, the host fills the context's descriptor (`guc_lrc_desc_v69`, packed):

| Offset | Field | Content |
|--------|-------|---------|
| `0x00` | u32 `hw_context_desc` | the context's LRC address with descriptor flag bits (as written to the submit port) |
| `0x04` | u32 `slpm_perf_mode_hint` | 0 (only for the first SLPC version) |
| `0x08` | u32 `slpm_freq_hint` | 0 |
| `0x0c` | u32 `engine_submit_mask` | logical instances the context may run on |
| `0x10` | u8 `engine_class` | GuC engine class; 3 bytes reserved |
| `0x14` | u32 `priority` | 0 kernel-high, 1 high, 2 kernel-normal, 3 normal (as 10.5) |
| `0x18` | u32 `process_desc` | GGTT address of the process descriptor (parallel contexts), else 0 |
| `0x1c` | u32 `wq_addr` | GGTT address of the work queue (parallel), else 0 |
| `0x20` | u32 `wq_size` | bytes |
| `0x24` | u32 `context_flags` | bit 0 kernel-mode-driver context (always 1) |
| `0x28` | u32 `execution_quantum` | µs, 0 = no time slicing |
| `0x2c` | u32 `preemption_timeout` | µs, 0 = no timeout |
| `0x30` | u32 `policy_flags` | bit 0 preempt to idle when the quantum expires |
| `0x34` | u32 `reserved[19]` | 0 |

**Registration.** `REGISTER_CONTEXT` (`0x4502`) carries just `guc_id` and the GGTT address of that context's descriptor.
A parallel context uses `REGISTER_CONTEXT_MULTI_LRC` (`0x4601`): `guc_id`, number of contexts N, then N descriptor
addresses. The children use the N - 1 ids after the parent, so their descriptors are the next consecutive pool entries.

**Process descriptor** (parallel contexts only, packed, 192 bytes) in place of the v70 work-queue descriptor at the start
of the parent scratch area (10.4): u32 `stage_id` (= `guc_id`), u64 `db_base_addr` (0), u32 `head`, u32 `tail`, u32
`error_offset`, u64 `wq_base_addr`, u32 `wq_size_bytes`, u32 `wq_status` (set to 1 = active), u32 `engine_presence`, u32
`priority`, 36 reserved dwords. `head`/`tail` are used exactly like the v70 work-queue descriptor's; work items are the
same.

**Policies.** There are no policy KLVs (10.5, 10.6). Initial values go into the descriptor; later changes are single
actions, each a fast request with `guc_id` and the value:

| Action | Code | Value |
|--------|------|-------|
| `SET_CONTEXT_PRIORITY` | `0x1005` | priority 0..3 |
| `SET_CONTEXT_EXECUTION_QUANTUM` | `0x1006` | µs |
| `SET_CONTEXT_PREEMPTION_TIMEOUT` | `0x1007` | µs (1 µs before a forced disable, as in 10.3) |

The scheduling-policy KLV of 10.6 is skipped below submission version 1.1.0, and i915 sends no workaround KLVs below
release 70.10.0 (16.3).

## 11. Rendering and compute state

Not applicable. The GuC does not interpret command streams; see the per-generation documents and
[ExecutionUnitIsa.md](ExecutionUnitIsa.md).

## 12. Display

Not applicable. (`DE_GUCRMR`, `0x44054`, is a display-engine register that routes display interrupts to the GuC; current
drivers leave it alone.)

## 13. Video and other engines

The HuC firmware is consumed by the video decode/encode engines themselves (the media driver issues `HUC_*` commands in
batches on the VCS engines). The kernel's whole job is load and authentication (7.5) and reporting the result to user space
(section 17). Without an authenticated HuC, hardware HEVC/AV1 low-power encode bitrate control is unavailable.

The GSC provides protected content (PXP, client id 17) and HDCP 2.x (client id 18) services through the messages of 8.12.
Their commands, the KCR registers and interrupt, the session start and termination sequences and the HDCP message set
are in [GuCHuC.GscServices.md](GuCHuC.GscServices.md), together with the late-binding firmware push of discrete cards.

## 14. Interrupts

GuC interrupt vector (16 bits, reported in the identity register for class "other" instance 0 or 16):

| Bit | Source |
|-----|--------|
| 15 | `GUC2HOST`: the GuC wrote to the G2H CT buffer (or to the MMIO transport) |
| 14 | exec error |
| 13 | display event |
| 12 | semaphore signal |
| 11 | IOMMU to GuC |
| 10 | doorbell rang |
| 9 | DMA done |
| 8 | fatal error |
| 7 | notification error |
| 6..0 | software interrupts 6..0 (bit 0: a virtual function was migrated) |

Enable (Gen11+):

1. `GUC_SG_INTR_ENABLE` = `GUC2HOST` in the upper half (`0x80000000`).
2. Clear the `GUC2HOST` bit in `GUC_SG_INTR_MASK`: in the upper half for the primary GT's GuC, in the lower half for the
   media GT's GuC.

Disable / reset: write 0 to the enable and all ones to the mask register.

Handling: on `GUC2HOST`, drain the G2H ring (8.6). Latency-critical events are handled in the hard interrupt, the rest in a
worker. The same interrupt also signals an MMIO-transport reply, but the MMIO path polls.

GSC: enable `GSC_ER_COMPLETE` together with the usual engine interrupts for the GSCCS in `GUNIT_GSC_INTR_ENABLE`, plus bit 14
for HECI2; unmask the engine bits in `GUNIT_GSC_INTR_MASK` and bit 30 (= bit 14 << 16) in `HECI2_RSVD_INTR_MASK`. An
interrupt with class "other" instance 3 triggers a proxy exchange (8.13); instance 6 vector bit 5 is engine-reset complete.
On DG1, DG2 and PVC (no GSCCS; the GSC's HECI interface is exposed to a separate MEI driver, "GSCFI") only bit
14 is enabled and unmasked in `GUNIT_GSC_INTR_ENABLE`/`GUNIT_GSC_INTR_MASK`; that interrupt arrives as class "other"
instance 6 and is forwarded to the MEI driver, not handled by the GT code.

On platforms where the GuC handles engine interrupts for scheduling, the per-engine context-switch interrupts are consumed by
the GuC; the host keeps only the user interrupt (and error interrupts) unmasked.

## 15. Power, clocks, thermal, reset

### 15.1 SLPC (GT frequency control by the GuC)

Enabled by `FEATURE` bit 2 at boot. The host and GuC share an 8 KiB GGTT buffer:

| Offset | Content |
|--------|---------|
| 0 | header: u32 `size` (host writes 8192), u32 `global_state` (GuC writes; 3 = running), u32 `display_data_addr` |
| 64 | platform info (64 bytes, GuC private) |
| 128 | task state: u32 `status` (bit 0 GT-perf task, 11 DCC task enabled, 12 in DCC, 15 balancer, 16 IBC task, 17/18 IA limit); u32 `freq` (7:0 max unslice, 15:8 min unslice, 23:16 max slice, 31:24 min slice) |
| 192 | override parameters: u32 `bits[8]` (bit n set = parameter n overridden), u32 `values[256]` |
| 1280 | reserved up to 4096, then a 4 KiB mode-definition page |

Frequency fields are in units of 50/3 MHz (`MHz = raw * 50 / 3`). Parameters are in MHz.

All SLPC requests use action `HOST2GUC_PC_SLPC_REQUEST` (`0x3003`); first parameter `(event_id << 8) | argc`, then `argc`
arguments:

| Event | id | Arguments | Kind |
|-------|----|-----------|------|
| Reset (start) | 0 | shared-data GGTT address, 0 | fast |
| Shutdown | 1 | shared-data GGTT address, 0 | fast; then poll `global_state` until 0 (not running), xe 6.8 waited up to 5 ms (10 µs first poll, doubling). Sent by xe up to 2024 at stop/teardown and by the 2016 i915 SLPC series; dropped because the GuC is reset or loses CT at those points anyway, so current drivers do not send it |
| Platform info change, display mode change, flip complete | 2, 3, 4 | not used by any merged driver; see below | |
| Query task state | 5 | shared-data GGTT address, 0 | blocking; the GuC refreshes the task-state block |
| Set parameter | 6 | parameter id, value | fast |
| Unset parameter | 7 | parameter id | fast |

Events 2..4 belong to the first SLPC design (intel-gfx mailing list, "Add support for GuC-based SLPC" series by Tom
O'Rourke and Sagar Kamble, 2016, never merged). There the display-mode-change event carried one global word (active,
full-screen and vblank-synchronised pipe bit masks) and one word per pipe (refresh rate and flags) for up to 4 pipes,
sent only when that state changed, and the shared data's `display_data_addr` pointed at the same information. The exact
bit layout of those words is in patch 13 of that series, which could not be retrieved (the archive refused automated
access), and the current firmware's handling of these events is not documented anywhere; they stay in the open gaps.

Fused frequency limits (read once, before the first GuC load, with GT forcewake held; RP0 = highest, RPn = lowest, RPe =
most efficient, RPa = "achievable"):

| Graphics IP | Register | Fields | Unit |
|-------------|----------|--------|------|
| 12.70 and later, primary GT | `MTL_RP_STATE_CAP` `0x138000` | 8:0 RP0, 24:16 RPn | 50/3 MHz |
| 12.70 and later, primary GT | `MTL_GT_RPE` `0x13800c`, `MTL_GT_RPA` `0x138008` | 8:0 | 50/3 MHz |
| 12.70 and later, media GT | `MTL_MEDIAP_STATE_CAP` `0x138020` | 8:0 RP0, 24:16 RPn | 50/3 MHz |
| 12.70 and later, media GT | `MTL_MPE` `0x13802c`, `MTL_MPA` `0x138028` | 8:0 | 50/3 MHz |
| earlier (Tiger Lake .. DG2) | `RP_STATE_CAP` `0x145998` (PVC: `0x281014`) | 7:0 RP0, 15:8 RP1, 23:16 RPn | 50 MHz |
| earlier | `FREQ_INFO_REC` `0x145ef0` | 15:8 RPe, 31:16 RPa | 50 MHz |
| any | actual frequency: `MTL_MIRROR_TARGET_WP1` `0xc60` bits 8:0 (12.70+), else `GT_PERF_STATUS` `0x1381b4` bits 19:11 | | 50/3 MHz |

Start sequence (xe; all waits for `global_state` poll every 20 µs):

1. Zero the 8 KiB shared buffer and write `size = 8192`.
2. Send the reset event. Wait for `global_state == 3` for 5 ms; if that fails, wait up to 1 s more and, if it still fails,
   give up (dynamic frequency and GT sleep states stay off).
3. Panther Lake only: disable the duty-cycle-control task (parameter 4 = 0, parameter 5 = 1); on the primary GT with GuC
   70.48 or later also set parameter 29 (IBC version) = 3.
4. Send the query-task-state event and decode the current soft limits from the `freq` word. If the GuC's maximum is above
   RP0, set parameter 7 (`GLOBAL_MAX_GT_UNSLICE_FREQ_MHZ`) = RP0 (the GuC's default needs overclocking). If its minimum is
   above RP0 (server parts), set the minimum to RP0.
5. Battlemage and Crescent Island primary GT, and both GTs of Battlemage G21 (Wa_14022085890): raise the minimum to at
   least 1200 MHz.
6. Re-apply any minimum and maximum the user had set before the reset.
7. Wa_22019338487 (media IP 20.00; graphics IP 20.01 and media IP 30.00 A0..B0 except on virtual functions): remember the
   current min and max, then clamp them until the driver finishes loading: `cap = min(RP0, 800 MHz)` on a media GT,
   `min(RP0, 2133 MHz)` on the primary GT; min = `min(RPe, cap)`, max = `min(RP0, cap)`. The remembered values are put
   back at the end of driver load and after every GT reset. During an L2 flush the same workaround limits the maximum to
   2600 MHz (only when RP0 is higher) and waits up to 100 ms for the actual frequency to drop below it.
8. Parameter 26 (`STRATEGIES`) = 1 (compute-optimised strategy). Parameter 27 (`POWER_PROFILE`): 0 base, 1 power saving.

Setting the minimum (parameter 6, `GLOBAL_MIN_GT_UNSLICE_FREQ_MHZ`) is always preceded by parameter 28
(`IGNORE_EFFICIENT_FREQUENCY`) = 1 if the new minimum is below RPe, else 0. The drivers reject minimum or maximum values
outside RPn..RP0. Parameter changes must only be sent while `global_state == 3`.

Reading the current soft limits: send the query event, then decode the `freq` word.

Without SLPC (or before it runs) the host requests a frequency directly: write `RP_CONTROL` (`0xa024`) bits 10:9 = 2
(software control), write `round(MHz * 3 / 50)` into `RPNSWREQ` (`0xa008`) bits 31:23, wait 100..300 µs, write
`RP_CONTROL` bits 10:9 = 0. Before every GuC load xe requests the workaround-capped RP0 this way (faster load); at unload it
requests `min(cap, RPe)`. When the device runs without SLPC at all xe requests the highest frequency once and leaves it.

### 15.2 RC6 owned by the GuC

After SLPC is running send fast request `HOST2GUC_SETUP_PC_GUCRC` (`0x3004`) with parameter 1 (firmware control); the host
must then not program the RC6 control registers. Parameter 0 returns control to the host (send before unload/suspend).
On PVC xe sends no GUCRC message at all and keeps the host's C6 disabled; on devices that run without SLPC it enables C6
from the host instead. The RC mode can be changed with SLPC parameter 21 (`PWRGATE_RC_MODE`: 0 hardware, 1 no RC6, 2 static
timeout, 3 dynamic hysteresis).

### 15.3 Suspend, resume, reset

- **Suspend / unload**: wait for outstanding G2H, stop submission and CT, send `CLIENT_SOFT_RESET` (`0x5507`) over MMIO,
  then mark GuC and HuC as not loaded. Disable the GuC interrupt.
- **Resume / after any GT reset**: the GuC (and HuC) are gone. Repeat 7.1 step 6 from the reset: HuC DMA, ADS refill, GuC
  upload, interrupt, CT registration, opt-in KLVs, policies, SLPC start, RC, HuC authentication. Then re-register and
  re-enable every context that still has work and resubmit its unfinished jobs. The WOPCM registers and the GSC firmware
  survive a GT reset (the GSC does not survive an FLR or D3cold).
- **Runtime suspend with the GuC kept loaded** (xe, D3hot): pause submission, mark CT stopped without disabling it in the
  GuC; on resume re-enable the interrupt, clear the H2G ring contents and continue.
- **Engine hang**: detected by the GuC (preemption timeout expired while a context would not yield). The GuC resets the
  engine by itself, restores the registers of the ADS save/restore list and sends `CONTEXT_RESET_NOTIFICATION`. The host
  only cleans up. The host's own job timeout is a backstop: disable scheduling for the context with a 1 µs preemption
  timeout, wait for the done event, then inspect whether the job started and how long it ran (context timestamp difference,
  plus 5 % tolerance), and ban or resubmit.
- **GuC hang**: CT timeouts, crash/exception events, or a load failure. Full GT reset (`GDRST` with all domains, see the
  per-generation documents) and reload.

### 15.4 Engine activity (busyness)

Blocking request `SET_DEVICE_ENGINE_ACTIVITY_BUFFER` (`0x550C`): metadata GGTT address, 0, activity GGTT address, 0.
The GuC then maintains:

- metadata (16 bytes): u32 `guc_tsc_frequency_hz`, u32 `lag_latency_usec`, u32 `global_change_num`, u32 reserved;
- activity: per GuC class and logical instance (16 x 32 entries of 16 bytes): u16 `change_num`, u16 `quanta_ratio`, u32
  `last_update_tick`, u64 `active_ticks`.

Reading: if `global_change_num` is 0 or equal to the value seen last time, nothing changed; otherwise re-read the entry.
An engine is currently running if `last_update_tick` is non-zero; the time since then is the low 32 bits of the GPM
timestamp minus `last_update_tick`, to be added to `active_ticks`. xe reads that timestamp as the 64-bit `MISC_STATUS_0`
(`0xa500`, two 32-bit reads) shifted right by `3 - RPM_CONFIG0[2:1]` (`RPM_CONFIG0` is `0xd00`, field "CTC shift").
Ticks convert to time with `guc_tsc_frequency_hz`. `quanta_ratio` is the function's share of the engine in units of
1/32768 (`0x8000` = all of it): the "total" time reported for an engine is the elapsed CPU time multiplied by
`quanta_ratio / 32768`, converted to ticks. `SET_FUNCTION_ENGINE_ACTIVITY_BUFFER` (`0x550D`: number of functions, metadata address, 0,
activity address, 0) does the same per virtual function. The older `SET_ENG_UTIL_BUFF` (`0x550A`) interface is used by i915.

### 15.5 Error-state capture

Because the GuC resets a hung engine before the host knows, the GuC snapshots registers first. The host supplies the lists
(ADS, 8.4): for each owner (PF, VF) a global list, and per capture class an engine-class list and an engine-instance list.
Capture classes: 0 render+compute, 1 video, 2 video enhance, 3 blitter, 4 GSC/other, 5 paging. Classes with no engines point
to the shared empty list.

Registers listed by xe (engine-relative offsets are relative to the engine's MMIO base; the GuC applies the base per
instance):

- global: `FORCEWAKE_GT`;
- render/compute class: `RCU_MODE`, and on Xe-LP also `SC_INSTDONE`, `SC_INSTDONE_EXTRA`, `SC_INSTDONE_EXTRA2`;
- video-enhance class: `SFC_DONE(0..3)`;
- every engine instance: `HWSTAM`, `HWS_PGA`, `HEAD`, `TAIL`, `CTL`, `MI_MODE`, `GFX_MODE`, `ESR`, `EMR`, `EIR`, `IMR`,
  `IPEHR`, `INSTDONE`, `INDIRECT_RING_STATE`, `CURRENT_LRCA`, `ACTHD` (64-bit), `BBADDR` (64-bit), `START` (64-bit),
  `DMA_FADD` (64-bit), `EXECLIST_STATUS` (64-bit), `EXECLIST_SQ_CONTENTS` (64-bit); Xe3p render adds `CSMQDEBUG`;
- registers that need steering (per-slice `INSTDONE` copies) are added with the steering flags and group/instance set.

Output, in the state-capture log section (read like any log section, 8.10): a stream of groups. Group header: u32 `owner`
(7:0 VF id), u32 `info` (7:0 number of captures, 15:8 group type: 0 full, 1 partial). Each capture: u32 `owner`; u32 `info`
(3:0 capture type: 0 global, 1 engine class, 2 engine instance; 7:4 capture class; 11:8 engine instance); u32 `lrca`; u32
`guc_id`; u32 `num_mmio_entries` (9:0); then that many `guc_mmio_reg` entries with `value` filled. A group for one hang is
global, then class, then instance captures; match it to the context by `guc_id`/`lrca`.

## 16. Quirks and workarounds

### 16.1 Load and transport

| Condition | Action |
|-----------|--------|
| Gen9 | MMIO transport uses `SOFT_SCRATCH(0..3)` and `GUC_SEND_INTERRUPT`; GuC DOP clock gating must be enabled and `GUC_ARAT_C6DIS = 0x1FF` before load; WOPCM 1 MiB with the extra layout checks of 7.2 |
| Gen9 LP (Broxton, Gemini Lake) | `GT_PM_CONFIG` is at `0x138140`; 24 KiB reserved at the top of WOPCM |
| IP < 12.50 | Add `DISABLE_SRAM_INIT_TO_ZEROES | ENABLE_MIA_CACHING` to `GUC_SHIM_CONTROL` |
| Xe2+ and PVC | `GUC_SHIM_CONTROL.MOCS_INDEX` must be set; GuC TLB invalidation uses the `PVC_GUC_TLB_INV_DESC` pair |
| Wa_14025883347 | Extra idle-flow disable and SRAM wait before resetting a running GuC (7.4 step 1) |
| Wa_22016122933 (media IP 13.00 only) | CPU mappings of the media GT's GuC shared buffers must be uncached |
| Wa_14025515070 with submission version < 1.26.0 | Do not use indirect ring state |
| Locked WOPCM registers with a different layout | Cannot be changed; validate and use, or fail |
| DG2 HuC | Loaded by the GSC, needs the mei GSC + PXP drivers; xe does not support it |
| Battlemage and later discrete | GSC firmware comes from flash; a missing GSC file is not an error |
| GSC load and reset | Wa_14018094691 (Xe2 graphics IP 20.01, 20.02, 20.04) before upload (7.6); Wa_14015076503 (media IP 13.00, Meteor Lake) around GSC engine reset (8.13) |
| GuC boot slow | Usually the GT frequency was at minimum: request maximum before upload |

### 16.2 Where each workaround applies

xe evaluates workaround numbers from IP versions (graphics `GMD_ID` version x 100 + release, e.g. 20.04 = 2004; media
likewise) rather than from platform names. The rows below are the ones the GuC, HuC and GSC code tests, from
`xe_wa_oob.rules` and `xe_device_wa_oob.rules`; "not VF" means the match is skipped for an SR-IOV virtual function.
The platform for each IP version: 12.00 Tiger Lake, Rocket Lake, Alder Lake (pre-GMD_ID, from the PCI id); 12.55 DG2
and ATS-M; 12.60 PVC; 12.70, 12.71 and 12.74 Meteor Lake family (12.74 = Arrow Lake), all with media 13.00; 20.04 Lunar
Lake with media 20.00; 20.01 and 20.02 Battlemage with media 13.01; 30.00 Panther Lake with media 30.00. These pairs are
the GMD_ID values xe's own KUnit platform table (`tests/xe_pci.c`) uses for Meteor Lake, Lunar Lake, Battlemage and
Panther Lake. The 30.01..30.05, 35.xx and media 30.02/35.xx assignments to Panther Lake, Wildcat Lake, Nova Lake and
Crescent Island are given in [Xe2Xe3.md](Xe2Xe3.md) section 1.1, with the parts that are still uncertain marked there.

| Workaround | Applies to | Used for |
|------------|------------|----------|
| 1607983814 | graphics 12.00..12.10 | `LNCFCMOCS` registers in the render save/restore list (8.4) |
| 22012773006 | graphics 12.00..12.50 | `WA` boot flag (7.3) |
| 14014475959 | DG2 (i915 also: graphics 12.70 A0..B0) | `WA` boot flag (7.3) |
| 22011391025 | DG2 | `WA` boot flag (7.3) |
| 22012727170, 22012727685 | DG2-G11 | `WA` boot flag (7.3) |
| 18020744125 | PVC | `WA` boot flag (7.3) when the device has a render engine |
| 14018913170 | graphics 12.70..12.74, media 13.00, DG2 | `WA` boot flag (7.3) |
| 14015076503 | media 13.00 | GSC engine reset handshake (8.13) |
| 22016122933 | media 13.00 | uncached CPU mappings (section 9) |
| 14018094691 | graphics 20.01..20.02, 20.04 | GSC load lock bit (7.6) |
| 16023683509 | media 20.00; media 30.00 A0..B0; only with PSMI enabled | `WA` boot flag (7.3) |
| 14025515070 | graphics 20.04, 30.00..30.01, 30.03..30.05, 35.10 A0..B0; media 13.01..30.00, 30.02, 35.00 | indirect ring state gate (16.1) and KLV `0x900E` |
| 14025883347 | media 13.01..35.00; graphics 20.04..30.05 | GuC reset sequence (7.4) |
| 16021333562 | graphics 12.00..12.74; media 13.00 | KLV `0x9002` |
| 18024947630 | graphics 20.01, 20.04; media 20.00 | KLV `0x9005` |
| 16022287689 | graphics 20.01, 20.04 | KLV `0x9007` |
| 14022866841 | graphics 30.00 A0..B0; media 30.00 A0..B0 | KLV `0x900A` |
| 13011645652 | graphics 20.04..30.05 | KLV `0x9008` |
| 14022293748, 22019794406 | graphics 20.01..30.05 | KLV `0x9009` |
| 16026508708 | graphics 12.00..30.05; media 13.00..30.02 | KLV `0x900B` |
| 16026007364 | media 30.00 | KLV `0x900C` |
| 14020001231 | graphics 20.01..20.04, media 20.00..30.02; only with PSMI enabled | KLV `0x9004` |
| 22022079272 | media 35.03; graphics 35.10, 35.11 | KLV `0x900F` |
| 16029897822 | media 35.00; graphics 35.10 | KLV `0x9010` |
| 16030224309 | graphics 35.10 | KLV `0x9011` |
| 16023105232 | graphics 20.01..30.05; media 13.01..30.02 | `RING_IDLEDLY` in the save/restore list (8.4) |
| 14025941587 | graphics 20.01..35.11, media 13.01..35.03; not VF | `RING_IDLEDLY` in the save/restore list (8.4) |
| 22019338487 | media 20.00; graphics 20.01 (not VF); media 30.00 A0..B0 (not VF) | SLPC frequency caps (15.1) |
| 14022085890 | Battlemage G21 (device-level) | SLPC 1200 MHz minimum on both GTs (15.1) |

i915 also uses Wa_16019325821 / Wa_14019159160 (graphics 12.70..12.74) to set the render/compute switch-out workaround
flag at boot.

### 16.3 Workaround KLVs in the ADS

Add each KLV to the list of 8.4 when its condition holds (the workaround numbers are evaluated per platform/stepping by the
driver's workaround tables):

| Key | Values | Condition |
|-----|--------|-----------|
| `0x9001` serialized RA mode | none | i915 only: Wa_14019159160, graphics 12.70..12.74 |
| `0x9006` avoid GFX clear while active | none | i915 only: Wa_14019159160, graphics 12.70..12.74 |
| `0x9002` block interrupts when MGSR blocked | none | Wa_16021333562 (i915: additionally firmware >= 70.21.1, on graphics 12.70..12.74, media 13.00 or DG2) |
| `0x9005` GAM PFQ shadow tail polling | none | Wa_18024947630 |
| `0x9007` disable MTP during async compute | none | Wa_16022287689 |
| `0x900A` wake power domains for outbound MMIO | none | Wa_14022866841 |
| `0x9008` NP read/write to clear RCSM at CGP late restore | `0xC40` | Wa_13011645652 |
| `0x9009` back-to-back RCS engine reset | none | Wa_14022293748 or Wa_22019794406 |
| `0x900B` reset BB stack pointer on VF switch | none | Wa_16026508708, firmware >= 70.44 |
| `0x900C` restore unsaved media control register | `0x0`, `0xF` | Wa_16026007364, firmware >= 70.47 |
| `0x9004` disable PSMI interrupts at C6 entry, restore at exit | none | Wa_14020001231 |
| `0x900E` clear indirect ring state if idle at context registration | none | Wa_14025515070, firmware >= 70.53 |
| `0x900F` remap ranged TLB invalidation | none | Wa_22022079272, firmware >= 70.62 |
| `0x9010` ignore MMIO read of semaphore token 64 | none | Wa_16029897822, firmware >= 70.69, not Nova Lake-S |
| `0x9011` ignore multi-queue context complete with preempt in CSB | none | Wa_16030224309, firmware >= 70.73 |
| `0x5001` disable multi-queue | `1` | primary GT, multi-queue turned off by the administrator, firmware >= 70.66 |

A KLV the firmware does not know makes the boot fail with load status `0x75`, hence the version gates.
i915 builds the list only with GuC release 70.10.0 or later and only with GuC submission; xe has no such global gate.

## 17. Kernel-to-user interface

For reference when designing our own:

- i915 `I915_PARAM_HUC_STATUS` getparam (42): 0 = load not complete, 1 = loaded and fully authenticated (clear and
  protected media), 2 = loaded and authenticated for clear media only (the GSC step is still missing); errors -ENODEV (no
  HuC), -EOPNOTSUPP (disabled), -ENOPKG (file missing), -ENOEXEC (invalid image), -ENOMEM, -EIO (transfer or
  authentication failed).
- i915 `DRM_I915_QUERY_HWCONFIG_BLOB` and xe `DRM_XE_DEVICE_QUERY_HWCONFIG`: return the raw hwconfig table (8.9).
- xe `DRM_XE_DEVICE_QUERY_UC_FW_VERSION` (7): version per firmware type; only types 0 (GuC submission interface) and 1
  (HuC) are defined.
- Scheduling properties per exec queue/context (priority, timeslice, preemption timeout) map to the policies of 10.5.
- debugfs (both drivers): firmware status and versions, `GUC_STATUS` and scratch registers, CT state, log dump, log level,
  SLPC state, registered contexts.
- Module parameters: firmware path overrides for GuC, HuC and GSC (an empty path disables HuC/GSC), GuC log level.

## 18. Implementation checklist

1. **Parse** the three image formats; unit-test with truncated files and flipped size fields (every bound in 8.2, 8.3).
2. **WOPCM**: compute the layout, handle already-locked registers, keep the GGTT allocator out of `[0, wopcm_size)` and
   above `0xFEE00000`. Test: registers read back locked with the expected values.
3. **GuC boot** with a minimal ADS and parameters. Test: `GUC_STATUS` reaches ukernel `0xF0`, boot ROM `0x76`, auth status
   good. Negative test: corrupt one signature byte, expect boot ROM `0x50`.
4. **MMIO transport**: `GET_HWCONFIG` size query returns a plausible size; fetch and walk the table.
5. **CT**: register and enable; send one blocking request (`OPT_IN_FEATURE_KLV` or a policy update) and see the response
   fence match. Exercise ring wrap by sending many messages.
6. **Full ADS**: engine masks and mapping table, save/restore lists, golden contexts, capture lists, workaround KLVs. A
   wrong ADS shows as load status `0x71`/`0x74`/`0x75`.
7. **Submission**: register one context, enable, run a no-op batch, observe the user interrupt; then disable and deregister
   and see both done events. Then virtual engines and parallel contexts.
8. **Reset handling**: submit a spinning batch with a short preemption timeout and a competing context; expect
   `CONTEXT_RESET_NOTIFICATION` and a capture group.
9. **TLB invalidation** through the GuC with sequence numbers; verify done events for full and ranged requests.
10. **SLPC** start, limits, and GuC RC; check `global_state` and that the GT enters RC6 when idle.
11. **HuC**: DMA load before the GuC, authenticate, status bit set.
12. **GSC** (Meteor Lake+): load, `FWSTS1` bit 9, version query, proxy exchange against the mei stack, state 5, HuC second
    authentication, `FWSTS5` bit 19.
13. **Suspend/resume and GT reset**: full reload path, contexts re-registered.
14. **Log**: flush event handling, dump on crash.

## 19. Open gaps

Every gap below is classified. None of them stops a driver: both Linux drivers run without the missing information.

### Not needed by a driver (firmware-internal; no public source)

- **GuC log event stream.** Only the container (8.10) is known. The events are encoded per firmware build; the LFD
  wrapper has a "binary schema format" record type (`0x6000`, Abi section 7) for the decoder's schema, and no schema or
  decoder is published. Searched: xe and i915 log code, the LFD/LIC ABI headers, igt-gpu-tools (`intel_guc_logger`
  only copies the raw buffer). A driver only allocates, flushes and saves the buffer (8.10); decoding is a debugging aid
  that needs Intel's decoder or schema files.
- **SLPC events 2..4** (platform-info change, display-mode change, flip complete). The only description is the unmerged
  2016 SLPC series (15.1); the patch with the word layout ("Add Display mode event related data structures", patch 13
  of the April 2016 series) sits behind bot protection on the archives tried (lore.kernel.org, patchwork.kernel.org), and
  nothing says current firmware still handles these events. No merged driver sends them; SLPC works without them.
- **`control_data` in the ADS** (`0x1010`): both drivers write 0 and no source names any other value or meaning.
  Write 0.
- **`HECI_FWSTS3`, `FWSTS4`, `FWSTS6` and the `FWSTS2` bits other than 3 and 7** are not described for the GSC in any
  source (5.3). Searched: xe, i915, mei, igt. Both drivers need only the bits documented in 5.3.
- **SLPC frequency hints and the v69 descriptor's `slpm_*` fields** are always written 0; their meaning is not given.
  Write 0.
- **SR-IOV**: the open points listed at the end of [GuCHuC.SrIov.md](GuCHuC.SrIov.md) (the pre-70.12 meaning of
  "schedule if idle", which no supported firmware has, and the GuC's internal division of time between VFs);
  **GSC services**: those at the end of [GuCHuC.GscServices.md](GuCHuC.GscServices.md) (PXP session types no driver
  uses, the late-binding OCODE payload no driver sends).

### Needs a hardware test

The sources document the expected behaviour of these; only a run on real hardware can confirm it.

- **GuC-to-GuC channels** (8.7): layout and registration are what xe's G2G self-test uses, but no driver enables G2G in
  normal operation. Test: on a part with two GuCs (Meteor Lake or later), register the slots as in 8.7 and run the
  `TEST_G2G_SEND`/`RECV` exchange; expect every sequence number to arrive in order at the right GuC.
- **Context-selective TLB invalidation** (9.1, type 2): coded in xe, enabled on no platform. Test: on Xe2 or later issue a
  type 2 range invalidation for one context after changing a PTE and check that the context sees the new mapping while a
  full invalidation is not issued.
- **Access counters** (9.2): units come from the 6.8 driver, which was removed. Test: enable access counters on a
  discrete Xe2 part, touch a buffer from one engine, and check that the reported base and sub-granularity bit match the
  touched address with the units of 9.2.
- **SLPC shutdown** (15.1): arguments as xe sent them until 2024. Test: send it with SLPC running and check
  `global_state` goes to 0 within 5 ms.
- **v69 interface** (10.9): only i915 on Alder Lake with the 69.0.3 files uses it. Test: boot such a file and register one
  context through the descriptor pool.
- **Everything else**: nothing in this document or its companions was checked against real hardware.
