# Qualcomm Cloud AI 100 (AIC100, AIC080) inference accelerator

The Cloud AI 100 is a PCIe inference card. It is a complete SoC: an ARM A53 complex runs the device's management firmware (the QSM),
up to 16 Hexagon "NSP" DSP cores (scalar, HVX vector and HMX matrix units) run the networks, and up to 32 GB of LPDDR on the card holds
weights, activations and the network images. The host never reads or writes card memory directly. Everything goes through two
paths:

- **Control path.** The card's PCIe endpoint implements Qualcomm's MHI (Modem Host Interface) transport. The host boots the card
  over MHI and then exchanges messages with the firmware on logical MHI channels. The most important one, QAIC_CONTROL, carries
  "NNC" (neural network control) messages that load networks, assign resources and set up the data path.
- **Data path.** Sixteen DMA Bridge Channels (DBCs) move data between host memory and card memory. Each DBC is a pair of rings in
  host memory, a request queue and a response queue, with four head/tail registers in a PCI BAR. A request describes one DMA
  transfer plus optional semaphore operations and a doorbell write on the card, which is how the host starts work on the NSPs.

This document describes the card as the Linux `qaic` accel driver and the Mesa `earthqaic` Gallium driver use it: PCI resources,
the MHI register interface and its rings, boot (BHI, BHIe, Sahara), every message protocol on the MHI channels the kernel binds
(control, Sahara, SSR, RAS, timesync, boot log), the DBC request and response formats with the algorithms that build and consume
them, the Linux uAPI, and what the Mesa driver sends on top of it.

| Companion | Contents |
|---|---|
| [CloudAi100.Nnc.md](CloudAi100.Nnc.md) | Generated: every NNC enumeration (transaction types, command types, status codes, device flags), constant and the byte layout of every NNC command structure from the runtime headers Mesa ships |
| [CloudAi100.Metadata.md](CloudAi100.Metadata.md) | Generated: the compiled-network container (QPC), the network ELF's metadata (raw and FlatBuffers forms), the port tables and the execution context the NSP firmware passes to network threads, from Qualcomm's open user-mode runtime |

Conventions: all multi-byte fields on the wire and in host-memory structures are little-endian. Offsets are byte offsets. "Host to
device" (H2D) and "device to host" (D2H) name directions; MHI calls them uplink (UL, even channel numbers) and downlink (DL, odd
numbers). Nothing here was checked on hardware. Facts come from Mesa and Linux unless a statement names another source (section 2
lists them all); where another source disagrees with mainline, both are given and the text says which one Linux follows.

There is no other Qualcomm document in this folder that covers MHI or QAIC. The Adreno GPU documents ([AdrenoA6xx.md](AdrenoA6xx.md),
[AdrenoGmu.md](AdrenoGmu.md) and the rest) describe unrelated hardware; the only shared idea is a Qualcomm firmware image naming style.

## 1. Scope and identification

### 1.1 Devices

All parts use PCI vendor ID 0x17cb (Qualcomm).

| Device ID | Name | Linux family | Notes |
|---|---|---|---|
| 0xa100 | Cloud AI 100 (AIC100) | AIC100 | The main subject of this document |
| 0xa080 | Cloud AI 80 (AIC080) | AIC100 | Same silicon interface as AIC100 with fewer NSPs and lower clocks; driven identically |
| 0xa110 | AIC200 | AIC200 | Newer part; differences noted where the sources show them |
| 0xa111 | AIC200 virtual function | AIC200_VF | SR-IOV VF of the AIC200; differences noted where the sources show them |

All AIC100 SKUs, including the SA9000P (part of Snapdragon Ride), use device ID 0xa100; cards come as PCIe HHHL or dual M.2. There
is no subsystem-ID or revision decode in either source.

Mesa's PCI table lists only 0xa080 ("Qualcomm Cloud AI 80") and 0xa100 ("Qualcomm Cloud AI 100") under the loader driver name `qaic`,
and the earthqaic driver accepts a card only if its firmware variant string starts with `aic100` (section 11.1).

### 1.2 Telling the parts apart

There is no chip-ID register a driver needs to read. The PCI device ID selects the family, and the family selects:

| Property | AIC100 / AIC080 | AIC200 | AIC200 VF |
|---|---|---|---|
| BARs that must be present (memory BARs among 0-5) | 0, 2, 4 | 0, 1, 2, 4 | 0, 1, 2, 4 |
| BAR holding the MHI registers | 0 | 1 | 1 |
| BAR holding the DBC registers | 2 | 2 | 2 |
| MHI controller name (used to select behaviour) | "AIC100" | "AIC200" | "AIC200_VF" |
| First-stage boot image over BHI | `qcom/aic100/sbl.bin` | `qcom/aic200/sbl.bin` | none (the PF boots the card) |
| BHIe segment size | not used | 512 KiB | not used |
| Sahara image table | AIC100 table, non-streaming | AIC200 table, streaming | no Sahara channel |
| MHI channel set | table in 8.1 | subset (8.1) | small subset (8.1) |

The firmware reports its own versions and hardware details in the NNC status response (`host_api_info_dev_data_t.hwVersion`,
firmware version strings, serial numbers; see [CloudAi100.Nnc.md](CloudAi100.Nnc.md)).

## 2. Sources

Linux (7.4-rc7, commit 21eda3ea):

- `Documentation/accel/qaic/aic100.rst`, `aic080.rst`, `qaic.rst`, `index.rst`: hardware description, boot flow, DBC formats.
- `drivers/accel/qaic/qaic.h`, `qaic_drv.c`: PCI probe, BARs, MSI, device states, reset, power management, SR-IOV.
- `drivers/accel/qaic/mhi_controller.c`, `mhi_controller.h`: MHI channel and event-ring tables, register quirk, SBL recovery.
- `drivers/accel/qaic/qaic_control.c`: NNC wire protocol, CRC, DMA transfer continuation, activate/deactivate/terminate.
- `drivers/accel/qaic/qaic_data.c`: buffer objects, slicing, DBC request encoding, execute, IRQ handling, wait.
- `drivers/accel/qaic/sahara.c`, `sahara.h`: Sahara firmware transfer and memory-dump protocol, image tables.
- `drivers/accel/qaic/qaic_ssr.c`, `qaic_ssr.h`: subsystem-restart protocol and crash-dump download.
- `drivers/accel/qaic/qaic_ras.c`, `qaic_ras.h`: RAS error reports.
- `drivers/accel/qaic/qaic_timesync.c`, `qaic_timesync.h`: boot and periodic time synchronisation, QTimer.
- `drivers/accel/qaic/qaic_debugfs.c`, `qaic_debugfs.h`, `qaic_sysfs.c`: boot log channel, per-DBC state files.
- `drivers/accel/qaic/Kconfig`, `Makefile`.
- `include/uapi/drm/qaic_accel.h`: the uAPI.
- `drivers/bus/mhi/common.h`, `drivers/bus/mhi/host/internal.h`, `init.c`, `main.c`, `pm.c`, `boot.c`, `include/linux/mhi.h`: the MHI
  host stack (register map, context structures, ring elements, state machine, BHI/BHIe).
- `net/qrtr/mhi.c`: binds the IPCR channel (only its channel name was checked).

Mesa (27.0.0-devel, commit 3a97c266):

- `src/gallium/drivers/earthqaic/`: `README.md`, `TODO.md`, `lib.rs`, `bindings.h`, `earthqaic_device.rs`, `earthqaic_device.h`,
  `earthqaic_compute.rs`, `earthqaic_ml.rs`, `driver_dirs.rs.in`, `meson.build`.
- `src/gallium/drivers/earthqaic/qaic/`: `mod.rs` (semaphore helpers), `control.rs` (NNC messages), `data.rs` (BO and DBC ioctls),
  `network.rs` (load and activate), `metadata.rs` (compiled-network metadata), `ioctl.h`, `qaic_bindings.h`, `jit.fbs`.
- `src/gallium/drivers/earthqaic/qaic/c_inc/*.h`: the NNC runtime message headers (`hostNnc*.h`, `HostApiInfo.h`, `nncErrors.h`,
  `NspCmdProtocol.h`) and `c_inc/jit/*.h`.
- `src/gallium/drivers/earthqaic/jit/`: `device.rs`, `mem.rs`, `flatbuf.rs` (command-set protocol), `compiler.rs`, `operators.rs`.
- `src/gallium/drivers/earthqaic/qshim/`: the device-side shim sources (skimmed only for the command-set interface).
- `src/gallium/winsys/earthqaic/earthqaic_winsys.c`, `src/gallium/auxiliary/pipe-loader/pipe_loader_drm.c`,
  `src/loader/pci_id_driver_map.h`, `include/pci_ids/qaic_pci_ids.h`, `include/drm-uapi/qaic_accel.h`.

Other sources (each fact taken from them names its source where it is used):

- **Qualcomm's open user-mode runtime** ("QAic runtime", `github.com/quic/software-kit-for-qualcomm-cloud-ai-100`, commit c9479bed,
  September 2026; cloned read-only next to the other reference trees). It is the vendor's own user of the same kernel interface and
  was written against Qualcomm's downstream kernel driver:
  `lib/runtime-platform/inc/dev/aic100/qaic_accel.h` (the downstream uAPI), `lib/network-driver/inc/QDmaElement.h` (DBC request and
  response encoding), `QDmaBridgeQueue.h` (queue arithmetic), `src/QKmdDevice.cpp` (NNC command use: load, activate, state
  commands, deactivate, resource groups, partitions), `src/QImageParser.cpp` (metadata to DBC requests, card address composition),
  `lib/runtime-platform/inc/QNncProtocol.h`, `src/QRuntimePlatformKmdDevice.cpp` (status strings),
  `lib/metadata/metadata-common/inc/*.h` and `lib/metadata/metadata-flatbuffer/src/AicMetadataFlat.fbs` (network metadata and the
  NSP execution context), `lib/networkdesc/qpc/` (program container), `utils/qaic-device-partition/README`.
- **linux-firmware** (`qcom/aic100/*`, `WHENCE`): which images are published, their ELF and hash-segment headers (inspected with a
  header-parsing script only).
- **Linux 6.1** `drivers/bus/mhi/host/internal.h` (kernel.org): the SOC_HW_VERSION field layout, removed from later MHI code.
- `linux/include/linux/soc/qcom/mdt_loader.h` (7.4): the Qualcomm program-header segment-type field.
- Linux 7.4 `drivers/bus/mhi/host/boot.c`, `init.c`, `pm.c` RDDM paths and `Documentation/ABI/stable/sysfs-bus-mhi` (not read by the
  earlier pass).
- LLVM `llvm/include/llvm/BinaryFormat/ELF.h` (`EF_HEXAGON_ISA_V60` = 0x60 ... `EF_HEXAGON_ISA_V68` = 0x68) and Qualcomm's "Hexagon
  Application Binary Interface User Guide" (object files: processor version flags), for the Hexagon `e_flags` values.
- Mesa `qaic/control.rs` `NncDmaOptionType` for the `dma_type` values (the C headers name the enum but do not define it).
- kernel.org documentation of the qaic driver for Linux 6.8 (`accel/qaic/qaic.html`, the PART_DEV ioctl that was documented there).

## 3. Hardware overview

```
            host PCIe (Gen4 x8, MSI only)
                 |
   +-------------+------------------------------------------------------------+
   | PCIe endpoint                                                            |
   |   BAR0 (AIC100) 4 KiB: MHI registers, BHI/BHIe, doorbells, QTimer        |
   |   BAR2 2 MiB: DMA Bridge; DBC i registers at 128 KiB + i*4 KiB           |
   |   BAR4 ~64 KiB: present, not used by the host driver                     |
   +------+-------------------------------+-----------------------------------+
          | MHI rings (in host memory)    | DBC request/response queues (in host memory)
          v                               v
   +-------------+   +---------------------------------+   +----------------------+
   | A53 complex |   | DMA Bridge: 16 channels, each    |   | NSP 0..15 (Hexagon)  |
   | PBL/SBL/QSM |   | runs presync -> DMA -> postsync  |-->| scalar, HVX, HMX,    |
   | (firmware)  |   | -> doorbell per request; 32      |   | local L2 and VTCM    |
   +-------------+   | semaphores per channel           |   +----------------------+
          |          +---------------------------------+             |
          +-------------------------- card DDR (up to 32 GB) ---------+
```

- **A53 / QSM.** The application processor runs three boot stages, PBL (ROM), SBL and then the QSM (QAIC Service Manager, the
  "mission mode" firmware, MHI execution environment AMSS). The QSM owns the card's resources: NSPs, DDR, DBCs, semaphores, MCIDs.
  It answers NNC messages.
- **NSPs.** Up to 16 Neural Signal Processors, Hexagon (Q6) cores with HVX and HMX (fewer on AIC080), execute compiled network ELFs.
  An NSP runs one workload at a time, a workload may use several NSPs, and the card does not time-slice, so at most 16 workloads run
  at once; scheduling is the host's job. The host never addresses NSPs directly; it loads images through NNC messages and starts
  work by writing doorbells and semaphores through DBC requests.
- **DMA Bridge.** 16 channels. A channel is assigned to one workload (one activation, owned by one host process) by an NNC
  activate and is not shared. Requests name semaphores by a 5-bit index (0 to 31) with 12-bit values, which they can
  initialise, change and wait on, before ("presync") or after ("postsync") the DMA. The index is a *virtual* semaphore number of
  the activation: the card's global semaphore module (GSM) translates virtual numbers to physical semaphores, and the QSM assigns
  physical semaphores to the activation (or to a virtual-channel reservation) out of a device-wide pool whose size it reports as
  `semTotal` (QAic runtime: `AICMetadata.h` comment on `numSemaphores`; Mesa/runtime `hostNncResourceReservationMessages.h`:
  a resource reservation's semaphores are handed out when its virtual channel is programmed; `HostApiInfo.h` `semTotal`/`semFree`). Two activations that both use virtual
  semaphore 0 therefore do not collide. Each request is processed as: fences, presync semaphore condition, DMA, postsync semaphore
  operations, doorbell write, completion response (10.4). This lets the host queue many inputs while the bridge copies each one only
  when the workload signals it is ready.
- **Virtual and physical channels.** The 16 DBCs the host sees are virtual channels (VCs). The QSM maps them onto the bridge's
  physical DMA channels as requested in `dma_type`: 0 shared (the default, used by Mesa and by the QAic runtime), 1 dedicated if
  possible, 2 dedicated (values from Mesa `control.rs`). The response's `dma_type` says what the QSM actually did, which may differ
  from the request; when it is dedicated, `pc_mask` is the mask of the physical channels reserved for that VC. The counts are reported as `vcTotal`/`vcFree` and `pcTotal`/`pcReserved`
  (`HostApiInfo.h`, `nnc_cmd_activate_response_t`). The host programs only the virtual channel's queue registers (5.5) in both cases.
- **MHI.** A generic Qualcomm PCIe transport: an MMIO register block, a set of channel, event and command rings in host memory, and
  doorbell registers. On top of it run several independent protocols, one per pair of channels (section 8.1).
- **Card DDR.** Not visible to the host. Device addresses that appear in DBC requests (`dev_addr`, doorbell addresses) are card
  addresses, normally inside regions that an activate response reports (static DDR base, dynamic DDR base, MCID base); 9.5 gives
  how they are composed.
- **Multicast IDs (MCIDs).** A host-side write into the MCID window reaches the L2TCM or VTCM of every NSP in a mask: each MCID
  names a set of receiving NSPs (by virtual NSP number) and a region size, and each receiving NSP maps it at an offset of its own
  L2TCM or VTCM (QAic runtime `AICMetadata.h`, host and NSP multicast tables; [CloudAi100.Metadata.md](CloudAi100.Metadata.md)).
  This is how input DMAs and doorbells reach the tightly coupled memories of several NSPs at once.

## 4. Bus resources

### 4.1 PCI configuration

- PCIe Gen4, x8. The function does not support Function Level Reset.
- 3 memory BARs on AIC100/AIC080, all 64-bit: BAR0 4 KiB (MHI), BAR2 2 MiB (DMA Bridge), BAR4 about 64 KiB (not used). A driver must
  check that the memory-BAR mask over BARs 0 to 5 equals the family's mask (1.2) and refuse the device otherwise.
- The device can DMA to any 64-bit address. Set a 64-bit DMA mask and no segment size limit (the kernel uses UINT_MAX as the
  maximum DMA segment length, which keeps every segment length inside the 32-bit `len` field of a DBC request).
- Enable memory decoding and bus mastering before touching any register.

### 4.2 Interrupts

- MSI only; the device has no MSI-X capability.
- Preferred configuration: 17 vectors. Vector 0 is MHI (state changes, BHI, the event ring). Vector 1 + i is DBC i.
- Fallback: a single vector. The device notices that only one vector is enabled and sends every DBC interrupt on vector 0, shared with
  MHI. The host must then demultiplex by checking each DBC's response queue (section 14.3).
- The kernel asks for exactly 17 vectors; if the platform returns "no space" it retries with 1. Any other failure fails the probe.
  Multiple-message MSI allocates a power of two, so 17 vectors really reserve 32; the single-vector fallback exists for platforms
  (notably virtual machines) that cannot provide that.

### 4.3 Host memory the device reads and writes

| Buffer | Owner | Alignment / size |
|---|---|---|
| MHI channel context array (128 entries), event context array, command context | host driver | coherent DMA memory |
| MHI transfer rings, event ring, command ring | host driver | each ring aligned to its own length (8.2) |
| BHI image buffer (SBL) | host driver | one coherent buffer holding the whole image |
| BHIe vector table and segments (AIC200) | host driver | segment size 512 KiB |
| DBC request + response queue per active DBC | host driver, allocated at activate | 4 KiB aligned, see 9.3 |
| User buffer objects (BOs) | per process | page granular, scatter-gathered |
| Pages of user memory named in NNC DMA transfers | pinned for the duration of one message | any |

The MHI address window programmed into the device (section 7.5) starts at 0 and ends at the largest value of the host's physical-address
type minus one (0xffff_ffff_ffff_fffe with 64-bit physical addresses; the device computes the window size from the two registers, so
the all-ones value would wrap). Any host DMA address is therefore acceptable.

### 4.4 Clocks, regulators, resets

The host controls none of the card's clocks or rails. The only host-side resets are the MHI soft reset (MHICTRL.RESET), the SoC reset
request register (5.1), and PCI-level resets through the platform (AER, secondary bus reset). See section 15.

## 5. Register reference

All registers are 32 bits wide and are accessed with 32-bit reads and writes. A read that returns 0xffffffff means the PCIe link is
down or the device has reset; treat it as an I/O error (section 6.1), with one exception (SOC_HW_VERSION, 16.1).

### 5.1 MHI register block (MHI BAR, offset 0)

The block is 4 KiB long on these parts. Fields not listed are reserved.

| Offset | Name | Access | Fields and meaning |
|---|---|---|---|
| 0x000 | MHIREGLEN | R | Length of the MHI register space |
| 0x008 | MHIVER | R | MHI specification version the device implements. The only encoded value in any source is 0x01000000 for version 1.0 (the Linux MHI endpoint stack, `drivers/pci/endpoint/functions/pci-epf-mhi.c`, `drivers/bus/mhi/ep/main.c`), which suggests the major version in the top byte; no source defines the field split. The AIC100 value is not given by any source; the host does not need it |
| 0x010 | MHICFG | RW | 31:24 NHWER (number of hardware event rings), 23:16 NER (number of event rings), 15:8 NHWCH (hardware channels), 7:0 NCH (channels). The host writes NER and NHWER during bring-up |
| 0x018 | CHDBOFF | R | Offset of the channel doorbell array from the start of the BAR |
| 0x020 | ERDBOFF | R | Offset of the event-ring doorbell array |
| 0x028 | BHIOFF | R | Offset of the BHI register block (5.2) |
| 0x02c | BHIEOFF | R | Offset of the BHIe register block (5.3) |
| 0x030 | DEBUGOFF | R | Offset of the debug block (not used) |
| 0x038 | MHICTRL | RW | 15:8 MHISTATE requested by the host (values in 5.4); bit 1 RESET (write 1 to reset the MHI state machine; the device clears it when done) |
| 0x048 | MHISTATUS | R | 15:8 MHISTATE current state; bit 2 SYSERR (device in system error); bit 0 READY |
| 0x058 / 0x05c | CCABAP_LOWER / HIGHER | RW | Bus address of the channel context array |
| 0x060 / 0x064 | ECABAP_LOWER / HIGHER | RW | Bus address of the event context array |
| 0x068 / 0x06c | CRCBAP_LOWER / HIGHER | RW | Bus address of the command ring context |
| 0x070 / 0x074 | CRDB_LOWER / HIGHER | W | Command ring doorbell (64-bit, 6.2) |
| 0x080 / 0x084 | MHICTRLBASE_LOWER / HIGHER | RW | Start of the host address window for context structures |
| 0x088 / 0x08c | MHICTRLLIMIT_LOWER / HIGHER | RW | End of that window |
| 0x098 / 0x09c | MHIDATABASE_LOWER / HIGHER | RW | Start of the host address window for data buffers |
| 0x0a0 / 0x0a4 | MHIDATALIMIT_LOWER / HIGHER | RW | End of that window |
| 0x0b0 | SOC_RESET_REQ | W | Write 1 to bit 0 to reset the whole card SoC (6.3) |
| 0x224 | SOC_HW_VERSION | R | SoC hardware version: 31:28 family number, 27:16 device number, 15:8 major version, 7:0 minor version (field layout from Linux 6.1 `drivers/bus/mhi/host/internal.h`). Unreliable on AIC100 (16.1); the value to use is 0x60110200, which decodes as family 6, device 0x011, major 2, minor 0 |
| 0xa28 | QTIMER_LOW | R | Low 32 bits of the card's 64-bit QTimer |
| 0xa2c | QTIMER_HIGH | R | High 32 bits of the QTimer |
| CHDBOFF + 8*n | CHDB(n) | W | 64-bit doorbell of channel n, n = 0..127 (6.2) |
| CHDBOFF + 8*127 | WAKE_DB | W | Device-wake doorbell (channel 127's slot); write 1 to assert, 0 to release |
| ERDBOFF + 8*n | ERDB(n) | W | 64-bit doorbell of event ring n |

The QTimer runs at 19.2 MHz. Microseconds = ticks * 10 / 192. The kernel reads it with one 64-bit read where the platform has one,
otherwise low word then high word without a rollover check; a careful driver reads high, low, high and retries if the high word
changed. The QTimer registers are part of the MHI BAR in these parts; their position is fixed by the qaic driver, not discovered
through an offset register.

A driver must validate the discovered offsets before using them. The Linux MHI stack checks them against the size of the register
space it mapped (4096 bytes on these parts, a constant of the controller driver, not the MHIREGLEN register): CHDBOFF must be below
4096 - 8 * 127 (so that the wake doorbell in channel 127's slot fits), and ERDBOFF must be below 4096 - 8 * (number of event rings, 1).
A failed check aborts bring-up with a range error.

### 5.2 BHI registers (at MHI BAR + BHIOFF)

BHI (Boot Host Interface) loads one image into the device while it runs its primary boot loader.

| Offset | Name | Access | Fields and meaning |
|---|---|---|---|
| 0x00 | BHI_BHIVERSION_MINOR | R | |
| 0x04 | BHI_BHIVERSION_MAJOR | R | |
| 0x08 | BHI_IMGADDR_LOW | RW | Low 32 bits of the image's bus address |
| 0x0c | BHI_IMGADDR_HIGH | RW | High 32 bits |
| 0x10 | BHI_IMGSIZE | RW | Image size in bytes |
| 0x18 | BHI_IMGTXDB | W | Transfer doorbell: write a session ID (bits 29:0, nonzero) to start the load |
| 0x20 | BHI_INTVEC | RW | MSI vector the device uses for MHI state-change and BHI interrupts. The host writes 0 |
| 0x28 | BHI_EXECENV | R | Current execution environment (values in 5.4) |
| 0x2c | BHI_STATUS | RW | 31:30 load status: 0 reset / in progress, 2 success, 3 error. The host writes 0 before a load |
| 0x30 | BHI_ERRCODE | R | Error code after a failed load |
| 0x34 | BHI_ERRDBG1 | R | Debug value 1 |
| 0x38 | BHI_ERRDBG2 | R | Debug value 2 |
| 0x3c | BHI_ERRDBG3 | R | Debug value 3 |
| 0x40 | BHI_SERIALNU | R | Device serial number |
| 0x44 | BHI_SBLANTIROLLVER | R | SBL anti-rollback version |
| 0x48 | BHI_NUMSEG | R | Number of segments |
| 0x4c + 4*n | BHI_MSMHWID(n) | R | Hardware ID words, n = 0..5 (the space up to 0x64). No source reads them or states how many are valid (19) |
| 0x64 + 4*n | BHI_OEMPKHASH(n) | R | OEM public-key hash words. The Linux MHI stack reads n = 0..15 (64 bytes, `MHI_MAX_OEM_PK_HASH_SEGMENTS`) and exposes them as the `oem_pk_hash` sysfs file; the space up to 0xc4 would hold 24 |
| 0xc4 | BHI_RSVD5 | R | Reserved |

Offsets 0x14, 0x1c and 0x24 are reserved (BHI_RSVD1 to 3). BHI_SERIALNU and the OEM key hash are valid only after the device has
been powered up at least once (Linux `Documentation/ABI/stable/sysfs-bus-mhi`: before that the files read as zeros).

### 5.3 BHIe registers (at MHI BAR + BHIEOFF)

BHIe loads a vector of segments. The qaic driver uses it only for the AIC200 SBL (and the MHI stack uses the RX half for RAM dumps,
which qaic does not enable).

| Offset | Name | Access | Fields and meaning |
|---|---|---|---|
| 0x00 | BHIE_MSMSOCID | R | SoC ID |
| 0x2c | BHIE_TXVECADDR_LOW | RW | Low 32 bits of the vector table's bus address |
| 0x30 | BHIE_TXVECADDR_HIGH | RW | High 32 bits |
| 0x34 | BHIE_TXVECSIZE | RW | Size of the vector table in bytes |
| 0x3c | BHIE_TXVECDB | W | 29:0 sequence number; writing starts the transfer |
| 0x44 | BHIE_TXVECSTATUS | R | 29:0 sequence number of the completed transfer; 31:30 status: 2 transfer complete, 3 error |
| 0x60 | BHIE_RXVECADDR_LOW | RW | Receive vector table (RAM dump), low |
| 0x64 | BHIE_RXVECADDR_HIGH | RW | High |
| 0x68 | BHIE_RXVECSIZE | RW | Size |
| 0x70 | BHIE_RXVECDB | W | Sequence number |
| 0x78 | BHIE_RXVECSTATUS | R | Sequence number and status, as TXVECSTATUS |

A BHIe vector table is an array of 16-byte entries `{u64 bus_address, u64 size}`, one per segment. The table itself occupies the last
segment buffer.

### 5.4 MHI enumerations

Execution environments (BHI_EXECENV, EE events):

| Value | Name | Meaning |
|---|---|---|
| 0 | PBL | Primary (ROM) boot loader; waits for an image over BHI |
| 1 | SBL | Secondary boot loader running; Sahara, boot log and boot timesync channels are live |
| 2 | AMSS | Mission mode (the QSM); all other channels are live |
| 3 | RDDM | RAM dump mode |
| 4 | WFW | WLAN firmware (not used by these parts) |
| 5 | PTHRU | Pass-through |
| 6 | EDL | Emergency download |
| 7 | FP | Flash programmer |

MHI states (MHICTRL.MHISTATE, MHISTATUS.MHISTATE, state-change events):

| Value | State |
|---|---|
| 0x0 | RESET |
| 0x1 | READY |
| 0x2 | M0 (active) |
| 0x3 | M1 |
| 0x4 | M2 |
| 0x5 | M3 (suspended) |
| 0x6 | M3_FAST |
| 0x7 | BHI |
| 0xff | SYS_ERR |

### 5.5 DBC registers (DBC BAR)

DBC i (i = 0..15) has a 4 KiB window at DBC BAR + 0x20000 + i * 0x1000. Only the first four registers are used:

| Offset | Name | Host access | Meaning |
|---|---|---|---|
| 0x0 | REQHP | read | Request queue head: index of the next request the device will consume. The device advances it |
| 0x4 | REQTP | write | Request queue tail: index one past the last request the host has written. The host advances it |
| 0x8 | RSPHP | write (and read) | Response queue head: index of the next response the host will consume. The host advances it |
| 0xc | RSPTP | read | Response queue tail: index one past the last response the device has written. The device advances it |

All four hold element indices (0 to queue size - 1), not byte offsets. A read of 0xffffffff means the link is down. The kernel also
reads RSPHP back when it starts draining responses.

## 6. Access patterns

### 6.1 Link errors

Every MMIO read on these parts may return 0xffffffff if the PCIe link is down or the card is resetting. A driver must check every
read of an MHI or DBC register against 0xffffffff and fail the operation with an I/O error, except the SOC_HW_VERSION read, which it
must not issue at all (16.1).

### 6.2 Doorbells

MHI doorbells (channel, event ring, command ring) are 64-bit values, the bus address of the new write pointer, written as two 32-bit
writes: first the high half at offset + 4, then the low half at offset + 0 (the order the Linux MHI stack uses for every doorbell).

The qaic channel and event-ring configuration disables MHI "burst" doorbell mode (8.1), so the host rings the channel doorbell every
time it adds an element.

DBC registers are written with a single 32-bit write. There is no separate doorbell; writing REQTP is the doorbell.

### 6.3 SoC reset

Write 1 to SOC_RESET_REQ bit 0, then read any register (the kernel reads SOC_RESET_REQ back) to push the write out. The card reboots
into PBL; all MHI and DBC state is lost.

### 6.4 Ordering and locking

- One DBC's REQHP/REQTP pair and its request queue are protected by one lock on the host; the read of REQHP, the copy of requests into
  the queue and the write of REQTP are done under it. Use a write barrier (an ordered MMIO write such as `writel`) so the queue
  contents reach memory before the device sees the new tail.
- RSPHP is written only by the response consumer (the interrupt thread).
- MHI context writes (channel state, ring pointers) must be visible before the matching doorbell or command.
- Control messages: one message is in flight per send call, and the sender holds a mutex while it queues the receive buffer and
  the transmit buffers, so that the order of receive buffers and requests matches (10.2).

### 6.5 Timeouts used by the kernel

| What | Value | Tunable |
|---|---|---|
| MHI register polls, BHI load, command completion, state transitions | 2000 ms | `mhi_timeout_ms` |
| MHI reset / ready polls | 25 ms interval within the timeout above | |
| NNC response | 60 s | `control_resp_timeout_s` |
| Free transmit descriptors on the control channel | 20 retries, 100 ms apart | |
| WAIT_BO default when the caller passes 0 | 5000 ms | `wait_exec_default_timeout_ms` |
| Polling interval in polled data-path mode | 100 us | `datapath_poll_interval_us` |
| Periodic timesync | 1000 ms | `timesync_delay_ms` |
| Waiting for PBL after a SoC reset in SBL recovery | 1 s per try, up to 25 s | |

## 7. Initialization

The card boots in three stages. The host loads the first image itself (7.4); the card pulls the rest over the Sahara channel
(8.3) while the SBL runs; then the QSM comes up in mission mode and the control channel opens (7.8).

### 7.1 PCI probe

1. Match vendor 0x17cb and a device ID from 1.1; pick the family configuration (1.2).
2. Enable the device, check the memory-BAR mask (bits 0 to 5 of the set of memory BARs) equals the family mask, map the MHI BAR and the
   DBC BAR, set a 64-bit DMA mask, set the maximum DMA segment size to 0xffffffff, enable bus mastering.
3. Set up 16 DBC software structures. DBC i's registers are at DBC BAR + 0x20000 + i * 0x1000.
4. Allocate MSI vectors: try exactly 17; on "no space" allocate exactly 1 and enter single-MSI mode (4.2).
5. Install the DBC interrupt handlers (vector 1 + i, or vector 0 shared in single-MSI mode); in polled data-path mode keep the DBC
   vectors disabled (14.4).
6. Create the user-visible device node now, in a state where every data-path operation fails with "no device" until the control
   channel comes up.
7. Register the MHI controller (7.2) and start power-up (7.3).

### 7.2 MHI host-side structures

Prepare before power-up, all in coherent DMA memory:

1. A channel context array of 128 entries (`max_channels` = 128), 44 bytes each (8.2). For every channel in the family's table
   (8.1) set `chtype` (1 for host-to-device, 2 for device-to-host), `erindex` = 0, and the channel state DISABLED; leave the ring
   fields zero until the channel is started.
2. One event ring of 32 elements and its event context: `intmod` = 0 (no moderation), `ertype` = 1 (valid), `msivec` = 0, ring base,
   length in bytes, and read and write pointers both at the ring base.
3. The command ring (128 elements) and its context (base, length, read and write pointers at the base).
4. Rings are aligned to their own size: allocate twice the ring length minus one and round the address up to a multiple of the
   length.

### 7.3 MHI power-up

1. Write BHI_INTVEC = 0 (all MHI interrupts on vector 0).
2. Read BHI_EXECENV. Power-up is possible only in PBL, PTHRU, EDL or AMSS; any other environment is an error (for the special case of
   SBL see 7.9).
3. Read MHISTATUS. If MHISTATE is SYS_ERR: set MHICTRL.RESET, poll MHICTRL until RESET reads 0 (25 ms interval, MHI timeout), then
   write BHI_INTVEC = 0 again, because the device clears it during reset.
4. Enable the MHI interrupt (vector 0).
5. If the environment is PBL (or PTHRU or EDL), go to 7.4. Otherwise (AMSS, a warm restart) go straight to 7.5.

### 7.4 First-stage image load (PBL)

1. Read and keep BHI_SERIALNU.
2. If the environment is PBL load the SBL image (8.3); in PTHRU skip to 7.5. In EDL the MHI stack would load an EDL image, but qaic
   configures none, so a card found in EDL fails to boot (the error path marks a firmware-download error).
3. AIC100/AIC080 use BHI:
   1. Copy the whole image into one coherent buffer.
   2. Write BHI_STATUS = 0, BHI_IMGADDR_HIGH, BHI_IMGADDR_LOW, BHI_IMGSIZE (image size), then BHI_IMGTXDB = a random nonzero
      30-bit session ID.
   3. On each MHI interrupt, and until the MHI timeout, read BHI_STATUS bits 31:30; stop when nonzero. 2 is success. 3 is failure: read
      BHI_ERRCODE and BHI_ERRDBG1 to 3 for the log and fail the boot.
4. AIC200 uses BHIe with 512 KiB segments:
   1. Split the image into 512 KiB coherent segments plus one more buffer for the vector table; fill one `{address, size}` entry per
      data segment.
   2. Write BHIE_TXVECADDR_HIGH, BHIE_TXVECADDR_LOW (the table's address), BHIE_TXVECSIZE (table length in bytes), then
      BHIE_TXVECDB bits 29:0 = a random nonzero sequence number.
   3. Wait until BHIE_TXVECSTATUS bits 31:30 are nonzero; success only if the status is 2.
5. Continue with 7.5.

### 7.5 READY and M0

1. Poll MHICTRL until RESET = 0 (25 ms interval, MHI timeout).
2. Poll MHISTATUS until READY = 1.
3. Program the MMIO:
   1. Read CHDBOFF and range-check it (5.1). Channel n's doorbell is at CHDBOFF + 8n, the wake doorbell at CHDBOFF + 0x3f8.
   2. Read ERDBOFF and range-check it. Event ring n's doorbell is at ERDBOFF + 8n.
   3. Write CCABAP, ECABAP and CRCBAP (high word, then low word) with the addresses of the three context structures.
   4. Write MHICTRLBASE and MHIDATABASE = 0 and MHICTRLLIMIT and MHIDATALIMIT = 0xffff_ffff_ffff_fffe (all ones of the
      physical-address type minus one; 4.3), each as high word then low word, in the order CTRLBASE, DATABASE, CTRLLIMIT,
      DATALIMIT.
   5. Write MHICFG.NER = number of event rings (1) and MHICFG.NHWER = number of hardware event rings (0), each as a
      read-modify-write of MHICFG that leaves the other fields unchanged.
4. For each event ring, hand all elements to the device: set the host write pointer to the last element (base + length - 16), store
   it in the event context's `wp`, and ring the event-ring doorbell with that address.
5. Write MHICTRL.MHISTATE = M0 (2).
6. The device reports the state change with a STATE_CHANGE event (state M0). On it: assert device wake (write 1 to the wake
   doorbell), and if the environment is mission mode ring every event-ring doorbell and, if the command ring is not empty, the
   command-ring doorbell; then ring the doorbell of every enabled channel whose ring is not empty; then release the wake vote.

### 7.6 Execution-environment events and channels

The device reports every change of execution environment with an EE event on the event ring (8.2):

- **SBL**: start the channels whose environment mask includes SBL (Sahara 2/3, boot log 12/13, boot timesync 20/21 on AIC100).
- **AMSS**: mission mode. Read BHI_EXECENV again to confirm, then start the AMSS channels (control, SSR, RAS, periodic timesync,
  telemetry, IPCR and the rest of 8.1).

To start a channel pair, for the host-to-device channel first and then the device-to-host one:

1. Allocate its transfer ring (the element count from 8.1, 16 bytes per element) and fill the channel context: CHSTATE = ENABLED (1),
   BRSTMODE = disabled (2), POLLCFG = 0, ring base, length, and read and write pointers at the base.
2. Queue a START command (type 18) for the channel on the command ring and ring the command doorbell.
3. Wait for a CMD_COMPLETION event whose pointer is that command element; its code must be SUCCESS (1). Time out after the MHI
   timeout.
4. For device-to-host channels the protocol driver then posts receive buffers (one transfer element each, IEOT set).

A protocol on a channel is usable once both of its channels are started. The qaic driver attaches each protocol by channel name
(Sahara, control, SSR, RAS, boot log, timesync); the Linux QRTR transport attaches to IPCR.

### 7.7 SBL stage

While the device is in SBL, three protocols run at the same time:

1. Sahara on channels 2/3 (8.3): the device asks for the runtime images one by one and the host sends them from its firmware
   directory.
2. Boot log on 12/13 (13.4): the host keeps 16 receive buffers of 512 bytes posted and stores each message.
3. Boot timesync on 20/21 (AIC100 family only, 13.3): the device asks for the host time once.

When the SBL has all the images it starts the QSM, which raises an EE event with AMSS.

### 7.8 Mission mode and the control channel

1. When the QAIC_CONTROL channels (10/11) start, open the control protocol: CRC generation on, CRC checking off (10.2.3).
2. Mark the device "booting" and send a STATUS transaction with user handle 0 and partition -1 (10.2.6).
3. Accept only control protocol major version 5 with minor version 0 or lower. Configure CRC as the response's flags say.
4. Mark the device "online", send an ONLINE uevent and allow data-path operations.

The other AMSS protocols (SSR 6/7, RAS 14/15, periodic timesync 22/23) start independently when their channels come up.

### 7.9 Recovering a card left in SBL

If power-up fails with an I/O error and BHI_EXECENV reads SBL (for example after a host reboot that did not reset the card):

1. Request a SoC reset (6.3).
2. Every second, read BHI_EXECENV; stop when it reads PBL. Give up after 25 seconds.
3. Run power-up (7.3) again.

### 7.10 Device states

The host tracks three device states: OFFLINE (the device is gone or resetting), BOOT (MHI is up and the control channel is being
checked) and ONLINE. Every data-path and control ioctl fails with "no device" unless the state is ONLINE.

## 8. Firmware

### 8.1 MHI channel map

All channels use event ring 0, burst mode disabled, no polling, and no doorbell mode switch. Element counts are per ring.

| Channels (H2D/D2H) | Name | Elements | Environment | AIC100/080 | AIC200 | AIC200 VF | Bound by |
|---|---|---|---|---|---|---|---|
| 0 / 1 | QAIC_LOOPBACK | 32 | AMSS | yes | yes | yes | none |
| 2 / 3 | QAIC_SAHARA | 32 | SBL | yes | yes | no | Sahara (8.3) |
| 4 / 5 | QAIC_DIAG | 32 | AMSS | yes | no | no | none |
| 6 / 7 | QAIC_SSR | 32 | AMSS | yes | yes | yes | SSR (15.4) |
| 8 / 9 | QAIC_QDSS | 32 | AMSS | yes | no | no | none |
| 10 / 11 | QAIC_CONTROL | 128 | AMSS | yes | yes | yes | NNC control (10.2) |
| 12 / 13 | QAIC_LOGGING | 32 | SBL | yes | yes | no | Boot log (13.4) |
| 14 / 15 | QAIC_STATUS | 32 | AMSS | yes | yes | no | RAS (13.2) |
| 16 / 17 | QAIC_TELEMETRY | 32 | AMSS | yes | yes | yes | none |
| 18 / 19 | QAIC_DEBUG | 32 | AMSS | yes | no | no | none |
| 20 / 21 | QAIC_TIMESYNC | 32 | SBL | yes | no | no | Boot timesync (13.3) |
| 22 / 23 | QAIC_TIMESYNC_PERIODIC | 32 | AMSS | yes | yes | no | Periodic timesync (13.3) |
| 24 / 25 | IPCR | 32 | AMSS | yes | yes | yes | QRTR (Linux networking) |

The single event ring: 32 elements, interrupt moderation 0, MSI vector 0, control type, priority 1, burst disabled, software
(not hardware) ring.

### 8.2 MHI host-memory formats

Context structures (packed, 4-byte aligned, 44 bytes each):

| Offset | Channel context | Event context | Command context |
|---|---|---|---|
| 0 | `chcfg`: 7:0 CHSTATE, 9:8 BRSTMODE, 15:10 POLLCFG | `intmod`: 15:8 INTMODC, 31:16 INTMODT (ms) | reserved |
| 4 | `chtype`: 1 outbound (H2D), 2 inbound (D2H) | `ertype`: 1 valid | reserved |
| 8 | `erindex`: event ring index | `msivec`: MSI vector | reserved |
| 12 | `rbase` u64: ring bus address | `rbase` u64 | `rbase` u64 |
| 20 | `rlen` u64: ring length in bytes | `rlen` u64 | `rlen` u64 |
| 28 | `rp` u64: read pointer (device updates) | `rp` u64 (device updates) | `rp` u64 (device updates) |
| 36 | `wp` u64: write pointer (host updates) | `wp` u64 (host updates) | `wp` u64 (host updates) |

Channel states (CHSTATE): 0 DISABLED, 1 ENABLED, 2 RUNNING, 3 SUSPENDED, 4 STOP, 5 ERROR. BRSTMODE: 2 disabled, 3 enabled.

Ring element, 16 bytes: `ptr` u64 at 0, `dword0` u32 at 8, `dword1` u32 at 12.

| Element | ptr | dword0 | dword1 |
|---|---|---|---|
| Transfer (TRE), host to device ring | buffer bus address | 15:0 length in bytes | 23:16 type = 2; bit 10 BEI (block event interrupt); bit 9 IEOT (event at end of transfer); bit 8 IEOB (event at end of block); bit 0 CHAIN (next element continues this transfer) |
| Command: NOP | 0 | 0 | 23:16 type 1 |
| Command: RESET channel | 0 | 0 | 31:24 channel, 23:16 type 16 |
| Command: STOP channel | 0 | 0 | 31:24 channel, 23:16 type 17 |
| Command: START channel | 0 | 0 | 31:24 channel, 23:16 type 18 |
| Event | depends on type | 31:24 completion code (or state / EE), 15:0 length | 31:24 channel, 23:16 type |

Event types: 0x02 TRANSFER, 0x08 COALESCING, 0x20 STATE_CHANGE (dword0 31:24 = new MHI state), 0x21 CMD_COMPLETION (`ptr` = bus
address of the command element), 0x22 TX_EVENT (`ptr` = bus address of the completed transfer element, length = bytes moved), 0x28
RSC_TX, 0x40 EE_EVENT (dword0 31:24 = new execution environment), 0x48 TSYNC, 0x50 BW_REQ.

Completion codes: 0x1 SUCCESS, 0x2 EOT, 0x3 OVERFLOW, 0x4 EOB, 0x5 OOB, 0x6 DB_MODE, 0x10 UNDEFINED, 0x11 BAD_TRE.

Ring rules:

- A ring is full when advancing the write pointer by one element would make it equal to the read pointer.
- A pointer reported by the device is valid only if it lies inside the ring and is 16-byte aligned; anything else is a device error.
- The doorbell value is the bus address of the new write pointer.
- Receive buffers are posted with IEOT set and BEI clear (interrupt moderation is 0). A multi-buffer transmit sets CHAIN on every
  element except the last, which has IEOT instead.

Event processing (one pass, on vector 0):

1. Read the event context's `rp` (written by the device). Process elements from the host's local read pointer up to it.
2. Handle each element by type: STATE_CHANGE (7.5 step 6, 15.2), CMD_COMPLETION (wake the command waiter with the code), EE_EVENT
   (7.6), TX_EVENT (complete the transfer elements of the channel up to `ptr`; for device-to-host channels the length field is the
   number of bytes received; on DB_MODE or OOB re-ring the channel doorbell if elements are pending).
3. Give each processed element back to the device: advance the host write pointer by one element (wrapping) and store it in the
   context's `wp`.
4. Ring the event-ring doorbell with the new write pointer.

### 8.3 Image files

| File | Loaded by | When |
|---|---|---|
| `qcom/aic100/sbl.bin` | Host, BHI | AIC100 and AIC080 in PBL |
| `qcom/aic100/fw1.bin`, `fw2.bin`, `fw4.bin`, `fw5.bin`, `fw6.bin`, `fw8.bin`, `fw9.bin`, `fw10.bin` | Device pulls over Sahara, image ID = the number in the name | SBL |
| `qcom/aic200/sbl.bin` | Host, BHIe | AIC200 in PBL |
| AIC200 Sahara images in `qcom/aic200/`, by image ID: 5 `uefi.elf`, 12 `aic200-nsp.bin`, 23 `aop.mbn`, 32 `tz.mbn`, 33 `hypvm.mbn`, 38 `xbl_config.elf`, 39 `aic200_abl.elf`, 40 `apdp.mbn`, 41 `devcfg.mbn`, 42 `sec.elf`, 43 `aic200-hlos.elf`, 49 `shrm.elf`, 50 `cpucp.elf`, 51 `aop_devcfg.mbn`, 54 `qupv3fw.elf`, 57 `cpucp_dtbs.elf`, 62 `uefi_dtbs.elf`, 63 `xbl_ac_config.mbn`, 64 `tz_ac_config.mbn`, 65 `hyp_ac_config.mbn`, 66 `pdp.elf`, 67 `pdp_cdb.elf`, 68 `sdi.mbn`, 69 `dcd.mbn`, 73 `gearvm.mbn`, 74 `sti.bin`, 76 `tz_qti_config.mbn`, 78 `pvs.bin` | Device pulls over Sahara | SBL |

The host does not parse or validate any of these images; the device authenticates them. An image may be optional: if a requested
file does not exist the host answers with a Sahara RESET and the device decides whether it can continue. Do not report a missing
image as an error by itself.

#### 8.3.1 What linux-firmware ships, and the image container

linux-firmware publishes only part of the AIC100 table: `sbl.bin` (version string `SBL.AIC.1.20.2.1` in `WHENCE`) and `fw1.bin`,
`fw2.bin`, `fw5.bin`, `fw9.bin`, `fw10.bin` (`WHENCE` gives a version, `NSP.AIC.1.20.2.0`, only for the two NSP images `fw2.bin` and
`fw9.bin`; the others carry none). `fw4.bin`, `fw6.bin` and `fw8.bin` are in the kernel's table but
not published, so with the public files the SBL's requests for images 4, 6 and 8 (if it makes them) are answered with RESET (8.4).
Whether a card reaches mission mode with only the public set is not stated anywhere (19, hardware test list). No AIC200 images are
published.

Every image is a Qualcomm signed ELF ("MBN"), inspected here only by its headers:

| File | Size (bytes) | ELF class / machine | `e_flags` | Program headers | Entry | Notes |
|---|---|---|---|---|---|---|
| `sbl.bin` | 1048576 | 64-bit, AArch64 (183) | 0 | 14 | 0x18e68000 | Loaded by the host over BHI as one blob; load segments from 0x18e4_0000 to 0x18f7_71e7, hash segment at 0x18f7_8000 |
| `fw1.bin` | 2180920 | 64-bit, AArch64 | 0 | 14 | 0x18e12940 | Largest A53 image; segments at 0x18e1_xxxx and, by physical address, 0x8_0000_0000 upward |
| `fw2.bin` | 812184 | 32-bit, Hexagon (164) | 0x68 | 12 | 0x18f78000 | NSP image, Hexagon V68 |
| `fw5.bin` | 24576 | 64-bit, AArch64 | 0 | 3 | 0x18e50000 | One 12 KiB read/write data segment |
| `fw9.bin` | 787280 | 32-bit, Hexagon | 0x68 | 10 | 0x18f78000 | NSP image, Hexagon V68, same entry and same segment base addresses as `fw2.bin` (smaller segments, one fewer) |
| `fw10.bin` | 249439 | 64-bit, AArch64 | 0 | 3 | 0x800000000 | One read/write data segment at card address 0x8_0000_0000 |

`e_flags` 0x68 is the Hexagon processor-version flag for V68 (LLVM `BinaryFormat/ELF.h` `EF_HEXAGON_ISA_V68`; the Hexagon ABI numbers
the flags 0x60 for V60 and so on), matching the V68 note in the runtime's metadata header. Machine numbers are `EM_AARCH64` and
`EM_HEXAGON` (Linux `include/uapi/linux/elf-em.h`).

Container rules (Linux `include/linux/soc/qcom/mdt_loader.h` defines the field the host-side Qualcomm loaders use):

- Bits 26:24 of a program header's `p_flags` give its Qualcomm segment type. Type 7 (`p_flags` 0x07000000) is the first,
  zero-address `PT_NULL` header that covers the ELF and program headers. Type 2 (`QCOM_MDT_TYPE_HASH`, here `p_flags` 0x02200000) is
  the hash segment holding per-segment hashes, signature and certificate chain. Bit 27 marks a relocatable image (not set in these
  files). Other values seen: 0x01000007 and 0x05000005 on some `sbl.bin`/`fw1.bin` load segments; no source names those types.
- The hash segment begins with a header of 32-bit words. In all six files word 1 is 6 (the header version), word 4 is the size of
  the hash table plus signature and certificate data, and word 5 is the size of the hash table, which equals 48 bytes (one SHA-384
  digest) per program header; word 7 is 0x68 and word 9 is 0x1800, and word 4 equals word 5 + word 7 + word 9 in every file, so
words 7 and 9 are most likely the sizes of the signature and of the certificate chain (an inference from the arithmetic); words 6
and 8 are 0xffffffff, word 11 is 0x78 in every file, and word 19 is 2 in `sbl.bin` and 0x102 in the others. Word 20 holds 0x6011,
  the upper half of the SOC_HW_VERSION value 0x60110200 (5.1), and word 14 differs per image (0 `sbl.bin`, 0xe `fw1.bin`, 2 `fw2.bin`
  and `fw9.bin`, 0xf `fw5.bin`, 0x31 `fw10.bin`), consistent with a software image ID. The names of these words are not given by any
  source in reach; the host never needs them, since the card's boot ROM and SBL verify the images.

Neither the host driver nor the card protocol needs any of this: the host sends bytes at the offsets the device asks for. It is
recorded so that a driver can sanity-check a file (ELF magic, class and machine) before offering it, and to identify images.

### 8.4 Sahara protocol (channels 2/3)

Sahara is a request/response protocol driven by the device. Every packet starts with `cmd` (u32) and `length` (u32, the whole packet
including this header). The host keeps one receive buffer of 0xffff bytes posted on channel 3, reposting it after each packet.

| cmd | Name | Direction | Length | Body after the header |
|---|---|---|---|---|
| 0x01 | HELLO | D2H | 0x30 | `version` u32, `version_compatible` u32, `max_length` u32, `mode` u32, reserved to 0x30 |
| 0x02 | HELLO_RESP | H2D | 0x30 | `version` u32 = 2, `version_compatible` u32 = 2, `status` u32 = 0, `mode` u32 (echo of the HELLO mode), rest reserved to 0x30 |
| 0x03 | READ_DATA | D2H | 0x14 | `image` u32, `offset` u32, `length` u32 |
| 0x04 | END_OF_IMAGE | D2H | 0x10 | `image` u32, `status` u32 (0 = success) |
| 0x05 | DONE | H2D | 0x08 | none |
| 0x06 | DONE_RESP | D2H | | ignored by the host |
| 0x07 | RESET | H2D | 0x08 | none |
| 0x08 | RESET_RESP | D2H | | ignored by the host |
| 0x09 | MEM_DEBUG | D2H | | not handled (32-bit form) |
| 0x0a | MEM_READ | H2D | | not used |
| 0x0b | CMD_READY | | | not used |
| 0x0c | SWITCH_MODE | | | not used |
| 0x0d | EXECUTE | | | not used |
| 0x0e | EXECUTE_RESP | | | not used |
| 0x0f | EXECUTE_DATA | | | not used |
| 0x10 | MEM_DEBUG64 | D2H | 0x18 | `table_address` u64, `table_length` u64 |
| 0x11 | MEM_READ64 | H2D | 0x18 | `memory_address` u64, `memory_length` u64 |
| 0x12 | READ_DATA64 | | | not handled |
| 0x13 | RESET_STATE | | | not handled |
| 0x14 | WRITE_DATA | | | not handled |

Modes in HELLO: 0 IMAGE_TX_PENDING, 1 IMAGE_TX_COMPLETE, 2 MEMORY_DEBUG, 3 COMMAND (not supported).

Host algorithm:

1. **HELLO.** Check the length is 0x30, `version` is 2 and `mode` is 0, 1 or 2; otherwise ignore the packet. Reply HELLO_RESP
   (one buffer, end of transfer).
2. **READ_DATA.** Check the length is 0x14. Find the image:
   - If an image is already open and `image` is the same one, reuse it. If a different image is open, answer RESET.
   - If `image` is outside the family's table or has no file, answer RESET.
   - Load the file; if it cannot be loaded, answer RESET.
   - Non-streaming parts (AIC100 family): if `length` > 0x80000, answer RESET.
   - If `offset` >= file size, or `offset` + `length` > file size (checked without overflow), answer RESET.
   Then send the bytes [offset, offset + length) of the file:
   - **AIC100 family (non-streaming, older SBL).** The device expects the whole reply as one MHI transfer. Split it into packets of at
     most 0xffff bytes (at most 9 packets for 0x80000 bytes), queue them back to back on channel 2 with CHAIN set on all but the
     last, which ends the transfer.
   - **AIC200 (streaming, newer XBL).** Send one packet of at most 0xffff bytes as a complete transfer; when its completion arrives
     send the next, until `length` bytes are sent.
   The image stays open across READ_DATA requests.
3. **END_OF_IMAGE.** Check the length is 0x10. If an image is open and `image` names a different one, ignore the packet. Otherwise
   close the image; if `status` is 0, send DONE (nothing is sent for a nonzero status). The device then either asks for the next
   image or leaves SBL.
4. **MEM_DEBUG64** (memory-dump mode, 8.5).
5. Any other command is logged and ignored.

RESET is also the host's way to say "I cannot serve this request"; the device may retry differently or give up on that image.

### 8.5 Sahara memory dump

After a crash the device can enter Sahara in MEMORY_DEBUG mode and offer a dump:

1. The device sends MEM_DEBUG64 (length 0x18) with the address and length of a table in its memory. If the table length is zero or
   not a multiple of 64, ignore the packet. If it is larger than 0xffff (one receive buffer), send RESET and discard the dump.
2. The host reads the table with MEM_READ64 (`memory_address` = table address, `memory_length` = table length). The device answers
   with raw data, not a Sahara packet. Every reply must be exactly the requested length; a 0x10-byte reply is the device's
   END_OF_IMAGE error packet (if it is not an END_OF_IMAGE it is malformed). Any other length, or an END_OF_IMAGE, abandons the dump:
   send RESET. The host tells table data from image data only by its own state (it has or has not read the table yet).
3. Table entries (64 bytes): `type` u64 at 0, `address` u64 at 8, `length` u64 at 16, `description` char[20] at 24, `filename`
   char[20] at 44. The strings need not be NUL-terminated; force a NUL into the last byte. Sum the lengths with overflow checks
   (overflow: RESET and discard).
4. For each entry read its memory in chunks of at most 0xfff0 bytes with MEM_READ64. Never request exactly 0x10 bytes: such a reply
   cannot be told apart from an END_OF_IMAGE error packet. When a remainder would be 0x10, request 8 bytes instead and read the rest
   in the next request.
5. When everything is read, send RESET to leave dump mode, and publish the result.

The Linux dump file layout (a host convention, not a device format): a header `magic` u64 = 0x1234567890abcdef, `version` u64 = 1,
`dump_size` u64, `table_size` u64; then the table entries; then the data of every entry in table order.

### 8.6 MHI RAM dump (RDDM) through the BHIe receive vector

qaic gives the MHI stack no RAM-dump buffer, so on these cards the device's crash state is collected only through Sahara (8.5) and
SSR (15.4). The generic MHI mechanism, which the same register block supports, works as follows (Linux 7.4 MHI host `init.c`,
`boot.c`, `pm.c`, `main.c`; the earlier pass did not read these paths). A driver that wants it must size the buffer itself; no
source gives a dump size for these cards.

1. At register-mapping time (before power-up), read BHIEOFF and range-check it against the register space. Clear BHIE_RXVECADDR_LOW
   through BHIE_RXVECSTATUS (0x60 to 0x7b of the BHIe block) to zero, because their reset values are undefined.
2. Allocate the dump as a vector of segments plus one buffer for the vector table (16-byte entries `{u64 bus address, u64 size}`,
   one per data segment, as for BHIe transmit, 5.3).
3. Program the receive vector: BHIE_RXVECADDR_HIGH, BHIE_RXVECADDR_LOW (table address), BHIE_RXVECSIZE (table length), then write a
   random nonzero 30-bit sequence number into BHIE_RXVECDB bits 29:0.
4. When the device fails it enters execution environment RDDM (3) and reports SYS_ERR (14.2). To force a dump, the host writes
   MHICTRL.MHISTATE = SYS_ERR (0xff) and polls BHI_EXECENV every 2 ms for up to 200 ms until it reads RDDM; if it never does, the
   in-panic path requests a SoC reset (6.3) to push the device there. (Outside a panic the host only waits for the device's own
   transition.)
5. Poll BHIE_RXVECSTATUS bits 31:30 (2 ms interval, up to the MHI timeout; outside a panic, wait on state events for the same
   time): 2 means the device has written the whole dump into the
   segments, 3 an error. The device then expects to be reset.

### 8.7 Emergency download (EDL)

The MHI host stack can switch a device into EDL (execution environment 6) to reflash it, but only for controllers that declare an
EDL trigger and an EDL image; qaic declares neither, so a card found in EDL fails power-up (7.4). For devices that support it the
trigger defined by MHI 1.2 is a 64-bit write of 0xEDEDEDED to channel doorbell 91 (0 to CHDBOFF + 0x2dc, then 0xEDEDEDED to
CHDBOFF + 0x2d8) with the device awake, followed by a SoC reset (Linux
`drivers/bus/mhi/host/pci_generic.c`, `Documentation/ABI/stable/sysfs-bus-mhi`); whether the AIC100 PBL honours it is not stated.

## 9. Memory management

### 9.1 Address spaces

- **Host bus addresses.** Everything the device reads or writes in host memory (MHI contexts and rings, transfer buffers, DBC queues,
  buffer objects, pinned user pages) is addressed by the host's DMA (bus) address. The MHI window covers the whole 64-bit bus
  address range (4.3), so with an IOMMU every buffer must be mapped and the bus addresses passed instead of physical ones.
- **Card addresses.** `dev_addr` and `db_addr` in DBC requests are addresses on the card. The host learns usable ranges from the NNC
  activate response: `static_ddr_base`, `dynamic_ddr_base`, `mcid_base`, `mcid_base_dma_cmd` and `cmd_doorbell_addr`
  ([CloudAi100.Nnc.md](CloudAi100.Nnc.md)). How a request's card address is built from those bases is in 9.5; the absolute
  physical memory map of the card is not documented by any source (19).
- The host cannot map card DDR; BAR4 is not a memory aperture that any driver uses (19).

### 9.2 Buffer objects

A buffer object (BO) is host memory that DBC requests copy to or from the card.

- Size is rounded up to whole pages; size 0 is rejected.
- The kernel builds each BO from the largest page blocks it can get (it tries the highest order that fits, falling back to smaller
  orders), so a BO is a scatter-gather list of physically contiguous blocks. Each block becomes one DMA segment; each segment
  becomes one DBC request (10.4). Fewer, larger segments mean fewer queue elements.
- User space maps a BO through an mmap offset; the mapping is ordinary cached memory. The kernel synchronises caches for the
  device when the BO is queued and for the CPU when it completes.
- A BO is bound to one DBC and one direction when it is sliced (17.2). While queued it cannot be re-sliced or detached.

### 9.3 DBC queue memory

At activate time the host allocates one coherent buffer per DBC for both queues:

- `n` = requested queue size in elements (nonzero; the same count for both queues).
- Buffer size = round up to 4096 of (n * 64 + n * 4 + 256). Reject the request if the arithmetic overflows.
- The request queue starts at the beginning of the buffer: element k at offset 64k.
- The response queue sits at the end: it starts at buffer size - n * 4; element k at that start + 4k.
- The bus addresses of both queues, both sizes and the buffer length go to the device in the activate transaction (10.2.5).

Both queues must live in one contiguous host buffer, the request queue at its start and the response queue at its end: the
kernel documentation states this is required by an internal mapping limitation of the device. The 256-byte gap and the 4 KiB rounding
are the kernel's choice; the sources state no other alignment requirement. The register values are element indices, so element k
of a queue is at queue base + k * element size (64 for requests, 4 for responses).

### 9.4 MHI and control buffers

- Control requests: each MHI transmit buffer holds at most 4 KiB; a request of up to 64 KiB is split into a chain of such buffers
  (10.2.2). Responses are received into 4 KiB buffers.
- Sahara: one 0xffff-byte receive buffer; nine 0xffff-byte transmit buffers on AIC100 (enough for 0x80000 bytes), one on AIC200.
- Boot log: 16 receive buffers of 512 bytes. RAS: one 104-byte receive buffer. SSR: one 32-byte receive buffer and a 64 KiB buffer
  for memory-read responses. Timesync: small fixed messages.

### 9.5 Card addresses used by the data path

Source: the QAic runtime, which builds every DBC request of a compiled network from its metadata (`QImageParser.cpp`,
`QDmaElement.h` `updateElement`, `QKmdDevice.cpp` activate). Metadata offsets are relative; the bases come from the NNC activate
response (`nnc_cmd_activate_response_t`, [CloudAi100.Nnc.md](CloudAi100.Nnc.md)):

| Target | Card address |
|---|---|
| DMA into or out of an MCID region (metadata address space 0, "multicast"; ends in NSP L2TCM or VTCM) | `mcid_base` + `mcId` * 0x800000 + `devOffset` |
| DMA into or out of DDR (address space 1) | `static_ddr_base` (the runtime header calls the same field `ddr_base`) + `devOffset` |
| Doorbell write | `mcid_base` + `mcId` * 0x800000 + doorbell `offset` |

So each MCID owns an 8 MiB window of the MCID space, and a doorbell is a write into an NSP's tightly coupled memory through the same
window. The runtime always adds the base to a DMA card address, and adds `mcid_base` to a doorbell address only when that base is
nonzero. Mesa's QShim
addresses (11.3) follow the same rule: its request buffers at `mcid_base` + 0x800000 + ... are MCID 1, and its doorbells at
`mcid_base` + 0x2000 + ... are MCID 0. `dynamic_ddr_base` is the base of the network's dynamically mapped shared DDR region and
`mcid_base_dma_cmd` the MCID base for command-object buffers (header comments); the runtime does not use either for I/O.

Sizes and alignments the metadata imposes on these regions (`AICMetadata.h`): the shared DDR region (static + dynamic) is uncached,
writable by all NSPs and aligned to 2048 bytes; the constant region is uncached, read-only and aligned to 256 bytes; NSP multicast
entries are 4 KiB aligned offsets from the L2TCM or VTCM base; an L2TCM allocation is 4 KiB aligned. Writes into the first 64 KiB
of an NSP's L2TCM wake the NSP from its pause state (as the NSP root image programs it), so a doorbell aimed there also wakes a
paused NSP.

## 10. Command submission

Work reaches the card in two ways. Control messages (10.2, 10.3) go over the QAIC_CONTROL MHI channels and are handled by the QSM
firmware; they load networks and assign a DBC to a process. Data-path requests (10.4 to 10.7) go into a DBC's request queue and are
executed by the DMA Bridge without firmware involvement on the host-visible side.

### 10.1 MHI transfers

A protocol message is sent by writing one or more transfer elements on the channel's host-to-device ring (CHAIN on all but the last,
IEOT on the last), updating the channel context's write pointer and ringing the channel doorbell (6.2). The device consumes the
buffers and reports a TX_EVENT with code EOT for the last element. Received messages arrive in buffers the host posted on the
device-to-host ring; the TX_EVENT for a receive buffer gives the number of bytes written. A message that does not fit its receive
buffer is reported with code OVERFLOW (the boot-log protocol treats an overflowed buffer as valid data).

### 10.2 NNC control protocol (channels 10/11)

#### 10.2.1 Message header

Every control message, in both directions, starts with a 32-byte header:

| Offset | Field | Meaning |
|---|---|---|
| 0 | `crc32` u32 | CRC of the whole message (10.2.3), or 0 when CRC is off |
| 4 | `magic_number` u32 | 0x43494151 ("QAIC" read as little-endian bytes) |
| 8 | `sequence_number` u32 | Host counter, incremented for every request; the response carries the same value |
| 12 | `len` u32 | Length of the message in bytes, header included |
| 16 | `count` u32 | Number of transactions that follow |
| 20 | `handle` u32 | Host identifier of the process the request belongs to; 0 for requests the driver makes itself |
| 24 | `partition_id` s32 | Partition the request is for; -1 for "no partition" (the only value the Linux driver uses for users) |
| 28 | `padding` u32 | 0 |

The header is followed by `count` transactions, back to back. Every transaction starts with `type` u32 and `len` u32 (the
transaction's length in bytes, including these 8 bytes). Lengths of passthrough transactions must be multiples of 8.

The QSM requires every message to be little-endian with every field naturally aligned; because some fields are 64-bit, transactions
and the structures inside them must keep 8-byte alignment relative to the start of the message. The kernel enforces this only for
the transactions it builds; the contents of passthrough payloads are the runtime's responsibility.

Protocol versions: a change of the major version changes the message or transaction format (what the kernel encodes); a change of
the minor version changes only the NNC commands carried inside passthrough transactions.

#### 10.2.2 Size limits and buffering

- A request may be up to 64 KiB. The host sends it as a chain of MHI buffers: the header may be in a buffer of its own and each
  transaction in one or more following buffers; the buffers of one message are queued back to back with CHAIN set on all but the
  last. The device reassembles the chain as one message. Each Linux buffer holds at most about 4 KiB.
- A response is at most 4 KiB and arrives in one receive buffer.
- Before sending, check that the channel has at least as many free transmit elements as the message has buffers, so a message is
  never half-queued. The kernel waits up to 20 times 100 ms for space.
- Post the 4 KiB receive buffer for the response before queueing the request.

#### 10.2.3 CRC

- The CRC is the standard reflected CRC-32 (polynomial 0xedb88320, initial value 0xffffffff, final XOR 0xffffffff), computed over the
  bytes of the whole message, header included, with the `crc32` field set to 0, in the order the chained buffers are sent.
- After opening the channel the host generates CRCs but does not check them, until the first STATUS exchange (10.2.6) says otherwise:
  if bit 0 of the status response's `status_flags` is set, the device uses CRC and every response (including that status response)
  must be checked; if it is clear, the host stops generating CRCs and writes 0.
- A response that fails the check is dropped and the request fails with a pipe error.
- Per the kernel documentation, SA9000P firmware insists on CRC-protected messages (a functional-safety measure), so a driver must
  not assume CRCs can be turned off.
- The source comment on the header field says the CRC covers what follows the field, but both the Linux generator and checker run
  over the whole message with the field zeroed, as stated above; follow the code.

#### 10.2.4 Request flow

1. Build the message: header, then one wire transaction per user transaction (10.2.5).
2. Take the control lock; set `magic_number`, the next `sequence_number`, `handle` and `partition_id`; compute the CRC.
3. Post a 4 KiB receive buffer, queue the request buffers, release the lock, and wait up to 60 s for the response with the same
   sequence number.
4. In the receive path, drop buffers whose MHI transfer failed or whose magic number is wrong. Hand a response to the waiter whose
   sequence number matches. A response that matches no waiter is scanned for DEACTIVATE_FROM_DEV transactions (10.2.7) and then
   discarded.
5. Decode the response transactions (10.2.5) into the caller's buffer.

#### 10.2.5 Transactions

Transaction type numbers are shared between the user interface and the wire. Types the user writes (FROM_USR), types the driver
sends to the device (TO_DEV), types the device returns (FROM_DEV) and types returned to the user (TO_USR):

| Type | Name | Where |
|---|---|---|
| 0 | UNDEFINED | |
| 1 | PASSTHROUGH_FROM_USR | user to driver |
| 2 | PASSTHROUGH_TO_USR | driver to user (not used by Linux; device passthrough responses keep type 3) |
| 3 | PASSTHROUGH_FROM_DEV | device to host |
| 4 | PASSTHROUGH_TO_DEV | host to device |
| 5 | DMA_XFER_FROM_USR | user to driver |
| 6 | DMA_XFER_TO_DEV | host to device |
| 7 | ACTIVATE_FROM_USR | user to driver |
| 8 | ACTIVATE_FROM_DEV | device to host |
| 9 | ACTIVATE_TO_DEV | host to device |
| 10 | DEACTIVATE_FROM_USR | user to driver |
| 11 | DEACTIVATE_FROM_DEV | device to host |
| 12 | STATUS_FROM_USR | user to driver |
| 13 | STATUS_TO_USR | driver to user (not used by Linux; the status response keeps type 14) |
| 14 | STATUS_FROM_DEV | device to host |
| 15 | STATUS_TO_DEV | host to device |
| 16 | TERMINATE_FROM_DEV | device to host |
| 17 | TERMINATE_TO_DEV | host to device |
| 18 | DMA_XFER_CONT | device to host |
| 19 | VALIDATE_PARTITION_FROM_DEV | device to host |
| 20 | VALIDATE_PARTITION_TO_DEV | host to device |

Wire layouts (offsets from the start of the transaction):

| Transaction | Layout |
|---|---|
| PASSTHROUGH_TO_DEV (4), PASSTHROUGH_FROM_DEV (3) | 0 type, 4 len, 8 opaque payload of len - 8 bytes. The payload is an NNC command (10.3) |
| DMA_XFER_TO_DEV (6) | 0 type, 4 len, 8 `tag` u32, 12 `count` u32 (number of pairs), 16 `dma_chunk_id` u32, 20 padding u32, 24 `count` pairs of {`addr` u64 bus address, `size` u64 bytes}. `len` = 24 + 16 * count |
| DMA_XFER_CONT (18) | 0 type, 4 len, 8 `dma_chunk_id` u32, 12 padding, 16 `xferred_size` u64 |
| ACTIVATE_TO_DEV (9) | 0 type, 4 len = 40, 8 `req_q_addr` u64, 16 `rsp_q_addr` u64, 24 `req_q_size` u32 (elements), 28 `rsp_q_size` u32 (elements), 32 `buf_len` u32 (bytes of the queue buffer), 36 `options` u32 |
| ACTIVATE_FROM_DEV (8) | 0 type, 4 len, 8 `status` u32 (0 = success), 12 `dbc_id` u32, 16 `options` u64 |
| DEACTIVATE_FROM_DEV (11) | 0 type, 4 len, 8 `status` u32, 12 `dbc_id` u32 |
| STATUS_TO_DEV (15) | 0 type, 4 len = 8 |
| STATUS_FROM_DEV (14) | 0 type, 4 len, 8 `major` u16, 10 `minor` u16, 12 `status` u32, 16 `status_flags` u64 (bit 0: CRC required) |
| TERMINATE_TO_DEV (17) | 0 type, 4 len = 16, 8 `handle` u32, 12 padding |
| TERMINATE_FROM_DEV (16) | 0 type, 4 len, 8 `status` u32, 12 padding |
| VALIDATE_PARTITION_TO_DEV (20) | 0 type, 4 len = 16, 8 `part_id` u32, 12 padding |
| VALIDATE_PARTITION_FROM_DEV (19) | 0 type, 4 len, 8 `status` u32, 12 padding |

How the host turns user transactions into wire transactions:

- **Passthrough.** Copied unchanged with the type changed to 4. The device's passthrough reply (type 3) is copied back to the user
  unchanged, with type 3.
- **DMA transfer.** The user transaction is {type 5, len, `tag` u32, pad u32, `addr` u64 (user virtual address), `size` u64}. The
  host pins the pages of [addr, addr + size), maps them for device reads, and emits one {bus address, length} pair per mapped
  segment. While encoding, it keeps 1 KiB of the 64 KiB message free for transactions that follow; if not all pairs fit, it sends the
  ones that do with a nonzero `dma_chunk_id` (a per-process counter that skips 0) and remembers how many bytes it described (10.2.8).
  The `tag` lets a following passthrough command refer to this data (Mesa uses tag 100 for network images and 300 for constants).
- **Activate.** The user transaction is {type 7, len, `queue_size` u32, `eventfd` u32 (unused), `options` u32, pad u32 (must be 0)}.
  The host allocates the queue buffer (9.3) and sends ACTIVATE_TO_DEV. `options` is passed through; the kernel notes that bit 16 has a
  meaning to the device but no source (Linux, Mesa, the QAic runtime) says what it is (19).
- **Activate response.** Returned to the user as {type 8, len, `status`, `dbc_id`, `options` u64}. If `dbc_id` >= 16 the request fails
  with "no device"; if `status` is nonzero it fails with "cancelled". Otherwise the host installs the queue buffer on that DBC: it
  waits until the DBC's previous owner has released it, records the queue addresses and size, assigns the DBC to the process and
  marks it ASSIGNED.
- **Deactivate.** The user transaction is {type 10, len, `dbc_id` u32, pad u32 (must be 0)}. It is not sent to the device. The host
  disables the DBC locally (no new submissions; the owner is cleared). The device's DEACTIVATE_FROM_DEV arrives as part of the
  response to a passthrough deactivate command (10.3); when it does, with status 0, the host frees the queue buffer and marks the DBC
  IDLE. With a nonzero status the host re-enables the DBC for the same process and fails with "cancelled".
- **Status.** The user transaction is {type 12, len = 8}; the host sends STATUS_TO_DEV. The response is returned as {type 14, len,
  `major` u16, `minor` u16, `status` u32, `status_flags` u64}; nonzero `status` fails the call, and when `status_flags` bit 0 is set the
  response CRC is checked.

On return, the host replaces the caller's message with the response transactions: `len` = total bytes, `count` = number of
transactions. A response larger than 4 KiB in total fails with "no space".

#### 10.2.6 Version check

The first exchange after the channel opens is a STATUS request with handle 0 and partition -1. The driver accepts major version 5 and
minor version 0 or lower and fails the bring-up otherwise. The response's CRC is not checked before its flags are known (10.2.3).

#### 10.2.7 Deactivate and orphaned responses

The device may answer a deactivate after the process that asked for it has gone away (its wait was interrupted). The host still has to
release the DBC, or a later activate that is given the same DBC would wait forever for it to become free. So every response that
matches no waiting request is decoded for DEACTIVATE_FROM_DEV transactions only, and each one with status 0 frees its DBC.

#### 10.2.8 DMA continuation

1. The host sends the message with the first part of the pairs and `dma_chunk_id` = C (nonzero).
2. The device answers with a message whose only transaction is DMA_XFER_CONT with `dma_chunk_id` C and `xferred_size` = the number of
   bytes it has received so far.
3. If both match the host's record, the host sends a new message holding only the DMA transfer transaction (same `tag`, `dma_chunk_id`
   C), describing the next pages starting at offset `xferred_size`. Repeat from 2.
4. When everything is sent, the device answers with the real response to the original message.
5. If a continuation reply does not match, the call fails. If encoding a continuation fails, the host sends a DMA transfer with
   `count` = 0, `tag` = 0 and the same `dma_chunk_id`, which tells the device to abort the transfer.

#### 10.2.9 Terminate

When a process closes the device, the host sends a message with `handle` = the process's handle, `partition_id` 0, `count` 1 and
one TERMINATE_TO_DEV transaction carrying the same handle (the whole 48-byte message in one MHI buffer). The device releases
everything the process owned (networks, DBCs). The host waits for the response (ignoring signals, so DMA cannot outlive the
process) and ignores its contents. It then releases, on its own side, every DBC still assigned to that process (9.3 buffer freed,
waiters woken, slices detached). Terminate is sent only while the device is ONLINE.

### 10.3 NNC commands inside passthrough transactions

The payload of a passthrough transaction is an NNC command, defined by the user-space runtime and the QSM, not by the kernel:
`type` u32 (command type), `padding` u32, then the command body. Responses use the same framing with the matching response type.
The complete list of command types, every command structure with offsets, and the NNC status codes are in
[CloudAi100.Nnc.md](CloudAi100.Nnc.md). The commands a minimal runtime needs:

| Command | Type (req/resp) | Purpose |
|---|---|---|
| STATUS | 13 / 14 | Firmware and device information (`host_api_info_data_t`: versions, serials, resource counts, frequencies, NSP firmware strings) |
| LOAD_CONSTANTS_EX | 15 / 2 | Register a constants blob from its descriptor (descriptor bytes inline); returns `constants_id` |
| LOAD_CONSTANTS_PAYLOAD | 16 / 2 | Send constants data; followed in the same message by a DMA transfer transaction with the same `tag` |
| LOAD_ELF | 3 / 4 | Load a compiled network ELF; followed by a DMA transfer transaction with the same `tag`; returns `elf_id` |
| ACTIVATE | 9 / 10 | Instantiate a loaded network on NSPs; with `opt_vc_setup` = 1 it is followed by an activate transaction (type 7) that assigns a DBC. Returns `activation_id`, `virtual_channel_id` (the DBC), and the card address bases used by the data path |
| DEACTIVATE | 11 / 12 | Stop an activation; with `opt_vc_teardown` = 1 followed by a deactivate transaction (type 10) for the DBC |
| UNLOAD_ELF, UNLOAD_CONSTANTS | 7 / 8, 5 / 6 | Free loaded images |

A command that takes long can be answered first with WORK_IN_PROGRESS (63, carrying a `transaction_id`); the host then sends
PROGRESS_CHECK (64) with that ID until the real response arrives. The Mesa driver does not implement this (11.5).

#### 10.3.1 Long-running commands

The flow, as the runtime header Mesa ships describes it (Mesa `hostNncTransactionMessages.h`; the QAic runtime's `QNncProtocol.h`
does not define types 62 to 64 at all):

1. The host sends a passthrough command that the firmware expects to take long.
2. The firmware answers at once with WORK_IN_PROGRESS_RESP (63): `type`, `transaction_id` u32 (a random number the firmware picks),
   8 reserved bytes (meant for a progress percentage).
3. The host starts a timer; on each expiry it sends PROGRESS_CHECK_REQ (64) carrying that `transaction_id`. The firmware answers
   each check with another WORK_IN_PROGRESS_RESP while it is still busy.
4. When the work is done the firmware sends the real response to the original command.

The purpose is to keep each request/response exchange inside the kernel's 60 s control timeout (6.5). The timer interval is the
host's choice; no source gives one. DELAYED_STATUS_REQ (62, `delay_time_sec` u16) is a test command that makes the firmware run this
flow for a STATUS response after the given delay; use it to test a host implementation. Neither the kernel nor the QAic runtime
nor Mesa implements the host side. Read literally, the header's sequence diagram has each PROGRESS_CHECK sent as a control message
of its own (so with a new sequence number) and the final response arriving in answer to one of them; that matching rule is not
stated in words (19).

#### 10.3.2 Commands the QAic runtime uses, and what they do

From `QKmdDevice.cpp` and the header comments (type numbers and layouts in [CloudAi100.Nnc.md](CloudAi100.Nnc.md)):

| Command | Use |
|---|---|
| LOAD_ELF (3/4) | Load `network.elf` from a QPC; carries the process ID, the network name and `metadata_crc` (the QPC's `metadata.crc` record, 11.6); DMA tag 100 |
| LOAD_CONSTANTS (1/2), LOAD_CONSTANTS_EX (15/2), LOAD_CONSTANTS_PAYLOAD (16/2) | Register a constants blob (plain, or with its descriptor inline) and send its data in pieces at given offsets; DMA tag 300 (tag 200 is reserved for metadata) |
| ACTIVATE (9/10) | As in 11.2; the response's `pc_mask`, `dma_type`, `nspMask` (physical NSPs used) and the NSP polling/doorbell fields describe the placement |
| ACTIVATE_STATE_CMD (36/37) | Move up to 8 activations (`NNC_ACTIVATION_CMD_TYPE_MAX_COMMANDS`) between STANDBY (0), READY (1) and DEACTIVATE (2) in one message, each entry {`acid`, `cmd`} (15.1) |
| DEACTIVATE (11/12) | Stop an activation; with `opt_vc_teardown` 1 followed by the DBC teardown transaction. Deactivating frees nothing else: the ELF and the constants must be unloaded with their own commands |
| UNLOAD_ELF (7/8), UNLOAD_CONSTANTS (5/6) | Free the loaded images |
| RESOURCE_INFO (32/33) | Query a resource group (`res_grp_id` -1 = the whole device): DDR total/free in KiB, fragmentation, NSPs, MCIDs, semaphores, VCs, physical channels |
| PERFORMANCE_INFO (34/35) | Clock frequencies (NSP, DDR, memory, system, compute), peak compute, DRAM bandwidth |
| CREATE_RESOURCE_GROUP (28/29), RELEASE_RESOURCE_GROUP (30/31) | Reserve a set of NSPs, MCIDs, semaphores, VCs, shared DDR, DDR and L2 for a number of networks, carved from a source group (default: the device); returns `res_grp_id`. Released explicitly or when the owning process goes away (its handle is terminated, 10.2.9) |

Status codes the runtime treats specially: `NNC_STATUS_SS_UNDER_SSR_ERROR` (-36) on ACTIVATE or DEACTIVATE means "retry later".
The other codes and the runtime's descriptions of them (for example semaphore, VC, NSP and MCID allocation failures, and failures to allocate an
"IATU" or "OATU", the inbound and outbound address-translation units) are listed in
[CloudAi100.Nnc.md](CloudAi100.Nnc.md).

#### 10.3.3 Partitions (resource groups)

A partition ID in the message header (10.2.1) is a resource-group ID from CREATE_RESOURCE_GROUP. The wire transactions 19/20 that
Linux names VALIDATE_PARTITION are named VALIDATE_RESOURCE_GROUP in the runtime headers, and the kernel documentation describes them
as asking the QSM whether a partition ID is valid. Qualcomm's downstream kernel exposes partitions as extra "shadow" accel devices:
ioctl `DRM_COMMAND_BASE + 0x08` (`PART_DEV`, read/write) takes {`partition_id` u32, `remove` u16 (0 create, 1 remove), `pad` u16}
and creates or removes a device node whose clients' messages carry that partition ID, limiting them to the group's resources
(QAic runtime `qaic_accel.h`, `QKmdDevice.cpp`, `utils/qaic-device-partition/README`; Linux 6.8 qaic documentation). The derived
device lives until the group is released or the card is reset. Mainline Linux does not have this ioctl (its 0x08 is DETACH_SLICE_BO,
17), keeps a per-device `partition_id` field that is always -1, and refuses to create a device for any other partition. A driver that
wants partitions must: create the group with CREATE_RESOURCE_GROUP, validate the ID with transaction 20 (a 16-byte transaction
carrying `part_id`; the reply, type 19, carries `status`; no source states its values, but every other NNC transaction uses 0 for
success, so treat nonzero as invalid), then tag every message of that client with the ID. In the runtime headers 19 is the QSM's
answer to a validation and 20 the host's validation request.

### 10.4 DBC request queue element (64 bytes)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 2 | `req_id` | Request ID; returned in the response. All requests of one buffer submission share one ID |
| 2 | 1 | `seq_id` | Ignored by the device |
| 3 | 1 | `cmd` | bit 7: force MSI (raise the interrupt for this request even if the response queue was not empty; honoured only if the QSM has configured the bridge to look at it); bits 6:5 reserved; bit 4: generate completion (write a response); bit 3: 1 bulk transfer, 0 linked-list transfer; bit 2 reserved; bits 1:0 direction: 0 no DMA, 1 host to card ("inbound"), 2 card to host ("outbound"), 3 invalid |
| 4 | 4 | reserved | 0 |
| 8 | 8 | `src_addr` | Source: host bus address (inbound) or card address (outbound); for a linked-list transfer, the address of the list |
| 16 | 8 | `dest_addr` | Destination: card address (inbound) or host bus address (outbound) |
| 24 | 4 | `len` | Bytes to transfer (so one request moves less than 4 GiB) |
| 28 | 4 | reserved | 0 |
| 32 | 8 | `db_addr` | Card address the doorbell value is written to after the transfer; must be aligned to the doorbell width |
| 40 | 1 | `db_len` | bit 7: doorbell enable; bits 1:0 width: 0 32-bit, 1 16-bit, 2 8-bit |
| 41 | 1 | reserved | 0 |
| 42 | 2 | reserved | 0 |
| 44 | 4 | `db_data` | Value written to `db_addr` (low bytes for narrower widths) |
| 48 | 4 | `sem_cmd0` | Semaphore command 0 |
| 52 | 4 | `sem_cmd1` | Semaphore command 1 |
| 56 | 4 | `sem_cmd2` | Semaphore command 2 |
| 60 | 4 | `sem_cmd3` | Semaphore command 3 |

Semaphore command word:

| Bits | Field | Meaning |
|---|---|---|
| 31 | enable | Execute this command |
| 30 | inbound fence | Block this request until all earlier host-to-card ("to device") DMA transfers are complete |
| 29 | outbound fence | Block this request until all earlier card-to-host ("from device") DMA transfers are complete |
| 28:27 | reserved | |
| 26:24 | command | 0 NOP, 1 INIT (set to value), 2 INC, 3 DEC, 4 WAIT_EQUAL (wait until equal to value), 5 WAIT_GT_EQ (wait until greater than or equal), 6 WAIT_GT_0 (wait until greater than 0, then decrement), 7 reserved |
| 23 | reserved | |
| 22 | sync | 1 presync: executed before the DMA, which waits for it; 0 postsync: executed after the DMA |
| 21 | reserved | |
| 20:16 | index | Virtual semaphore number 0 to 31 of the activation; the GSM translates it to a physical semaphore (3) |
| 15:12 | reserved | |
| 11:0 | value | Operand (0 to 4095) |

At most one of the four commands of a request may be presync. The device processes one request as: the fences of its semaphore
commands, the presync command (waiting if it is a wait), the DMA, the postsync commands, the doorbell write, then the response if bit
4 of `cmd` is set. Requests that use different semaphores and carry no fence may be processed in any order relative to each other;
ordering between requests is expressed only through semaphores and fences (QAic runtime `AICMetadata.h`, comment on the DMA request
record, which lists the same five steps in that order). "Earlier" in the
fence descriptions therefore means requests queued before this one on the bridge; the sources do not say whether a fence also waits
for other channels' transfers (19). The runtime's own semaphore checks match the kernel's: index below 32,
command 0 to 6, value at most 4095 (`QDmaElement.h`).

The Linux driver sets the enable bit exactly when the command field is nonzero, and encodes the fence flags in bits 30:29 even when
the command is NOP; the QAic runtime does the same when it decodes and encodes request words (it always sets enable for every
semaphore operation present in the metadata, and leaves unused slots all zero). The device's handling of a fence on a disabled
command is not stated (16.8).

Fence flag values in the uAPI. Linux defines `QAIC_SEM_INSYNCFENCE` = 2 and `QAIC_SEM_OUTSYNCFENCE` = 1 and places the `flags`
value directly in bits 30:29, so 2 sets bit 30 (inbound fence) and 1 sets bit 29 (outbound fence), as 10.6 and 17 state. Qualcomm's
downstream uAPI header in the QAic runtime defines the opposite (`SEM_INSYNCFENCE` = 1, `SEM_OUTSYNCFENCE` = 2), and the runtime's
own request encoder puts the inbound fence in bit 30 and the outbound fence in bit 29, agreeing with the hardware description. A
runtime built with the downstream header and run on the mainline kernel therefore gets its fences swapped. Follow the Linux values
for the uAPI and the bit positions above for the hardware.

### 10.5 DBC response queue element (4 bytes)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 2 | `req_id` | Request ID of the completed request |
| 2 | 2 | `status` | 0 success; any other value is a failure. The QAic runtime calls this field the completion code and also does not interpret it; no source lists the nonzero codes (19) |

The device writes a response only for requests with "generate completion" set, and raises the DBC's MSI when the response queue goes
from empty to non-empty (or for every response with "force MSI").

### 10.6 Turning a buffer slice into requests

A user describes how a BO maps to card memory as a list of slices. Each slice is {`size`, `offset` in the BO, `dev_addr`, four
semaphore descriptors, `db_addr`, `db_data`, `db_len` (0, 8, 16 or 32 bits)} plus a direction common to the whole BO. For each slice:

1. Validate: `db_len` is 0, 8, 16 or 32; `offset` + `size` does not overflow and fits in the BO; each semaphore has `val` <= 0xfff,
   `index` <= 31, `presync` 0 or 1, `pad` 0, `flags` only bits 0 and 1 (outbound fence 1, inbound fence 2), `cmd` <= 6; at most one
   semaphore has `presync` = 1; `db_addr` is a multiple of `db_len` / 8 when `db_len` is nonzero.
2. Take the BO's DMA segments covering [offset, offset + size). A slice with `size` 0 is a "no transfer" slice: it covers one page so
   that it still has a request to carry its semaphores and doorbell, and its `cmd` has no direction bits.
3. For every segment s, build one request: `cmd` = bulk (bit 3) | direction (1 for host to card, 2 for card to host, none for a
   no-transfer slice); for host to card `src_addr` = segment bus address and `dest_addr` = current card address, for card to host the
   reverse; `len` = segment length. Advance the current card address (starting at `dev_addr`) by the segment length.
4. If one semaphore is presync, put its encoded command into the same `sem_cmd` slot of every request of the slice, so that no part of
   the data moves before the condition holds.
5. On the last request: set "generate completion" (bit 4); set `db_addr`, `db_data` and `db_len` = 0x80 (32-bit), 0x81 (16-bit),
   0x82 (8-bit) or 0 (no doorbell).
6. If the slice has more than one request and no presync semaphore, add a fence to semaphore 0 of the last request: the inbound fence
   for host-to-card slices, the outbound fence for card-to-host ones. This makes the post-transfer work wait for all segments. With a
   presync the hardware already keeps the requests of that semaphore in order, so no fence is needed.
7. Write all four semaphore commands into the last request (with the fence flag from step 6).

The total number of requests of all slices of a BO must not exceed the DBC's queue size, or the submission can never fit. Linux
checks exactly that ("no space" above the queue size), but since one queue element always stays empty (10.7), a BO with exactly
queue-size requests passes the check and can still never be submitted; a new driver should require at most queue size - 1.

### 10.7 Submitting, partial submission and completion

Submission of a list of BOs on one DBC:

1. Under the DBC's request lock, read REQHP (head) and REQTP (tail) from the DBC registers; if either reads 0xffffffff the link is
   down and the submission fails with "no device". Free space = head - tail - 1, plus the queue size if head <= tail (unsigned
   32-bit arithmetic), so one element always stays empty.
2. For each BO: take a new request ID (a 16-bit counter per DBC), store it in every request of every slice of the BO, and copy each
   slice's requests into the queue at the tail, wrapping at the end; advance the tail. If a slice does not fit, stop and report "try
   again".
3. Make the BO's pages visible to the device (cache maintenance), record the BO as in flight with a count of expected responses equal
   to its number of slices.
4. Write the new tail to REQTP once, after all BOs. If any BO fails (not sliced, bound to another DBC, already queued, no space), the
   tail is not written, so nothing reaches the device; the BOs of this call that were already recorded as in flight are taken back
   off the in-flight list.
5. The queue level reported to user space for statistics is tail - head, or queue size - (head - tail) when head > tail.

Partial submission sends only the first `resize` bytes of a BO. For each slice:

- If `resize` is 0 or `resize` <= the slice's `offset`, the slice is sent as "no data": `n` = 0, remainder = 0.
- If `resize` < `offset` + `size`, the slice is sent partially with `r` = `resize` - `offset`.
- Otherwise the slice is sent whole (as above).

For a partial or empty slice:

1. Walk the slice's requests subtracting each `len` from `r` while `r` is larger than that `len`; `n` is the index where the walk
   stops and the remainder is what is left of `r` (it is in 1 to `len` of request `n`, or 0 when `r` was 0).
2. Check that `n` + 1 requests fit.
3. Copy requests 0 to `n` - 1 unchanged.
4. Copy the slice's last request (the one with completion, doorbell and semaphores) into position `n`, but with `len` = remainder and
   `src_addr`/`dest_addr` taken from request `n`.
5. If the remainder is 0, replace that element's `cmd` with request `n`'s `cmd` with bits 1:0 cleared (no transfer). The tail advances
   by `n` + 1.

Completion (in the DBC interrupt thread, 14.3): for every response read from RSPHP to RSPTP, find the in-flight BO with that
request ID on the DBC and count one response; when the count reaches the BO's number of slices, make the pages visible to the CPU,
remove the BO from the in-flight list and wake its waiters. Then write the new head to RSPHP. A nonzero response status is only logged;
the waiter still sees success (16.3).

## 11. Rendering and compute state

The card has no fixed-function pipeline state the host programs. What runs on the NSPs is a compiled network ELF (produced by
Qualcomm's AI compiler) or, in Mesa, a small resident "QShim" program plus operator ELFs that Mesa compiles itself. The NSP instruction
set is Hexagon (with HVX and HMX); see 11.6 for where it is documented. This section records what the Mesa earthqaic driver does on top
of the kernel interface, as an example of a complete user of the hardware.

### 11.1 Device open in earthqaic

1. The Gallium loader maps PCI vendor 0x17cb with device 0xa080 or 0xa100 to driver name `qaic` and opens the accel node.
2. Send an NNC STATUS command (type 13) in a passthrough transaction and read the 504-byte status response; then send a STATUS
   transaction (type 12) and read the major/minor version and flags.
3. Accept the card only if the NSP firmware variant string (`info.nsp_data.nsp_fw_version.variant`) begins with `aic100` before the
   first dot. The screen is named "Qualcomm AIC 100".
4. Load and activate the QShim network (11.2), then allocate the DDR pool (11.3).

Runtime artifacts are read from `$EARTHQAIC_PATH/qshim/`, or the build directory, or `<datadir>/earthqaic/qshim/`: `md_struct.bin`
(compiled-network metadata), `constantsdesc.bin`, `constants.bin` and `network.elf`. `EARTHQAIC_DEBUG` enables debug output.

The QShim entry points that operators call are not read from a file: Mesa hard-codes their card addresses (they belong to the QShim
`network.elf` shipped with that Mesa build and change with it) and writes them, as 32-bit little-endian values, into each operator's
`.got.plt` slots (11.4):

| Symbol | Address |
|---|---|
| `qshimLog` | 0x02000520 |
| `qshimProfilingEntryStart` | 0x02004c68 |
| `qshimProfilingEntryEnd` | 0x02004ce8 |
| `qshimSyncThreads` | 0x02006310 |
| `qshimLinearUdmaSubmit` | 0x02006408 |
| `qshim2DUdmaSubmit` | 0x0200659c |
| `qshimUDmaWait` | 0x02006828 |
| `qshimGetRandomDataSubmit` | 0x02006958 |
| `qshimGetRandomDataWait` | 0x02006a28 |
| `qshimGetBaseVtcmAddr` | 0x02006ad0 |
| `qshimMmap` | 0x02006adc |
| `qshimUnmap` | 0x02006e14 |

### 11.2 Loading and activating a network

Each step is one QAIC_MANAGE ioctl whose message holds the listed transactions (layouts in 10.2.5 and
[CloudAi100.Nnc.md](CloudAi100.Nnc.md)):

1. LOAD_CONSTANTS_EX: passthrough with `nnc_cmd_load_constants_ex_request_t` (`process_id`, `descriptor_len`, descriptor bytes
   inline). Response `nnc_cmd_load_constants_response_t` gives `constants_id`.
2. LOAD_CONSTANTS_PAYLOAD: passthrough (`tag` 300, `constants_id`, `data_length`, `offset` 0) followed by a DMA transfer transaction
   (`tag` 300) pointing at the constants data in user memory. Count 2.
3. LOAD_ELF: passthrough (`tag` 100, `process_id`, `data_length`, `metadata_flatbuffer_crc` 0) followed by a DMA transfer (`tag` 100)
   of `network.elf`. Response gives `elf_id`.
4. ACTIVATE: passthrough with `nnc_cmd_activate_request_t` (`constants_id`, `elf_id`, reservation type NONE, `opt_vc_setup` 1,
   `vc_res_id` -1, initial state READY (1), `dma_type` 0 shared, no data-path switching) followed by an activate transaction (type 7)
   with `queue_size` 0x4000 elements and `options` 0. Response `nnc_cmd_activate_response_t`: `activation_id`,
   `virtual_channel_id` (the DBC to use), `static_ddr_base`, `dynamic_ddr_base`, `mcid_base` and others.
5. Shutdown reverses it: DEACTIVATE (with `opt_vc_teardown` 1) followed by a deactivate transaction (type 10) naming the DBC; then
   UNLOAD_ELF; then UNLOAD_CONSTANTS.

Mesa places the activate transaction in the slot of the uAPI's `eventfd` field with a real eventfd number; the kernel ignores it.
Its DMA transfer transactions put a pair count (1) in the uAPI's `pad` field, which the kernel also ignores. Both follow Qualcomm's
downstream uAPI, where that DMA field is named `count` and the eventfd is created by the runtime for each activation (QAic runtime
`qaic_accel.h`, `QKmdDevice.cpp`, which does the same and closes the eventfd again after the activate).

The QAic runtime's activate differs from Mesa's in the details a new user should know: it requests a queue of 512 elements (2^9)
rather than 0x4000, sets `resource_res_id` and `vc_res_id` to -1 (no reservation), passes the process ID, and accepts initial
states STANDBY, READY or DEACTIVATE (15.1). It rejects a response whose `virtual_channel_id` is above 15, and when the status is
`NNC_STATUS_SS_UNDER_SSR_ERROR` (an NSP of the device is in subsystem restart, 15.4) it reports "try again" instead of failing; it
treats deactivate the same way.

`md_struct.bin` layout (Mesa's own format, little-endian, natural alignment): an 88-byte header (`network_name` char[64], `nsp_count`
u32, `semaphore_count` u32, `l2tcm_size` u32, `vtcm_size` u32, `dma_req_count` u32, `static_constants_exist` bool), then DMA
request records describing the network's I/O DMAs (address space, card offset, host offset, size, direction, MCID, port,
semaphore count, doorbell operation {data, MCID, offset, width} and four semaphore operations). earthqaic uses only the first record's
doorbell data and width.

### 11.3 Command sets: talking to the QShim through the DBC

After activation every interaction with the NSP program is a pair of DBC transfers on the assigned DBC. These addresses and values are
the QShim's convention, not hardware constants:

| Item | Value |
|---|---|
| Request buffer | 8192-byte BO, host to card, `dev_addr` = `mcid_base` + 0x800000 + (k mod 4) * 0x2000 |
| Request presync | semaphore 0, WAIT_EQUAL 1, presync |
| Request doorbell | `db_addr` = `mcid_base` + 0x2000 + (k mod 4) * 4, `db_data` and width from the first metadata DMA record |
| Response buffer | 4096-byte BO, card to host, `dev_addr` = `static_ddr_base` + (k mod 4) * 0x100000 |
| Response presync | semaphore 1, WAIT_GT_EQ k + 1, presync |
| Every 4000th command (k mod 4000 = 3999) | response request also carries postsync INIT semaphore 1 = 0 and a doorbell write of 1 to `mcid_base` + 0x2000 + 0x10, so the 12-bit counter restarts |
| Submission | one PARTIAL_EXECUTE with both BOs (sizes 8192 and 4096), then WAIT on the response BO |

`k` is a running command index: the one DDR-allocation command set at start-up uses k = 0, and operator command sets then use
k = 1, 2, ... modulo 4000 (k advances after each command set that completed its WAIT). The WAIT on the response BO uses
a 16,000,000 ms timeout. Both BOs are fresh 8 KiB / 4 KiB allocations per command set. The request BO holds a 24-byte header
(`canary` u32 = 0x9c039a1c, `length` u32, response offset u64, response size u64) followed by a FlatBuffers `AicCommandSet`
(schema `qaic/jit.fbs`): init information for operator executables, buffer descriptors, and a list of commands (dispatch a
function in a loaded executable on a thread bitmap and core count; allocate a DDR buffer; free buffers), each with wait/signal
semaphore lists. The response starts with `size` u32, `command_id` u32, `status` u32, `tlv_count` u32 and a 112-byte error
string, followed by TLV records (`type`, `slot_count`, `command_id`, `status`, `num_chunks`, padding, then `num_chunks`
entries of {`phys_addr` u64, `size` u64, `buf_id` u32, padding}).

### 11.4 Memory and execution in earthqaic

- At start-up one AllocBuf command with size 0 returns a DDR pool (`phys_addr`, `size`, `buf_id`). earthqaic suballocates it with a
  bump allocator (aligned cursor, reset to a saved point).
- Writing card memory: create and map a BO, copy the data, attach one slice (`dev_addr` = target, no semaphores, no doorbell),
  PARTIAL_EXECUTE with `resize` = size, WAIT (10 s timeout). Reading is the same in the other direction.
- Operators (OpenCL kernels from NIR, Teflon subgraphs) are compiled by LLVM for Hexagon into shared objects, their GOT entries are
  patched against the QShim symbols, the image is written into the pool, and a Dispatch command set runs them.

### 11.5 Limits of the Mesa driver

It accepts only firmware whose variant names `aic100`; uses one activation and one DBC per screen; ignores long-running-command
progress messages; and does not yet register as an accelerator-class pipe-loader device.

### 11.6 Compiled networks: container, metadata and the NSP interface

Source: the QAic runtime (section 2); every layout is in [CloudAi100.Metadata.md](CloudAi100.Metadata.md).

- **Container.** Qualcomm's compiler emits a QPC file (`programqpc.bin`, magic 0x00A1CD7C) holding named segments:
  `network.elf`, `networkdesc.bin`, `constantsdesc.bin`, `constants.bin` and CRC records. The host sends `network.elf` with
  LOAD_ELF, the constants descriptor with LOAD_CONSTANTS_EX and `constants.bin` with LOAD_CONSTANTS_PAYLOAD (11.2); it never
  interprets `network.elf` beyond reading its metadata section.
- **Network ELF.** A Hexagon (V68 on AIC100) ELF whose `metadata` section (raw `AICMetadata` record) or `metadata_fb` section
  (FlatBuffers) describes what the firmware and the host must set up: number of NSPs, virtual semaphores and their initial values,
  L2TCM initial contents and size, VTCM size, shared DDR and constant region sizes, the host and per-NSP multicast tables, thread
  entry points (HMX/HVX), the exit doorbell, and the list of DMA requests that make up one inference.
- **Building DBC requests from metadata.** For each metadata DMA request the runtime makes one request "stencil": direction from
  `inOut` (0 into the card, 1 out), bulk mode, card address per 9.5, length `size`, host buffer `num` at `hostOffset`, a doorbell from
  the single doorbell operation if present (width code from the metadata size: 8-bit 2, 16-bit 1, 32-bit 0), and up to four
  semaphore commands, each enabled, with the opcode, sync, fences, virtual semaphore number and value copied from the metadata. Only
  the last request of the list asks for a completion response, and only if it is an outbound transfer with data (the runtime assumes
  the compiler puts the last outbound request last); requests without data still carry their semaphores and
  doorbell. Mesa's `md_struct.bin` (11.2) carries a subset of the same information in a layout of its own.
- **Threads and the execution context.** The firmware starts each thread descriptor's entry point on the NSPs with a pointer to an
  `AICExecContext` (version 4.0): base addresses of L2TCM, VTCM, the constant region, shared DDR and a 4 KiB L2-cached DDR area, the
  GSM semaphore command address, the per-MCID virtual addresses, the network heap, and function pointers for logging, exit, fatal
  errors, hang notification, PMU access, UDMA register reads, memory mapping, MCID reprogramming, DMA-bridge set-up for chained
  networks and a dynamic loader. Mesa's operator ELFs do not see this record; they call entry points of the QShim (11.1).
- **Exit.** A network stops when the byte at `exitDoorbellOffset` in its L2TCM is set to 1; its threads leave at their next
  synchronisation point through the context's exit function.
- **Instruction set.** The NSPs run Hexagon V68 code with HVX vector and HMX matrix extensions. Its encoding and the calling
  convention are in Qualcomm's public Hexagon V68 Programmer's Reference Manual, the HVX Programmer's Reference Manual and the
  Hexagon Application Binary Interface User Guide, and in LLVM's Hexagon back end, which Mesa uses (11.4); HMX is not publicly
  documented (19).

## 13. Video and other engines

The card has no video engines. Besides the NSPs (section 11) and the DMA Bridge (section 10), the host deals with the following
firmware services, each on its own MHI channel pair.

### 13.1 Loopback, diagnostics, QDSS, debug, telemetry

Channels 0/1, 4/5, 8/9, 16/17 and 18/19 are created by the MHI controller but no driver in either tree binds them. The kernel
documentation gives only their purpose: LOOPBACK echoes back anything sent to it; DIAG carries Qualcomm's DIAG protocol to the QSM;
QDSS is the Qualcomm Debug Subsystem; TELEMETRY gets and sets power, thermal and similar attributes; DEBUG is not used. Their
message formats are not documented (19).

### 13.2 RAS reports (QAIC_STATUS, channels 14/15)

The device pushes error reports. The host keeps one 104-byte receive buffer posted and reposts it after each message.

| Offset | Field | Meaning |
|---|---|---|
| 0 | `magic` u16 | 0x55aa |
| 2 | `ver` u16 | 1 or 2 |
| 4 | `seq_num` u32 | |
| 8 | `type` u8 | 0 push (from device), 1 request, 2 response. Only push is accepted |
| 9 | `id` u8 | |
| 10 | `len` u16 | Bytes after the 12-byte header; must be 92 |
| 12 | `result` s32 | |
| 16 | `source` u32 | 0 SoC memory, 1 PCIe, 2 DDR, 3 system bus 1, 4 system bus 2, 5 NSP memory, 6 temperature sensors |
| 20 | `err_type` u32 | 0 correctable (CE), 1 uncorrectable (UE), 2 uncorrectable non-fatal (UE_NF) |
| 24 | `err_threshold` u32 | |
| 28 | `ce_count` u32 | |
| 32 | `ue_count` u32 | |
| 36 | `intr_num` u32 | |
| 40 | `syndrome` u8[64] | Source-specific, below |

Syndrome layouts (packed, from offset 40):

| Source | Layout |
|---|---|
| SoC memory | 8 x u64 error addresses |
| NSP memory | 8 x u32 error addresses, then `nsp_id` u8 |
| DDR | `count` u32, `irq_status` u32, `data_31_0` u32[2], `data_63_32` u32[2], `data_95_64` u32[2], `data_127_96` u32[2], `addr_lsb` u32, `addr_msb` u16, `parity_bits` u16, `instance` u16, `err_type` u16 |
| Temperature sensors | `threshold_type` u32 (0 lower, 1 upper, 2 critical), `temp` s32 |
| System bus 1 | `slave` u32, `err_type` u32, `addr` u16[8], `instance` u8 |
| System bus 2 | `lsb3`, `msb3`, `lsb2`, `msb2`, `ext_id` (u32 each); `path`, `op_type`, `len`, `redirect` (u16 each); `valid`, `word_error`, `non_secure`, `opc`, `error_code`, `trans_type`, `addr_space`, `instance` (u8 each) |
| PCIe | `bad_tlp`, `bad_dllp`, `replay_rollover`, `replay_timeout`, `rx_err`, `internal_ce_count`, `fc_timeout`, `poison_tlp`, `ecrc_err`, `unsupported_req`, `completer_abort`, `completion_timeout`, `addr` (u32 each); `index` u8; `flag` u8 (bit 0: power break, valid when `ver` > 1) |

Handling: ignore messages with a bad magic, version 0 or above 2, a type other than push, a wrong length or an error type above 2.
Log the report, count it per error type (saturating counters, exposed as `ce_count`, `ue_count` and `ue_nonfatal_count` attributes),
and on an uncorrectable (UE) error request a SoC reset (6.3).

### 13.3 Time synchronisation

Message header (8 bytes): `signature` u16 = 0x55aa at 0, reserved u16 at 2, reserved u8 at 4, `msg_type` u8 at 5, reserved u16 at
6. Message types: 0 CMD_TO_HOST, 1 SYNC_REQ, 2 ACK_TO_HOST. A time message is the header followed by `tv_sec` u64 at 8 and `tv_usec`
u64 at 16 (24 bytes).

- **Boot timesync (QAIC_TIMESYNC, 20/21, SBL, AIC100 family).** The host keeps an 8-byte receive buffer posted. On CMD_TO_HOST it
  reposts the buffer first, then replies with a 24-byte message: the received header with `msg_type` changed to SYNC_REQ, and the
  host's wall-clock (UTC) time in seconds and microseconds. ACK_TO_HOST needs no action.
- **Periodic timesync (QAIC_TIMESYNC_PERIODIC, 22/23, AMSS).** Every second (default) the host sends a SYNC_REQ carrying an offset,
  not a time: offset = host UTC in microseconds - card QTimer in microseconds (5.1), split into `tv_sec` and `tv_usec`. Only one
  message is in flight; if the previous one has not completed, skip a period. Nothing is received on channel 23.

### 13.4 Boot log (QAIC_LOGGING, channels 12/13, SBL)

The device sends text lines while the SBL runs. The host keeps 16 receive buffers of 512 bytes posted. A completed buffer, including
one that completed with an overflow status, holds one message of the reported length; strip one trailing NUL if present (AIC100 and
AIC200 differ here), store the text, and repost the buffer. Buffers that completed with any other error are dropped. The
log is exposed to user space (Linux: debugfs `bootlog`).

## 14. Interrupts

### 14.1 Vector assignment

| Vector (17-vector mode) | Single-vector mode | Source |
|---|---|---|
| 0 | 0 | MHI: BHI and state changes (INTVEC), and event ring 0 (all channel, command and EE events) |
| 1 + i, i = 0..15 | 0 (shared) | DBC i response queue went from empty to non-empty (or a forced MSI) |

There is no interrupt status or mask register for the DBCs; the host masks the MSI vector itself (or, in single-vector mode, relies on
the queue registers to see which DBC has work).

### 14.2 MHI interrupt

1. Hard part: if the MHI registers are accessible, wake any thread waiting on a BHI or state poll.
2. Threaded part: read MHISTATUS.MHISTATE and BHI_EXECENV.
   - If the state is SYS_ERR: in PBL, EDL or PTHRU report a fatal error and run the system-error handling (15.3); in RDDM do
     nothing (the MHI stack acts on RDDM only when a RAM-dump image is configured, and qaic configures none, so the host takes no
     recovery action from this interrupt); otherwise run the system-error handling.
3. Process event ring 0 (8.2).

### 14.3 DBC interrupt

Hard part, per DBC:

1. In polled mode return at once (the vector is only live because it is shared with MHI).
2. If the DBC has no owner, claim the interrupt and return.
3. Read RSPHP and RSPTP. If either reads 0xffffffff, or they are equal (queue empty), return "not mine" (in single-vector mode this
   is how the other DBCs sharing vector 0 are skipped).
4. Otherwise, in multi-vector mode disable this vector, and wake the thread.

Thread part:

1. Read RSPHP once (0xffffffff: stop).
2. Loop: if the DBC lost its owner, stop. Read RSPTP (0xffffffff: stop). If head equals tail, sleep 100 to 200 us and look again, up to
   10 times; then go to step 4.
3. Consume responses from head towards tail, at most 128 before yielding the CPU (10.7), write the new head to RSPHP, and go back to 2.
4. Re-enable the vector (multi-vector mode), then read RSPTP once more: if new responses arrived in the meantime, disable the vector
   again and go back to 2. This closes the race between the last empty check and the re-enable.

### 14.4 Polled data path

With the `datapath_polling` option the DBC vectors stay disabled. Each submission starts a worker that, while the device is ONLINE,
the DBC has an owner and submissions are in flight, reads RSPHP and RSPTP every 100 to 200 us (`datapath_poll_interval_us`); when
they differ it runs the thread part of 14.3, which reschedules the worker when it finishes. In single-vector mode the shared vector
stays enabled for MHI and the DBC handler returns at once.

## 15. Power, clocks, thermal, reset

### 15.1 Clocks and thermal

The host has no control over card clocks or power rails. The firmware reports frequencies and peak compute in the NNC status
response, and temperature threshold crossings as RAS reports (13.2). DCVS (the firmware's frequency scaling) follows the activation
state the host sets through NNC: STANDBY (0) and READY (1) scale the clocks up, DEACTIVATE (2) moves the activation to low power and
scales them down. The same enum and comments appear in Mesa's `hostNncActivateDeactivateMessages.h` and the QAic runtime's
`QNncProtocol.h`; the runtime is the user that drives it: it activates with an initial state of STANDBY (also used for its "init"
state), READY or DEACTIVATE, and later moves up to 8 activations per message with ACTIVATE_STATE_CMD (10.3.2), its program objects
defaulting to READY. The two headers disagree only on the enum's terminator (`NNC_ACTIVATION_STATE_CMD_TYPE_MAX` = 4 in Mesa, 3 in the
runtime; value 3 is `NNC_ACTIVATION_STATE_INVAL` in both). What frequencies each state selects is decided by the firmware and not
described; PERFORMANCE_INFO (10.3.2) reports the resulting clocks.

### 15.2 MHI power states

The host keeps the device in M0 while it is in use; the qaic driver has no runtime power management (its runtime get/put hooks do
nothing). The device-wake doorbell is asserted around doorbell writes the MHI stack makes from M0 transitions. STATE_CHANGE events to
M1 or M3 come only from host-initiated suspend, which qaic does not use; system suspend instead powers MHI down (15.5).

### 15.3 System error (SYS_ERR) and fatal errors

When MHISTATUS reports SYS_ERR (seen in the MHI interrupt or a STATE_CHANGE event):

1. Tell the qaic layer: it marks the device OFFLINE, sends an OFFLINE uevent, wakes every control and data-path waiter (they fail
   with "no device"), tears down any SSR state, and releases every DBC (wakes its waiters, frees the queue memory, clears the owner,
   detaches the slices of every BO bound to it, and marks it free for the next activate).
2. MHI stops all channels and, if the state is SYS_ERR or the environment is not PBL/SBL, sets MHICTRL.RESET, polls until it clears,
   and writes BHI_INTVEC = 0 again.
3. Reset the command and event rings to empty.
4. If the device is in PBL, go to firmware load (7.4); otherwise wait for READY (7.5). The device then boots again and the control
   channel probe runs again (7.8).

A "fatal error" notification (SYS_ERR seen while in PBL/EDL/PTHRU) is only logged by qaic.

### 15.4 Subsystem restart (QAIC_SSR, channels 6/7)

A crash of the NSP workload behind one DBC can be recovered without resetting the card. Messages start with a 12-byte header
`cmd` u32, `len` u32, `dbc_id` u32.

| cmd | Name | Direction | Layout after the header |
|---|---|---|---|
| 0x001 | DEBUG_TRANSFER_INFO | D2H | `resv` u32, `tbl_addr` u64, `tbl_len` u64 (32 bytes total) |
| 0x002 | DEBUG_TRANSFER_INFO_RSP | H2D | `ret` u32: 0 ACK (host ready to download), 1 NACK |
| 0x004 | MEMORY_READ | H2D | `resv` u32, `addr` u64, `len` u64 |
| 0x008 | MEMORY_READ_RSP | D2H | `resv` u32, then data (`len` in the header includes the 16-byte prefix) |
| 0x010 | DEBUG_TRANSFER_DONE | H2D | `resv` u32 |
| 0x020 | DEBUG_TRANSFER_DONE_RSP | D2H | `ret` u32 (0 success) |
| 0x100 | SSR_EVENT | D2H | `event` u32 |
| 0x200 | SSR_EVENT_RSP | H2D | `event` u32 (echo, or NACK) |

Event values: 0x01 NACK, 0x02 BEFORE_SHUTDOWN, 0x04 AFTER_SHUTDOWN, 0x08 BEFORE_POWER_UP, 0x10 AFTER_POWER_UP.

Per-DBC states (also reported to user space): 0 IDLE, 1 ASSIGNED, 2 BEFORE_SHUTDOWN, 3 AFTER_SHUTDOWN, 4 BEFORE_POWER_UP,
5 AFTER_POWER_UP.

Host algorithm (one 32-byte receive buffer on channel 7, reposted after each message unless a dump is in progress):

1. Drop messages whose `len` > 32 or `dbc_id` >= 16.
2. **SSR_EVENT**:
   - BEFORE_SHUTDOWN: set the DBC state, mark it as the DBC under SSR (data-path calls on it fail with a pipe error), and release the
     DBC (wake its waiters, free its queue memory, clear the owner, detach the slices of its BOs).
   - AFTER_SHUTDOWN, BEFORE_POWER_UP: set the DBC state.
   - AFTER_POWER_UP: if a crash dump for this DBC is still downloading, abandon it and answer NACK; otherwise set the state.
   - Always answer SSR_EVENT_RSP with the event (or NACK). After a non-NACK AFTER_POWER_UP, leave SSR mode and set the DBC IDLE.
3. **DEBUG_TRANSFER_INFO** (a crash dump is offered): answer NACK unless the DBC is in BEFORE_POWER_UP, `tbl_len` is nonzero and a
   multiple of 64, and the host could allocate its buffers; otherwise ACK. On ACK, stop reposting the 32-byte buffer and post one
   large receive buffer for MEMORY_READ_RSP instead (Linux: 64 KiB minus its own bookkeeping); read the table with MEMORY_READ
   requests whose `len` is at most that buffer size minus the 16-byte response prefix, then read every region the table lists in
   table order, each in chunks of the same limit. Every MEMORY_READ carries the DBC under SSR in its header (`len` = 32). Table
   entries are 64 bytes: `save_perf` u64, `mem_base` u64, `len` u64, `desc` char[20], `filename` char[20]; an entry with `len` 0
   is invalid and aborts the dump. Each MEMORY_READ_RSP must carry the DBC under SSR, the right command and a length within the
   buffer; anything else aborts the dump and resets the SoC.
4. When all data is read send DEBUG_TRANSFER_DONE (header `len` = 16) and repost the 32-byte receive buffer; on
   DEBUG_TRANSFER_DONE_RSP with `ret` 0 publish the dump, with a nonzero `ret` discard it.

The Linux crash-dump file (a host convention) is a 32-byte header `magic` u64 = 0x1234567890abcdef, `version` u64 = 1, `size` u64
(whole file), `tbl_len` u64; then the device's table as received; then the regions in table order.

### 15.5 Suspend and resume

- Suspend: refuse (busy) if any assigned DBC has submissions in flight or the device is not ONLINE. Stop the periodic timesync timer,
  then do the reset-prepare path (OFFLINE uevent, clean local state, MHI power-down), save PCI state, disable the device and enter D3hot.
- Resume: enter D0, restore PCI state, enable the device and bus mastering, and power MHI up again (7.3); the card boots from
  scratch as after a reset.

### 15.6 Reset paths

| Trigger | Action |
|---|---|
| PCI error (AER) | Request a reset of the link (the error handler always answers "need reset") |
| Before a PCI reset | OFFLINE uevent, wake waiters, MHI power-down (set RESET, wait, rewrite INTVEC, wait for READY unless in PBL, empty the rings), clean local state |
| After a PCI reset | MHI power-up (7.3) |
| RAS uncorrectable error | SoC reset (6.3) |
| SSR dump failure | SoC reset |
| Card found in SBL at probe | SoC reset and retry (7.9) |

There is no Function Level Reset. Removing the driver powers MHI down and frees everything; at module unload the kernel keeps the
link-up assumption so it can still reach the device.

### 15.7 SR-IOV (AIC200)

Enabling virtual functions requires the physical function to be ONLINE ("no device" if OFFLINE, "busy" if still booting). The VF
(0xa111) has its own MHI with the reduced channel set (8.1) and no boot images.

## 16. Quirks and workarounds

### 16.1 SOC_HW_VERSION reads (AIC100 family and others using the qaic MHI controller)

Register 0x224 in the MHI BAR can hold an uninitialised value, including 0xffffffff, which would look like a link failure. Never read it;
when the MHI stack asks for it, return 0x60110200.

### 16.2 Card left in SBL

A host reboot can leave the card in SBL, where power-up fails. Detect it (power-up I/O error with EXECENV = SBL) and recover with a
SoC reset (7.9).

### 16.3 Response status ignored

DBC response `status` values other than 0 are only logged by the Linux driver; the buffer still completes successfully. A new driver
should report the failure to the waiter.

### 16.4 Single MSI

If only one MSI vector is available the device must be allowed to discover it itself; the host then shares vector 0 between MHI and
all DBCs and must not disable it in the DBC handler. Because the shared vector is never masked, requests with force MSI (`cmd`
bit 7) would raise an interrupt per response and defeat the host's interrupt-storm mitigation (14.3); do not set force MSI in
single-vector mode.

### 16.5 Partial execute of a no-data slice

For a slice sent with zero bytes, the element written takes its `cmd` from the slice's first request with the direction cleared
(Linux `qaic_data.c`: the replacement `cmd` is request `n`'s, and `n` is 0 when nothing is sent). For a slice with several requests
that first request has no "generate completion" bit (only the last has it, 10.6 step 5), and the bridge writes a response only for
requests with that bit (kernel documentation of `cmd` bit 4). Together these mean the zero-byte element produces no response and
the BO never completes; its WAIT times out. This is a consequence of two documented facts, not an observed failure (hardware test
list in 19). A new driver should take `cmd` from the slice's last request with bits 1:0 cleared, which keeps "generate completion".

### 16.6 Sahara transfer size

The older AIC100 SBL expects each READ_DATA answer as a single MHI transfer and limits requests to 0x80000 bytes; the newer AIC200 XBL
expects a stream of complete transfers of at most 0xffff bytes each (Linux `sahara.c` selects the mode per family; it is the only
source). What a boot loader does with a reply in the other mode is documented nowhere; treat the mode as fixed by the family and
never mix them (the experiment that would settle it is in the hardware test list in 19).

### 16.7 Control receive buffer loss

If the request cannot be queued after the response buffer was posted, that receive buffer stays posted. The Linux driver remembers
this and does not post another for the next request, so responses stay matched to buffers.

### 16.8 Fence bits on a disabled semaphore command

The kernel may add the fence flag to semaphore 0 even when the user left semaphore 0 as NOP (enable bit 0). Whether the device
honours a fence on a disabled command is not stated by any source (19). The QAic runtime's own request encoder sets the enable bit
on every semaphore command that comes from metadata and leaves unused slots all zero, so it never produces a fence on a disabled
command (on the mainline kernel its commands are re-encoded by the kernel, 10.6). A new driver that needs a fence without a semaphore
operation can avoid the question: use an enabled command with opcode NOP (enable 1, command 0) and the fence bit,
which the hardware description allows (bit 31 enables the command, command value 0 is a NOP; `aic100.rst`); note that Linux cannot encode
that combination, because it derives the enable bit from a nonzero command.

## 17. Kernel-to-user interface

The Linux driver registers an accel device (`/dev/accel/accelN`). Ioctl numbers are DRM_COMMAND_BASE + nr. Every structure is
little-endian with natural alignment; `pad` fields must be 0.

| nr | Name | Direction | Argument |
|---|---|---|---|
| 0x00 | MANAGE | read/write | `qaic_manage_msg` |
| 0x01 | CREATE_BO | read/write | `qaic_create_bo` |
| 0x02 | MMAP_BO | read/write | `qaic_mmap_bo` |
| 0x03 | ATTACH_SLICE_BO | write | `qaic_attach_slice` |
| 0x04 | EXECUTE_BO | write | `qaic_execute` |
| 0x05 | PARTIAL_EXECUTE_BO | write | `qaic_execute` (entries are `qaic_partial_execute_entry`) |
| 0x06 | WAIT_BO | write | `qaic_wait` |
| 0x07 | PERF_STATS_BO | read/write | `qaic_perf_stats` |
| 0x08 | DETACH_SLICE_BO | write | `qaic_detach_slice` |

Structures:

| Structure | Layout |
|---|---|
| `qaic_manage_msg` | `len` u32 (bytes of transactions, at most 4096), `count` u32 (transactions, nonzero), `data` u64 (user pointer). On return both are updated to the response |
| `qaic_create_bo` | `size` u64 in, `handle` u32 out, `pad` u32 |
| `qaic_mmap_bo` | `handle` u32 in, `pad` u32, `offset` u64 out (fake offset for mmap) |
| `qaic_sem` (8 bytes) | `val` u16 (12 bits used), `index` u8 (0..31), `presync` u8 (0/1), `cmd` u8 (0..6), `flags` u8 (1 outbound fence, 2 inbound fence), `pad` u16 |
| `qaic_attach_slice_entry` (64 bytes) | `size` u64, `sem0` .. `sem3` (`qaic_sem` each), `dev_addr` u64, `db_addr` u64, `db_data` u32, `db_len` u32 (0, 8, 16, 32), `offset` u64 |
| `qaic_attach_slice_hdr` | `count` u32 (slices), `dbc_id` u32, `handle` u32, `dir` u32 (1 to device, 2 from device), `size` u64 (deprecated) |
| `qaic_attach_slice` | `hdr`, `data` u64 (pointer to `count` entries) |
| `qaic_execute_entry` | `handle` u32, `dir` u32 |
| `qaic_partial_execute_entry` | `handle` u32, `dir` u32, `resize` u64 (bytes to send; 0 = none) |
| `qaic_execute_hdr` | `count` u32, `dbc_id` u32 |
| `qaic_execute` | `hdr`, `data` u64 (pointer to entries) |
| `qaic_wait` | `handle` u32, `timeout` u32 (ms; 0 = default 5000), `dbc_id` u32, `pad` u32 |
| `qaic_perf_stats_hdr` | `count` u16, `pad` u16, `dbc_id` u32 |
| `qaic_perf_stats` | `hdr`, `data` u64 (pointer to entries) |
| `qaic_perf_stats_entry` | `handle` u32 in, `queue_level_before` u32 (queue level before the submission), `num_queue_element` u32 (requests submitted), `submit_latency_us` u32 (ioctl entry to queueing), `device_latency_us` u32 (queueing to completion), `pad` u32 |
| `qaic_detach_slice` | `handle` u32, `pad` u32 |

Manage transactions for user space: see 10.2.5 (types 1, 5, 7, 10, 12 in; 3, 8, 14 out).

Rules and errors:

- Every ioctl, including BO creation and mapping, requires the device to be ONLINE ("no device" otherwise). Opening the device node
  also requires ONLINE. Each open gets a process handle from a global allocator that starts at 0, so the first client can carry
  the same `handle` value (0) that the driver uses for its own requests.
- MANAGE: `len` at most 4096, `count` nonzero and at most 512 (4096 / 8); every transaction `len` at least 8 and inside the message;
  the transaction lengths must add up exactly to `len`; unknown user transaction types are refused. Device status failures
  ("cancelled": nonzero activate, status or deactivate status) still copy the decoded response back to the caller. In the
  response, `count` is the device's transaction count, which includes DEACTIVATE_FROM_DEV transactions that are consumed by the
  driver and not copied out.
- ATTACH_SLICE: `count` nonzero, `dir` 1 or 2, `data` nonzero, `dbc_id` < 16, the DBC owned by the caller, the BO not already sliced,
  every entry valid (10.6), and the BO's total request count not above the queue size ("no space"). A DBC under SSR gives a pipe
  error.
- EXECUTE / PARTIAL_EXECUTE: `count` nonzero; the DBC owned by the caller (permission error otherwise); every BO sliced, bound to this
  DBC and not already queued; `resize` not above the BO size; "try again" if the queue is full.
- WAIT: the BO sliced and bound to this DBC; returns a timeout error, a permission error if the DBC lost its owner (for example a
  reset), or a pipe error if the DBC entered SSR.
- DETACH_SLICE: "busy" while the BO is queued.
- MMAP of an imported BO is refused. BOs can be exported and imported through PRIME.
- Closing the file sends TERMINATE (10.2.9).

Qualcomm's downstream uAPI (the header shipped in the QAic runtime) differs from mainline in these points, which matter when
running the vendor runtime:

| Item | Mainline Linux | Downstream (QAic runtime `qaic_accel.h`) |
|---|---|---|
| ioctl 0x08 | DETACH_SLICE_BO | PART_DEV (`qaic_part_dev`, 10.3.3); there is no detach ioctl |
| Fence flags in `qaic_sem.flags` | INSYNCFENCE 2, OUTSYNCFENCE 1 | INSYNCFENCE 1, OUTSYNCFENCE 2 (10.4) |
| DMA transfer transaction, word after `tag` | `pad` | `count` (number of address/size pairs) |
| `qaic_attach_slice_hdr.size` | deprecated, ignored | total BO length; must equal the created size, or not exceed the size of an imported dma-buf |
| Semaphore and transaction constants | `#define`s | enums of the same values (except the fence flags) |

Other user-visible items in Linux: uevents ONLINE and OFFLINE on the accel device, and CHANGE with `DBC_ID=<n>` and `DBC_STATE=<s>`
on every DBC state change; per-DBC state files `dbc<N>_state`; RAS counters `ce_count`, `ue_count`, `ue_nonfatal_count`; debugfs
`bootlog` and per-DBC `fifo_size` (queue size) and `queued` (current queue level). Module options: `datapath_polling`,
`wait_exec_default_timeout_ms`, `datapath_poll_interval_us`, `mhi_timeout_ms`, `control_resp_timeout_s`, `timesync_delay_ms`.

## 18. Implementation checklist

1. **PCI.** Match the IDs, check BARs, map MHI and DBC BARs, 64-bit DMA, MSI with 17 or 1 vectors. Test: probe on QEMU without a
   device fails cleanly; on hardware the BAR checks pass and MHIREGLEN/MHIVER read sensibly (not 0xffffffff).
2. **MHI core.** Context arrays, event ring, command ring, MMIO programming, READY and M0, event processing, STATE_CHANGE and
   EE handling, doorbells with the high-then-low order. Test: the device reaches M0 and reports its execution environment.
3. **BHI.** Load `sbl.bin` in PBL (BHIe for AIC200). Test: BHI_STATUS reports success and an EE event to SBL follows.
4. **Channels.** START command flow and transfer rings. Then Sahara (non-streaming for AIC100) with the image table, the boot log
   and boot timesync. Test: every READ_DATA is served, END_OF_IMAGE status 0 and DONE are exchanged, the boot log shows the SBL
   messages, and an EE event to AMSS arrives.
5. **Control channel.** Message header, CRC, sequence matching, STATUS version check (5.x), CRC mode switch. Test: the version check
   passes and the device goes ONLINE.
6. **SBL recovery and SYS_ERR.** SoC reset, polling for PBL, re-boot; SYS_ERR teardown and re-boot. Test: reboot the host without
   resetting the card; trigger a SoC reset and watch the card come back.
7. **NNC passthrough and DMA transfers.** Passthrough encoding, page pinning, pair encoding, continuation, abort. Test: STATUS
   command; LOAD_ELF of an image larger than one message's pair capacity exercises DMA_XFER_CONT.
8. **Activate and DBCs.** Queue allocation, activate/deactivate transactions, orphaned deactivate, terminate on close. Test: activate a
   network, check REQHP/REQTP/RSPHP/RSPTP read 0 and the DBC is assigned; close the process and see the DBC return to IDLE.
9. **Data path.** BOs, slicing (10.6), submission and partial submission (10.7), DBC interrupts in both MSI modes and polling,
   wait. Test: a host-to-card then card-to-host round trip of a multi-segment BO returns the same bytes; partial transfers of 0, 1,
   segment-boundary and full sizes.
10. **Semaphores and doorbells.** Test with a network that waits on a doorbell: presync waits hold the DMA, postsync INIT resets
    counters, the doorbell wakes the NSP.
11. **Services.** RAS reports, periodic timesync, SSR events and crash dumps, Sahara memory dumps. Test: RAS counters, an SSR on one
    DBC leaves the others running.
12. **Power.** Suspend refusal while busy; suspend and resume with a full re-boot.
13. **Vendor networks.** Parse a QPC and the network ELF's metadata (11.6, [CloudAi100.Metadata.md](CloudAi100.Metadata.md)), build
    DBC requests from the metadata DMA list with card addresses per 9.5, activate in STANDBY and switch to READY with
    ACTIVATE_STATE_CMD. Test: a network compiled by Qualcomm's compiler gives the same outputs as under the QAic runtime on the same
    card.
14. **Optional protocols.** Long-running commands (10.3.1, test with DELAYED_STATUS), resource groups and partitions (10.3.3), RDDM
    (8.6). Test: DELAYED_STATUS with a delay above the control timeout completes; a resource group's partition ID validates and a
    client tagged with it sees only the group's resources in RESOURCE_INFO.

## 19. Open gaps

Searched for every entry below: Mesa and Linux (including the MHI endpoint stack, the generic MHI PCI driver and the qaic
documentation of older kernels), Qualcomm's open user-mode runtime (all of `lib/`, `utils/`, `inc/`), the linux-firmware images'
headers, the kernel.org qaic documentation of every release, and the other reference trees (none of the GPU trees, KGSL, Adreno or
vendor display drivers touch this device). The entries fall into three groups.

### No public source

- **DBC response status codes** other than 0: neither Linux, Mesa nor the runtime decodes them. A driver must treat every nonzero
  value as a failure (16.3). To learn them: provoke failures (a `dev_addr` outside every reported region, a length that runs past an
  MCID window, a doorbell address of the wrong alignment) and record the 16-bit status of each response.
- **Fence scope across channels.** Fences wait for earlier transfers in the queue (10.4); whether they also wait for another DBC's
  transfers is not stated. Experiment: with two activations on two DBCs, start a large inbound transfer on DBC A, then submit on DBC
  B a request whose semaphore command carries the inbound fence; if B's completion waits for A's, the fence is bridge-wide.
- **Long-running command matching** (10.3.1): whether the final response carries the original request's sequence number or the
  last PROGRESS_CHECK's. Experiment: send DELAYED_STATUS_REQ with a delay of, say, 70 s, answer with PROGRESS_CHECK every 10 s, and
  record the sequence numbers of every reply.
- **LOOPBACK, DIAG, QDSS, TELEMETRY and DEBUG channels.** No source describes their messages beyond their purpose (13.1); IPCR carries
  QRTR, and the QRTR services this card offers are not listed anywhere. To list them: bring the IPCR channel up with the Linux QRTR
  transport and do a QRTR name-service lookup.
- **NNC commands the QAic runtime does not use**: VC reservations, device configuration, attestation, decryption (LOAD_ELF with
  decryption parameters), multi-queue (MQ, MQTH) activation and the rest. Their layouts are in the companion; their semantics are
  only what the field comments say.
- **AIC200** beyond BARs, channel sets, BHIe, streaming Sahara and the image table; no AIC200 firmware is published. **AIC080** is
  taken to be AIC100 with fewer NSPs and lower clocks, as the kernel documentation states.
- **HMX** (the Hexagon matrix extension): no public instruction documentation; the Hexagon and HVX manuals do not cover it. A host
  driver does not need it (networks arrive compiled), but a compiler that targets HMX would.

### Not needed by a driver

Hardware or firmware internals that no driver in any source uses; a host driver is complete without them.

- **BAR4.** 64 KiB by default, size varies with the card's configuration; the kernel documentation says it has no purpose. No driver
  maps it; the QAic runtime only records its bus address (with BAR2's) in its PCI information (`QOsal.cpp`, `QAicRuntimeTypes.h`).
- **Activate `options` bit 16.** Linux says only that the device gives the bit a meaning; Mesa and the QAic runtime always pass 0,
  and a driver should too.
- **Linked-list transfers** (request `cmd` bit 3 = 0): the request's source address then points at a list whose entry format no
  source gives. The QAic runtime names the mode and never uses it; every driver uses bulk transfers.
- **Force MSI** (`cmd` bit 7): honoured only if the QSM configures the bridge to look at it, and no source says whether it does.
  Drivers do not set it (16.4).
- **Fence on a disabled semaphore command** (16.8): a driver avoids the question by putting the fence on an enabled NOP command.
- **MHIREGLEN, MHIVER and DEBUGOFF values, the debug block, and how many BHI_MSMHWID words are valid**: the Linux MHI stack uses a
  fixed 4 KiB register length and never reads the others on these parts.
- **Hash-segment header word names** (8.3.1): the card's boot ROM and SBL verify the images; the names are in Qualcomm's
  secure-boot documentation, which is not public.
- **Absolute card memory map.** Only base-relative addresses are known (9.5); the bases the activate response returns are all a host
  driver uses.
- **DCVS frequencies** per activation state (15.1) are firmware policy; PERFORMANCE_INFO reports the result.

### Needs a hardware test

The behaviour below is documented (or follows from documented facts); only a run on a card confirms it. Nothing in this document
was checked on hardware; the bring-up checklist (18) is the general test plan.

- **Partial execute of a no-data slice** in a multi-request slice (16.5): documented consequence is no response and a WAIT timeout
  under Linux's algorithm. Test: slice a BO into one slice of three or more segments, PARTIAL_EXECUTE with `resize` 0, WAIT with a
  short timeout; then repeat with the fixed algorithm and expect completion.
- **Sahara transfer mode** (16.6): documented expectations are one chained transfer per READ_DATA on AIC100 and a stream of
  complete transfers on AIC200. Test: on an AIC100 answer one READ_DATA in streaming form and watch whether the SBL retries, sends
  RESET, or stops (boot log, 13.4).
- **Booting with only the published images** (8.3.1): linux-firmware lacks `fw4.bin`, `fw6.bin`, `fw8.bin`. Test: boot with the
  published set and log which image IDs the SBL asks for and whether the EE event to AMSS arrives.
- **Semaphore virtualisation** (3, 10.4): documented as virtual numbers translated by the GSM. Test: activate two networks that
  both use virtual semaphore 0 on two DBCs; an INIT of semaphore 0 to 5 on one followed by a WAIT_EQUAL 5 presync on the other must
  not complete.
- **Fence flag values** (10.4): Linux and the downstream header disagree on the uAPI values; the bit positions agree. Test: with the
  mainline uAPI, a request with `flags` = 2 must wait for an earlier large inbound transfer, and with `flags` = 1 must not.
- **SOC_HW_VERSION** (5.1, 16.1): the documented layout decodes 0x60110200 as family 6, device 0x011, version 2.0. Test: read
  0x224 repeatedly on a card in AMSS (accepting 0xffffffff as possible) and compare with the hash-segment word 0x6011 of the images.
- **RDDM** (8.6): documented for MHI devices in general; qaic never enables it. Test: program a receive vector before power-up,
  force SYS_ERR in AMSS, and see whether the execution environment becomes RDDM and BHIE_RXVECSTATUS reports completion.
