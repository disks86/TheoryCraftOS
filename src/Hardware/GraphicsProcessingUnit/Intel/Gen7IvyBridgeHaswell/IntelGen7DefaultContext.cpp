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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7DefaultContext.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Workarounds.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kPage = 4096;
constexpr uint32_t page_round_up(uint32_t bytes) { return (bytes + (kPage - 1)) & ~(kPage - 1); }

}  // namespace

MemStatus context_image_bytes(const Gen7Variant& variant, IIntelGen7Mmio& mmio, uint32_t* bytes) {
  if (variant.hsw()) {
    *bytes = kHaswellContextBytes;   // the hardware-reported size is not used on Haswell
    return MemStatus::Ok;
  }
  uint32_t v = 0;
  if (!mmio.read32(kGen7CxtSize, &v)) [[unlikely]] return MemStatus::NoWake;
  if (v == 0xffffffffu) [[unlikely]] return MemStatus::Dead;
  const uint32_t units = ((v >> 9) & 0x7fu) + (v & 0x3fu);
  if (units == 0) [[unlikely]] return MemStatus::BadArgument;
  *bytes = page_round_up(units * 64);
  return MemStatus::Ok;
}

MemStatus write_golden_batch(ByteView out, uint32_t ggtt) {
  if (out.size() < uint64_t{golden::kBatchDwords} * 4) [[unlikely]] return MemStatus::BadArgument;
  uint32_t batch[golden::kBatchDwords];
  for (uint32_t i = 0; i < golden::kBatchDwords; ++i) batch[i] = golden::kBatch[i];
  for (uint32_t offset : golden::kRelocations) {
    const uint32_t index = offset / 4;
    if (index >= golden::kBatchDwords) [[unlikely]] return MemStatus::BadArgument;
    uint32_t sum = 0;
    if (__builtin_add_overflow(batch[index], ggtt, &sum)) [[unlikely]] return MemStatus::BadArgument;
    batch[index] = sum;
  }
  ByteWriter writer(out);
  for (uint32_t d : batch) writer.le32(d);
  return writer.ok() ? MemStatus::Ok : MemStatus::BadArgument;
}

MemStatus IntelGen7DefaultContext::record(intel_mem::IntelMemCommandWriter& w, uint32_t image, uint32_t save, uint32_t batch) {
  // Into a local buffer first, so that `w` receives all of it or nothing.
  uint32_t local[kRecordingDwords];
  intel_mem::IntelMemCommandWriter s(ArrayView<uint32_t>(local, kRecordingDwords));
  ContextSwitch to_new;
  to_new.image = image;
  to_new.image_valid = false;   // a never-used image: restore inhibit
  MemStatus st = commands_.switch_context(s, to_new);
  if (st == MemStatus::Ok) st = commands_.flush(s, Engine::Render);
  if (st == MemStatus::Ok) st = emit_context_workarounds(s, variant_);
  if (st == MemStatus::Ok) st = commands_.flush(s, Engine::Render);
  if (st == MemStatus::Ok) st = commands_.batch_start(s, batch, intel_mem::BatchMode::Privileged);
  ContextSwitch away;
  away.image = save;
  away.image_valid = false;
  if (st == MemStatus::Ok) st = commands_.switch_context(s, away);   // the hardware saves the default image here
  if (st == MemStatus::Ok) st = commands_.flush(s, Engine::Render);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!w.room(static_cast<uint32_t>(s.count()))) [[unlikely]] return MemStatus::NoSpace;
  if (!w.emit(ArrayView<const uint32_t>(local, s.count()))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelGen7DefaultContext::create() {
  if (ready_) [[unlikely]] return MemStatus::Busy;
  uint32_t bytes = 0;
  MemStatus st = context_image_bytes(variant_, mmio_, &bytes);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  Gen7GgttObject image, save, batch;
  bool have_image = false, have_save = false, have_batch = false;
  auto cleanup = [&] {
    if (have_batch) objects_.release(batch);
    if (have_save) objects_.release(save);
    if (have_image) objects_.release(image);
  };
  st = objects_.allocate(bytes, Gen7Usage::ContextImage, &image);
  have_image = st == MemStatus::Ok;
  if (st == MemStatus::Ok) {
    st = objects_.allocate(bytes, Gen7Usage::ContextImage, &save);
    have_save = st == MemStatus::Ok;
  }
  if (st == MemStatus::Ok) {
    st = objects_.allocate(page_round_up(golden::kBatchDwords * 4), Gen7Usage::Uncached, &batch);
    have_batch = st == MemStatus::Ok;
  }
  if (st == MemStatus::Ok && (image.cpu.size() < bytes || save.cpu.size() < bytes || ((image.ggtt | save.ggtt | batch.ggtt) & 0xfffu) != 0))
      [[unlikely]] {
    st = MemStatus::BadArgument;
  }
  if (st == MemStatus::Ok) st = write_golden_batch(batch.cpu, batch.ggtt);
  uint32_t commands[kRecordingDwords];
  intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(commands, kRecordingDwords));
  if (st == MemStatus::Ok) st = record(w, image.ggtt, save.ggtt, batch.ggtt);
  if (st == MemStatus::Ok) st = ring_.run(ArrayView<const uint32_t>(commands, w.count()));
  // The kept copy of the saved image.
  kept_.clear();
  if (st == MemStatus::Ok && !kept_.append(ConstByteView(image.cpu.first(bytes)))) [[unlikely]] st = MemStatus::OutOfMemory;
  if (st != MemStatus::Ok) [[unlikely]] {
    kept_.clear();
    cleanup();
    return st;
  }
  // The scratch image and the batch are no longer needed (the ring has completed); the default image stays for forced reloads.
  objects_.release(batch);
  objects_.release(save);
  image_ = image;
  bytes_ = bytes;
  ready_ = true;
  return MemStatus::Ok;
}

void IntelGen7DefaultContext::destroy() {
  if (!ready_) return;
  objects_.release(image_);
  image_ = Gen7GgttObject{};
  kept_.clear();
  bytes_ = 0;
  ready_ = false;
}

MemStatus IntelGen7DefaultContext::fill_new_image(ByteView image) const {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (image.size() != bytes_) [[unlikely]] return MemStatus::BadArgument;
  return image.copy_from(kept_.view()) ? MemStatus::Ok : MemStatus::BadArgument;
}

}  // namespace hardware::intel_gen7
