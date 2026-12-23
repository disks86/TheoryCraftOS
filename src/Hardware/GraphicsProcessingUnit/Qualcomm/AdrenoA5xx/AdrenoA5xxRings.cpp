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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRings.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a5xx {

uint32_t AdrenoA5xxShadowRptr::read_rptr() {
  if (dword_.size() < 4) [[unlikely]] return 0xFFFFFFFF;   // outside every ring: the ring reports BadRptr
  driver::dma_invalidate(dword_);
  ByteReader reader{ConstByteView(dword_)};
  return reader.le32();
}

bool AdrenoA5xxRings::create_ring(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, Slot& slot) {
  if (!slot.ring_buffer.create(allocator, map, adreno_cs::kRingBytes, kMapReadWrite)) [[unlikely]] return false;
  if (!slot.memptrs_buffer.create(allocator, map, adreno_cs::kMemptrsBytes, kMapReadWrite)) [[unlikely]] {
    (void)slot.ring_buffer.release(map);
    return false;
  }
  if (!slot.ring.attach(slot.ring_buffer.view().first(adreno_cs::kRingBytes), slot.ring_buffer.gpu_address()) ||
      !slot.memptrs.attach(slot.memptrs_buffer.view().first(adreno_cs::kMemptrsBytes), slot.memptrs_buffer.gpu_address())) [[unlikely]] {
    (void)slot.memptrs_buffer.release(map);
    (void)slot.ring_buffer.release(map);
    slot.ring = adreno_cs::Ring();
    slot.memptrs = adreno_cs::Memptrs();
    return false;
  }
  return true;
}

bool AdrenoA5xxRings::create_records(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, uint32_t rings) {
  const uint64_t record_bytes = adreno_cs::preempt_buffer_bytes(adreno_cs::Generation::A5xx, 0);
  for (uint32_t i = 0; i < rings; ++i) {
    Slot& slot = slots_[i];
    if (!slot.record.create(allocator, map, record_bytes, kMapPrivileged) ||
        !slot.counter.create(allocator, map, kPreemptCounterBytes, kMapReadWrite)) [[unlikely]]
      return false;
    // magic, cntl and counter once at allocation (10); the per-init fields follow in reset_for_init().
    adreno_cs::PreemptRecordInit init;
    init.cntl = kRbCntl;
    init.rptr_shadow = shadow_address(i);
    init.ring_base = slot.ring.gpu_address();
    init.counter = slot.counter.gpu_address();
    if (!adreno_cs::write_preempt_record(adreno_cs::Generation::A5xx, slot.record.view(), init)) [[unlikely]] return false;
    slot.record.clean();
  }
  return true;
}

bool AdrenoA5xxRings::drop_records(IAdrenoA5xxGpuMap& map) {
  bool ok = true;
  for (Slot& slot : slots_) {
    ok &= slot.record.release(map);
    ok &= slot.counter.release(map);
  }
  return ok;
}

bool AdrenoA5xxRings::drop_rings(IAdrenoA5xxGpuMap& map, uint32_t from_ring) {
  bool ok = true;
  for (uint32_t i = from_ring; i < kMaxRings; ++i) {
    Slot& slot = slots_[i];
    ok &= slot.memptrs_buffer.release(map);
    ok &= slot.ring_buffer.release(map);
    slot.ring = adreno_cs::Ring();
    slot.memptrs = adreno_cs::Memptrs();
    slot.shadow_reader.attach(ByteView());
  }
  return ok;
}

RingsStatus AdrenoA5xxRings::create(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, const ChipInfo& chip, bool where_am_i) {
  if (count_ != 0) [[unlikely]] return RingsStatus::BadRing;
  uint32_t wanted = where_am_i ? chip.rings : 1;
  if (wanted == 0 || wanted > kMaxRings) [[unlikely]] wanted = 1;
  uint32_t made = 0;
  while (made < wanted && create_ring(allocator, map, slots_[made])) ++made;
  if (made == 0) [[unlikely]] return RingsStatus::OutOfMemory;
  bool ok = true;
  // Every fallback (probe steps 5 and 6) ends at one ring without preemption; the shadow is kept for that ring when it could be made.
  auto fall_back = [&]() {
    ok &= drop_records(map);
    ok &= drop_rings(map, 1);
    ok &= shadow_.release(map);
    made = 1;
    // Without even that dword the ring is read through CP_RB_RPTR and no CP_WHERE_AM_I is emitted (has_shadow() is false).
    if (where_am_i) (void)shadow_.create(allocator, map, 4, kMapReadWrite);
  };
  if (made < wanted) [[unlikely]] fall_back();
  if (ok && where_am_i && !shadow_.ready() && !shadow_.create(allocator, map, uint64_t{made} * 4, kMapReadWrite)) [[unlikely]] {
    if (made > 1) fall_back();
  }
  if (ok && made > 1 && (!shadow_.ready() || !create_records(allocator, map, made))) [[unlikely]] fall_back();
  if (!ok) [[unlikely]] return RingsStatus::OutOfMemory;   // an unmap failed while falling back: what is left stays mapped
  count_ = made;
  for (uint32_t i = 0; i < count_; ++i)
    slots_[i].shadow_reader.attach(shadow_.ready() ? shadow_.view().subview(uint64_t{i} * 4, 4) : ByteView());
  reset_for_init();
  return RingsStatus::Ok;
}

bool AdrenoA5xxRings::release(IAdrenoA5xxGpuMap& map) {
  bool ok = drop_records(map);
  ok &= drop_rings(map, 0);
  ok &= shadow_.release(map);
  count_ = 0;
  return ok;
}

void AdrenoA5xxRings::write_record_fields(uint32_t index) {
  Slot& slot = slots_[index];
  if (!slot.record.ready()) return;
  ByteView view = slot.record.view();
  auto store32 = [&](uint32_t offset, uint32_t value) {
    ByteWriter w(view.subview(offset, 4));
    w.le32(value);
  };
  auto store64 = [&](uint32_t offset, uint64_t value) {
    ByteWriter w(view.subview(offset, 8));
    w.le64(value);
  };
  store32(record::kData, 0);
  store32(record::kInfo, 0);
  store32(record::kWptr, 0);
  store32(record::kRptr, 0);
  store64(record::kRbase, slot.ring.gpu_address());
  store64(record::kRptrAddr, shadow_address(index));
  driver::dma_clean(view.first(adreno_cs::kA5xxRecordHeaderBytes));
}

void AdrenoA5xxRings::reset_for_init() {
  for (uint32_t i = 0; i < count_; ++i) {
    Slot& slot = slots_[i];
    slot.ring.reset();
    slot.memptrs.set_rptr(0);
    slot.memptrs.clean();
    write_record_fields(i);
  }
  zero_shadows();
}

void AdrenoA5xxRings::zero_shadows() {
  if (!shadow_.ready()) return;
  shadow_.view().fill(0);
  shadow_.clean();
}

void AdrenoA5xxRings::set_record_wptr(uint32_t index, uint32_t wptr) {
  if (index >= count_ || !slots_[index].record.ready()) [[unlikely]] return;
  ByteView view = slots_[index].record.view();
  ByteWriter w(view.subview(record::kWptr, 4));
  w.le32(wptr);
  driver::dma_clean(view.first(adreno_cs::kA5xxRecordHeaderBytes));
}

ConstByteView AdrenoA5xxRings::record_header(uint32_t index) const {
  if (index >= count_ || !slots_[index].record.ready()) return ConstByteView();
  return ConstByteView(slots_[index].record.view().first(adreno_cs::kA5xxRecordHeaderBytes));
}

}  // namespace hardware::adreno_a5xx
