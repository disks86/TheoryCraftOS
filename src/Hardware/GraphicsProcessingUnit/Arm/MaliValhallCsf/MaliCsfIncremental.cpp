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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfIncremental.hpp"

namespace hardware::mali_csf {

namespace {

constexpr uint32_t kTilerPolygonListOffset = 0;   // Tiler Context word 0: Polygon List
constexpr uint32_t kTilerCompletedOffset = 40;    // Tiler Context words 10..13: completed top, completed bottom (10.10)
constexpr uint32_t kFlushCleanInvalidate = 3;     // FLUSH_CACHE2 L2 / LSC mode (10.9)
constexpr uint32_t kRegistersPerAccess = 16;      // LOAD_MULTIPLE / STORE_MULTIPLE mask width

struct Span {
  uint32_t first = 0, count = 0;
};

constexpr bool overlap(Span a, Span b) { return a.first < b.first + b.count && b.first < a.first + a.count; }

// True when no two spans share a register.
template <uint32_t N>
bool disjoint(const Span (&spans)[N]) {
  for (uint32_t i = 0; i < N; ++i)
    for (uint32_t j = i + 1; j < N; ++j)
      if (overlap(spans[i], spans[j])) return false;
  return true;
}

// The staging registers the fragment job writes: r0..r55 on v14 (the image), FBD_POINTER .. TEM_ROW_STRIDE before. False when the architecture has
// no such registers.
bool fragment_staging(const CsEncoding& e, Span* out) {
  if (e.arch() >= 14) {
    *out = Span{0, kFragmentImageRegisters};
    return true;
  }
  const int32_t first = e.staging_register("FRAGMENT", "FBD_POINTER"), last = e.staging_register("FRAGMENT", "TEM_ROW_STRIDE");
  if (first < 0 || last < first) [[unlikely]] return false;
  *out = Span{static_cast<uint32_t>(first), static_cast<uint32_t>(last - first + 1)};
  return true;
}

// The save-area mask of the 16 registers from `base`: every register below `usable` except the reserved pair.
constexpr uint32_t save_mask(uint32_t base, uint32_t usable, uint32_t reserved) {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < kRegistersPerAccess && base + i < usable; ++i) mask |= 1u << i;
  if (reserved >= base && reserved < base + kRegistersPerAccess) mask &= ~(1u << (reserved - base));
  if (reserved + 1 >= base && reserved + 1 < base + kRegistersPerAccess) mask &= ~(1u << (reserved + 1 - base));
  return mask;
}

// Writes `first` when the 32-bit counter in `counter_reg` is zero and `other` otherwise (two fragment jobs and two forward branches).
Status select_fragment(uint32_t arch, const FramebufferEncoded& zero, const FramebufferEncoded& nonzero, const FragmentJob& job, uint32_t counter_reg,
                       CsBuilder& stream) {
  const uint32_t to_nonzero = stream.branch_forward(CsCondition::NotEqual, counter_reg);
  if (to_nonzero == CsBuilder::kNoBranch) [[unlikely]] return Status::Unsupported;
  Status s = encode_fragment_job(arch, zero, job, stream);
  if (s != Status::Ok) [[unlikely]] return s;
  const uint32_t to_end = stream.branch_forward(CsCondition::Always, counter_reg);
  if (to_end == CsBuilder::kNoBranch) [[unlikely]] return Status::Unsupported;
  stream.bind_branch(to_nonzero);
  s = encode_fragment_job(arch, nonzero, job, stream);
  if (s != Status::Ok) [[unlikely]] return s;
  stream.bind_branch(to_end);
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

bool valid_framebuffer(const FramebufferEncoded& fb) { return fb.fbd_va != 0 && fb.fbd_pointer != 0; }

}  // namespace

Status init_oom_context(ByteView memory) {
  if (memory.size() < kOomContextBytes) [[unlikely]] return Status::InvalidArgument;
  memory.first(kOomContextBytes).fill(0);
  return Status::Ok;
}

Status encode_oom_handler(uint32_t arch, const IncrementalRender& r, CsBuilder& stream) {
  const CsEncoding& e = stream.encoding();
  if (!e.ready() || e.arch() != arch) [[unlikely]] return Status::InvalidArgument;
  if (r.oom_context_va == 0 || (r.oom_context_va % kOomContextAlignment) != 0 || r.tiler_context_va == 0) [[unlikely]] return Status::InvalidArgument;
  if (!valid_framebuffer(r.first) || !valid_framebuffer(r.middle)) [[unlikely]] return Status::InvalidArgument;
  const uint32_t usable = stream.usable_registers();
  if (usable > kOomMaxRegisters) [[unlikely]] return Status::InvalidArgument;
  if (((r.address_reg | r.counter_reg | r.range_reg | r.scratch_reg) & 1) != 0) [[unlikely]] return Status::InvalidArgument;
  Span staging;
  if (!fragment_staging(e, &staging)) [[unlikely]] return Status::Unsupported;
  const Span spans[] = {{r.address_reg, 2}, {r.counter_reg, 2}, {r.range_reg, 4}, {r.scratch_reg, 2}};
  if (!disjoint(spans)) [[unlikely]] return Status::InvalidArgument;
  for (const Span& span : spans)
    if (overlap(span, staging)) [[unlikely]] return Status::InvalidArgument;   // the fragment job overwrites its staging registers
  const uint32_t entries = e.scoreboards();
  const uint32_t slots[] = {r.endpoint_slot, r.other_slot, r.finish_slot};
  for (uint32_t s : slots)
    if (s >= entries || s == r.main_endpoint_slot || s == r.main_other_slot) [[unlikely]] return Status::InvalidArgument;
  if (r.endpoint_slot == r.other_slot || r.endpoint_slot == r.finish_slot || r.other_slot == r.finish_slot || r.main_endpoint_slot >= entries ||
      r.main_other_slot >= entries) [[unlikely]]
    return Status::InvalidArgument;
  const uint32_t endpoint = 1u << r.endpoint_slot, other = 1u << r.other_slot, finish = 1u << r.finish_slot;

  // 1. The handler's scoreboard entries, then every register the main stream may hold a value in (the reserved pair aside).
  stream.select_scoreboards(r.endpoint_slot, r.other_slot);
  stream.move64(r.address_reg, r.oom_context_va);
  for (uint32_t base = 0; base < usable; base += kRegistersPerAccess) {
    const uint32_t mask = save_mask(base, usable, r.address_reg);
    if (mask != 0) stream.store_multiple(base, mask, r.address_reg, static_cast<int32_t>(kOomSaveOffset + 4 * base));
  }
  stream.wait(other);   // the stores have read the registers before anything overwrites them

  // 2. The partial frame with the first or the middle framebuffer.
  stream.load_multiple(r.counter_reg, 0x1, r.address_reg, static_cast<int32_t>(kOomCounterOffset));
  stream.wait(other);
  FragmentJob job;
  job.tiler_context_va = r.tiler_context_va;
  job.range_reg = r.range_reg;
  job.scratch_reg = r.scratch_reg;
  job.endpoint_slot = r.endpoint_slot;
  job.other_slot = r.other_slot;
  job.finish_wait_mask = endpoint | other;
  job.finish_signal = r.finish_slot;
  const Status s = select_fragment(arch, r.first, r.middle, job, r.counter_reg, stream);
  if (s != Status::Ok) [[unlikely]] return s;

  // 3. Once FINISH_FRAGMENT has returned the chunks: the counter, the Tiler Context's polygon list and completed range, the caches.
  stream.wait(finish);
  stream.move64(r.counter_reg, 1);
  stream.sync_add64(r.counter_reg, r.address_reg, 0, r.other_slot);
  stream.move64(r.scratch_reg, r.tiler_context_va);
  stream.move64(r.range_reg, 0);
  stream.move64(r.range_reg + 2, 0);
  stream.store_multiple(r.range_reg, 0x3, r.scratch_reg, static_cast<int32_t>(kTilerPolygonListOffset));
  stream.store_multiple(r.range_reg, 0xF, r.scratch_reg, static_cast<int32_t>(kTilerCompletedOffset));
  stream.flush_caches(kFlushCleanInvalidate, kFlushCleanInvalidate, 0, other, r.endpoint_slot, r.range_reg);
  stream.wait(endpoint | other);

  // 4. The main stream's registers and scoreboard selection.
  for (uint32_t base = 0; base < usable; base += kRegistersPerAccess) {
    const uint32_t mask = save_mask(base, usable, r.address_reg);
    if (mask != 0) stream.load_multiple(base, mask, r.address_reg, static_cast<int32_t>(kOomSaveOffset + 4 * base));
  }
  stream.wait(other);
  stream.select_scoreboards(r.main_endpoint_slot, r.main_other_slot);
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

Status encode_install_oom_handler(CsBuilder& stream, uint64_t handler_va, uint32_t handler_bytes, uint32_t address_reg, uint32_t length_reg) {
  if (handler_va == 0 || (handler_va & 7) != 0 || handler_bytes == 0 || (handler_bytes & 7) != 0) [[unlikely]] return Status::InvalidArgument;
  if ((address_reg & 1) != 0 || length_reg == address_reg || length_reg == address_reg + 1) [[unlikely]] return Status::InvalidArgument;
  stream.move64(address_reg, handler_va);
  stream.move32(length_reg, handler_bytes);
  stream.set_exception_handler(kCsExceptionTilerOom, address_reg, length_reg);
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

Status encode_final_fragment(uint32_t arch, const FramebufferEncoded& normal, const FramebufferEncoded& last, uint64_t oom_context_va, const FragmentJob& job,
                             uint32_t counter_reg, uint32_t address_reg, CsBuilder& stream) {
  const CsEncoding& e = stream.encoding();
  if (!e.ready() || e.arch() != arch) [[unlikely]] return Status::InvalidArgument;
  if (oom_context_va == 0 || (oom_context_va % kOomContextAlignment) != 0 || !valid_framebuffer(normal) || !valid_framebuffer(last)) [[unlikely]]
    return Status::InvalidArgument;
  if (((counter_reg | address_reg | job.range_reg | job.scratch_reg) & 1) != 0 || job.other_slot >= e.scoreboards()) [[unlikely]]
    return Status::InvalidArgument;
  Span staging;
  if (!fragment_staging(e, &staging)) [[unlikely]] return Status::Unsupported;
  const Span spans[] = {{address_reg, 2}, {counter_reg, 2}, {job.range_reg, 4}, {job.scratch_reg, 2}};
  if (!disjoint(spans)) [[unlikely]] return Status::InvalidArgument;
  for (const Span& span : spans)
    if (overlap(span, staging)) [[unlikely]] return Status::InvalidArgument;   // the fragment job overwrites its staging registers
  const uint32_t other = 1u << job.other_slot;
  stream.move64(address_reg, oom_context_va);
  stream.load_multiple(counter_reg, 0x1, address_reg, static_cast<int32_t>(kOomCounterOffset));
  stream.wait(other);
  const Status s = select_fragment(arch, normal, last, job, counter_reg, stream);
  if (s != Status::Ok) [[unlikely]] return s;
  // The next frame starts without incremental renders.
  stream.move64(counter_reg, 0);
  stream.store_multiple(counter_reg, 0x3, address_reg, static_cast<int32_t>(kOomCounterOffset));
  stream.wait(other);
  return stream.ok() ? Status::Ok : Status::Unsupported;
}

}  // namespace hardware::mali_csf
