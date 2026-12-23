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

// A board with one VIP NPU core for the device tests (VipNpu.md sections 3, 7, 9, 10, 14, 15): the GC board of tests/FakeVivGcBoard.hpp
// (host interface registers, the front end fetching through the core's MMU, the interrupt line, the SoC clocks) with the NN and TP engine
// models of tests/FakeVivVipEngine.hpp behind the front end. Every write of PS_NN_INST_ADDR or PS_TP_INST_ADDR the FE executes starts the
// job on the model, which reads the descriptor and every buffer through the core's MMU (the GC unit's address space).
//
// Assumptions of this board (beyond those of FakeVivGcBoard, FakeVivGcFe and the engine models):
//   B1. A job ends before the FE gets past the commands that follow its start (the models run in the same step); the events the FE raised
//       in that step are delivered after the jobs (the GC board's hold_events, released by this board). HI_IDLE_STATE shows the NN and TP
//       bits busy for `busy_steps` steps after a job (0: never), which is how the device's wait for the idle bits is exercised.
//   B2. A job that touches an address the MMU does not translate stops the core: MMUv2_STATUS (MMUv2_SEC_STATUS on secure cores) gets
//       code 2 (page not present) for unit 0, the exception address register the first such address, the FE stops (the GC board's `hang`)
//       and the step's events are dropped; HI_INTR_ACKNOWLEDGE bit 30 is raised. The GC unit's recovery resets the core.
//   B3. `axi_error_next` makes the next step that runs a job also report an AXI write error (HI_AXI_STATUS = DET_WR_ERR | id 3, bit 31).
//   B4. The models need what a descriptor does not carry (the v7 kernel order flags, the coefficient size): the board finds the job's
//       VivVipOperation as the owner tag of the buffer holding the NN descriptor (VivVipDevice::owner_of; the NPU adapter tags its buffers
//       so). Jobs in a buffer with another owner (the flop reset's, or none) are counted in `unmodelled` and not executed.
//
// Thread-safety: steps are serialized by the board's mutex, and every wait of the driver comes through `time`, so the GC board's FE model
// is only touched there. The switches are for single-threaded tests.
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeVivGcBoard.hpp"
#include "FakeVivVipEngine.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDevice.hpp"

namespace drivertest {

class FakeVivVipBoard {
 public:
  // The A311D (0x8000/0x7120, C6: NN v7, 8 NN cores) and the i.MX 8M Plus (0x8000/0x8002, NN v8, 6 NN cores), as their identity registers
  // read; and a GC2000, a GPU.
  static FakeVivGcBoard::Chip a311d() {
    FakeVivGcBoard::Chip chip;
    chip.model = 0x8000;
    chip.revision = 0x7120;
    chip.product = 0x45080009;
    chip.customer = 0x88;
    chip.eco = 0;
    return chip;
  }
  static FakeVivGcBoard::Chip imx8mp() {
    FakeVivGcBoard::Chip chip;
    chip.model = 0x8000;
    chip.revision = 0x8002;
    chip.product = 0x5080009;
    chip.customer = 0x9F;
    chip.eco = 0x6000000;
    return chip;
  }
  static FakeVivGcBoard::Chip gc2000() { return {}; }

  class Time final : public hardware::driver::ITimeSource {
   public:
    explicit Time(FakeVivVipBoard& board) : board_(board) {}
    uint64_t now_us() const override { return board_.gc.clock.now_us(); }
    void delay_us(uint64_t us) override { board_.step(us); }

   private:
    FakeVivVipBoard& board_;
  };

  FakeVivGcBoard gc;
  Time time{*this};
  UniquePointer<hardware::viv_gc::VivGcPower> power;
  hardware::viv_vip::VivVipDevice* device = nullptr;   // for the owner tags (B4); gc.gpu follows it
  hardware::viv_vip::VivVipChip chip;
  vivvipmodel::DeviceMemory memory;

  // Switches (single-threaded tests).
  uint32_t busy_steps = 0;
  bool axi_error_next = false;
  std::function<void()> after_step;   // called at the end of every step, outside the board's lock (a driver call "while a job runs")

  // What happened.
  uint32_t nn_jobs = 0, tp_jobs = 0, unmodelled = 0, faults = 0, busy_reads = 0;
  std::vector<uint32_t> nn_descriptors, tp_descriptors;   // every job start's descriptor address, in order
  std::vector<std::string> model_errors;
  uint64_t last_fault_address = 0;

  explicit FakeVivVipBoard(const FakeVivGcBoard::Chip& c) : gc(c) {
    using namespace hardware;
    gc.hold_events = true;
    power = UniquePointer<viv_gc::VivGcPower>::make(gc.arena, &gc.resources, gc.device, time);
    if (viv_vip::describe_chip(c.model, c.revision, c.product, c.eco, c.customer, &chip) != viv_vip::ChipStatus::Npu) chip = {};
    memory.map = [this](uint64_t address, uint64_t size, uint64_t* miss) { return map(address, size, miss); };
  }

  hardware::viv_vip::VivVipDeviceConfig device_config(bool interrupts = true) {
    hardware::viv_vip::VivVipDeviceConfig c;
    c.gpu = gc.config(interrupts);
    c.gpu.time = &time;
    c.gpu.power = power.get();
    return c;
  }
  void attach(hardware::viv_vip::VivVipDevice& d) {
    device = &d;
    gc.gpu = &d.gpu();
  }

  // One step: the GC board's (the FE runs), then the jobs its FE started, then the events.
  void step(uint64_t us) {
    uint32_t raise = 0;
    bool deliver = true;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      gc.clock.delay_us(us);
      gc.tick();
      bool ran = false, fault = false;
      const size_t end = gc.fe.writes.size();
      if (scanned_ > end) scanned_ = end;   // (the FE model started over)
      for (; scanned_ < end && !fault; ++scanned_) {
        const auto [state, value] = gc.fe.writes[scanned_];
        if (state != hardware::viv_vip::reg::kPsNnInstAddr && state != hardware::viv_vip::reg::kPsTpInstAddr) continue;
        ran = true;
        fault = !run_job(state == hardware::viv_vip::reg::kPsNnInstAddr, value & ~0x3Fu);
      }
      if (ran && busy_steps) busy_left_ = busy_steps;
      if (!busy_steps) busy_left_ = 0;
      if (busy_left_) {
        --busy_left_;
        ++busy_reads;
      }
      const uint32_t engines = hardware::viv_vip::kIdleNn | hardware::viv_vip::kIdleTp;
      const uint32_t idle = busy_left_ ? (gc.idle_state & ~engines) : (gc.idle_state | engines);
      if (gc.idle_state != idle) gc.idle_state = idle;   // (test, then set: the threaded tests never change it)
      if (fault) {
        using namespace hardware::viv_gc;
        const bool secure = gc.gpu && gc.gpu->identity().security == SecurityMode::KernelSecure;
        gc.gc.poke(secure ? reg::kMmuv2SecStatus : reg::kMmuv2Status, 2);
        gc.gc.poke(secure ? reg::kMmuv2SecExceptionAddr : reg::kMmuv2ExceptionAddr.at(0), static_cast<uint32_t>(last_fault_address));
        gc.hang = true;
        gc.held.clear();
        scanned_ = gc.fe.writes.size();   // (the FE stopped at the job)
        raise = 1u << 30;
        deliver = false;
        ++faults;
      } else if (ran && axi_error_next) {
        axi_error_next = false;
        gc.gc.poke(hardware::viv_gc::reg::kHiAxiStatus, (1u << 8) | 3u);
        raise = 1u << 31;
      }
    }
    // (Outside the lock: the line runs the driver's interrupt routine.)
    if (deliver) gc.deliver_held();
    gc.raise(raise);
    if (after_step) after_step();
  }

 private:
  // (under mutex_) The CPU pointer of a GPU range through the core's MMU, or null with the first unmapped address.
  uint8_t* map(uint64_t address, uint64_t size, uint64_t* miss) {
    *miss = address;
    if (!gc.gpu || !gc.gpu->address_space() || address > 0xFFFFFFFFull || size > 0x100000000ull - address) return nullptr;
    const hardware::viv_gc::VivGcAddressSpace& space = *gc.gpu->address_space();
    const Optional<uint64_t> first = space.translate(static_cast<uint32_t>(address));
    if (!first) return nullptr;
    // Page by page: the range must be mapped and physically contiguous (every buffer of the device is one allocation).
    for (uint64_t page = (address & ~0xFFFull) + 0x1000; page < address + size; page += 0x1000) {
      const Optional<uint64_t> at = space.translate(static_cast<uint32_t>(page));
      if (!at || *at != *first + (page - address)) {
        *miss = page;
        return nullptr;
      }
    }
    if (!gc.arena.device_range_ok(*first, size)) return nullptr;
    return reinterpret_cast<uint8_t*>(hardware::driver::dma_pointer(*first));
  }

  // (under mutex_) Runs one job; false when it faulted (B2).
  bool run_job(bool nn, uint32_t descriptor) {
    using namespace hardware::viv_vip;
    (nn ? nn_descriptors : tp_descriptors).push_back(descriptor);
    memory.failed = false;
    const uint32_t words = nn ? (chip.nn_descriptor_bytes ? chip.nn_descriptor_bytes / 4 : kNnDescriptorMinWords) : kTpDescriptorWords;
    if (!memory.range(descriptor, words * 4ull)) {
      last_fault_address = memory.miss;
      return false;
    }
    const uint8_t* p = memory.at(descriptor);
    std::vector<uint32_t> fetched(words);
    for (uint32_t i = 0; i < words; ++i)
      fetched[i] = p[4 * i] | (p[4 * i + 1] << 8) | (p[4 * i + 2] << 16) | (static_cast<uint32_t>(p[4 * i + 3]) << 24);
    const void* owner = device ? device->owner_of(descriptor) : nullptr;
    if (!owner || owner == device->flop_owner()) {
      ++unmodelled;
      return true;
    }
    const VivVipOperation& op = *static_cast<const VivVipOperation*>(owner);
    bool ok = false;
    std::string error;
    if (nn) {
      vivvipmodel::NnCore core;
      core.nn_version = chip.nn_version;
      core.nn_cores = chip.nn_cores;
      core.max_zrl_bits = chip.zrl_bits;
      core.offset_bits = chip.offset_bits;
      core.coefficient_bytes = static_cast<uint32_t>(op.layout().coefficient_bytes);
      core.pointwise = op.job().pointwise;
      core.depthwise_v7 = op.job().depthwise;
      ok = core.run(fetched.data(), words, memory);
      error = core.error;
      ++nn_jobs;
    } else {
      vivvipmodel::TpCore core;
      core.bf16_layout = chip.tp_bfloat16;
      ok = core.run(fetched.data(), words, memory);
      error = core.error;
      ++tp_jobs;
    }
    if (!ok && memory.failed) {
      last_fault_address = memory.miss;
      return false;
    }
    if (!ok) model_errors.push_back(std::string(nn ? "NN: " : "TP: ") + error);
    return true;
  }

  std::mutex mutex_;
  size_t scanned_ = 0;
  uint32_t busy_left_ = 0;
};

}  // namespace drivertest
