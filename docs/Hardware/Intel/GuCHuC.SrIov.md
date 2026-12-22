# Intel GuC: SR-IOV (physical and virtual functions)

Companion to [GuCHuC.md](GuCHuC.md). It describes how the GuC splits one GPU between a physical function (PF) and up to 63
virtual functions (VFs): provisioning, the VF bootstrap over MMIO, the PF/VF relay, function-level reset, memory-based
interrupts, the local-memory translation table and live migration. Constant lists (action codes, KLV keys, relay error
codes) are in [GuCHuC.Abi.md](GuCHuC.Abi.md) sections 5 and 9; this file gives their meaning and the order of use.

Sources: Linux 7.4-rc7 (commit `21eda3ea`), `drivers/gpu/drm/xe/`: `abi/guc_actions_sriov_abi.h`,
`abi/guc_relay_actions_abi.h`, `abi/guc_relay_communication_abi.h`, `abi/guc_klvs_abi.h`, `xe_gt_sriov_vf.c`,
`xe_sriov_vf.c`, `xe_guc_relay.c`, `xe_gt_sriov_pf_config.c`, `xe_gt_sriov_pf_control.c`, `xe_gt_sriov_pf_policy.c`,
`xe_gt_sriov_pf_service.c`, `xe_gt_sriov_pf_migration.c`, `xe_sriov_pf.c`, `xe_memirq.c`, `xe_lrc.c`, `xe_lmtt.c`,
`xe_lmtt_2l.c`, `xe_lmtt_ml.c`, `xe_ggtt.c`, `xe_pci.c`, `regs/xe_gt_regs.h`, `regs/xe_regs.h`, `regs/xe_mert_regs.h`.
Everything below is from these files. i915 has no SR-IOV support.

## 1. Model

- The PF is the normal PCI function. Its driver owns the hardware: it loads the GuC, provisions resources to each VF
  through the GuC, and handles VF resets.
- A VF is a PCI SR-IOV function. Its driver never loads firmware and sees only part of the register space. It talks to
  the same GuC as the PF, first through the MMIO message registers, then through its own CT buffers (registered exactly as
  in GuCHuC.md 8.6). The GuC tags every request with the sender's function number.
- Each GT has its own GuC, so a VF is provisioned and bootstrapped once per GT (primary GT and, where present, media GT).
- VF numbers are 1..63; VFID 0 stands for the PF itself in the provisioning messages.
- Platforms with SR-IOV in xe (`has_sriov`): Tiger Lake, Rocket Lake, Alder Lake-S/P/N, ATS-M (DG2 server), Lunar Lake,
  Battlemage, Panther Lake, Nova Lake-S/P, Crescent Island.

### 1.1 Detecting a VF

Register `VF_CAP_REG` (`0x1901f8`), bit 0 `VF_CAP`, reads 1 inside a VF. xe also reads this register as a cheap posting
read after MMIO writes in a VF. A VF must not touch GuC load registers, WOPCM, forcewake or GDRST; it has no firmware
files and its GuC is "running" from the moment the device appears.

## 2. VF bootstrap (VF side, per GT)

All steps 1..4 use the MMIO transport (GuCHuC.md 6.2), because no CT buffer exists yet.

1. **Reset**: send `VF2GUC_VF_RESET` (`0x5507`, no parameters; response has no data). The GuC drops whatever state the
   previous owner of this VF left. xe retries up to 10 times when the GuC does not answer in time. (The PF uses the same
   code under the name `CLIENT_SOFT_RESET` before unload.)
2. **Interface version**: send `VF2GUC_MATCH_VERSION` (`0x5500`). Dword 1: branch in 31:24, major 23:16, minor 15:8, 7:0
   zero. The response dword 1 has branch, major and minor in the same places and the patch level in 7:0: the version the
   GuC will speak with this VF. Any field 0 means "any". xe asks for VF ABI 1.2 (1.1 on Tiger Lake through PVC; 1.2 adds
   the GMD_ID query) and accepts:

   | Reply | xe result |
   |-------|-----------|
   | major higher than asked | protocol error |
   | major different | "no package" (unusable firmware) |
   | lower than the minimum (1.1 / 1.2) | "key not available" (`-ENOKEY`: too old) |
   | on a repeated handshake (after reset or migration), a version different from the first | "remote changed" |

   On failure xe repeats the query with all fields 0 to log what the GuC offers.
3. **Configuration**: read each setting with `VF2GUC_QUERY_SINGLE_KLV` (`0x5509`). Dword 1 bits 15:0 = KLV key. The
   response dword 0 bits 15:0 = value length in dwords (0..3), followed by up to three value dwords (low first). Keys:

   | Key | Value | Notes |
   |-----|-------|-------|
   | `0x0001` GGTT start | 64-bit GGTT address | |
   | `0x0002` GGTT size | 64-bit byte count | 0 = not provisioned (fatal) |
   | `0x0003` LMEM size | 64-bit bytes | discrete parts, primary GT only; 0 = not provisioned (fatal) |
   | `0x0004` number of contexts | 32-bit | 0 = not provisioned (fatal); the VF's guc_id space is 0..n-1 |
   | `0x0006` number of doorbells | 32-bit | may be 0 |
   | `0x3000` GMD_ID | 32-bit | where the platform has a GMD_ID register; the VF uses this value in place of reading the register (VF ABI >= 1.2) |
   | `0x3001` group scheduling available | 0 or 1 | VF ABI >= 1.26; any other value is an error |
   | `0x3003` number of paging-engine instances | 32-bit | VF ABI >= 1.36 |

   The GGTT range must be usable: the VF's driver places all its GGTT objects inside `[start, start + size)`.
4. **Bring up CT** in GGTT memory inside that range, then continue over CT.
5. **Relay handshake with the PF driver** (section 4.3), then read the run-time registers (section 4.4).
6. Normal operation: context registration, submission, policies and TLB invalidation exactly as on bare metal, with the
   VF's own guc_id space.

GuC errors specific to VFs: `0x107` (`VF_MIGRATED`): the request was rejected because the VF was migrated in between (xe
turns it into "remote changed" and starts recovery, section 9).

## 3. PF provisioning (PF side)

### 3.1 Messages

| Action | Code | Parameters | Response |
|--------|------|------------|----------|
| `PF2GUC_UPDATE_VF_CFG` | `0x5503` | VFID; KLV buffer GGTT address lo, hi; size in dwords | DATA0 = number of KLVs the GuC applied |
| `PF2GUC_UPDATE_VGT_POLICY` | `0x5502` | KLV buffer GGTT address lo, hi; size in dwords | DATA0 = number of KLVs applied |
| `PF2GUC_VF_CONTROL` | `0x5506` | VFID; command (section 6) | none |
| `PF2GUC_SAVE_RESTORE_VF` | `0x550B` | opcode in header DATA0 (0 save, 1 restore); VFID; buffer GGTT address lo, hi; size in dwords (bits 27:0) | dwords used (section 9) |
| `PF2GUC_RELAY_TO_VF` | `0x5101` | VFID; relay id; relay message | none (the ABI header calls it a fast request; xe sends it as a blocking request) |

`UPDATE_VF_CFG` with address 0 and size 0 clears every setting of that VF. When the applied count is lower than the
number of KLVs sent, xe treats it as "a key was rejected" and the configuration as invalid.

### 3.2 VF configuration KLVs

Key in bits 31:16 of the KLV header, length in dwords in 15:0 (as everywhere in the GuC ABI).

| Key | Len | Meaning | Range / unit |
|-----|-----|---------|--------------|
| `0x0001` GGTT start | 2 | first GGTT byte of the VF | 4 KiB aligned (64 KiB on discrete parts that need 64 KiB pages) |
| `0x0002` GGTT size | 2 | bytes | same alignment |
| `0x0003` LMEM size | 2 | bytes of local memory | multiple of 2 MiB (the LMTT page) |
| `0x0004` number of contexts | 1 | guc_ids | 1..65535 |
| `0x0005` tile mask | 1 | tiles the VF may use | all-zero is fatal |
| `0x0006` number of doorbells | 1 | | 1..255 |
| `0x8A01` execution quantum | 1 | ms of engine time per turn, 0 = unlimited | xe caps at 100000 |
| `0x8A02` preemption timeout | 1 | µs, 0 = unlimited | xe caps at 100000000 |
| `0x8A03` CAT error threshold | 1 | count per sample period | 0 = no reporting |
| `0x8A04` engine reset threshold | 1 | count per sample period | |
| `0x8A05` page fault threshold | 1 | count per sample period | |
| `0x8A06` H2G storm threshold | 1 | µs per sample period | |
| `0x8A07` IRQ storm threshold | 1 | µs per sample period | |
| `0x8A08` doorbell storm threshold | 1 | µs per sample period | |
| `0x8A0A` first doorbell id | 1 | | |
| `0x8A0B` first context id | 1 | first global guc_id of the VF's range | |
| `0x8A0C` scheduling priority | 1 | 0 low, 1 normal, 2 high | |
| `0x8A0D` multi-LRC registration threshold | 1 | count per sample period | firmware >= 70.53 |
| `0x8A0E` per-group execution quantum | 1..8 | one value per engine group (section 3.4) | |
| `0x8A0F` per-group preemption timeout | 1..8 | one value per engine group | |

A crossed threshold produces `GUC2PF_ADVERSE_EVENT` (`0x5104`: VFID, threshold key) at the PF. xe only counts and logs it.

### 3.3 Order of a full provisioning push

For each VF, on each GT (the media GT reuses the GGTT numbers of the primary GT, which owns the GGTT):

1. `UPDATE_VF_CFG(vfid, 0, 0)` to clear.
2. One `UPDATE_VF_CFG` with, in order: GGTT start and size; first context id and number of contexts; first doorbell id
   and number of doorbells; LMEM size (discrete, primary GT); either the per-group quantum/timeout arrays (when engine
   groups are configured) or the single execution quantum and preemption timeout; scheduling priority; the thresholds.
3. Check the applied count.

For the PF itself (VFID 0) the GGTT KLVs cover the whole GGTT except the WOPCM region; the PF's own contexts and doorbells
are whatever is left after the VF ranges.

xe keeps spare resources for the PF when it computes "fair" automatic shares: at least 64 MiB of GGTT, 256 contexts, 0
doorbells and 128 MiB of local memory.

### 3.4 Global (vGT) policies

Sent with `UPDATE_VGT_POLICY`:

| Key | Len | Meaning |
|-----|-----|---------|
| `0x8001` schedule if idle | 1 | 1 = an idle VF's time slice may go to another VF. Before firmware 70.12 the meaning was different (the PF also stopped strict scheduling); xe does not depend on that |
| `0x8002` adverse-event sample period | 1 | ms; the window the thresholds of 3.2 count over |
| `0x8004` engine group configuration | 0..8 x number of classes | per group, one engine-instance mask per GuC engine class; at most 8 groups; an empty value turns grouping off |
| `0x8D00` reset engine after VF switch | 1 | boolean |

On graphics IP 12.00 (Tiger Lake class) the PF must also set bit 8 (`GUEST_GTT_UPDATE_EN`) of `VIRTUAL_CTRL_REG`
(`0x10108c`) so that VFs may write their own GGTT entries.

## 4. PF/VF relay

The relay carries requests from the VF driver to the PF driver (things the GuC itself does not answer) through the GuC.

### 4.1 Transport

| Direction | Action | Layout after the header |
|-----------|--------|-------------------------|
| VF to GuC | `VF2GUC_RELAY_TO_PF` (`0x5103`) | relay id, relay message |
| GuC to PF | `GUC2PF_RELAY_FROM_VF` (`0x5100`, event) | VFID, relay id, relay message |
| PF to GuC | `PF2GUC_RELAY_TO_VF` (`0x5101`) | VFID, relay id, relay message |
| GuC to VF | `GUC2VF_RELAY_FROM_PF` (`0x5102`, event) | relay id, relay message |

The relay message is itself an HXG message (GuCHuC.md 8.5) of at most (CT maximum message length - 3) dwords. The relay
id is chosen by the sender of the request (xe: an incrementing counter) and copied into the reply.

### 4.2 Request/response rules

1. The VF sends a request and waits up to 2.5 s.
2. The PF replies with an HXG response, a failure (error code below, plus a hint), `BUSY` (still working: keep waiting) or
   `RETRY` (resend the same request).
3. Relay error codes follow errno numbering: 0 undisclosed, 1 operation not permitted, 13 permission denied, 22 invalid
   argument, 56 invalid request code, 61 no data, 71 protocol error, 90 message too large. In production builds xe hides
   the details and always answers "undisclosed" with hint 0.

Relay interface version 1.0.

### 4.3 Relay actions

| Action | Code | Request | Response |
|--------|------|---------|----------|
| `VF2PF_HANDSHAKE` | `0x0001` | dword 1: wanted major 31:16, minor 15:0 (0.0 = latest) | dword 1: agreed major 31:16, minor 15:0; 0.0 is invalid |
| `VF2PF_QUERY_RUNTIME` | `0x0101` | header DATA0 = maximum pairs (0 = no limit); dword 1 = start index | header DATA0 = pairs returned; dword 1 = pairs remaining; then (register offset, value) pairs |
| debug test loop | `0xDEB1` | opcode in DATA0: 0 nothing, `0xB` answer BUSY, `0xD` answer RETRY, `0xE` echo, `0xF` fail | debug builds only (range `0xDEB0`..`0xDEFF`) |

### 4.4 Run-time registers

A VF cannot read fuse and topology registers directly. The PF reads them once at start and serves them through
`QUERY_RUNTIME`; xe's VF asks in pages of up to 16 pairs and returns 0 for any other register in that set.

| Graphics IP | Registers served |
|-------------|------------------|
| 12.00 (Tiger Lake class) | `0x0d00`, `0x9118`, `0x9134`, `0x9138`, `0x913c`, `0x9140`, `0xc1dc` |
| 12.55 (ATS-M) | `0x0d00`, `0x9118`, `0x911c`, `0x9134`, `0x913c`, `0x9140`, `0x9144`, `0xc1dc` |
| 12.60 (PVC) | `0x0d00`, `0x9118`, `0x9134`, `0x913c`, `0x9140`, `0x9144`, `0x9148`, `0xc1dc` |
| 12.70 .. 12.74 | `0x0d00`, `0x9114`, `0x9118`, `0x911c`, `0x9134`, `0x913c`, `0x9140`, `0x9144`, `0x9148`, `0xc1dc` |
| 20.xx | the 12.70 list plus `0x914c`, `0x9150`, `0x9154` |
| 30.xx | the 20.xx list plus `0x9130` |
| 35.xx | `0x0d00`, `0x9114`, `0x9118`, `0x9130`, `0x9134`, `0x913c`, `0x9140`, `0x9144`, `0x9148`, `0x914c`, `0x9150`, `0x9154`, `0x915c`, `0x9160`, `0x9170` |

(`0x0d00` is `RPM_CONFIG0` (timestamp clock), `0x9114`..`0x9170` the fuse mirrors and topology registers (for example
`0x9118` `MIRROR_FUSE3`, `0x9130` L3-bank enable, `0x9134` EU enable, `0x9170` service-copy enable), and `0xc1dc`
`HUC_KERNEL_LOAD_INFO`, so a VF can see whether the HuC is authenticated. Their fields are in the per-generation register
companions.)

## 5. Doorbells and context ids

The PF hands each VF a contiguous range of global guc_ids (`0x8A0B` + `0x0004`) and of doorbells (`0x8A0A` + `0x0006`).
Inside a VF the ids start at 0; the GuC adds the base. xe's VF driver does not use doorbells (it submits with CT messages
like the PF), so doorbells only matter for other guest drivers. xe gives doorbells only on request; the automatic "fair"
share is zero.

## 6. VF control, function-level reset

### 6.1 Commands and notifications

`PF2GUC_VF_CONTROL` commands: 1 pause, 2 resume, 3 stop, 4 FLR start, 5 FLR finish.

`GUC2PF_VF_STATE_NOTIFY` (`0x5106`: VFID, event): 1 = VFs were enabled (sent with VFID 0) or an FLR was requested by PCI
(sent with the VF's id); 2 FLR done; 3 pause done; 4 fix-up done (migration, section 9).

### 6.2 FLR sequence

1. The PCI function-level reset of a VF is seen by the GuC, which sends `VF_STATE_NOTIFY(vf, 1)`.
2. The PF sends `VF_CONTROL(vf, FLR_START)`. On PVC (several tiles) it is sent to the GuC of every GT.
3. The GuC stops the VF's contexts and answers `VF_STATE_NOTIFY(vf, 2)` (FLR done).
4. The PF cleans up:
   - rewrites every entry of the VF's GGTT range to "present, address 0, VFID = this VF" (VFID is GGTT PTE bits 11:2;
     the PF assigns a range to a VF by writing such entries in the first place);
   - clears the VF's local memory (on discrete parts, with a copy-engine clear);
   - drops its cached run-time data and adverse-event counters for that VF;
   - zeroes the VF's four `VF_SW_FLAG` registers (and `MED_VF_SW_FLAG` on the media GT) through the VF's register window
     in the PF BAR: VF n's copy of a register sits at `offset + n x stride`, stride `0x400` when graphics IP > 12.00, else
     `0x1000`.
5. The PF sends `VF_CONTROL(vf, FLR_FINISH)`.

### 6.3 State machine and timeouts (xe)

Stable states: ready, paused, stopped; each transition has a "work in progress" sub-state. A rejected `VF_CONTROL`
moves the VF to "mismatch" (only a later FLR recovers it); "busy" requeues the step.

| Wait | Timeout |
|------|---------|
| GuC's FLR-done after FLR start | 0.5 s |
| GuC's pause-done after pause | 0.5 s |
| whole FLR | 5 s |
| config reset during FLR | 5 s |
| restore during migration | 20 s |
| any other step | 1 s |

## 7. Memory-based interrupts (memirq)

A VF has no interrupt registers of its own on graphics IP >= 12.50 (and the PF uses the same scheme when it runs with
MSI-X on Xe2 and later). Instead the hardware and the GuC write interrupt status into memory.

### 7.1 Page layout (4 KiB, system memory, uncached, GGTT-mapped)

| Offset | Size | Content |
|--------|------|---------|
| `0x000` | 16 bytes per unit, units indexed by the GT-interrupt-dword bit of the source | status report: one byte per vector bit, `0xFF` when that bit fired |
| `0x400` | 1 byte per unit | source report: `0xFF` when that unit has status pending |
| `0x440` | 4 bytes | enable mask the engines load into their `RING_IMR` (xe: `GT_MI_USER_INTERRUPT` only) |

With MSI-X there is one such page per engine instance and one for each GuC.

### 7.2 Programming

1. Engines: each logical ring context carries, at dword `0x50`, a load-register-from-memory of `RING_IMR` from the mask at
   `0x440`, and at dword `0x55` a load-register-immediate of `RING_INT_STATUS_RPT_PTR` (engine base + `0xac`) and
   `RING_INT_SRC_RPT_PTR` (engine base + `0xa4`) with the GGTT addresses of the engine's status and source slots. With
   MSI-X, dword `0x5a` also loads `CS_INT_VEC` (engine base + `0x1b8`) with `vector << 16 | vector`.
2. GuC: send the self-config KLVs (GuCHuC.md 8.6) `0x0901` = page + `0x400` + unit and `0x0900` = page + 16 x unit, unit
   25 for the primary GuC and 24 for the media GuC.
3. A VF using memirq does not touch `GUC_SG_INTR_ENABLE`/`MASK`.

### 7.3 Handling

1. On the (single) interrupt, scan the source bytes. For each unit marked `0xFF`, clear it and read its 16 status bytes.
2. GuC unit: byte 15 is `GUC2HOST` (drain the G2H ring; xe drains whenever the GuC unit fired), byte 0 is software
   interrupt 0, which means "this VF was migrated" (section 9); clear it after handling.
3. Engine units: byte 0 is the user interrupt.
4. A non-zero byte other than `0xFF` is logged as unexpected and still treated as set.

## 8. Local memory translation table (LMTT, discrete parts)

The PF maps each VF's local-memory range (what the VF sees as offset 0 of its LMEM) to real VRAM through the LMTT.

| Layout | Used on | Structure |
|--------|---------|-----------|
| 2-level | graphics IP < 12.60 | root: 64 entries of 32 bits, indexed by VFID (entry 0 unused); entry: bits (HAW-13):4 = address of the VF's page table / 64 KiB, bit 0 valid. Page table: one 32-bit entry per 2 MiB: bits (HAW-17):5 = VRAM address / 2 MiB, bit 0 valid. HAW = 35 (32 GiB per VF; 37 = 128 GiB with a build option) |
| multi-level | graphics IP >= 12.60 | three levels, HAW 48. Root (level 2): 64 64-bit entries by VFID. Level 1: 8192 64-bit entries, one per 32 GiB. Level 0: 16384 32-bit entries, one per 2 MiB. Directory entries: bits 35:4 = next table / 64 KiB, bit 0 valid. Leaf: bits 31:5 = VRAM address / 2 MiB, bit 0 valid |

All tables live in VRAM, 64 KiB aligned. The root is published in `LMEM_CFG`: bit 31 `LMEM_EN`, bits 30:0 root address /
64 KiB. Register: `0xcf58` before Xe2; `0x48b0` from Xe2 (a multicast register, write all instances); `0x1448b0`
(`MERT_LMEM_CFG`) on Crescent Island. After changing entries, invalidate with a full GuC TLB invalidation on every GuC of
that tile.

## 9. VF migration

Requires memirq and VF ABI >= 1.27.0. Save/restore of a VF's GuC state needs firmware >= 70.25.0.

### 9.1 What the PF saves

1. GuC state: `PF2GUC_SAVE_RESTORE_VF(save, vf, 0, 0, 0)` returns the size needed; then save into a buffer of that size.
2. The VF's GGTT entries.
3. The four `VF_SW_FLAG` registers.
4. The VF's local memory, copied in chunks of up to 512 MiB, 5 s per chunk.

### 9.2 Restore sequence (destination)

1. PF pauses the VF (`VF_CONTROL` pause; the GuC answers "pause done").
2. PF restores GGTT entries, registers and memory, then `SAVE_RESTORE_VF(restore, ...)` with the GuC blob.
3. PF resumes the VF. The GuC keeps the VF's submissions blocked ("fix-up pending") and raises software interrupt 0 (GuC
   vector bit 0, delivered through memirq).
4. VF driver: send `VF2GUC_RESFIX_START` (`0x550F`) with a non-zero marker in header DATA0 bits 27:16.
5. VF driver: query the configuration again (2.3). The GGTT range may have moved; shift every GGTT mapping by the
   difference. Fix the GGTT addresses that live inside context images: each LRC's hardware status page pointer, and the
   memirq pointers of 7.2 in the default contexts.
6. VF driver: send `VF2GUC_RESFIX_DONE` (`0x5508`) with the same marker. The GuC unblocks the VF and tells the PF
   (`VF_STATE_NOTIFY` fix-up done).
7. If the VF was migrated again during 5, `RESFIX_DONE` fails with `VF_MIGRATED` (`0x107`); start again at 4.

Before VF ABI 1.27.0 the marker did not exist (`RESFIX_DONE` without data, no `RESFIX_START`). When the primary GT restores
the compression (CCS) data, xe runs the media GT's recovery after the primary GT's.

## 10. Open questions

- The meaning of "schedule if idle" before firmware 70.12 is only described as different. Not needed: xe requires GuC
  70.29.2 or later, so no supported firmware has the old meaning.
- How the GuC divides engine time between VFs beyond the quantum and priority KLVs is not documented. Firmware-internal:
  the PF driver controls it only through the KLVs of 3.2 and 3.4.
- None of this was tried on hardware.
