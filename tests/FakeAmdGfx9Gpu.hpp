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

// Host tests only: a model of a GFX9 register BAR (BAR 5, 512 KiB) on drivertest::RegisterModel, with the behaviour the GC layer relies
// on (docs/Hardware/AMD/Vega.md 6.1, 6.3, 6.4):
//   - GRBM_GFX_INDEX selects which SE/SH copy of CC_RB_BACKEND_DISABLE, GC_USER_RB_BACKEND_DISABLE, CC_GC_SHADER_ARRAY_CONFIG and
//     GC_USER_SHADER_ARRAY_CONFIG a read returns or a write stores, and of RLC_SERDES_CU_MASTER_BUSY;
//   - GRBM_GFX_CNTL selects the VMID copy of SH_MEM_CONFIG / SH_MEM_BASES;
//   - RLC_SAFE_MODE.CMD clears itself once the RLC "acknowledges" (unless the test makes the RLC deaf);
//   - RLC_CAPTURE_GPU_CLOCK_COUNT latches a counter into the LSB/MSB pair; the SMUIO TSC pair counts on every read.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <utility>
#include <stdlib.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Registers.hpp"
#include "RegisterModel.hpp"

namespace amdgfx9test {

namespace gc = hardware::amd_gfx9::reg::gc;
using hardware::amd_gfx9::reg::Reg;

inline constexpr uint64_t kBarBytes = 0x80000;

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

constexpr uint64_t gc_byte(Reg r) { return 4 * (uint64_t{r.segment == 0 ? 0x2000u : 0xA000u} + r.offset); }

class FakeAmdGfx9Gpu {
 public:
  explicit FakeAmdGfx9Gpu(drivertest::EventLog* log = nullptr) : bar("bar5", kBarBytes, log) {
    bar.define(gc_byte(gc::kGrbmGfxIndex)).reset_value(0xE0000000).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      index_ = static_cast<uint32_t>(v);
    });
    bar.define(gc_byte(gc::kGrbmGfxCntl)).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      cntl_ = static_cast<uint32_t>(v);
    });
    banked(gc::kCcRbBackendDisable, &rb_disable_);
    banked(gc::kGcUserRbBackendDisable, &user_rb_disable_);
    banked(gc::kCcGcShaderArrayConfig, &cu_disable_);
    banked(gc::kGcUserShaderArrayConfig, &user_cu_disable_);
    banked(gc::kRlcSerdesCuMasterBusy, &serdes_busy_);
    vmid_banked(gc::kShMemConfig, &sh_mem_config_);
    vmid_banked(gc::kShMemBases, &sh_mem_bases_);
    bar.define(gc_byte(gc::kRlcSafeMode)).on_write([this](uint64_t v) {
      bool deaf;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        deaf = rlc_deaf_;
        if (v & 1) ++safe_mode_commands_;
      }
      if ((v & 1) && !deaf) bar.poke(gc_byte(gc::kRlcSafeMode), v & ~uint64_t{1});
    });
    bar.define(gc_byte(gc::kRlcCaptureGpuClockCount)).on_write([this](uint64_t v) {
      if (!(v & 1)) return;
      uint64_t counter;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        clock_ += 0x100000001ull;
        counter = clock_;
      }
      bar.poke(gc_byte(gc::kRlcGpuClockCountLsb), counter & 0xFFFFFFFF);
      bar.poke(gc_byte(gc::kRlcGpuClockCountMsb), counter >> 32);
    });
  }

  // Per-SE/SH values (se * 4 + sh) of the banked registers.
  void set_rb_disable(uint32_t se, uint32_t sh, uint32_t value) { set(&rb_disable_, se, sh, value); }
  void set_cu_disable(uint32_t se, uint32_t sh, uint32_t value) { set(&cu_disable_, se, sh, value); }
  void set_serdes_busy(uint32_t se, uint32_t sh, uint32_t value) { set(&serdes_busy_, se, sh, value); }
  uint32_t user_cu_disable(uint32_t se, uint32_t sh) {
    std::lock_guard<std::mutex> guard(mutex_);
    return user_cu_disable_[{se, sh}];
  }
  uint32_t sh_mem_config(uint32_t vmid) {
    std::lock_guard<std::mutex> guard(mutex_);
    return sh_mem_config_[vmid];
  }
  uint32_t sh_mem_bases(uint32_t vmid) {
    std::lock_guard<std::mutex> guard(mutex_);
    return sh_mem_bases_[vmid];
  }
  void set_rlc_deaf(bool deaf) {
    std::lock_guard<std::mutex> guard(mutex_);
    rlc_deaf_ = deaf;
  }
  uint32_t safe_mode_commands() {
    std::lock_guard<std::mutex> guard(mutex_);
    return safe_mode_commands_;
  }
  uint32_t grbm_gfx_index() {
    std::lock_guard<std::mutex> guard(mutex_);
    return index_;
  }

  drivertest::RegisterModel bar;

 private:
  using Bank = std::map<std::pair<uint32_t, uint32_t>, uint32_t>;
  // The SE and SH a read or write goes to; broadcast reads come from SE 0 / SH 0.
  std::pair<uint32_t, uint32_t> selected() const {
    const uint32_t se = (index_ & 0x80000000u) ? 0 : (index_ >> 16) & 0xFF;
    const uint32_t sh = (index_ & 0x20000000u) ? 0 : (index_ >> 8) & 0xFF;
    return {se, sh};
  }
  void set(Bank* bank, uint32_t se, uint32_t sh, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    (*bank)[{se, sh}] = value;
  }
  void banked(Reg r, Bank* bank) {
    bar.define(gc_byte(r))
        .on_read([this, bank](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          return (*bank)[selected()];
        })
        .on_write([this, bank](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          if ((index_ & 0xA0000000u) == 0xA0000000u) {   // SE and SH broadcast: every copy
            for (auto& entry : *bank) entry.second = static_cast<uint32_t>(v);
          }
          (*bank)[selected()] = static_cast<uint32_t>(v);
        });
  }
  void vmid_banked(Reg r, std::map<uint32_t, uint32_t>* bank) {
    bar.define(gc_byte(r))
        .on_read([this, bank](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          return (*bank)[(cntl_ >> 4) & 0xF];
        })
        .on_write([this, bank](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          (*bank)[(cntl_ >> 4) & 0xF] = static_cast<uint32_t>(v);
        });
  }

  std::mutex mutex_;
  uint32_t index_ = 0xE0000000u;
  uint32_t cntl_ = 0;
  Bank rb_disable_, user_rb_disable_, cu_disable_, user_cu_disable_, serdes_busy_;
  std::map<uint32_t, uint32_t> sh_mem_config_, sh_mem_bases_;
  bool rlc_deaf_ = false;
  uint32_t safe_mode_commands_ = 0;
  uint64_t clock_ = 0;
};

}  // namespace amdgfx9test
