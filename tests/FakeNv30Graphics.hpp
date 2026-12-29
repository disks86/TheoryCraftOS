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

// The GPU side of the Nv30 3D device as a model (docs/Hardware/Nvidia/NV30NV40.md sections 10 and 11): a method sink that records every
// header and checks it as the kernel channel does, objects that are opened, closed and lost on request, fences and waits on the buffer
// model's reference counter (so that the buffer manager and the device agree on what has passed), M2MF copies that really move bytes in the
// VRAM model, a scanout, and failure injection for each step.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeNv30Buffer.hpp"
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30GraphicsDevice.hpp"

namespace nv30gd {

using namespace hardware::nv_nv30;

struct Header {
  uint32_t subchannel, method;
  bool repeat;
  std::vector<uint32_t> data;
};

// Records every header; after `fail_after` headers it answers `failure` and records nothing more.
class Recorder final : public INv30MethodSink {
 public:
  std::vector<Header> headers;
  int fail_after = -1;
  Nv30Status failure = Nv30Status::Timeout;

  Nv30Status method(uint32_t s, uint32_t m, ArrayView<const uint32_t> d) override { return add(s, m, d, false); }
  Nv30Status method_repeat(uint32_t s, uint32_t m, ArrayView<const uint32_t> d) override { return add(s, m, d, true); }

  struct Write {
    uint32_t subchannel, method, value;
  };
  // The method writes as the engine sees them, from header `from` on.
  std::vector<Write> writes(size_t from = 0) const {
    std::vector<Write> out;
    for (size_t k = from; k < headers.size(); ++k) {
      const Header& h = headers[k];
      for (size_t i = 0; i < h.data.size(); ++i) out.push_back({h.subchannel, h.repeat ? h.method : h.method + 4 * uint32_t(i), h.data[i]});
    }
    return out;
  }
  // The values written to 3D method `m` (subchannel 7), in order.
  std::vector<uint32_t> values(uint32_t m, size_t from = 0) const {
    std::vector<uint32_t> out;
    for (const Write& w : writes(from)) {
      if (w.subchannel == kNv30Sub3d && w.method == m) out.push_back(w.value);
    }
    return out;
  }
  // The values written to the 3D methods [first, last] (an incrementing array), in order.
  std::vector<uint32_t> range(uint32_t first, uint32_t last, size_t from = 0) const {
    std::vector<uint32_t> out;
    for (const Write& w : writes(from)) {
      if (w.subchannel == kNv30Sub3d && w.method >= first && w.method <= last) out.push_back(w.value);
    }
    return out;
  }
  uint32_t last(uint32_t m, size_t from = 0) const {
    const std::vector<uint32_t> v = values(m, from);
    return v.empty() ? ~0u : v.back();
  }

 private:
  Nv30Status add(uint32_t s, uint32_t m, ArrayView<const uint32_t> d, bool repeat) {
    if (fail_after >= 0 && headers.size() >= size_t(fail_after)) return failure;
    if (s >= 8 || m > 0x1ffc || (m & 3) != 0 || d.empty() || d.size() > 2047) {
      printf("bad header: sub %u method 0x%x count %zu\n", s, m, size_t(d.size()));
      ++nv30test::g_failed;
      return Nv30Status::BadArgument;
    }
    headers.push_back({s, m, repeat, std::vector<uint32_t>(d.begin(), d.end())});
    return Nv30Status::Ok;
  }
};

inline constexpr uint32_t kHandle3d = 0x3d, kHandleVram = 1, kHandleGart = 2, kHandleNull = 3, kHandleNotify = 4, kHandleFence = 5,
                          kHandleQuery = 6;

class Backend final : public Nv30GdBackend {
 public:
  Backend(Nv30BufferManager& manager, nv30buffer::Backend& gpu) : manager_(manager), gpu_(gpu) {}

  Recorder sink_model;
  bool running = true;
  bool lost = false;
  bool has_scanout = true;
  Nv30GdScanout scan{0, 512, 100, 20};
  uint32_t opens = 0, closes = 0, fences = 0, waits = 0;
  int fail_open_after = -1, fail_fence_after = -1, fail_wait_after = -1, fail_copy_after = -1;
  std::vector<Nv30Copy> copies;
  kernel::Mutex mutex;

  Nv30Status open_objects(Nv30GdObjects* out) override {
    ++opens;
    if (nv30buffer::Backend::take(fail_open_after)) return Nv30Status::OutOfMemory;
    out->three_d = kHandle3d;
    out->dma.vram = kHandleVram;
    out->dma.gart = kHandleGart;
    out->dma.null_object = kHandleNull;
    out->dma.notify = kHandleNotify;
    out->dma.fence = kHandleFence;
    out->dma.query = kHandleQuery;
    lost = false;
    return Nv30Status::Ok;
  }
  void close_objects() override { ++closes; }
  bool objects_lost() override { return lost; }
  Nv30BufferManager* buffers() override { return running ? &manager_ : nullptr; }
  Nv30BufferManager* kept_buffers() override { return &manager_; }
  INv30MethodSink* sink() override { return running ? &sink_model : nullptr; }
  Nv30Status copy(const Nv30Copy& c) override {
    if (nv30buffer::Backend::take(fail_copy_after)) return Nv30Status::Timeout;
    copies.push_back(c);
    for (uint32_t line = 0; line < c.lines; ++line) {
      for (uint32_t i = 0; i < c.line_bytes; ++i) {
        uint8_t* from = gpu_.at(c.src_handle == kNv30HandleVram, uint64_t(int64_t(c.src_offset) + int64_t(line) * c.src_pitch) + i);
        uint8_t* to = gpu_.at(c.dst_handle == kNv30HandleVram, uint64_t(int64_t(c.dst_offset) + int64_t(line) * c.dst_pitch) + i);
        if (from == nullptr || to == nullptr) return Nv30Status::BadArgument;
        *to = *from;
      }
    }
    return Nv30Status::Ok;
  }
  Nv30Status fence(uint32_t* sequence) override {
    ++fences;
    if (nv30buffer::Backend::take(fail_fence_after)) return Nv30Status::Timeout;
    return gpu_.fence(sequence);
  }
  Nv30Status wait(uint32_t sequence) override {
    ++waits;
    if (nv30buffer::Backend::take(fail_wait_after)) return Nv30Status::Timeout;
    return gpu_.wait(sequence);
  }
  bool scanout(Nv30GdScanout* out) override {
    if (!has_scanout) return false;
    *out = scan;
    return true;
  }
  kernel::Mutex* lock() override { return &mutex; }

 private:
  Nv30BufferManager& manager_;
  nv30buffer::Backend& gpu_;
};

}  // namespace nv30gd
