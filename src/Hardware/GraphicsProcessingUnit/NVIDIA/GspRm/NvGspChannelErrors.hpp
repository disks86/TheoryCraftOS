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

// Channel errors (docs/Hardware/Nvidia/GspRm.md section 15.4): a channel error ends in RC_TRIGGERED (and, for logging, OS_ERROR_LOG). RM
// has already taken the channel off its runlist; the host marks the channel dead and frees it.
//
// NvGspChannelTable keeps the host's live channels by (NV2080 engine type, chid), the two fields RC_TRIGGERED names (14.2). mark_dead()
// runs on the event-dispatching thread (the family unit's INvGspEventHandler::on_rc_triggered); free_dead() runs where RPCs may wait and
// frees each dead channel with its engine objects (the engine objects first, 10.6). The entries are guarded by one mutex that is never
// held across an RPC or a callback.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspObjects.hpp"

namespace hardware::nv_gsp {

class NvGspChannelTable {
 public:
  static constexpr uint64_t kMaxEntries = 2048;   // kMaxChannels

  explicit NvGspChannelTable(allocators::IAllocator& allocator) : entries_(allocator), scratch_(allocator) {}
  NvGspChannelTable(const NvGspChannelTable&) = delete;
  NvGspChannelTable& operator=(const NvGspChannelTable&) = delete;

  // A channel nv_gsp_alloc_channel() created on `nv2080_engine_type` with `chid`. False for handle 0, a handle or an (engine, chid) pair
  // already present, a full table, or when memory runs out.
  [[nodiscard]] bool add(uint32_t handle, uint32_t nv2080_engine_type, uint32_t chid);
  // The owner freed the channel itself. False when it was not in the table.
  bool remove(uint32_t handle);
  // Forgets every channel (the GPU was unloaded: RM freed them with the client).
  void clear();
  // RC_TRIGGERED: marks the live channel of (engine type, chid) dead and names it. False when no channel of the table matches (one of RM's
  // own channels, or one already freed): counted in unmatched().
  bool mark_dead(const NvGspRcTriggered& rc, uint32_t* handle);
  [[nodiscard]] bool dead(uint32_t handle) const;
  [[nodiscard]] uint64_t count() const;
  [[nodiscard]] uint64_t dead_count() const;
  uint64_t unmatched() const { return __atomic_load_n(&unmatched_, __ATOMIC_RELAXED); }

  // Frees every channel marked dead so far, with its tracked engine objects (NvGspRmClient::free_tree), and forgets it; `freed(handle)`
  // is called after each free so that the owner releases the channel's memory (instance block, USERD, GPFIFO, GR buffers). A channel RM
  // refused to free stays dead for a later call. Returns the first failure.
  template <class Freed>
  [[nodiscard]] NvGspRmResult free_dead(NvGspRmClient& client, Freed&& freed) {
    NvGspRmResult first;
    if (!collect_dead()) [[unlikely]] {
      first.status = NvGspRpcStatus::OutOfMemory;
      return first;
    }
    for (uint64_t i = 0; i < scratch_.count(); ++i) {
      const uint32_t handle = scratch_[i];
      const NvGspRmResult result = client.free_tree(handle);
      if (!result.ok()) [[unlikely]] {
        if (first.ok()) first = result;
        continue;
      }
      (void)remove(handle);
      freed(handle);
    }
    scratch_.clear();
    return first;
  }

 private:
  struct Entry {
    uint32_t handle = 0, engine_type = 0, chid = 0;
    bool dead = false;
  };
  // Copies the dead handles into scratch_ (free_dead is called by one thread at a time: the family unit's recovery path).
  [[nodiscard]] bool collect_dead();

  mutable kernel::Mutex mutex_;   // guards entries_
  List<Entry> entries_;
  List<uint32_t> scratch_;
  uint64_t unmatched_ = 0;
};

}  // namespace hardware::nv_gsp
