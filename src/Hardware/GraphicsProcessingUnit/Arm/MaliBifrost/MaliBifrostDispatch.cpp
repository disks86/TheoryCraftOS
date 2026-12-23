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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDispatch.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_bifrost {

namespace {

// The bit length of v: ceil(log2(v + 1)), 0 for 0.
constexpr uint32_t bit_length(uint64_t v) { return v ? 64u - static_cast<uint32_t>(__builtin_clzll(v)) : 0u; }
// log2 of the next power of two at or above v (0 for 0 and 1).
constexpr uint32_t log2_ceil(uint64_t v) { return v <= 1 ? 0u : bit_length(v - 1); }

// The sample positions of section 11 "Sample positions", in 1/16 pixel from the pixel centre.
struct Position {
  int8_t x, y;
};
constexpr Position kSingle[] = {{0, 0}};
constexpr Position kOrdered4[] = {{-4, -4}, {4, -4}, {-4, 4}, {4, 4}};
constexpr Position kRotated4[] = {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}};
constexpr Position kD3d8[] = {{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}};
constexpr Position kD3d16[] = {{1, 1},  {-1, -3}, {-3, 2},  {4, -1}, {-5, -2}, {2, 5},  {5, 3},  {3, -5},
                               {-2, 6}, {0, -7},  {-4, -6}, {-6, 4}, {-8, 0},  {7, -4}, {6, 7},  {-7, -8}};
struct Pattern {
  const Position* positions;
  uint32_t count;
};
constexpr Pattern kPatterns[kSamplePatternCount] = {{kSingle, 1}, {kOrdered4, 4}, {kRotated4, 4}, {kD3d8, 8}, {kD3d16, 16}};
constexpr uint32_t kOriginEntry = 32;
constexpr uint16_t kOrigin = 128;

constexpr uint16_t to_256ths(int32_t sixteenths) { return static_cast<uint16_t>((sixteenths + 8) * 16); }

}  // namespace

bool compute_invocation(Dimensions local, Dimensions groups, InvocationFields* out) {
  const uint32_t counts[6] = {local.x, local.y, local.z, groups.x, groups.y, groups.z};
  uint32_t shifts[6] = {};
  uint64_t packed = 0;
  uint32_t position = 0;
  for (uint32_t i = 0; i < 6; ++i) {
    if (counts[i] == 0) [[unlikely]] return false;
    const uint64_t value = uint64_t{counts[i]} - 1;
    shifts[i] = position;
    position += bit_length(value);
    if (position > 32) [[unlikely]] return false;
    packed |= value << shifts[i];   // (shifts[i] < 32 whenever value != 0; a zero value adds nothing)
  }
  InvocationFields fields;
  fields.invocations = static_cast<uint32_t>(packed);
  fields.size_y_shift = shifts[1];
  fields.size_z_shift = shifts[2];
  fields.workgroups_x_shift = shifts[3];
  fields.workgroups_y_shift = shifts[4];
  fields.workgroups_z_shift = shifts[5];
  fields.thread_group_split = shifts[3];
  *out = fields;
  return true;
}

bool vertex_invocation(uint32_t vertices, uint32_t instances, InvocationFields* out) {
  if (!compute_invocation(Dimensions{1, 1, 1}, Dimensions{1, vertices, instances}, out)) [[unlikely]] return false;
  if (instances <= 1) out->workgroups_z_shift = kGraphicsSingleInstanceZShift;
  out->thread_group_split = kVertexThreadGroupSplit;
  return true;
}

uint32_t compute_job_task_split(Dimensions local) { return bit_length(local.x) + bit_length(local.y) + bit_length(local.z); }

bool write_invocation(ByteView descriptor, const InvocationFields& f) {
  namespace inv = desc::common::invocation;
  if (descriptor.size() < inv::kSize) [[unlikely]] return false;
  // Check every field before writing any, so that a refused value leaves the descriptor as it was.
  uint64_t stored = 0;
  const struct {
    const desc::DescField* field;
    uint64_t value;
  } fields[] = {{&inv::kInvocations, f.invocations},           {&inv::kSizeYShift, f.size_y_shift},
                {&inv::kSizeZShift, f.size_z_shift},           {&inv::kWorkgroupsXShift, f.workgroups_x_shift},
                {&inv::kWorkgroupsYShift, f.workgroups_y_shift}, {&inv::kWorkgroupsZShift, f.workgroups_z_shift},
                {&inv::kThreadGroupSplit, f.thread_group_split}};
  for (const auto& entry : fields)
    if (!desc::encode(*entry.field, entry.value, &stored)) [[unlikely]] return false;
  for (const auto& entry : fields)
    if (!desc::pack(descriptor, *entry.field, entry.value)) [[unlikely]] return false;
  return true;
}

bool read_invocation(ConstByteView descriptor, InvocationFields* out) {
  namespace inv = desc::common::invocation;
  uint64_t v[7] = {};
  const desc::DescField* fields[7] = {&inv::kInvocations,      &inv::kSizeYShift,       &inv::kSizeZShift,      &inv::kWorkgroupsXShift,
                                      &inv::kWorkgroupsYShift, &inv::kWorkgroupsZShift, &inv::kThreadGroupSplit};
  for (uint32_t i = 0; i < 7; ++i)
    if (!desc::unpack(descriptor, *fields[i], &v[i])) [[unlikely]] return false;
  out->invocations = static_cast<uint32_t>(v[0]);
  out->size_y_shift = static_cast<uint32_t>(v[1]);
  out->size_z_shift = static_cast<uint32_t>(v[2]);
  out->workgroups_x_shift = static_cast<uint32_t>(v[3]);
  out->workgroups_y_shift = static_cast<uint32_t>(v[4]);
  out->workgroups_z_shift = static_cast<uint32_t>(v[5]);
  out->thread_group_split = static_cast<uint32_t>(v[6]);
  return true;
}

uint32_t padded_vertex_count(uint32_t vertices, bool idvs) {
  uint64_t c = vertices;
  if (idvs) c = (c + 3) & ~uint64_t{3};
  if (c < 10) return static_cast<uint32_t>(c);
  if (c < 20) return static_cast<uint32_t>((c + 1) & ~uint64_t{1});
  const uint32_t n = bit_length(c) - 4;
  const uint32_t top = static_cast<uint32_t>((c >> n) & 0xF);
  // By bits 2:1 of the top four bits (bit 3 is always set): the next value of the form (2 * odd + 1) << shift at or above c.
  static constexpr uint32_t kOdd[4] = {9, 3, 7, 1};
  static constexpr uint32_t kExtra[4] = {0, 2, 1, 4};
  const uint32_t pick = (top >> 1) & 3;
  uint64_t p = uint64_t{kOdd[pick]} << (n + kExtra[pick]);
  if (pick == 0 && (top & 1) != 0) p = uint64_t{5} << (n + 1);
  // (a vertex count near 2^32 pads past the 32-bit counter: the draw is refused by its invocation encoding)
  return p > UINT32_MAX ? 0u : static_cast<uint32_t>(p);
}

Optional<uint32_t> sample_pattern_for(uint32_t samples) {
  switch (samples) {
    case 1: return desc::common::sample_pattern::kSingleSampled;
    case 4: return desc::common::sample_pattern::kRotated4xGrid;
    case 8: return desc::common::sample_pattern::kD3D8xGrid;
    case 16: return desc::common::sample_pattern::kD3D16xGrid;
    default: return Optional<uint32_t>();
  }
}

uint32_t sample_pattern_samples(uint32_t pattern) { return pattern < kSamplePatternCount ? kPatterns[pattern].count : 0; }

bool sample_position(uint32_t pattern, uint32_t index, int32_t* x, int32_t* y) {
  if (pattern >= kSamplePatternCount || index >= kPatterns[pattern].count) [[unlikely]] return false;
  *x = kPatterns[pattern].positions[index].x;
  *y = kPatterns[pattern].positions[index].y;
  return true;
}

bool write_sample_positions(ByteView out) {
  if (out.size() < kSamplePositionBytes) [[unlikely]] return false;
  out.first(kSamplePositionBytes).fill(0);
  for (uint32_t p = 0; p < kSamplePatternCount; ++p) {
    ByteView block = out.subview(uint64_t{p} * kSamplePatternBytes, kSamplePatternBytes);
    ByteWriter writer(block);
    for (const Position& position : ArrayView<const Position>(kPatterns[p].positions, kPatterns[p].count)) {
      writer.le16(to_256ths(position.x));
      writer.le16(to_256ths(position.y));
    }
    ByteWriter origin(block.subview(kOriginEntry * 4, 4));
    origin.le16(kOrigin);
    origin.le16(kOrigin);
  }
  return true;
}

Optional<LocalStorageSizes> local_storage_sizes(const Properties& properties, const LocalStorageRequest& request) {
  LocalStorageSizes sizes;
  const uint64_t cores = properties.core_id_range;
  if (request.tls_bytes_per_thread != 0) {
    const uint64_t units = (uint64_t{request.tls_bytes_per_thread} + 15) / 16;
    sizes.tls_size_field = log2_ceil(units);
    if (sizes.tls_size_field > 31) [[unlikely]] return Optional<LocalStorageSizes>();
    const uint64_t per_thread = uint64_t{1} << log2_ceil((uint64_t{request.tls_bytes_per_thread} + 15) & ~uint64_t{15});
    sizes.tls_bytes = per_thread * properties.tls_instances_per_core * cores;   // (per_thread <= 2^36, the other two below 2^16)
  }
  sizes.wls_instances = kNoWorkgroupMem;
  if (request.wls_bytes != 0) {
    const uint64_t threads = uint64_t{request.local.x} * request.local.y * request.local.z;
    if (threads == 0 || request.groups.x == 0 || request.groups.y == 0 || request.groups.z == 0) [[unlikely]] return Optional<LocalStorageSizes>();
    const uint32_t size_log2 = log2_ceil(request.wls_bytes < 128 ? 128 : request.wls_bytes);
    sizes.wls = true;
    sizes.wls_instance_size = 1u << size_log2;
    sizes.wls_size_scale = size_log2 + 1;
    // Instances: enough for the whole dispatch, but no more than the workgroups the cores can hold at once.
    const uint32_t tasks = properties.max_tasks_per_core ? properties.max_tasks_per_core : 1;
    const uint64_t threads_per_task = properties.max_threads / tasks;
    uint64_t per_task = (threads_per_task + threads - 1) / threads;
    per_task = per_task ? per_task : 1;
    const uint32_t dispatch_log2 = log2_ceil(request.groups.x) + log2_ceil(request.groups.y) + log2_ceil(request.groups.z);
    const uint32_t resident_log2 = log2_ceil(per_task * tasks);
    uint32_t instances_log2 = dispatch_log2 < resident_log2 ? dispatch_log2 : resident_log2;
    if (instances_log2 > 30) [[unlikely]] return Optional<LocalStorageSizes>();   // (31 is the NO_WORKGROUP_MEM encoding)
    sizes.wls_instances = 1u << instances_log2;
    sizes.wls_bytes = uint64_t{sizes.wls_instance_size} * sizes.wls_instances * cores;
  }
  return sizes;
}

bool write_local_storage(ByteView descriptor, const LocalStorageSizes& sizes, uint64_t tls_base, uint64_t wls_base) {
  namespace ls = desc::common::local_storage;
  if (descriptor.size() < ls::kSize) [[unlikely]] return false;
  if (sizes.tls_bytes != 0 && tls_base == 0) [[unlikely]] return false;
  if (sizes.wls) {
    if (wls_base == 0 || (wls_base & (kWlsAlignment - 1)) != 0 || sizes.wls_bytes == 0) [[unlikely]] return false;
    if (wls_base > UINT64_MAX - (sizes.wls_bytes - 1) || (wls_base >> 32) != ((wls_base + sizes.wls_bytes - 1) >> 32)) [[unlikely]] return false;
  }
  uint8_t staging[ls::kSize] = {};
  ByteView out(staging, ls::kSize);
  const bool ok = desc::pack(out, ls::kTLSSize, sizes.tls_size_field) && desc::pack(out, ls::kTLSInitialStackPointerOffset, 0) &&
                  desc::pack(out, ls::kWLSInstances, sizes.wls ? sizes.wls_instances : kNoWorkgroupMem) && desc::pack(out, ls::kWLSSizeBase, 0) &&
                  desc::pack(out, ls::kWLSSizeScale, sizes.wls ? sizes.wls_size_scale : 0) &&
                  desc::pack(out, ls::kTLSBasePointer, sizes.tls_bytes ? tls_base : 0) && desc::pack(out, ls::kWLSBasePointer, sizes.wls ? wls_base : 0);
  if (!ok) [[unlikely]] return false;
  return descriptor.first(ls::kSize).copy_from(ConstByteView(staging, ls::kSize));
}

}  // namespace hardware::mali_bifrost
