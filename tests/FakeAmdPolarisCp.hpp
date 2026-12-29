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
// A model of the GFX8 command processor for the AmdPolaris host tests, written from docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.4.7,
// 10.1 to 10.8 and the Commands companion. It is not a CP: it runs the PM4 packets the kernel's rings use, synchronously, when a write
// pointer is published, from the registers the driver programmed in FakeAmdPolarisGpu (whose SRBM-banked CP_HQD_* registers it reads).
//
//  - The graphics ring (ME 0) runs when CP_ME_CNTL has ME_HALT, PFP_HALT and CE_HALT clear and CP_RB0_BASE is set: base CP_RB0_BASE /
//    _HI << 8, 2^(RB_BUFSZ + 1) dwords; it is woken by doorbell 0x20 when CP_RB_DOORBELL_CONTROL has DOORBELL_EN and that offset, or
//    (Topaz) by a write of CP_RB0_WPTR (FakeAmdPolarisCpBar). The read pointer goes to CP_RB0_RPTR and to CP_RB0_RPTR_ADDR / _HI.
//  - Compute queues run when CP_PQ_STATUS.DOORBELL_ENABLE is set, their MEC is not halted (CP_MEC_CNTL MEC_ME1_HALT / MEC_ME2_HALT) and,
//    with `check_mec_range`, the doorbell lies inside CP_MEC_DOORBELL_RANGE_LOWER..UPPER. A queue is either committed by registers (an
//    SRBM bank with CP_HQD_ACTIVE set and CP_HQD_PQ_DOORBELL_CONTROL enabled at that offset: the KIQ) or mapped by MAP_QUEUES (the MQD read
//    from memory; its header must be 0xC0310800 and its doorbell must match the packet's). Ring: CP_HQD_PQ_BASE << 8, 2^(QUEUE_SIZE + 1)
//    dwords; the read pointer goes to the report address.
//  - Addresses are GPU (MC) addresses inside the GART window, translated page by page through the driver's AmdPolarisGart.
//  - Packets: type 2; type 3 NOP (0xFFFF1000 is a one-word NOP); SET_UCONFIG_REG / SET_CONFIG_REG (registers poked into the model);
//    SET_CONTEXT_REG and SET_SH_REG (recorded); WRITE_DATA to registers or memory; COPY_DATA from a register (source select 0, or 4 for
//    the performance-counter registers, 32 or 64 bits: the register and the next one, read through the GPU model so GRBM-banked
//    registers answer for the selected SE) or from an immediate (5) to memory (destination 5, or 2 through L2) or to a register
//    (destination 4, the privileged write of the Debug companion 2.4); DMA_DATA with CP_SYNC and no bytes (the CP DMA wait of the
//    Debug companion; recorded); EVENT_WRITE (event types recorded in `events()`); EVENT_WRITE_EOS (recorded); EVENT_WRITE_EOP and
//    RELEASE_MEM (DATA_SEL 1 or 2; INT_SEL 2 calls `on_end_of_pipe` with the ring ID after the model's lock is released);
//    INDIRECT_BUFFER(_CONST) with VMID 0 (compute rings must set INDIRECT_BUFFER_VALID); SET_RESOURCES, MAP_QUEUES, UNMAP_QUEUES (KIQ
//    and the register-committed HIQ only; SET_RESOURCES of queue type 1 is the compute scheduler's, kept apart; UNMAP_QUEUES of all
//    queues unmaps the run list's queues); QUERY_STATUS (command 1 or 2 writes the 64-bit fence); RUN_LIST (its IB of MAP_PROCESS and
//    MAP_QUEUES packets recorded in `run_lists()`, the queues mapped); WAIT_REG_MEM (memory: evaluated once, a failed compare is counted; register: completes); EVENT_WRITE, CONTEXT_CONTROL,
//    PREAMBLE_CNTL, CLEAR_STATE, SET_BASE, SWITCH_BUFFER, SURFACE_SYNC, ACQUIRE_MEM, PFP_SYNC_ME, COND_EXEC (recorded); DISPATCH_DIRECT
//    (recorded with the SH registers set so far and the shader words read from COMPUTE_PGM_LO / _HI << 8 up to s_endpgm, at most
//    256 words; nothing is executed). Anything else stops the ring and is counted.
//  - `stalled`: nothing runs (the rings fill up); `drop_fences`: EOP / RELEASE_MEM write nothing; `ignore_scratch`: register writes of
//    SCRATCH_REG0 are dropped (ring tests time out).
// Assumptions not in the document: the CP runs at once and to the published pointer; reserved bits are not checked.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

namespace fakepolaris {

class FakeAmdPolarisCp {
 public:
  using Translate = std::function<Optional<uint64_t>(uint64_t page)>;
  FakeAmdPolarisCp(FakeAmdPolarisGpu& gpu, hardware::amd_polaris::AmdPolarisGart& gart)
      : FakeAmdPolarisCp(gpu, Translate([&gart](uint64_t page) { return gart.translate(page); })) {}
  // A translation the test supplies (a GART that exists only once the driver has started, AmdPolarisEnginesTest).
  FakeAmdPolarisCp(FakeAmdPolarisGpu& gpu, Translate translate) : gpu_(gpu), translate_(std::move(translate)) {
    for (uint32_t index = reg::kCpMqdBaseAddr; index <= reg::kCpHqdEopDones; ++index) gpu_.bank_srbm(index);
  }

  bool stalled = false;
  bool drop_fences = false;
  bool ignore_scratch = false;
  bool check_mec_range = true;   // Topaz and Tonga do not program the MEC doorbell range (7.4.7 step 4): their tests clear it
  bool dequeue_stuck = false;    // a dequeue request leaves CP_HQD_ACTIVE set
  std::function<void(uint32_t ring_id)> on_end_of_pipe;

  struct Mapped {
    uint32_t doorbell, me, pipe, queue;
    uint64_t mqd, wptr;
  };
  uint64_t queue_mask() { std::lock_guard<std::mutex> g(m_); return queue_mask_; }
  // The compute scheduler (Kfd companion): the HIQ's SET_RESOURCES, its run lists, QUERY_STATUS and UNMAP_QUEUES queue selects.
  struct RunProcess {
    uint32_t pasid, queues, page_table, sh_mem_bases, sh_mem_config, ape1_base, ape1_limit;
  };
  struct RunList {
    uint32_t process_count;
    std::vector<RunProcess> processes;
    std::vector<uint32_t> doorbells;
  };
  uint64_t hws_mask() { std::lock_guard<std::mutex> g(m_); return hws_mask_; }
  uint32_t hws_vmids() { std::lock_guard<std::mutex> g(m_); return hws_vmids_; }
  uint32_t hws_set_resources() { std::lock_guard<std::mutex> g(m_); return hws_set_resources_; }
  std::vector<RunList> run_lists() { std::lock_guard<std::mutex> g(m_); return run_lists_; }
  uint32_t query_statuses() { std::lock_guard<std::mutex> g(m_); return query_statuses_; }
  std::vector<uint32_t> unmap_selects() { std::lock_guard<std::mutex> g(m_); return unmap_selects_; }
  uint32_t set_resources() { std::lock_guard<std::mutex> g(m_); return set_resources_; }
  std::vector<Mapped> mapped() {
    std::lock_guard<std::mutex> g(m_);
    std::vector<Mapped> out;
    for (const auto& [doorbell, q] : mapped_) out.push_back({doorbell, q.me, q.pipe, q.queue, q.mqd, q.wptr_poll});
    return out;
  }
  std::vector<uint32_t> unmapped() { std::lock_guard<std::mutex> g(m_); return unmapped_; }
  uint32_t unknown_packets() { std::lock_guard<std::mutex> g(m_); return unknown_; }
  uint32_t bad_mqds() { std::lock_guard<std::mutex> g(m_); return bad_mqds_; }
  uint32_t bad_addresses() { std::lock_guard<std::mutex> g(m_); return bad_addresses_; }
  uint32_t failed_waits() { std::lock_guard<std::mutex> g(m_); return failed_waits_; }
  uint32_t invalid_compute_ibs() { std::lock_guard<std::mutex> g(m_); return invalid_ibs_; }
  uint32_t ibs() { std::lock_guard<std::mutex> g(m_); return ibs_; }
  uint32_t dropped_doorbells() { std::lock_guard<std::mutex> g(m_); return dropped_; }
  std::vector<uint32_t> opcodes() { std::lock_guard<std::mutex> g(m_); return opcodes_; }
  std::vector<uint32_t> events() { std::lock_guard<std::mutex> g(m_); return events_; }
  struct RegisterWrite {
    uint32_t index, value, grbm;   // the value of GRBM_GFX_INDEX when the ring wrote the register
  };
  std::vector<RegisterWrite> register_log() { std::lock_guard<std::mutex> g(m_); return register_log_; }
  uint32_t dma_syncs() { std::lock_guard<std::mutex> g(m_); return dma_syncs_; }
  void clear_logs() {
    std::lock_guard<std::mutex> g(m_);
    events_.clear();
    register_log_.clear();
  }
  uint32_t context_register(uint32_t index) { std::lock_guard<std::mutex> g(m_); return context_[index]; }
  uint32_t context_writes() { std::lock_guard<std::mutex> g(m_); return context_writes_; }
  std::vector<uint32_t> set_base() { std::lock_guard<std::mutex> g(m_); return set_base_; }
  uint32_t runs(uint32_t doorbell) { std::lock_guard<std::mutex> g(m_); return runs_[doorbell]; }
  void clear_opcodes() { std::lock_guard<std::mutex> g(m_); opcodes_.clear(); }
  struct Dispatch {
    uint32_t x = 0, y = 0, z = 0, initiator = 0;
    std::map<uint32_t, uint32_t> sh;   // SET_SH_REG values in effect (register index -> value)
    std::vector<uint32_t> shader;      // from the program address to s_endpgm
  };
  std::vector<Dispatch> dispatches() { std::lock_guard<std::mutex> g(m_); return dispatches_; }

  // A doorbell write (10.7).
  void doorbell(uint32_t index, uint32_t value) {
    std::vector<uint32_t> eops;
    {
      std::lock_guard<std::mutex> g(m_);
      doorbell_locked(index, value, eops);
    }
    raise(eops);
  }
  // Topaz: a write of CP_RB0_WPTR.
  void graphics_register(uint32_t value) {
    std::vector<uint32_t> eops;
    {
      std::lock_guard<std::mutex> g(m_);
      run_graphics_locked(value, eops);
    }
    raise(eops);
  }

  // GPU memory through the GART.
  bool read_dword(uint64_t address, uint32_t* value) {
    uint8_t* p = pointer(address);
    if (!p || (address & 3)) return false;
    *value = __atomic_load_n(reinterpret_cast<uint32_t*>(p), __ATOMIC_ACQUIRE);
    return true;
  }
  bool write_dword(uint64_t address, uint32_t value) {
    uint8_t* p = pointer(address);
    if (!p || (address & 3)) return false;
    __atomic_store_n(reinterpret_cast<uint32_t*>(p), value, __ATOMIC_RELEASE);
    return true;
  }

 private:
  enum class Kind { Graphics, Compute, Kiq };
  struct Queue {
    uint32_t me = 0, pipe = 0, queue = 0;
    uint64_t base = 0;
    uint32_t dwords = 0;
    uint32_t rptr = 0;
    uint64_t rptr_report = 0, wptr_poll = 0, mqd = 0;
  };

  uint8_t* pointer(uint64_t address) {
    const Optional<uint64_t> page = translate_(address & ~uint64_t{4095});
    if (!page.has_value()) {
      ++bad_addresses_;
      return nullptr;
    }
    return hardware::driver::dma_pointer(page.value() + (address & 4095));
  }
  void raise(const std::vector<uint32_t>& eops) {
    for (const uint32_t ring : eops) {
      if (on_end_of_pipe) on_end_of_pipe(ring);
    }
  }

  static uint32_t srbm(uint32_t me, uint32_t pipe, uint32_t queue) { return pipe | me << 2 | queue << 8; }

  void doorbell_locked(uint32_t index, uint32_t value, std::vector<uint32_t>& eops) {
    if (stalled) return;
    if (index == reg::kDoorbellGfxRing0) {
      const uint32_t control = gpu_.peek(reg::kCpRbDoorbellControl);
      if ((control & (1u << 30)) && ((control >> 2) & 0x1FFFFF) == index) {
        run_graphics_locked(value, eops);
        return;
      }
    }
    // MEC queues.
    if ((gpu_.peek(reg::kCpPqStatus) & 2) == 0) {
      ++dropped_;
      return;
    }
    if (check_mec_range) {
      const uint32_t lower = gpu_.peek(reg::kCpMecDoorbellRangeLower) >> 2, upper = gpu_.peek(reg::kCpMecDoorbellRangeUpper) >> 2;
      if (index < lower || index > upper) {
        ++dropped_;
        return;
      }
    }
    const uint32_t mec_cntl = gpu_.peek(reg::kCpMecCntl);
    auto mec_running = [&](uint32_t me) { return me == 1 ? (mec_cntl & (1u << 30)) == 0 : (mec_cntl & (1u << 28)) == 0; };
    // A queue committed by registers.
    for (uint32_t me = 1; me <= 2; ++me) {
      for (uint32_t pipe = 0; pipe < 4; ++pipe) {
        for (uint32_t queue = 0; queue < 8; ++queue) {
          const uint32_t s = srbm(me, pipe, queue);
          if ((gpu_.peek_srbm(reg::kCpHqdActive, s) & 1) == 0) continue;
          const uint32_t control = gpu_.peek_srbm(reg::kCpHqdPqDoorbellControl, s);
          if ((control & (1u << 30)) == 0 || ((control >> 2) & 0x1FFFFF) != index) continue;
          if (!mec_running(me)) {
            ++dropped_;
            return;
          }
          Queue& q = committed_[s];
          q.me = me;
          q.pipe = pipe;
          q.queue = queue;
          q.base = uint64_t{gpu_.peek_srbm(reg::kCpHqdPqBase, s)} << 8 | uint64_t{gpu_.peek_srbm(reg::kCpHqdPqBaseHi, s)} << 40;
          q.dwords = 2u << (gpu_.peek_srbm(reg::kCpHqdPqControl, s) & 0x3F);
          q.rptr_report = uint64_t{gpu_.peek_srbm(reg::kCpHqdPqRptrReportAddrHi, s) & 0xFFFF} << 32 |
                          (gpu_.peek_srbm(reg::kCpHqdPqRptrReportAddr, s) & ~3u);
          // The read pointer lives in CP_HQD_PQ_RPTR (a commit or a deactivation sets it).
          q.rptr = gpu_.peek_srbm(reg::kCpHqdPqRptr, s) & (q.dwords - 1);
          ++runs_[index];
          run_queue_locked(q, value, Kind::Kiq, eops);
          gpu_.poke_srbm(reg::kCpHqdPqRptr, s, q.rptr);
          return;
        }
      }
    }
    const auto it = mapped_.find(index);
    if (it == mapped_.end() || !mec_running(it->second.me)) {
      ++dropped_;
      return;
    }
    ++runs_[index];
    run_queue_locked(it->second, value, Kind::Compute, eops);
  }

  void run_graphics_locked(uint32_t wptr_value, std::vector<uint32_t>& eops) {
    if (stalled) return;
    const uint32_t halts = (1u << 24) | (1u << 26) | (1u << 28);
    if (gpu_.peek(reg::kCpMeCntl) & halts) return;
    const uint64_t base = uint64_t{gpu_.peek(reg::kCpRb0Base)} << 8 | uint64_t{gpu_.peek(reg::kCpRb0BaseHi)} << 40;
    if (base == 0) return;
    ++runs_[reg::kDoorbellGfxRing0];
    const uint32_t dwords = 2u << (gpu_.peek(reg::kCpRb0Cntl) & 0x3F);
    uint32_t rptr = gpu_.peek(reg::kCpRb0Rptr) & (dwords - 1);
    const uint32_t wptr = wptr_value & (dwords - 1);
    auto fetch = [&]() {
      uint32_t word = 0;
      read_dword(base + uint64_t{rptr} * 4, &word);
      rptr = (rptr + 1) & (dwords - 1);
      return word;
    };
    while (rptr != wptr) {
      if (!execute(Kind::Graphics, 0, fetch, eops)) break;
    }
    gpu_.poke(reg::kCpRb0Rptr, rptr);
    const uint64_t slot = uint64_t{gpu_.peek(reg::kCpRb0RptrAddrHi) & 0xFF} << 32 | (gpu_.peek(reg::kCpRb0RptrAddr) & ~3u);
    write_dword(slot, rptr);
  }

  void run_queue_locked(Queue& q, uint32_t wptr_value, Kind kind, std::vector<uint32_t>& eops) {
    if (q.dwords == 0 || q.base == 0) return;
    const uint32_t wptr = wptr_value & (q.dwords - 1);
    const uint32_t ring_id = q.pipe | q.me << 2 | q.queue << 4;
    auto fetch = [&]() {
      uint32_t word = 0;
      read_dword(q.base + uint64_t{q.rptr} * 4, &word);
      q.rptr = (q.rptr + 1) & (q.dwords - 1);
      return word;
    };
    while (q.rptr != wptr) {
      if (!execute(kind, ring_id, fetch, eops)) break;
    }
    write_dword(q.rptr_report, q.rptr);
  }

  void map_queue_locked(const uint32_t* b, bool user = false) {
    const uint32_t doorbell = (b[1] >> 2) & 0xFFFFFF, queue = (b[1] >> 26) & 7, pipe = (b[1] >> 29) & 3, me = (b[1] >> 31) ? 2 : 1;
    Queue q;
    q.me = me;
    q.pipe = pipe;
    q.queue = queue;
    q.mqd = uint64_t{b[3]} << 32 | b[2];
    q.wptr_poll = uint64_t{b[5]} << 32 | b[4];
    // MQD words 128.. hold the registers CP_MQD_BASE_ADDR.. in order (10.5).
    auto word = [&](uint32_t index) {
      uint32_t value = 0;
      read_dword(q.mqd + uint64_t{128 + index - reg::kCpMqdBaseAddr} * 4, &value);
      return value;
    };
    uint32_t header = 0;
    read_dword(q.mqd, &header);
    const uint32_t base_lo = word(reg::kCpHqdPqBase), base_hi = word(reg::kCpHqdPqBaseHi), control = word(reg::kCpHqdPqControl);
    const uint32_t rptr_lo = word(reg::kCpHqdPqRptrReportAddr), rptr_hi = word(reg::kCpHqdPqRptrReportAddrHi);
    const uint32_t bell = word(reg::kCpHqdPqDoorbellControl);
    // Queue select 1 (the firmware chooses the slot, run lists) leaves the slot bits 0.
    if (header != 0xC0310800u || ((bell >> 2) & 0x1FFFFF) != doorbell || (bell & (1u << 30)) == 0 || ((b[0] >> 29) & 7) != 1) {
      ++bad_mqds_;
      return;
    }
    q.base = uint64_t{base_lo} << 8 | uint64_t{base_hi} << 40;
    q.dwords = 2u << (control & 0x3F);
    q.rptr_report = uint64_t{rptr_hi & 0xFFFF} << 32 | (rptr_lo & ~3u);
    mapped_[doorbell] = q;
    if (user) user_queues_.push_back(doorbell);
  }

  // One packet; false stops the ring.
  bool execute(Kind kind, uint32_t ring_id, const std::function<uint32_t()>& fetch, std::vector<uint32_t>& eops) {
    const uint32_t header = fetch();
    const uint32_t type = header >> 30;
    if (type == 2) return true;
    if (type != 3) {
      ++unknown_;
      return false;
    }
    if (header == 0xFFFF1000u) return true;   // the one-word NOP
    const uint32_t op = (header >> 8) & 0xFF, count = ((header >> 16) & 0x3FFF) + 1;
    std::vector<uint32_t> b(count);
    for (uint32_t& word : b) word = fetch();
    opcodes_.push_back(op);
    switch (op) {
      case 0x46:   // EVENT_WRITE
        events_.push_back(b[0] & 0x3F);
        return true;
      case 0x48:   // EVENT_WRITE_EOS
        if (count != 4) break;
        events_.push_back(b[0] & 0x3F);
        return true;
      case 0x50: {  // DMA_DATA: only the CP DMA wait (CP_SYNC, no bytes)
        if (count != 6 || (b[0] & (1u << 31)) == 0 || (b[5] & 0x1FFFFF) != 0) break;
        ++dma_syncs_;
        return true;
      }
      case 0x10:   // NOP
      case 0x28:   // CONTEXT_CONTROL
      case 0x4A:   // PREAMBLE_CNTL
      case 0x12:   // CLEAR_STATE
      case 0x8B:   // SWITCH_BUFFER
      case 0x43:   // SURFACE_SYNC
      case 0x58:   // ACQUIRE_MEM
      case 0x42:   // PFP_SYNC_ME
      case 0x22:   // COND_EXEC
        return true;
      case 0x11:   // SET_BASE
        set_base_ = b;
        return true;
      case 0x79:   // SET_UCONFIG_REG
      case 0x68: {  // SET_CONFIG_REG
        const uint32_t first = (op == 0x79 ? 0xC000u : 0x2000u) + (b[0] & 0xFFFF);
        for (uint32_t i = 1; i < count; ++i) write_register(first + i - 1, b[i]);
        return true;
      }
      case 0x15: {  // DISPATCH_DIRECT
        if (count != 4) break;
        Dispatch d;
        d.x = b[0];
        d.y = b[1];
        d.z = b[2];
        d.initiator = b[3];
        for (const auto& [index, value] : context_) {
          if (index >= 0x2C00 && index < 0x3000) d.sh[index] = value;
        }
        const uint64_t program = uint64_t{context_[0x2E0D]} << 40 | uint64_t{context_[0x2E0C]} << 8;   // COMPUTE_PGM_HI / _LO
        for (uint32_t i = 0; i < 256; ++i) {
          uint32_t word = 0;
          if (!read_dword(program + uint64_t{i} * 4, &word)) break;
          d.shader.push_back(word);
          if (word == 0xBF810000u) break;   // s_endpgm
        }
        dispatches_.push_back(d);
        return true;
      }
      case 0x69:   // SET_CONTEXT_REG
      case 0x76: {  // SET_SH_REG
        const uint32_t first = (op == 0x69 ? 0xA000u : 0x2C00u) + (b[0] & 0xFFFF);
        for (uint32_t i = 1; i < count; ++i) context_[first + i - 1] = b[i];
        context_writes_ += count - 1;
        return true;
      }
      case 0x37: {  // WRITE_DATA
        if (count < 4) break;
        const uint32_t dst = (b[0] >> 8) & 0xF;
        const bool no_increment = (b[0] >> 16) & 1;
        if (dst == 0) {
          for (uint32_t i = 3; i < count; ++i) write_register(b[1] + (no_increment ? 0 : i - 3), b[i]);
          return true;
        }
        if (dst == 5) {
          const uint64_t address = uint64_t{b[2]} << 32 | (b[1] & ~3u);
          for (uint32_t i = 3; i < count; ++i) write_dword(address + (no_increment ? 0 : uint64_t{i - 3} * 4), b[i]);
          return true;
        }
        break;
      }
      case 0x40: {  // COPY_DATA
        if (count != 5) break;
        const uint32_t src = b[0] & 0xF, dst = (b[0] >> 8) & 0xF;
        const bool count64 = (b[0] >> 16) & 1;
        if (src == 5 && dst == 4) {   // immediate to a (privileged) register
          write_register(b[3], b[1]);
          return true;
        }
        if ((src != 0 && src != 4) || (dst != 5 && dst != 2)) break;
        const uint64_t address = uint64_t{b[4]} << 32 | (b[3] & ~3u);
        write_dword(address, read_register(b[1]));
        if (count64) write_dword(address + 4, read_register(b[1] + 1));
        return true;
      }
      case 0x47: {  // EVENT_WRITE_EOP
        if (count != 5) break;
        fence(uint64_t{b[2] & 0xFFFF} << 32 | (b[1] & ~3u), b[2] >> 29, (b[2] >> 24) & 7, b[3], b[4], ring_id, eops);
        return true;
      }
      case 0x49: {  // RELEASE_MEM
        if (count != 6) break;
        fence(uint64_t{b[3] & 0xFFFF} << 32 | (b[2] & ~3u), b[1] >> 29, (b[1] >> 24) & 7, b[4], b[5], ring_id, eops);
        return true;
      }
      case 0x3F:   // INDIRECT_BUFFER
      case 0x33: {  // INDIRECT_BUFFER_CONST
        if (count != 3) break;
        const uint64_t address = uint64_t{b[1] & 0xFFFF} << 32 | (b[0] & ~3u);
        const uint32_t length = b[2] & 0xFFFFF, vmid = (b[2] >> 24) & 0xF;
        if (kind != Kind::Graphics && (b[2] & (1u << 23)) == 0) {
          ++invalid_ibs_;
          return true;
        }
        if (vmid != 0) break;
        ++ibs_;
        uint32_t position = 0;
        auto ib_fetch = [&]() {
          uint32_t word = 0;
          read_dword(address + uint64_t{position} * 4, &word);
          ++position;
          return word;
        };
        while (position < length) {
          if (!execute(kind, ring_id, ib_fetch, eops)) return false;
        }
        return true;
      }
      case 0x3C: {  // WAIT_REG_MEM
        if (count != 6) break;
        if ((b[0] >> 4) & 1) {
          uint32_t value = 0;
          read_dword(uint64_t{b[2]} << 32 | (b[1] & ~3u), &value);
          if (!compare(b[0] & 7, value & b[4], b[3])) ++failed_waits_;
        }
        return true;
      }
      case 0xA0:   // SET_RESOURCES: queue type 1 (the HIQ's, Kfd companion 2.1) is kept apart from the KIQ's
        if (kind != Kind::Kiq || count != 7) break;
        if ((b[0] >> 29) == 1) {
          hws_mask_ = uint64_t{b[2]} << 32 | b[1];
          hws_vmids_ = b[0] & 0xFFFF;
          ++hws_set_resources_;
          return true;
        }
        queue_mask_ = uint64_t{b[2]} << 32 | b[1];
        ++set_resources_;
        return true;
      case 0xA1: {  // MAP_PROCESS (only inside a run list)
        if (kind != Kind::Kiq || count != 15 || !in_run_list_) break;
        run_lists_.back().processes.push_back({b[0] & 0xFFFF, b[12] >> 22, b[1], b[3], b[4], b[5], b[6]});
        return true;
      }
      case 0xA4: {  // QUERY_STATUS: command 1 or 2 writes the 64-bit fence
        if (kind != Kind::Kiq || count != 6) break;
        const uint32_t command = b[0] >> 30;
        if (!drop_fences && (command == 1 || command == 2)) {
          const uint64_t address = uint64_t{b[3]} << 32 | b[2];
          write_dword(address, b[4]);
          write_dword(address + 4, b[5]);
        }
        ++query_statuses_;
        return true;
      }
      case 0xA5: {  // RUN_LIST: the IB of MAP_PROCESS / MAP_QUEUES packets
        if (kind != Kind::Kiq || count != 3 || (b[2] & (1u << 23)) == 0 || in_run_list_) break;
        const uint64_t address = uint64_t{b[1] & 0xFFFF} << 32 | (b[0] & ~3u);
        const uint32_t length = b[2] & 0xFFFFF;
        run_lists_.push_back(RunList{(b[2] >> 24) & 0xF, {}, {}});
        in_run_list_ = true;
        uint32_t position = 0;
        auto ib_fetch = [&]() {
          uint32_t word = 0;
          read_dword(address + uint64_t{position} * 4, &word);
          ++position;
          return word;
        };
        bool ok = true;
        while (ok && position < length) ok = execute(kind, ring_id, ib_fetch, eops);
        in_run_list_ = false;
        return ok;
      }
      case 0xA2:   // MAP_QUEUES
        if (kind != Kind::Kiq || count != 6) break;
        if (in_run_list_) run_lists_.back().doorbells.push_back((b[1] >> 2) & 0x1FFFFF);
        map_queue_locked(b.data(), in_run_list_);
        return true;
      case 0xA3: {  // UNMAP_QUEUES
        if (kind != Kind::Kiq || count != 5) break;
        unmap_selects_.push_back((b[0] >> 4) & 3);
        if (((b[0] >> 4) & 3) != 0) {   // all queues, or a PASID's: the run list's user queues
          for (const uint32_t bell : user_queues_) mapped_.erase(bell);
          user_queues_.clear();
          return true;
        }
        const uint32_t doorbell = (b[1] >> 2) & 0xFFFFFF;
        unmapped_.push_back(doorbell);
        mapped_.erase(doorbell);
        return true;
      }
      default:
        break;
    }
    ++unknown_;
    return false;
  }

  static bool compare(uint32_t function, uint32_t value, uint32_t reference) {
    switch (function) {
      case 0: return true;
      case 1: return value < reference;
      case 2: return value <= reference;
      case 3: return value == reference;
      case 4: return value != reference;
      case 5: return value >= reference;
      case 6: return value > reference;
    }
    return false;
  }

  void write_register(uint32_t index, uint32_t value) {
    if (ignore_scratch && index == reg::kScratchReg0) return;
    register_log_.push_back({index, value, gpu_.peek(reg::kGrbmGfxIndex)});
    gpu_.poke(index, value);
  }
  // Through the model's read path, so GRBM-banked registers answer for the SE that GRBM_GFX_INDEX selects.
  uint32_t read_register(uint32_t index) { return static_cast<uint32_t>(gpu_.read(uint64_t{index} * 4, 4)); }

  void fence(uint64_t address, uint32_t data_sel, uint32_t int_sel, uint32_t lo, uint32_t hi, uint32_t ring_id, std::vector<uint32_t>& eops) {
    if (!drop_fences) {
      if (data_sel == 1 || data_sel == 2) write_dword(address, lo);
      if (data_sel == 2) write_dword(address + 4, hi);
    }
    if (int_sel == 2) eops.push_back(ring_id);
  }

  FakeAmdPolarisGpu& gpu_;
  Translate translate_;
  std::mutex m_;
  std::map<uint32_t, Queue> committed_, mapped_;
  std::map<uint32_t, uint32_t> context_, runs_;
  std::vector<Dispatch> dispatches_;
  std::vector<uint32_t> opcodes_, unmapped_, set_base_, events_;
  std::vector<RegisterWrite> register_log_;
  uint32_t dma_syncs_ = 0;
  uint64_t hws_mask_ = 0;
  uint32_t hws_vmids_ = 0, hws_set_resources_ = 0, query_statuses_ = 0;
  std::vector<RunList> run_lists_;
  std::vector<uint32_t> unmap_selects_, user_queues_;
  bool in_run_list_ = false;
  uint64_t queue_mask_ = 0;
  uint32_t set_resources_ = 0, unknown_ = 0, bad_mqds_ = 0, bad_addresses_ = 0, failed_waits_ = 0, invalid_ibs_ = 0, ibs_ = 0, dropped_ = 0;
  uint32_t context_writes_ = 0;
};

// The doorbell BAR for the CP: every write goes to the CP model (and is logged).
class FakeAmdPolarisCpDoorbells final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeAmdPolarisCpDoorbells(FakeAmdPolarisCp& cp) : cp_(cp) {}
  uint64_t read(uint64_t offset, uint8_t) override {
    std::lock_guard<std::mutex> g(m_);
    return offset / 4 < 1024 ? slots_[offset / 4] : 0;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    const uint32_t slot = static_cast<uint32_t>(offset / 4);
    {
      std::lock_guard<std::mutex> g(m_);
      if (bytes != 4 || (offset & 3) || slot >= 1024) {
        ++violations_;
        return;
      }
      slots_[slot] = static_cast<uint32_t>(value);
      writes_.push_back({slot, static_cast<uint32_t>(value)});
    }
    cp_.doorbell(slot, static_cast<uint32_t>(value));
  }
  uint64_t length() const override { return 4096; }
  std::vector<std::pair<uint32_t, uint32_t>> writes() { std::lock_guard<std::mutex> g(m_); return writes_; }
  uint32_t violations() { std::lock_guard<std::mutex> g(m_); return violations_; }

 private:
  FakeAmdPolarisCp& cp_;
  std::mutex m_;
  uint32_t slots_[1024] = {};
  uint32_t violations_ = 0;
  std::vector<std::pair<uint32_t, uint32_t>> writes_;
};

// The register BAR seen by the driver: FakeAmdPolarisGpu, with a write of CP_RB0_WPTR running the graphics ring (Topaz) or, with
// RB_RPTR_WR_ENA, setting the read pointer, and a write
// of a dequeue request to CP_HQD_DEQUEUE_REQUEST taking the selected queue inactive (10.5) unless `dequeue_stuck`.
class FakeAmdPolarisCpBar final : public hardware::driver::IRegisterSpace {
 public:
  FakeAmdPolarisCpBar(FakeAmdPolarisGpu& gpu, FakeAmdPolarisCp& cp) : gpu_(gpu), cp_(cp) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return gpu_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    gpu_.write(offset, bytes, value);
    // 7.4.7 step 3: with CP_RB0_CNTL.RB_RPTR_WR_ENA set, a write of CP_RB0_WPTR sets the read pointer too (the ring starts empty).
    if (offset / 4 == reg::kCpRb0Wptr && (gpu_.peek(reg::kCpRb0Cntl) & reg::kCpRb0Cntl_RbRptrWrEna.mask())) {
      gpu_.poke(reg::kCpRb0Rptr, static_cast<uint32_t>(value));
      return;
    }
    if (offset / 4 == reg::kCpRb0Wptr) cp_.graphics_register(static_cast<uint32_t>(value));
    if (offset / 4 == reg::kCpHqdDequeueRequest && value != 0 && !cp_.dequeue_stuck) {
      gpu_.poke_srbm(reg::kCpHqdActive, gpu_.peek(reg::kSrbmGfxCntl), 0);
    }
  }
  uint64_t length() const override { return gpu_.length(); }

 private:
  FakeAmdPolarisGpu& gpu_;
  FakeAmdPolarisCp& cp_;
};

}  // namespace fakepolaris
