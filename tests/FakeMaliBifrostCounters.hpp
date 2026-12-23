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

// Host tests only: the performance-counter block of a Bifrost GPU, on top of FakeMaliBifrostGpu and FakeMaliBifrostJobManager, written from
// docs/Hardware/Arm/MaliBifrost.md section 15 "Performance counters" and MaliBifrost.Counters.md, not from the driver.
//
// Assumptions of this model (each a reading of the document):
//   - PERFCNT_CLEAR zeroes every counter (the model's job count since the clear starts again).
//   - PERFCNT_SAMPLE sets GPU_STATUS bit 2 (PRFCNT_ACTIVE); `sample_delay_us` later, if PERFCNT_CFG's mode is MANUAL, the dump is written at
//     PERFCNT_BASE in the address space PERFCNT_CFG names, RAWSTAT bit 16 (PERFCNT_SAMPLE_COMPLETED) sets and bit 2 clears. Mode OFF, or a dump
//     buffer that is not mapped, writes nothing (`unmapped_samples` counts it) but completes. `sample_never_completes` keeps the bit from setting.
//   - The dump: blocks of 64 values (front-end, tiler, one memory-system block per L2 slice, one shader-core block per bit position of
//     SHADER_PRESENT up to its highest set bit). Header value 2 of each block is the enable mask of its block type; value v (4 <= v < 64) reads
//     marker(block, instance, v) when bit v / 4 of the mask is set, else 0. The front-end's GPU_ACTIVE (index 6) reads 1000 x the jobs run since the
//     last clear instead. A shader-core block of an absent core reads all zeros (the document leaves its contents open).
//   - Counter set (PERFCNT_CFG SETSEL) is recorded per sample, not modelled further.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "FakeMaliBifrostGpu.hpp"
#include "FakeMaliBifrostJobManager.hpp"

namespace drivertest {

class FakeMaliBifrostCounters {
 public:
  static constexpr uint32_t kGpuActiveIndex = 6;
  uint64_t sample_delay_us = 40;
  bool sample_never_completes = false;
  uint32_t clears = 0, samples = 0, dumps_written = 0, unmapped_samples = 0;
  std::vector<uint32_t> sample_sets;   // SETSEL of each sample

  FakeMaliBifrostCounters(FakeMaliBifrostGpu& gpu, FakeMaliBifrostJobManager& jm) : gpu_(gpu), jm_(jm) {
    gpu_.on_command = [this](uint32_t command) { this->command(command); };
  }
  ~FakeMaliBifrostCounters() { gpu_.on_command = nullptr; }

  // The value the model writes for a counter that is enabled (block type 0 front-end, 1 tiler, 2 memory system, 3 shader core).
  static uint32_t marker(uint32_t type, uint32_t instance, uint32_t index) { return 0xC0000000u | type << 20 | instance << 12 | index; }

  uint32_t l2_slices() const { return ((gpu_.config.mem_features >> 8) & 0xF) + 1; }
  uint32_t shader_blocks() const { return gpu_.config.shader_present ? 32u - static_cast<uint32_t>(__builtin_clz(gpu_.config.shader_present)) : 0u; }
  uint32_t dump_bytes() const { return (2 + l2_slices() + shader_blocks()) * 256; }

 private:
  void command(uint32_t value) {
    if (value == mbr::kGpuCmdPerfcntClear) {
      ++clears;
      jobs_at_clear_ = jm_.jobs_run;
    } else if (value == mbr::kGpuCmdPerfcntSample) {
      ++samples;
      gpu_.regs.poke_bits(mbr::kGpuStatus, mbr::kGpuStatusPrfcntActive);
      const uint64_t generation = ++generation_;
      gpu_.time.at(sample_delay_us, [this, generation] { finish(generation); });
    }
  }

  void finish(uint64_t generation) {
    if (generation != generation_) return;
    const uint32_t cfg = static_cast<uint32_t>(gpu_.regs.peek(mbr::kPerfcntCfg));
    sample_sets.push_back((cfg >> 8) & 3);
    if ((cfg & 0xF) == mbr::kPerfcntModeManual) write_dump(cfg);
    if (sample_never_completes) return;
    gpu_.regs.poke_bits(mbr::kGpuStatus, 0, mbr::kGpuStatusPrfcntActive);
    gpu_.regs.poke_bits(mbr::kGpuIntRawstat, mbr::kGpuIrqPerfcntSampleCompleted);
  }

  void write_dump(uint32_t cfg) {
    const uint64_t base = gpu_.regs.peek(mbr::kPerfcntBaseLo) | gpu_.regs.peek(mbr::kPerfcntBaseHi) << 32;
    uint8_t* out = jm_.host_address((cfg >> 4) & 0xF, base, dump_bytes());
    if (!out) {
      ++unmapped_samples;
      return;
    }
    const uint32_t masks[4] = {static_cast<uint32_t>(gpu_.regs.peek(mbr::kPrfcntJmEn)), static_cast<uint32_t>(gpu_.regs.peek(mbr::kPrfcntTilerEn)),
                               static_cast<uint32_t>(gpu_.regs.peek(mbr::kPrfcntMmuL2En)), static_cast<uint32_t>(gpu_.regs.peek(mbr::kPrfcntShaderEn))};
    uint32_t block = 0;
    auto put = [&](uint32_t type, uint32_t instance, bool present) {
      uint32_t values[64] = {};
      if (present) {
        values[2] = masks[type];
        for (uint32_t v = 4; v < 64; ++v)
          if (v / 4 < 32 && (masks[type] >> (v / 4)) & 1) values[v] = marker(type, instance, v);
        if (type == 0 && (masks[0] >> (kGpuActiveIndex / 4)) & 1) values[kGpuActiveIndex] = (jm_.jobs_run - jobs_at_clear_) * 1000;
      }
      memcpy(out + block * 256, values, sizeof(values));
      ++block;
    };
    put(0, 0, true);
    put(1, 0, true);
    for (uint32_t i = 0; i < l2_slices(); ++i) put(2, i, true);
    for (uint32_t i = 0; i < shader_blocks(); ++i) put(3, i, (gpu_.config.shader_present >> i) & 1);
    ++dumps_written;
  }

  FakeMaliBifrostGpu& gpu_;
  FakeMaliBifrostJobManager& jm_;
  uint32_t jobs_at_clear_ = 0;
  uint64_t generation_ = 0;
};

}  // namespace drivertest
