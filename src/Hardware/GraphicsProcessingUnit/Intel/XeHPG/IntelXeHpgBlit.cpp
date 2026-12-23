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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t xy(int32_t x, int32_t y) { return (static_cast<uint32_t>(y) << 16) | (static_cast<uint32_t>(x) & 0xFFFFu); }

[[nodiscard]] XeHpgStatus put(intel_mem::IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.room(dwords.size())) [[unlikely]] return XeHpgStatus::NoSpace;
  return w.emit(dwords) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

bool ctrl_end_ok(const CtrlSurfEnd& end) {
  const uint64_t alignment = end.access == CcsAccess::Indirect ? kCcsMainBlockBytes : kCcsBlockBytes;
  return end.address < kGpuAddressLimit && (end.address & (alignment - 1)) == 0 && end.mocs < 64 && end.address != 0;
}

// Dword 2 / 4: address bits 47:32 in 24:0, PXP in bit 25, MOCS index in 31:26.
constexpr uint32_t ctrl_high(const CtrlSurfEnd& end) {
  return hi32(end.address) | (end.protected_access ? 1u << 25 : 0u) | (static_cast<uint32_t>(end.mocs) << 26);
}

constexpr uint32_t kTilingCode[] = {0, 1, 2, 3};
constexpr uint32_t kFastCopyDepthCode[] = {0, 1, 3, 4, 5};

bool fast_copy_surface_ok(const FastCopySurface& s) {
  if (s.address == 0 || s.address >= kGpuAddressLimit || static_cast<uint32_t>(s.tiling) > 3) [[unlikely]] return false;
  if (s.pitch == 0) [[unlikely]] return false;
  if (s.tiling == BlitTiling::Linear) return s.pitch <= 0xFFFFu;
  return (s.pitch & 3u) == 0 && s.pitch / 4 <= 0xFFFFu;
}

constexpr uint32_t fast_copy_pitch(const FastCopySurface& s) { return s.tiling == BlitTiling::Linear ? s.pitch : s.pitch / 4; }

}  // namespace

XeHpgStatus emit_ctrl_surf_copy(intel_mem::IntelMemCommandWriter& w, const CtrlSurfCopy& c) {
  if (c.blocks == 0 || c.blocks > kCcsMaxBlocksPerCommand) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!ctrl_end_ok(c.source) || !ctrl_end_ok(c.destination)) [[unlikely]] return XeHpgStatus::BadArgument;
  // Two direct ends would copy raw bytes: that is a memory copy, not a CCS access (9.7 lists no such operation).
  if (c.source.access == CcsAccess::Direct && c.destination.access == CcsAccess::Direct) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t header = kCtrlSurfCopyHeader | (c.source.access == CcsAccess::Direct ? kCtrlSurfSourceDirect : 0u) |
                          (c.destination.access == CcsAccess::Direct ? kCtrlSurfDestinationDirect : 0u) | ((c.blocks - 1) << 8);
  const uint32_t dwords[kCtrlSurfCopyDwords] = {header, lo32(c.source.address), ctrl_high(c.source), lo32(c.destination.address),
                                                ctrl_high(c.destination)};
  return put(w, ArrayView<const uint32_t>(dwords));
}

XeHpgStatus emit_fast_copy(intel_mem::IntelMemCommandWriter& w, const FastCopy& c) {
  if (!fast_copy_surface_ok(c.source) || !fast_copy_surface_ok(c.destination)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (static_cast<uint32_t>(c.depth) > 4 || c.width == 0 || c.height == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const int32_t x2 = int32_t{c.destination.x} + c.width, y2 = int32_t{c.destination.y} + c.height;
  if (x2 > INT16_MAX || y2 > INT16_MAX) [[unlikely]] return XeHpgStatus::BadArgument;
  // The source rectangle starts at its own corner and has the same size; it must fit the 16-bit coordinates as well.
  if (int32_t{c.source.x} + c.width > INT16_MAX || int32_t{c.source.y} + c.height > INT16_MAX) [[unlikely]] return XeHpgStatus::BadArgument;
  if (c.source.x < 0 || c.source.y < 0 || c.destination.x < 0 || c.destination.y < 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t dword0 = kFastCopyHeader | (kTilingCode[static_cast<uint32_t>(c.source.tiling)] << 20) |
                          (kTilingCode[static_cast<uint32_t>(c.destination.tiling)] << 13);
  const uint32_t dword1 = (c.source.tiling == BlitTiling::Tile4 ? 1u << 31 : 0u) | (c.destination.tiling == BlitTiling::Tile4 ? 1u << 30 : 0u) |
                          (c.source.system_memory ? 1u << 29 : 0u) | (c.destination.system_memory ? 1u << 28 : 0u) |
                          (kFastCopyDepthCode[static_cast<uint32_t>(c.depth)] << 24) | fast_copy_pitch(c.destination);
  const uint32_t dwords[kFastCopyDwords] = {dword0,
                                            dword1,
                                            xy(c.destination.x, c.destination.y),
                                            xy(x2, y2),
                                            lo32(c.destination.address),
                                            hi32(c.destination.address),
                                            xy(c.source.x, c.source.y),
                                            fast_copy_pitch(c.source),
                                            lo32(c.source.address),
                                            hi32(c.source.address)};
  return put(w, ArrayView<const uint32_t>(dwords));
}

XeHpgStatus emit_fast_color(intel_mem::IntelMemCommandWriter& w, const FastColorFill& f) {
  if (f.address == 0 || f.address >= kGpuAddressLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.pitch == 0 || f.pitch > (1u << 18) || f.mocs >= 64) [[unlikely]] return XeHpgStatus::BadArgument;
  if (static_cast<uint32_t>(f.tiling) > 3 || static_cast<uint32_t>(f.depth) > 5 || static_cast<uint32_t>(f.special) > 2) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (f.aux != FastColorAux::None && f.aux != FastColorAux::CcsE) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.x1 < 0 || f.y1 < 0 || f.x2 <= f.x1 || f.y2 <= f.y1) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.x_offset >= (1u << 14) || f.y_offset >= (1u << 14)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.compression_format >= 32 || (f.clear_address & 63) != 0 || f.clear_address >= kGpuAddressLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.clear_value && f.clear_address == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (f.surface_height >= (1u << 14) || f.surface_width >= (1u << 14) || static_cast<uint32_t>(f.surface_type) > 3) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (f.lod >= 16 || f.qpitch >= (1u << 15) || f.surface_depth >= (1u << 11) || f.horizontal_align > 3 || f.vertical_align > 3 ||
      f.mip_tail_start_lod >= 16 || f.array_index >= (1u << 11)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // Compression needs local memory (9.7: system pages have no CCS).
  if ((f.compression || f.aux != FastColorAux::None) && f.system_memory) [[unlikely]] return XeHpgStatus::BadArgument;

  const uint32_t dword0 = kFastColorHeader | (static_cast<uint32_t>(f.special) << 12) | (static_cast<uint32_t>(f.depth) << 19);
  const uint32_t dword1 = (f.pitch - 1) | (static_cast<uint32_t>(f.aux) << 18) | (static_cast<uint32_t>(f.mocs) << 22) |
                          (f.control_surface_type ? 1u << 28 : 0u) | (f.compression ? 1u << 29 : 0u) |
                          (static_cast<uint32_t>(f.tiling) << 30);
  const uint32_t dword6 = f.x_offset | (static_cast<uint32_t>(f.y_offset) << 16) | (f.system_memory ? 1u << 31 : 0u);
  const uint32_t dword11 = f.compression_format | (f.clear_value ? 1u << 5 : 0u) | lo32(f.clear_address);
  const uint32_t dword12 = hi32(f.clear_address);
  const uint32_t dword13 = f.surface_height | (static_cast<uint32_t>(f.surface_width) << 14) | (static_cast<uint32_t>(f.surface_type) << 29);
  const uint32_t dword14 = f.lod | (static_cast<uint32_t>(f.qpitch) << 4) | (static_cast<uint32_t>(f.surface_depth) << 21);
  const uint32_t dword15 = f.horizontal_align | (static_cast<uint32_t>(f.vertical_align) << 3) |
                           (static_cast<uint32_t>(f.mip_tail_start_lod) << 8) | (f.depth_stencil ? 1u << 18 : 0u) |
                           (static_cast<uint32_t>(f.array_index) << 21);
  const uint32_t dwords[kFastColorDwords] = {dword0,     dword1,     xy(f.x1, f.y1), xy(f.x2, f.y2), lo32(f.address), hi32(f.address),
                                             dword6,     f.color[0], f.color[1],     f.color[2],     f.color[3],      dword11,
                                             dword12,    dword13,    dword14,        dword15};
  return put(w, ArrayView<const uint32_t>(dwords));
}

uint64_t ccs_request_count(uint64_t main_bytes) { return main_bytes / kCcsChunkBytes + ((main_bytes % kCcsChunkBytes) != 0); }

bool ccs_request_range(uint64_t main_bytes, uint64_t index, uint64_t* offset, uint64_t* bytes) {
  if (index >= ccs_request_count(main_bytes)) [[unlikely]] return false;
  const uint64_t start = index * kCcsChunkBytes;
  const uint64_t left = main_bytes - start;
  *offset = start;
  *bytes = left < kCcsChunkBytes ? left : kCcsChunkBytes;
  return true;
}

uint32_t ccs_request_dwords(uint64_t main_bytes) {
  const uint64_t blocks = main_bytes / kCcsMainBlockBytes;
  const uint64_t commands = blocks / kCcsMaxBlocksPerCommand + ((blocks % kCcsMaxBlocksPerCommand) != 0);
  return static_cast<uint32_t>(2 * intel_mem::IntelMemCommands::flush_dw_dwords(1255, intel_mem::PostSync::None) +
                               commands * kCtrlSurfCopyDwords);
}

XeHpgStatus emit_ccs_request(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const CcsRequest& r) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!facts(identity.entry->family).flat_ccs) [[unlikely]] return XeHpgStatus::Unsupported;
  if (r.main_bytes == 0 || r.main_bytes > kCcsChunkBytes || (r.main_bytes % kCcsMainBlockBytes) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (static_cast<uint32_t>(r.operation) > 3 || r.mocs >= 64) [[unlikely]] return XeHpgStatus::BadArgument;

  CtrlSurfEnd main{r.main_address, CcsAccess::Indirect, false, r.mocs};
  CtrlSurfEnd other{r.other_address, CcsAccess::Direct, false, r.mocs};
  if (r.operation == CcsOperation::Copy) other.access = CcsAccess::Indirect;
  const bool main_is_source = r.operation == CcsOperation::Save || r.operation == CcsOperation::Copy;
  const CtrlSurfEnd& source = main_is_source ? main : other;
  const CtrlSurfEnd& destination = main_is_source ? other : main;
  if (!ctrl_end_ok(source) || !ctrl_end_ok(destination)) [[unlikely]] return XeHpgStatus::BadArgument;
  // The ends stepped through below must stay inside the 48-bit space.
  const uint64_t ccs_span = ccs_bytes(r.main_bytes);
  const uint64_t main_span = r.main_bytes;
  const uint64_t other_span = other.access == CcsAccess::Direct ? ccs_span : main_span;
  if (main.address > kGpuAddressLimit - main_span || other.address > kGpuAddressLimit - other_span) [[unlikely]] return XeHpgStatus::BadArgument;

  const uint32_t needed = ccs_request_dwords(r.main_bytes);
  if (!w.room(needed)) [[unlikely]] return XeHpgStatus::NoSpace;
  const intel_mem::IntelMemCommands commands(identity.graphics_version);
  if (commands.flush_dw(w, kFlushDwCcs | kFlushDwLlc) != intel_mem::MemStatus::Ok) [[unlikely]] return XeHpgStatus::NoSpace;
  uint64_t blocks_left = r.main_bytes / kCcsMainBlockBytes;
  uint64_t done = 0;   // blocks already covered
  while (blocks_left != 0) {
    const uint32_t blocks = static_cast<uint32_t>(blocks_left < kCcsMaxBlocksPerCommand ? blocks_left : kCcsMaxBlocksPerCommand);
    CtrlSurfCopy copy;
    copy.blocks = blocks;
    copy.source = source;
    copy.destination = destination;
    copy.source.address += done * (source.access == CcsAccess::Indirect ? kCcsMainBlockBytes : kCcsBlockBytes);
    copy.destination.address += done * (destination.access == CcsAccess::Indirect ? kCcsMainBlockBytes : kCcsBlockBytes);
    if (emit_ctrl_surf_copy(w, copy) != XeHpgStatus::Ok) [[unlikely]] return XeHpgStatus::NoSpace;
    blocks_left -= blocks;
    done += blocks;
  }
  if (commands.flush_dw(w, kFlushDwCcs | kFlushDwLlc) != intel_mem::MemStatus::Ok) [[unlikely]] return XeHpgStatus::NoSpace;
  return XeHpgStatus::Ok;
}

XeHpgStatus plan_identity_map(uint64_t local_bytes, IdentityMapPlan* out) {
  if (local_bytes == 0 || (local_bytes & 0xFFF) != 0 || local_bytes > kGpuAddressLimit - kIdentityBase) [[unlikely]] return XeHpgStatus::BadArgument;
  IdentityMapPlan p;
  p.gib_pages = local_bytes >> 30;
  uint64_t rest = local_bytes & ((1ull << 30) - 1);
  p.mib2_pages = rest >> 21;
  rest &= (1ull << 21) - 1;
  p.kib64_pages = rest >> 16;
  rest &= (1ull << 16) - 1;
  p.kib4_pages = rest >> 12;
  *out = p;
  return XeHpgStatus::Ok;
}

XeHpgStatus map_identity(const XeHpgIdentity& identity, intel_mem::IntelMemPpgtt& ppgtt, uint64_t local_bytes) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!facts(identity.entry->family).local_memory) [[unlikely]] return XeHpgStatus::Unsupported;
  IdentityMapPlan plan;
  const XeHpgStatus planned = plan_identity_map(local_bytes, &plan);
  if (planned != XeHpgStatus::Ok) [[unlikely]] return planned;
  intel_mem::PpgttMapping mapping;
  mapping.local = true;
  struct Step {
    uint64_t pages;
    uint32_t shift;
    intel_mem::PageSize size;
  };
  const Step steps[] = {{plan.gib_pages, 30, intel_mem::PageSize::Size1G},
                        {plan.mib2_pages, 21, intel_mem::PageSize::Size2M},
                        {plan.kib64_pages, 16, intel_mem::PageSize::Size64K},
                        {plan.kib4_pages, 12, intel_mem::PageSize::Size4K}};
  uint64_t offset = 0;
  for (const Step& step : steps) {
    if (step.pages == 0) continue;
    const uint64_t bytes = step.pages << step.shift;
    const intel_mem::MemStatus st = ppgtt.map(kIdentityBase + offset, offset, bytes, mapping, step.size);
    if (st != intel_mem::MemStatus::Ok) [[unlikely]] {
      if (offset != 0) (void)ppgtt.unmap(kIdentityBase, offset);
      return from_mem_status(st);
    }
    offset += bytes;
  }
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
