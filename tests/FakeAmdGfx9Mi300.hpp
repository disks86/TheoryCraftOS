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

// A register BAR model of an MI300 part for the MI300 host tests (docs/Hardware/AMD/Vega.Mi300.md). No MI300 discovery image is
// published, so the segment bases are made up, one region per instance, far enough apart that no two instances share a word:
//   GC of physical XCC x:   segment 0 at 0x100000 + 0x10000 x, segment 1 at that + 0x2000
//   MMHUB of AID a:         0x200000 + 0x1000 a
//   SDMA physical engine d: 0x210000 + 0x200 d
//   OSSSYS (AID 0):         0x220000
//   NBIO 0:                 segment 0 at 0, 2 at 0x100, 5 at 0x10000, 8 at 0x20000 (1, 3, 4, 6, 7 unused here)
// An NBIO register of AID 1-3 is reached through PCIE_INDEX2/DATA2 (NBIO segment 0, 0x0E/0x0F/0x11); the model keeps those accesses
// in a map of SMN address to value.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Mmio.hpp"
#include "RegisterModel.hpp"

namespace amdgfx9mi300test {

using hardware::amd_gfx9::Mi300Bases;
using hardware::amd_gfx9::Mi300Block;
using hardware::amd_gfx9::Mi300Topology;
using hardware::amd_gfx9::reg::Reg;

constexpr uint32_t gc_base(uint32_t xcc, uint32_t segment) { return 0x100000u + 0x10000u * xcc + (segment ? 0x2000u : 0u); }
constexpr uint32_t mmhub_base(uint32_t aid) { return 0x200000u + 0x1000u * aid; }
constexpr uint32_t sdma_base(uint32_t engine) { return 0x210000u + 0x200u * engine; }
constexpr uint32_t kOsssysBase = 0x220000u;
constexpr uint32_t kNbioBases[9] = {0, 0, 0x100, 0, 0, 0x10000, 0, 0, 0x20000};
constexpr uint64_t kBarBytes = 4ull * 0x240000u;

inline Mi300Bases make_bases(const Mi300Topology& t) {
  Mi300Bases b;
  for (uint32_t x = 0; x < hardware::amd_gfx9::kMi300MaxXcc; ++x) {
    if (!((t.xcc_mask() >> x) & 1u)) continue;
    b.gc[x].count = 2;
    b.gc[x].base[0] = gc_base(x, 0);
    b.gc[x].base[1] = gc_base(x, 1);
  }
  for (uint32_t a = 0; a < hardware::amd_gfx9::kMi300MaxAid; ++a) {
    if (!((t.aid_mask() >> a) & 1u)) continue;
    b.mmhub[a].count = 1;
    b.mmhub[a].base[0] = mmhub_base(a);
  }
  for (uint32_t d = 0; d < hardware::amd_gfx9::kMi300MaxSdma; ++d) {
    if (!((t.sdma_mask() >> d) & 1u)) continue;
    b.sdma[d].count = 1;
    b.sdma[d].base[0] = sdma_base(d);
  }
  b.osssys.count = 1;
  b.osssys.base[0] = kOsssysBase;
  b.nbio.count = 9;
  for (uint32_t s = 0; s < 9; ++s) b.nbio.base[s] = kNbioBases[s];
  return b;
}

// Byte offsets of a register on an instance, the way the model is laid out.
inline uint64_t gc_byte(uint32_t xcc, Reg r) { return 4ull * (gc_base(xcc, r.segment) + r.offset); }
inline uint64_t mmhub_byte(uint32_t aid, Reg r) { return 4ull * (mmhub_base(aid) + r.offset); }
inline uint64_t sdma_byte(uint32_t engine, Reg r) { return 4ull * (sdma_base(engine) + r.offset); }
inline uint64_t oss_byte(Reg r) { return 4ull * (kOsssysBase + r.offset); }
inline uint64_t nbio_byte(Reg r) { return 4ull * (kNbioBases[r.segment] + r.offset); }

// The BAR with the indirect PCIE pair of NBIO 7.9 modelled.
class FakeMi300Gpu {
 public:
  FakeMi300Gpu() : bar("mi300", kBarBytes) {
    bar.define(4 * 0x0E).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      index_lo_ = static_cast<uint32_t>(v);
    });
    bar.define(4 * 0x11).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      index_hi_ = static_cast<uint32_t>(v);
    });
    bar.define(4 * 0x0F)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(mutex_);
          return smn_[address()];
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(mutex_);
          smn_[address()] = static_cast<uint32_t>(v);
        });
  }
  uint32_t smn(uint64_t address) {
    std::lock_guard<std::mutex> g(mutex_);
    auto it = smn_.find(address);
    return it == smn_.end() ? 0 : it->second;
  }
  bool smn_written(uint64_t address) {
    std::lock_guard<std::mutex> g(mutex_);
    return smn_.count(address) != 0;
  }
  void set_smn(uint64_t address, uint32_t value) {
    std::lock_guard<std::mutex> g(mutex_);
    smn_[address] = value;
  }

  drivertest::RegisterModel bar;

 private:
  uint64_t address() const { return (uint64_t{index_hi_} << 32) | index_lo_; }
  std::mutex mutex_;
  uint32_t index_lo_ = 0, index_hi_ = 0;
  std::map<uint64_t, uint32_t> smn_;
};

// SMN address of an NBIO register on AID a (Vega.Mi300.md 2.1).
inline uint64_t nbio_smn(uint32_t aid, Reg r) { return nbio_byte(r) + (uint64_t{aid & 3u} << 32) + (uint64_t{1} << 34); }

}  // namespace amdgfx9mi300test
