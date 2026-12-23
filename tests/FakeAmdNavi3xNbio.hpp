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

// Host tests only: a model of the register BAR of a GC 11 part as NBIO sees it (Navi3x.md 4, 6): the BAR itself (a RegisterModel of
// 1 MiB) with the model's PCIe index/data pair and PCIe-port pair answering from two indirect spaces (maps of byte address to value), so
// that a register beyond the BAR lands in `indirect` and a GDC0 range in `port`. The segment bases are chosen so that the strap, aperture
// and HDP registers of segment 2 are direct and the S2A entries, the PCIe link registers and the GDC0 ranges are indirect.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdNavi3xNbio {
 public:
  static constexpr uint64_t kBarBytes = 0x100000;
  // NBIO segment bases (dwords): 0 and 1 hold the index/data pairs, 2 the RCC/BIF block, 3 the S2A / GDC0 block, 5 the link registers.
  static constexpr uint32_t kBases[6] = {0x0000, 0x0014, 0x0D20, 0x00010400, 0x0241B000, 0x04040000};

  explicit FakeAmdNavi3xNbio(hardware::amd_navi3x::NbioModel model) : bar("bar", kBarBytes), regs(hardware::amd_navi3x::nbio_registers(model)) {
    using hardware::amd_navi3x::present;
    if (present(regs.pcie_index)) pair(word(regs.pcie_index), word(regs.pcie_data), &indirect);
    if (present(regs.port_index)) pair(word(regs.port_index), word(regs.port_data), &port);
  }

  static uint32_t word(hardware::amd_navi3x::reg::Reg r) { return kBases[r.segment] + r.index; }
  static uint64_t byte(hardware::amd_navi3x::reg::Reg r) { return uint64_t{word(r)} * 4; }

  // The value of a register wherever it lives (BAR, or the indirect space by its byte address).
  uint32_t value(hardware::amd_navi3x::reg::Reg r) {
    const uint64_t b = byte(r);
    if (b < kBarBytes) return static_cast<uint32_t>(bar.peek(b));
    std::lock_guard<std::mutex> guard(mutex_);
    return indirect[b];
  }
  void set(hardware::amd_navi3x::reg::Reg r, uint32_t v) {
    const uint64_t b = byte(r);
    if (b < kBarBytes) {
      bar.poke(b, v);
      return;
    }
    std::lock_guard<std::mutex> guard(mutex_);
    indirect[b] = v;
  }
  uint32_t port_value(hardware::amd_navi3x::reg::Reg r) {
    std::lock_guard<std::mutex> guard(mutex_);
    return port[byte(r)];
  }
  void set_port(hardware::amd_navi3x::reg::Reg r, uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex_);
    port[byte(r)] = v;
  }
  // Writes that reached each indirect space, in order (byte address, value).
  std::vector<std::pair<uint64_t, uint32_t>> indirect_writes() {
    std::lock_guard<std::mutex> guard(mutex_);
    return indirect_log;
  }
  std::vector<std::pair<uint64_t, uint32_t>> port_writes() {
    std::lock_guard<std::mutex> guard(mutex_);
    return port_log;
  }
  size_t total_writes() { return bar.write_count(); }

  RegisterModel bar;
  const hardware::amd_navi3x::NbioRegisters& regs;
  std::map<uint64_t, uint32_t> indirect, port;
  std::vector<std::pair<uint64_t, uint32_t>> indirect_log, port_log;

 private:
  void pair(uint32_t index_word, uint32_t data_word, std::map<uint64_t, uint32_t>* space) {
    const uint64_t index = uint64_t{index_word} * 4, data = uint64_t{data_word} * 4;
    std::vector<std::pair<uint64_t, uint32_t>>* log = space == &indirect ? &indirect_log : &port_log;
    bar.define(data)
        .on_read([this, index, space](uint64_t) -> uint64_t {
          const uint64_t at = bar.peek(index);
          std::lock_guard<std::mutex> guard(mutex_);
          return (*space)[at];
        })
        .on_write([this, index, space, log](uint64_t v) {
          const uint64_t at = bar.peek(index);
          std::lock_guard<std::mutex> guard(mutex_);
          (*space)[at] = static_cast<uint32_t>(v);
          log->emplace_back(at, static_cast<uint32_t>(v));
        });
  }

  std::mutex mutex_;
};

}  // namespace drivertest
