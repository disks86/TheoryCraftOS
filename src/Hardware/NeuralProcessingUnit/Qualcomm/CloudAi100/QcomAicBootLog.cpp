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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBootLog.hpp"

namespace hardware::qcom_aic {

namespace {
constexpr uint32_t kChannelDown = reg::kChannelLogging + 1;
}

QcomAicBootLog::QcomAicBootLog(QcomAicMhi& mhi, allocators::IAllocator& allocator) : mhi_(mhi), allocator_(allocator) {}

MhiStatus QcomAicBootLog::open() {
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return MhiStatus::BadArgument;
  if (!buffers_.allocate(allocator_, uint64_t{kBootLogBuffers} * kBootLogBufferBytes)) [[unlikely]] return MhiStatus::NoMemory;
  if (!text_[current_].has_value()) text_[current_].emplace(allocator_);
  open_ = true;
  for (uint32_t i = 0; i < kBootLogBuffers; ++i) {
    const MhiStatus status = mhi_.post_receive(kChannelDown, QcomAicMhi::Buffer{buffers_.bus() + uint64_t{i} * kBootLogBufferBytes, kBootLogBufferBytes, i});
    if (status != MhiStatus::Ok) [[unlikely]] {
      // Buffers already posted stay with the device until the channel is reset: the caller resets the channel, then close() frees them.
      return status;
    }
    posted_[i] = true;
  }
  return MhiStatus::Ok;
}

void QcomAicBootLog::close() {
  kernel::ScopedMutex lock(mutex_);
  open_ = false;
  for (bool& p : posted_) p = false;
  buffers_.release();
}

bool QcomAicBootLog::is_open() {
  kernel::ScopedMutex lock(mutex_);
  return open_;
}

void QcomAicBootLog::on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) {
  kernel::ScopedMutex lock(mutex_);
  if (!open_ || channel != kChannelDown || cookie >= kBootLogBuffers) return;
  const uint32_t index = static_cast<uint32_t>(cookie);
  posted_[index] = false;
  if (code == CompletionCode::Invalid) return;   // dropped by a reset: not posted again
  const bool delivered = code == CompletionCode::Eot || code == CompletionCode::Success || code == CompletionCode::Overflow;
  if (delivered) {
    ConstByteView message = ConstByteView(buffers_.view()).subview(uint64_t{index} * kBootLogBufferBytes, kBootLogBufferBytes);
    driver::dma_invalidate(ByteView(buffers_.view()).subview(uint64_t{index} * kBootLogBufferBytes, kBootLogBufferBytes));
    message = message.first(bytes < kBootLogBufferBytes ? bytes : kBootLogBufferBytes);
    // One trailing NUL is not text (AIC100 sends it, AIC200 does not).
    if (!message.empty() && message[message.size() - 1] == 0) message = message.first(message.size() - 1);
    store(message);
  } else [[unlikely]] {
    ++failed_;
  }
  post(index);
}

void QcomAicBootLog::post(uint32_t index) {
  const MhiStatus status =
      mhi_.post_receive(kChannelDown, QcomAicMhi::Buffer{buffers_.bus() + uint64_t{index} * kBootLogBufferBytes, kBootLogBufferBytes, index});
  posted_[index] = status == MhiStatus::Ok;
}

void QcomAicBootLog::store(ConstByteView message) {
  ++messages_;
  if (!text_[current_].has_value()) [[unlikely]] return;
  const uint64_t needed = message.size() + 1;
  if (text_[current_].value().size() + needed > kBootLogBytes) compact(needed);
  ByteBuffer& text = text_[current_].value();
  if (!text.append(message) || !text.put8('\n')) [[unlikely]] ++dropped_;
}

void QcomAicBootLog::compact(uint64_t needed) {
  // Keep the newest whole messages that fit in half the bound, together with the one to come: copied into the other buffer.
  const ConstByteView old = text_[current_].value().view();
  const uint64_t target = kBootLogBytes / 2 > needed ? kBootLogBytes / 2 - needed : 0;
  uint64_t at = 0;
  uint32_t dropped = 0;
  while (at < old.size() && old.size() - at > target) {
    while (at < old.size() && old[at] != '\n') ++at;   // one message, up to and including its line feed
    if (at < old.size()) ++at;
    ++dropped;
  }
  dropped_ += dropped;
  const uint32_t other = current_ ^ 1;
  ByteBuffer& fresh = text_[other].emplace(allocator_);
  if (!fresh.append(old.subview(at))) [[unlikely]] {
    // No memory for the copy: the newer messages are given up as well.
    for (uint8_t byte : old.subview(at)) dropped_ += byte == '\n';
    text_[other].reset();
    text_[current_].value().clear();
    return;
  }
  text_[current_].reset();
  current_ = other;
}

bool QcomAicBootLog::copy_text(ByteBuffer& out) {
  kernel::ScopedMutex lock(mutex_);
  out.clear();
  const ByteBuffer* text = text_[current_].get();
  return !text || out.append(text->view());
}

uint32_t QcomAicBootLog::messages() {
  kernel::ScopedMutex lock(mutex_);
  return messages_;
}

uint32_t QcomAicBootLog::dropped_messages() {
  kernel::ScopedMutex lock(mutex_);
  return dropped_;
}

uint32_t QcomAicBootLog::failed_buffers() {
  kernel::ScopedMutex lock(mutex_);
  return failed_;
}

uint32_t QcomAicBootLog::posted() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (bool p : posted_) n += p;
  return n;
}

}  // namespace hardware::qcom_aic
