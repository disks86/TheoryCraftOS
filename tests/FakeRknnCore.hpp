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

// Host test model of one RKNN NPU core (RK3588), written from docs/Hardware/Rockchip/RknnNpu.md and RknnNpu.Registers.md alone, not from the driver's
// compiler: it is a second, independent reading of the document, so that a test which runs the driver against it checks the driver against the document
// twice. It is NOT the hardware: it proves that register values, layouts, addresses and sizes agree with the document, nothing more.
//
// What it models: the three windows the CPU maps (PC, CNA, CORE), the start sequence of section 10.3, the fetch and decoding of a register-command list
// (10.2), a convolution (11.2-11.6) and an element-wise addition (11.7) computed from the register values only, the DPU interrupt (14), power, clocks and
// the reset pulse. Memory is reached through a callback, page by page, so an IOMMU model can sit behind it.
//
// Assumptions of this model (where the document is ambiguous or says "unverified"):
//  1. Output conversion rounds half up: ((v * scale + (1 << (shift - 1))) >> shift) + offset. The document gives "v * scale >> shift" and no rounding
//     rule. Switch: rounding (HalfUp, Truncate).
//  2. Feature maps: width innermost in both directions, as section 9.4 recommends (not Mesa's transposed input writer).
//  3. Weights: the outer kernel loop of 11.6 ("kx") is the kernel row and its bound is WEIGHT_HEIGHT, the inner ("ky") the column with bound WEIGHT_WIDTH,
//     i.e. row-major kernels, consistent with 2. Identical to the document for square kernels. Switch: kernel_rows_outer.
//  4. The strides of CNA_DMA_CON1/CON2 describe the whole input tensor: width = LINE_STRIDE / 4 (must equal DMA_WIDTH), height = SURF_STRIDE / width + 4
//     (SURF_STRIDE read as a signed 28-bit number), and surface s of the input starts s * width * height * 16 bytes after CNA_FEATURE_DATA_ADDR.
//  5. The real input width is DMA_WIDTH; DATAIN_WIDTH is only the row length of the raw single-channel form. The empirical "width 8 with a fused
//     addition is programmed as 16" rule cannot be given an arithmetic meaning: it is listed in notes(), and DMA_WIDTH is used.
//  6. The raw single-channel converter computes ((x + CVT_OFFSET0) * CVT_SCALE0) >> CVT_TRUNCATE_0 on the unsigned byte (offset signed 16 bits).
//  7. Padding positions hold the low byte of CNA_PAD_CON1 as a signed value. Right and bottom padding are whatever the output size needs.
//  8. The second operand of a fused addition is read, surface by surface, from DPU_RDMA_RDMA_SRC_BASE_ADDR with the output's surface stride;
//     DPU_RDMA_RDMA_EW_BASE_ADDR must be exactly one surface above it (as the document's formulas give it).
//  9. Padding channels of the output are written as the zero point, but never beyond the buffer size section 9.4 gives (two times the surfaces the real
//     channels need): the depthwise CHANNEL value (64 for 16 real channels) would otherwise leave the buffer Mesa allocates. Switch: padding_channels.
// 10. The bias table is read for the real channels only (whether the hardware reads the padded entries is unverified).
// 11. The PC does not follow the PC_BASE_ADDRESS / PC_REGISTER_AMOUNTS commands in a list's tail (the driver starts every task itself); they are recorded.
// 12. Completions alternate between DPU_0 and DPU_1, starting with DPU_0 after a reset.
// 13. A power cut loses every register; stopping the clocks keeps them.
//
// Not checked: FEATURE_GRAINS, DATA_ENTRIES, SURFACE_ADD, the notch registers, EW_SURF_STRIDE of a fused addition, burst lengths, the RDMA weights, the
// values of the registers the document only says to write 0 to (they must be written, their value is not looked at), S_STATUS and the ping-pong groups.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnRegisters.hpp"

namespace drivertest {

class FakeRknnCore {
 public:
  // The memory of the NPU: `bytes` bytes at `iova`, which never cross a 4 KiB boundary. Null: the access faulted.
  using Memory = std::function<uint8_t*(uint32_t iova, uint32_t bytes, bool write)>;
  enum class Rounding : uint8_t { HalfUp, Truncate };
  enum class PaddingChannels : uint8_t { WithinBuffer, All, None };
  enum class Window : uint8_t { Pc, Cna, Core };
  enum class DmaError : uint8_t { Read, Write };
  struct Access {
    Window window;
    uint32_t offset;   // inside the window
    uint32_t value;
    bool write;
  };
  struct Command {
    uint16_t target;
    uint16_t offset;
    uint32_t value;
  };
  struct Touch {
    uint32_t iova;
    uint32_t bytes;
    bool write;
  };

  // `interrupts` may be null (a core whose line is not wired: the driver polls PC_INTERRUPT_RAW_STATUS).
  FakeRknnCore(std::string name, uint32_t core_index, Memory memory, FakeInterruptLines* interrupts = nullptr, uint32_t line = 0, EventLog* log = nullptr)
      : name_(std::move(name)), index_(core_index), memory_(std::move(memory)), interrupts_(interrupts), line_(line), log_(log), pc_(*this, Window::Pc),
        cna_(*this, Window::Cna), core_(*this, Window::Core) {}
  FakeRknnCore(const FakeRknnCore&) = delete;
  FakeRknnCore& operator=(const FakeRknnCore&) = delete;

  hardware::driver::IRegisterSpace& pc() { return pc_; }
  hardware::driver::IRegisterSpace& cna() { return cna_; }
  hardware::driver::IRegisterSpace& core() { return core_; }

  // --- switches (set before the task they should apply to)
  Rounding rounding = Rounding::HalfUp;
  PaddingChannels padding_channels = PaddingChannels::WithinBuffer;
  bool kernel_rows_outer = true;

  void set_version(uint32_t version, uint32_t version_num) {
    std::lock_guard<std::mutex> guard(mutex_);
    version_ = version;
    version_num_ = version_num;
  }
  // --- the platform around the core
  void set_powered(bool on) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (powered_ && !on) clear_state();
    powered_ = on;
  }
  void set_clocks(bool on) {
    std::lock_guard<std::mutex> guard(mutex_);
    clocks_ = on;
  }
  bool powered() const { std::lock_guard<std::mutex> guard(mutex_); return powered_; }
  bool clocks() const { std::lock_guard<std::mutex> guard(mutex_); return clocks_; }
  // srst_a and srst_h asserted and released.
  void pulse_reset() {
    std::lock_guard<std::mutex> guard(mutex_);
    clear_state();
    ++resets_;
  }

  // --- how tasks end
  // true: a started task waits for finish_pending() instead of completing inside the PC_OPERATION_ENABLE write.
  void hold_completions(bool hold) { std::lock_guard<std::mutex> guard(mutex_); hold_ = hold; }
  // Runs and completes the held task. False if there is none (or it hangs).
  bool finish_pending() {
    bool raise = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (!pending_ || pending_hangs_) return false;
      pending_ = false;
      raise = execute();
    }
    if (raise) raise_line();
    return true;
  }
  bool task_pending() const { std::lock_guard<std::mutex> guard(mutex_); return pending_; }
  // The next `count` tasks start and never complete.
  void hang_next(uint32_t count) { std::lock_guard<std::mutex> guard(mutex_); hang_ = count; }
  // The next task ends with a bus error bit (12 or 13) and no DPU bit; nothing is written.
  void fail_next_with(DmaError error) { std::lock_guard<std::mutex> guard(mutex_); fail_ = true; fail_error_ = error; }
  // The line is pulled with no status of this core (as the IOMMU sharing the line would).
  void spurious_interrupt() { raise_line(); }

  // --- inspection
  uint32_t tasks_started() const { std::lock_guard<std::mutex> guard(mutex_); return started_; }
  uint32_t tasks_completed() const { std::lock_guard<std::mutex> guard(mutex_); return completed_; }
  uint32_t faults() const { std::lock_guard<std::mutex> guard(mutex_); return faults_; }
  uint32_t resets() const { std::lock_guard<std::mutex> guard(mutex_); return resets_; }
  uint32_t stopped_while_running() const { std::lock_guard<std::mutex> guard(mutex_); return stopped_running_; }
  uint32_t last_enable_mask() const { std::lock_guard<std::mutex> guard(mutex_); return last_mask_; }
  uint32_t raw_status() const { std::lock_guard<std::mutex> guard(mutex_); return raw_; }
  std::vector<Command> last_commands() const { std::lock_guard<std::mutex> guard(mutex_); return commands_; }
  // The value a register of the core holds (written over MMIO or by a command); 0 if never written. `offset` is the core-window offset (0x4020 ...).
  uint32_t peek(uint16_t offset) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = file_.find(offset);
    return found == file_.end() ? 0 : found->second;
  }
  std::vector<std::string> violations() const { std::lock_guard<std::mutex> guard(mutex_); return violations_; }
  bool has_violation(const std::string& part) const {
    std::lock_guard<std::mutex> guard(mutex_);
    for (const std::string& v : violations_)
      if (v.find(part) != std::string::npos) return true;
    return false;
  }
  void clear_violations() { std::lock_guard<std::mutex> guard(mutex_); violations_.clear(); notes_.clear(); }
  // Things the model saw and could not judge (assumption 5).
  std::vector<std::string> notes() const { std::lock_guard<std::mutex> guard(mutex_); return notes_; }
  std::vector<Access> accesses() const { std::lock_guard<std::mutex> guard(mutex_); return accesses_; }
  std::vector<Touch> touched() const { std::lock_guard<std::mutex> guard(mutex_); return touched_; }
  // The address of the last access the memory callback refused.
  uint32_t last_fault_address() const { std::lock_guard<std::mutex> guard(mutex_); return fault_address_; }
  void clear_logs() { std::lock_guard<std::mutex> guard(mutex_); accesses_.clear(); touched_.clear(); }
  void dump_violations() const {
    for (const std::string& v : violations()) printf("  %s: %s\n", name_.c_str(), v.c_str());
  }

 private:
  struct Fault {};      // a memory access was refused
  struct Malformed {};  // the list or its registers cannot be run (a violation says why)

  class Space final : public hardware::driver::IRegisterSpace {
   public:
    Space(FakeRknnCore& owner, Window window) : owner_(owner), window_(window) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override { return owner_.mmio_read(window_, offset, bytes); }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override { owner_.mmio_write(window_, offset, bytes, value); }
    uint64_t length() const override { return 0x1000; }

   private:
    FakeRknnCore& owner_;
    Window window_;
  };

  static constexpr uint16_t kBase[3] = {0x0000, 0x1000, 0x3000};
  static const char* window_name(Window w) { return w == Window::Pc ? "pc" : w == Window::Cna ? "cna" : "core"; }
  static uint32_t bits(uint32_t value, uint32_t hi, uint32_t lo) { return (value >> lo) & (hi - lo == 31 ? ~0u : ((1u << (hi - lo + 1)) - 1)); }
  static uint32_t align_up(uint32_t value, uint32_t to) { return (value + to - 1) / to * to; }
  static std::string hex(uint32_t value, int digits = 8) {
    char text[24];
    snprintf(text, sizeof text, "0x%0*X", digits, value);
    return text;
  }
  void violation(const std::string& what) { violations_.push_back(what); }   // (mutex_ held)
  void check(bool ok, const std::string& what) {
    if (!ok) violation(what);
  }
  void clear_state() {
    file_.clear();
    op_en_ = false;
    base_ = amounts_ = mask_ = raw_ = task_con_ = task_dma_ = 0;
    pending_ = pending_hangs_ = false;
    next_group_ = 0;
    writes_.clear();
  }
  void raise_line() {
    if (interrupts_) (void)interrupts_->raise(line_);
  }
  void record(Window window, uint64_t offset, uint32_t value, bool write) {
    accesses_.push_back(Access{window, static_cast<uint32_t>(offset), value, write});
    if (log_) log_->add(name_ + (write ? " w " : " r ") + window_name(window) + "+" + hex(static_cast<uint32_t>(offset), 4) + " " + hex(value));
  }

  uint64_t mmio_read(Window window, uint64_t offset, uint8_t bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes != 4 || (offset & 3) != 0 || offset >= 0x1000) {
      violation(std::string("bad read access of ") + window_name(window) + "+" + hex(static_cast<uint32_t>(offset), 4));
      return ~uint64_t{0} >> (64 - 8 * (bytes > 8 ? 8 : bytes));
    }
    uint32_t value = 0xFFFFFFFFu;
    if (!powered_ || !clocks_) {
      violation(std::string("access while off: read of ") + window_name(window) + "+" + hex(static_cast<uint32_t>(offset), 4));
    } else if (window == Window::Pc) {
      switch (offset) {
        case 0x00: value = version_; break;
        case 0x04: value = version_num_; break;
        case 0x08: value = op_en_; break;
        case 0x10: value = base_; break;
        case 0x14: value = amounts_; break;
        case 0x20: value = mask_; break;
        case 0x24: value = 0; break;
        case 0x28: value = raw_ & mask_; break;
        case 0x2C: value = raw_; break;
        case 0x30: value = task_con_; break;
        case 0x34: value = task_dma_; break;
        case 0x3C: value = completed_ & 0x0FFFFFFF; break;
        default: value = 0; violation("read of an undefined PC register " + hex(static_cast<uint32_t>(offset), 4)); break;
      }
    } else {
      const auto found = file_.find(static_cast<uint16_t>(kBase[static_cast<int>(window)] + offset));
      value = found == file_.end() ? 0 : found->second;
    }
    record(window, offset, value, false);
    return value;
  }

  void mmio_write(Window window, uint64_t offset, uint8_t bytes, uint64_t value64) {
    bool raise = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      const uint32_t value = static_cast<uint32_t>(value64);
      if (bytes != 4 || (offset & 3) != 0 || offset >= 0x1000) {
        violation(std::string("bad write access of ") + window_name(window) + "+" + hex(static_cast<uint32_t>(offset), 4));
        return;
      }
      record(window, offset, value, true);
      if (!powered_ || !clocks_) {
        violation(std::string("access while off: write of ") + window_name(window) + "+" + hex(static_cast<uint32_t>(offset), 4));
        return;
      }
      writes_.push_back(Access{window, static_cast<uint32_t>(offset), value, true});
      if (writes_.size() > 64) writes_.erase(writes_.begin(), writes_.begin() + 32);
      if (window != Window::Pc) {
        file_[static_cast<uint16_t>(kBase[static_cast<int>(window)] + offset)] = value;
        return;
      }
      const bool was_asking = (raw_ & mask_) != 0;
      switch (offset) {
        case 0x08:
          if (value & 1) {
            if (op_en_) violation("PC_OPERATION_ENABLE set while it is set (the previous task was not stopped)");
            op_en_ = true;
            raise = start();
          } else {
            if (pending_ && !pending_hangs_) {
              ++stopped_running_;   // the stop of section 6 landed on a running task
              pending_ = false;
            }
            op_en_ = false;
          }
          break;
        case 0x10: base_ = value; break;
        case 0x14: amounts_ = value & 0xFFFF; break;
        case 0x20: mask_ = value & 0x3FFF; break;
        case 0x24: raw_ &= ~value; break;
        case 0x30: task_con_ = value; break;
        case 0x34: task_dma_ = value; break;
        case 0x00: case 0x04: case 0x28: case 0x2C: case 0x3C: violation("write to the read-only PC register " + hex(static_cast<uint32_t>(offset), 4)); break;
        default: violation("write to an undefined PC register " + hex(static_cast<uint32_t>(offset), 4)); break;
      }
      // Level-triggered: enabling a status that is still pending pulls the line again.
      if (offset != 0x08 && !was_asking && (raw_ & mask_) != 0) raise = true;
    }
    if (raise) raise_line();
  }

  // --- 10.3: the ten writes that start a task
  void check_start_sequence() {
    struct Step {
      Window window;
      uint32_t offset;
      bool any;
      uint32_t value;
      const char* what;
    };
    const uint32_t pointer = 0xEu | (0x10000000u * index_);
    const Step steps[10] = {
        {Window::Pc, 0x10, false, 1, "PC_BASE_ADDRESS = 1"},           {Window::Cna, 0x04, false, pointer, "CNA_S_POINTER"},
        {Window::Core, 0x04, false, pointer, "CORE_S_POINTER"},        {Window::Pc, 0x10, true, 0, "PC_BASE_ADDRESS = list"},
        {Window::Pc, 0x14, true, 0, "PC_REGISTER_AMOUNTS"},            {Window::Pc, 0x20, false, 0x300, "PC_INTERRUPT_MASK = 0x300"},
        {Window::Pc, 0x24, false, 0x300, "PC_INTERRUPT_CLEAR = 0x300"}, {Window::Pc, 0x30, false, 0x7001, "PC_TASK_CON = 0x7001"},
        {Window::Pc, 0x34, false, 0, "PC_TASK_DMA_BASE_ADDR = 0"},     {Window::Pc, 0x08, false, 1, "PC_OPERATION_ENABLE = 1"},
    };
    if (writes_.size() < 10) {
      violation("start sequence: only " + std::to_string(writes_.size()) + " register writes before the task was enabled (10 are needed)");
      return;
    }
    const size_t first = writes_.size() - 10;
    for (size_t i = 0; i < 10; ++i) {
      const Access& got = writes_[first + i];
      const Step& want = steps[i];
      if (got.window != want.window || got.offset != want.offset || (!want.any && got.value != want.value))
        violation("start sequence step " + std::to_string(i + 1) + ": expected " + want.what + " (" + window_name(want.window) + "+" + hex(want.offset, 4) +
                  (want.any ? "" : " = " + hex(want.value)) + "), got " + window_name(got.window) + "+" + hex(got.offset, 4) + " = " + hex(got.value));
    }
  }

  // --- memory, page by page
  std::vector<uint8_t> load(uint64_t iova, uint64_t bytes) {
    std::vector<uint8_t> out;
    if (bytes == 0) return out;
    if (iova > 0xFFFFFFFFull || bytes > 0x100000000ull - iova) {
      fault_address_ = static_cast<uint32_t>(iova);
      throw Fault{};
    }
    touched_.push_back(Touch{static_cast<uint32_t>(iova), static_cast<uint32_t>(bytes), false});
    out.reserve(bytes);
    while (bytes) {
      const uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(bytes, 4096 - (iova & 4095)));
      const uint8_t* p = memory_ ? memory_(static_cast<uint32_t>(iova), chunk, false) : nullptr;
      if (!p) {
        fault_address_ = static_cast<uint32_t>(iova);
        throw Fault{};
      }
      out.insert(out.end(), p, p + chunk);
      iova += chunk;
      bytes -= chunk;
    }
    return out;
  }
  void store(uint64_t iova, const std::vector<uint8_t>& data) {
    uint64_t bytes = data.size();
    if (bytes == 0) return;
    if (iova > 0xFFFFFFFFull || bytes > 0x100000000ull - iova) {
      fault_address_ = static_cast<uint32_t>(iova);
      throw Fault{};
    }
    touched_.push_back(Touch{static_cast<uint32_t>(iova), static_cast<uint32_t>(bytes), true});
    const uint8_t* from = data.data();
    while (bytes) {
      const uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(bytes, 4096 - (iova & 4095)));
      uint8_t* p = memory_ ? memory_(static_cast<uint32_t>(iova), chunk, true) : nullptr;
      if (!p) {
        fault_address_ = static_cast<uint32_t>(iova);
        throw Fault{};
      }
      std::copy(from, from + chunk, p);
      from += chunk;
      iova += chunk;
      bytes -= chunk;
    }
  }

  // --- the PC: fetch and decode (10.2). Returns whether the line must be raised. (mutex_ held)
  bool start() {
    ++started_;
    check_start_sequence();
    commands_.clear();
    written_.clear();
    pending_ = false;
    pending_hangs_ = false;
    last_mask_ = 0;
    try {
      if (base_ & 0xF) {
        violation("PC_BASE_ADDRESS " + hex(base_) + " is not 16-byte aligned when the task starts");
        throw Malformed{};
      }
      const uint32_t words = (amounts_ + 1) * 2;
      const std::vector<uint8_t> raw = load(base_, uint64_t{words} * 8);
      bool enabled = false;
      uint32_t count = 0;
      for (uint32_t i = 0; i < words && !enabled; ++i) {
        uint64_t word = 0;
        for (int b = 7; b >= 0; --b) word = (word << 8) | raw[i * 8 + b];
        const Command c{static_cast<uint16_t>(word >> 48), static_cast<uint16_t>(word), static_cast<uint32_t>(word >> 16)};
        commands_.push_back(c);
        count = i + 1;
        if (word == 0) continue;   // the empty word of a single task's tail
        if (c.target == hardware::rknn::reg::kTargetTailMarker) continue;
        if (c.target == hardware::rknn::reg::kTargetTailEnable) {
          check(c.offset == 0x0008, "the enable word names offset " + hex(c.offset, 4) + ", not PC_OPERATION_ENABLE");
          last_mask_ = c.value;
          enabled = true;
          continue;
        }
        const hardware::rknn::reg::BlockInfo* block = nullptr;
        for (const auto& b : hardware::rknn::reg::kBlocks)
          if (b.target == c.target) block = &b;
        if (!block) {
          violation("command " + std::to_string(i) + ": unknown target " + hex(c.target, 4));
          throw Malformed{};
        }
        bool named = false;
        for (const auto& r : hardware::rknn::reg::kRegisterNames) named |= r.offset == c.offset && r.block == block->block;
        if (c.offset < block->first || c.offset > block->last || !named) {
          violation("command " + std::to_string(i) + ": offset " + hex(c.offset, 4) + " is not a register of " + block->name);
          throw Malformed{};
        }
        if (block->block == hardware::rknn::reg::Block::Pc) {
          chain_[c.offset] = c.value;   // (assumption 11: recorded, not followed)
          continue;
        }
        file_[c.offset] = c.value;
        ++written_[c.offset];
      }
      if (!enabled) {
        violation("the list of " + std::to_string(words) + " fetched words has no enable word (target 0x0081): no tail");
        throw Malformed{};
      }
      // The tail: [n-4] empty or PC_BASE_ADDRESS, [n-3] PC_REGISTER_AMOUNTS, [n-2] the 0x0041 word, [n-1] the enable.
      if (count < 4) {
        violation("the list is shorter than its four tail words");
      } else {
        const Command& a = commands_[count - 4];
        const Command& b = commands_[count - 3];
        const Command& m = commands_[count - 2];
        check((a.target == 0 && a.offset == 0 && a.value == 0) || (a.target == 0x0101 && a.offset == 0x0010), "tail word n-4 is neither empty nor a PC_BASE_ADDRESS command");
        check(b.target == 0x0101 && b.offset == 0x0014, "tail word n-3 is not a PC_REGISTER_AMOUNTS command");
        check(m.target == 0x0041 && m.offset == 0 && m.value == 0, "tail word n-2 is not 0x0041000000000000");
      }
      const uint32_t wanted = (count + 1) / 2 - 1;
      check(amounts_ == wanted, "PC_REGISTER_AMOUNTS is " + std::to_string(amounts_) + ", a list of " + std::to_string(count) + " words needs " + std::to_string(wanted));
    } catch (const Fault&) {
      ++faults_;
      pending_ = pending_hangs_ = true;
      return false;
    } catch (const Malformed&) {
      pending_ = pending_hangs_ = true;
      return false;
    }
    if (hang_ > 0) {
      --hang_;
      pending_ = pending_hangs_ = true;
      return false;
    }
    if (hold_) {
      pending_ = true;
      return false;
    }
    return execute();
  }

  // Runs the operation and completes it. Returns whether the line must be raised. (mutex_ held)
  bool execute() {
    const bool was_asking = (raw_ & mask_) != 0;
    if (fail_) {
      fail_ = false;
      raw_ |= fail_error_ == DmaError::Read ? hardware::rknn::reg::kInterruptDmaReadError : hardware::rknn::reg::kInterruptDmaWriteError;
      pending_ = pending_hangs_ = true;   // no DPU interrupt will come
      return !was_asking && (raw_ & mask_) != 0;
    }
    try {
      if (last_mask_ == hardware::rknn::reg::kEnableConvolution) {
        convolution();
      } else if (last_mask_ == hardware::rknn::reg::kEnableElementWise) {
        element_wise();
      } else {
        violation("enable mask " + hex(last_mask_) + " selects an operation the model does not know (0x1D convolution, 0x18 element-wise)");
        throw Malformed{};
      }
    } catch (const Fault&) {
      ++faults_;
      pending_ = pending_hangs_ = true;
      return false;
    } catch (const Malformed&) {
      pending_ = pending_hangs_ = true;
      return false;
    }
    raw_ |= next_group_ ? hardware::rknn::reg::kInterruptDpu1 : hardware::rknn::reg::kInterruptDpu0;
    next_group_ ^= 1;
    ++completed_;
    return !was_asking && (raw_ & mask_) != 0;
  }

  uint32_t r(uint16_t offset) const {
    const auto found = file_.find(offset);
    return found == file_.end() ? 0 : found->second;
  }
  void require_written(const uint16_t* list, size_t count, const char* what) {
    std::string missing;
    for (size_t i = 0; i < count; ++i)
      if (!written_.count(list[i])) missing += (missing.empty() ? "" : " ") + hex(list[i], 4);
    if (!missing.empty()) violation(std::string("registers of the ") + what + " list never written in this list: " + missing);
  }
  static constexpr uint16_t kDpuList[] = {0x4004, 0x400C, 0x4010, 0x4014, 0x4020, 0x4024, 0x4030, 0x4034, 0x4038, 0x403C, 0x4040, 0x4044, 0x4048, 0x404C, 0x4050, 0x4054, 0x4058,
                                          0x405C, 0x4060, 0x4064, 0x4068, 0x406C, 0x4070, 0x4074, 0x4078, 0x407C, 0x4080, 0x4084, 0x4088, 0x4090, 0x4094, 0x4098, 0x409C, 0x40A0,
                                          0x40A4, 0x40A8, 0x40AC, 0x40C0, 0x40C4, 0x4100, 0x4104, 0x4108, 0x410C, 0x4110, 0x4114, 0x4118, 0x411C, 0x4120, 0x4124, 0x4128, 0x412C,
                                          0x5004, 0x500C, 0x5010, 0x5014, 0x5018, 0x501C, 0x5020, 0x5028, 0x502C, 0x5034, 0x5038, 0x5040, 0x5044, 0x5048, 0x504C, 0x5064, 0x5068,
                                          0x506C};
  static constexpr uint16_t kCnaCoreList[] = {0x1040, 0x1104, 0x1100, 0x100C, 0x1010, 0x1014, 0x1020, 0x1024, 0x1028, 0x102C, 0x1030, 0x1034, 0x1038, 0x1044, 0x104C, 0x1050, 0x1054,
                                              0x1058, 0x105C, 0x1060, 0x1064, 0x1068, 0x1070, 0x1074, 0x1078, 0x107C, 0x1080, 0x1084, 0x1088, 0x1110, 0x1140, 0x1144, 0x1148, 0x114C,
                                              0x1150, 0x1154, 0x1158, 0x115C, 0x1160, 0x1164, 0x1168, 0x116C, 0x1170, 0x1174, 0x1178, 0x117C, 0x1180, 0x1184, 0x3010, 0x3014, 0x3018,
                                              0x301C, 0x3030};

  // What the DPU registers say about the output, shared by both operations.
  struct Output {
    uint32_t width = 0, height = 0, real_channels = 0, channels = 0;
    uint64_t surface_bytes = 0;
    uint32_t base = 0;
    int64_t offset = 0;
    uint32_t scale = 0, shift = 0;
  };
  Output output_registers() {
    Output o;
    o.width = bits(r(0x4030), 12, 0) + 1;
    o.height = bits(r(0x4034), 12, 0) + 1;
    o.real_channels = bits(r(0x403C), 28, 16) + 1;
    o.channels = bits(r(0x403C), 12, 0) + 1;
    o.surface_bytes = r(0x4024) & ~0xFu;
    o.base = r(0x4020);
    o.offset = static_cast<int32_t>(r(0x4080));
    o.scale = bits(r(0x4084), 15, 0);
    o.shift = bits(r(0x4088), 11, 0);
    check(r(0x4004) == 0xE, "DPU_S_POINTER is " + hex(r(0x4004)) + ", not 0xE");
    check(r(0x5004) == 0xE, "DPU_RDMA_RDMA_S_POINTER is " + hex(r(0x5004)) + ", not 0xE");
    check(o.real_channels <= o.channels, "DPU ORIG_CHANNEL is above CHANNEL");
    check(o.surface_bytes >= uint64_t{o.width} * o.height * 16,
          "DPU_DST_SURF_STRIDE (" + std::to_string(o.surface_bytes) + " bytes) is smaller than one surface of the cube");
    check(bits(r(0x4058), 12, 0) + 1 == o.channels, "DPU_WDMA_SIZE_0 CHANNEL_WDMA disagrees with DPU_DATA_CUBE_CHANNEL");
    check(bits(r(0x405C), 12, 0) + 1 == o.width && bits(r(0x405C), 28, 16) + 1 == o.height, "DPU_WDMA_SIZE_1 disagrees with the DPU cube");
    check(bits(r(0x500C), 12, 0) + 1 == o.width && bits(r(0x5010), 12, 0) + 1 == o.height, "the DPU_RDMA cube size disagrees with the DPU cube");
    check(bits(r(0x5014), 12, 0) + 1 == o.channels, "DPU_RDMA_RDMA_DATA_CUBE_CHANNEL disagrees with DPU_DATA_CUBE_CHANNEL");
    check(bits(r(0x400C), 2, 1) == 2, "DPU_FEATURE_MODE_CFG OUTPUT_MODE is not 2");
    return o;
  }
  int8_t convert_out(int64_t v, const Output& o) const {
    int64_t scaled = v * static_cast<int64_t>(o.scale);
    if (o.shift >= 63) {
      scaled = 0;
    } else if (o.shift > 0) {
      if (rounding == Rounding::HalfUp) scaled += int64_t{1} << (o.shift - 1);
      scaled >>= o.shift;
    }
    scaled += o.offset;
    return static_cast<int8_t>(scaled < -128 ? -128 : scaled > 127 ? 127 : scaled);
  }
  // Blocked cube helpers: element (row, column, channel) of a cube `width` wide whose surfaces are `surface` bytes apart.
  static uint64_t at(uint64_t surface, uint32_t width, uint32_t row, uint32_t column, uint32_t channel) {
    return (channel / 16) * surface + (uint64_t{row} * width + column) * 16 + channel % 16;
  }
  // The surfaces [0, count) of a cube of `rows` rows, read into one vector laid out with a surface size of exactly rows * width * 16.
  std::vector<uint8_t> load_cube(uint64_t base, uint64_t surface, uint32_t width, uint32_t rows, uint32_t surfaces) {
    std::vector<uint8_t> cube;
    for (uint32_t s = 0; s < surfaces; ++s) {
      const std::vector<uint8_t> part = load(base + s * surface, uint64_t{rows} * width * 16);
      cube.insert(cube.end(), part.begin(), part.end());
    }
    return cube;
  }
  uint32_t written_channels(const Output& o) const {
    const uint32_t real16 = align_up(o.real_channels, 16);
    if (padding_channels == PaddingChannels::None) return real16;
    if (padding_channels == PaddingChannels::All) return o.channels;
    return std::min(o.channels, real16 * 2);
  }
  void store_cube(const Output& o, const std::vector<int8_t>& values /* [row][column][real channel] */) {
    const uint32_t channels = written_channels(o);
    const int8_t zero = convert_out(0, Output{0, 0, 0, 0, 0, 0, o.offset, 0, 0});
    const uint64_t plane = uint64_t{o.height} * o.width * 16;
    for (uint32_t s = 0; s * 16 < channels; ++s) {
      std::vector<uint8_t> surface(plane);
      for (uint32_t row = 0; row < o.height; ++row)
        for (uint32_t column = 0; column < o.width; ++column)
          for (uint32_t c = 0; c < 16; ++c) {
            const uint32_t channel = s * 16 + c;
            const int8_t value = channel < o.real_channels ? values[(uint64_t{row} * o.width + column) * o.real_channels + channel] : zero;
            surface[(uint64_t{row} * o.width + column) * 16 + c] = static_cast<uint8_t>(value);
          }
      store(uint64_t{o.base} + s * o.surface_bytes, surface);
    }
  }
  // The element-wise operand stage: ((x + offset) * scale) >> shift, or x itself when the conversion is bypassed.
  int64_t ew_operand(int64_t x) const {
    const uint32_t cfg = r(0x4070);
    if (cfg & (1u << 8)) return x;
    const int64_t offset = static_cast<int32_t>(r(0x4074));
    const int64_t scale = bits(r(0x4078), 15, 0);
    return ((x + offset) * scale) >> bits(r(0x4078), 21, 16);
  }

  // --- 11.2 - 11.6
  void convolution() {
    require_written(kCnaCoreList, sizeof kCnaCoreList / sizeof kCnaCoreList[0], "convolution (CNA and CORE)");
    require_written(kDpuList, sizeof kDpuList / sizeof kDpuList[0], "convolution (DPU and DPU_RDMA)");
    check(written_[0x100C] >= 2, "CNA_CONV_CON1 is not written twice (quirk table)");
    check(written_[0x1040] >= 2, "CNA_CBUF_CON0 is not written twice (quirk table)");
    const Output o = output_registers();
    const uint32_t con1 = r(0x100C);
    const bool depthwise = bits(con1, 3, 0) == 3;
    const bool raw = bits(con1, 15, 12) == 8;
    check(bits(con1, 3, 0) == 0 || depthwise, "CNA_CONV_CON1 CONV_MODE is neither 0 nor 3");
    check(((r(0x3010) >> 1) & 1) == depthwise, "CORE_MISC_CFG DW_EN disagrees with CNA CONV_MODE");
    check((r(0x3010) & 1) == 1, "CORE_MISC_CFG QD_EN is not set");
    check((bits(r(0x400C), 4, 3) == 3) == depthwise, "DPU_FEATURE_MODE_CFG CONV_MODE disagrees with CNA CONV_MODE");
    check((bits(r(0x5044), 2, 1) == 3) == depthwise, "DPU_RDMA_RDMA_FEATURE_MODE_CFG CONV_MODE disagrees with CNA CONV_MODE");
    check((r(0x400C) & 1) == 0, "DPU_FEATURE_MODE_CFG FLYING_MODE is set in a convolution");
    const uint32_t stride_x = bits(r(0x1014), 2, 0), stride_y = bits(r(0x1014), 5, 3);
    check(stride_x == stride_y, "CONV_X_STRIDE and CONV_Y_STRIDE differ");
    const uint32_t row_length = bits(r(0x1020), 26, 16), in_height = bits(r(0x1020), 10, 0);
    const uint32_t in_real = bits(r(0x1024), 29, 16) + 1, in_channels = bits(r(0x1024), 15, 0);
    const uint32_t kw = bits(r(0x1038), 28, 24), kh = bits(r(0x1038), 20, 16), kernels = bits(r(0x1038), 13, 0);
    const uint32_t in_width = bits(r(0x1084), 29, 16);
    const uint32_t pad_left = bits(r(0x1068), 7, 4), pad_top = bits(r(0x1068), 3, 0);
    const int8_t pad_value = static_cast<int8_t>(r(0x1184) & 0xFF);
    const uint32_t truncate = bits(r(0x301C), 4, 0);
    if (stride_x == 0 || stride_y == 0 || kw == 0 || kh == 0 || in_width == 0 || in_height == 0 || kernels == 0 || row_length == 0) {
      violation("a convolution with a zero stride, kernel, input size or kernel count");
      throw Malformed{};
    }
    check(raw == (in_real == 1) || !raw, "ARGB_IN = 8 with more than one real input channel");
    check(in_channels == align_up(std::max(in_real, 16u), 16), "DATAIN_CHANNEL " + std::to_string(in_channels) + " is not align(max(real, 16), 16)");
    check(bits(r(0x1088), 15, 0) == in_channels, "CNA_FC_DATA_SIZE1 DMA_CHANNEL disagrees with DATAIN_CHANNEL");
    check(bits(r(0x1084), 10, 0) == in_height, "CNA_FC_DATA_SIZE0 DMA_HEIGHT disagrees with DATAIN_HEIGHT");
    const uint32_t out_real = o.real_channels;
    uint32_t padded = align_up(std::max(out_real, 32u), 32);
    if (depthwise) padded = align_up(out_real <= 32 ? padded * 2 : padded, 64);
    check(o.channels == padded, "DPU CHANNEL " + std::to_string(o.channels) + " is not the padded count of 11.3.1 (" + std::to_string(padded) + ")");
    check(bits(r(0x3018), 15, 0) + 1 == o.channels, "CORE_DATAOUT_SIZE_1 disagrees with DPU_DATA_CUBE_CHANNEL");
    check(bits(r(0x3014), 15, 0) + 1 == o.width && bits(r(0x3014), 31, 16) + 1 == o.height, "CORE_DATAOUT_SIZE_0 disagrees with the DPU cube");
    check(bits(r(0x1028), 10, 0) == o.width, "CNA DATAOUT_WIDTH disagrees with the DPU cube");
    check(bits(r(0x102C), 21, 0) == o.width * o.height, "CNA DATAOUT_ATOMICS is not width * height");
    check(kernels == (depthwise ? 1 : align_up(out_real, 2)), "WEIGHT_KERNELS " + std::to_string(kernels) + " is not align(output channels, 2) (1 for depthwise)");
    check(r(0x1034) == kw * kh * in_channels, "CNA_WEIGHT_SIZE1 is not kw * kh * DATAIN_CHANNEL");
    check(r(0x1030) == kw * kh * in_channels * kernels, "CNA_WEIGHT_SIZE0 is not kw * kh * DATAIN_CHANNEL * WEIGHT_KERNELS");
    if (depthwise) check(out_real == in_real, "a depthwise convolution whose real input and output channel counts differ");
    const int64_t pad_right = (int64_t{o.width} - 1) * stride_x + kw - in_width - pad_left;
    const int64_t pad_bottom = (int64_t{o.height} - 1) * stride_y + kh - in_height - pad_top;
    check(pad_right < int64_t{kw} && pad_bottom < int64_t{kh} && pad_left < kw && pad_top < kh, "the output size needs more padding than the kernel is wide (right " +
                                                                                                    std::to_string(pad_right) + ", bottom " + std::to_string(pad_bottom) + ")");
    // The convolution buffer (3.3, 11.5).
    const uint32_t data_bank = bits(r(0x1040), 3, 0), weight_bank = bits(r(0x1040), 7, 4);
    check(data_bank != 0 && weight_bank != 0 && data_bank + weight_bank <= 12, "CBUF banks: DATA_BANK " + std::to_string(data_bank) + " + WEIGHT_BANK " + std::to_string(weight_bank) +
                                                                                    " must both be nonzero and add up to at most 12");
    const uint32_t atoms = (in_real + 15) / 16, last = atoms % 8;
    const uint32_t entries = (atoms / 8) * in_width + (last == 3 ? in_width : (last * in_width + 7) / 8);
    const uint32_t banks_needed = (entries * in_height + 255) / 256;
    check(banks_needed <= data_bank, "the task's input (" + std::to_string(in_height) + " rows of " + std::to_string(entries) + " entries) needs " + std::to_string(banks_needed) +
                                         " banks, DATA_BANK is " + std::to_string(data_bank));
    if (r(0x1040) & (1u << 13)) {
      const uint64_t weight_bytes = uint64_t{kw} * kh * in_real * (depthwise ? 1 : out_real);
      check(((weight_bytes + 127) / 128 + 255) / 256 <= weight_bank, "WEIGHT_REUSE is set but the weights do not fit WEIGHT_BANK");
    }

    // Input: [row][column][channel] signed.
    std::vector<int8_t> in(uint64_t{in_height} * in_width * in_real);
    if (raw) {
      check((r(0x104C) & 1) == 0, "raw single-channel input with CVT_BYPASS set");
      check(row_length >= in_width, "DATAIN_WIDTH is below DMA_WIDTH for a raw input");
      const std::vector<uint8_t> bytes = load(r(0x1070), uint64_t{in_height} * row_length);
      const int64_t offset = static_cast<int16_t>(bits(r(0x1050), 15, 0)), scale = bits(r(0x1050), 31, 16);
      const uint32_t shift = bits(r(0x104C), 9, 4);
      for (uint32_t row = 0; row < in_height; ++row)
        for (uint32_t column = 0; column < in_width; ++column) {
          const int64_t v = ((int64_t{bytes[uint64_t{row} * row_length + column]} + offset) * scale) >> shift;
          in[uint64_t{row} * in_width + column] = static_cast<int8_t>(v < -128 ? -128 : v > 127 ? 127 : v);
        }
    } else {
      check((r(0x104C) & 0xB) == 0xB, "CNA_CVT_CON0 is not DATA_SIGN | CVT_TYPE | CVT_BYPASS for signed input");
      if (row_length != in_width) notes_.push_back("DATAIN_WIDTH " + std::to_string(row_length) + " differs from DMA_WIDTH " + std::to_string(in_width) + " (empirical rule; DMA_WIDTH used)");
      const uint32_t line = bits(r(0x107C), 27, 0);
      check(line == in_width * 4, "CNA_DMA_CON1 LINE_STRIDE " + std::to_string(line) + " is not width * 4");
      int64_t surf = bits(r(0x1080), 27, 0);
      if (surf & (1 << 27)) surf -= int64_t{1} << 28;
      const int64_t whole_height = surf / int64_t{in_width} + 4;
      check(surf % int64_t{in_width} == 0 && whole_height >= int64_t{in_height}, "CNA_DMA_CON2 SURF_STRIDE does not describe a tensor at least as high as the task's input");
      const uint64_t surface = static_cast<uint64_t>(whole_height > 0 ? whole_height : in_height) * in_width * 16;
      const std::vector<uint8_t> cube = load_cube(r(0x1070), surface, in_width, in_height, atoms);
      const uint64_t plane = uint64_t{in_height} * in_width * 16;
      for (uint32_t row = 0; row < in_height; ++row)
        for (uint32_t column = 0; column < in_width; ++column)
          for (uint32_t c = 0; c < in_real; ++c) in[(uint64_t{row} * in_width + column) * in_real + c] = static_cast<int8_t>(cube[at(plane, in_width, row, column, c)]);
    }

    // Weights: the inverse of 11.6. w[kernel][kernel row][kernel column][input channel], signed as stored.
    const uint32_t weight_outputs = depthwise ? 1 : out_real;   // the OC of 11.6
    const uint32_t group = depthwise ? 64 : 32;
    const uint32_t outer = kernel_rows_outer ? kh : kw, inner = kernel_rows_outer ? kw : kh;
    std::vector<int8_t> w(uint64_t{weight_outputs} * kh * kw * in_real);
    struct Slot {
      uint32_t oc, a, b, ic;
      bool real;
    };
    std::vector<Slot> stream;
    for (uint32_t oc1 = 0; oc1 < (kernels + 31) / 32; ++oc1)
      for (uint32_t ic1 = 0; ic1 < (in_channels + group - 1) / group; ++ic1)
        for (uint32_t a = 0; a < outer; ++a)
          for (uint32_t b = 0; b < inner; ++b)
            for (uint32_t oc2 = 0; oc2 < std::min(kernels, 32u); ++oc2)
              for (uint32_t ic2 = 0; ic2 < std::min(in_channels, group); ++ic2) {
                const uint32_t oc = oc1 * 32 + oc2, ic = ic1 * group + ic2;
                if (weight_outputs > 2 && oc >= align_up(weight_outputs, 2)) continue;
                if (oc >= weight_outputs) {
                  stream.push_back(Slot{oc, a, b, ic, false});
                } else if (ic >= in_real) {
                  if (ic2 < 16 || in_real % 32 > 16) stream.push_back(Slot{oc, a, b, ic, false});
                } else {
                  stream.push_back(Slot{oc, a, b, ic, true});
                }
              }
    const std::vector<uint8_t> weight_bytes = load(r(0x1110), stream.size());
    for (size_t i = 0; i < stream.size(); ++i) {
      const Slot& s = stream[i];
      if (!s.real) continue;
      const uint32_t ky = kernel_rows_outer ? s.a : s.b, kx = kernel_rows_outer ? s.b : s.a;
      w[((uint64_t{s.oc} * kh + ky) * kw + kx) * in_real + s.ic] = static_cast<int8_t>(weight_bytes[i]);
    }

    // Bias table and the stages after the accumulator.
    const uint32_t bs = r(0x4040);
    const bool bias_from_memory = !(bs & 1) && !(bs & 2) && (bs & (1u << 8));
    std::vector<uint8_t> bias;
    if (bias_from_memory) {
      check(bits(r(0x501C), 4, 1) == 1, "DPU_BS_CFG takes the bias from memory but BRDMA_DATA_USE is not 1");
      check(bits(bs, 19, 16) == 2, "DPU_BS_CFG BS_ALU_ALGO is not 2 (add)");
      bias = load(r(0x5020), uint64_t{out_real} * 4);
    }
    check((bs & (1u << 4)) != 0, "DPU_BS_CFG does not bypass the multiplier in a convolution");
    const uint32_t ew = r(0x4070);
    const bool with_second = (ew & 1) == 0;
    std::vector<uint8_t> second;
    const uint64_t plane = uint64_t{o.height} * o.width * 16;
    if (with_second) {
      check(bits(ew, 19, 16) == 2, "DPU_EW_CFG EW_ALU_ALGO is not 2 (add)");
      check((r(0x5034) & 1) == 0, "the element-wise stage is on but DPU_RDMA ERDMA_DISABLE is set");
      check(uint64_t{r(0x5038)} == uint64_t{r(0x5018)} + o.surface_bytes, "DPU_RDMA_RDMA_EW_BASE_ADDR is not one output surface above SRC_BASE_ADDR");
      second = load_cube(r(0x5018), o.surface_bytes, o.width, o.height, (out_real + 15) / 16);
    } else {
      check((r(0x5034) & 1) == 1, "the element-wise stage is bypassed but DPU_RDMA ERDMA_DISABLE is clear");
    }
    const int64_t ow_op = static_cast<int16_t>(bits(r(0x4054), 15, 0));

    std::vector<int8_t> out(uint64_t{o.height} * o.width * out_real);
    for (uint32_t row = 0; row < o.height; ++row)
      for (uint32_t column = 0; column < o.width; ++column)
        for (uint32_t oc = 0; oc < out_real; ++oc) {
          int64_t acc = 0;
          for (uint32_t ky = 0; ky < kh; ++ky)
            for (uint32_t kx = 0; kx < kw; ++kx) {
              const int64_t y = int64_t{row} * stride_y + ky - pad_top, x = int64_t{column} * stride_x + kx - pad_left;
              const bool inside = y >= 0 && y < int64_t{in_height} && x >= 0 && x < int64_t{in_width};
              if (depthwise) {
                const int64_t v = inside ? in[(y * in_width + x) * in_real + oc] : pad_value;
                acc += v * (w[(uint64_t{ky} * kw + kx) * in_real + oc] + ow_op);
              } else {
                for (uint32_t ic = 0; ic < in_real; ++ic) {
                  const int64_t v = inside ? in[(y * in_width + x) * in_real + ic] : pad_value;
                  acc += v * (w[((uint64_t{oc} * kh + ky) * kw + kx) * in_real + ic] + ow_op);
                }
              }
            }
          acc >>= truncate;
          if (bias_from_memory) {
            const uint8_t* b = &bias[oc * 4];
            acc += static_cast<int32_t>(uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24);
          }
          if (with_second) acc += ew_operand(static_cast<int8_t>(second[at(plane, o.width, row, column, oc)]));
          out[(uint64_t{row} * o.width + column) * out_real + oc] = convert_out(acc, o);
        }
    store_cube(o, out);
  }

  // --- 11.7
  void element_wise() {
    require_written(kDpuList, sizeof kDpuList / sizeof kDpuList[0], "element-wise");
    Output o = output_registers();
    check((r(0x400C) & 1) == 1, "DPU_FEATURE_MODE_CFG FLYING_MODE is not set in an element-wise task");
    check((r(0x5044) & 1) == 1, "DPU_RDMA_RDMA_FEATURE_MODE_CFG FLYING_MODE is not set in an element-wise task");
    check(o.channels % 16 == 0 && o.real_channels == o.channels, "element-wise: ORIG_CHANNEL and CHANNEL must both be align(channels, 16) - 1");
    check((r(0x5034) & 1) == 0, "element-wise: ERDMA_DISABLE is set");
    check((r(0x4070) & 1) == 0 && bits(r(0x4070), 19, 16) == 2, "element-wise: DPU_EW_CFG is bypassed or not an addition");
    check(bits(r(0x5040), 31, 4) * 16ull == o.surface_bytes, "element-wise: EW_SURF_STRIDE differs from DST_SURF_STRIDE");
    const uint32_t bs = r(0x4040);
    check(!(bs & 1) && !(bs & 2) && !(bs & (1u << 8)) && bits(bs, 19, 16) == 2, "element-wise: DPU_BS_CFG must add the BS_ALU_CFG operand");
    const int64_t alu = static_cast<int32_t>(r(0x4044));
    const bool multiply = !(bs & (1u << 4));
    const int64_t mul = static_cast<int16_t>(bits(r(0x4048), 31, 16));
    const uint32_t mul_shift = bits(r(0x4048), 13, 8);
    const uint32_t surfaces = o.channels / 16;
    const std::vector<uint8_t> a = load_cube(r(0x5018), o.surface_bytes, o.width, o.height, surfaces);
    const std::vector<uint8_t> b = load_cube(r(0x5038), o.surface_bytes, o.width, o.height, surfaces);
    const uint64_t plane = uint64_t{o.height} * o.width * 16;
    std::vector<int8_t> out(uint64_t{o.height} * o.width * o.channels);
    for (uint32_t row = 0; row < o.height; ++row)
      for (uint32_t column = 0; column < o.width; ++column)
        for (uint32_t c = 0; c < o.channels; ++c) {
          int64_t v = static_cast<int8_t>(a[at(plane, o.width, row, column, c)]) + alu;
          if (multiply) v = (v * mul) >> mul_shift;
          v += ew_operand(static_cast<int8_t>(b[at(plane, o.width, row, column, c)]));
          out[(uint64_t{row} * o.width + column) * o.channels + c] = convert_out(v, o);
        }
    store_cube(o, out);
  }

  mutable std::mutex mutex_;
  std::string name_;
  uint32_t index_;
  Memory memory_;
  FakeInterruptLines* interrupts_;
  uint32_t line_;
  EventLog* log_;
  Space pc_, cna_, core_;

  bool powered_ = true, clocks_ = true;
  uint32_t version_ = 0x00010001, version_num_ = 0x20220310;
  bool op_en_ = false;
  uint32_t base_ = 0, amounts_ = 0, mask_ = 0, raw_ = 0, task_con_ = 0, task_dma_ = 0;
  std::map<uint16_t, uint32_t> file_;      // every register outside the PC, by core-window offset
  std::map<uint16_t, uint32_t> chain_;     // PC commands seen in list tails
  std::map<uint16_t, uint32_t> written_;   // how often the current list wrote each register
  std::vector<Access> writes_;             // the recent MMIO writes, for the start sequence
  std::vector<Command> commands_;
  std::vector<Access> accesses_;
  std::vector<Touch> touched_;
  std::vector<std::string> violations_, notes_;
  bool pending_ = false, pending_hangs_ = false, hold_ = false, fail_ = false;
  DmaError fail_error_ = DmaError::Read;
  uint32_t hang_ = 0, next_group_ = 0, last_mask_ = 0, fault_address_ = 0;
  uint32_t started_ = 0, completed_ = 0, faults_ = 0, resets_ = 0, stopped_running_ = 0;
};

}  // namespace drivertest
