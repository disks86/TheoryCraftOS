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

// The GPU memory of a client's render commands that outlives one submit (Agx.md 10.7, 11.1, 18 items 3 and 6):
//
// AgxHelperRuntime: the helper program (agx_helper_program) loaded once into the USC heap, and one scratch memory per stage (vertex and
//   fragment, as the render command names a helper per pass) holding the header, block lists and blocks of 10.7 for the chip's cores
//   (the client's parameters: clusters, cores per cluster, core masks). prepare() makes a stage serve a number of dwords per thread;
//   a stage that needs more than its memory holds gets a new, larger one, and the old memory is kept until release() (a command buffer
//   being built may still name it). fields() gives the command's helper fields (`binary` the helper's USC offset with bit 0, `data` the
//   scratch header, no preamble scratch: the backend's programs have no preamble).
//
// AgxOcclusionPool: the array of 64-bit occlusion counters ISP_OCLQRY_BASE points at (11.1 "Occlusion query": the draws' PPP word names a
//   counter; the hardware adds the passing samples in counting mode or makes it nonzero in boolean mode). Counters are zeroed before use
//   (Mesa does so), and read back after the submit completed.
//
// Not thread-safe: the 3D device serializes its callers.
#pragma once
#include <stdint.h>
#include "AgxCodeHeap.hpp"
#include "AgxHelper.hpp"

namespace hardware::agx {

enum class AgxScratchStage : uint8_t { Vertex, Fragment };
inline constexpr uint32_t kAgxScratchStages = 2;

class AgxHelperRuntime {
 public:
  // `subgroups` per core that may hold scratch at once (1..128); 128 never refuses an allocation the hardware asks for.
  AgxHelperRuntime(allocators::IAllocator& allocator, AgxClient& client, AgxCodeHeap& heap, uint32_t subgroups = kAgxScratchMaxSubgroups)
      : allocator_(allocator), client_(client), heap_(heap), subgroups_(subgroups), retired_(allocator) {}
  ~AgxHelperRuntime() { release(); }
  AgxHelperRuntime(const AgxHelperRuntime&) = delete;
  AgxHelperRuntime& operator=(const AgxHelperRuntime&) = delete;

  // The stage's scratch serves at least `dwords` (>= 1) per thread afterwards. Invalid for 0 dwords or a client without cores; Range
  // when one subgroup would need more than four of the largest blocks; OutOfMemory. On failure the stage keeps what it had.
  [[nodiscard]] Status prepare(AgxScratchStage stage, uint32_t dwords);
  // The render command's helper fields for the stage; Invalid before a prepare() succeeded.
  [[nodiscard]] Status fields(AgxScratchStage stage, AgxHelperProgram* out) const;
  // One core's counters read back from the stage's header (statistics, tests). Invalid before prepare(), Range for a core past 127.
  [[nodiscard]] Status core_state(AgxScratchStage stage, uint32_t core_id, AgxScratchCoreState* out) const;
  // Frees the helper, every scratch memory and the retired ones.
  void release();

  uint32_t dwords(AgxScratchStage stage) const { return stages_[index(stage)].layout.dwords; }
  const AgxScratchLayout& layout(AgxScratchStage stage) const { return stages_[index(stage)].layout; }
  uint64_t header(AgxScratchStage stage) const { return stages_[index(stage)].base; }
  const AgxCode& helper() const { return helper_; }
  uint32_t retired() const { return static_cast<uint32_t>(retired_.count()); }

 private:
  struct Stage {
    AgxClientBuffer buffer;
    AgxScratchLayout layout;
    uint64_t base = 0;   // the header's GPU address (aligned to layout.alignment inside the buffer)
  };
  static uint32_t index(AgxScratchStage stage) { return stage == AgxScratchStage::Vertex ? 0u : 1u; }
  [[nodiscard]] Status load_helper();

  allocators::IAllocator& allocator_;
  AgxClient& client_;
  AgxCodeHeap& heap_;
  uint32_t subgroups_;
  AgxCode helper_;
  Stage stages_[kAgxScratchStages];
  List<AgxClientBuffer> retired_;
};

class AgxOcclusionPool {
 public:
  explicit AgxOcclusionPool(AgxClient& client) : client_(client) {}
  ~AgxOcclusionPool() { release(); }
  AgxOcclusionPool(const AgxOcclusionPool&) = delete;
  AgxOcclusionPool& operator=(const AgxOcclusionPool&) = delete;

  // `counters` zeroed counters (1..kAgxMaxOcclusionCounters). Invalid for a count out of range or a pool that exists.
  [[nodiscard]] Status create(uint32_t counters);
  // Zeroes counters [first, first + count) before the draws that update them. Range outside the pool.
  [[nodiscard]] Status reset(uint32_t first, uint32_t count);
  // The counter's value (after the submit that updated it completed). Range outside the pool.
  [[nodiscard]] Status read(uint32_t index, uint64_t* out) const;
  void release();

  uint64_t address() const { return buffer_.gpu; }
  uint32_t count() const { return count_; }
  const AgxClientBuffer& buffer() const { return buffer_; }

 private:
  AgxClient& client_;
  AgxClientBuffer buffer_;
  uint32_t count_ = 0;
};

}  // namespace hardware::agx
