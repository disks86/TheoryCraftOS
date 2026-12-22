# Intel GSC services: protected content (PXP), HDCP, late binding, system controller

Companion to [GuCHuC.md](GuCHuC.md). The main document covers loading the GSC firmware, the GSC message header and
the `GSC_HECI_CMD_PKT` submission (GuCHuC.md 8.12) and the GSC proxy (8.13). This file covers the services built on top:
protected Xe path (PXP) sessions, HDCP 2.x authentication, the late-binding firmware push and, for completeness, the
mailbox of the separate system controller on Xe3P discrete cards.

Sources: Linux 7.4-rc7 (commit `21eda3ea`): `drivers/gpu/drm/xe/xe_pxp.c`, `xe_pxp_submit.c`, `regs/xe_pxp_regs.h`,
`regs/xe_irq_regs.h`, `xe_irq.c`, `abi/gsc_pxp_commands_abi.h`, `instructions/xe_mi_commands.h`,
`instructions/xe_mfx_commands.h`, `xe_lrc.h`, `display/xe_hdcp_gsc.c`, `xe_late_bind_fw.c`, `xe_late_bind_fw_types.h`,
`xe_pcode_api.h`, `xe_sysctrl*.c`, `xe_sysctrl*_types.h`, `abi/xe_sysctrl_abi.h`, `regs/xe_sysctrl_regs.h`,
`regs/xe_soc_remapper_regs.h`, `xe_soc_remapper.c`, `xe_ras.c`, `xe_ras_types.h`, `xe_pci.c`, `xe_nvm.c`; `drivers/gpu/drm/i915/pxp/` (PXP 4.2,
registers), `drivers/gpu/drm/i915/display/intel_hdcp.c`, `intel_hdcp_gsc_message.c`; `drivers/misc/mei/mei_lb.c`,
`mkhi.h`, `hw-me-regs.h`, `hw-me.c`, `gsc-me.c`; `include/drm/intel/i915_hdcp_interface.h`,
`include/drm/intel/intel_lb_mei_interface.h`, `include/drm/display/drm_hdcp.h`, `include/uapi/drm/xe_drm.h`,
`include/uapi/drm/i915_drm.h`.

## 1. PXP (protected Xe path)

PXP lets media engines decode and the display scan out content that stays encrypted in memory. The key manager in the
GT ("KCR") holds per-session keys; the GSC firmware (or, before Meteor Lake, the CSME reached through the mei PXP driver)
creates and destroys sessions. The kernel only runs the default "arbitrary" (ARB, HWDRM) session, id `0xF`; user space
marks its queues and buffers as protected and the kernel starts the session on first use.

### 1.1 Registers

| Register | Address | Fields |
|----------|---------|--------|
| `KCR_INIT` | KCR base + `0xf0` | masked register; bit 14 `ALLOW_DISPLAY_ME_WRITES` (set to enable PXP) |
| `KCR_GLOBAL_TERMINATE` | KCR base + `0xf8` | write 1: hardware drops every session key |
| `KCR_SIP` | KCR base + `0x260` | session-in-play: bit n = session n is active (sessions 0..31) |
| `CRYPTO_RSVD_INTR_ENABLE` | `0x190040` | KCR interrupt enables in bits 31:16 |
| `CRYPTO_RSVD_INTR_MASK` | `0x1900f0` | KCR interrupt masks in bits 31:16 (0 = unmasked) |

KCR base: `0x32000` on Gen12 (Tiger Lake, Alder Lake, DG2, from i915), `0x386000` on Meteor Lake and later (in the media
GT; the address is absolute in BAR 0).

KCR interrupts arrive with identity class "other", instance 4. Vector bits: 1 `PXP_STATE_TERMINATED` (the hardware
terminated sessions, e.g. after a power event), 2 `APP_TERMINATED_PER_FW_REQ` (the firmware asked for termination), 3
`PXP_STATE_RESET_COMPLETE` (a requested termination finished). xe enables and unmasks all three.

### 1.2 Commands to the firmware

Every PXP command starts with a 16-byte header: u32 API version (`major << 16 | minor`), u32 command id, u32 status (out)
or stream id (in), u32 length of what follows the header. Stream id bits: 0 session valid, 1 application type (0 = display
protected), 17:2 session id.

| Command | Id | API | Input after header | Output after header |
|---------|----|-----|-------------------|---------------------|
| Init session | `0x36` | 4.3 | u32 protection mode (`2` = ARB), u32 sub-session id, u32 init flags, 12 reserved dwords; header stream id = valid, type 0, session id | 8 reserved dwords |
| Invalidate stream key | `0x07` | 4.3 | 3 reserved dwords; stream id = valid, type 0, session id | 1 reserved dword |
| HuC authentication (Meteor Lake and later) | `0x3F` | 4.3 | u64 HuC image address, u32 size | none (GuCHuC.md 7.5) |
| Init session | `0x1E` | 4.2 | u32 protection mode (`2` = heavy ARB), u32 session id | none |
| Invalidate stream key | `0x07` | 4.2 | as 4.3 | as 4.3 |

API 4.2 is used by i915 on Tiger Lake, Alder Lake and DG2, sent through the mei PXP client (the CSME on integrated parts,
the GSC's HECI on DG2). API 4.3 is sent to the GSC through the GSC command streamer with GSC client id 17 (GuCHuC.md 8.12).

Status codes the drivers recognise: `0` success; `0x1002` wrong API version; `0x100E` not ready; `0x101A`, `0x101F`,
`0x1037` platform/BIOS key configuration problems (PXP cannot work on this system; report once and give up); `0x4013`
operation not permitted (for HuC authentication: already authenticated). Any other non-zero status is a plain failure.

### 1.3 Prerequisites (xe)

- Integrated part with a single tile and a media GT with a GSCCS engine, and the mei GSC proxy driver.
- GSC firmware loaded and the GSC proxy initialised; before media IP 35 also the HuC authenticated by the GSC. xe reports
  "not ready yet" until then (query `DRM_XE_DEVICE_QUERY_PXP_STATUS`: 0 not ready, 1 ready, negative = never).
- Panther Lake needs GSC build 1396 or later (older builds crash during invalidation and the media GT loses power
  management).

### 1.4 Starting the ARB session

1. At driver load: `KCR_INIT` = masked enable of bit 14. Create a kernel queue on the GSCCS whose commands run from a
   private PPGTT (PXP commands to the GSC must come from PPGTT memory), and one 4 KiB batch page plus input and output
   buffers of 4 KiB each, mapped uncached; create a random host session handle (client bits 63:56 zero).
2. On first use: if `KCR_SIP` bit 15 is already set, the session exists. Otherwise send "init session" (4.3, mode ARB,
   session `0xF`). The GSC may answer "pending": resubmit with the returned message handle up to 40 times, 50 ms apart.
3. Poll `KCR_SIP` bit 15 until set (250 µs in xe).

Timeouts: one GSC submission can take up to 250 ms; xe waits 300 ms for activation and 500 ms for termination.

### 1.5 Terminating

1. On a video decode engine, run a batch that, for the session: waits for PXP and media work (`MFX_WAIT` with bits 9 and
   8), turns protection off (`MI_FLUSH_DW` with an inline dword), selects the session (`MI_SET_APPID`, session id in bits
   6:0), waits, turns protection on (`MI_FLUSH_DW` with bit 22 protected-memory enable, storing a dword to the per-process
   HWSP scratch at byte `0x100`), waits, then issues `CRYPTO_KEY_EXCHANGE` (MFX pipe 2, opcode 6, sub-opcode 9, no
   payload) which terminates the session inline, waits again and ends.
2. Poll `KCR_SIP` bit 15 until clear.
3. Write 1 to `KCR_GLOBAL_TERMINATE`.
4. Send "invalidate stream key" for the session to the firmware.
5. Wait for the `PXP_STATE_RESET_COMPLETE` interrupt. Every buffer and queue that used the old key is now invalid; xe
   bumps a key instance counter so later use of such objects fails.

The same flow runs when the hardware or firmware terminates on its own (interrupt bits 1 or 2). Suspend loses the keys:
if a session was active, xe invalidates every protected queue and buffer at suspend, re-enables `KCR_INIT` on resume and
then runs the termination flow above before a new session may start.

Instruction encodings: `MI_SET_APPID` = MI opcode `0x0e`; `MI_FLUSH_DW` = MI opcode `0x26` (bit 22 protected memory, 21
store index, 14 store dword, 2 use GGTT, length 2 for one immediate dword); `MFX_WAIT` = MFX subtype 1, opcode 0,
sub-opcode 0 (bit 9 PXP sync, bit 8 MFX sync); `CRYPTO_KEY_EXCHANGE` = MFX subtype 2, opcode 6, sub-opcode 9. The general
command header layouts are in [MemoryAndSubmission.md](MemoryAndSubmission.md).

## 2. HDCP 2.x through the GSC

On display version 14 and later the display driver authenticates HDCP 2.2/2.3 sinks through the GSC (earlier parts use
the CSME through the mei HDCP driver, with the same messages). The protocol with the sink is HDCP itself; the GSC holds
the transmitter keys and computes every cryptographic value. The driver shuttles data between the sink (over DDC/AUX) and
the GSC.

### 2.1 Transport

- GSC header (GuCHuC.md 8.12) with client id 18 (HDCP) and a new random host session handle per message.
- One buffer object: input at offset 0, output at offset 4096; each message fits in 4 KiB minus the 36-byte GSC header.
- Submit on the GSCCS like other GSC messages. On "pending", resubmit (xe: up to 20 times, 50 ms apart).
- Requires a media GT with available GSC firmware and the GSC proxy initialised.

### 2.2 Message format

Every request and reply begins with: u32 API version (`0x00010000`), u32 command id, u32 status (0 in requests), u32
length of what follows. Then a 4-byte port id: u8 port type (1 = integrated), u8 physical port (DDI index, used only
before display version 12; 0 otherwise), u8 attached transcoder (display version 12 and later: `0x10 + transcoder` for
pipes A..D, 1 eDP, 2 DSI0, 3 DSI1; 0 before), u8 reserved.

| Command | Id | Request data after port | Reply data after port |
|---------|----|-------------------------|-----------------------|
| Initiate session | `0x31000` | u8 protocol (1 HDMI, 2 DP) | `r_tx` (8), TX caps (3) |
| Verify receiver certificate | `0x31001` | receiver certificate (522), `r_rx` (8), RX caps (3) | u8 km stored, 3 reserved, then either `E_kpub(km)` (128) or `E_kh(km)` (16) + `m` (16) |
| Send H' | `0x31002` | H' (32) | none |
| Send pairing info | `0x31003` | `E_kh(km)` (16) | none |
| Init locality check | `0x31004` | none | `r_n` (8) |
| Validate locality | `0x31005` | L' (32) | none |
| Get session key | `0x31006` | none | `E_dkey(ks)` (16), `r_iv` (8) |
| Enable authentication | `0x31007` | u8 stream type | none |
| Verify repeater | `0x31008` | RxInfo (2), seq_num_V (3), V' high half (16), receiver ids (5 each, up to 31) | u8 content type supported, V low half (16) |
| Repeater stream management | `0x31009` | seq_num_M (3), M' (32), big-endian u16 k, then k entries {u8 stream id, u8 type} | none |
| Close session | `0x3100A` | none | none |

(Command ids start at `0x31000`; `0x30000`..`0x30002` are wireless-display commands not used here.) The order follows
the HDCP 2.x transmitter state machine: initiate, verify certificate (send `AKE_No_Stored_km` or `AKE_Stored_km` to the
sink with the returned values), send H', send pairing info, locality check (repeat up to the HDCP limit), get session key
(send `SKE_Send_Eks`), for repeaters verify repeater and stream management, then enable authentication. Close on
disable or failure.

### 2.3 Status codes

`0` success. Generic: `0x1000` internal error, `0x1001` unknown, `0x1002` wrong API version, `0x1003` invalid function,
`0x1004` invalid buffer length, `0x1005` invalid parameters, `0x1006` authentication failed. HDCP-specific `0x6000`..
`0x6042`, among them `0x6006` receiver certificate failed, `0x6007` receiver revoked, `0x6008` H' mismatch, `0x600A`
topology too large, `0x600B` V' mismatch, `0x600C` L' mismatch, `0x6015` locality check attempts exhausted, `0x603A`
invalid port, `0x603C` not an integrated port, `0x6041` sink not HDCP capable, `0x6042` invalid stream count. The
complete list is in `i915_hdcp_interface.h` (`fw_hdcp_status`).

## 3. Late binding (discrete Xe2 cards)

Battlemage boards carry board-specific firmware pieces that the driver hands to the CSC/GSC at every boot. Only one kind
exists in the reference tree: fan control.

### 3.1 Files and checks

1. Fan control only when the power controller reports fans: pcode mailbox command `0x7D` (fan speed control),
   sub-command 4 (read number of fans); 0 fans or a failed read = skip.
2. File name `xe/fan_control_8086_<device>_<subsystem vendor>_<subsystem device>.bin` (lower-case hexadecimal, four
   digits each). A missing file is normal.
3. At most 4 KiB.
4. The file is a flash partition table (marker `$FPT`, GuCHuC.md 8.3) with an entry named `LTES`; that entry is a CPD
   directory whose manifest `LTES.man` carries the version (major.minor.hotfix.build). Reject the file if any header,
   entry or offset is out of range.

### 3.2 Pushing (mei late-binding client)

The xe driver passes the whole file, a type and flags to the mei late-binding component, which sends it on the HECI
interface of the card's CSC:

| Version | Client | Request | Reply |
|---------|--------|---------|-------|
| 1 | MKHI | MKHI header (group `0x30`, command `0x12`), u32 type, u32 flags, 2 reserved dwords, u32 payload size, payload | MKHI header (command `0x92`, result), u32 type, 2 reserved dwords, u32 status |
| 2 | dedicated late-binding client | u32 command `1`, u8 header flags (0 in requests), 3 reserved bytes, u32 type, u32 flags (the payload flags below, plus bit 1 on the first chunk and bit 2 on the last chunk; a payload that fits in one chunk carries both), u32 reserved, u32 total size, u32 chunk size, chunk; one message per chunk of up to (client MTU - 24) bytes, each answered before the next is sent | u32 command `1`, u8 flags (bit 0 = response), 3 reserved, u32 status, u32 type, 2 reserved dwords |

Version 2 is used when the CSC exposes the late-binding client, else version 1. Send and receive timeouts are 3 s each.

Types: 1 fan control, 3 OCODE. Flags: bit 0 persistent (xe clears it: the payload is pushed again after every boot and
resume). Status: 0 success, 1 4ID mismatch, 2 ARB failure, 3 general error, 4 invalid parameters, 5 invalid signature, 6
invalid payload, 7 timeout, 8 buffer too small, 9 internal error, 10 invalid FPT table, 11..17 signed-payload errors
(verification, CPD, version mismatch, manifest, hash, binding type, SVN), 18 destination mailbox failure, 19 missing
loading patch, 20 invalid command, 21 invalid HECI header; values with bit 31 set are IP-specific errors.

xe waits up to 20 s for the mei component to appear, then retries "busy" answers up to 30 times, 200 ms apart, and gives
up for this boot on any other error.

## 4. System controller mailbox (Crescent Island)

Not a GT microcontroller: a separate firmware-managed controller on Xe3P discrete parts (`has_sysctrl`: Crescent Island
only in the reference tree; never in a VF). It reports RAS events and the state of its own applications.

### 4.1 Access

1. Route the window: write 3 into bits 23:16 of `SG_REMAP_INDEX1` (SoC base `0x280000` + `0x08`). Write 0 to unmap. Repeat
   after resume.
2. The mailbox then appears at BAR 0 offset `0x280000 + 0xdb000` (`SYSCTRL_BASE`), 4 KiB:

| Offset | Register | Fields |
|--------|----------|--------|
| `0x10` | `MB_CTRL` | 31 run/busy (host sets, controller clears when it took the frame); 30 interrupt; 29 response ready (controller sets, host clears after reading); 24 frame phase (toggles per message); 21:16 current frame index; 13:8 last frame index (frames - 1); 7:0 command, always 5 |
| `0x14`..`0x20` | `MB_DATA0..3` | one 16-byte frame |

### 4.2 Message exchange

A message is a 32-bit header followed by data, at most 64 frames of 16 bytes (1024 bytes). Request header: bits 7:0
group, bits 14:8 command (at most `0x7F`). Response header: 7:0 group, 14:8 command, 15 is-response, 31:24 result (0 =
success).

1. Wait until run/busy is clear (default 500 ms). Read the current phase bit and use the opposite one.
2. For each 16-byte frame: write `MB_DATA0..3`, then write `MB_CTRL` = run/busy | frame index | last index | command 5 |
   phase. Wait until run/busy clears.
3. For each response frame: wait until "response ready" is set, read the current and last frame index, read the four data
   registers, clear "response ready". Stop after the frame whose index equals the last index.
4. Check that the response header has the response bit, the same group and command, and result 0.

### 4.3 Commands

| Group | Command | Code | Request | Reply |
|-------|---------|------|---------|-------|
| `0xFF` core | get application status | `0x05` | u8 application id (`0x0C` OCODE, `0x0D` diagnostics) | u32 flags: bit 0 valid, 1 booted, 2 initialised |
| `0x01` GFSP | get SoC error | `0x01` | | |
| `0x01` | get counter, clear counter | `0x03`, `0x04` | | |
| `0x01` | get threshold, set threshold | `0x05`, `0x06` | | |
| `0x01` | get pending event | `0x07` | u32 MSI-X vector (0 without MSI-X), u8 PCI function in bits 7:0 of the next dword, 2 reserved dwords | u32 events still pending, u32 event type (1 = RAS counter threshold crossed), u64 timestamp, u32 bit 0 = extended payload, 59 dwords of event data |
| `0x01` | get health, set health | `0x0B`, `0x0C` | | |

Event flow: the controller raises bit 11 of `GFX_MSTR_IRQ` (`0x190010`); the host sends "get pending event" repeatedly
until the pending count is 0 (xe stops after 16 per interrupt). The payloads of the GFSP RAS commands are in 4.4.

### 4.4 RAS payloads (GFSP group)

From xe `xe_ras.c` and `xe_ras_types.h`. All structures are packed (no padding); sizes are in bytes.

**Error class** (12 bytes), the key every RAS command uses to name a counter:

| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | severity: 0 not supported, 1 correctable, 2 uncorrectable, 3 informational |
| 1 | 1 | component: 0 not supported, 1 device memory, 2 core compute, 3 reserved, 4 PCIe, 5 fabric, 6 SoC internal |
| 2 | 1 | tile |
| 3 | 4 | instance within the IP block |
| 7 | 4 | cause (checker) |
| 11 | 1 | reserved |

The counter commands only fill severity and component in the request. xe rejects a reply whose severity is not 1..3 or
whose component is not 1..6.

**Status** (in the replies that carry one): 0 success, 1 invalid parameter, 2 operation not supported, 3 timeout, 4
hardware failure, 5 insufficient resources.

| Command | Request | Reply |
|---------|---------|-------|
| Get SoC error (`0x01`) | none | u8 number of error records (at most 3 are returned), u8 "more errors pending", then 3 error records of 88 bytes (266 bytes total) |
| Get counter (`0x03`) | error class, u32 reserved (16) | error class, u32 value, u64 timestamp, u32 threshold, 57 reserved dwords (256) |
| Clear counter (`0x04`) | error class, u32 reserved (16) | error class, u32 reserved, u64 timestamp, u32 status, 3 reserved dwords (40) |
| Get threshold (`0x05`) | error class, u32 reserved (16) | error class, u32 threshold, 4 reserved dwords (32) |
| Set threshold (`0x06`) | error class, u32 threshold, u32 reserved (20) | error class, u32 reserved, u32 threshold, u32 status, 2 reserved dwords (32) |
| Get health (`0x0B`) | 2 reserved dwords (8) | u8 health (0 ok, 1 warning, 2 critical), 3 reserved (4) |
| Set health (`0x0C`) | u8 health, 3 reserved (4) | u32 status, u8 resulting health, 3 reserved, 2 reserved dwords (16) |

xe checks that each reply has exactly the length above.

**Error record** (88 bytes, in "get SoC error"): u32 value, error class (12), u64 timestamp, 16 dwords of details whose
meaning depends on the component:

| Component | Details |
|-----------|---------|
| Core compute | u32 log header: bits 26:25 uncorrectable type (0 correctable, 1 local uncorrectable, 2 global uncorrectable, 3 informational); 15 reserved dwords |
| SoC internal | u32 source: bit 0 CSC, bit 1 IEH (integrated error handler); then 15 dwords. From the CSC: u32 reserved, u32 firmware error code (non-zero = the CSC firmware is broken and only a flash update recovers it). From the IEH: u32 reserved, u32 global error status (bit 1 = power-management unit error), 2 reserved dwords, 10 information dwords |
| Device memory | u8 category (bit 1 double-bit ECC, bit 2 poison, bit 5 data parity), 7 reserved bytes, u64 reserved, u64 address of the failing location, 10 reserved dwords |

"Threshold crossed" event data (event type 1 of "get pending event"): u32 number of counters (1..16), then up to 16
error classes.

Recovery policy in xe (`xe_ras_process_errors`, run once at the end of probe and again from the PCIe error handler),
repeated while "more errors pending" is set (at most 16 rounds; more is treated as a controller failure):

1. Core compute: global uncorrectable needs a device reset; anything else was already handled by an engine reset in the
   GuC.
2. SoC internal: a CSC firmware error puts the device into survivability mode (firmware update needed) and disconnects
   it; an IEH power-management-unit error wedges the device until a cold reset; anything else needs a reset.
3. Device memory: poison and data-parity errors are only logged; double-bit ECC and anything else need a reset.
4. Any other component: reset. The strongest action over all records wins; a failed or malformed reply means reset.

## 5. HECI firmware-status registers seen by these services

Besides `FWSTS1` and `FWSTS5` bit 19 (GuCHuC.md 5.3):

| Register | Bits | Meaning | Source |
|----------|------|---------|--------|
| `HECI_FWSTS2` of HECI2 (DG1 `0x259000`, DG2 and Battlemage `0x374000`, PVC `0x285000`, + `0xc48`) | 3 | NVM access mode: 0 = the flash write protection is overridden (board jumper), so the NVM is writable | xe `xe_nvm.c` |
| `HECI_FWSTS2` (`+ 0xc48`) of the HECI the mei driver owns | 7 | power-gating block: while set, the host must not put the HECI device into low power; mei re-reads it at reset and on every interrupt for all HECI kinds (GSC included) and resumes or allows autosuspend when it changes | mei `hw-me.c`, `hw-me-regs.h` |
| `HECI_FWSTS1` (`+ 0xc40`) | 31 | D0i3 supported: the HECI has the D0i3 control register; mei reads it once at configuration for every HECI kind | mei `hw-me.c`, `hw-me-regs.h` |
| `HECI_FWSTS5` (`+ 0xc68`) | 1:0 | boot type; 3 = the GSC came up in PXP mode | mei `hw-me-regs.h`, `hw-me.c` |

The mei GSC driver reads the same registers through its own HECI window at offset `0xC00 + 0x40/0x48/0x60/0x64/0x68/0x6C`
(the PCI-config "HFS" numbering of the CSME); the other CSME bit meanings in that file (power-management events, SKU
fields) are only applied to CSME devices there and are not confirmed for the GSC.

## 6. Open questions

- PXP session types other than the default ARB session (application sessions, the "sub-session" and "init flags" fields
  of the 4.3 init command) are not used by any driver; a driver that offers only the ARB session (as xe and i915 do)
  writes 0 to both fields.
- The late-binding OCODE payload (type 3) is defined but no driver sends one; the push mechanism of 3.2 is the same
  for any type.
- None of this was tried on hardware.
