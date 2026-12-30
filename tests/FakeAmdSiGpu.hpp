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

// A model of the register BAR of a GFX6 / GFX7 GPU for the AmdSi host tests (docs/Hardware/AMD/SouthernSeaIslands.md section 6):
//   - the 256 KiB direct window (a RegisterModel), with MM_INDEX / MM_DATA reaching a second store for offsets beyond it;
//   - the index/data spaces of 6.2 (SMC with auto-increment, PCIE, PCIE port, PIF PHY, CG, UVD context, DIDT, MC I/O debug), each a store
//     of its own, indexed with the width the document gives;
//   - the GFX6 ROM pair (index once, then consecutive dwords);
//   - an SMC that answers the mailbox: a message written to SMC_MESSAGE_0 clears SMC_RESP_0, which then reads `smc_reply` after
//     `smc_reply_after` reads (0 forever with smc_reply = 0).
// Every access is visible through the RegisterModel's logs; the side stores have their own logs of the index/data pairs.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include <stdlib.h>
#include "Allocators/IAllocator.hpp"
#include "RegisterModel.hpp"

namespace amdsitest {

// malloc behind IAllocator, with failure injection: the allocation numbered `fail_at` (0 = the first) and every later one fail while
// `fail_at` is not -1.
class TestAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return take() ? malloc(size ? size : 1) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!take()) return nullptr;
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
  int64_t fail_at = -1;
  int64_t count = 0;

 private:
  bool take() { return fail_at < 0 || count++ < fail_at; }
};

enum class Gen { Gfx6, Gfx7 };

class FakeAmdSiGpu {
 public:
  static constexpr uint64_t kWindow = 0x40000;

  explicit FakeAmdSiGpu(Gen gen) : bar("amdsi", kWindow), gen_(gen) {
    // MM_INDEX / MM_DATA.
    bar.define(0x4).on_read([this](uint64_t) { return far_read(bar.peek(0x0)); }).on_write([this](uint64_t v) { far_write(bar.peek(0x0), v); });
    // SMC: auto-increment in SMC_IND_ACCESS_CNTL bit 0.
    const uint64_t cntl = gen == Gen::Gfx6 ? 0x228 : 0x240;
    smc_cntl_ = cntl;
    bar.define(0x204)
        .on_read([this](uint64_t) {
          const uint32_t index = static_cast<uint32_t>(bar.peek(0x200));
          const uint32_t value = smc_get(index);
          step_smc_index(index);
          return uint64_t{value};
        })
        .on_write([this](uint64_t v) {
          const uint32_t index = static_cast<uint32_t>(bar.peek(0x200));
          smc_set(index, static_cast<uint32_t>(v));
          step_smc_index(index);
        });
    // The other pairs.
    if (gen == Gen::Gfx6) {
      pair(0x30, 0x34, pcie, 0xFFFFFFFF);
      pair(0x38, 0x3C, pcie_port, 0xFF);
      pair(0x8, 0xC, pif0, 0xFFFF);
      pair(0x10, 0x14, pif1, 0xFFFF);
      pair(0x8F8, 0x8FC, cg, 0xFFFF);
      // ROM.
      bar.define(0xA8).on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(mutex_); rom_at_ = static_cast<uint32_t>(v); });
      bar.define(0xAC).on_read([this](uint64_t) {
        std::lock_guard<std::mutex> g(mutex_);
        return uint64_t{rom_word_locked()};
      });
    } else {
      pair(0x38, 0x3C, pcie, 0xFFFFFFFF);
      pair(0xCA00, 0xCA04, didt, 0xFFFFFFFF);
      // The ROM pair inside the SMC space (AtomBios.md 5.2, 7.1.2): ixROM_INDEX sets the byte address, each read of ixROM_DATA returns the
      // next dword.
      on_smc_write(0xC0600010, [this](uint32_t v) {
        std::lock_guard<std::mutex> g(mutex_);
        rom_at_ = v;
      });
      on_smc_read(0xC0600014, [this](uint32_t) { return rom_word_locked(); });
    }
    pair(0xF4A0, 0xF4A4, uvd_ctx, 0x1FF);
    pair(0x2A44, 0x2A48, mc_io, 0xFFFFFFFF);
    // SMC mailbox.
    const uint64_t message = gen == Gen::Gfx6 ? 0x22C : 0x250;
    const uint64_t response = gen == Gen::Gfx6 ? 0x230 : 0x254;
    response_ = response;
    bar.define(message).on_write([this](uint64_t v) {
      {
        std::lock_guard<std::mutex> g(mutex_);
        messages.push_back(static_cast<uint32_t>(v));
        reads_left_ = smc_reply_after;
        arguments.push_back(static_cast<uint32_t>(bar_arg()));
      }
      bar.poke(response_, 0);
    });
    bar.define(response).on_read([this](uint64_t current) {
      std::lock_guard<std::mutex> g(mutex_);
      if (messages.empty()) return current;
      if (reads_left_ > 0) {
        --reads_left_;
        return uint64_t{0};
      }
      return uint64_t{smc_reply};
    });
  }

  // --- The stores.
  struct Space {
    std::map<uint32_t, uint32_t> values;
    std::vector<std::pair<uint32_t, uint32_t>> writes;   // (index, value) in order
    // Optional: maps (index, written value) to the value stored (a self-clearing bit). Runs under the fake's lock.
    std::function<uint32_t(uint32_t, uint32_t)> store;
  };
  Space far, pcie, pcie_port, pif0, pif1, cg, uvd_ctx, didt, mc_io, smc;
  std::vector<uint8_t> rom;
  std::vector<uint32_t> messages, arguments;
  uint32_t smc_reply = 1;
  uint32_t smc_reply_after = 2;

  uint32_t smc_get(uint32_t index) {
    std::lock_guard<std::mutex> g(mutex_);
    auto hook = smc_read_hooks_.find(index);
    if (hook != smc_read_hooks_.end()) return hook->second(smc.values[index]);
    return smc.values[index];
  }
  void smc_set(uint32_t index, uint32_t value) {
    std::function<void(uint32_t)> hook;
    {
      std::lock_guard<std::mutex> g(mutex_);
      smc.values[index] = value;
      smc.writes.push_back({index, value});
      auto found = smc_write_hooks_.find(index);
      if (found != smc_write_hooks_.end()) hook = found->second;
    }
    if (hook) hook(value);
  }
  void smc_poke(uint32_t index, uint32_t value) {
    std::lock_guard<std::mutex> g(mutex_);
    smc.values[index] = value;
  }
  uint32_t smc_peek(uint32_t index) {
    std::lock_guard<std::mutex> g(mutex_);
    auto found = smc.values.find(index);
    return found == smc.values.end() ? 0 : found->second;
  }
  // Called with the stored value on every SMC read of `index`; what it returns is read. Runs under the fake's lock: use smc.values directly.
  void on_smc_read(uint32_t index, std::function<uint32_t(uint32_t)> hook) {
    std::lock_guard<std::mutex> g(mutex_);
    smc_read_hooks_[index] = std::move(hook);
  }
  // Called after an SMC write of `index`, without the lock.
  void on_smc_write(uint32_t index, std::function<void(uint32_t)> hook) {
    std::lock_guard<std::mutex> g(mutex_);
    smc_write_hooks_[index] = std::move(hook);
  }
  std::vector<std::pair<uint32_t, uint32_t>> smc_writes() {
    std::lock_guard<std::mutex> g(mutex_);
    return smc.writes;
  }
  std::vector<std::pair<uint32_t, uint32_t>> space_writes(Space& space) {
    std::lock_guard<std::mutex> g(mutex_);
    return space.writes;
  }
  uint32_t space_peek(Space& space, uint32_t index) {
    std::lock_guard<std::mutex> g(mutex_);
    return space.values[index];
  }

  drivertest::RegisterModel bar;

 private:
  // The message argument: SMC_MSG_ARG_0 on GFX7, SMC_SCRATCH0 on GFX6.
  uint64_t bar_arg() { return bar.peek(gen_ == Gen::Gfx7 ? 0x290 : 0x884); }
  // The next ROM dword (0xFF past the end), with the fake's lock held.
  uint32_t rom_word_locked() {
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      const uint64_t at = uint64_t{rom_at_} + i;
      word |= uint32_t{at < rom.size() ? rom[at] : uint8_t{0xFF}} << (8 * i);
    }
    rom_at_ += 4;
    return word;
  }
  void step_smc_index(uint32_t index) {
    if (bar.peek(smc_cntl_) & 1) bar.poke(0x200, index + 4);
  }
  uint32_t far_read(uint64_t offset) {
    std::lock_guard<std::mutex> g(mutex_);
    return far.values[static_cast<uint32_t>(offset)];
  }
  void far_write(uint64_t offset, uint64_t value) {
    std::lock_guard<std::mutex> g(mutex_);
    far.values[static_cast<uint32_t>(offset)] = static_cast<uint32_t>(value);
    far.writes.push_back({static_cast<uint32_t>(offset), static_cast<uint32_t>(value)});
  }
  void pair(uint64_t index_reg, uint64_t data_reg, Space& space, uint32_t mask) {
    Space* s = &space;
    bar.define(data_reg)
        .on_read([this, s, index_reg, mask](uint64_t) {
          const uint32_t index = static_cast<uint32_t>(bar.peek(index_reg)) & mask;
          std::lock_guard<std::mutex> g(mutex_);
          return uint64_t{s->values[index]};
        })
        .on_write([this, s, index_reg, mask](uint64_t v) {
          const uint32_t index = static_cast<uint32_t>(bar.peek(index_reg)) & mask;
          std::lock_guard<std::mutex> g(mutex_);
          s->writes.push_back({index, static_cast<uint32_t>(v)});
          s->values[index] = s->store ? s->store(index, static_cast<uint32_t>(v)) : static_cast<uint32_t>(v);
        });
  }

  Gen gen_;
  std::mutex mutex_;
  uint64_t smc_cntl_ = 0, response_ = 0;
  uint32_t rom_at_ = 0;
  uint32_t reads_left_ = 0;
  std::map<uint32_t, std::function<uint32_t(uint32_t)>> smc_read_hooks_;
  std::map<uint32_t, std::function<void(uint32_t)>> smc_write_hooks_;
};

}  // namespace amdsitest
