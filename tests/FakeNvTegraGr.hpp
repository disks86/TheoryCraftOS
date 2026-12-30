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

// Host tests only: the Tegra K1/X1/X2 GPU's graphics engine as GR init and the golden context see it (docs/Hardware/Nvidia/Tegra.md 11.4,
// MaxwellPascal.md 7.9, 7.10, 11.1, 11.4, NVE0Kepler.md 11.5), on the BAR0 model of FakeNvFalcon.hpp with the FECS/GPCCS firmware model of
// FakeNvFalconGr.hpp. Written from the documents with literal offsets.
//
// What it does:
// - The unit counts: 0x409604 (GPCs bits 4:0, Kepler ROPs bits 20:16), 0x12006c (GM200+ ROPs / LTCs), 0x502608 + 0x8000 g (TPCs),
//   0x500c30 + 0x8000 g + 4 p (PPC TPC masks), set by the constructor from a topology.
// - The LTC counts NvTegraGpuUnits::ltc_init reads (one LTC, one slice), so the L2 side of the ZBC tables can be written.
// - 0x404170 (front-end power): a write of 0x12 or 0x10 reads back without its busy bit 4 (unless `fe_stuck`).
// - 0x400700 (GR status): bit 2 (bundle busy) reads set for `bundle_busy_reads` reads after each bundle address write (forever with `bundle_stuck`).
// - GR busy: 0x40060c bit 0 reads `gr_busy`; PMC_ENABLE bit 12 is set by the constructor, so idle depends on 0x40060c and the FIFO engine status.
// - The golden save (FECS method 0x09): the FECS model answers; when the host reads the answer, this model fills the context image the instance's context pointer names with a
//   pattern (`golden_seed`), as the firmware would save the context there. Addresses are bus addresses (no IOMMU in these tests): the context
//   pointer's VA is the context buffer's GPU address.
// - Bundles and methods are recorded as they are pushed through their ports (0x400200 with the last 0x400204; 0x404488 with the last 0x40448c),
//   and a bundle pushed while 0x400208 bit 31 is clear is a violation.
//
// Assumptions of this model:
//   A1. Scrubbing (0x40910c / 0x41a10c bits 2:1) is done by the time GR init looks (FakeNvFalcon's DMACTL model).
//   A2. The context switch "in progress" bit of the FIFO engine status (0x002640 bit 15) is clear unless `ctxsw_busy`.
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeNvFalconGr.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace drivertest {

class FakeNvTegraGr {
 public:
  struct Topology {
    uint32_t gpcs = 1;
    uint32_t tpcs[4] = {1, 0, 0, 0};
    uint32_t ppc_masks[4] = {1, 0, 0, 0};
    uint32_t rops = 1;
  };

  FakeNvTegraGr(FakeNvGpu& gpu, bool kepler, const Topology& t) : gpu_(gpu), firmware(gpu, FakeNvFalconGr::Firmware::External) {
    RegisterModel& bar = gpu_.bar;
    bar.poke(0x409604, t.gpcs | (kepler ? t.rops << 16 : 0));
    bar.poke(0x12006c, t.rops);
    for (uint32_t g = 0; g < t.gpcs && g < 4; ++g) {
      bar.poke(0x502608 + 0x8000 * g, t.tpcs[g]);
      bar.poke(0x500c30 + 0x8000 * g, t.ppc_masks[g]);
    }
    // One LTC with one slice (GK20A: FBP count 0x022438, disable mask 0x022554, slices 0x17e8dc; GM20B/GP10B: 0x12006c, CBC_PARAM 0x17e280).
    bar.poke(0x022438, 1);
    bar.poke(0x17e8dc, 1u << 28);
    bar.poke(0x17e280, 1u << 28);
    bar.poke(0x000200, 0x1000);   // PGRAPH enabled
    bar.define(0x404170).on_write([this](uint64_t v) {
      if (!fe_stuck) gpu_.bar.poke(0x404170, v & ~0x10ull);
    });
    bar.define(0x400700).on_read([this](uint64_t v) -> uint64_t {
      std::lock_guard<std::mutex> guard(m_);
      if (bundle_stuck || busy_left_ > 0) {
        if (busy_left_ > 0) --busy_left_;
        return v | 0x4;
      }
      return v & ~0x4ull;
    });
    bar.define(0x40060c).on_read([this](uint64_t v) -> uint64_t { return gr_busy ? (v | 1) : (v & ~1ull); });
    bar.define(0x002640).on_read([this](uint64_t v) -> uint64_t { return ctxsw_busy ? (v | 0x8000) : (v & ~0x8000ull); });
    bar.define(0x400200).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      if ((gpu_.bar.peek(0x400208) & 0x80000000u) == 0) violations_.push_back("bundle outside the bundle-port window");
      bundles_.push_back({static_cast<uint32_t>(v), static_cast<uint32_t>(gpu_.bar.peek(0x400204))});
      busy_left_ = bundle_busy_reads;
    });
    bar.define(0x404488).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(m_);
      methods_.push_back({static_cast<uint32_t>(v), static_cast<uint32_t>(gpu_.bar.peek(0x40448c))});
    });
    // After the FECS model answered a golden save (CC_SCRATCH[0] bit 0), the context image is "saved" when the host polls the result.
    bar.define(0x409800).on_read([this](uint64_t v) {
      if (v & 1) save_golden();
      return v;
    });
  }

  struct Pair {
    uint32_t address, data;
  };
  std::vector<Pair> bundles() const { std::lock_guard<std::mutex> guard(m_); return bundles_; }
  std::vector<Pair> methods() const { std::lock_guard<std::mutex> guard(m_); return methods_; }
  std::vector<std::string> violations() const {
    std::vector<std::string> all = firmware.violations();
    std::lock_guard<std::mutex> guard(m_);
    all.insert(all.end(), violations_.begin(), violations_.end());
    return all;
  }
  uint32_t saves() const { std::lock_guard<std::mutex> guard(m_); return saves_; }

  bool fe_stuck = false, bundle_stuck = false, gr_busy = false, ctxsw_busy = false;
  uint32_t bundle_busy_reads = 1;
  uint8_t golden_seed = 0x5a;
  // The instance block of the channel FECS was bound to (bus address), as the bind word gave it.
  uint64_t bound_instance() const {
    const uint32_t word = firmware.bound();
    return uint64_t{word & 0x0fffffffu} << 12;
  }

 private:
  void save_golden() {
    uint32_t golden_methods = 0;
    for (const uint32_t m : firmware.methods()) golden_methods += m == 0x09;
    {
      std::lock_guard<std::mutex> guard(m_);
      if (golden_methods <= saves_) return;   // this save was already made
    }
    const uint32_t word = firmware.bound();
    if ((word & 0x80000000u) == 0) return;
    const uint8_t* block = hardware::driver::dma_pointer(bound_instance());
    const uint32_t lo = uint32_t{block[0x210]} | (uint32_t{block[0x211]} << 8) | (uint32_t{block[0x212]} << 16) | (uint32_t{block[0x213]} << 24);
    const uint32_t hi = block[0x214];
    if ((lo & 0x4) == 0) {
      std::lock_guard<std::mutex> guard(m_);
      violations_.push_back("golden save without a virtual context pointer");
      return;
    }
    const uint64_t image = (uint64_t{hi} << 32) | (lo & ~0xfffu);
    uint8_t* bytes = hardware::driver::dma_pointer(image);
    // The header words the host wrote stay; the rest of the image is the saved state.
    for (uint32_t i = 0x100; i < firmware.context_size; ++i) bytes[i] = static_cast<uint8_t>(golden_seed + i);
    std::lock_guard<std::mutex> guard(m_);
    ++saves_;
  }

  FakeNvGpu& gpu_;

 public:
  FakeNvFalconGr firmware;

 private:
  mutable std::mutex m_;
  std::vector<Pair> bundles_, methods_;
  std::vector<std::string> violations_;
  uint32_t busy_left_ = 0;
  uint32_t saves_ = 0;
};

}  // namespace drivertest
