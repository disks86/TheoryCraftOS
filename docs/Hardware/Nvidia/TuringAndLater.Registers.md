# NVIDIA Turing and later: runlist, channel RAM and fault registers

Companion to [TuringAndLater.md](TuringAndLater.md). Generated from the NVIDIA open hardware reference headers in
Mesa (`src/nouveau/headers/nvidia/hwref`). Access codes are copied from the headers. NVIDIA's hardware manuals define
them in their key legend (open-gpu-doc `manuals/turing/tu104/dev_ram.ref.txt` and the other `.ref.txt` manuals, section
"KEY LEGEND"): each code has five characters, in this order.

| Position | Meaning | Characters |
|---|---|---|
| 1 | read | `R` readable, `C` always reads the same constant (given by the value line that follows), `-` field of a write-only register |
| 2 | write | `W` writable, `-` must not be written (device ranges) or a written value is ignored (registers, arrays, fields) |
| 3 | internal state and reset | `-` no state; `X` state with unknown initial value; `I`, `E`, `B`, `C` state with a known initial value given by the value line marked with that letter, set by a reset signal (for graphics-engine registers `E` is the engine reset, `I` the context reset, `B` a delayed reset); legacy letters: `V` set at volatile reset, `D` default at object creation (only in `dev_ram`), `C` set at object creation, also class-based |
| 4 | declaration or size | `1`, `2`, `3`, `4`, `8` size in bytes (8, 16, 24, 32, 64 bits), `U` unsigned, `S` signed, `F` IEEE float, `V` void, `-` not applicable |
| 5 | kind of definition | `C` clear value, `D` device range, `L` logical device, `M` memory, `R` register, `A` array of registers, `F` field, `V` value, `T` task, `P` phantom register; legacy `B` bundle address, `G` general-purpose configuration register, `C` class |

A blank character means "other information". A value line carrying `I` (or `E`, `B`, `C`) in position 3 is the reset
value of its field.

## GA100 and later: per-runlist registers (NV_RUNLIST) and channel RAM (NV_CHRAM)

From Ampere on, each runlist has its own register block. Its BAR0 base is not fixed: it is read from the device
information table (word 2 of an engine entry, runlist PRI base, see [TuringAndLater.md](TuringAndLater.md#4-bus-resources)).
NV_RUNLIST offsets below are relative to that base. NV_CHRAM is the channel RAM of the runlist: its base comes from
NV_RUNLIST_CHANNEL_CONFIG (offset 0x004); entry `chid` is the 32-bit word at `chram_base + chid * 4`.
These registers are written by the GSP firmware on chips that run GSP-RM; a driver that talks to GSP-RM only reads the
doorbell/usermode area. Source: `ampere/ga100/dev_runlist.h`.

| Offset | Register / structure | Access | Bits | Field | Access | Values |
|---|---|---|---|---|---|---|
| 0x40 | NV_RUNLIST_INT_CYA_PRIV_LEVEL_MASK | `RW-4R` | | | | |
| | | | 3:0 | READ_PROTECTION | `RWIVF` | DEFAULT_PRIV_LEVEL=0xf, ALL_LEVELS_ENABLED=0xf, ONLY_LEVEL3_ENABLED=8 |
| | | | 0 | READ_PROTECTION_LEVEL0 |  | ENABLE=1, DISABLE=0 |
| | | | 1 | READ_PROTECTION_LEVEL1 |  | ENABLE=1, DISABLE=0 |
| | | | 2 | READ_PROTECTION_LEVEL2 |  | ENABLE=1, DISABLE=0 |
| | | | 3 | READ_PROTECTION_LEVEL3 |  | ENABLE=1, DISABLE=0 |
| | | | 7:4 | WRITE_PROTECTION | `RWIVF` | DEFAULT_PRIV_LEVEL=8, ALL_LEVELS_ENABLED=0xf, ONLY_LEVEL3_ENABLED=8 |
| | | | 4 | WRITE_PROTECTION_LEVEL0 |  | ENABLE=1, DISABLE=0 |
| | | | 5 | WRITE_PROTECTION_LEVEL1 |  | ENABLE=1, DISABLE=0 |
| | | | 6 | WRITE_PROTECTION_LEVEL2 |  | ENABLE=1, DISABLE=0 |
| | | | 7 | WRITE_PROTECTION_LEVEL3 |  | ENABLE=1, DISABLE=0 |
| | | | 8 | READ_VIOLATION | `RWIVF` | REPORT_ERROR=1, SOLDIER_ON=0 |
| | | | 9 | WRITE_VIOLATION | `RWIVF` | REPORT_ERROR=1, SOLDIER_ON=0 |
| | | | 10 | SOURCE_READ_CONTROL | `RWIVF` | BLOCKED=1, LOWERED=0 |
| | | | 11 | SOURCE_WRITE_CONTROL | `RWIVF` | BLOCKED=1, LOWERED=0 |
| | | | 31:12 | SOURCE_ENABLE | `RWIVF` | ALL_SOURCES_ENABLED=0xfffff |
| 0x44 | NV_RUNLIST_INT_CYA_SPARE | `RW-4R` | | | | |
| | | | | _PRIV_LEVEL_MASK |  | constant 0x40 |
| | | | 31:0 | DATA | `RWIUF` | INIT=0 |
| | | | 0 | FORCE_FE_MTHD_THROTTLE |  |  |
| | | | 1 | FORCE_FE_MTHD_THROTTLE_VAL |  | 1MTHD=0, 2MTHD=1 |
| 0x0 | NV_RUNLIST_CONFIG | `RW-4R` | | | | |
| | | | 0 | SEM_ACQ_STRENGTH | `RWIVF` | WEAK=0, STRONG=1 |
| | | | 4 | SEM_REL_STRENGTH | `RWIVF` | WEAK=0, STRONG=1 |
| | | | 9:8 | L2_EVICT | `RWIVF` | FIRST=0, NORMAL=1, LAST=2 |
| | | | 10 | SUBCH4 | `RWXVF` | INACTIVE=0, ACTIVE=1 |
| 0x4 | NV_RUNLIST_CHANNEL_CONFIG | `R--4R` | | | | |
| | | | 3:0 | NUM_CHANNELS_LOG2 | `C--UF` | 2K=0xb |
| | | | 31:4 | CHRAM_BAR0_OFFSET | `R-XVF` |  |
| 0x8 | NV_RUNLIST_DOORBELL_CONFIG | `R--4R` | | | | |
| | | | 31:16 | ID | `R-XVF` |  |
| 0xc | NV_RUNLIST_FB_CONFIG | `R--4R` | | | | |
| | | | 7:0 | FB_THREAD_ID | `R-XVF` |  |
| | | | 15:8 | ESC_ID | `R-XVF` |  |
| 0x300 + 0x4*i | NV_RUNLIST_VIRTUAL_CHANNEL_CFG(i) | `RW-4A` | | | | |
| | | | | _SIZE_1 |  | constant 0x40 |
| | | | 11:0 | MASK |  |  |
| | | | 10:0 | MASK_HW | `RWIVF` | INIT=0x7ff |
| | | | 27:16 | SET |  |  |
| | | | 26:16 | SET_HW | `RWIVF` | INIT=0 |
| | | | 31 | PENDING_ENABLE | `RWIVF` | TRUE=1, FALSE=0 |
| 0x10 + 0x4*i | NV_RUNLIST_PBDMA_CONFIG(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 2 |
| | | | 7:0 | PBDMA_ID | `R-XUF` |  |
| | | | 25:10 | PBDMA_BAR0_OFFSET | `R-XUF` |  |
| | | | 31 | VALID | `R-XUF` | TRUE=1, FALSE=0 |
| 0x20 | NV_RUNLIST_ACQ_PRETEST | `RW-4R` | | | | |
| | | | 7:0 | TIMEOUT | `RWIUF` | 8=8 |
| | | | 15:12 | TIMESCALE | `RWIUF` | 0=0, 10=0xa |
| 0x24 | NV_RUNLIST_IDLE_FILTER | `RW-4R` | | | | |
| | | | 7:0 | PERIOD | `RWIUF` | INIT=0x50, _PROD=0x64, 8=8, 32=0x20 |
| 0x28 | NV_RUNLIST_USERD_WRITEBACK | `RW-4R` | | | | |
| | | | 7:0 | TIMER | `RWIUF` | DISABLED=0, SHORT=3, 100US=0x64 |
| | | | 15:12 | TIMESCALE | `RWIUF` | 0=0, SHORT=0, 100US=0 |
| 0x2c | NV_RUNLIST_ESCHED_CONFIG | `C--4R` | | | | |
| | | | 15:0 | ESCHED_CLASS_ID | `C--UF` | VALUE=0xc56f |
| 0x0 + 0x4*i | NV_CHRAM_CHANNEL(i) | `RW-4A` | | | | |
| | | | | _SIZE_1 |  | constant 0x800 |
| | | | 0 | WRITE_CONTROL | `-WIVF` | ONES_SET_BITS=0, ONES_CLEAR_BITS=1 |
| | | | 1 | ENABLE | `RWIVF` | NOT_IN_USE=0, IN_USE=1 |
| | | | 2 | NEXT | `RWIVF` | FALSE=0, TRUE=1 |
| | | | 3 | BUSY | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 4 | PBDMA_FAULTED | `RWIVF` | FALSE=0, TRUE=1 |
| | | | 5 | ENG_FAULTED | `RWIVF` | FALSE=0, TRUE=1 |
| | | | 6 | ON_PBDMA | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 7 | ON_ENG | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 8 | PENDING | `RWIVF` | FALSE=0, TRUE=1 |
| | | | 9 | CTX_RELOAD | `RWIVF` | FALSE=0, TRUE=1 |
| | | | 10 | PBDMA_BUSY | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 11 | ENG_BUSY | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 12 | ACQUIRE_FAIL | `RWIVF` | FALSE=0, TRUE=1 |
| | | | 12:8 | STATUS |  | [15 values](#ga100-nv_chram_channel_status) |
| | | | 31:0 | UPDATE |  | ENABLE_CHANNEL=2, DISABLE_CHANNEL=3, FORCE_CTX_RELOAD=0x200, RESET_PBDMA_FAULTED=0x11, RESET_ENG_FAULTED=0x21, CLEAR_CHANNEL=0xffffffff |
| 0x80 | NV_RUNLIST_SUBMIT_BASE_LO | `RW-4R` | | | | |
| | | | 31:12 | PTR_LO | `RWIUF` | NULL=0 |
| | | | 1:0 | TARGET | `RWIVF` | VID_MEM=0, SYS_MEM_COHERENT=2, SYS_MEM_NONCOHERENT=3 |
| | | | | PTR_ALIGN_SHIFT |  | constant 0xc |
| 0x84 | NV_RUNLIST_SUBMIT_BASE_HI | `RW-4R` | | | | |
| | | | 7:0 | PTR_HI | `RWIUF` | NULL=0 |
| 0x88 | NV_RUNLIST_SUBMIT | `RW-4R` | | | | |
| | | | 15:0 | LENGTH | `RWIUF` | ZERO=0, MAX=0xffff |
| | | | 31:16 | OFFSET | `RWIVF` | ZERO=0 |
| | | | | INFO | `R--4R` | constant 0x8c |
| | | | 13:0 | INFO_PREEMPTED_TSGID |  |  |
| | | | 10:0 | INFO_PREEMPTED_TSGID_HW | `R-IUF` | DEFAULT=0 |
| | | | 14 | INFO_PREEMPTED_TSGID_VALID | `R-IUF` | FALSE=0, TRUE=1 |
| | | | 15 | INFO_PENDING | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 31:16 | INFO_PREEMPTED_OFFSET | `R-IVF` | ZERO=0 |
| 0x190 + 0x4*i | NV_RUNLIST_INTR_PRIV_LEVEL_MASK(i) | `RW-4A` | | | | |
| | | | | _SIZE_1 |  | constant 2 |
| | | | 3:0 | READ_PROTECTION | `RWIVF` | DEFAULT_PRIV_LEVEL=0xf, ALL_LEVELS_ENABLED=0xf, ONLY_LEVEL3_ENABLED=8 |
| | | | 0 | READ_PROTECTION_LEVEL0 |  | ENABLE=1, DISABLE=0 |
| | | | 1 | READ_PROTECTION_LEVEL1 |  | ENABLE=1, DISABLE=0 |
| | | | 2 | READ_PROTECTION_LEVEL2 |  | ENABLE=1, DISABLE=0 |
| | | | 3 | READ_PROTECTION_LEVEL3 |  | ENABLE=1, DISABLE=0 |
| | | | 7:4 | WRITE_PROTECTION | `RWIVF` | DEFAULT_PRIV_LEVEL=0xf, ALL_LEVELS_ENABLED=0xf, ONLY_LEVEL3_ENABLED=8 |
| | | | 4 | WRITE_PROTECTION_LEVEL0 |  | ENABLE=1, DISABLE=0 |
| | | | 5 | WRITE_PROTECTION_LEVEL1 |  | ENABLE=1, DISABLE=0 |
| | | | 6 | WRITE_PROTECTION_LEVEL2 |  | ENABLE=1, DISABLE=0 |
| | | | 7 | WRITE_PROTECTION_LEVEL3 |  | ENABLE=1, DISABLE=0 |
| | | | 8 | READ_VIOLATION | `RWIVF` | REPORT_ERROR=1, SOLDIER_ON=0 |
| | | | 9 | WRITE_VIOLATION | `RWIVF` | REPORT_ERROR=1, SOLDIER_ON=0 |
| | | | 10 | SOURCE_READ_CONTROL | `RWIVF` | BLOCKED=1, LOWERED=0 |
| | | | 11 | SOURCE_WRITE_CONTROL | `RWIVF` | BLOCKED=1, LOWERED=0 |
| | | | 31:12 | SOURCE_ENABLE | `RWIVF` | ALL_SOURCES_ENABLED=0xfffff |
| 0x160 + 0x4*i | NV_RUNLIST_INTR_VECTORID(i) | `RW-4A` | | | | |
| | | | | _SIZE_1 |  | constant 2 |
| | | | 11:0 | VECTOR | `RWXUF` |  |
| | | | 30 | GSP | `RWIUF` | DISABLE=0, ENABLE=1 |
| | | | 31 | CPU | `RWIUF` | DISABLE=0, ENABLE=1 |
| 0x180 + 0x4*i | NV_RUNLIST_INTR_RETRIGGER(i) | `-W-4A` | | | | |
| | | | | _SIZE_1 |  | constant 2 |
| | | | 0 | TRIGGER | `-W-VF` | TRUE=1 |
| 0x100 | NV_RUNLIST_INTR_0 | `RW-4R` | | | | |
| | | | 0 | CTXSW_TIMEOUT_ENG0 | `RWIVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 1 | CTXSW_TIMEOUT_ENG1 | `RWIVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 2 | CTXSW_TIMEOUT_ENG2 | `RWIVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | (i):(i) | CTXSW_TIMEOUT_ENG(i) |  | _SIZE_1=3, NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | ((i)+1):((i)+1) | CTXSW_TIMEOUT_GRCE(i) |  | _SIZE_1=2, NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 4 | RUNLIST_IDLE | `RWIVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 5 | RUNLIST_AND_ENG_IDLE | `RWXVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 6 | RUNLIST_ACQUIRE | `RWXVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 7 | RUNLIST_ACQUIRE_AND_ENG_IDLE | `RWXVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 12 | BAD_TSG | `RWIVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 8 | TSG_PREEMPT_COMPLETE | `RWIVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 16 | PBDMA0_INTR_TREE_0 | `R-XVF` | NOT_PENDING=0, PENDING=1 |
| | | | 17 | PBDMA1_INTR_TREE_0 | `R-XVF` | NOT_PENDING=0, PENDING=1 |
| | | | 18 | PBDMA0_INTR_TREE_1 | `R-XVF` | NOT_PENDING=0, PENDING=1 |
| | | | 19 | PBDMA1_INTR_TREE_1 | `R-XVF` | NOT_PENDING=0, PENDING=1 |
| | | | (i,j)(16+(i)+(j)*2):(16+(i)+(j)*2) | PBDMAi_INTR_TREE_j |  | _SIZE_1=2, _SIZE_2=2, NOT_PENDING=0, PENDING=1 |
| | | | 9 | RUNLIST_PREEMPT_COMPLETE | `RWIVF` | NOT_PENDING=0, PENDING=1, RESET=1 |
| | | | 9 | RUNLIST_EVENT |  |  |
| | | | | MASK_SET | `RW-4R` | constant 0x110 |
| | | | 8 | MASK_SET_TSG_PREEMPT_COMPLETE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | | MASK_CLEAR | `RW-4R` | constant 0x118 |
| | | | 8 | MASK_CLEAR_TSG_PREEMPT_COMPLETE | `RWIVF` | DISABLED=0, ENABLED=1 |
| 0x120 + 0x8*i | NV_RUNLIST_INTR_0_EN_SET_TREE(i) | `RW-4A` | | | | |
| | | | | _SIZE_1 |  | constant 2 |
| | | | 0 | CTXSW_TIMEOUT_ENG0 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 1 | CTXSW_TIMEOUT_ENG1 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 2 | CTXSW_TIMEOUT_ENG2 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | (i):(i) | CTXSW_TIMEOUT_ENG(i) |  | _SIZE_1=3, DISABLED=0, ENABLED=1 |
| | | | ((i)+1):((i)+1) | CTXSW_TIMEOUT_GRCE(i) |  | _SIZE_1=2, DISABLED=0, ENABLED=1 |
| | | | 4 | RUNLIST_IDLE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 5 | RUNLIST_AND_ENG_IDLE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 6 | RUNLIST_ACQUIRE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 7 | RUNLIST_ACQUIRE_AND_ENG_IDLE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 8 | TSG_PREEMPT_COMPLETE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 9 | RUNLIST_PREEMPT_COMPLETE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 12 | BAD_TSG | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 16 | PBDMA0_INTR_TREE_0 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 17 | PBDMA1_INTR_TREE_0 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 18 | PBDMA0_INTR_TREE_1 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 19 | PBDMA1_INTR_TREE_1 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | (i,j)(16+(i)+(j)*2):(16+(i)+(j)*2) | PBDMAi_INTR_TREE_j |  | _SIZE_1=2, _SIZE_2=2, DISABLED=0, ENABLED=1 |
| 0x140 + 0x8*i | NV_RUNLIST_INTR_0_EN_CLEAR_TREE(i) | `RW-4A` | | | | |
| | | | | _SIZE_1 |  | constant 2 |
| | | | 0 | CTXSW_TIMEOUT_ENG0 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 1 | CTXSW_TIMEOUT_ENG1 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 2 | CTXSW_TIMEOUT_ENG2 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | (i):(i) | CTXSW_TIMEOUT_ENG(i) |  | _SIZE_1=3, DISABLED=0, ENABLED=1 |
| | | | ((i)+1):((i)+1) | CTXSW_TIMEOUT_GRCE(i) |  | _SIZE_1=2, DISABLED=0, ENABLED=1 |
| | | | 4 | RUNLIST_IDLE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 5 | RUNLIST_AND_ENG_IDLE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 6 | RUNLIST_ACQUIRE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 7 | RUNLIST_ACQUIRE_AND_ENG_IDLE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 8 | TSG_PREEMPT_COMPLETE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 9 | RUNLIST_PREEMPT_COMPLETE | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 12 | BAD_TSG | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 16 | PBDMA0_INTR_TREE_0 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 17 | PBDMA1_INTR_TREE_0 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 18 | PBDMA0_INTR_TREE_1 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | 19 | PBDMA1_INTR_TREE_1 | `RWIVF` | DISABLED=0, ENABLED=1 |
| | | | (i,j)(16+(i)+(j)*2):(16+(i)+(j)*2) | PBDMAi_INTR_TREE_j |  | _SIZE_1=2, _SIZE_2=2, DISABLED=0, ENABLED=1 |
| 0x224 + 0x40*i | NV_RUNLIST_ENGINE_CTXSW_TIMEOUT_INFO(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 13:0 | PREV_TSGID | `R-IUF` | DEFAULT=0 |
| | | | 15:14 | CTXSW_STATE | `R-IUF` | LOAD=1, SAVE=2, SWITCH=3 |
| | | | 29:16 | NEXT_TSGID | `R-IUF` | DEFAULT=0 |
| | | | 31:30 | STATUS | `R-IUF` | AWAITING_ACK=0, ENG_WAS_RESET=1, ACK_RECEIVED=2, DROPPED_TIMEOUT=3 |
| 0x108 | NV_RUNLIST_INFO | `R--4R` | | | | |
| | | | 0 | RUNLIST_IDLE_INTR_ARM | `R-IUF` | UNARMED=0, ARMED=1 |
| | | | 1 | RUNLIST_ACQUIRE_INTR_ARM | `R-IUF` | UNARMED=0, ARMED=1 |
| | | | 4 | RUNLIST_AND_ENG_IDLE_INTR_ARM | `R-IUF` | UNARMED=0, ARMED=1 |
| | | | 5 | RUNLIST_ACQUIRE_AND_ENG_IDLE_INTR_ARM | `R-IUF` | UNARMED=0, ARMED=1 |
| | | | 8 | ENG_IDLE | `R-IUF` | FALSE=0, TRUE=1 |
| | | | 9 | RUNLIST_IDLE | `R-IUF` | FALSE=0, TRUE=1 |
| | | | 10 | RUNLIST_FETCH_STATUS | `R-IVF` | IDLE=0, BUSY=1 |
| | | | 12 | ACQUIRE_STILL_PENDING | `R-IUF` | FALSE=0, TRUE=1 |
| | | | 13 | RUNLIST_FETCH_NACKED | `R-IUF` | FALSE=0, TRUE=1 |
| 0x174 | NV_RUNLIST_INTR_BAD_TSG | `R--4R` | | | | |
| | | | 3:0 | CODE | `R-IVF` | NO_ERROR=0, ZERO_LENGTH_TSG=1, MAX_LENGTH_EXCEEDED=2, RUNLIST_OVERFLOW=3, EXPECTED_A_CHID_ENTRY=4, EXPECTED_A_TSG_HEADER=5, INVALID_RUNQUEUE=6 |
| 0x220 + 0x40*i | NV_RUNLIST_ENGINE_CTXSW_TIMEOUT_CONFIG(i) | `RW-4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 30:0 | PERIOD | `RWIVF` | INIT=0x3fffff, MAX=0x7fffffff |
| | | | 31 | DETECTION | `RWIVF` | DISABLED=0, ENABLED=1 |
| 0x50 | NV_RUNLIST_BLKCG | `RW-4R` | | | | |
| | | | 5:0 | IDLE_CG_DLY_CNT | `RWIVF` | INIT=0, _PROD=2 |
| | | | 6 | IDLE_CG_EN | `RWIVF` | ENABLED=1, DISABLED=0, _PROD=1 |
| | | | 7 | STATE_CG_EN |  | ENABLED=1, DISABLED=0, _PROD=0 |
| | | | 13:8 | STALL_CG_DLY_CNT |  | INIT=0, _PROD=2 |
| | | | 14 | STALL_CG_EN | `RWIVF` | ENABLED=1, DISABLED=0, _PROD=1 |
| | | | 15 | QUIESCENT_CG_EN |  | ENABLED=1, DISABLED=0, _PROD=1 |
| | | | 19:16 | WAKEUP_DLY_CNT | `RWIVF` | INIT=0, _PROD=0 |
| | | | 23:20 | THROT_CLK_CNT |  | INIT=0xf, FULLSPEED=0xf, _PROD=0 |
| | | | 27:24 | DI_DT_SKEW_VAL |  | INIT=0, _PROD=0 |
| | | | 28 | THROT_CLK_EN |  | ENABLED=1, DISABLED=0, _PROD=0 |
| | | | 29 | THROT_CLK_SW_OVER |  | EN=1, DIS=0, _PROD=0 |
| | | | 30 | PAUSE_CG_EN |  | ENABLED=1, DISABLED=0, _PROD=0 |
| | | | 31 | HALT_CG_EN |  | ENABLED=1, DISABLED=0, _PROD=0 |
| 0x54 | NV_RUNLIST_BLKCG1 | `RW-4R` | | | | |
| | | | 0 | MONITOR_CG_EN | `RWIVF` | ENABLED=1, DISABLED=0 |
| | | | 16:1 | SLCG |  | ENABLED=0, DISABLED=0xffff, _PROD=1 |
| | | | 1 | SLCG_RLP | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=1 |
| | | | 3 | SLCG_EVH | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 7 | SLCG_EISM | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 8 | SLCG_LB | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 9 | SLCG_PBDMA_CTL | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 10 | SLCG_PBDMA_GP | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 11 | SLCG_PBDMA_PB | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 13 | SLCG_PRI | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 14 | SLCG_CHSW | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| | | | 15 | SLCG_XBAR | `RWIVF` | ENABLED=0, DISABLED=1, _PROD=0 |
| 0x5c | NV_RUNLIST_SLCG_MISC | `RW-4R` | | | | |
| | | | 3:0 | EXTRA_BUSY_CLKS | `RWIVF` | ZERO=0 |
| 0x90 | NV_RUNLIST_INTERNAL_DOORBELL | `-W-4R` | | | | |
| | | | 11:0 | CHID |  |  |
| | | | 10:0 | CHID_HW | `-WXUF` |  |
| | | | 21:16 | GFID | `-WXUF` |  |
| 0x94 | NV_RUNLIST_SCHED_DISABLE | `RW-4R` | | | | |
| | | | 0 | RUNLIST | `RWIVF` | ENABLED=0, DISABLED=1, FALSE=0, TRUE=1 |
| 0x98 | NV_RUNLIST_PREEMPT | `RW-4R` | | | | |
| | | | 11:0 | ID |  |  |
| | | | 10:0 | ID_HW | `RWIUF` | NULL=0 |
| | | | 20 | TSG_PREEMPT_PENDING | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 21 | RUNLIST_PREEMPT_PENDING | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 25:24 | TYPE | `RWIVF` | RUNLIST=0, TSG=1 |
| 0x200 + 0x40*i | NV_RUNLIST_ENGINE_STATUS0(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 11:0 | TSGID |  |  |
| | | | 10:0 | TSGID_HW | `R-XUF` |  |
| | | | 15:13 | CTX_STATUS | `R-IVF` | INVALID=0, VALID=1, CTXSW_SAVE=5, CTXSW_LOAD=6, CTXSW_SWITCH=7 |
| | | | 13 | CTX |  | INVALID=0, VALID=1 |
| | | | 14 | CTXLOAD |  | NOT_IN_PROGRESS=0, IN_PROGRESS=1 |
| | | | 15 | CTXSW |  | NOT_IN_PROGRESS=0, IN_PROGRESS=1 |
| | | | 27:16 | NEXT_TSGID |  |  |
| | | | 26:16 | NEXT_TSGID_HW | `R-XUF` |  |
| | | | 29 | ENG_RELOAD | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 30 | FAULTED | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 31 | ENGINE | `R-IVF` | IDLE=0, BUSY=1 |
| 0x204 + 0x40*i | NV_RUNLIST_ENGINE_STATUS1(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 5:0 | GFID | `R-XVF` |  |
| | | | 13:8 | NEXT_GFID | `R-XVF` |  |
| | | | 20:16 | INTR_ID | `R-XVF` |  |
| | | | 30 | GFID_VALID | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 31 | NEXT_GFID_VALID | `R-IVF` | FALSE=0, TRUE=1 |
| (i,j)    (0x208+(i)*64+(j)*4) | NV_RUNLIST_ENGINE_STATUS_CHANNEL | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | | _SIZE_2 |  | constant 2 |
| | | | 11:0 | CHID |  |  |
| | | | 10:0 | CHID_HW | `R-XUF` |  |
| | | | 15 | VALID | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 27:16 | NEXT_CHID |  |  |
| | | | 26:16 | NEXT_CHID_HW | `R-XUF` |  |
| | | | 31 | NEXT_VALID | `R-IVF` | FALSE=0, TRUE=1 |
| 0x228 + 0x40*i | NV_RUNLIST_ENGINE_STATUS_DEBUG(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 0 | IF_EN | `R-IVF` | DISABLED=0, ENABLED=1 |
| | | | 8 | PIPE0_NO_CREDITS | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 12 | PIPE0_WFI | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 16 | PIPE1_NO_CREDITS | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 20 | PIPE1_WFI | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 29:24 | ENGINE_ID | `R-XUF` |  |
| 0x210 + 0x40*i | NV_RUNLIST_ENGINE_STATUS_INST(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 1:0 | TARGET | `R-XUF` | VID_MEM=0, SYS_MEM_COHERENT=2, SYS_MEM_NONCOHERENT=3 |
| | | | 11 | VALID | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 31:12 | PTR_LO | `R-XUF` |  |
| 0x214 + 0x40*i | NV_RUNLIST_ENGINE_STATUS_INST_HI(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 31:0 | PTR_HI | `R-XUF` | ZERO=0 |
| 0x218 + 0x40*i | NV_RUNLIST_ENGINE_STATUS_NEXT_INST(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 1:0 | TARGET | `R-XUF` | VID_MEM=0, SYS_MEM_COHERENT=2, SYS_MEM_NONCOHERENT=3 |
| | | | 11 | VALID | `R-IVF` | FALSE=0, TRUE=1 |
| | | | 31:12 | PTR_LO | `R-XUF` |  |
| 0x21c + 0x40*i | NV_RUNLIST_ENGINE_STATUS_NEXT_INST_HI(i) | `R--4A` | | | | |
| | | | | _SIZE_1 |  | constant 3 |
| | | | 31:0 | PTR_HI | `R-XUF` | ZERO=0 |

#### ga100 NV_CHRAM_CHANNEL_STATUS

| Value | Name |
|---|---|
| 0x0 | IDLE |
| 0x1 | PENDING |
| 0x3 | PENDING_CTX_RELOAD |
| 0x11 | PENDING_ACQUIRE_FAIL |
| 0x13 | PENDING_ACQUIRE_FAIL_CTX_RELOAD |
| 0x4 | PBDMA_BUSY |
| 0xc | PBDMA_BUSY_AND_ENG_BUSY |
| 0x8 | ENG_BUSY |
| 0x19 | ENG_BUSY_PENDING_ACQUIRE_FAIL |
| 0x9 | ENG_BUSY_PENDING |
| 0x6 | PBDMA_BUSY_CTX_RELOAD |
| 0xe | PBDMA_BUSY_ENG_BUSY_CTX_RELOAD |
| 0xa | ENG_BUSY_CTX_RELOAD |
| 0xb | ENG_BUSY_PENDING_CTX_RELOAD |
| 0x1b | ENG_BUSY_PENDING_ACQUIRE_FAIL_CTX_RELOAD |


## TU102 fault identifiers (dev_fault.h)

MMU engine IDs (`NV_PFAULT_MMU_ENG_ID_*`) appear in fault buffer entries and the fault registers (info0 bits 7:0 on
TU102; see the main document). Client IDs (`NV_PFAULT_CLIENT_GPC_*`, `NV_PFAULT_CLIENT_HUB_*`) are the client field
of a fault entry, interpreted by the hub bit. Fault types and access types follow.

| Offset | Register / structure | Access | Bits | Field | Access | Values |
|---|---|---|---|---|---|---|
| (field) | NV_PFAULT_FAULT_TYPE |  | | | | |
| | | | 4:0 |  |  | [16 values](#tu102-nv_pfault_fault_type_) |
| (field) | NV_PFAULT_CLIENT |  | | | | |
| | | | 14:8 |  |  | [160 values](#tu102-nv_pfault_client_) |
| (field) | NV_PFAULT_ACCESS_TYPE |  | | | | |
| | | | 19:16 |  |  | [14 values](#tu102-nv_pfault_access_type_) |
| (field) | NV_PFAULT_MMU_CLIENT_TYPE |  | | | | |
| | | | 20 |  |  | GPC=0, HUB=1 |
| (field) | NV_PFAULT_GPC_ID |  | | | | |
| | | | 28:24 |  |  |  |
| (field) | NV_PFAULT_PROTECTED_MODE |  | | | | |
| | | | 29 |  |  |  |
| (field) | NV_PFAULT_REPLAYABLE_FAULT_EN |  | | | | |
| | | | 30 |  |  |  |
| (field) | NV_PFAULT_VALID |  | | | | |
| | | | 31 |  |  |  |

#### tu102 NV_PFAULT_FAULT_TYPE_

| Value | Name |
|---|---|
| 0x0 | PDE |
| 0x1 | PDE_SIZE |
| 0x2 | PTE |
| 0x3 | VA_LIMIT_VIOLATION |
| 0x4 | UNBOUND_INST_BLOCK |
| 0x5 | PRIV_VIOLATION |
| 0x6 | RO_VIOLATION |
| 0x7 | WO_VIOLATION |
| 0x8 | PITCH_MASK_VIOLATION |
| 0x9 | WORK_CREATION |
| 0xa | UNSUPPORTED_APERTURE |
| 0xb | COMPRESSION_FAILURE |
| 0xc | UNSUPPORTED_KIND |
| 0xd | REGION_VIOLATION |
| 0xe | POISONED |
| 0xf | ATOMIC_VIOLATION |

#### tu102 NV_PFAULT_CLIENT_

| Value | Name |
|---|---|
| 0x0 | GPC_T1_0 |
| 0x1 | GPC_T1_1 |
| 0x2 | GPC_T1_2 |
| 0x3 | GPC_T1_3 |
| 0x4 | GPC_T1_4 |
| 0x5 | GPC_T1_5 |
| 0x6 | GPC_T1_6 |
| 0x7 | GPC_T1_7 |
| 0x8 | GPC_PE_0 |
| 0x9 | GPC_PE_1 |
| 0xa | GPC_PE_2 |
| 0xb | GPC_PE_3 |
| 0xc | GPC_PE_4 |
| 0xd | GPC_PE_5 |
| 0xe | GPC_PE_6 |
| 0xf | GPC_PE_7 |
| 0x10 | GPC_RAST |
| 0x11 | GPC_GCC |
| 0x12 | GPC_GPCCS |
| 0x13 | GPC_PROP_0 |
| 0x14 | GPC_PROP_1 |
| 0x15 | GPC_PROP_2 |
| 0x16 | GPC_PROP_3 |
| 0x21 | GPC_T1_8 |
| 0x22 | GPC_T1_9 |
| 0x23 | GPC_T1_10 |
| 0x24 | GPC_T1_11 |
| 0x25 | GPC_T1_12 |
| 0x26 | GPC_T1_13 |
| 0x27 | GPC_T1_14 |
| 0x28 | GPC_T1_15 |
| 0x29 | GPC_TPCCS_0 |
| 0x2a | GPC_TPCCS_1 |
| 0x2b | GPC_TPCCS_2 |
| 0x2c | GPC_TPCCS_3 |
| 0x2d | GPC_TPCCS_4 |
| 0x2e | GPC_TPCCS_5 |
| 0x2f | GPC_TPCCS_6 |
| 0x30 | GPC_TPCCS_7 |
| 0x31 | GPC_PE_8 |
| 0x32 | GPC_PE_9 |
| 0x33 | GPC_TPCCS_8 |
| 0x34 | GPC_TPCCS_9 |
| 0x35 | GPC_T1_16 |
| 0x36 | GPC_T1_17 |
| 0x37 | GPC_T1_18 |
| 0x38 | GPC_T1_19 |
| 0x39 | GPC_PE_10 |
| 0x3a | GPC_PE_11 |
| 0x3b | GPC_TPCCS_10 |
| 0x3c | GPC_TPCCS_11 |
| 0x3d | GPC_T1_20 |
| 0x3e | GPC_T1_21 |
| 0x3f | GPC_T1_22 |
| 0x40 | GPC_T1_23 |
| 0x41 | GPC_PE_12 |
| 0x42 | GPC_PE_13 |
| 0x43 | GPC_TPCCS_12 |
| 0x44 | GPC_TPCCS_13 |
| 0x45 | GPC_T1_24 |
| 0x46 | GPC_T1_25 |
| 0x47 | GPC_T1_26 |
| 0x48 | GPC_T1_27 |
| 0x49 | GPC_PE_14 |
| 0x4a | GPC_PE_15 |
| 0x4b | GPC_TPCCS_14 |
| 0x4c | GPC_TPCCS_15 |
| 0x4d | GPC_T1_28 |
| 0x4e | GPC_T1_29 |
| 0x4f | GPC_T1_30 |
| 0x50 | GPC_T1_31 |
| 0x51 | GPC_PE_16 |
| 0x52 | GPC_PE_17 |
| 0x53 | GPC_TPCCS_16 |
| 0x54 | GPC_TPCCS_17 |
| 0x55 | GPC_T1_32 |
| 0x56 | GPC_T1_33 |
| 0x57 | GPC_T1_34 |
| 0x58 | GPC_T1_35 |
| 0x59 | GPC_PE_18 |
| 0x5a | GPC_PE_19 |
| 0x5b | GPC_TPCCS_18 |
| 0x5c | GPC_TPCCS_19 |
| 0x5d | GPC_T1_36 |
| 0x5e | GPC_T1_37 |
| 0x5f | GPC_T1_38 |
| 0x60 | GPC_T1_39 |
| 0x17 | GPC_GPM |
| 0x18 | GPC_LTP_UTLB_0 |
| 0x19 | GPC_LTP_UTLB_1 |
| 0x1a | GPC_LTP_UTLB_2 |
| 0x1b | GPC_LTP_UTLB_3 |
| 0x1c | GPC_LTP_UTLB_4 |
| 0x1d | GPC_LTP_UTLB_5 |
| 0x1e | GPC_LTP_UTLB_6 |
| 0x1f | GPC_LTP_UTLB_7 |
| 0x20 | GPC_RGG_UTLB |
| 0x1 | HUB_CE0 |
| 0x2 | HUB_CE1 |
| 0x3 | HUB_DNISO |
| 0x4 | HUB_FE |
| 0x5 | HUB_FECS |
| 0x6 | HUB_HOST |
| 0x7 | HUB_HOST_CPU |
| 0x8 | HUB_HOST_CPU_NB |
| 0x9 | HUB_ISO |
| 0xa | HUB_MMU |
| 0xb | HUB_NVDEC |
| 0xb | HUB_NVDEC0 |
| 0xd | HUB_NVENC1 |
| 0x33 | HUB_NVENC2 |
| 0xe | HUB_NISO |
| 0xf | HUB_P2P |
| 0x10 | HUB_PD |
| 0x11 | HUB_PERF |
| 0x12 | HUB_PMU |
| 0x13 | HUB_RASTERTWOD |
| 0x14 | HUB_SCC |
| 0x15 | HUB_SCC_NB |
| 0x16 | HUB_SEC |
| 0x17 | HUB_SSYNC |
| 0x3a | HUB_NVDEC1 |
| 0x3b | HUB_NVDEC2 |
| 0x3c | HUB_NVJPG0 |
| 0x0 | HUB_VIP |
| 0x18 | HUB_GRCOPY |
| 0x18 | HUB_CE2 |
| 0x19 | HUB_XV |
| 0x1a | HUB_MMU_NB |
| 0x1b | HUB_NVENC |
| 0x1b | HUB_NVENC0 |
| 0x1c | HUB_DFALCON |
| 0x1d | HUB_SKED |
| 0x1e | HUB_AFALCON |
| 0x20 | HUB_HSCE0 |
| 0x21 | HUB_HSCE1 |
| 0x22 | HUB_HSCE2 |
| 0x23 | HUB_HSCE3 |
| 0x24 | HUB_HSCE4 |
| 0x25 | HUB_HSCE5 |
| 0x26 | HUB_HSCE6 |
| 0x27 | HUB_HSCE7 |
| 0x28 | HUB_HSCE8 |
| 0x29 | HUB_HSCE9 |
| 0x2a | HUB_HSHUB |
| 0x2b | HUB_PTP_X0 |
| 0x2c | HUB_PTP_X1 |
| 0x2d | HUB_PTP_X2 |
| 0x2e | HUB_PTP_X3 |
| 0x2f | HUB_PTP_X4 |
| 0x30 | HUB_PTP_X5 |
| 0x31 | HUB_PTP_X6 |
| 0x32 | HUB_PTP_X7 |
| 0x34 | HUB_VPR_SCRUBBER0 |
| 0x35 | HUB_VPR_SCRUBBER1 |
| 0x36 | HUB_DWBIF |
| 0x37 | HUB_FBFALCON |
| 0x38 | HUB_CE_SHIM |
| 0x39 | HUB_GSP |
| 0x1f | HUB_DONT_CARE |

#### tu102 NV_PFAULT_ACCESS_TYPE_

| Value | Name |
|---|---|
| 0x0 | READ |
| 0x1 | WRITE |
| 0x2 | ATOMIC |
| 0x3 | PREFETCH |
| 0x0 | VIRT_READ |
| 0x1 | VIRT_WRITE |
| 0x2 | VIRT_ATOMIC |
| 0x2 | VIRT_ATOMIC_STRONG |
| 0x3 | VIRT_PREFETCH |
| 0x4 | VIRT_ATOMIC_WEAK |
| 0x8 | PHYS_READ |
| 0x9 | PHYS_WRITE |
| 0xa | PHYS_ATOMIC |
| 0xb | PHYS_PREFETCH |

| Name | Value |
|---|---|
| NV_PFAULT_MMU_ENG_ID_GRAPHICS | 0x40 (64) |
| NV_PFAULT_MMU_ENG_ID_DISPLAY | 0x1 (1) |
| NV_PFAULT_MMU_ENG_ID_GSP | 0x2 (2) |
| NV_PFAULT_MMU_ENG_ID_IFB | 0x9 (9) |
| NV_PFAULT_MMU_ENG_ID_BAR1 | 0x80 (128) |
| NV_PFAULT_MMU_ENG_ID_BAR2 | 0xc0 (192) |
| NV_PFAULT_MMU_ENG_ID_SEC | 0xe (14) |
| NV_PFAULT_MMU_ENG_ID_PERF | 0x8 (8) |
| NV_PFAULT_MMU_ENG_ID_NVDEC | 0xa (10) |
| NV_PFAULT_MMU_ENG_ID_NVDEC0 | 0xa (10) |
| NV_PFAULT_MMU_ENG_ID_NVDEC1 | 0x19 (25) |
| NV_PFAULT_MMU_ENG_ID_NVDEC2 | 0x1a (26) |
| NV_PFAULT_MMU_ENG_ID_NVJPG0 | 0x18 (24) |
| NV_PFAULT_MMU_ENG_ID_GRCOPY | 0xf (15) |
| NV_PFAULT_MMU_ENG_ID_CE0 | 0xf (15) |
| NV_PFAULT_MMU_ENG_ID_CE1 | 0x10 (16) |
| NV_PFAULT_MMU_ENG_ID_CE2 | 0x11 (17) |
| NV_PFAULT_MMU_ENG_ID_CE3 | 0x12 (18) |
| NV_PFAULT_MMU_ENG_ID_CE4 | 0x13 (19) |
| NV_PFAULT_MMU_ENG_ID_CE5 | 0x14 (20) |
| NV_PFAULT_MMU_ENG_ID_CE6 | 0x15 (21) |
| NV_PFAULT_MMU_ENG_ID_CE7 | 0x16 (22) |
| NV_PFAULT_MMU_ENG_ID_CE8 | 0x17 (23) |
| NV_PFAULT_MMU_ENG_ID_PWR_PMU | 0x6 (6) |
| NV_PFAULT_MMU_ENG_ID_PTP | 0x3 (3) |
| NV_PFAULT_MMU_ENG_ID_NVENC0 | 0xb (11) |
| NV_PFAULT_MMU_ENG_ID_NVENC1 | 0xc (12) |
| NV_PFAULT_MMU_ENG_ID_NVENC2 | 0xd (13) |
| NV_PFAULT_MMU_ENG_ID_PHYSICAL | 0x1f (31) |
| NV_PFAULT_MMU_ENG_ID_HOST0 | 0x20 (32) |
| NV_PFAULT_MMU_ENG_ID_HOST1 | 0x21 (33) |
| NV_PFAULT_MMU_ENG_ID_HOST2 | 0x22 (34) |
| NV_PFAULT_MMU_ENG_ID_HOST3 | 0x23 (35) |
| NV_PFAULT_MMU_ENG_ID_HOST4 | 0x24 (36) |
| NV_PFAULT_MMU_ENG_ID_HOST5 | 0x25 (37) |
| NV_PFAULT_MMU_ENG_ID_HOST6 | 0x26 (38) |
| NV_PFAULT_MMU_ENG_ID_HOST7 | 0x27 (39) |
| NV_PFAULT_MMU_ENG_ID_HOST8 | 0x28 (40) |
| NV_PFAULT_MMU_ENG_ID_HOST9 | 0x29 (41) |
| NV_PFAULT_MMU_ENG_ID_HOST10 | 0x2a (42) |
| NV_PFAULT_MMU_ENG_ID_HOST11 | 0x2b (43) |
| NV_PFAULT_MMU_ENG_ID_HOST12 | 0x2c (44) |
| NV_PFAULT_MMU_ENG_ID_HOST13 | 0x2d (45) |
| NV_PFAULT_MMU_ENG_ID_HOST14 | 0x2e (46) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN0 | 0x80 (128) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN1 | 0x81 (129) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN2 | 0x82 (130) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN3 | 0x83 (131) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN4 | 0x84 (132) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN5 | 0x85 (133) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN6 | 0x86 (134) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN7 | 0x87 (135) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN8 | 0x88 (136) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN9 | 0x89 (137) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN10 | 0x8a (138) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN11 | 0x8b (139) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN12 | 0x8c (140) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN13 | 0x8d (141) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN14 | 0x8e (142) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN15 | 0x8f (143) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN16 | 0x90 (144) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN17 | 0x91 (145) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN18 | 0x92 (146) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN19 | 0x93 (147) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN20 | 0x94 (148) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN21 | 0x95 (149) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN22 | 0x96 (150) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN23 | 0x97 (151) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN24 | 0x98 (152) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN25 | 0x99 (153) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN26 | 0x9a (154) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN27 | 0x9b (155) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN28 | 0x9c (156) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN29 | 0x9d (157) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN30 | 0x9e (158) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN31 | 0x9f (159) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN32 | 0xa0 (160) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN33 | 0xa1 (161) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN34 | 0xa2 (162) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN35 | 0xa3 (163) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN36 | 0xa4 (164) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN37 | 0xa5 (165) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN38 | 0xa6 (166) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN39 | 0xa7 (167) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN40 | 0xa8 (168) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN41 | 0xa9 (169) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN42 | 0xaa (170) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN43 | 0xab (171) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN44 | 0xac (172) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN45 | 0xad (173) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN46 | 0xae (174) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN47 | 0xaf (175) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN48 | 0xb0 (176) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN49 | 0xb1 (177) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN50 | 0xb2 (178) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN51 | 0xb3 (179) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN52 | 0xb4 (180) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN53 | 0xb5 (181) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN54 | 0xb6 (182) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN55 | 0xb7 (183) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN56 | 0xb8 (184) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN57 | 0xb9 (185) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN58 | 0xba (186) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN59 | 0xbb (187) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN60 | 0xbc (188) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN61 | 0xbd (189) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN62 | 0xbe (190) |
| NV_PFAULT_MMU_ENG_ID_BAR1_FN63 | 0xbf (191) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN0 | 0xc0 (192) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN1 | 0xc1 (193) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN2 | 0xc2 (194) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN3 | 0xc3 (195) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN4 | 0xc4 (196) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN5 | 0xc5 (197) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN6 | 0xc6 (198) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN7 | 0xc7 (199) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN8 | 0xc8 (200) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN9 | 0xc9 (201) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN10 | 0xca (202) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN11 | 0xcb (203) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN12 | 0xcc (204) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN13 | 0xcd (205) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN14 | 0xce (206) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN15 | 0xcf (207) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN16 | 0xd0 (208) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN17 | 0xd1 (209) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN18 | 0xd2 (210) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN19 | 0xd3 (211) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN20 | 0xd4 (212) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN21 | 0xd5 (213) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN22 | 0xd6 (214) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN23 | 0xd7 (215) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN24 | 0xd8 (216) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN25 | 0xd9 (217) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN26 | 0xda (218) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN27 | 0xdb (219) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN28 | 0xdc (220) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN29 | 0xdd (221) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN30 | 0xde (222) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN31 | 0xdf (223) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN32 | 0xe0 (224) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN33 | 0xe1 (225) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN34 | 0xe2 (226) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN35 | 0xe3 (227) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN36 | 0xe4 (228) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN37 | 0xe5 (229) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN38 | 0xe6 (230) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN39 | 0xe7 (231) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN40 | 0xe8 (232) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN41 | 0xe9 (233) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN42 | 0xea (234) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN43 | 0xeb (235) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN44 | 0xec (236) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN45 | 0xed (237) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN46 | 0xee (238) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN47 | 0xef (239) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN48 | 0xf0 (240) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN49 | 0xf1 (241) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN50 | 0xf2 (242) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN51 | 0xf3 (243) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN52 | 0xf4 (244) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN53 | 0xf5 (245) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN54 | 0xf6 (246) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN55 | 0xf7 (247) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN56 | 0xf8 (248) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN57 | 0xf9 (249) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN58 | 0xfa (250) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN59 | 0xfb (251) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN60 | 0xfc (252) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN61 | 0xfd (253) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN62 | 0xfe (254) |
| NV_PFAULT_MMU_ENG_ID_BAR2_FN63 | 0xff (255) |

## GA100 fault identifiers (dev_fault.h)

MMU engine IDs (`NV_PFAULT_MMU_ENG_ID_*`) appear in fault buffer entries and the fault registers (info0 bits 7:0 on
TU102; see the main document). Client IDs (`NV_PFAULT_CLIENT_GPC_*`, `NV_PFAULT_CLIENT_HUB_*`) are the client field
of a fault entry, interpreted by the hub bit. Fault types and access types follow.
GA100 renumbers part of these lists; use the table of the chip being driven.

| Offset | Register / structure | Access | Bits | Field | Access | Values |
|---|---|---|---|---|---|---|
| (structure) | NV_PFAULT | `----G` | | | | |
| | | | | MMU_ENG_ID_GRAPHICS |  | constant 0x40 |
| | | | | MMU_ENG_ID_DISPLAY |  | constant 1 |
| | | | | MMU_ENG_ID_GSP |  | constant 2 |
| | | | | MMU_ENG_ID_IFB |  | constant 9 |
| | | | | MMU_ENG_ID_FLA |  | constant 4 |
| | | | | MMU_ENG_ID_BAR1 |  | constant 0x80 |
| | | | | MMU_ENG_ID_BAR2 |  | constant 0xc0 |
| | | | | MMU_ENG_ID_SEC |  | constant 0xe |
| | | | | MMU_ENG_ID_PERF |  | constant 8 |
| | | | | MMU_ENG_ID_NVDEC |  | constant 0x19 |
| | | | | MMU_ENG_ID_NVDEC0 |  | constant 0x19 |
| | | | | MMU_ENG_ID_NVDEC1 |  | constant 0x1a |
| | | | | MMU_ENG_ID_NVDEC2 |  | constant 0x1b |
| | | | | MMU_ENG_ID_NVDEC3 |  | constant 0x1c |
| | | | | MMU_ENG_ID_NVDEC4 |  | constant 0x1d |
| | | | | MMU_ENG_ID_NVJPG0 |  | constant 0x1e |
| | | | | MMU_ENG_ID_GRCOPY |  | constant 0xf |
| | | | | MMU_ENG_ID_CE0 |  | constant 0xf |
| | | | | MMU_ENG_ID_CE1 |  | constant 0x10 |
| | | | | MMU_ENG_ID_CE2 |  | constant 0x11 |
| | | | | MMU_ENG_ID_CE3 |  | constant 0x12 |
| | | | | MMU_ENG_ID_CE4 |  | constant 0x13 |
| | | | | MMU_ENG_ID_CE5 |  | constant 0x14 |
| | | | | MMU_ENG_ID_CE6 |  | constant 0x15 |
| | | | | MMU_ENG_ID_CE7 |  | constant 0x16 |
| | | | | MMU_ENG_ID_CE8 |  | constant 0x17 |
| | | | | MMU_ENG_ID_CE9 |  | constant 0x18 |
| | | | | MMU_ENG_ID_PWR_PMU |  | constant 6 |
| | | | | MMU_ENG_ID_PTP |  | constant 3 |
| | | | | MMU_ENG_ID_NVENC0 |  | constant 0xb |
| | | | | MMU_ENG_ID_NVENC1 |  | constant 0xc |
| | | | | MMU_ENG_ID_NVENC2 |  | constant 0xd |
| | | | | MMU_ENG_ID_OFA0 |  | constant 0xa |
| | | | | MMU_ENG_ID_PHYSICAL |  | constant 0x1f |
| | | | | MMU_ENG_ID_HOST0 |  | constant 0x20 |
| | | | | MMU_ENG_ID_HOST1 |  | constant 0x21 |
| | | | | MMU_ENG_ID_HOST2 |  | constant 0x22 |
| | | | | MMU_ENG_ID_HOST3 |  | constant 0x23 |
| | | | | MMU_ENG_ID_HOST4 |  | constant 0x24 |
| | | | | MMU_ENG_ID_HOST5 |  | constant 0x25 |
| | | | | MMU_ENG_ID_HOST6 |  | constant 0x26 |
| | | | | MMU_ENG_ID_HOST7 |  | constant 0x27 |
| | | | | MMU_ENG_ID_HOST8 |  | constant 0x28 |
| | | | | MMU_ENG_ID_HOST9 |  | constant 0x29 |
| | | | | MMU_ENG_ID_HOST10 |  | constant 0x2a |
| | | | | MMU_ENG_ID_HOST11 |  | constant 0x2b |
| | | | | MMU_ENG_ID_HOST12 |  | constant 0x2c |
| | | | | MMU_ENG_ID_HOST13 |  | constant 0x2d |
| | | | | MMU_ENG_ID_HOST14 |  | constant 0x2e |
| | | | | MMU_ENG_ID_HOST15 |  | constant 0x2f |
| | | | | MMU_ENG_ID_HOST16 |  | constant 0x30 |
| | | | | MMU_ENG_ID_HOST17 |  | constant 0x31 |
| | | | | MMU_ENG_ID_HOST18 |  | constant 0x32 |
| | | | | MMU_ENG_ID_HOST19 |  | constant 0x33 |
| | | | | MMU_ENG_ID_HOST20 |  | constant 0x34 |
| | | | | MMU_ENG_ID_HOST21 |  | constant 0x35 |
| | | | | MMU_ENG_ID_HOST22 |  | constant 0x36 |
| | | | | MMU_ENG_ID_HOST23 |  | constant 0x37 |
| | | | | MMU_ENG_ID_HOST24 |  | constant 0x38 |
| | | | | MMU_ENG_ID_HOST25 |  | constant 0x39 |
| | | | | MMU_ENG_ID_HOST26 |  | constant 0x3a |
| | | | | MMU_ENG_ID_HOST27 |  | constant 0x3b |
| | | | | MMU_ENG_ID_HOST28 |  | constant 0x3c |
| | | | | MMU_ENG_ID_HOST29 |  | constant 0x3d |
| | | | | MMU_ENG_ID_HOST30 |  | constant 0x3e |
| | | | | MMU_ENG_ID_HOST31 |  | constant 0x3f |
| | | | | MMU_ENG_ID_BAR1_FN0 |  | constant 0x80 |
| | | | | MMU_ENG_ID_BAR1_FN1 |  | constant 0x81 |
| | | | | MMU_ENG_ID_BAR1_FN2 |  | constant 0x82 |
| | | | | MMU_ENG_ID_BAR1_FN3 |  | constant 0x83 |
| | | | | MMU_ENG_ID_BAR1_FN4 |  | constant 0x84 |
| | | | | MMU_ENG_ID_BAR1_FN5 |  | constant 0x85 |
| | | | | MMU_ENG_ID_BAR1_FN6 |  | constant 0x86 |
| | | | | MMU_ENG_ID_BAR1_FN7 |  | constant 0x87 |
| | | | | MMU_ENG_ID_BAR1_FN8 |  | constant 0x88 |
| | | | | MMU_ENG_ID_BAR1_FN9 |  | constant 0x89 |
| | | | | MMU_ENG_ID_BAR1_FN10 |  | constant 0x8a |
| | | | | MMU_ENG_ID_BAR1_FN11 |  | constant 0x8b |
| | | | | MMU_ENG_ID_BAR1_FN12 |  | constant 0x8c |
| | | | | MMU_ENG_ID_BAR1_FN13 |  | constant 0x8d |
| | | | | MMU_ENG_ID_BAR1_FN14 |  | constant 0x8e |
| | | | | MMU_ENG_ID_BAR1_FN15 |  | constant 0x8f |
| | | | | MMU_ENG_ID_BAR1_FN16 |  | constant 0x90 |
| | | | | MMU_ENG_ID_BAR1_FN17 |  | constant 0x91 |
| | | | | MMU_ENG_ID_BAR1_FN18 |  | constant 0x92 |
| | | | | MMU_ENG_ID_BAR1_FN19 |  | constant 0x93 |
| | | | | MMU_ENG_ID_BAR1_FN20 |  | constant 0x94 |
| | | | | MMU_ENG_ID_BAR1_FN21 |  | constant 0x95 |
| | | | | MMU_ENG_ID_BAR1_FN22 |  | constant 0x96 |
| | | | | MMU_ENG_ID_BAR1_FN23 |  | constant 0x97 |
| | | | | MMU_ENG_ID_BAR1_FN24 |  | constant 0x98 |
| | | | | MMU_ENG_ID_BAR1_FN25 |  | constant 0x99 |
| | | | | MMU_ENG_ID_BAR1_FN26 |  | constant 0x9a |
| | | | | MMU_ENG_ID_BAR1_FN27 |  | constant 0x9b |
| | | | | MMU_ENG_ID_BAR1_FN28 |  | constant 0x9c |
| | | | | MMU_ENG_ID_BAR1_FN29 |  | constant 0x9d |
| | | | | MMU_ENG_ID_BAR1_FN30 |  | constant 0x9e |
| | | | | MMU_ENG_ID_BAR1_FN31 |  | constant 0x9f |
| | | | | MMU_ENG_ID_BAR1_FN32 |  | constant 0xa0 |
| | | | | MMU_ENG_ID_BAR1_FN33 |  | constant 0xa1 |
| | | | | MMU_ENG_ID_BAR1_FN34 |  | constant 0xa2 |
| | | | | MMU_ENG_ID_BAR1_FN35 |  | constant 0xa3 |
| | | | | MMU_ENG_ID_BAR1_FN36 |  | constant 0xa4 |
| | | | | MMU_ENG_ID_BAR1_FN37 |  | constant 0xa5 |
| | | | | MMU_ENG_ID_BAR1_FN38 |  | constant 0xa6 |
| | | | | MMU_ENG_ID_BAR1_FN39 |  | constant 0xa7 |
| | | | | MMU_ENG_ID_BAR1_FN40 |  | constant 0xa8 |
| | | | | MMU_ENG_ID_BAR1_FN41 |  | constant 0xa9 |
| | | | | MMU_ENG_ID_BAR1_FN42 |  | constant 0xaa |
| | | | | MMU_ENG_ID_BAR1_FN43 |  | constant 0xab |
| | | | | MMU_ENG_ID_BAR1_FN44 |  | constant 0xac |
| | | | | MMU_ENG_ID_BAR1_FN45 |  | constant 0xad |
| | | | | MMU_ENG_ID_BAR1_FN46 |  | constant 0xae |
| | | | | MMU_ENG_ID_BAR1_FN47 |  | constant 0xaf |
| | | | | MMU_ENG_ID_BAR1_FN48 |  | constant 0xb0 |
| | | | | MMU_ENG_ID_BAR1_FN49 |  | constant 0xb1 |
| | | | | MMU_ENG_ID_BAR1_FN50 |  | constant 0xb2 |
| | | | | MMU_ENG_ID_BAR1_FN51 |  | constant 0xb3 |
| | | | | MMU_ENG_ID_BAR1_FN52 |  | constant 0xb4 |
| | | | | MMU_ENG_ID_BAR1_FN53 |  | constant 0xb5 |
| | | | | MMU_ENG_ID_BAR1_FN54 |  | constant 0xb6 |
| | | | | MMU_ENG_ID_BAR1_FN55 |  | constant 0xb7 |
| | | | | MMU_ENG_ID_BAR1_FN56 |  | constant 0xb8 |
| | | | | MMU_ENG_ID_BAR1_FN57 |  | constant 0xb9 |
| | | | | MMU_ENG_ID_BAR1_FN58 |  | constant 0xba |
| | | | | MMU_ENG_ID_BAR1_FN59 |  | constant 0xbb |
| | | | | MMU_ENG_ID_BAR1_FN60 |  | constant 0xbc |
| | | | | MMU_ENG_ID_BAR1_FN61 |  | constant 0xbd |
| | | | | MMU_ENG_ID_BAR1_FN62 |  | constant 0xbe |
| | | | | MMU_ENG_ID_BAR1_FN63 |  | constant 0xbf |
| | | | | MMU_ENG_ID_BAR2_FN0 |  | constant 0xc0 |
| | | | | MMU_ENG_ID_BAR2_FN1 |  | constant 0xc1 |
| | | | | MMU_ENG_ID_BAR2_FN2 |  | constant 0xc2 |
| | | | | MMU_ENG_ID_BAR2_FN3 |  | constant 0xc3 |
| | | | | MMU_ENG_ID_BAR2_FN4 |  | constant 0xc4 |
| | | | | MMU_ENG_ID_BAR2_FN5 |  | constant 0xc5 |
| | | | | MMU_ENG_ID_BAR2_FN6 |  | constant 0xc6 |
| | | | | MMU_ENG_ID_BAR2_FN7 |  | constant 0xc7 |
| | | | | MMU_ENG_ID_BAR2_FN8 |  | constant 0xc8 |
| | | | | MMU_ENG_ID_BAR2_FN9 |  | constant 0xc9 |
| | | | | MMU_ENG_ID_BAR2_FN10 |  | constant 0xca |
| | | | | MMU_ENG_ID_BAR2_FN11 |  | constant 0xcb |
| | | | | MMU_ENG_ID_BAR2_FN12 |  | constant 0xcc |
| | | | | MMU_ENG_ID_BAR2_FN13 |  | constant 0xcd |
| | | | | MMU_ENG_ID_BAR2_FN14 |  | constant 0xce |
| | | | | MMU_ENG_ID_BAR2_FN15 |  | constant 0xcf |
| | | | | MMU_ENG_ID_BAR2_FN16 |  | constant 0xd0 |
| | | | | MMU_ENG_ID_BAR2_FN17 |  | constant 0xd1 |
| | | | | MMU_ENG_ID_BAR2_FN18 |  | constant 0xd2 |
| | | | | MMU_ENG_ID_BAR2_FN19 |  | constant 0xd3 |
| | | | | MMU_ENG_ID_BAR2_FN20 |  | constant 0xd4 |
| | | | | MMU_ENG_ID_BAR2_FN21 |  | constant 0xd5 |
| | | | | MMU_ENG_ID_BAR2_FN22 |  | constant 0xd6 |
| | | | | MMU_ENG_ID_BAR2_FN23 |  | constant 0xd7 |
| | | | | MMU_ENG_ID_BAR2_FN24 |  | constant 0xd8 |
| | | | | MMU_ENG_ID_BAR2_FN25 |  | constant 0xd9 |
| | | | | MMU_ENG_ID_BAR2_FN26 |  | constant 0xda |
| | | | | MMU_ENG_ID_BAR2_FN27 |  | constant 0xdb |
| | | | | MMU_ENG_ID_BAR2_FN28 |  | constant 0xdc |
| | | | | MMU_ENG_ID_BAR2_FN29 |  | constant 0xdd |
| | | | | MMU_ENG_ID_BAR2_FN30 |  | constant 0xde |
| | | | | MMU_ENG_ID_BAR2_FN31 |  | constant 0xdf |
| | | | | MMU_ENG_ID_BAR2_FN32 |  | constant 0xe0 |
| | | | | MMU_ENG_ID_BAR2_FN33 |  | constant 0xe1 |
| | | | | MMU_ENG_ID_BAR2_FN34 |  | constant 0xe2 |
| | | | | MMU_ENG_ID_BAR2_FN35 |  | constant 0xe3 |
| | | | | MMU_ENG_ID_BAR2_FN36 |  | constant 0xe4 |
| | | | | MMU_ENG_ID_BAR2_FN37 |  | constant 0xe5 |
| | | | | MMU_ENG_ID_BAR2_FN38 |  | constant 0xe6 |
| | | | | MMU_ENG_ID_BAR2_FN39 |  | constant 0xe7 |
| | | | | MMU_ENG_ID_BAR2_FN40 |  | constant 0xe8 |
| | | | | MMU_ENG_ID_BAR2_FN41 |  | constant 0xe9 |
| | | | | MMU_ENG_ID_BAR2_FN42 |  | constant 0xea |
| | | | | MMU_ENG_ID_BAR2_FN43 |  | constant 0xeb |
| | | | | MMU_ENG_ID_BAR2_FN44 |  | constant 0xec |
| | | | | MMU_ENG_ID_BAR2_FN45 |  | constant 0xed |
| | | | | MMU_ENG_ID_BAR2_FN46 |  | constant 0xee |
| | | | | MMU_ENG_ID_BAR2_FN47 |  | constant 0xef |
| | | | | MMU_ENG_ID_BAR2_FN48 |  | constant 0xf0 |
| | | | | MMU_ENG_ID_BAR2_FN49 |  | constant 0xf1 |
| | | | | MMU_ENG_ID_BAR2_FN50 |  | constant 0xf2 |
| | | | | MMU_ENG_ID_BAR2_FN51 |  | constant 0xf3 |
| | | | | MMU_ENG_ID_BAR2_FN52 |  | constant 0xf4 |
| | | | | MMU_ENG_ID_BAR2_FN53 |  | constant 0xf5 |
| | | | | MMU_ENG_ID_BAR2_FN54 |  | constant 0xf6 |
| | | | | MMU_ENG_ID_BAR2_FN55 |  | constant 0xf7 |
| | | | | MMU_ENG_ID_BAR2_FN56 |  | constant 0xf8 |
| | | | | MMU_ENG_ID_BAR2_FN57 |  | constant 0xf9 |
| | | | | MMU_ENG_ID_BAR2_FN58 |  | constant 0xfa |
| | | | | MMU_ENG_ID_BAR2_FN59 |  | constant 0xfb |
| | | | | MMU_ENG_ID_BAR2_FN60 |  | constant 0xfc |
| | | | | MMU_ENG_ID_BAR2_FN61 |  | constant 0xfd |
| | | | | MMU_ENG_ID_BAR2_FN62 |  | constant 0xfe |
| | | | | MMU_ENG_ID_BAR2_FN63 |  | constant 0xff |
| | | | 4:0 | FAULT_TYPE |  | [16 values](#ga100-nv_pfault_fault_type) |
| | | | 14:8 | CLIENT |  | [217 values](#ga100-nv_pfault_client) |
| | | | 19:16 | ACCESS_TYPE |  | [14 values](#ga100-nv_pfault_access_type) |
| | | | 20 | MMU_CLIENT_TYPE |  | GPC=0, HUB=1 |
| | | | 28:24 | GPC_ID |  |  |
| | | | 29 | PROTECTED_MODE |  |  |
| | | | 30 | REPLAYABLE_FAULT_EN |  |  |
| | | | 31 | VALID |  |  |

#### ga100 NV_PFAULT_FAULT_TYPE

| Value | Name |
|---|---|
| 0x0 | PDE |
| 0x1 | PDE_SIZE |
| 0x2 | PTE |
| 0x3 | VA_LIMIT_VIOLATION |
| 0x4 | UNBOUND_INST_BLOCK |
| 0x5 | PRIV_VIOLATION |
| 0x6 | RO_VIOLATION |
| 0x7 | WO_VIOLATION |
| 0x8 | PITCH_MASK_VIOLATION |
| 0x9 | WORK_CREATION |
| 0xa | UNSUPPORTED_APERTURE |
| 0xb | COMPRESSION_FAILURE |
| 0xc | UNSUPPORTED_KIND |
| 0xd | REGION_VIOLATION |
| 0xe | POISONED |
| 0xf | ATOMIC_VIOLATION |

#### ga100 NV_PFAULT_CLIENT

| Value | Name |
|---|---|
| 0x0 | GPC_T1_0 |
| 0x1 | GPC_T1_1 |
| 0x2 | GPC_T1_2 |
| 0x3 | GPC_T1_3 |
| 0x4 | GPC_T1_4 |
| 0x5 | GPC_T1_5 |
| 0x6 | GPC_T1_6 |
| 0x7 | GPC_T1_7 |
| 0x8 | GPC_PE_0 |
| 0x9 | GPC_PE_1 |
| 0xa | GPC_PE_2 |
| 0xb | GPC_PE_3 |
| 0xc | GPC_PE_4 |
| 0xd | GPC_PE_5 |
| 0xe | GPC_PE_6 |
| 0xf | GPC_PE_7 |
| 0x10 | GPC_RAST |
| 0x11 | GPC_GCC |
| 0x12 | GPC_GPCCS |
| 0x13 | GPC_PROP_0 |
| 0x14 | GPC_PROP_1 |
| 0x15 | GPC_PROP_2 |
| 0x16 | GPC_PROP_3 |
| 0x21 | GPC_T1_8 |
| 0x22 | GPC_T1_9 |
| 0x23 | GPC_T1_10 |
| 0x24 | GPC_T1_11 |
| 0x25 | GPC_T1_12 |
| 0x26 | GPC_T1_13 |
| 0x27 | GPC_T1_14 |
| 0x28 | GPC_T1_15 |
| 0x29 | GPC_TPCCS_0 |
| 0x2a | GPC_TPCCS_1 |
| 0x2b | GPC_TPCCS_2 |
| 0x2c | GPC_TPCCS_3 |
| 0x2d | GPC_TPCCS_4 |
| 0x2e | GPC_TPCCS_5 |
| 0x2f | GPC_TPCCS_6 |
| 0x30 | GPC_TPCCS_7 |
| 0x31 | GPC_PE_8 |
| 0x32 | GPC_PE_9 |
| 0x33 | GPC_TPCCS_8 |
| 0x34 | GPC_TPCCS_9 |
| 0x35 | GPC_T1_16 |
| 0x36 | GPC_T1_17 |
| 0x37 | GPC_T1_18 |
| 0x38 | GPC_T1_19 |
| 0x39 | GPC_PE_10 |
| 0x3a | GPC_PE_11 |
| 0x3b | GPC_TPCCS_10 |
| 0x3c | GPC_TPCCS_11 |
| 0x3d | GPC_T1_20 |
| 0x3e | GPC_T1_21 |
| 0x3f | GPC_T1_22 |
| 0x40 | GPC_T1_23 |
| 0x41 | GPC_PE_12 |
| 0x42 | GPC_PE_13 |
| 0x43 | GPC_TPCCS_12 |
| 0x44 | GPC_TPCCS_13 |
| 0x45 | GPC_T1_24 |
| 0x46 | GPC_T1_25 |
| 0x47 | GPC_T1_26 |
| 0x48 | GPC_T1_27 |
| 0x49 | GPC_PE_14 |
| 0x4a | GPC_PE_15 |
| 0x4b | GPC_TPCCS_14 |
| 0x4c | GPC_TPCCS_15 |
| 0x4d | GPC_T1_28 |
| 0x4e | GPC_T1_29 |
| 0x4f | GPC_T1_30 |
| 0x50 | GPC_T1_31 |
| 0x51 | GPC_PE_16 |
| 0x52 | GPC_PE_17 |
| 0x53 | GPC_TPCCS_16 |
| 0x54 | GPC_TPCCS_17 |
| 0x55 | GPC_T1_32 |
| 0x56 | GPC_T1_33 |
| 0x57 | GPC_T1_34 |
| 0x58 | GPC_T1_35 |
| 0x59 | GPC_PE_18 |
| 0x5a | GPC_PE_19 |
| 0x5b | GPC_TPCCS_18 |
| 0x5c | GPC_TPCCS_19 |
| 0x5d | GPC_T1_36 |
| 0x5e | GPC_T1_37 |
| 0x5f | GPC_T1_38 |
| 0x60 | GPC_T1_39 |
| 0x70 | GPC_ROP_0 |
| 0x71 | GPC_ROP_1 |
| 0x72 | GPC_ROP_2 |
| 0x73 | GPC_ROP_3 |
| 0x17 | GPC_GPM |
| 0x18 | GPC_LTP_UTLB_0 |
| 0x19 | GPC_LTP_UTLB_1 |
| 0x1a | GPC_LTP_UTLB_2 |
| 0x1b | GPC_LTP_UTLB_3 |
| 0x1c | GPC_LTP_UTLB_4 |
| 0x1d | GPC_LTP_UTLB_5 |
| 0x1e | GPC_LTP_UTLB_6 |
| 0x1f | GPC_LTP_UTLB_7 |
| 0x20 | GPC_RGG_UTLB |
| 0x31 | GPC_LTP_UTLB_8 |
| 0x32 | GPC_LTP_UTLB_9 |
| 0x33 | GPC_LTP_UTLB_10 |
| 0x34 | GPC_LTP_UTLB_11 |
| 0x35 | GPC_LTP_UTLB_12 |
| 0x36 | GPC_LTP_UTLB_13 |
| 0x37 | GPC_LTP_UTLB_14 |
| 0x38 | GPC_LTP_UTLB_15 |
| 0x0 | HUB_VIP |
| 0x1 | HUB_CE0 |
| 0x2 | HUB_CE1 |
| 0x3 | HUB_DNISO |
| 0x3 | HUB_DISPNISO |
| 0x4 | HUB_FE0 |
| 0x4 | HUB_FE |
| 0x5 | HUB_FECS0 |
| 0x5 | HUB_FECS |
| 0x6 | HUB_HOST |
| 0x7 | HUB_HOST_CPU |
| 0x8 | HUB_HOST_CPU_NB |
| 0x9 | HUB_ISO |
| 0xa | HUB_MMU |
| 0xb | HUB_NVDEC0 |
| 0xb | HUB_NVDEC |
| 0xd | HUB_NVENC1 |
| 0xe | HUB_NISO |
| 0xe | HUB_ACTRS |
| 0xf | HUB_P2P |
| 0x10 | HUB_PD |
| 0x11 | HUB_PERF0 |
| 0x11 | HUB_PERF |
| 0x12 | HUB_PMU |
| 0x13 | HUB_RASTERTWOD |
| 0x14 | HUB_SCC |
| 0x15 | HUB_SCC_NB |
| 0x16 | HUB_SEC |
| 0x17 | HUB_SSYNC |
| 0x18 | HUB_GRCOPY |
| 0x18 | HUB_CE2 |
| 0x19 | HUB_XV |
| 0x1a | HUB_MMU_NB |
| 0x1b | HUB_NVENC0 |
| 0x1b | HUB_NVENC |
| 0x1c | HUB_DFALCON |
| 0x1d | HUB_SKED0 |
| 0x1d | HUB_SKED |
| 0x1e | HUB_AFALCON |
| 0x1f | HUB_DONT_CARE |
| 0x20 | HUB_HSCE0 |
| 0x21 | HUB_HSCE1 |
| 0x22 | HUB_HSCE2 |
| 0x23 | HUB_HSCE3 |
| 0x24 | HUB_HSCE4 |
| 0x25 | HUB_HSCE5 |
| 0x26 | HUB_HSCE6 |
| 0x27 | HUB_HSCE7 |
| 0x28 | HUB_HSCE8 |
| 0x29 | HUB_HSCE9 |
| 0x2a | HUB_HSHUB |
| 0x2b | HUB_PTP_X0 |
| 0x2c | HUB_PTP_X1 |
| 0x2d | HUB_PTP_X2 |
| 0x2e | HUB_PTP_X3 |
| 0x2f | HUB_PTP_X4 |
| 0x30 | HUB_PTP_X5 |
| 0x31 | HUB_PTP_X6 |
| 0x32 | HUB_PTP_X7 |
| 0x33 | HUB_NVENC2 |
| 0x34 | HUB_VPR_SCRUBBER0 |
| 0x35 | HUB_VPR_SCRUBBER1 |
| 0x36 | HUB_DWBIF |
| 0x37 | HUB_FBFALCON |
| 0x38 | HUB_CE_SHIM |
| 0x39 | HUB_GSP |
| 0x3a | HUB_NVDEC1 |
| 0x3b | HUB_NVDEC2 |
| 0x3c | HUB_NVJPG0 |
| 0x3d | HUB_NVDEC3 |
| 0x3e | HUB_NVDEC4 |
| 0x3f | HUB_OFA0 |
| 0x40 | HUB_HSCE10 |
| 0x41 | HUB_HSCE11 |
| 0x42 | HUB_HSCE12 |
| 0x43 | HUB_HSCE13 |
| 0x44 | HUB_HSCE14 |
| 0x45 | HUB_HSCE15 |
| 0x46 | HUB_PTP_X8 |
| 0x47 | HUB_PTP_X9 |
| 0x48 | HUB_PTP_X10 |
| 0x49 | HUB_PTP_X11 |
| 0x4a | HUB_PTP_X12 |
| 0x4b | HUB_PTP_X13 |
| 0x4c | HUB_PTP_X14 |
| 0x4d | HUB_PTP_X15 |
| 0x4e | HUB_FE1 |
| 0x4f | HUB_FE2 |
| 0x50 | HUB_FE3 |
| 0x51 | HUB_FE4 |
| 0x52 | HUB_FE5 |
| 0x53 | HUB_FE6 |
| 0x54 | HUB_FE7 |
| 0x55 | HUB_FECS1 |
| 0x56 | HUB_FECS2 |
| 0x57 | HUB_FECS3 |
| 0x58 | HUB_FECS4 |
| 0x59 | HUB_FECS5 |
| 0x5a | HUB_FECS6 |
| 0x5b | HUB_FECS7 |
| 0x5c | HUB_SKED1 |
| 0x5d | HUB_SKED2 |
| 0x5e | HUB_SKED3 |
| 0x5f | HUB_SKED4 |
| 0x60 | HUB_SKED5 |
| 0x61 | HUB_SKED6 |
| 0x62 | HUB_SKED7 |
| 0x63 | HUB_ESC |

#### ga100 NV_PFAULT_ACCESS_TYPE

| Value | Name |
|---|---|
| 0x0 | READ |
| 0x1 | WRITE |
| 0x2 | ATOMIC |
| 0x3 | PREFETCH |
| 0x0 | VIRT_READ |
| 0x1 | VIRT_WRITE |
| 0x2 | VIRT_ATOMIC |
| 0x2 | VIRT_ATOMIC_STRONG |
| 0x3 | VIRT_PREFETCH |
| 0x4 | VIRT_ATOMIC_WEAK |
| 0x8 | PHYS_READ |
| 0x9 | PHYS_WRITE |
| 0xa | PHYS_ATOMIC |
| 0xb | PHYS_PREFETCH |

## GH100 fault identifiers (dev_fault.h)

MMU engine IDs (`NV_PFAULT_MMU_ENG_ID_*`) appear in fault buffer entries and the fault registers (info0 bits 7:0 on
TU102; see the main document). Client IDs (`NV_PFAULT_CLIENT_GPC_*`, `NV_PFAULT_CLIENT_HUB_*`) are the client field
of a fault entry, interpreted by the hub bit. Fault types and access types follow.
GH100 renumbers part of these lists; use the table of the chip being driven.

| Offset | Register / structure | Access | Bits | Field | Access | Values |
|---|---|---|---|---|---|---|
| (structure) | NV_PFAULT | `----G` | | | | |
| | | | | MMU_ENG_ID_GRAPHICS |  | constant 0x180 |
| | | | | MMU_ENG_ID_DISPLAY |  | constant 1 |
| | | | | MMU_ENG_ID_GSP |  | constant 2 |
| | | | | MMU_ENG_ID_IFB |  | constant 0x37 |
| | | | | MMU_ENG_ID_FLA |  | constant 4 |
| | | | | MMU_ENG_ID_BAR1 |  | constant 0x100 |
| | | | | MMU_ENG_ID_BAR2 |  | constant 0x140 |
| | | | | MMU_ENG_ID_SEC |  | constant 6 |
| | | | | MMU_ENG_ID_FSP |  | constant 7 |
| | | | | MMU_ENG_ID_PERF |  | constant 0xa |
| | | | | MMU_ENG_ID_PERF0 |  | constant 0xa |
| | | | | MMU_ENG_ID_PERF1 |  | constant 0xb |
| | | | | MMU_ENG_ID_PERF2 |  | constant 0xc |
| | | | | MMU_ENG_ID_PERF3 |  | constant 0xd |
| | | | | MMU_ENG_ID_PERF4 |  | constant 0xe |
| | | | | MMU_ENG_ID_PERF5 |  | constant 0xf |
| | | | | MMU_ENG_ID_PERF6 |  | constant 0x10 |
| | | | | MMU_ENG_ID_PERF7 |  | constant 0x11 |
| | | | | MMU_ENG_ID_PERF8 |  | constant 0x12 |
| | | | | MMU_ENG_ID_NVDEC |  | constant 0x13 |
| | | | | MMU_ENG_ID_NVDEC0 |  | constant 0x13 |
| | | | | MMU_ENG_ID_NVDEC1 |  | constant 0x14 |
| | | | | MMU_ENG_ID_NVDEC2 |  | constant 0x15 |
| | | | | MMU_ENG_ID_NVDEC3 |  | constant 0x16 |
| | | | | MMU_ENG_ID_NVDEC4 |  | constant 0x17 |
| | | | | MMU_ENG_ID_NVDEC5 |  | constant 0x18 |
| | | | | MMU_ENG_ID_NVDEC6 |  | constant 0x19 |
| | | | | MMU_ENG_ID_NVDEC7 |  | constant 0x1a |
| | | | | MMU_ENG_ID_NVJPG0 |  | constant 0x1b |
| | | | | MMU_ENG_ID_NVJPG1 |  | constant 0x1c |
| | | | | MMU_ENG_ID_NVJPG2 |  | constant 0x1d |
| | | | | MMU_ENG_ID_NVJPG3 |  | constant 0x1e |
| | | | | MMU_ENG_ID_NVJPG4 |  | constant 0x1f |
| | | | | MMU_ENG_ID_NVJPG5 |  | constant 0x20 |
| | | | | MMU_ENG_ID_NVJPG6 |  | constant 0x21 |
| | | | | MMU_ENG_ID_NVJPG7 |  | constant 0x22 |
| | | | | MMU_ENG_ID_GRCOPY |  | constant 0x2b |
| | | | | MMU_ENG_ID_CE0 |  | constant 0x2b |
| | | | | MMU_ENG_ID_CE1 |  | constant 0x2c |
| | | | | MMU_ENG_ID_CE2 |  | constant 0x2d |
| | | | | MMU_ENG_ID_CE3 |  | constant 0x2e |
| | | | | MMU_ENG_ID_CE4 |  | constant 0x2f |
| | | | | MMU_ENG_ID_CE5 |  | constant 0x30 |
| | | | | MMU_ENG_ID_CE6 |  | constant 0x31 |
| | | | | MMU_ENG_ID_CE7 |  | constant 0x32 |
| | | | | MMU_ENG_ID_CE8 |  | constant 0x33 |
| | | | | MMU_ENG_ID_CE9 |  | constant 0x34 |
| | | | | MMU_ENG_ID_PWR_PMU |  | constant 5 |
| | | | | MMU_ENG_ID_PTP |  | constant 3 |
| | | | | MMU_ENG_ID_NVENC0 |  | constant 0x23 |
| | | | | MMU_ENG_ID_NVENC1 |  | constant 0x24 |
| | | | | MMU_ENG_ID_NVENC2 |  | constant 0x25 |
| | | | | MMU_ENG_ID_OFA0 |  | constant 0x35 |
| | | | | MMU_ENG_ID_PHYSICAL |  | constant 0x38 |
| | | | | MMU_ENG_ID_HOST0 |  | constant 0x40 |
| | | | | MMU_ENG_ID_HOST1 |  | constant 0x41 |
| | | | | MMU_ENG_ID_HOST2 |  | constant 0x42 |
| | | | | MMU_ENG_ID_HOST3 |  | constant 0x43 |
| | | | | MMU_ENG_ID_HOST4 |  | constant 0x44 |
| | | | | MMU_ENG_ID_HOST5 |  | constant 0x45 |
| | | | | MMU_ENG_ID_HOST6 |  | constant 0x46 |
| | | | | MMU_ENG_ID_HOST7 |  | constant 0x47 |
| | | | | MMU_ENG_ID_HOST8 |  | constant 0x48 |
| | | | | MMU_ENG_ID_HOST9 |  | constant 0x49 |
| | | | | MMU_ENG_ID_HOST10 |  | constant 0x4a |
| | | | | MMU_ENG_ID_HOST11 |  | constant 0x4b |
| | | | | MMU_ENG_ID_HOST12 |  | constant 0x4c |
| | | | | MMU_ENG_ID_HOST13 |  | constant 0x4d |
| | | | | MMU_ENG_ID_HOST14 |  | constant 0x4e |
| | | | | MMU_ENG_ID_HOST15 |  | constant 0x4f |
| | | | | MMU_ENG_ID_HOST16 |  | constant 0x50 |
| | | | | MMU_ENG_ID_HOST17 |  | constant 0x51 |
| | | | | MMU_ENG_ID_HOST18 |  | constant 0x52 |
| | | | | MMU_ENG_ID_HOST19 |  | constant 0x53 |
| | | | | MMU_ENG_ID_HOST20 |  | constant 0x54 |
| | | | | MMU_ENG_ID_HOST21 |  | constant 0x55 |
| | | | | MMU_ENG_ID_HOST22 |  | constant 0x56 |
| | | | | MMU_ENG_ID_HOST23 |  | constant 0x57 |
| | | | | MMU_ENG_ID_HOST24 |  | constant 0x58 |
| | | | | MMU_ENG_ID_HOST25 |  | constant 0x59 |
| | | | | MMU_ENG_ID_HOST26 |  | constant 0x5a |
| | | | | MMU_ENG_ID_HOST27 |  | constant 0x5b |
| | | | | MMU_ENG_ID_HOST28 |  | constant 0x5c |
| | | | | MMU_ENG_ID_HOST29 |  | constant 0x5d |
| | | | | MMU_ENG_ID_HOST30 |  | constant 0x5e |
| | | | | MMU_ENG_ID_HOST31 |  | constant 0x5f |
| | | | | MMU_ENG_ID_HOST32 |  | constant 0x60 |
| | | | | MMU_ENG_ID_HOST33 |  | constant 0x61 |
| | | | | MMU_ENG_ID_HOST34 |  | constant 0x62 |
| | | | | MMU_ENG_ID_HOST35 |  | constant 0x63 |
| | | | | MMU_ENG_ID_HOST36 |  | constant 0x64 |
| | | | | MMU_ENG_ID_HOST37 |  | constant 0x65 |
| | | | | MMU_ENG_ID_HOST38 |  | constant 0x66 |
| | | | | MMU_ENG_ID_HOST39 |  | constant 0x67 |
| | | | | MMU_ENG_ID_HOST40 |  | constant 0x68 |
| | | | | MMU_ENG_ID_HOST41 |  | constant 0x69 |
| | | | | MMU_ENG_ID_HOST42 |  | constant 0x6a |
| | | | | MMU_ENG_ID_HOST43 |  | constant 0x6b |
| | | | | MMU_ENG_ID_HOST44 |  | constant 0x6c |
| | | | | MMU_ENG_ID_BAR1_FN0 |  | constant 0x100 |
| | | | | MMU_ENG_ID_BAR1_FN1 |  | constant 0x101 |
| | | | | MMU_ENG_ID_BAR1_FN2 |  | constant 0x102 |
| | | | | MMU_ENG_ID_BAR1_FN3 |  | constant 0x103 |
| | | | | MMU_ENG_ID_BAR1_FN4 |  | constant 0x104 |
| | | | | MMU_ENG_ID_BAR1_FN5 |  | constant 0x105 |
| | | | | MMU_ENG_ID_BAR1_FN6 |  | constant 0x106 |
| | | | | MMU_ENG_ID_BAR1_FN7 |  | constant 0x107 |
| | | | | MMU_ENG_ID_BAR1_FN8 |  | constant 0x108 |
| | | | | MMU_ENG_ID_BAR1_FN9 |  | constant 0x109 |
| | | | | MMU_ENG_ID_BAR1_FN10 |  | constant 0x10a |
| | | | | MMU_ENG_ID_BAR1_FN11 |  | constant 0x10b |
| | | | | MMU_ENG_ID_BAR1_FN12 |  | constant 0x10c |
| | | | | MMU_ENG_ID_BAR1_FN13 |  | constant 0x10d |
| | | | | MMU_ENG_ID_BAR1_FN14 |  | constant 0x10e |
| | | | | MMU_ENG_ID_BAR1_FN15 |  | constant 0x10f |
| | | | | MMU_ENG_ID_BAR1_FN16 |  | constant 0x110 |
| | | | | MMU_ENG_ID_BAR1_FN17 |  | constant 0x111 |
| | | | | MMU_ENG_ID_BAR1_FN18 |  | constant 0x112 |
| | | | | MMU_ENG_ID_BAR1_FN19 |  | constant 0x113 |
| | | | | MMU_ENG_ID_BAR1_FN20 |  | constant 0x114 |
| | | | | MMU_ENG_ID_BAR1_FN21 |  | constant 0x115 |
| | | | | MMU_ENG_ID_BAR1_FN22 |  | constant 0x116 |
| | | | | MMU_ENG_ID_BAR1_FN23 |  | constant 0x117 |
| | | | | MMU_ENG_ID_BAR1_FN24 |  | constant 0x118 |
| | | | | MMU_ENG_ID_BAR1_FN25 |  | constant 0x119 |
| | | | | MMU_ENG_ID_BAR1_FN26 |  | constant 0x11a |
| | | | | MMU_ENG_ID_BAR1_FN27 |  | constant 0x11b |
| | | | | MMU_ENG_ID_BAR1_FN28 |  | constant 0x11c |
| | | | | MMU_ENG_ID_BAR1_FN29 |  | constant 0x11d |
| | | | | MMU_ENG_ID_BAR1_FN30 |  | constant 0x11e |
| | | | | MMU_ENG_ID_BAR1_FN31 |  | constant 0x11f |
| | | | | MMU_ENG_ID_BAR1_FN32 |  | constant 0x120 |
| | | | | MMU_ENG_ID_BAR1_FN33 |  | constant 0x121 |
| | | | | MMU_ENG_ID_BAR1_FN34 |  | constant 0x122 |
| | | | | MMU_ENG_ID_BAR1_FN35 |  | constant 0x123 |
| | | | | MMU_ENG_ID_BAR1_FN36 |  | constant 0x124 |
| | | | | MMU_ENG_ID_BAR1_FN37 |  | constant 0x125 |
| | | | | MMU_ENG_ID_BAR1_FN38 |  | constant 0x126 |
| | | | | MMU_ENG_ID_BAR1_FN39 |  | constant 0x127 |
| | | | | MMU_ENG_ID_BAR1_FN40 |  | constant 0x128 |
| | | | | MMU_ENG_ID_BAR1_FN41 |  | constant 0x129 |
| | | | | MMU_ENG_ID_BAR1_FN42 |  | constant 0x12a |
| | | | | MMU_ENG_ID_BAR1_FN43 |  | constant 0x12b |
| | | | | MMU_ENG_ID_BAR1_FN44 |  | constant 0x12c |
| | | | | MMU_ENG_ID_BAR1_FN45 |  | constant 0x12d |
| | | | | MMU_ENG_ID_BAR1_FN46 |  | constant 0x12e |
| | | | | MMU_ENG_ID_BAR1_FN47 |  | constant 0x12f |
| | | | | MMU_ENG_ID_BAR1_FN48 |  | constant 0x130 |
| | | | | MMU_ENG_ID_BAR1_FN49 |  | constant 0x131 |
| | | | | MMU_ENG_ID_BAR1_FN50 |  | constant 0x132 |
| | | | | MMU_ENG_ID_BAR1_FN51 |  | constant 0x133 |
| | | | | MMU_ENG_ID_BAR1_FN52 |  | constant 0x134 |
| | | | | MMU_ENG_ID_BAR1_FN53 |  | constant 0x135 |
| | | | | MMU_ENG_ID_BAR1_FN54 |  | constant 0x136 |
| | | | | MMU_ENG_ID_BAR1_FN55 |  | constant 0x137 |
| | | | | MMU_ENG_ID_BAR1_FN56 |  | constant 0x138 |
| | | | | MMU_ENG_ID_BAR1_FN57 |  | constant 0x139 |
| | | | | MMU_ENG_ID_BAR1_FN58 |  | constant 0x13a |
| | | | | MMU_ENG_ID_BAR1_FN59 |  | constant 0x13b |
| | | | | MMU_ENG_ID_BAR1_FN60 |  | constant 0x13c |
| | | | | MMU_ENG_ID_BAR1_FN61 |  | constant 0x13d |
| | | | | MMU_ENG_ID_BAR1_FN62 |  | constant 0x13e |
| | | | | MMU_ENG_ID_BAR1_FN63 |  | constant 0x13f |
| | | | | MMU_ENG_ID_BAR2_FN0 |  | constant 0x140 |
| | | | | MMU_ENG_ID_BAR2_FN1 |  | constant 0x141 |
| | | | | MMU_ENG_ID_BAR2_FN2 |  | constant 0x142 |
| | | | | MMU_ENG_ID_BAR2_FN3 |  | constant 0x143 |
| | | | | MMU_ENG_ID_BAR2_FN4 |  | constant 0x144 |
| | | | | MMU_ENG_ID_BAR2_FN5 |  | constant 0x145 |
| | | | | MMU_ENG_ID_BAR2_FN6 |  | constant 0x146 |
| | | | | MMU_ENG_ID_BAR2_FN7 |  | constant 0x147 |
| | | | | MMU_ENG_ID_BAR2_FN8 |  | constant 0x148 |
| | | | | MMU_ENG_ID_BAR2_FN9 |  | constant 0x149 |
| | | | | MMU_ENG_ID_BAR2_FN10 |  | constant 0x14a |
| | | | | MMU_ENG_ID_BAR2_FN11 |  | constant 0x14b |
| | | | | MMU_ENG_ID_BAR2_FN12 |  | constant 0x14c |
| | | | | MMU_ENG_ID_BAR2_FN13 |  | constant 0x14d |
| | | | | MMU_ENG_ID_BAR2_FN14 |  | constant 0x14e |
| | | | | MMU_ENG_ID_BAR2_FN15 |  | constant 0x14f |
| | | | | MMU_ENG_ID_BAR2_FN16 |  | constant 0x150 |
| | | | | MMU_ENG_ID_BAR2_FN17 |  | constant 0x151 |
| | | | | MMU_ENG_ID_BAR2_FN18 |  | constant 0x152 |
| | | | | MMU_ENG_ID_BAR2_FN19 |  | constant 0x153 |
| | | | | MMU_ENG_ID_BAR2_FN20 |  | constant 0x154 |
| | | | | MMU_ENG_ID_BAR2_FN21 |  | constant 0x155 |
| | | | | MMU_ENG_ID_BAR2_FN22 |  | constant 0x156 |
| | | | | MMU_ENG_ID_BAR2_FN23 |  | constant 0x157 |
| | | | | MMU_ENG_ID_BAR2_FN24 |  | constant 0x158 |
| | | | | MMU_ENG_ID_BAR2_FN25 |  | constant 0x159 |
| | | | | MMU_ENG_ID_BAR2_FN26 |  | constant 0x15a |
| | | | | MMU_ENG_ID_BAR2_FN27 |  | constant 0x15b |
| | | | | MMU_ENG_ID_BAR2_FN28 |  | constant 0x15c |
| | | | | MMU_ENG_ID_BAR2_FN29 |  | constant 0x15d |
| | | | | MMU_ENG_ID_BAR2_FN30 |  | constant 0x15e |
| | | | | MMU_ENG_ID_BAR2_FN31 |  | constant 0x15f |
| | | | | MMU_ENG_ID_BAR2_FN32 |  | constant 0x160 |
| | | | | MMU_ENG_ID_BAR2_FN33 |  | constant 0x161 |
| | | | | MMU_ENG_ID_BAR2_FN34 |  | constant 0x162 |
| | | | | MMU_ENG_ID_BAR2_FN35 |  | constant 0x163 |
| | | | | MMU_ENG_ID_BAR2_FN36 |  | constant 0x164 |
| | | | | MMU_ENG_ID_BAR2_FN37 |  | constant 0x165 |
| | | | | MMU_ENG_ID_BAR2_FN38 |  | constant 0x166 |
| | | | | MMU_ENG_ID_BAR2_FN39 |  | constant 0x167 |
| | | | | MMU_ENG_ID_BAR2_FN40 |  | constant 0x168 |
| | | | | MMU_ENG_ID_BAR2_FN41 |  | constant 0x169 |
| | | | | MMU_ENG_ID_BAR2_FN42 |  | constant 0x16a |
| | | | | MMU_ENG_ID_BAR2_FN43 |  | constant 0x16b |
| | | | | MMU_ENG_ID_BAR2_FN44 |  | constant 0x16c |
| | | | | MMU_ENG_ID_BAR2_FN45 |  | constant 0x16d |
| | | | | MMU_ENG_ID_BAR2_FN46 |  | constant 0x16e |
| | | | | MMU_ENG_ID_BAR2_FN47 |  | constant 0x16f |
| | | | | MMU_ENG_ID_BAR2_FN48 |  | constant 0x170 |
| | | | | MMU_ENG_ID_BAR2_FN49 |  | constant 0x171 |
| | | | | MMU_ENG_ID_BAR2_FN50 |  | constant 0x172 |
| | | | | MMU_ENG_ID_BAR2_FN51 |  | constant 0x173 |
| | | | | MMU_ENG_ID_BAR2_FN52 |  | constant 0x174 |
| | | | | MMU_ENG_ID_BAR2_FN53 |  | constant 0x175 |
| | | | | MMU_ENG_ID_BAR2_FN54 |  | constant 0x176 |
| | | | | MMU_ENG_ID_BAR2_FN55 |  | constant 0x177 |
| | | | | MMU_ENG_ID_BAR2_FN56 |  | constant 0x178 |
| | | | | MMU_ENG_ID_BAR2_FN57 |  | constant 0x179 |
| | | | | MMU_ENG_ID_BAR2_FN58 |  | constant 0x17a |
| | | | | MMU_ENG_ID_BAR2_FN59 |  | constant 0x17b |
| | | | | MMU_ENG_ID_BAR2_FN60 |  | constant 0x17c |
| | | | | MMU_ENG_ID_BAR2_FN61 |  | constant 0x17d |
| | | | | MMU_ENG_ID_BAR2_FN62 |  | constant 0x17e |
| | | | | MMU_ENG_ID_BAR2_FN63 |  | constant 0x17f |
| | | | 4:0 | FAULT_TYPE |  | [16 values](#gh100-nv_pfault_fault_type) |
| | | | 14:8 | CLIENT |  | [212 values](#gh100-nv_pfault_client) |
| | | | 19:16 | ACCESS_TYPE |  | [14 values](#gh100-nv_pfault_access_type) |
| | | | 20 | MMU_CLIENT_TYPE |  | GPC=0, HUB=1 |
| | | | 28:24 | GPC_ID |  |  |
| | | | 29 | PROTECTED_MODE |  |  |
| | | | 30 | REPLAYABLE_FAULT_EN |  |  |
| | | | 31 | VALID |  |  |

#### gh100 NV_PFAULT_FAULT_TYPE

| Value | Name |
|---|---|
| 0x0 | PDE |
| 0x1 | PDE_SIZE |
| 0x2 | PTE |
| 0x3 | VA_LIMIT_VIOLATION |
| 0x4 | UNBOUND_INST_BLOCK |
| 0x5 | PRIV_VIOLATION |
| 0x6 | RO_VIOLATION |
| 0x7 | WO_VIOLATION |
| 0x8 | PITCH_MASK_VIOLATION |
| 0x9 | WORK_CREATION |
| 0xa | UNSUPPORTED_APERTURE |
| 0xb | COMPRESSION_FAILURE |
| 0xc | UNSUPPORTED_KIND |
| 0xd | REGION_VIOLATION |
| 0xe | POISONED |
| 0xf | ATOMIC_VIOLATION |

#### gh100 NV_PFAULT_CLIENT

| Value | Name |
|---|---|
| 0x0 | GPC_T1_0 |
| 0x1 | GPC_T1_1 |
| 0x2 | GPC_T1_2 |
| 0x3 | GPC_T1_3 |
| 0x4 | GPC_T1_4 |
| 0x5 | GPC_T1_5 |
| 0x6 | GPC_T1_6 |
| 0x7 | GPC_T1_7 |
| 0x8 | GPC_PE_0 |
| 0x9 | GPC_PE_1 |
| 0xa | GPC_PE_2 |
| 0xb | GPC_PE_3 |
| 0xc | GPC_PE_4 |
| 0xd | GPC_PE_5 |
| 0xe | GPC_PE_6 |
| 0xf | GPC_PE_7 |
| 0x10 | GPC_RAST |
| 0x11 | GPC_GCC |
| 0x12 | GPC_GPCCS |
| 0x13 | GPC_PROP_0 |
| 0x14 | GPC_PROP_1 |
| 0x15 | GPC_PROP_2 |
| 0x16 | GPC_PROP_3 |
| 0x21 | GPC_T1_8 |
| 0x22 | GPC_T1_9 |
| 0x23 | GPC_T1_10 |
| 0x24 | GPC_T1_11 |
| 0x25 | GPC_T1_12 |
| 0x26 | GPC_T1_13 |
| 0x27 | GPC_T1_14 |
| 0x28 | GPC_T1_15 |
| 0x29 | GPC_TPCCS_0 |
| 0x2a | GPC_TPCCS_1 |
| 0x2b | GPC_TPCCS_2 |
| 0x2c | GPC_TPCCS_3 |
| 0x2d | GPC_TPCCS_4 |
| 0x2e | GPC_TPCCS_5 |
| 0x2f | GPC_TPCCS_6 |
| 0x30 | GPC_TPCCS_7 |
| 0x31 | GPC_PE_8 |
| 0x32 | GPC_PE_9 |
| 0x33 | GPC_TPCCS_8 |
| 0x34 | GPC_TPCCS_9 |
| 0x35 | GPC_T1_16 |
| 0x36 | GPC_T1_17 |
| 0x37 | GPC_T1_18 |
| 0x38 | GPC_T1_19 |
| 0x39 | GPC_PE_10 |
| 0x3a | GPC_PE_11 |
| 0x3b | GPC_TPCCS_10 |
| 0x3c | GPC_TPCCS_11 |
| 0x3d | GPC_T1_20 |
| 0x3e | GPC_T1_21 |
| 0x3f | GPC_T1_22 |
| 0x40 | GPC_T1_23 |
| 0x41 | GPC_PE_12 |
| 0x42 | GPC_PE_13 |
| 0x43 | GPC_TPCCS_12 |
| 0x44 | GPC_TPCCS_13 |
| 0x45 | GPC_T1_24 |
| 0x46 | GPC_T1_25 |
| 0x47 | GPC_T1_26 |
| 0x48 | GPC_T1_27 |
| 0x49 | GPC_PE_14 |
| 0x4a | GPC_PE_15 |
| 0x4b | GPC_TPCCS_14 |
| 0x4c | GPC_TPCCS_15 |
| 0x4d | GPC_T1_28 |
| 0x4e | GPC_T1_29 |
| 0x4f | GPC_T1_30 |
| 0x50 | GPC_T1_31 |
| 0x51 | GPC_PE_16 |
| 0x52 | GPC_PE_17 |
| 0x53 | GPC_TPCCS_16 |
| 0x54 | GPC_TPCCS_17 |
| 0x55 | GPC_T1_32 |
| 0x56 | GPC_T1_33 |
| 0x57 | GPC_T1_34 |
| 0x58 | GPC_T1_35 |
| 0x59 | GPC_PE_18 |
| 0x5a | GPC_PE_19 |
| 0x5b | GPC_TPCCS_18 |
| 0x5c | GPC_TPCCS_19 |
| 0x5d | GPC_T1_36 |
| 0x5e | GPC_T1_37 |
| 0x5f | GPC_T1_38 |
| 0x60 | GPC_T1_39 |
| 0x70 | GPC_ROP_0 |
| 0x71 | GPC_ROP_1 |
| 0x72 | GPC_ROP_2 |
| 0x73 | GPC_ROP_3 |
| 0x17 | GPC_GPM |
| 0x0 | HUB_VIP |
| 0x1 | HUB_CE0 |
| 0x2 | HUB_CE1 |
| 0x3 | HUB_DNISO |
| 0x3 | HUB_DISPNISO |
| 0x4 | HUB_FE0 |
| 0x4 | HUB_FE |
| 0x5 | HUB_FECS0 |
| 0x5 | HUB_FECS |
| 0x6 | HUB_HOST |
| 0x7 | HUB_HOST_CPU |
| 0x8 | HUB_HOST_CPU_NB |
| 0x9 | HUB_ISO |
| 0xa | HUB_MMU |
| 0xb | HUB_NVDEC0 |
| 0xb | HUB_NVDEC |
| 0xc | HUB_CE3 |
| 0xd | HUB_NVENC1 |
| 0xe | HUB_NISO |
| 0xe | HUB_ACTRS |
| 0xf | HUB_P2P |
| 0x10 | HUB_PD |
| 0x11 | HUB_PERF0 |
| 0x11 | HUB_PERF |
| 0x12 | HUB_PMU |
| 0x13 | HUB_RASTERTWOD |
| 0x14 | HUB_SCC |
| 0x15 | HUB_SCC_NB |
| 0x16 | HUB_SEC |
| 0x17 | HUB_SSYNC |
| 0x18 | HUB_GRCOPY |
| 0x18 | HUB_CE2 |
| 0x19 | HUB_XV |
| 0x1a | HUB_MMU_NB |
| 0x1b | HUB_NVENC0 |
| 0x1b | HUB_NVENC |
| 0x1c | HUB_DFALCON |
| 0x1d | HUB_SKED0 |
| 0x1d | HUB_SKED |
| 0x1e | HUB_AFALCON |
| 0x1f | HUB_DONT_CARE |
| 0x20 | HUB_HSCE0 |
| 0x21 | HUB_HSCE1 |
| 0x22 | HUB_HSCE2 |
| 0x23 | HUB_HSCE3 |
| 0x24 | HUB_HSCE4 |
| 0x25 | HUB_HSCE5 |
| 0x26 | HUB_HSCE6 |
| 0x27 | HUB_HSCE7 |
| 0x28 | HUB_HSCE8 |
| 0x29 | HUB_HSCE9 |
| 0x2a | HUB_HSHUB |
| 0x2b | HUB_PTP_X0 |
| 0x2c | HUB_PTP_X1 |
| 0x2d | HUB_PTP_X2 |
| 0x2e | HUB_PTP_X3 |
| 0x2f | HUB_PTP_X4 |
| 0x30 | HUB_PTP_X5 |
| 0x31 | HUB_PTP_X6 |
| 0x32 | HUB_PTP_X7 |
| 0x33 | HUB_NVENC2 |
| 0x34 | HUB_VPR_SCRUBBER0 |
| 0x35 | HUB_VPR_SCRUBBER1 |
| 0x36 | HUB_DWBIF |
| 0x37 | HUB_FBFALCON |
| 0x38 | HUB_CE_SHIM |
| 0x39 | HUB_GSP |
| 0x3a | HUB_NVDEC1 |
| 0x3b | HUB_NVDEC2 |
| 0x3c | HUB_NVJPG0 |
| 0x3d | HUB_NVDEC3 |
| 0x3e | HUB_NVDEC4 |
| 0x3f | HUB_OFA0 |
| 0x40 | HUB_HSCE10 |
| 0x41 | HUB_HSCE11 |
| 0x42 | HUB_HSCE12 |
| 0x43 | HUB_HSCE13 |
| 0x44 | HUB_HSCE14 |
| 0x45 | HUB_HSCE15 |
| 0x46 | HUB_PTP_X8 |
| 0x47 | HUB_PTP_X9 |
| 0x48 | HUB_PTP_X10 |
| 0x49 | HUB_PTP_X11 |
| 0x4a | HUB_PTP_X12 |
| 0x4b | HUB_PTP_X13 |
| 0x4c | HUB_PTP_X14 |
| 0x4d | HUB_PTP_X15 |
| 0x4e | HUB_FE1 |
| 0x4f | HUB_FE2 |
| 0x50 | HUB_FE3 |
| 0x51 | HUB_FE4 |
| 0x52 | HUB_FE5 |
| 0x53 | HUB_FE6 |
| 0x54 | HUB_FE7 |
| 0x55 | HUB_FECS1 |
| 0x56 | HUB_FECS2 |
| 0x57 | HUB_FECS3 |
| 0x58 | HUB_FECS4 |
| 0x59 | HUB_FECS5 |
| 0x5a | HUB_FECS6 |
| 0x5b | HUB_FECS7 |
| 0x5c | HUB_SKED1 |
| 0x5d | HUB_SKED2 |
| 0x5e | HUB_SKED3 |
| 0x5f | HUB_SKED4 |
| 0x60 | HUB_SKED5 |
| 0x61 | HUB_SKED6 |
| 0x62 | HUB_SKED7 |
| 0x63 | HUB_ESC |
| 0x6f | HUB_NVDEC5 |
| 0x70 | HUB_NVDEC6 |
| 0x71 | HUB_NVDEC7 |
| 0x72 | HUB_NVJPG1 |
| 0x73 | HUB_NVJPG2 |
| 0x74 | HUB_NVJPG3 |
| 0x75 | HUB_NVJPG4 |
| 0x76 | HUB_NVJPG5 |
| 0x77 | HUB_NVJPG6 |
| 0x78 | HUB_NVJPG7 |
| 0x79 | HUB_FSP |

#### gh100 NV_PFAULT_ACCESS_TYPE

| Value | Name |
|---|---|
| 0x0 | READ |
| 0x1 | WRITE |
| 0x2 | ATOMIC |
| 0x3 | PREFETCH |
| 0x0 | VIRT_READ |
| 0x1 | VIRT_WRITE |
| 0x2 | VIRT_ATOMIC |
| 0x2 | VIRT_ATOMIC_STRONG |
| 0x3 | VIRT_PREFETCH |
| 0x4 | VIRT_ATOMIC_WEAK |
| 0x8 | PHYS_READ |
| 0x9 | PHYS_WRITE |
| 0xa | PHYS_ATOMIC |
| 0xb | PHYS_PREFETCH |
