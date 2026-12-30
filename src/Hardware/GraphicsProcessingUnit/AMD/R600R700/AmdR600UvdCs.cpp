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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600UvdCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvdCs.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_r600 {

namespace {

class Buffers final : public amd_radeon::IAmdRadeonUvdCsBuffers {
 public:
  explicit Buffers(IAmdR600UvdCsBuffers& inner) : inner_(inner) {}
  bool uvd_buffer(uint32_t index, amd_radeon::UvdCsBuffer* out) override {
    AmdR600UvdCsBuffer buffer;
    if (!inner_.buffer(index, &buffer)) [[unlikely]] return false;
    out->gpu_address = buffer.gpu_address;
    out->bytes = buffer.bytes;
    return true;
  }
  bool uvd_read(uint32_t index, uint64_t offset, ByteView out) override { return inner_.read(index, offset, out); }

 private:
  IAmdR600UvdCsBuffers& inner_;
};

class AmdR600UvdSubmissions final : public IAmdR600UvdSubmissions {
 public:
  AmdR600UvdSubmissions(const AmdR600Chip& chip, IAmdR600UvdBlock& block, IAmdR600UvdClocks& clocks, driver::ITimeSource& time)
      : chip_(chip), block_(block), clocks_(clocks), time_(time) {
    sessions_.emplace(kUvdSessions);
  }
  AmdR600UvdSubmissions(const AmdR600UvdSubmissions&) = delete;
  AmdR600UvdSubmissions& operator=(const AmdR600UvdSubmissions&) = delete;

  AmdR600UvdCsStatus check(ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, bool has_relocs, IAmdR600UvdCsBuffers& buffers,
                           uint64_t client, amd_radeon::CsError* error) override;
  AmdR600UvdStatus close_client(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool, uint64_t client) override;
  bool idle() override;
  void block_stopped() override;
  bool clocks_up() const override;
  uint32_t session_count() const override { return sessions_->count(); }
  bool holds(uint32_t handle, uint64_t client) const override {
    return sessions_->find(handle, client) == amd_radeon::AmdRadeonUvdSessions::Result::Ok;
  }

 private:
  [[nodiscard]] bool raise_clocks();

  AmdR600Chip chip_;
  IAmdR600UvdBlock& block_;
  IAmdR600UvdClocks& clocks_;
  driver::ITimeSource& time_;
  Optional<amd_radeon::AmdRadeonUvdSessions> sessions_;   // always set; made again by block_stopped()
  mutable kernel::Mutex clock_lock_;
  bool raised_ = false;
  uint64_t last_use_us_ = 0;
};

}  // namespace

bool AmdR600UvdSubmissions::raise_clocks() {
  kernel::ScopedMutex guard(clock_lock_);
  last_use_us_ = time_.now_us();
  if (raised_) return true;
  if (!clocks_.set_uvd_clocks(amd_radeon::uvd::kDecodeVclk, amd_radeon::uvd::kDecodeDclk)) [[unlikely]] {
    (void)clocks_.set_uvd_clocks(0, 0);   // leave the UPLL asleep rather than half programmed
    return false;
  }
  raised_ = true;
  return true;
}

bool AmdR600UvdSubmissions::clocks_up() const {
  kernel::ScopedMutex guard(clock_lock_);
  return raised_;
}

AmdR600UvdCsStatus AmdR600UvdSubmissions::check(ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, bool has_relocs,
                                                IAmdR600UvdCsBuffers& buffers, uint64_t client,
                                                amd_radeon::CsError* error) {
  *error = amd_radeon::CsError::Ok;
  if (!block_.started()) [[unlikely]] return AmdR600UvdCsStatus::NotRunning;
  // RadeonKmsCore 13.1: work arriving raises the decode clocks before the stream is looked at (a refused IB keeps them up until the
  // idle check, as any other use).
  if (!raise_clocks()) [[unlikely]] return AmdR600UvdCsStatus::ClockFailed;
  amd_radeon::UvdCsCheck parameters;
  parameters.chip = &chip_.radeon();
  parameters.firmware_address = block_.buffer_mc();
  parameters.client = client;
  parameters.has_relocs = has_relocs;
  Buffers adapter(buffers);
  const amd_radeon::CsError result = amd_radeon::uvd_cs_check(parameters, ib, relocs, adapter, *sessions_);
  if (result != amd_radeon::CsError::Ok) [[unlikely]] {
    *error = result;
    return AmdR600UvdCsStatus::Refused;
  }
  return AmdR600UvdCsStatus::Ok;
}

AmdR600UvdStatus AmdR600UvdSubmissions::close_client(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                                     uint64_t client) {
  uint32_t handles[amd_radeon::uvd::kMaxSessions] = {};
  const uint32_t held = sessions_->handles_of(client, ArrayView<uint32_t>(handles, amd_radeon::uvd::kMaxSessions));
  const uint32_t count = held < amd_radeon::uvd::kMaxSessions ? held : amd_radeon::uvd::kMaxSessions;
  if (count == 0) return AmdR600UvdStatus::Ok;
  AmdR600UvdStatus first = AmdR600UvdStatus::Ok;
  const bool running = block_.started();
  const bool clocked = running && raise_clocks();
  if (!running) [[unlikely]] first = AmdR600UvdStatus::NotStarted;
  else if (!clocked) [[unlikely]] first = AmdR600UvdStatus::ClockFailed;
  for (uint32_t i = 0; i < count; ++i) {
    if (clocked) {
      const AmdR600UvdStatus sent = block_.destroy_session(scheduler, pool, handles[i]);
      if (sent != AmdR600UvdStatus::Ok && first == AmdR600UvdStatus::Ok) [[unlikely]] first = sent;
    }
    (void)sessions_->destroy(handles[i]);
  }
  return first;
}

bool AmdR600UvdSubmissions::idle() {
  kernel::ScopedMutex guard(clock_lock_);
  if (!raised_) return false;
  const uint64_t now = time_.now_us();
  amd_radeon::AmdRadeonFenceRing& fences = block_.fences();
  if (block_.started() && fences.last_emitted() > fences.last_complete()) {
    last_use_us_ = now;   // work outstanding: the idle second starts when it is done
    return true;
  }
  if (now - last_use_us_ < kUvdIdleUs) return true;
  (void)clocks_.set_uvd_clocks(0, 0);   // a failure leaves the PLL on its bypass clock, which is off for UVD's purposes
  raised_ = false;
  return false;
}

void AmdR600UvdSubmissions::block_stopped() {
  // The firmware forgot its sessions with its state (13.1: the image is copied again at the next start): every handle is free.
  sessions_.reset();
  sessions_.emplace(kUvdSessions);
  kernel::ScopedMutex guard(clock_lock_);
  raised_ = false;   // the block's stop left the UPLL asleep
}

UniquePointer<IAmdR600UvdSubmissions> make_uvd_submissions(allocators::IAllocator& allocator, const AmdR600Chip& chip,
                                                           IAmdR600UvdBlock& block, IAmdR600UvdClocks& clocks, driver::ITimeSource& time) {
  return UniquePointer<IAmdR600UvdSubmissions>::make_as<AmdR600UvdSubmissions>(allocator, chip, block, clocks, time);
}

}  // namespace hardware::amd_r600
