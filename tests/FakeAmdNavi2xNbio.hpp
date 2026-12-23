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

// A register BAR with the two indirect spaces of a GFX10.3 NBIO (docs/Hardware/AMD/Navi2x.md 7.2.1): the RSMU port pair at 0x50 / 0x54
// and the SMN pair PCIE_INDEX2 / PCIE_DATA2 at 0x38 / 0x3C. Each indirect space is a map from byte address to value; every access is
// logged in order so a test can check the index write, the read-backs and the data access.
#pragma once
#include <map>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace navi2xtest {

class FakeNbio {
 public:
  struct PortAccess {
    bool write;
    uint64_t address;   // byte address written to the index register
    uint32_t value;
  };

  explicit FakeNbio(uint64_t bar_bytes = 0x80000) : bar("bar", bar_bytes) {
    bar.define(0x50).on_write([this](uint64_t v) { port_index_ = v; });
    bar.define(0x54)
        .on_read([this](uint64_t) -> uint64_t {
          const uint32_t value = dead_ ? 0xFFFFFFFFu : port[port_index_];
          port_log.push_back({false, port_index_, value});
          return value;
        })
        .on_write([this](uint64_t v) {
          port[port_index_] = static_cast<uint32_t>(v);
          port_log.push_back({true, port_index_, static_cast<uint32_t>(v)});
        });
    bar.define(0x38).on_write([this](uint64_t v) { smn_index_ = v; });
    bar.define(0x3C)
        .on_read([this](uint64_t) -> uint64_t { return dead_ ? 0xFFFFFFFFu : smn[smn_index_]; })
        .on_write([this](uint64_t v) {
          smn[smn_index_] = static_cast<uint32_t>(v);
          smn_writes.push_back({true, smn_index_, static_cast<uint32_t>(v)});
        });
  }
  // The port register at dword index `reg` (the RSMU index takes 4 x reg).
  uint32_t& port_reg(uint32_t reg) { return port[uint64_t{reg} * 4]; }
  void set_dead(bool dead) {
    dead_ = dead;
    bar.set_dead(dead);
  }
  std::vector<PortAccess> port_writes() const {
    std::vector<PortAccess> out;
    for (const PortAccess& a : port_log)
      if (a.write) out.push_back(a);
    return out;
  }

  drivertest::RegisterModel bar;
  std::map<uint64_t, uint32_t> port;
  std::map<uint64_t, uint32_t> smn;
  std::vector<PortAccess> port_log;
  std::vector<PortAccess> smn_writes;

 private:
  uint64_t port_index_ = 0, smn_index_ = 0;
  bool dead_ = false;
};

}  // namespace navi2xtest
