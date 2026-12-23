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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueQuery.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

constexpr uint32_t kHeapCount = static_cast<uint32_t>(HeapId::Count);
constexpr uint32_t kAreaCount = sizeof(kStaticDataAreas) / sizeof(kStaticDataAreas[0]);

struct CoreModel {
  uint64_t bvnc;
  const char* name;
};
constexpr CoreModel kModels[] = {
    {(33ull << 48) | (15ull << 32) | (11ull << 16) | 3, "AXE-1-16M"},
    {(36ull << 48) | (52ull << 32) | (104ull << 16) | 182, "BXM-4-64"},
    {(36ull << 48) | (53ull << 32) | (104ull << 16) | 796, "BXS-4-64"},
};

// The checks shared by the two arrays; true when only the count and stride were asked for (or set).
GpuStatus check_array(ByteView dest, uint32_t elements, uint32_t native, uint32_t* stride, uint32_t* count, bool* size_only) {
  *size_only = false;
  if (*count == 0 || dest.empty()) {
    *count = elements;
    *stride = native;
    *size_only = true;
    return GpuStatus::Ok;
  }
  if (*stride == 0 || *count < elements) [[unlikely]] return GpuStatus::Invalid;
  if (uint64_t{*stride} * elements > dest.size()) [[unlikely]] return GpuStatus::Invalid;
  return GpuStatus::Ok;
}

// Element i: the first min(stride, native) bytes of `element`, the rest of the stride zeroed.
void put_element(ByteView dest, uint32_t index, uint32_t stride, ConstByteView element) {
  const ByteView slot = dest.subview(uint64_t{index} * stride, stride);
  slot.fill(0);
  const uint64_t n = element.size() < stride ? element.size() : stride;
  slot.first(n).copy_from(element.first(n));
}

}  // namespace

GpuInfoQuery query_gpu_info(const Bvnc& bvnc, const PvrRogueDeviceInfo& info) {
  GpuInfoQuery out;
  out.gpu_id = bvnc.packed();
  out.num_phantoms = static_cast<uint32_t>((info.value(Feature::NumClusters) + 3) / 4);
  return out;
}

HeapInfoQuery query_heap(const PvrRogueDeviceInfo& info, HeapId heap) {
  const uint32_t index = static_cast<uint32_t>(heap);
  HeapInfoQuery out;
  if (index >= kHeapCount) [[unlikely]] return out;
  out.base = kHeaps[index].base;
  out.size = heap == HeapId::Rgnhdr && !info.has(Quirk::Brn63142) ? 0 : kHeaps[index].size;
  out.page_size_log2 = kPageSizeLog2;
  return out;
}

GpuStatus encode_heap_info(const PvrRogueDeviceInfo& info, ByteView dest, uint32_t* stride, uint32_t* count) {
  bool size_only = false;
  const GpuStatus status = check_array(dest, kHeapCount, kHeapInfoBytes, stride, count, &size_only);
  if (status != GpuStatus::Ok || size_only) return status;
  for (uint32_t i = 0; i < kHeapCount; ++i) {
    const HeapInfoQuery heap = query_heap(info, static_cast<HeapId>(i));
    uint8_t bytes[kHeapInfoBytes] = {};
    ByteWriter writer{ByteView(bytes)};
    writer.le64(heap.base);
    writer.le64(heap.size);
    writer.le32(heap.flags);
    writer.le32(heap.page_size_log2);
    put_element(dest, i, *stride, ConstByteView(bytes));
  }
  *count = kHeapCount;
  return GpuStatus::Ok;
}

GpuStatus encode_static_data_areas(ByteView dest, uint32_t* stride, uint32_t* count) {
  bool size_only = false;
  const GpuStatus status = check_array(dest, kAreaCount, kStaticDataAreaBytes, stride, count, &size_only);
  if (status != GpuStatus::Ok || size_only) return status;
  for (uint32_t i = 0; i < kAreaCount; ++i) {
    const StaticDataArea& area = kStaticDataAreas[i];
    uint8_t bytes[kStaticDataAreaBytes] = {};
    ByteWriter writer{ByteView(bytes)};
    writer.le16(static_cast<uint16_t>(area.usage));
    writer.le16(static_cast<uint16_t>(area.heap));
    writer.le32(area.size);
    writer.le64(area.offset);
    put_element(dest, i, *stride, ConstByteView(bytes));
  }
  *count = kAreaCount;
  return GpuStatus::Ok;
}

const char* core_model_name(const Bvnc& bvnc) {
  for (const CoreModel& model : kModels) {
    if (model.bvnc == bvnc.packed()) return model.name;
  }
  return nullptr;
}

const char* PvrRogueGpuProbe::status() const {
  if (!device_.started()) return "not started";
  return device_.lost() ? "device lost" : "identified";
}

bool PvrRogueGpuProbe::start() {
  if (!device_.started() || device_.lost()) [[unlikely]] return false;
  const Bvnc id = device_.bvnc();
  const char* model = core_model_name(id);
  name_.clear();
  bool ok = name_.assign("PowerVR ");
  ok = ok && name_.append(model ? model : "Rogue");
  ok = ok && name_.append(" (") && name_.append_uint(id.b) && name_.append(".") && name_.append_uint(id.v) && name_.append(".") &&
       name_.append_uint(id.n) && name_.append(".") && name_.append_uint(id.c) && name_.append(")");
  if (!ok) [[unlikely]] name_.clear();   // (64 characters hold the longest: 5-digit fields)
  return true;
}

}  // namespace hardware::pvr_rogue
