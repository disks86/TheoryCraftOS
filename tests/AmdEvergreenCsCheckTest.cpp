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

// The relocation-path command checker of docs/Hardware/AMD/EvergreenNorthernIslands.CommandChecker.md: the surface model of
// section 2 with exact alignments and sizes, the generated safe lists of section 6 (both register sets), every per-register rule of
// section 3 and packet rule of section 4 with the exact words the kernel patches, the draw-time checks of colour, depth, stencil,
// HTILE, stream-out and textures, the vertical-line wait, the DMA rules of section 5, and truncation at every length plus random bit
// flips (under ASan/UBSan nothing may be read or written outside the IB).
#include <stdint.h>
#include <stdio.h>
#include <random>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCsCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSafeRegisters.hpp"

using namespace hardware::amd_evergreen;
using hardware::amd_radeon::CsError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;
constexpr uint32_t kTileConfig = 0x1013;   // 8 pipes, 8 banks, 256-byte groups, 2 KiB rows

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}
const AmdEvergreenChip& cypress() {
  static const AmdEvergreenChip c = chip(0x6898);
  return c;
}
const AmdEvergreenChip& cayman() {
  static const AmdEvergreenChip c = chip(0x6718);
  return c;
}

uint32_t t3(uint32_t op, uint32_t body) { return pm4::type3(op, body); }

class Crtcs final : public IAmdEvergreenCsCrtcs {
 public:
  bool find_crtc(uint32_t object_id, uint32_t* crtc, bool* enabled) const override {
    if (object_id == 40) { *crtc = 1; *enabled = true; return true; }
    if (object_id == 41) { *crtc = 2; *enabled = false; return true; }
    return false;
  }
};

// A submission: the IB, the relocation list and its buffers.
struct Submission {
  Words ib;
  Words relocs;
  std::vector<CsBuffer> buffers;
  bool keep_tiling = false;
  const AmdEvergreenChip* chip = &cypress();
  const IAmdEvergreenCsCrtcs* crtcs = nullptr;

  uint32_t buffer(uint64_t gpu_offset, uint64_t size, uint32_t tiling = 0) {
    const uint32_t n = static_cast<uint32_t>(buffers.size());
    buffers.push_back(CsBuffer{gpu_offset, size, tiling});
    for (uint32_t k = 0; k < 4; ++k) relocs.push_back(k == 0 ? n : 0);   // the handle word; the checker only uses the index
    return n;
  }
  Submission& w(std::initializer_list<uint32_t> words) {
    ib.insert(ib.end(), words);
    return *this;
  }
  Submission& reloc(uint32_t n) { return w({t3(pm4::kNop, 1), n * 4}); }
  Submission& context(uint32_t reg, std::initializer_list<uint32_t> values) {
    w({t3(0x69, static_cast<uint32_t>(values.size()) + 1), (reg - 0x28000) >> 2});
    return w(values);
  }
  Submission& config(uint32_t reg, std::initializer_list<uint32_t> values) {
    w({t3(0x68, static_cast<uint32_t>(values.size()) + 1), (reg - 0x8000) >> 2});
    return w(values);
  }
  Submission& draw() { return w({t3(0x2D, 2), 3, 0}); }   // DRAW_INDEX_AUTO

  CsCheckInput input() {
    CsCheckInput in;
    in.chip = chip;
    in.tile_config = kTileConfig;
    in.ib = ArrayView<uint32_t>(ib.data(), ib.size());
    in.relocs = ArrayView<const uint32_t>(relocs.data(), relocs.size());
    in.buffers = ArrayView<const CsBuffer>(buffers.data(), buffers.size());
    in.keep_tiling = keep_tiling;
    in.crtcs = crtcs;
    return in;
  }
  CsCheckResult gfx() { return cs_check_gfx_ib(input()); }
  CsCheckResult dma() { return cs_check_dma_ib(input()); }
};

// --- Section 1 and 2: geometry, formats, the surface table.
void surface_model() {
  CsGeometry g;
  CHECK(cs_geometry_from_tile_config(kTileConfig, &g));
  CHECK(g.pipes == 8 && g.banks == 8 && g.group_bytes == 256 && g.row_bytes == 2048);
  CHECK(cs_geometry_from_tile_config(0x2122, &g) && g.pipes == 4 && g.banks == 16 && g.group_bytes == 512 && g.row_bytes == 4096);
  CHECK(!cs_geometry_from_tile_config(0x0004, &g));   // pipes code 4
  CHECK(!cs_geometry_from_tile_config(0x0030, &g));   // banks code 3
  CHECK(!cs_geometry_from_tile_config(0x0200, &g));   // group code 2
  CHECK(!cs_geometry_from_tile_config(0x3000, &g));   // row code 3
  CHECK(cs_geometry_from_tile_config(kTileConfig, &g));
  CHECK(cs_bank_count_code(2) == 0 && cs_bank_count_code(4) == 1 && cs_bank_count_code(8) == 2 && cs_bank_count_code(16) == 3);
  CHECK(cs_bank_count_code(5) == 0);

  // Formats.
  CHECK(cs_format(0) == nullptr && cs_format(0x04) == nullptr && cs_format(0x21) == nullptr && cs_format(0x24) == nullptr);
  CHECK(cs_format(0x26) == nullptr && cs_format(0x39) == nullptr && cs_format(64) == nullptr);
  CHECK(cs_format(0x01)->bytes == 1 && cs_format(0x01)->colour);
  CHECK(cs_format(0x05)->bytes == 2 && cs_format(0x1A)->bytes == 4 && cs_format(0x1F)->bytes == 8 && cs_format(0x22)->bytes == 16);
  CHECK(cs_format(0x2C)->bytes == 4 && !cs_format(0x2C)->colour);
  CHECK(cs_format(0x2F)->bytes == 12 && cs_format(0x2D)->bytes == 8);
  CHECK(cs_format(0x31)->block_width == 4 && cs_format(0x31)->bytes == 8 && cs_format(0x33)->bytes == 16);
  CHECK(cs_format(0x27)->block_width == 2 && cs_format(0x27)->block_height == 1 && cs_format(0x27)->bytes == 4);
  CHECK(cs_format(0x37)->evergreen_only && cs_format(0x38)->evergreen_only);
  CHECK(cs_blocks_x(0x31, 13) == 4 && cs_blocks_y(0x31, 16) == 4 && cs_blocks_x(0x27, 5) == 3 && cs_blocks_x(0x40, 5) == 0);
  CHECK(cs_mip_size(100, 1) == 64 && cs_mip_size(100, 2) == 32 && cs_mip_size(1, 5) == 1 && cs_mip_size(7, 40) == 1);
  CHECK(cs_mip_size(64, 0) == 64);

  // Linear general.
  CsSurface s;
  s.nbx = 33; s.nby = 7; s.format = 0x1A; s.mode = kCsLinearGeneral; s.nsamples = 2;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None);
  CHECK(s.pitch_align == 1 && s.height_align == 1 && s.base_align == 4 && s.layer_bytes == 33ull * 7 * 4 * 2);
  // Linear aligned: max(64, 256 / 4); a 32-block row is accepted where the alignment is 64.
  s = CsSurface{}; s.nbx = 64; s.nby = 3; s.format = 0x1A; s.mode = kCsLinearAligned;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None && s.pitch_align == 64 && s.base_align == 256 && s.layer_bytes == 64 * 3 * 4);
  s.nbx = 32;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None);
  s.nbx = 96;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Pitch);
  s = CsSurface{}; s.nbx = 256; s.nby = 1; s.format = 0x01; s.mode = kCsLinearAligned;   // 256 / 1 = 256
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None && s.pitch_align == 256);
  s.nbx = 128;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Pitch);
  // 1D: max(8, 256 / (8 x bpe x samples)), height 8, layer without samples.
  s = CsSurface{}; s.nbx = 64; s.nby = 16; s.format = 0x01; s.mode = kCs1dTiled; s.nsamples = 1;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None && s.pitch_align == 32 && s.height_align == 8 && s.layer_bytes == 64 * 16);
  s.nby = 12;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Height);
  s.nby = 16; s.nbx = 48;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Pitch);
  s = CsSurface{}; s.nbx = 8; s.nby = 8; s.format = 0x22; s.mode = kCs1dTiled; s.nsamples = 4;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None && s.pitch_align == 8 && s.layer_bytes == 8 * 8 * 16);
  // 2D: bank width 1, height 1, aspect 1, 8 pipes, 8 banks -> 64 x 64 blocks; 4-byte texels, tile 256 bytes, split 64 -> 4 slices.
  s = CsSurface{}; s.nbx = 128; s.nby = 64; s.format = 0x1A; s.mode = kCs2dTiled;
  s.bank_code = 2; s.bank_width_code = 0; s.bank_height_code = 0; s.macro_aspect_code = 0; s.tile_split_code = 0;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None);
  CHECK(s.banks == 8 && s.tile_split == 64 && s.pitch_align == 64 && s.height_align == 64);
  CHECK(s.base_align == 8ull * 8 * 64 && s.layer_bytes == 2ull * 1 * (8 * 8 * 64) * 4);
  // Split 4096: no split slices; aspect 2 halves the height alignment and doubles the pitch alignment.
  s.tile_split_code = 6; s.macro_aspect_code = 1; s.nbx = 128; s.nby = 32;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::None && s.pitch_align == 128 && s.height_align == 32);
  CHECK(s.base_align == 16ull * 4 * 256 && s.layer_bytes == 16ull * 4 * 256);
  s.nby = 48;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Height);
  s.nby = 32; s.nbx = 64;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Pitch);
  // Code ranges.
  s.nbx = 128; s.tile_split_code = 7;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::TileSplit);
  s.tile_split_code = 0; s.bank_code = 4;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Banks);
  s.bank_code = 0; s.bank_width_code = 4;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::BankWidth);
  s.bank_width_code = 0; s.bank_height_code = 4;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::BankHeight);
  s.bank_height_code = 0; s.macro_aspect_code = 4;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::MacroAspect);
  s.macro_aspect_code = 0; s.mode = 3;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::ArrayMode);
  s.mode = kCsLinearGeneral; s.format = 0x21;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Format);
  s.format = 0x1A; s.nsamples = 0;
  CHECK(cs_surface_check(g, s) == CsSurfaceError::Samples);
  CHECK(cs_fits(10, 5, 2, 20) && !cs_fits(11, 5, 2, 20) && !cs_fits(21, 0, 1, 20) && !cs_fits(0, 1ull << 40, 1ull << 40, ~0ull));
  CHECK(cs_surface_error_name(CsSurfaceError::Height)[0] != 0);
}

// --- Section 6.
void safe_lists() {
  CHECK(sizeof(safe_registers::kEvergreen) / 4 == 643 && sizeof(safe_registers::kCayman) / 4 == 641);
  CHECK(cs_safe_registers(cypress()).size() == 643 && cs_safe_registers(cayman()).size() == 641);
  for (const AmdEvergreenChip* c : {&cypress(), &cayman()}) {
    std::set<uint32_t> listed;
    for (uint32_t reg : cs_safe_registers(*c)) listed.insert(reg);
    uint32_t mismatches = 0;
    for (uint32_t reg = 0; reg < 0x40000; reg += 4) mismatches += cs_register_safe(*c, reg) != (listed.count(reg) != 0);
    CHECK(mismatches == 0);
    CHECK(!cs_register_safe(*c, 0x28C7A) && !cs_register_safe(*c, 0x40000) && !cs_register_safe(*c, 0xFFFFFFFC));
  }
  // Rows of the document: CB_COLOR0_DIM in both; PA_SC_AA_SAMPLE_LOCS_PIXEL_X0_Y0_3 (0x28C04) only on Cayman (on Evergreen the
  // offset is PA_SC_AA_CONFIG, which section 3 handles).
  CHECK(cs_register_safe(cypress(), 0x28C78) && cs_register_safe(cayman(), 0x28C78));
  CHECK(!cs_register_safe(cypress(), 0x28C04) && cs_register_safe(cayman(), 0x28C04));
  CHECK(cs_register_safe(cypress(), 0x8DF8) && !cs_register_safe(cypress(), 0x28C60));
}

// --- Section 3.
void registers() {
  // CB_COLOR0_BASE: relocated >> 8.
  {
    Submission s;
    const uint32_t b = s.buffer(0x12300000, 0x10000);
    s.context(0x28C60, {0x10}).reloc(b);
    CHECK(s.gfx().ok());
    CHECK(s.ib[2] == 0x10 + 0x123000);
  }
  // Missing relocation, relocation past the list, NOP naming no entry.
  {
    Submission s;
    s.buffer(0, 0x1000);
    s.context(0x28C60, {0});
    CsCheckResult r = s.gfx();
    CHECK(!r.ok() && r.reason == CsCheckReason::Relocation && r.reg == 0x28C60);
    Submission s2;
    s2.buffer(0, 0x1000);
    s2.context(0x28C60, {0}).reloc(1);
    CHECK(s2.gfx().reason == CsCheckReason::Relocation);
    Submission s3;
    s3.buffer(0, 0x1000);
    s3.relocs.resize(8, 0);   // an entry in the chunk with no buffer behind it
    s3.context(0x28C60, {0}).reloc(1);
    CHECK(s3.gfx().reason == CsCheckReason::Relocation);
  }
  // Ring bases (config), program starts, ALU constant caches, immediate bases, CP_COHER_BASE.
  for (uint32_t reg : {0x8C40u, 0x8C48u, 0x8E10u, 0x8E18u, 0x85F8u}) {
    Submission s;
    const uint32_t b = s.buffer(0x4500, 0x100);
    s.config(reg, {7}).reloc(b);
    CHECK(s.gfx().ok() && s.ib[2] == 7 + 0x45);
  }
  for (uint32_t reg : {0x28840u, 0x2885Cu, 0x288D0u, 0x28940u, 0x2897Cu, 0x28F40u, 0x28F7Cu, 0x28B9Cu, 0x28BC8u}) {
    Submission s;
    const uint32_t b = s.buffer(0x100000, 0x100);
    s.context(reg, {1}).reloc(b);
    CHECK(s.gfx().ok() && s.ib[2] == 1 + 0x1000);
  }
  // Accepted as written: ring sizes, item sizes, GS vertex item sizes, GSVS offsets, the TF ring size.
  for (uint32_t reg : {0x8C44u, 0x8E1Cu, 0x8988u}) {
    Submission s;
    s.config(reg, {0xABCD});
    CHECK(s.gfx().ok() && s.ib[2] == 0xABCD);
  }
  for (uint32_t reg : {0x28900u, 0x28830u, 0x2891Cu, 0x28928u, 0x2892Cu, 0x28934u}) {
    Submission s;
    s.context(reg, {5});
    CHECK(s.gfx().ok());
  }
  // Forbidden.
  {
    Submission s;
    s.config(0x8000, {0});
    CsCheckResult r = s.gfx();
    CHECK(!r.ok() && r.reason == CsCheckReason::Register && r.reg == 0x8000 && r.word == 2);
    // Past CB_COLOR11 (0x28E40 + 4 x 0x1C): neither listed nor handled.
    CHECK(!cs_register_safe(cypress(), 0x28EB0));
    Submission s2;
    s2.context(0x28EB0, {0});
    CHECK(s2.gfx().reason == CsCheckReason::Register);
  }
  // DB_HTILE_SURFACE gets bits 1:0.
  {
    Submission s;
    s.context(0x28ABC, {0x4});
    CHECK(s.gfx().ok() && s.ib[2] == 0x7);
  }
  // DB_Z_INFO with a 2D buffer: array mode 4, the chip's bank count (8 -> code 2), the buffer's split and bank fields.
  {
    Submission s;
    const uint32_t flags = 0x1 | (2u << 8) | (4u << 12) | (1u << 16) | (3u << 24);   // bankw 2, bankh 4, aspect 1, split 3
    const uint32_t b = s.buffer(0, 0x1000, flags);
    s.context(0x28040, {0x2 | (0xFu << 4) | (7u << 8) | (1u << 29)}).reloc(b);
    CHECK(s.gfx().ok());
    CHECK(s.ib[2] == (0x2u | (4u << 4) | (3u << 8) | (2u << 12) | (1u << 16) | (2u << 20) | (0u << 24) | (1u << 29)));
    // 1D: only the array mode changes.
    Submission m;
    const uint32_t b1 = m.buffer(0, 0x1000, 0x2);
    m.context(0x28040, {0x2 | (7u << 8)}).reloc(b1);
    CHECK(m.gfx().ok() && m.ib[2] == (0x2u | (2u << 4) | (7u << 8)));
    // Tiling flags kept: no relocation is consumed and the value stays.
    Submission k;
    k.keep_tiling = true;
    k.context(0x28040, {0x2 | (4u << 4)});
    CHECK(k.gfx().ok() && k.ib[2] == (0x2u | (4u << 4)));
  }
  // CB_COLOR0_INFO / ATTRIB.
  {
    Submission s;
    const uint32_t flags = 0x1 | (1u << 8) | (1u << 12) | (2u << 16) | (4u << 24);   // bankw 1, bankh 1, aspect 2, split 4
    const uint32_t b = s.buffer(0, 0x1000, flags);
    s.context(0x28C70, {(0x1Au << 2) | (1u << 8), (1u << 24)}).reloc(b).reloc(b);
    CHECK(s.gfx().ok());
    CHECK(s.ib[2] == ((0x1Au << 2) | (4u << 8)));
    CHECK(s.ib[3] == ((1u << 24) | (4u << 5) | (2u << 10) | (0u << 13) | (0u << 16) | (1u << 19)));
    // Kept: INFO takes no relocation, ATTRIB still names its buffer.
    Submission k;
    k.keep_tiling = true;
    const uint32_t kb = k.buffer(0, 0x1000, flags);
    k.context(0x28C70, {(0x1Au << 2) | (1u << 8), 5}).reloc(kb);
    CHECK(k.gfx().ok() && k.ib[2] == ((0x1Au << 2) | (1u << 8)) && k.ib[3] == 5);
    Submission missing;
    missing.keep_tiling = true;
    missing.context(0x28C74, {0});
    CHECK(missing.gfx().reason == CsCheckReason::Relocation);
    // CB_COLOR9_ATTRIB (0x28E54 + 0x1C) and CB_COLOR3_FMASK / CMASK.
    Submission n;
    const uint32_t nb = n.buffer(0x200, 0x1000);
    n.context(0x28E54 + 0x1C, {0}).reloc(nb);
    n.context(0x28C84 + 3 * 0x3C, {1}).reloc(nb);
    n.context(0x28C7C + 3 * 0x3C, {1, 2}).reloc(nb);
    CHECK(n.gfx().ok() && n.ib[7] == 3 && n.ib[12] == 3 && n.ib[13] == 2);
  }
  // Chip generations.
  {
    Submission s;
    s.context(0x28BE0, {2});   // CAYMAN_PA_SC_AA_CONFIG
    CHECK(s.gfx().reason == CsCheckReason::Register);
    Submission c;
    c.chip = &cayman();
    c.context(0x28BE0, {2});
    CHECK(c.gfx().ok());
    for (uint32_t reg : {0x28804u, 0x2803Cu}) {
      Submission e;
      e.context(reg, {0});
      CHECK(e.gfx().reason == CsCheckReason::Register);
      Submission n;
      n.chip = &cayman();
      n.context(reg, {0});
      CHECK(n.gfx().ok());
    }
    Submission scatter;
    scatter.chip = &cayman();
    const uint32_t b = scatter.buffer(0x300, 0x100);
    scatter.context(0x28358, {1}).reloc(b);
    CHECK(scatter.gfx().ok() && scatter.ib[2] == 4);
    Submission export_eg;
    const uint32_t eb = export_eg.buffer(0x300, 0x100);
    export_eg.config(0x9010, {1}).reloc(eb);
    CHECK(export_eg.gfx().ok() && export_eg.ib[2] == 4);
    Submission export_cm;
    export_cm.chip = &cayman();
    const uint32_t cb = export_cm.buffer(0x300, 0x100);
    export_cm.config(0x9010, {1}).reloc(cb);
    CHECK(export_cm.gfx().reason == CsCheckReason::Register);
  }
}

// --- Section 4.
void packets() {
  // SET_PREDICATION.
  {
    Submission s;
    s.w({t3(0x20, 2), 0x1234, 0});
    CHECK(s.gfx().ok());
    Submission p;
    const uint32_t b = p.buffer(0x1'0000'0000ull + 0x100, 0x1000);
    p.w({t3(0x20, 2), 0x1238, (1u << 16) | 0xFF00}).reloc(b);
    CHECK(p.gfx().ok() && p.ib[1] == 0x1330 && p.ib[2] == ((1u << 16) | 0xFF00 | 1));
    Submission bad;
    bad.w({t3(0x20, 2), 0, 3u << 16});
    CHECK(bad.gfx().reason == CsCheckReason::Field);
    Submission count;
    count.w({t3(0x20, 3), 0, 0, 0});
    CHECK(count.gfx().reason == CsCheckReason::Count);
  }
  // Simple packets and counts.
  {
    Submission s;
    s.w({t3(0x28, 2), 0, 0, t3(0x2A, 1), 0, t3(0x2F, 1), 1, t3(0x12, 1), 0, t3(0x13, 1), 0, t3(0x42, 1), 0, t3(0x10, 3), 1, 2, 3});
    CHECK(s.gfx().ok());
    Submission bad;
    bad.w({t3(0x2A, 2), 0, 0});
    CHECK(bad.gfx().reason == CsCheckReason::Count);
    Submission dealloc;
    dealloc.w({t3(0x14, 1), 0});
    CHECK(dealloc.gfx().reason == CsCheckReason::Opcode);
    dealloc.chip = &cayman();
    CHECK(dealloc.gfx().ok());
    Submission unknown;
    unknown.w({t3(0x37, 2), 0, 0});   // WRITE_DATA is not on the relocation path
    CHECK(unknown.gfx().reason == CsCheckReason::Opcode);
    Submission type1;
    type1.w({0x40000000u});
    CHECK(type1.gfx().reason == CsCheckReason::Packet);
    Submission filler;
    filler.w({cs_check::kPacket2, cs_check::kPacket2});
    CHECK(filler.gfx().ok());
    Submission type0;
    type0.w({pm4::type0(0x28000, 1), 0});
    CHECK(type0.gfx().reason == CsCheckReason::Packet);
  }
  // INDEX_BASE, DRAW_INDEX, DRAW_INDEX_2.
  {
    Submission s;
    const uint32_t b = s.buffer(0xFF'FFFF'0000ull, 0x1000);
    s.w({t3(0x26, 2), 0x200, 0}).reloc(b);
    s.w({t3(0x2B, 4), 0x10, 0, 3, 0}).reloc(b);
    s.w({t3(0x27, 5), 64, 0x20, 0, 3, 0}).reloc(b);
    CHECK(s.gfx().ok());
    CHECK(s.ib[1] == 0xFFFF0200 && s.ib[2] == 0xFF);
    CHECK(s.ib[6] == 0xFFFF0010 && s.ib[7] == 0xFF);
    CHECK(s.ib[14] == 0xFFFF0020 && s.ib[15] == 0xFF);
    for (uint32_t op : {0x2Du, 0x30u, 0x29u, 0x35u, 0x15u}) {
      Submission c;
      c.w({t3(op, 9), 0, 0, 0, 0, 0, 0, 0, 0, 0});
      CHECK(c.gfx().reason == CsCheckReason::Count);
    }
    Submission immd;
    immd.w({t3(0x2E, 2), 0, 0});
    CHECK(immd.gfx().reason == CsCheckReason::Count);
    immd.ib = {t3(0x2E, 5), 3, 0, 1, 2, 3};
    CHECK(immd.gfx().ok());
  }
  // SET_BASE and indirect draws.
  {
    Submission s;
    s.w({t3(0x24, 2), 0, 0});
    CHECK(s.gfx().reason == CsCheckReason::Indirect);
    Submission ok;
    const uint32_t b = ok.buffer(0x1000, 0x40);
    ok.w({t3(0x11, 3), 1, 0x8, 0}).reloc(b);
    ok.w({t3(0x24, 2), 0x30, 0, t3(0x25, 2), 0x2C, 0});
    CHECK(ok.gfx().ok() && ok.ib[2] == 0x1008);
    ok.ib[7] = 0x31;
    CHECK(ok.gfx().reason == CsCheckReason::Indirect);
    Submission index;
    index.buffer(0, 0x40);
    index.w({t3(0x11, 3), 2, 0, 0}).reloc(0);
    CHECK(index.gfx().reason == CsCheckReason::Field);
    Submission over;
    over.buffer(0, 0x40);
    over.w({t3(0x11, 3), 1, 0, 0}).reloc(0).w({t3(0x25, 2), 0x2D, 0});
    CHECK(over.gfx().reason == CsCheckReason::Indirect);
  }
  // DISPATCH_INDIRECT: low 32 bits of offset + buffer.
  {
    Submission s;
    const uint32_t b = s.buffer(0x1'0000'1000ull, 0x100);
    s.w({t3(0x16, 2), 0x20, 1}).reloc(b);
    CHECK(s.gfx().ok() && s.ib[1] == 0x1020);
    s.ib.resize(3);
    CHECK(s.gfx().reason == CsCheckReason::Relocation);
  }
  // WAIT_REG_MEM.
  {
    Submission s;
    const uint32_t b = s.buffer(0x500, 0x100);
    s.w({t3(0x3C, 6), 0x13, 0x13, 0, 1, 1, 10}).reloc(b);
    CHECK(s.gfx().ok() && s.ib[2] == 0x510);
    Submission pfp;
    pfp.w({t3(0x3C, 6), 0x103, 0x1000, 0, 1, 1, 10});
    CHECK(pfp.gfx().reason == CsCheckReason::Field);
    Submission me;
    me.w({t3(0x3C, 6), 0x003, 0x1, 0, 1, 1, 10});   // an ME register poll is not checked against the list
    CHECK(me.gfx().ok());
  }
  // CP_DMA.
  {
    Submission s;
    const uint32_t src = s.buffer(0x10000, 0x100), dst = s.buffer(0x20000, 0x100);
    s.w({t3(0x41, 5), 0x10, 0, 0x20, 0, 0x81}).reloc(src).reloc(dst);   // memory to memory, 0x81 bytes
    CHECK(s.gfx().ok() && s.ib[1] == 0x10010 && s.ib[3] == 0x20020);
    s.ib[5] = 0xF1;   // 0x20 + 0xF1 past the 0x100-byte destination
    CHECK(s.gfx().reason == CsCheckReason::Bounds);
    Submission data;   // data source, GDS destination, multiple of 4
    data.w({t3(0x41, 5), 0, 2u << 29 | 1u << 20, 0, 0, pm4::cp_dma::kDas | 8});
    CHECK(data.gfx().ok());
    data.ib[5] = pm4::cp_dma::kDas | 6;
    CHECK(data.gfx().reason == CsCheckReason::Field);
    Submission gds;   // SAS with select 0
    gds.w({t3(0x41, 5), 0, 0, 0, 0, pm4::cp_dma::kSas | pm4::cp_dma::kDas | 8});
    CHECK(gds.gfx().reason == CsCheckReason::Field);
    Submission saic;
    saic.w({t3(0x41, 5), 0, 2u << 29, 0, 0, pm4::cp_dma::kSaic | 8});
    CHECK(saic.gfx().reason == CsCheckReason::Field);
    Submission src_gds_no_sas;
    src_gds_no_sas.w({t3(0x41, 5), 0, 1u << 29, 0, 0, 8});
    CHECK(src_gds_no_sas.gfx().reason == CsCheckReason::Field);
    Submission dst_reg;
    dst_reg.w({t3(0x41, 5), 0, (2u << 29) | (1u << 20), 0, 0, 8});
    CHECK(dst_reg.gfx().reason == CsCheckReason::Field);
    Submission daic;
    daic.w({t3(0x41, 5), 0, 2u << 29, 0, 0, pm4::cp_dma::kDaic | 8});
    CHECK(daic.gfx().reason == CsCheckReason::Field);
    Submission count;
    count.w({t3(0x41, 4), 0, 0, 0, 0});
    CHECK(count.gfx().reason == CsCheckReason::Count);
  }
  // SURFACE_SYNC.
  {
    Submission s;
    s.w({t3(0x43, 4), 0x1800000, 0xFFFFFFFF, 0, 10});
    CHECK(s.gfx().ok());
    Submission r;
    const uint32_t b = r.buffer(0x100000, 0x1000);
    r.w({t3(0x43, 4), 0x1800000, 0x10, 0x2, 10}).reloc(b);
    CHECK(r.gfx().ok() && r.ib[3] == 0x1002);
  }
  // EVENT_WRITE / _EOP / _EOS.
  {
    Submission s;
    const uint32_t b = s.buffer(0x2'0000'0000ull, 0x100);
    s.w({t3(0x46, 1), 0x16});
    s.w({t3(0x46, 3), 0x16, 0x0F, 0}).reloc(b);
    s.w({t3(0x47, 5), 0x14, 0x13, 0x20000000, 1, 0}).reloc(b);
    s.w({t3(0x48, 4), 0x14, 0x23, 0, 1}).reloc(b);
    CHECK(s.gfx().ok());
    CHECK(s.ib[4] == 0x08 && s.ib[5] == 2);
    CHECK(s.ib[10] == 0x10 && s.ib[11] == (0x20000000u | 2));
    CHECK(s.ib[18] == 0x20 && s.ib[19] == 2);
    Submission bad;
    bad.w({t3(0x46, 2), 0, 0});
    CHECK(bad.gfx().reason == CsCheckReason::Count);
  }
  // SET_* ranges.
  {
    Submission s;
    s.w({t3(0x68, 2), (0xAC00 - 0x8000) >> 2, 0});
    CHECK(s.gfx().reason == CsCheckReason::RegisterRange);
    Submission end;
    end.w({t3(0x68, 3), (0xABFC - 0x8000) >> 2, 0, 0});
    CHECK(end.gfx().reason == CsCheckReason::RegisterRange);
    Submission ctx;
    ctx.w({t3(0x69, 2), (0x29000 - 0x28000) >> 2, 0});
    CHECK(ctx.gfx().reason == CsCheckReason::RegisterRange);
    Submission wrap;
    wrap.w({t3(0x69, 2), 0xFFFFFFFF, 0});
    CHECK(wrap.gfx().reason == CsCheckReason::RegisterRange);
    Submission b;
    b.w({t3(0x6B, 2), 5, 0});
    CHECK(b.gfx().ok());
    b.ib[1] = 6;
    CHECK(b.gfx().reason == CsCheckReason::RegisterRange);
    Submission loop;
    loop.w({t3(0x6C, 3), (0x3A4F8 - 0x3A200) >> 2, 0, 0});
    CHECK(loop.gfx().ok());
    loop.ib[1] += 1;
    CHECK(loop.gfx().reason == CsCheckReason::RegisterRange);
    Submission ctl;
    ctl.w({t3(0x6F, 2), (0x3FF08 - 0x3CFF0) >> 2, 0});
    CHECK(ctl.gfx().ok());
    ctl.ib[1] += 1;
    CHECK(ctl.gfx().reason == CsCheckReason::RegisterRange);
    Submission sampler;
    sampler.w({t3(0x6E, 4), 0, 1, 2, 3});
    CHECK(sampler.gfx().ok());
    sampler.ib = {t3(0x6E, 3), 0, 1, 2};
    CHECK(sampler.gfx().reason == CsCheckReason::Count);
    sampler.ib = {t3(0x6E, 4), (0x3C600 - 0x3C000) >> 2, 1, 2, 3};
    CHECK(sampler.gfx().reason == CsCheckReason::RegisterRange);
    Submission alu;
    alu.w({t3(0x6A, 4), 0xFFFF, 1, 2, 3});
    CHECK(alu.gfx().ok());
  }
  // STRMOUT_BUFFER_UPDATE, MEM_WRITE, COND_EXEC.
  {
    Submission s;
    const uint32_t b = s.buffer(0x1000, 0x10);
    s.w({t3(0x34, 5), 1 | (2u << 1), 0xC, 0, 0x4, 0}).reloc(b).reloc(b);
    CHECK(s.gfx().ok() && s.ib[2] == 0x100C && s.ib[4] == 0x1004);
    s.ib[2] = 0xD;   // + 4 past the end once aligned? 0xC + 4 = 0x10 fits; use 0x10
    s.ib[2] = 0x10;
    CHECK(s.gfx().reason == CsCheckReason::Bounds);
    Submission m;
    const uint32_t mb = m.buffer(0x2000, 0x10);
    m.w({t3(0x3D, 4), 0xF, 1u << 18, 1, 0}).reloc(mb);
    CHECK(m.gfx().ok() && m.ib[1] == 0x2008 && m.ib[2] == (1u << 18));
    m.ib[1] = 0x10;
    CHECK(m.gfx().reason == CsCheckReason::Bounds);
    Submission c;
    const uint32_t cb = c.buffer(0x3000, 0x8);
    c.w({t3(0x22, 3), 0x0, 0, 4}).reloc(cb);
    CHECK(c.gfx().ok() && c.ib[1] == 0x3000);
    c.ib[1] = 0x8;
    CHECK(c.gfx().reason == CsCheckReason::Bounds);
  }
  // COPY_DW.
  {
    Submission s;
    const uint32_t b = s.buffer(0x4000, 0x10);
    s.w({t3(0x3B, 5), 3, 0x4, 0, 0x8, 0}).reloc(b).reloc(b);
    CHECK(s.gfx().ok() && s.ib[2] == 0x4004 && s.ib[4] == 0x4008);
    Submission reg;
    reg.w({t3(0x3B, 5), 0, 0x28C78 >> 2, 0, 0x28C78 >> 2, 0});
    CHECK(reg.gfx().ok());
    reg.ib[4] = 0x28C60 >> 2;
    CsCheckResult r = reg.gfx();
    CHECK(r.reason == CsCheckReason::Register && r.reg == 0x28C60);
    reg.ib[2] = 0x8000 >> 2;
    CHECK(reg.gfx().reg == 0x8000);
  }
  // SET_APPEND_CNT.
  {
    const uint32_t first = (0x2872C - 0x28000) >> 2;
    Submission s;
    const uint32_t b = s.buffer(0x5000, 0x10);
    s.w({t3(0x75, 3), (first + 11) << 16 | 3, 0x6, 0}).reloc(b);
    CHECK(s.gfx().ok() && s.ib[2] == (0x5004u | 2));
    s.ib[1] = (first + 12) << 16 | 3;
    CHECK(s.gfx().reason == CsCheckReason::Field);
    s.ib[1] = first << 16 | 2;
    CHECK(s.gfx().reason == CsCheckReason::Field);
    s.ib[1] = (first - 1) << 16 | 3;
    CHECK(s.gfx().reason == CsCheckReason::Field);
  }
  // COND_WRITE: memory poll (dwords 2/3) and memory write (dwords 6/7), or safe registers.
  {
    Submission s;
    const uint32_t b = s.buffer(0x6000, 0x20);
    s.w({t3(0x45, 8), 0x113, 0x4, 0, 1, 1, 0x10, 0, 5}).reloc(b).reloc(b);
    CHECK(s.gfx().ok() && s.ib[2] == 0x6004 && s.ib[6] == 0x6010);
    Submission r;
    r.w({t3(0x45, 8), 0x003, 0x28C78 >> 2, 0, 1, 1, 0x28C78 >> 2, 0, 5});
    CHECK(r.gfx().ok());
    r.ib[6] = 0x28C60 >> 2;
    CHECK(r.gfx().reason == CsCheckReason::Register);
    Submission over;
    const uint32_t ob = over.buffer(0x6000, 0x20);
    over.w({t3(0x45, 8), 0x113, 0x4, 0, 1, 1, 0x1C, 0, 5}).reloc(ob).reloc(ob);
    CHECK(over.gfx().reason == CsCheckReason::Bounds);
  }
}

// A colour target 0 of 64 x 64 four-byte pixels in mode `mode`, with tiling flags kept.
Submission colour_target(uint32_t mode, uint64_t size) {
  Submission s;
  s.keep_tiling = true;
  const uint32_t b = s.buffer(0x100000, size);
  s.context(0x28C60, {0, 7, 63, 0, (0x1Au << 2) | (mode << 8), 0}).reloc(b).reloc(b);
  s.context(0x28238, {0xF});
  s.draw();
  return s;
}

void draw_colour() {
  {
    Submission s = colour_target(1, 64 * 64 * 4);
    CHECK(s.gfx().ok());
    Submission small = colour_target(1, 64 * 64 * 4 - 1);
    CsCheckResult r = small.gfx();
    CHECK(r.reason == CsCheckReason::Bounds && r.word == small.ib.size() - 3);
  }
  // Target disabled in CB_TARGET_MASK, or SX_MISC kills all primitives: nothing is checked.
  {
    Submission s = colour_target(1, 16);
    s.ib[s.ib.size() - 4] = 0xF0;
    CHECK(s.gfx().ok());
    Submission k = colour_target(1, 16);
    k.ib.insert(k.ib.end() - 3, {t3(0x69, 2), (0x28350 - 0x28000) >> 2, 1});
    CHECK(k.gfx().ok());
  }
  // Old user space: a linear target 1-7 rows short of the slice it programmed is accepted with a rewritten slice size.
  {
    Submission s = colour_target(0, 64 * 57 * 4);
    CHECK(s.gfx().ok());
    CHECK(s.ib[4] == 56);
    Submission far = colour_target(0, 64 * 56 * 4);
    CHECK(far.gfx().reason == CsCheckReason::Bounds);
    Submission aligned = colour_target(1, 64 * 60 * 4);   // only for linear general
    CHECK(aligned.gfx().reason == CsCheckReason::Bounds);
  }
  // Misaligned base for linear aligned (group 256): offset 1 (256 bytes) is aligned; a 2D target needs the macro tile.
  {
    Submission s = colour_target(1, 64 * 64 * 4 + 256);
    s.ib[2] = 1;
    CHECK(s.gfx().ok());
    Submission t;
    t.keep_tiling = true;
    const uint32_t b = t.buffer(0, 1 << 20);
    // 2D, 8 banks (code 2), split 4096: palign 64, halign 64, macro tile 64 x 64 x 4 = 16 KiB.
    const uint32_t attrib = (6u << 5) | (2u << 10);
    t.context(0x28C60, {1, 7, 63, 0, (0x1Au << 2) | (4u << 8), attrib}).reloc(b).reloc(b);
    t.draw();
    CHECK(t.gfx().reason == CsCheckReason::Alignment);
    t.ib[2] = 64;
    CHECK(t.gfx().ok());
  }
  // A format that is not a colour format, a target without buffer, a bad surface, slices.
  {
    Submission s = colour_target(1, 1 << 20);
    s.ib[6] = (0x2Cu << 2) | (1u << 8);   // 8_8_8 is a texture format only
    CsCheckResult r = s.gfx();
    CHECK(r.reason == CsCheckReason::ColourBuffer && r.surface == CsSurfaceError::Format);
    Submission p = colour_target(1, 1 << 20);
    p.ib[3] = 11;   // 96 blocks: not a multiple of 64
    r = p.gfx();
    CHECK(r.reason == CsCheckReason::ColourBuffer && r.surface == CsSurfaceError::Pitch);
    Submission none;
    none.keep_tiling = true;
    none.context(0x28C70, {(0x1Au << 2)}).draw();
    CHECK(none.gfx().reason == CsCheckReason::ColourBuffer);
    Submission slices = colour_target(1, 64 * 64 * 4 * 3);
    slices.ib[5] = 2u << 13;   // SLICE_MAX 2: three slices
    CHECK(slices.gfx().ok());
    slices.ib[5] = 3u << 13;
    CHECK(slices.gfx().reason == CsCheckReason::Bounds);
  }
  // The sample count from PA_SC_AA_CONFIG goes into the linear size.
  {
    Submission s = colour_target(1, 64 * 64 * 4 * 2);
    s.ib.insert(s.ib.end() - 3, {t3(0x69, 2), (0x28C04 - 0x28000) >> 2, 1});
    CHECK(s.gfx().ok());
    s.ib[s.ib.size() - 4] = 2;
    CHECK(s.gfx().reason == CsCheckReason::Bounds);
  }
}

// Depth 64 x 64, Z24, 1D, read and write bases; stencil and HTILE when asked.
Submission depth(uint64_t size, uint32_t z_info_extra, uint32_t control, uint64_t htile_size, uint32_t s_info) {
  Submission s;
  s.keep_tiling = true;
  const uint32_t b = s.buffer(0x200000, size);
  s.context(0x28040, {2u | (2u << 4) | z_info_extra, s_info});
  s.context(0x28048, {0, 0, 0, 0}).reloc(b).reloc(b).reloc(b).reloc(b);
  s.context(0x28058, {7u | (7u << 11)});
  s.context(0x28008, {0});
  s.context(0x28800, {control});
  if (htile_size != 0) {
    const uint32_t h = s.buffer(0x300000, htile_size);
    s.context(0x28014, {0}).reloc(h);
  }
  s.draw();
  return s;
}

void draw_depth() {
  CHECK(depth(64 * 64 * 4, 0, 2, 0, 0).gfx().ok());
  CHECK(depth(64 * 64 * 4 - 1, 0, 2, 0, 0).gfx().reason == CsCheckReason::Bounds);
  CHECK(depth(16, 0, 0, 0, 0).gfx().ok());   // Z disabled
  // Z16: 2-byte elements; 1D pitch alignment max(8, 256 / 16) = 16.
  CHECK(depth(64 * 64 * 2, 0, 2, 0, 0).gfx().reason == CsCheckReason::Bounds);
  {
    Submission z16 = depth(64 * 64 * 2, 0, 2, 0, 0);
    z16.ib[2] = 1u | (2u << 4);
    CHECK(z16.gfx().ok());
  }
  // Missing write base.
  {
    Submission s;
    s.keep_tiling = true;
    const uint32_t b = s.buffer(0, 1 << 20);
    s.context(0x28040, {2u | (2u << 4)}).context(0x28048, {0}).reloc(b).context(0x28058, {7u | (7u << 11)});
    s.context(0x28800, {2}).draw();
    CHECK(s.gfx().reason == CsCheckReason::Depth);
  }
  // Misaligned base (group 256 = 1 unit: always aligned in 1D); use 2D with an 8-bank 64 x 64 macro tile.
  {
    Submission s = depth(1 << 20, 0, 2, 0, 0);
    s.ib[2] = 2u | (4u << 4) | (6u << 8) | (2u << 12);
    CHECK(s.gfx().ok());
    s.ib[6] = 1;   // DB_Z_READ_BASE value
    CHECK(s.gfx().reason == CsCheckReason::Alignment);
  }
  // Stencil: COLOR_8 1D (pitch alignment 32), 64 x 64 bytes.
  CHECK(depth(64 * 64 * 4, 0, 3, 0, 1).gfx().ok());
  {
    Submission s = depth(64 * 64 * 4, 0, 1, 0, 1);   // stencil only, depth disabled
    CHECK(s.gfx().ok());
    Submission small = depth(64 * 64 - 1, 0, 1, 0, 1);
    CHECK(small.gfx().reason == CsCheckReason::Bounds);
    // A pitch of 24 blocks fails COLOR_8 (alignment 32) and passes COLOR_8_8_8_8 (alignment 8).
    Submission retry = depth(1 << 20, 0, 1, 0, 1);
    retry.ib[20] = 2u | (7u << 11);   // DB_DEPTH_SIZE: 24 x 64
    CHECK(retry.gfx().ok());
  }
  // HTILE: 8 pipes, tiled depth: 512 x 512 pixels -> 64 x 64 x 4 = 16 KiB, a multiple of 8 x 2 KiB.
  CHECK(depth(64 * 64 * 4, 1u << 29, 2, 16384, 0).gfx().ok());
  CHECK(depth(64 * 64 * 4, 1u << 29, 2, 16383, 0).gfx().reason == CsCheckReason::Htile);
  CHECK(depth(64 * 64 * 4, 1u << 29, 2, 0, 0).gfx().reason == CsCheckReason::Htile);
  {
    // Linear HTILE: 128 x 64 pixels -> 16 x 8 x 4 = 512 bytes, rounded to 16 KiB.
    Submission s = depth(64 * 64 * 4, 1u << 29, 2, 16384, 0);
    s.ib.insert(s.ib.end() - 3, {t3(0x69, 2), (0x28ABC - 0x28000) >> 2, 4});
    CHECK(s.gfx().ok());
    Submission t = depth(64 * 64 * 4, 1u << 29, 2, 16383, 0);
    t.ib.insert(t.ib.end() - 3, {t3(0x69, 2), (0x28ABC - 0x28000) >> 2, 4});
    CHECK(t.gfx().reason == CsCheckReason::Htile);
  }
}

void draw_streamout() {
  auto make = [](uint64_t size, bool base) {
    Submission s;
    const uint32_t b = s.buffer(0x400000, size);
    s.context(0x28B94, {1, 1});
    s.context(0x28AD0, {256});
    if (base) s.context(0x28AD8, {1}).reloc(b);
    s.draw();
    return s;
  };
  {
    Submission s = make(256 * 4 + 256, true);
    CHECK(s.gfx().ok() && s.ib[s.ib.size() - 3 - 2 - 1] == 1 + 0x4000);
  }
  CHECK(make(256 * 4 + 255, true).gfx().reason == CsCheckReason::StreamOut);
  CHECK(make(256 * 4, false).gfx().reason == CsCheckReason::StreamOut);
  {
    Submission s = make(1, false);
    s.ib[2] = 0;   // no stream enabled
    CHECK(s.gfx().ok());
  }
  {
    // Stream 1 names buffer 0 (nibble 1).
    Submission s = make(1, false);
    s.ib[2] = 2;
    s.ib[3] = 0x10;
    CHECK(s.gfx().reason == CsCheckReason::StreamOut);
  }
}

// A 2D 64 x 64 8_8_8_8 texture, linear aligned, `levels` mip levels.
Submission texture(uint64_t size, uint64_t mip_size, uint32_t levels, uint32_t dim = 1) {
  Submission s;
  s.keep_tiling = true;
  const uint32_t t = s.buffer(0x500000, size), m = s.buffer(0x600000, mip_size);
  s.w({t3(0x6D, 9), 0, dim | (7u << 6) | (63u << 18), 63u | (1u << 28), 0, 0, 0, levels, 0, 0x1Au | (2u << 30)});
  s.reloc(t).reloc(m);
  return s;
}

void resources() {
  {
    Submission s = texture(64 * 64 * 4, 0x100, 0);
    CHECK(s.gfx().ok() && s.ib[4] == 0x5000 && s.ib[5] == 0x6000);
    CHECK(texture(64 * 64 * 4 - 1, 0x100, 0).gfx().reason == CsCheckReason::Bounds);
    // Levels 1 and 2: 32 x 32 and 16 x 16, pitch aligned to 64 -> 8 KiB + 4 KiB.
    CHECK(texture(64 * 64 * 4, 12288, 2).gfx().ok());
    CHECK(texture(64 * 64 * 4, 12287, 2).gfx().reason == CsCheckReason::Bounds);
    // A mip-map relocation is always needed outside MSAA.
    Submission no_mip = texture(1 << 20, 1 << 20, 0);
    no_mip.ib.resize(no_mip.ib.size() - 2);
    CHECK(no_mip.gfx().reason == CsCheckReason::Relocation);
    // Array slices: LAST_ARRAY 1 -> two layers.
    Submission arr = texture(64 * 64 * 4 * 2, 0x100, 1u << 17, 5);
    CHECK(arr.gfx().ok());
    Submission arr_small = texture(64 * 64 * 4 * 2 - 1, 0x100, 1u << 17, 5);
    CHECK(arr_small.gfx().reason == CsCheckReason::Bounds);
    // 3D uses the depth: TEX_DEPTH 3 -> 4 layers.
    Submission d3 = texture(64 * 64 * 4 * 4, 0x100, 0, 2);
    d3.ib[3] |= 3u << 14;
    CHECK(d3.gfx().ok());
    d3.ib[3] = 63u | (1u << 28) | (4u << 14);
    CHECK(d3.gfx().reason == CsCheckReason::Bounds);
  }
  // MSAA without FMASK: mip address 0 and no relocation; LAST_LEVEL is log2 samples.
  {
    Submission s;
    s.keep_tiling = true;
    const uint32_t t = s.buffer(0x500000, 64 * 64 * 4 * 4);
    s.w({t3(0x6D, 9), 0, 6u | (7u << 6) | (63u << 18), 63u | (1u << 28), 0, 0, 0, 2, 0, 0x1Au | (2u << 30)});
    s.reloc(t);
    CHECK(s.gfx().ok() && s.ib[5] == 0);
    Submission small;
    small.keep_tiling = true;
    const uint32_t st = small.buffer(0x500000, 64 * 64 * 4 * 4 - 1);
    small.w({t3(0x6D, 9), 0, 6u | (7u << 6) | (63u << 18), 63u | (1u << 28), 0, 0, 0, 2, 0, 0x1Au | (2u << 30)});
    small.reloc(st);
    CHECK(small.gfx().reason == CsCheckReason::Bounds);
  }
  // Bad dimension, unknown format, misaligned base, bad type.
  {
    Submission dim = texture(1 << 20, 1 << 20, 0);
    dim.ib[2] = (dim.ib[2] & ~7u) | 7u;   // 2D array MSAA is valid; check an alignment error with mip base 1 is skipped for MSAA
    CHECK(dim.gfx().ok());
    Submission fmt = texture(1 << 20, 1 << 20, 0);
    fmt.ib[9] = 0x21u | (2u << 30);
    CsCheckResult r = fmt.gfx();
    CHECK(r.reason == CsCheckReason::Texture && r.surface == CsSurfaceError::Format);
    Submission base = texture(1 << 20, 1 << 20, 0);
    base.ib[3] = 63u | (2u << 28);   // 1D tiled; base alignment 256 = one unit: always aligned. Use mip base check in 2D below.
    CHECK(base.gfx().ok());
    Submission type = texture(1 << 20, 1 << 20, 0);
    type.ib[9] = 0x1Au | (1u << 30);
    CHECK(type.gfx().reason == CsCheckReason::Resource);
    Submission count;
    count.w({t3(0x6D, 8), 0, 0, 0, 0, 0, 0, 0, 0});
    CHECK(count.gfx().reason == CsCheckReason::Count);
    Submission range;
    range.w({t3(0x6D, 9), (0x38000 - 0x30000) >> 2, 0, 0, 0, 0, 0, 0, 0, 2u << 30});
    CHECK(range.gfx().reason == CsCheckReason::RegisterRange);
  }
  // Tiling flags of the texture buffer: array mode, split and bank fields patched.
  {
    Submission s;
    const uint32_t flags = 0x2;   // 1D
    const uint32_t t = s.buffer(0x500000, 1 << 20, flags), m = s.buffer(0x600000, 1 << 20);
    s.w({t3(0x6D, 9), 0, 1u | (7u << 6) | (63u << 18), 63u | (1u << 28), 0, 0, 0, 0, 0, 0x1Au | (2u << 30)});
    s.reloc(t).reloc(m);
    CHECK(s.gfx().ok() && (s.ib[3] >> 28) == 2);
    Submission two;
    const uint32_t f2 = 0x1 | (1u << 8) | (1u << 12) | (1u << 16) | (6u << 24);
    const uint32_t t2 = two.buffer(0x500000, 1 << 20, f2), m2 = two.buffer(0x600000, 1 << 20);
    two.w({t3(0x6D, 9), 0, 1u | (7u << 6) | (63u << 18), 63u, 0, 0, 0, 0, 0, 0x1Au | (2u << 30)});
    two.reloc(t2).reloc(m2);
    CHECK(two.gfx().ok());
    CHECK((two.ib[3] >> 28) == 4 && (two.ib[8] >> 29) == 6 && ((two.ib[9] >> 16) & 3) == 2);
  }
  // Buffer resource: relocated 40-bit address, size clamped to the buffer.
  {
    Submission s;
    const uint32_t b = s.buffer(0x1'2345'6700ull, 0x200);
    s.w({t3(0x6D, 9), 8, 0x100, 0x1FF, (16u << 8), 0, 0, 0, 0, 3u << 30}).reloc(b);
    CHECK(s.gfx().ok());
    CHECK(s.ib[2] == 0x23456800 && s.ib[3] == 0xFF && s.ib[4] == ((16u << 8) | 1));
    s.ib[2] = 0x100;
    s.ib[3] = 0x50;
    s.ib[4] = 0;
    CHECK(s.gfx().ok() && s.ib[3] == 0x50);
    s.ib[2] = 0x200;
    s.ib[4] = 0;
    CHECK(s.gfx().reason == CsCheckReason::Bounds);
  }
}

void vline() {
  Crtcs crtcs;
  auto make = [&](uint32_t object) {
    Submission s;
    s.crtcs = &crtcs;
    s.w({pm4::type0(0x6B08, 1), 0x00100200, t3(0x3C, 6), 0x3, 0x6BB8 >> 2, 0, 0x1000, 0x1000, 10, t3(0x10, 1), object});
    return s;
  };
  {
    Submission s = make(40);
    CHECK(s.gfx().ok());
    CHECK((s.ib[0] & 0xFFFF) == ((0x6B08 + 0xC00) >> 2) && (s.ib[0] >> 16) == 0);
    CHECK(s.ib[4] == (0x6BB8 + 0xC00) >> 2 && s.ib[1] == 0x00100200);
  }
  {
    Submission s = make(41);
    CHECK(s.gfx().ok());
    for (uint32_t i = 2; i <= 8; ++i) CHECK(s.ib[i] == cs_check::kPacket2);
    CHECK((s.ib[0] & 0xFFFF) == 0x6B08 >> 2);
  }
  {
    Submission s = make(42);
    CsCheckResult r = s.gfx();
    CHECK(r.error == CsError::NotFound && r.reason == CsCheckReason::Crtc);
    Submission none = make(40);
    none.crtcs = nullptr;
    CHECK(none.gfx().error == CsError::NotFound);
  }
  // Each part of the form.
  for (uint32_t k = 0; k < 6; ++k) {
    Submission s = make(40);
    switch (k) {
      case 0: s.ib[3] |= 0x10; break;            // memory poll
      case 1: s.ib[3] |= 0x100; break;           // PFP
      case 2: s.ib[3] = 0x2; break;              // function not "equal"
      case 3: s.ib[4] = 0x6BBC >> 2; break;      // other register
      case 4: s.ib[7] = 0x800; break;            // other mask
      case 5: s.ib[9] = t3(0x3C, 1); break;      // no NOP
    }
    CHECK(s.gfx().reason == CsCheckReason::Vline);
  }
  {
    Submission s = make(40);
    s.ib[0] = pm4::type0(0x6B08, 2);   // two registers
    s.ib.insert(s.ib.begin() + 2, 0);
    CHECK(s.gfx().reason == CsCheckReason::Packet);
    Submission t = make(40);
    t.ib.resize(9);
    CHECK(t.gfx().reason == CsCheckReason::Vline);
  }
}

void dma_rules() {
  using dma::header;
  {
    Submission s;
    const uint32_t b = s.buffer(0x1'0000'1000ull, 0x18);
    s.w({header(2, 0, 2), 0x10, 0xAB00, 1, 2});
    CHECK(s.dma().ok() && s.ib[1] == 0x1010 && s.ib[2] == 0xAB01);
    s.ib = {header(2, 0, 2), 0x14, 0, 1, 2};
    CHECK(s.dma().reason == CsCheckReason::Bounds);
    (void)b;
    Submission t;
    t.buffer(0x100000, 0x200);
    t.w({header(2, 0x08, 2), 0x1, 0, 0, 0, 0, 0, 1, 2});
    CHECK(t.dma().ok() && t.ib[1] == 0x1001);
    t.ib[1] = 0x2;
    CHECK(t.dma().reason == CsCheckReason::Bounds);
  }
  // L2L dword: source relocation first.
  {
    Submission s;
    s.buffer(0x10000, 0x100);   // source
    s.buffer(0x20000, 0x100);   // destination
    s.w({header(3, 0x00, 4), 0x40, 0x80, 0, 0});
    CHECK(s.dma().ok() && s.ib[1] == 0x20040 && s.ib[2] == 0x10080);
    s.ib = {header(3, 0x00, 0x30), 0x40, 0x80, 0, 0};
    CHECK(s.dma().reason == CsCheckReason::Bounds);
    Submission one;
    one.buffer(0, 0x100);
    one.w({header(3, 0x00, 4), 0, 0, 0, 0});
    CHECK(one.dma().reason == CsCheckReason::Relocation);
  }
  // L2T / T2L by the detile bit.
  {
    Submission s;
    s.buffer(0x10000, 0x1000);   // source (linear)
    s.buffer(0x20000, 0x1000);   // destination (tiled)
    s.w({header(3, 0x08, 4), 0x1, 0, 0, 0, 0, 0, 0x10, 0});
    CHECK(s.dma().ok() && s.ib[1] == 0x201 && s.ib[7] == 0x10010);
    Submission d;
    d.buffer(0x10000, 0x1000);   // source (tiled)
    d.buffer(0x20000, 0x1000);   // destination (linear)
    d.w({header(3, 0x08, 4), 0x1, 1u << 31, 0, 0, 0, 0, 0x10, 0});
    CHECK(d.dma().ok() && d.ib[1] == 0x101 && d.ib[7] == 0x20010);
  }
  // Broadcast: source, destination 1, destination 2.
  {
    Submission s;
    s.buffer(0x10000, 0x100);
    s.buffer(0x20000, 0x100);
    s.buffer(0x30000, 0x100);
    s.w({header(3, 0x44, 4), 0x4, 0x8, 0xC, 0, 0, 0});
    CHECK(s.dma().ok() && s.ib[1] == 0x20004 && s.ib[2] == 0x30008 && s.ib[3] == 0x1000C);
  }
  // Frame to field and the broadcast tiled forms: bit 31 of dword 2 must be clear.
  for (uint32_t sub : {0x48u, 0x4Bu, 0x4Fu}) {
    Submission s;
    s.buffer(0x10000, 0x1000);
    s.buffer(0x20000, 0x1000);
    s.buffer(0x30000, 0x1000);
    s.w({header(3, sub, 4), 0x1, 0x2, 0, 0, 0, 0, 0, 0x10, 0});
    CHECK(s.dma().ok() && s.ib[1] == 0x201 && s.ib[2] == 0x302 && s.ib[8] == 0x10010);
    s.ib[2] |= 1u << 31;
    CHECK(s.dma().reason == CsCheckReason::DmaPacket);
  }
  // Cayman-only forms.
  for (uint32_t sub : {0x41u, 0x49u, 0x4Du}) {
    const uint32_t words = sub == 0x41 ? 9 : sub == 0x49 ? 12 : 13;
    Submission s;
    s.buffer(0x10000, 0x100);
    s.buffer(0x20000, 0x100);
    s.ib.assign(words, 0);
    s.ib[0] = header(3, sub, 1);
    CHECK(s.dma().reason == CsCheckReason::DmaPacket);
    s.chip = &cayman();
    CHECK(s.dma().ok());
    s.ib[1] = 0x100;   // the start of the first side outside its buffer
    if (sub == 0x41) CHECK(s.dma().reason == CsCheckReason::Bounds);
  }
  // CONSTANT_FILL.
  {
    Submission s;
    s.buffer(0x2'0000'0000ull, 0x10);
    s.w({header(0xD, 0, 4), 0x0, 0xDEAD, 0x1234});
    CHECK(s.dma().ok() && s.ib[1] == 0 && s.ib[3] == (0x1234u | (2u << 16)));
    s.ib = {header(0xD, 0, 5), 0x0, 0xDEAD, 0};
    CHECK(s.dma().reason == CsCheckReason::Bounds);
  }
  // NOP, unknown commands, truncation.
  {
    Submission s;
    s.w({dma::kNop, dma::kNop});
    CHECK(s.dma().ok());
    s.ib = {header(0x9, 0, 1), 0, 0};
    CHECK(s.dma().reason == CsCheckReason::DmaPacket);
    s.ib = {header(3, 0x00, 1), 0, 0};
    CHECK(s.dma().reason == CsCheckReason::Truncated);
  }
}

// A valid stream covering most rules, cut at every length and flipped at random.
Submission everything() {
  Crtcs* crtcs = nullptr;
  (void)crtcs;
  Submission s = depth(64 * 64 * 4, 0, 3, 0, 1);
  s.ib.pop_back(); s.ib.pop_back(); s.ib.pop_back();
  const uint32_t b = s.buffer(0x100000, 1 << 20);
  s.context(0x28C60, {0, 7, 63, 0, (0x1Au << 2) | (1u << 8), 0}).reloc(b).reloc(b);
  s.w({t3(0x6D, 9), 0, 1u | (7u << 6) | (63u << 18), 63u | (1u << 28), 0, 0, 0, 0, 0, 0x1Au | (2u << 30)}).reloc(b).reloc(b);
  s.w({t3(0x6D, 9), 8, 0x100, 0x1FF, 0, 0, 0, 0, 0, 3u << 30}).reloc(b);
  s.w({t3(0x11, 3), 1, 0, 0}).reloc(b).w({t3(0x24, 2), 0, 0});
  s.w({t3(0x41, 5), 0x10, 0, 0x20, 0, 0x80}).reloc(b).reloc(b);
  s.w({t3(0x45, 8), 0x113, 0x4, 0, 1, 1, 0x10, 0, 5}).reloc(b).reloc(b);
  s.w({t3(0x3B, 5), 3, 0x4, 0, 0x8, 0}).reloc(b).reloc(b);
  s.w({t3(0x47, 5), 0x14, 0x10, 0, 1, 0}).reloc(b);
  s.draw();
  return s;
}

void fuzz() {
  Submission valid = everything();
  CHECK(valid.gfx().ok());
  const Words original = valid.ib;
  Crtcs crtcs;
  uint32_t refused = 0;
  for (size_t cut = 0; cut < original.size(); ++cut) {
    Submission s = valid;
    s.ib.assign(original.begin(), original.begin() + static_cast<long>(cut));
    (void)s.gfx();
    (void)s.dma();
  }
  std::mt19937 rng(4321);
  for (int round = 0; round < 20000; ++round) {
    Submission s = valid;
    s.ib = original;
    s.crtcs = &crtcs;
    s.keep_tiling = (round & 1) != 0;
    s.chip = (round & 2) != 0 ? &cayman() : &cypress();
    const int flips = 1 + static_cast<int>(rng() % 3);
    for (int f = 0; f < flips; ++f) s.ib[rng() % s.ib.size()] ^= 1u << (rng() % 32);
    s.ib.resize(rng() % (s.ib.size() + 1));
    refused += !s.gfx().ok();
    s.ib = original;
    for (int f = 0; f < flips; ++f) s.ib[rng() % s.ib.size()] ^= 1u << (rng() % 32);
    (void)s.dma();
  }
  CHECK(refused > 0);
  for (int round = 0; round < 5000; ++round) {
    Submission s = valid;
    s.crtcs = &crtcs;
    s.ib.assign(rng() % 48, 0);
    for (uint32_t& x : s.ib) x = rng();
    (void)s.gfx();
    (void)s.dma();
  }
  // Bad tile config, no chip.
  Submission s = valid;
  CsCheckInput in = s.input();
  in.tile_config = 0xF;
  CHECK(cs_check_gfx_ib(in).reason == CsCheckReason::Geometry);
  in.chip = nullptr;
  CHECK(cs_check_dma_ib(in).reason == CsCheckReason::Geometry);
  CHECK(cs_check_reason_name(CsCheckReason::Crtc)[0] != 0);
}

}  // namespace

int main() {
  surface_model();
  safe_lists();
  registers();
  packets();
  draw_colour();
  draw_depth();
  draw_streamout();
  resources();
  vline();
  dma_rules();
  fuzz();
  if (g_failed) {
    printf("AmdEvergreenCsCheckTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenCsCheckTest: all passed\n");
  return 0;
}
