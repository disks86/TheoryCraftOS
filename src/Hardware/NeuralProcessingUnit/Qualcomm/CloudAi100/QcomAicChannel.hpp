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

// What the protocols on the card's MHI channels have in common (docs/Hardware/Qualcomm/CloudAi100.md 7.6, 8.1, 10.1): the call through which a channel
// pair's transfers come back to its protocol, and the sink a crash dump is written into (the Sahara memory dump of 8.5 and the SSR dump of 15.4).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhiFormat.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_aic {

// A protocol bound to a channel pair. The device routes IMhiListener::on_transfer to the client of the channel's pair; the call comes from inside the
// event pass of QcomAicMhi (see its file comment): the client may queue transfers and post receive buffers, and must not wait for anything. A transfer
// that completes with CompletionCode::Invalid was dropped by a channel reset: the client must not post it again.
class IQcomAicChannelClient {
 public:
  virtual void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) = 0;

 protected:
  constexpr IQcomAicChannelClient() = default;
  ~IQcomAicChannelClient() = default;
};

// Where a crash dump goes. begin() announces the whole size; append() is called with the bytes in order; end() says whether everything announced arrived.
// A producer calls end() exactly once after a successful begin(). Called from the event pass: no waiting.
class IQcomAicDumpSink {
 public:
  [[nodiscard]] virtual bool begin(uint64_t total_bytes) = 0;   // false: no room, the producer discards the dump
  [[nodiscard]] virtual bool append(ConstByteView bytes) = 0;   // false: the producer abandons the dump
  virtual void end(bool complete) = 0;

 protected:
  constexpr IQcomAicDumpSink() = default;
  ~IQcomAicDumpSink() = default;
};

// A dump sink in memory: the last complete dump, up to `limit` bytes (a dump announced larger is refused). Thread-safe.
class QcomAicDumpBuffer final : public IQcomAicDumpSink {
 public:
  QcomAicDumpBuffer(allocators::IAllocator& allocator, uint64_t limit) : allocator_(allocator), limit_(limit) {}

  bool begin(uint64_t total_bytes) override;
  bool append(ConstByteView bytes) override;
  void end(bool complete) override;

  // Copies the last complete dump into `out`; false when there is none (or `out` could not take it).
  [[nodiscard]] bool copy_last(ByteBuffer& out);
  bool has_dump();
  uint32_t complete_dumps() const { return __atomic_load_n(&complete_, __ATOMIC_RELAXED); }
  uint32_t abandoned_dumps() const { return __atomic_load_n(&abandoned_, __ATOMIC_RELAXED); }
  uint32_t refused_dumps() const { return __atomic_load_n(&refused_, __ATOMIC_RELAXED); }

 private:
  allocators::IAllocator& allocator_;
  const uint64_t limit_;
  kernel::Mutex mutex_;
  Optional<ByteBuffer> data_;   // the dump being collected, or the last complete one
  uint64_t expected_ = 0;
  bool collecting_ = false;
  bool ready_ = false;
  uint32_t complete_ = 0, abandoned_ = 0, refused_ = 0;
};

}  // namespace hardware::qcom_aic
