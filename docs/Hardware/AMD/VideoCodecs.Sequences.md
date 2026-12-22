# AMD video engines: programming sequences by version

Companion of [VideoCodecs.md](VideoCodecs.md). It holds the full step lists that the main document only summarises: the SR-IOV
(MMSCH) init tables of every version, the start, stop and power sequences of VCN 4.0.3/4.0.5/5.x and JPEG 2.5 to 5.3, the VCN
4.0.3/5.0.1 ring reset, the UVD 7 delays, the JPEG 1.0 patch ring, and the legacy `radeon` UVD 1.0/2.2 bring-up.

Sources: Linux 7.4-rc7 (`drivers/gpu/drm/amd/amdgpu/`, `drivers/gpu/drm/radeon/`, `drivers/gpu/drm/amd/include/`), unless a line
names another source. Register names are given without the `mm`/`reg` prefix; offsets are dword offsets within the named segment
(`_BASE_IDX`). "Wait X == v" means the driver's register poll (`SOC15_WAIT_ON_RREG`: up to 100 000 reads 1 us apart, the count
restarting whenever the value changes) unless a different budget is stated.

## 1. MMSCH table encoding

### 1.1 Commands

Each command starts with a header dword: `reg_offset` in bits 27:0 (absolute dword offset, IP base included), `command_type` in
bits 31:28.

| Type | Name | Dwords | Effect |
|---|---|---|---|
| 0 | direct write | header, value | register = value |
| 2 | poll | header, mask, wait value | wait until (register & mask) == wait value |
| 3 | read-modify-write | header, data, mask | register = (register & mask) \| data: the bits **set** in the mask are kept, the others replaced by data |
| 8 | indirect write | header (bits 19:0 offset, 27:20 index space), value | defined in the headers, used by no table |
| 0xF | end | header | closes one engine's or instance's list |

No source defines the MMSCH's read-modify-write semantics; the direction above is inferred from how the UVD 7 and VCN tables use
it: to clear one bit they pass the mask "all bits except that one" and data 0 (for example `UVD_CGC_CTRL` with mask
~`DYN_CLOCK_MODE`, data 0), and to set one bit mask ~bit and data bit. Two entries of the VCE 4 table do not fit this reading: they
pass the bit in the mask slot and its complement or the bit itself in the data slot (`VCE_SYS_INT_EN`: mask `TRAP_EN`, data
`TRAP_EN`; `VCE_STATUS`: mask `JOB_BUSY`, data ~`JOB_BUSY`), the argument order of the driver's `WREG32_P(reg, value, keep-mask)`
helper. Read with "mask bits are kept" they would clear every other `VCE_SYS_INT_EN` bit and set every `VCE_STATUS` bit; the
bare-metal VCE 4 start sets `TRAP_EN` and `JOB_BUSY` keeping the other bits. Which reading the MMSCH firmware applies is open
(main document, section 19, Needs a hardware test).

### 1.2 Header versions

| Version word | Header file | Used by | Layout after the version dword |
|---|---|---|---|
| 1 (v1.0) | `mmsch_v1_0.h` | UVD 7, VCE 4 | header_size (8 dwords), vce_init_status, uvd_init_status, vce_table_offset, vce_table_size, uvd_table_offset, uvd_table_size |
| 1 (v1.1) | `mmsch_v1_0.h` | VCN 2.5 / 2.6 | total_size, then eng[2] of {init_status, table_offset, table_size} |
| 2 << 16 | `mmsch_v2_0.h` | VCN 2.0 | header_size, vcn_init_status, vcn_table_offset, vcn_table_size |
| 3 << 16 | `mmsch_v3_0.h` | VCN 3.0 | total_size, inst[2] of {init_status, table_offset, table_size} |
| 4 << 16 | `mmsch_v4_0.h` | VCN 4.0, JPEG 4.0 | total_size, inst[2] {three}, jpegdec {three} |
| 4 << 16 (4.0.3 struct) | `mmsch_v4_0_3.h` | VCN 4.0.3, JPEG 4.0.3 | total_size, vcn0 {three}, mjpegdec0[4] {three}, mjpegdec1[4] {three} |
| 5 << 16 | `mmsch_v5_0.h` | VCN 5.0.1 / 5.0.2, JPEG 5.0.1 / 5.0.2 | total_size, vcn0 {three}, mjpegdec0[5] {three}, mjpegdec1[5] {three} |

Offsets and sizes are dword counts from the start of the table. `init_status` is written 0 by the driver and filled by the MMSCH
(1 = pass on v4 and later).

### 1.3 Hand-off per version

| Version | Registers | Before the mailbox | `MAILBOX_HOST` | Success test and budget |
|---|---|---|---|---|
| UVD 7 / VCE 4 (v1.0) | `VCE_MMSCH_VF_*` (one MMSCH for both) | encode ring 0's (UVD) or VCE ring 0's doorbell slot and wptr written 0 | 0x10000001 | (resp & 0x10000002) == 0x10000002; 1000 polls, 10 us apart |
| VCN 2.0 (v2) | `MMSCH_VF_*` (offsets from `mmsch_v2_0.h`) | none | 0x10000001 | as UVD 7; 1000 polls, 10 us |
| VCN 2.5 (v1.1) | `MMSCH_VF_*` of instance 0 | none | 0x10000001 | as UVD 7; 10 polls, 100 us apart |
| VCN 3.0 (v3) | `MMSCH_VF_*` of instance 0 | none | 0x10000001 | resp == 0x10000002; 1000 us in 10 us steps |
| VCN 4.0 (v4) | `MMSCH_VF_*` of instance 0 | none | 1 | resp != 0 within 1000 us (a timeout is an error); accept 1 (OK), 2 (INCOMPLETE) or init_status == 1; any other response is only logged and start continues |
| VCN 4.0.3, 5.0.1, 5.0.2 | `MMSCH_VF_*` of the instance being started (one table per instance) | none | 1 | as VCN 4.0, checking `vcn0.init_status` |
| JPEG 4.0 | VCN instance 0's `MMSCH_VF_*`, after an HDP flush | table appended to the VCN one | 1 | as VCN 4.0 |
| JPEG 4.0.3, 5.0.1, 5.0.2 | the owning VCN instance's `MMSCH_VF_*` | none | 1 | as VCN 4.0, checking `mjpegdec0[i].init_status` |

Steps common to all: `MMSCH_VF_CTX_ADDR_LO/HI` = table address, `MMSCH_VF_VMID.VF_CTX_VMID` = 0 (other fields kept),
`MMSCH_VF_CTX_SIZE` = total dwords, `MMSCH_VF_MAILBOX_RESP` = 0, then `MMSCH_VF_MAILBOX_HOST`, then the wait.

## 2. MMSCH table contents

Abbreviations: W = direct write, RMW(mask, data) = read-modify-write, P(mask, value) = poll. "fw size" is the firmware image size
from its header; page_align rounds up to 4 KiB.

### 2.1 UVD 7 (v1.0 header)

The UVD list goes right after the VCE list if the VCE table has already been written, otherwise at dword 8 (after the header).
One list covers every non-harvested instance, in instance order; one END closes it.

Per instance:

1. RMW(`UVD_STATUS`, 0xFFFFFFFF, 4).
2. Firmware window, PSP load: W `UVD_LMI_VCPU_CACHE_64BIT_BAR_LOW/HIGH` = the instance's TMR address of the UVD image;
   W `UVD_VCPU_CACHE_OFFSET0` = 0. Driver load: BAR = instance BO address, `UVD_VCPU_CACHE_OFFSET0` = 256 >> 3. In both cases the
   driver addresses the `UVD_VCPU_CACHE_OFFSET0` write through instance 0's base for every instance (on Vega 20 instance 1's own
   register is therefore not written by this table).
3. W `UVD_VCPU_CACHE_SIZE0` = page_align(fw size + 4). Let off = 0 (PSP) or that size (driver load).
4. W `UVD_LMI_VCPU_CACHE1_64BIT_BAR_LOW/HIGH` = BO + off; `UVD_VCPU_CACHE_OFFSET1` = 1 << 21; `UVD_VCPU_CACHE_SIZE1` =
   `AMDGPU_UVD_HEAP_SIZE`.
5. W `UVD_LMI_VCPU_CACHE2_64BIT_BAR_LOW/HIGH` = BO + off + heap size; `UVD_VCPU_CACHE_OFFSET2` = 2 << 21; `UVD_VCPU_CACHE_SIZE2` =
   `AMDGPU_UVD_STACK_SIZE` + `AMDGPU_UVD_SESSION_SIZE` x 40.
6. W `UVD_GP_SCRATCH4` = max session handles.
7. RMW(`UVD_CGC_CTRL`, ~`DYN_CLOCK_MODE`, 0).
8. RMW(`UVD_MASTINT_EN`, ~`VCPU_EN`, 0).
9. RMW(`UVD_LMI_CTRL2`, ~`STALL_ARB_UMC`, `STALL_ARB_UMC`).
10. W `UVD_SOFT_RESET` = LMI | VCPU | LBSI | RBC | CSM | CXW | TAP | LMI_UMC soft-reset bits.
11. W `UVD_LMI_CTRL` = (0x40 << `WRITE_CLEAN_TIMER`) | `WRITE_CLEAN_TIMER_EN` | `DATA_COHERENCY_EN` | `VCPU_DATA_COHERENCY_EN` |
    `REQ_MODE` | 0x00100000.
12. W `UVD_SOFT_RESET` = VCPU only.
13. W `UVD_VCPU_CNTL` = `CLK_EN`.
14. RMW(`UVD_MASTINT_EN`, ~(`VCPU_EN` | `SYS_EN`), `VCPU_EN` | `SYS_EN`).
15. RMW(`UVD_STATUS`, ~(2 << `VCPU_REPORT` shift), 0).
16. W `UVD_RBC_RB_CNTL` = `RB_BUFSZ`(log2 ring bytes) | `RB_NO_FETCH`.
17. Encode ring 0: W `UVD_RB_BASE_LO/HI`, W `UVD_RB_SIZE` = ring dwords.
18. W `UVD_SOFT_RESET` = 0.
19. RMW(`UVD_LMI_CTRL2`, ~`STALL_ARB_UMC`, 0).
20. P(`UVD_STATUS`, 2, 2).

### 2.2 VCE 4 (v1.0 header)

One list for VCE (ring 0 only), placed at dword 8 (after the header), or right after the UVD list if the UVD table was written
first; the hand-off size is header_size + vce_table_size + uvd_table_size:

1. W `VCE_RB_BASE_LO/HI`, W `VCE_RB_SIZE` = ring dwords.
2. W `VCE_LMI_CTRL` = 0x398000.
3. RMW(`VCE_LMI_CACHE_CTRL`, ~1, 0).
4. W `VCE_LMI_SWAP_CNTL` = 0; W `VCE_LMI_SWAP_CNTL1` = 0; W `VCE_LMI_VM_CTRL` = 0.
5. Firmware window, PSP load: W `VCE_LMI_VCPU_CACHE_40BIT_BAR0` = TMR >> 8, W `VCE_LMI_VCPU_CACHE_64BIT_BAR0` = (TMR >> 40) & 0xFF,
   W `VCE_VCPU_CACHE_OFFSET0` = 0. Driver load: the BO address the same way, `VCE_VCPU_CACHE_OFFSET0` = 256 & ~0x0F000000.
6. W `VCE_LMI_VCPU_CACHE_40BIT_BAR1/BAR2` = BO >> 8; W `VCE_LMI_VCPU_CACHE_64BIT_BAR1/BAR2` = (BO >> 40) & 0xFF.
7. W `VCE_VCPU_CACHE_SIZE0` = 384 KiB.
8. W `VCE_VCPU_CACHE_OFFSET1` = (o1 & ~0x0F000000) | (1 << 24), where o1 = 0 (PSP) or 256 + 384 KiB; W `VCE_VCPU_CACHE_SIZE1` =
   64 KiB.
9. W `VCE_VCPU_CACHE_OFFSET2` = (o1 + 64 KiB) | (2 << 24); W `VCE_VCPU_CACHE_SIZE2` = 16 KiB x `AMDGPU_MAX_VCE_HANDLES` + 52 KiB.
10. RMW(`VCE_LMI_CTRL2`, ~0x100, 0).
11. RMW(`VCE_SYS_INT_EN`, `TRAP_EN`, `TRAP_EN`) as the driver writes it (intent: set the trap interrupt enable; see 1.1).
12. RMW(`VCE_STATUS`, `JOB_BUSY`, ~`JOB_BUSY`) as the driver writes it (the data is the inverted bit; intent: set `JOB_BUSY`; see
    1.1).
13. RMW(`VCE_VCPU_CNTL`, ~0x200001, `CLK_EN`).
14. RMW(`VCE_SOFT_RESET`, ~`ECPU_SOFT_RESET`, 0).
15. P(`VCE_STATUS`, 0x2, 0x2) (firmware loaded).
16. RMW(`VCE_STATUS`, ~`JOB_BUSY`, 0).
17. END.

VCE is not added as a block on Vega 20 virtual functions (`amdgpu_discovery.c`), so only Vega 10/12 VFs build this list.

### 2.3 VCN 2.0 (v2 header)

Instance 0 only:

1. RMW(`UVD_STATUS`, 0xFFFFFFFF, 4).
2. Firmware window: `UVD_LMI_VCPU_CACHE_64BIT_BAR_LOW/HIGH` = TMR address (PSP) or BO address (driver load); W
   `UVD_VCPU_CACHE_OFFSET0` = 0 in both cases; off = 0 (PSP) or the image size (driver load).
3. W `UVD_VCPU_CACHE_SIZE0` = page_align(fw size + 4).
4. W `UVD_LMI_VCPU_CACHE1_64BIT_BAR_LOW/HIGH` = BO + off; `UVD_VCPU_CACHE_OFFSET1` = 0; `UVD_VCPU_CACHE_SIZE1` = `VCN_STACK_SIZE`.
5. W `UVD_LMI_VCPU_CACHE2_64BIT_BAR_LOW/HIGH` = BO + off + stack; `UVD_VCPU_CACHE_OFFSET2` = 0; `UVD_VCPU_CACHE_SIZE2` =
   `VCN_CONTEXT_SIZE`.
6. For every encode ring: W `UVD_RB_BASE_LO`, `UVD_RB_BASE_HI`, `UVD_RB_SIZE` (the driver writes every encode ring to ring 0's
   registers, so the last ring wins).
7. Decode ring: W `UVD_LMI_RBC_RB_64BIT_BAR_LOW/HIGH`; W `UVD_RBC_RB_CNTL` = `RB_BUFSZ`(log2 bytes) | `RB_BLKSZ` 1 | `RB_NO_FETCH` |
   `RB_NO_UPDATE` | `RB_RPTR_WR_EN`.
8. END.

### 2.4 VCN 2.5 / 2.6 (v1.1 header)

One list per instance (harvesting is not checked here), `eng[i]` = {0, offset, size}:

1. RMW(`UVD_STATUS`, ~`UVD_BUSY`, `UVD_BUSY`).
2. Windows as VCN 2.0, except `UVD_VCPU_CACHE_OFFSET0` = 256 >> 3 when the driver loads the firmware; the PSP image is ucode id
   VCN + i.
3. Encode ring 0 only: W `UVD_RB_BASE_LO/HI`, `UVD_RB_SIZE`.
4. Decode ring: BAR and `UVD_RBC_RB_CNTL` as VCN 2.0.
5. END.

### 2.5 VCN 3.0 (v3 header)

As VCN 2.5 per instance, skipping harvested instances, but every encode ring is written (again all to ring 0's register names). On
a VF the driver forces `num_vcn_inst` = 2 (`VCN_INSTANCES_SIENNA_CICHLID`), harvest_config = 0 and one encode ring per instance.

### 2.6 VCN 4.0 (v4 header)

Per instance: RMW(`UVD_STATUS`, ~`UVD_BUSY`, `UVD_BUSY`); windows as VCN 2.5; W `UVD_LMI_VCPU_NC0_64BIT_BAR_LOW/HIGH` = fw_shared;
W `UVD_VCPU_NONCACHE_SIZE0` = page_align(size of the VCN 4 fw_shared); END. The unified ring goes into fw_shared `rb_setup` (main
document, section 7.10).

### 2.7 VCN 4.0.3, 5.0.1, 5.0.2 (v4.0.3 / v5 headers)

One table and one hand-off per instance; header `vcn0` = {0, offset, size}. Every register is addressed through instance 0's base
(the offsets are local to an AID). Content: RMW(`UVD_STATUS`, ~`UVD_BUSY`, `UVD_BUSY`); windows as VCN 2.5; NC0 BAR = fw_shared;
`UVD_VCPU_NONCACHE_SIZE0` = page_align(size of the VCN 4 fw_shared) (5.0.1/5.0.2 also use that size); END. No poll entry. The ring is
set up through fw_shared `rb_setup` (`is_rb_enabled_flags |= RB_ENABLED`, `rb_addr_lo/hi`, `rb_size` in dwords,
`present_flag_0 |= VF_RB_SETUP`).

### 2.8 JPEG entries

| JPEG version | Where | Entries |
|---|---|---|
| 4.0 | appended after the VCN 4.0 table; the driver copies the header, takes `total_size` from `MMSCH_VF_CTX_SIZE` read back, fills `jpegdec` | W `UVD_LMI_JRBC_RB_64BIT_BAR_LOW/HIGH`, W `UVD_JRBC_RB_SIZE` = ring dwords, END |
| 4.0.3 | own table per JPEG instance | for each ring j: three writes (`UVD_JMI0_UVD_LMI_JRBC_RB_64BIT_BAR_LOW/HIGH`, `UVD_JRBC0_UVD_JRBC_RB_SIZE`), each ring its own 6-dword list; rings 0-3 in `mjpegdec0[j]`, 4-7 in `mjpegdec1[j-4]`; one END after the last ring, not counted in `total_size` |
| 5.0.1, 5.0.2 | own table per JPEG instance | as 4.0.3 with the names `UVD_LMI_JRBC_RB_64BIT_BAR_LOW/HIGH`, `UVD_JRBC_RB_SIZE`; rings 0-4 in `mjpegdec0`, 5-9 in `mjpegdec1` |

In all three the per-ring writes name ring 0's registers through instance 0's base, whatever the ring.

JPEG blocks on virtual functions:

- JPEG 2.0 and 3.0 are not added on a VF (`amdgpu_discovery.c`).
- JPEG 2.5, 2.6, 4.0.5, 5.0.0 and 5.3 have no MMSCH path and no SR-IOV branch in their doorbell assignment: a VF uses the bare-metal
  doorbell index.
- On every VF the JPEG register ring test is skipped and per-queue reset is not offered.

## 3. UVD 7 start and stop with delays

Start, per non-harvested instance (after `UVD_POWER_STATUS.UVD_PG_MODE` = 0 on every instance and the window setup of
`mc_resume`):

| Step | Action | Delay after |
|---|---|---|
| 1 | `UVD_CGC_CTRL.DYN_CLOCK_MODE` = 0 | |
| 2 | `UVD_MASTINT_EN.VCPU_EN` = 0 | |
| 3 | `UVD_LMI_CTRL2.STALL_ARB_UMC` = 1 | 1 ms |
| 4 | `UVD_SOFT_RESET` = LMI, VCPU, LBSI, RBC, CSM, CXW, TAP, LMI_UMC | 5 ms |
| 5 | `UVD_LMI_CTRL` as in 2.1 step 11; `UVD_LMI_SWAP_CNTL` = 0, `UVD_MP_SWAP_CNTL` = 0 (0xA and 0 on big-endian hosts); `UVD_MPC_SET_MUXA0` = 0x40C2040, `MUXA1` = 0, `MUXB0` = 0x40C2040, `MUXB1` = 0, `UVD_MPC_SET_ALU` = 0, `UVD_MPC_SET_MUX` = 0x88 | |
| 6 | `UVD_SOFT_RESET` = VCPU only | 5 ms |
| 7 | `UVD_VCPU_CNTL` = `CLK_EN`; `STALL_ARB_UMC` = 0 | |
| 8 | `UVD_SOFT_RESET` = 0 | 10 ms |
| 9 | Up to 10 attempts: poll `UVD_STATUS & 2` up to 100 times 10 ms apart; if it never sets, `UVD_SOFT_RESET.VCPU` = 1, wait 10 ms, = 0, wait 10 ms, try again. Fail after 10 attempts | |
| 10 | `UVD_MASTINT_EN` VCPU_EN and SYS_EN = 1; clear `UVD_STATUS` bit (2 << `VCPU_REPORT`) | |
| 11 | Decode ring: `UVD_RBC_RB_CNTL` (BUFSZ, BLKSZ 1, NO_FETCH, NO_UPDATE, RPTR_WR_EN); `UVD_RBC_RB_WPTR_CNTL` = 0; `UVD_RBC_RB_RPTR_ADDR` = upper address bits >> 2; `UVD_LMI_RBC_RB_64BIT_BAR_LOW/HIGH`; `UVD_RBC_RB_RPTR` = 0; wptr = rptr; clear `RB_NO_FETCH` | |
| 12 | Encode ring 0 (`UVD_RB_RPTR/WPTR/BASE_LO/BASE_HI/SIZE`) and ring 1 (the `*2` set) | |

Worst-case boot wait: 10 ms + 10 x (100 x 10 ms + 20 ms) = about 10.2 s per instance.

Stop, per non-harvested instance: `UVD_RBC_RB_CNTL` = 0x11010101; `STALL_ARB_UMC` = 1, wait 1 ms; `UVD_SOFT_RESET` = VCPU, wait
5 ms; `UVD_VCPU_CNTL` = 0; `STALL_ARB_UMC` = 0.

## 4. VCN 4.0.5, 5.0.0 and 5.3 (APU and SOC24 parts)

### 4.1 Static power gating through `UVD_IPX_DLDO`

VCN 4.0.5, 5.0.0 and 5.3 do not use `UVD_PGFSM_*`: their tiles are grouped into "ONO" islands controlled by `UVD_IPX_DLDO_CONFIG`
and read back in `UVD_IPX_DLDO_STATUS`.

| Register | VCN 4.0.5 | VCN 5.0.0 | VCN 5.3 |
|---|---|---|---|
| `UVD_IPX_DLDO_CONFIG` | 0x0064, segment 1 | 0x0000, segment 1 | 0x0000, segment 1 |
| `UVD_IPX_DLDO_STATUS` | 0x0065, segment 1 | 0x0001, segment 1 | 0x0001, segment 1 |
| `UVD_IPX_DLDO_CONFIG_ONO0` / `_ONO1` | absent | absent | 0x00E5 / 0x00E6, segment 1 (one island each; ONO1's field is bits 5:4) |

Fields:

| Island | Config field (2 bits; 1 = on, 2 = off) | Status bit (1 = off) | Owner |
|---|---|---|---|
| ONO0 | 3:2 | 1 | (not written by the driver) |
| ONO1 | 5:4 | 2 | JPEG |
| ONO2 | 7:6 | 3 | VCN |
| ONO3 | 9:8 | 4 | VCN |
| ONO4 | 11:10 | 5 | VCN |
| ONO5 | 13:12 | 6 | VCN |

VCN ungate:

1. With power gating supported: ONO2 = 1, wait status bit 3 == 0; then ONO3 = 2, ONO4 = 2, ONO5 = 2, each followed by a wait for
   its status bit == 1. (The driver writes each config value alone, not OR-ed with the others, in this order.)
2. Without power gating: ONO2, ONO3, ONO4, ONO5 each = 1, each followed by a wait for its status bit == 0.
3. `UVD_POWER_STATUS` &= ~0x103; with power gating supported |= 2 | `UVD_PG_EN`.

VCN gate (power gating supported only): `UVD_POWER_STATUS` state = 1 (tiles off); then ONO5, ONO4, ONO3, ONO2 each = 2, each
followed by a wait for its status bit == 1.

JPEG on these parts (JPEG 4.0.5, 5.0.0, 5.3): ungate ONO1 = 1, wait status bit 2 == 0; gate ONO1 = 2, wait status bit 2 == 1.
JPEG 5.3 writes the dedicated `UVD_IPX_DLDO_CONFIG_ONO1` register instead of the shared config.

### 4.2 Start and stop compared with VCN 4.0

- VCN 4.0.5: `start`, `start_dpg_mode` and `mc_resume` are those of 4.0, except that DPG start does not enable RAS poison
  reporting. Its DPG stop does not unpause but waits for `UVD_POWER_STATUS` == 1 before clearing `UVD_PG_MODE`.
- VCN 5.0.0 and 5.3 against 4.0.5:
  - no software clock-gating disable at start and no clock gating at stop;
  - no MPC register setup in either start path;
  - no clock-gating writes in the DPG start;
  - the shared structure is the VCN 5 fw_shared;
  - 5.0.0's DPG stop unpauses first;
  - 5.3 only: before starting, when the PSP loads the firmware, the driver sends the PSP command
    `GFX_CMD_ID_SET_MMHUB_ECO_SEC_LEVEL` (0x5D) (see [FirmwarePspSmu.md](FirmwarePspSmu.md));
  - 5.3 only: the unified ring accepts secure (TMZ) submissions.

## 5. VCN 4.0.3, 5.0.1 and 5.0.2

### 5.1 DPG start (used when the part sets the DPG power-gating flag; a non-DPG start with the boot poll below exists for the other case)

Per instance, with `inst` the logical instance and the AID derived from it:

1. `UVD_POWER_STATUS` field = 1, then |= `UVD_PG_MODE` (4.0.3 also sets `UVD_PG_EN` here; 5.0.x do not).
2. With indirect SRAM: the first SRAM record is (0xDEADBEEF, AID id) on 4.0.3 and 5.0.1, and (0xDEADBEEF, physical instance) on
   5.0.2. The offset 0xDEADBEEF is not a register: it tells the PSP which AID the following records belong to.
3. 4.0.3 only: DPG clock-gating writes.
4. `UVD_VCPU_CNTL` = (0xFF << `PRB_TIMEOUT_VAL`) | `CLK_EN` | `BLK_RST`.
5. `UVD_MASTINT_EN` = 0.
6. `UVD_LMI_CTRL` = `WRITE_CLEAN_TIMER_EN` | `REQ_MODE` | `CRC_RESET` | `MASK_MC_URGENT` | `DATA_COHERENCY_EN` |
   `VCPU_DATA_COHERENCY_EN` | (8 << `WRITE_CLEAN_TIMER`) | 0x00100000.
7. 4.0.3 only: MPC setup.
8. Windows (`mc_resume_dpg`): in indirect mode the firmware BAR, `UVD_VCPU_CACHE_OFFSET0`, `UVD_VCPU_CACHE_SIZE0`, the window 1 BAR
   and `UVD_VCPU_CACHE_OFFSET1` are recorded as 0 (the PSP fills them in; VCN 4.0 does the same). Firmware size =
   page_align(ucode size + 8). NC0 BAR = fw_shared. 4.0.3 also records `UVD_GFX8_ADDR_CONFIG` and `UVD_GFX10_ADDR_CONFIG`.
9. `UVD_VCPU_CNTL` as step 4 without `BLK_RST`.
10. `UVD_LMI_CTRL2` = 0x1F << `RE_OFLD_MIF_WR_REQ_NUM`.
11. 4.0.3 only, RAS: `VCN_RAS_CNTL` = `VCPU_VCODEC_REARM` | `VCPU_VCODEC_IH_EN` | `VCPU_VCODEC_PMI_EN` | `VCPU_VCODEC_STALL_EN`;
    `UVD_VCPU_INT_EN2.RASCNTL_VCPU_VCODEC_EN` = 1; `UVD_SYS_INT_EN.RASCNTL_VCPU_VCODEC_EN` = 1.
12. `UVD_MASTINT_EN` = `VCPU_EN`.
13. PSP loads the SRAM records (ucode id `VCN0_RAM`).
14. 5.0.1 and 5.0.2: fw_shared `sq.queue_mode |= FW_QUEUE_RING_RESET` here, before the pause (4.0.3 sets it in step 17).
15. Pause DPG (5.2 below; 5.0.x use the same request/acknowledge pair).
16. `UVD_RB_BASE_LO/HI`, `UVD_RB_SIZE` = ring dwords.
17. Clear the ring enable: `VCN_RB_ENABLE.RB_EN` (4.0.3, which then sets `FW_QUEUE_RING_RESET`) or `VCN_RB_ENABLE.RB1_EN` (5.0.x).
18. `UVD_RB_RPTR` = 0, `UVD_RB_WPTR` = 0; 5.0.1 then copies the read pointer into the write pointer; 4.0.3 and 5.0.2 only read
    the write pointer back.
19. Set the ring enable bit again.
20. fw_shared `sq.queue_mode &= ~(FW_QUEUE_RING_RESET | FW_QUEUE_DPG_HOLD_OFF)`.
21. 5.0.x: `VCN_RB1_DB_CTRL` = (doorbell << OFFSET) | EN, read back. On 4.0.3 this is done in hardware init instead: the NBIO
    doorbell range of the instance (base + 9 x instance on its AID) and `VCN_RB1_DB_CTRL`.

Firmware boot poll delays (non-DPG boot loop, 10 attempts): 10 ms between polls on 4.0.3, 100 ms on 5.0.1, 1000 ms on 5.0.2.

5.0.1 and 5.0.2 also drop, compared with 4.0.3: software clock gating, the MPC setup, `UVD_GFX8_ADDR_CONFIG` on the non-DPG path,
DPG clock gating, RAS enable and the `UVD_PG_EN` bit in DPG start.

### 5.2 DPG pause on 4.0.3

Pause: wait `UVD_POWER_STATUS` == 1, set `UVD_DPG_PAUSE.NJ_PAUSE_DPG_REQ`, wait for `NJ_PAUSE_DPG_ACK`. Unpause: clear
`NJ_PAUSE_DPG_REQ`, no wait. VCN 5.0.1 and 5.0.2 do the same without the `UVD_POWER_STATUS` wait before the request.

### 5.3 Per-queue (ring) reset

Offered only when all conditions hold:

| Version | Conditions |
|---|---|
| 4.0.3 | the SMU reports the VCN reset capability; the PSP SOS firmware is >= 0x0036015F when its program byte ((version >> 8) & 0xFF) is 1; not a VF |
| 5.0.1 | MP0 13.0.12; PSP SOS >= 0x00450025; the SMU VCN reset capability; not a VF |
| 5.0.2 | never (not implemented in the driver) |

SMU capability and message:

| SMU | `ResetVCN` message id | Firmware that sets the VCN reset capability |
|---|---|---|
| 13.0.6 | 0x5B | program 0: >= 0x00558200; program 4: >= 0x04557100; program 7: >= 0x07551400 |
| 13.0.12 | 0x5E | > 0x04560900 |
| 13.0.14 | 0x5B (13.0.14 uses the 13.0.6 message map; only 13.0.12 has its own) | >= 0x05551800 |
| 15.0.8 | 0x2E (defined in `smu_v15_0_8_ppsmc.h` and mapped) | none: the 15.0.8 code sets no VCN-reset capability and has no VCN-reset handler |

The message argument is a bitmask of physical VCN instances (1 << instance).

Sequence:

1. Take the instance's engine-reset mutex, then the JPEG power-gating lock.
2. Ungate JPEG if it is gated.
3. Stop the scheduler of every JPEG ring of the instance and wait for their fences (budget: the video timeout).
4. Begin the common ring-reset helper for the hung ring.
5. Send `ResetVCN` with 1 << physical instance.
6. 4.0.3: re-read `VCN_RRMT_CNTL` bit 8 (RRMT enable), from VCN instance 0's copy whatever instance was reset.
7. Hardware init of the instance, then DPG start (5.1).
8. End the ring-reset helper; restore the JPEG gate state; release the JPEG power-gating lock. (If `ResetVCN` or the helper fails,
   restore the gate state, release both locks and return the error.)
9. Force-complete the JPEG rings' fences, rewrite `VCN_JPEG_DB_CTRL` for each JPEG ring (ring k's copy at offset (pipe ? pipe -
   0x15 : 0) from ring 0's), run each JPEG ring test, restart the schedulers.
10. Release the engine-reset mutex.

## 6. JPEG 2.5 to 5.3

### 6.1 Power, by version

| JPEG version | Power control at start / stop |
|---|---|
| 2.0, 3.0, 4.0, 4.0.3 | `UVD_PGFSM_CONFIG.UVDJ_PWR_CONFIG` = 1, wait `UVD_PGFSM_STATUS.UVDJ_PWR_STATUS` == 0; gate with 2, wait 2 (4.0.3 has no gate step at stop) |
| 2.5, 2.6 | none (SMU) |
| 4.0.5, 5.0.0, 5.3 | `UVD_IPX_DLDO` island ONO1 (4.1) |
| 5.0.1, 5.0.2 | none |

`UVD_JPEG_POWER_STATUS` bit 0 = 1 enables the register "anti-hang" behaviour (set at stop) and 0 disables it (cleared at start) on
every version from 2.0.

### 6.2 JPEG 3.0

Start:

1. SMU `enable_jpeg`.
2. With power gating: PGFSM UVDJ on (6.1).
3. `UVD_JPEG_POWER_STATUS` bit 0 = 0; `JPEG_PG_MODE` = 0 (static mode).
4. Clock gating off: `JPEG_CGC_CTRL.DYN_CLOCK_MODE` = 1 if medium-grain clock gating is supported (the driver's clearing branch
   for the other case masks with ~0, so it changes nothing); `CLK_GATE_DLY_TIMER` = 1; `CLK_OFF_DELAY` = 4. `JPEG_CGC_GATE`: clear
   `JPEG_DEC`, `JPEG2_DEC`, `JPEG_ENC`, `JMCIF`, `JRBBM`. `JPEG_CGC_CTRL`: clear `JPEG_DEC_MODE`, `JPEG2_DEC_MODE`, `JMCIF_MODE`,
   `JRBBM_MODE`.
5. `JPEG_DEC_GFX10_ADDR_CONFIG` = `JPEG_ENC_GFX10_ADDR_CONFIG` = `GB_ADDR_CONFIG`.
6. `UVD_JMI_CNTL.SOFT_RESET` = 0.
7. `JPEG_SYS_INT_EN.DJRBC` = 1.
8. Ring: `UVD_LMI_JRBC_RB_VMID` = 0; `UVD_JRBC_RB_CNTL` = 3; BAR low/high; `UVD_JRBC_RB_RPTR` = 0; `UVD_JRBC_RB_WPTR` = 0;
   `UVD_JRBC_RB_CNTL` = 2; `UVD_JRBC_RB_SIZE` = ring dwords.

Stop: `UVD_JMI_CNTL.SOFT_RESET` = 1; set every `JPEG_CGC_GATE` bit (clock gating on); `UVD_JPEG_POWER_STATUS` bit 0 = 1; with power
gating, PGFSM UVDJ = 2 and wait 2; SMU disable.

### 6.3 JPEG 4.0

As 3.0 with: no `JPEG_ENC_GFX10_ADDR_CONFIG`; medium-grain clock gating clears `JPEG_DEC_MODE` (instead of setting a dynamic
mode); `JPEG_CGC_GATE` is cleared without the `JPEG_ENC` bit; enabling clock gating also programs `JPEG_CGC_CTRL`.

### 6.4 JPEG 2.5 / 2.6

Per non-harvested instance: anti-hang off; clock gating off; `JPEG_DEC_GFX8_ADDR_CONFIG` and `JPEG_DEC_GFX10_ADDR_CONFIG` =
`GB_ADDR_CONFIG`; `UVD_JMI_CNTL.SOFT_RESET` = 0; interrupt enable; ring as 6.2 step 8. Stop: JMI reset, clock gating on, anti-hang on.
No PGFSM writes.

### 6.5 JPEG 4.0.5

Per instance, hardware init sets the NBIO doorbell range (base + 8 x instance) and `VCN_JPEG_DB_CTRL`.

Static mode: ONO1 on (4.1), then as JPEG 4.0.

DPG mode (`AMD_PG_SUPPORT_JPEG_DPG`):

1. `UVD_JPEG_POWER_STATUS` bit 0 = 1.
2. With power gating: ONO1 = 2, wait status bit 2 == 1.
3. `JPEG_PG_MODE` = 1.
4. Record through the LMA window or the indirect SRAM (internal offsets): `JPEG_CGC_CTRL` (0x4161), `JPEG_CGC_GATE` (0x4160) = 0,
   `JPEG_DEC_GFX10_ADDR_CONFIG` (0x4026), `JPEG_SYS_INT_EN` (0x4141) = `DJRBC`, and `UVD_NO_OP` (0x0029) = 0. The last record exists
   only so the SRAM image meets the PSP's minimum size.
5. Indirect mode: PSP loads the records (ucode id `JPEG_RAM`).
6. Ring registers (6.2 step 8).

DPG stop clears `JPEG_PG_MODE`.

### 6.6 JPEG 5.0.0 and 5.3

- Clock gating off: `JPEG_CGC_GATE` = 0; clear `JPEG_CGC_CTRL` `JPEG0_DEC_MODE` and `JPEG_ENC_MODE`.
- Power: ONO1 (4.1).
- DPG internal offsets: `JPEG_CGC_GATE` 0x4160, `JPEG_CGC_CTRL` 0x4161, `JPEG_SYS_INT_EN` 0x4141, `UVD_NO_OP` 0x0029,
  `JPEG_DEC_GFX10_ADDR_CONFIG` 0x404A.
- Interrupt enable: `JPEG_SYS_INT_EN.DJRBC0` (bit 8).
- `VCN_JPEG_DB_CTRL` written during start.
- 5.3: the PSP MMHUB security-level command at start (as VCN 5.3); its ring registers are named `UVD_JRBC0_*`.

### 6.7 JPEG 4.0.3

Instance start:

1. PGFSM UVDJ = 1, wait status 0.
2. `UVD_JPEG_POWER_STATUS` bit 0 = 0.
3. Clock gating off: `JPEG_CGC_GATE` clear `JMCIF`, `JRBBM` and `JPEG0_DEC` << i for each ring i; medium-grain clock gating clears
   `JPEG0_DEC_MODE` << 1.
4. `JPEG_DEC_GFX8_ADDR_CONFIG` and `JPEG_DEC_GFX10_ADDR_CONFIG`.
5. `UVD_JMI_CNTL.SOFT_RESET` = 0.

Per ring: `JPEG_SYS_INT_EN` |= `DJRBC0` << pipe, then the ring registers at the per-core offset (main document, 7.9).

Stop: JMI reset, clock gating on, anti-hang on; no PGFSM gate.

`JPEG_SYS_INT_EN` (VCN 4.0.3 header): `DJPEG0_CORE`..`DJPEG7_CORE` bits 0-7, `DJRBC0`..`DJRBC7` bits 8-15,
`DJPEG0_PF_RPT`..`DJPEG7_PF_RPT` bits 16-23, `DJPEG0_RAS_CNTL` and `DJPEG1_RAS_CNTL` bits 24-25.

Clock gating off on 4.0.3 also programs `JPEG_CGC_CTRL`: with medium-grain clock gating `DYN_CLOCK_MODE` = 1 and the
`JPEG0_DEC_MODE << 1` bit cleared; `CLK_GATE_DLY_TIMER` = 1, `CLK_OFF_DELAY` = 4.

### 6.8 JPEG 5.0.1 and 5.0.2

Instance init: anti-hang off; `JPEG_PG_MODE` = 0; `JPEG_DEC_GFX10_ADDR_CONFIG` (written through JPEG instance 0's base whatever the
instance); `UVD_JMI_CNTL.SOFT_RESET` = 0. Per ring: `JPEG_SYS_INT_EN` |= `DJRBC0` << pipe for pipes 0-7 and `DJRBC0` << (pipe + 12)
for pipes 8 and 9; ring registers at the per-core offset (ring 0 at offset 0). Deinit: JMI reset, anti-hang on.

## 7. JPEG 1.0 patch ring

JPEG 1.0 (Raven) keeps a 64-dword "patch" sequence right after the ring proper, at dword index wptr + `max_dw` x
`amdgpu_sched_hw_submission`; the ring is allocated with 256 extra bytes for it. The sequence, in dword counts:

| Steps | Content | Dwords |
|---|---|---|
| 1-2 | register write `UVD_LMI_JRBC_RB_MEM_RD_64BIT_BAR_LOW` = ring address low, then `_HIGH` = high | 4 + 4 |
| 3-5 | three memory reads: `PACKETJ(0, 0, 0, TYPE2)`, 0 | 3 x 2 |
| 6 | `UVD_JRBC_RB_CNTL` = 0x13 (no fetch, rptr writable) | 4 |
| 7 | `UVD_JRBC_RB_REF_DATA` = 1 | 4 |
| 8 | conditional read: `UVD_JRBC_RB_COND_RD_TIMER` = 0x01400200, `UVD_JRBC_RB_REF_DATA` = 1, `UVD_JRBC_EXTERNAL_REG_BASE` header, then (address, `PACKETJ(0, 0, 0, TYPE3)`) or (0, `PACKETJ(reg, 0, 0, TYPE3)`) per the range rule, then mask 1 | 8 |
| 9-21 | 13 NOPs: `PACKETJ(0, 0, 0, TYPE6)`, 0 | 26 |
| 22 | `UVD_JRBC_RB_RPTR` = 0 | 4 |
| 23 | `UVD_JRBC_RB_CNTL` = 0x12 (fetch again) | 4 |
| | total | 64 |

Each register write is 4 dwords: `PACKETJ(UVD_JRBC_EXTERNAL_REG_BASE, 0, 0, TYPE0)`, then either (byte address, `PACKETJ(0, 0, 0,
TYPE0)`) or, for byte addresses in 0x1F800-0x21FFF and 0x1E000-0x1E1FF, (0, `PACKETJ(byte address >> 2, 0, 0, TYPE0)`), then the
value. Register offsets (VCN 1.0 header, segment 1): `UVD_JRBC_RB_RPTR` 0x0457, `UVD_JRBC_RB_CNTL` 0x050A,
`UVD_LMI_JRBC_RB_MEM_RD_64BIT_BAR_LOW/HIGH` 0x0510/0x0511, `UVD_JRBC_RB_REF_DATA` 0x0512, `UVD_JRBC_RB_COND_RD_TIMER` 0x0513,
`UVD_JRBC_EXTERNAL_REG_BASE` 0x0517.

## 8. `radeon` UVD 1.0 and 2.2 (R600 to Southern Islands)

The legacy `radeon` driver runs UVD on R600-class to SI parts with three resume variants and one common start (`uvd_v1_0_start`).
Byte addresses (MMIO byte offsets):

| Register | Byte address | Header |
|---|---|---|
| `UVD_SEMA_ADDR_LOW` / `_HIGH` / `UVD_SEMA_CMD` | 0xEF00 / 0xEF04 / 0xEF08 | r600d.h, rv770d.h |
| `UVD_GPCOM_VCPU_CMD` / `_DATA0` / `_DATA1` | 0xEF0C / 0xEF10 / 0xEF14 | r600d.h |
| `UVD_NO_OP` | 0xEFFC | r600d.h |
| `UVD_SEMA_CNTL` | 0xF400 | r600d.h |
| `UVD_RB_ARB_CTRL` | 0xF480 | r600d.h |
| `UVD_LMI_EXT40_ADDR` | 0xF498 | r600d.h |
| `UVD_CGC_GATE` | 0xF4A8 | r600d.h |
| `UVD_VCPU_CHIP_ID` | 0xF4D4 | rv770d.h |
| `UVD_VCPU_CACHE_OFFSET0..2`, `_SIZE0..2` (rv770d.h set) | 0xF4D8 .. 0xF4EC | rv770d.h |
| `UVD_LMI_CTRL2` | 0xF4F4 | r600d.h |
| `UVD_MASTINT_EN` | 0xF500 | r600d.h |
| `UVD_FW_START` | 0xF51C | r600d.h |
| `UVD_LMI_ADDR_EXT` | 0xF594 | r600d.h |
| `UVD_LMI_CTRL` | 0xF598 | r600d.h |
| `UVD_LMI_SWAP_CNTL` / `UVD_MP_SWAP_CNTL` | 0xF5B4 / 0xF5BC | r600d.h |
| `UVD_MPC_SET_MUXA0` .. `UVD_MPC_SET_MUX` | 0xF5E4 .. 0xF5F4 | r600d.h |
| `UVD_VCPU_CACHE_OFFSET0..2`, `_SIZE0..2` (r600d.h / cikd.h set) | 0xF608 .. 0xF61C | r600d.h, cikd.h |
| `UVD_VCPU_CNTL` | 0xF660 | r600d.h |
| `UVD_SOFT_RESET` | 0xF680 | r600d.h |
| `UVD_RBC_RB_BASE`, `_RPTR`, `_WPTR`, `_WPTR_CNTL`, `_CNTL` | 0xF68C, 0xF690, 0xF694, 0xF698, 0xF6A4 | r600d.h |
| `UVD_STATUS` | 0xF6BC | r600d.h |
| `UVD_SEMA_TIMEOUT_STATUS`, `_WAIT_INCOMPLETE_TIMEOUT_CNTL`, `_WAIT_FAULT_TIMEOUT_CNTL`, `_SIGNAL_INCOMPLETE_TIMEOUT_CNTL` | 0xF6C0, 0xF6C4, 0xF6C8, 0xF6CC | r600d.h |
| `UVD_CONTEXT_ID` | 0xF6F4 | r600d.h |
| `SRBM_SOFT_RESET.SOFT_RESET_UVD` | 0x0E60 bit 18 | r600d.h |

Which resume runs:

| Chips | Resume | Window registers |
|---|---|---|
| R600-class (R600, RV610, RV620, RV630, RV635, RV670, RS780/RS880, started from `r600.c`), RV770 | UVD 1.0 | 0xF608.. set |
| RV710/RV730/RV740, Evergreen, Northern Islands, Southern Islands | UVD 2.2 | 0xF4D8.. set (rv770d.h), plus `UVD_VCPU_CHIP_ID` |
| CIK (Bonaire, Kaveri, Kabini, Hawaii, Mullins) | UVD 4.2 | 0xF608.. set (cikd.h) |

Disagreement: for SI the `radeon` driver programs the windows at 0xF4D8-0xF4EC (dword 0x3D36-0x3D3B) and writes
`UVD_VCPU_CHIP_ID`, while the `amdgpu` UVD 3.1 code uses `UVD_VCPU_CACHE_OFFSET0` at dword 0x3D82 (byte 0xF608) from its
`uvd_3_1_d.h` header, with the key-select handshake on `UVD_FW_START` instead of a chip id. Both drivers support SI. This document's
UVD 3.1 description (main document 7.2) follows `amdgpu`.

UVD 1.0 resume (windows in 8-byte units):

1. offset0 = (BO >> 3) + 16 (the firmware starts 128 bytes into the buffer); size0 = page_align(fw size) >> 3.
2. offset1 = offset0 + size0; size1 = heap (256 KiB) >> 3.
3. offset2 = offset1 + size1; size2 = (stack 200 KiB + 50 KiB x handles) >> 3.
4. `UVD_LMI_ADDR_EXT` = (a << 12) | a with a = BO bits 31:28.
5. `UVD_LMI_EXT40_ADDR` = BO bits 39:32 | (9 << 16) | (1 << 31).
6. `UVD_FW_START` = the first dword of the loaded firmware.

UVD 2.2 resume: as 1.0 except offset0 = BO >> 3 and size0 = page_align(fw size + 4) >> 3, no `UVD_FW_START` write, and
`UVD_VCPU_CHIP_ID` set per chip: RV710 0x01000005, RV730 0x01000006, RV740 0x01000007, Cypress/Hemlock 0x01000008, Juniper 0x01000009,
Redwood 0x0100000A, Cedar 0x0100000B, Sumo/Sumo2 0x0100000C, Palm 0x0100000E, Cayman 0x0100000F, Barts 0x01000010, Turks 0x01000011,
Caicos 0x01000012, Tahiti 0x01000014, Verde 0x01000015, Pitcairn/Oland 0x01000016, Aruba 0x01000017. Other chips: resume fails.
RV770 uses the UVD 1.0 resume.

Start (`uvd_v1_0_start`, every generation in `radeon`):

| Step | Action | Delay after |
|---|---|---|
| 1 | `UVD_CGC_GATE` = 0 | |
| 2 | `UVD_MASTINT_EN` bit 1 = 0 | |
| 3 | `UVD_LMI_CTRL2` bit 8 = 1 (stall UMC); `UVD_RB_ARB_CTRL` bit 3 = 1 | 1 ms |
| 4 | `UVD_SOFT_RESET` = LMI, VCPU, LBSI, RBC, CSM, CXW, TAP, LMI_UMC | 5 ms |
| 5 | `SRBM_SOFT_RESET.SOFT_RESET_UVD` = 0 | 5 ms |
| 6 | `UVD_LMI_CTRL` = 0x40 \| bit 8 \| bit 13 \| bit 21 \| bit 9 \| bit 20 (= 0x00302340) | |
| 7 | swap registers 0 (0xA / 0 on big-endian); MPC muxes as UVD 7 (3, step 5) | |
| 8 | `UVD_SOFT_RESET` = VCPU only | 5 ms |
| 9 | `UVD_VCPU_CNTL` = bit 9 (clock enable); clear `UVD_LMI_CTRL2` bit 8 and `UVD_RB_ARB_CTRL` bit 3 | |
| 10 | `UVD_SOFT_RESET` = 0 | 10 ms |
| 11 | boot poll as UVD 7 (3, step 9) | |
| 12 | `UVD_MASTINT_EN` bits 2:1 = 3 | |
| 13 | `UVD_RBC_RB_CNTL` = 0x11010101; `UVD_RBC_RB_WPTR_CNTL` = 0; `UVD_LMI_EXT40_ADDR` = ring bits 39:32 \| (7 << 16) \| (1 << 31); `UVD_RBC_RB_RPTR` = 0; wptr = rptr; `UVD_RBC_RB_BASE` = ring address; `UVD_RBC_RB_CNTL` bits 16, 12:8, 4:0 = (1 << 8) \| log2(ring bytes) | |

After start, `uvd_v1_0_init` submits on the ring: the three semaphore timeout registers = 0xFFFFF each,
`UVD_SEMA_TIMEOUT_STATUS` = 8, `UVD_SEMA_CNTL` = 3. Clocks during init: 10 MHz/10 MHz (VCLK/DCLK) before RV740, 53.3/40 MHz
otherwise, then 0 after. Chip quirks after a successful init: RV610/RV630/RV620 write `MC_CONFIG` (byte 0x2000) = 0, then 1 << 4,
`RS_DQ_RD_RET_CONF` (0x2348) = 0x3F, `MC_CONFIG` = 0x1F; those and RV670/RV635 then set `UVD_VCPU_CNTL` bit 4.

Stop: `UVD_RBC_RB_CNTL` = 0x11010101; stall (`LMI_CTRL2` bit 8, `RB_ARB_CTRL` bit 3), wait 1 ms; `UVD_SOFT_RESET` = VCPU, wait 5 ms;
`UVD_VCPU_CNTL` = 0; unstall.

Fences: UVD 1.0 writes `UVD_GPCOM_VCPU_DATA0` = fence address low, `DATA1` = sequence, `CMD` = 0, then `DATA0` = 0, `DATA1` = 0,
`CMD` = 2 (trap). UVD 2.2 and later first write `UVD_CONTEXT_ID` = sequence, then `DATA0` = address low, `DATA1` = address bits
39:32, `CMD` = 0, then the same trap. Semaphores (UVD 2.2): `UVD_SEMA_ADDR_LOW` = (addr >> 3) & 0xFFFFF, `_HIGH` =
(addr >> 23) & 0xFFFFF, `UVD_SEMA_CMD` = 1 wait / 0 signal.

Firmware files: `radeon/R600_uvd.bin`, `RS780_uvd.bin`, `RV770_uvd.bin`, `RV710_uvd.bin`, `CYPRESS_uvd.bin`, `SUMO_uvd.bin`,
`TAHITI_uvd.bin`, `BONAIRE_uvd.bin` (legacy name) and `bonaire_uvd.bin`. Session sizes: 10 default handles, 30 maximum; stack 200 KiB,
heap 256 KiB, 50 KiB per session.
