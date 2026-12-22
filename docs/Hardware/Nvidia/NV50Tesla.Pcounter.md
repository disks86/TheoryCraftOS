# NV50 (Tesla) PCOUNTER: performance counters

Companion to [NV50Tesla.md](NV50Tesla.md). PCOUNTER is the hardware performance-monitoring unit. Neither nvkm in this Linux tree
(it has no `nvkm/engine/pm`) nor Mesa programs it on this family (Mesa's NV50 queries read the shader multiprocessors' own counters
and the 3D class's query reports instead, NV50Tesla.md 11.8), so the whole of this document comes from envytools
`docs/hw/pcounter/intro.rst` (registers, modes, record format) and `docs/hw/pcounter/tesla.rst` (signals). The signal tables in
section 7 are generated from tesla.rst by a script (`gen_pcounter.py`, kept outside the repository: it parses the reStructuredText
tables, keeps the signal name and the per-chip numbers, drops the free-text column and counts, but does not list, the signals whose
name is unknown).

## 1. Overview

- MMIO window `0x00a000`-`0x00afff` on the whole family (G80 to GT218 and MCP89). PCOUNTER has no PMC_ENABLE bit and no interrupt on
  these chips: it is always powered and is polled.
- It is made of up to 8 identical counter units called domains, each clocked by a different clock so that events in that clock can
  be counted. The domains on this family:

| Domain | G80 | G84-GT218 except MCP7x | MCP77, MCP79 |
|---|---|---|---|
| 0 | host clock | host clock | host clock |
| 1 | core clock A | core clock A | core clock A |
| 2 | core clock B | core clock B | core clock B |
| 3 | shader clock | shader clock | shader clock |
| 4 | memory clock | memory clock | core clock C |
| 5 | (none) | core clock C | video decoder clock |
| 6 | (none) | video decoder clock | core clock D |
| 7 | (none) | core clock D | (none) |

- Each domain sees up to 256 one-bit signals (section 7). The positions are packed per chip, so the same signal has different numbers
  on different chips.
- Revisions inside the family: G84 added record mode, the SWAP input selection and the PERIODIC signal; G92 added the delayed-argument
  selections of the logic operations (bits 18-20 of the `_OP` registers) and the high byte of the record address; GT215 added the two
  USER signals per domain.

## 2. Registers

`d` is the domain index 0-7. All offsets are absolute.

| Address | Name | Chips | Meaning |
|---|---|---|---|
| `0xa400 + 4d` | PRE_SRC | all | Four signal numbers, one per byte (bits 7:0 signal 0 ... 31:24 signal 3) |
| `0xa420 + 4d` | PRE_OP | all | Logic operation (section 3). Writing it starts single-event counting and, on G84+, swaps in quad mode |
| `0xa440 + 4d` | START_SRC | all | As PRE_SRC |
| `0xa460 + 4d` | START_OP | all | |
| `0xa480 + 4d` | EVENT_SRC | all | |
| `0xa4a0 + 4d` | EVENT_OP | all | |
| `0xa4c0 + 4d` | STOP_SRC | all | |
| `0xa4e0 + 4d` | STOP_OP | all | |
| `0xa500 + 4d` | SETFLAG_OP | all | Arguments: START_SRC[2], START_SRC[3], PRE_SRC[0], PRE_SRC[1] |
| `0xa520 + 4d` | CLRFLAG_OP | all | Arguments: PRE_SRC[2], PRE_SRC[3], START_SRC[0], START_SRC[1] |
| `0xa540 + 4d` | SRC_STATUS | all | Read-only: bits 3:0 the four PRE_SRC signals now, 7:4 START_SRC, 11:8 EVENT_SRC, 15:12 STOP_SRC |
| `0xa560 + 4d` | SPEC_SRC | G84+ | Bits 7:0 the SWAP signal, bits 15:8 a second input of unknown purpose ("UNK8") |
| `0xa580 + 4d` | USER_TRIGGER | GT215+ | Write-only. Bit 0 value of USER_0, bit 1 value of USER_1, bit 2 make USER_0 a one-cycle pulse, bit 3 the same for USER_1 |
| `0xa600 + 4d` | CTR_CYCLES | all | Cycles in the counting period |
| `0xa640 + 4d` | CTR_CYCLES_ALT | all | A second copy of CTR_CYCLES; how it differs is not known |
| `0xa680 + 4d` | CTR_EVENT | all | |
| `0xa6a0 + 4d` | RECORD_ADDRESS_HIGH | G92+ | Bits 39:32 of the record buffer address |
| `0xa6c0 + 4d` | CTR_START | all | |
| `0xa6e0 + 4d` | RECORD_STATUS | G84+ | Read-only. Bit 0 VM fault on the record buffer, bits 31:4 address of the next packet |
| `0xa700 + 4d` | CTR_PRE | all | Read: current value. Write: initial value for single-event mode |
| `0xa720 + 4d` | RECORD_LIMIT | G84+ | Last valid packet address (bits 31:4) |
| `0xa740 + 4d` | CTR_STOP | all | Read: current value. Write: initial value |
| `0xa760 + 4d` | RECORD_START | G84+ | Start address (bits 31:4, 16-byte aligned) |
| `0xa780 + 4d` | THRESHOLD | all | Threshold for CTR_START in single-event mode |
| `0xa7a0` | RECORD_CHAN | G84+ | Bits 29:0 channel instance, bit 31 VALID (bind the channel and the DMA object when written) |
| `0xa7a4` | RECORD_DMA | G84+ | Bits 15:0 DMA object for the record buffer (bound by the next RECORD_CHAN write) |
| `0xa7a8` | GCTRL | G84+ | Bit 0 RECORD_RESET (hold all record counters at 0), bit 4 PERIODIC_RESET (hold all PERIODIC generators at the start of their period) |
| `0xa7c0 + 4d` | CTRL | all | Section 4 |
| `0xa7e0 + 4d` | QUAD_ACK_TRIGGER | all | Write-only, bit 0: acknowledge one set of quad-mode counters |
| `0xa800 + 0x20 × d + 4i`, i < 8 | SIG_STATUS | all | Read-only: signals 32i to 32i + 31 of the domain, as they are now |

All counters are 32-bit and saturate at 0xffffffff.

## 3. Inputs and logic operations

Each domain derives its counting inputs from the 256 signals:

- PRE, START, EVENT, STOP: each made from four selected signals (the `_SRC` register) through a four-input logic operation.
- SETFLAG and CLRFLAG: four-input logic operations on signals already selected by PRE_SRC and START_SRC (above).
- SWAP (quad mode) and the unknown second special input: one signal each, no logic operation (SPEC_SRC).

`_OP` register layout:

| Bits | PRE_OP, START_OP | EVENT_OP, STOP_OP | SETFLAG_OP, CLRFLAG_OP |
|---|---|---|---|
| 15:0 | Truth table: the input is bit i, where i has bit k = argument k | same | same |
| 16 | Argument 0 taken from the previous cycle | same | same |
| 17 | Argument 1 taken from the previous cycle | same | same |
| 18 | G92+: argument 2 = source 0 of the previous cycle instead of source 2 | Argument 3 = the SETFLAG input of this cycle | G92+: argument 2 = (SETFLAG) START_SRC[2] or (CLRFLAG) PRE_SRC[2] of the previous cycle |
| 19 | G92+: argument 3 = source 1 of the previous cycle instead of source 3 | G92+: argument 2 = source 0 of the previous cycle | G92+: argument 3 = START_SRC[3] / PRE_SRC[3] of the previous cycle |
| 20 | | G92+: argument 3 = source 1 of the previous cycle (when bit 18 is clear) | |

Writing any `_SRC` or `_OP` register other than PRE_OP, a counter, THRESHOLD or CTRL stops a single-event count (the state returns
to INACTIVE).

Signals present in every domain at the end of its range (the "trailer", the last 0x14 signals; the start for each chip is the
PCOUNTER.TRAILER row in section 7), as offsets from the trailer base (base = the start of the row, rounded down to a multiple of 0x20,
so that each sits at the same bit of a SIG_STATUS word in every domain):

| Offset from base | Signal |
|---|---|
| 0x0c | Always 0 (G84+) |
| 0x0d | PERIODIC of this domain (G84+) |
| 0x0e | PGRAPH WRCACHE_FLUSH pulse (G84+; always 0 on G80) |
| 0x0f | PGRAPH PM_TRIGGER pulse (the PM_TRIGGER method of the 3D, 2D and compute classes) |
| 0x10-0x17 | EVENT input of domain 7, 6, ..., 0 |
| 0x18-0x1f | FLAG of domain 7, 6, ..., 0 |

Another domain's EVENT and FLAG pass through a synchroniser into this domain's clock; CTRL bits 11 and 13 choose how (section 4).

The PERIODIC signal (G84+) is a one-cycle pulse every 2^(9+n) cycles of the domain's clock, n = CTRL bits 23:21 (1 = 0x400 ... 7 =
0x10000, 0 = off).

## 4. CTRL (`0xa7c0 + 4d`)

| Bits | Field | Values |
|---|---|---|
| 1:0 | MODE | 0 SINGLE (single-event), 1 QUAD (quad-event), 2 RECORD (G84+) |
| 6:4 | CTR_MODE | 0 SIMPLE, 1 EVENT_B4, 2 EVENT_B6, 3 EXTRA_B4, 4 EXTRA_B6_EVENT_B2 |
| 8 | EVENT_CTR_PERIOD | Single-event mode: 0 CTR_EVENT counts one period, 1 it sums all periods |
| 11 | EVENT_IMPORT_MODE | Other domains' EVENT signals: 0 CONTINUOUS (level, two-cycle synchroniser), 1 PULSE (each rising edge becomes one pulse here) |
| 13 | FLAG_IMPORT_MODE | The same for FLAG signals |
| 16 | unknown | |
| 20 | RECORD_FORMAT | G84+: 0 LONG (32-byte packets, 12 event counters), 1 SHORT (16-byte packets, 4 event counters) |
| 23:21 | PERIODIC_PERIOD | G84+, above |
| 25:24 | QUAD_STATE | Read-only: 0 EMPTY, 1 VALID, 3 OVERFLOW |
| 27 | FAULT_CLEAR | Write 1: clear RECORD_STATUS bit 0. The domain stays stuck after a record-buffer fault until the GPU is reset, so this does not recover it |
| 29:28 | SINGLE_STATE | Read-only: 0 INACTIVE, 1 WAIT_PRE, 2 WAIT_START, 3 COUNTING |
| 30 | unknown | G92+ |

Counter modes. Three small integers are formed from selected signals: B4 = START_SRC[3:0] (signal 0 in the low bit), B6 = B4 plus
EVENT_SRC[2] (bit 4) and EVENT_SRC[3] (bit 5), B2 = EVENT_SRC[1:0].

- SIMPLE: CTR_EVENT += 1 on each cycle the EVENT input is 1.
- EVENT_B4 / EVENT_B6: CTR_EVENT += B4 / B6 on each cycle the EVENT input is 1.
- EXTRA_B4: CTR_EVENT as SIMPLE; in addition CTR_PRE (single mode, after the PRE wait) or CTR_START (quad mode) += B4 every cycle.
- EXTRA_B6_EVENT_B2: CTR_EVENT += B2 every cycle; CTR_PRE or CTR_START += B6 every cycle.

## 5. Modes

### 5.1 Single-event mode

State machine per domain:

1. Writing PRE_OP from INACTIVE clears CTR_EVENT, CTR_START, CTR_CYCLES and CTR_CYCLES_ALT, loads CTR_PRE and CTR_STOP from their
   written initial values, clears FLAG and enters WAIT_PRE.
2. WAIT_PRE: each cycle with PRE = 1 decrements CTR_PRE; a PRE pulse with CTR_PRE already 0 enters WAIT_START. So CTR_PRE + 1 PRE
   pulses are needed.
3. WAIT_START: START = 1 clears the cycle counters (and CTR_EVENT when EVENT_CTR_PERIOD = 0) and enters COUNTING.
4. COUNTING: counters advance as the counter mode says. STOP = 1 ends the period: CTR_START += 1 if CTR_EVENT ≥ THRESHOLD; then, if
   CTR_STOP is not 0, it is decremented and the state returns to WAIT_START, otherwise to INACTIVE. So one run has CTR_STOP + 1
   periods.

In every state but INACTIVE, CLRFLAG = 1 clears FLAG, else SETFLAG = 1 sets it. The counters are read directly; CTR_CYCLES holds the
length of the current or the last period.

### 5.2 Quad-event mode

Counters run continuously into hidden copies: CTR_CYCLES and CTR_CYCLES_ALT count cycles, CTR_EVENT and CTR_START follow the counter
mode (normally one per cycle the input is 1), CTR_PRE and CTR_STOP count cycles with PRE and STOP = 1. A SWAP (the SWAP input, or a
write to PRE_OP) copies the hidden counters to the readable registers and clears them, and raises QUAD_STATE one step (EMPTY to VALID,
VALID to OVERFLOW). Events on the same cycle as the swap count in the new period. Software reads the counters and writes 1 to
QUAD_ACK_TRIGGER, which lowers QUAD_STATE one step.

### 5.3 Record mode (G84+)

The domain writes packets to memory:

- A 48-bit cycle counter (cleared only by RECORD_START or GCTRL.RECORD_RESET, wraps), twelve 16-bit event counters (one per signal
  selected by PRE_SRC[0..3], START_SRC[0..3], EVENT_SRC[0..3]; +1 per cycle the signal is 1; saturate at 0xffff) and a 12-bit STOP
  counter (+1 per cycle STOP = 1; saturates at 0xfff).
- A packet is written when STOP has counted (normal case, the packet's STOP field is then 1) or when any event counter reaches
  0xf000 (the STOP field is then 0). Writing the packet clears the event and STOP counters. Each domain has room for one packet in
  flight; triggers that arrive while it is pending are not lost but the counters keep running into the next packet (STOP fields above
  1 show this).
- Packet layout, 16-bit little-endian words: 0x00, 0x02, 0x04 cycle counter bits 15:0, 31:16, 47:32; 0x06 bits 11:0 the STOP count;
  0x08-0x0e PRE_SRC[0..3] counters; 0x10-0x16 START_SRC[0..3]; 0x18-0x1e EVENT_SRC[0..3]. A SHORT packet is the first 16 bytes.

Setup:

1. CTRL.MODE = RECORD and the format; make sure no buffer is armed (or set GCTRL.RECORD_RESET).
2. RECORD_DMA = the DMA object, then RECORD_CHAN = channel instance | VALID (the order matters: the channel write performs both binds).
   PCOUNTER reaches memory as VM engine 0xb, client 0xf, DMA slot 0 (NV50Tesla.md 14.4).
3. RECORD_ADDRESS_HIGH (G92+; on G84-G86 the top byte is 0), RECORD_LIMIT, then RECORD_START. Writing RECORD_START arms the buffer and
   resets the counters; writing it while not in record mode leaves stale state and makes the first packet garbage.
4. Packets go to RECORD_STATUS's address, which advances by the packet size. Once a packet lands at or past RECORD_LIMIT, writing stops
   until RECORD_START is written again (at least one packet is always written). The address arithmetic is 32-bit, so a buffer must not
   cross a 4 GiB boundary of the virtual address space.
5. A VM fault on the buffer sets RECORD_STATUS bit 0 and leaves the domain stuck until a GPU reset.

## 6. Using it

- To measure the share of time a unit is busy: single-event or quad mode, EVENT = the unit's busy signal with a truth table of 0xaaaa
  (argument 0 alone), START and STOP from a periodic or user signal; busy share = CTR_EVENT / CTR_CYCLES.
- A falcon engine's FALCON range (PSEC, PCOPY, PDAEMON, PVLD, PPPP, PPDEC, PVCOMP; 0x14 signals each) is, in order from the start
  of the range (envytools `docs/hw/falcon/perf.rst`): +0x00 SLEEPING, +0x01 unknown (possibly FIFO idle), +0x02 IDLE, +0x03 and
  +0x04 unknown, +0x05 TA, +0x06-+0x0b unknown, +0x0c PM_TRIGGER, +0x0d WRCACHE_FLUSH, +0x0e-+0x13 six USER signals. The falcon
  drives the USER signals itself through its PM_TRIGGER register (falcon I/O 0x088: bits 5:0 pulse a user signal, bit 16
  WRCACHE_FLUSH, bit 17 unknown) and PM_MODE (0x08c, bits 5:0, meaning unknown).
- PCOUNTER.USER (GT215+) are the two USER_TRIGGER signals of the domain. PBSP.USER, PVP2.USER and PVP2_USER_0 are eight-signal ranges
  of the VP2 engines. Their microcode has an eight-field PM_SIGNAL register ([NV50Tesla.Video.md](NV50Tesla.Video.md) section 2);
  no source states that its fields are these signals.
- Rows named `CG` are three-signal groups of a unit's clock-gating logic (envytools gives no per-signal meaning).

## 7. Signals

Signal numbers are hexadecimal. `a-b` is a range, `--` means the chip has no such signal, `??` means envytools did not find it.
Names with `???` are units whose signal is known but not its meaning. The tables are as tesla.rst gives them; the G96 entry `r28`
for PVP2.CG_IFACE_DISABLE is printed that way in the source (most likely 28, like the other chips; check with SIG_STATUS).

### Host clock

| Signal | G80 | G84 | G86 | G92 | G94 | G96 | G98 | G200 | MCP77 | MCP79 | GT215 | GT216 | GT218 | MCP89 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| HOST_MEM_WR | 00 | 04 | 04 | 04 | 04 | 04 | 04 | 05 | ?? | ?? | 1a | 1a | 1a | ?? |
| PCOUNTER.USER | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | 2a-2b | 2a-2b | 2a-2b | 3a-3b |
| HOST_MEM_RD | 1a | 1f | 1f | 27 | 2a | 2a | 2a | 2e | ?? | ?? | 96 | 96 | 96 | ?? |
| PBUS_PCIE_RD | 1d | 22 | 22 | 2a | 2d | 2d | 2d | 31 | ?? | ?? | 99 | 99 | 99 | ?? |
| PTIMER_TIME_B12 | 27 | 2c | 2c | 34 | 37 | 37 | 37 | 3b | 53 | 53 | a3 | a3 | a3 | 4a |
| PBUS_PCIE_TRANS | 29 | 2e | 2e | 36 | 39 | 39 | 39 | 3d | ?? | ?? | a5 | a5 | a5 | ?? |
| PBUS_PCIE_WR | 2a | 2f | 2f | 37 | 3a | 3a | 3a | 3e | ?? | ?? | a6 | a6 | a6 | ?? |
| PCOUNTER.TRAILER | 2e-3f | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 6c-7f | 8c-9f | 8c-9f | ec-ff | ec-ff | ec-ff | 8c-9f |

Unnamed signals listed by envytools in this domain: 8.

### Core clock A

| Signal | G80 | G84 | G86 | G92 | G94 | G96 | G98 | G200 | MCP77 | MCP79 | GT215 | GT216 | GT218 | MCP89 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| TPC.GEOM.MUX | 10-16 | 00-06 | 00-06 | 00-06 | 00-06 | 00-06 | 00-06 | ?? | 00-06 | 00-06 | 00-06 | 00-06 | 00-06 | 00-06 |
| ZCULL.??? | 20-25 | 07-0c | 07-0c | 07-0c | 07-0c | 07-0c | 07-0c | 07-0c | ?? | ?? | 07-0c | 07-0c | 07-0c | ?? |
| TPC.RAST.??? | ?? | 19 | 19 | 19 | 19 | 19 | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| TPC.RAST.??? | ?? | 1a | 1a | 1a | 1a | 1a | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| PREGEOM.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 2f | ?? | ?? |
| PREGEOM.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 30 | ?? | ?? |
| POSTGEOM.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 33 | ?? | ?? |
| POSTGEOM.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 34 | ?? | ?? |
| RATTR.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 37 | 37 | ?? |
| APLANE.CG | -- | 31-33 | 31-33 | 31-33 | 31-33 | 31-33 | 31-33 | ?? | 39-3b | 39-3b | 39-3b | 39-3b | 39-3b | 39-3b |
| RATTR.CG | -- | 37-39 | 37-39 | 37-39 | 37-39 | 37-39 | 37-39 | ?? | 43-45 | 43-45 | 43-45 | 43-45 | 43-45 | 43-45 |
| ZCULL.??? | ?? | ?? | 4f | 4f | 4f | 4f | 4f | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| VFETCH.MUX | 26-3f | 66-7f | 66-7f | 66-7f | 66-7f | 66-7f | 66-7f | 46-5f | 46-5f | 46-5f | 46-5f | 46-5f | 46-5f | 46-5f |
| TPC.RAST.CG | -- | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 60-62 | 60-62 | 60-62 | 60-62 |
| PCOUNTER.USER | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | 69-6a | 69-6a | 69-6a | 69-6a |
| ZCULL.??? | 6e | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| ZCULL.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 75 | ?? | ?? | ?? | ?? |
| ZCULL.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 77 | ?? | ?? |
| APLANE.CG_IFACE_DISABLE | 73 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| VATTR.??? | 77-7b | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| VATTR.??? | ?? | 57 | ?? | 57 | 57 | 57 | 57 | ?? | 7d | ?? | ?? | 7f | 7f | ?? |
| VATTR.??? | ?? | 59 | ?? | 59 | 59 | 59 | 59 | ?? | 7f | ?? | ?? | 81 | 81 | ?? |
| VATTR.??? | 7c | 5c | 5c | 5c | 5c | 5c | 5c | 82 | ?? | ?? | 84 | 84 | 84 | ?? |
| VATTR.??? | 7d | 5d | 5d | 5d | 5d | 5d | 5d | 83 | ?? | ?? | 85 | 85 | 85 | ?? |
| VATTR.CG_IFACE_DISABLE | 7e | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| STRMOUT.??? | 7f | 5e | 5e | 5e | 5e | 5e | 5e | 84 | ?? | ?? | 86 | 86 | 86 | ?? |
| STRMOUT.??? | 80 | 5f | 5f | 5f | 5f | 5f | 5f | 85 | ?? | ?? | 87 | 87 | 87 | ?? |
| STRMOUT.??? | 81 | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| STRMOUT.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 85 | ?? | ?? | ?? | ?? | ?? |
| CLIPID.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 8a | ?? | 8c | 8c | ?? |
| CLIPID.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 8c | ?? | 8e | 8e | ?? |
| RMASK.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 8e | ?? | ?? | ?? | ?? | ?? |
| STRMOUT.CG_IFACE_DISABLE | 82 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| TPC.GEOM.??? | 8d | 85 | 85 | 85 | 85 | 85 | 85 | ?? | ?? | 91 | 93 | 93 | 93 | 93 |
| TPC.GEOM.??? | 8f | 87 | 87 | 87 | 87 | 87 | 87 | ?? | ?? | 93 | 95 | 95 | 95 | 95 |
| TPC.GEOM.??? | 91 | 89 | 89 | 89 | 89 | 89 | 89 | ?? | ?? | 95 | 97 | 97 | 97 | 97 |
| TPC.GEOM.??? | 93 | 8b | 8b | 8b | 8b | 8b | 8b | ?? | ?? | 97 | 99 | 99 | 99 | 99 |
| TPC.GEOM.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 91 | ?? | ?? | ?? | ?? | ?? |
| TPC.GEOM.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 93 | ?? | ?? | ?? | ?? | ?? |
| TPC.GEOM.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 95 | ?? | ?? | ?? | ?? | ?? |
| RATTR.CG_IFACE_DISABLE | 95 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| RATTR.??? | 96 | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| RATTR.??? | 97 | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| RATTR.??? | 98 | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| RATTR.??? | 99 | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| RATTR.??? | ?? | 8d | 8d | 8d | 8d | 8d | 8d | ?? | 97 | ?? | ?? | ?? | ?? | ?? |
| TPC.RAST.??? | 9b | 92 | 92 | 92 | 92 | 92 | 92 | ?? | 9c | 9e | a0 | a0 | a0 | a0 |
| TPC.RAST.??? | 9d | 94 | 94 | 94 | 94 | 94 | 94 | ?? | 9e | a0 | a2 | a2 | a2 | a2 |
| ENG2D.??? | ?? | ?? | 9b | 9b | 9b | 9b | 9b | ?? | ?? | a7 | ?? | a9 | ?? | ?? |
| ENG2D.??? | ?? | ?? | 9d | 9d | 9d | 9d | 9d | ?? | ?? | a9 | ?? | ab | ?? | ?? |
| ENG2D.CG_IFACE_DISABLE | a7 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| VCLIP.??? | b8 | ae | ?? | ae | ae | ae | ae | ?? | b8 | ba | ?? | bc | bc | ?? |
| VCLIP.??? | ba | b0 | ?? | b0 | b0 | b0 | b0 | ?? | ba | bc | ?? | be | be | ?? |
| VCLIP.CG_IFACE_DISABLE | bb | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| DISPATCH.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ca | ?? | ?? |
| PGRAPH.IDLE | c8 | bd | bd | bd | bd | bd | bd | c9 | ?? | c9 | cb | cb | cb | ?? |
| PGRAPH.INTR | ca | bf | bf | bf | bf | bf | bf | cb | ?? | cb | cd | cd | cd | ?? |
| CTXCTL.USER | d2-d5 | c7-ca | c7-ca | c7-ca | c7-ca | c7-ca | c7-ca | d3-d6 | d1-d4 | d3-d6 | d5-d8 | d5-d8 | d5-d8 | d5-d8 |
| TRAST.??? | dc | d2 | d2 | d2 | d2 | d2 | d2 | de | ?? | ?? | e0 | e0 | e0 | ?? |
| TRAST.??? | dd | d3 | d3 | d3 | d3 | d3 | d3 | df | ?? | ?? | e1 | e1 | e1 | ?? |
| TRAST.??? | de | d4 | d4 | d4 | d4 | d4 | d4 | e0 | ?? | ?? | e2 | e2 | e2 | ?? |
| TRAST.??? | df | d5 | d5 | d5 | d5 | d5 | d5 | e1 | ?? | ?? | e3 | e3 | e3 | ?? |
| TRAST.??? | e2 | d8 | d8 | d8 | d8 | d8 | d8 | e4 | ?? | ?? | e6 | e6 | e6 | ?? |
| TRAST.??? | e3 | d9 | d9 | d9 | d9 | d9 | d9 | e5 | e3 | e5 | e7 | e7 | e7 | ?? |
| TRAST.??? | e5 | db | db | db | db | db | db | ?? | e5 | e7 | ?? | e9 | e9 | ?? |
| TRAST.CG_IFACE_DISABLE | e6 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| PCOUNTER.TRAILER | ee-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff | ec-ff |

Unnamed signals listed by envytools in this domain: 1.

### Core clock B

| Signal | G80 | G84 | G86 | G92 | G94 | G96 | G98 | G200 | MCP77 | MCP79 | GT215 | GT216 | GT218 | MCP89 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| PROP.MUX | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 | 00-07 |
| PVPE.??? | 3a | ?? | ?? | ?? | ?? | ?? | -- | ?? | -- | -- | -- | -- | -- | -- |
| CCACHE.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 2a | ?? | ?? |
| CCACHE.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 2c | ?? | ?? |
| TEX.??? | 40 | 1a | 1a | 1a | 1a | 1a | 1a | 32 | ?? | ?? | 3a | 3a | 3a | ?? |
| TEX.??? | 41 | 1b | 1b | 1b | 1b | 1b | 1b | 33 | ?? | ?? | 3b | 3b | 3b | ?? |
| TEX.??? | 42 | 1c | 1c | 1c | 1c | 1c | 1c | 34 | ?? | ?? | 3c | 3c | 3c | ?? |
| VATTR.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 3c | ?? | 49 | ?? | ?? |
| VATTR.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 3e | ?? | 4b | ?? | ?? |
| STRMOUT.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 46 | ?? | 4e | ?? | ?? |
| STRMOUT.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 48 | ?? | 50 | ?? | ?? |
| CBAR.MUX0 | 4a-4d | 24-27 | 24-27 | 24-27 | 24-27 | 24-27 | 24-27 | ?? | 49-4c | 49-4c | 51-54 | 51-54 | 51-54 | 51-54 |
| CBAR.MUX1 | 4e-51 | 28-2b | 28-2b | 28-2b | 28-2b | 28-2b | 28-2b | ?? | 4d-50 | 4d-50 | 55-58 | 55-58 | 55-58 | 55-58 |
| CROP.MUX | 52-55 | 30-33 | 30-33 | 30-33 | 30-33 | 30-33 | 30-33 | 55-58 | 55-58 | 55-58 | 64-67 | 64-67 | 64-67 | 64-67 |
| ENG2D.??? | ?? | ?? | ?? | 36-37 | 36-37 | 36-37 | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| ZBAR.MUX | 56-59 | 38-3b | 38-3b | 38-3b | 38-3b | 38-3b | 38-3b | ?? | 68-6b | 68-6b | 70-73 | 70-73 | 70-73 | 70-73 |
| VCLIP.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 64 | ?? | ?? | 6c | ?? | ?? |
| VCLIP.??? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | 65 | ?? | ?? | 6d | ?? | ?? |
| ZROP.MUX | 6c-6f | 44-47 | 44-47 | 44-47 | 44-47 | 44-47 | 44-47 | 74-77 | 74-77 | 74-77 | 7c-7f | 7c-7f | 7c-7f | 7c-7f |
| TEX.??? | 70-73 | 48-4b | 48-4b | 48-4b | 48-4b | 48-4b | 48-4b | 78-7b | 78-7b | 78-7b | 80-83 | 80-83 | 80-83 | 80-83 |
| PCOUNTER.USER | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | 9e-9f | 9e-9f | 9e-9f | 9e-9f |
| PVPE.??? | 89-a6 | ?? | ?? | ?? | ?? | ?? | -- | ?? | -- | -- | -- | -- | -- | -- |
| PROP.??? | ab | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| MMU.CG_IFACE_DISABLE | ac | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| MMU.BIND | ad | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| PFB.CG_IFACE_DISABLE | b8 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| PFB.WRITE | c3 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| PFB.READ | c4 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| PFB.FLUSH | c5 | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| ZCULL.CG | -- | 58-5a | 58-5a | 58-5a | 58-5a | 58-5a | 58-5a | ?? | 5d-5f | 5d-5f | 5d-5f | 5d-5f | 5d-5f | 5d-5f |
| VATTR.CG | -- | -- | -- | -- | -- | -- | -- | ?? | 84-86 | 84-86 | 8c-8e | 8c-8e | 8c-8e | 8c-8e |
| STRMOUT.CG | -- | -- | -- | -- | -- | -- | -- | ?? | 87-89 | 87-89 | 8f-91 | 8f-91 | 8f-91 | 8f-91 |
| CLIPID.CG | -- | -- | -- | -- | -- | -- | -- | ?? | 8a-8c | 8a-8c | 92-94 | 92-94 | 92-94 | 92-94 |
| ENG2D.CG | -- | 60-62 | 60-62 | 60-62 | 60-62 | 60-62 | 60-62 | ?? | 8d-8f | 8d-8f | 95-97 | 95-97 | 95-97 | 95-97 |
| VCLIP.CG | -- | -- | -- | -- | -- | -- | -- | ?? | 90-92 | 90-92 | 98-9a | 98-9a | 98-9a | 98-9a |
| RMASK.CG | -- | -- | -- | -- | -- | -- | -- | ?? | 93-95 | 93-95 | a0-a2 | a0-a2 | a0-a2 | a0-a2 |
| TRAST.CG | -- | 63-65 | 63-65 | 63-65 | 63-65 | 63-65 | 63-65 | ?? | 96-98 | 96-98 | a3-a5 | a3-a5 | a3-a5 | a3-a5 |
| TEX.CG | -- | 66-68 | 66-68 | 66-68 | 66-68 | 66-68 | 66-68 | ?? | 99-9b | 99-9b | a6-a8 | a6-a8 | a6-a8 | a6-a8 |
| TEX.CG_IFACE_DISABLE | dd | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| TEX.UNK6.??? | df | 7d | 7d | 7d | 7d | 7d | 75 | ?? | ad | ad | b7 | b7 | b7 | b7 |
| CCACHE.CG_IFACE_DISABLE | ea | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| PSEC.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | -- | -- | -- | c4 | c4 | -- | -- | -- | -- |
| PSEC.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | -- | -- | -- | c5 | c5 | -- | -- | -- | -- |
| PSEC.FALCON | -- | -- | -- | -- | -- | -- | -- | -- | c6-d9 | c6-d9 | -- | -- | -- | -- |
| PCOUNTER.TRAILER | ee-ff | 8c-9f | 8c-9f | 8c-9f | 8c-9f | 8c-9f | 8c-9f | ec-ff | ec-ff | ec-ff | cc-df | cc-df | cc-df | cc-df |

Unnamed signals listed by envytools in this domain: 5.

### Shader clock

tesla.rst gives this domain as a list, not a per-chip table (the generator skipped it; transcribed by hand here):

| Signals | Chips | Meaning |
|---|---|---|
| 00-03, 04-07, 08-0b, 0c-0f | all | MPC groups 0, 1, 2, 3 (four signals each; meaning of the individual signals not given) |
| 13-14 | GT215+ | PCOUNTER.USER |
| 2e-3f | G80 | PCOUNTER.TRAILER |
| 2c-3f | G84+ | PCOUNTER.TRAILER |

envytools marks the rest of this domain as not yet investigated.

### Memory clock

| Signal | G80 | G84 | G86 | G92 | G94 | G96 | G98 | G200 | GT215 | GT216 | GT218 | MCP89 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| PFB.UNK6.CG_IFACE_DISABLE | 1a | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- |
| PFB.UNK6.CG | -- | 14-16 | 14-16 | 14-16 | 14-16 | 14-16 | 14-16 | ?? | 1a-1c | 1a-1c | 1a-1c | ?? |
| PCOUNTER,USER | -- | -- | -- | -- | -- | -- | -- | -- | 3b-3c | 3b-3c | 37-38 | 6a-6b |
| PCOUNTER.TRAILER | 2e-3f | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 6c-7f | 6c-7f | 6c-7f | 6c-7f | ec-ff |

### Core clock C

| Signal | G84 | G86 | G92 | G94 | G96 | G98 | G200 | MCP77 | MCP79 | GT215 | GT216 | GT218 | MCP89 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| PBSP.USER | ?? | ?? | -- | ?? | ?? | -- | 00-07 | -- | -- | -- | -- | -- | -- |
| PVP2.USER | ?? | ?? | -- | ?? | ?? | -- | 08-0f | -- | -- | -- | -- | -- | -- |
| VCLIP.??? | 20 | 20 | 20 | 20 | 20 | 20 | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| VCLIP.??? | 21 | 21 | 21 | 21 | 21 | 21 | ?? | ?? | ?? | ?? | ?? | ?? | ?? |
| VATTR.CG | 24-26 | 24-26 | 24-26 | 24-26 | 24-26 | 24-26 | ?? | -- | -- | -- | -- | -- | -- |
| STRMOUT.CG | 27-29 | 27-29 | 27-29 | 27-29 | 27-29 | 27-29 | ?? | -- | -- | -- | -- | -- | -- |
| VCLIP.CG | 2a-2c | 2a-2c | 2a-2c | 2a-2c | 2a-2c | 2a-2c | ?? | -- | -- | -- | -- | -- | -- |
| VUC_IDLE | ?? | ?? | ?? | ?? | ?? | -- | 34 | -- | -- | -- | -- | -- | -- |
| VUC_SLEEP | ?? | ?? | ?? | ?? | ?? | -- | 36 | -- | -- | -- | -- | -- | -- |
| VUC_WATCHDOG | ?? | ?? | ?? | ?? | ?? | -- | 38 | -- | -- | -- | -- | -- | -- |
| VUC_USER_PULSE | ?? | ?? | ?? | ?? | ?? | -- | 39 | -- | -- | -- | -- | -- | -- |
| VUC_USER_CONT | ?? | ?? | ?? | ?? | ?? | -- | 3a | -- | -- | -- | -- | -- | -- |
| PSEC.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | 37 | -- | -- | -- | -- | -- | -- | -- |
| PSEC.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | 38 | -- | -- | -- | -- | -- | -- | -- |
| PSEC.FALCON | -- | -- | -- | -- | -- | 39-4c | -- | -- | -- | -- | -- | -- | -- |
| PCOUNTER.USER | -- | -- | -- | -- | -- | -- | -- | -- | -- | 10-11 | 10-11 | 10-11 | 10-11 |
| PCOPY.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | -- | -- | -- | -- | 1d | 1d | 1d | 1d |
| PCOPY.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | -- | -- | -- | -- | 1e | 1e | 1e | 1e |
| PCOPY.FALCON | -- | -- | -- | -- | -- | -- | -- | -- | -- | 1f-32 | 1f-32 | 1f-32 | 1f-32 |
| PDAEMON.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | -- | -- | -- | -- | 3e | 3e | 3e | 3e |
| PDAEMON.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | -- | -- | -- | -- | 3f | 3f | 3f | 3f |
| PDAEMON.FALCON | -- | -- | -- | -- | -- | -- | -- | -- | -- | 40-53 | 40-53 | 40-53 | 40-53 |
| PCOUNTER.TRAILER | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 4c-5f | 6c-7f | 6c-7f | 0c-1f | 0c-1f | 6c-7f | 6c-7f | 6c-7f | 6c-7f |

### Vdec clock (VP2)

| Signal | G84 | G86 | G92 | G94 | G96 | G200 |
|---|---|---|---|---|---|---|
| PVP2_USER_0 | ?? | ?? | 00-07 | ?? | ?? | 00-07 |
| PVP2.CG_IFACE_DISABLE | 28 | 28 | 28 | 28 | r28 | ?? |
| PCOUNTER.TRAILER | ac-bf | ac-bf | ac-bf | ac-bf | ac-bf | ac-bf |

### Vdec clock (VP3/VP4)

| Signal | G98 | MCP77 | MCP79 | GT215 | GT216 | GT218 | MCP89 |
|---|---|---|---|---|---|---|---|
| PCOUNTER.USER | -- | -- | -- | 10-11 | 10-11 | 10-11 | 10-11 |
| PVLD.FALCON | 10-23 | 10-23 | 10-23 | 16-29 | 16-29 | 16-29 | 16-29 |
| PPPP.FALCON | 40-53 | 40-53 | 40-53 | 2a-3d | 2a-3d | 2a-3d | 2a-3d |
| VUC_IDLE | 5d | ?? | ?? | ?? | 88 | ?? | ?? |
| VUC_SLEEP | 5e | ?? | ?? | ?? | 89 | ?? | ?? |
| VUC_WATCHDOG | 5f | ?? | ?? | ?? | 8a | ?? | ?? |
| VUC_USER_CONT | 60 | ?? | ?? | ?? | 8b | ?? | ?? |
| VUC_USER_PULSE | 61 | ?? | ?? | ?? | 8c | ?? | ?? |
| PPDEC.FALCON | 8e-a1 | 8e-a1 | 8e-a1 | 3e-51 | 3e-51 | 3e-51 | 3e-51 |
| PVCOMP.FALCON | -- | -- | -- | -- | -- | -- | 52-65 |
| PVLD.??? | ?? | ?? | ?? | ?? | 54-58 | ?? | ?? |
| PPPP.??? | ?? | ?? | ?? | ?? | 5f-7e | ?? | ?? |
| PPDEC.XFRM.??? | ?? | ?? | ?? | ?? | a0-a4 | ?? | ?? |
| PPDEC.UNK580.??? | ?? | ?? | ?? | ?? | ad-af | ?? | ?? |
| PPDEC.UNK680.??? | ?? | ?? | ?? | ?? | b6 | ?? | ?? |
| PVLD.CRYPT.??? | ?? | ?? | ?? | ?? | c0-c5 | ?? | ?? |
| PCOUNTER.TRAILER | ac-bf | ac-bf | ac-bf | cc-df | cc-df | cc-df | ec-ff |

### Core clock D

| Signal | G84 | G86 | G92 | G94 | G96 | G98 | G200 | MCP77 | MCP79 | GT215 | GT216 | GT218 | MCP89 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| PBSP.USER | ?? | ?? | 00-07 | ?? | ?? | -- | -- | -- | -- | -- | -- | -- | -- |
| PVP2.USER | ?? | ?? | 08-0f | ?? | ?? | -- | -- | -- | -- | -- | -- | -- | -- |
| PFB.CG | 10-12 | 10-12 | 10-12 | 10-12 | 10-12 | 00-02 | ?? | 00-02 | 00-02 | 00-02 | 00-02 | 00-02 | 00-02 |
| MMU.CG | 3a-3c | 3a-3c | 3a-3c | 3a-3c | 3a-3c | 1d-1f | ?? | 24-26 | 24-26 | 1d-1f | 1d-1f | 1d-1f | 30-32 |
| PBSP.CG | 5b-5d | 3d-3f | 63-65 | 5b-5d | 5b-5d | -- | ?? | -- | -- | -- | -- | -- | -- |
| PCOUNTER.USER | -- | -- | -- | -- | -- | -- | -- | -- | -- | 4f-50 | 3e-3f | 3e-3f | 1e-1f |
| MMU.BIND | ?? | 5a | ?? | ?? | ?? | 34 | ?? | 32 | 32 | 5d | 5b | 4b | 50 |
| PFB_WRITE | ?? | 6f | ?? | ?? | ?? | 4b | 75 | 40 | 40 | 7d | 7b | 65 | 63 |
| PFB_READ | ?? | 70 | ?? | ?? | ?? | 4c | 76 | 41 | 41 | 7e | 7c | 66 | 64 |
| PFB_FLUSH | ?? | 71 | ?? | ?? | ?? | 4d | 77 | 42 | 42 | 7f | 7d | 67 | 65 |
| PVLD.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | 65 | -- | 6d | 6f | 9a | 98 | 85 | 85 |
| PVLD.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | 66 | -- | 6e | 70 | 9b | 99 | 86 | 86 |
| PPPP.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | 71 | -- | 79 | 7b | a7 | a5 | 92 | 92 |
| PPPP.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | 72 | -- | 7a | 7c | a8 | a6 | 93 | 93 |
| PPDEC.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | 8c | -- | 94 | 96 | b4 | b2 | 9f | 9f |
| PPDEC.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | 8d | -- | 95 | 97 | b5 | b3 | a0 | a0 |
| PVCOMP.PM_TRIGGER_ALT | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | ac |
| PVCOMP.WRCACHE_FLUSH_ALT | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | -- | ad |
| IREDIR_STATUS | -- | -- | -- | -- | -- | -- | -- | -- | -- | c6 | c4 | b1 | be |
| IREDIR_HOST_REQ | -- | -- | -- | -- | -- | -- | -- | -- | -- | c7 | c5 | b2 | bf |
| IREDIR_TRIGGER_DAEMON | -- | -- | -- | -- | -- | -- | -- | -- | -- | c8 | c6 | b3 | c0 |
| IREDIR_TRIGGER_HOST | -- | -- | -- | -- | -- | -- | -- | -- | -- | c9 | c7 | b4 | c1 |
| IREDIR_PMC | -- | -- | -- | -- | -- | -- | -- | -- | -- | ca | c8 | b5 | c2 |
| IREDIR_INTR | -- | -- | -- | -- | -- | -- | -- | -- | -- | cb | c9 | b6 | c3 |
| MMIO_BUSY | -- | -- | -- | -- | -- | -- | -- | -- | -- | cc | ca | b7 | c4 |
| MMIO_IDLE | -- | -- | -- | -- | -- | -- | -- | -- | -- | cd | cb | b8 | c5 |
| MMIO_DISABLED | -- | -- | -- | -- | -- | -- | -- | -- | -- | ce | cc | b9 | c6 |
| TOKEN_ALL_USED | -- | -- | -- | -- | -- | -- | -- | -- | -- | cf | cd | ba | c7 |
| TOKEN_NONE_USED | -- | -- | -- | -- | -- | -- | -- | -- | -- | d0 | ce | bb | c8 |
| TOKEN_FREE | -- | -- | -- | -- | -- | -- | -- | -- | -- | d1 | cf | bc | c9 |
| TOKEN_ALLOC | -- | -- | -- | -- | -- | -- | -- | -- | -- | d2 | d0 | bd | ca |
| FIFO_PUT_0_WRITE | -- | -- | -- | -- | -- | -- | -- | -- | -- | d3 | d1 | be | cb |
| FIFO_PUT_1_WRITE | -- | -- | -- | -- | -- | -- | -- | -- | -- | d4 | d2 | bf | cd |
| FIFO_PUT_2_WRITE | -- | -- | -- | -- | -- | -- | -- | -- | -- | d5 | d3 | c0 | ce |
| FIFO_PUT_3_WRITE | -- | -- | -- | -- | -- | -- | -- | -- | -- | d6 | d4 | c1 | cf |
| INPUT_CHANGE | -- | -- | -- | -- | -- | -- | -- | -- | -- | d7 | d5 | c2 | d0 |
| OUTPUT_2 | -- | -- | -- | -- | -- | -- | -- | -- | -- | d8 | d6 | c3 | d1 |
| INPUT_2 | -- | -- | -- | -- | -- | -- | -- | -- | -- | d9 | d7 | c4 | d2 |
| THERM_ACCESS_BUSY | -- | -- | -- | -- | -- | -- | -- | -- | -- | da | d8 | c5 | d3 |
| PCOUNTER.TRAILER | ec-ff | cc-df | ec-ff | ec-ff | ec-ff | ac-bf | 8c-9f | ac-bf | ac-bf | ec-ff | ec-ff | cc-df | ec-ff |

Unnamed signals listed by envytools in this domain: 8.
