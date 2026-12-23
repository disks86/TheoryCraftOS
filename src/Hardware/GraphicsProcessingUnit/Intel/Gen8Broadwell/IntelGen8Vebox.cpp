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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vebox.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint64_t kPageMask = kVeboxTablePage - 1;

constexpr bool page_ok(uint64_t a) { return a != 0 && (a & kPageMask) == 0 && a < kAddressLimit; }
// An address of VEB_DI_IECP: 0 (unused) or 4 KiB aligned.
constexpr bool surface_ok(uint64_t a) { return (a & kPageMask) == 0 && a < kAddressLimit; }

void put_address(uint32_t* d, uint64_t address, uint32_t low_bits) {
  d[0] = static_cast<uint32_t>(address) | low_bits;
  d[1] = static_cast<uint32_t>(address >> 32);
}

MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> d) { return w.emit(d) ? MemStatus::Ok : MemStatus::NoSpace; }

}  // namespace

bool gen8_vebox_tables_ok(const Gen8VeboxTables& t) {
  if (!page_ok(t.dndi) || !page_ok(t.iecp) || !page_ok(t.gamut) || !page_ok(t.vertex)) [[unlikely]] return false;
  // Each in its own page; the vertex table (2 KiB) and the others fit in one page each.
  const uint64_t a[4] = {t.dndi, t.iecp, t.gamut, t.vertex};
  for (uint32_t i = 0; i < 4; ++i)
    for (uint32_t j = i + 1; j < 4; ++j)
      if (a[i] == a[j]) [[unlikely]] return false;
  return true;
}

MemStatus gen8_vebox_state(const Gen8VeboxState& s, uint32_t (&d)[12]) {
  const uint32_t di = static_cast<uint8_t>(s.di_output);
  if (di > 2 || !gen8_vebox_tables_ok(s.tables)) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t& x : d) x = 0;
  d[0] = cmd::kVeboxState;
  d[1] = (di << 8) | (s.average_444_to_422 ? 1u << 7 : 0u) | (s.average_422_to_420 ? 1u << 6 : 0u) | (s.first_frame ? 1u << 5 : 0u) |
         (s.di ? 1u << 4 : 0u) | (s.dn ? 1u << 3 : 0u) | (s.iecp ? 1u << 2 : 0u) | (s.gamut_compression ? 1u << 1 : 0u) |
         (s.gamut_expansion ? 1u : 0u);
  put_address(&d[2], s.tables.dndi, 0);
  put_address(&d[4], s.tables.iecp, 0);
  put_address(&d[6], s.tables.gamut, 0);
  put_address(&d[8], s.tables.vertex, 0);
  // DW10-11: the capture-pipe state, 0.
  return MemStatus::Ok;
}

MemStatus gen8_vebox_surface_state(const Gen8VeboxSurface& s, bool output, uint32_t (&d)[7]) {
  if (s.width == 0 || s.width > (1u << 14) || s.height == 0 || s.height > (1u << 14) || s.format > 15) [[unlikely]] return MemStatus::BadArgument;
  if (s.pitch == 0 || s.pitch > (1u << 17) || s.u_y_offset >= (1u << 15) || s.v_y_offset >= (1u << 15)) [[unlikely]] return MemStatus::BadArgument;
  d[0] = cmd::kVeboxSurfaceState;
  d[1] = output ? 1u : 0u;
  d[2] = ((s.height - 1) << 18) | ((s.width - 1) << 4);
  d[3] = (s.format << 28) | (s.interleave_chroma ? 1u << 27 : 0u) | ((s.pitch - 1) << 3) | (s.half_pitch_chroma ? 1u << 2 : 0u) |
         (s.tiled ? 1u << 1 : 0u) | (s.y_tile_walk ? 1u : 0u);
  d[4] = s.u_y_offset;   // X offsets 0
  d[5] = s.v_y_offset;
  d[6] = 0;
  return MemStatus::Ok;
}

MemStatus gen8_veb_di_iecp(const Gen8VeboxFrame& f, uint32_t (&d)[20]) {
  if (f.width == 0 || f.width > f.surface_width || f.surface_width > (1u << 14) || f.mocs > 0x7f) [[unlikely]] return MemStatus::BadArgument;
  if (!page_ok(f.current_input)) [[unlikely]] return MemStatus::BadArgument;
  // DW4 to DW17 in order: previous input, STMM input, STMM output, denoised output, current output, previous output, statistics.
  const uint64_t order[7] = {f.previous_input, f.stmm_input, f.stmm_output, f.denoised_output, f.current_output, f.previous_output, f.statistics};
  for (uint64_t a : order)
    if (!surface_ok(a)) [[unlikely]] return MemStatus::BadArgument;
  // The width rounded up to 64, but not beyond the surface, minus one; starting X 0.
  const uint32_t rounded = (f.width + 63) & ~63u;
  const uint32_t end = (rounded < f.surface_width ? rounded : f.surface_width) - 1;
  for (uint32_t& x : d) x = 0;
  d[0] = cmd::kVebDiIecp;
  d[1] = end;
  put_address(&d[2], f.current_input, f.mocs);
  for (uint32_t i = 0; i < 7; ++i) put_address(&d[4 + 2 * i], order[i], order[i] != 0 ? f.mocs : 0u);
  // DW18-19: the alpha / vignette correction surface, 0.
  return MemStatus::Ok;
}

MemStatus IntelGen8Vebox::emit_frame(IntelMemCommandWriter& w, const Gen8VeboxState& state, const Gen8VeboxSurface& input,
                                     const Gen8VeboxSurface& output, const Gen8VeboxFrame& frame) {
  uint32_t st[12], in[7], out[7], di[20];
  MemStatus s = gen8_vebox_state(state, st);
  if (s == MemStatus::Ok) s = gen8_vebox_surface_state(input, false, in);
  if (s == MemStatus::Ok) s = gen8_vebox_surface_state(output, true, out);
  if (s == MemStatus::Ok) s = gen8_veb_di_iecp(frame, di);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!w.room(kFrameDwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const intel_mem::IntelMemCommands c(800);
  s = c.flush_dw(w, 0);
  if (s == MemStatus::Ok) s = put(w, ArrayView<const uint32_t>(st));
  if (s == MemStatus::Ok) s = put(w, ArrayView<const uint32_t>(in));
  if (s == MemStatus::Ok) s = put(w, ArrayView<const uint32_t>(out));
  if (s == MemStatus::Ok) s = put(w, ArrayView<const uint32_t>(di));
  if (s == MemStatus::Ok) s = c.flush_dw(w, 0);
  return s;
}

void Gen8VeboxSession::next(uint64_t current_input, Gen8VeboxFrame* frame, Gen8VeboxState* state) {
  const uint32_t turn = static_cast<uint32_t>(frames_ & 1u);
  state->first_frame = frames_ == 0;
  frame->current_input = current_input;
  frame->previous_input = frames_ == 0 ? current_input : previous_;   // a first frame has no previous: the hardware ignores it
  frame->stmm_input = stmm_[turn];
  frame->stmm_output = stmm_[turn ^ 1u];
  frame->statistics = statistics_;
  previous_ = current_input;
  ++frames_;
}

}  // namespace hardware::intel_gen8
