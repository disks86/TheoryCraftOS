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

// A model of the A2xx GPU for host tests, built on the shared RegisterModel from docs/Hardware/Qualcomm/AdrenoA2xx.md (4-7, 9, 10, 14) and nothing
// else: the microcode ports, the halt bit, the soft reset, the MH MMU walk through the flat table at MH_MMU_PT_BASE, and a CP that, when the ME runs
// with both images loaded, consumes the ring from RPTR to each WPTR written. It executes type-0 writes, type-2 fillers, CP_ME_INIT,
// CP_SET_PROTECTED_MODE, CP_WAIT_FOR_IDLE, CP_INDIRECT_BUFFER_PFD (walking the IB), CP_EVENT_WRITE CACHE_FLUSH_TS (the value written through the
// MMU), CP_INTERRUPT (RB_INT) and CP_DRAW_INDX_BIN (its index buffer read through the MMU). Protected mode (on after CP_SET_PROTECTED_MODE [1] when
// CP_ME_INIT dword 15 enabled it) drops a type-0 write below 0x200 and raises PROTECTED_MODE_ERROR (T0_PACKET_IN_IB inside an IB), the range the
// document tells a driver to assume (10). MASTER_INT_SIGNAL is computed from the three status registers and their enables; the ACK/CLEAR registers clear them.
//
// Physical addresses are host pointers: DmaArena hands out memory below 4 GiB, so a page-table entry's bits 31:12 name the host page directly.
//
// Faults the tests can inject: an IB that starts with CP_NOP [kHangMarker] stops the CP there (RPTR stays at the IB call, IB1_BASE/BUFSZ hold it) until a
// soft reset; `consume` false leaves the ring unread; `busy` keeps RBBM_STATUS.GUI_ACTIVE set; an access through an invalid entry raises
// MMU_PAGE_FAULT with MH_MMU_PAGE_FAULT set.
#pragma once
#include <stdint.h>
#include <cstring>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoA2xxGpu {
 public:
  static constexpr uint32_t kHangMarker = 0xDEADDEAD;
  static constexpr uint64_t kWindowBytes = 0x20000;

  struct Packet {
    uint32_t type;
    uint32_t opcode;   // type 3; type 0: the register
    std::vector<uint32_t> payload;
    bool in_ib;
  };

  FakeAdrenoA2xxGpu() : model("a2xx", kWindowBytes) {
    namespace reg = hardware::adreno_a2xx::reg;
    model.define(b(reg::kCpRbWptr)).on_write([this](uint64_t value) { on_wptr(static_cast<uint32_t>(value)); });
    model.define(b(reg::kCpRbRptr)).on_read([this](uint64_t) -> uint64_t { return rptr; });
    model.define(b(reg::kRbbmStatus)).on_read([this](uint64_t) -> uint64_t { return busy ? 0x80000000u : 0u; });
    model.define(b(reg::kCpMeRamWaddr)).on_write([this](uint64_t value) { me_address = static_cast<uint32_t>(value); me_words.clear(); });
    model.define(b(reg::kCpMeRamData)).on_write([this](uint64_t value) { me_words.push_back(static_cast<uint32_t>(value)); ++me_address; });
    model.define(b(reg::kCpPfpUcodeAddr)).on_write([this](uint64_t value) { pfp_address = static_cast<uint32_t>(value); pfp_words.clear(); });
    model.define(b(reg::kCpPfpUcodeData)).on_write([this](uint64_t value) { pfp_words.push_back(static_cast<uint32_t>(value)); ++pfp_address; });
    model.define(b(reg::kRbbmSoftReset)).on_write([this](uint64_t value) {
      if (value != 0) soft_reset(static_cast<uint32_t>(value));
    });
    model.define(b(reg::kMasterIntSignal)).on_read([this](uint64_t) -> uint64_t { return master_value(); });
    model.define(b(reg::kCpIntAck)).clears(b(reg::kCpIntStatus));
    model.define(b(reg::kMhInterruptClear)).clears(b(reg::kMhInterruptStatus));
    model.define(b(reg::kRbbmIntAck)).clears(b(reg::kRbbmIntStatus));
    model.define(b(0x0a4e)).on_write([this](uint64_t value) {   // MH_DEBUG_CTRL: 44 virtual, 45 physical address of the AXI error
      model.poke(b(0x0a4f), value == 44 ? axi_virtual : value == 45 ? axi_physical : 0);
    });
  }

  static constexpr uint64_t b(uint32_t dword) { return uint64_t{dword} * 4; }
  uint32_t value_of(uint32_t dword) const { return static_cast<uint32_t>(model.peek(b(dword))); }

  // --- Injected device events ---
  void raise_cp(uint32_t bits) { model.poke_bits(b(hardware::adreno_a2xx::reg::kCpIntStatus), bits); }
  void raise_mh(uint32_t bits) { model.poke_bits(b(hardware::adreno_a2xx::reg::kMhInterruptStatus), bits); }
  void raise_rbbm(uint32_t bits) { model.poke_bits(b(hardware::adreno_a2xx::reg::kRbbmIntStatus), bits); }

  // A host pointer for a GPU address through the table (nullptr: unmapped or outside the window, and a page fault is raised).
  uint8_t* translate(uint32_t address, bool write) {
    namespace reg = hardware::adreno_a2xx::reg;
    const uint32_t va_range = value_of(reg::kMhMmuVaRange);
    const uint32_t base = va_range & 0xFFFFF000u, regions = va_range & 0xFFF;
    const uint32_t table = value_of(reg::kMhMmuPtBase);
    if ((value_of(reg::kMhMmuConfig) & 1) == 0) return reinterpret_cast<uint8_t*>(uintptr_t{address});
    if (address < base || address - base >= regions * 65536u || table == 0) return fault(address, write);
    uint32_t entry = 0;
    std::memcpy(&entry, reinterpret_cast<const uint8_t*>(uintptr_t{table}) + uint64_t{(address - base) / 4096} * 4, 4);
    const bool allowed = write ? (entry & 1) != 0 : (entry & 2) != 0;
    if (!allowed) return fault(address, write);
    return reinterpret_cast<uint8_t*>(uintptr_t{(entry & 0xFFFFF000u) | (address & 0xFFFu)});
  }
  bool read32(uint32_t address, uint32_t* out) {
    uint8_t* p = translate(address, false);
    if (!p) return false;
    std::memcpy(out, p, 4);
    return true;
  }
  bool write32(uint32_t address, uint32_t value) {
    uint8_t* p = translate(address, true);
    if (!p) return false;
    std::memcpy(p, &value, 4);
    return true;
  }

  RegisterModel model;
  // State the tests look at.
  uint32_t rptr = 0;
  bool consume = true;
  bool busy = false;
  bool hung = false;
  uint32_t me_address = 0, pfp_address = 0;
  std::vector<uint32_t> me_words, pfp_words;
  std::vector<uint32_t> me_init;   // the last CP_ME_INIT payload
  std::vector<uint32_t> protected_mode;
  std::vector<Packet> packets;     // everything the CP executed since the last clear
  std::vector<uint32_t> resets;    // values written to RBBM_SOFT_RESET (non-zero)
  uint32_t axi_virtual = 0, axi_physical = 0;
  uint32_t expected_me_words = 0;  // 0: any non-empty upload starts the ME
  bool protect = false;
  uint32_t protection_faults = 0;
  uint32_t bin_draws = 0, bin_draw_faults = 0;

 private:
  uint8_t* fault(uint32_t address, bool write) {
    namespace reg = hardware::adreno_a2xx::reg;
    model.poke(b(reg::kMhMmuPageFault), (address & 0xFFFFF000u) | (write ? 2u : 0u));
    model.poke_bits(b(reg::kMhInterruptStatus), 4);
    return nullptr;
  }

  uint32_t master_value() {
    namespace reg = hardware::adreno_a2xx::reg;
    uint32_t master = 0;
    if (value_of(reg::kCpIntStatus) & value_of(reg::kCpIntCntl)) master |= 1u << 30;
    if (value_of(reg::kMhInterruptStatus) & value_of(reg::kMhInterruptMask)) master |= 1u << 5;
    if (value_of(reg::kRbbmIntStatus) & value_of(reg::kRbbmIntCntl)) master |= 1u << 31;
    return master;
  }

  void soft_reset(uint32_t value) {
    resets.push_back(value);
    rptr = 0;
    protect = false;
    hung = false;
    me_words.clear();
    pfp_words.clear();
  }

  bool running() const {
    namespace reg = hardware::adreno_a2xx::reg;
    const bool halted = (value_of(reg::kCpMeCntl) & 0x10000000u) != 0;
    const bool loaded = !me_words.empty() && !pfp_words.empty() && (expected_me_words == 0 || me_words.size() == expected_me_words);
    return !halted && loaded && consume && !hung;
  }

  uint32_t ring_dwords() const {
    const uint32_t bufsz = value_of(hardware::adreno_a2xx::reg::kCpRbCntl) & 0x3F;
    return bufsz >= 1 && bufsz <= 20 ? (2u << bufsz) : 0;   // 8 bytes << BUFSZ = 2 dwords << BUFSZ
  }
  bool ring_word(uint32_t position, uint32_t* out) {
    const uint32_t n = ring_dwords();
    if (n == 0) return false;
    return read32(value_of(hardware::adreno_a2xx::reg::kCpRbBase) + (position % n) * 4, out);
  }

  void on_wptr(uint32_t wptr) {
    const uint32_t n = ring_dwords();
    if (n == 0) return;
    while (running() && rptr != wptr % n) {
      uint32_t header = 0;
      if (!ring_word(rptr, &header)) return;
      const uint32_t type = header >> 30;
      uint32_t length = 1;
      if (type == 0 || type == 3) length = ((header >> 16) & 0x3FFF) + 2;
      std::vector<uint32_t> payload;
      for (uint32_t i = 1; i < length; ++i) {
        uint32_t v = 0;
        if (!ring_word(rptr + i, &v)) return;
        payload.push_back(v);
      }
      if (!execute(header, payload, false)) return;   // stopped inside (a hang): RPTR stays at this packet
      rptr = (rptr + length) % n;
    }
  }

  // False when the CP stopped (hang).
  bool execute(uint32_t header, const std::vector<uint32_t>& payload, bool in_ib) {
    namespace reg = hardware::adreno_a2xx::reg;
    const uint32_t type = header >> 30;
    if (type == 2) {
      packets.push_back({2, 0, {}, in_ib});
      return true;
    }
    if (type == 0) {
      const uint32_t first = header & 0x7FFF;
      const bool same = (header & 0x8000) != 0;
      if (protect && first < 0x200) {
        ++protection_faults;
        model.poke_bits(b(reg::kCpIntStatus), in_ib ? 1u << 23 : 1u << 25);
        packets.push_back({0, first, payload, in_ib});
        return true;
      }
      for (uint32_t i = 0; i < payload.size(); ++i) model.poke(b(same ? first : first + i), payload[i]);
      packets.push_back({0, first, payload, in_ib});
      return true;
    }
    if (type != 3) return true;
    const uint32_t opcode = (header >> 8) & 0xFF;
    packets.push_back({3, opcode, payload, in_ib});
    switch (opcode) {
      case 0x48: me_init = payload; break;                                  // CP_ME_INIT
      case 0x5f:                                                            // CP_SET_PROTECTED_MODE
        protected_mode.push_back(payload.empty() ? 0 : payload[0]);
        protect = !payload.empty() && payload[0] != 0 && me_init.size() > 15 && me_init[15] != 0;
        break;
      case 0x34: {                                                          // CP_DRAW_INDX_BIN: the DMA form reads its indices
        ++bin_draws;
        if (payload.size() >= 6 && ((payload[1] >> 6) & 3) == 0) {
          for (uint32_t at = 0; at < payload[5]; at += 4) {
            uint32_t v = 0;
            if (!read32(payload[4] + at, &v)) {
              ++bin_draw_faults;
              break;
            }
          }
        }
        break;
      }
      case 0x37: {                                                          // CP_INDIRECT_BUFFER_PFD
        if (payload.size() < 2) return true;
        return run_ib(payload[0], payload[1]);
      }
      case 0x46:                                                            // CP_EVENT_WRITE
        if (payload.size() >= 3 && (payload[0] & 0xFF) == 4) (void)write32(payload[1], payload[2]);
        break;
      case 0x40:                                                            // CP_INTERRUPT
        if (!payload.empty() && (payload[0] & 0x80000000u)) model.poke_bits(b(reg::kCpIntStatus), 0x80000000u);
        break;
      default: break;
    }
    return true;
  }

  bool run_ib(uint32_t address, uint32_t dwords) {
    namespace reg = hardware::adreno_a2xx::reg;
    model.poke(b(reg::kCpIb1Base), address);
    model.poke(b(reg::kCpIb1Bufsz), dwords);
    uint32_t at = 0;
    while (at < dwords) {
      uint32_t header = 0;
      if (!read32(address + at * 4, &header)) return true;   // a page fault: the IB is abandoned (the MH interrupt says why)
      const uint32_t type = header >> 30;
      uint32_t length = type == 0 || type == 3 ? ((header >> 16) & 0x3FFF) + 2 : 1;
      std::vector<uint32_t> payload;
      for (uint32_t i = 1; i < length && at + i < dwords; ++i) {
        uint32_t v = 0;
        if (!read32(address + (at + i) * 4, &v)) return true;
        payload.push_back(v);
      }
      if (type == 3 && ((header >> 8) & 0xFF) == 0x10 && !payload.empty() && payload[0] == kHangMarker) {
        hung = true;
        return false;
      }
      if (!execute(header, payload, true)) return false;
      at += length;
    }
    model.poke(b(reg::kCpIb1Bufsz), 0);
    return true;
  }
};

}  // namespace drivertest
