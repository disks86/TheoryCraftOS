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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRequest.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::PostSync;
namespace cmd = intel_mem::cmd;

namespace {

constexpr uint32_t kMarkerDwords = 6;            // MI_STORE_DWORD_IMM (4), MI_NOOP, MI_ARB_CHECK
constexpr uint32_t kPipeControlDwords = 6;       // gen 8+
constexpr uint32_t kFlushDwDwords = 4;           // gen 8+ with a dword post-sync
constexpr uint32_t kBatchDwords = 6;             // MI_ARB_ON_OFF, MI_BATCH_BUFFER_START (3), MI_ARB_ON_OFF, MI_NOOP
constexpr uint32_t kStoreDwords = 4;
constexpr uint32_t kBusywaitDwords = 6;          // MI_ARB_CHECK, MI_SEMAPHORE_WAIT (4), MI_NOOP
constexpr uint32_t kWaTailDwords = 2;

bool render(Engine engine) { return engine == Engine::Rcs0; }
bool video_decode(Engine engine) { return engine == Engine::Vcs0 || engine == Engine::Vcs1; }

bool config_ok(const RequestConfig& c) {
  if ((c.batch & 3) != 0 || (c.batch >> 48) != 0) [[unlikely]] return false;
  if ((c.sequence_ggtt & (render(c.engine) ? 7u : 3u)) != 0 || c.sequence_ggtt == 0) [[unlikely]] return false;
  if (c.initial_marker && (c.timeline_ggtt == 0 || (c.timeline_ggtt & 3) != 0)) [[unlikely]] return false;
  if (c.busywait && (c.preempt_ggtt == 0 || (c.preempt_ggtt & 3) != 0)) [[unlikely]] return false;
  if (!c.prologue.empty() && !render(c.engine)) [[unlikely]] return false;
  return static_cast<uint8_t>(c.engine) < kEngineCount;
}

#define SKL_TRY(expr)                                    \
  do {                                                   \
    const MemStatus status_ = (expr);                    \
    if (status_ != MemStatus::Ok) [[unlikely]] return status_; \
  } while (0)

}  // namespace

uint32_t request_dwords(const IntelSklIdentity& identity, const RequestConfig& config) {
  if (!config_ok(config)) [[unlikely]] return 0;
  uint32_t n = 0;
  if (config.initial_marker) n += kMarkerDwords;
  n += static_cast<uint32_t>(config.prologue.size());
  n += n & 1;   // the pad that keeps the tail qword aligned
  if (render(config.engine)) {
    n += 2 * kPipeControlDwords + (needs_kbl_flush_extras(identity) ? 2 * kPipeControlDwords : 0);
    n += kBatchDwords + 2 * kPipeControlDwords;
  } else {
    n += kFlushDwDwords + kBatchDwords + kStoreDwords;
  }
  n += 2;   // MI_USER_INTERRUPT, MI_ARB_ON_OFF
  if (config.busywait) n += kBusywaitDwords;
  return n + kWaTailDwords;
}

MemStatus emit_request(const IntelMemCommands& commands, const IntelSklIdentity& identity, const RequestConfig& config, IntelMemCommandWriter& w,
                       RequestOffsets* offsets) {
  if (!offsets || !config_ok(config) || commands.version() < 900 || commands.version() >= 1000) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total = request_dwords(identity, config);
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint64_t start = w.count();
  auto here = [&] { return static_cast<uint32_t>(w.count() - start); };

  // 1. Initial marker.
  if (config.initial_marker) {
    SKL_TRY(commands.store_dword(w, config.timeline_ggtt, config.sequence - 1, true));
    SKL_TRY(commands.noop(w));
    SKL_TRY(commands.arb_check(w));
  }
  // 2. Prologue, padded to an even length so the tail stays qword aligned.
  if (!config.prologue.empty() && !w.emit(config.prologue)) [[unlikely]] return MemStatus::NoSpace;
  if ((here() & 1) != 0) SKL_TRY(commands.noop(w));

  // 3. Invalidate.
  if (render(config.engine)) {
    const bool kbl = needs_kbl_flush_extras(identity);
    if (kbl) SKL_TRY(commands.pipe_control(w, cmd::kPipeControlDcFlushEnable));
    SKL_TRY(commands.pipe_control(w, 0));   // the null PIPE_CONTROL a VF invalidation needs before it
    SKL_TRY(commands.pipe_control(w, kRenderInvalidate, kRequestScratchIndex, 0, true));
    if (kbl) SKL_TRY(commands.pipe_control(w, cmd::kPipeControlCsStall));
  } else {
    const uint32_t flags = kOtherInvalidate | (video_decode(config.engine) ? cmd::kMiInvalidateBsd : 0u);
    SKL_TRY(commands.flush_dw(w, flags, PostSync::Dword, kRequestScratchIndex, 0, true));
  }

  // 4. The batch, with arbitration on only inside it.
  SKL_TRY(commands.arb_on_off(w, true));
  offsets->batch_start = here();
  SKL_TRY(commands.batch_buffer_start(w, config.batch, intel_mem::BatchMode::User));
  SKL_TRY(commands.arb_on_off(w, false));
  SKL_TRY(commands.noop(w));

  // 5. Flush and breadcrumb.
  if (render(config.engine)) {
    SKL_TRY(commands.pipe_control(w, kRenderFlushAfter));
    SKL_TRY(commands.pipe_control(w, kRenderBreadcrumb, config.sequence_ggtt, config.sequence, true));
  } else {
    SKL_TRY(commands.store_dword(w, config.sequence_ggtt, config.sequence, true));
  }

  // 6. Interrupt, arbitration on, the optional busy-wait. The tail is here.
  SKL_TRY(commands.user_interrupt(w));
  SKL_TRY(commands.arb_on_off(w, true));
  if (config.busywait) {
    SKL_TRY(commands.arb_check(w));
    SKL_TRY(commands.semaphore_wait(w, config.preempt_ggtt, 0, intel_mem::SemaphoreCompare::Equal, true, true));
    SKL_TRY(commands.noop(w));
  }
  offsets->tail = here();

  // 7. WaIdleLiteRestore.
  SKL_TRY(commands.arb_check(w));
  SKL_TRY(commands.noop(w));
  offsets->end = here();
  if (offsets->end != total || (offsets->tail & 1) != 0) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

uint32_t lite_restore_tail(uint32_t last_tail, uint32_t request_tail, uint32_t request_end, bool* force_restore) {
  bool force = false;
  uint32_t tail = request_tail;
  if (request_tail == last_tail) {
    tail = request_end;
    force = request_end == last_tail;
  }
  if (force_restore) *force_restore = force;
  return tail;
}

#undef SKL_TRY

}  // namespace hardware::intel_skl
