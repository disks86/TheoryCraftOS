# Intel Gen8 (Broadwell, Cherry Trail/Braswell): command reference

Companion to [Gen8Broadwell.md](Gen8Broadwell.md). Generated from Mesa `src/intel/genxml/gen80.xml` with its import chain
(`gen75.xml`, `gen70.xml`, `gen60.xml`, `gen50.xml`, `gen45.xml`, `gen40.xml`) resolved: a definition in a newer file replaces the older
one, and definitions the newer file excludes are dropped. It lists every render, MI, GPGPU and media-pipeline command the Gen8 command
streamers accept that Mesa describes, except the MFX video codec commands, which are in
[Gen8Broadwell.MediaCommands.md](Gen8Broadwell.MediaCommands.md). Structures the commands point to (surface state, sampler state,
blend state and so on), the enumerations used in the Type column and the registers genxml describes are in
[Gen8Broadwell.Structures.md](Gen8Broadwell.Structures.md).

How to read the tables:

- DW is the dword index in the command, DW 0 first. Bits are positions inside that dword (bit 0 least significant). A range that
  spans dwords is written `a-b` in the DW column, with bit positions counted from bit 0 of dword `a`, so `1-2 | 63:0` is a 64-bit value
  whose low half is in DW 1.
- "default" is the value the field must hold for the command to be recognised (opcode fields) or its usual value (length). DW0 in the
  index is the header with all defaults filled in. The DWord Length field holds the total length minus the bias given per command
  (2 for almost all commands, 1 for some MI commands); variable-length commands need it recomputed.
- Type `address` is a graphics address: with a 48-bit PPGTT it is written in canonical form (bits 63:48 copy bit 47). Low bits that
  belong to other fields of the same dword are not part of the address (addresses are aligned). Type `offset` is an offset from a
  base address set by STATE_BASE_ADDRESS. `uN.M`/`sN.M` are unsigned/signed fixed point with N integer and M fraction bits. `mbo` is
  must-be-one, `mbz` must-be-zero. A type that names a structure or enumeration refers to the Structures companion.
- "engine" lists the command streamers that accept the command: render (RCS), video (VCS), blitter (BCS); "any" means all.

## Commands

| Command | DW0 (length field as default) | Length (DW) | Engine |
|:--|:--|--:|:--|
| MI_NOOP | 0x00000000 | 1 | any |
| MI_SET_PREDICATE | 0x00800000 | 1 | any |
| MI_USER_INTERRUPT | 0x01000000 | 1 | any |
| MI_WAIT_FOR_EVENT | 0x01800000 | 1 | render, blitter |
| MI_ARB_CHECK | 0x02800000 | 1 | any |
| MI_RS_CONTROL | 0x03000000 | 1 | render |
| MI_REPORT_HEAD | 0x03800000 | 1 | any |
| MI_ARB_ON_OFF | 0x04000001 | 1 | any |
| MI_URB_ATOMIC_ALLOC | 0x04800000 | 1 | render |
| MI_BATCH_BUFFER_END | 0x05000000 | 1 | any |
| MI_SUSPEND_FLUSH | 0x05800000 | 1 | any |
| MI_PREDICATE | 0x06000000 | 1 | any |
| MI_TOPOLOGY_FILTER | 0x06800000 | 1 | render |
| MI_RS_CONTEXT | 0x07800000 | 1 | render |
| MI_LOAD_SCAN_LINES_INCL | 0x09000000 | 2 | render |
| MI_LOAD_SCAN_LINES_EXCL | 0x09800000 | 2 | render |
| MI_SET_CONTEXT | 0x0c000000 | 2 | render |
| MI_URB_CLEAR | 0x0c800000 | 2 | render |
| MI_MATH | 0x0d000000 | variable | any |
| MI_SEMAPHORE_SIGNAL | 0x0d800000 | 2 | any |
| MI_SEMAPHORE_WAIT | 0x0e000002 | 4 | any |
| MI_STORE_DATA_IMM | 0x10000002 | 4 | any |
| MI_STORE_DATA_INDEX | 0x10800001 | 3 | any |
| MI_LOAD_REGISTER_IMM | 0x11000001 | 3 | any |
| MI_STORE_REGISTER_MEM | 0x12000002 | 4 | any |
| MI_FLUSH_DW | 0x13000003 | 5 | blitter, video |
| MI_CLFLUSH | 0x13800001 | variable | render |
| MI_REPORT_PERF_COUNT | 0x14000002 | 4 | render |
| MI_LOAD_REGISTER_MEM | 0x14800002 | 4 | any |
| MI_LOAD_REGISTER_REG | 0x15000001 | 3 | any |
| MI_RS_STORE_DATA_IMM | 0x15800002 | 4 | render |
| MI_LOAD_URB_MEM | 0x16000002 | 4 | render |
| MI_STORE_URB_MEM | 0x16800002 | 4 | render |
| MI_COPY_MEM_MEM | 0x17000003 | 5 | any |
| MI_ATOMIC | 0x17800001 | 3 | any |
| MI_BATCH_BUFFER_START | 0x18800001 | 3 | any |
| MI_CONDITIONAL_BATCH_BUFFER_END | 0x1b000001 | 3 | any |
| STATE_PREFETCH | 0x60030000 | 2 | render |
| STATE_BASE_ADDRESS | 0x6101000e | 16 | render |
| STATE_SIP | 0x61020001 | 3 | render |
| SWTESS_BASE_ADDRESS | 0x61030000 | 2 | render |
| GPGPU_CSR_BASE_ADDRESS | 0x61040001 | 3 | render |
| 3DSTATE_VF_STATISTICS | 0x680b0000 | 1 | render |
| PIPELINE_SELECT | 0x69040000 | 1 | render |
| MEDIA_VFE_STATE | 0x70000007 | 9 | render |
| MEDIA_CURBE_LOAD | 0x70010002 | 4 | render |
| MEDIA_INTERFACE_DESCRIPTOR_LOAD | 0x70020002 | 4 | render |
| MEDIA_STATE_FLUSH | 0x70040000 | 2 | render |
| MEDIA_OBJECT | 0x71000004 | variable | render |
| MEDIA_OBJECT_PRT | 0x7102000e | 16 | render |
| MEDIA_OBJECT_WALKER | 0x7103000f | variable | render |
| GPGPU_WALKER | 0x7105000d | 15 | render |
| MEDIA_OBJECT_GRPID | 0x71060005 | variable | render |
| 3DSTATE_CLEAR_PARAMS | 0x78040001 | 3 | render |
| 3DSTATE_DEPTH_BUFFER | 0x78050006 | 8 | render |
| 3DSTATE_STENCIL_BUFFER | 0x78060003 | 5 | render |
| 3DSTATE_HIER_DEPTH_BUFFER | 0x78070003 | 5 | render |
| 3DSTATE_VERTEX_BUFFERS | 0x78080003 | variable | render |
| 3DSTATE_VERTEX_ELEMENTS | 0x78090001 | variable | render |
| 3DSTATE_INDEX_BUFFER | 0x780a0003 | 5 | render |
| 3DSTATE_VF | 0x780c0000 | 2 | render |
| 3DSTATE_MULTISAMPLE | 0x780d0000 | 2 | render |
| 3DSTATE_CC_STATE_POINTERS | 0x780e0000 | 2 | render |
| 3DSTATE_SCISSOR_STATE_POINTERS | 0x780f0000 | 2 | render |
| 3DSTATE_VS | 0x78100007 | 9 | render |
| 3DSTATE_GS | 0x78110008 | 10 | render |
| 3DSTATE_CLIP | 0x78120002 | 4 | render |
| 3DSTATE_SF | 0x78130002 | 4 | render |
| 3DSTATE_WM | 0x78140000 | 2 | render |
| 3DSTATE_CONSTANT_VS | 0x78150009 | 11 | render |
| 3DSTATE_CONSTANT_GS | 0x78160009 | 11 | render |
| 3DSTATE_CONSTANT_PS | 0x78170009 | 11 | render |
| 3DSTATE_SAMPLE_MASK | 0x78180000 | 2 | render |
| 3DSTATE_CONSTANT_HS | 0x78190009 | 11 | render |
| 3DSTATE_CONSTANT_DS | 0x781a0009 | 11 | render |
| 3DSTATE_HS | 0x781b0007 | 9 | render |
| 3DSTATE_TE | 0x781c0002 | 4 | render |
| 3DSTATE_DS | 0x781d0007 | 9 | render |
| 3DSTATE_STREAMOUT | 0x781e0003 | 5 | render |
| 3DSTATE_SBE | 0x781f0002 | 4 | render |
| 3DSTATE_PS | 0x7820000a | 12 | render |
| 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP | 0x78210000 | 2 | render |
| 3DSTATE_VIEWPORT_STATE_POINTERS_CC | 0x78230000 | 2 | render |
| 3DSTATE_BLEND_STATE_POINTERS | 0x78240000 | 2 | render |
| 3DSTATE_BINDING_TABLE_POINTERS_VS | 0x78260000 | 2 | render |
| 3DSTATE_BINDING_TABLE_POINTERS_HS | 0x78270000 | 2 | render |
| 3DSTATE_BINDING_TABLE_POINTERS_DS | 0x78280000 | 2 | render |
| 3DSTATE_BINDING_TABLE_POINTERS_GS | 0x78290000 | 2 | render |
| 3DSTATE_BINDING_TABLE_POINTERS_PS | 0x782a0000 | 2 | render |
| 3DSTATE_SAMPLER_STATE_POINTERS_VS | 0x782b0000 | 2 | render |
| 3DSTATE_SAMPLER_STATE_POINTERS_HS | 0x782c0000 | 2 | render |
| 3DSTATE_SAMPLER_STATE_POINTERS_DS | 0x782d0000 | 2 | render |
| 3DSTATE_SAMPLER_STATE_POINTERS_GS | 0x782e0000 | 2 | render |
| 3DSTATE_SAMPLER_STATE_POINTERS_PS | 0x782f0000 | 2 | render |
| 3DSTATE_URB_VS | 0x78300000 | 2 | render |
| 3DSTATE_URB_HS | 0x78310000 | 2 | render |
| 3DSTATE_URB_DS | 0x78320000 | 2 | render |
| 3DSTATE_URB_GS | 0x78330000 | 2 | render |
| 3DSTATE_GATHER_CONSTANT_VS | 0x78340000 | variable | render |
| 3DSTATE_GATHER_CONSTANT_GS | 0x78350001 | variable | render |
| 3DSTATE_GATHER_CONSTANT_HS | 0x78360001 | variable | render |
| 3DSTATE_GATHER_CONSTANT_DS | 0x78370001 | variable | render |
| 3DSTATE_GATHER_CONSTANT_PS | 0x78380001 | variable | render |
| 3DSTATE_BINDING_TABLE_EDIT_VS | 0x78430000 | variable | render |
| 3DSTATE_BINDING_TABLE_EDIT_GS | 0x78440000 | variable | render |
| 3DSTATE_BINDING_TABLE_EDIT_HS | 0x78450000 | variable | render |
| 3DSTATE_BINDING_TABLE_EDIT_DS | 0x78460000 | variable | render |
| 3DSTATE_BINDING_TABLE_EDIT_PS | 0x78470000 | variable | render |
| 3DSTATE_VF_INSTANCING | 0x78490001 | 3 | render |
| 3DSTATE_VF_SGVS | 0x784a0000 | 2 | render |
| 3DSTATE_VF_TOPOLOGY | 0x784b0000 | 2 | render |
| 3DSTATE_WM_CHROMAKEY | 0x784c0000 | 2 | render |
| 3DSTATE_PS_BLEND | 0x784d0000 | 2 | render |
| 3DSTATE_WM_DEPTH_STENCIL | 0x784e0001 | 3 | render |
| 3DSTATE_PS_EXTRA | 0x784f0000 | 2 | render |
| 3DSTATE_RASTER | 0x78500003 | 5 | render |
| 3DSTATE_SBE_SWIZ | 0x78510009 | 11 | render |
| 3DSTATE_WM_HZ_OP | 0x78520003 | 5 | render |
| 3DSTATE_DRAWING_RECTANGLE | 0x79000002 | 4 | render |
| 3DSTATE_SAMPLER_PALETTE_LOAD0 | 0x79020000 | variable | render |
| 3DSTATE_CHROMA_KEY | 0x79040002 | 4 | render |
| 3DSTATE_POLY_STIPPLE_OFFSET | 0x79060000 | 2 | render |
| 3DSTATE_POLY_STIPPLE_PATTERN | 0x7907001f | 33 | render |
| 3DSTATE_LINE_STIPPLE | 0x79080001 | 3 | render |
| 3DSTATE_AA_LINE_PARAMETERS | 0x790a0001 | 3 | render |
| 3DSTATE_SAMPLER_PALETTE_LOAD1 | 0x790c0000 | variable | render |
| 3DSTATE_MONOFILTER_SIZE | 0x79110000 | 2 | render |
| 3DSTATE_PUSH_CONSTANT_ALLOC_VS | 0x79120000 | 2 | render |
| 3DSTATE_PUSH_CONSTANT_ALLOC_HS | 0x79130000 | 2 | render |
| 3DSTATE_PUSH_CONSTANT_ALLOC_DS | 0x79140000 | 2 | render |
| 3DSTATE_PUSH_CONSTANT_ALLOC_GS | 0x79150000 | 2 | render |
| 3DSTATE_PUSH_CONSTANT_ALLOC_PS | 0x79160000 | 2 | render |
| 3DSTATE_SO_DECL_LIST | 0x79170000 | variable | render |
| 3DSTATE_SO_BUFFER | 0x79180006 | 8 | render |
| 3DSTATE_BINDING_TABLE_POOL_ALLOC | 0x79190002 | 4 | render |
| 3DSTATE_GATHER_POOL_ALLOC | 0x791a0002 | 4 | render |
| 3DSTATE_SAMPLE_PATTERN | 0x791c0007 | 9 | render |
| PIPE_CONTROL | 0x7a000004 | 6 | render |
| 3DPRIMITIVE | 0x7b000005 | 7 | render |

### 3DPRIMITIVE

DW0 = 0x7b000005, length 7 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 5 |
| 0 | 8 | Predicate Enable | bool |  |
| 0 | 9 | UAV Coherency Required | bool |  |
| 0 | 10 | Indirect Parameter Enable | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 3 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Primitive Topology Type | 3D_Prim_Topo_Type |  |
| 1 | 8 | Vertex Access Type | uint | 0=SEQUENTIAL, 1=RANDOM |
| 1 | 9 | End Offset Enable | bool |  |
| 2 | 31:0 | Vertex Count Per Instance | uint |  |
| 3 | 31:0 | Start Vertex Location | uint |  |
| 4 | 31:0 | Instance Count | uint |  |
| 5 | 31:0 | Start Instance Location | uint |  |
| 6 | 31:0 | Base Vertex Location | int |  |

### 3DSTATE_AA_LINE_PARAMETERS

DW0 = 0x790a0001, length 3 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 10 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | AA Coverage Slope | u0.8 |  |
| 1 | 15:8 | AA Point Coverage Slope | u0.8 |  |
| 1 | 23:16 | AA Coverage Bias | u0.8 |  |
| 1 | 31:24 | AA Point Coverage Bias | u0.8 |  |
| 2 | 7:0 | AA Coverage EndCap Slope | u0.8 |  |
| 2 | 15:8 | AA Point Coverage EndCap Slope | u0.8 |  |
| 2 | 23:16 | AA Coverage EndCap Bias | u0.8 |  |
| 2 | 31:24 | AA Point Coverage EndCap Bias | u0.8 |  |

### 3DSTATE_BINDING_TABLE_EDIT_DS

DW0 = 0x78460000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 8:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 70 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Binding Table Edit Target | uint | 3=All Cores, 2=Core 1, 1=Core 0 |
| 1 | 31:16 | Binding Table Block Clear | uint |  |
| 2+ | | *array of n elements, 32 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Entry [n] | BINDING_TABLE_EDIT_ENTRY |  |

### 3DSTATE_BINDING_TABLE_EDIT_GS

DW0 = 0x78440000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 8:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 68 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Binding Table Edit Target | uint | 3=All Cores, 2=Core 1, 1=Core 0 |
| 1 | 31:16 | Binding Table Block Clear | uint |  |
| 2+ | | *array of n elements, 32 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Entry [n] | BINDING_TABLE_EDIT_ENTRY |  |

### 3DSTATE_BINDING_TABLE_EDIT_HS

DW0 = 0x78450000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 8:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 69 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Binding Table Edit Target | uint | 3=All Cores, 2=Core 1, 1=Core 0 |
| 1 | 31:16 | Binding Table Block Clear | uint |  |
| 2+ | | *array of n elements, 32 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Entry [n] | BINDING_TABLE_EDIT_ENTRY |  |

### 3DSTATE_BINDING_TABLE_EDIT_PS

DW0 = 0x78470000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 8:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 71 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Binding Table Edit Target | uint | 3=All Cores, 2=Core 1, 1=Core 0 |
| 1 | 31:16 | Binding Table Block Clear | uint |  |
| 2+ | | *array of n elements, 32 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Entry [n] | BINDING_TABLE_EDIT_ENTRY |  |

### 3DSTATE_BINDING_TABLE_EDIT_VS

DW0 = 0x78430000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 8:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 67 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Binding Table Edit Target | uint | 3=All Cores, 2=Core 1, 1=Core 0 |
| 1 | 31:16 | Binding Table Block Clear | uint |  |
| 2+ | | *array of n elements, 32 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Entry [n] | BINDING_TABLE_EDIT_ENTRY |  |

### 3DSTATE_BINDING_TABLE_POINTERS_DS

DW0 = 0x78280000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 40 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:5 | Pointer to DS Binding Table | offset |  |

### 3DSTATE_BINDING_TABLE_POINTERS_GS

DW0 = 0x78290000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 41 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:5 | Pointer to GS Binding Table | offset |  |

### 3DSTATE_BINDING_TABLE_POINTERS_HS

DW0 = 0x78270000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 39 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:5 | Pointer to HS Binding Table | offset |  |

### 3DSTATE_BINDING_TABLE_POINTERS_PS

DW0 = 0x782a0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 42 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:5 | Pointer to PS Binding Table | offset |  |

### 3DSTATE_BINDING_TABLE_POINTERS_VS

DW0 = 0x78260000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 38 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:5 | Pointer to VS Binding Table | offset |  |

### 3DSTATE_BINDING_TABLE_POOL_ALLOC

DW0 = 0x79190002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 25 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 6:0 | MOCS | uint | must be non-zero |
| 1 | 11 | Binding Table Pool Enable | bool |  |
| 1-2 | 63:12 | Binding Table Pool Base Address | address |  |
| 3 | 31:12 | Binding Table Pool Buffer Size | uint | 0=No Valid Data |

### 3DSTATE_BLEND_STATE_POINTERS

DW0 = 0x78240000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 36 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Blend State Pointer Valid | bool |  |
| 1 | 31:6 | Blend State Pointer | offset |  |

### 3DSTATE_CC_STATE_POINTERS

DW0 = 0x780e0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 14 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Color Calc State Pointer Valid | bool |  |
| 1 | 31:6 | Color Calc State Pointer | offset |  |

### 3DSTATE_CHROMA_KEY

DW0 = 0x79040002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:30 | ChromaKey Table Index | uint |  |
| 2 | 31:0 | ChromaKey Low Value | uint |  |
| 3 | 31:0 | ChromaKey High Value | uint |  |

### 3DSTATE_CLEAR_PARAMS

DW0 = 0x78040001, length 3 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Depth Clear Value | float |  |
| 2 | 0 | Depth Clear Value Valid | bool |  |

### 3DSTATE_CLIP

DW0 = 0x78120002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 18 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | User Clip Distance Cull Test Enable Bitmask | uint |  |
| 1 | 10 | Statistics Enable | bool |  |
| 1 | 16 | Force Clip Mode | bool |  |
| 1 | 17 | Force User Clip Distance Clip Test Enable Bitmask | bool |  |
| 1 | 18 | Early Cull Enable | bool |  |
| 1 | 19 | Vertex Sub Pixel Precision Select | uint | 0=8 Bit, 1=4 Bit |
| 1 | 20 | Force User Clip Distance Cull Test Enable Bitmask | bool |  |
| 2 | 1:0 | Triangle Fan Provoking Vertex Select | uint |  |
| 2 | 3:2 | Line Strip/List Provoking Vertex Select | uint |  |
| 2 | 5:4 | Triangle Strip/List Provoking Vertex Select | uint |  |
| 2 | 8 | Non-Perspective Barycentric Enable | bool |  |
| 2 | 9 | Perspective Divide Disable | bool |  |
| 2 | 15:13 | Clip Mode | uint | 0=CLIPMODE_NORMAL, 3=CLIPMODE_REJECT_ALL, 4=CLIPMODE_ACCEPT_ALL |
| 2 | 23:16 | User Clip Distance Clip Test Enable Bitmask | uint |  |
| 2 | 26 | Guardband Clip Test Enable | bool |  |
| 2 | 28 | Viewport XY Clip Test Enable | bool |  |
| 2 | 30 | API Mode | uint | 0=APIMODE_OGL, 1=APIMODE_D3D |
| 2 | 31 | Clip Enable | bool |  |
| 3 | 3:0 | Maximum VP Index | uint |  |
| 3 | 5 | Force Zero RTA Index Enable | bool |  |
| 3 | 16:6 | Maximum Point Width | u8.3 |  |
| 3 | 27:17 | Minimum Point Width | u8.3 |  |

### 3DSTATE_CONSTANT_DS

DW0 = 0x781a0009, length 11 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 9 |
| 0 | 14:8 | MOCS | mbz |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 26 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-10 | 319:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_CONSTANT_GS

DW0 = 0x78160009, length 11 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 9 |
| 0 | 14:8 | MOCS | mbz |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 22 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-10 | 319:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_CONSTANT_HS

DW0 = 0x78190009, length 11 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 9 |
| 0 | 14:8 | MOCS | mbz |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 25 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-10 | 319:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_CONSTANT_PS

DW0 = 0x78170009, length 11 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 9 |
| 0 | 14:8 | MOCS | mbz |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 23 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-10 | 319:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_CONSTANT_VS

DW0 = 0x78150009, length 11 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 9 |
| 0 | 14:8 | MOCS | mbz |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 21 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-10 | 319:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_DEPTH_BUFFER

DW0 = 0x78050006, length 8 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 5 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 17:0 | Surface Pitch | uint |  |
| 1 | 20:18 | Surface Format | uint | 1=D32_FLOAT, 3=D24_UNORM_X8_UINT, 5=D16_UNORM |
| 1 | 22 | Hierarchical Depth Buffer Enable | bool |  |
| 1 | 27 | Stencil Write Enable | bool |  |
| 1 | 28 | Depth Write Enable | bool |  |
| 1 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D, 1=SURFTYPE_2D, 2=SURFTYPE_3D, 3=SURFTYPE_CUBE, 7=SURFTYPE_NULL |
| 2-3 | 63:0 | Surface Base Address | address |  |
| 4 | 3:0 | LOD | uint |  |
| 4 | 17:4 | Width | uint |  |
| 4 | 31:18 | Height | uint |  |
| 5 | 6:0 | MOCS | uint | must be non-zero |
| 5 | 20:10 | Minimum Array Element | uint |  |
| 5 | 31:21 | Depth | uint |  |
| 7 | 14:0 | Surface QPitch | uint |  |
| 7 | 31:21 | Render Target View Extent | uint |  |

### 3DSTATE_DRAWING_RECTANGLE

DW0 = 0x79000002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 15:14 | Core Mode Select | uint | 0=Legacy, 1=Core 0 Enabled, 2=Core 1 Enabled |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Clipped Drawing Rectangle X Min | uint |  |
| 1 | 31:16 | Clipped Drawing Rectangle Y Min | uint |  |
| 2 | 15:0 | Clipped Drawing Rectangle X Max | uint |  |
| 2 | 31:16 | Clipped Drawing Rectangle Y Max | uint |  |
| 3 | 15:0 | Drawing Rectangle Origin X | int |  |
| 3 | 31:16 | Drawing Rectangle Origin Y | int |  |

### 3DSTATE_DS

DW0 = 0x781d0007, length 9 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 7 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 29 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:6 | Kernel Start Pointer | offset |  |
| 3 | 7 | Software Exception Enable | bool |  |
| 3 | 13 | Illegal Opcode Exception Enable | bool |  |
| 3 | 14 | Accesses UAV | bool |  |
| 3 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 3 | 17 | Thread Dispatch Priority | uint | 1=High |
| 3 | 25:18 | Binding Table Entry Count | uint |  |
| 3 | 29:27 | Sampler Count | uint | 0=No Samplers, 1=1-4 Samplers, 2=5-8 Samplers, 3=9-12 Samplers, 4=13-16 Samplers |
| 3 | 30 | Vector Mask Enable | bool |  |
| 3 | 31 | Single Domain Point Dispatch | uint |  |
| 4 | 3:0 | Per-Thread Scratch Space | uint |  |
| 4-5 | 63:10 | Scratch Space Base Pointer | address |  |
| 6 | 9:4 | Patch URB Entry Read Offset | uint |  |
| 6 | 17:11 | Patch URB Entry Read Length | uint |  |
| 6 | 24:20 | Dispatch GRF Start Register For URB Data | uint |  |
| 7 | 0 | Enable | bool |  |
| 7 | 1 | Cache Disable | bool |  |
| 7 | 2 | Compute W Coordinate Enable | bool |  |
| 7 | 3 | Dispatch Mode | uint | prefix DISPATCH_MODE; 0=SIMD4X2, 1=SIMD8_SINGLE_PATCH |
| 7 | 10 | Statistics Enable | bool |  |
| 7 | 29:21 | Maximum Number of Threads | uint |  |
| 8 | 7:0 | User Clip Distance Cull Test Enable Bitmask | uint |  |
| 8 | 15:8 | User Clip Distance Clip Test Enable Bitmask | uint |  |
| 8 | 20:16 | Vertex URB Entry Output Length | uint |  |
| 8 | 26:21 | Vertex URB Entry Output Read Offset | uint |  |

### 3DSTATE_GATHER_CONSTANT_DS

DW0 = 0x78370001, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 55 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:12 | Constant Buffer Binding Table Block | uint |  |
| 1 | 31:16 | Constant Buffer Valid | uint |  |
| 2 | 5 | Constant Buffer Dx9 Generate Stall | bool |  |
| 2 | 22:6 | Gather Buffer Offset | offset |  |
| 3+ | | *array of n elements, 32 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Entry_0 | GATHER_CONSTANT_ENTRY |  |
| [] 0 | 31:16 | Entry_1 | GATHER_CONSTANT_ENTRY |  |

### 3DSTATE_GATHER_CONSTANT_GS

DW0 = 0x78350001, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 53 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:12 | Constant Buffer Binding Table Block | uint |  |
| 1 | 31:16 | Constant Buffer Valid | uint |  |
| 2 | 5 | Constant Buffer Dx9 Generate Stall | bool |  |
| 2 | 22:6 | Gather Buffer Offset | offset |  |
| 3+ | | *array of n elements, 32 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Entry_0 | GATHER_CONSTANT_ENTRY |  |
| [] 0 | 31:16 | Entry_1 | GATHER_CONSTANT_ENTRY |  |

### 3DSTATE_GATHER_CONSTANT_HS

DW0 = 0x78360001, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 54 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:12 | Constant Buffer Binding Table Block | uint |  |
| 1 | 31:16 | Constant Buffer Valid | uint |  |
| 2 | 5 | Constant Buffer Dx9 Generate Stall | bool |  |
| 2 | 22:6 | Gather Buffer Offset | offset |  |
| 3+ | | *array of n elements, 32 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Entry_0 | GATHER_CONSTANT_ENTRY |  |
| [] 0 | 31:16 | Entry_1 | GATHER_CONSTANT_ENTRY |  |

### 3DSTATE_GATHER_CONSTANT_PS

DW0 = 0x78380001, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 56 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:12 | Constant Buffer Binding Table Block | uint |  |
| 1 | 31:16 | Constant Buffer Valid | uint |  |
| 2 | 4 | Constant Buffer Dx9 Enable | bool |  |
| 2 | 5 | Constant Buffer Dx9 Generate Stall | bool |  |
| 2 | 22:6 | Gather Buffer Offset | offset |  |
| 3+ | | *array of n elements, 32 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Entry_0 | GATHER_CONSTANT_ENTRY |  |
| [] 0 | 31:16 | Entry_1 | GATHER_CONSTANT_ENTRY |  |

### 3DSTATE_GATHER_CONSTANT_VS

DW0 = 0x78340000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 52 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:12 | Constant Buffer Binding Table Block | uint |  |
| 1 | 31:16 | Constant Buffer Valid | uint |  |
| 2 | 4 | Constant Buffer Dx9 Enable | bool |  |
| 2 | 5 | Constant Buffer Dx9 Generate Stall | bool |  |
| 2 | 22:6 | Gather Buffer Offset | offset |  |
| 3+ | | *array of n elements, 32 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Entry_0 | GATHER_CONSTANT_ENTRY |  |
| [] 0 | 31:16 | Entry_1 | GATHER_CONSTANT_ENTRY |  |

### 3DSTATE_GATHER_POOL_ALLOC

DW0 = 0x791a0002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 26 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 6:0 | MOCS | uint | must be non-zero |
| 1 | 11 | Gather Pool Enable | bool |  |
| 1-2 | 63:12 | Gather Pool Base Address | address |  |
| 3 | 31:12 | Gather Pool Buffer Size | uint |  |

### 3DSTATE_GS

DW0 = 0x78110008, length 10 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 8 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 17 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:6 | Kernel Start Pointer | offset |  |
| 3 | 5:0 | Expected Vertex Count | uint |  |
| 3 | 7 | Software Exception Enable | bool |  |
| 3 | 11 | Mask Stack Exception Enable | bool |  |
| 3 | 12 | Accesses UAV | bool |  |
| 3 | 13 | Illegal Opcode Exception Enable | bool |  |
| 3 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 3 | 17 | Thread Dispatch Priority | uint | 1=High |
| 3 | 25:18 | Binding Table Entry Count | uint |  |
| 3 | 29:27 | Sampler Count | uint | 0=No Samplers, 1=1-4 Samplers, 2=5-8 Samplers, 3=9-12 Samplers, 4=13-16 Samplers |
| 3 | 30 | Vector Mask Enable | bool |  |
| 3 | 31 | Single Program Flow | bool |  |
| 4 | 3:0 | Per-Thread Scratch Space | uint |  |
| 4-5 | 63:10 | Scratch Space Base Pointer | address |  |
| 6 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 6 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 6 | 10 | Include Vertex Handles | bool |  |
| 6 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 6 | 22:17 | Output Topology | 3D_Prim_Topo_Type |  |
| 6 | 28:23 | Output Vertex Size | uint |  |
| 7 | 0 | Enable | bool |  |
| 7 | 1 | Discard Adjacency | bool |  |
| 7 | 2 | Reorder Mode | uint | 0=LEADING, 1=TRAILING |
| 7 | 3 | Hint | uint |  |
| 7 | 4 | Include Primitive ID | bool |  |
| 7 | 9:5 | Invocations Increment Value | uint |  |
| 7 | 10 | Statistics Enable | bool |  |
| 7 | 12:11 | Dispatch Mode | uint | prefix DISPATCH_MODE; 1=Dual Instance, 2=Dual Object, 3=SIMD8 |
| 7 | 14:13 | Default Stream Id | uint |  |
| 7 | 19:15 | Instance Control | uint |  |
| 7 | 23:20 | Control Data Header Size | uint |  |
| 7 | 31:24 | Maximum Number of Threads | uint |  |
| 8 | 26:16 | Static Output Vertex Count | uint |  |
| 8 | 30 | Static Output | bool |  |
| 8 | 31 | Control Data Format | uint | 0=CUT, 1=SID |
| 9 | 7:0 | User Clip Distance Cull Test Enable Bitmask | uint |  |
| 9 | 15:8 | User Clip Distance Clip Test Enable Bitmask | uint |  |
| 9 | 20:16 | Vertex URB Entry Output Length | uint |  |
| 9 | 26:21 | Vertex URB Entry Output Read Offset | uint |  |

### 3DSTATE_HIER_DEPTH_BUFFER

DW0 = 0x78070003, length 5 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 7 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 31:25 | MOCS | uint | must be non-zero |
| 2-3 | 63:0 | Surface Base Address | address |  |
| 4 | 14:0 | Surface QPitch | uint |  |

### 3DSTATE_HS

DW0 = 0x781b0007, length 9 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 7 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 27 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 12 | Software Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=alternate |
| 1 | 17 | Thread Dispatch Priority | uint | 1=High |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 29:27 | Sampler Count | uint | 0=No Samplers, 1=1-4 Samplers, 2=5-8 Samplers, 3=9-12 Samplers, 4=13-16 Samplers |
| 2 | 3:0 | Instance Count | uint |  |
| 2 | 16:8 | Maximum Number of Threads | uint |  |
| 2 | 29 | Statistics Enable | bool |  |
| 2 | 31 | Enable | bool |  |
| 3-4 | 63:6 | Kernel Start Pointer | offset |  |
| 5 | 3:0 | Per-Thread Scratch Space | uint |  |
| 5-6 | 63:10 | Scratch Space Base Pointer | address |  |
| 7 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 7 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 7 | 23:19 | Dispatch GRF Start Register For URB Data | uint |  |
| 7 | 24 | Include Vertex Handles | bool |  |
| 7 | 25 | Accesses UAV | bool |  |
| 7 | 26 | Vector Mask Enable | bool |  |
| 7 | 27 | Single Program Flow | bool |  |

### 3DSTATE_INDEX_BUFFER

DW0 = 0x780a0003, length 5 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 10 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 6:0 | MOCS | uint | must be non-zero |
| 1 | 9:8 | Index Format | uint | prefix INDEX; 0=BYTE, 1=WORD, 2=DWORD |
| 2-3 | 63:0 | Buffer Starting Address | address |  |
| 4 | 31:0 | Buffer Size | uint |  |

### 3DSTATE_LINE_STIPPLE

DW0 = 0x79080001, length 3 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 8 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Line Stipple Pattern | uint |  |
| 1 | 19:16 | Current Stipple Index | uint |  |
| 1 | 29:21 | Current Repeat Counter | uint |  |
| 1 | 31 | Modify Enable (Current Repeat Counter, Current Stipple Index) | bool |  |
| 2 | 8:0 | Line Stipple Repeat Count | uint |  |
| 2 | 31:15 | Line Stipple Inverse Repeat Count | u1.16 |  |

### 3DSTATE_MONOFILTER_SIZE

DW0 = 0x79110000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 17 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2:0 | Monochrome Filter Height | uint |  |
| 1 | 5:3 | Monochrome Filter Width | uint |  |

### 3DSTATE_MULTISAMPLE

DW0 = 0x780d0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 13 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:1 | Number of Multisamples | uint |  |
| 1 | 4 | Pixel Location | uint | 0=CENTER, 1=UL_CORNER |
| 1 | 5 | Pixel Position Offset Enable | bool | default 0 |

### 3DSTATE_POLY_STIPPLE_OFFSET

DW0 = 0x79060000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 6 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 4:0 | Polygon Stipple Y Offset | uint |  |
| 1 | 12:8 | Polygon Stipple X Offset | uint |  |

### 3DSTATE_POLY_STIPPLE_PATTERN

DW0 = 0x7907001f, length 33 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 31 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 7 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of 32 elements, 32 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Pattern Row | uint |  |

### 3DSTATE_PS

DW0 = 0x7820000a, length 12 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 10 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 32 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:6 | Kernel Start Pointer 0 | offset |  |
| 3 | 7 | Software Exception Enable | bool |  |
| 3 | 11 | Mask Stack Exception Enable | bool |  |
| 3 | 13 | Illegal Opcode Exception Enable | bool |  |
| 3 | 15:14 | Rounding Mode | uint | 0=RTNE, 1=RU, 2=RD, 3=RTZ |
| 3 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 3 | 17 | Thread Dispatch Priority | uint | 1=High |
| 3 | 25:18 | Binding Table Entry Count | uint |  |
| 3 | 26 | Single Precision Denormal Mode | uint | 0=Flushed to Zero, 1=Retained |
| 3 | 29:27 | Sampler Count | uint | 0=No Samplers, 1=1-4 Samplers, 2=5-8 Samplers, 3=9-12 Samplers, 4=13-16 Samplers |
| 3 | 30 | Vector Mask Enable | bool |  |
| 3 | 31 | Single Program Flow | bool |  |
| 4 | 3:0 | Per Thread Scratch Space | uint |  |
| 4-5 | 63:10 | Scratch Space Base Pointer | address |  |
| 6 | 0 | 8 Pixel Dispatch Enable | bool |  |
| 6 | 1 | 16 Pixel Dispatch Enable | bool |  |
| 6 | 2 | 32 Pixel Dispatch Enable | bool |  |
| 6 | 4:3 | Position XY Offset Select | uint | 0=POSOFFSET_NONE, 2=POSOFFSET_CENTROID, 3=POSOFFSET_SAMPLE |
| 6 | 6 | Render Target Resolve Enable | bool |  |
| 6 | 8 | Render Target Fast Clear Enable | bool |  |
| 6 | 11 | Push Constant Enable | bool |  |
| 6 | 31:23 | Maximum Number of Threads Per PSD | uint |  |
| 7 | 6:0 | Dispatch GRF Start Register For Constant/Setup Data 2 | uint |  |
| 7 | 14:8 | Dispatch GRF Start Register For Constant/Setup Data 1 | uint |  |
| 7 | 22:16 | Dispatch GRF Start Register For Constant/Setup Data 0 | uint |  |
| 8-9 | 63:6 | Kernel Start Pointer 1 | offset |  |
| 10-11 | 63:6 | Kernel Start Pointer 2 | offset |  |

### 3DSTATE_PS_BLEND

DW0 = 0x784d0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 77 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7 | Independent Alpha Blend Enable | bool |  |
| 1 | 8 | Alpha Test Enable | bool |  |
| 1 | 13:9 | Destination Blend Factor | uint |  |
| 1 | 18:14 | Source Blend Factor | uint |  |
| 1 | 23:19 | Destination Alpha Blend Factor | uint |  |
| 1 | 28:24 | Source Alpha Blend Factor | uint |  |
| 1 | 29 | Color Buffer Blend Enable | bool |  |
| 1 | 30 | Has Writeable RT | bool |  |
| 1 | 31 | Alpha To Coverage Enable | bool |  |

### 3DSTATE_PS_EXTRA

DW0 = 0x784f0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 79 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1 | Pixel Shader Uses Input Coverage Mask | bool |  |
| 1 | 2 | Pixel Shader Has UAV | bool |  |
| 1 | 6 | Pixel Shader Is Per Sample | bool |  |
| 1 | 7 | Pixel Shader Disables Alpha To Coverage | bool |  |
| 1 | 8 | Attribute Enable | bool |  |
| 1 | 23 | Pixel Shader Uses Source W | bool |  |
| 1 | 24 | Pixel Shader Uses Source Depth | bool |  |
| 1 | 25 | Force Computed Depth | bool |  |
| 1 | 27:26 | Pixel Shader Computed Depth Mode | uint | 0=PSCDEPTH_OFF, 1=PSCDEPTH_ON, 2=PSCDEPTH_ON_GE, 3=PSCDEPTH_ON_LE |
| 1 | 28 | Pixel Shader Kills Pixel | bool |  |
| 1 | 29 | oMask Present to Render Target | bool |  |
| 1 | 30 | Pixel Shader Does not write to RT | mbz |  |
| 1 | 31 | Pixel Shader Valid | bool |  |

### 3DSTATE_PUSH_CONSTANT_ALLOC_DS

DW0 = 0x79140000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 20 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Constant Buffer Size | uint |  |
| 1 | 20:16 | Constant Buffer Offset | uint |  |

### 3DSTATE_PUSH_CONSTANT_ALLOC_GS

DW0 = 0x79150000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 21 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Constant Buffer Size | uint |  |
| 1 | 20:16 | Constant Buffer Offset | uint |  |

### 3DSTATE_PUSH_CONSTANT_ALLOC_HS

DW0 = 0x79130000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 19 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Constant Buffer Size | uint |  |
| 1 | 20:16 | Constant Buffer Offset | uint |  |

### 3DSTATE_PUSH_CONSTANT_ALLOC_PS

DW0 = 0x79160000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 22 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Constant Buffer Size | uint |  |
| 1 | 20:16 | Constant Buffer Offset | uint |  |

### 3DSTATE_PUSH_CONSTANT_ALLOC_VS

DW0 = 0x79120000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 18 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Constant Buffer Size | uint |  |
| 1 | 20:16 | Constant Buffer Offset | uint |  |

### 3DSTATE_RASTER

DW0 = 0x78500003, length 5 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 80 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Viewport Z Clip Test Enable | bool |  |
| 1 | 1 | Scissor Rectangle Enable | bool |  |
| 1 | 2 | Antialiasing Enable | bool |  |
| 1 | 4:3 | Back Face Fill Mode | uint | prefix FILL_MODE; 0=SOLID, 1=WIREFRAME, 2=POINT |
| 1 | 6:5 | Front Face Fill Mode | uint | prefix FILL_MODE; 0=SOLID, 1=WIREFRAME, 2=POINT |
| 1 | 7 | Global Depth Offset Enable Point | bool |  |
| 1 | 8 | Global Depth Offset Enable Wireframe | bool |  |
| 1 | 9 | Global Depth Offset Enable Solid | bool |  |
| 1 | 11:10 | DX Multisample Rasterization Mode | uint | 0=MSRASTMODE_ OFF_PIXEL, 1=MSRASTMODE_ OFF_PATTERN, 2=MSRASTMODE_ ON_PIXEL, 3=MSRASTMODE_ ON_PATTERN |
| 1 | 12 | DX Multisample Rasterization Enable | bool |  |
| 1 | 13 | Smooth Point Enable | bool |  |
| 1 | 14 | Force Multisampling | uint |  |
| 1 | 17:16 | Cull Mode | uint | prefix CULLMODE; 0=BOTH, 1=NONE, 2=FRONT, 3=BACK |
| 1 | 20:18 | Forced Sample Count | uint | prefix FSC; 0=NUMRASTSAMPLES_0, 1=NUMRASTSAMPLES_1, 2=NUMRASTSAMPLES_2, 3=NUMRASTSAMPLES_4, 4=NUMRASTSAMPLES_8, 5=NUMRASTSAMPLES_16 |
| 1 | 21 | Front Winding | uint | 0=Clockwise, 1=Counter Clockwise |
| 1 | 23:22 | API Mode | uint | 0=DX9/OGL, 1=DX10.0, 2=DX10.1+ |
| 2 | 31:0 | Global Depth Offset Constant | float |  |
| 3 | 31:0 | Global Depth Offset Scale | float |  |
| 4 | 31:0 | Global Depth Offset Clamp | float |  |

### 3DSTATE_SAMPLER_PALETTE_LOAD0

DW0 = 0x79020000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of n elements, 32 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Entry | PALETTE_ENTRY |  |

### 3DSTATE_SAMPLER_PALETTE_LOAD1

DW0 = 0x790c0000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 12 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of n elements, 32 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:24 | Palette Alpha[0:N-1] | uint |  |
| [] 0 | 23:16 | Palette Red[0:N-1] | uint |  |
| [] 0 | 15:8 | Palette Green[0:N-1] | uint |  |
| [] 0 | 7:0 | Palette Blue[0:N-1] | uint |  |

### 3DSTATE_SAMPLER_STATE_POINTERS_DS

DW0 = 0x782d0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 45 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to DS Sampler State | offset |  |

### 3DSTATE_SAMPLER_STATE_POINTERS_GS

DW0 = 0x782e0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 46 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to GS Sampler State | offset |  |

### 3DSTATE_SAMPLER_STATE_POINTERS_HS

DW0 = 0x782c0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 44 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to HS Sampler State | offset |  |

### 3DSTATE_SAMPLER_STATE_POINTERS_PS

DW0 = 0x782f0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 47 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to PS Sampler State | offset |  |

### 3DSTATE_SAMPLER_STATE_POINTERS_VS

DW0 = 0x782b0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 43 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to VS Sampler State | offset |  |

### 3DSTATE_SAMPLE_MASK

DW0 = 0x78180000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 24 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Sample Mask | uint |  |

### 3DSTATE_SAMPLE_PATTERN

DW0 = 0x791c0007, length 9 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 7 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 28 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 5 | 3:0 | 8x Sample4 Y Offset | u0.4 |  |
| 5 | 7:4 | 8x Sample4 X Offset | u0.4 |  |
| 5 | 11:8 | 8x Sample5 Y Offset | u0.4 |  |
| 5 | 15:12 | 8x Sample5 X Offset | u0.4 |  |
| 5 | 19:16 | 8x Sample6 Y Offset | u0.4 |  |
| 5 | 23:20 | 8x Sample6 X Offset | u0.4 |  |
| 5 | 27:24 | 8x Sample7 Y Offset | u0.4 |  |
| 5 | 31:28 | 8x Sample7 X Offset | u0.4 |  |
| 6 | 3:0 | 8x Sample0 Y Offset | u0.4 |  |
| 6 | 7:4 | 8x Sample0 X Offset | u0.4 |  |
| 6 | 11:8 | 8x Sample1 Y Offset | u0.4 |  |
| 6 | 15:12 | 8x Sample1 X Offset | u0.4 |  |
| 6 | 19:16 | 8x Sample2 Y Offset | u0.4 |  |
| 6 | 23:20 | 8x Sample2 X Offset | u0.4 |  |
| 6 | 27:24 | 8x Sample3 Y Offset | u0.4 |  |
| 6 | 31:28 | 8x Sample3 X Offset | u0.4 |  |
| 7 | 3:0 | 4x Sample0 Y Offset | u0.4 |  |
| 7 | 7:4 | 4x Sample0 X Offset | u0.4 |  |
| 7 | 11:8 | 4x Sample1 Y Offset | u0.4 |  |
| 7 | 15:12 | 4x Sample1 X Offset | u0.4 |  |
| 7 | 19:16 | 4x Sample2 Y Offset | u0.4 |  |
| 7 | 23:20 | 4x Sample2 X Offset | u0.4 |  |
| 7 | 27:24 | 4x Sample3 Y Offset | u0.4 |  |
| 7 | 31:28 | 4x Sample3 X Offset | u0.4 |  |
| 8 | 3:0 | 2x Sample0 Y Offset | u0.4 |  |
| 8 | 7:4 | 2x Sample0 X Offset | u0.4 |  |
| 8 | 11:8 | 2x Sample1 Y Offset | u0.4 |  |
| 8 | 15:12 | 2x Sample1 X Offset | u0.4 |  |
| 8 | 19:16 | 1x Sample0 Y Offset | u0.4 |  |
| 8 | 23:20 | 1x Sample0 X Offset | u0.4 |  |

### 3DSTATE_SBE

DW0 = 0x781f0002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 31 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 4:0 | Primitive ID Override Attribute Select | uint |  |
| 1 | 10:5 | Vertex URB Entry Read Offset | uint |  |
| 1 | 15:11 | Vertex URB Entry Read Length | uint |  |
| 1 | 16 | Primitive ID Override Component X | bool |  |
| 1 | 17 | Primitive ID Override Component Y | bool |  |
| 1 | 18 | Primitive ID Override Component Z | bool |  |
| 1 | 19 | Primitive ID Override Component W | bool |  |
| 1 | 20 | Point Sprite Texture Coordinate Origin | uint | 0=UPPERLEFT, 1=LOWERLEFT |
| 1 | 21 | Attribute Swizzle Enable | bool |  |
| 1 | 27:22 | Number of SF Output Attributes | uint |  |
| 1 | 28 | Force Vertex URB Entry Read Offset | bool |  |
| 1 | 29 | Force Vertex URB Entry Read Length | bool |  |
| 2 | 31:0 | Point Sprite Texture Coordinate Enable | uint |  |
| 3 | 31:0 | Constant Interpolation Enable | uint |  |

### 3DSTATE_SBE_SWIZ

DW0 = 0x78510009, length 11 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 9 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 81 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of 16 elements, 16 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Attribute | SF_OUTPUT_ATTRIBUTE_DETAIL |  |
| 9+ | | *array of 16 elements, 4 bits each, from DW 9; rows marked `[]` are relative to one element* | | |
| [] 0 | 3:0 | Attribute Wrap Shortest Enables | uint |  |

### 3DSTATE_SCISSOR_STATE_POINTERS

DW0 = 0x780f0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 15 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Scissor Rect Pointer | offset |  |

### 3DSTATE_SF

DW0 = 0x78130002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 19 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1 | Viewport Transform Enable | bool |  |
| 1 | 10 | Statistics Enable | bool |  |
| 1 | 11 | Legacy Global Depth Bias Enable | bool |  |
| 1 | 29:12 | CHV Line Width | u11.7 |  |
| 2 | 17:16 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels, 1=1.0 pixels, 2=2.0 pixels, 3=4.0 pixels |
| 2 | 27:18 | Line Width | u3.7 |  |
| 3 | 10:0 | Point Width | u8.3 |  |
| 3 | 11 | Point Width Source | uint | 0=Vertex, 1=State |
| 3 | 12 | Vertex Sub Pixel Precision Select | uint | 0=8 Bit, 1=4 Bit |
| 3 | 13 | Smooth Point Enable | bool |  |
| 3 | 14 | AA Line Distance Mode | uint | 1=AALINEDISTANCE_TRUE |
| 3 | 26:25 | Triangle Fan Provoking Vertex Select | uint |  |
| 3 | 28:27 | Line Strip/List Provoking Vertex Select | uint |  |
| 3 | 30:29 | Triangle Strip/List Provoking Vertex Select | uint |  |
| 3 | 31 | Last Pixel Enable | bool |  |

### 3DSTATE_SO_BUFFER

DW0 = 0x79180006, length 8 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 24 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 20 | Stream Output Buffer Offset Address Enable | bool |  |
| 1 | 21 | Stream Offset Write Enable | bool |  |
| 1 | 28:22 | MOCS | uint | must be non-zero |
| 1 | 30:29 | SO Buffer Index | uint |  |
| 1 | 31 | SO Buffer Enable | bool |  |
| 2-3 | 47:2 | Surface Base Address | address |  |
| 4 | 29:0 | Surface Size | uint |  |
| 5-6 | 47:2 | Stream Output Buffer Offset Address | address |  |
| 7 | 31:0 | Stream Offset | uint |  |

### 3DSTATE_SO_DECL_LIST

DW0 = 0x79170000, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 8:0 | DWord Length | uint |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 23 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:0 | Stream to Buffer Selects [0] | uint |  |
| 1 | 7:4 | Stream to Buffer Selects [1] | uint |  |
| 1 | 11:8 | Stream to Buffer Selects [2] | uint |  |
| 1 | 15:12 | Stream to Buffer Selects [3] | uint |  |
| 2 | 7:0 | Num Entries [0] | uint |  |
| 2 | 15:8 | Num Entries [1] | uint |  |
| 2 | 23:16 | Num Entries [2] | uint |  |
| 2 | 31:24 | Num Entries [3] | uint |  |
| 3+ | | *array of n elements, 64 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0-1 | 63:0 | Entry | SO_DECL_ENTRY |  |

### 3DSTATE_STENCIL_BUFFER

DW0 = 0x78060003, length 5 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 6 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 28:22 | MOCS | uint | must be non-zero |
| 1 | 31 | Stencil Buffer Enable | bool |  |
| 2-3 | 63:0 | Surface Base Address | address |  |
| 4 | 14:0 | Surface QPitch | uint |  |

### 3DSTATE_STREAMOUT

DW0 = 0x781e0003, length 5 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 30 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 24:23 | Force Rendering | uint | 1=Resreved, 2=Force_Off, 3=Force_on |
| 1 | 25 | SO Statistics Enable | bool |  |
| 1 | 26 | Reorder Mode | uint | 0=LEADING, 1=TRAILING |
| 1 | 28:27 | Render Stream Select | uint |  |
| 1 | 30 | Rendering Disable | bool |  |
| 1 | 31 | SO Function Enable | bool |  |
| 2 | 4:0 | Stream 0 Vertex Read Length | uint |  |
| 2 | 5 | Stream 0 Vertex Read Offset | uint |  |
| 2 | 12:8 | Stream 1 Vertex Read Length | uint |  |
| 2 | 13 | Stream 1 Vertex Read Offset | uint |  |
| 2 | 20:16 | Stream 2 Vertex Read Length | uint |  |
| 2 | 21 | Stream 2 Vertex Read Offset | uint |  |
| 2 | 28:24 | Stream 3 Vertex Read Length | uint |  |
| 2 | 29 | Stream 3 Vertex Read Offset | uint |  |
| 3 | 11:0 | Buffer 0 Surface Pitch | uint |  |
| 3 | 27:16 | Buffer 1 Surface Pitch | uint |  |
| 4 | 11:0 | Buffer 2 Surface Pitch | uint |  |
| 4 | 27:16 | Buffer 3 Surface Pitch | uint |  |

### 3DSTATE_TE

DW0 = 0x781c0002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 28 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | TE Enable | bool |  |
| 1 | 2:1 | TE Mode | uint | 0=HW_TESS, 1=SW_TESS |
| 1 | 5:4 | TE Domain | uint | 0=QUAD, 1=TRI, 2=ISOLINE |
| 1 | 9:8 | Output Topology | uint | prefix OUTPUT; 0=POINT, 1=LINE, 2=TRI_CW, 3=TRI_CCW |
| 1 | 13:12 | Partitioning | uint | 0=INTEGER, 1=ODD_FRACTIONAL, 2=EVEN_FRACTIONAL |
| 2 | 31:0 | Maximum Tessellation Factor Odd | float |  |
| 3 | 31:0 | Maximum Tessellation Factor Not Odd | float |  |

### 3DSTATE_URB_DS

DW0 = 0x78320000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 50 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | DS Number of URB Entries | uint |  |
| 1 | 24:16 | DS URB Entry Allocation Size | uint |  |
| 1 | 31:25 | DS URB Starting Address | uint |  |

### 3DSTATE_URB_GS

DW0 = 0x78330000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 51 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | GS Number of URB Entries | uint |  |
| 1 | 24:16 | GS URB Entry Allocation Size | uint |  |
| 1 | 31:25 | GS URB Starting Address | uint |  |

### 3DSTATE_URB_HS

DW0 = 0x78310000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 49 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | HS Number of URB Entries | uint |  |
| 1 | 24:16 | HS URB Entry Allocation Size | uint |  |
| 1 | 31:25 | HS URB Starting Address | uint |  |

### 3DSTATE_URB_VS

DW0 = 0x78300000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 48 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | VS Number of URB Entries | uint |  |
| 1 | 24:16 | VS URB Entry Allocation Size | uint |  |
| 1 | 31:25 | VS URB Starting Address | uint |  |

### 3DSTATE_VERTEX_BUFFERS

DW0 = 0x78080003, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 8 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of n elements, 128 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0-3 | 127:0 | Vertex Buffer State | VERTEX_BUFFER_STATE |  |

### 3DSTATE_VERTEX_ELEMENTS

DW0 = 0x78090001, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 9 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of n elements, 64 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0-1 | 63:0 | Element | VERTEX_ELEMENT_STATE |  |

### 3DSTATE_VF

DW0 = 0x780c0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 8 | Indexed Draw Cut Index Enable | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 12 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Cut Index | uint |  |

### 3DSTATE_VF_INSTANCING

DW0 = 0x78490001, length 3 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 73 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Vertex Element Index | uint |  |
| 1 | 8 | Instancing Enable | bool |  |
| 2 | 31:0 | Instance Data Step Rate | uint |  |

### 3DSTATE_VF_SGVS

DW0 = 0x784a0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 74 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | VertexID Element Offset | uint |  |
| 1 | 14:13 | VertexID Component Number | uint | 0=COMP_0, 1=COMP_1, 2=COMP_2, 3=COMP_3 |
| 1 | 15 | VertexID Enable | bool |  |
| 1 | 21:16 | InstanceID Element Offset | uint |  |
| 1 | 30:29 | InstanceID Component Number | uint | 0=COMP_0, 1=COMP_1, 2=COMP_2, 3=COMP_3 |
| 1 | 31 | InstanceID Enable | bool |  |

### 3DSTATE_VF_STATISTICS

DW0 = 0x680b0000, length 1 DW, length field = total DW - 1, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Statistics Enable | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 11 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

### 3DSTATE_VF_TOPOLOGY

DW0 = 0x784b0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 75 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Primitive Topology Type | 3D_Prim_Topo_Type |  |

### 3DSTATE_VIEWPORT_STATE_POINTERS_CC

DW0 = 0x78230000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 35 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | CC Viewport Pointer | offset |  |

### 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP

DW0 = 0x78210000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 33 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:6 | SF Clip Viewport Pointer | offset |  |

### 3DSTATE_VS

DW0 = 0x78100007, length 9 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 7 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 16 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:6 | Kernel Start Pointer | offset |  |
| 3 | 7 | Software Exception Enable | bool |  |
| 3 | 12 | Accesses UAV | bool |  |
| 3 | 13 | Illegal Opcode Exception Enable | bool |  |
| 3 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 3 | 17 | Thread Dispatch Priority | uint | 1=High |
| 3 | 25:18 | Binding Table Entry Count | uint |  |
| 3 | 29:27 | Sampler Count | uint | 0=No Samplers, 1=1-4 Samplers, 2=5-8 Samplers, 3=9-12 Samplers, 4=13-16 Samplers |
| 3 | 30 | Vector Mask Enable | bool |  |
| 3 | 31 | Single Vertex Dispatch | bool |  |
| 4 | 3:0 | Per-Thread Scratch Space | uint |  |
| 4-5 | 63:10 | Scratch Space Base Pointer | address |  |
| 6 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 6 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 6 | 24:20 | Dispatch GRF Start Register For URB Data | uint |  |
| 7 | 0 | Enable | bool |  |
| 7 | 1 | Vertex Cache Disable | bool |  |
| 7 | 2 | SIMD8 Dispatch Enable | bool |  |
| 7 | 10 | Statistics Enable | bool |  |
| 7 | 31:23 | Maximum Number of Threads | uint |  |
| 8 | 7:0 | User Clip Distance Cull Test Enable Bitmask | uint |  |
| 8 | 15:8 | User Clip Distance Clip Test Enable Bitmask | uint |  |
| 8 | 20:16 | Vertex URB Entry Output Length | uint |  |
| 8 | 26:21 | Vertex URB Entry Output Read Offset | uint |  |

### 3DSTATE_WM

DW0 = 0x78140000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 20 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Force Kill Pixel Enable | uint | 1=ForceOff, 2=ForceON |
| 1 | 2 | Point Rasterization Rule | uint | 0=RASTRULE_UPPER_LEFT, 1=RASTRULE_UPPER_RIGHT |
| 1 | 3 | Line Stipple Enable | bool |  |
| 1 | 4 | Polygon Stipple Enable | bool |  |
| 1 | 7:6 | Line Antialiasing Region Width | uint | 0=0.5 pixels, 1=1.0 pixels, 2=2.0 pixels, 3=4.0 pixels |
| 1 | 9:8 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels, 1=1.0 pixels, 2=2.0 pixels, 3=4.0 pixels |
| 1 | 16:11 | Barycentric Interpolation Mode | uint | 1=BIM_PERSPECTIVE_PIXEL, 2=BIM_PERSPECTIVE_CENTROID, 4=BIM_PERSPECTIVE_SAMPLE, 8=BIM_LINEAR_PIXEL, 16=BIM_LINEAR_CENTROID, 32=BIM_LINEAR_SAMPLE |
| 1 | 18:17 | Position ZW Interpolation Mode | uint | 0=INTERP_PIXEL, 2=INTERP_CENTROID, 3=INTERP_SAMPLE |
| 1 | 20:19 | Force Thread Dispatch Enable | uint | 1=ForceOff, 2=ForceON |
| 1 | 22:21 | Early Depth/Stencil Control | uint | 0=EDSC_NORMAL, 1=EDSC_PSEXEC, 2=EDSC_PREPS |
| 1 | 26 | Legacy Diamond Line Rasterization | bool |  |
| 1 | 27 | Legacy Hierarchical Depth Buffer Resolve Enable | bool |  |
| 1 | 28 | Legacy Depth Buffer Resolve Enable | bool |  |
| 1 | 30 | Legacy Depth Buffer Clear Enable | bool |  |
| 1 | 31 | Statistics Enable | bool |  |

### 3DSTATE_WM_CHROMAKEY

DW0 = 0x784c0000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 76 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31 | ChromaKey Kill Enable | bool |  |

### 3DSTATE_WM_DEPTH_STENCIL

DW0 = 0x784e0001, length 3 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 78 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Depth Buffer Write Enable | bool |  |
| 1 | 1 | Depth Test Enable | bool |  |
| 1 | 2 | Stencil Buffer Write Enable | bool |  |
| 1 | 3 | Stencil Test Enable | bool |  |
| 1 | 4 | Double Sided Stencil Enable | bool |  |
| 1 | 7:5 | Depth Test Function | 3D_Compare_Function |  |
| 1 | 10:8 | Stencil Test Function | 3D_Compare_Function |  |
| 1 | 13:11 | Backface Stencil Pass Depth Pass Op | 3D_Stencil_Operation |  |
| 1 | 16:14 | Backface Stencil Pass Depth Fail Op | 3D_Stencil_Operation |  |
| 1 | 19:17 | Backface Stencil Fail Op | 3D_Stencil_Operation |  |
| 1 | 22:20 | Backface Stencil Test Function | 3D_Compare_Function |  |
| 1 | 25:23 | Stencil Pass Depth Pass Op | 3D_Stencil_Operation |  |
| 1 | 28:26 | Stencil Pass Depth Fail Op | 3D_Stencil_Operation |  |
| 1 | 31:29 | Stencil Fail Op | 3D_Stencil_Operation |  |
| 2 | 7:0 | Backface Stencil Write Mask | uint |  |
| 2 | 15:8 | Backface Stencil Test Mask | uint |  |
| 2 | 23:16 | Stencil Write Mask | uint |  |
| 2 | 31:24 | Stencil Test Mask | uint |  |

### 3DSTATE_WM_HZ_OP

DW0 = 0x78520003, length 5 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 82 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:13 | Number of Multisamples | uint |  |
| 1 | 23:16 | Stencil Clear Value | uint |  |
| 1 | 25 | Full Surface Depth and Stencil Clear | bool |  |
| 1 | 26 | Pixel Position Offset Enable | bool |  |
| 1 | 27 | Hierarchical Depth Buffer Resolve Enable | bool |  |
| 1 | 28 | Depth Buffer Resolve Enable | bool |  |
| 1 | 29 | Scissor Rectangle Enable | bool |  |
| 1 | 30 | Depth Buffer Clear Enable | bool |  |
| 1 | 31 | Stencil Buffer Clear Enable | bool |  |
| 2 | 15:0 | Clear Rectangle X Min | uint |  |
| 2 | 31:16 | Clear Rectangle Y Min | uint |  |
| 3 | 15:0 | Clear Rectangle X Max | uint |  |
| 3 | 31:16 | Clear Rectangle Y Max | uint |  |
| 4 | 15:0 | Sample Mask | uint |  |

### GPGPU_CSR_BASE_ADDRESS

DW0 = 0x61040001, length 3 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:12 | GPGPU CSR Base Address | address |  |

### GPGPU_WALKER

DW0 = 0x7105000d, length 15 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 13 |
| 0 | 8 | Predicate Enable | bool |  |
| 0 | 10 | Indirect Parameter Enable | bool |  |
| 0 | 23:16 | SubOpcode | uint | default 5 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Interface Descriptor Offset | uint |  |
| 2 | 16:0 | Indirect Data Length | uint |  |
| 3 | 31:6 | Indirect Data Start Address | offset |  |
| 4 | 5:0 | Thread Width Counter Maximum | uint |  |
| 4 | 13:8 | Thread Height Counter Maximum | uint |  |
| 4 | 21:16 | Thread Depth Counter Maximum | uint |  |
| 4 | 31:30 | SIMD Size | uint | 0=SIMD8, 1=SIMD16, 2=SIMD32 |
| 5 | 31:0 | Thread Group ID Starting X | uint |  |
| 7 | 31:0 | Thread Group ID X Dimension | uint |  |
| 8 | 31:0 | Thread Group ID Starting Y | uint |  |
| 10 | 31:0 | Thread Group ID Y Dimension | uint |  |
| 11 | 31:0 | Thread Group ID Starting/Resume Z | uint |  |
| 12 | 31:0 | Thread Group ID Z Dimension | uint |  |
| 13 | 31:0 | Right Execution Mask | uint |  |
| 14 | 31:0 | Bottom Execution Mask | uint |  |

### MEDIA_CURBE_LOAD

DW0 = 0x70010002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | SubOpcode | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 2 | 16:0 | CURBE Total Data Length | uint |  |
| 3 | 31:0 | CURBE Data Start Address | uint |  |

### MEDIA_INTERFACE_DESCRIPTOR_LOAD

DW0 = 0x70020002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | SubOpcode | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 2 | 16:0 | Interface Descriptor Total Length | uint |  |
| 3 | 31:0 | Interface Descriptor Data Start Address | offset |  |

### MEDIA_OBJECT

DW0 = 0x71000004, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | Media Command Sub-Opcode | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Media Command Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Interface Descriptor Offset | uint |  |
| 2 | 16:0 | Indirect Data Length | uint |  |
| 2 | 18:17 | SubSlice Destination Select | uint | 2=SubSlice 2, 1=SubSlice 1, 0=SubSlice 0 |
| 2 | 20:19 | Slice Destination Select | uint | 0=Slice 0, 1=Slice 1, 2=Slice 2 |
| 2 | 21 | Use Scoreboard | uint | 0=Not using scoreboard, 1=Using scoreboard |
| 2 | 22 | Force Destination | uint |  |
| 2 | 24 | Thread Synchronization | uint | 0=No thread synchronization, 1=Thread dispatch is synchronized by the 'spawn root thread' message |
| 2 | 31 | Children Present | bool |  |
| 3 | 31:0 | Indirect Data Start Address | address |  |
| 4 | 8:0 | Scoreboard X | uint |  |
| 4 | 24:16 | Scoredboard Y | uint |  |
| 5 | 7:0 | Scoreboard Mask | uint |  |
| 5 | 19:16 | Scoreboard Color | uint |  |
| 6+ | | *array of n elements, 32 bits each, from DW 6; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Inline Data | uint |  |

### MEDIA_OBJECT_GRPID

DW0 = 0x71060005, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 5 |
| 0 | 23:16 | Media Command Sub-Opcode | uint | default 6 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Media Command Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Interface Descriptor Offset | uint |  |
| 2 | 16:0 | Indirect Data Length | uint |  |
| 2 | 18:17 | SubSlice Destination Select | uint | 2=SubSlice 2, 1=SubSlice 1, 0=SubSlice 0 |
| 2 | 20:19 | Slice Destination Select | uint | 0=Slice 0, 1=Slice 1, 2=Slice 2 |
| 2 | 21 | Use Scoreboard | uint | 0=Not using scoreboard, 1=Using scoreboard |
| 2 | 22 | Force Destination | uint |  |
| 2 | 23 | End of Thread Group | uint |  |
| 3 | 31:0 | Indirect Data Start Address | address |  |
| 4 | 8:0 | Scoreboard X | uint |  |
| 4 | 24:16 | Scoreboard Y | uint |  |
| 5 | 7:0 | Scoreboard Mask | uint |  |
| 5 | 19:16 | Scoreboard Color | uint |  |
| 6 | 31:0 | GroupID | uint |  |
| 7+ | | *array of n elements, 32 bits each, from DW 7; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Inline Data | uint |  |

### MEDIA_OBJECT_PRT

DW0 = 0x7102000e, length 16 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 14 |
| 0 | 23:16 | SubOpcode | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Interface Descriptor Offset | uint |  |
| 2 | 22 | PRT_FenceType | uint | 0=Root thread queue, 1=VFE state flush |
| 2 | 23 | PRT_Fence Needed | bool |  |
| 2 | 31 | Children Present | bool |  |
| 4+ | | *array of 12 elements, 32 bits each, from DW 4; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Inline Data | uint |  |

### MEDIA_OBJECT_WALKER

DW0 = 0x7103000f, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 15 |
| 0 | 23:16 | SubOpcode | uint | default 3 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Interface Descriptor Offset | uint |  |
| 2 | 16:0 | Indirect Data Length | uint |  |
| 2 | 21 | Use Scoreboard | uint | 0=Not using scoreboard, 1=Using scoreboard |
| 2 | 24 | Thread Synchronization | uint | 0=No thread synchronization, 1=Thread dispatch is synchronized by the 'spawn root thread' message |
| 2 | 31 | Children Present | uint |  |
| 3 | 31:0 | Indirect Data Start Address | offset |  |
| 5 | 7:0 | Scoreboard Mask | uint |  |
| 5 | 31:8 | Group ID Loop Select | uint |  |
| 6 | 9:8 | Mid-Loop Unit X | int |  |
| 6 | 13:12 | Local Mid-Loop Unit Y | int |  |
| 6 | 20:16 | Middle Loop Extra Steps | uint |  |
| 6 | 27:24 | Color Count Minus One | uint |  |
| 7 | 9:0 | Local Loop Exec Count | uint |  |
| 7 | 25:16 | Global Loop Exec Count | uint |  |
| 8 | 8:0 | Block Resolution X | uint |  |
| 8 | 24:16 | Block Resolution Y | uint |  |
| 9 | 8:0 | Local Start X | uint |  |
| 9 | 24:16 | Local Start Y | uint |  |
| 11 | 9:0 | Local Outer Loop Stride X | int |  |
| 11 | 25:16 | Local Outer Loop Stride Y | int |  |
| 12 | 9:0 | Local Inner Loop Unit X | int |  |
| 12 | 25:16 | Local Inner Loop Unit Y | int |  |
| 13 | 8:0 | Global Resolution X | uint |  |
| 13 | 24:16 | Global Resolution Y | uint |  |
| 14 | 9:0 | Global Start X | int |  |
| 14 | 25:16 | Global Start Y | int |  |
| 15 | 9:0 | Global Outer Loop Stride X | int |  |
| 15 | 25:16 | Global Outer Loop Stride Y | int |  |
| 16 | 9:0 | Global Inner Loop Unit X | int |  |
| 16 | 25:16 | Global Inner Loop Unit Y | int |  |
| 17+ | | *array of n elements, 32 bits each, from DW 17; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Inline Data | uint |  |

### MEDIA_STATE_FLUSH

DW0 = 0x70040000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | SubOpcode | uint | default 4 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Interface Descriptor Offset | uint |  |
| 1 | 6 | Watermark Required | uint |  |
| 1 | 7 | Flush to GO | bool |  |

### MEDIA_VFE_STATE

DW0 = 0x70000007, length 9 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | DWord Length | uint | default 7 |
| 0 | 23:16 | SubOpcode | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:0 | Per Thread Scratch Space | uint |  |
| 1 | 7:4 | Stack Size | uint |  |
| 1-2 | 47:10 | Scratch Space Base Pointer | address |  |
| 3 | 6 | Bypass Gateway Control | uint | 0=Maintaining OpenGateway/ForwardMsg/CloseGateway protocol (legacy mode), 1=Bypassing OpenGateway/CloseGateway protocol |
| 3 | 7 | Reset Gateway Timer | uint | 0=Maintaining the existing timestamp state, 1=Resetting relative timer and latching the global timestamp |
| 3 | 15:8 | Number of URB Entries | uint |  |
| 3 | 31:16 | Maximum Number of Threads | uint |  |
| 4 | 1:0 | Slice Disable | uint | 0=All Subslices Enabled, 1=Only Slice 0 Enabled, 3=Only Slice 0 Subslice 0 Enabled |
| 5 | 15:0 | CURBE Allocation Size | uint |  |
| 5 | 31:16 | URB Entry Allocation Size | uint |  |
| 6 | 7:0 | Scoreboard Mask | uint |  |
| 6 | 30 | Scoreboard Type | uint | 0=Stalling Scoreboard, 1=Non-Stalling Scoreboard |
| 6 | 31 | Scoreboard Enable | bool |  |
| 7 | 3:0 | Scoreboard 0 Delta X | int |  |
| 7 | 7:4 | Scoreboard 0 Delta Y | int |  |
| 7 | 11:8 | Scoreboard 1 Delta X | int |  |
| 7 | 15:12 | Scoreboard 1 Delta Y | int |  |
| 7 | 19:16 | Scoreboard 2 Delta X | int |  |
| 7 | 23:20 | Scoreboard 2 Delta Y | int |  |
| 7 | 27:24 | Scoreboard 3 Delta X | int |  |
| 7 | 31:28 | Scoreboard 3 Delta Y | int |  |
| 8 | 3:0 | Scoreboard 4 Delta X | int |  |
| 8 | 7:4 | Scoreboard 4 Delta Y | int |  |
| 8 | 11:8 | Scoreboard 5 Delta X | int |  |
| 8 | 15:12 | Scoreboard 5 Delta Y | int |  |
| 8 | 19:16 | Scoreboard 6 Delta X | int |  |
| 8 | 23:20 | Scoreboard 6 Delta Y | int |  |
| 8 | 27:24 | Scoreboard 7 Delta X | int |  |
| 8 | 31:28 | Scoreboard 7 Delta Y | int |  |

### MI_ARB_CHECK

DW0 = 0x02800000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 28:23 | MI Command Opcode | uint | default 5 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_ARB_ON_OFF

DW0 = 0x04000001, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Arbitration Enable | bool | default 1 |
| 0 | 28:23 | MI Command Opcode | uint | default 8 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_ATOMIC

DW0 = 0x17800001, length 3 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 15:8 | ATOMIC OPCODE | uint |  |
| 0 | 16 | Return Data Control | uint |  |
| 0 | 17 | CS STALL | uint |  |
| 0 | 18 | Inline Data | uint |  |
| 0 | 20:19 | Data Size | uint | 0=DWORD, 1=QWORD, 2=OCTWORD, 3=RESERVED |
| 0 | 21 | Post-Sync Operation | bool |  |
| 0 | 22 | Memory Type | uint | 0=Per Process Graphics Address, 1=Global Graphics Address |
| 0 | 28:23 | MI Command Opcode | uint | default 47 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1-2 | 47:2 | Memory Address | address |  |
| 3 | 31:0 | Operand1 Data Dword 0 | uint |  |
| 4 | 31:0 | Operand2 Data Dword 0 | uint |  |
| 5 | 31:0 | Operand1 Data Dword 1 | uint |  |
| 6 | 31:0 | Operand2 Data Dword 1 | uint |  |
| 7 | 31:0 | Operand1 Data Dword 2 | uint |  |
| 8 | 31:0 | Operand2 Data Dword 2 | uint |  |
| 9 | 31:0 | Operand1 Data Dword 3 | uint |  |
| 10 | 31:0 | Operand2 Data Dword 3 | uint |  |

### MI_BATCH_BUFFER_END

DW0 = 0x05000000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 28:23 | MI Command Opcode | uint | default 10 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_BATCH_BUFFER_START

DW0 = 0x18800001, length 3 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 8 | Address Space Indicator | uint | prefix ASI; 0=GGTT, 1=PPGTT |
| 0 | 10 | Resource Streamer Enable | bool |  |
| 0 | 15 | Predication Enable | bool |  |
| 0 | 16 | Add Offset Enable | bool |  |
| 0 | 22 | Second Level Batch Buffer | uint | 0=First level batch, 1=Second level batch |
| 0 | 28:23 | MI Command Opcode | uint | default 49 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1-2 | 47:2 | Batch Buffer Start Address | address |  |

### MI_CLFLUSH

DW0 = 0x13800001, length variable DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 9:0 | DWord Length | uint | default 1 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 39 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 11:6 | Starting Cacheline Offset | uint |  |
| 1-2 | 47:12 | Page Base Address | address |  |
| 3+ | | *array of n elements, 32 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | DW Representing a Half Cache Line | uint |  |

### MI_CONDITIONAL_BATCH_BUFFER_END

DW0 = 0x1b000001, length 3 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 21 | Compare Semaphore | uint | default 0 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 54 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 31:0 | Compare Data Dword | uint |  |
| 2-3 | 47:3 | Compare Address | address |  |

### MI_COPY_MEM_MEM

DW0 = 0x17000003, length 5 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 21 | Use Global GTT Destination | bool |  |
| 0 | 22 | Use Global GTT Source | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 46 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1-2 | 63:2 | Destination Memory Address | address |  |
| 3-4 | 63:2 | Source Memory Address | address |  |

### MI_FLUSH_DW

DW0 = 0x13000003, length 5 DW, length field = total DW - 2, engine blitter, video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 5:0 | DWord Length | uint | default 3 |
| 0 | 7 | Video Pipeline Cache Invalidate | bool |  |
| 0 | 8 | Notify Enable | bool |  |
| 0 | 15:14 | Post-Sync Operation | uint |  |
| 0 | 18 | TLB Invalidate | bool |  |
| 0 | 21 | Store Data Index | uint |  |
| 0 | 28:23 | MI Command Opcode | uint | default 38 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 2 | Destination Address Type | uint | prefix DAT; 0=PPGTT, 1=GGTT |
| 1-2 | 47:3 | Address | address |  |
| 3-4 | 63:0 | Immediate Data | uint |  |

### MI_LOAD_REGISTER_IMM

DW0 = 0x11000001, length 3 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 11:8 | Byte Write Disables | uint |  |
| 0 | 28:23 | MI Command Opcode | uint | default 34 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 22:2 | Register Offset | offset |  |
| 2 | 31:0 | Data DWord | uint |  |
| 2+ | | *array of n elements, 64 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 22:2 | Register Offset | offset |  |
| [] 1 | 31:0 | Data DWord | uint |  |

### MI_LOAD_REGISTER_MEM

DW0 = 0x14800002, length 4 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 21 | Async Mode Enable | bool |  |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 41 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 22:2 | Register Address | offset |  |
| 2-3 | 63:2 | Memory Address | address |  |

### MI_LOAD_REGISTER_REG

DW0 = 0x15000001, length 3 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 28:23 | MI Command Opcode | uint | default 42 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 22:2 | Source Register Address | offset |  |
| 2 | 22:2 | Destination Register Address | offset |  |

### MI_LOAD_SCAN_LINES_EXCL

DW0 = 0x09800000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 5:0 | DWord Length | uint | default 0 |
| 0 | 21:19 | Display (Plane) Select | uint | 0=Display Plane A, 1=Display Plane B, 4=Display Plane C |
| 0 | 28:23 | MI Command Opcode | uint | default 19 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 12:0 | End Scan Line Number | uint |  |
| 1 | 28:16 | Start Scan Line Number | uint |  |

### MI_LOAD_SCAN_LINES_INCL

DW0 = 0x09000000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 5:0 | DWord Length | uint | default 0 |
| 0 | 18:17 | Scan Line Event Done Forward | uint |  |
| 0 | 21:19 | Display (Plane) Select | uint | 0=Display Plane A, 1=Display Plane B, 4=Display Plane C |
| 0 | 28:23 | MI Command Opcode | uint | default 18 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 12:0 | End Scan Line Number | uint |  |
| 1 | 28:16 | Start Scan Line Number | uint |  |

### MI_LOAD_URB_MEM

DW0 = 0x16000002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 28:23 | MI Command Opcode | uint | default 44 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 14:2 | URB Address | uint |  |
| 2-3 | 63:6 | Memory Address | address |  |

### MI_MATH

DW0 = 0x0d000000, length variable DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 5:0 | DWord Length | uint | default 0 |
| 0 | 28:23 | MI Command Opcode | uint | default 26 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1+ | | *array of n elements, 32 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Instruction | MI_MATH_ALU_INSTRUCTION |  |

### MI_NOOP

DW0 = 0x00000000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 21:0 | Identification Number | uint |  |
| 0 | 22 | Identification Number Register Write Enable | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_PREDICATE

DW0 = 0x06000000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 1:0 | Compare Operation | uint | prefix COMPARE; 0=TRUE, 1=FALSE, 2=SRCS_EQUAL, 3=DELTAS_EQUAL |
| 0 | 4:3 | Combine Operation | uint | prefix COMBINE; 0=SET, 1=AND, 2=OR, 3=XOR |
| 0 | 7:6 | Load Operation | uint | prefix LOAD; 0=KEEP, 2=LOAD, 3=LOADINV |
| 0 | 28:23 | MI Command Opcode | uint | default 12 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_REPORT_HEAD

DW0 = 0x03800000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 28:23 | MI Command Opcode | uint | default 7 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_REPORT_PERF_COUNT

DW0 = 0x14000002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 5:0 | DWord Length | uint | default 2 |
| 0 | 28:23 | MI Command Opcode | uint | default 40 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 0 | Use Global GTT | bool |  |
| 1 | 4 | Core Mode Enable | uint |  |
| 1-2 | 63:6 | Memory Address | address |  |
| 3 | 31:0 | Report ID | uint |  |

### MI_RS_CONTEXT

DW0 = 0x07800000, length 1 DW, length field = total DW - 1, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Resource Streamer Save | uint | prefix RS; 0=Restore, 1=Save |
| 0 | 28:23 | MI Command Opcode | uint | default 15 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_RS_CONTROL

DW0 = 0x03000000, length 1 DW, length field = total DW - 1, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Resource Streamer Control | uint | prefix RS; 0=Stop, 1=Start |
| 0 | 28:23 | MI Command Opcode | uint | default 6 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_RS_STORE_DATA_IMM

DW0 = 0x15800002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 28:23 | MI Command Opcode | uint | default 43 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 0 | Core Mode Enable | uint |  |
| 1-2 | 63:2 | Destination Address | address |  |
| 3 | 31:0 | Data DWord 0 | uint |  |

### MI_SEMAPHORE_SIGNAL

DW0 = 0x0d800000, length 2 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 17:15 | Target Engine Select | uint | 0=RCS, 1=VCS0, 2=BCS, 3=VECS, 4=VCS1 |
| 0 | 21 | Post-Sync Operation | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 27 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 31:0 | Target Context ID | uint |  |

### MI_SEMAPHORE_WAIT

DW0 = 0x0e000002, length 4 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 14:12 | Compare Operation | uint | prefix COMPARE; 0=SAD_GREATER_THAN_SDD, 1=SAD_GREATER_THAN_OR_EQUAL_SDD, 2=SAD_LESS_THAN_SDD, 3=SAD_LESS_THAN_OR_EQUAL_SDD, 4=SAD_EQUAL_SDD, 5=SAD_NOT_EQUAL_SDD |
| 0 | 15 | Wait Mode | uint | 1=Polling Mode, 0=Signal Mode |
| 0 | 22 | Memory Type | uint | 0=Per Process Graphics Address, 1=Global Graphics Address |
| 0 | 28:23 | MI Command Opcode | uint | default 28 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 31:0 | Semaphore Data Dword | uint |  |
| 2 | 31:2 | Semaphore Address | address |  |
| 3 | 15:0 | Semaphore Address High | address |  |

### MI_SET_CONTEXT

DW0 = 0x0c000000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 28:23 | MI Command Opcode | uint | default 24 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 0 | Restore Inhibit | uint |  |
| 1 | 1 | Force Restore | uint |  |
| 1 | 2 | Resource Streamer State Restore Enable | bool |  |
| 1 | 3 | Resource Streamer State Save Enable | bool |  |
| 1 | 4 | Core Mode Enable | bool |  |
| 1 | 8 | Reserved, Must be 1 | uint |  |
| 1 | 31:12 | Logical Context Address | address |  |

### MI_SET_PREDICATE

DW0 = 0x00800000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 3:0 | Predicate Enable | uint | 0=NOOP Never, 1=NOOP On Result2 Clear, 2=NOOP On Result2 Set, 3=NOOP On Result Clear, 4=NOOP On Result Set, 5=Execute when one slice enabled., 6=Execute when two slices are enabled., 7=Execute when three slices are enabled., 15=NOOP Always |
| 0 | 28:23 | MI Command Opcode | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_STORE_DATA_IMM

DW0 = 0x10000002, length 4 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 9:0 | DWord Length | uint | default 2 |
| 0 | 21 | Store Qword | uint |  |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 32 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 0 | Core Mode Enable | uint |  |
| 1-2 | 47:2 | Address | address |  |
| 3-4 | 63:0 | Immediate Data | uint |  |

### MI_STORE_DATA_INDEX

DW0 = 0x10800001, length 3 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 21 | Use Per-Process Hardware Status Page | uint |  |
| 0 | 28:23 | MI Command Opcode | uint | default 33 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 11:2 | Offset | uint |  |
| 2 | 31:0 | Data DWord 0 | uint |  |
| 3 | 31:0 | Data DWord 1 | uint |  |

### MI_STORE_REGISTER_MEM

DW0 = 0x12000002, length 4 DW, length field = total DW - 2, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 21 | Predicate Enable | bool |  |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 36 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 22:2 | Register Address | offset |  |
| 2-3 | 63:2 | Memory Address | address |  |

### MI_STORE_URB_MEM

DW0 = 0x16800002, length 4 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 28:23 | MI Command Opcode | uint | default 45 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 14:2 | URB Address | uint |  |
| 2-3 | 63:6 | Memory Address | address |  |

### MI_SUSPEND_FLUSH

DW0 = 0x05800000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Suspend Flush | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 11 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_TOPOLOGY_FILTER

DW0 = 0x06800000, length 1 DW, length field = total DW - 1, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 5:0 | Topology Filter Value | 3D_Prim_Topo_Type |  |
| 0 | 28:23 | MI Command Opcode | uint | default 13 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_URB_ATOMIC_ALLOC

DW0 = 0x04800000, length 1 DW, length field = total DW - 1, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 8:0 | URB Atomic Storage Size | uint |  |
| 0 | 19:12 | URB Atomic Storage Offset | uint |  |
| 0 | 28:23 | MI Command Opcode | uint | default 9 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_URB_CLEAR

DW0 = 0x0c800000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 28:23 | MI Command Opcode | uint | default 25 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 14:0 | URB Address | offset |  |
| 1 | 29:16 | URB Clear Length | uint |  |

### MI_USER_INTERRUPT

DW0 = 0x01000000, length 1 DW, length field = total DW - 1, engine any.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 28:23 | MI Command Opcode | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_WAIT_FOR_EVENT

DW0 = 0x01800000, length 1 DW, length field = total DW - 1, engine render, blitter.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Display Pipe A Scan Line Wait Enable | bool |  |
| 0 | 1 | Display Plane A Flip Pending Wait Enable | bool |  |
| 0 | 2 | Display Sprite A Flip Pending Wait Enable | bool |  |
| 0 | 3 | Display Pipe A Vertical Blank Wait Enable | bool |  |
| 0 | 8 | Display Pipe B Scan Line Wait Enable | bool |  |
| 0 | 9 | Display Plane B Flip Pending Wait Enable | bool |  |
| 0 | 10 | Display Sprite B Flip Pending Wait Enable | bool |  |
| 0 | 11 | Display Pipe B Vertical Blank Wait Enable | bool |  |
| 0 | 14 | Display Pipe C Scan Line Wait Enable | bool |  |
| 0 | 15 | Display Plane C Flip Pending Wait Enable | bool |  |
| 0 | 20 | Display Sprite C Flip Pending Wait Enable | bool |  |
| 0 | 21 | Display Pipe C Vertical Blank Wait Enable | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 0 |

### PIPELINE_SELECT

DW0 = 0x69040000, length 1 DW, length field = total DW - 1, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 1:0 | Pipeline Selection | uint | 0=3D, 1=Media, 2=GPGPU |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

### PIPE_CONTROL

DW0 = 0x7a000004, length 6 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 2 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Depth Cache Flush Enable | bool |  |
| 1 | 1 | Stall At Pixel Scoreboard | bool |  |
| 1 | 2 | State Cache Invalidation Enable | bool |  |
| 1 | 3 | Constant Cache Invalidation Enable | bool |  |
| 1 | 4 | VF Cache Invalidation Enable | bool |  |
| 1 | 5 | DC Flush Enable | bool |  |
| 1 | 7 | Pipe Control Flush Enable | bool |  |
| 1 | 8 | Notify Enable | bool |  |
| 1 | 9 | Indirect State Pointers Disable | bool |  |
| 1 | 10 | Texture Cache Invalidation Enable | bool |  |
| 1 | 11 | Instruction Cache Invalidate Enable | bool |  |
| 1 | 12 | Render Target Cache Flush Enable | bool |  |
| 1 | 13 | Depth Stall Enable | bool |  |
| 1 | 15:14 | Post Sync Operation | uint | 0=No Write, 1=Write Immediate Data, 2=Write PS Depth Count, 3=Write Timestamp |
| 1 | 16 | Generic Media State Clear | bool |  |
| 1 | 18 | TLB Invalidate | bool |  |
| 1 | 19 | Global Snapshot Count Reset | bool |  |
| 1 | 20 | Command Streamer Stall Enable | bool |  |
| 1 | 21 | Store Data Index | uint |  |
| 1 | 23 | LRI Post Sync Operation | uint | 0=No LRI Operation, 1=MMIO Write Immediate Data |
| 1 | 24 | Destination Address Type | uint | prefix DAT; 0=PPGTT, 1=GGTT |
| 2-3 | 47:2 | Address | address |  |
| 4-5 | 63:0 | Immediate Data | uint |  |

### STATE_BASE_ADDRESS

DW0 = 0x6101000e, length 16 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 14 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | General State Base Address Modify Enable | bool |  |
| 1 | 10:4 | General State MOCS | uint | must be non-zero |
| 1-2 | 63:12 | General State Base Address | address |  |
| 3 | 22:16 | Stateless Data Port Access MOCS | uint | must be non-zero |
| 4 | 0 | Surface State Base Address Modify Enable | bool |  |
| 4 | 10:4 | Surface State MOCS | uint | must be non-zero |
| 4-5 | 63:12 | Surface State Base Address | address |  |
| 6 | 0 | Dynamic State Base Address Modify Enable | bool |  |
| 6 | 10:4 | Dynamic State MOCS | uint | must be non-zero |
| 6-7 | 63:12 | Dynamic State Base Address | address |  |
| 8 | 0 | Indirect Object Base Address Modify Enable | bool |  |
| 8 | 10:4 | Indirect Object MOCS | uint | must be non-zero |
| 8-9 | 63:12 | Indirect Object Base Address | address |  |
| 10 | 0 | Instruction Base Address Modify Enable | bool |  |
| 10 | 10:4 | Instruction MOCS | uint | must be non-zero |
| 10-11 | 63:12 | Instruction Base Address | address |  |
| 12 | 0 | General State Buffer Size Modify Enable | bool |  |
| 12 | 31:12 | General State Buffer Size | uint |  |
| 13 | 0 | Dynamic State Buffer Size Modify Enable | bool |  |
| 13 | 31:12 | Dynamic State Buffer Size | uint |  |
| 14 | 0 | Indirect Object Buffer Size Modify Enable | bool |  |
| 14 | 31:12 | Indirect Object Buffer Size | uint |  |
| 15 | 0 | Instruction Buffer size Modify Enable | bool |  |
| 15 | 31:12 | Instruction Buffer Size | uint |  |

### STATE_PREFETCH

DW0 = 0x60030000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 3 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2:0 | Prefetch Count | uint |  |
| 1 | 31:6 | Prefetch Pointer | address |  |

### STATE_SIP

DW0 = 0x61020001, length 3 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:4 | System Instruction Pointer | offset |  |

### SWTESS_BASE_ADDRESS

DW0 = 0x61030000, length 2 DW, length field = total DW - 2, engine render.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 3 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 11:8 | SW Tessellation MOCS | uint | must be non-zero |
| 1-2 | 47:12 | SW Tessellation Base Address | address |  |
