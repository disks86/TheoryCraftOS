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

// A board with one Vivante GC core for the device tests (GCSeries.md sections 7, 9, 10, 14, 15): the host interface as a register model, the
// front end as tests/FakeVivGcFe.hpp fetching through the core's MMU, the interrupt line, and the SoC clocks through FakeResourceControl.
//
// The core runs whenever the driver waits: the board's ITimeSource steps the FE model on every delay_us (a start written to
// FE_COMMAND_CONTROL, or the next pass over the idle WAIT), reports the events it raised in HI_INTR_ACKNOWLEDGE (read-clears) and raises the
// line. FE_DMA_ADDRESS follows the FE. A soft reset (HI_CLOCK_CONTROL.SOFT_RESET, or MMUv2_AHB_CONTROL.RESET on kernel-secure cores) stops the
// FE and turns the MMU off. Gating the "core" clock kills the register window (all-ones) and the FE; enabling it again brings the registers
// back to their reset values (all state lost, section 15).
//
// Assumptions of this board (beyond those of FakeVivGcFe):
//   - FE translation: MMUv1 cores always translate through the address space (linear window and table); MMUv2 cores translate once
//     MMUv2_CONTROL (or MMUv2_SEC_CONTROL) is enabled, and fetch physical addresses before. The translated range is physically contiguous
//     for the length of one command (true for the command area).
//   - The FE ignores bits 2:0 of the start address (section 19's hardware test): Linux's sync-point restart at FE_DMA_ADDRESS + 2 continues
//     at the WAIT after the END, and FE_DMA_ADDRESS after an END holds the address that follows it.
//   - HI_IDLE_STATE reports the FE busy while a start has not been executed yet, so that the driver's idle waits let the FE run.
//   - FE20 (GC355 VG cores, section 13): a write to 0x504 starts the VG front end at the address in 0x500 for that many 8-byte commands.
//     STATE values are recorded like LOAD_STATE writes (the pipe field is not modelled), FETCH continues elsewhere, CALL/RETURN nest, and
//     END stops the FE and raises its interrupt id after the run's GL_EVENT writes (the PE event before the FE stop). Running past the fetch
//     count, an unknown opcode or a fetch fault is a violation and stops the FE without an interrupt.
//   - Switches: `hang` (the FE stops executing), `hang_marker` (the FE hangs after it wrote that value to the marker state), `hold_events`
//     (events are kept back and delivered by deliver_held(), in one interrupt word), `event_delay_us` (events reach the interrupt word that
//     long after the FE raised them).
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeVivGcFe.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeVivGcBoard {
 public:
  static constexpr uint32_t kLine = 40;
  static constexpr uint32_t kMarkerState = 0x0C00;   // PA_VIEWPORT_SCALE_X: a harmless state the tests' streams write
  static constexpr uint32_t kIdleBoth = (1u << 16) | (1u << 17);
  static constexpr uint32_t kGlEvent = 0x3804;

  struct Chip {
    uint32_t model = 0x2000, revision = 0x5108;
    uint32_t product = 0, eco = 0, customer = 0;
    uint32_t features = (1u << 2);                 // PIPE_3D
    uint32_t minor[6] = {};                        // HI_CHIP_MINOR_FEATURE_0..5
  };

  // The ITimeSource the driver gets: every wait steps the core.
  class Time final : public hardware::driver::ITimeSource {
   public:
    explicit Time(FakeVivGcBoard& board) : board_(board) {}
    uint64_t now_us() const override { return board_.clock.now_us(); }
    void delay_us(uint64_t us) override {
      board_.clock.delay_us(us);
      board_.tick();
    }

   private:
    FakeVivGcBoard& board_;
  };

  EventLog log;
  FakeDriverTime clock{&log};
  Time time{*this};
  DmaArena arena;
  RegisterModel gc{"gc", 0x4000};
  FakeInterruptLines lines;
  FakeResourceControl resources{log};
  hardware::driver::PlatformDevice device = FakePlatformBus::make("gpu@130000", "vivante,gc");
  UniquePointer<hardware::viv_gc::VivGcPower> power;
  FakeVivGcFe fe;
  Chip chip;
  hardware::viv_gc::VivGcGpu* gpu = nullptr;   // for the MMU translation

  // Switches.
  bool hang = false;
  uint32_t hang_marker = 0;          // 0: off
  bool hold_events = false;
  uint64_t event_delay_us = 0;
  uint32_t idle_state = 0x7FFFFFFF;  // HI_IDLE_STATE (bit 0, FE, reads busy while a start is pending)

  // What happened.
  uint32_t resets = 0, starts = 0, power_cuts = 0;
  uint32_t fe20_starts = 0;
  std::vector<std::pair<uint32_t, uint32_t>> fe20_runs;   // (address, count) of every FE20 start executed
  std::vector<uint32_t> held;        // event ids kept back

  explicit FakeVivGcBoard(const Chip& c, uint64_t core_rate = 100'000'000) : chip(c) {
    using namespace hardware::viv_gc;
    FakePlatformBus::add_range(device, "", 0x130000, 0x4000);
    FakePlatformBus::add_interrupt(device, "", kLine);
    for (const char* clock_name : {"reg", "bus", "core", "shader"})
      FakePlatformBus::add_reference(device, hardware::driver::PlatformReferenceKind::Clock, clock_name, 3);
    resources.set_rate(device, "core", core_rate);
    resources.set_rate(device, "shader", core_rate);
    resources.observer = [this](const char* call, const hardware::driver::PlatformDevice& which, const std::string& resource) {
      if (resource != "core" || !which.name.equals(device.name.c_str())) return;   // (another core on the same resource control)
      if (std::string(call) == "clock_disable") {
        gc.set_dead(true);
        std::lock_guard<std::mutex> guard(mutex_);
        state_ = State::Off;
        ++power_cuts;
      } else if (std::string(call) == "clock_enable") {
        gc.set_dead(false);
        gc.reset();
        std::lock_guard<std::mutex> guard(mutex_);
        state_ = State::Stopped;
      }
    };
    power = UniquePointer<VivGcPower>::make(arena, &resources, device, time);
    define_registers();
    fe.memory = [this](uint32_t address, uint32_t words) -> const uint32_t* { return fetch(address, words); };
  }

  hardware::viv_gc::VivGcGpuConfig config(bool interrupts = true) {
    hardware::viv_gc::VivGcGpuConfig c;
    c.allocator = &arena;
    c.time = &time;
    c.registers = &gc;
    c.power = power.get();
    c.interrupts = &lines;
    c.has_interrupt = true;
    c.interrupt = kLine;
    lines.refuse_attach = !interrupts;
    return c;
  }

  // A stream: LOAD_STATE marker = value, DRAW_PRIMITIVES (4 + 4 words).
  static std::vector<uint32_t> stream(uint32_t value) {
    std::vector<uint32_t> words(8, 0);
    hardware::viv_gc::VivGcCommandWriter writer(ArrayView<uint32_t>(words.data(), words.size()));
    writer.load_state(kMarkerState, value);
    writer.draw_primitives(hardware::viv_gc::cmd::Primitive::Triangles, 0, 1);
    words.resize(writer.position());
    return words;
  }
  // The values the FE wrote to the marker state, in order.
  std::vector<uint32_t> markers() {
    std::lock_guard<std::mutex> guard(mutex_);
    return fe.writes_to(kMarkerState);
  }
  std::vector<std::string> violations() {
    std::lock_guard<std::mutex> guard(mutex_);
    return fe.violations;
  }
  bool fe_wrote(uint32_t state) {
    std::lock_guard<std::mutex> guard(mutex_);
    return !fe.writes_to(state).empty();
  }
  // Delivers the held events in one interrupt word (in the given order of ids, which the word cannot express anyway).
  void deliver_held() {
    uint32_t bits = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      for (uint32_t id : held) bits |= 1u << id;
      held.clear();
    }
    raise(bits);
  }
  // Raises an interrupt word as the core would.
  void raise(uint32_t bits) {
    if (bits == 0) return;
    gc.poke_bits(hardware::viv_gc::reg::kHiIntrAcknowledge, bits);
    if (lines.attached(kLine)) lines.raise(kLine);
  }

  // One step of the core (called on every driver wait).
  void tick() {
    uint32_t bits = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      const uint64_t now = clock.now_us();
      for (auto it = delayed_.begin(); it != delayed_.end();) {
        if (it->first <= now) {
          bits |= 1u << it->second;
          it = delayed_.erase(it);
        } else {
          ++it;
        }
      }
      if (!hang && state_ != State::Off && fe20_pending_) {
        fe20_pending_ = false;
        ++fe20_starts;
        fe20_runs.push_back({fe20_address_, fe20_count_});
        const size_t writes_before = fe.writes.size();
        const int interrupt = run_fe20(fe20_address_, fe20_count_);
        state_ = State::Stopped;
        gc.poke(hardware::viv_gc::reg::kFeDmaAddress, fe20_end_address_ + 8);
        bool hung = false;
        for (size_t i = writes_before; i < fe.writes.size() && !hung; ++i) {
          if (hang_marker && fe.writes[i].first == kMarkerState && fe.writes[i].second == hang_marker) {
            hang = hung = true;
          } else if (fe.writes[i].first == kGlEvent) {
            note_event(fe.writes[i].second & 0x1F, now, bits);
          }
        }
        if (!hung && interrupt >= 0) note_event(static_cast<uint32_t>(interrupt), now, bits);
      } else if (!hang && state_ != State::Off) {
        FakeVivGcFe::Stop stop = FakeVivGcFe::Stop::Fault;
        bool ran = false;
        const size_t writes_before = fe.writes.size();
        if (start_pending_) {
          start_pending_ = false;
          ++starts;
          stop = fe.start(start_address_ & ~7u, start_prefetch_);   // (the FE ignores address bits 2:0: the sync-point restart)
          ran = true;
        } else if (state_ == State::Idle) {
          stop = fe.resume();
          ran = true;
        }
        if (ran) {
          state_ = stop == FakeVivGcFe::Stop::Idle ? State::Idle : State::Stopped;
          gc.poke(hardware::viv_gc::reg::kFeDmaAddress, stop == FakeVivGcFe::Stop::Idle ? fe.idle_wait : fe.end_address + 8);
          // The events of this run are its GL_EVENT writes, up to the hang marker if the run wrote it (the FE stops there).
          for (size_t i = writes_before; i < fe.writes.size(); ++i) {
            if (hang_marker && fe.writes[i].first == kMarkerState && fe.writes[i].second == hang_marker) {
              hang = true;
              break;
            }
            if (fe.writes[i].first != kGlEvent) continue;
            note_event(fe.writes[i].second & 0x1F, now, bits);
          }
        }
      }
    }
    raise(bits);   // (outside the lock: the line runs the driver's routine)
  }

 private:
  enum class State { Off, Stopped, Idle };

  // (under mutex_) An event the core raised: held back, delayed or into this tick's interrupt word.
  void note_event(uint32_t id, uint64_t now, uint32_t& bits) {
    if (hold_events) {
      held.push_back(id);
    } else if (event_delay_us) {
      delayed_.push_back({now + event_delay_us, id});
    } else {
      bits |= 1u << id;
    }
  }

  // (under mutex_) FE20: the END's interrupt id, or -1 when the run stopped without one (a violation).
  int run_fe20(uint32_t address, uint32_t count) {
    struct Frame {
      uint32_t address, count;
    };
    std::vector<Frame> calls;
    auto violation = [&](const char* what) {
      fe.violations.push_back(std::string("fe20: ") + what + " at " + std::to_string(address));
      return -1;
    };
    for (uint32_t steps = 0; steps < 100000; ++steps) {
      if (count == 0) return violation("ran past its fetch count");
      if ((address & 7) != 0) return violation("misaligned command");
      const uint32_t* command = fetch(address, 2);
      if (!command) return violation("fetch fault");
      const uint32_t header = command[0];
      switch (header >> 28) {
        case 0x0:
          fe20_end_address_ = address;
          return static_cast<int>(header & 0x1F);
        case 0x3: {
          const uint32_t values = (header >> 16) & 0xFFF, first = (header & 0xFFF) * 4;
          const uint32_t words = (values + 2) & ~1u;
          if (values == 0) return violation("STATE without values");
          if (words / 2 > count) return violation("STATE past the fetch count");
          const uint32_t* all = fetch(address, words);
          if (!all) return violation("fetch fault");
          for (uint32_t i = 0; i < values; ++i) fe.writes.push_back({first + 4 * i, all[1 + i]});
          address += words * 4;
          count -= words / 2;
          continue;
        }
        case 0x5:
          address = command[1];
          count = header & 0x1FFFFF;
          continue;
        case 0x6:
          calls.push_back({address + 8, count - 1});
          address = command[1];
          count = header & 0x1FFFFF;
          continue;
        case 0x7:
          if (calls.empty()) return violation("RETURN without CALL");
          address = calls.back().address;
          count = calls.back().count;
          calls.pop_back();
          continue;
        default:
          return violation("unknown opcode");
      }
    }
    return violation("endless stream");
  }

  void define_registers() {
    using namespace hardware::viv_gc;
    gc.define(reg::kHiChipModel).reset_value(chip.model);
    gc.define(reg::kHiChipRev).reset_value(chip.revision);
    gc.define(reg::kHiChipProductId).reset_value(chip.product);
    gc.define(reg::kHiChipEcoId).reset_value(chip.eco);
    gc.define(reg::kHiChipCustomerId).reset_value(chip.customer);
    gc.define(reg::kHiChipFeature).reset_value(chip.features);
    const uint32_t minor_regs[6] = {reg::kHiChipMinorFeature0, reg::kHiChipMinorFeature1, reg::kHiChipMinorFeature2,
                                    reg::kHiChipMinorFeature3, reg::kHiChipMinorFeature4, reg::kHiChipMinorFeature5};
    for (uint32_t i = 0; i < 6; ++i) gc.define(minor_regs[i]).reset_value(chip.minor[i]);
    gc.define(reg::kHiClockControl).read_only(kIdleBoth).reset_value(kIdleBoth).on_write([this](uint64_t value) {
      if (value & reg::kHiClockControl_SoftReset.mask()) reset_core();
    });
    gc.define(reg::kMmuv2AhbControl).on_write([this](uint64_t value) {
      if (value & reg::kMmuv2AhbControl_Reset.mask()) reset_core();
    });
    gc.define(reg::kHiIdleState).read_only().on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      return (start_pending_ || fe20_pending_) ? (idle_state & ~1u) : idle_state;
    });
    gc.define(reg::kHiIntrAcknowledge).clear_on_read();
    define_fe20();
    gc.define(reg::kFeCommandControl).on_write([this](uint64_t value) {
      if ((value & (1u << 16)) == 0) return;
      const uint32_t address = static_cast<uint32_t>(gc.peek(reg::kFeCommandAddress));
      std::lock_guard<std::mutex> guard(mutex_);
      start_pending_ = true;
      start_address_ = address;
      start_prefetch_ = static_cast<uint32_t>(value & 0xFFFF);
    });
  }

  void define_fe20() {
    gc.define(0x504).on_write([this](uint64_t value) {
      const uint32_t address = static_cast<uint32_t>(gc.peek(0x500));
      std::lock_guard<std::mutex> guard(mutex_);
      fe20_pending_ = true;
      fe20_address_ = address;
      fe20_count_ = static_cast<uint32_t>(value);
    });
  }

  void reset_core() {
    using namespace hardware::viv_gc;
    gc.poke(reg::kMmuv2Control, 0);
    gc.poke(reg::kMmuv2SecControl, 0);
    gc.poke(reg::kHiIntrAcknowledge, 0);
    std::lock_guard<std::mutex> guard(mutex_);
    ++resets;
    state_ = State::Stopped;
    start_pending_ = false;
    fe20_pending_ = false;
    hang = false;
    held.clear();
    delayed_.clear();
  }

  // (called by the FE model, under mutex_)
  const uint32_t* fetch(uint32_t address, uint32_t words) {
    using namespace hardware::viv_gc;
    uint64_t physical = address;
    const bool v1 = gpu && gpu->identity().mmu == MmuVersion::V1;
    const bool mmu_on = v1 || (gc.peek(reg::kMmuv2Control) & 1) || (gc.peek(reg::kMmuv2SecControl) & 1);
    if (mmu_on) {
      if (!gpu || !gpu->address_space()) return nullptr;
      const Optional<uint64_t> translated = gpu->address_space()->translate(address);
      if (!translated) return nullptr;
      physical = *translated;
    }
    if (!arena.device_range_ok(physical, uint64_t{words} * 4)) return nullptr;
    return reinterpret_cast<const uint32_t*>(hardware::driver::dma_pointer(physical));
  }

  std::mutex mutex_;
  State state_ = State::Off;
  bool start_pending_ = false;
  uint32_t start_address_ = 0, start_prefetch_ = 0;
  bool fe20_pending_ = false;
  uint32_t fe20_address_ = 0, fe20_count_ = 0, fe20_end_address_ = 0;
  std::vector<std::pair<uint64_t, uint32_t>> delayed_;
};

}  // namespace drivertest
