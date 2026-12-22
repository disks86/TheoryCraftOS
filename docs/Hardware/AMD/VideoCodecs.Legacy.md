# AMD video engines: the `radeon` kernel driver's VCE and UVD paths, and Mesa r600

Companion of [VideoCodecs.md](VideoCodecs.md). The main document follows the `amdgpu` kernel driver and Mesa radeonsi. This file
covers the older paths that drive the same or earlier hardware:

- Part 1: the `radeon` kernel driver's VCE 1.0 (Tahiti, Pitcairn, Verde, Aruba) and VCE 2.0 (Bonaire, Hawaii, Kaveri, Kabini,
  Mullins) support: firmware, memory windows, start, rings, command-stream checker, clocks and power. Where it differs from
  `amdgpu` both are given.
- Part 2: the `radeon` UVD command-stream checker, the kernel's own messages and the UVD/VCE clock PLLs of R600 to CIK. (The UVD
  bring-up registers and start sequence of `radeon` are in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 8.)
- Part 3: Mesa's r600 Gallium driver, which runs UVD decode (and nominally VCE encode) on R600 to Northern Islands GPUs and on
  the Aruba APU.

Sources (Linux 21eda3ea, `drivers/gpu/drm/radeon/`): `radeon_vce.c`, `vce_v1_0.c`, `vce_v2_0.c`, `radeon_uvd.c`, `radeon_asic.c`,
`radeon.h`, `si.c`, `cik.c`, `ni.c`, `evergreen.c`, `rv770.c`, `r600.c`, `kv_dpm.c`, `ppsmc.h`, `sid.h`, `cikd.h`, `nid.h`,
`evergreend.h`, `rv770d.h`, `r600d.h`. Mesa 3a97c266 (`src/gallium/drivers/r600/`): `r600_uvd.c`, `radeon_uvd.c`, `radeon_uvd.h`,
`radeon_video.c`, `radeon_video.h`, `radeon_vce.c`, `radeon_vce.h`. linux-firmware (`radeon/TAHITI_vce.bin`,
`radeon/BONAIRE_vce.bin`), inspected with a header-parsing script only (never loaded or run).

Register names are as in the `radeon` headers; byte addresses are MMIO byte offsets unless "SMC" is written, in which case the
address is in the SMC-indexed space (`RREG32_SMC`/`WREG32_SMC`).

## Part 1: `radeon` VCE 1.0 and 2.0

### 1.1 Chips, firmware and versions

| Chip | VCE | Firmware file | Signature chip id | Clock routine |
|---|---|---|---|---|
| Tahiti | 1.0 | `radeon/TAHITI_vce.bin` | 0x01000014 | `si_set_vce_clocks` (VCE PLL) |
| Verde | 1.0 | `radeon/TAHITI_vce.bin` | 0x01000015 | `si_set_vce_clocks` |
| Pitcairn | 1.0 | `radeon/TAHITI_vce.bin` | 0x01000016 | `si_set_vce_clocks` |
| Aruba (Trinity/Richland APU) | 1.0 | `radeon/TAHITI_vce.bin` | 0x01000017 | `tn_set_vce_clocks` (direct divider) |
| Bonaire, Hawaii | 2.0 | `radeon/BONAIRE_vce.bin` | - | `cik_set_vce_clocks` (direct divider) |
| Kaveri, Kabini, Mullins | 2.0 | `radeon/BONAIRE_vce.bin` | - | `cik_set_vce_clocks`; VCE power gating through the SMU |

Oland and Hainan have no VCE (`has_vce` false; Oland keeps UVD). `amdgpu` agrees for Oland and Hainan, but supports VCE only on SI
and CIK discrete parts and the CIK APUs: it has no Aruba support at all (Aruba is a Northern Islands-generation APU that only
`radeon` drives).

The `radeon` firmware files have no amdgpu container header: they are raw images. The version is found by text search:

1. Search the image for the text `[ATI LIB=VCEFW,`; after it, read three decimal numbers of up to two digits separated by dots and
   closed by `]` (major.minor.binary). Missing text or numbers: the firmware is refused.
2. Search for `[ATI LIB=VCEFWSTATS,`; after it, read one number of up to two digits closed by `]`: the feedback (statistics)
   version.
3. Version word = major << 24 | minor << 16 | binary << 8 (the same packing `amdgpu` uses, section 8.3 of the main document).
4. Only 40.2.2, 50.0.1 and 50.1.2 are accepted; any other version fails the initialisation (VCE is then disabled; for Aruba the
   driver clears `has_vce`).

The files in linux-firmware (as inspected): `TAHITI_vce.bin` is 48424 bytes, version text 50.0.1, statistics version 17;
`BONAIRE_vce.bin` is 78248 bytes, version 40.2.2, statistics version 15. `amdgpu` uses different files (`amdgpu/vce_1_0_0.bin`
with an amdgpu header, `amdgpu/bonaire_vce.bin` and the other per-chip names) and decodes the version from the header word instead.

### 1.2 VCE 1.0 signature block (Tahiti, Pitcairn, Verde, Aruba)

`TAHITI_vce.bin` starts with the signature table that section 8.2 of the main document describes for `amdgpu`'s `vce_1_0_0.bin`:
offset (int32), length (uint32), number of entries (int32), then 8 entries of {chip id, key select, nonce[4], sigval[4]} (40 bytes
each), 332 bytes in all. In the linux-firmware copy: offset 0, length 47744, 5 entries with chip ids 0x01000014, 0x01000015,
0x01000016, 0x01000017 and 0x01000018 (no driver maps a chip to 0x01000018).

Loading (done on every resume, into the CPU mapping of the VCPU buffer):

1. Pick the entry whose chip id matches the table above; no match fails the load.
2. At byte 192 of the buffer write the entry's 16-byte nonce; at byte 208 the dword length + 64; the next 44 bytes are zero.
3. Copy the file from byte 332 on (file size - 332 bytes; 48092 bytes for the file above) to byte 256 of the buffer.
4. At byte 192 + length + 64 write the entry's 16-byte sigval (this lands inside the copied tail when the file is longer than
   length + 332, as it is here).
5. Keep the entry's key select for the start sequence.

Disagreement: `amdgpu` copies `ucode_size - 8` bytes (quirk 19 of the main document); `radeon` copies exactly the bytes after the
table. Both leave the firmware proper at byte 256.

### 1.3 VCPU buffer

`RADEON_MAX_VCE_HANDLES` is 16.

| Version | Firmware window | Stack window | Data window | Buffer placement |
|---|---|---|---|---|
| VCE 1.0 | 256 KiB | 64 KiB | 7808 x 17 = 132736 bytes (not rounded up) | VRAM, any address |
| VCE 2.0 | 256 KiB | 64 KiB | 23552 x 16 = 376832 bytes | VRAM |

`amdgpu` rounds the VCE 1.0 data window up to 32 KiB (`7808 x 17` aligned to 32 KiB = 135168) and uses 24 KiB x 17 = 417792 bytes
for VCE 2.0. The windows are the firmware's view; both sizes work because the firmware only uses what the session count needs.

VCE 2.0 copies the whole raw file to offset 0 of the buffer; the firmware window starts at offset 0 (`VCE_VCPU_CACHE_OFFSET0` =
buffer address & 0xff, which is 0 for a 256-byte aligned buffer) and the 40-bit BAR holds the rest of the address.

### 1.4 Registers

Byte addresses (`sid.h` for SI and Aruba, `cikd.h` for CIK; `cikd.h` defines only the CIK-specific ones, and the CIK start, ring and
soft-reset code is the shared `vce_v1_0.c`, which takes `VCE_STATUS`, `VCE_VCPU_CNTL`, `VCE_SOFT_RESET` and the ring registers from
`sid.h`). They equal the `amdgpu` `vce_1_0_d.h` / `vce_2_0_d.h` dword offsets
x 4.

| Register | SI / Aruba | CIK |
|---|---|---|
| `VCE_STATUS` | 0x20004 | 0x20004 |
| `VCE_VCPU_CNTL` (bit 0 `CLK_EN`) | 0x20014 | 0x20014 |
| `VCE_VCPU_CACHE_OFFSET0`, `SIZE0`, `OFFSET1`, `SIZE1`, `OFFSET2`, `SIZE2` | 0x20024, 0x20028, 0x2002C, 0x20030, 0x20034, 0x20038 | same |
| `VCE_VCPU_SCRATCH7` | 0x200DC | - |
| `VCE_SOFT_RESET` (bit 0 `ECPU`, bit 2 `FME`) | 0x20120 | 0x20120 |
| `VCE_RB_BASE_LO2`, `BASE_HI2`, `SIZE2`, `RPTR2`, `WPTR2` | 0x2016C, 0x20170, 0x20174, 0x20178, 0x2017C | same |
| `VCE_RB_BASE_LO`, `BASE_HI`, `SIZE`, `RPTR`, `WPTR` | 0x20180, 0x20184, 0x20188, 0x2018C, 0x20190 | same |
| `VCE_CLOCK_GATING_A` (bit 16 `CGC_DYN_CLOCK_MODE`) | 0x202F8 | 0x202F8 |
| `VCE_CLOCK_GATING_B` | 0x202FC | 0x202FC |
| `VCE_CGTT_CLK_OVERRIDE` | - | 0x207A0 |
| `VCE_UENC_CLOCK_GATING` | 0x205BC | 0x207BC |
| `VCE_UENC_REG_CLOCK_GATING` | 0x205C0 | 0x207C0 |
| `VCE_FW_REG_STATUS` (bit 0 `BUSY`, bit 3 `PASS`, bit 11 `DONE`) | 0x20E10 | - |
| `VCE_LMI_FW_START_KEYSEL` | 0x20E18 | - |
| `VCE_LMI_FW_PERIODIC_CTRL` | 0x20E20 | - |
| `VCE_SYS_INT_EN` (bit 3 trap) | - | 0x21300 |
| `VCE_LMI_VCPU_CACHE_40BIT_BAR` | - | 0x2145C |
| `VCE_LMI_CTRL2` | 0x20E74 | 0x21474 |
| `VCE_LMI_CTRL` | 0x20E98 | 0x21498 |
| `VCE_LMI_VM_CTRL` | 0x20EA0 | 0x214A0 |
| `VCE_LMI_SWAP_CNTL`, `SWAP_CNTL1` | 0x20EB4, 0x20EB8 | 0x214B4, 0x214B8 |
| `VCE_LMI_CACHE_CTRL` | 0x20EF4 | 0x214F4 |
| `SRBM_SOFT_RESET.SOFT_RESET_VCE` | - | bit 24 |

### 1.5 Resume (memory controller and firmware windows)

VCE 1.0 (`vce_v1_0_resume`, SI and Aruba):

1. `VCE_CLOCK_GATING_A` bit 16 = 0; `VCE_UENC_CLOCK_GATING` = 0x1FF000 under mask 0xFF9FF000 (bits 20:12 set, 31:23 cleared, 22:21 and
   11:0 kept); `VCE_UENC_REG_CLOCK_GATING` bits 5:0 = 0x3F; `VCE_CLOCK_GATING_B` = 0.
2. `VCE_LMI_FW_PERIODIC_CTRL` |= 4.
3. `VCE_LMI_CTRL` = 0x00398000; `VCE_LMI_CACHE_CTRL` bit 0 = 0; `VCE_LMI_SWAP_CNTL` = 0; `VCE_LMI_SWAP_CNTL1` = 0;
   `VCE_LMI_VM_CTRL` = 0.
4. `VCE_VCPU_SCRATCH7` = 16 (sessions).
5. Windows with absolute addresses masked with 0x7FFFFFFF: offset0 = (buffer + 256) & 0x7FFFFFFF, size0 = 256 KiB; offset1 =
   offset0's address + 256 KiB, size1 = 64 KiB; offset2 = that + 64 KiB, size2 = the data size above.
6. `VCE_LMI_CTRL2` bit 8 = 0.
7. `VCE_LMI_FW_START_KEYSEL` = the key select of 1.2.
8. Poll `VCE_FW_REG_STATUS.DONE` up to 10 times, sleeping 10 ms before each read; time out with an error.
9. Require `VCE_FW_REG_STATUS.PASS`, else the firmware is rejected.
10. Poll until `BUSY` clears, 10 x 10 ms.
11. Clock-gating initialisation (1.8).

Disagreements with `amdgpu` (section 7.5 of the main document): `amdgpu` skips steps 1-10 when `VCE_LMI_FW_START_KEYSEL` already
reads non-zero (the firmware was validated before and a second validation fails); `radeon` always validates. `amdgpu` writes the
window offsets without the 0x7FFFFFFF mask and requires a 32 KiB-aligned buffer. The mask only matters for buffers above 2 GiB of
the GPU address space.

VCE 2.0 (`vce_v2_0_resume`, CIK):

1. Clock gating and LMI as VCE 1.0 steps 1 and 3 but `VCE_CLOCK_GATING_B` = 0xF7 and no periodic-control or scratch write.
2. `VCE_LMI_VCPU_CACHE_40BIT_BAR` = buffer address >> 8.
3. offset0 = buffer address & 0xFF, size0 = 256 KiB; offset1 = offset0 + 256 KiB (relative), size1 = 64 KiB; offset2 = offset1 +
   64 KiB, size2 = the data size (masked with 0x7FFFFFFF like VCE 1.0).
4. `VCE_LMI_CTRL2` bit 8 = 0; `VCE_SYS_INT_EN` |= bit 3 (trap interrupt).
5. Clock-gating initialisation (1.8).

### 1.6 Start (both versions: `vce_v1_0_start`)

1. `VCE_STATUS` bit 0 = 1 (busy).
2. Ring 1: `VCE_RB_RPTR` = `VCE_RB_WPTR` = the ring's write pointer; `VCE_RB_BASE_LO` = ring address bits 31:0, `BASE_HI` =
   bits 63:32; `VCE_RB_SIZE` = ring size in dwords.
3. Ring 2: the same with the `*2` registers.
4. `VCE_VCPU_CNTL.CLK_EN` = 1.
5. `VCE_SOFT_RESET` |= ECPU | FME; wait 100 ms; clear both.
6. Firmware check, up to 10 attempts: poll `VCE_STATUS` bit 1 (firmware loaded) up to 100 times, 10 ms apart; if it never sets,
   pulse ECPU reset (set, 10 ms, clear, 10 ms) and try again.
7. `VCE_STATUS` bit 0 = 0. If all attempts failed, return an error.

`radeon` uses this sequence for CIK too, so VCE 2.0 under `radeon` also pulses FME. `amdgpu`'s VCE 2.0 start pulses ECPU only and
programs `VCE_CGTT_CLK_OVERRIDE` = 7 first. There is no `radeon` stop sequence: the engine is left running and power-gated or
reset with the GPU.

### 1.7 Rings, fences and semaphores

Two rings (`TN_RING_TYPE_VCE1_INDEX`, `VCE2_INDEX`) of 4096 bytes each, both using the ring functions of 1.6; the hardware read and
write pointers are `VCE_RB_RPTR`/`WPTR` for ring 1 and `VCE_RB_RPTR2`/`WPTR2` for ring 2. The NOP is `VCE_CMD_NO_OP` (0).

Command words (`radeon.h`): `NO_OP` 0, `END` 1, `IB` 2, `FENCE` 3, `TRAP` 4, `IB_AUTO` 5, `SEMAPHORE` 6.

| Operation | Dwords |
|---|---|
| IB | `IB`, address bits 31:0, address bits 63:32, length in dwords |
| Fence | `FENCE`, address bits 31:0, address bits 63:32, sequence, `TRAP`, `END` |
| Semaphore | `SEMAPHORE`, (address >> 3) & 0xFFFFF, (address >> 23) & 0xFFFFF, 0x01003000 \| wait (1 = wait, 0 = signal); a signal also appends `END` |
| Ring test | `END`; pass when the read pointer moves |

`amdgpu` has no VCE semaphores (it orders rings with the scheduler instead) and does not append `END` to a fence on VCE 1/2.

IB test: two IBs from the kernel's IB pool, each padded with zeros to 1024 dwords.

- Create (handle 1): session packet (0x0C, 0x00000001, handle); create packet (0x30, 0x01000001, then 0, 0x42, 0x0A, 1, 0x80,
  0x60, 0x100, 0x100, 0x0C, 0); feedback packet (0x14, 0x05000005, dummy address bits 63:32, bits 31:0, 1), the dummy address being
  1024 bytes into the IB.
- Destroy: session packet, the same feedback packet, destroy packet (0x08, 0x02000001). The test waits for the destroy IB's fence.

### 1.8 Clock gating

`radeon` enables VCE medium-grain clock gating (MGCG) only when the chip's `cg_flags` carry `RADEON_CG_SUPPORT_VCE_MGCG`: Aruba,
Tahiti, Pitcairn, Verde, Bonaire, Hawaii, Kaveri, Kabini and Mullins all set it.

VCE 1.0 (`vce_v1_0_enable_mgcg`):

| State | `VCE_CLOCK_GATING_A` | `VCE_UENC_CLOCK_GATING` | `VCE_UENC_REG_CLOCK_GATING` |
|---|---|---|---|
| Enable | \|= bit 16 (dynamic mode) | &= ~0x1FF000, \|= 0xFF800000 | &= ~0x3FF |
| Disable | &= ~bit 16 | \|= 0x1FF000, &= ~0xFF800000 | \|= 0x3FF |

VCE 1.0 initialisation (`vce_v1_0_init_cg`, end of resume): `CLOCK_GATING_A` |= bit 16; `CLOCK_GATING_B` |= 0x1E and &=
~0xE100E1; `UENC_CLOCK_GATING` &= ~0xFF9FF000; `UENC_REG_CLOCK_GATING` &= ~0x3FF.

VCE 2.0 (`vce_v2_0_enable_mgcg`): enabling with MGCG support writes the software-gating values, disabling writes the "dynamic"
values (the names in the driver are the opposite of what the call means; the values are what matter):

| Register | Enable (software gating) | Disable (dynamic) |
|---|---|---|
| `VCE_CLOCK_GATING_B` | \|= 0xE70000, &= ~0x1FF | \|= 0xE7, &= ~0xE70000 |
| `VCE_UENC_CLOCK_GATING` | \|= 0x3FF000, &= ~0xFF000000 | \|= 0x1FF000, &= ~0xFF800000 |
| `VCE_UENC_REG_CLOCK_GATING` | \|= 0x3F | &= ~0x3FF |
| `VCE_CGTT_CLK_OVERRIDE` | = 7 | = 0 |

VCE 2.0 initialisation (`vce_v2_0_init_cg`): `CLOCK_GATING_A` bits 11:0 = 4 << 4 (gate delay 0, off delay 4), then |= 0x40000
(`CGC_UENC_WAIT_AWAKE`); `UENC_CLOCK_GATING` bits 11:0 = 4 << 4; `CLOCK_GATING_B` |= 0x10, &= ~0x100000. These match `amdgpu`'s
VCE 2.0 start step 2 (main document 7.5).

### 1.9 Command-stream checker

`radeon` runs VCE IBs in physical mode only (no VM path), so it parses and patches every user IB. The packet format is the one in
section 10.5 of the main document and part 3 of [VideoCodecs.EncodeCommands.md](VideoCodecs.EncodeCommands.md).

1. Walk the packets: each starts with its size in bytes (at least 8 and a multiple of 4) and its command id. A packet after a
   destroy packet fails the IB.
2. Session packet (0x00000001): its dword 2 is the handle. If the handle is in the table and belongs to this DRM file, use that
   slot; if it belongs to another file, fail. If it is not in the table, claim a free slot (16 slots) for this file and mark it as
   allocated in this IB; with no free slot, fail.
3. Every packet must come after a session packet (the slot index must be known), or the IB fails.
4. Accepted commands and their buffer checks ("reloc lo/hi": the dword positions, counted from the packet start, of the address
   pair that is patched; the user puts the buffer's relocation index x 4 in the hi dword and the offset in the lo dword, and the
   kernel replaces them with the absolute address and checks that at least `size` bytes remain in the buffer from that address):

| Id | Packet | Check |
|---|---|---|
| 0x00000002 | task info | none |
| 0x01000001 | create | allowed only in the IB that allocated the slot; stores size = dword 8 x dword 10 x 8 x 3 / 2 |
| 0x04000001, 0x04000002, 0x04000005, 0x04000007, 0x04000008, 0x04000009 | config extension, pic control, rate control, motion estimation, RDO, VUI | none |
| 0x03000001 | encode | luma: lo 10, hi 9, size = stored size; chroma: lo 12, hi 11, size = stored size / 3 |
| 0x02000001 | destroy | none (marks the IB as destroying) |
| 0x05000001 | context buffer | lo 3, hi 2, size = stored size x 2 |
| 0x05000004 | bitstream buffer | lo 3, hi 2, size = packet dword 4 |
| 0x05000005 | feedback buffer | lo 3, hi 2, size = 4096 |

   Any other id fails the IB. `amdgpu` additionally accepts the auxiliary buffer (0x05000002), clock table (0x05000009), hw config
   (0x0500000C) and MV buffer (0x0500000D) packets and sizes the encode buffers from pitch and height (section 10.5 of the main
   document); under `radeon` an IB that carries them is rejected.
5. Relocation: the index must lie inside the relocation chunk; the patched address must be below the buffer's end, and the space
   left must be at least the size.
6. At the end: a slot allocated in this IB without a create packet fails the IB (-ENOENT). After a successful IB with a destroy
   packet, or after any failure in an IB that allocated the slot, the handle is freed.

### 1.10 Clocks and power

- On every submission (`radeon_vce_note_usage`) the idle timer (1000 ms) is re-armed. If the engine was idle: with DPM,
  `radeon_dpm_enable_vce(true)` (the DPM code selects the VCE power level `RADEON_VCE_LEVEL_AC_ALL`); without DPM,
  `radeon_set_vce_clocks(evclk 53300, ecclk 40000)` (units of 10 kHz: 533 MHz and 400 MHz).
- When the timer fires and neither VCE ring has outstanding fences: with DPM, `radeon_dpm_enable_vce(false)`; otherwise
  `radeon_set_vce_clocks(0, 0)`. Otherwise the timer is re-armed.
- Suspend fails with -EINVAL while any VCE handle is open; otherwise nothing is saved, and resume copies the firmware into the
  buffer again (with the VCE 1.0 signature block) before the start sequence.
- Kaveri, Kabini, Mullins (`kv_dpm.c`): VCE power gating through the SMU when the platform reports it: gate sends
  `PPSMC_MSG_VCEPowerOFF` (0x10E); ungate sends `PPSMC_MSG_VCEPowerON` (0x10F) and then re-runs the VCE 2.0 resume and the start
  of 1.6. VCE DPM: `PPSMC_MSG_VCEDPM_Enable` (0x15A) / `Disable` (0x15B), level mask `PPSMC_MSG_VCEDPM_SetEnabledMask` (0x12E); the
  levels come from the VBIOS VCE clock-voltage table (evclk per level, post divider from the AtomBIOS divider query, see
  [AtomBios.md](AtomBios.md)).

VCE PLL on SI (`si_set_vce_clocks`; SMC registers): `CG_VCEPLL_FUNC_CNTL` 0xC0030600 (bit 0 `RESET`, bit 1 `SLEEP`, bit 2
`BYPASS_EN`, bit 3 `CTLREQ`, bits 10:9 `VCO_MODE`, bits 21:16 `REF_DIV`, bit 30 `CTLACK`, bit 31 `CTLACK2`), `_2` 0xC0030601 (bits
6:0 `PDIV_A` = EVCLK post divider, bits 14:8 `PDIV_B` = ECCLK post divider, bits 24:20 `EVCLK_SRC_SEL`, bits 29:25 `ECCLK_SRC_SEL`),
`_3` 0xC0030602 (bits 24:0 `FB_DIV`), `_4` 0xC0030603, `_5` 0xC0030604 (bit 9 `RESET_ANTI_MUX`), `CG_VCEPLL_SPREAD_SPECTRUM`
0xC0030606 (bit 0 `SSEN`).

1. Both source selects = 1 (bypass clock); `BYPASS_EN` = 1.
2. If either clock is 0: `SLEEP` = 1 and stop (PLL off, clocks on the bypass).
3. Compute dividers (2.4) with VCO 125-250 MHz, feedback factor 16384, feedback mask 0x03FFFFFF, post divider 0-128, even above 5.
4. `RESET_ANTI_MUX` = 0; `VCO_MODE` = 3; `SLEEP` = 1 then 0; `RESET` = 0; wait 1 ms.
5. Control request handshake (2.4) on `CG_VCEPLL_FUNC_CNTL`.
6. `RESET` = 1; `SSEN` = 0; `FB_DIV` = the feedback divider; `REF_DIV` = 0; `PDIV_A`/`PDIV_B` = the post dividers; wait 15 ms.
7. `RESET` = 0; wait 15 ms; `BYPASS_EN` = 0; handshake again.
8. Both source selects = 16 (the PLL outputs); wait 100 ms.

CIK (`cik_set_vce_clocks`) and Aruba (`tn_set_vce_clocks`) program no PLL: they ask the AtomBIOS for a post divider for ECCLK (CIK
with the "default GPU clock" input flag, Aruba with the engine-PLL parameter), wait for `CG_ECLK_STATUS` bit 0 (up to 100 x 10 ms),
write the divider into `CG_ECLK_CNTL` bits 6:0 with bit 8 (`ECLK_DIR_CNTL_EN`) cleared, and wait for the status bit again.
`CG_ECLK_CNTL`/`CG_ECLK_STATUS` are SMC 0xC05000AC/0xC05000B0 on CIK and MMIO 0x620/0x624 on Aruba. EVCLK is not set on these.

## Part 2: `radeon` UVD outside the bring-up

### 2.1 Firmware and sessions

- Firmware file per chip as listed in [VideoCodecs.Sequences.md](VideoCodecs.Sequences.md) section 8 (Oland and Aruba use
  `TAHITI_uvd.bin`). For every CIK chip the driver first tries `radeon/bonaire_uvd.bin`, which carries the amdgpu common header
  (validated like the other `radeon` firmware with a header); if it is missing or invalid it falls back to the raw
  `radeon/BONAIRE_uvd.bin`.
- With the header, the version word is split as in the main document 8.3 (family bits 7:0, minor bits 15:8, major bits 31:24).
  The session count is 30 (`RADEON_MAX_UVD_HANDLES`) when major >= 1 and minor >= 0x37, else 10 (`RADEON_DEFAULT_UVD_HANDLES`); the
  raw images always get 10. (`amdgpu` uses 40 sessions from 1.80 on, a different threshold and maximum.)
- VCPU buffer (VRAM): GPU-page-aligned (firmware size + 8) + stack (200 KiB) + heap (256 KiB) + 50 KiB per session.
- Suspend: every open session is closed by a kernel destroy message (2.3), waited for, and its slot cleared; nothing is saved, so
  user-mode decoders lose their sessions across suspend. (`amdgpu` saves the VCPU buffer instead, main document 15.5.)

### 2.2 Command-stream checker

`radeon` parses every UVD IB (no VM). It is stricter than `amdgpu`'s in some places and looser in others:

1. The IB length must be a multiple of 16 dwords and the submission must carry a relocation chunk.
2. Only type-0 and type-2 packets. Type-0 packets may write `UVD_GPCOM_VCPU_DATA0` (0xEF10), `DATA1` (0xEF14), `CMD` (0xEF0C),
   `UVD_ENGINE_CNTL` (0xEF18) and `UVD_NO_OP` (0xEFFC) only.
3. A `CMD` write relocates the preceding `DATA0` (offset) / `DATA1` (relocation index x 4) pair: address = buffer start + offset,
   written back into `DATA0` (bits 31:0) and `DATA1` (bits 63:32). The command is the written value >> 1.
4. Commands 0-3 are size-checked against these minimums; 0x100 (bitstream) is accepted unchecked; any other command fails:

| Command | Buffer | Minimum |
|---|---|---|
| 0 | message | 2048 bytes |
| 1 | DPB | 32 MiB, replaced by the message's DPB size after a decode message |
| 2 | decoding target | 2048 x 1152 x 3 bytes, replaced by the computed image size after a decode message |
| 3 | feedback | 2048 bytes |

5. The space from the relocated address to the end of the buffer must not cross a 256 MB boundary (address bits 39:28 equal at both
   ends). Message (0) and feedback (3) must also be in the same 256 MB segment as the VCPU buffer.
6. Exactly one message per IB, and it must be the first command; the message offset must be 64-byte aligned.
7. Message handling (`msg[1]` type, `msg[2]` handle, which must be non-zero):
   - Create (0): codec check (below); the handle must not exist; take a free slot for this file and remember `msg[7] x msg[8]`
     (width x height) for the decode-load estimate (a stream of at least 720 x 576 counts as HD when the driver estimates the
     clocks it needs).
   - Decode (1): codec check; DPB minimum (below); the handle must exist and belong to this file (-ENOENT if absent).
   - Destroy (2): free the handle wherever it is.
   - Other types fail.
8. Codec check (`msg[4]`): H.264 (0) and VC-1 (1) everywhere; MPEG-2 (3) and MPEG-4 part 2 (4) only from Palm (UVD 2.2 on Sumo)
   onwards; anything else fails.
9. Decode message sizes (`msg[6]` width, `msg[7]` height, `msg[9]` DPB size, `msg[28]` pitch; `wmb` = width / 16, `hmb` =
   align(height / 16, 2), image = align(width x height x 3 / 2, 1024)): pitch must be >= width. Minimum DPB:
   - H.264: image x 17 + wmb x hmb x 17 x 192 + wmb x hmb x 32 (always 17 references, whatever the message says).
   - VC-1: image x 3 + wmb x hmb x 128 + wmb x 64 + wmb x 128 + align(max(wmb, hmb) x 7 x 16, 64).
   - MPEG-2: image x 3. MPEG-4: image x 3 + wmb x hmb x 64 + align(wmb x hmb x 32, 64).
   Then the DPB minimum becomes the message's DPB size and the target minimum becomes `image`.
10. A submission without a message command fails.

Differences from `amdgpu` (main document 10.4): `amdgpu` checks a 3556-byte message, limits width and height to 16-4096, derives
the H.264 reference count from the message, knows H.264 perf (7), MJPEG (8) and HEVC (16) and the context (0x206) and IT (0x204)
buffers, and does not require the 256 MB segment rule on UVD 5 and later. `radeon` drives UVD 1.0 to 4.2 only, so none of those
apply to it.

### 2.3 Kernel messages

The kernel sends its own create and destroy messages (ring IB test, and a dummy create/destroy pair to keep the VCPU from crashing
on back-to-back fences). The message is placed in the last page of the VCPU buffer and submitted as a 16-dword IB: `PACKET0(DATA0)`,
address bits 31:0, `PACKET0(DATA1)`, address bits 63:32, `PACKET0(CMD)`, 0, then five `PACKET0(UVD_NO_OP)`, 0 pairs.

- Create: dword 0 = 0xDE4 (message size), 1 = 0 (create), 2 = handle, 3-6 = 0, 7 = 0x780 (1920), 8 = 0x440 (1088), 9 = 0, 10 =
  0x01B37000 (DPB size), rest of the 1 KiB zero.
- Destroy: dword 0 = 0xDE4, 1 = 2, 2 = handle, rest zero.

### 2.4 UVD PLL (UPLL) and clocks

Divider search (`radeon_uvd_calc_upll_dividers`, shared by UVD and the SI VCE PLL). Inputs: wanted VCLK and DCLK (or EVCLK and
ECCLK), VCO range, feedback factor, feedback mask, post-divider minimum and maximum, the post-divider value above which it must be
even; the reference clock is the SPLL reference from the VBIOS.

1. Start the VCO at max(VCO minimum, VCLK, DCLK); step it by 100 (1 MHz in 10 kHz units) up to the maximum.
2. Feedback divider = VCO x factor / reference; if it exceeds the mask, stop searching.
3. For each clock: post divider = VCO / target; raise it to the minimum; if VCO / divider is still above the target, add 1; if it
   is above the "even" threshold and odd, add 1. If either divider exceeds the maximum, stop searching.
4. Score = (VCLK - VCO / vclk_div) + (DCLK - VCO / dclk_div); keep the lowest, stop at 0.
5. No candidate: fail.

Parameters per family:

| Family (routine) | VCO range (10 kHz) | Feedback factor | Feedback mask | Post divider | Even above |
|---|---|---|---|---|---|
| R600 to RS880 (`r600_set_uvd_clocks`) | 50000-160000 | reference divider + 1 (34 with a 100 MHz reference, else 4) | 0xFFF | 2-30 | never |
| RV770, RV710, RV730 (`rv770_set_uvd_clocks`) | 50000-160000 | 43663 | 0x03FFFFFE | 1-30 | never |
| RV740, Evergreen, Northern Islands (`evergreen_set_uvd_clocks`), SI (`si_set_uvd_clocks`) | 125000-250000 | 16384 | 0x03FFFFFF | 0-128 | 5 |
| Sumo, Palm, Aruba (`sumo_set_uvd_clocks`), CIK (`cik_set_uvd_clocks`) | no PLL: AtomBIOS post divider per clock | | | | |

UPLL registers: `CG_UPLL_FUNC_CNTL` (R600 byte 0x7E0, RV770/Evergreen 0x718, SI 0x634): bit 0 `RESET`, 1 `SLEEP`, 2 `BYPASS_EN`, 3
`CTLREQ`, bits 21:16 `REF_DIV`, bit 30 `CTLACK`, bit 31 `CTLACK2`; R600 also bits 15:4 `FB_DIV` and bit 29 `REFCLK_SRC_SEL`;
Evergreen `VCO_MODE` bit 9 only, SI bits 10:9. `CG_UPLL_FUNC_CNTL_2` (R600 0x7E4, RV770/Evergreen 0x71C, SI 0x638): bits 24:20
`VCLK_SRC_SEL`, 29:25 `DCLK_SRC_SEL`; R600/RV770 also `SW_HILEN` 3:0, `SW_LOLEN` 7:4, `SW_HILEN2` 11:8, `SW_LOLEN2` 15:12 (and on
R600 `DIVEN` bit 16, `DIVEN2` bit 17); Evergreen/SI instead `PDIV_A` 6:0 and `PDIV_B` 14:8. `CG_UPLL_FUNC_CNTL_3` (RV770/Evergreen
0x720, SI 0x63C): bits 24:0 `FB_DIV`. Evergreen/SI also `CG_UPLL_FUNC_CNTL_4` (Evergreen 0x854, SI 0x644, bit 17 `SPARE_ISPARE9`),
SI `CG_UPLL_FUNC_CNTL_5` 0x648 (bit 9 `RESET_ANTI_MUX`), `CG_UPLL_SPREAD_SPECTRUM` (Evergreen 0x79C, SI 0x650, bit 0 `SSEN`).

Control request handshake (`radeon_uvd_send_upll_ctlreq`): clear `CTLREQ`; wait 10 ms; set `CTLREQ`; poll up to 100 x 10 ms for
both `CTLACK` and `CTLACK2`; clear `CTLREQ` (also on timeout, which then fails).

Evergreen and SI sequence:

1. VCLK and DCLK source select = 1 (bypass); `BYPASS_EN` = 1.
2. Either clock 0: Evergreen sets `SLEEP` = 1; SI leaves the PLL in bypass. Stop.
3. Divider search (table above).
4. SI only: `RESET_ANTI_MUX` = 0.
5. `VCO_MODE` set (all mask bits); Evergreen: `SLEEP` = 1 then 0; SI: `SLEEP` = 0. `RESET` = 0; wait 1 ms; handshake.
6. `RESET` = 1; `SSEN` = 0; `FB_DIV`; `REF_DIV` = 0; `SPARE_ISPARE9` = 1 if the feedback divider >= 307200, else 0; `PDIV_A` =
   VCLK divider, `PDIV_B` = DCLK divider; wait 15 ms.
7. `RESET` = 0; wait 15 ms; `BYPASS_EN` = 0; handshake.
8. Source selects = 2 (PLL); wait 100 ms.

RV770 (not RV740, which uses the Evergreen routine): after the divider search, feedback divider |= 1 and both post dividers -= 1;
`FB_DIV` = 0x50000; clear `RESET` and `SLEEP`; set `BYPASS_EN`; set `FB_DIV` bit 0; handshake; `RESET` = 1; `REF_DIV` = 1; write the
high/low lengths (`SW_HILEN` = div / 2, `SW_LOLEN` = div / 2 + div % 2, the same for DCLK in `HILEN2`/`LOLEN2`); `FB_DIV` = the
divider; 15 ms; `RESET` = 0; 15 ms; `BYPASS_EN` = 0; clear `FB_DIV` bit 0; handshake; source selects = 2; 100 ms.

R600-RS880: source selects = 1; `BYPASS_EN` = 1 with `RESET`, `SLEEP`, `CTLREQ` cleared; from RS780 on also
`GFX_MACRO_BYPASS_CNTL` (0x30C0) bit 1 `UPLL_BYPASS_CNTL` = 1. Clock 0: `SLEEP` = 1, stop. Divider search; feedback divider >>= 1 on
RV670-RV635, else |= 1. Handshake; `RESET` = 1; from RS780 `REFCLK_SRC_SEL` = 1; `FB_DIV` and `REF_DIV` in `CG_UPLL_FUNC_CNTL`; the
four length fields plus `DIVEN` and `DIVEN2` in `_2`; 15 ms; `RESET` = 0; 15 ms; `BYPASS_EN` = 0 (and the RS780 macro bypass bit
= 0); handshake; source selects = 2; 100 ms.

Sumo, Palm and Aruba: for each of VCLK (`CG_VCLK_CNTL` 0x618 / status 0x61C) and DCLK (`CG_DCLK_CNTL` 0x610 / status 0x614) ask the
AtomBIOS for the post divider, write it into bits 6:0 with `DIR_CNTL_EN` (bit 8) cleared, and wait up to 100 x 10 ms for status
bit 0; then store VCLK / 100 in bits 15:0 and DCLK / 100 in bits 31:16 of `CG_SCRATCH1` (0x820), in MHz. CIK does the same through
the SMC registers `CG_VCLK_CNTL` 0xC05000A4 / status 0xC05000A8 and `CG_DCLK_CNTL` 0xC050009C / status 0xC05000A0, without the
scratch write.

## Part 3: Mesa r600 (UVD decode and VCE encode)

The r600 Gallium driver serves R600 to Northern Islands GPUs and Aruba; it uses UVD for decode through its own copy of the UVD
message code (`radeon_uvd.c`, an older form of radeonsi's) and offers VCE encode on Aruba.

### 3.1 Decode capabilities (`radeon_video.c`)

| Codec | Reported as supported when |
|---|---|
| MPEG-1 | never |
| MPEG-2 | family >= Palm |
| MPEG-4 part 2 | never through VA/VDPAU capability queries of this driver |
| H.264 (baseline, main, high) | always (UVD present) |
| VC-1 | always |
| HEVC, JPEG, VP9, AV1 | never |

Maximum size 2048 x 1152; only NV12 output; no interlaced output preference (the driver reports progressive). The kernel
(part 2) decides what is really accepted: MPEG-4 part 2 is accepted by the kernel from Palm on although the user-mode driver does not
offer it.

### 3.2 Decode messages and buffers

- Message format: `ruvd_msg` as in [VideoCodecs.DecodeMessages.md](VideoCodecs.DecodeMessages.md). The r600 driver always uses the
  legacy (relocation) form: `DATA0` = the buffer offset and `DATA1` = the relocation index x 4, which the kernel patches (2.2 step
  3). The packet registers are the pre-SOC15 ones (`CMD` 0xEF0C, `DATA0` 0xEF10, `DATA1` 0xEF14, `ENGINE_CNTL` 0xEF18).
- It keeps 4 message buffers in rotation. Each holds the message at offset 0 and the feedback at offset 0x1000 (2048 bytes). The IT
  scaling table slot (992 bytes, for H.264 perf and HEVC) is never used: r600 maps H.264 to stream type 0 (plain H.264), VC-1 to 1,
  MPEG-2 to 3 and MJPEG to 8 and never selects H.264 perf. The decoder sends no DESTROY before CREATE. Decoding-target and DPB
  pitches are aligned to 16 pixels.
- Bitstream buffers: width x height x 2 bytes each, rotated with the message buffers.
- DPB size (`calc_dpb_size`, legacy layout): H.264: max(17, the stream's reference count + 1) reference images plus a macroblock
  context of wmb x hmb x 192 per reference plus an IT surface of wmb x hmb x 32; VC-1: at least 5 references; MPEG-2: 6
  references; MJPEG: 0. (These are at least the kernel minimums of 2.2.)
- Stream handle: the bit-reversed process id XOR an incrementing counter.
- Decoding target: linear when the GPU is older than Evergreen, when the surface is interlaced, or always in practice (the tiled
  path is disabled in this driver); the surface fields are filled from the texture layout, with `NUM_BANKS` encoded from the
  Evergreen bank count (2 -> 0, 4 -> 1, 8 -> 2, 16 -> 3). Luma and chroma are placed in one buffer object so the firmware sees a
  single target.

### 3.3 VCE encode on Aruba (`radeon_vce.c`)

- Supported when the kernel reports a VCE firmware version and it is one of 40.2.2, 50.0.1, 50.1.2, 50.10.2, 50.17.3, 52.0.3,
  52.4.3, 52.8.3 or any 53.x; H.264 only, maximum 2048 x 1152, progressive.
- The capability query reports H.264 encode as supported under those conditions, but in this Mesa tree the encoder creation path
  always ends in its error branch (the encoder object is freed and no encoder is returned), and no per-firmware packet emitters are
  attached (`session`, `create`, `encode`, `destroy` are never set). Encoding through r600 therefore does not work; the packet
  formats a working encoder would need are radeonsi's (part 3 of [VideoCodecs.EncodeCommands.md](VideoCodecs.EncodeCommands.md)),
  and the kernel side (part 1 of this file) accepts them.
- Before that error branch the driver sizes the CPB (reconstructed picture buffer) as radeonsi does: the slot count is the H.264
  level's maximum DPB size in macroblocks (396 for level 1.0, 900 for 1.1, 2376 for 1.2 to 2.0, 4752 for 2.1, 8100 for 2.2 and 3.0,
  18000 for 3.1, 20480 for 3.2, 32768 for 4.0 and 4.1, 34816 for 4.2, 110400 for 5.0, 184320 for 5.1, 5.2 and anything else)
  divided by the picture's macroblock count, at most 16; each slot is align(row bytes, 128) x align(rows, 32) x 3 / 2 bytes. The
  dual-pipe reserve (`RVCE_MAX_AUX_BUFFER_NUM` x `RVCE_MAX_BITSTREAM_OUTPUT_ROW_SIZE` x 2) is never added: the r600 driver never sets
  its dual-pipe flag.
