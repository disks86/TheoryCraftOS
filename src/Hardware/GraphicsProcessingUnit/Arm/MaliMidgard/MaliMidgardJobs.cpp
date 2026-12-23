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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardJobs.hpp"

namespace hardware::mali_midgard::jobs {

namespace H = desc::JobHeader;
namespace JT = desc::enums::JobType;

static_assert(kWriteValueJobWords == 11 && kCacheFlushJobWords == 10 && kFragmentJobWordsV4 == 12 && kFragmentJobWordsV5 == 16);
static_assert(desc::WriteValueJob::kPayload == 32 && desc::CacheFlushJob::kPayload == 32 && desc::FragmentJob::kPayload == 32);

namespace {

constexpr uint32_t kPayloadWord = 8;   // every payload starts at byte 32
constexpr uint64_t kVaLimit = uint64_t{1} << 48;

// A payload field moved to its place after the header.
constexpr desc::DescriptorField payload(desc::DescriptorField f) {
  return desc::DescriptorField{static_cast<uint8_t>(f.word + kPayloadWord), f.shift, f.bits};
}

void clear(Words words) {
  for (uint32_t& w : words) w = 0;
}

}  // namespace

bool valid_header(const JobHeader& h) {
  if (h.type < JT::kNull || h.type > JT::kFragment) [[unlikely]] return false;
  if (h.index == 0 && (h.dependency1 != 0 || h.dependency2 != 0)) [[unlikely]] return false;
  if (h.dependency1 >= h.index && h.dependency1 != 0) [[unlikely]] return false;
  if (h.dependency2 >= h.index && h.dependency2 != 0) [[unlikely]] return false;
  if (h.dependency1 != 0 && h.dependency1 == h.dependency2) [[unlikely]] return false;
  if ((h.next & (kJobAlignment - 1)) != 0 || h.next >= kVaLimit) [[unlikely]] return false;
  return true;
}

bool encode_header(Words words, const JobHeader& h) {
  if (words.size() < kHeaderWords || !valid_header(h)) [[unlikely]] return false;
  Words header = words.first(kHeaderWords);
  clear(header);
  bool ok = pack(header, H::kIs64b, 1);
  ok &= pack(header, H::kType, h.type);
  ok &= pack(header, H::kBarrier, h.barrier);
  ok &= pack(header, H::kInvalidateCache, h.invalidate_cache);
  ok &= pack(header, H::kSuppressPrefetch, h.suppress_prefetch);
  ok &= pack(header, H::kEnableTextureMapper, h.enable_texture_mapper);
  ok &= pack(header, H::kRelaxDependency1, h.relax_dependency1);
  ok &= pack(header, H::kRelaxDependency2, h.relax_dependency2);
  ok &= pack(header, H::kIndex, h.index);
  ok &= pack(header, H::kDependency1, h.dependency1);
  ok &= pack(header, H::kDependency2, h.dependency2);
  ok &= pack(header, H::kNext, h.next);
  return ok;
}

bool encode_write_value_job(Words words, const JobHeader& header, uint64_t address, uint32_t type) {
  if (words.size() < kWriteValueJobWords || header.type != JT::kWriteValue) [[unlikely]] return false;
  if ((address & 7) != 0 || address == 0 || address >= kVaLimit) [[unlikely]] return false;
  if (type < desc::enums::WriteValueType::kCycleCounter || type > desc::enums::WriteValueType::kZero) [[unlikely]] return false;
  if (!valid_header(header)) [[unlikely]] return false;
  Words job = words.first(kWriteValueJobWords);
  if (!encode_header(job, header)) [[unlikely]] return false;
  for (uint32_t& w : job.subview(kHeaderWords)) w = 0;
  bool ok = pack(job, payload(desc::WriteValueJobPayload::kAddress), address);
  ok &= pack(job, payload(desc::WriteValueJobPayload::kType), type);
  return ok;
}

bool encode_cache_flush_job(Words words, const JobHeader& header, const CacheFlush& f) {
  if (words.size() < kCacheFlushJobWords || header.type != JT::kCacheFlush || !valid_header(header)) [[unlikely]] return false;
  Words job = words.first(kCacheFlushJobWords);
  if (!encode_header(job, header)) [[unlikely]] return false;
  for (uint32_t& w : job.subview(kHeaderWords)) w = 0;
  namespace P = desc::CacheFlushJobPayload;
  bool ok = pack(job, payload(P::kCleanShaderCoreLs), f.clean_shader_core_ls);
  ok &= pack(job, payload(P::kInvalidateShaderCoreLs), f.invalidate_shader_core_ls);
  ok &= pack(job, payload(P::kInvalidateShaderCoreOther), f.invalidate_shader_core_other);
  ok &= pack(job, payload(P::kJobManagerClean), f.job_manager_clean);
  ok &= pack(job, payload(P::kJobManagerInvalidate), f.job_manager_invalidate);
  ok &= pack(job, payload(P::kTilerClean), f.tiler_clean);
  ok &= pack(job, payload(P::kTilerInvalidate), f.tiler_invalidate);
  ok &= pack(job, payload(P::kL2Clean), f.l2_clean);
  ok &= pack(job, payload(P::kL2Invalidate), f.l2_invalidate);
  return ok;
}

bool encode_fragment_job(Words words, uint8_t architecture, const FragmentJob& job) {
  if (architecture != 4 && architecture != 5) [[unlikely]] return false;
  const bool v5 = architecture == 5;
  const uint32_t size = v5 ? kFragmentJobWordsV5 : kFragmentJobWordsV4;
  if (words.size() < size) [[unlikely]] return false;
  if (job.min_x > job.max_x || job.min_y > job.max_y || job.max_x > kMaxTile || job.max_y > kMaxTile) [[unlikely]] return false;
  // The framebuffer descriptor is 64-byte aligned; v5 keeps the MFBD tag in bits [5:0], v4 has none.
  if (job.framebuffer == 0 || job.framebuffer >= kVaLimit || (!v5 && (job.framebuffer & 63) != 0)) [[unlikely]] return false;
  if (!v5 && (job.tile_enable_map != 0 || job.tile_enable_map_row_stride != 0)) [[unlikely]] return false;
  if (v5 && job.tile_enable_map >= kVaLimit) [[unlikely]] return false;
  if (v5 && job.tile_enable_map == 0 && job.tile_enable_map_row_stride != 0) [[unlikely]] return false;
  JobHeader header = job.header;
  header.type = JT::kFragment;
  if (!valid_header(header)) [[unlikely]] return false;
  Words out = words.first(size);
  if (!encode_header(out, header)) [[unlikely]] return false;
  for (uint32_t& w : out.subview(kHeaderWords)) w = 0;
  bool ok = true;
  if (v5) {
    namespace P = desc::v5::FragmentJobPayload;
    ok &= pack(out, payload(P::kBoundMinX), job.min_x);
    ok &= pack(out, payload(P::kBoundMinY), job.min_y);
    ok &= pack(out, payload(P::kBoundMaxX), job.max_x);
    ok &= pack(out, payload(P::kBoundMaxY), job.max_y);
    ok &= pack(out, payload(P::kFramebuffer), job.framebuffer);
    ok &= pack(out, payload(P::kHasTileEnableMap), job.tile_enable_map != 0);
    ok &= pack(out, payload(P::kTileEnableMap), job.tile_enable_map);
    ok &= pack(out, payload(P::kTileEnableMapRowStride), job.tile_enable_map_row_stride);
  } else {
    namespace P = desc::v4::FragmentJobPayload;
    ok &= pack(out, payload(P::kBoundMinX), job.min_x);
    ok &= pack(out, payload(P::kBoundMinY), job.min_y);
    ok &= pack(out, payload(P::kBoundMaxX), job.max_x);
    ok &= pack(out, payload(P::kBoundMaxY), job.max_y);
    ok &= pack(out, payload(P::kFramebuffer), job.framebuffer);
  }
  return ok;
}

bool read_result(ConstWords words, JobResult* out) {
  uint64_t status = 0, task = 0, fault = 0;
  if (!unpack(words, H::kExceptionStatus, &status) || !unpack(words, H::kFirstIncompleteTask, &task) || !unpack(words, H::kFaultPointer, &fault))
      [[unlikely]] {
    return false;
  }
  out->exception_status = static_cast<uint32_t>(status);
  out->first_incomplete_task = static_cast<uint32_t>(task);
  out->fault_pointer = fault;
  return true;
}

bool decode_header(ConstWords words, JobHeader* out) {
  if (words.size() < kHeaderWords) [[unlikely]] return false;
  uint64_t v[12] = {};
  const desc::DescriptorField fields[12] = {H::kType, H::kIndex, H::kDependency1, H::kDependency2, H::kNext, H::kBarrier, H::kInvalidateCache,
                                            H::kSuppressPrefetch, H::kEnableTextureMapper, H::kRelaxDependency1, H::kRelaxDependency2, H::kIs64b};
  for (uint32_t i = 0; i < 12; ++i) {
    if (!unpack(words, fields[i], &v[i])) [[unlikely]] return false;
  }
  if (v[11] != 1) [[unlikely]] return false;   // Is 64b is always set on Midgard
  JobHeader& h = *out;
  h.type = static_cast<uint32_t>(v[0]);
  h.index = static_cast<uint16_t>(v[1]);
  h.dependency1 = static_cast<uint16_t>(v[2]);
  h.dependency2 = static_cast<uint16_t>(v[3]);
  h.next = v[4];
  h.barrier = v[5] != 0;
  h.invalidate_cache = v[6] != 0;
  h.suppress_prefetch = v[7] != 0;
  h.enable_texture_mapper = v[8] != 0;
  h.relax_dependency1 = v[9] != 0;
  h.relax_dependency2 = v[10] != 0;
  return true;
}

}  // namespace hardware::mali_midgard::jobs
