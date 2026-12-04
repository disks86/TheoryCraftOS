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
#pragma once

// Command streams a program handed over without waiting for them (docs/OpenGL.md, "The worker"): a program's thread fills its stream and goes on, and a
// worker thread runs the streams in the order they came. A stream that is handed over holds nothing that reads the program's memory when it runs but the
// values the library kept for it (GlClient.h, gl_stream_keep), which come along as a copy - so the worker never touches the program's address space, and a
// stream outlives nothing of the program but its number.
//
// Whatever else a program asks of the GL service - a stream it waits for, a swap, making a context current - waits first until none of its streams is queued
// or running (busy()), so a program sees its commands run in the order it gave them.

#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "OpenGl/GlStream.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace opengl {

// One stream handed over: the commands, and the library's kept values with the address they have in the program (the commands point into them there).
struct GlQueuedStream {
  explicit GlQueuedStream(allocators::IAllocator& a) : words(a), kept(a) {}
  uint64_t pid = 0, thread = 0;
  uint64_t kept_base = 0;
  ByteBuffer words, kept;
};

// The program's memory as a queued stream sees it: the kept values, and nothing else (a read anywhere else fails, as of memory that is not there; nothing can
// be written or allocated - commands that would are not queued).
class KeptMemory final : public IClientMemory {
 public:
  KeptMemory(uint64_t base, ConstByteView kept) : base_(base), kept_(kept) {}
  bool read(uint64_t address, ByteView out) override {
    ConstByteView from;
    if (address < base_ || !kept_.try_subview(address - base_, out.size(), &from)) [[unlikely]] return false;
    return out.copy_from(from);
  }
  bool write(uint64_t, ConstByteView) override { return false; }
  uint64_t allocate(uint64_t) override { return 0; }
  void release(uint64_t, uint64_t) override {}

 private:
  uint64_t base_;
  ConstByteView kept_;
};

class GlStreamQueue {
 public:
  static constexpr uint32_t kMost = 256;      // the streams that wait at once (a frame of small ones): past that a program runs its stream itself, after the others

  explicit GlStreamQueue(allocators::IAllocator& a) : queued_(a) {}
  GlStreamQueue(const GlStreamQueue&) = delete;
  GlStreamQueue& operator=(const GlStreamQueue&) = delete;

  // Hands a stream over. False when the queue is full or memory ran out: `stream` is then still the caller's.
  [[nodiscard]] bool push(UniquePointer<GlQueuedStream>& stream) {
    kernel::ScopedMutex guard(lock_);
    if (queued_.count() >= kMost || !queued_.push_back(util::move(stream))) return false;
    return true;
  }
  // The oldest stream, which counts as running until done(); null when none waits. One caller at a time takes and finishes (the worker).
  UniquePointer<GlQueuedStream> take() {
    kernel::ScopedMutex guard(lock_);
    UniquePointer<GlQueuedStream> first;
    if (queued_.count() == 0) return first;
    first = util::move(queued_[0]);
    queued_.remove_at(0);
    running_ = true;
    running_pid_ = first->pid;
    return first;
  }
  void done() {
    kernel::ScopedMutex guard(lock_);
    running_ = false;
  }
  // Whether a stream of the process waits or runs.
  bool busy(uint64_t pid) const {
    kernel::ScopedMutex guard(lock_);
    if (running_ && running_pid_ == pid) return true;
    for (const UniquePointer<GlQueuedStream>& s : queued_)
      if (s->pid == pid) return true;
    return false;
  }
  // The streams of a process that wait go, unrun (the process has ended). One that runs is still busy() until it is done.
  void discard(uint64_t pid) {
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = queued_.count(); i > 0; --i)
      if (queued_[i - 1]->pid == pid) queued_.remove_at(i - 1);
  }
  uint64_t waiting() const {
    kernel::ScopedMutex guard(lock_);
    return queued_.count();
  }

 private:
  mutable kernel::Mutex lock_;
  List<UniquePointer<GlQueuedStream>> queued_;
  bool running_ = false;
  uint64_t running_pid_ = 0;
};

}  // namespace opengl
