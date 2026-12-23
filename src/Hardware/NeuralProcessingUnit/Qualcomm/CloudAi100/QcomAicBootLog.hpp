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

// The boot log on channels 12/13 while the card runs its SBL (docs/Hardware/Qualcomm/CloudAi100.md 7.7, 9.4, 10.1, 13.4): 16 receive buffers of 512
// bytes stay posted; each completed buffer (an overflowed one too: it holds the first 512 bytes of a longer line) is one message of the reported
// length, stored without one trailing NUL, and the buffer is posted again. A buffer that completed with any other error is dropped (not stored) and
// posted again; one dropped by a channel reset is not.
//
// Storage. The messages are kept as text, each ending in a line feed, up to kBootLogBytes; when a message does not fit, the oldest messages are
// dropped (whole messages, counted in dropped_messages()). Linux keeps every message; a bound is this OS's choice, since a card left in SBL can log
// without end.
//
// Threads. Every entry point takes mutex_ (on_transfer from the MHI event pass, open/close/copy_text from the device's thread). Lock order: mutex_,
// then the MHI's ring lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_aic {

inline constexpr uint32_t kBootLogBuffers = 16;
inline constexpr uint32_t kBootLogBufferBytes = 512;
inline constexpr uint64_t kBootLogBytes = 64 * 1024;

class QcomAicBootLog final : public IQcomAicChannelClient {
 public:
  explicit QcomAicBootLog(QcomAicMhi& mhi, allocators::IAllocator& allocator);
  QcomAicBootLog(const QcomAicBootLog&) = delete;
  QcomAicBootLog& operator=(const QcomAicBootLog&) = delete;
  ~QcomAicBootLog() { close(); }

  // After start_pair(kChannelLogging): the buffers allocated and all 16 posted. The text kept so far stays (a re-boot appends to it).
  [[nodiscard]] MhiStatus open();
  // After the channels were reset: the buffers freed. The text stays readable.
  void close();
  bool is_open();

  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;

  // The log as text (every message followed by a line feed).
  [[nodiscard]] bool copy_text(ByteBuffer& out);
  uint32_t messages();
  uint32_t dropped_messages();   // the oldest messages given up to stay within kBootLogBytes
  uint32_t failed_buffers();     // buffers that completed with an error (not stored)
  uint32_t posted();

 private:
  void store(ConstByteView message);
  void compact(uint64_t needed);
  void post(uint32_t index);

  QcomAicMhi& mhi_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  driver::DmaBuffer buffers_;   // kBootLogBuffers x kBootLogBufferBytes
  bool posted_[kBootLogBuffers] = {};
  bool open_ = false;
  // The text, in one of two buffers (compaction copies the newest part into the other one).
  Optional<ByteBuffer> text_[2];
  uint32_t current_ = 0;
  uint32_t messages_ = 0, dropped_ = 0, failed_ = 0;
};

}  // namespace hardware::qcom_aic
