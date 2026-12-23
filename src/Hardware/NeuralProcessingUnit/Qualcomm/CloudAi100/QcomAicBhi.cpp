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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBhi.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

const char* bhi_status_name(BhiStatus status) {
  switch (status) {
    case BhiStatus::Ok:
      return "ok";
    case BhiStatus::LinkDown:
      return "PCIe link down";
    case BhiStatus::Timeout:
      return "image load timed out";
    case BhiStatus::Failed:
      return "device refused the image";
    case BhiStatus::NoMemory:
      return "out of memory";
    case BhiStatus::BadImage:
      return "bad image";
  }
  return "?";
}

uint32_t QcomAicSessionIds::next() {
  for (;;) {
    state_ ^= state_ << 13;
    state_ ^= state_ >> 7;
    state_ ^= state_ << 17;
    const uint32_t id = static_cast<uint32_t>(state_ >> 17) & kSessionMask;
    if (id != 0) return id;
  }
}

namespace {

// Waits for the status field (31:30) of `offset` to become nonzero. Ok with the field in *field; LinkDown or Timeout otherwise. With a nonzero
// `sequence` (BHIe, 5.3: bits 29:0 carry the sequence number of the completed transfer) only a status of that transfer counts, so a status left over
// from an earlier load is not taken for this one's.
BhiStatus wait_status(driver::IRegisterSpace& mhi, uint32_t offset, driver::ITimeSource& time, uint32_t* field, uint32_t sequence = 0,
                      uint64_t interval_us = kBhiPollIntervalUs) {
  bool link_down = false;
  uint32_t value = 0;
  const bool done = driver::IRegisterSpace::poll(time, kMhiTimeoutUs, interval_us, [&] {
    value = mhi.read32(offset);
    if (value == kLinkDown) {
      link_down = true;
      return true;
    }
    return (value >> kBhiStatusShift) != 0 && (sequence == 0 || (value & kSessionMask) == sequence);
  });
  *field = value >> kBhiStatusShift;
  if (link_down) [[unlikely]] return BhiStatus::LinkDown;
  if (!done) [[unlikely]] return BhiStatus::Timeout;
  return BhiStatus::Ok;
}

void write_pair(driver::IRegisterSpace& mhi, uint32_t high, uint32_t low, uint64_t value) {
  mhi.write32(high, static_cast<uint32_t>(value >> 32));
  mhi.write32(low, static_cast<uint32_t>(value));
}

}  // namespace

BhiStatus bhi_load(driver::IRegisterSpace& mhi, uint32_t bhi_offset, driver::ITimeSource& time, allocators::IAllocator& allocator, ConstByteView image,
                   QcomAicSessionIds& ids, BhiError* error) {
  *error = BhiError{};
  if (image.empty() || image.size() > 0xffffffffu) [[unlikely]] return BhiStatus::BadImage;
  // 7.4 step 3.1: the whole image in one coherent buffer.
  driver::DmaBuffer buffer;
  if (!buffer.allocate(allocator, image.size(), 4096, driver::DmaZone::Anywhere)) [[unlikely]] return BhiStatus::NoMemory;
  buffer.view().first(image.size()).copy_from(image);
  buffer.clean();
  // 7.4 step 3.2.
  mhi.write32(bhi_offset + reg::kBhiStatus, 0);
  write_pair(mhi, bhi_offset + reg::kBhiImgaddrHigh, bhi_offset + reg::kBhiImgaddrLow, buffer.bus());
  mhi.write32(bhi_offset + reg::kBhiImgsize, static_cast<uint32_t>(image.size()));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  mhi.write32(bhi_offset + reg::kBhiImgtxdb, ids.next());
  // 7.4 step 3.3.
  uint32_t field = 0;
  const BhiStatus waited = wait_status(mhi, bhi_offset + reg::kBhiStatus, time, &field);
  error->status = field;
  if (waited != BhiStatus::Ok) [[unlikely]] return waited;
  if (field != kBhiStatusSuccess) [[unlikely]] {
    error->errcode = mhi.read32(bhi_offset + reg::kBhiErrcode);
    error->errdbg1 = mhi.read32(bhi_offset + reg::kBhiErrdbg1);
    error->errdbg2 = mhi.read32(bhi_offset + reg::kBhiErrdbg2);
    error->errdbg3 = mhi.read32(bhi_offset + reg::kBhiErrdbg3);
    return BhiStatus::Failed;
  }
  return BhiStatus::Ok;
}

BhiStatus bhie_load(driver::IRegisterSpace& mhi, uint32_t bhie_offset, driver::ITimeSource& time, allocators::IAllocator& allocator, ConstByteView image,
                    uint32_t segment_bytes, QcomAicSessionIds& ids, BhiError* error) {
  *error = BhiError{};
  const uint64_t segments = bhie_segment_count(image.size(), segment_bytes);
  if (segments == 0 || segments > 0xffffffffu / 16) [[unlikely]] return BhiStatus::BadImage;
  // 7.4 step 4.1: one coherent buffer per segment, plus one for the vector table of {u64 bus address, u64 size} entries.
  List<driver::DmaBuffer> buffers(allocator);
  if (!buffers.reserve(segments)) [[unlikely]] return BhiStatus::NoMemory;
  driver::DmaBuffer table;
  if (!table.allocate(allocator, segments * 16, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return BhiStatus::NoMemory;
  ByteWriter entries(table.view());
  for (uint64_t i = 0; i < segments; ++i) {
    const uint64_t offset = i * segment_bytes;
    const uint64_t bytes = image.size() - offset < segment_bytes ? image.size() - offset : segment_bytes;
    driver::DmaBuffer segment;
    if (!segment.allocate(allocator, bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return BhiStatus::NoMemory;
    segment.view().first(bytes).copy_from(image.subview(offset, bytes));
    segment.clean();
    entries.le64(segment.bus());
    entries.le64(bytes);
    if (!buffers.push_back(static_cast<driver::DmaBuffer&&>(segment))) [[unlikely]] return BhiStatus::NoMemory;
  }
  table.clean();
  // 7.4 step 4.2.
  write_pair(mhi, bhie_offset + reg::kBhieTxvecaddrHigh, bhie_offset + reg::kBhieTxvecaddrLow, table.bus());
  mhi.write32(bhie_offset + reg::kBhieTxvecsize, static_cast<uint32_t>(segments * 16));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  const uint32_t sequence = ids.next();
  mhi.write32(bhie_offset + reg::kBhieTxvecdb, sequence);
  // 7.4 step 4.3.
  uint32_t field = 0;
  const BhiStatus waited = wait_status(mhi, bhie_offset + reg::kBhieTxvecstatus, time, &field, sequence);
  error->status = field;
  if (waited != BhiStatus::Ok) [[unlikely]] return waited;
  if (field != kBhieStatusComplete) [[unlikely]] return BhiStatus::Failed;
  return BhiStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------ RDDM

BhiStatus QcomAicRddm::prepare() {
  if (prepared()) return BhiStatus::Ok;
  const uint64_t segments = bhie_segment_count(bytes_, segment_bytes_);
  if (segments == 0 || segments > 0xffffffffu / 16) [[unlikely]] return BhiStatus::BadImage;
  if (!segments_.reserve(segments)) [[unlikely]] return BhiStatus::NoMemory;
  driver::DmaBuffer table;
  if (!table.allocate(allocator_, segments * 16, 4096, driver::DmaZone::Anywhere)) [[unlikely]] {
    release();
    return BhiStatus::NoMemory;
  }
  ByteWriter entries(table.view());
  for (uint64_t i = 0; i < segments; ++i) {
    const uint64_t offset = i * segment_bytes_;
    const uint64_t bytes = bytes_ - offset < segment_bytes_ ? bytes_ - offset : segment_bytes_;
    driver::DmaBuffer segment;
    if (!segment.allocate(allocator_, bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] {
      release();
      return BhiStatus::NoMemory;
    }
    entries.le64(segment.bus());
    entries.le64(bytes);
    if (!segments_.push_back(static_cast<driver::DmaBuffer&&>(segment))) [[unlikely]] {
      release();
      return BhiStatus::NoMemory;
    }
  }
  table.clean();
  table_ = static_cast<driver::DmaBuffer&&>(table);
  return BhiStatus::Ok;
}

void QcomAicRddm::program(driver::IRegisterSpace& mhi, uint32_t bhie_offset, QcomAicSessionIds& ids) {
  if (!prepared()) [[unlikely]] return;
  write_pair(mhi, bhie_offset + reg::kBhieRxvecaddrHigh, bhie_offset + reg::kBhieRxvecaddrLow, table_.bus());
  mhi.write32(bhie_offset + reg::kBhieRxvecsize, static_cast<uint32_t>(segments_.count() * 16));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  sequence_ = ids.next();
  mhi.write32(bhie_offset + reg::kBhieRxvecdb, sequence_);
}

BhiStatus QcomAicRddm::collect(driver::IRegisterSpace& mhi, uint32_t bhie_offset, driver::ITimeSource& time, IQcomAicDumpSink& sink) {
  if (!prepared() || sequence_ == 0) [[unlikely]] return BhiStatus::Failed;
  uint32_t field = 0;
  const BhiStatus waited = wait_status(mhi, bhie_offset + reg::kBhieRxvecstatus, time, &field, sequence_, kPollIntervalUs);
  if (waited != BhiStatus::Ok) [[unlikely]] return waited;
  if (field != kBhieStatusComplete) [[unlikely]] return BhiStatus::Failed;
  if (!sink.begin(bytes_)) [[unlikely]] return BhiStatus::Failed;
  uint64_t left = bytes_;
  for (driver::DmaBuffer& segment : segments_) {
    const uint64_t bytes = left < segment_bytes_ ? left : segment_bytes_;
    segment.invalidate();   // the device wrote, the CPU reads
    if (!sink.append(segment.view().first(bytes))) [[unlikely]] {
      sink.end(false);
      return BhiStatus::Failed;
    }
    left -= bytes;
  }
  sink.end(true);
  return BhiStatus::Ok;
}

void QcomAicRddm::release() {
  segments_.clear();
  table_.release();
  sequence_ = 0;
}

}  // namespace hardware::qcom_aic
