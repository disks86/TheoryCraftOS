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

// Host tests only: a process's descriptor table for the sync-object handlers of the Intel memory-and-submission unit (the part the DRM
// layer provides): numbers from 3 upwards (0 to 2 are the standard streams), the lowest free one first; reserved numbers hold nothing
// until installed; `max_fds` limits the table (EMFILE). Eventfds are counters the test creates; a watch armed on a fence is checked
// with poll_watches() (the kernel's would be woken by the fence). Thread-safe.
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSyncObj.hpp"

namespace drivertest {

class FakeIntelMemSyncFiles final : public hardware::intel_mem::IIntelMemSyncFiles {
 public:
  using SyncFile = hardware::intel_mem::IntelMemSyncFile;
  using SyncObj = hardware::intel_mem::IntelMemSyncObj;
  using Fence = hardware::intel_mem::IntelMemDmaFence;
  using Watch = hardware::intel_mem::IIntelMemEventfdWatch;

  explicit FakeIntelMemSyncFiles(allocators::IAllocator& allocator) : allocator_(allocator) {}

  int32_t reserve_fd(int32_t* fd) override {
    std::lock_guard<std::mutex> g(m_);
    if (reserve_error) return reserve_error;
    for (int32_t n = 3; n < 3 + max_fds; ++n) {
      if (entries_.count(n)) continue;
      entries_[n] = Entry{};
      *fd = n;
      return 0;
    }
    return -24;   // EMFILE
  }
  void unreserve_fd(int32_t fd) override {
    std::lock_guard<std::mutex> g(m_);
    ++unreserved;
    entries_.erase(fd);
  }
  void install_sync_file(int32_t fd, SharedPointer<SyncFile> file) override {
    std::lock_guard<std::mutex> g(m_);
    entries_[fd].sync_file = std::move(file);
  }
  void install_syncobj(int32_t fd, SharedPointer<SyncObj> object) override {
    std::lock_guard<std::mutex> g(m_);
    entries_[fd].syncobj = std::move(object);
  }
  bool sync_file(int32_t fd, SharedPointer<SyncFile>* out) override {
    std::lock_guard<std::mutex> g(m_);
    auto it = entries_.find(fd);
    if (it == entries_.end() || !it->second.sync_file) return false;
    *out = it->second.sync_file;
    return true;
  }
  bool syncobj(int32_t fd, SharedPointer<SyncObj>* out) override {
    std::lock_guard<std::mutex> g(m_);
    auto it = entries_.find(fd);
    if (it == entries_.end() || !it->second.syncobj) return false;
    *out = it->second.syncobj;
    return true;
  }
  int32_t eventfd_watch(int32_t fd, SharedPointer<Watch>* out) override {
    std::lock_guard<std::mutex> g(m_);
    auto it = eventfds_.find(fd);
    if (it == eventfds_.end()) return entries_.count(fd) ? -22 : -9;   // EINVAL: not an eventfd; EBADF: not open
    if (watch_oom) return 0;   // (no watch: the handler reports ENOMEM)
    *out = SharedPointer<Watch>::make_as<WatchImpl>(allocator_, this, it->second);
    return 0;
  }

  // Test side.
  int32_t make_eventfd() {
    std::lock_guard<std::mutex> g(m_);
    for (int32_t n = 3;; ++n) {
      if (entries_.count(n) || eventfds_.count(n)) continue;
      eventfds_[n] = std::make_shared<uint64_t>(0);
      return n;
    }
  }
  uint64_t eventfd_count(int32_t fd) {
    std::lock_guard<std::mutex> g(m_);
    return __atomic_load_n(eventfds_.at(fd).get(), __ATOMIC_RELAXED);
  }
  // Fires the armed watches whose fence has signalled.
  void poll_watches() {
    std::lock_guard<std::mutex> g(m_);
    for (auto it = armed_.begin(); it != armed_.end();) {
      if (it->fence->signaled()) {
        __atomic_fetch_add(it->counter.get(), 1, __ATOMIC_RELAXED);
        it = armed_.erase(it);
      } else {
        ++it;
      }
    }
  }
  size_t armed() {
    std::lock_guard<std::mutex> g(m_);
    return armed_.size();
  }
  SharedPointer<SyncFile> file_at(int32_t fd) {
    std::lock_guard<std::mutex> g(m_);
    auto it = entries_.find(fd);
    return it == entries_.end() ? SharedPointer<SyncFile>() : it->second.sync_file;
  }
  SharedPointer<SyncObj> object_at(int32_t fd) {
    std::lock_guard<std::mutex> g(m_);
    auto it = entries_.find(fd);
    return it == entries_.end() ? SharedPointer<SyncObj>() : it->second.syncobj;
  }
  // A sync file the test makes (as another driver would).
  int32_t add_sync_file(SharedPointer<Fence> fence) {
    int32_t fd = -1;
    if (reserve_fd(&fd) != 0) return -1;
    install_sync_file(fd, SharedPointer<SyncFile>::make(allocator_, std::move(fence)));
    return fd;
  }
  void close(int32_t fd) {
    std::lock_guard<std::mutex> g(m_);
    entries_.erase(fd);
  }
  size_t open_count() {
    std::lock_guard<std::mutex> g(m_);
    return entries_.size();
  }

  int32_t max_fds = 64;
  int32_t reserve_error = 0;
  bool watch_oom = false;
  int unreserved = 0;

 private:
  struct Entry {
    SharedPointer<SyncFile> sync_file;
    SharedPointer<SyncObj> syncobj;
  };
  struct Armed {
    SharedPointer<Fence> fence;
    std::shared_ptr<uint64_t> counter;
  };
  class WatchImpl final : public Watch {
   public:
    WatchImpl(FakeIntelMemSyncFiles* owner, std::shared_ptr<uint64_t> counter) : owner_(owner), counter_(std::move(counter)) {}
    // Called with a sync object's mutex held (never with the table's).
    void signal_now() override { __atomic_fetch_add(counter_.get(), 1, __ATOMIC_RELAXED); }
    void arm(const SharedPointer<Fence>& fence) override {
      std::lock_guard<std::mutex> g(owner_->m_);
      owner_->armed_.push_back(Armed{fence, counter_});
    }

   private:
    FakeIntelMemSyncFiles* owner_;
    std::shared_ptr<uint64_t> counter_;
  };

  allocators::IAllocator& allocator_;
  std::mutex m_;
  std::map<int32_t, Entry> entries_;
  std::map<int32_t, std::shared_ptr<uint64_t>> eventfds_;
  std::vector<Armed> armed_;
};

}  // namespace drivertest
