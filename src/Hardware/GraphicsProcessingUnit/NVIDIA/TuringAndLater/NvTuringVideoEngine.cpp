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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEngine.hpp"

namespace hardware::nv_turing {

using F = NvTuringFifoStatus;
using Kind = nv_gsp::NvGspEngineKind;

namespace {

// 13.2: every NVDEC buffer address goes to the engine as address >> 8 in 32 bits.
constexpr uint64_t kVideoAddressLimit = uint64_t{1} << 40;
constexpr uint64_t kVideoAlignment = 256;

class Guard {
 public:
  explicit Guard(kernel::Mutex& m) : m_(m) { m_.lock(); }
  ~Guard() { m_.unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  kernel::Mutex& m_;
};

}  // namespace

F NvTuringGspVideoEngine::start(NvTuringGspHost& host) {
  stop();
  Guard guard(lock_);
  if (!host.running()) [[unlikely]] return F::Unsupported;
  NvTuringGspChannel* channel = nullptr;
  const F created = host.create_channel(Kind::Nvdec, 0, &channel);
  if (created != F::Ok) [[unlikely]] return created;
  host_ = &host;
  channel_ = channel;
  class_ = host.engine_class(Kind::Nvdec);
  generation_ = host.generation();
  return F::Ok;
}

void NvTuringGspVideoEngine::stop() {
  Guard guard(lock_);
  if (host_ != nullptr && channel_ != nullptr) {
    // A free RM refused leaves the channel in the host's slot, which tries again when the host stops; it is not this engine's any more.
    (void)host_->destroy_channel(channel_);
  }
  host_ = nullptr;
  channel_ = nullptr;
  class_ = 0;
}

void NvTuringGspVideoEngine::abandon() {
  Guard guard(lock_);
  host_ = nullptr;
  channel_ = nullptr;
  class_ = 0;
}

bool NvTuringGspVideoEngine::running() const {
  Guard guard(lock_);
  return channel_ != nullptr;
}

uint32_t NvTuringGspVideoEngine::video_class() const {
  Guard guard(lock_);
  return class_;
}

bool NvTuringGspVideoEngine::allocate(uint64_t bytes, NvTuringVideoMemory* out) {
  if (out == nullptr) [[unlikely]] return false;
  release(*out);
  Guard guard(lock_);
  if (channel_ == nullptr || bytes == 0) [[unlikely]] return false;
  if (!out->buffer.allocate(allocator_, bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  uint64_t generation = 0;
  const Optional<uint64_t> va = host_->map_system(out->buffer, &generation);
  if (!va.has_value() || (va.value() & (kVideoAlignment - 1)) != 0 || va.value() > kVideoAddressLimit - out->buffer.size()) [[unlikely]] {
    if (va.has_value()) host_->unmap_system(va.value(), out->buffer.size(), generation);
    out->buffer.release();
    return false;
  }
  out->va = va.value();
  out->generation = generation;
  return true;
}

void NvTuringGspVideoEngine::release(NvTuringVideoMemory& memory) {
  {
    Guard guard(lock_);
    if (memory.va != 0 && host_ != nullptr) host_->unmap_system(memory.va, memory.buffer.size(), memory.generation);
  }
  memory.va = 0;
  memory.generation = 0;
  memory.buffer.release();
}

bool NvTuringGspVideoEngine::mapped(const NvTuringVideoMemory& memory) const {
  Guard guard(lock_);
  return channel_ != nullptr && memory.va != 0 && memory.generation == generation_ && host_->generation() == generation_;
}

F NvTuringGspVideoEngine::run(ArrayView<const uint32_t> words, uint64_t timeout_us) {
  Guard guard(lock_);
  if (channel_ == nullptr) [[unlikely]] return F::Unsupported;
  uint32_t sequence = 0;
  const F submitted = host_->submit(*channel_, words, &sequence);
  if (submitted != F::Ok) [[unlikely]] return submitted;
  return host_->wait(*channel_, sequence, timeout_us);
}

}  // namespace hardware::nv_turing
