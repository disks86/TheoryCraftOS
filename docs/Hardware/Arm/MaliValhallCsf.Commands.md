# Mali Valhall CSF: command-stream instructions and staging registers

Companion to [MaliValhallCsf.md](MaliValhallCsf.md). This file lists every command-stream (CS) instruction encoding, the enums they
use and the staging-register (SR) maps that the RUN_* instructions read, for architecture v10 to v15.

Source: Mesa 3a97c266 (27.0.0-devel), `src/panfrost/genxml/v10.xml` to `v15.xml`, converted by a script. Items that are identical in
several architecture versions are listed once with the version range. A field "Word w, Bits h:l" means bits h..l of the little-endian
32-bit word w of the 64-bit instruction (word 1 holds bits 63:32, so "Word 1, Bits 31:24" is the opcode in instruction bits 63:56).
Notes carry the generator's default value and modifiers: `shr(n)` means the field stores value >> n, `minus(n)` stores value - n,
`align(n)` means the value must be a multiple of n, `log2` stores log2(value). Register operands are CS register numbers (32-bit
registers; a 64-bit operand names the even register of a pair). Semantics of each instruction are in section 10 of the main document.

### Enum: CS Condition

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Lequal |
| 1 (0x1) | Greater |
| 2 (0x2) | Equal |
| 3 (0x3) | Nequal |
| 4 (0x4) | Less |
| 5 (0x5) | Gequal |
| 6 (0x6) | Always |

### Enum: CS State

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Timestamp |
| 1 (0x1) | Cycle count |
| 2 (0x2) | Disjoint count |
| 3 (0x3) | Error status |

### Enum: CS Heap Operation

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Vertex/Tiler Started |
| 1 (0x1) | Vertex/Tiler Completed |
| 3 (0x3) | Fragment Completed |

### Enum: CS Flush Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 1 (0x1) | Clean |
| 3 (0x3) | Clean and invalidate |

### Enum: CS Other Flush Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 2 (0x2) | Invalidate |

### Enum: CS Sync Scope

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | System |
| 2 (0x2) | CSG |

### Enum: CS Exception Type

Versions: v10-v15

| Value | Name |
|------:|------|
| 2 (0x2) | Tiler OOM |

### Enum: CS Opcode

Versions: v10

| Value | Name |
|------:|------|
| 0 (0x0) | NOP |
| 1 (0x1) | MOVE48 |
| 2 (0x2) | MOVE32 |
| 3 (0x3) | WAIT |
| 4 (0x4) | RUN_COMPUTE |
| 5 (0x5) | RUN_TILING |
| 6 (0x6) | RUN_IDVS |
| 7 (0x7) | RUN_FRAGMENT |
| 8 (0x8) | RUN_FULLSCREEN |
| 9 (0x9) | FINISH_TILING |
| 11 (0xb) | FINISH_FRAGMENT |
| 16 (0x10) | ADD_IMMEDIATE32 |
| 17 (0x11) | ADD_IMMEDIATE64 |
| 18 (0x12) | COMPARE_SELECT32 |
| 20 (0x14) | LOAD_MULTIPLE |
| 21 (0x15) | STORE_MULTIPLE |
| 22 (0x16) | BRANCH |
| 23 (0x17) | SET_SB_ENTRY |
| 24 (0x18) | PROGRESS_WAIT |
| 25 (0x19) | SET_EXCEPTION_HANDLER |
| 32 (0x20) | CALL |
| 33 (0x21) | JUMP |
| 34 (0x22) | REQ_RESOURCE |
| 36 (0x24) | FLUSH_CACHE2 |
| 37 (0x25) | SYNC_ADD32 |
| 38 (0x26) | SYNC_SET32 |
| 39 (0x27) | SYNC_WAIT32 |
| 40 (0x28) | STORE_STATE |
| 41 (0x29) | PROT_REGION |
| 42 (0x2a) | PROGRESS_STORE |
| 43 (0x2b) | PROGRESS_LOAD |
| 44 (0x2c) | RUN_COMPUTE_INDIRECT |
| 47 (0x2f) | ERROR_BARRIER |
| 48 (0x30) | HEAP_SET |
| 49 (0x31) | HEAP_OPERATION |
| 50 (0x32) | TRACE_POINT |
| 51 (0x33) | SYNC_ADD64 |
| 52 (0x34) | SYNC_SET64 |
| 53 (0x35) | SYNC_WAIT64 |

### Enum: CS Opcode

Versions: v11

| Value | Name |
|------:|------|
| 0 (0x0) | NOP |
| 1 (0x1) | MOVE48 |
| 2 (0x2) | MOVE32 |
| 3 (0x3) | WAIT |
| 4 (0x4) | RUN_COMPUTE |
| 6 (0x6) | RUN_IDVS |
| 7 (0x7) | RUN_FRAGMENT |
| 8 (0x8) | RUN_FULLSCREEN |
| 9 (0x9) | FINISH_TILING |
| 11 (0xb) | FINISH_FRAGMENT |
| 16 (0x10) | ADD_IMMEDIATE32 |
| 17 (0x11) | ADD_IMMEDIATE64 |
| 18 (0x12) | COMPARE_SELECT32 |
| 19 (0x13) | LOGIC_OP32 |
| 20 (0x14) | LOAD_MULTIPLE |
| 21 (0x15) | STORE_MULTIPLE |
| 22 (0x16) | BRANCH |
| 23 (0x17) | SET_SB_ENTRY |
| 24 (0x18) | PROGRESS_WAIT |
| 25 (0x19) | SET_EXCEPTION_HANDLER |
| 26 (0x1a) | NEXT_SB_ENTRY |
| 27 (0x1b) | SET_STATE |
| 28 (0x1c) | SET_STATE_IMM32 |
| 30 (0x1e) | SHARED_SB_INC |
| 31 (0x1f) | SHARED_SB_DEC |
| 32 (0x20) | CALL |
| 33 (0x21) | JUMP |
| 34 (0x22) | REQ_RESOURCE |
| 36 (0x24) | FLUSH_CACHE2 |
| 37 (0x25) | SYNC_ADD32 |
| 38 (0x26) | SYNC_SET32 |
| 39 (0x27) | SYNC_WAIT32 |
| 40 (0x28) | STORE_STATE |
| 41 (0x29) | PROT_REGION |
| 42 (0x2a) | PROGRESS_STORE |
| 43 (0x2b) | PROGRESS_LOAD |
| 44 (0x2c) | RUN_COMPUTE_INDIRECT |
| 47 (0x2f) | ERROR_BARRIER |
| 48 (0x30) | HEAP_SET |
| 49 (0x31) | HEAP_OPERATION |
| 50 (0x32) | TRACE_POINT |
| 51 (0x33) | SYNC_ADD64 |
| 52 (0x34) | SYNC_SET64 |
| 53 (0x35) | SYNC_WAIT64 |

### Enum: CS Opcode

Versions: v12

| Value | Name |
|------:|------|
| 0 (0x0) | NOP |
| 1 (0x1) | MOVE48 |
| 2 (0x2) | MOVE32 |
| 3 (0x3) | WAIT |
| 4 (0x4) | RUN_COMPUTE |
| 7 (0x7) | RUN_FRAGMENT |
| 8 (0x8) | RUN_FULLSCREEN |
| 9 (0x9) | FINISH_TILING |
| 11 (0xb) | FINISH_FRAGMENT |
| 12 (0xc) | RUN_IDVS2 |
| 16 (0x10) | ADD_IMMEDIATE32 |
| 17 (0x11) | ADD_IMMEDIATE64 |
| 18 (0x12) | COMPARE_SELECT32 |
| 19 (0x13) | LOGIC_OP32 |
| 20 (0x14) | LOAD_MULTIPLE |
| 21 (0x15) | STORE_MULTIPLE |
| 22 (0x16) | BRANCH |
| 23 (0x17) | SET_SB_ENTRY |
| 24 (0x18) | PROGRESS_WAIT |
| 25 (0x19) | SET_EXCEPTION_HANDLER |
| 26 (0x1a) | NEXT_SB_ENTRY |
| 27 (0x1b) | SET_STATE |
| 28 (0x1c) | SET_STATE_IMM32 |
| 30 (0x1e) | SHARED_SB_INC |
| 31 (0x1f) | SHARED_SB_DEC |
| 32 (0x20) | CALL |
| 33 (0x21) | JUMP |
| 34 (0x22) | REQ_RESOURCE |
| 36 (0x24) | FLUSH_CACHE2 |
| 37 (0x25) | SYNC_ADD32 |
| 38 (0x26) | SYNC_SET32 |
| 39 (0x27) | SYNC_WAIT32 |
| 40 (0x28) | STORE_STATE |
| 41 (0x29) | PROT_REGION |
| 42 (0x2a) | PROGRESS_STORE |
| 43 (0x2b) | PROGRESS_LOAD |
| 44 (0x2c) | RUN_COMPUTE_INDIRECT |
| 47 (0x2f) | ERROR_BARRIER |
| 48 (0x30) | HEAP_SET |
| 49 (0x31) | HEAP_OPERATION |
| 50 (0x32) | TRACE_POINT |
| 51 (0x33) | SYNC_ADD64 |
| 52 (0x34) | SYNC_SET64 |
| 53 (0x35) | SYNC_WAIT64 |

### Enum: CS Opcode

Versions: v13

| Value | Name |
|------:|------|
| 0 (0x0) | NOP |
| 1 (0x1) | MOVE48 |
| 2 (0x2) | MOVE32 |
| 3 (0x3) | WAIT |
| 4 (0x4) | RUN_COMPUTE |
| 7 (0x7) | RUN_FRAGMENT |
| 8 (0x8) | RUN_FULLSCREEN |
| 9 (0x9) | FINISH_TILING |
| 11 (0xb) | FINISH_FRAGMENT |
| 12 (0xc) | RUN_IDVS2 |
| 16 (0x10) | ARITH_IMM32 |
| 17 (0x11) | ARITH_IMM64 |
| 18 (0x12) | ARITH_REG32 |
| 19 (0x13) | LOGIC_OP32 |
| 20 (0x14) | LOAD_MULTIPLE |
| 21 (0x15) | STORE_MULTIPLE |
| 22 (0x16) | BRANCH |
| 23 (0x17) | SET_SB_ENTRY |
| 24 (0x18) | PROGRESS_WAIT |
| 25 (0x19) | SET_EXCEPTION_HANDLER |
| 26 (0x1a) | NEXT_SB_ENTRY |
| 27 (0x1b) | SET_STATE |
| 28 (0x1c) | SET_STATE_IMM32 |
| 30 (0x1e) | SHARED_SB_INC |
| 31 (0x1f) | SHARED_SB_DEC |
| 32 (0x20) | CALL |
| 33 (0x21) | JUMP |
| 34 (0x22) | REQ_RESOURCE |
| 36 (0x24) | FLUSH_CACHE2 |
| 37 (0x25) | SYNC_ADD32 |
| 38 (0x26) | SYNC_SET32 |
| 39 (0x27) | SYNC_WAIT32 |
| 40 (0x28) | STORE_STATE |
| 41 (0x29) | PROT_REGION |
| 42 (0x2a) | PROGRESS_STORE |
| 43 (0x2b) | PROGRESS_LOAD |
| 44 (0x2c) | RUN_COMPUTE_INDIRECT |
| 47 (0x2f) | ERROR_BARRIER |
| 48 (0x30) | HEAP_SET |
| 49 (0x31) | HEAP_OPERATION |
| 50 (0x32) | TRACE_POINT |
| 51 (0x33) | SYNC_ADD64 |
| 52 (0x34) | SYNC_SET64 |
| 53 (0x35) | SYNC_WAIT64 |
| 57 (0x39) | ARITH_REG64 |

### Enum: CS Opcode

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | NOP |
| 1 (0x1) | MOVE48 |
| 2 (0x2) | MOVE32 |
| 3 (0x3) | WAIT |
| 4 (0x4) | RUN_COMPUTE |
| 8 (0x8) | RUN_FULLSCREEN |
| 9 (0x9) | FINISH_TILING |
| 11 (0xb) | FINISH_FRAGMENT |
| 12 (0xc) | RUN_IDVS2 |
| 14 (0xe) | RUN_FRAGMENT2 |
| 16 (0x10) | ARITH_IMM32 |
| 17 (0x11) | ARITH_IMM64 |
| 18 (0x12) | ARITH_REG32 |
| 19 (0x13) | LOGIC_OP32 |
| 20 (0x14) | LOAD_MULTIPLE |
| 21 (0x15) | STORE_MULTIPLE |
| 22 (0x16) | BRANCH |
| 23 (0x17) | SET_SB_ENTRY |
| 25 (0x19) | SET_EXCEPTION_HANDLER |
| 26 (0x1a) | NEXT_SB_ENTRY |
| 27 (0x1b) | SET_STATE |
| 28 (0x1c) | SET_STATE_IMM32 |
| 30 (0x1e) | SHARED_SB_INC |
| 31 (0x1f) | SHARED_SB_DEC |
| 32 (0x20) | CALL |
| 33 (0x21) | JUMP |
| 34 (0x22) | REQ_RESOURCE |
| 36 (0x24) | FLUSH_CACHE2 |
| 37 (0x25) | SYNC_ADD32 |
| 38 (0x26) | SYNC_SET32 |
| 39 (0x27) | SYNC_WAIT32 |
| 40 (0x28) | STORE_STATE |
| 41 (0x29) | PROT_REGION |
| 44 (0x2c) | RUN_COMPUTE_INDIRECT |
| 47 (0x2f) | ERROR_BARRIER |
| 48 (0x30) | HEAP_SET |
| 49 (0x31) | HEAP_OPERATION |
| 50 (0x32) | TRACE_POINT |
| 51 (0x33) | SYNC_ADD64 |
| 52 (0x34) | SYNC_SET64 |
| 53 (0x35) | SYNC_WAIT64 |
| 57 (0x39) | ARITH_REG64 |
| 128 (0x80) | ENOP |

### Enum: CS Progress Increment

Versions: v10-v13

| Value | Name |
|------:|------|
| 0 (0x0) | No Increment |
| 1 (0x1) | Increment |

### CS Base

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 55:0 | Data | hex |  |
| 1 | 31:24 | Opcode | enum CS Opcode |  |

### CS NOP

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 47:0 | Metadata payload | hex |  |
| 1 | 23:16 | Metadata type | hex |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default NOP |

### CS MOVE48

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 47:0 | Immediate | hex |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default MOVE48 |

### CS MOVE32

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | hex |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default MOVE32 |

### CS WAIT

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 31:24 | Opcode | enum CS Opcode | default WAIT |

### CS WAIT

Versions: v11-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 1 | Wait Mode | enum CS Wait Mode | default Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default WAIT |

### CS WAIT

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait mask | hex |  |
| 1 | 1 | Wait Mode | enum CS Wait Mode | default Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default WAIT |

### CS RUN_COMPUTE

Versions: v10-v11; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 13:0 | Task Increment | uint |  |
| 0 | 15:14 | Task Axis | enum Task Axis |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 9:8 | SRT Select | uint |  |
| 1 | 11:10 | SPD Select | uint |  |
| 1 | 13:12 | TSD Select | uint |  |
| 1 | 15:14 | FAU Select | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_COMPUTE |

### CS RUN_COMPUTE

Versions: v12-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 13:0 | Task Increment | uint |  |
| 0 | 15:14 | Task Axis | enum Task Axis |  |
| 0 | 23:16 | Ep Limit | uint |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 9:8 | SRT Select | uint |  |
| 1 | 11:10 | SPD Select | uint |  |
| 1 | 13:12 | TSD Select | uint |  |
| 1 | 15:14 | FAU Select | uint |  |
| 1 | 19:16 | Stage | enum IDVS Pipeline Stage | default Internal |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_COMPUTE |

### CS RUN_COMPUTE

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 13:0 | Task Increment | uint |  |
| 0 | 15:14 | Task Axis | enum Task Axis |  |
| 0 | 23:16 | Ep Limit | uint |  |
| 1 | 9:8 | SRT Select | uint |  |
| 1 | 11:10 | SPD Select | uint |  |
| 1 | 13:12 | TSD Select | uint |  |
| 1 | 15:14 | FAU Select | uint |  |
| 1 | 19:16 | Stage | enum IDVS Pipeline Stage | default Internal |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_COMPUTE |

### CS RUN_TILING

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags Override | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 9:8 | SRT select | uint |  |
| 1 | 11:10 | SPD select | uint |  |
| 1 | 13:12 | TSD select | uint |  |
| 1 | 15:14 | FAU select | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_TILING |

### CS RUN_IDVS

Versions: v10-v11; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags Override | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 1 | Malloc enable | bool |  |
| 1 | 2 | Draw ID register enable | bool |  |
| 1 | 3 | Varying SRT select | bool |  |
| 1 | 4 | Varying FAU select | bool |  |
| 1 | 5 | Varying TSD select | bool |  |
| 1 | 6 | Fragment SRT select | bool |  |
| 1 | 7 | Fragment TSD select | bool |  |
| 1 | 15:8 | Draw ID | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_IDVS |

### CS RUN_FRAGMENT

Versions: v10-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Enable TEM | bool |  |
| 0 | 7:4 | Tile Order | enum Tile Render Order |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_FRAGMENT |

### CS RUN_FULLSCREEN

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags Override | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 15:8 | DCD | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_FULLSCREEN |

### CS RUN_FULLSCREEN

Versions: v11-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags Override | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 15:8 | DCD | uint |  |
| 1 | 23 | Tiler Flags2 Enable | bool | default 1 |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_FULLSCREEN |

### CS RUN_FULLSCREEN

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags Override | hex |  |
| 1 | 15:8 | DCD | uint |  |
| 1 | 23 | Tiler Flags2 Enable | bool | default 1 |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_FULLSCREEN |

### CS FINISH_TILING

Versions: v10-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 31:24 | Opcode | enum CS Opcode | default FINISH_TILING |

### CS FINISH_TILING

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 31:24 | Opcode | enum CS Opcode | default FINISH_TILING |

### CS FINISH_FRAGMENT

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Increment Fragment Completed | bool |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Last Heap Chunk | uint |  |
| 1 | 15:8 | First Heap Chunk | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default FINISH_FRAGMENT |

### CS FINISH_FRAGMENT

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Increment Fragment Completed | bool |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Last Heap Chunk | uint |  |
| 1 | 15:8 | First Heap Chunk | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default FINISH_FRAGMENT |

### CS FINISH_FRAGMENT

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Increment Fragment Completed | bool |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Last Heap Chunk | uint |  |
| 1 | 15:8 | First Heap Chunk | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default FINISH_FRAGMENT |

### CS ADD_IMM32

Versions: v10-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | int |  |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ADD_IMMEDIATE32 |

### CS ADD_IMM32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | int |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default ADD_IMM32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS ADD_IMM64

Versions: v10-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | int |  |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ADD_IMMEDIATE64 |

### CS ADD_IMM64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | int |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default ADD_IMM64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS UMIN32

Versions: v10-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default COMPARE_SELECT32 |

### CS UMIN32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode | default UMIN32 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS LOAD_MULTIPLE

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Offset | int |  |
| 0 | 31:16 | Mask | hex |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 23:16 | Base Register | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOAD_MULTIPLE |

### CS STORE_MULTIPLE

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Offset | int |  |
| 0 | 31:16 | Mask | hex |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 23:16 | Base Register | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default STORE_MULTIPLE |

### CS BRANCH

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Offset | int |  |
| 0 | 31:28 | Condition | enum CS Condition |  |
| 1 | 15:8 | Value | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default BRANCH |

### CS SET_SB_ENTRY

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Endpoint entry | uint |  |
| 0 | 7:4 | Other Entry | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SET_SB_ENTRY |

### CS PROGRESS_WAIT

Versions: v10-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 4:0 | Queue | uint |  |
| 1 | 15:8 | Source | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default PROGRESS_WAIT |

### CS SET_EXCEPTION_HANDLER

Versions: v10-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Exception Type | enum CS Exception Type | default Tiler OOM |
| 1 | 7:0 | Length | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SET_EXCEPTION_HANDLER |

### CS SET_EXCEPTION_HANDLER

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Exception type | enum CS Exception Type | default Tiler OOM |
| 1 | 7:0 | Length | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SET_EXCEPTION_HANDLER |

### CS CALL

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 7:0 | Length | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default CALL |

### CS JUMP

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 7:0 | Length | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default JUMP |

### CS REQ_RESOURCE

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Compute | bool |  |
| 0 | 1 | Fragment | bool |  |
| 0 | 2 | Tiler | bool |  |
| 0 | 3 | IDVS | bool |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default REQ_RESOURCE |

### CS REQ_RESOURCE

Versions: v11-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Compute | bool |  |
| 0 | 1 | Fragment | bool |  |
| 0 | 2 | Tiler | bool |  |
| 0 | 3 | IDVS | bool |  |
| 0 | 4 | RT | bool |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default REQ_RESOURCE |

### CS REQ_RESOURCE

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Compute | bool |  |
| 0 | 1 | Fragment | bool |  |
| 0 | 2 | Tiler | bool |  |
| 0 | 3 | IDVS | bool |  |
| 0 | 4 | RT | bool |  |
| 0 | 5 | Neural | bool |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default REQ_RESOURCE |

### CS FLUSH_CACHE2

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | L2 Flush Mode | enum CS Flush Mode |  |
| 0 | 7:4 | LSC Flush Mode | enum CS Flush Mode |  |
| 0 | 11:8 | Other Flush Mode | enum CS Other Flush Mode |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 15:8 | Latest Flush ID | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default FLUSH_CACHE2 |

### CS FLUSH_CACHE2

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | L2 Flush Mode | enum CS Flush Mode |  |
| 0 | 7:4 | LSC Flush Mode | enum CS Flush Mode |  |
| 0 | 11:8 | Other Flush Mode | enum CS Other Flush Mode |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 15:8 | Latest Flush ID | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default FLUSH_CACHE2 |

### CS FLUSH_CACHE2

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | L2 Flush Mode | enum CS Flush Mode |  |
| 0 | 7:4 | LSC Flush Mode | enum CS Flush Mode |  |
| 0 | 11:8 | Other Flush Mode | enum CS Other Flush Mode |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 15:8 | Latest Flush ID | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default FLUSH_CACHE2 |

### CS SYNC_ADD32

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD32 |

### CS SYNC_ADD32

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD32 |

### CS SYNC_ADD32

Versions: v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD32 |

### CS SYNC_ADD32

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD32 |

### CS SYNC_SET32

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET32 |

### CS SYNC_SET32

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET32 |

### CS SYNC_SET32

Versions: v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET32 |

### CS SYNC_SET32

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET32 |

### CS SYNC_WAIT32

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Reject | bool |  |
| 0 | 31:28 | Condition | enum CS Condition |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_WAIT32 |

### CS STORE_STATE

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Offset | int |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | State | enum CS State |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default STORE_STATE |

### CS STORE_STATE

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Offset | int |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | State | enum CS State |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default STORE_STATE |

### CS STORE_STATE

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Offset | int |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | State | enum CS State |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default STORE_STATE |

### CS PROT_REGION

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Size | uint | stored as value>>3 |
| 1 | 31:24 | Opcode | enum CS Opcode | default PROT_REGION |

### CS PROGRESS_STORE

Versions: v10-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 15:8 | Source | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default PROGRESS_STORE |

### CS PROGRESS_LOAD

Versions: v10-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default PROGRESS_LOAD |

### CS RUN_COMPUTE_INDIRECT

Versions: v10-v11; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Workgroups Per Task | uint |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 9:8 | SRT Select | uint |  |
| 1 | 11:10 | SPD Select | uint |  |
| 1 | 13:12 | TSD Select | uint |  |
| 1 | 15:14 | FAU Select | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_COMPUTE_INDIRECT |

### CS RUN_COMPUTE_INDIRECT

Versions: v12-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Workgroups Per Task | uint |  |
| 0 | 23:16 | Ep Limit | uint |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 9:8 | SRT Select | uint |  |
| 1 | 11:10 | SPD Select | uint |  |
| 1 | 13:12 | TSD Select | uint |  |
| 1 | 15:14 | FAU Select | uint |  |
| 1 | 19:16 | Stage | enum IDVS Pipeline Stage | default Internal |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_COMPUTE_INDIRECT |

### CS RUN_COMPUTE_INDIRECT

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Workgroups Per Task | uint |  |
| 0 | 23:16 | Ep Limit | uint |  |
| 1 | 9:8 | SRT Select | uint |  |
| 1 | 11:10 | SPD Select | uint |  |
| 1 | 13:12 | TSD Select | uint |  |
| 1 | 15:14 | FAU Select | uint |  |
| 1 | 19:16 | Stage | enum IDVS Pipeline Stage | default Internal |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_COMPUTE_INDIRECT |

### CS ERROR_BARRIER

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 31:24 | Opcode | enum CS Opcode | default ERROR_BARRIER |

### CS HEAP_SET

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 15:8 | Address | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default HEAP_SET |

### CS HEAP_OPERATION

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 2:0 | Operation | enum CS Heap Operation |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default HEAP_OPERATION |

### CS HEAP_OPERATION

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 2:0 | Operation | enum CS Heap Operation |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default HEAP_OPERATION |

### CS HEAP_OPERATION

Versions: v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 2:0 | Operation | enum CS Heap Operation |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default HEAP_OPERATION |

### CS HEAP_OPERATION

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait mask | hex |  |
| 1 | 2:0 | Operation | enum CS Heap Operation |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default HEAP_OPERATION |

### CS TRACE_POINT

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Base Register | uint |  |
| 1 | 15:8 | Register count | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default TRACE_POINT |

### CS TRACE_POINT

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Base Register | uint |  |
| 1 | 15:8 | Register count | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default TRACE_POINT |

### CS TRACE_POINT

Versions: v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Base Register | uint |  |
| 1 | 15:8 | Register count | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default TRACE_POINT |

### CS TRACE_POINT

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Wait mask | hex |  |
| 1 | 7:0 | Base Register | uint |  |
| 1 | 15:8 | Register count | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default TRACE_POINT |

### CS SYNC_ADD64

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD64 |

### CS SYNC_ADD64

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD64 |

### CS SYNC_ADD64

Versions: v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD64 |

### CS SYNC_ADD64

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_ADD64 |

### CS SYNC_SET64

Versions: v10; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET64 |

### CS SYNC_SET64

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET64 |

### CS SYNC_SET64

Versions: v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait Mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET64 |

### CS SYNC_SET64

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Propagate | bool |  |
| 0 | 2:1 | Scope | enum CS Sync Scope |  |
| 0 | 31:16 | Wait mask | hex |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 19:16 | Signal slot | uint |  |
| 1 | 20 | Defer Mode | enum CS Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_SET64 |

### CS SYNC_WAIT64

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Error Reject | bool |  |
| 0 | 31:28 | Condition | enum CS Condition |  |
| 1 | 7:0 | Data | uint |  |
| 1 | 15:8 | Address | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SYNC_WAIT64 |

### Enum: COMPUTE SR

Versions: v10

| Value | Name |
|------:|------|
| 0 (0x0) | SRT_0 |
| 2 (0x2) | SRT_1 |
| 4 (0x4) | SRT_2 |
| 6 (0x6) | SRT_3 |
| 8 (0x8) | FAU_0 |
| 10 (0xa) | FAU_1 |
| 12 (0xc) | FAU_2 |
| 14 (0xe) | FAU_3 |
| 16 (0x10) | SPD_0 |
| 18 (0x12) | SPD_1 |
| 20 (0x14) | SPD_2 |
| 22 (0x16) | SPD_3 |
| 24 (0x18) | TSD_0 |
| 26 (0x1a) | TSD_1 |
| 28 (0x1c) | TSD_2 |
| 30 (0x1e) | TSD_3 |
| 32 (0x20) | GLOBAL_ATTRIBUTE_OFFSET |
| 33 (0x21) | WG_SIZE |
| 34 (0x22) | JOB_OFFSET_X |
| 35 (0x23) | JOB_OFFSET_Y |
| 36 (0x24) | JOB_OFFSET_Z |
| 37 (0x25) | JOB_SIZE_X |
| 38 (0x26) | JOB_SIZE_Y |
| 39 (0x27) | JOB_SIZE_Z |

### Enum: COMPUTE SR

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | SRT_0 |
| 2 (0x2) | SRT_1 |
| 4 (0x4) | SRT_2 |
| 6 (0x6) | SRT_3 |
| 8 (0x8) | FAU_0 |
| 10 (0xa) | FAU_1 |
| 12 (0xc) | FAU_2 |
| 14 (0xe) | FAU_3 |
| 16 (0x10) | SPD_0 |
| 18 (0x12) | SPD_1 |
| 20 (0x14) | SPD_2 |
| 22 (0x16) | SPD_3 |
| 24 (0x18) | TSD_0 |
| 26 (0x1a) | TSD_1 |
| 28 (0x1c) | TSD_2 |
| 30 (0x1e) | TSD_3 |
| 32 (0x20) | GLOBAL_ATTRIBUTE_OFFSET |
| 33 (0x21) | WG_SIZE |
| 34 (0x22) | JOB_OFFSET_X |
| 35 (0x23) | JOB_OFFSET_Y |
| 36 (0x24) | JOB_OFFSET_Z |
| 37 (0x25) | JOB_SIZE_X |
| 38 (0x26) | JOB_SIZE_Y |
| 39 (0x27) | JOB_SIZE_Z |
| 62 (0x3e) | ITER_TRACE_ID0 |
| 63 (0x3f) | ITER_TRACE_ID1 |

### Enum: IDVS SR

Versions: v10

| Value | Name |
|------:|------|
| 0 (0x0) | SRT_0 |
| 2 (0x2) | SRT_1 |
| 4 (0x4) | SRT_2 |
| 6 (0x6) | SRT_3 |
| 8 (0x8) | FAU_0 |
| 10 (0xa) | FAU_1 |
| 12 (0xc) | FAU_2 |
| 14 (0xe) | FAU_3 |
| 16 (0x10) | SPD_0 |
| 18 (0x12) | SPD_1 |
| 20 (0x14) | SPD_2 |
| 22 (0x16) | SPD_3 |
| 24 (0x18) | TSD_0 |
| 26 (0x1a) | TSD_1 |
| 28 (0x1c) | TSD_2 |
| 30 (0x1e) | TSD_3 |
| 32 (0x20) | GLOBAL_ATTRIBUTE_OFFSET |
| 33 (0x21) | INDEX_COUNT |
| 34 (0x22) | INSTANCE_COUNT |
| 35 (0x23) | INDEX_OFFSET |
| 36 (0x24) | VERTEX_OFFSET |
| 37 (0x25) | INSTANCE_OFFSET |
| 38 (0x26) | DCD2 |
| 39 (0x27) | INDEX_BUFFER_SIZE |
| 40 (0x28) | TILER_CTX |
| 42 (0x2a) | SCISSOR_BOX |
| 44 (0x2c) | LOW_DEPTH_CLAMP |
| 45 (0x2d) | HIGH_DEPTH_CLAMP |
| 46 (0x2e) | OQ |
| 48 (0x30) | VARY_SIZE |
| 50 (0x32) | BLEND_DESC |
| 52 (0x34) | ZSD |
| 54 (0x36) | INDEX_BUFFER |
| 56 (0x38) | TILER_FLAGS |
| 57 (0x39) | DCD0 |
| 58 (0x3a) | DCD1 |
| 60 (0x3c) | PRIMITIVE_SIZE |

### Enum: IDVS SR

Versions: v11

| Value | Name |
|------:|------|
| 0 (0x0) | SRT_0 |
| 2 (0x2) | SRT_1 |
| 4 (0x4) | SRT_2 |
| 6 (0x6) | SRT_3 |
| 8 (0x8) | FAU_0 |
| 10 (0xa) | FAU_1 |
| 12 (0xc) | FAU_2 |
| 14 (0xe) | FAU_3 |
| 16 (0x10) | SPD_0 |
| 18 (0x12) | SPD_1 |
| 20 (0x14) | SPD_2 |
| 22 (0x16) | SPD_3 |
| 24 (0x18) | TSD_0 |
| 26 (0x1a) | TSD_1 |
| 28 (0x1c) | TSD_2 |
| 30 (0x1e) | TSD_3 |
| 32 (0x20) | GLOBAL_ATTRIBUTE_OFFSET |
| 33 (0x21) | INDEX_COUNT |
| 34 (0x22) | INSTANCE_COUNT |
| 35 (0x23) | INDEX_OFFSET |
| 36 (0x24) | VERTEX_OFFSET |
| 37 (0x25) | INSTANCE_OFFSET |
| 38 (0x26) | DCD2 |
| 39 (0x27) | INDEX_BUFFER_SIZE |
| 40 (0x28) | TILER_CTX |
| 42 (0x2a) | SCISSOR_BOX |
| 44 (0x2c) | LOW_DEPTH_CLAMP |
| 45 (0x2d) | HIGH_DEPTH_CLAMP |
| 46 (0x2e) | OQ |
| 48 (0x30) | VARY_SIZE |
| 50 (0x32) | BLEND_DESC |
| 52 (0x34) | ZSD |
| 54 (0x36) | INDEX_BUFFER |
| 56 (0x38) | TILER_FLAGS |
| 57 (0x39) | DCD0 |
| 58 (0x3a) | DCD1 |
| 60 (0x3c) | PRIMITIVE_SIZE |
| 61 (0x3d) | TILER_FLAGS2 |
| 62 (0x3e) | ITER_TRACE_ID0 |
| 63 (0x3f) | ITER_TRACE_ID1 |

### Enum: IDVS SR

Versions: v12

| Value | Name |
|------:|------|
| 0 (0x0) | VERTEX_SRT |
| 2 (0x2) | FRAGMENT_SRT |
| 8 (0x8) | VERTEX_FAU |
| 10 (0xa) | FRAGMENT_FAU |
| 16 (0x10) | VERTEX_SPD |
| 18 (0x12) | FRAGMENT_SPD |
| 24 (0x18) | VERTEX_TSD |
| 26 (0x1a) | FRAGMENT_TSD |
| 32 (0x20) | GLOBAL_ATTRIBUTE_OFFSET |
| 33 (0x21) | INDEX_COUNT |
| 34 (0x22) | INSTANCE_COUNT |
| 35 (0x23) | INDEX_OFFSET |
| 36 (0x24) | VERTEX_OFFSET |
| 37 (0x25) | INSTANCE_OFFSET |
| 40 (0x28) | TILER_CTX |
| 42 (0x2a) | SCISSOR_BOX |
| 44 (0x2c) | VIEWPORT_HIGH |
| 46 (0x2e) | VIEWPORT_LOW |
| 48 (0x30) | INDEX_BUFFER |
| 50 (0x32) | INDEX_BUFFER_SIZE |
| 51 (0x33) | VARY_SIZE |
| 52 (0x34) | ZSD |
| 54 (0x36) | BLEND_DESC |
| 56 (0x38) | TILER_FLAGS |
| 57 (0x39) | DCD0 |
| 58 (0x3a) | DCD1 |
| 59 (0x3b) | DCD2 |
| 60 (0x3c) | PRIMITIVE_SIZE |
| 61 (0x3d) | TILER_FLAGS2 |
| 62 (0x3e) | ITER_TRACE_ID0 |
| 63 (0x3f) | ITER_TRACE_ID1 |
| 64 (0x40) | OQ |

### Enum: IDVS SR

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | VERTEX_SRT |
| 2 (0x2) | FRAGMENT_SRT |
| 8 (0x8) | VERTEX_FAU |
| 10 (0xa) | FRAGMENT_FAU |
| 16 (0x10) | VERTEX_SPD |
| 18 (0x12) | FRAGMENT_SPD |
| 24 (0x18) | VERTEX_TSD |
| 26 (0x1a) | FRAGMENT_TSD |
| 32 (0x20) | GLOBAL_ATTRIBUTE_OFFSET |
| 33 (0x21) | INDEX_COUNT |
| 34 (0x22) | INSTANCE_COUNT |
| 35 (0x23) | INDEX_OFFSET |
| 36 (0x24) | VERTEX_OFFSET |
| 37 (0x25) | INSTANCE_OFFSET |
| 40 (0x28) | TILER_CTX |
| 42 (0x2a) | SCISSOR_BOX |
| 44 (0x2c) | VIEWPORT_HIGH |
| 46 (0x2e) | VIEWPORT_LOW |
| 48 (0x30) | INDEX_BUFFER |
| 50 (0x32) | INDEX_BUFFER_SIZE |
| 51 (0x33) | VARY_SIZE |
| 52 (0x34) | ZSD |
| 54 (0x36) | BLEND_DESC |
| 56 (0x38) | TILER_FLAGS |
| 57 (0x39) | DCD0 |
| 58 (0x3a) | DCD1 |
| 59 (0x3b) | DCD2 |
| 60 (0x3c) | LINE_WIDTH |
| 61 (0x3d) | TILER_FLAGS2 |
| 62 (0x3e) | ITER_TRACE_ID0 |
| 63 (0x3f) | ITER_TRACE_ID1 |
| 64 (0x40) | OQ |

### Enum: FULLSCREEN SR

Versions: v10-v12

| Value | Name |
|------:|------|
| 40 (0x28) | TILER_CTX |
| 42 (0x2a) | SCISSOR_BOX |
| 56 (0x38) | TILER_FLAGS |

### Enum: FULLSCREEN SR

Versions: v13-v15

| Value | Name |
|------:|------|
| 40 (0x28) | TILER_CTX |
| 42 (0x2a) | SCISSOR_BOX |
| 56 (0x38) | TILER_FLAGS |
| 57 (0x39) | TILER_DCD_FLAGS0 |
| 58 (0x3a) | TILER_DCD_FLAGS1 |
| 59 (0x3b) | TILER_DCD_FLAGS2 |

### Enum: FRAGMENT SR

Versions: v10

| Value | Name |
|------:|------|
| 40 (0x28) | FBD_POINTER |
| 42 (0x2a) | BBOX_MIN |
| 43 (0x2b) | BBOX_MAX |
| 44 (0x2c) | TEM_POINTER |
| 46 (0x2e) | TEM_ROW_STRIDE |

### Enum: FRAGMENT SR

Versions: v11-v13

| Value | Name |
|------:|------|
| 40 (0x28) | FBD_POINTER |
| 42 (0x2a) | BBOX_MIN |
| 43 (0x2b) | BBOX_MAX |
| 44 (0x2c) | TEM_POINTER |
| 46 (0x2e) | TEM_ROW_STRIDE |
| 62 (0x3e) | ITER_TRACE_ID0 |
| 63 (0x3f) | ITER_TRACE_ID1 |

### Enum: FRAGMENT SR

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | ITER_TRACE_ID0 |
| 1 (0x1) | ITER_TRACE_ID1 |
| 2 (0x2) | TEM_POINTER |
| 4 (0x4) | TEM_ROW_STRIDE |
| 5 (0x5) | FLAGS_3 |
| 6 (0x6) | IRD_BUFFER_POINTER_0 |
| 8 (0x8) | IRD_BUFFER_POINTER_1 |
| 10 (0xa) | IRD_BUFFER_POINTER_2 |
| 12 (0xc) | IRD_BUFFER_POINTER_3 |
| 14 (0xe) | IRD_BUFFER_POINTER_4 |
| 16 (0x10) | IRD_BUFFER_POINTER_5 |
| 18 (0x12) | IRD_BUFFER_POINTER_6 |
| 20 (0x14) | IRD_BUFFER_POINTER_7 |
| 22 (0x16) | IRD_BUFFER_POINTER_8 |
| 24 (0x18) | IRD_BUFFER_POINTER_9 |
| 26 (0x1a) | IRD_BUFFER_POINTER_10 |
| 28 (0x1c) | BBOX_MIN |
| 29 (0x1d) | BBOX_MAX |
| 30 (0x1e) | FRAME_SIZE |
| 32 (0x20) | FLAGS_0 |
| 33 (0x21) | FLAGS_1 |
| 34 (0x22) | FLAGS_2 |
| 35 (0x23) | Z_CLEAR |
| 36 (0x24) | TILER_DESCRIPTOR_POINTER |
| 38 (0x26) | RTD_POINTER |
| 40 (0x28) | DBD_POINTER |
| 42 (0x2a) | FRAME_ARG |
| 44 (0x2c) | SAMPLE_POSITION_ARRAY_POINTER |
| 46 (0x2e) | FRAME_SHADER_DCD_POINTER |
| 48 (0x30) | VRS_IMAGE |
| 54 (0x36) | FBD_POINTER |

### Enum: CS Defer Mode

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Defer Immediate |
| 1 (0x1) | Defer Indirect |

### Enum: CS Compute Resources

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Compute |
| 1 (0x1) | Compute |

### Enum: CS Fragment Resources

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Fragment |
| 1 (0x1) | Fragment |

### Enum: CS Tiler Resources

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Tiler |
| 1 (0x1) | Tiler |

### Enum: CS IDVS Resources

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No IDVS |
| 1 (0x1) | IDVS |

### Enum: CS RT Resources

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Ray Tracing |
| 1 (0x1) | Ray Tracing |

### Enum: CS Tiler Map Enable

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No TEM |
| 1 (0x1) | TEM |

### Enum: CS Sync Error Propagate

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Clear |
| 1 (0x1) | Propagate |

### Enum: CS Wait Mode

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Immediate |
| 1 (0x1) | Indirect |

### Enum: CS Logic Op

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | CLEAR |
| 1 (0x1) | AND |
| 2 (0x2) | AND_A_NB |
| 3 (0x3) | MOV_A |
| 4 (0x4) | AND_NA_B |
| 5 (0x5) | MOV_B |
| 6 (0x6) | XOR |
| 7 (0x7) | OR |
| 8 (0x8) | NOR |
| 9 (0x9) | XNOR |
| 10 (0xa) | NOT_B |
| 11 (0xb) | OR_A_NB |
| 12 (0xc) | NOT_A |
| 13 (0xd) | OR_NA_B |
| 14 (0xe) | NAND |
| 15 (0xf) | SET |

### Enum: CS Logic Op Index

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Direct |
| 1 (0x1) | Index |

### Enum: CS Next SB Entry Format

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Index |
| 1 (0x1) | Mask |

### Enum: CS Scoreboard Type

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Change |
| 1 (0x1) | Endpoint |
| 2 (0x2) | Other |
| 3 (0x3) | Deferred |

### Enum: CS Set State Type

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | SB Sel Endpoint |
| 1 (0x1) | SB Sel Other |
| 2 (0x2) | SB Sel Deferred |
| 8 (0x8) | SB Mask Stream |
| 9 (0x9) | SB Mask Wait |

### Enum: CS Shared SB Increment Defer Mode

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Defer Immediate |
| 1 (0x1) | Defer Indirect |

### CS LOGIC_OP32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op |  |
| 0 | 4 | Index | enum CS Logic Op Index | default DIRECT |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### CS NEXT_SB_ENTRY

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 3:0 | SB Type | enum CS Scoreboard Type | default No Change |
| 1 | 4 | Format | enum CS Next SB Entry Format | default Index |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default NEXT_SB_ENTRY |

### CS SET_STATE

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 7:0 | State | enum CS Set State Type |  |
| 1 | 15:8 | Source | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SET_STATE |

### CS SET_STATE_IMM32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Value | uint |  |
| 1 | 7:0 | State | enum CS Set State Type |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SET_STATE_IMM32 |

### CS SHARED_SB_INC

Versions: v11-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | SB Mask | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 19:16 | Shared Entry | uint |  |
| 1 | 20 | Defer Mode | enum CS Shared SB Increment Defer Mode |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SHARED_SB_INC |

### CS SHARED_SB_INC

Versions: v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | SB Mask | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 19:16 | Shared Entry | uint |  |
| 1 | 20 | Defer Mode | enum CS Shared SB Increment Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SHARED_SB_INC |

### CS SHARED_SB_INC

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | SB Mask | hex |  |
| 1 | 19:16 | Shared Entry | uint |  |
| 1 | 20 | Defer Mode | enum CS Shared SB Increment Defer Mode | default Defer Immediate |
| 1 | 31:24 | Opcode | enum CS Opcode | default SHARED_SB_INC |

### CS SHARED_SB_DEC

Versions: v11-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 19:16 | Shared Entry | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SHARED_SB_DEC |

### CS SHARED_SB_DEC

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 19:16 | Shared Entry | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default SHARED_SB_DEC |

### CS MOVE_REG32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op | default MOV_A |
| 0 | 4 | Index | enum CS Logic Op Index | default DIRECT |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### CS AND32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op | default AND |
| 0 | 4 | Index | enum CS Logic Op Index | default DIRECT |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### CS XOR32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op | default XOR |
| 0 | 4 | Index | enum CS Logic Op Index | default DIRECT |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### CS OR32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op | default OR |
| 0 | 4 | Index | enum CS Logic Op Index | default DIRECT |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### CS NOT32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op | default NOT_A |
| 0 | 4 | Index | enum CS Logic Op Index | default DIRECT |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### CS BIT_SET32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op | default OR |
| 0 | 4 | Index | enum CS Logic Op Index | default INDEX |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### CS BIT_CLEAR32

Versions: v11-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Mode | enum CS Logic Op | default AND_A_NB |
| 0 | 4 | Index | enum CS Logic Op Index | default INDEX |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default LOGIC_OP32 |

### Enum: CS Draw ID Register Enable

Versions: v12-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Drawid |
| 1 (0x1) | Drawid |

### Enum: CS Memory Allocation Enable

Versions: v12-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Malloc |
| 1 (0x1) | Malloc |

### CS RUN_IDVS2

Versions: v12-v13; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags Override | hex |  |
| 1 | 0 | Progress Increment | enum CS Progress Increment | default No Increment |
| 1 | 1 | Malloc Enable | enum CS Memory Allocation Enable | default No Malloc |
| 1 | 2 | Draw ID Register Enable | enum CS Draw ID Register Enable | default No Drawid |
| 1 | 4:3 | Vertex Shading Mode | enum IDVS Shading Mode | default Early |
| 1 | 15:8 | Draw ID | uint |  |
| 1 | 19:16 | Stage | enum IDVS Pipeline Stage | default Internal |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_IDVS2 |

### CS RUN_IDVS2

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags Override | hex |  |
| 1 | 1 | Malloc Enable | enum CS Memory Allocation Enable | default No Malloc |
| 1 | 2 | Draw ID Register Enable | enum CS Draw ID Register Enable | default No Drawid |
| 1 | 4:3 | Vertex Shading Mode | enum IDVS Shading Mode | default Early |
| 1 | 15:8 | Draw ID | uint |  |
| 1 | 19:16 | Stage | enum IDVS Pipeline Stage | default Internal |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_IDVS2 |

### Enum: CS ARITH_REG32 Sub Opcode

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | UMIN32 |
| 1 (0x1) | ADD32 |
| 2 (0x2) | SUB32 |
| 3 (0x3) | LSHIFT32 |
| 4 (0x4) | RSHIFT_U32 |
| 5 (0x5) | RSHIFT_S32 |
| 6 (0x6) | BFINS32 |

### Enum: CS ARITH_REG64 Sub Opcode

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | UMIN64 |
| 1 (0x1) | ADD64 |
| 2 (0x2) | SUB64 |
| 3 (0x3) | LSHIFT64 |
| 4 (0x4) | RSHIFT_U64 |
| 5 (0x5) | RSHIFT_S64 |
| 6 (0x6) | BFINS64 |

### Enum: CS ARITH_IMM32 Sub Opcode

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | ADD_IMM32 |
| 1 (0x1) | LSHIFT_IMM32 |
| 2 (0x2) | RSHIFT_IMM_U32 |
| 3 (0x3) | RSHIFT_IMM_S32 |
| 4 (0x4) | BFEXT_U32 |
| 5 (0x5) | BFEXT_S32 |
| 6 (0x6) | BFINS_IMM32 |
| 7 (0x7) | UMIN_IMM32 |

### Enum: CS ARITH_IMM64 Sub Opcode

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | ADD_IMM64 |
| 1 (0x1) | LSHIFT_IMM64 |
| 2 (0x2) | RSHIFT_IMM_U64 |
| 3 (0x3) | RSHIFT_IMM_S64 |
| 4 (0x4) | BFEXT_U64 |
| 5 (0x5) | BFEXT_S64 |
| 6 (0x6) | BFINS_IMM64 |
| 7 (0x7) | UMIN_IMM64 |

### CS ADD32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode | default ADD32 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS ADD64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode | default ADD64 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS ARITH_IMM32 Base

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | int |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode |  |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS ARITH_REG32 Base

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 23:0 | Immediate | int |  |
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode |  |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS ARITH_IMM64 Base

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | int |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode |  |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS ARITH_REG64 Base

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 23:0 | Immediate | int |  |
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode |  |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS BFEXT_U32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default BFEXT_U32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS BFEXT_U64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default BFEXT_U64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS BFEXT_S32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default BFEXT_S32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS BFEXT_S64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default BFEXT_S64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS BFINS32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode | default BFINS32 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS BFINS_IMM32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 0 | 31:16 | Imm | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default BFINS_IMM32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS BFINS64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode | default BFINS64 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS BFINS_IMM64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Position | uint |  |
| 0 | 15:8 | Width | uint |  |
| 0 | 31:16 | Imm | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default BFINS_IMM64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS LSHIFT32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode | default LSHIFT32 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS LSHIFT64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode | default LSHIFT64 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS LSHIFT_IMM32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 4:0 | Shift Amount | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default LSHIFT_IMM32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS LSHIFT_IMM64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 5:0 | Shift Amount | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default LSHIFT_IMM64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS RSHIFT_U32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode | default RSHIFT_U32 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS RSHIFT_U64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode | default RSHIFT_U64 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS RSHIFT_IMM_U32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 4:0 | Shift Amount | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default RSHIFT_IMM_U32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS RSHIFT_IMM_U64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 5:0 | Shift Amount | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default RSHIFT_IMM_U64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS RSHIFT_S32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode | default RSHIFT_S32 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS RSHIFT_S64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode | default RSHIFT_S64 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS RSHIFT_IMM_S32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 4:0 | Shift Amount | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default RSHIFT_IMM_S32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS RSHIFT_IMM_S64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 5:0 | Shift Amount | uint |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default RSHIFT_IMM_S64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS SUB32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG32 Sub Opcode | default SUB32 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG32 |

### CS SUB64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode | default SUB64 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS UMIN64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:24 | Sub Opcode | enum CS ARITH_REG64 Sub Opcode | default UMIN64 |
| 1 | 7:0 | Source 1 | uint |  |
| 1 | 15:8 | Source 0 | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_REG64 |

### CS UMIN_IMM64

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | hex |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM64 Sub Opcode | default UMIN_IMM64 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM64 |

### CS UMIN_IMM32

Versions: v13-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Immediate | hex |  |
| 1 | 7:0 | Sub Opcode | enum CS ARITH_IMM32 Sub Opcode | default UMIN_IMM32 |
| 1 | 15:8 | Source | uint |  |
| 1 | 23:16 | Destination | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ARITH_IMM32 |

### CS RUN_FRAGMENT2

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Enable TEM | bool |  |
| 0 | 7:4 | Tile Order | enum Tile Render Order |  |
| 0 | 23:16 | Ep Offset | uint | default 28 |
| 0 | 31:24 | Staging Count | uint | default 56 |
| 1 | 23:16 | Base Register | uint | default 0 |
| 1 | 31:24 | Opcode | enum CS Opcode | default RUN_FRAGMENT2 |

### CS ENOP

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 55:0 | Driver Meta Data | uint |  |
| 1 | 31:24 | Opcode | enum CS Opcode | default ENOP |
