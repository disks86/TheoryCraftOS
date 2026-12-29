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

// Host test of the A2xx context save and restore (docs/Hardware/Qualcomm/AdrenoA2xx.ContextSwitch.md): the state-buffer layout for every chip with
// and without shadow writes, the switched register ranges, the GMEM shadow sizes and the COLORX table, the copy programs, every command buffer word
// by word with the cross references that patch the restore buffers, the ring sequences with the switch workarounds, the refusals, and whole switches
// on the GPU model (tests/FakeAdrenoA2xxGpu.hpp with its context model): two contexts that set registers, constants, booleans, loop constants, the
// separately handled registers, programs and GMEM get exactly their own state back, with and without shadow writes, across runtime idle and suspend,
// and the A225 and A20x/A220 workarounds, preamble contexts and out-of-memory at every allocation.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxContextSwitch.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA2xxGpu;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA200 = 0x02000000u, kA220 = 0x02020000u, kA225 = 0x02020506u;
const ChipInfo& info_of(uint32_t dt) { return identify_device_tree(dt)->info(); }

// --- Packets ---
struct Pkt {
  uint32_t type = 0, op = 0;   // type 0: op = the register
  std::vector<uint32_t> payload;
  uint32_t index = 0;          // dword index of the header
};
std::vector<Pkt> parse(const std::vector<uint32_t>& words) {
  std::vector<Pkt> out;
  for (uint32_t i = 0; i < words.size();) {
    const uint32_t h = words[i], type = h >> 30;
    Pkt p;
    p.type = type;
    p.index = i;
    uint32_t n = 0;
    if (type == 0) {
      p.op = h & 0x7FFF;
      n = ((h >> 16) & 0x3FFF) + 1;
    } else if (type == 3) {
      p.op = (h >> 8) & 0xFF;
      n = ((h >> 16) & 0x3FFF) + 1;
    }
    for (uint32_t k = 0; k < n && i + 1 + k < words.size(); ++k) p.payload.push_back(words[i + 1 + k]);
    out.push_back(p);
    i += 1 + n;
  }
  return out;
}
std::vector<uint32_t> words_at(ConstByteView bytes, uint32_t base, const IbRef& ib) {
  std::vector<uint32_t> w(ib.dwords);
  for (uint32_t i = 0; i < ib.dwords; ++i) {
    const uint64_t at = uint64_t{ib.address - base} + i * 4;
    w[i] = bytes[at] | bytes[at + 1] << 8 | bytes[at + 2] << 16 | static_cast<uint32_t>(bytes[at + 3]) << 24;
  }
  return w;
}
bool is(const Pkt& p, uint32_t type, uint32_t op) { return p.type == type && p.op == op; }
uint32_t addr(const IbRef& ib, const Pkt& p, uint32_t payload_index) { return ib.address + (p.index + 1 + payload_index) * 4; }
const Pkt* find(const std::vector<Pkt>& ps, uint32_t type, uint32_t op, size_t from = 0) {
  for (size_t i = from; i < ps.size(); ++i)
    if (is(ps[i], type, op)) return &ps[i];
  return nullptr;
}
// The value a type-4 CP_SET_CONSTANT writes to `reg` (the last one), or ~0.
uint32_t context_write(const std::vector<Pkt>& ps, uint32_t reg) {
  uint32_t v = ~0u;
  for (const Pkt& p : ps) {
    if (!is(p, 3, 0x2d) || p.payload.empty() || (p.payload[0] >> 16) != 4) continue;
    const uint32_t first = 0x2000 + (p.payload[0] & 0x7FF);
    if (reg >= first && reg - first + 1 < p.payload.size()) v = p.payload[reg - first + 1];
  }
  return v;
}
uint32_t type0_write(const std::vector<Pkt>& ps, uint32_t reg) {
  uint32_t v = ~0u;
  for (const Pkt& p : ps)
    if (p.type == 0 && reg >= p.op && reg - p.op < p.payload.size()) v = p.payload[reg - p.op];
  return v;
}

// --- Pure parts ---

void test_layout() {
  struct Case {
    uint32_t dt;
    bool shadow;
    uint32_t command, fetch, shader, shader_bytes;
  };
  const Case cases[] = {
      {kA200, true, 0x3000, 0x6000, 0x6320, 6144},  {kA220, true, 0x3000, 0x6000, 0x6320, 6144},  {kA225, true, 0x3000, 0x6000, 0x6320, 18432},
      {kA200, false, 0x9000, 0xC000, 0xC320, 6144}, {kA225, false, 0x9000, 0xC000, 0xC320, 18432},
  };
  for (const Case& c : cases) {
    const ContextLayout l = context_layout(info_of(c.dt), c.shadow);
    CHECK_EQ(l.command_bytes, c.command);
    CHECK_EQ(l.fetch_shadow, c.fetch);
    CHECK_EQ(l.fetch_shadow % kGpustateAlignment, 0);   // its CP_LOAD_CONSTANT_CONTEXT base is the address itself
    CHECK_EQ(l.shader_shadow, c.shader);
    CHECK_EQ(l.shader_shadow_bytes, c.shader_bytes);
    CHECK_EQ(shader_shadow_offset(l, ShaderStage::Pixel), c.shader + c.shader_bytes);
    CHECK_EQ(shader_shadow_offset(l, ShaderStage::Shared), c.shader + 2 * c.shader_bytes);
    CHECK_EQ(l.total_bytes, c.shader + 3 * c.shader_bytes);
  }
}

void test_ranges() {
  using R = std::vector<std::pair<uint32_t, uint32_t>>;
  const R a20x = {{0x2000, 0x2002}, {0x2006, 0x200f}, {0x2080, 0x2082}, {0x2100, 0x2109}, {0x210c, 0x2114}, {0x2180, 0x2184}, {0x2200, 0x2208},
                  {0x2280, 0x2283}, {0x2293, 0x2293}, {0x2300, 0x2308}, {0x2312, 0x2312}, {0x2316, 0x231d}, {0x2324, 0x2326}, {0x2380, 0x2383}};
  const R a220 = {{0x2000, 0x2002}, {0x2006, 0x200f}, {0x2080, 0x2082}, {0x2100, 0x2102}, {0x2104, 0x2109}, {0x210c, 0x2114},
                  {0x2180, 0x2184}, {0x2200, 0x2202}, {0x2204, 0x2206}, {0x2208, 0x220a}, {0x2280, 0x2282}, {0x2300, 0x2308},
                  {0x2312, 0x2312}, {0x2316, 0x2316}, {0x2318, 0x231d}, {0x2324, 0x2326}, {0x2380, 0x2383}};
  R a225 = a220;
  a225[0].second = 0x2005;
  a225[3].second = 0x2103;
  a225.insert(a225.end() - 1, {0x2340, 0x2357});
  a225.insert(a225.end() - 1, {0x2360, 0x2360});
  for (const auto& c : {std::make_pair(kA200, a20x), std::make_pair(kA220, a220), std::make_pair(kA225, a225)}) {
    const ArrayView<const RegisterRange> got = switched_register_ranges(info_of(c.first));
    CHECK_EQ(got.size(), c.second.size());
    for (size_t i = 0; i < got.size() && i < c.second.size(); ++i) CHECK(got[i].first == c.second[i].first && got[i].last == c.second[i].second);
  }
  CHECK_EQ(cp_reg(0x2000), 0x40000);
  CHECK_EQ(cp_reg(0x2383), 0x40383);
}

void test_gmem_tables() {
  const uint32_t sizes[][3] = {{16 * 1024, 64, 64}, {128 * 1024, 128, 256}, {256 * 1024, 256, 256}, {512 * 1024, 256, 512}, {1024 * 1024, 512, 512}};
  for (const auto& s : sizes) {
    const Optional<GmemShadowSize> g = gmem_shadow_size(s[0]);
    CHECK(g && g->width == s[1] && g->height == s[2] && g->bytes == s[1] * s[2] * 4);
  }
  CHECK(!gmem_shadow_size(0));
  CHECK(!gmem_shadow_size((16u << 20) + 4));
  CHECK(gmem_shadow_size(16u << 20) && gmem_shadow_size(16u << 20)->bytes >= (16u << 20));
  for (const ChipInfo& c : all_chips()) CHECK(gmem_shadow_size(c.gmem_bytes) && gmem_shadow_size(c.gmem_bytes)->bytes == c.gmem_bytes);
  const uint32_t bpp[15] = {2, 2, 2, 1, 2, 4, 4, 2, 4, 8, 4, 8, 16, 0, 0};
  const uint32_t fmt[15] = {15, 3, 4, 2, 10, 6, 6, 30, 31, 32, 36, 37, 38, 0, 0};
  for (uint32_t i = 0; i < 15; ++i) {
    CHECK(colorx_bytes_per_pixel(i).has_value() == (bpp[i] != 0));
    if (bpp[i]) CHECK(*colorx_bytes_per_pixel(i) == bpp[i] && *colorx_texture_format(i) == fmt[i]);
  }
  CHECK(!colorx_bytes_per_pixel(15) && !colorx_texture_format(0xFFFFFFFFu));
}

void test_programs(DmaArena& arena) {
  ContextSwitchPrograms p(arena);
  CHECK(!p.built());
  CHECK(p.build() == isa::ProgramError::None && p.built());
  CHECK_EQ(program_regs_field(p.save_vs.info.highest_register), 1);
  CHECK_EQ(program_regs_field(p.save_ps.info.highest_register), 0x80);
  CHECK_EQ(program_regs_field(p.restore_vs.info.highest_register), 2);
  CHECK_EQ(program_regs_field(p.restore_ps.info.highest_register), 0);
  // The SQ_PROGRAM_CNTL values of the companion agree with the programs' register use.
  CHECK_EQ(reg::kSqProgramCntl_VsRegs.take(kSaveProgramCntlA22x), 1);
  CHECK_EQ(reg::kSqProgramCntl_PsRegs.take(kSaveProgramCntlA22x), 0x80);
  CHECK_EQ(reg::kSqProgramCntl_VsRegs.take(kRestoreProgramCntl), 2);
  CHECK_EQ(reg::kSqProgramCntl_PsRegs.take(kRestoreProgramCntl), 0);
  CHECK_EQ(reg::kSqProgramCntl_PsExportMode.take(kRestoreProgramCntl), 2);
  for (const ShaderProgram* s : {&p.save_vs, &p.save_ps, &p.restore_vs, &p.restore_ps}) {
    isa::Program decoded(arena);
    CHECK(isa::decode_program(ArrayView<const uint32_t>(s->words.view()), decoded) == isa::ProgramError::None);
    CHECK(s->words.count() % 3 == 0);
  }
  // The vertex programs fetch from slot 11: the quad in sub-slot 2, the texture coordinates in 1.
  isa::Program vs(arena);
  CHECK(isa::decode_program(ArrayView<const uint32_t>(p.restore_vs.words.view()), vs) == isa::ProgramError::None);
  uint32_t fetches = 0;
  for (const isa::Instruction& in : vs.slots) {
    if (in.kind != isa::SlotKind::VertexFetch) continue;
    ++fetches;
    CHECK(in.vertex.const_index == kQuadSlot);
    CHECK(in.vertex.const_index_sel == (in.vertex.dst_reg == 1 ? kQuadSubSlot : kTexcoordSubSlot));
  }
  CHECK_EQ(fetches, 2);
  // The constant-colour program writes colour 0 with both masks (the constant 1).
  isa::Program ps(arena);
  CHECK(isa::decode_program(ArrayView<const uint32_t>(p.save_ps.words.view()), ps) == isa::ProgramError::None);
  bool both = false;
  for (const isa::Instruction& in : ps.slots)
    both |= in.kind == isa::SlotKind::Alu && in.alu.export_data && in.alu.vector_write_mask == 0xF && in.alu.scalar_write_mask == 0xF;
  CHECK(both);
}

// Builds a context at a made-up GPU address and checks every buffer.
void check_commands(DmaArena& arena, uint32_t dt, bool shadow, bool gmem) {
  const ChipInfo& chip = info_of(dt);
  ContextSwitchPrograms programs(arena);
  CHECK(programs.build() == isa::ProgramError::None);
  const ContextLayout l = context_layout(chip, shadow);
  std::vector<uint8_t> memory(l.total_bytes, 0);
  const ByteView view(memory.data(), memory.size());
  const uint32_t base = 0x01004000u, shadow_address = 0x02000000u;
  ContextBuildOptions options;
  options.gmem_shadow_address = gmem ? shadow_address : 0;
  ContextCommands c;
  CHECK(build_context_commands(arena, chip, l, base, view, programs, options, c) == ContextBuildError::None);
  CHECK(c.gmem == gmem);
  const uint32_t reg_image = base + 0x2000, alu_image = base, fetch_image = base + l.fetch_shadow;
  const uint32_t shadow_bit = shadow ? 1u << 24 : 0u;
  // Every IB lies in the command area.
  for (const IbRef* ib : {&c.register_save, &c.shader_save, &c.fixup, &c.register_restore, &c.shader_restore, &c.chicken_restore}) {
    CHECK(ib->dwords != 0 && ib->address >= base + kCommandAreaOffset && ib->address + ib->dwords * 4 <= base + kCommandAreaOffset + l.command_bytes);
  }
  // The quad and its texture coordinates.
  const GmemShadowSize size = *gmem_shadow_size(chip.gmem_bytes);
  {
    const std::vector<uint32_t> q = words_at(view, base, IbRef{c.quad_address, 12});
    CHECK(q == std::vector<uint32_t>({0, 0, 0, kFloatOne, float_bits_of_uint(size.width), 0, 0, kFloatOne, 0, float_bits_of_uint(size.height), 0, kFloatOne}));
    const std::vector<uint32_t> t = words_at(view, base, IbRef{c.texcoord_address, 6});
    CHECK(t == std::vector<uint32_t>({0, 0, kFloatOne, 0, 0, kFloatOne}));
  }

  // Register restore.
  const std::vector<Pkt> rr = parse(words_at(view, base, c.register_restore));
  const ArrayView<const RegisterRange> ranges = switched_register_ranges(chip);
  CHECK(rr.size() >= 8 && is(rr[0], 3, 0x26) && is(rr[1], 3, 0x2e));
  if (rr.size() < 8) return;
  {
    std::vector<uint32_t> want = {reg_image | (shadow ? 0u : 1u)};
    bool first = true;
    for (const RegisterRange& r : ranges) {
      want.push_back((4u << 16 | (r.first - 0x2000u)) | (first ? shadow_bit : 0u));
      want.push_back(r.last - r.first + 1u);
      first = false;
    }
    CHECK(rr[1].payload == want);
  }
  const Pkt* gpr = &rr[2];
  CHECK(gpr->type == 0 && gpr->op == reg::kSqGprManagement && gpr->payload == std::vector<uint32_t>{kGprManagementInitial});
  CHECK(is(rr[3], 3, 0x26));
  const Pkt* chicken = &rr[4];
  CHECK(chicken->type == 0 && chicken->op == reg::kTp0Chicken && chicken->payload == std::vector<uint32_t>{0});
  size_t k = 5;
  const Pkt* vsc = nullptr;
  if (chip.a22x()) {
    vsc = &rr[k++];
    CHECK(vsc->type == 0 && vsc->op == kVscFirst && vsc->payload == std::vector<uint32_t>(29, 0));
  }
  CHECK(rr.size() == k + 4);
  if (rr.size() != k + 4) return;
  CHECK(is(rr[k], 3, 0x2e) && rr[k].payload == std::vector<uint32_t>({alu_image, shadow_bit, 2048}));
  CHECK(is(rr[k + 1], 3, 0x2e) && rr[k + 1].payload == std::vector<uint32_t>({fetch_image, shadow_bit | 1u << 16, 192}));
  const Pkt* bools = &rr[k + 2];
  const Pkt* loops = &rr[k + 3];
  std::vector<uint32_t> want_bools(9, 0), want_loops(57, 0);
  want_bools[0] = 2u << 16;
  want_loops[0] = 3u << 16;
  CHECK(is(*bools, 3, 0x2d) && bools->payload == want_bools);
  CHECK(is(*loops, 3, 0x2d) && loops->payload == want_loops);

  // Register save: two idles, then (shadow) shadowing stopped or (no shadow) every dword read back; the separate registers into the restore.
  const std::vector<Pkt> rs = parse(words_at(view, base, c.register_save));
  CHECK(rs.size() > 2 && is(rs[0], 3, 0x26) && is(rs[1], 3, 0x26));
  size_t at = 2;
  if (shadow) {
    CHECK(rs.size() > 5 && rs[2].payload == std::vector<uint32_t>({reg_image, 4u << 16, 0}) && rs[3].payload == std::vector<uint32_t>({alu_image, 0, 0}) &&
          rs[4].payload == std::vector<uint32_t>({fetch_image, 1u << 16, 0}) && is(rs[2], 3, 0x2e) && is(rs[4], 3, 0x2e));
    at = 5;
  } else {
    CHECK(is(rs[2], 3, 0x5e));
    at = 3;
    bool ok = true;
    for (const RegisterRange& r : ranges)
      for (uint32_t g = r.first; g <= r.last; ++g, ++at) ok &= at < rs.size() && is(rs[at], 3, 0x3e) && rs[at].payload == std::vector<uint32_t>({g, reg_image + (g - 0x2000) * 4});
    for (uint32_t i = 0; i < 2048; ++i, ++at) ok &= at < rs.size() && rs[at].payload == std::vector<uint32_t>({0x4000 + i, alu_image + i * 4});
    for (uint32_t i = 0; i < 192; ++i, ++at) ok &= at < rs.size() && rs[at].payload == std::vector<uint32_t>({0x4800 + i, fetch_image + i * 4});
    CHECK(ok);
  }
  std::vector<std::vector<uint32_t>> want_copies = {{reg::kSqGprManagement, addr(c.register_restore, *gpr, 0)},
                                                    {reg::kTp0Chicken, addr(c.register_restore, *chicken, 0)}};
  if (vsc) for (uint32_t i = 0; i < 29; ++i) want_copies.push_back({kVscFirst + i, addr(c.register_restore, *vsc, i)});
  for (uint32_t i = 0; i < 8; ++i) want_copies.push_back({0x4900 + i, addr(c.register_restore, *bools, 1 + i)});
  for (uint32_t i = 0; i < 56; ++i) want_copies.push_back({0x4908 + i, addr(c.register_restore, *loops, 1 + i)});
  CHECK_EQ(rs.size() - at, want_copies.size());
  for (size_t i = 0; i < want_copies.size() && at + i < rs.size(); ++i) CHECK(is(rs[at + i], 3, 0x3e) && rs[at + i].payload == want_copies[i]);

  // Shader restore, fixup, shader save.
  const std::vector<Pkt> sr = parse(words_at(view, base, c.shader_restore));
  CHECK(sr.size() == 6);
  if (sr.size() != 6) return;
  CHECK(is(sr[0], 3, 0x3b) && sr[0].payload == std::vector<uint32_t>{0x300});
  CHECK(is(sr[1], 3, 0x4a) && sr[1].payload == std::vector<uint32_t>{shader_bases_word(chip)});
  CHECK(sr[2].type == 0 && sr[2].op == reg::kSqInstStoreManagment && sr[2].payload == std::vector<uint32_t>{chip.pixel_start});
  for (uint32_t s = 0; s < 3; ++s)
    CHECK(is(sr[3 + s], 3, 0x27) && sr[3 + s].payload == std::vector<uint32_t>({(base + shader_shadow_offset(l, static_cast<ShaderStage>(s))) | s, 0}));
  const std::vector<Pkt> fx = parse(words_at(view, base, c.fixup));
  CHECK(fx.size() == 3);
  if (fx.size() != 3) return;
  CHECK(fx[0].type == 0 && fx[0].op == reg::kCpScratchReg2);
  CHECK(is(fx[1], 3, 0x21) && fx[1].payload == std::vector<uint32_t>({reg::kCpScratchReg2, 0x0FFF0FFF, shader_bases_word(chip) & 0xE0000000u}));
  CHECK(is(fx[2], 3, 0x3e) && fx[2].payload == std::vector<uint32_t>({reg::kCpScratchReg2, addr(c.shader_restore, sr[1], 0)}));
  const std::vector<Pkt> ss = parse(words_at(view, base, c.shader_save));
  CHECK(ss.size() == 7);
  if (ss.size() != 7) return;
  CHECK(is(ss[0], 3, 0x26) && is(ss[6], 3, 0x26));
  CHECK(ss[1].payload == std::vector<uint32_t>({reg::kSqInstStoreManagment, addr(c.shader_restore, sr[2], 0)}));
  CHECK(ss[2].payload == std::vector<uint32_t>({reg::kSqInstStoreManagment, addr(c.fixup, fx[0], 0)}));
  for (uint32_t s = 0; s < 3; ++s) {
    CHECK(is(ss[3 + s], 3, 0x2c) &&
          ss[3 + s].payload == std::vector<uint32_t>({(base + shader_shadow_offset(l, static_cast<ShaderStage>(s))) | s, addr(c.shader_restore, sr[3 + s], 1)}));
  }
  // TP0_CHICKEN restore.
  const std::vector<Pkt> cr = parse(words_at(view, base, c.chicken_restore));
  CHECK(cr.size() == 2 && is(cr[0], 3, 0x26) && cr[1].type == 0 && cr[1].op == reg::kTp0Chicken);
  if (!gmem || cr.size() != 2) return;

  // GMEM save and restore.
  for (const bool restore : {false, true}) {
    const IbRef& ib = restore ? c.gmem_restore : c.gmem_save;
    CHECK(ib.dwords != 0 && ib.address + ib.dwords * 4 <= base + kCommandAreaOffset + l.command_bytes);
    const std::vector<Pkt> g = parse(words_at(view, base, ib));
    CHECK(g.size() > 10 && is(g[0], 3, 0x3e) && g[0].payload == std::vector<uint32_t>({reg::kTp0Chicken, addr(c.chicken_restore, cr[1], 0)}));
    CHECK(g.size() > 10 && is(g[1], 3, 0x26) && g[2].type == 0 && g[2].op == reg::kTp0Chicken && g[2].payload == std::vector<uint32_t>{0});
    CHECK(g.size() > 10 && g[3].type == 0 && g[3].op == reg::kPaScAaConfig && g[3].payload == std::vector<uint32_t>{0});
    if (restore) {
      CHECK(is(g[4], 3, 0x2d) && g[4].payload == std::vector<uint32_t>({1u << 16 | 68, c.texcoord_address | 3, 24, c.quad_address | 3, 0x30}));
    } else {
      CHECK(is(g[4], 3, 0x2d) && g[4].payload == std::vector<uint32_t>({1u << 16 | 69, 0, c.quad_address | 3, 0x30}));
    }
    CHECK_EQ(type0_write(g, reg::kTcCntlStatus), 1);
    CHECK_EQ(context_write(g, reg::kVgtMaxVtxIndx), 0x00FFFFFF);
    CHECK_EQ(context_write(g, reg::kVgtMinVtxIndx), 0);
    CHECK_EQ(context_write(g, reg::kVgtIndxOffset), 0);
    CHECK_EQ(context_write(g, reg::kPaScAaMask), 0xFFFF);
    CHECK_EQ(context_write(g, reg::kRbColorcontrol), 0x0C20);
    CHECK_EQ(type0_write(g, reg::kSqInstStoreManagment), chip.pixel_start);
    const Pkt* inv = find(g, 3, 0x3b);
    CHECK(inv && inv->payload == std::vector<uint32_t>{0x3F00});
    const Pkt* bases = find(g, 3, 0x4a);
    CHECK(bases && bases->payload == std::vector<uint32_t>{shader_bases_word(chip)});
    const Pkt* vs = find(g, 3, 0x2b);
    const Pkt* ps = vs ? find(g, 3, 0x2b, static_cast<size_t>(vs - g.data()) + 1) : nullptr;
    const ShaderProgram& vp = restore ? programs.restore_vs : programs.save_vs;
    const ShaderProgram& pp = restore ? programs.restore_ps : programs.save_ps;
    CHECK(vs && vs->payload.size() == 2 + vp.words.count() && vs->payload[0] == 0 && vs->payload[1] == vp.words.count());
    CHECK(ps && ps->payload.size() == 2 + pp.words.count() && ps->payload[0] == 1 && ps->payload[1] == pp.words.count());
    CHECK_EQ(context_write(g, reg::kSqProgramCntl), restore ? 0x10030002u : (chip.a20x ? 0x10010001u : 0x10018001u));
    CHECK_EQ(context_write(g, reg::kSqContextMisc), 8);
    CHECK_EQ(context_write(g, reg::kPaClVteCntl), 0x0B00);
    CHECK_EQ(context_write(g, reg::kRbSurfaceInfo), size.width);
    CHECK_EQ(context_write(g, reg::kRbColorInfo), 5);
    CHECK_EQ(context_write(g, reg::kRbDepthcontrol), chip.a20x ? 0u : 8u);
    CHECK_EQ(context_write(g, reg::kPaSuScModeCntl), 0x00080240);
    CHECK_EQ(context_write(g, reg::kPaScScreenScissorTl), 0);
    CHECK_EQ(context_write(g, reg::kPaScScreenScissorBr), 0x1FFF1FFF);
    CHECK_EQ(context_write(g, reg::kPaScWindowScissorTl), 0x80000000u);
    CHECK_EQ(context_write(g, reg::kPaScWindowScissorBr), 0x1FFF1FFF);
    CHECK_EQ(context_write(g, reg::kPaClVportZscale), 0xBF800000u);
    CHECK_EQ(context_write(g, reg::kPaClVportZoffset), 0);
    CHECK_EQ(context_write(g, reg::kRbColorMask), 0xF);
    CHECK_EQ(context_write(g, reg::kRbColorDestMask), 0xFFFFFFFFu);
    CHECK_EQ(context_write(g, reg::kSqWrapping0), 0);
    CHECK_EQ(context_write(g, reg::kSqWrapping1), 0);
    CHECK_EQ(context_write(g, reg::kPaClClipCntl), 0x00010000);
    CHECK_EQ(context_write(g, reg::kRbModecontrol), restore ? 4u : 6u);
    if (restore) {
      // Texture constant 0: the companion's template for the shadow surface.
      const Pkt* tex = nullptr;
      for (const Pkt& p : g)
        if (is(p, 3, 0x2d) && !p.payload.empty() && p.payload[0] == (1u << 16)) tex = &p;
      CHECK(tex && tex->payload == std::vector<uint32_t>({1u << 16, 2u | (size.width / 32) << 22, shadow_address | 6u | 0x800u,
                                                         (size.width - 1) | (size.height - 1) << 13, 1u << 4 | 2u << 7 | 3u << 10 | 2u << 23, 0,
                                                         1u << 9}));
      CHECK_EQ(context_write(g, reg::kSqInterpolatorCntl), 0xFFFFFFFFu);
    } else {
      CHECK_EQ(context_write(g, reg::kRbCopyControl), 0);
      CHECK_EQ(context_write(g, reg::kRbCopyDestBase), shadow_address);
      CHECK_EQ(context_write(g, reg::kRbCopyDestPitch), size.width / 32);
      CHECK_EQ(context_write(g, reg::kRbCopyDestInfo), 0x0003C008u | 5u << 4);
      CHECK_EQ(context_write(g, reg::kRbCopyDestOffset), 0);
    }
    // The draw: a RECTLIST of three auto-indexed vertices.
    const Pkt& draw = g.back();
    CHECK(is(draw, 3, 0x22));
    if (chip.a20x) {
      CHECK(draw.payload == std::vector<uint32_t>({0, 0x00030088}));
    } else {
      CHECK(draw.payload == std::vector<uint32_t>({0, 0x00004088, 3}));
      CHECK_EQ(context_write(g, reg::kA220RbLrzVscControl), 0);
    }
  }
}

void test_build_refusals(DmaArena& arena) {
  const ChipInfo& chip = info_of(kA220);
  ContextSwitchPrograms programs(arena);
  const ContextLayout l = context_layout(chip, true);
  std::vector<uint8_t> memory(l.total_bytes, 0);
  const ByteView view(memory.data(), memory.size());
  ContextCommands c;
  CHECK(build_context_commands(arena, chip, l, 0x01004000u, view, programs, {}, c) == ContextBuildError::BadArgument);   // programs not built
  CHECK(programs.build() == isa::ProgramError::None);
  CHECK(build_context_commands(arena, chip, l, 0x01005000u, view, programs, {}, c) == ContextBuildError::BadArgument);   // not 8 KiB aligned
  CHECK(build_context_commands(arena, chip, l, 0, view, programs, {}, c) == ContextBuildError::BadArgument);
  CHECK(build_context_commands(arena, chip, l, 0x01004000u, view.first(l.total_bytes - 4), programs, {}, c) == ContextBuildError::BadArgument);
  CHECK(build_context_commands(arena, chip, l, 0xFFFFE000u, view, programs, {}, c) == ContextBuildError::BadArgument);   // wraps
  ContextBuildOptions odd;
  odd.gmem_shadow_address = 0x02000010u;
  CHECK(build_context_commands(arena, chip, l, 0x01004000u, view, programs, odd, c) == ContextBuildError::BadArgument);
  // A command area too small for the buffers.
  ContextLayout small = l;
  small.command_bytes = 256;
  CHECK(build_context_commands(arena, chip, small, 0x01004000u, view, programs, {}, c) == ContextBuildError::TooLarge);
  small.command_bytes = 16;
  CHECK(build_context_commands(arena, chip, small, 0x01004000u, view, programs, {}, c) == ContextBuildError::TooLarge);
  // Out of memory at every allocation.
  ContextBuildOptions gmem;
  gmem.gmem_shadow_address = 0x02000000u;
  for (uint32_t n = 0; n < 64; ++n) {
    arena.fail_after(n);
    const ContextBuildError e = build_context_commands(arena, chip, l, 0x01004000u, view, programs, gmem, c);
    arena.clear_failures();
    CHECK(e == ContextBuildError::None || e == ContextBuildError::OutOfMemory);
    if (e == ContextBuildError::None) break;
  }
  ContextSwitchPrograms failing(arena);
  for (uint32_t n = 0; n < 64; ++n) {
    arena.fail_after(n);
    const isa::ProgramError e = failing.build();
    arena.clear_failures();
    CHECK(e == isa::ProgramError::None || e == isa::ProgramError::OutOfMemory);
    if (e == isa::ProgramError::None) break;
    CHECK(!failing.built());
  }
}

// The ring sequences alone.
void test_sequences(DmaArena& arena) {
  ContextCommands c;
  c.register_save = {0x01003100, 10};
  c.shader_save = {0x01003200, 11};
  c.fixup = {0x01003300, 12};
  c.register_restore = {0x01003400, 13};
  c.shader_restore = {0x01003500, 14};
  c.chicken_restore = {0x01003600, 15};
  c.gmem_save = {0x01003700, 16};
  c.gmem_restore = {0x01003800, 17};
  c.gmem = true;
  SwitchEnvironment env;
  env.protection = true;
  env.scratch_address = 0x01001000;
  env.context_id_address = 0x01002818;
  auto ib = [](const IbRef& r) { return std::vector<uint32_t>({r.address, r.dwords}); };
  auto calls = [](const std::vector<Pkt>& ps) {
    std::vector<uint32_t> out;
    for (const Pkt& p : ps)
      if (is(p, 3, 0x37)) out.push_back(p.payload[0]);
    return out;
  };
  for (const uint32_t dt : {kA200, kA220, kA225}) {
    const ChipInfo& chip = info_of(dt);
    // Everything: registers, shaders (protection off around the store copy), fixup, GMEM (protection off), chicken.
    {
      List<uint32_t> words(arena);
      StreamWriter w(adreno_cs::Generation::A2xx, words);
      ContextSwitchState st;
      st.ran_since_save = true;
      uint32_t counter = 7;
      emit_context_save(w, chip, c, env, true, true, st, counter);
      CHECK(w.ok() && st.shaders_saved && st.gmem_saved && !st.ran_since_save && counter == 0);
      const std::vector<Pkt> ps = parse(std::vector<uint32_t>(words.view().begin(), words.view().end()));
      CHECK(calls(ps) == std::vector<uint32_t>({c.register_save.address, c.shader_save.address, c.fixup.address, c.gmem_save.address,
                                                c.chicken_restore.address}));
      CHECK(ps.size() == 9);
      if (ps.size() == 9) {
        CHECK(ps[0].payload == ib(c.register_save));
        CHECK(is(ps[1], 3, 0x5f) && ps[1].payload == std::vector<uint32_t>{0} && is(ps[3], 3, 0x5f) && ps[3].payload == std::vector<uint32_t>{1});
        CHECK(is(ps[5], 3, 0x5f) && ps[5].payload == std::vector<uint32_t>{0} && is(ps[8], 3, 0x5f) && ps[8].payload == std::vector<uint32_t>{1});
      }
    }
    // Nothing ran: no shader save; no GMEM: the workaround.
    {
      List<uint32_t> words(arena);
      StreamWriter w(adreno_cs::Generation::A2xx, words);
      ContextSwitchState st;
      uint32_t counter = 0;
      emit_context_save(w, chip, c, env, true, false, st, counter);
      const std::vector<Pkt> ps = parse(std::vector<uint32_t>(words.view().begin(), words.view().end()));
      CHECK(w.ok() && !st.shaders_saved && !st.gmem_saved);
      CHECK(calls(ps) == std::vector<uint32_t>{c.register_save.address});
      if (chip.a225) {
        CHECK(ps.size() == 1 && counter == 1);
      } else {
        CHECK(ps.size() == 2 && is(ps[1], 3, 0x4a) && ps[1].payload == std::vector<uint32_t>{shader_bases_word(chip)} && counter == 0);
      }
    }
    // save_shaders off: never the store, even after work.
    {
      List<uint32_t> words(arena);
      StreamWriter w(adreno_cs::Generation::A2xx, words);
      ContextSwitchState st;
      st.ran_since_save = true;
      uint32_t counter = 0;
      emit_context_save(w, chip, c, env, false, false, st, counter);
      CHECK(w.ok() && !st.shaders_saved && !st.ran_since_save);
    }
    // Restore: marker, context id, GMEM and chicken (protection off), registers, shaders, A20x bin base offset.
    {
      List<uint32_t> words(arena);
      StreamWriter w(adreno_cs::Generation::A2xx, words);
      ContextSwitchState st;
      st.shaders_saved = st.gmem_saved = true;
      emit_context_restore(w, chip, c, env, 42, 0x01009000, st);
      CHECK(w.ok());
      const std::vector<Pkt> ps = parse(std::vector<uint32_t>(words.view().begin(), words.view().end()));
      CHECK(ps.size() == (chip.a20x ? 9u : 8u));
      if (ps.size() >= 8) {
        CHECK(is(ps[0], 3, 0x10) && ps[0].payload == std::vector<uint32_t>{0x2EADBEEF});
        CHECK(is(ps[1], 3, 0x3d) && ps[1].payload == std::vector<uint32_t>({env.context_id_address, 42}));
        CHECK(is(ps[2], 3, 0x5f) && ps[2].payload == std::vector<uint32_t>{0});
        CHECK(ps[3].payload == ib(c.gmem_restore) && ps[4].payload == ib(c.chicken_restore));
        CHECK(is(ps[5], 3, 0x5f) && ps[5].payload == std::vector<uint32_t>{1});
        CHECK(ps[6].payload == ib(c.register_restore) && ps[7].payload == ib(c.shader_restore));
        if (chip.a20x && ps.size() > 8) CHECK(is(ps[8], 3, 0x4b) && ps[8].payload == std::vector<uint32_t>{0x01009000});
      }
    }
    // A first restore: registers only (and the A20x offset); no protection toggles without protected mode.
    {
      List<uint32_t> words(arena);
      StreamWriter w(adreno_cs::Generation::A2xx, words);
      SwitchEnvironment plain = env;
      plain.protection = false;
      emit_context_restore(w, chip, c, plain, 1, 0, ContextSwitchState());
      const std::vector<Pkt> ps = parse(std::vector<uint32_t>(words.view().begin(), words.view().end()));
      CHECK(calls(ps) == std::vector<uint32_t>{c.register_restore.address});
      CHECK(!find(ps, 3, 0x5f));
    }
  }
  // A225: the empty draw after more than 50 switches without a GMEM save.
  {
    const ChipInfo& chip = info_of(kA225);
    uint32_t counter = 0, draws = 0;
    ContextSwitchState st;
    for (uint32_t i = 0; i < 102; ++i) {
      List<uint32_t> words(arena);
      StreamWriter w(adreno_cs::Generation::A2xx, words);
      emit_context_save(w, chip, c, env, true, false, st, counter);
      const std::vector<Pkt> ps = parse(std::vector<uint32_t>(words.view().begin(), words.view().end()));
      const Pkt* d = find(ps, 3, 0x22);
      if (!d) continue;
      ++draws;
      CHECK(i == 50 || i == 101);
      CHECK(d->payload == std::vector<uint32_t>({0, 1u << 14, 0, env.scratch_address, 0}));
      CHECK_EQ(context_write(ps, reg::kPaSuScModeCntl), 0);
      CHECK(is(ps.back(), 3, 0x5f) && ps.back().payload == std::vector<uint32_t>{1});
      CHECK(is(ps[ps.size() - 2], 3, 0x26));
    }
    CHECK_EQ(draws, 2);
  }
  // Refusals: GMEM asked for without its buffers; no restore buffer; no context-id address.
  {
    ContextCommands none = c;
    none.gmem = false;
    List<uint32_t> words(arena);
    StreamWriter w(adreno_cs::Generation::A2xx, words);
    ContextSwitchState st;
    uint32_t counter = 0;
    emit_context_save(w, info_of(kA220), none, env, true, true, st, counter);
    CHECK(!w.ok() && words.count() == 0);
    List<uint32_t> words2(arena);
    StreamWriter w2(adreno_cs::Generation::A2xx, words2);
    st.gmem_saved = true;
    emit_context_restore(w2, info_of(kA220), none, env, 1, 0, st);
    CHECK(!w2.ok());
    List<uint32_t> words3(arena);
    StreamWriter w3(adreno_cs::Generation::A2xx, words3);
    SwitchEnvironment no_id = env;
    no_id.context_id_address = 0;
    emit_context_restore(w3, info_of(kA220), c, no_id, 1, 0, ContextSwitchState());
    CHECK(!w3.ok());
  }
}

// --- On the GPU model ---

std::vector<uint8_t> image(uint32_t dwords, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> bytes(dwords * 4u);
  for (uint32_t i = 1; i < dwords; ++i) {
    const uint32_t v = i == version_index ? version : 0xA000u + i;
    for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  return bytes;
}

struct Rig {
  DmaArena& arena;
  FakeAdrenoA2xxGpu gpu;
  FakeDriverTime time;
  std::vector<uint8_t> pm4, pfp;
  AdrenoA2xxFirmware firmware;
  AdrenoA2xxGpu core;
  Rig(DmaArena& a, uint32_t dt) : arena(a), pm4(image(1 + 3 * 8, 1, 0x00220470u)), pfp(image(1 + 10, 5, 0x00220471u)), firmware(a), core(gpu.model, time, a) {
    CHECK(firmware.adopt(ConstByteView(pm4.data(), pm4.size()), ConstByteView(pfp.data(), pfp.size())) == FirmwareError::None);
    gpu.model_context = true;
    gpu.gmem.assign(identify_device_tree(dt)->info().gmem_bytes, 0);
    CHECK(core.initialize(*identify_device_tree(dt), firmware) == GpuError::None);
  }
  const ChipInfo& chip() const { return core.chip().info(); }
};

struct Ib {
  driver::DmaBuffer memory;
  uint32_t address = 0;
  uint32_t dwords = 0;
  AdrenoA2xxAddressSpace* space = nullptr;
  bool make(DmaArena& arena, AdrenoA2xxAddressSpace& s, const std::vector<uint32_t>& words) {
    if (!memory.allocate(arena, words.size() * 4, 4096, driver::DmaZone::Below4G)) return false;
    for (size_t i = 0; i < words.size(); ++i)
      for (uint32_t k = 0; k < 4; ++k) memory.view()[i * 4 + k] = static_cast<uint8_t>(words[i] >> (8 * k));
    dwords = static_cast<uint32_t>(words.size());
    space = &s;
    return s.map(memory.bus(), words.size() * 4, Access::Read, &address) == MapStatus::Done;
  }
  CommandBuffer buffer() const { return CommandBuffer{address, dwords, BufferKind::Buffer}; }
  ~Ib() {
    if (space && address) (void)space->unmap(address);
  }
};

// What one context sets: registers in every chip's ranges, constants of every file, the separately handled registers, programs, GMEM.
struct ContextValues {
  uint32_t seed = 0;
  uint32_t value(uint32_t i) const { return seed * 0x01010101u ^ (i * 0x9E3779B1u + seed); }
  static constexpr uint32_t kRegisters[] = {0x2001, 0x2080, 0x2104, 0x2180, 0x2201, 0x2312, 0x2380};
  std::vector<uint32_t> program(uint32_t stage) const {
    std::vector<uint32_t> p(3 * (2 + stage + seed % 3));
    for (uint32_t i = 0; i < p.size(); ++i) p[i] = value(1000 + stage * 100 + i);
    return p;
  }
};

std::vector<uint32_t> state_stream(DmaArena& arena, const ChipInfo& chip, const ContextValues& v) {
  List<uint32_t> list(arena);
  StreamWriter w(adreno_cs::Generation::A2xx, list);
  for (uint32_t i = 0; i < 7; ++i) set_context_register(w, ContextValues::kRegisters[i], v.value(i));
  const uint32_t alu[4] = {v.value(10), v.value(11), v.value(12), v.value(13)};
  set_constant(w, ConstantSpace::Alu, 0, ArrayView<const uint32_t>(alu));
  const uint32_t alu_last = v.value(14);
  set_constant(w, ConstantSpace::Alu, 2047, ArrayView<const uint32_t>(&alu_last, 1));
  uint32_t fetch[6];
  for (uint32_t i = 0; i < 6; ++i) fetch[i] = v.value(20 + i);
  set_constant(w, ConstantSpace::Fetch, 0, ArrayView<const uint32_t>(fetch));
  set_constant(w, ConstantSpace::Fetch, 66, ArrayView<const uint32_t>(fetch));   // slot 11, which the GMEM copies use
  uint32_t bools[8], loops[56];
  for (uint32_t i = 0; i < 8; ++i) bools[i] = v.value(30 + i);
  for (uint32_t i = 0; i < 56; ++i) loops[i] = v.value(40 + i);
  set_constant(w, ConstantSpace::Boolean, 0, ArrayView<const uint32_t>(bools));
  set_constant(w, ConstantSpace::Loop, 0, ArrayView<const uint32_t>(loops));
  w.write_register(reg::kSqGprManagement, v.value(100));
  w.write_register(reg::kTp0Chicken, v.value(101));
  if (chip.a22x())
    for (uint32_t i = 0; i < kVscRegisters; ++i) w.write_register(kVscFirst + i, v.value(110 + i));
  w.write_register(reg::kSqInstStoreManagment, (v.value(150) & 0x0FFF0FFFu));
  for (uint32_t s = 0; s < 3; ++s) {
    const std::vector<uint32_t> p = v.program(s);
    im_load_immediate(w, static_cast<ShaderStage>(s), s, ArrayView<const uint32_t>(p.data(), p.size()));
  }
  CHECK(w.ok());
  return std::vector<uint32_t>(list.view().begin(), list.view().end());
}

void fill_gmem(FakeAdrenoA2xxGpu& gpu, const ContextValues& v) {
  for (size_t i = 0; i + 4 <= gpu.gmem.size(); i += 4) {
    const uint32_t x = v.value(static_cast<uint32_t>(i / 4) + 5000);
    memcpy(gpu.gmem.data() + i, &x, 4);
  }
}

// The model holds exactly the context's state.
bool state_matches(Rig& rig, const ContextValues& v, bool gmem) {
  FakeAdrenoA2xxGpu& g = rig.gpu;
  bool ok = true;
  auto expect = [&](uint32_t got, uint32_t want, const char* what, uint32_t i) {
    if (got != want) {
      printf("  %s %u: 0x%x, expected 0x%x\n", what, i, got, want);
      ok = false;
    }
  };
  for (uint32_t i = 0; i < 7; ++i) expect(g.value_of(ContextValues::kRegisters[i]), v.value(i), "register", i);
  for (uint32_t i = 0; i < 4; ++i) expect(g.value_of(0x4000 + i), v.value(10 + i), "ALU", i);
  expect(g.value_of(0x4000 + 2047), v.value(14), "ALU", 2047);
  for (uint32_t i = 0; i < 6; ++i) expect(g.value_of(0x4800 + i), v.value(20 + i), "fetch", i);
  for (uint32_t i = 0; i < 6; ++i) expect(g.value_of(0x4800 + 66 + i), v.value(20 + i), "fetch slot 11", i);
  for (uint32_t i = 0; i < 8; ++i) expect(g.value_of(0x4900 + i), v.value(30 + i), "boolean", i);
  for (uint32_t i = 0; i < 56; ++i) expect(g.value_of(0x4908 + i), v.value(40 + i), "loop", i);
  expect(g.value_of(reg::kSqGprManagement), v.value(100), "SQ_GPR_MANAGEMENT", 0);
  expect(g.value_of(reg::kTp0Chicken), v.value(101), "TP0_CHICKEN", 0);
  if (rig.chip().a22x())
    for (uint32_t i = 0; i < kVscRegisters; ++i) expect(g.value_of(kVscFirst + i), v.value(110 + i), "VSC", i);
  expect(g.value_of(reg::kSqInstStoreManagment), v.value(150) & 0x0FFF0FFFu, "SQ_INST_STORE_MANAGMENT", 0);
  expect(g.shader_bases, (v.value(150) & 0x0FFF0FFFu) | (shader_bases_word(rig.chip()) & 0xE0000000u), "CP_SET_SHADER_BASES", 0);
  for (uint32_t s = 0; s < 3; ++s) {
    if (g.istore[s] != v.program(s) || g.istore_start[s] != s) {
      printf("  program %u differs\n", s);
      ok = false;
    }
  }
  if (gmem) {
    for (size_t i = 0; i + 4 <= g.gmem.size(); i += 4) {
      uint32_t x = 0;
      memcpy(&x, g.gmem.data() + i, 4);
      if (x != v.value(static_cast<uint32_t>(i / 4) + 5000)) {
        printf("  GMEM differs at %zu\n", i);
        ok = false;
        break;
      }
    }
  }
  return ok;
}

bool run_job(Rig& rig, const Ib& ib, AdrenoA2xxContext* context, AdrenoA2xxAddressSpace* space = nullptr) {
  uint64_t fence = 0;
  const CommandBuffer job[] = {ib.buffer()};
  if (rig.core.submit(job, false, &fence, space, context) != GpuError::None) return false;
  return rig.core.wait(fence, 1'000'000) == driver::FenceStatus::Done;
}

uint32_t context_id_in_memptrs(Rig& rig) {
  uint32_t v = 0;
  CHECK(rig.gpu.read32(rig.core.fence_gpu_address() - adreno_cs::kMemptrsFence + adreno_cs::kMemptrsContextId, &v));
  return v;
}

void test_round_trip(DmaArena& arena, uint32_t dt, bool shadow, bool gmem) {
  Rig rig(arena, dt);
  ContextOptions options;
  options.shadow_writes = shadow;
  options.preserve_gmem = gmem;
  options.bin_base_offset = 0x01234000;
  UniquePointer<AdrenoA2xxContext> a, b;
  CHECK(rig.core.create_context(options, a) == GpuError::None && a);
  CHECK(rig.core.create_context(options, b) == GpuError::None && b);
  if (!a || !b) return;
  CHECK(a->id() != b->id() && a->id() != 0);
  CHECK_EQ(a->gpustate_address() % kGpustateAlignment, 0);
  CHECK(a->commands().gmem == gmem && (a->gmem_shadow_address() != 0) == gmem);
  const ContextValues va{1}, vb{2};
  Ib set_a, set_b, nop;
  CHECK(set_a.make(arena, rig.core.address_space(), state_stream(arena, rig.chip(), va)));
  CHECK(set_b.make(arena, rig.core.address_space(), state_stream(arena, rig.chip(), vb)));
  CHECK(nop.make(arena, rig.core.address_space(), {0xC0001000u, 0}));   // CP_NOP [0]

  CHECK(run_job(rig, set_a, a.get()));
  CHECK_EQ(rig.core.current_context_id(), a->id());
  CHECK_EQ(context_id_in_memptrs(rig), a->id());
  fill_gmem(rig.gpu, va);
  CHECK(run_job(rig, set_b, b.get()));
  CHECK_EQ(rig.core.current_context_id(), b->id());
  CHECK(a->state().shaders_saved && a->state().gmem_saved == gmem);
  fill_gmem(rig.gpu, vb);
  // Back to A with a job that changes nothing: A's state comes back.
  rig.gpu.packets.clear();
  CHECK(run_job(rig, nop, a.get()));
  CHECK(state_matches(rig, va, gmem));
  CHECK_EQ(context_id_in_memptrs(rig), a->id());
  // The marker, and on A20x the context's bin base offset.
  bool marker = false, bin_base = false;
  for (const auto& p : rig.gpu.packets) {
    marker |= p.type == 3 && p.opcode == 0x10 && p.payload == std::vector<uint32_t>{0x2EADBEEF};
    bin_base |= p.type == 3 && p.opcode == 0x4b && p.payload == std::vector<uint32_t>{0x01234000};
  }
  CHECK(marker && bin_base == rig.chip().a20x);
  CHECK_EQ(rig.gpu.gmem_copies_out, gmem ? 2u : 0u);
  CHECK_EQ(rig.gpu.gmem_copies_in, gmem ? 1u : 0u);
  // And B again.
  CHECK(run_job(rig, nop, b.get()));
  CHECK(state_matches(rig, vb, gmem));
  // A job with no context leaves the state alone after saving B; A then gets its own back.
  CHECK(run_job(rig, set_b, nullptr));
  CHECK_EQ(rig.core.current_context_id(), 0);
  CHECK(run_job(rig, nop, a.get()));
  CHECK(state_matches(rig, va, gmem));
  CHECK(rig.core.context_switches() >= 6);

  // Runtime idle: the current context is saved first, the GPU powers down on a later look, and the next job restores it.
  rig.time.advance(70'000);
  rig.core.poll();
  CHECK_EQ(rig.core.current_context_id(), 0);
  CHECK_EQ(rig.core.idle_power_downs(), 0);
  rig.core.poll();
  CHECK_EQ(rig.core.idle_power_downs(), 1);
  for (uint32_t i = 0; i < 7; ++i) rig.gpu.model.poke(FakeAdrenoA2xxGpu::b(ContextValues::kRegisters[i]), 0xDEAD);
  for (uint32_t i = 0; i < 56; ++i) rig.gpu.model.poke(FakeAdrenoA2xxGpu::b(0x4908 + i), 0xDEAD);
  rig.gpu.istore[0].clear();
  fill_gmem(rig.gpu, vb);
  CHECK(run_job(rig, nop, a.get()));
  CHECK(state_matches(rig, va, gmem));
  // Suspend saves it too.
  CHECK(rig.core.suspend() == GpuError::None);
  CHECK_EQ(rig.core.current_context_id(), 0);
  for (uint32_t i = 0; i < 7; ++i) rig.gpu.model.poke(FakeAdrenoA2xxGpu::b(ContextValues::kRegisters[i]), 0xBEEF);
  fill_gmem(rig.gpu, vb);
  CHECK(rig.core.resume() == GpuError::None);
  CHECK(run_job(rig, nop, a.get()));
  CHECK(state_matches(rig, va, gmem));

  CHECK(rig.core.release_context(*a, 1'000'000) == GpuError::None);
  CHECK_EQ(rig.core.current_context_id(), 0);
  CHECK(rig.core.release_context(*b, 1'000'000) == GpuError::None);
  a = UniquePointer<AdrenoA2xxContext>();
  b = UniquePointer<AdrenoA2xxContext>();
}

// A20x and A220 re-send the shader split on every switch without a GMEM save; A225 draws once after more than 50.
void test_workarounds_on_gpu(DmaArena& arena) {
  for (const uint32_t dt : {kA200, kA220, kA225}) {
    Rig rig(arena, dt);
    UniquePointer<AdrenoA2xxContext> a, b;
    CHECK(rig.core.create_context({}, a) == GpuError::None && rig.core.create_context({}, b) == GpuError::None);
    if (!a || !b) continue;
    Ib nop;
    CHECK(nop.make(arena, rig.core.address_space(), {0xC0001000u, 0}));
    rig.gpu.packets.clear();
    for (uint32_t i = 0; i < 53; ++i) CHECK(run_job(rig, nop, (i & 1) ? b.get() : a.get()));
    uint32_t bases = 0, draws = 0;
    for (const auto& p : rig.gpu.packets) {
      if (p.in_ib) continue;
      bases += p.type == 3 && p.opcode == 0x4a;
      draws += p.type == 3 && p.opcode == 0x22 && p.payload == std::vector<uint32_t>({0, 1u << 14, 0, rig.core.helper_gpu_address(), 0});
    }
    // 52 switches away from a context (the first job only restores).
    CHECK_EQ(bases, rig.chip().a225 ? 0u : 52u);
    CHECK_EQ(draws, rig.chip().a225 ? 1u : 0u);
    CHECK(rig.core.release_context(*a, 1'000'000) == GpuError::None && rig.core.release_context(*b, 1'000'000) == GpuError::None);
  }
}

// Preamble contexts are never saved or restored; refusals; per-process spaces; out of memory.
void test_contexts_misc(DmaArena& arena) {
  Rig rig(arena, kA220);
  ContextOptions pre;
  pre.preamble = true;
  UniquePointer<AdrenoA2xxContext> p, a;
  CHECK(rig.core.create_context(pre, p) == GpuError::None && rig.core.create_context({}, a) == GpuError::None);
  if (!p || !a) return;
  Ib nop;
  CHECK(nop.make(arena, rig.core.address_space(), {0xC0001000u, 0}));
  rig.gpu.packets.clear();
  CHECK(run_job(rig, nop, p.get()));
  CHECK(run_job(rig, nop, a.get()));
  CHECK(run_job(rig, nop, p.get()));
  uint32_t calls = 0, markers = 0;
  for (const auto& q : rig.gpu.packets) {
    calls += !q.in_ib && q.type == 3 && q.opcode == 0x37 && q.payload[0] != nop.address;
    markers += q.type == 3 && q.opcode == 0x10 && q.payload == std::vector<uint32_t>{0x2EADBEEF};
  }
  CHECK_EQ(markers, 1);   // only A was restored
  CHECK_EQ(calls, 4);     // A's register restore; then its register save, shader save and fixup (it ran)
  CHECK_EQ(rig.core.current_context_id(), p->id());

  // A context of the shared table cannot run in a per-process space, nor one of another GPU.
  UniquePointer<AdrenoA2xxAddressSpace> space;
  CHECK(rig.core.create_space(space) == GpuError::None && space);
  uint64_t fence = 0;
  const CommandBuffer job[] = {nop.buffer()};
  CHECK(rig.core.submit(job, false, &fence, space.get(), a.get()) == GpuError::BadContext);
  Rig other(arena, kA220);
  UniquePointer<AdrenoA2xxContext> foreign;
  CHECK(other.core.create_context({}, foreign) == GpuError::None);
  CHECK(rig.core.submit(job, false, &fence, nullptr, foreign.get()) == GpuError::BadContext);
  CHECK(rig.core.release_context(*foreign, 1000) == GpuError::BadContext);
  // A context in the per-process space: its buffers are mapped there, and jobs in that space may use it.
  UniquePointer<AdrenoA2xxContext> in_space;
  CHECK(rig.core.create_context({}, in_space, space.get()) == GpuError::None && in_space);
  if (in_space) {
    CHECK(space->translate(in_space->gpustate_address()).has_value());
    Ib nop2;
    CHECK(nop2.make(arena, *space, {0xC0001000u, 0}));
    CHECK(run_job(rig, nop2, in_space.get(), space.get()));
    CHECK_EQ(rig.core.current_context_id(), in_space->id());
    CHECK(rig.core.submit(job, false, &fence, nullptr, in_space.get()) == GpuError::BadContext);
    CHECK(rig.core.release_context(*in_space, 1'000'000) == GpuError::None);
    in_space = UniquePointer<AdrenoA2xxContext>();
  }
  CHECK(rig.core.release_space(*space, 1'000'000) == GpuError::None);
  // A space this GPU did not make.
  AdrenoA2xxAddressSpace stray;
  CHECK(stray.initialize(arena, nullptr));
  UniquePointer<AdrenoA2xxContext> none;
  CHECK(rig.core.create_context({}, none, &stray) == GpuError::BadSpace && !none);
  stray.shutdown();
  // Out of memory at every allocation (GMEM shadow included), nothing leaked.
  ContextOptions big;
  big.preserve_gmem = true;
  bool made = false;
  for (uint32_t n = 0; n < 32 && !made; ++n) {
    UniquePointer<AdrenoA2xxContext> c;
    arena.fail_after(n);
    const GpuError e = rig.core.create_context(big, c);
    arena.clear_failures();
    CHECK(e == GpuError::None || e == GpuError::OutOfMemory || e == GpuError::MmuMap);
    CHECK((e == GpuError::None) == static_cast<bool>(c));
    made = e == GpuError::None;
  }
  CHECK(made);
  CHECK(rig.core.release_context(*p, 1'000'000) == GpuError::None && rig.core.release_context(*a, 1'000'000) == GpuError::None);
  CHECK(rig.core.release_context(*foreign, 0) == GpuError::BadContext);
  CHECK(other.core.release_context(*foreign, 1'000'000) == GpuError::None);
  // Not before initialisation.
  Rig cold(arena, kA220);
  cold.core.shutdown();
  UniquePointer<AdrenoA2xxContext> c;
  CHECK(cold.core.create_context({}, c) == GpuError::NotReady && !c);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_layout();
  test_ranges();
  test_gmem_tables();
  test_programs(arena);
  for (const uint32_t dt : {kA200, kA220, kA225})
    for (const bool shadow : {true, false})
      for (const bool gmem : {false, true}) check_commands(arena, dt, shadow, gmem);
  test_build_refusals(arena);
  test_sequences(arena);
  for (const uint32_t dt : {kA200, kA220, kA225})
    for (const bool shadow : {true, false})
      for (const bool gmem : {false, true}) test_round_trip(arena, dt, shadow, gmem);
  test_workarounds_on_gpu(arena);
  test_contexts_misc(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA2xxContextSwitchTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxContextSwitchTest: all checks passed\n");
  return 0;
}
