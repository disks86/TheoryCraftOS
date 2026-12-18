/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once
#include <stdint.h>
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdCarveOut.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGpuVm.hpp"
#include "Hardware/Mmio.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcn1.hpp"

namespace hardware {

class AmdImageHeap;

// The kernel's own rings on a booted graphics 11 engine (F32 command processor, SDMA 6), set up the way amdgpu does by default
// (async_gfx_ring=1), with the KIQ on the compute micro-engine (MEC) as amdgpu runs it when the MES does not own the KIQ: the read pointers come
// back by write-back to memory, and completion is polled (there is no interrupt handler yet). A new write pointer is handed over through the
// queue's doorbell as amdgpu does (KIQ at doorbell 0, gfx rings at 0x8B * 2 and 0x8C * 2, SDMA 0 at 0x100 * 2) when the doorbell page is mapped;
// if the engine does not move, through the MEC's write-pointer polling (the KIQ) or the queue's register. Each test reports which way worked, and
// later submissions on that ring use it.
//
//  - init_clear_state: gfx_v11_0_rlc_resume with PSP loading: the clear-state buffer (gfx11_cs_data, PA_SC_TILE_STEERING_OVERRIDE) given to the
//    RLC through RLC_CSIB, and its save/restore machine on.
//  - start_kiq: gfx_v11_0_cp_resume up to the KIQ: the doorbell ranges, the MEC and the ME and PFP unhalted, the KIQ (MEC 1, pipe 3, queue 0,
//    the queue amdgpu_gfx_kiq_acquire picks when no compute ring holds it) made known to the RLC and loaded from its MQD into the HQD registers
//    (gfx_v11_0_kiq_init_register), then SET_RESOURCES through it (amdgpu_gfx_enable_kcq, with no compute queues).
//  - test_kiq: the KIQ's ring test: WRITE_DATA writes 0xDEADBEEF to SCRATCH_REG0.
//  - start_gfx: gfx_v11_0_cp_async_gfx_ring_resume: an MQD for each gfx pipe (gfx_v11_0_gfx_mqd_init), MAP_QUEUES for both through the KIQ and
//    its ring test (amdgpu_gfx_enable_kgq), then gfx_v11_0_cp_gfx_start: the clear state through ring 0, CLEAR_STATE through ring 1.
//  - test_gfx: gfx_v11_0_ring_test_ring: SET_UCONFIG_REG writes 0xDEADBEEF to SCRATCH_REG0.
//  - start_compute: one compute ring (MEC 1, pipe 0, queue 0, doorbell 3 * 2): its MQD (gfx_v11_0_compute_mqd_init), loaded through the
//    queue's HQD registers as the KIQ is (the MEC's KIQ hangs at a compute MAP_QUEUES on graphics 11.5.1; amdgpu has the MES map them there).
//  - test_compute: the compute ring's ring test (as gfx), then gfx_v11_0_ring_test_ib: an indirect buffer whose WRITE_DATA stores 0xDEADBEEF in
//    memory, with amdgpu's cache sync before it (ACQUIRE_MEM) and its fence after (RELEASE_MEM).
//  - test_dispatch: a compute shader run on the engine: 4 workgroups of 64 wave32 threads, each writing a value only the shader computes
//    (out[g] = g * 0x9E3779B1 ^ seed, g its global index) into a buffer the CPU checks, after an end-of-pipe fence.
//  - start_sdma: sdma_v6_0_start and sdma_v6_0_gfx_resume_instance for SDMA 0, queue 0.
//  - test_sdma: sdma_v6_0_ring_test_ring: a WRITE_LINEAR packet stores 0xDEADBEEF in memory.
//
// Everything lives in the carve-out, at the GPU addresses of the graphics hub's system aperture (VM 0), so the graphics hub must be on.
class AmdGfx11Rings {
 public:
  struct Bases {
    uint64_t gc0 = 0, gc1 = 0;   // graphics' first two register bases (dwords)
    // The first five bases of graphics, the MMHUB and OSSSYS as the discovery table lists them (0 past the last): the MES is told them
    // (SET_HW_RESOURCES' gc_base, mmhub_base and osssys_base: amdgpu's reg_offset).
    uint64_t gc[5] = {}, mmhub[5] = {}, osssys[5] = {};
  };
  enum class Error : uint8_t { None, NoMemory, BadState, Timeout };

  struct Status {
    uint32_t grbm_status = 0, cp_stat = 0, rptr = 0, wptr = 0;   // CP_RB0 or SDMA queue 0, as last read (dwords for both)
    uint32_t written_back = 0;   // the read pointer the engine wrote back to memory
    uint32_t sdma_status = 0;    // SDMA0_STATUS_REG
    uint32_t value = 0;          // what the test's target held when it ended
    uint64_t microseconds = 0;   // how long the test took
    enum class Kick : uint8_t { None, Register, Doorbell, Poll } kick = Kick::None;   // what made the engine move
    // The command processor when the test ended (the registers amdgpu's gfx_v11_0 hang dump reads); CP_STAT once the ME and PFP were unhalted.
    uint32_t cp_stat_started = 0, pfp_ip = 0, pfp_ip_later = 0, me_ip = 0, stalled1 = 0, stalled2 = 0, stalled3 = 0, busy = 0, cpf_status = 0,
             cpf_busy = 0, gfx_error = 0, cpf_utcl1 = 0, poll_cntl = 0, pfp_header = 0, me_header = 0, doorbell_control = 0;
    uint32_t cp_stat_before = 0, me_cntl_before = 0;   // as the RLC's autoload left them, before the rings were set up
    uint32_t ring1_rptr = 0;                           // ring 1's written-back read pointer (its CLEAR_STATE)
    // The MEC (the KIQ's test): its instruction pointer and last packet header, CP_CPC_STATUS, _BUSY_STAT and _STALLED_STAT1, CP_MEC_CNTL.
    uint32_t mec_ip = 0, mec_header = 0, cpc_status = 0, cpc_busy = 0, cpc_stalled1 = 0, mec_cntl = 0;
    uint32_t hqd_active = 0;   // the queue's HQD active bit (KIQ: CP_HQD_ACTIVE; gfx: CP_GFX_HQD_ACTIVE, bit 0 for pipe 0 and bit 1 for pipe 1)
    // The IB and dispatch tests: the fence's value when the test ended (it was 0 before), and the dispatch's wrong outputs (the first one's index).
    uint32_t fence = 0, mismatches = 0, first_mismatch = 0;
    // The compute queue's HQD (its selection): CP_HQD_ACTIVE, _PQ_BASE, _PQ_CONTROL, CP_MQD_BASE_ADDR, CP_HQD_DEQUEUE_REQUEST, _PQ_RPTR, _PQ_WPTR_LO.
    uint32_t q_active = 0, q_base = 0, q_control = 0, q_mqd = 0, q_dequeue = 0, q_rptr = 0, q_wptr = 0;
  };

  // The MES's bring-up (start_mes): how far it got and what the MES said.
  enum class MesStep : uint8_t { None, NoFirmware, KiqTest, SchedulerMap, HwResources, HwResources1, QueryStatus, SetResources, Done };
  struct MesReport {
    MesStep step = MesStep::None;   // the step that failed, or Done
    uint32_t sched_version = 0, kiq_version = 0;   // CP_MES_GP3_LO on each pipe once started (amdgpu's sched_version and kiq_version)
    uint32_t mes_cntl = 0;                         // CP_MES_CNTL once started
    uint32_t sched_ip = 0, kiq_ip = 0;             // CP_MES_INSTR_PNTR on each pipe when the bring-up ended
    uint32_t sched_active = 0, sched_rptr = 0, sched_wptr = 0;   // the scheduler queue's HQD (pipe 0) when it ended
    uint32_t api_status = 0, fence = 0;            // the last API frame's completion status, and the scheduler ring's fence
    uint64_t microseconds = 0;                     // the whole bring-up
    Status::Kick kick = Status::Kick::None;        // what moved the scheduler ring
  };

  AmdGfx11Rings(IVcnRegisters& registers, uint64_t bar_dwords, Bases bases, AmdCarveOut& memory, const IClock* clock)
      : regs_(registers), bar_dwords_(bar_dwords), b_(bases), memory_(memory), clock_(clock) {}
  ~AmdGfx11Rings() { stop(); }
  AmdGfx11Rings(const AmdGfx11Rings&) = delete;
  AmdGfx11Rings& operator=(const AmdGfx11Rings&) = delete;

  // The first page of the doorbell BAR (BAR 2): the fallback for handing over write pointers.
  void set_doorbells(const MmioRegion& page) { doorbells_ = page; }

  // The bases must place the registers the packets name where the packets can reach them (SET_UCONFIG_REG counts from 0xc000, SET_CONTEXT_REG
  // from 0xa000), and every register inside the BAR.
  bool bases_valid() const;

  // Where each MES pipe's program starts (mes_firmware_header_v1_0's mes_uc_start_addr: scheduler, then KIQ), before start_kiq(true).
  void set_mes_start(uint64_t scheduler, uint64_t kiq) {
    mes_start_[0] = scheduler;
    mes_start_[1] = kiq;
  }

  [[nodiscard]] Error init_clear_state();
  // `mes`: the KIQ is the MES's KIQ pipe (ME 3, pipe 1: mes_v11_0_kiq_hw_init, as amdgpu runs graphics 11), which needs set_mes_start; otherwise
  // the MEC's (ME 1, pipe 3: gfx_v11_0_kiq_resume).
  [[nodiscard]] Error start_kiq(bool mes = false);
  [[nodiscard]] Error test_kiq(Status* status);
  // After a MES KIQ passed its test: mes_v11_0_hw_init and amdgpu_gfx_mes_enable_kcq's SET_RESOURCES. The scheduler queue (ME 3, pipe 0) mapped
  // through the KIQ, SET_HW_RESOURCES (and SET_HW_RESOURCES_1 for firmware 0x52 and newer), QUERY_SCHEDULER_STATUS. Once it passes, the gfx
  // and compute queues are mapped by the MES (ADD_QUEUE with map_legacy_kq) and unmapped by it (REMOVE_QUEUE). If it fails, stop() then
  // start_kiq(false) is the way back to the MEC's KIQ.
  [[nodiscard]] Error start_mes(MesReport* report);
  // Needs a KIQ that passed its test.
  [[nodiscard]] Error start_gfx();
  [[nodiscard]] Error test_gfx(Status* status);
  // Needs the MEC running (a KIQ that started). With the MES running, the MES maps it; otherwise it is loaded through its HQD registers (the
  // MEC's KIQ hangs at a compute MAP_QUEUES on graphics 11.5.1). `loaded` gets the queue's HQD once it is up.
  [[nodiscard]] Error start_compute(Status* loaded);
  [[nodiscard]] Error test_compute(Status* status);
  [[nodiscard]] Error test_ib(Status* status);
  [[nodiscard]] Error test_dispatch(Status* status);
  // One triangle through the NGG pipeline on gfx ring 0 into a linear RGBA8 target, every pixel checked against its coverage
  // (AmdGfx11DrawTest.cpp). Needs the gfx ring running.
  enum class DrawStep : uint8_t { None, Memory, Fence, Pixels, Done };
  struct DrawReport {
    DrawStep step = DrawStep::None;
    uint32_t packets_dwords = 0, fence = 0, grbm_status = 0, cp_stat = 0;
    uint32_t inside = 0, drawn = 0, wrong = 0, first_wrong = 0, first_wrong_value = 0, center = 0;
    uint64_t microseconds = 0;
    uint32_t ps_flag = 0;            // what the pixel shader stores when it runs (0x1234)
    uint32_t vs_lanes[4][4] = {};    // the vertex shader's first lanes: v5 (vertex index), v0 (packed primitive), s2, s3 as the hardware gave them
    // The pipeline statistics of the draw, in SAMPLE_PIPELINESTAT's order: pixel shader invocations, clipper primitives, clipper invocations,
    // vertex shader and geometry shader invocations, geometry shader primitives, primitives and vertices assembled.
    uint32_t stats[8] = {};
  };
  static constexpr uint32_t kDrawStats = 8;
  [[nodiscard]] Error test_draw(DrawReport* report);
  // One draw for the graphics device (AmdGfx11Draw.hpp, AmdGfx11RenderDraw.cpp): the request's code, constants, descriptors, vertices,
  // textures and targets into the render block (carved out on first use, kRenderBytes), its stream on the graphics ring, a fence at the end
  // of the pipe, and the targets read back into the request's views. A target or texture in the video memory (Gfx11DrawRequest's addresses)
  // is not copied: the CPU's lines of it are written back before the draw, and a target's dropped after it. BadState: the request is not
  // drawable (Gfx11DrawLayout::compute); NoMemory: it does not fit the block; Timeout: the fence did not come (the engine is then left as it is).
  static constexpr uint64_t kRenderBytes = 40ull << 20;
  [[nodiscard]] Error draw(const Gfx11DrawRequest& request);
  uint64_t draws() const { return render_draws_; }
  // Where the draws' time went (microseconds, from the clock; all 0 without one), and how many targets and textures were copied or drawn in place.
  struct RenderStats {
    uint64_t draws = 0;
    uint64_t total_us = 0, copy_in_us = 0, engine_us = 0, copy_out_us = 0;
    uint64_t targets_in_place = 0, targets_copied = 0, textures_in_place = 0, textures_copied = 0;
  };
  RenderStats render_stats() const { return render_stats_; }
  uint64_t now_us() const { return now(); }   // (the rings' clock: 0 without one)
  // The video memory images may be in for draw() to draw into and sample in place (null: none). Set once, before the first draw.
  void set_image_heap(AmdImageHeap* heap) { image_heap_ = heap; }
  AmdImageHeap* image_heap() const { return image_heap_; }
  [[nodiscard]] Error start_sdma();
  [[nodiscard]] Error test_sdma(Status* status);
  // gfx_v11_0_hw_fini and sdma_v6_0_hw_fini for these rings: SDMA's queue and IBs off and the engine halted, the gfx queues unmapped through
  // the KIQ (amdgpu_gfx_disable_kgq: UNMAP_QUEUES, PREEMPT_QUEUES), then the ME, PFP and MEC halted (gfx_v11_0_cp_enable).
  void stop();

  // Queues of a process (amdgpu's user queues, mes_userqueue.c): rings in the process's own GPU address space (AmdGpuVm), which the MES maps
  // into one of the VMIDs it hands out (8 to 15) and schedules with the kernel's queues. Needs the MES running.
  struct UserProcess {
    uint32_t pasid = 0;              // the address space's id (1 to 0xFFFF): what TLB flushes name
    uint64_t page_table = 0;         // AmdGpuVm::root_pde()
    AmdCarveOut::Block context;      // the MES's process context: one zeroed page (AMDGPU_USERQ_PROC_CTX_SZ), the same for all its queues
  };
  struct UserQueueSpec {
    uint64_t ring_va = 0;            // in the process's space, 256-byte aligned
    uint32_t ring_bytes = 0;         // a power of two, 1 KiB to 2 MiB
    uint64_t rptr_va = 0, wptr_va = 0;   // the write-back read pointer and the write pointer the CP polls (each 8 bytes, aligned)
    uint64_t wptr_mc = 0;            // the same write pointer at its GPU address, which the MES reads (MES API 2 and later)
    uint64_t eop_va = 0;             // the end-of-pipe buffer (kEopBytes), 256-byte aligned
    uint32_t doorbell = 0;           // in dwords from the start of the doorbell page; inside the MEC's doorbell range, not a kernel queue's
    uint32_t priority = kMesPriorityNormal;   // the gang's global priority (MES_AMD_PRIORITY_LEVEL)
  };
  struct UserQueue {
    UserQueueSpec spec;
    uint32_t pasid = 0;
    AmdCarveOut::Block mqd, gang;    // the queue's MQD and the MES's gang context (one page each, the caller's)
    bool mapped = false;
  };
  // mes_userq_mqd_create and mes_userq_map for a compute queue: its MQD in `mqd` (gfx_v11_0_compute_mqd_init for a user queue: not privileged,
  // inactive, every address but the MQD's own in the process's space), the gang context in `gang` (zeroed), then ADD_QUEUE with the process's
  // page table, the whole low half of its space, amdgpu's quanta (10 ms a process, 1 ms a gang) and the graphics hub's VM context control.
  [[nodiscard]] Error add_user_compute_queue(const UserProcess& process, const UserQueueSpec& spec, const AmdCarveOut::Block& mqd,
                                             const AmdCarveOut::Block& gang, UserQueue* queue, MesReport* report);
  // mes_userq_unmap: REMOVE_QUEUE (the queue preempted, its state saved to its MQD, and its VMID let go once the process has no queue left).
  [[nodiscard]] Error remove_user_queue(UserQueue* queue, MesReport* report);
  // mes_userq_reset for a compute queue that hung (its wave halted at a fault, say), which the MES cannot preempt: REMOVE_QUEUE on it never
  // finishes on the Framework Desktop. RESET with reset_queue_only (mes_v11_0_reset_hw_queue), naming the queue by its doorbell; the queue is
  // then removed as usual (mes_userq_reset_hw).
  [[nodiscard]] Error reset_user_queue(UserQueue* queue, MesReport* report);
  // A process's translations dropped from every hub's TLBs, after unmapping pages a queue of the process may have used:
  // amdgpu_gmc_flush_gpu_tlb_pasid as it runs with the MES, which marks the KIQ's ring not ready (mes_v11_0_kiq_hw_init), so the KIQ's
  // INVALIDATE_TLBS is never sent (the MES's KIQ on the Framework Desktop never finished one). gmc_v11_0_flush_gpu_tlb_pasid: each VMID the
  // process holds is flushed on every hub with flush type 2. amdgpu finds the VMIDs in IH_VMID_n_LUT; the MES writes the page table it was given
  // into the VMID's GCVM_CONTEXTn_PAGE_TABLE_BASE_ADDR, which is what this matches (`page_table` as ADD_QUEUE got it). A process holding no VMID
  // has nothing cached under one: the MES flushes a VMID it hands to a process. Fills a mask of the VMIDs flushed; false if a hub did not
  // acknowledge.
  [[nodiscard]] Error invalidate_tlbs(uint64_t page_table, AmdTlbFlusher& hubs, uint32_t* vmids);
  // Writes a queue's write pointer to its doorbell (in place of the process, until programs ring their own). False without a doorbell page or
  // for an index outside it.
  [[nodiscard]] bool ring_doorbell(uint32_t index, uint64_t wptr);
  bool doorbells_mapped() const { return doorbells_.valid(); }

  // The self-test of user queues: two processes, each with its own address space holding the same addresses (one at each table level) backed
  // by different pages, and a compute queue of its own. Each queue's ring test (WRITE_DATA to memory); a dispatch on both queues at once, whose
  // results must land in each process's own page; in the first process an output page swapped for another under the same address, a TLB flush
  // for its PASID, and a dispatch that must write the new page and leave the old one; a dispatch storing to an address the process never
  // mapped, which must be refused by the graphics hub with a fault naming that address and a VMID the MES handed out; both queues removed.
  enum class UserStep : uint8_t { None, NoDoorbells, Memory, AddressSpace, AddQueue, RingTest, Dispatch, Separation, TlbFlush, Fault, ResetQueue,
                                  AfterFault, RemoveQueue, Done };
  struct UserQueueReport {
    UserStep step = UserStep::None;   // the step that failed, or Done
    uint32_t pasid[2] = {}, doorbell[2] = {}, tables[2] = {};
    uint32_t ring_value[2] = {}, fence[2] = {}, mismatches[2] = {}, first_mismatch[2] = {}, value[2] = {};
    uint64_t ring_us[2] = {}, dispatch_us = 0, tlb_us = 0, fault_us = 0, microseconds = 0;
    uint32_t tlb_mismatches = 0, old_page_changed = 0;   // the dispatch after the swap: wrong values in the new page, values changed in the old
    uint32_t fault_status = 0, fault_addr_lo = 0, fault_addr_hi = 0, fault_vmid = 0, fault_fence = 0;
    bool fault_fenced = false;        // the faulting queue still reached its fence (it does not on the Framework Desktop: the wave halts)
    bool reset = false;               // the faulted queue was reset before it was removed
    uint64_t reset_us = 0;
    uint64_t remove_us[2] = {}, after_us = 0;   // REMOVE_QUEUE for each process (the faulted one first); the other process's dispatch after
    uint32_t after_mismatches = 0;
    uint32_t grbm_status = 0, cp_stat = 0;
    MesReport mes;                    // the last MES frame
    uint32_t flushed_vmids = 0;       // the VMIDs the TLB flush found for the first process (a mask)
    uint64_t flush_us = 0;
    // On a failure: the compute queues the MEC had loaded (ME 1, any pipe and queue), the page tables the VMIDs the MES hands out pointed at,
    // the first queue's MQD as the MES left it, and each queue's write-back read pointer.
    struct Hqd {
      uint32_t pipe = 0, queue = 0, vmid = 0, doorbell = 0, control = 0, rptr = 0, wptr = 0, base_lo = 0, mqd_lo = 0;
    };
    Hqd hqd[6];
    uint32_t hqds = 0;
    uint64_t vmid_table[8] = {};      // VMIDs 8 to 15: GCVM_CONTEXTn_PAGE_TABLE_BASE_ADDR
    uint32_t mqd_active = 0, mqd_vmid = 0, mqd_rptr = 0, mqd_doorbell = 0, rptr_written[2] = {}, wptr_written[2] = {};
  };
  [[nodiscard]] Error test_user_queues(AmdCarvePagePool& pool, AmdTlbFlusher& hubs, UserQueueReport* report);

  bool kiq_running() const { return kiq_on_; }
  bool mes_running() const { return mes_on_; }
  bool gfx_running() const { return gfx_on_; }
  bool compute_running() const { return compute_on_; }
  bool sdma_running() const { return sdma_on_; }
  // The clear-state buffer's length in dwords (gfx_v11_0_get_csb_size).
  static uint32_t clear_state_dwords();

  // Graphics 11 registers (gc_11_0_0_offset.h, the same in 11.5): {segment, offset}.
  struct Reg {
    uint8_t segment;
    uint32_t offset;
  };
  // The MES (gc_11_0_0_offset.h).
  static constexpr Reg kCpMesCntl{1, 0x2807}, kCpMesPrgrmCntrStart{1, 0x2800}, kCpMesPrgrmCntrStartHi{1, 0x289d}, kCpMesGp3Lo{1, 0x2849},
      kCpMesInstrPntr{1, 0x2813};
  static constexpr Reg kCpStat{0, 0x0f40}, kCpMeCntl{1, 0x0803}, kCpRbWptrDelay{0, 0x0f61}, kCpRbVmid{0, 0x1df1}, kGrbmGfxCntl{1, 0x0900},
      kCpRb0Cntl{0, 0x1de1}, kCpRb0Wptr{0, 0x1df4}, kCpRb0WptrHi{0, 0x1df5}, kCpRb0Rptr{0, 0x0f60}, kCpRb0RptrAddr{0, 0x1de3}, kCpRb0RptrAddrHi{0, 0x1de4},
      kCpRbWptrPollAddrLo{0, 0x1e8b}, kCpRbWptrPollAddrHi{0, 0x1e8c}, kCpRb0Base{0, 0x1de0}, kCpRb0BaseHi{0, 0x1e51}, kCpRbActive{0, 0x1f40},
      kCpMaxContext{0, 0x1e4e}, kCpDeviceId{0, 0x1deb}, kCpRbDoorbellControl{0, 0x1e8d}, kScratchReg0{1, 0x2040}, kGrbmStatus{0, 0x0da4},
      kRlcCsibAddrLo{1, 0x0987}, kRlcCsibAddrHi{1, 0x0988}, kRlcCsibLength{1, 0x0989}, kRlcSrmCntl{1, 0x4c80}, kPaScTileSteeringOverride{1, 0x00d7},
      kSdmaSemWaitFailTimerCntl{0, 0x0022}, kSdmaRbCntl{0, 0x0080}, kSdmaRbBase{0, 0x0081}, kSdmaRbBaseHi{0, 0x0082}, kSdmaRbRptr{0, 0x0083},
      kSdmaRbRptrHi{0, 0x0084}, kSdmaRbWptr{0, 0x0085}, kSdmaRbWptrHi{0, 0x0086}, kSdmaRbRptrAddrHi{0, 0x0088}, kSdmaRbRptrAddrLo{0, 0x0089},
      kSdmaIbCntl{0, 0x008a}, kSdmaDoorbell{0, 0x0092}, kSdmaWptrPollAddrHi{0, 0x00b2}, kSdmaWptrPollAddrLo{0, 0x00b3}, kSdmaMinorPtrUpdate{0, 0x00b5},
      kSdmaStatus{0, 0x0025}, kSdmaDoorbellOffset{0, 0x00ab}, kCpPfpInstrPntr{0, 0x0f45}, kCpMeInstrPntr{0, 0x0f46}, kCpStalledStat1{0, 0x0f3d},
      kCpStalledStat2{0, 0x0f3e}, kCpStalledStat3{0, 0x0f3c}, kCpBusyStat{0, 0x0f3f}, kCpCpfStatus{0, 0x0e27}, kCpCpfBusyStat{0, 0x0e28},
      kCpGfxError{0, 0x1ddb}, kCpfUtcl1Status{0, 0x1f56}, kCpRbDoorbellRangeLower{0, 0x1dfa}, kCpRbDoorbellRangeUpper{0, 0x1dfb},
      kCpRbWptrPollCntl{0, 0x0f62}, kCpPfpHeaderDump{0, 0x0f42}, kCpMeHeaderDump{0, 0x0f41}, kCpRb1Cntl{0, 0x1e01}, kCpRb1Wptr{0, 0x1df6},
      kCpRb1WptrHi{0, 0x1df7}, kCpRb1RptrAddr{0, 0x1e02}, kCpRb1RptrAddrHi{0, 0x1e03}, kCpRb1Base{0, 0x1e00}, kCpRb1BaseHi{0, 0x1e52},
      kCpRb1Active{0, 0x1f41}, kGrbmCntl{0, 0x0da0}, kDbRingControl{0, 0x13bb}, kTcpCntl{1, 0x19a2}, kShMemConfigReg{1, 0x09e4}, kShMemBases{1, 0x09e3},
      kGdsVmid0Base{0, 0x20a0}, kGdsVmid0Size{0, 0x20a1}, kGdsGwsVmid0{0, 0x20c0}, kGdsOaVmid0{0, 0x20d0},
      kSdmaWatchdogCntl{0, 0x002e}, kSdmaUtcl1Cntl{0, 0x003c}, kSdmaUtcl1Page{0, 0x003f}, kSdmaF32Cntl{1, 0x589a},
      // The MEC and its HQD registers (banked by GRBM_GFX_CNTL's ME, pipe and queue), and the gfx HQD registers (banked by pipe).
      kCpMecCntl{1, 0x0802}, kRlcCpSchedulers{1, 0x098a}, kCpMecDoorbellRangeLower{0, 0x1dfc}, kCpMecDoorbellRangeUpper{0, 0x1dfd},
      kCpPqStatus{0, 0x1e58}, kCpPqWptrPollCntl{0, 0x1e23}, kCpMqdBaseAddr{0, 0x1fa9}, kCpMqdBaseAddrHi{0, 0x1faa}, kCpHqdActive{0, 0x1fab},
      kCpHqdVmid{0, 0x1fac}, kCpHqdPersistentState{0, 0x1fad}, kCpHqdPqBase{0, 0x1fb1}, kCpHqdPqBaseHi{0, 0x1fb2}, kCpHqdPqRptr{0, 0x1fb3},
      kCpHqdPqRptrReportAddr{0, 0x1fb4}, kCpHqdPqRptrReportAddrHi{0, 0x1fb5}, kCpHqdPqWptrPollAddr{0, 0x1fb6}, kCpHqdPqWptrPollAddrHi{0, 0x1fb7},
      kCpHqdPqDoorbellControl{0, 0x1fb8}, kCpHqdPqControl{0, 0x1fba}, kCpHqdDequeueRequest{0, 0x1fc1}, kCpMqdControl{0, 0x1fcb},
      kCpHqdEopBaseAddr{0, 0x1fce}, kCpHqdEopBaseAddrHi{0, 0x1fcf}, kCpHqdEopControl{0, 0x1fd0}, kCpHqdPqWptrLo{0, 0x1fdf}, kCpHqdPqWptrHi{0, 0x1fe0},
      kCpGfxHqdActive{0, 0x1e80}, kCpGfxHqdRptr{0, 0x1e88}, kCpGfxHqdWptr{0, 0x1e91}, kCpGfxHqdWptrHi{0, 0x1e92}, kCpMec1InstrPntr{0, 0x0f48},
      kCpMecMe1HeaderDump{0, 0x0e2e}, kCpCpcStatus{0, 0x0e24}, kCpCpcBusyStat{0, 0x0e25}, kCpCpcStalledStat1{0, 0x0e26},
      // Compute dispatch state (SET_SH_REG from 0x2c00).
      kComputeNumThreadX{0, 0x1ba7}, kComputeNumThreadY{0, 0x1ba8}, kComputeNumThreadZ{0, 0x1ba9}, kComputePgmLo{0, 0x1bac}, kComputePgmHi{0, 0x1bad},
      kComputePgmRsrc1{0, 0x1bb2}, kComputePgmRsrc2{0, 0x1bb3}, kComputeResourceLimits{0, 0x1bb5}, kComputeTmpringSize{0, 0x1bb8},
      kComputePgmRsrc3{0, 0x1bc8}, kComputeUserData0{0, 0x1be0};

  static constexpr uint32_t kGfxRingBytes = 64 * 1024, kSdmaRingBytes = 16 * 1024,
                            kKiqRingBytes = 8 * 1024;   // amdgpu_gfx_kiq_init_ring: 1024 dwords for each of 2 submissions
  static constexpr uint32_t kGfxPipes = 2;
  static constexpr uint32_t kKiqMe = 1, kKiqPipe = 3, kKiqQueue = 0;
  // The MQDs (v11_structs.h: 512 dwords each) and the KIQ's end-of-pipe buffer (GFX11_MEC_HPD_SIZE).
  static constexpr uint32_t kMqdBytes = 2048, kEopBytes = 2048;
  static constexpr uint32_t kTestValue = 0xDEADBEEFu, kTestSeed = 0xCAFEDEADu;
  // Doorbell indexes in dwords (soc21_init_doorbell_index: AMDGPU_NAVI10_DOORBELL_GFX_RING0 and _sDMA_ENGINE0, doubled for 64-bit doorbells).
  static constexpr uint32_t kGfxDoorbellIndex = 0x8B << 1, kGfx1DoorbellIndex = 0x8C << 1, kSdmaDoorbellIndex = 0x100 << 1, kKiqDoorbellIndex = 0;
  // The doorbell ranges amdgpu gives the CP (gfx_v11_0_cp_set_doorbell_range): gfx from ring 0 to GFX_USERQUEUE_END (0xFF), the MEC from the KIQ
  // to USERQUEUE_END (0x8A); in bytes.
  static constexpr uint32_t kGfxDoorbellRangeLower = kGfxDoorbellIndex << 2, kGfxDoorbellRangeUpper = (0xFF << 1) << 2;
  static constexpr uint32_t kMecDoorbellRangeLower = kKiqDoorbellIndex << 2, kMecDoorbellRangeUpper = (0x8A << 1) << 2;
  // PM4 opcodes the KIQ takes (nvd.h).
  static constexpr uint32_t kOpWriteData = 0x37, kOpSetResources = 0xA0, kOpMapQueues = 0xA2, kOpUnmapQueues = 0xA3;
  // And the compute ring's.
  static constexpr uint32_t kOpDispatchDirect = 0x15, kOpIndirectBuffer = 0x3F, kOpReleaseMem = 0x49, kOpAcquireMem = 0x58, kOpSetShReg = 0x76,
                            kSetShRegStart = 0x2c00;
  // The compute ring: MEC 1, pipe 0, queue 0 (amdgpu's first compute ring), doorbell AMDGPU_NAVI10_DOORBELL_MEC_RING0 * 2; bit 0 of
  // SET_RESOURCES' queue mask (amdgpu_queue_mask_bit_to_set_resource_bit: mec * 32 + pipe * 8 + queue).
  static constexpr uint32_t kComputeMe = 1, kComputePipe = 0, kComputeQueue = 0, kComputeDoorbellIndex = 0x3 << 1, kComputeRingBytes = 8 * 1024;
  // The dispatch test's shader (gfx1151, wave32), as llvm-mc 19 assembles it:
  //   v_and_b32 v1, 0x3ff, v0; s_lshl_b32 s4, s3, 6; v_add_nc_u32 v1, s4, v1     (g = workgroup * 64 + thread)
  //   v_mul_lo_u32 v2, v1, 0x9e3779b1; v_xor_b32 v2, s2, v2                       (value = g * 0x9E3779B1 ^ seed)
  //   v_lshlrev_b32 v3, 2, v1; global_store_b32 v3, v2, s[0:1]; s_endpgm            (out[g] = value)
  // padded with s_code_end. User SGPRs: s[0:1] the output, s2 the seed; s3 the workgroup id (TGID_X_EN).
  static constexpr uint32_t kTestShader[] = {0x360200FFu, 0x000003FFu, 0x84048603u, 0x4A020204u, 0xD72C0002u, 0x0001FF01u, 0x9E3779B1u,
                                             0x3A040402u, 0x30060282u, 0xDC6A0000u, 0x00000203u, 0xBFB00000u, 0xBF9F0000u, 0xBF9F0000u,
                                             0xBF9F0000u, 0xBF9F0000u};
  static constexpr uint32_t kDispatchGroups = 4, kDispatchThreads = 64, kDispatchSeed = 0x5EED1151u, kDispatchMultiplier = 0x9E3779B1u;
  static constexpr uint32_t dispatch_value(uint32_t g) { return g * kDispatchMultiplier ^ kDispatchSeed; }
  // COMPUTE_PGM_RSRC1: 4 VGPRs (one granule of 8 in wave32), FLOAT_MODE 0xC0, DX10_CLAMP, MEM_ORDERED (as radeonsi sets them on graphics 11);
  // RSRC2: 3 user SGPRs, TGID_X_EN. DISPATCH_INITIATOR: COMPUTE_SHADER_EN, FORCE_START_AT_000, CS_W32_EN.
  static constexpr uint32_t kDispatchRsrc1 = 0xC0u << 12 | 1u << 21 | 1u << 30, kDispatchRsrc2 = 3u << 1 | 1u << 7, kDispatchInitiator = 1u | 1u << 2 | 1u << 15;
  // The MES (mes_v11_0.c): ME 3; the scheduler on pipe 0 and its KIQ on pipe 1, doorbells AMDGPU_NAVI10_DOORBELL_MES_RING0 and _RING1 (doubled);
  // 1024 dwords for each of 2 submissions; MES_EOP_SIZE. CP_MES_CNTL's bits.
  static constexpr uint32_t kMesMe = 3, kMesSchedPipe = 0, kMesKiqPipe = 1, kMesSchedDoorbellIndex = 0xB << 1, kMesKiqDoorbellIndex = 0xC << 1;
  static constexpr uint32_t kMesRingBytes = 8 * 1024, kMesEopBytes = 2048;
  static constexpr uint32_t kMesPipe0Reset = 1u << 16, kMesPipe1Reset = 1u << 17, kMesPipe0Active = 1u << 26, kMesPipe1Active = 1u << 27,
                            kMesHalt = 1u << 30, kMesInvalidateIcache = 1u << 4;
  // MAP_QUEUES for the scheduler queue (gfx11_kiq_map_queues, AMDGPU_RING_TYPE_MES): ME 2, engine 5.
  static constexpr uint32_t kMesMapMe = 2, kMesEngineSel = 5;
  // The MES API (mes_v11_api_def.h): 64-dword frames; the opcodes; the dword offsets of the fields amdgpu fills (pack 4, checked with gcc).
  static constexpr uint32_t kMesFrameDwords = 64, kMesApiScheduler = 1;
  static constexpr uint32_t kMesOpSetHwResources = 0, kMesOpAddQueue = 2, kMesOpRemoveQueue = 3, kMesOpReset = 8, kMesOpQueryStatus = 11, kMesOpSetHwResources1 = 19;
  static constexpr uint32_t mes_header(uint32_t opcode) { return kMesApiScheduler | opcode << 4 | kMesFrameDwords << 12; }
  struct MesHwResources {
    static constexpr uint32_t kVmidMaskMmhub = 1, kVmidMaskGfxhub = 2, kGdsSize = 3, kPagingVmid = 4, kComputeHqdMask = 5, kGfxHqdMask = 13,
                              kSdmaHqdMask = 15, kAggregatedDoorbells = 17, kSchedContext = 22, kQueryStatusFence = 24, kGcBase = 26,
                              kMmhubBase = 34, kOsssysBase = 42, kApiStatus = 50, kFlags = 54, kOversubscriptionTimer = 55;
    // disable_reset, use_different_vmid_compute, disable_mes_log, enable_level_process_quantum_check, enable_reg_active_poll.
    static constexpr uint32_t kFlagsValue = 0x447;
  };
  struct MesHwResources1 {
    static constexpr uint32_t kApiStatus = 1, kFlags = 7, kCleanerShaderFence = 13;
  };
  struct MesAddQueue {
    static constexpr uint32_t kDoorbellOffset = 18, kMqdAddr = 19, kWptrAddr = 21, kQueueType = 27, kFlags = 36, kApiStatus = 37, kPipeId = 48,
                              kQueueId = 49;
    static constexpr uint32_t kMapLegacyKq = 1u << 13;
    // A process's queue (mes_v11_0_add_hw_queue).
    static constexpr uint32_t kProcessId = 1, kPageTableBase = 2, kProcessVaStart = 4, kProcessVaEnd = 6, kProcessQuantum = 8,
                              kProcessContext = 10, kGangQuantum = 12, kGangContext = 14, kInprocessGangPriority = 16, kGangGlobalPriority = 17,
                              kGdsSize = 29, kVmContextCntl = 35;
  };
  struct MesRemoveQueue {
    static constexpr uint32_t kDoorbellOffset = 1, kGangContext = 2, kFlags = 4, kApiStatus = 5, kPipeId = 9, kQueueId = 10, kQueueType = 14;
    static constexpr uint32_t kUnmapLegacyQueue = 1u << 3;
  };
  // MESAPI__RESET (dword offsets checked with gcc against mes_v11_api_def.h): reset_queue_only is bit 0 of dword 1.
  struct MesReset {
    static constexpr uint32_t kFlags = 1, kGangContext = 2, kDoorbellOffset = 4, kQueueType = 7, kApiStatus = 24;
    static constexpr uint32_t kResetQueueOnly = 1u << 0;
  };
  static constexpr uint32_t kMesQueryApiStatus = 2;
  static constexpr uint32_t kMesQueueTypeGfx = 0, kMesQueueTypeCompute = 1;
  // MES_AMD_PRIORITY_LEVEL; amdgpu's user-queue quanta (100 ns units: 10 ms a process, 1 ms a gang); the end of a process's space in pages
  // (adev->vm_manager.max_pfn - 1).
  static constexpr uint32_t kMesPriorityLow = 0, kMesPriorityNormal = 1, kMesPriorityMedium = 2, kMesPriorityHigh = 3, kMesPriorityRealtime = 4;
  static constexpr uint64_t kMesProcessQuantum = 100000, kMesGangQuantum = 10000, kMesProcessVaEnd = (1ull << 36) - 1;
  // From MES API version 2 (CP_MES_GP3_LO bits 12 to 23) the MES takes a queue's write pointer at its GPU address.
  static constexpr uint32_t kMesApiWptrMc = 2;
  // INVALIDATE_TLBS (nvd.h): DST_SEL 1 (the KIQ's own), ALL_HUB, PASID, FLUSH_TYPE. Not sent while the MES runs (see invalidate_tlbs); the host
  // test refuses it then.
  static constexpr uint32_t kOpInvalidateTlbs = 0x98;
  // The graphics hub's VM context control for VMID 1 (GCVM_CONTEXT1_CNTL): what the MES copies into a process's VMID.
  static constexpr Reg kGcvmContext1Cntl{0, 0x168d};
  // The graphics hub's protection-fault record (GCVM_L2_PROTECTION_FAULT_*): CNTL bit 0 clears it; STATUS has the VMID in bits 20 to 23; the
  // address in pages (ADDR_LO32: bits 43 to 12, ADDR_HI32: bits 47 to 44).
  // GCVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32 (each context's LO32 and HI32 follow in pairs).
  static constexpr Reg kGcvmContext0Base{0, 0x16f7};
  static constexpr Reg kGcvmFaultCntl{0, 0x15c8}, kGcvmFaultStatus{0, 0x15cc}, kGcvmFaultAddrLo{0, 0x15cd}, kGcvmFaultAddrHi{0, 0x15ce};
  // amdgpu_mes_init's masks for graphics 11.5 (2 gfx pipes of 2 queues, 4 compute pipes of 4): the queues the MES may hand out, without the
  // kernel queues amdgpu keeps (queue 0 of each gfx pipe; 8 compute rings, so queues 0 and 1 of each compute pipe); SDMA 0xfc. VMIDs 8 to 15.
  static constexpr uint32_t kMesGfxHqdMask = 0x2, kMesComputeHqdMask = 0xC, kMesSdmaHqdMask = 0xFC, kMesVmidMask = 0xFF00, kMesGdsSize = 0x1000;
  // The firmware versions (CP_MES_GP3_LO & 0xfff) from which amdgpu lets the MES map kernel queues, and sends SET_HW_RESOURCES_1.
  static constexpr uint32_t kMesLegacyQueueMapVersion = 0x47, kMesHwResources1Version = 0x52, kMesVersionMask = 0xFFF;

  // Field offsets (dwords) in v11_compute_mqd and v11_gfx_mqd that amdgpu fills.
  struct ComputeMqd {
    static constexpr uint32_t kHeader = 0, kPipelinestatEnable = 11, kStaticThreadMgmtSe0 = 23, kStaticThreadMgmtSe1 = 24, kStaticThreadMgmtSe2 = 26,
                              kStaticThreadMgmtSe3 = 27, kMiscReserved = 32, kMqdBaseLo = 128, kMqdBaseHi = 129, kActive = 130, kVmid = 131,
                              kPersistentState = 132, kPipePriority = 133, kQueuePriority = 134, kQuantum = 135, kPqBaseLo = 136, kPqBaseHi = 137,
                              kPqRptr = 138, kRptrReportLo = 139, kRptrReportHi = 140, kWptrPollLo = 141, kWptrPollHi = 142, kDoorbellControl = 143,
                              kPqControl = 145, kIbControl = 149, kDequeueRequest = 152, kMqdControl = 162, kEopBaseLo = 165, kEopBaseHi = 166,
                              kEopControl = 167, kPqWptrLo = 182, kPqWptrHi = 183, kIqTimer = 150;
  };
  struct GfxMqd {
    static constexpr uint32_t kMqdBase = 128, kMqdBaseHi = 129, kActive = 130, kVmid = 131, kQueuePriority = 134, kQuantum = 135, kBase = 136,
                              kBaseHi = 137, kRptr = 138, kRptrAddr = 139, kRptrAddrHi = 140, kWptrPollLo = 141, kWptrPollHi = 142,
                              kDoorbellControl = 143, kCntl = 145, kWptr = 149, kWptrHi = 150, kMqdControl = 162;
  };

 private:
  uint32_t address(Reg r) const { return static_cast<uint32_t>((r.segment ? b_.gc1 : b_.gc0) + r.offset); }
  uint32_t read(Reg r) { return regs_.read(address(r)); }
  void write(Reg r, uint32_t value) { regs_.write(address(r), value); }
  uint64_t now() const { return clock_ ? clock_->now_us() : 0; }
  // Waits up to `us` (or as many polls without a clock) for done() to hold.
  template <typename F>
  bool poll(uint64_t us, F done);

  // A ring in the carve-out: its write pointer in dwords, with the write-back slots for the read pointer and the polled write pointer, and the
  // queue it is (ME, pipe, doorbell) with the way its write pointer is handed over once one has worked.
  struct Ring {
    AmdCarveOut::Block buffer, mqd;
    uint64_t wptr = 0;          // dwords written since the start
    uint32_t mask = 0;          // dwords - 1
    uint64_t rptr_slot = 0, wptr_slot = 0;   // offsets in the write-back block
    uint32_t me = 0, pipe = 0, doorbell = 0;
    Status::Kick way = Status::Kick::None;
    // The fetch alignment and the padding (gfx and the KIQ: 256 dwords of type-3 NOPs; the MES scheduler: 2 dwords of zeros).
    uint32_t align_mask = 0xFF, nop = 0xFFFF1000u;   // (PACKET3(PACKET3_NOP, 0x3FFF))
  };
  void emit(Ring& ring, uint32_t dword);
  // Pads to the CP's fetch size with its NOP (amdgpu_ring_pad_to_align), updates the memory copy of the write pointer, and hands it over the
  // way that worked before, or the first way there is (gfx_v11_0_ring_set_wptr_gfx and _compute: the doorbell).
  void commit(Ring& ring);
  void kick(Ring& ring, Status::Kick how);
  // Waits for done(); while no way has worked yet on this ring, tries the others in turn. Returns the way that worked, or None.
  template <typename F>
  Status::Kick settle(Ring& ring, F done);
  void select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid);
  void init_constants();
  bool allocate_ring(Ring& ring, uint32_t bytes, uint64_t rptr_slot, uint64_t wptr_slot);
  bool allocate_page(AmdCarveOut::Block& block, uint32_t bytes);
  void init_compute_mqd(Ring& ring, const AmdCarveOut::Block& eop, bool active);
  struct ComputeQueueAddresses {
    uint64_t mqd = 0, ring = 0, rptr = 0, wptr = 0, eop = 0;
    uint32_t ring_bytes = 0, doorbell = 0;
  };
  void write_compute_mqd(const AmdCarveOut::Block& mqd, const ComputeQueueAddresses& addresses, bool kernel, bool active);
  // gfx_v11_0_kiq_init_register for a compute queue, with its queue selected (`first`: the KIQ, which also turns write-pointer polling off).
  void init_hqd_registers(const Ring& ring, bool first);
  void dump_compute_hqd(Status* status);
  void init_gfx_mqd(Ring& ring);
  void map_queue(const Ring& ring);
  void unmap_queue(const Ring& ring);
  // An IB on the compute ring the way amdgpu_ib_schedule sends one: ACQUIRE_MEM (gfx_v11_0_emit_mem_sync), INDIRECT_BUFFER, then a RELEASE_MEM
  // fence that writes `sequence` to the fence slot once everything before it, shaders included, is done and the caches are written back.
  void submit_ib(const AmdCarveOut::Block& ib, uint32_t dwords, uint32_t sequence);
  // A KIQ ring test (WRITE_DATA to SCRATCH_REG0) after whatever was emitted: amdgpu_ring_test_helper on the KIQ.
  Error kiq_round(Status* status);
  void commit_sdma();
  void ring_sdma_doorbell();
  void dump_cp(Status* status);
  void dump_mec(Status* status);
  void dump_user_queues(UserQueueReport* report);
  bool allocate_writeback();
  // The MES (AmdGfx11Mes.cpp).
  void mes_enable(bool enable);
  void init_mes_mqd(Ring& ring, const AmdCarveOut::Block& eop);
  void init_mes_hqd_registers(const Ring& ring);
  // One API frame on the scheduler ring and a QUERY_SCHEDULER_STATUS after it whose fence says the MES got through it
  // (mes_v11_0_submit_pkt_and_poll_completion); `status_dword` is where the frame's MES_API_STATUS goes.
  Error mes_submit(uint32_t (&frame)[kMesFrameDwords], uint32_t status_dword, MesReport* report);
  Error mes_add_queue(const Ring& ring, uint32_t queue_type, MesReport* report);
  Error mes_remove_queue(const Ring& ring, uint32_t queue_type, MesReport* report);
  void mes_dump(MesReport* report);
  void mes_stop();

  IVcnRegisters& regs_;
  uint64_t bar_dwords_;
  Bases b_;
  AmdCarveOut& memory_;
  const IClock* clock_;
  AmdCarveOut::Block user_memory_;   // the user-queue self-test's pages
  AmdCarveOut::Block draw_memory_;   // the draw self-test's shaders, target and attribute ring
  AmdCarveOut::Block render_memory_;   // the graphics device's draws (draw())
  uint32_t render_sequence_ = 0;
  uint64_t render_draws_ = 0;
  RenderStats render_stats_;
  AmdImageHeap* image_heap_ = nullptr;
  AmdCarveOut::Block writeback_, clear_state_, kiq_eop_, compute_eop_, ib_, shader_, output_, mes_eop_, mes_resource1_;
  Ring gfx_, gfx1_, sdma_, kiq_, compute_, mes_;
  uint64_t mes_start_[2] = {};
  uint32_t mes_sequence_ = 0, mes_version_ = 0, mes_api_ = 0;
  bool mes_pipes_on_ = false, mes_on_ = false, mes_kiq_ = false, compute_by_mes_ = false;
  uint32_t fence_sequence_ = 0;
  uint32_t cp_stat_before_ = 0, me_cntl_before_ = 0;
  MmioRegion doorbells_;
  uint32_t cp_stat_started_ = 0;
  bool cp_on_ = false, kiq_on_ = false, gfx_on_ = false, compute_on_ = false, sdma_on_ = false;
};

}  // namespace hardware
