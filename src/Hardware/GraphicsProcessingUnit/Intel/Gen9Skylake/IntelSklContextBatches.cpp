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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklContextBatches.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;
namespace cmd = intel_mem::cmd;

namespace {

constexpr uint32_t kMaxLriRegisters = 126;
constexpr uint32_t kCacheLineDwords = 16;
constexpr uint32_t kMaxIndirectLines = 63;

#define SKL_TRY(expr)                                    \
  do {                                                   \
    const MemStatus status_ = (expr);                    \
    if (status_ != MemStatus::Ok) [[unlikely]] return status_; \
  } while (0)

}  // namespace

MemStatus emit_context_workarounds(const intel_mem::IntelMemCommands& commands, IntelMemCommandWriter& w, const IntelSklWaList& list) {
  if (!list.ok() || list.size() == 0 || list.size() > kMaxLriRegisters) [[unlikely]] return MemStatus::BadArgument;
  RegisterWrite writes[IntelSklWaList::kCapacity] = {};
  for (uint32_t i = 0; i < list.size(); ++i) {
    if (list[i].kind != WaKind::Masked) [[unlikely]] return MemStatus::BadArgument;
    writes[i] = RegisterWrite{list[i].reg, list[i].masked_value()};
  }
  SKL_TRY(commands.pipe_control(w, kContextWaFlush));
  SKL_TRY(commands.load_register_imm(w, ArrayView<const RegisterWrite>(writes, list.size())));
  SKL_TRY(commands.noop(w));
  SKL_TRY(commands.pipe_control(w, kContextWaFlush));
  return MemStatus::Ok;
}

MemStatus build_indirect_batch(const intel_mem::IntelMemCommands& commands, ArrayView<uint32_t> page, const IndirectBatchConfig& config,
                               uint32_t* bytes) {
  if (!bytes || (config.l3sqcreg4_scratch & 3) != 0 || config.l3sqcreg4_scratch == 0) [[unlikely]] return MemStatus::BadArgument;
  IntelMemCommandWriter w(page);
  // 1. Arbitration off.
  SKL_TRY(commands.arb_on_off(w, false));
  // 2. Flush the coherent L3 lines: save L3SQCREG4, set the flush bit, flush the data cache, restore it.
  intel_mem::RegisterCommandFlags ggtt;
  ggtt.ggtt = true;
  SKL_TRY(commands.store_register_mem(w, wa::kL3sqcreg4, config.l3sqcreg4_scratch, ggtt));
  SKL_TRY(commands.load_register_imm(w, wa::kL3sqcreg4, kL3sqcreg4FlushValue));
  SKL_TRY(commands.pipe_control(w, cmd::kPipeControlCsStall | cmd::kPipeControlDcFlushEnable));
  SKL_TRY(commands.load_register_mem(w, wa::kL3sqcreg4, config.l3sqcreg4_scratch, ggtt));
  // 3. Clear the L3 "invalid on flush" state: a qword store-data-index write to the scratch slot of the per-process status page.
  SKL_TRY(commands.pipe_control(w, cmd::kPipeControlFlushL3 | cmd::kPipeControlStoreDataIndex | cmd::kPipeControlCsStall | cmd::kPipeControlQwWrite,
                                kIndirectScratchIndex, 0, true));
  // 4. The three bits the restore clobbers, then one MI_NOOP.
  const RegisterWrite chicken[3] = {
      {wa::kCommonSliceChicken2, 0x10000000u},   // masked clear of bit 12, disable gather at set shader
      {kFfSliceChicken, 0x00020002u},            // masked set of bit 1, clipper provoking-vertex fix
      {k3dChicken3, 0x10001000u},                // masked set of bit 12, setup provoking-vertex fix
  };
  SKL_TRY(commands.load_register_imm(w, ArrayView<const RegisterWrite>(chicken)));
  SKL_TRY(commands.noop(w));
  // 5. Pooled EUs.
  if (config.pooled_eu && !w.emit(ArrayView<const uint32_t>(kMediaPoolState))) [[unlikely]] return MemStatus::NoSpace;
  // 6. Arbitration on.
  SKL_TRY(commands.arb_on_off(w, true));
  // 7. MI_NOOP to the next 64-byte boundary. No MI_BATCH_BUFFER_END.
  if (!w.pad_to(kCacheLineDwords)) [[unlikely]] return MemStatus::NoSpace;
  if (w.count() / kCacheLineDwords > kMaxIndirectLines) [[unlikely]] return MemStatus::NoSpace;
  *bytes = static_cast<uint32_t>(w.count() * 4);
  return MemStatus::Ok;
}

uint32_t indirect_ctx_slot(uint64_t ggtt_address, uint32_t bytes) {
  if ((ggtt_address & 63) != 0 || ggtt_address >= (uint64_t{1} << 32)) [[unlikely]] return 0;
  if (bytes == 0 || (bytes & 63) != 0 || bytes / 64 > kMaxIndirectLines) [[unlikely]] return 0;
  return static_cast<uint32_t>(ggtt_address) | (bytes / 64);
}

#undef SKL_TRY

}  // namespace hardware::intel_skl
