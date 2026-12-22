# Qualcomm Adreno command stream (all generations)

Every Adreno GPU, from the A2xx (Yamato) to the A8xx, is driven by a command processor (CP) that fetches PM4 packets from a
ring buffer in memory and from indirect buffers that the ring calls. This document describes what is common to all generations:
the ring and its read and write pointers, the PM4 header encodings and their parity bits, the CP opcodes and their payloads, the
draw-state and binning (visibility stream) machinery, indirect buffers, CP initialisation, the SMMU page tables the GPU translates
through and how the CP switches them per process, the Linux msm GEM / submit / VM_BIND interface, and fault handling and recovery.
Register blocks and rendering state of each generation are in the per-generation documents:
[AdrenoA2xx.md](AdrenoA2xx.md), [AdrenoA3xx.md](AdrenoA3xx.md), [AdrenoA4xx.md](AdrenoA4xx.md), [AdrenoA5xx.md](AdrenoA5xx.md),
[AdrenoA6xx.md](AdrenoA6xx.md), [AdrenoA7xx.md](AdrenoA7xx.md) and [AdrenoA8xx.md](AdrenoA8xx.md). The GMU power controller
(A6xx and later) is in [AdrenoGmu.md](AdrenoGmu.md), the shader instruction set in [Ir3ShaderIsa.md](Ir3ShaderIsa.md), and the
display engine in [DisplayMdpDpu.md](DisplayMdpDpu.md).

Companion files (generated tables):

- [AdrenoCommandStream.Opcodes.md](AdrenoCommandStream.Opcodes.md): every CP opcode (144 entries, with the generations each
  number is valid for and a one-line meaning), every pipeline event number (`vgt_event_type`), and the enums used by the draw
  and wait packets (primitive types, index sizes, compare functions, poll sources).
- [AdrenoCommandStream.Packets.md](AdrenoCommandStream.Packets.md): the payload layout of every packet the PM4 database describes
  (dword by dword, with bit fields, enum types and the generations or selector values each field is valid for), and the inline
  bitsets such as the draw initiator.

## 1. Scope and identification

### 1.1 Generations

| Generation | Example chips | CP engines | Packet types used | Firmware images | GPU VA width |
|---|---|---|---|---|---|
| A2xx | A200, A201, A220, A225 | PFP + ME | 0, 2, 3 | `yamato_pfp.fw` / `yamato_pm4.fw` (A200, A201), `leia_pfp_470.fw` / `leia_pm4_470.fw` (A220), `a225_pfp.fw` / `a225_pm4.fw` (A225) | 32 bit |
| A3xx | A305, A306, A320, A330 | PFP + ME | 0, 2, 3 | `a300_*`, `a330_*` (`_pfp.fw`, `_pm4.fw`) | 32 bit |
| A4xx | A405, A420, A430 | PFP + ME | 0, 2, 3 | `a420_pfp.fw`, `a420_pm4.fw` | 32 bit |
| A5xx | A505 to A540 | PFP + ME (+ GPMU on A530/A540) | 4, 7 | `a530_pfp.fw`, `a530_pm4.fw`, `a530v3_gpmu.fw2`, `a540_gpmu.fw2` | 64 bit |
| A6xx | A605 to A690 | SQE (one combined engine) | 4, 7 | `a630_sqe.fw`, `a650_sqe.fw`, `a660_sqe.fw`, plus GMU firmware | 64 bit |
| A7xx | A702 to A750 and later gen7 | SQE with BR and BV threads, optional LPAC | 4, 7 | `a702_sqe.fw`, `a730_sqe.fw`, `a740_sqe.fw`, `gen7xxxx_sqe.fw` | 64 bit |
| A8xx | gen8 (A830 and later) | SQE with BR/BV, LPAC, AQE | 4, 7 | `gen8xxxx_sqe.fw`, `gen8xxxx_aqe.fw`, `gen8xxxx_gmu.bin` | 64 bit |

Notes:

- For A2xx to A6xx and the first A7xx parts the generation is the top byte (`core`) of the 32-bit chip ID
  (`core << 24 | major << 16 | minor << 8 | patch`, e.g. 0x07030001 for A730). Newer parts use Qualcomm's own numbering, whose top
  byte is not the generation (A7xx gen7_x parts such as 0x43050a01, A8xx parts such as 0x44050001), so the generation and every
  per-chip property must come from a table keyed by the full chip ID (the per-generation documents list the tables). The chip ID
  comes from the device-tree compatible string or, on A6xx and later, from the GPU's chip-ID register; how to read and decode it
  is in each per-generation document. Mesa receives it through `MSM_PARAM_CHIP_ID` (section 17).
- A2xx to A4xx encode the GPU address in one 32-bit payload dword. A5xx and later use two dwords (low, then high) for every
  address, and therefore different payload layouts for the same opcode. The Packets companion lists both forms.
- The type-4/type-7 encoding of A5xx and later is not backwards compatible: an older CP does not accept type 4 or 7 (top
  nibbles 0100 and 0111 both have 01 in bits 31:30, so an older CP would read either as a type-1 header). Every driver (Mesa's decoder, Linux, and Qualcomm's KGSL, whose A5xx
  and later code builds only type-4/7 headers and whose A2xx to A4xx code only type-0/2/3) chooses the encoding by generation,
  so no source shows what an A5xx or later CP does with a type-0 or type-3 header; send only type 4 and 7 there (see "Needs a
  hardware test" in section 19).
- "SQE" (A6xx and later) is a single microcontroller that replaces PFP and ME. "BR" (binning/render) and "BV" (binning
  visibility) are two threads of the A7xx and later CP that can run the binning pass of one render pass concurrently with the
  rendering of the previous one; "LPAC" is a low-priority asynchronous compute pipe; the "AQE" is a further engine on A8xx used
  for ray tracing and mesh dispatch (section 13).

### 1.2 What this document covers

Everything that does not depend on the generation's 3D register block: PM4 framing, the CP's own registers (ring, IB, scratch,
protection, interrupt status), opcodes, the draw-state, predicate and visibility machinery, the kernel's ring protocol, the GPU
SMMU, and the user interface. The CP register offsets of each generation are given in section 5 because the kernel ring protocol
needs them; the rest of each generation's registers are in its document.

## 2. Sources

Mesa (`3a97c266`):

- `src/freedreno/registers/adreno/adreno_pm4.xml`: opcode numbers, event numbers, packet payload layouts (the companion tables
  are generated from it).
- `src/freedreno/registers/adreno/adreno_common.xml`: the AXXX CP registers shared by A2xx and A3xx, the old CP protection
  bitset.
- `src/freedreno/registers/adreno/a6xx.xml`, `a5xx.xml`, `a4xx.xml`, `a3xx.xml`: CP register offsets and bit fields per generation.
- `src/freedreno/registers/adreno/adreno_control_regs.xml`: control-register domain (header only).
- `src/freedreno/common/freedreno_pm4.h`: header encodings, parity function, packet-type detection, NOP marker tags.
- `src/freedreno/decode/cffdec.c`: how a decoder walks rings and IBs, draw-state groups, `CP_START_BIN`, `CP_NOP` markers.
- `src/gallium/drivers/freedreno/a6xx/fd6_gmem.cc`, `fd6_context.cc`: visibility-stream setup, initial stream pitches, overflow
  detection, binning-pass and per-bin packet sequences.
- `src/freedreno/drm/msm/` (briefly): how user space queries `MSM_PARAM_VA_SIZE` and `MSM_INFO_GET_IOVA`.

Linux (`21eda3ea`):

- `include/uapi/drm/msm_drm.h`: the ioctl interface.
- `drivers/gpu/drm/msm/msm_drv.c`, `msm_drv.h`: ioctl table, interface version history, ring count.
- `drivers/gpu/drm/msm/msm_ringbuffer.c`, `msm_ringbuffer.h`: ring size, per-ring memory block (`memptrs`).
- `drivers/gpu/drm/msm/msm_gpu.c`, `msm_gpu.h`: submission, retire, hang check, recovery, fault handling, ring control defaults.
- `drivers/gpu/drm/msm/msm_gem_submit.c`: submit validation, relocations.
- `drivers/gpu/drm/msm/msm_submitqueue.c`: queues and priorities.
- `drivers/gpu/drm/msm/msm_gem_vma.c`: VM_BIND.
- `drivers/gpu/drm/msm/msm_iommu.c`: per-process page tables, PRR, fault reporting.
- `drivers/gpu/drm/msm/msm_fence.h`: fence comparison.
- `drivers/gpu/drm/msm/msm_perfcntr.c`: performance-counter configuration ioctl (validation only).
- `drivers/gpu/drm/msm/adreno/adreno_gpu.c`, `adreno_gpu.h`: firmware loading, packet header helpers, ring flush and idle wait,
  parameters, generic fault reporting.
- `drivers/gpu/drm/msm/adreno/a2xx_gpu.c`, `a3xx_gpu.c`, `a4xx_gpu.c`, `a5xx_gpu.c`, `a5xx_gpu.h`, `a6xx_gpu.c`, `a6xx_gpu.h`,
  `a8xx_gpu.c`: CP bring-up, protect and APRIV programming, `CP_ME_INIT`, kernel ring sequences, page-table switch, preemption
  records, CP fault decoding, progress check.
- `drivers/gpu/drm/msm/adreno/a6xx_preempt.c`: the kernel postamble, SMMU-info block and preemption pseudo registers.
- `drivers/gpu/drm/msm/adreno/a2xx_catalog.c`, `a6xx_catalog.c`, `a7xx_catalog.c`, `a8xx_catalog.c`: chip IDs, firmware names,
  APRIV and preemption flags, preemption record sizes.
- `drivers/gpu/drm/msm/msm_gem.c`: buffer mapping flags (privileged, cached-coherent).
- `drivers/iommu/arm/arm-smmu/arm-smmu-qcom.c`, `arm-smmu.h`: Adreno SMMU context-bank setup, TTBR split, stall on fault, PRR.
- `drivers/iommu/io-pgtable-arm.c`: the LPAE page-table and PTE format.
- `include/linux/adreno-smmu-priv.h`: the GPU-to-SMMU side channel (fault info, TTBR0 programming, stall control).

Other sources (all read-only under the reference trees; facts taken from them are marked with the short name in brackets, since
they may disagree with mainline):

- [KGSL-3.4] Qualcomm's downstream KGSL driver for A2xx to A4xx, `msm-3.4-kgsl/drivers/gpu/msm/`: `adreno_pm4types.h` (packet
  builders for types 0 to 3, opcode comments), `adreno_a2xx.c` (`a2xx_rb_init`), `adreno_a3xx.c` (`a3xx_rb_init`, protect setup),
  `adreno.h` (`adreno_encode_istore_size`, bootstrap check), `adreno.c` (GPU list with jump-table and bootstrap parameters),
  `adreno_ringbuffer.c` (microcode upload, `CP_BOOTSTRAP_UCODE`, warm start), `adreno_dispatch.c` (CP stop on timeout),
  `a2xx_reg.h` (`CP_RB_CNTL` field names).
- [KGSL-8994] `kgsl-msm8994/drivers/gpu/msm/` (and the same files in `kgsl-apq8084`): `adreno_iommu.c` (A3xx/A4xx per-process
  page-table switch from the ring), `adreno.h` (`adreno_set_apriv`, `adreno_wait_reg_mem`, idle helpers), `kgsl_iommu.c` and
  `kgsl_iommu.h` (SMMU register offsets as seen from the GPU, protect range), `a3xx_reg.h`, `a4xx_reg.h`.
- [KGSL] `qcom-graphics-kernel/` (A3xx to A7xx): `adreno_a5xx.c` and `adreno_a6xx.c` (`CP_ME_INIT` field mask, microcode
  workarounds, protect setup), `adreno_gen7.c` (`CP_ME_INIT` for gen7, `UCHE_CLIENT_PF`), `adreno_a5xx_ringbuffer.c`,
  `adreno_a6xx_ringbuffer.c`, `adreno_gen7_ringbuffer.c` (page-table switch), `adreno_debugfs.c`, `kgsl_iommu.c` (stall and
  terminate handling), `adreno_pm4types.h`.
- [KGSL-gen8] `kgsl-gen8/` (A7xx and A8xx): `adreno_pm4types.h`, `adreno_gen8.c` (`CP_ME_INIT`), `adreno.c` (firmware version
  decoding, the SQE context-record table), `adreno_gen7_hwsched.c` and `adreno_gen8_hwsched.c` (AQE loading), `adreno_gen8.h`,
  `adreno_hfi.h`, `adreno-gpulist.h`, `gen7_reg.h`, `gen8_reg.h`, `kgsl_iommu.c` (LPAC context bank).
- [Xenia] `xenia/src/xenia/gpu/command_processor.cc`: an emulator of the Xbox 360 GPU (Xenos), the ATI design the A2xx (Yamato)
  derives from. Used only for the A2xx-era header bits, and labelled as related hardware wherever it is used.
- [R600] Linux `drivers/gpu/drm/radeon/r600.c` and `r600d.h`: the ATI R600 command processor, a relative of the A2xx CP with the
  same `CP_RB_CNTL` layout. Used only as related-hardware evidence.
- [linux-firmware] `qcom/*_sqe.fw`, `*_aqe.fw`, `*_pfp.fw`, `*_pm4.fw`: headers and embedded tables inspected with a parsing
  script (never loaded or executed).
- Mesa `src/freedreno/common/freedreno_devices.py` (`max_draw_states` per chip) and `src/freedreno/vulkan/tu_cmd_buffer.h`
  (Turnip's draw-state group IDs).

## 3. Hardware overview

```
           host CPU                                     GPU
  +-----------------------+   MMIO     +------------------------------------------------+
  | ring buffer (32 KiB)  |<---------- | CP: fetch -> ROQ -> PFP/ME or SQE (BR, BV)     |
  | IB1 / IB2 buffers     |  (GPU VA)  |   |  type-4/0 register writes -> GPU blocks     |
  | memptrs (rptr, fence) |<---------- |   |  type-7/3 packets -> microcode handlers     |
  +-----------------------+   writes   |   v                                            |
             ^                         | VFD/PC/VPC/SP/TP/RB/CCU/UCHE/VSC/LRZ ... GMEM  |
             | WPTR write (MMIO)       +------------------------------------------------+
             +-------------------------- CPU                    | all memory accesses
                                                                v
                                         SMMU context bank 0 (TTBR0 per process, TTBR1 kernel)
```

- **Ring buffer.** A power-of-two circular buffer of dwords in GPU-visible memory. The host appends packets and advances the
  write pointer (WPTR) register; the CP consumes them and advances its read pointer (RPTR), which it can also copy to memory (the
  RPTR shadow). One CP has one ring per hardware priority level as far as the kernel is concerned; the hardware has one ring
  register set (plus one for LPAC on A8xx), and the kernel switches rings with preemption (A5xx and later).
- **Indirect buffers (IBs).** A packet in the ring can call a buffer elsewhere in memory (IB1); an IB1 can call an IB2. Execution
  returns to the caller at the end of the called buffer. User space builds IB1s and IB2s; the kernel only writes the ring. On
  A5xx and later the user-visible IB levels are RB, IB1 and IB2; draw-state groups (section 11.1) and the preamble/postamble
  ("amble") buffers form further, CP-managed levels.
- **ROQ (reorder queue).** The fetch FIFO between memory and the packet parser. Its fill level per level (RB, IB1, IB2) is
  visible in `CP_ROQ_AVAIL_*` on A6xx and later and is used for progress detection (section 15.2).
- **PFP and ME (A2xx to A5xx).** The prefetch parser handles packets that affect fetching and draw setup; the micro engine runs
  the rest. `CP_WAIT_FOR_ME` makes the PFP wait until the ME has caught up. Each has its own firmware image.
- **SQE (A6xx and later).** One engine with one firmware image. On A7xx the SQE runs two threads, BR and BV, selected by
  `CP_THREAD_CONTROL` (section 10.9); A8xx adds the LPAC ring and the AQE.
- **Scratch registers.** `CP_SCRATCH` registers that the ring can write and the host can read; the kernel stores the last
  submitted sequence number in scratch 2 for diagnostics.
- **Protected registers.** A table of register ranges (`CP_PROTECT`) that a non-privileged stream may not write (and, optionally,
  read). A violation halts the CP and raises an interrupt.
- **SMMU.** All GPU memory accesses go through an ARM SMMU (SMMU-v2 / MMU-500 class) context bank. The kernel's own buffers live
  in the TTBR1 half of the address space; each process's buffers live in a per-process TTBR0 table that the CP installs itself
  with `CP_SMMU_TABLE_UPDATE` at submit time (A6xx and later in Linux, section 9.3).

## 4. Bus resources

The CP has no resources of its own: its registers are part of the GPU's register space, its interrupt is part of the GPU
interrupt (reported through the RBBM interrupt status register on A3xx and later, and the CP's own interrupt status register
on A2xx and from A5xx on), and its clocks and power are the GPU's. See the per-generation documents for the register base,
interrupt line and clocks.

The GPU SMMU is a separate device (`qcom,adreno-smmu` compatible) with its own MMIO region and context-fault interrupt(s). The
GPU's stream ID maps to context bank 0 (section 9). The SMMU's GFX-specific registers used here (PRR page address) are in the
SMMU's implementation-defined space (section 9.6).

## 5. Register reference

Offsets are dword offsets in the GPU register space (multiply by 4 for the byte offset). "64-bit" registers are a low/high pair at
consecutive offsets. Full bit-field tables for each generation are in the per-generation Registers companions.

### 5.1 Ring and IB registers

| Register | A2xx/A3xx (AXXX) | A4xx | A5xx | A6xx / A7xx | A8xx | Meaning |
|---|---|---|---|---|---|---|
| CP_RB_BASE | 0x1c0 | 0x200 | 0x800 (64-bit) | 0x800 (64-bit) | 0x800 (64-bit) | Ring start address (GPU VA). |
| CP_RB_CNTL | 0x1c1 | 0x201 | 0x802 | 0x802 | 0x802 | Ring size and options (5.2). |
| CP_RB_RPTR_WR | 0x1c7 | - | - | 0x803 (A7xx) | 0x803 | Value the host loads into RPTR while `CP_RB_CNTL.RPTR_WR_EN` is set. No Adreno driver writes it (Linux and KGSL only read it for diagnostics); see 5.2. |
| CP_RB_RPTR_ADDR | 0x1c3 | 0x203 | 0x804 (64-bit) | 0x804 (64-bit) | 0x804 (64-bit) | Address the CP copies RPTR to. |
| CP_RB_RPTR | 0x1c4 | 0x204 | 0x806 | 0x806 | 0x806 | Current read pointer (dwords). |
| CP_RB_WPTR | 0x1c5 | 0x205 | 0x807 | 0x807 | 0x807 | Write pointer (dwords), written by the host. |
| BV RPTR address | - | - | - | 0xa98 (64-bit, A7xx) | 0x808 | BV thread's RPTR shadow address. |
| BV RPTR | - | - | - | 0xa66 (A7xx) | 0x80a | BV thread's read pointer. |
| LPAC ring | - | - | - | (A7xx LPAC: see A7xx document) | 0x80b-0x814 | A8xx: `CP_RB_BASE_LPAC` 0x80b (64-bit), `CP_RB_CNTL_LPAC` 0x80d, `CP_RB_RPTR_WR_LPAC` 0x80e, `CP_RB_RPTR_ADDR_LPAC` 0x80f (64-bit), `CP_RB_RPTR_LPAC` 0x811, `CP_RB_WPTR_LPAC` 0x812, `CP_SMMU_STREAM_ID_LPAC` 0x814. Linux does not use the LPAC ring. |
| CP_IB1_BASE | 0x458 | 0x206 | 0xb1f (64-bit) | 0x928 (64-bit) | 0x900 (64-bit) | Address of the next IB1 dword. |
| CP_IB1_BUFSZ / REM_SIZE | 0x459 | 0x207 | 0xb21 | 0x92a | 0x902 | Dwords left in IB1. |
| CP_IB2_BASE | 0x45a | 0x208 | 0xb22 (64-bit) | 0x92b (64-bit) | 0x904 (64-bit) | Address of the next IB2 dword. |
| CP_IB2_BUFSZ / REM_SIZE | 0x45b | 0x209 | 0xb24 | 0x92d | 0x906 | Dwords left in IB2. |
| CP_ROQ_AVAIL_RB / IB1 / IB2 | - | - | - | 0x948 / 0x949 / 0x94a | 0x918 / 0x919 / 0x91a | ROQ fill; bits 31:16 hold the dwords already fetched into the ROQ but not yet consumed. |
| CP_SCRATCH(n) | 0x578 + n (8) | 0x578 + n (23) | 0xb78 + n (8) | 0x883 + n (8) | global 0x82a + n (4), per-pipe 0x830 + n (5) | Scratch registers. On A8xx the kernel's seqno goes to `CP_SCRATCH_GLOBAL(2)`. |
| CP_ALWAYS_ON_COUNTER | - | - | - | 0x980 (64-bit) | 0x8e7 (64-bit) | 19.2 MHz always-on counter. |
| CP_ALWAYS_ON_CONTEXT | - | - | - | 0x982 (64-bit) | 0x8e9 (64-bit) | Always-on counter while the current context runs. |

### 5.2 CP_RB_CNTL

| Bits | Field | Meaning |
|---|---|---|
| 5:0 | BUFSZ | log2(ring size in bytes / 8). |
| 13:8 | BLKSZ | log2(RPTR update block size in bytes / 8): the CP updates the RPTR shadow each time it crosses a block. |
| 17:16 | BUF_SWAP | Byte swap of ring fetches (AXXX database; Linux leaves 0). |
| 20 | POLL_EN | Named `RB_POLL_EN` in [KGSL-3.4] `a2xx_reg.h` too; no source describes it. Every driver leaves it 0 and works without it, so a driver does not need its meaning; keep it 0 (Open gaps). |
| 27 | NO_UPDATE | Do not write the RPTR shadow. |
| 31 | RPTR_WR_EN | Allow the host to write RPTR through `CP_RB_RPTR_WR`. |

Host RPTR write: no Adreno driver uses it. On the related ATI R600 CP, which has the same `CP_RB_CNTL` layout and an
`RB_RPTR_WR_ENA` bit 31 ([R600] `r600_cp_resume`), the ring reset is: write `CP_RB_CNTL` with `RB_RPTR_WR_ENA` set, write 0 to
`CP_RB_RPTR_WR`, write 0 to WPTR, then write `CP_RB_CNTL` again without the bit. Adreno drivers instead reset RPTR by halting
the CP and reprogramming the ring after a reset (section 7). Whether the Adreno CP honours the R600 sequence is listed under
"Needs a hardware test".

[KGSL-3.4] writes `CP_RB_CNTL` = log2(ring size in quadwords) | `NO_UPDATE` on A2xx to A4xx, with BLKSZ left 0, and gives as the
reason that the RPTR shadow cannot always be trusted there; Linux writes BLKSZ = 2 with `NO_UPDATE` set, so the field has no effect in either
driver on those generations.

The Linux driver uses a 32 KiB ring and a 32-byte block: BUFSZ = 12, BLKSZ = 2, value 0x0000020C. It adds `NO_UPDATE`
(0x08000000) on A2xx to A5xx and on A6xx-and-later chips without expanded privileged-access support ("APRIV", a per-chip
`HAS_HW_APRIV` flag in the chip tables: set for chip IDs 0x06020100, 0x06020300, 0x06030500, 0x06050002, 0x06060001,
0x06060300, 0x06090000, 0x07000200/0x07000400, all six A7xx entries and five of the seven A8xx entries). Chips with the flag use
the hardware shadow. Without the shadow, RPTR is read by MMIO or written to memory with `CP_WHERE_AM_I`
(section 6). On A2xx/A3xx `CP_RB_RPTR_ADDR` (0x1c3) holds the shadow address in bits 31:2 and a swap mode in bits 1:0.

### 5.3 Firmware and control registers

| Register | AXXX (A2xx/A3xx) | A4xx | A5xx | A6xx / A7xx | A8xx | Meaning |
|---|---|---|---|---|---|---|
| CP_ME_RAM_WADDR / DATA | 0x1f8 / 0x1fa | 0x225 / 0x227 | - | - | - | ME microcode upload port. |
| CP_PFP_UCODE_ADDR / DATA | A2xx 0xc0 / 0xc1; A3xx 0x1c9 / 0x1ca | 0x223 / 0x224 | - | - | - | PFP microcode upload port. |
| CP_ME_INSTR_BASE | - | - | 0x838 (64-bit) | - | - | ME firmware address. |
| CP_PFP_INSTR_BASE | - | - | 0x835 (64-bit) | - | - | PFP firmware address. |
| CP_PFP_ME_CNTL | - | - | 0x832 | - | - | Write 0 to release the PFP and ME from halt. |
| CP_SQE_INSTR_BASE | - | - | - | 0x830 (64-bit) | 0x816 (64-bit) | SQE firmware address. |
| CP_AQE_INSTR_BASE_0 / _1 | - | - | - | - | 0x818 / 0x81a (64-bit) | AQE firmware addresses (Linux writes only `_0`). |
| CP_SQE_CNTL | - | - | - | 0x808 | 0x815 | Write 1 to start the SQE; Linux writes 3 to halt it before a crash dump and in recovery. |
| CP_ME_CNTL | 0x1f6 | 0x22d | - | - | - | Bit 28 HALT (ME halted), bit 29 BUSY. Write HALT before loading microcode, 0 to start the ME. [KGSL-3.4] stops a hung CP by setting bits 27 and 28 together (read-modify-write); bit 27 has no name in any source (on the related R600 CP, bit 26 halts the PFP and bit 28 the ME). |
| CP_CNTL | 0x1f4 (A3xx only, [KGSL-8994] `a3xx_reg.h`; on A2xx that offset is `CP_INT_ACK`) | 0x22c | 0x831 | `CP_MISC_CNTL` 0x840 (A6xx/A7xx without APRIV) | `CP_MISC_CNTL` 0x84c (database name; [KGSL] use is A6xx only) | Bit 0 = 1 makes the CP's own memory accesses privileged, so a chip without APRIV can write privileged-only kernel buffers ([KGSL-8994] `adreno_set_apriv`: `CP_WAIT_FOR_IDLE`, `CP_WAIT_FOR_ME`, type-0/4 write of 1; afterwards the same with 0). Sections 9.3.1, 9.3.2. |
| CP_WFI_PEND_CTR | 0x1f5 (A3xx) | 0x4d2 | 0xb15 (database) | - | - | Count of pending wait-for-idle operations; [KGSL-8994] polls it for 1 before reprogramming the SMMU from the ring (9.3.2). |
| CP_AQE_INSTR_BASE_0 / _1, CP_AQE_APRIV_CNTL | - | - | - | A7xx: 0xb70 / 0xb72 (64-bit), 0xb78 | see below | [KGSL-gen8] A750 (gen7_9_x) AQE registers; bit 0 of `CP_AQE_APRIV_CNTL` makes AQE instruction fetches privileged. Section 13. |
| CP_DEBUG | 0x1fc | 0x22e | - | - | - | Debug and clocking options, set once at init (fields below). |
| CP_QUEUE_THRESHOLDS | 0x1d5 | - | - | - | - | ROQ partition: CSQ_IB1_START bits 3:0, CSQ_IB2_START 11:8, CSQ_ST_START 19:16. |
| CP_INT_CNTL / STATUS / ACK | A2xx: 0x1f2 / 0x1f3 / 0x1f4 | - | - | - | - | CP interrupt mask, status and acknowledge (5.4). |
| CP_SQE_STAT_ADDR / DATA | - | - | - | 0x908 / 0x909 | (A8xx doc) | Indexed SQE status; index 1 reads the faulting opcode. |
| CP_APRIV_CNTL | - | - | - | 0x844 (A7xx BR); A7xx BV 0xad0, LPAC 0xb31 | 0x84d (per pipe) | Privileges of CP-initiated accesses (5.5). |
| CP_PREEMPT_THRESHOLD | - | - | - | 0x8c0 | 0x8ec | Preemptions longer than this count as long preemptions in a CP performance counter. |

`CP_DEBUG` (AXXX) fields: bit 23 PREDICATE_DISABLE, 24 PROG_END_PTR_ENABLE, 25 MIU_128BIT_WRITE_ENABLE, 26 PREFETCH_PASS_NOPS,
27 DYNAMIC_CLK_DISABLE, 28 PREFETCH_MATCH_DISABLE, 30 SIMPLE_ME_FLOW_CONTROL, 31 MIU_WRITE_PACK_DISABLE. Linux writes
MIU_128BIT_WRITE_ENABLE (0x02000000) on A2xx and DYNAMIC_CLK_DISABLE | MIU_128BIT_WRITE_ENABLE (0x0a000000) on A3xx.
`CP_QUEUE_THRESHOLDS` values written by Linux: A2xx 0x000C0804; A305, A306, A306A, A320: IB1_START 2, IB2_START 6, ST_START 14
(0x000E0602); A330 and A305B: 0x003E2008 (includes bits outside the known fields).

### 5.4 Interrupt and fault status

AXXX `CP_INT_CNTL` (0x1f2), with the same bit layout in `CP_INT_STATUS` (0x1f3) and `CP_INT_ACK` (0x1f4, write 1s to clear).
Linux enables bits 23, 24, 25, 26, 27, 30 and 31 on A2xx and expects only bit 31 in normal operation:

| Bit | Name | Meaning |
|---|---|---|
| 19 | SW_INT | `CP_INTERRUPT` packet. |
| 23 | T0_PACKET_IN_IB | A type-0 packet inside an IB (when forbidden). |
| 24 | OPCODE_ERROR | Unknown opcode. |
| 25 | PROTECTED_MODE_ERROR | Write to a protected register. |
| 26 | RESERVED_BIT_ERROR | Reserved header bit set. |
| 27 | IB_ERROR | Bad IB. |
| 29 | IB2_INT | IB2 interrupt. |
| 30 | IB1_INT | IB1 interrupt. |
| 31 | RB_INT | Ring interrupt (the event-write IRQ used for fences). |

A6xx and later CP error status (`CP_INTERRUPT_STATUS` at 0x823 on A6xx/A7xx; the RBBM interrupt has a matching "CP_HW_ERROR"
bit; see the A6xx document):

| Bit | Name | Meaning / what to read |
|---|---|---|
| 0 | OPCODE_ERROR | Write 1 to `CP_SQE_STAT_ADDR`, read the opcode from `CP_SQE_STAT_DATA`. |
| 1 | UCODE_ERROR | Microcode error. |
| 2 | CP_HW_FAULT | Read `CP_HW_FAULT` (0x821). |
| 4 | REGISTER_PROTECTION | Read `CP_PROTECT_STATUS` (0x824), layout below. |
| 5 | AHB_ERROR | AHB bus error (the A6xx document gives the AHB error register). |
| 6 | VSD_PARITY_ERROR | Visibility-stream data parity error. |
| 7 | ILLEGAL_INSTR | Illegal instruction. |
| 8-12 | LPAC variants | Same as bits 0, 1, 2, 4, 7 for the LPAC pipe (A7xx). |
| 13-17 | BV variants | Same for the BV thread (A7xx). |

`CP_PROTECT_STATUS` (0x824 on A6xx/A7xx, `CP_PROTECT_STATUS_PIPE` 0x84f on A8xx): bits 17:0 the register offset, bit 20 set if
the access was a read, bit 21 the CP halted, bit 22 access violation. A8xx replaces `CP_INTERRUPT_STATUS` with
`CP_INTERRUPT_STATUS_GLOBAL` (0x8b5, hardware-fault bits per BR, BV, LPAC, AQE0, AQE1) and `CP_INTERRUPT_STATUS_PIPE` (0x8b7)
(see the A8xx document). Older registers: A3xx `CP_HW_FAULT` 0x45c and `CP_PROTECT_STATUS` 0x45f; A4xx 0x4d8 and 0x4da; A5xx
`CP_INTERRUPT_STATUS` 0xb18, `CP_HW_FAULT` 0xb1a, `CP_PROTECT_STATUS` 0xb1c.

### 5.5 Register protection

| Generation | Table | Control | Entry format |
|---|---|---|---|
| A3xx | `CP_PROTECT(0..15)` at 0x460 | `CP_PROTECT_CTRL` 0x45e = 7 | old format |
| A4xx | `CP_PROTECT(0..15)` at 0x240 | `CP_PROTECT_CTRL` 0x250 = 7 | old format |
| A5xx | `CP_PROTECT(0..31)` at 0x880 | `CP_PROTECT_CNTL` 0x8a0 = 7 | old format |
| A6xx / A7xx | `CP_PROTECT(0..31)` at 0x850 | `CP_PROTECT_CNTL` 0x84f = 0xb | new format |
| A8xx | `CP_PROTECT_GLOBAL(0..63)` at 0x850, `CP_PROTECT_PIPE(0..15)` at 0x8a0 | `CP_PROTECT_CNTL_PIPE` 0x84e = 0xffff000b, written for the BR and BV pipes | new format, `HALT_SQE_RANGE` in 31:16 |

Old entry format (A3xx to A5xx): bits 19:0 the byte address of the first register (register offset × 4), bits 28:24 log2 of the
range length in registers, bit 29 trap writes, bit 30 trap reads. The base must be aligned to the length. The register database
calls bits 16:0 the base, but both driver families encode the register offset shifted left by 2: Linux's `ADRENO_PROTECT_RW`
macro masks `offset << 2` to 20 bits, and [KGSL] / [KGSL-8994] build every A3xx, A4xx and A5xx entry as
0x60000000 | (log2 length << 24) | (offset << 2). The byte-address reading is therefore what both drivers rely on. Examples from
the A3xx table: 0x63000040 protects 8 registers from 0x10 (trap read and write); 0x65000700 protects 32 registers from 0x1c0 (the
CP ring registers); 0x61001178 protects 2 registers from 0x45e (`CP_PROTECT_CTRL`); 0x6b00c000 protects the VBIF block (2048
registers from 0x3000). The two families disagree on one A5xx entry: Linux protects the GPU SMMU window as registers 0x10000 to
0x17fff (byte 0x40000), while [KGSL] `a5xx_protect_init` passes 0x40000 as a register offset, which after the shift sets bit 20,
outside the 20-bit field; follow Linux. [KGSL-8994] also protects the SMMU window inside the GPU register space on A3xx/A4xx
(9.3.2): 2^10 registers from the window base on SMMU-500 systems, 2^14 registers from 0x4000 on older ones.

The old-format `CP_PROTECT_CTRL` value 7 is written by Linux and by every KGSL tree on A3xx, A4xx and A5xx ([KGSL-8994] describes
the write only as turning on protection of the privileged registers). No source names its three bits; by analogy with the A6xx
`CP_PROTECT_CNTL` (bit 0 enable, bit 1 fault on violation) they are probably enable, fault and a third control (unverified). A
driver needs only the value 7 (Open gaps).

New entry format (A6xx and later): bits 17:0 first register, bits 30:18 count of further registers (the entry covers count + 1
registers), bit 31 set to also block reads (clear = block writes only, reads allowed). Linux's macro masks the count to 14 bits
(31:18), so a count above 0x1fff would spill into the read bit; keep counts below 0x2000. `CP_PROTECT_CNTL`: bit 0 enable
protection, bit 1 raise a fault on violation, bit 3 the last table slot covers everything from its base to the end of the register
space. Programming order: write `CP_PROTECT_CNTL`, then entries 0 to n-2 of the chip's table into slots 0 to n-2 (Linux skips
zero entries, leaving those slots unwritten), then the last table entry into the last hardware slot (31 on A6xx/A7xx), so that the
"infinite" last span applies to it. On A8xx the last-span feature exists only in the per-pipe table: Linux writes every non-zero
entry to `CP_PROTECT_GLOBAL(i)` and then copies the last non-zero entry into `CP_PROTECT_PIPE(15)` of the BR and of the BV pipe
(per-pipe registers are reached through the A8xx pipe aperture, see the A8xx document). The per-chip tables live in the
per-generation documents.

`CP_APRIV_CNTL` (A6xx and later) bits: 0 instruction-cache fetches, 1 ring fetch, 2 memory accesses made by packets in the ring,
3 RPTR shadow writes, 4 scratch-register copies to memory, 5 crash-dumper reads, 6 crash-dumper writes. A set bit makes that
access privileged, so it can reach buffers mapped privileged-only. Values written by Linux when the chip has APRIV: A6xx 0x6e (bits
6, 5, 3, 2, 1); A7xx BR `CP_APRIV_CNTL` 0x6f, A7xx `CP_BV_APRIV_CNTL` (0xad0) and `CP_LPAC_APRIV_CNTL` (0xb31) 0x0f; A8xx
`CP_APRIV_CNTL_PIPE` 0x6f for BR and 0x0f for each other pipe up to the DDE pipes, LPAC excluded. With APRIV the ring, the
RPTR shadow and other kernel-owned buffers are mapped privileged-only (section 9.4).

### 5.6 SMMU context bank registers (the GPU's context bank)

The GPU masters with stream ID 0; that stream gets one stage-1 AArch64 context bank. Linux assumes it is context bank 0 (it asks
the secure world to set the GPU SMMU aperture for bank 0 on A6xx and later, and the CP table-update packet carries bank 0).
Byte offsets within the context bank:

| Offset | Register | Use |
|---|---|---|
| 0x000 | SCTLR | Bit 7 CFCFG (stall on fault when set), bit 8 HUPCF (hit under previous fault: always set for the GPU so later transactions keep flowing after a fault). |
| 0x004 | ACTLR | Qualcomm implementation: bits 9:8 prefetch depth (0 default, 1 shallow, 2 moderate, 3 deep), bit 1 CPRE (context caching in the prefetch buffer), bit 0 CMTLB (context caching in the macro TLB), bit 5 PRR enable (GFX bank). Linux writes 0x303 (deep prefetch, CPRE, CMTLB) for the `qcom,adreno` and `qcom,adreno-gmu` clients, then sets bit 5 when PRR is used. |
| 0x008 | RESUME | Bit 0 TERMINATE: 1 terminates the stalled transaction, 0 retries it. |
| 0x020 | TTBR0 | Per-process table base; ASID in bits 63:48. |
| 0x028 | TTBR1 | Kernel table base; ASID in bits 63:48. |
| 0x030 | TCR | Translation control; EPD0 (bit 7) and EPD1 (bit 23) disable walks through TTBR0 / TTBR1. |
| 0x034 | CONTEXTIDR | Context ID (written 0 by the CP switch sequence). |
| 0x058 | FSR | Fault status: 1 TF translation, 2 AFF access flag, 3 PF permission, 4 EF external, 5 TLBMCF, 6 TLBLKF, 7 ASF, 8 UUT, 30 SS (stalled), 31 MULTI. Write 1s to clear. |
| 0x060 | FAR | Faulting address (64-bit). |
| 0x068 | FSYNR0 | Fault syndrome 0: bits 1:0 privilege level, bit 4 write (WNR), bit 5 PNU, bit 6 instruction, bit 8 non-secure, bit 10 page-table walk fault, bit 11 address-translation fault, bits 23:16 context bank. |
| 0x06c | FSYNR1 | Fault syndrome 1 (implementation defined in the SMMU architecture). Bits 7:0 are the GPU block ID that Linux and [KGSL] decode (15.4); no source uses or describes the other bits. (The old Qualcomm "IOMMU v0" of A2xx/A3xx-era SoCs, at a different offset, had a write flag in bit 8 [KGSL-8994].) |

`CBFRSYNRA(n)` at byte offset 0x400 + 4n in global register space 1 gives, in bits 15:0, the stream ID of the faulting context
bank n. GFX PRR registers: `GFX_PRR_CFG_LADDR` at 0x6008 and `GFX_PRR_CFG_UADDR` at 0x600c from the SMMU's register base
(section 9.6). On a fault Linux reads FSR, FSYNR0, FSYNR1, FAR, CBFRSYNRA, TTBR0 and CONTEXTIDR of the GPU bank.

## 6. Access patterns

- **WPTR is the doorbell.** Write all packet dwords to the ring, issue a write memory barrier so they reach memory (or the point
  of coherency of the GPU) before the register write, then write the new WPTR. The CP starts fetching at once.
- **A6xx and later: fenced WPTR write.** While the GPU is in inter-frame power collapse (IFPC) a CP register write can be dropped
  by the GMU's AHB fence. Procedure: write WPTR; full memory barrier; poll `GMU_AHB_FENCE_STATUS` for up to 1 ms until bit 0
  (write dropped, for WPTR) reads 0, and each time it reads 1 wait 10 µs and write WPTR again (with a barrier); if 1 ms passes,
  write WPTR once more and poll for another 1 ms the same way; after that the write has failed (`ETIMEDOUT`). See
  [AdrenoGmu.md](AdrenoGmu.md) for the fence registers. Without a GMU (GMU-less "GMU wrapper" parts) the plain write is enough.
  The write is skipped (and remembered for later) while a preemption is in progress or when the ring is not the current one.
- **Reading RPTR.** Three ways: the MMIO register (needs the GPU powered); the RPTR shadow that the CP writes to
  `CP_RB_RPTR_ADDR` every `BLKSZ` bytes (only on chips with APRIV, since the shadow is a privileged buffer); or `CP_WHERE_AM_I`
  (opcode 0x62, two payload dwords: the 64-bit address), which makes the CP write its current RPTR to that address. Linux uses
  `CP_WHERE_AM_I` on A5xx and A6xx firmware that supports it and lacks APRIV: it appends one before every WPTR flush (except
  right after a `CP_CONTEXT_SWITCH_YIELD` on A5xx), and one after every 32 IBs of a submit. A5xx firmware supports it when, in
  the PFP image with its header dword removed, dword 0 bits 3:0 = 0xa and dword 2 bits 3:0 >= 1; for A6xx see 8.2. The shadow
  buffer holds one dword per ring.
- **Register writes from the stream.** Type-0 (A2xx to A4xx) and type-4 (A5xx and later) packets write consecutive registers
  from the stream. Writes to protected registers from a non-privileged level fault (section 5.5). Only the ring (and IBs on
  generations without protection) can write protected registers; `CP_SET_PROTECTED_MODE 0` turns checking off for the
  following packets (A5xx/A6xx, ring only). A7xx and later firmware performs privileged updates such as the page-table switch
  itself and the kernel no longer toggles protected mode around them.
- **Ordering between CP and pipeline.** A register write from the stream is ordered with respect to later draws but not with
  respect to work already in the pipeline. Use `CP_WAIT_FOR_IDLE` before changing state that running work reads, and
  `CP_WAIT_FOR_ME` (PFP/SQE front end waits for the back end) before a register read-back that depends on earlier packets.
- **Memory written by the CP.** `CP_MEM_WRITE`, `CP_REG_TO_MEM` and event writes go through the GPU's caches. Before the host
  reads such memory, the write must be complete: event writes with a timestamp (`CACHE_FLUSH_TS`, `RB_DONE_TS`, or A7xx
  `CACHE_CLEAN` with `WRITE_ENABLED`) only write once the preceding work and flushes are done; `CP_WAIT_MEM_WRITES` waits for
  outstanding CP writes.
- **Idle wait.** To wait for the CP to drain the ring, poll until RPTR equals WPTR, then poll the generation's busy register; the
  Linux driver gives up after 1000 ms for each poll. On A6xx and later "idle" means: the GMU reports idle, `RBBM_STATUS` has no
  busy bit other than `CP_AHB_BUSY_CX_MASTER`, and `RBBM_INT_0_STATUS` does not have `RBBM_HANG_DETECT` set.
- **Waiting for ring space.** Before writing a packet of n dwords, wait (polling RPTR, 1000 ms timeout) until the free space
  computed as in 10.1 is at least n.

## 7. Initialization

The CP bring-up common to all generations, in order (the surrounding GPU init, clocks, VBIF/GBIF, UCHE and the protect table are
in the per-generation documents):

1. Halt the CP. A2xx: write `CP_ME_CNTL` = HALT (bit 28) first, before the soft reset of the A2xx bring-up (A2xx document).
   A3xx/A4xx: neither Linux nor [KGSL-3.4] writes HALT before uploading microcode: both rely on the ME being halted after power-up
   and soft reset, and release it with `CP_ME_CNTL` = 0 after the upload (listed under "Needs a hardware test"). A driver that
   reinitialises a CP that may still be running should write HALT (bit 28) first; that is harmless. A5xx and later: the CP is
   halted out of reset.
2. Program the protect table and its control register (5.5), and on A6xx and later `CP_APRIV_CNTL` (5.5). A2xx has no protect
   table. (The order relative to steps 3 to 5 does not seem to matter: Linux programs the A3xx table after the ring registers and
   the A4xx-and-later tables before them.)
3. Reset the software ring state of every ring: write position and committed position to the ring start, `memptrs.rptr` = 0,
   `memptrs.bv_fence` = last completed fence; keep `memptrs.fence` (fences survive a GPU reset), but if it is newer than the last
   fence issued, clamp it to that value. On A6xx and later with the secure-world call available, ask the secure world to set the
   GPU SMMU aperture for context bank 0 (an SCM call; Linux logs and continues if it fails).
4. Load the firmware (section 8): A2xx to A4xx by writing the dwords to the ME and PFP upload ports (`CP_DEBUG` is written just
   before, see 5.3); A5xx by writing the firmware buffer addresses to `CP_ME_INSTR_BASE` / `CP_PFP_INSTR_BASE`; A6xx and later to
   `CP_SQE_INSTR_BASE` (and `CP_AQE_INSTR_BASE_0` on A8xx when an AQE image exists). A2xx/A3xx then write
   `CP_QUEUE_THRESHOLDS` (5.3).
5. Program the ring: `CP_RB_BASE` = ring address (32-bit on A2xx to A4xx); `CP_RB_CNTL` = 0x20C, plus `NO_UPDATE` (0x08000000)
   unless the hardware RPTR shadow is used (5.2); `CP_RB_RPTR_ADDR` = shadow address when a shadow buffer exists (A5xx and A6xx with
   `CP_WHERE_AM_I` support, or APRIV), and on A7xx `CP_BV_RB_RPTR_ADDR` (A8xx `CP_RB_RPTR_ADDR_BV`) = address of `memptrs.bv_rptr`.
   Zero the shadow dwords.
6. Write the preemption records and preemption registers (A5xx and later with more than one ring; per-generation documents).
7. Start the CP: A2xx to A4xx write 0 to `CP_ME_CNTL`; A5xx writes 0 to `CP_PFP_ME_CNTL` (0x832); A6xx and later write 1 to
   `CP_SQE_CNTL`. On A7xx (first boot only) patch the power-up register list (A7xx document) before the next step.
8. Send `CP_ME_INIT` (7.1) as the first packet in the ring (A2xx with protection: followed by `CP_SET_PROTECTED_MODE 1`), flush, and
   wait for idle (6). Failure to go idle means the firmware is wrong or not running; Linux fails the init (`EINVAL`).
9. Generations with a secure mode (A5xx and later): load the zap shader (section 8.3). If it loaded, send `CP_SET_SECURE_MODE`
   with payload 0, flush and wait for idle. If the device tree has no `zap-shader` node, write 0 to `RBBM_SECVID_TRUST_CNTL`
   instead (per-generation documents give the register); if loading failed for another reason, fail the init.
10. A6xx and later with more than one ring (not on GMU-less parts): send `CP_SET_PROTECTED_MODE 0`, the `CP_SET_PSEUDO_REG` /
    `CP_SET_AMBLE` block of 10.5 (A7xx step 3), then `CP_CONTEXT_SWITCH_YIELD` (10.5), flush and wait for idle, so preemption can
    start.

### 7.1 CP_ME_INIT payloads

`CP_ME_INIT` is opcode 0x48. Its first payload dword is a mask saying which of the following fields are present; each set bit,
from bit 0 upwards, contributes its field's dwords in that order, and a cleared bit contributes none. Some bits enable a
behaviour without a field (A5xx and later bit 3). Send the values below exactly.

A2xx (type 3, 18 payload dwords; field meanings from [KGSL-3.4] `a2xx_rb_init`, which matches Linux value for value). [KGSL-3.4]
says only that mask bits 9:0 mark all fields present; with ten bits for ten fields, the mapping in field order is taken to be: 0
dword 1, 1 dword 2, 2 dwords 3-10, 3 dword 11, 4 dword 12, 5 dword 13, 6 dword 14, 7 dword 15, 8 dword 16, 9 dword 17 (an
inference from the count and order, consistent with the A3xx mask below):

| Dword | Value | Meaning |
|---|---|---|
| 0 | 0x000003ff | Field mask: bits 9:0, all ten following fields present. |
| 1 | 0 | Real-time stream processing disable/enable (present but ignored by the firmware). |
| 2 | 0 | Implicit 2D/3D synchronisation enable (present but ignored). |
| 3 to 10 | register offset - 0x2000 of: `RB_SURFACE_INFO`, `PA_SC_WINDOW_OFFSET`, `VGT_MAX_VTX_INDX`, `SQ_PROGRAM_CNTL`, `RB_DEPTHCONTROL`, `PA_SU_POINT_SIZE`, `PA_SC_LINE_CNTL`, `PA_SU_POLY_OFFSET_FRONT_SCALE` | Context-register shadow base offsets (the A2xx document gives the offsets). |
| 11 | 0x80000300 on A225, 0x80000180 otherwise | Shader instruction-memory partition, the same encoding as `CP_SET_SHADER_BASES` ([KGSL-3.4] `adreno_encode_istore_size`): bits 31:29 = log2(instruction store size in instructions) - 5, where A225 firmware multiplies the decoded size by 3, so A225 encodes its 1536-instruction store as 512; bits 27:16 vertex shader start, in instructions (0 here); bits 11:0 pixel shader start, in instructions. A200 to A220: store 512 instructions, pixel start 384 (0x180); A225: store 1536, pixel start 768 (0x300). One instruction is 3 dwords. |
| 12 | 1 | Maximum contexts. |
| 13 | 0 | Write-confirm interval; the CP waits this value × 16 clocks between polls. |
| 14 | 0 | Queue (NQ) and external-memory swap. |
| 15 | 0x200001f2, or 0 when protection is disabled | Protected-mode error checking: bit 29 set plus the offset 0x1f2 (`CP_INT_CNTL`) in the low bits. Bit 29 as the enable matches the A3xx-A8xx error-detection dword (0x20000000); what the low bits select is not described in any source. [KGSL-3.4] writes 0 here when the GPU uses the IOMMU, so that the ring may reprogram the SMMU (9.3.2). |
| 16 | 0 | Header dump enable and address (disabled). |
| 17 | 0 | Header dump size. |

When protection is enabled, `CP_ME_INIT` is followed by `CP_SET_PROTECTED_MODE` with payload 1. Linux disables protection when
the PM4 firmware is a legacy image: dword 1 of the PM4 file (the version word, 0x20xxxx for A200, 0x220xxx for A220, 0x225xxx for
A225 in newer images) is 0.

A3xx and A4xx (type 3, 17 payload dwords): 0x000003f7, 0, 0, 0, 0x00000080, 0x00000100, 0x00000180, 0x00006600, 0x00000150,
0x0000014e, 0x00000154, 0x00000001, 0, 0, 0, 0, 0 (Linux). [KGSL-3.4] and [KGSL-8994] send the same values except dword 14,
which they set to 0x20000000, described as turning on protected-mode register checking; Linux sends 0 there. Neither driver names
the other values. Read with the A2xx field order, the mask 0x3f7 is the A2xx mask with bit 3 (the shader partition dword)
cleared, which matches the [KGSL-3.4] GPU list giving A3xx a pixel-shader start of 0 with a note that A3xx does not use it, and
the 16 dwords then
line up as: dword 1 real-time stream (0), dword 2 2D/3D synchronisation (0), dwords 3-10 the eight context-shadow offsets (0,
0x80, 0x100, 0x180, 0x6600, 0x150, 0x14e, 0x154), dword 11 maximum contexts (1), dword 12 write-confirm interval (0), dword 13
queue swap (0), dword 14 protected-mode error checking (bit 29 = enable, as in A2xx dword 15 and A5xx dword 2), dwords 15-16
header dump address and size (0). This alignment is an inference from the field order, not a documented layout. Either value of
dword 14 works with the shipped firmware; 0x20000000 additionally turns on the firmware's protected-register error checking.

A5xx (type 7, 8 payload dwords). Mask bits ([KGSL] `adreno_a5xx.c` and `adreno_a6xx.c`, which agree with Linux's values): 0
multiple hardware contexts (one dword: 3 lets contexts run at once, otherwise they are serialised), 1 error detection (one
dword, enables register protection), 2 header dump (two dwords, address then enable and size; "reserved"), 3 default reset state
of PFP and ME (no dword), 4 draw-call filter range (two dwords, start and inclusive end), 5 microcode workarounds (one dword), 6
operation mode (one dword, A6xx and later), 7 register initialisation list (named only; no driver sets it, so its dwords are not
known), 8 register initialisation list with spinlock (three dwords: list address low, high, then the list length word), 11 disable DMS (A7xx, no dword; set by [KGSL] when
the chip does not support DMS, a feature the sources do not describe further). Linux and KGSL send:

| Dword | Value | Meaning |
|---|---|---|
| 0 | 0x0000002f | Mask: bits 0, 1, 2, 3, 5. |
| 1 | 3 | Multiple hardware contexts. |
| 2 | 0x20000000 | Error detection (bit 29 enable). |
| 3, 4 | 0, 0 | Header dump address, header dump enable and size (disabled). |
| 5 | 0x0000000b on A505, A506, A530; 0x00000001 on A510; 0 otherwise | Microcode workaround bits ([KGSL] `_me_init_ucode_workarounds`): 0x01 on A510 is the token-end-sync workaround alone; 0x0b on A505/A506/A530 adds a wait-for-idle after every direct-render 3D-mode draw and one after every 2D mode-3 draw. That bit 1 is the 3D one and bit 3 the 2D one is inferred from the order KGSL lists them (unverified). |
| 6, 7 | 0, 0 | Padding (the packet is 8 dwords; the firmware reads only the fields the mask selects). |

A6xx (type 7): Linux sends 8 payload dwords 0x2f, 3, 0x20000000, 0, 0, 0, 0, 0 (same meaning as A5xx, no workarounds). [KGSL]
sends 10 dwords with mask 0x16f (bits 0, 1, 2, 3, 5, 6, 8): 3, 0x20000000, 0, 0 (header dump), 0 (workarounds), 2 (operation
mode), then the power-up list address low, high and a length word of 0. Linux reaches the same state without the power-up list
because its A6xx code does not use the CP-side list.

A7xx and A8xx (type 7): first `CP_THREAD_CONTROL` with `CONCURRENT_BIN_DISABLE` (bit 27, payload 0x08000000) so the init runs
before BV is enabled, then `CP_ME_INIT` with 7 payload dwords (identical in Linux and [KGSL] / [KGSL-gen8]):

| Dword | Value | Meaning |
|---|---|---|
| 0 | 0x0000014b | Mask: bit 0 multiple hardware contexts (dword 1), 1 error detection (dword 2), 3 default reset state (no dword), 6 operation mode (dword 3), 8 power-up register list with spinlock (dwords 4-6). [KGSL] adds bit 11 (0x0000094b) on chips without DMS. |
| 1 | 3 | Multiple hardware contexts. |
| 2 | 0x20000000 | Error detection. |
| 3 | 2 | Operation mode. [KGSL] describes this field (mask bit 6) as the option to disable saving and restoring the performance counters across preemption, and both drivers send 2 in it; which bit of the value selects that option is not stated, and no other value is used or described. (The kernel re-initialises the counter SRAM itself at a page-table switch, 9.3.) |
| 4, 5 | low, high address | Power-up register list (registers the CP restores after IFPC; layout in the A7xx and A8xx documents). |
| 6 | 0x80000000 | The list-length word. [KGSL-gen8]: bit 31 tells the CP that the list is a dynamic list of (register, value, pipe) triplets, which chips with concurrent binning (gen7 and gen8) must use; the lower bits are the list length, which both drivers leave 0 (the lists carry their own length header, A7xx and A8xx documents). [KGSL] A6xx sends 0 (plain pairs). |

## 8. Firmware

### 8.1 Images

| Slot | A2xx to A5xx | A6xx to A8xx |
|---|---|---|
| 0 | PM4 (ME) | SQE |
| 1 | PFP | GMU (see [AdrenoGmu.md](AdrenoGmu.md)) |
| 2 | GPMU (A530/A540 power firmware) | - |
| 3 | - | AQE (A8xx) |

File names per chip are in section 1.1 and the per-generation documents. Linux looks for each name first as `qcom/<name>`, then
as `<name>` (older layout), then through the user-mode helper.

### 8.2 Container and loading

The CP firmware files are raw little-endian dword arrays. The first dword is a header that is not part of the microcode, and is
skipped when loading:

- A2xx to A4xx: write `CP_ME_RAM_WADDR` = 0 (and `CP_PFP_UCODE_ADDR` = 0), then write dwords 1 to n-1 of the file to the data
  port one by one. The firmware version is dword 1 of the PM4 file and dword 5 of the PFP file (diagnostic only).
- A5xx and later: copy dwords 1 to n-1 (file size - 4 bytes) into a GPU buffer (write-combined, read-only to the GPU, mapped in
  the kernel's address space) and write its address to the instruction-base register. The buffer must stay mapped while the GPU
  runs. The same applies to the A8xx AQE image.

Firmware version checks (offsets are dword indices into the loaded buffer, that is with the file's header dword removed):

- A5xx PFP: `CP_WHERE_AM_I` is supported when dword 0 bits 3:0 = 0xa (a patched image) and dword 2 bits 3:0 >= 1. Without it Linux
  disables preemption (one ring only) and reads RPTR by MMIO.
- A6xx `a630_sqe.fw` (shared by many A6xx parts, see the A6xx document): accepted, with `CP_WHERE_AM_I`, when (dword 0
  bits 3:0 = 0xa and dword 2 bits 3:0 >= 1) or dword 0 bits 11:0 >= 0x190; otherwise refused (`EPERM`) because older images
  lack security fixes.
- `a650_sqe.fw`: accepted when dword 0 bits 11:0 >= 0x095, otherwise refused.
- `a660_sqe.fw`, A702, every A7xx and A8xx image: accepted without a check. Any other A6xx SQE name is refused.

The version word itself is otherwise diagnostic. [KGSL-gen8] `get_ucode_version` decodes it from the file (header included) as:
if dword 1 bits 3:0 are not 0xa, the version is dword 1; otherwise it is dword 1 with bits 11:0 replaced by bits 23:12 of dword 3
(the patched-image form). In linux-firmware every A6xx-and-later SQE image has a header dword of 0 and a dword 1 of the form
0x01xxxxxx (for example `a630_sqe.fw` 0x016ee207, `a740_sqe.fw` 0x01740181, `gen80000_sqe.fw` 0x01500077).

### 8.2.1 Microcode bootstrap and jump-table reload (A3xx, [KGSL-3.4])

Linux always uploads the whole PM4 and PFP images through the upload ports (8.2). The vendor driver has two faster paths for
A330-class chips; both rely on facts of the firmware images, so a driver may use them only with the image versions named here:

- **Jump-table-only reload ("warm start").** After a power collapse in which the microcode RAM kept its contents, only each
  image's jump table needs reloading: write dwords `pm4_jt_idx` to the end of the PM4 file to ME RAM address `pm4_jt_addr`, and
  dwords `pfp_jt_idx` to the end of the PFP file to PFP address `pfp_jt_addr`. Values: A330 and A305B: PM4 index 0x8ad, address
  0x2e4; PFP index 0x201, address 0x200.
- **Bootstrap with `CP_BOOTSTRAP_UCODE` (opcode 0x6f).** Used when the chip entry has bootstrap sizes and the PFP image version
  (PFP file dword 5) is at least the entry's minimum (A330: PM4 bootstrap 6 dwords, PFP bootstrap 0x20 dwords, PFP version
  >= 0x330020). Sequence for a full load: upload file dwords 1 to 6 of the PM4 image to ME address 0 and dwords 1 to 0x20 of the
  PFP image to PFP address 0 by MMIO (a small dispatcher and loader); write `CP_PFP_UCODE_ADDR` = 0x200 and `CP_PFP_UCODE_DATA` =
  0x006f0005 (registers opcode 0x6f as the bootstrap packet with the PFP); write `CP_ME_CNTL` = 0; then put one type-3
  `CP_BOOTSTRAP_UCODE` packet in the ring whose payload is: PFP dword count, PFP load address, PM4 dword count, PM4 load address,
  then the PFP dwords, then the PM4 dwords (for a full load the counts are file size in dwords - 1 and the addresses 0, taking file
  dwords from index 1; for a jump-table reload the counts, start indices and addresses of the jump tables above). Flush and wait
  for idle, then send `CP_ME_INIT` as usual.

The image files in linux-firmware (`a330_pm4.fw`, `a330_pfp.fw`) are the ones these values were written for in [KGSL-3.4]; a
driver that uses either path should check the PFP version word first and fall back to the plain upload.

### 8.2.2 Preemption-record table inside the SQE image (A8xx, [KGSL-gen8])

Newer SQE images carry a table of the preemption-record sizes for every chip they support, which [KGSL-gen8] prefers to its
built-in sizes. In the loaded buffer (file header dword removed):

1. Dword 5 bits 23:0 must be 0xADDED (the table magic); otherwise there is no table.
2. Dword 6 bits 23:0 give the dword offset of the table header from the start of the loaded buffer.
3. The header is 4 dwords: version (bits 31:12 major, 11:0 minor), then a dword with `dwords_per_gpu` in bits 15:0 and
   `num_gpus` in bits 31:16, then two reserved dwords.
4. Then `num_gpus` records of `dwords_per_gpu` dwords each: hardware version (bits 31:28 major, 27:16 minor, 15:0 step, 0), the
   preemption record size in KiB, and the AQE part of the record in KiB.
5. Pick the record whose major and minor match the GPU's chip revision. From table minor version 2 on, add the GMEM size to the
   record size (the table no longer includes it). Check that the whole table lies inside the image before reading it.

Checked against linux-firmware with a parsing script: `gen80000_sqe.fw` has a version 0.1 table of 8 entries at dword 0x31dc
(for example 8.0: 13536 KiB, AQE 16 KiB; 8.2 and 8.11: 19708 KiB), matching the Linux sizes in 10.10; `gen80100_sqe.fw`,
`gen80200_sqe.fw` and `gen81100_sqe.fw` have version 0.2 tables of 12 entries (8.0: 1248 KiB + GMEM; 8.8 and 8.3: 462 KiB with no
AQE part). A6xx and A7xx images have no table (dword 5 is ordinary microcode).

### 8.3 Zap shader

A5xx and later boot in secure mode. To leave it the kernel asks the secure world (through the SCM peripheral-authentication
service, PAS ID 13 for the GPU) to load a signed "zap shader" MDT/MBN image into a reserved memory region named
by the GPU's device-tree `zap-shader` child node (`memory-region`), whose `firmware-name` property gives the file (older device
trees fall back to a per-chip name such as `a530_zap.mdt`, `a630_zap.mdt`, `a660_zap.mbn`; newer chips require the property).
Procedure: check the node exists (otherwise "no zap shader", see 7 step 9); check the PAS service is available (otherwise retry
later); load the MDT/MBN segments into the reserved region; then ask the secure world to authenticate and reset PAS 13. After
authentication the CP accepts `CP_SET_SECURE_MODE 0`. On A5xx resume the kernel instead asks the secure world to resume the
already loaded image (remote-state "zap shader resume" for PAS 13). Without a zap shader node the GPU cannot leave secure mode
except where the firmware allows writing `RBBM_SECVID_TRUST_CNTL` = 0 directly; on a platform that needs the zap shader that
write is blocked and the next submit raises a protection fault.

## 9. Memory management

### 9.1 Address spaces

- A2xx to A4xx: one 32-bit GPU address space per device (A2xx uses the GPU's own MMU, see the A2xx document; A3xx and A4xx use
  an SMMU context with a single table).
- A5xx and later: 48-bit virtual addresses through the SMMU, split in two halves by address bit 48: addresses with bit 48 set
  (sign-extended into bits 63:49) translate through TTBR1, the others through TTBR0.
- The kernel's address space (rings, memptrs, firmware, preemption records, and on older kernels all buffers) lives in TTBR1. It
  starts at max(16 MiB, the aperture start) in the Linux driver.
- Each process gets its own TTBR0 table on A6xx and later (Linux has no per-process tables on A5xx and older: all processes share
  the global table there). The usable range starts at 0x1_0000_0000 (4 GiB) and its size is 2^ias - 4 GiB, where ias is the SMMU
  input address size of the TTBR1 configuration (both halves have the same size, so the total space is effectively ias + 1 bits);
  chips with the "4 GB VA" quirk, or without the Adreno SMMU side channel, get a 4 GiB range instead. The region below 4 GiB is
  left unused.
- The first per-process table switches the context bank from "TTBR1 only" to split mode: the SMMU driver keeps EPD0 set until
  then, and on the first per-process table rewrites TCR with the TTBR0 walk attributes, clears EPD0 and EPD1, programs TTBR0 with
  the new table and the bank's ASID, and rewrites the context bank (9.2). Later tables are installed only by the CP (9.3).

### 9.2 Page-table format

The tables are ARM VMSAv8-64 long-descriptor ("LPAE") stage-1 tables with a 4 KiB granule: four levels indexed by VA bits 47:39,
38:30, 29:21 and 20:12, 512 eight-byte entries per 4 KiB table. Blocks of 1 GiB (level 1) and 2 MiB (level 2) and pages of 4
KiB (level 3) are possible; Linux picks the largest size that the alignment of both the GPU VA and the physical address allows
(VM_BIND page tables use 4 KiB pages only, so that part of a mapping can be unmapped without splitting a block).

| Bits | Field | Value |
|---|---|---|
| 1:0 | type | 0 invalid; 1 block (levels 1, 2); 3 table (levels 0 to 2) or page (level 3). |
| 4:2 | AttrIndx | MAIR index: 0 non-cacheable normal (MAIR byte 0x44), 1 write-back cacheable (0xff), 2 device (0x04), 3 inner non-cacheable / outer cacheable (0xf4). |
| 5 | NS | Non-secure. |
| 6 | AP[1] | 1 = accessible from unprivileged accesses. GPU buffers set it; privileged-only buffers (`MSM_BO_MAP_PRIV`) clear it. |
| 7 | AP[2] | 1 = read-only (`MSM_BO_GPU_READONLY`). |
| 9:8 | SH | 3 inner shareable when the mapping is cacheable (only `MSM_BO_CACHED_COHERENT` buffers, which also get AttrIndx 1), otherwise 2 outer shareable (AttrIndx 0, non-cacheable). |
| 10 | AF | Access flag, always set. |
| 11 | nG | Not global: set on every stage-1 entry Linux writes (TTBR0 and TTBR1 alike). |
| 47:12 | output address | Physical address. |
| 54:53 | XN | Execute never (ignored by the GPU). |
| 63 | NSTable (table entries) | Non-secure table. |

TCR settings: inner and outer write-back write-allocate and inner shareable when the SMMU walk is cache-coherent; otherwise
non-cacheable and outer shareable. The GPU's SMMU is set up with `EPD0` (TTBR0 walks disabled) until the first per-process table
is installed; to use per-process tables, clear EPD0 (bit 7) and keep TTBR1 enabled (EPD1, bit 23, clear).

### 9.3 Per-process page-table switch

The CP switches TTBR0 itself, from the ring, between submits of different processes; the host never writes the SMMU registers
for this. The switch is emitted at the start of a submit only when the submitting context differs from the last context that
ran on this ring (each context has a sequence number; the ring remembers the last one; after a GPU reset it is 0 so the first
submit always switches). Full sequence (each step a packet in the ring, before the first IB of the new process):

1. A7xx and later only:
   1. `CP_WAIT_TIMESTAMP` (0x14), 4 dwords: 0 (wait for a 32-bit memory value >= the reference, signed), address of
      `memptrs.fence` low, high, reference = this submit's seqno - 1. The previous submit on the ring must be completely done.
   2. `CP_THREAD_CONTROL` = SYNC_THREADS | BOTH (0x80000003).
   3. `CP_RESET_CONTEXT_STATE` (0x1f), 1 dword = 0xf: clear on-chip timestamps (bit 0), clear the BR/BV resource table (1), clear
      the BV/BR counters (2), reset the global and local timestamps (3).
   4. `CP_THREAD_CONTROL` = SYNC_THREADS | BOTH again.
   5. `CP_EVENT_WRITE` with 1 dword: event 0x26 (`LRZ_FLUSH_INVALIDATE`; named `LRZ_CACHE_FLUSH` on A7xx).
   6. `CP_THREAD_CONTROL` = SYNC_THREADS | BR (0x80000001).
2. Unless system-wide profiling has asked to keep performance counters across contexts (`MSM_PARAM_SYSPROF`):
   1. A6xx only: `CP_SET_PROTECTED_MODE 0`.
   2. Type-4 write of 1 to `RBBM_PERFCTR_SRAM_INIT_CMD` (re-initialise the performance-counter SRAM so the next process cannot
      read the previous one's counters); on A8xx write 1 to both `RBBM_PERFCTR_SRAM_INIT_CMD` and
      `RBBM_SLICE_PERFCTR_SRAM_INIT_CMD` (per-generation documents give the offsets).
3. `CP_SMMU_TABLE_UPDATE` (opcode 0x53), 4 dwords: TTBR0 bits 31:0; bits 15:0 = TTBR0 bits 47:32 and bits 31:16 = ASID;
   CONTEXTIDR = 0 (unused with the AArch64 table format); context bank = 0. TTBR0 is the physical address of the process's level-0
   table.
4. `CP_MEM_WRITE` (0x3d), 5 dwords: address of `memptrs.ttbr0` low, high; then TTBR0 low, TTBR0 high and the context's sequence
   number (written to `memptrs.context_idr`), so a fault handler and the preemption code know which table is active.
5. A7xx and later: `CP_THREAD_CONTROL` = SYNC_THREADS | BR, so BV cannot run ahead while BR is still switching.
6. `CP_EVENT_WRITE` with 1 dword: event 0x31 (`CACHE_INVALIDATE` on A6xx; the same number is `CACHE_CLEAN` on A7xx and Linux emits
   it unchanged there), to flush UCHE data of the old address space.
7. Unless step 2 was skipped:
   1. `CP_WAIT_REG_MEM` (0x3c), 6 dwords: 0x00000003 (function "equal", poll a register), register offset of
      `RBBM_PERFCTR_SRAM_INIT_STATUS` (A8xx: the A8xx register of that name), 0, reference 1, mask 1, delay 0.
   2. A6xx only: `CP_SET_PROTECTED_MODE 1`.

The ASID Linux uses for every per-process table is 0, the same as TTBR1, so TLB entries are not tagged per process. Neither Linux
nor the vendor driver issues a TLB invalidate around the switch: both rely on `CP_SMMU_TABLE_UPDATE` itself, which a comment in
[KGSL] (`adreno_gen7_ringbuffer.c`) says both switches the table and flushes caches. Since every process shares ASID 0,
the firmware must invalidate the context's TLB as part of the packet for this to be correct; that is the documented behaviour,
not yet confirmed by an experiment ("Needs a hardware test"). Linux also flushes the whole context TLB after every unmap (9.5).

The vendor driver's form of the packet differs from Linux's ([KGSL] A5xx, A6xx and gen7 ringbuffer code): it sends 3 payload
dwords, TTBR0 low, TTBR0 high (the full 64-bit TTBR0 value, ASID in bits 63:48) and the context ID, with no context-bank dword.
The third dword ends up in the bank's CONTEXTIDR: no source states this outright, but [KGSL]'s fault handler reads CONTEXTIDR back
from the SMMU to find the faulting context and KGSL writes it directly when it skips the packet (below), so the field is not unused,
contrary to the database note. Linux's 4-dword form (CONTEXTIDR = 0, bank = 0)
works with the same firmware; a driver may use either, and the 3-dword form lets the fault handler identify the context from the
SMMU alone. When the incoming context shares the current page table, [KGSL] (gen7) skips the packet and instead writes the
context ID straight into CONTEXTIDR with a type-4 register write: the GPU's SMMU registers are visible in the GPU's own register
space from dword offset 0x28000 (`GEN7_SMMU_BASE`, [KGSL] `gen7_reg.h`), and CONTEXTIDR of the GPU's context bank 0 is at
0x28000 + (context-bank-0 byte offset / 4) + 0xd, where the context-bank-0 byte offset is the SMMU page size × 2^(NUMPAGENDXB + 1)
from the SMMU's IDR1 register. KGSL notes that, unlike TTBR0, this register needs no special sequence.

### 9.3.1 A5xx and A6xx without APRIV ([KGSL])

Linux has no per-process tables on A5xx. [KGSL] has, and switches them with the same packet: `CP_SMMU_TABLE_UPDATE` (3 dwords as
above), then, because the CP has to write the privileged scratch buffer that records the current TTBR0: `CP_WAIT_FOR_IDLE`,
`CP_WAIT_FOR_ME`, a type-4 write of 1 to `CP_CNTL` (A5xx 0x831; on A6xx chips without APRIV `CP_MISC_CNTL` 0x840) to make CP
accesses privileged, the `CP_MEM_WRITE` of TTBR0 low, high and context ID, `CP_WAIT_FOR_IDLE`, `CP_WAIT_FOR_ME`, and a write of
0 to the same register. Chips with APRIV need neither the waits nor the register writes. This confirms that the A5xx firmware
implements `CP_SMMU_TABLE_UPDATE`.

### 9.3.2 A3xx and A4xx: switching from the ring by register writes ([KGSL-8994])

Before `CP_SMMU_TABLE_UPDATE` existed, the vendor driver had the CP reprogram the SMMU context bank directly, which works because
on these SoCs the GPU SMMU's registers are also mapped into the GPU's own register space (the "AHB window"). Window base, as a
byte offset from the GPU register base: 0xa000 on SoCs with the MMU-500-based "IOMMU v2" (0x48000 on A405); on older SoCs, the
SMMU's physical address minus the GPU register block's physical address. On SMMU-500 systems the context bank of the user context
starts at the window base (context n at + n × 0x1000); on the older "IOMMU v1" SoCs the context banks start 0x8000 further in
([KGSL-8994] `kgsl_iommu.h`). Within a bank the registers have the SMMU-v2 offsets (TTBR0 0x20, TLBIALL 0x618, TLBSYNC
0x7f0, TLBSTATUS 0x7f4, bit 0 SACTIVE). Register offsets in packets are these byte offsets divided by 4. The window must be in the
protect table (5.5), and `CP_ME_INIT` protected-mode checking must allow the ring to write it (7.1, A2xx dword 15).

Sequence for SMMU-500 systems (A3xx variant; on A4xx `CP_WAIT_REG_EQ` is replaced by `CP_WAIT_REG_MEM` with function "equal",
which turns protected mode back on when it completes, so each one is followed by `CP_SET_PROTECTED_MODE 0` (10.7); and the
register writes use `CP_WIDE_REG_WRITE` 0x74 instead of `CP_REG_WR_NO_CTXT` 0x78):

1. `CP_WAIT_FOR_ME`, then `CP_INDIRECT_BUFFER_PFE` of a 2-dword NOP buffer (forces the prefetcher to drain), then
   `CP_WAIT_FOR_IDLE`; then `CP_WAIT_FOR_IDLE` and (A3xx) `CP_WAIT_FOR_ME` again.
2. Wait until `CP_WFI_PEND_CTR` equals 1 (mask 0xffffffff, poll interval 0xf).
3. Halt the VBIF: `CP_REG_RMW` of `VBIF_DDR_OUTPUT_RECOVERABLE_HALT_CTRL0` (0x3800), AND ~1, OR 1; wait until
   `..._HALT_CTRL1` (0x3801) equals 1.
4. Write TTBR0 (two writes, low then high, when the physical address may exceed 32 bits; TTBR0 keeps its other bits from the
   default table's value, the table address occupies bits 39:5).
5. Release the VBIF: `CP_REG_RMW` of 0x3800, AND ~1, OR 0; `CP_WAIT_FOR_ME`.
6. Write 1 to TLBIALL, 0 to TLBSYNC, wait until TLBSTATUS bit 0 reads 0; `CP_WAIT_FOR_ME`.
7. `CP_WAIT_FOR_IDLE` (and on A3xx `CP_WAIT_FOR_ME`), then `CP_INVALIDATE_STATE` with 0x7fff (invalidate all cached state
   base pointers).

On A4xx the whole sequence is wrapped in `CP_CNTL` = 1 / 0 (privileged CP accesses, 5.3). On older "IOMMU v1" SoCs the vendor
driver instead locks the SMMU with bit 2 (HALT) of its implementation-defined `MICRO_MMU_CTRL` register (window offset 0x2000) and
waits for bit 3 (IDLE), and makes the switch conditional on the incoming table differing from the current one with
`CP_COND_EXEC` over a flag in memory (the flag is set by `CP_COND_WRITE`, or on chips with register-to-register packets by
`CP_MEM_TO_REG` of both table IDs into `CP_SCRATCH_REG6`/`7` and a `CP_COND_REG_EXEC` compare; on those chips TTBR0 also travels
memory → scratch register → ME scratch RAM (`CP_REG_TO_SCRATCH`) → SMMU register (`CP_SCRATCH_TO_REG`), packet layouts in 10.11).
Linux does not implement any of this: it gives A3xx and A4xx a single address space (9.1).

### 9.4 Kernel buffer placement

- Ring: 32 KiB, write-combined, mapped GPU-read-only in TTBR1; on chips with APRIV it is also privileged (only privileged CP
  fetches can read it).
- `memptrs`: one 2080-byte block per ring (all rings in one buffer), GPU-writable, privileged (`MSM_BO_MAP_PRIV`) when APRIV is
  available. Layout (byte offsets): 0 rptr, 4 fence, 8 bv_rptr, 12 bv_fence, 16 stats[64] (32 bytes each: CP cycles at start
  and end, always-on counter at start and end, all 64-bit, in that order), 2064 ttbr0 (64-bit), 2072 context ID (the context
  sequence number written by the switch), 2076 perfcounter fence.
- RPTR shadow (A5xx/A6xx with `CP_WHERE_AM_I` or APRIV): one dword per ring, write-combined, privileged.
- Firmware buffers: write-combined, read-only to the GPU.
- Preemption records and the A7xx SMMU-info area: privileged.

### 9.5 TLB maintenance

After unmapping, the kernel flushes the whole TLB of the context (an invalidate-by-ASID or invalidate-all through the SMMU
registers) before the memory is reused. A per-process table that is not currently installed only needs the flush when it is
installed again, but Linux flushes on every unmap. Mapping a previously invalid entry needs no flush.

### 9.6 PRR (partially resident regions)

On SMMUs compatible with both `qcom,smmu-500` and `qcom,adreno-smmu` (except `qcom,sm8250-smmu-500`) the GFX context bank
supports a "PRR" page: one physical page whose address is written to `GFX_PRR_CFG_LADDR` (bits 31:0) and `GFX_PRR_CFG_UADDR`
(bits 63:32), enabled with ACTLR bit 5 (read-modify-write, other ACTLR bits kept). Linux allocates one zero-filled page when the
first per-process table is created, programs its address and sets the bit. A sparse ("NULL") mapping is made of ordinary 4 KiB
PTEs that all point at the PRR page; the SMMU drops writes to it, and reads return the page's contents (hence zero-filled). Linux
uses it for `MSM_VM_BIND_OP_MAP_NULL` (sparse residency); `MSM_PARAM_HAS_PRR` reports it, and a NULL map without PRR is rejected.

## 10. Command submission

### 10.1 Ring layout and pointer arithmetic

- Size N bytes, a power of two (Linux: 32 KiB = 8192 dwords). Pointers count dwords from the ring start and wrap at N/4.
- Free space in dwords = (RPTR + N/4 - 1 - WPTR) mod N/4. One dword is always left empty so that RPTR == WPTR means "empty".
- A packet may wrap around the end of the ring: the CP fetches circularly, and the writer simply continues at the ring start.
  Linux waits for space per packet (header plus payload, section 6), not per submit.
- After writing, WPTR = (current write position - ring start) mod N/4 (the modulo matters when the last packet ended exactly at
  the ring end), written as in section 6 after a full memory barrier.
- The kernel allows at most 8 submits in flight per ring (a module parameter).

### 10.2 PM4 packet headers

All headers are one dword. Payload dwords follow; the count fields below count payload dwords only.

| Type | Generations | Bits 31:28 | Layout | Total size |
|---|---|---|---|---|
| 0 | A2xx-A4xx | 0b00xx | bits 31:30 = 0; bits 29:16 = count - 1; bit 15 "same register": when set, every payload dword is written to the first register instead of to consecutive registers ([KGSL-3.4] `cp_type0_packet_for_sameregister`; [Xenia] implements the same); bits 14:0 first register. | count + 1 |
| 1 | A2xx-A4xx | 0b01xx | bits 31:30 = 1; two registers, each written with one payload dword. The sources disagree on the field positions: [KGSL-3.4] `cp_type1_packet` puts the second register from bit 12 and the first in the low bits (the form Mesa's disabled decoder also uses, bits 23:12 and 11:0), while [Xenia] decodes 11-bit fields, bits 10:0 and 21:11. They agree on the first register below 0x800 but never on a non-zero second register (bit 12 versus bit 11). They also disagree on the length: Mesa's disabled decoder and [Xenia] take two payload dwords (3 in all), [KGSL-3.4]'s IB checker steps over 2 dwords. No driver emits the packet; use type 0 instead. | 3 (Mesa, Xenia) |
| 2 | A2xx-A4xx | 0b10xx | 0x80000000 exactly: a one-dword filler. | 1 |
| 3 | A2xx-A4xx | 0b11xx | bits 31:30 = 3; bits 29:16 = count - 1; bits 15:8 opcode (bit 15 must be 0, so opcodes are below 0x80); bit 0 predicate; bits 7:1 must be 0. A predicated packet ([KGSL-3.4] `cp_predicated_type3_packet`) runs only when the bin test passes, that is when the PFP's 64-bit `BIN_SELECT` AND `BIN_MASK` (set by `CP_SET_BIN_SELECT` / `CP_SET_BIN_MASK`, A2xx tiling) is non-zero, and is skipped otherwise ([Xenia]); `CP_DEBUG.PREDICATE_DISABLE` (bit 23) presumably turns the test off (by its name; no source describes it). | count + 1 |
| 4 | A5xx and later | 0x4 | bits 31:28 = 4; bit 27 parity of the register offset; bits 25:8 first register (18 bits; bit 26 is 0); bit 7 parity of the count; bits 6:0 count (1 to 126 in Mesa, which asserts count < 0x7f; the field could hold 127). | count + 1 |
| 7 | A5xx and later | 0x7 | bits 31:28 = 7; bits 27:24 = 0; bit 23 parity of the opcode; bits 22:16 opcode; bit 15 parity of the count; bits 13:0 count (Mesa's decoder and [KGSL-gen8] both read 14 bits; bit 14 is always 0 and no source assigns it, so keep it 0). | count + 1 |

Header detection: on A5xx and later, the top nibble is 4 or 7 and both parity bits check (anything else is an error; for type 7
bits 27:24 must also be 0). On A2xx to A4xx, the top two bits give the type; a type-2 header must be exactly 0x80000000, and a
type-3 header is well formed when (header & 0x80FE) == 0.

**Parity.** The type-4 and type-7 parity bits are odd parity: the parity bit makes the total number of 1 bits in the field plus
the parity bit odd. Compute it as: fold the value to a nibble with n = v ^ (v >> 4) ^ (v >> 8) ^ ... ^ (v >> 28), keep n & 0xF,
then parity = (0x9669 >> n) & 1. It is computed over the field value: the 18-bit register offset and the count (type 4), and the
7-bit opcode and the count (type 7).

Worked examples (A5xx and later):

| Packet | Header |
|---|---|
| `CP_NOP` with 0 payload dwords | 0x70108000 |
| `CP_INDIRECT_BUFFER` (0x3f), 3 dwords | 0x70bf8003 |
| `CP_EVENT_WRITE` (0x46), 4 dwords | 0x70460004 |
| `CP_ME_INIT` (0x48), 8 dwords | 0x70c80008 |
| `CP_SMMU_TABLE_UPDATE` (0x53), 4 dwords | 0x70d30004 |
| `CP_WAIT_REG_MEM` (0x3c), 6 dwords | 0x70bc8006 |
| `CP_MEM_WRITE` (0x3d), 5 dwords | 0x703d8005 |
| `CP_REG_TO_MEM` (0x3e), 3 dwords | 0x703e8003 |
| `CP_LOAD_STATE4` (0x30), 11 dwords | 0x70b0000b |
| Type 4 write of 1 dword to register 0x885 (A6xx `CP_SCRATCH(2)`) | 0x48088501 |

Older generations: `CP_INDIRECT_BUFFER_PFD` (0x37) with 2 dwords is 0xc0013700; type 0 writing one dword to 0x57a (AXXX
`CP_SCRATCH_REG2`) is 0x0000057a; `CP_ME_INIT` with 17 dwords is 0xc0104800.

Limits: a type-4 packet writes at most 127 registers (the 7-bit count field; [KGSL-gen8] names 128 as its maximum but never
builds more than 127); split larger writes. Type-7 payloads can be up to 0x7fff dwords, though
most packets have a fixed size.

### 10.3 Opcode summary

The full list (144 entries, several numbers reused between generations) with payload links is in
[AdrenoCommandStream.Opcodes.md](AdrenoCommandStream.Opcodes.md). The packets a kernel driver needs, with their payload in
A5xx-and-later form unless noted:

| Opcode | Packet | Payload |
|---|---|---|
| 0x10 | CP_NOP | Any number of ignored dwords. |
| 0x13 | CP_WAIT_FOR_ME | None (A2xx-A4xx: one dummy dword). |
| 0x26 | CP_WAIT_FOR_IDLE | None (A2xx-A4xx: one dword, 0). |
| 0x37 | CP_INDIRECT_BUFFER_PFD | A2xx-A4xx: address, size in dwords. |
| 0x3c | CP_WAIT_REG_MEM | Function / poll source dword, 64-bit address or register, reference, mask, delay. |
| 0x3d | CP_MEM_WRITE | 64-bit address, then the dwords to write. |
| 0x3e | CP_REG_TO_MEM | Register (bits 17:0), count (29:18), 64-bit read (30), accumulate (31); 64-bit destination. |
| 0x3f | CP_INDIRECT_BUFFER (A5xx+, also named _PFE) | Address low, high, size in dwords (bits 19:0). |
| 0x46 | CP_EVENT_WRITE (A2xx-A6xx) / CP_EVENT_WRITE7 (A7xx+) | Event dword, optional address and value (10.6). |
| 0x48 | CP_ME_INIT | See 7.1. |
| 0x53 | CP_SMMU_TABLE_UPDATE | See 9.3. |
| 0x5f | CP_SET_PROTECTED_MODE | 0 or 1. |
| 0x62 | CP_WHERE_AM_I | 64-bit address that receives RPTR. |
| 0x65 | CP_SET_MARKER | Render mode or IFPC mode (11.2). |
| 0x66 | CP_SET_SECURE_MODE | 0 or 1. |
| 0x14 | CP_WAIT_TIMESTAMP (A7xx+) | Wait until a memory value reaches a reference. |
| 0x17 | CP_THREAD_CONTROL (A7xx+) | Thread select and sync (10.9). |
| 0x1f | CP_RESET_CONTEXT_STATE (A7xx+) | Reset bits. |
| 0x6b | CP_CONTEXT_SWITCH_YIELD (A5xx+) | Preemption point (4 dwords: optional 64-bit address, value, interrupt flag). |

(The A7xx opcode numbers 0x14, 0x17 and 0x1f are reused from older packets; check the companion before using them on other
generations.)

### 10.4 Indirect buffers

- The ring calls an IB1 with `CP_INDIRECT_BUFFER` (A5xx and later: low address, high address, size; the size field is 20 bits, so
  one IB holds at most 1M - 1 dwords) or, on A2xx to A4xx, `CP_INDIRECT_BUFFER_PFD` (address, size). The kernel puts an IB call
  in the ring for each user command buffer.
- An IB1 calls an IB2 the same way. An IB2 cannot call further IBs (the CP has two IB levels).
- `CP_INDIRECT_BUFFER_CHAIN` (0x57, A5xx and later per the database) jumps to another buffer at the same level instead of
  calling it; it must be the last packet of its buffer and is not allowed in draw-state groups. User space uses it to link
  command-buffer pieces without nesting.
- An IB's size must cover whole packets. Mesa, Linux and KGSL all build IBs that end on a packet boundary, and the KGSL command
  parsers treat a packet running past the end of its buffer as malformed; what the CP does with such a packet is not documented
  ("Needs a hardware test").
- IB addresses must be dword aligned. The kernel requires user command buffers to be a non-zero multiple of 4 bytes.
- `CP_COND_INDIRECT_BUFFER_PFE` calls an IB only when a memory flag is set (see the Packets companion).

### 10.5 Fences and the kernel ring sequence

Each ring has a 32-bit sequence number. Each submit gets the next value; completion is detected by comparing the value the GPU
wrote to `memptrs.fence` with it using wrapping arithmetic: a is before b when (int32)(a - b) < 0.

A2xx to A4xx kernel sequence per submit (type 0/3):

1. For each command buffer: `CP_INDIRECT_BUFFER_PFD` address, size; then a type-2 NOP (A3xx/A4xx). Skip "IB target" buffers
   (they are IB2s referenced from another buffer) and skip "context restore" buffers when the same context ran last.
2. Type 0: write the seqno to `CP_SCRATCH_REG2`.
3. A3xx: `CP_EVENT_WRITE HLSQ_FLUSH` so lazy shader-state loads finish.
4. `CP_WAIT_FOR_IDLE` with payload 0.
5. `CP_EVENT_WRITE` with 3 payload dwords: `CACHE_FLUSH_TS` (event 4) with bit 31 set to raise the ring interrupt; the address of
   `memptrs.fence`; the seqno.
6. Flush (write WPTR).

A5xx sequence (type 4/7), emitted for every submit whether or not more than one ring exists:

1. `CP_PREEMPT_ENABLE_GLOBAL` 2; `CP_SET_PROTECTED_MODE 0`; type-4 write of this ring's preemption record address to
   `CP_CONTEXT_SWITCH_SAVE_ADDR` (0x83e, 64-bit); `CP_SET_PROTECTED_MODE 1`; `CP_PREEMPT_ENABLE_LOCAL 0` (no preemption inside the
   IBs); `CP_YIELD_ENABLE 2`.
2. One `CP_INDIRECT_BUFFER_PFE` (address low, high, size) per command buffer, with the same skipping rules as above, and a
   `CP_WHERE_AM_I` after every 32 IBs when the firmware supports it.
3. `CP_SET_RENDER_MODE` with five zero dwords (back to direct rendering, so the yield below is allowed), then
   `CP_YIELD_ENABLE 1`.
4. Type-4 write of the seqno to `CP_SCRATCH(2)`.
5. `CP_EVENT_WRITE` with 4 payload dwords: `CACHE_FLUSH_TS` | IRQ (bit 31); `memptrs.fence` low and high; seqno.
6. `CP_CONTEXT_SWITCH_YIELD` with dwords 0, 0 (no address), 1 (write disabled), 1 (bit 0: raise an interrupt when a preemption
   completes): a preemption point after the submit.
7. Flush (no `CP_WHERE_AM_I` right after a yield), then check whether a higher-priority ring should preempt this one.

With the debug-only "submit in ring buffer" option a privileged submit copies the command dwords straight into the ring instead of
calling them as an IB (A5xx only).

A6xx sequence:

1. Page-table switch (9.3) if the process differs from the last one on this ring.
2. `CP_REG_TO_MEM` with count 2 and 64-bit read of `RBBM_PERFCTR_CP(0)` to the stats slot (index = seqno mod 64)
   `cpcycles_start`, and the same for `CP_ALWAYS_ON_CONTEXT` to `alwayson_start`.
3. `CP_EVENT_WRITE PC_CCU_INVALIDATE_DEPTH` (0x18) and `PC_CCU_INVALIDATE_COLOR` (0x19).
4. One `CP_INDIRECT_BUFFER` per command buffer (same skipping rules as above). After every 32 IBs, a `CP_WHERE_AM_I` to the RPTR
   shadow if the firmware lacks APRIV, so that the host's view of free space is not too stale.
5. The end-of-submit stats (`cpcycles_end`, `alwayson_end`).
6. Type 4 write of the seqno to `CP_SCRATCH(2)`.
7. `CP_EVENT_WRITE` with 4 payload dwords: `CACHE_FLUSH_TS` | IRQ (bit 31); `memptrs.fence` low and high; seqno.
8. Flush. When the firmware supports `CP_WHERE_AM_I` and the chip has no APRIV, every flush first appends a `CP_WHERE_AM_I` to the
   ring's RPTR shadow.

A7xx and A8xx sequence (BR and BV threads):

1. `CP_THREAD_CONTROL` = SYNC_THREADS | BR (0x80000001).
2. Page-table switch (9.3) if the context differs from the last one on this ring.
3. When more than one ring exists: `CP_SET_PSEUDO_REG` with 12 payload dwords, four entries of (pseudo-register id, value low,
   value high): SMMU_INFO (id 0) = 0 (the kernel writes the SMMU-info record itself, so the CP need not save it);
   NON_SECURE_SAVE_ADDR (id 1) = this ring's preemption record; NON_PRIV_SAVE_ADDR (id 3) = 0 (apparently unused by the firmware);
   COUNTER (id 4) = 0 (disabled). Then `CP_SET_AMBLE` (3 dwords: address low, high; size in dwords | type KMD (3) << 20)
   pointing at the kernel postamble, an 11-dword buffer that re-initialises the performance-counter SRAM: `CP_REG_RMW` of
   `RBBM_PERFCTR_SRAM_INIT_CMD` (mask 0, OR 1), then `CP_WAIT_REG_MEM` (register poll, equal) for `RBBM_PERFCTR_SRAM_INIT_STATUS`
   bit 0. When system profiling is turned on, its first header is replaced by a `CP_NOP` covering all 11 dwords.
4. Start stats: `CP_REG_TO_MEM` of `RBBM_PERFCTR_CP(0)` to `cpcycles_start` and of `CP_ALWAYS_ON_CONTEXT` to `alwayson_start`
   (A8xx uses its own register offsets).
5. `CP_THREAD_CONTROL` = BOTH (3, no sync).
6. `CP_SET_MARKER` 0x101 (IFPC forbidden while the submit runs).
7. If the submit queue was created with `MSM_SUBMITQUEUE_ALLOW_PREEMPT`: `CP_SET_MARKER` 0x00d (IB1 list start), which lets the CP
   preempt between and inside the IBs that follow.
8. One `CP_INDIRECT_BUFFER` per command buffer (same skipping rules; no `CP_WHERE_AM_I`, the hardware shadow is used).
9. If `ALLOW_PREEMPT`: `CP_SET_MARKER` 0x00e (IB1 list end).
10. End stats (`cpcycles_end`, `alwayson_end`).
11. Type-4 write of the seqno to `CP_SCRATCH(2)` (A8xx: `CP_SCRATCH_GLOBAL(2)`).
12. `CP_THREAD_CONTROL` = BR; `CP_EVENT_WRITE` `PC_CCU_INVALIDATE_DEPTH` (0x18) and `PC_CCU_INVALIDATE_COLOR` (0x19).
13. `CP_THREAD_CONTROL` = BV; `CP_EVENT_WRITE7` with 4 payload dwords: event 0x31 (`CACHE_CLEAN`) | WRITE_ENABLED (bit 27),
    `memptrs.bv_fence` low and high, seqno.
14. `CP_THREAD_CONTROL` = BR; `CP_WAIT_TIMESTAMP` with 4 dwords: 0, `memptrs.bv_fence` low, high, seqno (BR waits until BV has
    finished this submit).
15. `CP_EVENT_WRITE7` with 4 payload dwords: 0x31 | WRITE_ENABLED | IRQ (bit 31), `memptrs.fence` low and high, seqno.
16. `CP_THREAD_CONTROL` = BOTH; `CP_SET_MARKER` 0x100 (IFPC allowed again).
17. When more than one ring exists: `CP_CONTEXT_SWITCH_YIELD` with dwords 0, 0, 1, 0 (no address, write disabled, no
    interrupt): a preemption point.
18. Flush (fenced WPTR write, section 6), then check whether a higher-priority ring should preempt this one.

The fence interrupt arrives through the RBBM "CACHE_FLUSH_TS" (A3xx-A6xx) or equivalent bit; on it, read `memptrs.fence` and
retire every submit up to that value.

### 10.6 Event writes

`CP_EVENT_WRITE` (A2xx to A6xx): dword 0 bits 7:0 the event number (`vgt_event_type`), bit 30 write a 64-bit timestamp instead of
the value (A5xx and later; no source uses or describes bit 30 on A2xx to A4xx, so do not set it there), bit 31 raise the CP
interrupt when done; for events that write ("_TS" events),
dwords 1-2 (A5xx+) or 1 (older) the address, dword 3 the value. Events without a write have only dword 0.

`CP_EVENT_WRITE7` (A7xx and later): dword 0 bits 7:0 the event; bit 12 write sample count, bit 13 sample-count end offset, bit
14 write accumulated sample-count difference; bit 16 increment the BV counter, bit 17 increment the BR counter; bit 18 clear the
render resource, bit 19 clear the LRZ resource; bits 22:20 the source (0 32-bit user value, 1 64-bit user value, 2 timestamp
sum, 3 always-on counter, 4 register contents); bit 24 the destination (0 memory, 1 on-chip); bit 27 write enabled; bit 31 IRQ.
Then the 64-bit address (or on-chip address) and up to two payload dwords. Note that event 0x31 is `CACHE_INVALIDATE` on A6xx
but `CACHE_CLEAN` on A7xx.

The events a driver uses most: 4 `CACHE_FLUSH_TS`, 6 `CACHE_FLUSH` (A2xx-A4xx), 7 `HLSQ_FLUSH`, 0x16 `RB_DONE_TS`, 0x18/0x19
CCU invalidate depth/colour, 0x26 LRZ flush, 0x31 `CACHE_INVALIDATE` (A6xx) / `CACHE_CLEAN` (A7xx), 0x32 `CACHE_FLUSH7`, 0x33
`CACHE_INVALIDATE7`. The full table, with generation limits, is in the Opcodes companion.

### 10.7 Waiting and conditional execution

- `CP_WAIT_REG_MEM`: dword 0 bits 2:0 compare function (`cp_cond_function`: always, less, less-equal, equal, not-equal,
  greater-equal, greater), bit 3 signed, bits 5:4 poll source (register, memory, scratch, on-chip memory), bit 8 write memory;
  then the address (or register in the low dword), reference, mask, and the delay in cycles between polls. The CP compares
  (value & mask) with the reference.
- A2xx to A4xx `CP_WAIT_REG_MEM` (5 dwords): function and memory-space dword (bits 2:0 function, 3 = equal; bit 4 poll memory
  instead of a register, so 0x13 polls memory for equality), register offset or 32-bit address, reference, mask, poll interval.
  The packet turns protected mode back on when it completes (as does `CP_TEST_TWO_MEMS`), so a ring sequence that runs with
  protection off must follow it with `CP_SET_PROTECTED_MODE 0`. [KGSL-8994] does so after every one it emits, in the older
  IOMMU paths (`kgsl_iommu.c` CPU/GPU lock, `adreno_add_read_cmds`) and in the A4xx switch (`adreno_wait_reg_mem`).
- `CP_WAIT_REG_EQ` (0x52, A2xx to A4xx, 4 dwords): register, value, mask, poll interval; waits until (register & mask) equals
  the value ([KGSL-8994]). `CP_WAIT_REG_GTE` (0x53 on these generations) has the same layout with "greater or equal" by its name.
- `CP_WAIT_TIMESTAMP` (A7xx+), `CP_WAIT_MEM_GTE` (A6xx), `CP_WAIT_TWO_REGS` (A6xx): narrower forms.
- `CP_COND_EXEC`: run the next N dwords if a boolean in memory is non-zero and a timestamp condition holds.
- `CP_COND_REG_EXEC`: run the next N dwords if a predicate bit (set by `CP_REG_TEST`), a register comparison, the render mode
  (binning / GMEM / sysmem bits, A6xx+) or the CP thread (BV / BR / LPAC, A7xx+) matches. The mode is in dword 0 bits 31:28.
- `CP_COND_WRITE` / `CP_COND_WRITE5`: compare and conditionally write a value to memory.
- `CP_DRAW_PRED_ENABLE_GLOBAL` / `_LOCAL` and `CP_SET_DRAW_PREDICATE`: predicate draws on a memory value (conditional rendering).

### 10.8 Register and memory packets

`CP_REG_RMW` (read-modify-write), `CP_REG_TO_MEM` (and the `_OFFSET_REG` / `_OFFSET_MEM` forms), `CP_MEM_TO_REG`, `CP_MEM_TO_MEM`
(sums of up to several sources with optional negation), `CP_MEMCPY`, `CP_MEM_WRITE`, `CP_SCRATCH_WRITE`, `CP_REG_TO_SCRATCH` and
`CP_SCRATCH_TO_REG` (CP-internal scratch RAM), `CP_CONTEXT_REG_BUNCH` and `CP_NON_CONTEXT_REG_BUNCH` (lists of register/value
pairs). Exact payloads are in the Packets companion.

### 10.9 BR, BV and LPAC threads (A7xx and later)

`CP_THREAD_CONTROL` dword: bits 1:0 the thread that executes the following packets (1 BR, 2 BV, 3 both), bit 27 disable
concurrent binning, bit 31 synchronise the threads first (both wait until the other has reached this point). Packets in the ring
outside a thread selection run on both threads. The BV thread runs ahead through the binning passes; the BR thread renders. The
two keep separate RPTRs (and shadows) and separate fences in `memptrs`; the kernel considers a submit complete only when the BR
fence passes. `CP_RESOURCE_LIST`, `CP_BV_BR_COUNT_OPS` and the BV/BR counter bits of `CP_EVENT_WRITE7` let user space make one
thread wait for a resource the other produces. Packets can be limited to a thread with `CP_COND_REG_EXEC` in THREAD_MODE.

### 10.10 Preemption (A5xx and later)

With more than one ring the kernel can preempt a lower-priority ring at `CP_CONTEXT_SWITCH_YIELD` points (and, on A6xx and later,
at the firmware's own preemption points within IBs). The CP saves its state to a per-ring record and restores it later:

- A5xx record: magic 0x27C4BAFC, then info, data, cntl, RPTR, WPTR (32-bit each), then the 64-bit RPTR shadow address, ring base
  and counter address. Record size 64 KiB, followed by a counter area of 16 dwords.
- A6xx/A7xx/A8xx record: magic 0xAE399D6E, then info, errno, data, cntl, RPTR, WPTR, pad (32-bit each), then the 64-bit RPTR
  shadow address, ring base, counter address and BV RPTR shadow address. Linux enables 4 rings by default only on chips flagged
  for preemption (every A7xx and A8xx entry); its A6xx submit sequence has no preemption points. The record
  size depends on the chip (the per-chip `preempt_record_size`; 4192 KiB when the chip table gives none):

  | Chip ID | Record (KiB) |
  |---|---|
  | 0x07030001 (A730) | 2860 |
  | 0x43020100 | 1536 |
  | 0x43050a01, 0x43050c01, 0x43030c00 | 4192 |
  | 0x43051401 | 3572 |
  | 0x44050001 | 13536 |
  | 0x44070001 | 23088 |
  | 0x44050a01, 0x44051401 | 19708 |
  | 0x44010000 | 4558 |
  | 0x44060000 | 17712 |
  | 0x44041400 | 13564 |

  Each record is followed by a 16-dword (64-byte) counter area.
- A7xx/A8xx SMMU-info block (4 KiB per ring, privileged): magic 0x241350d5, pad, 64-bit TTBR0, ASID, context ID, context bank.
  The kernel fills it (initially with the global table, ASID 0xdecafbad, context ID 0; before each preemption with the ring's
  current TTBR0 and context sequence number from `memptrs`) and writes its address to `CP_CONTEXT_SWITCH_SMMU_INFO` when it
  triggers a preemption to that ring (0 at init). The CP reads it on restore to reinstate the right page table. The
  `SMMU_INFO` pseudo register is left 0 so the CP does not save the block itself.

The trigger registers, the save-address pseudo registers and the restore sequence differ per generation; see the A5xx, A6xx and
A7xx documents.

### 10.11 Packets known from the vendor driver

Payloads that the PM4 database leaves empty but Qualcomm's KGSL builds (A2xx to A4xx are type 3, 32-bit addresses):

| Opcode | Packet | Payload | Source |
|---|---|---|---|
| 0x6f | CP_BOOTSTRAP_UCODE | PFP count, PFP address, PM4 count, PM4 address, then the PFP and PM4 microcode dwords (8.2.1). | [KGSL-3.4] |
| 0x78 | CP_REG_WR_NO_CTXT | Register offset, value: a register write that bypasses the context-register state tracking (used for SMMU registers in the GPU window). | [KGSL-8994] |
| 0x74 | CP_WIDE_REG_WRITE (A4xx) | Register offset, value: a write to a register whose offset does not fit the 15-bit type-0 field. | [KGSL-8994] |
| 0x42 | CP_MEM_TO_REG (A3xx/A4xx) | Dword 0: count in bits 31:16 (1 or 2 registers), register offset in the low bits; dword 1: source address. | [KGSL-8994] |
| 0x4a | CP_REG_TO_SCRATCH (A3xx/A4xx) | One dword: count in bits 31:24, CP scratch-RAM index in bits 23:16, register offset in the low bits. | [KGSL-8994] |
| 0x4d | CP_SCRATCH_TO_REG (A3xx/A4xx) | One dword, same layout: copies count scratch-RAM entries starting at the index to the register(s). | [KGSL-8994] |
| 0x44 | CP_COND_EXEC (A3xx/A4xx) | Flag address, second address (KGSL passes the flag address twice), reference value, dword count of the packets to run if the flag equals the reference. | [KGSL-8994] |
| 0x45 | CP_COND_WRITE (A3xx/A4xx) | Function dword (bits 2:0 function, 3 = equal; bit 4 poll memory; bit 8 write to memory), poll address, reference, mask, write address, write value. | [KGSL-8994] |
| 0x47 | CP_COND_REG_EXEC (A3xx/A4xx) | Mode 2 (REG_COMPARE) in bits 31:28 with the first register in the low bits, the second register, the dword count to run when the two registers are equal. | [KGSL-8994] |
| 0x3b | CP_INVALIDATE_STATE | One dword mask of state base pointers to invalidate; 0x7fff invalidates all. A2xx: 0x100 the vertex-shader and 0x200 the pixel-shader code address and size ([KGSL-3.4] sends 0x300 and 0x3f00 around shader repartitioning). | [KGSL-8994], [KGSL-3.4] |
| 0x71 | CP_TEST_TWO_MEMS | Three dwords: address A, address B, value. Used by [KGSL-8994] (IOMMU-v0 SoCs) as the wait step of a Peterson-style CPU/GPU lock over flag A and turn word B; like `CP_WAIT_REG_MEM` it turns protected mode back on, so it is followed by `CP_SET_PROTECTED_MODE 0`. The exact test (which comparison of which word ends the wait) is not described. | [KGSL-8994] `kgsl_iommu.c` |
| 0x5e | CP_CONTEXT_UPDATE (A2xx/A3xx) | One dword, 0. [KGSL-3.4] sends it after register writes so that the hardware context holds the written values before they are read back (context save) or used. | [KGSL-3.4] `adreno_a2xx.c`, `adreno_a3xx.c` |
| 0x1e | CP_PREEMPT_TOKEN | A preemption point (the database lists the opcode for A5xx only); bit 24 of its payload requests an interrupt when a preemption happens there. No payload layout beyond that bit is given and no driver emits it. | [KGSL] `adreno_pm4types.h` |
| 0x11 | CP_RECORD_PFP_TIMESTAMP | Records the time at which the PFP processes the packet; no payload layout given and no driver emits it. | [KGSL-8994] |

Packets that Mesa itself emits but the database leaves without a payload description (A7xx and later):

| Opcode | Packet | Payload and use |
|---|---|---|
| 0x3a | CP_CCHE_INVALIDATE (A7xx+) | No payload. Invalidates the CCHE cache introduced with A740. Turnip notes that it is executed like a plain register write, so it must be preceded by `CP_WAIT_FOR_IDLE` to take effect at the right point; a UCHE invalidate (`CACHE_INVALIDATE` event) appears to invalidate CCHE as well, so Turnip skips it then. The A8xx Gallium driver uses it in place of the `LRZ_INVALIDATE` event in its cache-invalidate sequence. |
| 0x59 | CP_BARRIER (A8xx) | One dword, value 1 (the only value used). Both Mesa drivers emit it right after `CP_WAIT_FOR_IDLE` before reading or resetting performance counters on A8xx; what the value selects is not described. |
| 0x6c | CP_SCOPE_CNTL (A7xx+) | One dword (Packets companion). Turnip writes DISABLE_PREEMPTION = 1 with SCOPE = INTERRUPTS (0) at the start of a performance query and DISABLE_PREEMPTION = 0 with the same scope at its end, so that no preemption happens between: the bit holds off preemption until it is cleared. Other scopes are not known. |

`CP_SET_STATE` (described in the database only as fetching state sub-blocks and starting shader code DMAs) is emitted by no
driver; its payload remains unknown (section 19).

## 11. Rendering and compute state

The register state itself is generation-specific (per-generation documents). The CP features that organise it are common.

### 11.1 Draw-state groups (CP_SET_DRAW_STATE, A4xx and later)

`CP_SET_DRAW_STATE` (0x43) registers up to 32 groups of state packets (each an IB of type-4/7 packets) that the CP executes
lazily, just before the next draw (or immediately). Each group is 3 dwords on A5xx and later, 2 on A4xx:

| Dword | Bits | Field | Meaning |
|---|---|---|---|
| 0 | 15:0 | COUNT | Size of the group's IB in dwords (0 with DISABLE). |
| 0 | 16 | DIRTY | Force the group to run. The firmware skips a group whose new entry equals the one it ran at the previous draw (same ID and contents); with DIRTY set it runs the IB again anyway. Turnip sets it for groups whose IB memory may have changed behind the same address (descriptor-set loads, the shader groups whose `CP_LOAD_STATE` another group invalidates, and groups the GPU patches) and notes that Qualcomm's GLES driver does the same. |
| 0 | 17 | DISABLE | Remove this group. |
| 0 | 18 | DISABLE_ALL_GROUPS | Remove all groups (used once at the start of a command buffer). |
| 0 | 19 | LOAD_IMMED | A5xx: execute now instead of at the next draw. |
| 0 | 20 | BINNING | A6xx+: run in the binning pass. |
| 0 | 21 | GMEM | A6xx+: run when rendering tiles to GMEM. |
| 0 | 22 | SYSMEM | A6xx+: run when rendering directly to memory. |
| 0 | 28:24; 29:24 on A750-class and A8xx | GROUP_ID | Slot number. A new group with the same ID replaces the old one. 32 slots (0-31) up to A740; 64 slots (0-63) on the chips Mesa marks with `max_draw_states = 64`: A750 (0x43051401), A753 (0x43051701) and every A8xx entry. Turnip relies on the wider field: it uses its extra autotune group (an ID past its regular ones) only when `max_draw_states` is larger than that ID. |
| 1-2 | | ADDR | IB address (A4xx: one dword). |

The A6xx and later CP decides which groups to run from the current render mode set by `CP_SET_MARKER` (11.2): in a binning pass
only groups with BINNING, in a tile pass only GMEM, in direct rendering only SYSMEM. `CP_SET_MODE 1` appears to make the CP run
the pending groups whose bits intersect 0x6 (GMEM or SYSMEM) immediately, without waiting for a draw (a register database note only; no
specification or vendor source confirms it, see Open gaps). `CP_SET_DRAW_STATE_ENABLE_MASK` (opcode 0x18, A5xx in the database) holds a
mask of group bits, all ones after `CP_ME_INIT`. At a draw: if any pending group is enabled by the mask, the enabled pending
groups run and every pending group is cleared, the masked-out ones included; if no enabled group is pending, masked-out groups
stay pending for a later draw. Group IBs may not use `CP_INDIRECT_BUFFER_CHAIN`, and may not call further IBs.

### 11.2 Render mode markers (A6xx and later)

`CP_SET_MARKER` (0x65) dword: bit 8 selects the meaning. With bit 8 clear, bits 3:0 (A6xx/A7xx; 6:0 on A8xx) are the render mode
and bit 4 (bit 7 on A8xx) says the pass uses GMEM:

| Value | Mode |
|---|---|
| 1 | Direct render (sysmem) |
| 2 | Bin visibility (binning pass) |
| 3 | Bin direct |
| 4 | Bin render start (start of a tile) |
| 5 | Bin end of draws |
| 6 | Bin resolve |
| 7 | Bin render end |
| 8 | Compute |
| 12 | 2D blit/scale |
| 13 | IB1 list start (kernel, preemption) |
| 14 | IB1 list end |
| 15 | A7xx bin visibility end |
| 32 to 36 | A8xx depth pass start/end, set render target, partial GMEM on/off |

With bit 8 set, bit 0 is the IFPC mode: 0 allow IFPC, 1 forbid it. Thus 0x101 disables and 0x100 enables IFPC. A7xx adds bits 9 to
11 for ray-tracing workarounds (see the Packets companion).

### 11.3 Binning and visibility streams

Tiled rendering on Adreno runs a cheap "binning" pass over the geometry first. The visibility stream compressor (VSC) writes, for
each VSC pipe (a group of up to 32 tiles), a stream saying which draws and primitives touch each tile. The rendering pass then
draws every tile, and the CP skips draws (and whole IB2s) that the stream marks invisible for that tile.

A6xx flow (as Mesa drives it; register details in the A6xx document):

1. Allocate the streams: one buffer of draw streams (pipe count × draw pitch, followed by one 4-byte size dword per pipe, the
   "VSC size" area) and one buffer of primitive streams (pipe count × primitive pitch). Mesa starts with pitches of 0x440 and
   0x1040 bytes; when it can estimate the stream sizes from the draws it pre-sizes them, rounded up to 0x4000. The VSC limit
   registers get pitch - 64.
2. Binning pass: `CP_SET_MARKER` mode 2 (bin visibility); `CP_SET_VISIBILITY_OVERRIDE 1`; `CP_SET_MODE 1`; `CP_WAIT_FOR_IDLE`;
   `VFD_RENDER_MODE` = binning pass; the VSC pipe registers; event `VSC_BINNING_START` (0x2c); the draws (their draw-state groups
   with BINNING); `CP_SET_DRAW_STATE` with DISABLE_ALL_GROUPS; event `VSC_BINNING_END` (0x2d); then a cache flush,
   `CP_WAIT_FOR_IDLE` and `CP_WAIT_FOR_ME`, so the streams and the VSC size registers are final before the CP reads them.
3. Overflow check: for each pipe i, two `CP_COND_WRITE5` packets (8 payload dwords each), function "write if greater or equal"
   polling the registers `VSC_PIPE_DATA_DRAW_SIZE(i)` and `VSC_PIPE_DATA_PRIM_SIZE(i)` with mask 0xffffffff against the
   reference pitch - 64; when it holds, the CP writes 1 + draw pitch (draw-stream overflow) or 3 + primitive pitch
   (primitive-stream overflow) to a memory word. Then `CP_WAIT_MEM_WRITES`, `CP_SET_VISIBILITY_OVERRIDE 0`, `CP_SET_MODE 0` and on
   A7xx `CP_SET_MARKER` mode 15 (bin visibility end). After the batch, the driver reads the word: bits 1:0 say which stream
   overflowed, the rest is the pitch in use when it happened; if that is smaller than the current pitch the overflow is stale
   (already handled), otherwise the pitch is doubled for later batches. What the hardware does with the truncated stream of the
   overflowing batch itself is in no source (Open gaps); Mesa does not rely on it being usable.
4. Start of the tile loop: `CP_SKIP_IB2_ENABLE_GLOBAL 0`, `CP_SKIP_IB2_ENABLE_LOCAL 1`.
5. For each tile: `CP_SET_MARKER` mode 4 with the GMEM bit (bin render start); tile registers; `CP_WAIT_FOR_ME`; `CP_SET_MODE 0`;
   `CP_SET_BIN_DATA5` (7 payload dwords; dword 0: bits 15:0 VSC mask (0 is read as 1, A7xx only per the database), bits 21:16
   VSC size = number of tiles in the pipe, bits 26:22 index of the tile within the pipe, bit 28 absolute-mask mode (A7xx); then
   the 64-bit addresses of the pipe's draw stream, of its size dword and of its primitive stream);
   `CP_SET_VISIBILITY_OVERRIDE 0`; `CP_SKIP_IB2_ENABLE_GLOBAL 1`; `CP_SET_MODE 0`; the draws. At the end of the tile:
   `CP_SET_MARKER` mode 5 (end of draws), `CP_SET_DRAW_STATE` DISABLE_ALL_GROUPS, `CP_SKIP_IB2_ENABLE_LOCAL 0`, marker mode 6
   (resolve), the GMEM stores, marker mode 7 (render end).
6. Without a binning pass (or when binning is not useful), render tiles with `CP_SET_VISIBILITY_OVERRIDE 1` so the stream is
   ignored.

In absolute-mask mode (bit 28 of dword 0, A7xx) dword 1 is a 32-bit VSC mask and the addresses move one dword later; A7xx also
appends two more 64-bit addresses whose meaning is unknown (Packets companion). `CP_SET_BIN_DATA5_OFFSET` gives offsets instead
of addresses: on A6xx from the base addresses in the `VSC_PIPE_DATA_DRAW_BASE`, `VSC_SIZE_BASE` and `VSC_PIPE_DATA_PRIM_BASE`
registers, on A7xx from the pseudo registers 8, 9 and 10 of `CP_SET_PSEUDO_REG` (the register copies do not work with concurrent
binning, since BV writes one set of streams while BR reads another). A2xx to A4xx use `CP_SET_BIN_DATA` (address and size
address) and A2xx `CP_SET_BIN_MASK` / `CP_SET_BIN_SELECT`. A650 and later can run the tile loop in firmware with `CP_START_BIN`
(bin count, prefix IB address and size, body size) followed by the body and `CP_END_BIN`.

IB2 skipping: draws in an IB2 are skipped for a tile only when both `CP_SKIP_IB2_ENABLE_GLOBAL` and `CP_SKIP_IB2_ENABLE_LOCAL`
are 1 (register database note), which is why Mesa sets LOCAL once per batch, sets GLOBAL per tile after `CP_SET_BIN_DATA5`, and
clears LOCAL before the tile's stores. The binary format of the streams is not documented (Open gaps).

For preemption during binning, the A6xx and later CP saves the `VSC_CHANNEL_VISIBILITY(0..31)` registers with `CP_REG_TO_MEM`.

### 11.4 Draws and dispatches

Draw packets: `CP_DRAW_INDX` (A2xx/A3xx), `CP_DRAW_INDX_OFFSET` (A4xx+), `CP_DRAW_INDIRECT`, `CP_DRAW_INDX_INDIRECT`,
`CP_DRAW_INDIRECT_MULTI` (A6xx+), `CP_DRAW_AUTO`, `CP_FIXED_STRIDE_DRAW_TABLE` (A7xx+). Their first dword is the draw initiator
(primitive type, index source, visibility cull mode, index size, tessellation mode, and so on; see the `pc_di_*` enums in the
Opcodes companion and the draw-initiator bitset in the Packets companion). Compute: `CP_EXEC_CS` (group counts) and
`CP_EXEC_CS_INDIRECT`; A2xx-A4xx use `CP_RUN_OPENCL`.

Shader code and constants: `CP_LOAD_STATE` (A3xx), `CP_LOAD_STATE4` (A4xx/A5xx), `CP_LOAD_STATE6` / `_GEOM` / `_FRAG` (A6xx+). Each
names a destination state block, a state type (shader code, constants, UBO, SSBO or texture descriptors), a source (inline in the
packet or from memory) and an offset and count. The state-block enums are in the Packets companion; the instruction set is in
[Ir3ShaderIsa.md](Ir3ShaderIsa.md).

### 11.5 Preamble and postamble (A6xx and later)

`CP_SET_AMBLE` registers an IB (dwords 0-1 address, dword 2: size in dwords bits 19:0, type bits 21:20) that the CP runs on its
own during preemption, for state the context switch does not save itself. Trigger points, as the PM4 database documents them
([KGSL-gen8] describes the packet the same way, as naming command streams the CP runs around its own state restore during
preemption):

| Type | Name | Runs |
|---|---|---|
| 0 | Preamble | Always, when the CP switches back to the context. |
| 1 | Bin preamble | When switching back to a context that was preempted at a `CP_SET_MARKER` bin-render-end point with "skip save/restore" set; it must restore the static registers that such a preemption does not save. On BV it also runs at every `CP_THREAD_CONTROL` that synchronises the threads, explicitly (SYNC_THREADS) or implicitly (a change of CONCURRENT_BIN_DISABLE from the previous thread control), since that triggers a skip-save/restore preemption on BV. |
| 2 | Postamble | When switching away from the context, except for switches caused by `CP_CONTEXT_SWITCH_YIELD`. |
| 3 | Kernel postamble | Like type 2, but only the ring (kernel) may set it and it runs with protected mode off (the kernel's use is in 10.5). |

User space (Turnip) uses types 0 to 2 to restore its state after preemption.

## 12. Display

Not applicable: the CP does not drive the display. See [DisplayMdpDpu.md](DisplayMdpDpu.md).

## 13. Video and other engines

No video engine is fed by the CP. Some A8xx chips have an AQE (with its own firmware, `gen80x00_aqe.fw`, loaded like the SQE
through `CP_AQE_INSTR_BASE_0`) that the SQE forwards packets to with `CP_SEND_ME_TO_AQE` (opcode 0x7a, listed for A7xx and later
in the database; Linux loads an AQE image only on A8xx); it handles ray-tracing and mesh-shader dispatch. The
forwarded operation numbers known from the register database are: 1 and 2 trace rays, 3 and 4 indirect trace rays, 5 dispatch
mesh, 7 dispatch mesh indirect (the packet layout is in the Packets companion). `MSM_PARAM_AQE` tells user space whether it is
present.

What the vendor driver adds ([KGSL-gen8]):

- There are two AQE instances, both running the same image: AQE0 is the BV pipe's coprocessor and AQE1 the LPAC pipe's. Load the
  image (header dword removed, as for the SQE) once and write its address to `CP_AQE_INSTR_BASE_0`, and also to
  `CP_AQE_INSTR_BASE_1` when LPAC is enabled. A8xx: 0x818 and 0x81a (64-bit). The AQE also exists on A750-class chips (gen7_9_x,
  image `gen70900_aqe.fw`, present in linux-firmware), at A7xx offsets 0xb70 and 0xb72 (64-bit), where KGSL also writes bit 0 of
  `CP_AQE_APRIV_CNTL` (0xb78) to make AQE instruction fetches privileged. Mainline Linux loads an AQE image only on A8xx.
- The preemption record has an AQE part (16 KiB by default on A8xx; per chip from the SQE image's table, 8.2.2).
- In KGSL's hardware-scheduling mode the GMU firmware owns the rings; KGSL gives it an "AQE buffer", scratch memory the AQE uses
  to switch between LPAC and graphics work. Its size and layout are not given.

LPAC ring ([KGSL-gen8], [KGSL]): the vendor driver uses the LPAC pipe only in hardware-scheduling mode, where the GMU programs and
feeds the LPAC ring; the host only reads `CP_LPAC_RB_RPTR` / `_WPTR` for diagnostics. LPAC accesses go through their own SMMU
context bank: KGSL maps every kernel buffer into both banks, asks the secure world to set the LPAC bank's aperture (an SCM call
with the bank number), handles LPAC faults separately (15.4) and enables LPAC only when the software fuse reports it (A8xx
`CX_MISC_SW_FUSE_VALUE` bit 1, see [AdrenoA8xx.md](AdrenoA8xx.md)). How a host-driven LPAC ring is initialised (its
`CP_ME_INIT`, kernel ring sequence and fences) is in no source (Open gaps). The A8xx per-pipe register aperture is described in
[AdrenoA8xx.md](AdrenoA8xx.md) ("Pipe and slice aperture").

## 14. Interrupts

The CP raises:

- The fence interrupt: an event write with the IRQ bit (bit 31). On A2xx it appears as `RB_INT` in the CP interrupt status; on
  A3xx and later as the RBBM "CACHE_FLUSH_TS" (or "CP_RB_INT") bit (per-generation documents). Handling: read the fence from
  `memptrs`, retire submits, wake waiters.
- `CP_INTERRUPT` (software interrupt) from the stream.
- Error interrupts: opcode error, reserved-bit error, IB error, register protection violation, hardware fault, AHB error,
  illegal instruction (5.4). Handling: read and log the status registers (opcode via `CP_SQE_STAT_DATA`, register via
  `CP_PROTECT_STATUS`, `CP_HW_FAULT`), then schedule recovery (15.3); the CP is halted after a protection fault.
- Preemption completion (A5xx and later; see the per-generation documents).

SMMU context faults arrive on the SMMU's interrupt (15.4).

## 15. Power, clocks, thermal, reset

### 15.1 Clocks and timers

The always-on counter and the RBBM timer run at 19.2 MHz. Elapsed time in nanoseconds = ticks × 10000 / 192. After 66 ms
without work the Linux driver lets the GPU suspend; while suspended it keeps the core clock at its 27 MHz minimum (A3xx to A5xx;
from A6xx the GMU handles power, see [AdrenoGmu.md](AdrenoGmu.md)).

### 15.2 Hang detection

The kernel runs a hang check every 500 ms while work is outstanding (every 250 ms when the generation supports progress
detection). If the fence has not moved since the previous check:

- With progress detection (A2xx, A3xx, A5xx, A6xx and later; not A4xx), compare a snapshot of `CP_IB1_BASE`, `CP_IB1_REM_SIZE`,
  `CP_IB2_BASE` and `CP_IB2_REM_SIZE` with the previous one. On A6xx and later bits 31:16 of `CP_ROQ_AVAIL_IB1` / `_IB2` (dwords
  already fetched into the ROQ) are added to the remaining sizes first, since the CP prefetches. If any changed, the CP is still
  working: allow up to 3 extra periods. So a single submit may run for at most 250 ms × 4 = 1 s. On chips with IFPC the A6xx
  progress check always reports progress (the host cannot tell whether the GX domain holding those registers is powered), so
  Linux relies on the hardware hang detection (`RBBM_HANG_DETECT` interrupt) and the extra periods bound the wait.
- Otherwise declare a hang and recover.

### 15.3 Recovery

1. Find the submit with sequence number fence + 1 on the hung ring; count a fault against its queue (`MSM_SUBMITQUEUE_PARAM_FAULTS`)
   and against its VM (or, when no submit is found, against the global count); `MSM_PARAM_FAULTS` returns the global count plus
   the VM's count.
2. If the VM is managed by user space (VM_BIND), mark it unusable: later submits and binds on it fail (`EPIPE`) and the process
   must recreate it.
3. Capture a crash dump (registers, ring, the hung IBs and buffers flagged with DUMP).
4. Advance the hung ring's `memptrs.fence` by one so the faulting submit is treated as completed, and update all rings' fences.
5. Power-cycle the GPU (suspend then resume) and re-run the whole hardware init, including `CP_ME_INIT`.
6. Retire everything that completed.
7. Resubmit the submits still queued, highest-priority ring first. Submits of a VM that was marked unusable are replayed with no
   command buffers, so their fences still signal.

### 15.4 SMMU faults

- A context fault reports FSR, FAR, FSYNR0/1 and the stream ID; Linux reads `CP_SCRATCH(4..7)` from the GPU for context, and the
  ttbr0 and context ID that the CP wrote to `memptrs` to identify the process.
- With stall-on-fault (SCTLR.CFCFG) the faulting transaction waits until the host writes `RESUME` (bit 0: 1 terminate, 0 retry).
  Linux enables stall-on-fault so that it can capture the state; after a fault it disables it for 500 ms (to avoid a storm of
  stalls) and re-enables it at the next submit after that, provided no crash dump is still pending. Every SCTLR rewrite keeps
  HUPCF set. A dump is only taken when FSR.SS (stalled) is set and no earlier dump is still waiting to be read.
- Fault decoding on A6xx/A7xx: the block ID is FSYNR1 bits 7:0. It names the unit: 0 CP, 4 CCU, 5 flag cache (A7xx), 6 CDP
  prefetch, 7 GMU. Other values are UCHE clients, refined with `UCHE_CLIENT_PF` (0xe19; 0xe11 on A8xx), "client" below meaning
  that register's value:
  - A6xx (non-A660 family): block IDs 1 to 3. 3: one of VFD, SP, VSC, VPC, HLSQ, PC, LRZ, indexed by client bits 2:0. 2: TP when
    client bits 2:0 are 0, otherwise "TP or VFD". 1: plain UCHE.
  - A660 family: client bits 6:0 are used; block 3 selects from an 8-entry list (the A6xx list plus TP); block 1 means "not one of
    the listed clients".
  - A7xx: block IDs 1, 2, 3 and 8. 3: one of 16 BR_ / BV_ variants of the A6xx clients and TP. 8: the LPAC clients (1 SP, 4 HLSQ,
    7 TP). 2: an LPAC catch-all. 1: a BR/BV catch-all.
  - A8xx: as A7xx, with a 17th block-3 client, STCHE (client 16), and client bits 6:0.
  The full client lists are in the per-generation documents. Linux sets `UCHE_CLIENT_PF` to 0x81 at init. [KGSL] writes the
  same layout, bit 7 set and bits 3:0 a debug setting that chooses what the register captures for page-fault reports; it defaults to 1 and can be changed
  through the debugfs file `gpu_client_pf` (KGSL power-cycles the GPU to apply it); when read after a fault, the low bits hold the
  client ID (bits 2:0 on A6xx, 6:0 on the A660 family and later). KGSL ignores the read value while the GPU is in IFPC (it reads
  back a fixed placeholder). What values of bits 3:0 other than 1 select is not described (Open gaps).
- Stall and terminate without a reset ([KGSL] `kgsl_iommu.c`; Linux does not use this path). Configuration: with the "halt on
  page fault" policy, set SCTLR.CFCFG = 1 and HUPCF = 0 (the faulting transaction and every later one stall); otherwise
  CFCFG = 0 and HUPCF = 1 (terminate the faulting one, let others proceed); chips with the "terminate" feature use CFCFG = 0 and
  HUPCF = 0. On a stalled fault: clear SCTLR.CFIE (bit 6) so the interrupt does not repeat (FSR is not cleared yet), leave the
  transaction stalled, and start GPU recovery. In recovery, before halting the GPU's bus interface: write SCTLR with CFCFG = 0
  and HUPCF = 0 (so further faulting transactions are terminated instead of stalling the halt), write FSR = 0xffffffff (clears
  the fault bits but not FSR.SS), then write RESUME = 1 (terminate; this is the only way to clear SS and lets the SMMU accept new
  transactions). Later, clear FSR again and set CFIE back. KGSL always terminates; it never retries (RESUME = 0) a GPU transaction.
- Faults raise `MSM_PARAM_FAULTS` and, with VM_BIND, mark the VM unusable as in 15.3.

## 16. Quirks and workarounds

| Condition | Quirk |
|---|---|
| A2xx | The `CP_ME_INIT` partition dword differs for A225 (0x80000300 vs 0x80000180). |
| A3xx | `HLSQ_FLUSH` before the fence event so pending indirect shader-state loads finish. |
| A505, A506, A530 / A510 | `CP_ME_INIT` dword 5 = 0x0B / 0x01 (microcode workarounds). |
| A5xx without `CP_WHERE_AM_I` | No preemption (one ring); RPTR read by MMIO only. |
| A6xx chips without APRIV | Hardware RPTR shadow disabled (`NO_UPDATE`); `CP_WHERE_AM_I` before each flush and every 32 IBs when the firmware has it; memptrs and RPTR shadow not privileged. |
| `a630_sqe.fw` / `a650_sqe.fw` too old | Refused (8.2). |
| A6xx (not A7xx) | `CP_SET_PROTECTED_MODE 0/1` around the performance-counter SRAM reset of the page-table switch. |
| A7xx, A8xx | `CP_ME_INIT` must be preceded by `CP_THREAD_CONTROL` with concurrent binning disabled; page-table switch waits for the previous submit and resets context state. |
| A6xx and later with GMU | WPTR writes are fenced (section 6). |
| Chips with IFPC | Hang check cannot read the CP registers; progress always assumed (15.2). |
| A845/A850 family | The BV pipe raises a spurious `RTWROVF` CP fault interrupt; Linux masks it for BV. |
| Chips with the 4 GB VA quirk | Per-process VA limited to 4 GiB. |
| SM8250 SMMU | No PRR support. |
| A750, A753, A8xx | GROUP_ID field of `CP_SET_DRAW_STATE` widened to 6 bits, 64 groups (11.1). |
| A750 | The PM4 database notes `CP_SET_UNK_BIN_DATA` (0x2d) in place of `CP_SET_BIN_DATA5_OFFSET` in captured streams; no driver emits it and its layout is unknown (Open gaps). Use `CP_SET_BIN_DATA5_OFFSET`, which Mesa uses on A750. |
| A3xx/A4xx (vendor driver) | `CP_ME_INIT` dword 14 = 0x20000000 in KGSL, 0 in Linux (7.1). |
| A2xx-A4xx (vendor driver) | `CP_WAIT_REG_MEM` and `CP_TEST_TWO_MEMS` turn protected mode back on when they complete; follow them with `CP_SET_PROTECTED_MODE 0` in sequences that run unprotected (10.7). |
| A750 (vendor driver) | AQE present and loaded by KGSL (13). |
| Opcode reuse | 0x14, 0x17, 0x18, 0x1c, 0x1f, 0x2f, 0x46 and others mean different packets on different generations (Opcodes companion). |

## 17. Kernel-to-user interface

The Linux msm driver (interface version 1.13.0) exposes these render-node ioctls (all allowed on render nodes). Structure layouts
are natural-alignment C layouts; all pointers are passed as 64-bit integers.

| Nr | Ioctl | Direction | Structure |
|---|---|---|---|
| 0x00 | GET_PARAM | RW | `drm_msm_param` |
| 0x01 | SET_PARAM | W | `drm_msm_param` |
| 0x02 | GEM_NEW | RW | `drm_msm_gem_new` |
| 0x03 | GEM_INFO | RW | `drm_msm_gem_info` |
| 0x04 | GEM_CPU_PREP | W | `drm_msm_gem_cpu_prep` |
| 0x05 | GEM_CPU_FINI | W | `drm_msm_gem_cpu_fini` |
| 0x06 | GEM_SUBMIT | RW | `drm_msm_gem_submit` |
| 0x07 | WAIT_FENCE | W | `drm_msm_wait_fence` |
| 0x08 | GEM_MADVISE | RW | `drm_msm_gem_madvise` |
| 0x09 | (GEM_SVM_NEW, reserved, not implemented) | | |
| 0x0A | SUBMITQUEUE_NEW | RW | `drm_msm_submitqueue` |
| 0x0B | SUBMITQUEUE_CLOSE | W | u32 queue ID |
| 0x0C | SUBMITQUEUE_QUERY | W | `drm_msm_submitqueue_query` |
| 0x0D | VM_BIND | RW | `drm_msm_vm_bind` |
| 0x0E | PERFCNTR_CONFIG | W | `drm_msm_perfcntr_config` |

Interface history: 1.1 madvise and more than 4 command buffers; 1.2 explicit fences; 1.3 GMEM base, ring count and submit queues;
1.4 soft-pin (user-chosen GPU addresses), buffer dump flag and GEM_INFO iova; 1.5 SUBMITQUEUE_QUERY; 1.6 sync objects; 1.7 suspend
count; 1.8 cached-coherent buffers; 1.9 user-supplied fence numbers; 1.10 per-buffer no-implicit-sync; 1.11 wait boost; 1.12
buffer metadata; 1.13 VM_BIND.

### 17.1 Parameters (`drm_msm_param`: pipe u32, param u32, value u64, len u32, pad u32)

`pipe` is `MSM_PIPE_3D0` (0x10). Read-only unless noted:

| Nr | Name | Value |
|---|---|---|
| 0x01 | GPU_ID | Three-digit GPU number (e.g. 630), 0 for parts identified by chip ID only. |
| 0x02 | GMEM_SIZE | GMEM bytes. |
| 0x03 | CHIP_ID | 64-bit: chip ID in the low 32 bits; for parts with GPU_ID 0 the speed bin in bits 63:32. |
| 0x04 | MAX_FREQ | Highest GPU frequency (Hz). |
| 0x05 | TIMESTAMP | 64-bit always-on counter (GPU must be powered). |
| 0x06 | GMEM_BASE | GPU address of GMEM in the shader address space: 0x100000 up to A6xx gen 2; 0 for A6xx gen 3 to A7xx; 64 MiB on A8xx. |
| 0x07 | PRIORITIES (NR_RINGS) | Number of priority levels = rings × 3. |
| 0x08 | PP_PGTABLE | Deprecated, 0. |
| 0x09 | FAULTS | Global GPU fault count. |
| 0x0a | SUSPENDS | Suspend count. |
| 0x0b | SYSPROF (write, needs perfmon capability) | 1 keep perfcounters across contexts, 2 also forbid suspend. |
| 0x0c | COMM (write) | Process name override for crash reports (`value` pointer, `len`). |
| 0x0d | CMDLINE (write) | Command line override. |
| 0x0e | VA_START | Start of the process's usable GPU VA (needs a per-process VM). |
| 0x0f | VA_SIZE | Its size. |
| 0x10 | HIGHEST_BANK_BIT | DRAM highest bank bit (UBWC layout). |
| 0x11 | RAYTRACING | Ray tracing supported. |
| 0x12 | UBWC_SWIZZLE | UBWC swizzle setting. |
| 0x13 | MACROTILE_MODE | UBWC macrotile mode. |
| 0x14 | UCHE_TRAP_BASE | GPU address the UCHE traps on (must not be mapped). |
| 0x15 | HAS_PRR | PRR (sparse null mapping) supported. |
| 0x16 | EN_VM_BIND (write once) | Switch this file to VM_BIND mode; `EBUSY` if a VM already exists. |
| 0x17 | AQE | AQE present (A8xx). |

### 17.2 Buffer objects

`drm_msm_gem_new` (size u64, flags u32, handle u32 out). Flags: 0x1 scanout, 0x2 GPU read-only, 0x4 not shareable (`NO_SHARE`:
the buffer cannot be exported as a dma-buf, shares its reservation object with the process's VM, and cannot be mapped into any
other VM), cache mode in bits 19:16:
0x10000 cached, 0x20000 write-combined, 0x40000 uncached (deprecated, treated as write-combined), 0x80000 cached and coherent
(A6xx with I/O coherency). Kernel-internal: 0x10000000 stolen memory, 0x20000000 privileged mapping.

`drm_msm_gem_info` (handle u32, info u32, value u64, len u32, pad u32), `info`: 0 mmap offset, 1 GPU address (maps the buffer in
the per-process or global VM if needed; not allowed with VM_BIND), 2 set name (pointer and `len`, at most 31 bytes), 3 get
name, 4 set GPU address (soft-pin, user chooses the iova inside VA_START..+VA_SIZE), 5 get flags, 6 set metadata (up to 128 bytes),
7 get metadata.

`drm_msm_gem_cpu_prep` (handle, op, timeout {s64 sec, s64 nsec}): wait until the GPU no longer reads (op 1) or writes (op 2) the
buffer; 4 do not block (`EBUSY`), 8 boost the GPU frequency. `drm_msm_gem_cpu_fini` ends the access. `drm_msm_gem_madvise` (handle,
madv: 0 will need, 1 do not need; out `retained`).

### 17.3 Submit

`drm_msm_gem_submit` (72 bytes): flags u32 (pipe in bits 15:0, submit flags above), fence u32 (out, or in with FENCE_SN_IN),
nr_bos u32, nr_cmds u32, bos u64, cmds u64, fence_fd s32, queueid u32, in_syncobjs u64, out_syncobjs u64, nr_in_syncobjs u32,
nr_out_syncobjs u32, syncobj_stride u32, pad u32.

Submit flags: 0x80000000 no implicit sync, 0x40000000 wait on `fence_fd` first, 0x20000000 return an out fence in `fence_fd`,
0x10000000 "sudo" (run the command buffers directly from the ring; privileged, debug only), 0x08000000 in syncobjs, 0x04000000
out syncobjs, 0x02000000 user chooses the fence number (it must be newer than all earlier ones on the queue).

`drm_msm_gem_submit_bo` (flags u32, handle u32, presumed u64): flags 1 read, 2 write (at least one required), 4 include in dumps,
8 no implicit sync for this buffer. With VM_BIND, `nr_bos` must be 0 (rejected with `EINVAL` otherwise; buffers are resident
through the VM), and each command's `submit_idx`, `submit_offset` and `nr_relocs` must be 0.

`drm_msm_gem_submit_cmd` (32 bytes): type u32 (1 command buffer, 2 IB target (an IB2, only for relocation and dumps), 3 context
restore (skipped when the same context ran last)), submit_idx u32 (index into the bo list), submit_offset u32 (byte offset), size
u32 (bytes, multiple of 4), pad u32, nr_relocs u32, then a u64 that is either the relocation array pointer or, with
VM_BIND, the command buffer's GPU address. Outside VM_BIND mode the size must be non-zero and submit_offset + size must lie inside
the referenced buffer (`EINVAL` otherwise); in VM_BIND mode the address and size are not checked by the kernel (the SMMU faults
on a bad address).

Relocations (`drm_msm_gem_submit_reloc`: submit_offset u32, or u32, shift s32, reloc_idx u32, reloc_offset u64) patch the command
buffer with value = ((iova + reloc_offset) shifted left by `shift`, or right by -shift) | or. They must be sorted by offset and are
only accepted on chips older than the first A6xx family (`EINVAL` "relocs not allowed" otherwise); newer user space puts GPU
addresses in the stream itself (soft-pin or VM_BIND).

`drm_msm_syncobj` (handle u32, flags u32 (1 reset after wait), point u64 for timelines); the arrays use `syncobj_stride`.

`drm_msm_wait_fence` (fence u32, flags u32 (1 boost), timeout timespec, queueid u32): wait for a fence of a queue; `EINVAL` if the
fence is newer than the last one issued; a fence that is no longer tracked counts as signalled.

### 17.4 Submit queues and priorities

`drm_msm_submitqueue` (flags u32, prio u32, id u32 out). Flags: 1 allow preemption, 2 VM_BIND queue (a CPU-side queue that runs
bind operations in order, needs a VM_BIND VM). With R rings there are R × 3 priorities, 0 being the highest; priority p uses ring p
/ 3 and scheduler priority p mod 3 within it. The default queue (id 0) uses priority ceil((R × 3 - 1) / 2). `SUBMITQUEUE_QUERY`
param 0 returns the queue's fault count.

Checks: a VM_BIND queue needs a VM_BIND-mode file (`EINVAL` otherwise) and priority 0 (`EINVAL` otherwise). `ALLOW_PREEMPT` is
rejected with `EINVAL` when the GPU has a single ring, unless preemption was explicitly disabled with the `enable_preemption=0`
module parameter, in which case the flag is accepted and has no effect. An out-of-range priority is `EINVAL`.

### 17.5 VM_BIND

After `EN_VM_BIND`, the process manages its own GPU VA:

`drm_msm_vm_bind_op` (40 bytes): op u32 (0 unmap, 1 map, 2 map PRR null page), handle u32 (0 for unmap and null map), obj_offset
u64, iova u64, range u64, flags u32 (1 include in dumps), pad u32. Each op is checked at ioctl time, any failure giving `EINVAL`:
no unknown flag bits; iova, obj_offset and range page aligned; range non-zero; [iova, iova + range) inside the VM's VA range; MAP
needs a non-zero handle of an existing object with obj_offset + range not beyond the object's size; UNMAP and MAP_NULL need
handle 0; op must be 0, 1 or 2; MAP_NULL needs PRR (9.6).

`drm_msm_vm_bind`: flags u32 (1 in fence fd, 2 out fence fd), nr_ops u32, fence_fd s32, queue_id u32 (a VM_BIND queue),
in_syncobjs u64, out_syncobjs u64, nr_in_syncobjs u32, nr_out_syncobjs u32, syncobj_stride u32, op_stride u32, then either one
inline op (nr_ops == 1) or a pointer to the op array.

Operations run asynchronously in submission order after their in-fences. If one fails after the ioctl returned, the VM is marked
unusable and every later submit or bind on it returns `EPIPE`.

### 17.6 Performance counters

`drm_msm_perfcntr_config` (flags u32: 1 stream samples to a file descriptor, 2 update; nr_groups u32; groups u64 pointer to
`drm_msm_perfcntr_group` {name char[16], nr_countables u32, pad u32 (must be 0), countables u64 pointer to u32 countable
numbers}; period u64 in ns; bufsz_shift u32 (sample buffer = 2^bufsz_shift bytes); group_stride u32). Streaming needs perfmon
capability, a non-zero period and a buffer of at most 128 MiB; the ioctl then returns a file descriptor to read samples from.
`E2BIG` means more counters were requested than are free; with the UPDATE flag the kernel writes the available count back into
each group's `nr_countables`. Each sample, in order: u64 timestamp (`CP_ALWAYS_ON_COUNTER` at sample time), u32 sequence number
(+1 per period, reset to 0 after a discontinuity), u32 zero, then one u64 per requested countable, groups and countables in the
order given to the ioctl. The counter groups are per generation.

## 18. Implementation checklist

1. **Packet builder.** Implement header encoders for types 0, 2, 3 (A2xx to A4xx) and 4, 7 (A5xx+) with the parity function; test
   them against the worked examples in 10.2. Write a decoder that walks a ring and IBs using the size rules, and use it for crash
   dumps.
2. **Memory.** Allocate the ring (32 KiB), `memptrs` and firmware buffers in the kernel GPU address space; on A5xx and later set up
   the SMMU context bank with TTBR1 for kernel mappings (9.1, 9.2).
3. **Firmware and CP start.** Load the firmware (8.2), program ring registers (7, step 5), start the CP and send `CP_ME_INIT`
   (7.1). Test: the CP goes idle and RPTR equals WPTR.
4. **Scratch test.** Submit a type-0/4 write of a magic number to `CP_SCRATCH(2)` and read it back by MMIO.
5. **Fences.** Submit `CACHE_FLUSH_TS` with IRQ to `memptrs.fence`; check the interrupt arrives and the value matches.
6. **IBs.** Submit an IB that writes memory with `CP_MEM_WRITE`; check nested IB2 and (A5xx+) `CP_INDIRECT_BUFFER_CHAIN`.
7. **Secure mode.** Load the zap shader and leave secure mode (A5xx+). Without it, user command streams cannot run on most phones.
8. **Protection.** Program the protect table; check that a type-4 write to a protected register from an IB raises the protection
   interrupt and that recovery restarts the CP.
9. **Per-process page tables (A6xx+).** Clear TCR.EPD0, implement the switch sequence (9.3); test two processes with different
   mappings at the same address.
10. **Hang check and recovery.** Submit an infinite `CP_WAIT_REG_MEM`; check progress detection, recovery and that the next submit
    runs. Provoke an SMMU fault and check the fault report and stall handling.
11. **User interface.** Implement GEM objects, submit, wait, queues; then VM_BIND.
12. **Binning.** With user space running, check tiled rendering: visibility streams, overflow handling, draw-state groups by mode.
13. **Preemption and BR/BV.** Last: multiple rings, preemption records, and on A7xx the BV fence handshake.

## 19. Open gaps

Nothing in this document has been tested on hardware. Searched for every entry below: Mesa and Linux (all of
`src/freedreno` and `drivers/gpu/drm/msm`), the KGSL trees (`msm-3.4-kgsl`, `kgsl-apq8084`, `kgsl-msm8994`,
`qcom-graphics-kernel`, `qcom-graphics-kernel-lnx16`, `kgsl-gen8`), mesa-amber, libdrm, igt-gpu-tools, Xenia, the radeon R600
driver and the linux-firmware images. Each entry says what is unknown and, where useful, the experiment that would settle it.

### Not needed by a driver

Hardware details that every driver works without; a driver follows the values and rules given in the sections named.

- **Old-format `CP_PROTECT_CTRL` = 7 (A3xx to A5xx, 5.5).** All drivers write 7; no source names the bits. Experiment (A3xx or
  A5xx): with the table programmed, write 1, 3 and 7 in turn and have an IB write a protected register; by analogy with A6xx,
  bit 0 alone should block the write silently and bit 1 add the protection interrupt and CP halt.
- **`CP_RB_CNTL.POLL_EN` (bit 20, 5.2).** Named only; every driver leaves it 0.
- **Type-1 header (10.2).** Field positions and packet length disagree between [KGSL-3.4], Mesa's disabled decoder and [Xenia];
  no driver emits type 1 and type 0 does the same job. Experiment (A2xx/A3xx): a type-1 packet with first register 0x578 and
  second register 0x579 (`CP_SCRATCH_REG0/1`), encoded once with the second register at bit 12 and once at bit 11, and read
  both scratch registers back.
- **Low bits of the A2xx protected-mode dword (0x1f2), which bit of the A6xx-A8xx operation-mode value 2 selects what, and the
  per-bit assignment of the A5xx workaround values 0x01 / 0x0b (7.1).** Send the values given.
- **Visibility-stream binary format** (draw and primitive streams) and what the CP does with a stream that overflowed in the
  same batch (11.3): drivers only allocate the buffers, pass them from the VSC to the CP, detect overflow and grow the pitch.
- **FSYNR1 bits above 7:0** and **`UCHE_CLIENT_PF` bits 3:0 values other than 1** (5.6, 15.4): fault-report detail only.
- **AQE internal protocol** beyond the operation numbers forwarded by `CP_SEND_ME_TO_AQE` (13): the driver only loads the image
  and user space only sends the documented packet.
- **`CP_SET_UNK_BIN_DATA` (0x2d, A750)**: layout unknown, but every driver uses `CP_SET_BIN_DATA5_OFFSET` instead (16).
- **The exact test of `CP_TEST_TWO_MEMS`** (10.11): only used by the vendor driver's CPU/GPU lock on IOMMU-v0 SoCs, which a
  new driver does not need.

### No public source

- **Opcodes with no payload in any source:** `CP_SET_STATE`, `CP_SKIP_IB_MODE`, `CP_GLOBAL_TIMESTAMP` / `CP_LOCAL_TIMESTAMP`,
  `CP_MEMORY_MAP_UPDATE`, `CP_RECORD_PFP_TIMESTAMP` (purpose known), `CP_PREEMPT_TOKEN` (bit 24 known), the meaning of the
  value 1 of `CP_BARRIER`, `CP_SCOPE_CNTL` scopes other than 0, and the others listed with "-" in the Opcodes companion. No
  driver emits them (except `CP_BARRIER` 1 and `CP_SCOPE_CNTL` scope 0, 10.11). Settle by capturing streams from the vendor
  user-space driver (the freedreno `rd` capture tools record every packet) and correlating with the API calls.
- **`CP_ME_INIT` mask bit 7 (A5xx and later)**: register initialisation list without spinlock; named only, its dwords unknown.
- **The two extra 64-bit addresses of the A7xx absolute-mask `CP_SET_BIN_DATA5`** (11.3).
- **`CP_SET_MODE`** (11.1): the database note that payload 1 makes pending groups with GMEM or SYSMEM bits run at once is the
  only description. Experiment (A6xx): register a group whose IB writes a scratch register, send `CP_SET_MODE 1` with no draw,
  and read the scratch register.
- **Host-driven LPAC ring.** The vendor driver hands the LPAC ring to the GMU scheduler (13); no source shows the host
  initialising it (`CP_ME_INIT` on LPAC, its fence events). Experiment (A8xx with the LPAC fuse): program the `CP_RB_*_LPAC`
  registers like the main ring, send the A7xx `CP_ME_INIT` on it and a `CACHE_FLUSH_TS` to memory, and watch
  `CP_RB_RPTR_LPAC` and the RBBM `CP_CACHE_FLUSH_TS_LPAC` interrupt.
- **Layout of the AQE scratch buffer** that KGSL hands to the GMU in hardware-scheduling mode (13).

### Needs a hardware test

The sources document or imply the behaviour; only hardware can confirm it.

- **TLB invalidation by `CP_SMMU_TABLE_UPDATE`.** Documented ([KGSL] comment) as switching the table and flushing; every process
  uses ASID 0 and no explicit invalidate is issued by any driver. Test (A6xx): map one GPU address to different pages in two
  processes, run a `CP_MEM_TO_MEM` copy from it in process A, switch, run it in process B, and check B reads its own page.
- **ME halted after reset on A3xx/A4xx.** Both drivers load microcode without writing HALT. Test: after power-up and after a soft
  reset, read `CP_ME_CNTL` (0x1f6 / 0x22d) and check bit 28.
- **Type 0/3 headers on A5xx and later** (and type 4/7 on older CPs): expected to raise the opcode or reserved-bit error. Test:
  put one type-3 `CP_NOP` header in an IB on A6xx and read `CP_INTERRUPT_STATUS` and `CP_SQE_STAT_DATA` index 1.
- **Packet crossing the end of an IB**: all drivers avoid it and KGSL's parser rejects it. Test (A6xx): an IB whose last packet's
  count runs 2 dwords past its size; observe whether the CP takes the following IB1 dwords, faults, or stops at the IB end.
- **`CP_RB_RPTR_WR` with `RPTR_WR_EN`**: the R600 sequence of 5.2 is the expected use. Test: with the CP idle and halted, set
  bit 31 of `CP_RB_CNTL`, write a value to `CP_RB_RPTR_WR`, and read `CP_RB_RPTR`.
- **Type-7 header bit 14**: assigned by no source; both decoders read 14 count bits. Test: a `CP_NOP` with bit 14 set (parity
  recomputed over the 15-bit value and over the 14-bit value) and check which one the CP accepts.
- **`CP_EVENT_WRITE` bit 30 on A2xx to A4xx**: defined for A5xx and later only. Test (A3xx): a `CACHE_FLUSH_TS` with bit 30 and
  check whether the memory receives the value or a timestamp.
- **Old-format protect base**: both driver families use a byte address in bits 19:0; the register database says bits 16:0.
  Test (A3xx): program only the VBIF entry 0x6b00c000 and check that an IB write to register 0x3000 faults (byte reading) while
  a write to register 0xc000 does not (register reading).
- **A3xx/A4xx `CP_ME_INIT` field alignment** (7.1): the decoding of the 16 dwords is inferred from the A2xx field order. Test:
  compare the protected-register error behaviour with dword 14 = 0 and = 0x20000000.
