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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// Writes `dwords` as one command, or fails the writer.
template <uint32_t N>
bool put(Xe2CommandWriter& w, const uint32_t (&dwords)[N]) {
  return w.raw(ArrayView<const uint32_t>(dwords));
}

}  // namespace

ArrayView<uint32_t> Xe2CommandWriter::take(uint32_t count) {
  if (failed_ || count > space()) [[unlikely]] {
    failed_ = true;
    return {};
  }
  ArrayView<uint32_t> view = out_.subview(used_, count);
  used_ += count;
  return view;
}

bool Xe2CommandWriter::raw(ArrayView<const uint32_t> dwords) {
  if (dwords.size() > space()) [[unlikely]] return refuse();
  ArrayView<uint32_t> view = take(static_cast<uint32_t>(dwords.size()));
  if (view.size() != dwords.size()) [[unlikely]] return false;
  view.copy_from(dwords);
  return !failed_;
}

// --- MI

bool mi_noop(Xe2CommandWriter& w, uint32_t count) {
  ArrayView<uint32_t> view = w.take(count);
  if (view.size() != count) [[unlikely]] return false;
  view.fill(kMiNoop);
  return true;
}

bool mi_user_interrupt(Xe2CommandWriter& w) { return put(w, {kMiUserInterrupt}); }
bool mi_arb_check(Xe2CommandWriter& w) { return put(w, {kMiArbCheck}); }
bool mi_arb_check_pre_parser(Xe2CommandWriter& w, bool disable) {
  return put(w, {kMiArbCheck | kMiArbCheckPreParser | (disable ? 1u : 0u)});
}
bool mi_arb_on_off(Xe2CommandWriter& w, bool enable) { return put(w, {kMiArbOnOff | (enable ? 1u : 0u)}); }
bool mi_batch_buffer_end(Xe2CommandWriter& w) { return put(w, {kMiBatchBufferEnd}); }

bool mi_set_appid(Xe2CommandWriter& w, uint32_t session) {
  if (session > 0x7F) [[unlikely]] return w.refuse();
  return put(w, {kMiSetAppid | session});
}

bool mi_force_wakeup(Xe2CommandWriter& w, uint32_t value) { return put(w, {kMiForceWakeup, value}); }

bool mi_math(Xe2CommandWriter& w, ArrayView<const uint32_t> alu) {
  if (alu.size() == 0 || alu.size() > 256) [[unlikely]] return w.refuse();
  if (alu.size() + 1 > w.space()) [[unlikely]] return w.refuse();
  const uint32_t header[1] = {kMiMath | static_cast<uint32_t>(alu.size() - 1)};
  return w.raw(ArrayView<const uint32_t>(header)) && w.raw(alu);
}

bool mi_semaphore_wait(Xe2CommandWriter& w, uint64_t address, uint32_t data, SemaphoreCompare compare, bool ggtt, bool polling,
                       bool register_poll, uint32_t token) {
  if ((address & 3u) != 0 || token > 0xFF || static_cast<uint32_t>(compare) > 5) [[unlikely]] return w.refuse();
  uint32_t dw0 = kMiSemaphoreWait | (static_cast<uint32_t>(compare) << 12);
  dw0 |= ggtt ? kMiGgtt : 0;
  dw0 |= polling ? kMiSemaphorePolling : 0;
  dw0 |= register_poll ? kMiSemaphoreRegisterPoll : 0;
  return put(w, {dw0, data, lo(address), hi(address), token << 2});
}

bool mi_store_data_imm(Xe2CommandWriter& w, uint64_t address, ArrayView<const uint32_t> data, bool ggtt, bool qwords) {
  const uint64_t n = data.size();
  const bool bad = n == 0 || n > kMaxStoreDataDwords || (qwords && (n & 1u) != 0) || (address & (qwords ? 7u : 3u)) != 0;
  if (bad) [[unlikely]] return w.refuse();
  if (n + 3 > w.space()) [[unlikely]] return w.refuse();
  uint32_t dw0 = kMiStoreDataImm | static_cast<uint32_t>(n + 1);   // total (3 + n) - 2
  dw0 |= ggtt ? kMiGgtt : 0;
  dw0 |= qwords ? kMiStoreQword : 0;
  const uint32_t header[3] = {dw0, lo(address), hi(address)};
  return w.raw(ArrayView<const uint32_t>(header)) && w.raw(data);
}

bool mi_load_register_imm(Xe2CommandWriter& w, ArrayView<const uint32_t> pairs, uint32_t flags) {
  const uint64_t n = pairs.size() / 2;
  const uint32_t allowed = kMiLriEngineRelative | kMiLriRemap | kMiLriForcePosted;
  if (n == 0 || (pairs.size() & 1u) != 0 || n > 127 || (flags & ~allowed) != 0) [[unlikely]] return w.refuse();
  for (uint64_t i = 0; i < pairs.size(); i += 2) {
    if ((pairs[i] & 3u) != 0 || pairs[i] >= (1u << 23)) [[unlikely]] return w.refuse();   // offset field 22:2
  }
  if (pairs.size() + 1 > w.space()) [[unlikely]] return w.refuse();
  const uint32_t header[1] = {kMiLoadRegisterImm | flags | static_cast<uint32_t>(2 * n - 1)};
  return w.raw(ArrayView<const uint32_t>(header)) && w.raw(pairs);
}

bool mi_store_register_mem(Xe2CommandWriter& w, uint32_t reg, uint64_t address, bool ggtt, bool engine_relative) {
  if ((reg & 3u) != 0 || (address & 3u) != 0) [[unlikely]] return w.refuse();
  uint32_t dw0 = kMiStoreRegisterMem | (ggtt ? kMiGgtt : 0) | (engine_relative ? kMiLriEngineRelative : 0);
  return put(w, {dw0, reg, lo(address), hi(address)});
}

bool mi_load_register_mem(Xe2CommandWriter& w, uint32_t reg, uint64_t address, bool ggtt, bool async) {
  if ((reg & 3u) != 0 || (address & 3u) != 0) [[unlikely]] return w.refuse();
  uint32_t dw0 = kMiLoadRegisterMem | (ggtt ? kMiGgtt : 0) | (async ? kMiLrmAsync : 0);
  return put(w, {dw0, reg, lo(address), hi(address)});
}

bool mi_load_register_reg(Xe2CommandWriter& w, uint32_t source, uint32_t destination, bool source_relative, bool destination_relative) {
  if (((source | destination) & 3u) != 0) [[unlikely]] return w.refuse();
  uint32_t dw0 = kMiLoadRegisterReg | (source_relative ? kMiLrrSourceRelative : 0) | (destination_relative ? kMiLrrDestinationRelative : 0);
  return put(w, {dw0, source, destination});
}

bool mi_copy_mem_mem(Xe2CommandWriter& w, uint64_t destination, uint64_t source, bool destination_ggtt, bool source_ggtt) {
  if (((destination | source) & 3u) != 0) [[unlikely]] return w.refuse();
  uint32_t dw0 = kMiCopyMemMem | (source_ggtt ? kMiCopySourceGgtt : 0) | (destination_ggtt ? kMiCopyDestinationGgtt : 0);
  return put(w, {dw0, lo(destination), hi(destination), lo(source), hi(source)});
}

bool mi_batch_buffer_start(Xe2CommandWriter& w, uint64_t address, bool ppgtt) {
  if ((address & 3u) != 0) [[unlikely]] return w.refuse();
  return put(w, {kMiBatchBufferStart | (ppgtt ? kMiBbsPpgtt : 0), lo(address), hi(address)});
}

bool mi_flush_dw(Xe2CommandWriter& w, uint32_t flags, uint64_t address, bool ggtt, uint64_t data, bool qword) {
  if ((flags & ~kFlushDwFlags) != 0 || (address & 7u) != 0) [[unlikely]] return w.refuse();
  const uint32_t address_low = lo(address) | (ggtt ? kFlushDwAddressGgtt : 0);
  if (qword) return put(w, {kMiFlushDw | flags | 3u, address_low, hi(address), lo(data), hi(data)});
  return put(w, {kMiFlushDw | flags | 2u, address_low, hi(address), lo(data)});
}

// --- PIPE_CONTROL

bool pipe_control(Xe2CommandWriter& w, const PipeControl& pc) {
  const bool wide = pc.post_sync == PostSync::WriteTimestamp || pc.post_sync == PostSync::WriteDepthCount;
  const bool bad = (pc.dw0_flags & ~kPipeControlDw0Flags) != 0 || (pc.dw1_flags & ~kPipeControlDw1Flags) != 0 ||
                   static_cast<uint32_t>(pc.post_sync) > 3 || (pc.address & (wide ? 7u : 3u)) != 0;
  if (bad) [[unlikely]] return w.refuse();
  const uint32_t dw1 = pc.dw1_flags | (static_cast<uint32_t>(pc.post_sync) << 14);
  return put(w, {kPipeControl | pc.dw0_flags, dw1, lo(pc.address), hi(pc.address), lo(pc.data), hi(pc.data)});
}

// --- copy engine

bool xy_fast_color_blt(Xe2CommandWriter& w, const FastColorBlt& b) {
  const bool bad = b.pitch == 0 || b.pitch > (1u << 18) || b.width == 0 || b.height == 0 || b.width > 0xFFFF || b.height > 0xFFFF ||
                   b.depth > 7 || b.mocs > 15 || static_cast<uint32_t>(b.tiling) > 3;
  if (bad) [[unlikely]] return w.refuse();
  const uint32_t dw0 = kXyFastColorBlt | (b.depth << 19) | (16 - 2);
  const uint32_t dw1 = (static_cast<uint32_t>(b.tiling) << 30) | (b.mocs << 24) | (b.pitch - 1);
  return put(w, {dw0, dw1, 0, (b.height << 16) | b.width, lo(b.address), hi(b.address), b.system_memory ? 1u << 31 : 0u,
                 b.color[0], b.color[1], b.color[2], b.color[3], 0, 0, 0, 0, 0});
}

bool xy_fast_color_clear(Xe2CommandWriter& w, uint64_t address, uint64_t bytes, uint32_t pitch, uint32_t mocs, bool system_memory) {
  if (pitch == 0 || (pitch & 3u) != 0 || bytes == 0 || bytes % pitch != 0) [[unlikely]] return w.refuse();
  const uint64_t rows = bytes / pitch;
  if (rows > 0xFFFF) [[unlikely]] return w.refuse();
  FastColorBlt b;
  b.address = address;
  b.pitch = pitch;
  b.width = pitch / 4;   // 32-bit pixels
  b.height = static_cast<uint32_t>(rows);
  b.depth = 2;
  b.mocs = mocs;
  b.system_memory = system_memory;
  return xy_fast_color_blt(w, b);
}

bool xy_fast_copy_blt(Xe2CommandWriter& w, const FastCopyBlt& b) {
  const bool bad = b.source_pitch > 0xFFFF || b.destination_pitch > 0xFFFF || b.width == 0 || b.height == 0 ||
                   b.destination_x + b.width > 0xFFFF || b.destination_y + b.height > 0xFFFF || b.source_x > 0xFFFF ||
                   b.source_y > 0xFFFF || b.depth > 4 || b.depth == 2 || b.source_mocs > 15 || b.destination_mocs > 15;
  if (bad) [[unlikely]] return w.refuse();
  const uint32_t dw0 = kXyFastCopyBlt | (static_cast<uint32_t>(b.source_tiling) << 20) | (static_cast<uint32_t>(b.destination_tiling) << 13) |
                       (10 - 2);
  const uint32_t dw1 = (1u << 31) | (1u << 30) | (b.depth << 24) | (b.destination_mocs << 20) | (b.protected_access ? 1u << 17 : 0u) |
                       b.destination_pitch;
  const uint32_t dst_tl = (b.destination_y << 16) | b.destination_x;
  const uint32_t dst_br = ((b.destination_y + b.height) << 16) | (b.destination_x + b.width);
  return put(w, {dw0, dw1, dst_tl, dst_br, lo(b.destination), hi(b.destination), (b.source_y << 16) | b.source_x,
                 (b.source_mocs << 20) | b.source_pitch, lo(b.source), hi(b.source)});
}

MemCopyMode mem_copy_mode(uint64_t source, uint64_t destination, uint64_t bytes, uint32_t pitch) {
  const bool page = ((bytes | lo(source) | lo(destination)) & 0xFFu) == 0;
  if (page) return MemCopyMode::Page;
  return pitch > 1 ? MemCopyMode::Matrix : MemCopyMode::Linear;
}

bool mem_copy_matrix(Xe2CommandWriter& w, uint64_t source, uint64_t destination, uint32_t width, uint32_t height, uint32_t source_pitch,
                     uint32_t destination_pitch, uint32_t source_mocs, uint32_t destination_mocs) {
  const bool bad = width == 0 || height == 0 || source_pitch < width || destination_pitch < width || source_mocs > 15 || destination_mocs > 15;
  if (bad) [[unlikely]] return w.refuse();
  return put(w, {kMemCopy | kMemMatrix | (10 - 2), width - 1, height - 1, source_pitch - 1, destination_pitch - 1, lo(source), hi(source),
                 lo(destination), hi(destination), (source_mocs << 28) | (destination_mocs << 3)});
}

bool mem_copy(Xe2CommandWriter& w, uint64_t source, uint64_t destination, uint64_t bytes, uint32_t pitch, uint32_t source_mocs,
              uint32_t destination_mocs) {
  if (bytes == 0 || source_mocs > 15 || destination_mocs > 15) [[unlikely]] return w.refuse();
  const uint32_t mocs = (source_mocs << 28) | (destination_mocs << 3);
  switch (mem_copy_mode(source, destination, bytes, pitch)) {
    case MemCopyMode::Page: {
      const uint64_t blocks = bytes / 256;
      if (blocks > (uint64_t{1} << 32)) [[unlikely]] return w.refuse();
      return put(w, {kMemCopy | kMemCopyPageMode | (10 - 2), static_cast<uint32_t>(blocks - 1), 0, 0, 0, lo(source), hi(source),
                     lo(destination), hi(destination), mocs});
    }
    case MemCopyMode::Matrix: {
      if (bytes % pitch != 0 || bytes / pitch > (uint64_t{1} << 32)) [[unlikely]] return w.refuse();
      return mem_copy_matrix(w, source, destination, pitch, static_cast<uint32_t>(bytes / pitch), pitch, pitch, source_mocs,
                             destination_mocs);
    }
    case MemCopyMode::Linear:
      break;
  }
  if (bytes > (uint64_t{1} << 32)) [[unlikely]] return w.refuse();
  return put(w, {kMemCopy | (10 - 2), static_cast<uint32_t>(bytes - 1), 0, 0, 0, lo(source), hi(source), lo(destination), hi(destination),
                 mocs});
}

bool mem_set(Xe2CommandWriter& w, uint64_t destination, uint32_t width, uint32_t height, uint32_t pitch, uint8_t fill, uint32_t mocs) {
  if (width == 0 || height == 0 || pitch < width || mocs > 15) [[unlikely]] return w.refuse();
  return put(w, {kMemSet | kMemMatrix | (7 - 2), width - 1, height - 1, pitch - 1, lo(destination), hi(destination),
                 (uint32_t{fill} << 24) | (mocs << 3)});
}

bool mem_set_clear(Xe2CommandWriter& w, uint64_t destination, uint64_t bytes, uint32_t mocs) {
  constexpr uint64_t kRow = 4096;
  if (bytes == 0) [[unlikely]] return w.refuse();
  if (bytes % kRow == 0) {
    if (bytes / kRow > (uint64_t{1} << 32)) [[unlikely]] return w.refuse();
    return mem_set(w, destination, kRow, static_cast<uint32_t>(bytes / kRow), kRow, 0, mocs);
  }
  if (bytes > (uint64_t{1} << 32)) [[unlikely]] return w.refuse();
  return mem_set(w, destination, static_cast<uint32_t>(bytes), 1, static_cast<uint32_t>(bytes), 0, mocs);
}

bool xy_ctrl_surf_copy_blt(Xe2CommandWriter& w, uint64_t source, bool source_direct, uint64_t destination, bool destination_direct,
                           uint64_t pages, uint32_t mocs) {
  const bool bad = pages == 0 || pages > kCtrlSurfMaxPages || mocs > 15 || (hi(source) >> 28) != 0 || (hi(destination) >> 28) != 0;
  if (bad) [[unlikely]] return w.refuse();
  const uint32_t dw0 = kXyCtrlSurfCopyBlt | (source_direct ? kCtrlSurfSourceDirect : 0) | (destination_direct ? kCtrlSurfDestinationDirect : 0) |
                       (static_cast<uint32_t>(pages - 1) << 9);
  return put(w, {dw0, lo(source), hi(source) | (mocs << 28), lo(destination), hi(destination) | (mocs << 28)});
}

}  // namespace hardware::intel_xe2
