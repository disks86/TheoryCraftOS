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

// Mapped blobs of the virtio-gpu that are let go in the background, one at a time, when the device is quiet.
//
// Unmapping a blob is slow on the host: QEMU (9.2 to at least 10.0) holds back every virtio-gpu command until its RCU thread has let go of the mapping, 50 to
// 100 ms an unmap. A program that drops many buffers at once (Chrome: sixty when a video starts) would stand in its call for seconds; and whoever else draws
// meanwhile waits behind each unmap - Chrome's GPU process, which sends commands all the time while a video plays, lost four tenths of its time to unmaps
// sent every quarter of a second, ran out of video frames and stopped the sound as well. So the thread that drops a buffer only notes it here and goes on,
// and this thread unmaps one when nobody has used the device for kQuietUs (a still screen: nobody is there to wait), or else when kPauseUs have passed
// since the last one (a tenth of the device's time at most). With a long list (kHurryCount blobs or kHurryBytes of the device's window waiting) it stops
// waiting, so that the window cannot fill up behind it; drain() empties the list at once (the window is full).
//
// One mutex guards the list and is what the thread sleeps on (a monitor: the condition is "the list is not empty"); the work on the device is done outside
// it, under a second mutex that drain() shares, so that a blob is on the device's side of things for one thread at a time and drain() returns only when
// nothing is half done.
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/Queue.hpp"

namespace graphics::virtgpu {

class BlobRetirer {
 public:
  struct Blob {
    uint32_t context = 0, resource = 0;
    uint64_t physical = 0;      // where it is mapped in the device's window
    uint64_t fence = 0;         // the last fenced work that used it (0: none)
    uint64_t bytes = 0;
  };
  // Lets one blob go on the device (waits for its fence, unmaps it, drops the resource). Called from the retirer's thread, or from drain()'s caller.
  using Release = void (*)(void* owner, const Blob& blob);

  // How long nobody has used the device (microseconds). None given: it is never taken for quiet.
  using Quiet = uint64_t (*)(void* owner);

  static constexpr uint64_t kPauseUs = 1000000;                 // a busy device is everyone else's for this long after an unmap
  static constexpr uint64_t kQuietUs = 100000;                  // a device nobody has used for this long is free for the next one
  static constexpr uint64_t kHurryCount = 512;                  // with this many waiting,
  static constexpr uint64_t kHurryBytes = uint64_t{256} << 20;  // or this much of the window, there are no pauses

  BlobRetirer(allocators::IAllocator& allocator, Release release, void* owner, uint64_t pause_us = kPauseUs, Quiet quiet = nullptr)
      : queue_(allocator), release_(release), quiet_(quiet), owner_(owner), pause_us_(pause_us) {}
  ~BlobRetirer() { stop(); }
  BlobRetirer(const BlobRetirer&) = delete;
  BlobRetirer& operator=(const BlobRetirer&) = delete;

  // Starts the thread. False: there is none (retire() then takes nothing).
  [[nodiscard]] bool start() {
    kernel::ScopedMutex guard(lock_);
    if (thread_) return true;
    stop_ = false;
    thread_ = kernel::spawn(thread_main, this, "gpu-retire");
    return thread_ != nullptr;
  }
  // Ends the thread and lets go of what is still listed.
  void stop() {
    kernel::Thread* thread = nullptr;
    {
      kernel::ScopedMutex guard(lock_);
      thread = thread_;
      thread_ = nullptr;
      stop_ = true;
    }
    if (thread) {
      wake_.notify_all();
      (void)kernel::join(thread);
    }
    drain();
  }

  // Notes a blob to let go later. False: not taken (no thread, or no memory for the list) - the caller lets it go itself.
  [[nodiscard]] bool retire(const Blob& blob) {
    {
      kernel::ScopedMutex guard(lock_);
      if (!thread_ || stop_ || !queue_.enqueue(blob)) [[unlikely]] return false;
      bytes_ += blob.bytes;
    }
    wake_.notify_one();
    return true;
  }
  // Lets go of everything listed, now, on the caller's thread. Returns when none is listed and none is half done.
  void drain() {
    while (release_one()) {}
    kernel::ScopedMutex working(work_);      // (the one the thread had taken before this was called)
  }
  uint64_t pending() {
    kernel::ScopedMutex guard(lock_);
    return queue_.count();
  }
  uint64_t released() const { return __atomic_load_n(&released_, __ATOMIC_RELAXED); }

 private:
  // The oldest blob listed goes. False: none was listed.
  bool release_one() {
    kernel::ScopedMutex working(work_);
    Blob blob;
    {
      kernel::ScopedMutex guard(lock_);
      if (!queue_.dequeue(&blob)) return false;
      bytes_ -= blob.bytes;
    }
    release_(owner_, blob);
    __atomic_add_fetch(&released_, 1, __ATOMIC_RELAXED);
    return true;
  }
  static void thread_main(void* self) { static_cast<BlobRetirer*>(self)->run(); }
  void run() {
    for (;;) {
      bool hurry = false;
      {
        kernel::ScopedMutex guard(lock_);
        while (!stop_ && queue_.count() == 0) (void)wake_.wait(lock_);
        if (stop_) return;
        hurry = (queue_.count() >= kHurryCount) | (bytes_ >= kHurryBytes);
      }
      if (release_one() && !hurry) pause();
    }
  }
  // After an unmap: until the device has been quiet for kQuietUs (its own unmap counts as use, so at least that long), or the pause is over, or the list
  // has grown long. In short sleeps: stop() does not wait a whole pause.
  void pause() {
    for (uint64_t slept = 0; slept < pause_us_; slept += kSliceUs) {
      {
        kernel::ScopedMutex guard(lock_);
        if (stop_ || queue_.count() >= kHurryCount || bytes_ >= kHurryBytes) return;
      }
      if (quiet_ && slept >= kQuietUs && quiet_(owner_) >= kQuietUs) return;
      kernel::sleep_us(kSliceUs);
    }
  }
  static constexpr uint64_t kSliceUs = 10000;

  kernel::Mutex lock_;                  // queue_, bytes_, stop_, thread_
  kernel::ConditionVariable wake_;      // the list is not empty, or stop_
  Queue<Blob> queue_;
  uint64_t bytes_ = 0;
  bool stop_ = false;
  kernel::Mutex work_;                  // held while a blob is being let go
  kernel::Thread* thread_ = nullptr;
  Release release_;
  Quiet quiet_;
  void* owner_;
  uint64_t pause_us_;
  uint64_t released_ = 0;               // (atomic)
};

}  // namespace graphics::virtgpu
