# Adreno A8xx: programming lists of the downstream KGSL driver

Generated from Qualcomm's downstream Adreno driver (KGSL), `graphics-kernel` branch `gfx-kernel.lnx.16.0.r15-rel`
(commit 7f4e7b27, files `adreno-gpulist.h`, `adreno_gen8.c`, `adreno_gen8.h`, `gen8_reg.h`), and from the context-record
tables inside the SQE images of `linux-firmware` (`qcom/gen8*_sqe.fw`, read as data). Companion of
[AdrenoA8xx.md](AdrenoA8xx.md); the Linux lists are in [AdrenoA8xx.Catalog.md](AdrenoA8xx.Catalog.md). KGSL is a
separate source from mainline: where it disagrees with Linux, both values are given and the main document says which
one mainline uses. Offsets are 32-bit words from the GPU register base; register names are KGSL's (`GEN8_` prefix
dropped), which differ from Mesa's names in places (for example `CP_PROTECT_REG_GLOBAL` = Mesa `CP_PROTECT_GLOBAL`).

## KGSL GPU entries

KGSL names chips by a revision `8.minor.patch`. The GMU chip ID that both drivers write to `GMU_GENERAL_10` is
`major << 24 | minor << 16 | patch << 8`, which ties each KGSL revision to a Linux chip entry. Entries marked "Mesa
only" have no Linux entry; the chip named there is matched by GMEM size, slice count and family (see the main
document, section 1), not by a chip ID, because KGSL matches devices by device-tree compatible string.

| KGSL rev | GMU chip ID | Chip | KGSL family | GMEM | Physical slices |
|---|---|---|---|---|---|
| 8.0.0 | 0x08000000 | A830 (earlier stepping of 0x44050001) | gen8_0_x | 12 MiB | 3 |
| 8.0.1 | 0x08000100 | A830 0x44050001 | gen8_0_x | 12 MiB | 3 |
| 8.2.0 | 0x08020000 | A840 (earlier stepping of 0x44050a01) | gen8_2_x | 18 MiB | 3 |
| 8.2.1 | 0x08020100 | A840 0x44050a01 | gen8_2_x | 18 MiB | 3 |
| 8.3.0 | 0x08030000 | A810 0x44010000 | gen8_3_0 | 576 KiB | 1 |
| 8.4.0 | 0x08040000 | no Linux entry; matches Mesa A831 (0x44050100, A830 parameters) | gen8_0_x | 12 MiB | 3 |
| 8.5.0 | 0x08050000 | no Linux or Mesa entry (A840 parameters) | gen8_2_x | 18 MiB | 3 |
| 8.6.0 | 0x08060000 | no Linux entry; matches Mesa A825 (0x44030000) | gen8_0_x | 2432 KiB | 2 |
| 8.8.0 | 0x08080000 | no Linux entry; 1-slice A810-class part (Mesa A812 0x44010200 is a candidate) | gen8_3_0 | 576 KiB | 1 |
| 8.9.0 | 0x08090000 | no Linux entry; matches Mesa A829 (0x44030a20, GEN2) | gen8_2_x | 2432 KiB | 2 |
| 8.17.0 | 0x08110000 | no Linux or Mesa entry; 1-slice A810-class part | gen8_3_0 | 576 KiB | 1 |

Physical slice counts are KGSL's `GEN8_x_y_NUM_PHYSICAL_SLICES` (8.0: 3, 8.2: 3, 8.3: 1, 8.6: 2, 8.9: 2; the others use
their family's value). On the `gen8_2_x` family (8.2, 8.5, 8.9) KGSL reads `CX_MISC_SLICE_ENABLE_FINAL` and puts the
enabled-slice count in chip-ID bits 7:4, as Linux does for GEN2; the other families always enable all slices.

| KGSL rev | SQE | GMU | AQE | Zap | Highest bank bit | GMU hub clock (MHz) | Context record (KiB, fallback) | Non-context list | Protect list | GBIF list | GMU AO clock-gating list |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 8.0.0 | gen80000_sqe.fw | gen80000_gmu.bin | gen80000_aqe.fw | gen80000_zap.mbn | 16 | 200 | 13536 | gen8_0_0_nonctxt_regs | gen8_0_0_protected_regs | gen8_0_0_gbif_cx_regs | gen8_ao_hwcg_regs |
| 8.0.1 | gen80000_sqe.fw | gen80000_gmu.bin | gen80000_aqe.fw | gen80000_zap.mbn | 16 | 200 | 13536 | gen8_0_0_nonctxt_regs | gen8_0_0_protected_regs | gen8_0_0_gbif_cx_regs | gen8_ao_hwcg_regs |
| 8.2.0 | gen80200_sqe.fw | gen80200_gmu.bin | gen80200_aqe.fw | gen80200_zap.mbn | 16 | 150 | 19708 | gen8_2_0_nonctxt_regs | gen8_2_0_protected_regs | gen8_0_0_gbif_cx_regs | gen8_2_0_ao_hwcg_regs |
| 8.2.1 | gen80200_sqe.fw | gen80200_gmu.bin | gen80200_aqe.fw | gen80200_zap.mbn | 16 | 150 | 19708 | gen8_2_0_nonctxt_regs | gen8_2_0_protected_regs | gen8_0_0_gbif_cx_regs | gen8_2_0_ao_hwcg_regs |
| 8.3.0 | gen80300_sqe.fw | gen80300_gmu.bin | - | gen80300_zap.mbn | 15 | 200 | 4558 | gen8_3_0_nonctxt_regs | gen8_0_0_protected_regs | gen8_3_0_gbif_cx_regs | gen8_ao_hwcg_regs |
| 8.4.0 | gen80000_sqe.fw | gen80000_gmu.bin | gen80000_aqe.fw | gen80000_zap.mbn | 16 | 200 | 13536 | gen8_4_0_nonctxt_regs | gen8_0_0_protected_regs | gen8_0_0_gbif_cx_regs | gen8_ao_hwcg_regs |
| 8.5.0 | gen80200_sqe.fw | gen80200_gmu.bin | gen80200_aqe.fw | gen80200_zap.mbn | 16 | 150 | 19708 | gen8_2_0_nonctxt_regs | gen8_2_0_protected_regs | gen8_0_0_gbif_cx_regs | gen8_2_0_ao_hwcg_regs |
| 8.6.0 | gen80000_sqe.fw | gen80600_gmu.bin | gen80000_aqe.fw | gen80000_zap.mbn | 16 | 200 | 3372 | gen8_6_0_nonctxt_regs | gen8_0_0_protected_regs | gen8_3_0_gbif_cx_regs | gen8_ao_hwcg_regs |
| 8.8.0 | gen80300_sqe.fw | gen80800_gmu.bin | - | gen80300_zap.mbn | 14 | 200 | 4558 | gen8_3_0_nonctxt_regs | gen8_0_0_protected_regs | gen8_8_0_gbif_cx_regs | gen8_ao_hwcg_regs |
| 8.9.0 | gen80900_sqe.fw | gen80900_gmu.bin | gen80900_aqe.fw | gen80900_zap.mbn | 16 | 200 | 3708 | gen8_9_0_nonctxt_regs | gen8_2_0_protected_regs | gen8_0_0_gbif_cx_regs | gen8_2_0_ao_hwcg_regs |
| 8.17.0 | gen80300_sqe.fw | gen81700_gmu.bin | - | gen80300_zap.mbn | 15 | 200 | 1038 | gen8_3_0_nonctxt_regs | gen8_0_0_protected_regs | gen8_3_0_gbif_cx_regs | gen8_ao_hwcg_regs |

Features KGSL enables per entry (its `ADRENO_*` flags): all entries have APRIV, IOCOHERENT, IFPC and PREEMPTION. LPAC and
AQE: 8.0, 8.2, 8.4, 8.5, 8.6, 8.9 (not the 1-slice 8.3, 8.8, 8.17). CLX: 8.0 and 8.2 (8.5 points at the A840 CLX table but lacks the `ADRENO_CLX` flag, so it never sends it). ACD: all but 8.3 and 8.8. GMU
thermal mitigation: 8.0, 8.2, 8.5, 8.9. BCL: all but 8.3. Hardware fences: 8.0, 8.2, 8.4, 8.5, 8.8, 8.9. KGSL drives every A8xx
through the GMU hardware scheduler (`adreno_gen8_hwsched_gpudev`); see the main document, section 10.

Other per-entry values: hang-detect cycles 0xcfffff on all entries (`RBBM_INTERFACE_HANG_INT_CNTL` bits 27:0); NoC
timeout 3410 us (6800 us on 8.6; the 8.3 entry sets none); `uche_gmem_alignment` 64 MiB (the GMEM base, as in Linux); bus width 32; DDR channels 4
(1 on 8.8, 2 on 8.3 and 8.17); BCL data 1 (response type only) except the `gen8_2_x` entries 8.2/8.5, which use throttle levels
62, 75 and 83 percent (value 0x1f4ba7).

## Context-record sizes in the SQE firmware

The SQE image (after its first dword, which is not loaded) carries a table that gives the preemption record size per
GPU. Dword 5 of the loaded image holds the magic 0xADDED in bits 23:0; bits 23:0 of dword 6 give the dword offset of
the table. The table starts with a 16-byte header: version (bits 11:0 minor, 31:12 major), a 16-bit count of dwords per
GPU entry, a 16-bit number of entries, and two reserved dwords. Each entry holds the hardware version (bits 31:28
major, 27:16 minor, 15:0 step, always 0), the record size in KiB and the AQE share of it in KiB. From table version
2 on, the size excludes GMEM: the driver adds the GMEM size (of the enabled slices). KGSL uses this table when it is
present and its fixed `ctxt_record_size` only as a fallback; the AQE record is 16 KiB when the table gives none.

### gen80000_sqe.fw

Table at loaded dword 12764, version 1, 3 dwords per entry, 8 entries.

| HW version | Record (KiB) | AQE (KiB) |
|---|---|---|
| 8.3 | 1038 | 0 |
| 0 (empty entry) | 3688 | 0 |
| 8.6 | 3372 | 16 |
| 8.9 | 3708 | 16 |
| 8.0 | 13536 | 16 |
| 8.4 | 13536 | 16 |
| 8.2 | 19708 | 16 |
| 8.11 | 19708 | 16 |

### gen80100_sqe.fw

Table at loaded dword 13845, version 2, 3 dwords per entry, 12 entries.

| HW version | Record (KiB) | AQE (KiB) | Record + GMEM of the full chip (KiB) |
|---|---|---|---|
| 8.11 | 1276 | 16 | 19708 |
| 8.0 | 1248 | 16 | 13536 |
| 8.9 | 1276 | 16 | 3708 |
| 8.0 | 1248 | 16 | 13536 |
| 8.6 | 940 | 16 | 3372 |
| 8.10 | 1584 | 16 | 17712 |
| 8.2 | 1276 | 16 | 19708 |
| 8.4 | 1248 | 16 | 13536 |
| 8.5 | 1276 | 16 | 19708 |
| 8.8 | 462 | 0 | 1038 |
| 8.1 | 1584 | 16 | 23088 |
| 8.3 | 462 | 0 | 1038 |

### gen80200_sqe.fw

Table at loaded dword 13588, version 2, 3 dwords per entry, 12 entries.

| HW version | Record (KiB) | AQE (KiB) | Record + GMEM of the full chip (KiB) |
|---|---|---|---|
| 8.11 | 1276 | 16 | 19708 |
| 8.0 | 1248 | 16 | 13536 |
| 8.9 | 1276 | 16 | 3708 |
| 8.0 | 1248 | 16 | 13536 |
| 8.6 | 940 | 16 | 3372 |
| 8.10 | 1584 | 16 | 17712 |
| 8.2 | 1276 | 16 | 19708 |
| 8.4 | 1248 | 16 | 13536 |
| 8.5 | 1276 | 16 | 19708 |
| 8.8 | 462 | 0 | 1038 |
| 8.1 | 1584 | 16 | 23088 |
| 8.3 | 462 | 0 | 1038 |

### gen81100_sqe.fw

Table at loaded dword 16047, version 2, 3 dwords per entry, 12 entries.

| HW version | Record (KiB) | AQE (KiB) | Record + GMEM of the full chip (KiB) |
|---|---|---|---|
| 8.11 | 1276 | 16 | 19708 |
| 8.0 | 1248 | 16 | 13536 |
| 8.9 | 1276 | 16 | 3708 |
| 8.0 | 1248 | 16 | 13536 |
| 8.6 | 940 | 16 | 3372 |
| 8.10 | 1584 | 16 | 17712 |
| 8.2 | 1276 | 16 | 19708 |
| 8.4 | 1248 | 16 | 13536 |
| 8.5 | 1276 | 16 | 19708 |
| 8.8 | 462 | 0 | 1038 |
| 8.1 | 1584 | 16 | 23088 |
| 8.3 | 462 | 0 | 1038 |

The GMEM sizes used in the last column are those of the Linux and KGSL entries (8.1 = Glymur X2 0x44070001, 21 MiB;
8.10 = x285 0x44060000, 15.75 MiB; 8.11 = A850). The sums equal the Linux record sizes for A830 (13536), X2 (23088),
A840 and A850 (19708) and x285 (17712), and KGSL's for 8.6 (3372) and 8.9 (3708). For 8.3 (A810) these images give
462 + 576 = 1038 KiB, the value KGSL's 8.17 entry carries, while Linux and KGSL's 8.3 entry allocate 4558 KiB. The A810
itself loads `gen80300_sqe.fw` (in Linux and KGSL), which is not in linux-firmware, so its own table could not be read. No table
in these images has an entry for 8.14 (A845); Linux gives A845 13564 KiB.

## What the commented values do

KGSL annotates some entries of its non-context lists. Restated here; bits not listed are not explained by any source.

| Register | Value or bit | Effect |
|---|---|---|
| PC_CHICKEN_BITS_1 | 0x00000023 through BV (8.3 list; BR gets 0x00000003, so bit 5 is the added bit) | Avoid partially filled waves at VFD. |
| PC_CHICKEN_BITS_3 | bit 22 | Turns off throttling of the BR pipe. |
| UCHE_GBIF_GX_CONFIG | 0x010240e0 | GX-side GBIF configuration (value only). |
| RB_CCU_CNTL | 0x00000068 | Lets resolves and unresolves run fully concurrently. |
| RB_RESOLVE_PREFETCH_CNTL | 7 | Allows 32 outstanding resolve transactions. |
| RB_CMP_DBG_ECO_CNTL | bit 14 | UCHE request timeout of 16 cycles in the CCU/UCHE arbitration. |
| RB_RBP_CNTL | bit 5 | Turns off the dead-draw merge between RB and HLSQ. |
| RB_RBP_CNTL | bit 6 | Turns off the pre-MVCC dead-draw merge between LRZ and RB. |
| RB_CCU_DBG_ECO_CNTL | 0x00002200 | Partly enables perf clear and turns off DINT data forwarding of colour/depth back-end data in the CCU. |
| RB_DBG_ECO_CNTL | bit 17 | RB does not return end-of-block early to LRZ in conservative-Z mode. |
| SP_PERFCTR_SHADER_MASK | 0x3f | Every shader stage counts toward the SP performance counters. |
| SP_CHICKEN_BITS | bit 26 | Turns off the mode-switch optimisation in UMAS. |
| SP_CHICKEN_BITS_1 | bit 26 | One eviction-buffer wave slot per ALU group. |
| SP_CHICKEN_BITS_1 | bit 30 | Turns off LPAC auto-promotion. |
| SP_CHICKEN_BITS_2 | bit 22 | Turns off out-of-order retirement of pixel-shader waves. |
| SP_CHICKEN_BITS_2 | bit 23 | Half-wave mode, with half-precision sources and destinations for the matrix-multiply instructions. |
| SP_SS_CHICKEN_BITS_0 | bit 3 | Turns off the LPAC large-local-memory mode. |
| SP_HLSQ_DBG_ECO_CNTL_1 | bit 17 | HLSQ ignores shared-constant feedback from SP. |
| SP_HLSQ_DBG_ECO_CNTL_2 | bit 24 | Turns off compute dead-batch merging. |
| SP_HLSQ_DBG_ECO_CNTL_3 | bit 7 | Turns off the HLSQ stproc stc_buf mode. |
| TPL1_DBG_ECO_CNTL | bit 20 | Turns off the TP alpha-only feature. |
| TPL1_DBG_ECO_CNTL1 | 0x724 (bits 2, 5, 8-10) | Cubemap small-mip-level optimisation settings (8.0 family and 8.3; the 8.2 family uses 0x720). |
| TPL1_DBG_ECO_CNTL1 | bit 26 | Turns off the final clamp of bicubic filtering. |
| UCHE_MODE_CNTL | bit 19 | Turns off tag-bank-ID hashing. |
| UCHE_CCHE_CACHE_WAYS | 0x800 | Limits the number of ways per set that GMEM requests may use. |
| UCHE_HW_DBG_CNTL | bit 8 | Turns off the write slow pointer in the data-phase queue. |
| UCHE_VARB_IDLE_TIMEOUT | 0x20 | Cycles before UCHE switches to serving the CCU. |
| VSC_KMD_DBG_ECO_CNTL | bit 11 | Turns off the redundant-tile-data optimisation. |

## gen8_0_0_gbif_cx_regs

GBIF CX list written before the GMU starts (8.0, 8.2, 8.4, 8.5, 8.9). Linux writes the same five GBIF values on A830/A840/X2 and then `GMU_MRC_GBIF_QOS_CTRL` = 0x33 separately; KGSL has it as the last entry of the list.

| Offset | Register | Value |
|---|---|---|
| 0x03c03 | GBIF_QSB_SIDE0 | 0x00071e20 |
| 0x03c04 | GBIF_QSB_SIDE1 | 0x00071e20 |
| 0x03c05 | GBIF_QSB_SIDE2 | 0x00071e20 |
| 0x03c06 | GBIF_QSB_SIDE3 | 0x00071e20 |
| 0x03c00 | GBIF_CX_CONFIG | 0x20023000 |
| 0x1f50b | GMUCX_MRC_GBIF_QOS_CTRL | 0x00000033 |

## gen8_3_0_gbif_cx_regs

GBIF CX list of 8.3, 8.6 and 8.17: no `GMU_MRC_GBIF_QOS_CTRL` write.

| Offset | Register | Value |
|---|---|---|
| 0x03c03 | GBIF_QSB_SIDE0 | 0x00071e20 |
| 0x03c04 | GBIF_QSB_SIDE1 | 0x00071e20 |
| 0x03c05 | GBIF_QSB_SIDE2 | 0x00071e20 |
| 0x03c06 | GBIF_QSB_SIDE3 | 0x00071e20 |
| 0x03c00 | GBIF_CX_CONFIG | 0x20023000 |

## gen8_8_0_gbif_cx_regs

GBIF CX list of 8.8: `GBIF_CX_CONFIG` bits 31:29 = 2 instead of 1.

| Offset | Register | Value |
|---|---|---|
| 0x03c03 | GBIF_QSB_SIDE0 | 0x00071e20 |
| 0x03c04 | GBIF_QSB_SIDE1 | 0x00071e20 |
| 0x03c05 | GBIF_QSB_SIDE2 | 0x00071e20 |
| 0x03c06 | GBIF_QSB_SIDE3 | 0x00071e20 |
| 0x03c00 | GBIF_CX_CONFIG | 0x40023000 |

## gen8_ao_hwcg_regs

GMU always-on clock-gating values (8.0, 8.3, 8.4, 8.6, 8.8, 8.17), written when hardware clock gating is enabled and 0 when it is disabled.

| Offset | Register | Value |
|---|---|---|
| 0x23b09 | GMUAO_CGC_MODE_CNTL | 0x00020000 |
| 0x23b0a | GMUAO_CGC_DELAY_CNTL | 0x00010111 |
| 0x23b0b | GMUAO_CGC_HYST_CNTL | 0x00005555 |

## gen8_2_0_ao_hwcg_regs

GMU always-on clock-gating values of the 8.2 family (8.2, 8.5, 8.9). Linux writes the DELAY and HYST values of this list on every A8xx and 0 to MODE.

| Offset | Register | Value |
|---|---|---|
| 0x23b09 | GMUAO_CGC_MODE_CNTL | 0x02220000 |
| 0x23b0a | GMUAO_CGC_DELAY_CNTL | 0x00110111 |
| 0x23b0b | GMUAO_CGC_HYST_CNTL | 0x00055555 |

## gen8_0_0_bicubic_regs

Bicubic weight table (`TPL1_BICUBIC_WEIGHTS_TABLE_1` to `_19`); Linux also writes table entry 0 with 0.

| Offset | Register | Value |
|---|---|---|
| 0x0b607 | TPL1_BICUBIC_WEIGHTS_TABLE_1 | 0x3fe05ff4 |
| 0x0b608 | TPL1_BICUBIC_WEIGHTS_TABLE_2 | 0x3fa0ebee |
| 0x0b609 | TPL1_BICUBIC_WEIGHTS_TABLE_3 | 0x3f5193ed |
| 0x0b60a | TPL1_BICUBIC_WEIGHTS_TABLE_4 | 0x3f0243f0 |
| 0x0b60b | TPL1_BICUBIC_WEIGHTS_TABLE_5 | 0x00000000 |
| 0x0b60c | TPL1_BICUBIC_WEIGHTS_TABLE_6 | 0x3fd093e8 |
| 0x0b60d | TPL1_BICUBIC_WEIGHTS_TABLE_7 | 0x3f4133dc |
| 0x0b60e | TPL1_BICUBIC_WEIGHTS_TABLE_8 | 0x3ea1dfdb |
| 0x0b60f | TPL1_BICUBIC_WEIGHTS_TABLE_9 | 0x3e0283e0 |
| 0x0b610 | TPL1_BICUBIC_WEIGHTS_TABLE_10 | 0x0000ac2b |
| 0x0b611 | TPL1_BICUBIC_WEIGHTS_TABLE_11 | 0x0000f01d |
| 0x0b612 | TPL1_BICUBIC_WEIGHTS_TABLE_12 | 0x00114412 |
| 0x0b613 | TPL1_BICUBIC_WEIGHTS_TABLE_13 | 0x0021980a |
| 0x0b614 | TPL1_BICUBIC_WEIGHTS_TABLE_14 | 0x0051ec05 |
| 0x0b615 | TPL1_BICUBIC_WEIGHTS_TABLE_15 | 0x0000380e |
| 0x0b616 | TPL1_BICUBIC_WEIGHTS_TABLE_16 | 0x3ff09001 |
| 0x0b617 | TPL1_BICUBIC_WEIGHTS_TABLE_17 | 0x3fc10bfa |
| 0x0b618 | TPL1_BICUBIC_WEIGHTS_TABLE_18 | 0x3f9193f7 |
| 0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE_19 | 0x3f7227f7 |

## gen8_0_0_protected_regs

Written to `CP_PROTECT_GLOBAL[slot]`; encoding `start | (end - start) << 18 | noaccess << 31`. The last entry is also
written to `CP_PROTECT_PIPE[15]` of BR, BV (and LPAC when LPAC is on). Compared with Linux `a830_protect`.

| Slot | Mode | First | Last | Encoded | Linux |
|---|---|---|---|---|---|
| 0 | write-protect (reads allowed) | 0x00000 | 0x003a3 | 0x0e8c0000 | same |
| 1 | write-protect (reads allowed) | 0x003b4 | 0x0043f | 0x022c03b4 | same |
| 2 | read+write protect | 0x00440 | 0x0045f | 0x807c0440 | same |
| 3 | write-protect (reads allowed) | 0x00580 | 0x005df | 0x017c0580 | same |
| 4 | read+write protect | 0x005e0 | 0x006ff | 0x847c05e0 | same |
| 5 | write-protect (reads allowed) | 0x0074a | 0x0074f | 0x0014074a | same |
| 6 | write-protect (reads allowed) | 0x00759 | 0x0077f | 0x00980759 | same |
| 7 | write-protect (reads allowed) | 0x00789 | 0x00789 | 0x00000789 | same |
| 8 | write-protect (reads allowed) | 0x0078c | 0x0079f | 0x004c078c | same |
| 9 | read+write protect | 0x00800 | 0x00829 | 0x80a40800 | same |
| 10 | read+write protect | 0x00837 | 0x008e6 | 0x82bc0837 | same |
| 11 | write-protect (reads allowed) | 0x008e7 | 0x009b0 | 0x032408e7 | same |
| 12 | read+write protect | 0x008ec | 0x009af | 0x830c08ec | same |
| 13 | read+write protect | 0x009b1 | 0x00c01 | 0x894009b1 | same |
| 14 | write-protect (reads allowed) | 0x00ce0 | 0x00ce1 | 0x00040ce0 | same |
| 15 | write-protect (reads allowed) | 0x00df0 | 0x00df0 | 0x00000df0 | same |
| 16 | read+write protect | 0x00df1 | 0x00df1 | 0x80000df1 | same |
| 17 | read+write protect | 0x00e01 | 0x00e01 | 0x80000e01 | same |
| 18 | read+write protect | 0x00e03 | 0x02e02 | 0xfffc0e03 | same |
| 19 | read+write protect | 0x03c00 | 0x03cc5 | 0x83143c00 | same |
| 20 | write-protect (reads allowed) | 0x03cc6 | 0x05cc5 | 0x7ffc3cc6 | same |
| 21 | read+write protect | 0x08600 | 0x087ff | 0x87fc8600 | same |
| 22 | read+write protect | 0x08e00 | 0x08eff | 0x83fc8e00 | same |
| 23 | write-protect (reads allowed) | 0x08f00 | 0x08f00 | 0x00008f00 | same |
| 24 | read+write protect | 0x08f01 | 0x090bf | 0x86f88f01 | same |
| 25 | read+write protect | 0x09600 | 0x097ff | 0x87fc9600 | same |
| 26 | write-protect (reads allowed) | 0x0981a | 0x09aff | 0x0b94981a | same |
| 27 | read+write protect | 0x09e00 | 0x09fff | 0x87fc9e00 | same |
| 28 | read+write protect | 0x0a600 | 0x0a7ff | 0x87fca600 | same |
| 29 | read+write protect | 0x0ae00 | 0x0ae00 | 0x8000ae00 | same |
| 30 | read+write protect | 0x0ae02 | 0x0ae06 | 0x8010ae02 | same |
| 31 | read+write protect | 0x0ae08 | 0x0ae0e | 0x8018ae08 | same |
| 32 | read+write protect | 0x0ae10 | 0x0b17f | 0x8dbcae10 | same |
| 33 | read+write protect | 0x0b600 | 0x0d5ff | 0xfffcb600 | same |
| 34 | read+write protect | 0x0dc00 | 0x0fbff | 0xfffcdc00 | same |
| 35 | write-protect (reads allowed) | 0x0fc00 | 0x11bff | 0x7ffcfc00 | same |
| 36 | read+write protect | 0x18400 | 0x1843f | 0x80fd8400 | same |
| 37 | write-protect (reads allowed) | 0x18440 | 0x1857f | 0x04fd8440 | same |
| 38 | read+write protect | 0x18580 | 0x1a57f | 0xfffd8580 | same |
| 39 | read+write protect | 0x1b400 | 0x1d3ff | 0xfffdb400 | same |
| 40 | read+write protect | 0x1f400 | 0x1f877 | 0x91ddf400 | same |
| 41 | write-protect (reads allowed) | 0x1f878 | 0x1ffff | 0x1e1df878 | same |
| 42 | read+write protect | 0x1f930 | 0x1fc59 | 0x8ca5f930 | same |
| 43 | read+write protect | 0x20000 | 0x21fff | 0xfffe0000 | same |
| 44 | read+write protect | 0x27800 | 0x2787f | 0x81fe7800 | same |
| 45 | write-protect (reads allowed) | 0x27880 | 0x27c01 | 0x0e067880 | same |
| 46 | read+write protect | 0x27882 | 0x27883 | 0x80067882 | same |
| 63 | read+write protect | 0x27c02 | 0x27c02 | 0x80027c02 | no slot 63 in Linux |

Linux slots with no KGSL entry: 47 (0x27c02-0x27c02).

## gen8_2_0_protected_regs

Written to `CP_PROTECT_GLOBAL[slot]`; encoding `start | (end - start) << 18 | noaccess << 31`. The last entry is also
written to `CP_PROTECT_PIPE[15]` of BR, BV (and LPAC when LPAC is on). Compared with Linux `a840_protect`.

| Slot | Mode | First | Last | Encoded | Linux |
|---|---|---|---|---|---|
| 0 | write-protect (reads allowed) | 0x00008 | 0x003a3 | 0x0e6c0008 | same |
| 1 | write-protect (reads allowed) | 0x003b4 | 0x0043f | 0x022c03b4 | same |
| 2 | read+write protect | 0x00440 | 0x0045f | 0x807c0440 | same |
| 3 | write-protect (reads allowed) | 0x00580 | 0x005df | 0x017c0580 | same |
| 4 | read+write protect | 0x005e0 | 0x006ff | 0x847c05e0 | same |
| 5 | write-protect (reads allowed) | 0x0074a | 0x0074f | 0x0014074a | same |
| 6 | write-protect (reads allowed) | 0x00759 | 0x00774 | 0x006c0759 | same |
| 7 | read+write protect | 0x00775 | 0x0077f | 0x80280775 | same |
| 8 | write-protect (reads allowed) | 0x00789 | 0x00789 | 0x00000789 | same |
| 9 | write-protect (reads allowed) | 0x0078c | 0x0079f | 0x004c078c | same |
| 10 | read+write protect | 0x00800 | 0x00829 | 0x80a40800 | same |
| 11 | read+write protect | 0x00837 | 0x008e6 | 0x82bc0837 | same |
| 12 | write-protect (reads allowed) | 0x008e7 | 0x009b0 | 0x032408e7 | same |
| 13 | read+write protect | 0x008ec | 0x009af | 0x830c08ec | same |
| 14 | read+write protect | 0x009b1 | 0x00c01 | 0x894009b1 | same |
| 15 | read+write protect | 0x00c07 | 0x00c0f | 0x80200c07 | same |
| 16 | write-protect (reads allowed) | 0x00ce0 | 0x00ce1 | 0x00040ce0 | same |
| 17 | write-protect (reads allowed) | 0x00df0 | 0x00df0 | 0x00000df0 | same |
| 18 | read+write protect | 0x00df1 | 0x00df1 | 0x80000df1 | same |
| 19 | read+write protect | 0x00e01 | 0x00e01 | 0x80000e01 | same |
| 20 | read+write protect | 0x00e03 | 0x02e02 | 0xfffc0e03 | same |
| 21 | read+write protect | 0x03c00 | 0x03cc5 | 0x83143c00 | same |
| 22 | write-protect (reads allowed) | 0x03cc6 | 0x03cff | 0x00e43cc6 | same |
| 23 | read+write protect | 0x03d00 | 0x05cff | 0xfffc3d00 | same |
| 24 | read+write protect | 0x08600 | 0x087ff | 0x87fc8600 | same |
| 25 | read+write protect | 0x08e00 | 0x08eff | 0x83fc8e00 | same |
| 26 | write-protect (reads allowed) | 0x08f00 | 0x08f00 | 0x00008f00 | same |
| 27 | read+write protect | 0x08f01 | 0x090bf | 0x86f88f01 | same |
| 28 | read+write protect | 0x09600 | 0x097ff | 0x87fc9600 | same |
| 29 | write-protect (reads allowed) | 0x0981a | 0x09aff | 0x0b94981a | same |
| 30 | read+write protect | 0x09e00 | 0x09fff | 0x87fc9e00 | same |
| 31 | read+write protect | 0x0a600 | 0x0a7ff | 0x87fca600 | same |
| 32 | read+write protect | 0x0a82e | 0x0a82e | 0x8000a82e | same |
| 33 | read+write protect | 0x0ae00 | 0x0ae00 | 0x8000ae00 | same |
| 34 | read+write protect | 0x0ae02 | 0x0ae06 | 0x8010ae02 | same |
| 35 | read+write protect | 0x0ae08 | 0x0ae0e | 0x8018ae08 | same |
| 36 | read+write protect | 0x0ae10 | 0x0aecf | 0x82fcae10 | same |
| 37 | write-protect (reads allowed) | 0x0aed0 | 0x0aeff | 0x00bcaed0 | same |
| 38 | read+write protect | 0x0af00 | 0x0b17f | 0x89fcaf00 | same |
| 39 | read+write protect | 0x0b600 | 0x0d5ff | 0xfffcb600 | same |
| 40 | read+write protect | 0x0dc00 | 0x0fbff | 0xfffcdc00 | same |
| 41 | write-protect (reads allowed) | 0x0fc00 | 0x11bff | 0x7ffcfc00 | same |
| 42 | read+write protect | 0x18400 | 0x1843f | 0x80fd8400 | same |
| 43 | write-protect (reads allowed) | 0x18440 | 0x1857f | 0x04fd8440 | same |
| 44 | read+write protect | 0x18580 | 0x1a57f | 0xfffd8580 | same |
| 45 | read+write protect | 0x1b400 | 0x1d3ff | 0xfffdb400 | same |
| 46 | read+write protect | 0x1f400 | 0x1f877 | 0x91ddf400 | same |
| 47 | write-protect (reads allowed) | 0x1f878 | 0x1fd7f | 0x141df878 | same |
| 48 | read+write protect | 0x1f930 | 0x1fc59 | 0x8ca5f930 | same |
| 49 | read+write protect | 0x1fd80 | 0x21d7f | 0xfffdfd80 | same |
| 50 | read+write protect | 0x27800 | 0x2787f | 0x81fe7800 | same |
| 51 | write-protect (reads allowed) | 0x27880 | 0x27c05 | 0x0e167880 | same |
| 52 | read+write protect | 0x27882 | 0x2788b | 0x80267882 | same |
| 63 | read+write protect | 0x27c06 | 0x27c06 | 0x80027c06 | no slot 63 in Linux |

Linux slots with no KGSL entry: 53 (0x27c06-0x27c06).

## gen8_0_0_nonctxt_regs

Compared with the Linux list `a830_nonctxt_regs` (Catalog companion).

| Offset | Register | Value | Pipes | Linux |
|---|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE | same |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BR+BV | same |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BR+BV | same |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BR+BV | same |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BR+BV | same |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR+BV | same |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BR+BV | same |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00400000 | BR+BV | same |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BR+BV | same |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE | same |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE | same |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR | same |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x0c000000 | BR | same |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR | same |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR | same |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE | same |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE | same |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE | same |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE | same |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE | same |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE | same |
| 0x0ae08 | SP_CHICKEN_BITS_1 | 0x44000000 | NONE | same |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c00000 | NONE | same |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE | same |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE | same |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10000000 | NONE | same |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x04000724 | NONE | 0x06000724 |
| 0x00e01 | UCHE_MODE_CNTL | 0x00080000 | NONE | same |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE | same |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE | same |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x00000100 | NONE | same |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE | same |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BR+BV | same |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BR+BV | same |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BR+BV | same |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BR+BV | same |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00100020 | BR+BV | same |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BR+BV | same |
| 0x00df0 | VSC_KMD_DBG_ECO_CNTL | 0x00000800 | NONE | same |

Only in the Linux list: 0x08e06 RB_CCU_DBG_ECO_CNTL = 0x00002200 (BR).

## gen8_2_0_nonctxt_regs

Compared with the Linux list `a840_nonctxt_regs` (Catalog companion).

| Offset | Register | Value | Pipes | Linux |
|---|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE | same |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BR+BV | same |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | 0x00200000 | BR+BV | same |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BR+BV | same |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BR+BV | same |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BR+BV | same |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR+BV | same |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BR+BV | same |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00500000 | BR+BV | same |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BR+BV | same |
| 0x08e01 | RB_RBP_CNTL | 0x00000060 | BR+BV | 0x00000020 |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR | same |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00002200 | BR | same |
| 0x08e04 | RB_DBG_ECO_CNTL | 0x00020000 | BR+BV | not in Linux |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x12000000 | BR | same |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR | same |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR | same |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE | same |
| 0x00500 | RBBM_SLICE_PERFCTR_CNTL | 0x00000001 | NONE | not in Linux |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE | same |
| 0x0007d | RBBM_POWER_UP_RESET_SW_OVERRIDE | 0x70809060 | NONE | same |
| 0x0007e | RBBM_POWER_UP_RESET_SW_BV_OVERRIDE | 0x30000000 | NONE | same |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE | same |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE | same |
| 0x0002f | RBBM_INTERFACE_HANG_INT_CNTL | 0x0fffffff | NONE | same |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE | same |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE | same |
| 0x0ae03 | SP_CHICKEN_BITS | 0x04000000 | NONE | 0x05000000 |
| 0x0ae05 | SP_SS_CHICKEN_BITS_0 | 0x00000008 | NONE | same |
| 0x0ae08 | SP_CHICKEN_BITS_1 | 0x00000008 | NONE | not in Linux |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c20800 | NONE | 0x00c21800 |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE | same |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE | same |
| 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | 0x00004000 | NONE | same |
| 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 | 0x00020000 | NONE | same |
| 0x0ae74 | SP_HLSQ_DBG_ECO_CNTL_2 | 0x01000000 | NONE | same |
| 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 | 0x00000080 | NONE | same |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE | same |
| 0x0ae6d | SP_READ_SEL | 0x0001ff00 | NONE | same |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10100000 | NONE | same |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x04000720 | NONE | 0x06000720 |
| 0x00e01 | UCHE_MODE_CNTL | 0x80080000 | NONE | same |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE | same |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE | same |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE | same |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE | same |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BR+BV | same |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BR+BV | same |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BR+BV | same |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BR+BV | same |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00000020 | BR+BV | same |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BR+BV | same |

Only in the Linux list: 0x0ae0b SP_CHICKEN_BITS_4 = 0x00000002 (NONE).

## gen8_3_0_nonctxt_regs

Compared with the Linux list `a810_nonctxt_regs` (Catalog companion).

| Offset | Register | Value | Pipes | Linux |
|---|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE | same |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00f80800 | BR+BV | same |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BR+BV | same |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BR+BV | same |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BR+BV | same |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR | 0x00000023, BV |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000023 | BV | same |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BR+BV | same |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00500000 | BR+BV | same |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BR+BV | same |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR | same |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR | same |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR | same |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE | same |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE | same |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE | same |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE | same |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE | same |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE | same |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE | same |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c00000 | NONE | same |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE | same |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE | same |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE | same |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10100000 | NONE | same |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x04000724 | NONE | 0x06000724 |
| 0x00e01 | UCHE_MODE_CNTL | 0x00020000 | NONE | same |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE | same |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE | same |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x00000100 | NONE | same |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE | same |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BR+BV | same |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BR+BV | same |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BR+BV | same |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BR+BV | same |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00100020 | BR+BV | same |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BR+BV | same |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x00900000 | BR | same |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00002200 | BR | same |

## gen8_4_0_nonctxt_regs

No Linux counterpart.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BR+BV |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BR+BV |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BR+BV |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BR+BV |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR+BV |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BR+BV |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00400000 | BR+BV |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BR+BV |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x0c000000 | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae08 | SP_CHICKEN_BITS_1 | 0x44000000 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c00000 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10000000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x04000724 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x00080000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x00000100 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BR+BV |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BR+BV |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BR+BV |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BR+BV |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00100020 | BR+BV |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BR+BV |
| 0x00df0 | VSC_KMD_DBG_ECO_CNTL | 0x00000800 | NONE |

## gen8_6_0_nonctxt_regs

No Linux counterpart.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BR+BV |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BR+BV |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BR+BV |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BR+BV |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR+BV |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BR+BV |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00500000 | BR+BV |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BR+BV |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x02600000 | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae08 | SP_CHICKEN_BITS_1 | 0x44000000 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c00000 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10000000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x04000724 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x00080000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x00000100 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BR+BV |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BR+BV |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BR+BV |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BR+BV |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00000020 | BR+BV |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BR+BV |
| 0x00df0 | VSC_KMD_DBG_ECO_CNTL | 0x00000800 | NONE |

## gen8_9_0_nonctxt_regs

No Linux counterpart.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x08e01 | RB_RBP_CNTL | 0x00000060 | BR+BV |
| 0x0002f | RBBM_INTERFACE_HANG_INT_CNTL | 0x0fffffff | NONE |
| 0x0007d | RBBM_POWER_UP_RESET_SW_OVERRIDE | 0x70809060 | NONE |
| 0x0007e | RBBM_POWER_UP_RESET_SW_BV_OVERRIDE | 0x30000000 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae03 | SP_CHICKEN_BITS | 0x04000000 | NONE |
| 0x0ae05 | SP_SS_CHICKEN_BITS_0 | 0x00000008 | NONE |
| 0x0ae08 | SP_CHICKEN_BITS_1 | 0x00000008 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c21800 | NONE |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x80080000 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | 0x00200000 | BR+BV |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BR+BV |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00002200 | BR |
| 0x08e04 | RB_DBG_ECO_CNTL | 0x00020000 | BR+BV |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x02600000 | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BR+BV |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BR+BV |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BR+BV |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00500000 | BR+BV |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BR+BV |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR+BV |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BR+BV |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BR+BV |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BR+BV |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BR+BV |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BR+BV |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BR+BV |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00000020 | BR+BV |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | 0x00004000 | NONE |
| 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 | 0x00020000 | NONE |
| 0x0ae74 | SP_HLSQ_DBG_ECO_CNTL_2 | 0x01000000 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0ae6d | SP_READ_SEL | 0x0001ff00 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10100000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x04000720 | NONE |
| 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 | 0x00000080 | NONE |

## gen8_ifpc_pwrup_reglist

(offset, value) pairs read after init and restored by the CP. Compared with Linux `a830_ifpc_reglist`.

| # | Offset | Register | In Linux list |
|---|---|---|---|
| 0 | 0x00440 | RBBM_NC_MODE_CNTL | yes |
| 1 | 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL | yes |
| 2 | 0x005ec | RBBM_SLICE_NC_MODE_CNTL | yes |
| 3 | 0x0ae02 | SP_NC_MODE_CNTL | yes |
| 4 | 0x0ae12 | SP_HLSQ_LPAC_GMEM_RANGE_MIN_LO | yes |
| 5 | 0x0ae13 | SP_HLSQ_LPAC_GMEM_RANGE_MIN_HI | yes |
| 6 | 0x0ae08 | SP_CHICKEN_BITS_1 | yes |
| 7 | 0x0ae09 | SP_CHICKEN_BITS_2 | yes |
| 8 | 0x0ae0a | SP_CHICKEN_BITS_3 | yes |
| 9 | 0x0ae0f | SP_PERFCTR_SHADER_MASK | yes |
| 10 | 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | yes |
| 11 | 0x00850 | CP_PROTECT_REG_GLOBAL | yes |
| 12 | 0x00851 | CP_PROTECT_REG_GLOBAL + 1 | yes |
| 13 | 0x00852 | CP_PROTECT_REG_GLOBAL + 2 | yes |
| 14 | 0x00853 | CP_PROTECT_REG_GLOBAL + 3 | yes |
| 15 | 0x00854 | CP_PROTECT_REG_GLOBAL + 4 | yes |
| 16 | 0x00855 | CP_PROTECT_REG_GLOBAL + 5 | yes |
| 17 | 0x00856 | CP_PROTECT_REG_GLOBAL + 6 | yes |
| 18 | 0x00857 | CP_PROTECT_REG_GLOBAL + 7 | yes |
| 19 | 0x00858 | CP_PROTECT_REG_GLOBAL + 8 | yes |
| 20 | 0x00859 | CP_PROTECT_REG_GLOBAL + 9 | yes |
| 21 | 0x0085a | CP_PROTECT_REG_GLOBAL + 10 | yes |
| 22 | 0x0085b | CP_PROTECT_REG_GLOBAL + 11 | yes |
| 23 | 0x0085c | CP_PROTECT_REG_GLOBAL + 12 | yes |
| 24 | 0x0085d | CP_PROTECT_REG_GLOBAL + 13 | yes |
| 25 | 0x0085e | CP_PROTECT_REG_GLOBAL + 14 | yes |
| 26 | 0x0085f | CP_PROTECT_REG_GLOBAL + 15 | yes |
| 27 | 0x00860 | CP_PROTECT_REG_GLOBAL + 16 | yes |
| 28 | 0x00861 | CP_PROTECT_REG_GLOBAL + 17 | yes |
| 29 | 0x00862 | CP_PROTECT_REG_GLOBAL + 18 | yes |
| 30 | 0x00863 | CP_PROTECT_REG_GLOBAL + 19 | yes |
| 31 | 0x00864 | CP_PROTECT_REG_GLOBAL + 20 | yes |
| 32 | 0x00865 | CP_PROTECT_REG_GLOBAL + 21 | yes |
| 33 | 0x00866 | CP_PROTECT_REG_GLOBAL + 22 | yes |
| 34 | 0x00867 | CP_PROTECT_REG_GLOBAL + 23 | yes |
| 35 | 0x00868 | CP_PROTECT_REG_GLOBAL + 24 | yes |
| 36 | 0x00869 | CP_PROTECT_REG_GLOBAL + 25 | yes |
| 37 | 0x0086a | CP_PROTECT_REG_GLOBAL + 26 | yes |
| 38 | 0x0086b | CP_PROTECT_REG_GLOBAL + 27 | yes |
| 39 | 0x0086c | CP_PROTECT_REG_GLOBAL + 28 | yes |
| 40 | 0x0086d | CP_PROTECT_REG_GLOBAL + 29 | yes |
| 41 | 0x0086e | CP_PROTECT_REG_GLOBAL + 30 | yes |
| 42 | 0x0086f | CP_PROTECT_REG_GLOBAL + 31 | yes |
| 43 | 0x00870 | CP_PROTECT_REG_GLOBAL + 32 | yes |
| 44 | 0x00871 | CP_PROTECT_REG_GLOBAL + 33 | yes |
| 45 | 0x00872 | CP_PROTECT_REG_GLOBAL + 34 | yes |
| 46 | 0x00873 | CP_PROTECT_REG_GLOBAL + 35 | yes |
| 47 | 0x00874 | CP_PROTECT_REG_GLOBAL + 36 | yes |
| 48 | 0x00875 | CP_PROTECT_REG_GLOBAL + 37 | yes |
| 49 | 0x00876 | CP_PROTECT_REG_GLOBAL + 38 | yes |
| 50 | 0x00877 | CP_PROTECT_REG_GLOBAL + 39 | yes |
| 51 | 0x00878 | CP_PROTECT_REG_GLOBAL + 40 | yes |
| 52 | 0x00879 | CP_PROTECT_REG_GLOBAL + 41 | yes |
| 53 | 0x0087a | CP_PROTECT_REG_GLOBAL + 42 | yes |
| 54 | 0x0087b | CP_PROTECT_REG_GLOBAL + 43 | yes |
| 55 | 0x0087c | CP_PROTECT_REG_GLOBAL + 44 | yes |
| 56 | 0x0087d | CP_PROTECT_REG_GLOBAL + 45 | yes |
| 57 | 0x0087e | CP_PROTECT_REG_GLOBAL + 46 | yes |
| 58 | 0x0088f | CP_PROTECT_REG_GLOBAL + 63 | yes |
| 59 | 0x008b6 | CP_INTERRUPT_STATUS_MASK_GLOBAL | yes |

Only in the Linux list: 0x00460 RBBM_PERFCTR_CNTL.

## gen8_pwrup_reglist

(offset, value) pairs read after init and restored by the CP. Compared with Linux `a830_pwrup_reglist`.

| # | Offset | Register | In Linux list |
|---|---|---|---|
| 0 | 0x00e01 | UCHE_MODE_CNTL | yes |
| 1 | 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | yes |
| 2 | 0x00e12 | UCHE_GBIF_GX_CONFIG | yes |
| 3 | 0x00e04 | UCHE_CACHE_WAYS | yes |
| 4 | 0x00f01 | UCHE_CCHE_MODE_CNTL | yes |
| 5 | 0x00f02 | UCHE_CCHE_CACHE_WAYS | yes |
| 6 | 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN_LO | yes |
| 7 | 0x00f09 | UCHE_CCHE_GC_GMEM_RANGE_MIN_HI | yes |
| 8 | 0x00f0a | UCHE_CCHE_LPAC_GMEM_RANGE_MIN_LO | yes |
| 9 | 0x00f0b | UCHE_CCHE_LPAC_GMEM_RANGE_MIN_HI | yes |
| 10 | 0x00f06 | UCHE_CCHE_TRAP_BASE_LO | yes |
| 11 | 0x00f07 | UCHE_CCHE_TRAP_BASE_HI | yes |
| 12 | 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE_LO | yes |
| 13 | 0x00f05 | UCHE_CCHE_WRITE_THRU_BASE_HI | yes |
| 14 | 0x00e16 | UCHE_HW_DBG_CNTL | yes |
| 15 | 0x00e06 | UCHE_WRITE_THRU_BASE_LO | yes |
| 16 | 0x00e07 | UCHE_WRITE_THRU_BASE_HI | yes |
| 17 | 0x00e08 | UCHE_TRAP_BASE_LO | yes |
| 18 | 0x00e09 | UCHE_TRAP_BASE_HI | yes |
| 19 | 0x00e11 | UCHE_CLIENT_PF | yes |
| 20 | 0x00df0 | VSC_KMD_DBG_ECO_CNTL | yes |
| 21 | 0x08f00 | RB_CMP_NC_MODE_CNTL | yes |
| 22 | 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | yes |
| 23 | 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN_LO | yes |
| 24 | 0x0ae11 | SP_HLSQ_GC_GMEM_RANGE_MIN_HI | yes |
| 25 | 0x0ae6d | SP_READ_SEL | yes |
| 26 | 0x0b604 | TPL1_NC_MODE_CNTL | yes |
| 27 | 0x0b600 | TPL1_DBG_ECO_CNTL | yes |
| 28 | 0x0b602 | TPL1_DBG_ECO_CNTL1 | yes |
| 29 | 0x0b607 | TPL1_BICUBIC_WEIGHTS_TABLE_1 | yes |
| 30 | 0x0b608 | TPL1_BICUBIC_WEIGHTS_TABLE_2 | yes |
| 31 | 0x0b609 | TPL1_BICUBIC_WEIGHTS_TABLE_3 | yes |
| 32 | 0x0b60a | TPL1_BICUBIC_WEIGHTS_TABLE_4 | yes |
| 33 | 0x0b60b | TPL1_BICUBIC_WEIGHTS_TABLE_5 | yes |
| 34 | 0x0b60c | TPL1_BICUBIC_WEIGHTS_TABLE_6 | yes |
| 35 | 0x0b60d | TPL1_BICUBIC_WEIGHTS_TABLE_7 | yes |
| 36 | 0x0b60e | TPL1_BICUBIC_WEIGHTS_TABLE_8 | yes |
| 37 | 0x0b60f | TPL1_BICUBIC_WEIGHTS_TABLE_9 | yes |
| 38 | 0x0b610 | TPL1_BICUBIC_WEIGHTS_TABLE_10 | yes |
| 39 | 0x0b611 | TPL1_BICUBIC_WEIGHTS_TABLE_11 | yes |
| 40 | 0x0b612 | TPL1_BICUBIC_WEIGHTS_TABLE_12 | yes |
| 41 | 0x0b613 | TPL1_BICUBIC_WEIGHTS_TABLE_13 | yes |
| 42 | 0x0b614 | TPL1_BICUBIC_WEIGHTS_TABLE_14 | yes |
| 43 | 0x0b615 | TPL1_BICUBIC_WEIGHTS_TABLE_15 | yes |
| 44 | 0x0b616 | TPL1_BICUBIC_WEIGHTS_TABLE_16 | yes |
| 45 | 0x0b617 | TPL1_BICUBIC_WEIGHTS_TABLE_17 | yes |
| 46 | 0x0b618 | TPL1_BICUBIC_WEIGHTS_TABLE_18 | yes |
| 47 | 0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE_19 | yes |

## gen8_0_0_pwrup_extlist

Dynamic (triplet) list: values read through each listed pipe. Compared with Linux `a830_dyn_pwrup_reglist`.

| Offset | Register | Pipes | Linux |
|---|---|---|---|
| 0x008b4 | CP_HW_FAULT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV | same |
| 0x008b8 | CP_INTERRUPT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV | same |
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV+LPAC | same |
| 0x008af | CP_PROTECT_REG_PIPE + 15 | BR+BV+LPAC | same |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BR+BV | same |
| 0x08700 | GRAS_NC_MODE_CNTL | BR+BV | same |
| 0x08702 | GRAS_DBG_ECO_CNTL | BR+BV | same |
| 0x08e07 | RB_CCU_CNTL | BR | same |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR | same |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR | same |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR | same |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR | same |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR | same |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE | BR | same |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BR+BV | same |
| 0x09e50 | PC_CHICKEN_BITS_1 | BR+BV | same |
| 0x09f20 | PC_CHICKEN_BITS_2 | BR+BV | same |
| 0x09e22 | PC_CHICKEN_BITS_3 | BR+BV | same |
| 0x09e23 | PC_CHICKEN_BITS_4 | BR+BV | same |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BR+BV | same |
| 0x09e0d | PC_VIS_STREAM_CNTL | BR+BV | same |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BR+BV | same |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BR+BV | same |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BR+BV | same |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BR+BV | same |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BR+BV | same |
| 0x0a600 | VFD_DBG_ECO_CNTL | BR+BV | same |

Only in the Linux list: 0x08e06 RB_CCU_DBG_ECO_CNTL (BR).

## gen8_2_0_ifpc_pwrup_reglist

(offset, value) pairs read after init and restored by the CP. Compared with Linux `a840_ifpc_reglist`.

| # | Offset | Register | In Linux list |
|---|---|---|---|
| 0 | 0x00440 | RBBM_NC_MODE_CNTL | yes |
| 1 | 0x005ec | RBBM_SLICE_NC_MODE_CNTL | yes |
| 2 | 0x0ae02 | SP_NC_MODE_CNTL | yes |
| 3 | 0x0ae03 | SP_CHICKEN_BITS | yes |
| 4 | 0x0ae05 | SP_SS_CHICKEN_BITS_0 | yes |
| 5 | 0x0ae08 | SP_CHICKEN_BITS_1 | yes |
| 6 | 0x0ae09 | SP_CHICKEN_BITS_2 | yes |
| 7 | 0x0ae0a | SP_CHICKEN_BITS_3 | yes |
| 8 | 0x0ae0f | SP_PERFCTR_SHADER_MASK | yes |
| 9 | 0x00500 | RBBM_SLICE_PERFCTR_CNTL | yes |
| 10 | 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL | yes |
| 11 | 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | yes |
| 12 | 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 | yes |
| 13 | 0x0ae74 | SP_HLSQ_DBG_ECO_CNTL_2 | yes |
| 14 | 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 | yes |
| 15 | 0x0ae12 | SP_HLSQ_LPAC_GMEM_RANGE_MIN_LO | yes |
| 16 | 0x0ae13 | SP_HLSQ_LPAC_GMEM_RANGE_MIN_HI | yes |
| 17 | 0x008b6 | CP_INTERRUPT_STATUS_MASK_GLOBAL | yes |
| 18 | 0x00850 | CP_PROTECT_REG_GLOBAL | yes |
| 19 | 0x00851 | CP_PROTECT_REG_GLOBAL + 1 | yes |
| 20 | 0x00852 | CP_PROTECT_REG_GLOBAL + 2 | yes |
| 21 | 0x00853 | CP_PROTECT_REG_GLOBAL + 3 | yes |
| 22 | 0x00854 | CP_PROTECT_REG_GLOBAL + 4 | yes |
| 23 | 0x00855 | CP_PROTECT_REG_GLOBAL + 5 | yes |
| 24 | 0x00856 | CP_PROTECT_REG_GLOBAL + 6 | yes |
| 25 | 0x00857 | CP_PROTECT_REG_GLOBAL + 7 | yes |
| 26 | 0x00858 | CP_PROTECT_REG_GLOBAL + 8 | yes |
| 27 | 0x00859 | CP_PROTECT_REG_GLOBAL + 9 | yes |
| 28 | 0x0085a | CP_PROTECT_REG_GLOBAL + 10 | yes |
| 29 | 0x0085b | CP_PROTECT_REG_GLOBAL + 11 | yes |
| 30 | 0x0085c | CP_PROTECT_REG_GLOBAL + 12 | yes |
| 31 | 0x0085d | CP_PROTECT_REG_GLOBAL + 13 | yes |
| 32 | 0x0085e | CP_PROTECT_REG_GLOBAL + 14 | yes |
| 33 | 0x0085f | CP_PROTECT_REG_GLOBAL + 15 | yes |
| 34 | 0x00860 | CP_PROTECT_REG_GLOBAL + 16 | yes |
| 35 | 0x00861 | CP_PROTECT_REG_GLOBAL + 17 | yes |
| 36 | 0x00862 | CP_PROTECT_REG_GLOBAL + 18 | yes |
| 37 | 0x00863 | CP_PROTECT_REG_GLOBAL + 19 | yes |
| 38 | 0x00864 | CP_PROTECT_REG_GLOBAL + 20 | yes |
| 39 | 0x00865 | CP_PROTECT_REG_GLOBAL + 21 | yes |
| 40 | 0x00866 | CP_PROTECT_REG_GLOBAL + 22 | yes |
| 41 | 0x00867 | CP_PROTECT_REG_GLOBAL + 23 | yes |
| 42 | 0x00868 | CP_PROTECT_REG_GLOBAL + 24 | yes |
| 43 | 0x00869 | CP_PROTECT_REG_GLOBAL + 25 | yes |
| 44 | 0x0086a | CP_PROTECT_REG_GLOBAL + 26 | yes |
| 45 | 0x0086b | CP_PROTECT_REG_GLOBAL + 27 | yes |
| 46 | 0x0086c | CP_PROTECT_REG_GLOBAL + 28 | yes |
| 47 | 0x0086d | CP_PROTECT_REG_GLOBAL + 29 | yes |
| 48 | 0x0086e | CP_PROTECT_REG_GLOBAL + 30 | yes |
| 49 | 0x0086f | CP_PROTECT_REG_GLOBAL + 31 | yes |
| 50 | 0x00870 | CP_PROTECT_REG_GLOBAL + 32 | yes |
| 51 | 0x00871 | CP_PROTECT_REG_GLOBAL + 33 | yes |
| 52 | 0x00872 | CP_PROTECT_REG_GLOBAL + 34 | yes |
| 53 | 0x00873 | CP_PROTECT_REG_GLOBAL + 35 | yes |
| 54 | 0x00874 | CP_PROTECT_REG_GLOBAL + 36 | yes |
| 55 | 0x00875 | CP_PROTECT_REG_GLOBAL + 37 | yes |
| 56 | 0x00876 | CP_PROTECT_REG_GLOBAL + 38 | yes |
| 57 | 0x00877 | CP_PROTECT_REG_GLOBAL + 39 | yes |
| 58 | 0x00878 | CP_PROTECT_REG_GLOBAL + 40 | yes |
| 59 | 0x00879 | CP_PROTECT_REG_GLOBAL + 41 | yes |
| 60 | 0x0087a | CP_PROTECT_REG_GLOBAL + 42 | yes |
| 61 | 0x0087b | CP_PROTECT_REG_GLOBAL + 43 | yes |
| 62 | 0x0087c | CP_PROTECT_REG_GLOBAL + 44 | yes |
| 63 | 0x0087d | CP_PROTECT_REG_GLOBAL + 45 | yes |
| 64 | 0x0087e | CP_PROTECT_REG_GLOBAL + 46 | yes |
| 65 | 0x0087f | CP_PROTECT_REG_GLOBAL + 47 | yes |
| 66 | 0x00880 | CP_PROTECT_REG_GLOBAL + 48 | yes |
| 67 | 0x00881 | CP_PROTECT_REG_GLOBAL + 49 | yes |
| 68 | 0x00882 | CP_PROTECT_REG_GLOBAL + 50 | yes |
| 69 | 0x00883 | CP_PROTECT_REG_GLOBAL + 51 | yes |
| 70 | 0x00884 | CP_PROTECT_REG_GLOBAL + 52 | yes |
| 71 | 0x0088f | CP_PROTECT_REG_GLOBAL + 63 | yes |

Only in the Linux list: 0x0ae0b SP_CHICKEN_BITS_4, 0x00460 RBBM_PERFCTR_CNTL.

## gen8_2_0_pwrup_reglist

(offset, value) pairs read after init and restored by the CP. Compared with Linux `a840_pwrup_reglist`.

| # | Offset | Register | In Linux list |
|---|---|---|---|
| 0 | 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | yes |
| 1 | 0x0ae6d | SP_READ_SEL | yes |
| 2 | 0x00e01 | UCHE_MODE_CNTL | yes |
| 3 | 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | yes |
| 4 | 0x00e12 | UCHE_GBIF_GX_CONFIG | yes |
| 5 | 0x00f01 | UCHE_CCHE_MODE_CNTL | yes |
| 6 | 0x00f02 | UCHE_CCHE_CACHE_WAYS | yes |
| 7 | 0x00e04 | UCHE_CACHE_WAYS | yes |
| 8 | 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN_LO | yes |
| 9 | 0x00f09 | UCHE_CCHE_GC_GMEM_RANGE_MIN_HI | yes |
| 10 | 0x00f0a | UCHE_CCHE_LPAC_GMEM_RANGE_MIN_LO | yes |
| 11 | 0x00f0b | UCHE_CCHE_LPAC_GMEM_RANGE_MIN_HI | yes |
| 12 | 0x00f06 | UCHE_CCHE_TRAP_BASE_LO | yes |
| 13 | 0x00f07 | UCHE_CCHE_TRAP_BASE_HI | yes |
| 14 | 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE_LO | yes |
| 15 | 0x00f05 | UCHE_CCHE_WRITE_THRU_BASE_HI | yes |
| 16 | 0x00e16 | UCHE_HW_DBG_CNTL | yes |
| 17 | 0x00e06 | UCHE_WRITE_THRU_BASE_LO | yes |
| 18 | 0x00e07 | UCHE_WRITE_THRU_BASE_HI | yes |
| 19 | 0x00e08 | UCHE_TRAP_BASE_LO | yes |
| 20 | 0x00e09 | UCHE_TRAP_BASE_HI | yes |
| 21 | 0x00e11 | UCHE_CLIENT_PF | yes |
| 22 | 0x08f00 | RB_CMP_NC_MODE_CNTL | yes |
| 23 | 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN_LO | yes |
| 24 | 0x0ae11 | SP_HLSQ_GC_GMEM_RANGE_MIN_HI | yes |
| 25 | 0x0b604 | TPL1_NC_MODE_CNTL | yes |
| 26 | 0x0b600 | TPL1_DBG_ECO_CNTL | yes |
| 27 | 0x0b602 | TPL1_DBG_ECO_CNTL1 | yes |
| 28 | 0x0b606 | TPL1_BICUBIC_WEIGHTS_TABLE_0 | yes |
| 29 | 0x0b607 | TPL1_BICUBIC_WEIGHTS_TABLE_1 | yes |
| 30 | 0x0b608 | TPL1_BICUBIC_WEIGHTS_TABLE_2 | yes |
| 31 | 0x0b609 | TPL1_BICUBIC_WEIGHTS_TABLE_3 | yes |
| 32 | 0x0b60a | TPL1_BICUBIC_WEIGHTS_TABLE_4 | yes |
| 33 | 0x0b60b | TPL1_BICUBIC_WEIGHTS_TABLE_5 | yes |
| 34 | 0x0b60c | TPL1_BICUBIC_WEIGHTS_TABLE_6 | yes |
| 35 | 0x0b60d | TPL1_BICUBIC_WEIGHTS_TABLE_7 | yes |
| 36 | 0x0b60e | TPL1_BICUBIC_WEIGHTS_TABLE_8 | yes |
| 37 | 0x0b60f | TPL1_BICUBIC_WEIGHTS_TABLE_9 | yes |
| 38 | 0x0b610 | TPL1_BICUBIC_WEIGHTS_TABLE_10 | yes |
| 39 | 0x0b611 | TPL1_BICUBIC_WEIGHTS_TABLE_11 | yes |
| 40 | 0x0b612 | TPL1_BICUBIC_WEIGHTS_TABLE_12 | yes |
| 41 | 0x0b613 | TPL1_BICUBIC_WEIGHTS_TABLE_13 | yes |
| 42 | 0x0b614 | TPL1_BICUBIC_WEIGHTS_TABLE_14 | yes |
| 43 | 0x0b615 | TPL1_BICUBIC_WEIGHTS_TABLE_15 | yes |
| 44 | 0x0b616 | TPL1_BICUBIC_WEIGHTS_TABLE_16 | yes |
| 45 | 0x0b617 | TPL1_BICUBIC_WEIGHTS_TABLE_17 | yes |
| 46 | 0x0b618 | TPL1_BICUBIC_WEIGHTS_TABLE_18 | yes |
| 47 | 0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE_19 | yes |

## gen8_2_0_pwrup_extlist

Dynamic (triplet) list: values read through each listed pipe. Compared with Linux `a840_dyn_pwrup_reglist`.

| Offset | Register | Pipes | Linux |
|---|---|---|---|
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BR+BV | same |
| 0x08700 | GRAS_NC_MODE_CNTL | BR+BV | same |
| 0x08702 | GRAS_DBG_ECO_CNTL | BR+BV | same |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BR+BV | same |
| 0x09e50 | PC_CHICKEN_BITS_1 | BR+BV | same |
| 0x09f20 | PC_CHICKEN_BITS_2 | BR+BV | same |
| 0x09e22 | PC_CHICKEN_BITS_3 | BR+BV | same |
| 0x09e23 | PC_CHICKEN_BITS_4 | BR+BV | same |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BR+BV | same |
| 0x09e0d | PC_VIS_STREAM_CNTL | BR+BV | same |
| 0x08e07 | RB_CCU_CNTL | BR | same |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | BR | same |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR | same |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR | same |
| 0x08e01 | RB_RBP_CNTL | BR+BV | same |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR | same |
| 0x08e04 | RB_DBG_ECO_CNTL | BR+BV | same |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR | same |
| 0x0a600 | VFD_DBG_ECO_CNTL | BR+BV | same |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BR+BV | same |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BR+BV | same |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BR+BV | same |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BR+BV | same |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BR+BV | same |
| 0x008b4 | CP_HW_FAULT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV | same |
| 0x008b8 | CP_INTERRUPT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV | same |
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV+LPAC | same |
| 0x008af | CP_PROTECT_REG_PIPE + 15 | BR+BV+LPAC | same |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR | same |
| 0x08e0a | RB_LPAC_GMEM_PROTECT | BR | same |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE | BR | same |

## gen8_3_0_ifpc_pwrup_reglist

(offset, value) pairs read after init and restored by the CP. Compared with Linux `a810_ifpc_reglist`.

| # | Offset | Register | In Linux list |
|---|---|---|---|
| 0 | 0x00440 | RBBM_NC_MODE_CNTL | yes |
| 1 | 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL | yes |
| 2 | 0x005ec | RBBM_SLICE_NC_MODE_CNTL | yes |
| 3 | 0x0ae02 | SP_NC_MODE_CNTL | yes |
| 4 | 0x0ae09 | SP_CHICKEN_BITS_2 | yes |
| 5 | 0x0ae0a | SP_CHICKEN_BITS_3 | yes |
| 6 | 0x0ae0f | SP_PERFCTR_SHADER_MASK | yes |
| 7 | 0x00850 | CP_PROTECT_REG_GLOBAL | yes |
| 8 | 0x00851 | CP_PROTECT_REG_GLOBAL + 1 | yes |
| 9 | 0x00852 | CP_PROTECT_REG_GLOBAL + 2 | yes |
| 10 | 0x00853 | CP_PROTECT_REG_GLOBAL + 3 | yes |
| 11 | 0x00854 | CP_PROTECT_REG_GLOBAL + 4 | yes |
| 12 | 0x00855 | CP_PROTECT_REG_GLOBAL + 5 | yes |
| 13 | 0x00856 | CP_PROTECT_REG_GLOBAL + 6 | yes |
| 14 | 0x00857 | CP_PROTECT_REG_GLOBAL + 7 | yes |
| 15 | 0x00858 | CP_PROTECT_REG_GLOBAL + 8 | yes |
| 16 | 0x00859 | CP_PROTECT_REG_GLOBAL + 9 | yes |
| 17 | 0x0085a | CP_PROTECT_REG_GLOBAL + 10 | yes |
| 18 | 0x0085b | CP_PROTECT_REG_GLOBAL + 11 | yes |
| 19 | 0x0085c | CP_PROTECT_REG_GLOBAL + 12 | yes |
| 20 | 0x0085d | CP_PROTECT_REG_GLOBAL + 13 | yes |
| 21 | 0x0085e | CP_PROTECT_REG_GLOBAL + 14 | yes |
| 22 | 0x0085f | CP_PROTECT_REG_GLOBAL + 15 | yes |
| 23 | 0x00860 | CP_PROTECT_REG_GLOBAL + 16 | yes |
| 24 | 0x00861 | CP_PROTECT_REG_GLOBAL + 17 | yes |
| 25 | 0x00862 | CP_PROTECT_REG_GLOBAL + 18 | yes |
| 26 | 0x00863 | CP_PROTECT_REG_GLOBAL + 19 | yes |
| 27 | 0x00864 | CP_PROTECT_REG_GLOBAL + 20 | yes |
| 28 | 0x00865 | CP_PROTECT_REG_GLOBAL + 21 | yes |
| 29 | 0x00866 | CP_PROTECT_REG_GLOBAL + 22 | yes |
| 30 | 0x00867 | CP_PROTECT_REG_GLOBAL + 23 | yes |
| 31 | 0x00868 | CP_PROTECT_REG_GLOBAL + 24 | yes |
| 32 | 0x00869 | CP_PROTECT_REG_GLOBAL + 25 | yes |
| 33 | 0x0086a | CP_PROTECT_REG_GLOBAL + 26 | yes |
| 34 | 0x0086b | CP_PROTECT_REG_GLOBAL + 27 | yes |
| 35 | 0x0086c | CP_PROTECT_REG_GLOBAL + 28 | yes |
| 36 | 0x0086d | CP_PROTECT_REG_GLOBAL + 29 | yes |
| 37 | 0x0086e | CP_PROTECT_REG_GLOBAL + 30 | yes |
| 38 | 0x0086f | CP_PROTECT_REG_GLOBAL + 31 | yes |
| 39 | 0x00870 | CP_PROTECT_REG_GLOBAL + 32 | yes |
| 40 | 0x00871 | CP_PROTECT_REG_GLOBAL + 33 | yes |
| 41 | 0x00872 | CP_PROTECT_REG_GLOBAL + 34 | yes |
| 42 | 0x00873 | CP_PROTECT_REG_GLOBAL + 35 | yes |
| 43 | 0x00874 | CP_PROTECT_REG_GLOBAL + 36 | yes |
| 44 | 0x00875 | CP_PROTECT_REG_GLOBAL + 37 | yes |
| 45 | 0x00876 | CP_PROTECT_REG_GLOBAL + 38 | yes |
| 46 | 0x00877 | CP_PROTECT_REG_GLOBAL + 39 | yes |
| 47 | 0x00878 | CP_PROTECT_REG_GLOBAL + 40 | yes |
| 48 | 0x00879 | CP_PROTECT_REG_GLOBAL + 41 | yes |
| 49 | 0x0087a | CP_PROTECT_REG_GLOBAL + 42 | yes |
| 50 | 0x0087b | CP_PROTECT_REG_GLOBAL + 43 | yes |
| 51 | 0x0087c | CP_PROTECT_REG_GLOBAL + 44 | yes |
| 52 | 0x0087d | CP_PROTECT_REG_GLOBAL + 45 | yes |
| 53 | 0x0087e | CP_PROTECT_REG_GLOBAL + 46 | yes |
| 54 | 0x0088f | CP_PROTECT_REG_GLOBAL + 63 | yes |

Only in the Linux list: 0x00460 RBBM_PERFCTR_CNTL.

## gen8_3_0_pwrup_reglist

(offset, value) pairs read after init and restored by the CP. Compared with Linux `a810_pwrup_reglist`.

| # | Offset | Register | In Linux list |
|---|---|---|---|
| 0 | 0x00e01 | UCHE_MODE_CNTL | yes |
| 1 | 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | yes |
| 2 | 0x00e12 | UCHE_GBIF_GX_CONFIG | yes |
| 3 | 0x00e04 | UCHE_CACHE_WAYS | yes |
| 4 | 0x00f01 | UCHE_CCHE_MODE_CNTL | yes |
| 5 | 0x00f02 | UCHE_CCHE_CACHE_WAYS | yes |
| 6 | 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN_LO | yes |
| 7 | 0x00f09 | UCHE_CCHE_GC_GMEM_RANGE_MIN_HI | yes |
| 8 | 0x00f06 | UCHE_CCHE_TRAP_BASE_LO | yes |
| 9 | 0x00f07 | UCHE_CCHE_TRAP_BASE_HI | yes |
| 10 | 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE_LO | yes |
| 11 | 0x00f05 | UCHE_CCHE_WRITE_THRU_BASE_HI | yes |
| 12 | 0x00e16 | UCHE_HW_DBG_CNTL | yes |
| 13 | 0x00e06 | UCHE_WRITE_THRU_BASE_LO | yes |
| 14 | 0x00e07 | UCHE_WRITE_THRU_BASE_HI | yes |
| 15 | 0x00e08 | UCHE_TRAP_BASE_LO | yes |
| 16 | 0x00e09 | UCHE_TRAP_BASE_HI | yes |
| 17 | 0x00e11 | UCHE_CLIENT_PF | yes |
| 18 | 0x08f00 | RB_CMP_NC_MODE_CNTL | yes |
| 19 | 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | yes |
| 20 | 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN_LO | yes |
| 21 | 0x0ae11 | SP_HLSQ_GC_GMEM_RANGE_MIN_HI | yes |
| 22 | 0x0ae6d | SP_READ_SEL | yes |
| 23 | 0x0b604 | TPL1_NC_MODE_CNTL | yes |
| 24 | 0x0b600 | TPL1_DBG_ECO_CNTL | yes |
| 25 | 0x0b602 | TPL1_DBG_ECO_CNTL1 | yes |
| 26 | 0x0b607 | TPL1_BICUBIC_WEIGHTS_TABLE_1 | yes |
| 27 | 0x0b608 | TPL1_BICUBIC_WEIGHTS_TABLE_2 | yes |
| 28 | 0x0b609 | TPL1_BICUBIC_WEIGHTS_TABLE_3 | yes |
| 29 | 0x0b60a | TPL1_BICUBIC_WEIGHTS_TABLE_4 | yes |
| 30 | 0x0b60b | TPL1_BICUBIC_WEIGHTS_TABLE_5 | yes |
| 31 | 0x0b60c | TPL1_BICUBIC_WEIGHTS_TABLE_6 | yes |
| 32 | 0x0b60d | TPL1_BICUBIC_WEIGHTS_TABLE_7 | yes |
| 33 | 0x0b60e | TPL1_BICUBIC_WEIGHTS_TABLE_8 | yes |
| 34 | 0x0b60f | TPL1_BICUBIC_WEIGHTS_TABLE_9 | yes |
| 35 | 0x0b610 | TPL1_BICUBIC_WEIGHTS_TABLE_10 | yes |
| 36 | 0x0b611 | TPL1_BICUBIC_WEIGHTS_TABLE_11 | yes |
| 37 | 0x0b612 | TPL1_BICUBIC_WEIGHTS_TABLE_12 | yes |
| 38 | 0x0b613 | TPL1_BICUBIC_WEIGHTS_TABLE_13 | yes |
| 39 | 0x0b614 | TPL1_BICUBIC_WEIGHTS_TABLE_14 | yes |
| 40 | 0x0b615 | TPL1_BICUBIC_WEIGHTS_TABLE_15 | yes |
| 41 | 0x0b616 | TPL1_BICUBIC_WEIGHTS_TABLE_16 | yes |
| 42 | 0x0b617 | TPL1_BICUBIC_WEIGHTS_TABLE_17 | yes |
| 43 | 0x0b618 | TPL1_BICUBIC_WEIGHTS_TABLE_18 | yes |
| 44 | 0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE_19 | yes |

## gen8_3_0_pwrup_extlist

Dynamic (triplet) list: values read through each listed pipe. Compared with Linux `a810_dyn_pwrup_reglist`.

| Offset | Register | Pipes | Linux |
|---|---|---|---|
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV | same |
| 0x008af | CP_PROTECT_REG_PIPE + 15 | BR+BV | same |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BR+BV | same |
| 0x08700 | GRAS_NC_MODE_CNTL | BR+BV | same |
| 0x08702 | GRAS_DBG_ECO_CNTL | BR+BV | same |
| 0x08e07 | RB_CCU_CNTL | BR | same |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR | same |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR | same |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR | same |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR | same |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR | same |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE | BR | same |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BR+BV | same |
| 0x09e50 | PC_CHICKEN_BITS_1 | BR+BV | same |
| 0x09f20 | PC_CHICKEN_BITS_2 | BR+BV | same |
| 0x09e22 | PC_CHICKEN_BITS_3 | BR+BV | same |
| 0x09e23 | PC_CHICKEN_BITS_4 | BR+BV | same |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BR+BV | same |
| 0x09e0d | PC_VIS_STREAM_CNTL | BR+BV | same |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BR+BV | same |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BR+BV | same |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BR+BV | same |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BR+BV | same |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BR+BV | same |
| 0x0a600 | VFD_DBG_ECO_CNTL | BR+BV | same |

Only in the Linux list: 0x08e06 RB_CCU_DBG_ECO_CNTL (BR).

## gen8_nc_overrides

Registers whose non-context values KGSL lets a debug interface override. "List" says where an overridden value is
kept so that it survives IFPC: 0 = already in a static power-up list, 1 = added to the IFPC-only list, 2 = added to the
IFPC + preemption list, 3 = added to the dynamic (triplet) list.

| Offset | Register | Pipes | List |
|---|---|---|---|
| 0x00958 | CP_RESERVED_REG_0 | NONE | 1 |
| 0x008b2 | CP_CHICKEN_DBG_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV | 0 |
| 0x27846 | GPU_CX_MISC_SMMU_INTR_MASK0 | NONE | 0 |
| 0x27847 | GPU_CX_MISC_SMMU_INTR_MASK1 | NONE | 0 |
| 0x00e01 | UCHE_MODE_CNTL | NONE | 0 |
| 0x00e04 | UCHE_CACHE_WAYS | NONE | 0 |
| 0x00e11 | UCHE_CLIENT_PF | NONE | 0 |
| 0x00e15 | UCHE_DBG_ECO_CNTL_0 | NONE | 2 |
| 0x00e16 | UCHE_HW_DBG_CNTL | NONE | 2 |
| 0x00f0c | UCHE_CCHE_HW_DBG_CNTL | NONE | 2 |
| 0x08700 | GRAS_NC_MODE_CNTL | BR+BV | 0 |
| 0x08702 | GRAS_DBG_ECO_CNTL | BR+BV | 0 |
| 0x08e01 | RB_RBP_CNTL | BR+BV | 0 |
| 0x08e04 | RB_DBG_ECO_CNTL | BR | 3 |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | BR | 3 |
| 0x08e07 | RB_CCU_CNTL | BR | 0 |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR | 0 |
| 0x08e77 | RB_SLICE_UFC_PREFETCH_CNTL | BR | 3 |
| 0x08e78 | RB_SLICE_UFC_DBG_CNTL | BR | 3 |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR | 0 |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR | 0 |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR | 0 |
| 0x08f29 | RB_UFC_DBG_CNTL | BR | 3 |
| 0x09e50 | PC_CHICKEN_BITS_1 | BR+BV | 0 |
| 0x09f20 | PC_CHICKEN_BITS_2 | BR+BV | 0 |
| 0x09e22 | PC_CHICKEN_BITS_3 | BR+BV | 0 |
| 0x09e23 | PC_CHICKEN_BITS_4 | BR+BV | 0 |
| 0x09f23 | PC_CHICKEN_BITS_5 | BR+BV | 3 |
| 0x09e53 | PC_DBG_ECO_CNTL | BR+BV | 3 |
| 0x0a600 | VFD_DBG_ECO_CNTL | BR+BV | 0 |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BR+BV | 0 |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BR+BV | 0 |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BR+BV | 0 |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BR+BV | 0 |
| 0x09680 | VPC_DBG_ECO_CNTL | BR+BV | 3 |
| 0x09742 | VPC_DBG_ECO_CNTL_1 | BR+BV | 3 |
| 0x09604 | VPC_DBG_ECO_CNTL_2 | BR+BV | 3 |
| 0x09745 | VPC_DBG_ECO_CNTL_3 | BR+BV | 3 |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BR+BV | 0 |
| 0x00500 | RBBM_SLICE_PERFCTR_CNTL | NONE | 1 |
| 0x0ae00 | SP_DBG_ECO_CNTL | NONE | 1 |
| 0x0ae02 | SP_NC_MODE_CNTL | NONE | 0 |
| 0x0ae03 | SP_CHICKEN_BITS | NONE | 1 |
| 0x0ae04 | SP_NC_MODE_CNTL_2 | NONE | 1 |
| 0x0ae05 | SP_SS_CHICKEN_BITS_0 | NONE | 1 |
| 0x0ae08 | SP_CHICKEN_BITS_1 | NONE | 1 |
| 0x0ae09 | SP_CHICKEN_BITS_2 | NONE | 0 |
| 0x0ae0a | SP_CHICKEN_BITS_3 | NONE | 0 |
| 0x0ae0b | SP_CHICKEN_BITS_4 | NONE | 1 |
| 0x0ae3b | SP_DISPATCH_CNTL | NONE | 1 |
| 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | NONE | 1 |
| 0x0ae71 | SP_DBG_CNTL | NONE | 1 |
| 0x0b604 | TPL1_NC_MODE_CNTL | NONE | 0 |
| 0x0b600 | TPL1_DBG_ECO_CNTL | NONE | 0 |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | NONE | 0 |

## Power-limit tables

CLX tables (`HFI_H2F_MSG_CLX_TBL`, version `(2 << 16) | 1`; `data` = rated current << 16 | phases << 22 | path << 28 |
extended interface << 29). Linux has no CLX table for A830; KGSL has one for 8.0 and the same A840 table as Linux for 8.2 and 8.5 (8.5 never sends it: no `ADRENO_CLX` flag).

| KGSL rev | Domain | Rated current | Phases | Path | Ext. | `data` | `urgmode` | Current budget |
|---|---|---|---|---|---|---|---|---|
| 8.0 | GX | 55 | 4 | 1 | 1 | 0x31370000 | 1 | 100 |
| 8.0 | MXG | 55 | 1 | 1 | 1 | 0x30770000 | 1 | 50 |
| 8.2, 8.5 | GX | 60 | 5 | 1 | 1 | 0x317c0000 | 1 | 100 |
| 8.2, 8.5 | MXG | 60 | 1 | 1 | 1 | 0x307c0000 | 1 | 50 |

The IFF/PCLX limits table of 8.2, 8.5 is the A840 table of the main document (section 8). 8.0 has no limits table.

Thermal profile (`H2F_MSG_THERM_TBL` = 9 after feature `THERMAL` = 28 is enabled; message = header, version 1, then
the profile): u16 enable, u16 revision, u32 sensor-enable mask, u32 junction limit (0.1 degC), u32 skin-sensor address and
limit (unused, 0), u32 sensor-config count, then one sensor config (upper limit, lower limit, upper margin, lower margin,
all 0.1 degC) and the throttle config (u32 hysteresis in us, u32 level count, three u32 levels in percent of the clock).
The sensor-enable mask has one bit per sensor: sensors per slice times the number of enabled slices, plus the unsliced
sensors.

| KGSL rev | Sensors per slice | Unsliced sensors | Tj limit | Upper / lower limit | Upper / lower margin | Hysteresis (us) | Throttle levels (%) |
|---|---|---|---|---|---|---|---|
| 8.0 | 2 | 2 | 900 | 1130 / 10 | 30 / 20 | 250 | 50, 37, 20 |
| 8.2, 8.5, 8.9 | 3 | 2 | 900 | 1130 / 10 | 30 / 20 | 250 | 50, 37, 20 |

