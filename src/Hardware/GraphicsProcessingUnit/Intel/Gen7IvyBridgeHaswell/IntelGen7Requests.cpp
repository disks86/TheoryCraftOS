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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Requests.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

#define GEN7_TRY(expr)                                     \
  do {                                                     \
    const MemStatus s_ = (expr);                           \
    if (s_ != MemStatus::Ok) [[unlikely]] return s_;       \
  } while (0)

MemStatus IntelGen7Requests::assemble(const Gen7Request& r, intel_mem::IntelMemCommandWriter& w, uint32_t* payload_start,
                                      uint32_t* payload_end) {
  const bool render = r.engine == Engine::Render;
  if (static_cast<uint32_t>(r.engine) >= kEngineCount || !has_engine(variant_, r.engine)) [[unlikely]] return MemStatus::BadArgument;
  if ((r.context != nullptr || r.sol_reset || r.residual_clear != nullptr) && !render) [[unlikely]] return MemStatus::BadArgument;
  if (r.residual_clear != nullptr && r.context == nullptr) [[unlikely]] return MemStatus::BadArgument;
  for (const Gen7Batch& b : r.batches)
    if ((b.address & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;

  // 1.
  GEN7_TRY(commands_.invalidate(w, r.engine));
  // 2.
  bool load_space = r.switch_address_space;
  if (r.residual_clear != nullptr) {
    const Gen7ResidualClear& c = *r.residual_clear;
    GEN7_TRY(commands_.switch_address_space(w, r.engine, c.kernel_pp_dir));
    ContextSwitch kernel_context;
    kernel_context.image = c.default_image;
    kernel_context.image_valid = false;   // MI_SET_CONTEXT with restore inhibit
    GEN7_TRY(commands_.switch_context(w, kernel_context));
    GEN7_TRY(commands_.batch_start(w, c.batch, intel_mem::BatchMode::Privileged));
    GEN7_TRY(commands_.flush(w, r.engine));
    GEN7_TRY(commands_.invalidate(w, r.engine));
    load_space = true;   // (the kernel's space is loaded now)
  }
  // 3.
  if (load_space) GEN7_TRY(commands_.switch_address_space(w, r.engine, r.pp_dir));
  // 4.
  if (r.context != nullptr) GEN7_TRY(commands_.switch_context(w, *r.context));
  // 5.
  if (r.sol_reset) GEN7_TRY(commands_.sol_reset(w, r.engine));
  // 6.
  *payload_start = static_cast<uint32_t>(w.count());
  for (const Gen7Batch& b : r.batches) GEN7_TRY(commands_.batch_start(w, b.address, b.mode));
  *payload_end = static_cast<uint32_t>(w.count());
  // 7.
  GEN7_TRY(commands_.flush(w, r.engine));
  GEN7_TRY(commands_.breadcrumb(w, r.engine, r.status_page, r.seqno));
  return w.ok() ? MemStatus::Ok : MemStatus::NoSpace;
}

#undef GEN7_TRY

MemStatus IntelGen7Requests::emit(intel_mem::IntelMemRing& ring, const Gen7Request& request, Gen7RequestSpan* span) {
  *span = Gen7RequestSpan{};
  intel_mem::IntelMemCommandWriter staging{ArrayView<uint32_t>(staging_)};
  uint32_t payload_start = 0, payload_end = 0;
  const MemStatus s = assemble(request, staging, &payload_start, &payload_end);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  intel_mem::IntelMemCommandWriter w;
  const MemStatus b = ring.begin(static_cast<uint32_t>(staging.count()), &w);
  if (b != MemStatus::Ok) return b;   // (NoSpace is normal: the caller retires and retries)
  if (!w.emit(ArrayView<const uint32_t>(staging.written()))) [[unlikely]] {
    ring.abandon();
    return MemStatus::Invalid;   // (begin() gave fewer dwords than asked: a bug)
  }
  const uint32_t start = ring.reservation_offset();
  const MemStatus c = ring.commit(w);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  span->start = start;
  span->payload_start = start + payload_start * 4;
  span->payload_end = start + payload_end * 4;
  span->end = ring.tail();
  return MemStatus::Ok;
}

MemStatus IntelGen7Requests::blank_payload(intel_mem::IntelMemRing& ring, const Gen7RequestSpan& span) {
  const uint32_t size = ring.size();
  if (span.payload_end < span.payload_start || span.payload_end > size || ((span.payload_start | span.payload_end) & 3u) != 0)
      [[unlikely]] {
    return MemStatus::BadArgument;
  }
  ArrayView<uint32_t> payload;
  if (!ring.memory().try_subview(span.payload_start / 4, (span.payload_end - span.payload_start) / 4, &payload)) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  payload.fill(mi::kNoop);
  driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(payload)));   // (the GPU may not snoop the ring)
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
