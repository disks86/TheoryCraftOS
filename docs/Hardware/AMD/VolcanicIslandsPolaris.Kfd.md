# AMD GFX8: compute scheduler (KFD) queues

Companion of [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md), section 10. Written by hand (not generated) from Linux
`drivers/gpu/drm/amd/amdkfd/` (`kfd_device.c`, `kfd_device_queue_manager.c`, `kfd_device_queue_manager_vi.c`,
`kfd_packet_manager_vi.c`, `kfd_pm4_headers_vi.h`, `kfd_pm4_opcodes.h`, `kfd_mqd_manager_vi.c`, `kfd_flat_memory.c`, `kfd_queue.c`,
`cwsr_trap_handler.h`, `cwsr_trap_handler_gfx8.asm`) and `drivers/gpu/drm/amd/amdgpu/amdgpu_amdkfd_gfx_v8.c`, at commit 21eda3ea. Register and field names are
those of the `gfx_8_0`, `oss_3_0` and `gmc_8_1` headers; their offsets and fields are in
[VolcanicIslandsPolaris.KernelRegisters.md](VolcanicIslandsPolaris.KernelRegisters.md).

The kernel graphics driver (main document, section 10.6) maps its own compute rings through the KIQ. User-mode compute queues
(ROCm/HSA) are run by a second component, the compute scheduler, which has two modes:

- **Hardware scheduling (HWS, the default)**: the scheduler hands the MEC firmware a *run list* through the **HIQ** (the
  "hardware interface queue", a privileged compute queue) and the firmware maps and unmaps the user queues itself.
- **No HWS** (debug option): the scheduler writes each queue's MQD into an HQD slot directly ("hqd_load", section 6).

## 1. Which parts take part

| Item | Value |
|---|---|
| Target version reported to user space | Carrizo 8.0.1, Tonga 8.0.2, Fiji, Polaris 10/11/12 and VegaM 8.0.3 (`gfx_target_version` 80001, 80002, 80003); Topaz and Stoney are not listed (no compute scheduler) |
| Under SR-IOV (virtual function) | only Fiji and Polaris 10 are allowed; Carrizo, Tonga, Polaris 11/12 and VegaM are not |
| PCIe atomics | required on discrete parts (not in a virtual function) |
| Context save/restore (CWSR, preemption of running waves) | supported on all listed parts except Tonga; handler image `cwsr_trap_gfx8_hex` |
| Doorbell size | 4 bytes |
| IH entry size | 16 bytes |
| SDMA user queues per engine | 2 |
| EOP buffer per queue | 0x8000 bytes on Tonga, 4096 elsewhere (`kfd_queue.c`) |
| VMIDs | 8 to 15 (the graphics driver keeps 0 to 7) |
| Queues | every MEC queue that the graphics driver did not take (its `SET_RESOURCES` queue mask, main document section 10.6) |

## 2. HIQ packets

All are PM4 type-3 packets with the header count = (packet bytes / 4) - 2. Opcodes: `SET_RESOURCES` 0xA0, `MAP_PROCESS` 0xA1,
`MAP_QUEUES` 0xA2, `UNMAP_QUEUES` 0xA3, `QUERY_STATUS` 0xA4, `RUN_LIST` 0xA5. Word numbers below count the header as word 0.

### 2.1 SET_RESOURCES (8 words)

| Word | Bits | Field |
|---|---|---|
| 1 | 15:0 | VMID mask: VMIDs the firmware may give to processes |
| 1 | 23:16 | unmap latency, in units of 100 ms (the scheduler sends its unmap time-out / 100) |
| 1 | 31:29 | queue type: 0 KIQ, 1 HIQ, 4 debug interface queue |
| 2, 3 | | 64-bit mask of the compute queues the firmware may use (bit = MEC-relative queue number as in the main document) |
| 4, 5 | | GWS mask |
| 6 | 15:0 | OAC (ordered append counter) mask |
| 7 | 5:0 | GDS heap base |
| 7 | 16:11 | GDS heap size |

The scheduler sends queue type HIQ, the VMID mask of its VMIDs and the queue mask; GWS, OAC and GDS fields are 0.

### 2.2 RUN_LIST (4 words)

| Word | Bits | Field |
|---|---|---|
| 1 | 31:2 | run-list IB address low (dword aligned) |
| 2 | 15:0 | run-list IB address high |
| 3 | 19:0 | IB size in dwords |
| 3 | 20 | chain: another run list follows (used when the list is too long for one IB) |
| 3 | 21 | offload polling |
| 3 | 23 | valid |
| 3 | 27:24 | process count = min(processes in the list, the configured maximum processes per quantum) |

The run-list IB itself contains, per process, one `MAP_PROCESS` followed by one `MAP_QUEUES` per queue of that process.

### 2.3 MAP_PROCESS (16 words)

| Word | Bits | Field |
|---|---|---|
| 1 | 15:0 | PASID |
| 1 | 24 | debug interface queue enable |
| 1 | 31:25 | process quantum (the scheduler uses 10) |
| 2 | 27:0 | page-table base (the process's page directory address >> 12) |
| 3 | | reserved |
| 4 | | `SH_MEM_BASES` for the process (section 4) |
| 5 | | `SH_MEM_CONFIG` |
| 6 | | `SH_MEM_APE1_BASE` |
| 7 | | `SH_MEM_APE1_LIMIT` |
| 8 | | `SH_HIDDEN_PRIVATE_BASE_VMID` (scratch backing address) |
| 9, 10 | | reserved |
| 11, 12 | | GDS address low, high |
| 13 | 5:0 | number of GWS entries |
| 13 | 11:8 | number of OAC entries |
| 13 | 21:16 | GDS size |
| 13 | 31:22 | number of queues of this process in the run list |
| 14, 15 | | completion-signal address low, high |

### 2.4 MAP_QUEUES (7 words)

| Word | Bits | Field |
|---|---|---|
| 1 | 5:4 | queue select: 0 the slots given in the packet, 1 the firmware chooses (the scheduler uses 1) |
| 1 | 23:21 | queue type: 0 normal compute, 1 debug interface queue, 2 normal-latency static queue, 3 low-latency static queue |
| 1 | 28:26 | engine select: 0 compute, 2 SDMA0, 3 SDMA1 |
| 1 | 31:29 | number of queues (1) |
| 2 | 1 | check disable |
| 2 | 22:2 | doorbell offset (dword index into the doorbell BAR) |
| 2 | 31:26 | queue slot: queue (bits 28:26) \| pipe (30:29) \| ME (31), used with queue select 0 |
| 3, 4 | | MQD address low, high |
| 5, 6 | | write-pointer shadow address low, high |

SDMA user queues are mapped with engine select 2 or 3 and an SDMA MQD (section 5); the HIQ itself is mapped by the graphics
driver's KIQ with queue type 0 or committed directly (section 6).

### 2.5 UNMAP_QUEUES (6 words)

| Word | Bits | Field |
|---|---|---|
| 1 | 1:0 | action: 0 preempt the queues (state saved, can be remapped), 1 reset them, 2 disable the process's queues, 3 reserved |
| 1 | 5:4 | queue select: 0 the queues named by doorbell offsets, 1 all queues of a PASID, 2 all queues, 3 all non-static queues |
| 1 | 28:26 | engine select (as in `MAP_QUEUES`) |
| 1 | 31:29 | number of queues (with queue select 0) |
| 2 | 15:0 | PASID (queue select 1) |
| 2 | 22:2 | first doorbell offset (queue select 0) |
| 3, 4, 5 | 22:2 | second to fourth doorbell offsets |

The scheduler preempts with action 0 when it changes the run list, and resets with action 1 when a queue must be destroyed after
a failed preemption. The graphics driver uses action 1 with queue select 0 for its own rings.

### 2.6 QUERY_STATUS (7 words)

| Word | Bits | Field |
|---|---|---|
| 1 | 27:0 | context ID (copied into the interrupt or used as tag) |
| 1 | 29:28 | interrupt select: 0 completion status, 1 process status, 2 queue status |
| 1 | 31:30 | command: 0 interrupt only, 1 write the fence immediately, 2 write the fence after the write is confirmed, 3 wait for the write confirmation and raise an interrupt |
| 2 | 15:0 | PASID (process status) |
| 2 | 22:2 | doorbell offset (queue status) |
| 2 | 27:25 | engine select (queue status) |
| 3, 4 | | fence address low, high |
| 5, 6 | | fence data low, high |

The scheduler uses it as a fence after a run-list change: interrupt select 0 (completion status), command 2, then waits for the
fence value in memory.

### 2.7 RELEASE_MEM as used by the scheduler (7 words)

Used on the HIQ to signal completion of a run list:

| Word | Bits | Field |
|---|---|---|
| 1 | 5:0 | event type |
| 1 | 11:8 | event index: 5 end of pipe, 6 shader done |
| 1 | 12, 13 | volatile L1 / volatile L2 action |
| 1 | 15 | L2 write-back |
| 1 | 16 | L1 action |
| 1 | 17 | L2 action |
| 1 | 24 | ATC |
| 1 | 26:25 | cache policy: 0 LRU, 1 stream, 2 bypass |
| 2 | 17:16 | destination select: 0 memory, 1 L2, 2 queue write-pointer register, 3 write-pointer poll mask bit |
| 2 | 26:24 | interrupt select: 0 none, 1 interrupt only, 2 interrupt after the write is confirmed, 3 data after confirmation |
| 2 | 31:29 | data select: 0 none, 1 32-bit low, 2 64-bit, 3 GPU clock counter, 4 CP performance counter, 5 GDS |
| 3 | | address low (bits 31:2 for 32-bit data, bits 31:3 for 64-bit data) |
| 4 | | address high |
| 5, 6 | | data low, high |

## 3. Compute MQD as the scheduler fills it

The layout is `vi_mqd` (KernelRegisters section 15). Differences from the kernel ring MQD of main-document section 10.5:

| Field | Value |
|---|---|
| `header` | 0xC0310800 |
| `compute_pipelinestat_enable` | 1 |
| `compute_static_thread_mgmt_se0..3` | 0xFFFFFFFF; a user CU mask is spread over the shader engines (each SE gets the bits of its CUs) |
| `cp_hqd_persistent_state` | `PRELOAD_REQ` = 1, `PRELOAD_SIZE` = 0x53; with CWSR also `QSWITCH_MODE` = 1 |
| `cp_mqd_control` | `PRIV_STATE` = 1 (bit 8), `MTYPE` = uncached |
| `cp_hqd_quantum` | `QUANTUM_EN` = 1, `QUANTUM_SCALE` = 1, `QUANTUM_DURATION` = 1 |
| `cp_hqd_pipe_priority` | from the queue's priority 0..15: 0 to 6 give 0 (low), 7 to 10 give 1 (medium), 11 to 15 give 2 (high); `cp_hqd_queue_priority` is not set on GFX8 |
| `cp_hqd_eop_rptr` | `INIT_FETCHER` = 1 |
| `cp_hqd_pq_control` | `QUEUE_SIZE` = log2(ring bytes / 4) - 1, `RPTR_BLOCK_SIZE` = 5, `MTYPE` = uncached, `PQ_ATC` = 0 (the reference driver passes ATC 0 for every GFX8 queue) |
| `cp_hqd_pq_base_lo/hi`, `cp_hqd_pq_rptr_report_addr_lo/hi`, `cp_hqd_pq_wptr_poll_addr_lo/hi`, `cp_hqd_pq_doorbell_control` | ring address >> 8; the user's read- and write-pointer addresses; `DOORBELL_OFFSET` = the queue's doorbell |
| `cp_hqd_eop_control` | `EOP_SIZE` (bits 5:0) = min(0xA, log2(EOP bytes / 8)); a value X means an EOP ring of 2^(X+1) dwords. The hardware does not clamp this field: the per-SE EOP-done count is 8 bits, so at most 0xFF entries (0x7F8 dwords) are usable and the CP submits at most entries - 1; 0xA (0x800 dwords) is the largest safe value. `MTYPE` = uncached, `EOP_ATC` = 0 |
| `cp_hqd_eop_base_addr_lo/hi` | EOP buffer address >> 8 |
| `cp_hqd_ib_control` | `MIN_IB_AVAIL_SIZE` = 3, `MTYPE` = uncached, `IB_ATC` = 0 |
| `cp_hqd_iq_timer`, `cp_hqd_ctx_save_control` | `MTYPE` = uncached, ATC 0 (the context-save control only when CWSR is on and a save area exists) |
| `cp_hqd_vmid` | the process's VMID |
| `compute_perfcount_enable` | 1 or 0 on a performance-counter update request |
| AQL queue | `cp_hqd_iq_rptr` = 1; `cp_hqd_pq_control`: `NO_UPDATE_RPTR` = 1, `SLOT_BASED_WPTR` = 2; the write pointer counts 64-byte packets, so the doorbell value is shifted by 4 when loaded into `CP_HQD_PQ_WPTR` |
| Trap handler | `compute_tba_lo/hi` = TBA >> 8, `compute_tma_lo/hi` = TMA >> 8, and `COMPUTE_PGM_RSRC2.TRAP_PRESENT` = 1 |
| CWSR | `cp_hqd_ctx_save_base_addr_lo/hi` = save area, `cp_hqd_ctx_save_size` = its size, `cp_hqd_cntl_stack_size` = `cp_hqd_cntl_stack_offset` = `cp_hqd_wg_state_offset` = control-stack size |
| HIQ | as above plus `cp_hqd_pq_control.PRIV_STATE` = 1 and `KMD_QUEUE` = 1 |

Which compute queues the scheduler may use is the complement of the graphics driver's mask. A queue is "occupied" when, with it
selected, `CP_HQD_ACTIVE.ACTIVE` = 1 and `CP_HQD_PQ_BASE`/`_HI` equal the queue's ring address >> 8.

### 3.1 Context save area (CWSR) sizing (`kfd_queue.c`)

Per CU: VGPRs 0x40000 bytes, SGPRs 0x4000, LDS 0x10000, hardware registers 0x1000. Waves = min(CUs * 40, (arrays /
arrays per engine) * 512). Control stack = 8 bytes per wave + 8, plus a 40-byte header, rounded up to a page. Work-group data =
CUs * (VGPR + SGPR + LDS + HWREG sizes). Save area = control stack + work-group data; a debugger memory area of 32 bytes per wave
(64-byte aligned) follows when debugging. The user allocates it; the scheduler checks the size.

## 4. Process address space (apertures)

GFX8 compute uses the "APE1" and fixed LDS/scratch apertures in a 64-bit address space:

- LDS aperture base = 1 << 61 (size 4 GiB); scratch aperture = LDS base + 4 GiB (size 4 GiB). The top nibble of the LDS base with
  bit 0 cleared (`(base >> 60) & 0xE` = 2) is the "nybble" the hardware compares.
- `SH_MEM_BASES` = nybble << 12 (`SHARED_BASE`, bits 31:16 hold the top 16 bits of the shared/LDS aperture) | (nybble << 12) << 16
  (`PRIVATE_BASE`, scratch). Both fields take address bits 63:48.
- `SH_MEM_CONFIG`: `ALIGNMENT_MODE` = unaligned allowed; `DEFAULT_MTYPE` and `APE1_MTYPE` = uncached for coherent processes,
  non-coherent otherwise; no other field is set (`ADDRESS_MODE` and the rest stay 0).
- APE1 (an alternative-mtype window) is disabled by programming base 1, limit 0. When used: base = address >> 16, limit =
  (address + size - 1) >> 16, and both addresses must have the bits of mask 0xFFFF80000000FFFF as fixed values (low 16 bits of the
  base 0, of the limit 0xFFFF).
- GPU virtual addresses of the process start at 0 (the scheduler reserves two pages at the bottom for the CWSR trap-handler TBA/TMA
  and keeps the CWSR and IB pages just below the user range on APUs).
- SDMA user queue VM base (`SDMA0_RLCn_VIRTUAL_ADDR`): the nybble placed at `SHARED_BASE`.

Per-VMID programming (selected through `SRBM_GFX_CNTL` VMID field): `SH_MEM_CONFIG`, `SH_MEM_APE1_BASE`, `SH_MEM_APE1_LIMIT`,
`SH_MEM_BASES`; scratch: `SH_HIDDEN_PRIVATE_BASE_VMID` = scratch backing address; page tables: `VM_CONTEXT8_PAGE_TABLE_BASE_ADDR` +
(VMID - 8).

PASID binding of a VMID (needed for IOMMU translation on APUs and for interrupts):

1. Write `ATC_VMID0_PASID_MAPPING` + VMID = PASID | `VALID` (bit 31), or 0 to unbind.
2. Poll `ATC_VMID_PASID_MAPPING_UPDATE_STATUS` until bit VMID is set; write 1 << VMID to it to clear.
3. Write the same value to `IH_VMID_0_LUT` + VMID so interrupts carry the PASID.

Interrupt enables per pipe for scheduler queues: `CPC_INT_CNTL` `TIME_STAMP_INT_ENABLE` and `OPCODE_ERROR_INT_ENABLE`, written
with each pipe selected through `SRBM_GFX_CNTL`.

Wave control (`SQ_CMD`, e.g. kill all waves of a VMID): set `GRBM_GFX_INDEX` as requested, write `SQ_CMD`, restore broadcast
(0xE0000000).

## 5. SDMA user queues

The SDMA engines have two "RLC" queues each besides the kernel ring. Their registers are the `SDMA0_RLC0_*` set at
(engine * 0x200) + (queue * 0x80) dwords from the `SDMA0_RLC0_*` indices. The MQD is `vi_sdma_mqd` (128 dwords) mirroring them:

- `sdmax_rlcx_rb_cntl`: `RB_SIZE` = log2(ring bytes / 4), `RB_VMID` = the process's VMID, `RPTR_WRITEBACK_ENABLE` = 1,
  `RPTR_WRITEBACK_TIMER` = 6.
- Ring base (address >> 8, high part >> 40), read-pointer write-back address, doorbell offset, virtual address (section 4).

Loading (no HWS):

1. Clear `RB_CNTL.RB_ENABLE`; poll `SDMA0_RLC0_CONTEXT_STATUS.IDLE` for up to 2 s (sleeping 0.5 to 1 ms between reads).
2. `SDMA0_RLC0_DOORBELL` = MQD doorbell value with `ENABLE` = 1.
3. `SDMA0_RLC0_RB_RPTR` = saved read pointer; `SDMA0_RLC0_RB_WPTR` = the user's write pointer if one is supplied, else the read
   pointer.
4. `SDMA0_RLC0_VIRTUAL_ADDR`, `RB_BASE`, `RB_BASE_HI`, `RB_RPTR_ADDR_LO/HI`.
5. Write `RB_CNTL` with `RB_ENABLE` set.

Destroying: clear `RB_ENABLE`; poll idle as above; `SDMA0_RLC0_DOORBELL.ENABLE` = 0; then the reference driver writes `RB_CNTL`
back with `RB_ENABLE` set again (it ORs the enable bit into the value it just cleared) and saves `RB_RPTR` into the MQD. A queue is
occupied when `RB_CNTL.RB_ENABLE` is set.

## 6. Committing and removing a compute queue directly (no HWS, and the HIQ)

Load (`kgd_hqd_load`), with the queue selected:

1. Write `CP_MQD_BASE_ADDR` through `CP_HQD_EOP_CONTROL` from the MQD.
2. Except on Tonga, write `CP_HQD_EOP_RPTR`, `CP_HQD_EOP_WPTR`, `CP_HQD_EOP_WPTR_MEM`. Erratum: on parts without context save the
   EOP read and write pointers of an inactive HQD must be equal; the reference driver writes them from the MQD so they match.
3. Write `CP_HQD_EOP_EVENTS` through `CP_HQD_ERROR`.
4. `CP_HQD_PQ_DOORBELL_CONTROL` from the MQD with `DOORBELL_EN` = 1.
5. If the user supplied a write pointer: `CP_HQD_PQ_WPTR` = (user value << the AQL shift) & the queue-size mask.
6. `CP_HQD_ACTIVE` = 1.
7. HIQ only: `RLC_CP_SCHEDULERS` scheduler 1 field (bits 15:8) = (ME << 5) | (pipe << 3) | queue | 0x80.

Dump: 58 registers: `COMPUTE_STATIC_THREAD_MGMT_SE0..3` and `CP_MQD_BASE_ADDR` through `CP_HQD_EOP_DONES`.

Remove (`kgd_hqd_destroy`), request 0 none, 1 drain (let the queue finish its current dispatch and stop), 2 reset waves (kill):

1. Workaround for an MEC race (with local interrupts off): poll `CP_HQD_IQ_TIMER` up to 5000 times, 100 ns apart. While
   `PROCESSING_IQ` is set keep waiting; once `ACTIVE` is set the dequeue is safe if `RETRY_TYPE` = 3 or `WAIT_TIME` >= 10, else keep
   waiting; if neither is set it is safe at once. Then poll `CP_HQD_DEQUEUE_REQUEST.IQ_REQ_PEND` until clear (up to 1000 times,
   100 ns apart).
2. Write the request value to `CP_HQD_DEQUEUE_REQUEST`.
3. Poll `CP_HQD_ACTIVE.ACTIVE` until clear, giving up after the caller's time-out (milliseconds).
4. For the HIQ (VMID 0) clear the scheduler 1 field of `RLC_CP_SCHEDULERS` first.

## 7. Trap handler (CWSR)

When CWSR is enabled the scheduler maps a trap handler (`cwsr_trap_gfx8_hex`, assembled from `cwsr_trap_handler_gfx8.asm`) at the
process's TBA and a per-queue TMA, and sets `COMPUTE_PGM_RSRC2.TRAP_PRESENT` through the MQD. On a preemption with
`UNMAP_QUEUES` action 0 the firmware raises the save trap; the handler writes the wave state into the work-group area of the save
area and the control stack records each wave. On remap the firmware starts each wave in the handler's restore path, which reads the
same layout back. The layout below is that of the reference handler (`cwsr_trap_handler_gfx8.asm`); it is a contract between the
handler and itself, so a system that supplies its own handler may choose another, but it must fit the sizes of section 3.1.

### 7.1 Entry and the per-wave save address

1. The handler tells a save trap from other traps by `TRAPSTS.SAVECTX` (bit 10). Other traps: if the TMA's first two dwords hold a
   non-zero address the handler jumps there (a second-level handler); otherwise it returns, skipping the `s_trap` instruction (PC +
   4) unless `TRAPSTS` bits 8:0 show an exception.
2. On a save trap it clears `SAVECTX`, keeps `XNACK_MASK`, folds `IB_STS.RCNT` (bits 19:16) and `IB_STS.FIRST_REPLAY` (bit 15)
   into bits 31:28 and 27 of the saved PC high word and clears them in `IB_STS`, saves `EXEC`, clears `EXEC`, sends the
   `SAVEWAVE` message to the SPI and raises `STATUS.SPI_PRIO` to 2 while it sleeps until the SPI writes `EXEC`.
3. The value the SPI writes into `EXEC` describes the wave's save slot: bits 31:0 of `EXEC_LO` and bits 15:0 of `EXEC_HI` = the
   48-bit base address of this wave's area; `EXEC_HI` bit 26 = first wave of its work group; bit 27 = ATC; bits 30:28 = MTYPE.
4. All stores go through a buffer descriptor built from that base: stride 4 bytes, `ADD_TID_ENABLE`, word 3 = 0x00807FAC with the
   ATC bit moved to word 1 bit 24 and the MTYPE to word 3 bits 29:27, and `NUM_RECORDS` 0x1000000. Stores use GLC (and SLC for
   vector stores).

### 7.2 Per-wave area

With V = (`GPR_ALLOC.VGPR_SIZE` (bits 13:8) + 1) × 4 VGPRs, S = (`GPR_ALLOC.SGPR_SIZE` (bits 26:24) + 1) × 16 SGPRs and
L = `LDS_ALLOC.LDS_SIZE` (bits 20:12) in 64-dword units:

| Offset (bytes) | Size | Content |
|---|---|---|
| 0 | V × 256 | VGPRs. VGPR n occupies bytes n × 256 to n × 256 + 255, lane l at + 4 l (the add-thread-ID descriptor stores one dword per lane). All 64 lanes are stored (`EXEC` set to all ones). |
| V × 256 | S × 4 | SGPRs s0 to s(S-1), in order, stored 16 at a time |
| V × 256 + S × 4 | 128 | hardware registers, one dword each in this order: `M0`, `PC_LO`, `PC_HI` (with the replay bits of 7.1 step 2 in 31:27), `EXEC_LO`, `EXEC_HI` (as before the save), `STATUS` (with `SPI_PRIO` cleared), `TRAPSTS`, `XNACK_MASK_LO`, `XNACK_MASK_HI`, `MODE`, `TBA_LO`, `TBA_HI`; the remaining 80 bytes are unused |
| V × 256 + S × 4 + 128 | L × 256 | LDS of the work group, written only by the work group's first wave (the others wait at a barrier and skip it); copied 8 bytes per lane, linearly from LDS address 0 |

The trap temporaries (`TTMP0` to `TTMP11`) and `TMA` are not saved; the handler uses them as scratch. The control stack (one record
per wave, section 3.1) is written by the CP and SPI, not by the handler; its format is internal to the firmware and the driver only
sizes it.

### 7.3 Restore

The restore path reads the same layout in this order: LDS (first wave of the work group only), VGPRs, SGPRs, then the hardware
registers. It writes `TRAPSTS` back without its `SAVECTX` bit (a new save request may already be pending), restores `MODE`, puts the
replay bits from the saved PC back into `IB_STS`, restores `STATUS` except `SPI_PRIO` (bits 2:1, left as the scheduler set it), and
returns to the saved PC with `EXEC` restored, re-applying `STATUS.INST_ATC` (bit 23) through the return instruction.
