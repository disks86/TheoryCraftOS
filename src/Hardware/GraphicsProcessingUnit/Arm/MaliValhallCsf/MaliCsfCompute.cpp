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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCompute.hpp"

namespace hardware::mali_csf {

namespace {

constexpr uint64_t kStorageAlignment = 4096;
constexpr uint64_t kFourGiB = uint64_t{1} << 32;
constexpr uint32_t kDescriptorBytes = 32;

// The next power of two at or above `value` (value >= 1, at most 2^63).
constexpr uint64_t next_power_of_two(uint64_t value) { return value <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(value - 1)); }
constexpr uint32_t log2_of_power(uint64_t power) { return static_cast<uint32_t>(__builtin_ctzll(power)); }

[[nodiscard]] bool multiply(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_mul_overflow(a, b, out); }

// The 16-bit preload mask as the nested "Preload" structure's bytes (little-endian).
struct PreloadBytes {
  uint8_t bytes[2];
};

}  // namespace

Status compute_storage(const GpuInfo& info, const ComputeProgram& program, const uint32_t groups[3], ComputeStorage* out) {
  *out = ComputeStorage();
  uint64_t threads = 1;
  for (uint32_t i = 0; i < 3; ++i) {
    if (program.workgroup[i] == 0 || program.workgroup[i] > kMaxWorkgroupDimension) [[unlikely]] return Status::InvalidArgument;
    threads *= program.workgroup[i];
  }
  if (info.thread_max_workgroup_size != 0 && threads > info.thread_max_workgroup_size) [[unlikely]] return Status::InvalidArgument;
  const uint32_t cores = core_id_range(info.shader_present);
  if (cores == 0) [[unlikely]] return Status::InvalidArgument;

  if (program.stack_bytes != 0) {
    const uint64_t per_thread = next_power_of_two((uint64_t{program.stack_bytes} + 15) & ~uint64_t{15});
    const uint64_t instances = info.thread_tls_alloc != 0 ? info.thread_tls_alloc : info.thread_max_threads;
    uint64_t per_core = 0, total = 0;
    if (instances == 0 || !multiply(per_thread, instances, &per_core) || !multiply(per_core, cores, &total)) [[unlikely]] return Status::InvalidArgument;
    out->tls_bytes = total;
    out->tls_size_field = log2_of_power(per_thread / 16);
  }

  if (program.shared_bytes != 0) {
    const uint64_t size = next_power_of_two(program.shared_bytes < 128 ? 128 : program.shared_bytes);
    const uint64_t threads_per_core = info.thread_max_threads;
    const uint64_t max_tasks = info.thread_max_task_queue() != 0 ? info.thread_max_task_queue() : 1;
    if (threads_per_core == 0 || size > (uint64_t{1} << 31)) [[unlikely]] return Status::InvalidArgument;
    const uint64_t per_task_threads = (threads_per_core + max_tasks - 1) / max_tasks;
    const uint64_t groups_per_task = (per_task_threads + threads - 1) / threads;
    uint64_t total_groups = 0, both = 0;
    if (!multiply(groups[0], groups[1], &both) || !multiply(both, groups[2], &total_groups) || total_groups == 0) [[unlikely]]
      return Status::InvalidArgument;
    const uint64_t by_groups = next_power_of_two(total_groups > (uint64_t{1} << 31) ? uint64_t{1} << 31 : total_groups);
    const uint64_t by_core = next_power_of_two(groups_per_task * max_tasks);
    uint64_t instances = by_groups < by_core ? by_groups : by_core;
    instances = instances > (uint64_t{1} << 30) ? uint64_t{1} << 30 : instances;   // the 5-bit log2 field; 2^31 means "none"
    uint64_t per_core = 0, total = 0;
    if (!multiply(instances, size, &per_core) || !multiply(per_core, cores, &total)) [[unlikely]] return Status::InvalidArgument;
    out->wls_bytes = total;
    out->wls_size = static_cast<uint32_t>(size);
    out->wls_instances = static_cast<uint32_t>(instances);
  }
  return Status::Ok;
}

Status encode_compute(const GpuInfo& info, uint32_t arch, const ComputeDispatch& dispatch, DescriptorArena& arena, CsBuilder& stream,
                      ComputeEncoded* out) {
  *out = ComputeEncoded();
  const ComputeProgram& program = dispatch.program;
  if (program.code_va == 0 || (program.code_va & 15) != 0 || (program.register_allocation != 0 && program.register_allocation != 2) ||
      (program.preload_mask >> 16) != 0) [[unlikely]]
    return Status::InvalidArgument;
  if (dispatch.groups[0] == 0 || dispatch.groups[1] == 0 || dispatch.groups[2] == 0 || dispatch.push_words.size() > kMaxPushWords) [[unlikely]]
    return Status::InvalidArgument;
  ComputeStorage storage;
  const Status sized = compute_storage(info, program, dispatch.groups, &storage);
  if (sized != Status::Ok) [[unlikely]] return sized;
  const bool tls_ok = storage.tls_bytes == 0 || (dispatch.tls_va != 0 && (dispatch.tls_va & (kStorageAlignment - 1)) == 0);
  const bool wls_ok = storage.wls_bytes == 0 || (dispatch.wls_va != 0 && (dispatch.wls_va & (kStorageAlignment - 1)) == 0 &&
                                                  dispatch.wls_va / kFourGiB == (dispatch.wls_va + storage.wls_bytes - 1) / kFourGiB);
  if (!tls_ok || !wls_ok) [[unlikely]] return Status::InvalidArgument;

  const desc::Layout* spd_layout = find_layout("Shader Program", arch);
  const desc::Layout* tsd_layout = find_layout("Local Storage", arch);
  const desc::Layout* resource_layout = find_layout("Resource", arch);
  const desc::Layout* buffer_layout = find_layout("Buffer", arch);
  const desc::Layout* wg_layout = find_layout("Compute size workgroup", arch);
  if (!spd_layout || !tsd_layout || !resource_layout || !buffer_layout || !wg_layout || !stream.encoding().ready()) [[unlikely]]
    return Status::Unsupported;

  // The Shader Program descriptor.
  ByteView host;
  if (!arena.allocate(layout_bytes(*spd_layout), layout_alignment(*spd_layout), &host, &out->spd_va)) [[unlikely]] return Status::OutOfMemory;
  const PreloadBytes preload{{static_cast<uint8_t>(program.preload_mask), static_cast<uint8_t>(program.preload_mask >> 8)}};
  DescriptorWriter spd(*spd_layout, arch, host);
  spd.set_enum("Stage", "Compute")
      .set("Register allocation", program.register_allocation)
      .set_bytes("Preload", ConstByteView(preload.bytes))
      .set("Binary", program.code_va);
  if (!spd.finish()) [[unlikely]] return Status::InvalidArgument;

  // The Local Storage descriptor.
  if (!arena.allocate(layout_bytes(*tsd_layout), layout_alignment(*tsd_layout), &host, &out->tsd_va)) [[unlikely]] return Status::OutOfMemory;
  DescriptorWriter tsd(*tsd_layout, arch, host);
  if (storage.tls_bytes != 0) tsd.set("TLS Size", storage.tls_size_field).set("TLS Base Pointer", dispatch.tls_va).set_enum("TLS Address Mode", "Packed");
  if (storage.wls_bytes != 0)
    tsd.set("WLS Instances", storage.wls_instances)
        .set("WLS Size Base", 0)
        .set("WLS Size Scale", log2_of_power(storage.wls_size) + 1)
        .set("WLS Base Pointer", dispatch.wls_va);
  if (!tsd.finish()) [[unlikely]] return Status::InvalidArgument;

  // The resource table: one entry per table up to the highest used, padded to 4, each with its array of Buffer descriptors.
  uint32_t tables = 0;
  uint32_t entries[kMaxResourceTables] = {};
  for (const ComputeBuffer& b : dispatch.buffers) {
    if (b.table >= kMaxResourceTables || b.index >= kMaxTableEntries || b.va == 0 || b.bytes == 0) [[unlikely]] return Status::InvalidArgument;
    if (arch == 10 && (b.bytes >> 32) != 0) [[unlikely]] return Status::InvalidArgument;   // v10's Buffer has no Size hi
    tables = b.table + 1 > tables ? b.table + 1 : tables;
    entries[b.table] = b.index + 1 > entries[b.table] ? b.index + 1 : entries[b.table];
  }
  if (tables != 0) {
    const uint32_t count = (tables + 3) & ~3u;
    const uint32_t entry_bytes = layout_bytes(*resource_layout);
    ByteView table;
    if (!arena.allocate(uint64_t{count} * entry_bytes, 64, &table, &out->resources_va)) [[unlikely]] return Status::OutOfMemory;
    for (uint32_t t = 0; t < tables; ++t) {
      if (entries[t] == 0) continue;   // a table no buffer uses stays a zero (null) entry
      ByteView array;
      uint64_t array_va = 0;
      if (!arena.allocate(uint64_t{entries[t]} * kDescriptorBytes, layout_alignment(*buffer_layout), &array, &array_va)) [[unlikely]]
        return Status::OutOfMemory;
      for (const ComputeBuffer& b : dispatch.buffers) {
        if (b.table != t) continue;
        DescriptorWriter w(*buffer_layout, arch, array.subview(uint64_t{b.index} * kDescriptorBytes, kDescriptorBytes));
        w.set("Address", b.va).set("Size", b.bytes & 0xFFFF'FFFFu);
        if (arch != 10) w.set("Size hi", b.bytes >> 32);
        if (!w.finish()) [[unlikely]] return Status::InvalidArgument;
      }
      DescriptorWriter entry(*resource_layout, arch, table.subview(uint64_t{t} * entry_bytes, entry_bytes));
      entry.set("Address", array_va).set("Size", uint64_t{entries[t]} * kDescriptorBytes);
      if (!entry.finish()) [[unlikely]] return Status::InvalidArgument;
    }
    out->resource_count = count;
    out->srt_value = out->resources_va | count;   // 64-byte aligned: the count lives in the low 6 bits
  }

  // The push constants.
  if (!dispatch.push_words.empty()) {
    const uint32_t count64 = static_cast<uint32_t>((dispatch.push_words.size() + 1) / 2);
    if (!arena.allocate(uint64_t{count64} * 8, 64, &host, &out->fau_va)) [[unlikely]] return Status::OutOfMemory;
    for (uint64_t i = 0; i < dispatch.push_words.size(); ++i) {
      const uint32_t word = dispatch.push_words[i];
      host[i * 4 + 0] = static_cast<uint8_t>(word);
      host[i * 4 + 1] = static_cast<uint8_t>(word >> 8);
      host[i * 4 + 2] = static_cast<uint8_t>(word >> 16);
      host[i * 4 + 3] = static_cast<uint8_t>(word >> 24);
    }
    if (!fau_register_value(out->fau_va, count64, &out->fau_value)) [[unlikely]] return Status::InvalidArgument;
  }

  // The workgroup size register.
  uint8_t wg_bytes[4] = {};
  DescriptorWriter wg(*wg_layout, arch, ByteView(wg_bytes));
  wg.set("Workgroup size X", program.workgroup[0])
      .set("Workgroup size Y", program.workgroup[1])
      .set("Workgroup size Z", program.workgroup[2])
      .set_bool("Allow merging workgroups", !program.barriers && program.shared_bytes == 0);
  if (!wg.finish()) [[unlikely]] return Status::InvalidArgument;
  const uint32_t wg_value = uint32_t{wg_bytes[0]} | uint32_t{wg_bytes[1]} << 8 | uint32_t{wg_bytes[2]} << 16 | uint32_t{wg_bytes[3]} << 24;

  const CsEncoding& e = stream.encoding();
  const int32_t srt = e.staging_register("COMPUTE", "SRT_0"), fau = e.staging_register("COMPUTE", "FAU_0");
  const int32_t spd_reg = e.staging_register("COMPUTE", "SPD_0"), tsd_reg = e.staging_register("COMPUTE", "TSD_0");
  const int32_t attribute = e.staging_register("COMPUTE", "GLOBAL_ATTRIBUTE_OFFSET"), wg_reg = e.staging_register("COMPUTE", "WG_SIZE");
  const int32_t offset_x = e.staging_register("COMPUTE", "JOB_OFFSET_X"), size_x = e.staging_register("COMPUTE", "JOB_SIZE_X");
  const int64_t axis_z = descriptor_enum("Task Axis", "Z", arch);
  if (srt < 0 || fau < 0 || spd_reg < 0 || tsd_reg < 0 || attribute < 0 || wg_reg < 0 || offset_x < 0 || size_x < 0 || axis_z < 0) [[unlikely]]
    return Status::Unsupported;
  stream.move64(static_cast<uint32_t>(srt), out->srt_value);
  stream.move64(static_cast<uint32_t>(fau), out->fau_value);
  stream.move64(static_cast<uint32_t>(spd_reg), out->spd_va);
  stream.move64(static_cast<uint32_t>(tsd_reg), out->tsd_va);
  stream.move32(static_cast<uint32_t>(attribute), 0);
  stream.move32(static_cast<uint32_t>(wg_reg), wg_value);
  for (uint32_t i = 0; i < 3; ++i) {
    stream.move32(static_cast<uint32_t>(offset_x) + i, 0);
    stream.move32(static_cast<uint32_t>(size_x) + i, dispatch.groups[i]);
  }
  stream.emit(CsOp::RunCompute)
      .set("Task Increment", 1)
      .set("Task Axis", static_cast<uint64_t>(axis_z))
      .set("SRT Select", 0)
      .set("SPD Select", 0)
      .set("TSD Select", 0)
      .set("FAU Select", 0);
  if (!stream.ok()) [[unlikely]] return Status::Unsupported;
  return Status::Ok;
}

}  // namespace hardware::mali_csf
