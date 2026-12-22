# NVIDIA Tegra: Tegra234 and Tegra264 display (nvdisplay through the DCE)

Companion to [Tegra.md](Tegra.md), whose section 12 covers the display controllers that the mainline Tegra DRM driver drives
(Tegra20 to Tegra194). From Tegra234 (Orin) on, the display engine is the same NVDisplay core as on the discrete GPUs, and
the mainline driver no longer drives it. NVIDIA drives it with its open GPU kernel module ("OpenRM") and `nvidia-modeset`,
split between the CPU and a Cortex-R5 microcontroller in the SoC, the **Display Controller Engine (DCE)**, which runs the part
of the resource manager that touches the hardware. This file describes that split, the CPU-to-DCE protocol, the SoC
resources, and what differs from the discrete-GPU display of [DisplayEvo.md](DisplayEvo.md), which holds the display classes,
methods and registers themselves. The DCE registers are in [Tegra.IntegratedGpuRegisters.md](Tegra.IntegratedGpuRegisters.md)
section 6.

## 1. Sources

| Source | Revision | Used for |
|---|---|---|
| NVIDIA/open-gpu-kernel-modules | 620.85.02, commit f6913565 (2026-12-01) | the CPU side: `kernel-open/nvidia/nv-platform.c`, `nv-platform-pm.c`, `nv-clk.c`, `nv-imp.c`, `nv-ipc-soc.c`, `kernel-open/common/inc/nv.h`; RM `src/nvidia/src/kernel/gpu/dce_client/dce_client.c` and `dce_client_rpc.c`, `src/nvidia/inc/kernel/vgpu/rpc_global_enums.h`, the T234D/T264D chip and HAL tables, `src/nvidia/arch/nvalloc/unix/src/os.c`; `src/nvidia-modeset/src/nvkms*.c` |
| OE4T/linux-nv-oot (NVIDIA's out-of-tree L4T drivers) | branch l4t/l4t-r38.4, commit 33227347 (2025-12-10) | the DCE driver `drivers/platform/tegra/dce/` (`dce-bootstrap.c`, `dce-admin.c`, `dce-ipc.c`, `dce-ipc-signal.c`, `dce-mailbox.c`, `dce-client-ipc.c`, `dce-ast.c`, `dce-reset.c`, `dce-module.c`), its interface headers `drivers/platform/tegra/dce/include/interface/*.h` and `include/linux/platform/tegra/dce/dce-client-ipc.h` |
| OE4T/t23x-public-dts | commit 652190df (2025-12-04) | Tegra234 `display@13800000` and `dce@d800000` (`nv-soc/tegra234-soc-display-overlay.dtsi`) |
| OE4T/t264-public-dts | l4t/l4t-r38.2.1, commit 33278109 (2025-08-08) | Tegra264 `display@8808c00000` and `dce@8808000000` |
| torvalds/linux | the reference tree of Tegra.md | the IVC queue format (`drivers/firmware/tegra/ivc.c`), the BPMP ABI |

The published display headers for these chips (`src/common/inc/swref/published/disp/v04_02/dev_disp.h` and `v05_01`) define
only the NV_PDISP range; the register-level description is the discrete one in
[DisplayEvo.Registers.md](DisplayEvo.Registers.md).

## 2. Architecture

```
 user space (Xorg / Wayland, nvidia-drm)
        |
  nvidia-modeset (NVKMS)   -- the same EVO/NVDisplay code as for discrete GPUs, "SOC display" mode
        |
  OpenRM on the CPU, KERNEL_ONLY "GPU" T234D / T238D / T264D
        |   RPCs (RM alloc, control, free, dup) and events
  DCE driver (nv-oot)  --- IVC queues in shared DRAM + HSP mailboxes ---
        |
  DCE: Cortex-R5 running the physical display RM (programs NV_PDISP, the SORs, DPAUX, clocks)
```

1. The CPU-side RM is a client-only RM: every object allocation and control call that needs the hardware is forwarded to the
   DCE as an RPC (section 6). The RPC format is the one of the GSP ([GspRm.md](GspRm.md) section 10.2), carried over IVC
   instead of the GSP's message queues.
2. NVKMS sees a GPU whose ID info has the SOC flag; it then follows the SOC display rules of section 9.
3. The CPU still maps the display register aperture (section 3.3) and handles some interrupts itself (section 7).

## 3. SoC resources

### 3.1 Tegra234 (`display@13800000`)

| Property | Value |
|---|---|
| compatible | `nvidia,tegra234-display` |
| `reg` "nvdisplay" | 0x13800000, size 0xEFFFF |
| `reg` "dpaux0" | 0x155C0000, size 0xFFFF |
| `reg` "hdacodec" | 0x0242C000, size 0x1000 |
| `reg` "mipical" | 0x03990000, size 0x10000 |
| interrupts | "nvdisplay" SPI 416, "dpaux0" SPI 419, "hdacodec" SPI 61 |
| `nvidia,num-dpaux-instance` | 1 |
| power domain | TEGRA234_POWER_DOMAIN_DISP |
| resets | "nvdisplay_reset" (NVDISPLAY), "dpaux0_reset" (DPAUX), "dsi_core_reset" (DSI_CORE), "mipi_cal_reset" (MIPI_CAL) |
| interconnects | "dma-mem" (NVDISPLAYR), "read-1" (NVDISPLAYR1) |
| iommus | ISO SMMU, stream id TEGRA234_SID_ISO_NVDISPLAY; the node is `non-coherent` |
| child `nvdisplay-niso` | compatible `nvidia,tegra234-display-niso`, NISO SMMU stream id TEGRA234_SID_NVDISPLAY, `dma-coherent` |
| `memory-region` | `fb0_reserved`, a `framebuffer` reserved-memory node (no-map, `iommu-addresses` pointing at the display) that the boot loader fills with the console frame buffer |
| `nvidia,disp-sw-soc-chip-id` | 0x2350 |
| `hdcp_enabled` | present |
| clocks | 63 BPMP clocks: nvdisplayhub, nvdisplay_disp, nvdisplay_p0/p1, dpaux0, fuse, DSIPLL (vco, clkoutpn, clkouta), SPPLL0 (vco, clkoutpn, clkouta, clkoutb, div10, div25, div27), SPPLL1 (vco, clkoutpn, div27), vpll0_ref, vpll0, vpll1, nvdisplay_p0_ref, rg0, rg1, disppll, disphubpll, dsi_lp, dsi_core, dsi_pixel, pre_sor0/1, dp_link_ref, sor_linka_input, sor_linka_afifo, sor_linka_afifo_m, rg0_m, rg1_m, sor0_m, sor1_m, pllhub, sor0, sor1, sor_pad_input, pre_sf0, sf0, sf1, dsi_pad_input, pre_sor0/1_ref, sor0/1_ref_pll, sor0/1_ref, osc, dsc, maud, aza_2xbit, aza_bit, mipi_cal, uart_fst_mipi_cal, sor0_div (each name ends in `_clk`) |

DCE (`dce@d800000`): compatible `nvidia,tegra234-dce`; `reg` 0x0D800000, size 0x800000; interrupts "wdt-remote" SPI 376 and
"dce-sm0" SPI 377; NISO SMMU stream id TEGRA234_SID_DCE.

### 3.2 Tegra264 (`display@8808c00000`)

| Property | Value |
|---|---|
| compatible | `nvidia,tegra264-display` |
| `reg` "nvdisplay" | 0x88_08C00000, size 0x1FFFFF |
| `reg` "dpaux0" | 0x88_09680000, size 0x7FFFF: one aperture for all four DPAUX instances |
| `reg` "hdacodec" | 0x88_09101000, size 0xFFF |
| `reg` "mipical" | 0x81_89840000, size 0xFFFF |
| `reg` "vdisp" | 0x88_08D00000, size 0x10000 |
| interrupts | nvdisplay SPI 256, dpaux0-3 SPI 247-250, hdacodec SPI 252, vdisp SPI 257 |
| `nvidia,num-dpaux-instance` | 4 |
| power domain | TEGRA264_POWER_DOMAIN_DISP; `nvidia,bpmp` phandle |
| resets | "dpaux0_reset", "hdacodec_reset" |
| interconnects | DISPR as "read-1" |
| iommus | stream id 0x900 (ISO); `nvdisplay-niso` child 0x901, `dma-coherent` |
| `nvidia,disp-sw-soc-chip-id` | 0x2650 |
| clocks | about 100 BPMP clocks (the Tegra234 set extended for four SORs and four DPAUX) |

DCE (`dce@8808000000`): compatible `nvidia,tegra264-dce`; `reg` 0x88_08000000, size 0x800000; one interrupt, SPI 238, with
four names "dce-smb-0" to "dce-smb-3" (the device tree lists one specifier for four names; the DCE driver takes interrupts by
count); stream id TEGRA_SID_DCE on SMMU3; an optional `sha-carveout` child (disabled); `status = "disabled"` in the SoC file. The
DCE driver also accepts `nvidia,tegra256-dce` (firmware `display-t256-dce.bin`). For Tegra264 the driver's platform data has no
firmware name and marks the backdoor-boot data invalid (`dce-module.c`): the CPU cannot load the Tegra264 DCE firmware, which
must already be running.

No driver read here uses the "vdisp" resource or interrupt (searched: `kernel-open/nvidia/*.c`); see section 13.

### 3.3 Register aperture

The "nvdisplay" resource is the NV_PDISP block of the discrete GPU's BAR0 (0x610000-0x6F1FFF), mapped at the resource's
base: RM subtracts 0x610000 from a discrete BAR0 display offset to get the offset in the Tegra aperture. The register layout is
therefore the one in [DisplayEvo.Registers.md](DisplayEvo.Registers.md) for the IP version of section 4. The display fuse
NV_FUSE_STATUS_OPT_DISPLAY (published T234 `dev_fuse.h`, BAR0 0x820C04, bit 0 DATA; 0 = ENABLE) is not reachable through
this aperture; on Tegra the DCE reads it.

## 4. Identification and HAL

1. Read `nvidia,disp-sw-soc-chip-id`. The HAL id ("hidrev") is (bits 15:8 << 4) | bits 7:4: 0x2350 → 0x235, 0x2650 → 0x265.
2. Select the chip:

| hidrev | RM chip | Display IP | Display classes (core, window, window immediate, cursor, caps, SF user, ...) |
|---|---|---|---|
| 0x235 | T234D (Tegra234) | v04_02 | NVC670 (display), C671 (SF user), C673 (caps), C67A (cursor), C67B (window immediate), C67D (core channel), C67E (window channel) |
| 0x23B | T238D | v04_03 | as T234D |
| 0x265 | T264D (Tegra264) | v05_01 (shared with the GB10B/GB10C discrete-style parts) | NVC970, C971, C973, C97A, C97B, C97D, C97E |

   PMC_BOOT_42 is not used (its architecture and implementation read 0 on these chips). When the chip id is 0x23 and the major
   revision reads 0xA (the Tegra234 functional model), RM treats the major revision as 4 (`gpu_mgr.c`).
3. Classes common to all three: GF100_HDACODEC, IO_VASPACE_A, NV04_DISPLAY_COMMON, NV04_SOFTWARE_TEST, NV50_DEFERRED_API,
   NVC372_DISPLAY_SW and the syncpoint memory class NV01_MEMORY_SYNCPOINT (no engine). T234D and T238D also have NVC77F (the
   any-channel class); T264D does not.

The methods of each class are in [DisplayEvo.MethodsNvDisplay.md](DisplayEvo.MethodsNvDisplay.md) (classes C67x and C97x).

## 5. The Display Controller Engine (DCE)

### 5.1 Hardware the CPU uses

The DCE aperture holds the R5's private registers and an HSP (hardware synchronization primitives) block:

Tegra264 has two HSP blocks in the DCE aperture, HSP 0 at 0x100000 and HSP 1 at 0x200000 (HSP 1 has the same layout,
0x100000 higher); the driver uses HSP 0 (`hsp_id` 0 in every platform data, `dce-module.c`). The Tegra264 column
gives HSP 0.

| Block | Tegra234 offset | Tegra264 offset | Content |
|---|---|---|---|
| HSP interrupt enables IE0-IE7 | 0x150100 + 4i | 0x100100 + 4i | one per interrupt output; CPU uses IE(1) |
| HSP interrupt status IR | 0x150304 | 0x100304 | pending bits (mailbox full bits from bit 8) |
| Shared mailboxes SM0-SM7 | 0x160000 + 0x8000·i | 0x110000 + 0x8000·i | the 32-bit mailbox; +4 full interrupt enable, +8 empty interrupt enable |
| Shared semaphores SS0-SS3 | 0x1A0000 + 0x10000·i | 0x150000 + 0x10000·i | +0 state, +4 set (write 1s), +8 clear (write 1s) |
| AST (address space translator) | 0x40000 | | maps the R5's view of DRAM; used only when the CPU loads the firmware |
| EVP reset address | +0x20 of the EVP block | | R5 reset vector |
| PM R5_CTRL | 0x1F0040 | | FWLOADDONE field |

Complete field lists: Tegra.IntegratedGpuRegisters.md sections 6.1-6.5.

### 5.2 Boot status semaphore (SS0)

The firmware reports its progress in shared semaphore 0:

| Bit | Meaning |
|---|---|
| 31 | boot interrupt requested (the CPU sets it to ask for a READY interrupt) |
| 30 | wait for debugger |
| 29 | resuming from SC7 |
| 15 | TCM copy done |
| 14 | hardware init done |
| 13 | MPU init done |
| 12 | cache init done |
| 11 | R5 init done |
| 10 | driver init done |
| 9 | main started |
| 8 | task init started |
| 7 | task init done |
| 1 | halted |
| 0 | boot complete |

### 5.3 Mailboxes

| Mailbox | Use |
|---|---|
| 0 | from the DCE, RM channel |
| 1 | to the DCE, RM channel |
| 2 | from the DCE, RM event-notify channel |
| 3 | to the DCE, RM event-notify channel |
| 4 | from the DCE, admin channel |
| 5 | to the DCE, admin channel |
| 6 | boot commands (both directions) |
| 7 | interrupt word from the DCE |

**Sending** a word: check that bit 31 of the mailbox is clear (the previous word was taken), write the value with bit 31
set, and wait for the reply. For an IVC channel the value is just bit 31 (a doorbell); the message is in the queue.

**Receiving**: the CPU enables the full interrupt of each "from" mailbox and its bit in HSP IE(1). On an interrupt, for each
mailbox whose bit (mailbox number + 8) is set in IE(1) & IR, read the mailbox, write 0 to it (which releases it), and pass
the value to that mailbox's handler.

**Interrupt word** (mailbox 7, and the reply to boot commands):

| Bits | Field |
|---|---|
| 31 | pending |
| 30:27 | type: 0 interrupt, 1 boot-command reply |
| 23:0 | status. For type 0: bit 23 READY, 22 log buffer overflow, 21 log ready, 20 crash log, 19 abort, 18 SC7 entered |

### 5.4 Boot commands (mailbox 6, interface version 2)

| Bits | Field |
|---|---|
| 31 | GO (set by the sender) |
| 30:27 | command |
| 25 | HILO: 1 = the parameter is the high part |
| 24 | RDWR: 0 = read queue, 1 = write queue (for SET_ADDR) |
| 19:0 | parameter |

| Command | Code | Parameter |
|---|---|---|
| VERSION | 0 | none; reply is the boot interface version |
| SET_SID | 1 | stream id |
| CHANNEL_INIT | 2 | none: initialise the admin IVC channel |
| SET_ADDR | 3 | queue IOVA, high then low part, with RDWR |
| GET_FSIZE | 4 | none; reply is the frame size the firmware expects |
| SET_NFRAMES | 5 | number of frames |
| RESET | 6 | none |
| LOCK | 7 | none: no more boot commands accepted |
| SET_AST_LENGTH | 8 | AST window length, high (bits above 20, HILO = 1) then low |
| SET_AST_IOVA | 9 | AST window IOVA, high then low |
| SET_FSIZE | 0xA | frame size |
| (unused) | 0xB-0xF | |

Error replies have bit 23 of the status set and an error code: 1 bad command, 2 unimplemented, 3 IPC setup, 4 invalid number of
frames, 5 IPC create, 6 locked.

### 5.5 Bootstrap sequence (the CPU's DCE driver)

1. If SS0 bit 0 (boot complete) is clear: set SS0 bit 31 and wait for the READY interrupt (mailbox 7). Every wait in this
   protocol has a 10 s limit.
2. Allocate one DMA-coherent buffer for all IVC queues: the sum of the queue sizes of section 5.8, rounded up to a power of two.
3. Boot commands, each waiting for its reply: VERSION; SET_SID (the DCE's stream id); SET_AST_LENGTH high, low; SET_AST_IOVA
   high, low (the queue buffer); SET_ADDR for the admin channel's read queue (the CPU's transmit queue, RDWR = 0, high then low)
   and write queue (the CPU's receive queue, RDWR = 1); GET_FSIZE; SET_NFRAMES; SET_FSIZE; CHANNEL_INIT; LOCK.
4. Reset the admin IVC channel (section 5.8) and wait 10-50 µs.
5. Admin commands (section 5.7): VERSION; IPC_CREATE for each other channel (read IOVA = the CPU's transmit queue, write IOVA
   = its receive queue, frame size, number of frames); set up logging; RM_BOOTSTRAP.
6. The RM client may now send RPCs (section 6).

### 5.6 Loading the firmware from the CPU

On a production boot the boot loader starts the DCE and the CPU only runs section 5.5. The DCE driver can also load the
firmware itself (its debug path); the values document what the R5 expects:

1. Request `display-t234-dce.bin` (Tegra234) or `display-t256-dce.bin`; copy it into a 32 MiB DMA buffer.
2. Configure both ASTs (AST0 and AST1), region 0 of each: control (physical stream id, carve-out lock off, default-physical when
   the physical stream id is valid, decode error on a miss, not locked); stream-id control 0 and 1 (the DCE stream id, enabled
   unless the physical id is used); region mask from the firmware size; region control (carve-out id, VM index or physical,
   snoop enabled); master base = the buffer's DMA address; slave base = the firmware's DCE address, with the enable bit.
3. Write the reset vector to the EVP reset address register: 0x40000000.
4. Write PM_R5_CTRL.FWLOADDONE = DONE (2) to release the R5 (HALTED holds it).

Tegra234 platform data: stream id 0x08, physical stream id 0x7F, firmware carve-out id 9, HSP 0, VM index 0.

### 5.7 Admin channel (version 4)

Messages are {u32 command; arguments} and replies {u32 error; results}.

| Code | Command | Code | Command |
|---|---|---|---|
| 0x00 | VERSION | 0x0D | CODE_COVERAGE_START |
| 0x01 | HOST_VERSION | 0x0E | CODE_COVERAGE_STOP |
| 0x02 | GET_FW_VERSION | 0x0F | PERF_START |
| 0x03 | ECHO | 0x10 | PERF_STOP |
| 0x04 | MEM_MAP | 0x11 | INT_TEST_START |
| 0x05 | MEM_INFO | 0x12 | INT_TEST_STOP |
| 0x06 | IPC_INFO | 0x13 | EXT_TEST |
| 0x07 | IPC_CREATE | 0x14 | DEBUG |
| 0x08 | PREPARE_SC7 | 0x15 | RM_BOOTSTRAP |
| 0x09 | ENTER_SC7 | 0x16 | PERF_RESULTS |
| 0x0A | SET_LOGGING | 0x17 | PERF_GET_EVENTS |
| 0x0B | GET_LOG_INFO | 0x18 | PERF_CLEAR_EVENTS |
| 0x0C | LOCK_CHANGES | 0x19 | RM_BOOTSTRAP2 |

Argument structures (all little-endian, naturally aligned):

| Structure | Fields |
|---|---|
| IPC_CREATE | u32 type; u64 read IOVA; u64 write IOVA; u32 frame size; u32 number of frames |
| MEM_MAP | u32 region; u64 IOVA; u32 length; u32 stream id |
| GET_FW_VERSION reply | u32 bootstrap interface version; u32 admin interface version; u32 driver headers version; u32 core interface version; u8 firmware version[4]; u32 GCID revision; u8 SafeRTOS major; u8 SafeRTOS minor |
| SET_LOGGING | u32 flags (1 clear, 2 set IOVA, 4 set level); u64 IOVA; u32 buffer size; u32 log level; u32 stream id |
| log buffer header | u32 version; u32 header size; u32 flag; u32 circular buffer size; u32 encoded log flag; u32 reserved; u64 reserved; u64 total bytes written; then the buffer |

IPC types: 0 admin, 1 display RM, 2 HDCP, 3 RM notify, 4 BPMP. Memory region ids: 0 DRAM, 1 BPMP, 2 configuration data, 3 IPC,
4 messages, 5 utility, 6 RM, 7 RM data. The firmware's error codes span 0x00-0xFFFF (interface header version 2); 0 is
success.

### 5.8 IVC channels

| Channel | IPC type | Frames × frame size | CPU sends on | CPU receives on |
|---|---|---|---|---|
| admin | 0 | 4 × 2048 | mailbox 5 | mailbox 4 |
| RM | 1 | 1 × 4096 | mailbox 1 | mailbox 0 |
| RM notify (events) | 3 | 4 × 4096 | mailbox 3 | mailbox 2 |

Each channel has two queues in the shared buffer (receive at the channel's offset, transmit after it). A queue is the Tegra IVC
format of mainline `drivers/firmware/tegra/ivc.c`: a 128-byte header (transmit count and state in the first 64-byte line,
receive count in the second; states 0 established, 1 sync, 2 ack) followed by the frames, frame sizes a multiple of 64. Every
message starts with a header {u32 length}. After writing a frame the sender rings the channel's "to" mailbox (bit 31 only);
the receiver is woken by the "from" mailbox. The shared semaphores are not used for channel signalling.

### 5.9 Client interface (what OpenRM uses)

The DCE driver offers three client types, each bound to a channel: 0 CPU RM (the RM channel, synchronous send-and-receive),
1 HDCP kernel driver (HDCP channel), 2 RM event (the notify channel, delivered asynchronously from a work queue). A send
waits until the bootstrap of section 5.5 has completed.

## 6. RM over the DCE

### 6.1 Message format

Each RPC is one IVC message of at most 4096 bytes: the GSP RPC header (`rpc_message_header_v03_00`: header_version 0x03000000,
signature 0x43505256 "VRPC", length, function, rpc_result, rpc_result_private, sequence, spare; [GspRm.md](GspRm.md) section
10.2) followed by the function's parameters. The reply comes back in the same buffer; `rpc_result` holds the status.

| Function | Number | Use |
|---|---|---|
| FREE | 10 | free an object |
| DUP_OBJECT | 21 | duplicate a handle |
| GSP_RM_CONTROL | 76 | an RM control call |
| GSP_RM_ALLOC | 103 | allocate an object |
| DCE_RM_INIT | 168 | start or stop the DCE's RM |

The parameter structures of FREE, DUP_OBJECT, GSP_RM_CONTROL and GSP_RM_ALLOC are those of the GSP
([GspRm.Functions.md](GspRm.Functions.md)); the CPU RM forwards only the controls on its allowlist (the display, bus-info and
internal controls listed in [GspRm.ControlCalls.md](GspRm.ControlCalls.md)).

### 6.2 DCE_RM_INIT

Parameters (`rpc_dce_rm_init_v01_00`): NvBool bInit; u32 hInternalClient (returned); u32 maxDispClkRateDisppll; u32
maxDispClkRateSppllClkouta; u32 maxHubClkRateSppllClkoutb; NvBool bFromResume.

1. On first init: bInit = true, bFromResume = false, clock limits from the device tree (`nvidia,max-disp-clk-rate-khz` = {DISPPLL,
   SPPLL0 CLKOUTA}, `nvidia,max-hub-clk-rate-khz` = SPPLL0 CLKOUTB). The reply returns the internal client handle.
2. Check the firmware's build against the driver: NV0000_CTRL_CMD_SYSTEM_GET_BUILD_VERSION_V2 on the internal client.
3. On shutdown: bInit = false.
4. On suspend: send NV2080_CTRL_CMD_INTERNAL_GPU_CLIENT_LOW_POWER_MODE_ENTER with level 3 (suspend) or 7 (hibernate).
5. On resume: DCE_RM_INIT with bInit = false and bFromResume = true.

### 6.3 Events (notify channel)

| Event | Number | Parameters |
|---|---|---|
| POST_EVENT | 0x1003 | hClient, hEvent, notifyIndex, data, info16, status, event data size and data |
| RG_LINE_INTR | 0x1007 | head, rgIntr (the raster-generator line interrupt that fired) |
| DISPLAY_MODESET | 0x1011 | bModesetStart, minIsoBwKBPS, minFloorBwKBPS: the memory bandwidth the coming mode needs (section 8) |

## 7. Interrupts

| Interrupt | Handled by |
|---|---|
| "nvdisplay" | the CPU RM: raster-generator line and window semaphore interrupts; the AWAKEN and LAST_DATA interrupts of the channels are handled on the DCE |
| "hdacodec", "dpaux0-n", "tcpc2disp" | not registered by the open kernel module, which marks itself as loading firmware and then requests only "nvdisplay" (`nv_soc_register_irqs`); the interrupt-name list of the device tree still names them |
| DCE mailbox interrupt | the DCE driver (section 5.3) |

The GPU timer used for display timestamps on T234D is the ARM architected timer, read in nanoseconds.

## 8. Memory and bandwidth

1. **Address spaces.** Scan-out (ISO) traffic uses the ISO SMMU stream id (`iommus` of the display node, `iso_sid` override);
   control and notifier memory (NISO) uses the `nvdisplay-niso` child's stream id (`niso_sid` override). Stream ids are masked
   to 8 bits; a missing property means the SMMU is bypassed. The DMA mask is 39 bits for both devices.
2. **Surface targets.** All display memory is system memory: NVKMS sets the surface address target to IOVA (in place of
   PHYSICAL_NVM or PCI coherent), maps every surface for the display RM, and treats display memory as not coherent with the
   GPU's L2.
3. **Console.** The boot frame buffer is the `fb0_reserved` carve-out (Tegra234) or a scan-out carve-out heap (Tegra264); RM
   describes it as reserved console memory. A `simple-framebuffer` node (memory-region, width, height, stride, format) in
   `/chosen` or the display node gives its layout.
4. **Bandwidth (IMP).** NVKMS asks for bandwidth before a mode set (reallocate "pre") and, 30 s after the last flip that could
   lower it, recomputes the minimum with only the main layer guaranteed (A8R8G8B8 and its lower-bandwidth formats). The DCE
   reports its needs with the DISPLAY_MODESET event; the CPU combines the RM's and the external client's requests (maximum of
   each) and sets them on the "read-1" interconnect path (average bandwidth and floor). `nvidia,iso-bandwidth-kbps` and
   `nvidia,dram-floor-kbps` give the boot-time values.
5. **Refresh limiting.** The CPU enables or disables the memory controller's display refresh-limit mode through the BPMP:
   MRQ_EMC_DISP_RFL (79) with {u32 mode: 0 disabled, 1 enabled}. The number of DRAM channels used in the bandwidth
   calculation comes from the memory controller.

## 9. Probe, clocks, resets and power (CPU side)

1. Map "nvdisplay", "dpaux0" (one mapping shared by all instances), "hdacodec", "mipical"; get the IRQs (section 7).
2. Read the optional properties: `nvidia,num-dpaux-instance`, `nvidia,dpalt-supported` (with a "tcpc2disp" IRQ),
   `nvidia,hfrp-supported`, `nvidia,external-phy-supported`, `nvidia,dcb-image` (a DCB blob passed to RM in place of a VBIOS),
   `nvidia,backlight-name`, `nvidia,window-head-mask` (u64), `nvidia,sor-enable-lane-polarity-inversion`, `hdcp_enabled`,
   `nvidia,disp-sw-soc-chip-id` (required).
3. Unless `nvidia,skip-clk-rsts` is present (system FPGA): get every display clock from the BPMP and the resets
   "nvdisplay_reset", "dpaux0_reset", "dsi_core_reset", "mipi_cal_reset". A device reset pulses the first three in that order;
   MIPI calibration has its own pulse.
4. Get the ICC path; not having one is accepted only when ICC is not supported.
5. Enable runtime power management; powering the display partition is a runtime-PM get, gating it a put.
6. Set the DMA masks (39 bits) and create the NVKMS device (`NVKMS_DEVICE_ID_TEGRA` names the SOC display).

## 10. Tegra264 differences

- IP v05_01 and the C97x classes (section 4); no C77F.
- Four DPAUX instances and their IRQs in one aperture; "vdisp" resource and IRQ.
- HSP block at different offsets (section 5.1); the DCE node has one interrupt line (section 3.2).
- Only the "dpaux0_reset" and "hdacodec_reset" resets are named in the device tree.
- Console from a scan-out carve-out heap.

## 11. What stays the same as discrete NVDisplay

Channels (core, window, window immediate, cursor), push buffers, methods, the head and window model, and the SOR, DP and HDMI
programming are those of [DisplayEvo.md](DisplayEvo.md) for the same IP version; the DCE runs that code. A driver that does
not run NVIDIA's DCE firmware would have to program those registers from the CPU itself, which nothing public does (section 13).

## 12. Implementation checklist

1. Parse the display and DCE nodes (section 3); power the display partition; get clocks, resets, ICC and the SMMU stream ids.
2. DCE: wait for boot complete; allocate the IVC buffer; run the boot commands and the admin sequence (section 5.5).
3. Register the RM and event clients; send DCE_RM_INIT with the clock limits; check the build version.
4. Forward RM allocations, controls and frees as RPCs; deliver POST_EVENT, RG_LINE_INTR and DISPLAY_MODESET.
5. Map the "nvdisplay" aperture with the 0x610000 offset; handle the "nvdisplay" IRQ for RG line and window semaphore
   interrupts.
6. Bandwidth: ISO request before mode sets, lowering after 30 s idle, refresh-limit mode through MRQ_EMC_DISP_RFL.
7. Suspend and resume through LOW_POWER_MODE_ENTER and DCE_RM_INIT(bFromResume).

## 13. Open gaps

- **The DCE firmware's RM message set** (no public source). Only the RPCs the CPU sends (section 6.1) and the events it
  receives (section 6.3) are known; what the firmware does with them, and the registers it programs, are in no public source
  (searched: open-gpu-kernel-modules, nv-oot r38.4 `drivers/platform/tegra/dce/`, the t23x and t264 device trees). Driving the
  display without NVIDIA's DCE firmware would mean porting the discrete RM display code to the R5 or the CPU.
- **Who loads the DCE firmware on a production boot** (no public source). The CPU driver loads it only on its debug path;
  otherwise it is already running (section 5.6); on Tegra264 the driver has no load path at all. Which boot stage loads it,
  and from where, is not in the trees read (searched: nv-oot `dce-module.c`, `dce-init-deinit.c`, the device trees). A driver
  only needs SS0 bit 0 (boot complete), which section 5.5 waits for; reading SS0 before the DCE driver probes on a board would
  show which stage started it.
- **v04_02 register details** (no public source). The published v04_02 `dev_disp.h` has only the NV_PDISP range; the
  discrete register lists of [DisplayEvo.Registers.md](DisplayEvo.Registers.md) are the closest description.
- **The "vdisp" resource of Tegra264** (no public source). Listed in the device tree (0x88_08D00000, 64 KiB, SPI 257); no driver
  read here uses it (searched: open-gpu-kernel-modules `kernel-open/`, nv-oot r38.4, the t264 device trees).
- **DCE error codes** (not needed by a driver). The codes are enumerated in the interface header but only success/failure
  matters to the CPU side.

### Needs a hardware test

- The full bootstrap and RM_BOOTSTRAP sequence of section 5.5 on a Tegra234 board, and DCE_RM_INIT with the device-tree clock
  limits.
- The HSP offsets of Tegra264 (section 5.1), taken from the nv-oot headers.
- Mode set through NVKMS in SOC display mode with the bandwidth requests of section 8.
