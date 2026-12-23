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

// A model of the two SDMA engines for the AmdPolaris host tests, written from docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.1, 13.2 and
// the Commands companion section 3. It is not an SDMA engine: it runs the packets the kernel ring uses, synchronously, when the write
// pointer is published, from the registers the driver programmed in FakeAmdPolarisGpu:
//  - an engine runs only when SDMA0_F32_CNTL.HALT is clear and SDMA0_GFX_RB_CNTL.RB_ENABLE is set; ring base RB_BASE/RB_BASE_HI, size
//    2^RB_SIZE dwords; it reads from SDMA0_GFX_RB_RPTR (a byte offset) to the published byte offset and then writes the read pointer
//    back to the register and, with RPTR_WRITEBACK_ENABLE, to the slot at RPTR_ADDR_HI/LO;
//  - addresses are GPU (MC) addresses inside the GART window, translated page by page through the driver's AmdPolarisGart;
//  - packets: NOP (with the burst count), COPY LINEAR, WRITE LINEAR, INDIRECT (VMID 0 only), FENCE, TRAP, POLL_REGMEM (the memory form is
//    evaluated once; the register forms complete at once), CONST_FILL, SRBM_WRITE. Anything else stops the engine and is counted.
//  - `stalled`: the engine takes nothing (the ring fills up); `drop_fences`: FENCE packets write nothing.
// Publishing: FakeAmdPolarisSdmaDoorbells (the doorbell BAR: slots 0x1E0, 0x1E1), FakeAmdPolarisSdmaBar (Topaz: a write of
// SDMA0_GFX_RB_WPTR), or poll() (SR-IOV: the shadow at RB_WPTR_POLL_ADDR while RB_WPTR_POLL_CNTL.ENABLE is set).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <mutex>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVm.hpp"

namespace fakepolaris {

namespace sdma = hardware::amd_polaris::sdma;

class FakeAmdPolarisSdmaEngine {
 public:
  using Translate = std::function<Optional<uint64_t>(uint64_t page)>;
  FakeAmdPolarisSdmaEngine(FakeAmdPolarisGpu& gpu, hardware::amd_polaris::AmdPolarisGart& gart)
      : FakeAmdPolarisSdmaEngine(gpu, Translate([&gart](uint64_t page) { return gart.translate(page); })) {}
  // A translation the test supplies (a GART that exists only once the driver has started, AmdPolarisEnginesTest).
  FakeAmdPolarisSdmaEngine(FakeAmdPolarisGpu& gpu, Translate translate) : gpu_(gpu), translate_(std::move(translate)) {}

  bool stalled = false;
  bool drop_fences = false;
  std::function<void(uint32_t engine)> on_trap;   // called for every TRAP (e.g. to put an IH entry into the ring)

  uint32_t traps(uint32_t engine) { std::lock_guard<std::mutex> g(m_); return traps_[engine & 1]; }
  uint32_t unknown_packets() { std::lock_guard<std::mutex> g(m_); return unknown_; }
  uint32_t failed_polls() { std::lock_guard<std::mutex> g(m_); return failed_polls_; }
  uint32_t runs(uint32_t engine) { std::lock_guard<std::mutex> g(m_); return runs_[engine & 1]; }
  uint32_t indirect_buffers() { std::lock_guard<std::mutex> g(m_); return ibs_; }
  std::vector<uint32_t> opcodes() { std::lock_guard<std::mutex> g(m_); return opcodes_; }
  uint32_t bad_addresses() { std::lock_guard<std::mutex> g(m_); return bad_addresses_; }

  // The engine took the published byte offset `wptr_bytes`.
  void run(uint32_t engine, uint32_t wptr_bytes) {
    std::vector<uint32_t> traps;
    {
      std::lock_guard<std::mutex> g(m_);
      run_locked(engine & 1, wptr_bytes, traps);
    }
    for (const uint32_t e : traps) {
      if (on_trap) on_trap(e);
    }
  }
  // SR-IOV: the engine looks at its polled shadow.
  void poll(uint32_t engine) {
    const uint32_t base = engine * 0x200;
    if ((gpu_.peek(reg::kSdma0GfxRbWptrPollCntl + base) & 1) == 0) return;
    const uint64_t address = (uint64_t{gpu_.peek(reg::kSdma0GfxRbWptrPollAddrHi + base)} << 32) |
                             (gpu_.peek(reg::kSdma0GfxRbWptrPollAddrLo + base) & ~3u);
    uint32_t value = 0;
    if (!read_dword(address, &value)) return;
    run(engine, value);
  }

  // GPU memory through the GART (true when mapped).
  bool read_dword(uint64_t address, uint32_t* value) {
    uint8_t* p = pointer(address);
    if (!p || (address & 3)) return false;
    *value = __atomic_load_n(reinterpret_cast<uint32_t*>(p), __ATOMIC_ACQUIRE);   // the device's access is one 32-bit access
    return true;
  }
  bool write_dword(uint64_t address, uint32_t value) {
    uint8_t* p = pointer(address);
    if (!p || (address & 3)) return false;
    __atomic_store_n(reinterpret_cast<uint32_t*>(p), value, __ATOMIC_RELEASE);
    return true;
  }

 private:
  uint8_t* pointer(uint64_t address) {
    const Optional<uint64_t> page = translate_(address & ~uint64_t{4095});
    if (!page.has_value()) {
      ++bad_addresses_;
      return nullptr;
    }
    return hardware::driver::dma_pointer(page.value() + (address & 4095));
  }

  void run_locked(uint32_t engine, uint32_t wptr_bytes, std::vector<uint32_t>& traps) {
    const uint32_t base = engine * 0x200;
    if (stalled) return;
    if ((gpu_.peek(reg::kSdma0F32Cntl + base) & 1) != 0) return;
    const uint32_t rb_cntl = gpu_.peek(reg::kSdma0GfxRbCntl + base);
    if ((rb_cntl & 1) == 0) return;
    ++runs_[engine];
    const uint32_t dwords = 1u << ((rb_cntl >> 1) & 0x1F);
    const uint64_t ring = (uint64_t{gpu_.peek(reg::kSdma0GfxRbBase + base)} << 8) | (uint64_t{gpu_.peek(reg::kSdma0GfxRbBaseHi + base)} << 40);
    uint32_t rptr = (gpu_.peek(reg::kSdma0GfxRbRptr + base) >> 2) & (dwords - 1);
    const uint32_t wptr = (wptr_bytes >> 2) & (dwords - 1);
    auto fetch = [&](uint32_t& position) {
      uint32_t word = 0;
      read_dword(ring + uint64_t{position} * 4, &word);
      position = (position + 1) & (dwords - 1);
      return word;
    };
    while (rptr != wptr) {
      if (!execute(engine, [&] { return fetch(rptr); }, traps)) break;
    }
    gpu_.poke(reg::kSdma0GfxRbRptr + base, rptr << 2);
    if (rb_cntl & (1u << 12)) {
      const uint64_t slot = (uint64_t{gpu_.peek(reg::kSdma0GfxRbRptrAddrHi + base)} << 32) | (gpu_.peek(reg::kSdma0GfxRbRptrAddrLo + base) & ~3u);
      write_dword(slot, rptr << 2);
    }
  }

  // One packet; false stops the engine.
  // (std::function, not a template: INDIRECT calls this again with another fetch, which would instantiate without end.)
  bool execute(uint32_t engine, const std::function<uint32_t()>& fetch, std::vector<uint32_t>& traps) {
    const uint32_t header = fetch();
    const uint32_t op = header & 0xFF, sub = (header >> 8) & 0xFF;
    opcodes_.push_back(op);
    auto address = [&] {
      const uint64_t lo = fetch();
      return lo | (uint64_t{fetch()} << 32);
    };
    switch (op) {
      case sdma::kOpNop: {
        const uint32_t count = (header >> 16) & 0x3FFF;
        for (uint32_t i = 0; i < count; ++i) fetch();
        return true;
      }
      case sdma::kOpWrite: {
        if (sub != 0) break;
        const uint64_t destination = address();
        const uint32_t count = fetch();
        for (uint32_t i = 0; i < count; ++i) write_dword(destination + 4ull * i, fetch());
        return true;
      }
      case sdma::kOpCopy: {
        if (sub != 0) break;
        const uint32_t bytes = fetch() & 0x3FFFFF;
        fetch();
        const uint64_t source = address(), destination = address();
        for (uint32_t i = 0; i < bytes; ++i) {
          uint8_t* s = pointer(source + i);
          uint8_t* d = pointer(destination + i);
          if (s && d) __atomic_store_n(d, __atomic_load_n(s, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
        }
        return true;
      }
      case sdma::kOpConstFill: {
        const uint64_t destination = address();
        const uint32_t pattern = fetch(), bytes = fetch();
        for (uint32_t i = 0; i + 4 <= bytes; i += 4) write_dword(destination + i, pattern);
        return true;
      }
      case sdma::kOpFence: {
        const uint64_t destination = address();
        const uint32_t value = fetch();
        if (!drop_fences) write_dword(destination, value);
        return true;
      }
      case sdma::kOpTrap:
        fetch();
        ++traps_[engine];
        traps.push_back(engine);
        return true;
      case sdma::kOpPollRegmem: {
        const bool memory = (header >> 31) & 1;
        const uint32_t function = (header >> 28) & 7;
        const uint64_t where = address();
        const uint32_t reference = fetch(), mask = fetch();
        fetch();
        if (memory && function == 3) {
          uint32_t value = 0;
          if (!read_dword(where & ~uint64_t{3}, &value) || (value & mask) != reference) ++failed_polls_;
        }
        return true;
      }
      case sdma::kOpIndirect: {
        const uint32_t vmid = (header >> 16) & 0xF;
        const uint64_t ib = address() & ~uint64_t{31};
        const uint32_t length = fetch() & 0xFFFFF;
        fetch();
        fetch();
        if (vmid != 0) {
          ++unknown_;
          return false;
        }
        ++ibs_;
        uint32_t index = 0;
        const std::function<uint32_t()> ib_fetch = [&] {
          uint32_t word = 0;
          read_dword(ib + 4ull * index++, &word);
          return word;
        };
        while (index < length) {
          if (!execute(engine, ib_fetch, traps)) return false;
        }
        return true;
      }
      case sdma::kOpSrbmWrite: {
        const uint32_t index = fetch(), value = fetch();
        gpu_.poke(index & 0xFFFF, value);
        return true;
      }
      default:
        break;
    }
    ++unknown_;
    return false;
  }

  FakeAmdPolarisGpu& gpu_;
  Translate translate_;
  std::mutex m_;
  uint32_t traps_[2] = {}, runs_[2] = {};
  uint32_t unknown_ = 0, failed_polls_ = 0, ibs_ = 0, bad_addresses_ = 0;
  std::vector<uint32_t> opcodes_;
};

// The doorbell BAR: a write to slot 0x1E0 or 0x1E1 runs that engine (if its SDMA0_GFX_DOORBELL has ENABLE and that OFFSET).
class FakeAmdPolarisSdmaDoorbells final : public hardware::driver::IRegisterSpace {
 public:
  FakeAmdPolarisSdmaDoorbells(FakeAmdPolarisGpu& gpu, FakeAmdPolarisSdmaEngine& engine) : gpu_(gpu), engine_(engine) {}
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
    for (uint32_t engine = 0; engine < 2; ++engine) {
      const uint32_t doorbell = gpu_.peek(reg::kSdma0GfxDoorbell + engine * 0x200);
      if ((doorbell & (1u << 28)) && (doorbell & 0x1FFFFF) == slot) engine_.run(engine, static_cast<uint32_t>(value));
    }
  }
  uint64_t length() const override { return 4096; }
  std::vector<std::pair<uint32_t, uint32_t>> writes() { std::lock_guard<std::mutex> g(m_); return writes_; }
  uint32_t violations() { std::lock_guard<std::mutex> g(m_); return violations_; }

 private:
  FakeAmdPolarisGpu& gpu_;
  FakeAmdPolarisSdmaEngine& engine_;
  std::mutex m_;
  uint32_t slots_[1024] = {};
  uint32_t violations_ = 0;
  std::vector<std::pair<uint32_t, uint32_t>> writes_;
};

// The register BAR seen by a Topaz driver: FakeAmdPolarisGpu, with a write of SDMA0/1_GFX_RB_WPTR running that engine.
class FakeAmdPolarisSdmaBar final : public hardware::driver::IRegisterSpace {
 public:
  FakeAmdPolarisSdmaBar(FakeAmdPolarisGpu& gpu, FakeAmdPolarisSdmaEngine& engine) : gpu_(gpu), engine_(engine) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return gpu_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    gpu_.write(offset, bytes, value);
    const uint32_t index = static_cast<uint32_t>(offset / 4);
    for (uint32_t engine = 0; engine < 2; ++engine) {
      if (index == reg::kSdma0GfxRbWptr + engine * 0x200) engine_.run(engine, static_cast<uint32_t>(value));
    }
  }
  uint64_t length() const override { return gpu_.length(); }

 private:
  FakeAmdPolarisGpu& gpu_;
  FakeAmdPolarisSdmaEngine& engine_;
};

}  // namespace fakepolaris
