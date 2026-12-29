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
// The start-of-context state (Xe2Xe3.md 11.2, with the context-start parts of 11.3 and 11.4), the memory fences of 11.1 and the
// Mesa workaround table (Xe2Xe3.Workarounds.md). Expected dwords are worked out here from the document's text and the packet and
// register layouts of the Commands and Structures companions, written as literal numbers so that a wrong field table shows up.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ContextStart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2MesaWorkarounds.hpp"

using namespace hardware::intel_xe2;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kRcsBase = 0x2000, kCcsBase = 0x1A000;

// One command of a written sequence.
struct Command {
  uint32_t offset;   // dword index
  uint32_t header;
  uint32_t length;
};

// Splits a sequence into commands: MI commands (type 0) with an 8-bit length field and bias 2 for those that have one, and type-3
// commands with bias 2 (PIPE_CONTROL, 3D and compute state).
std::vector<Command> split(ArrayView<const uint32_t> dw) {
  std::vector<Command> out;
  uint32_t i = 0;
  while (i < dw.size()) {
    const uint32_t h = dw[i];
    uint32_t length = 0;
    if ((h >> 29) == 3) {
      length = (h & 0xFF) + 2;
    } else if ((h >> 23) == 0x22) {   // MI_LOAD_REGISTER_IMM
      length = (h & 0xFF) + 2;
    } else if ((h >> 23) == 0x09) {   // MI_MEM_FENCE
      length = 1;
    } else {
      printf("unexpected header 0x%08x at %u\n", h, i);
      ++g_failed;
      return out;
    }
    out.push_back({i, h, length});
    i += length;
  }
  CHECK(i == dw.size());
  return out;
}

ContextStartParams params(RenderGeneration generation, Xe2Platform platform) {
  ContextStartParams p;
  p.generation = generation;
  p.platform = platform;
  p.fence_page = 0x0000123456789000ull;
  p.base.general = {0x0000100000000000ull, 0xFFFFF};
  p.base.surface = {0x0000200000000000ull, 0};
  p.base.dynamic = {0x0000300000001000ull, 0x400};
  p.base.indirect_object = {0x0000400000000000ull, 0x10};
  p.base.instruction = {0x0000500000000000ull, 0x20};
  p.base.bindless_surface = {0x0000600000000000ull, 0};
  p.base.bindless_surface_size = 0x12345;
  p.base.bindless_sampler = {0x0000700000000000ull, 0x30};
  p.max_compute_threads = 8 * 20;
  return p;
}

std::vector<uint32_t> emit(EngineClass engine_class, uint32_t base, const ContextStartParams& p, bool* ok) {
  std::vector<uint32_t> buf(512, 0xDEADBEEF);
  Xe2CommandWriter w{ArrayView<uint32_t>(buf.data(), buf.size())};
  *ok = emit_context_start(w, engine_class, base, p);
  buf.resize(w.size());
  CHECK(!*ok || w.size() == context_start_dwords(engine_class, p));
  return buf;
}

// The value an MI_LOAD_REGISTER_IMM of `reg` writes, or false when the sequence has none.
bool lri_value(const std::vector<uint32_t>& dw, uint32_t reg, uint32_t* value) {
  for (const Command& c : split(ArrayView<const uint32_t>(dw.data(), dw.size()))) {
    if ((c.header >> 23) != 0x22) continue;
    for (uint32_t k = 1; k + 1 < c.length; k += 2) {
      if (dw[c.offset + k] == reg) {
        *value = dw[c.offset + k + 1];
        return true;
      }
    }
  }
  return false;
}

const Command* find(const std::vector<Command>& cmds, uint32_t header) {
  for (const Command& c : cmds) {
    if (c.header == header) return &c;
  }
  return nullptr;
}

void test_mesa_table() {
  CHECK(mesa_workarounds().size() == 60);
  for (uint32_t i = 1; i < mesa_workarounds().size(); ++i) CHECK(mesa_workarounds()[i - 1].id < mesa_workarounds()[i].id);
  for (const MesaWorkaroundRow& r : mesa_workarounds()) CHECK(find_mesa_workaround(r.id) == &r);
  CHECK(find_mesa_workaround(1) == nullptr && find_mesa_workaround(99999999999ull) == nullptr);

  // 14019857787: LNL and BMG, every stepping (release parts too); not Panther Lake or later.
  CHECK(mesa_workaround_applies(kWaOooReadsInRcpb, Xe2Platform::LunarLake, 0));
  CHECK(mesa_workaround_applies(kWaOooReadsInRcpb, Xe2Platform::Battlemage, 0x20));
  CHECK(!mesa_workaround_applies(kWaOooReadsInRcpb, Xe2Platform::PantherLake, 0));
  CHECK(!mesa_workaround_applies(kWaOooReadsInRcpb, Xe2Platform::NovaLakeS, 0));
  // 14024015672: all of LNL, BMG, PTL, WCL, NVL_U (Nova Lake S); not NVL_P, not Crescent Island (no column).
  for (Xe2Platform pl : {Xe2Platform::LunarLake, Xe2Platform::Battlemage, Xe2Platform::PantherLake, Xe2Platform::WildcatLake,
                         Xe2Platform::NovaLakeS}) {
    CHECK(mesa_workaround_applies(kWaRccRhwoDisable, pl, 0x40));
  }
  CHECK(!mesa_workaround_applies(kWaRccRhwoDisable, Xe2Platform::NovaLakeP, 0));
  CHECK(!mesa_workaround_applies(kWaRccRhwoDisable, Xe2Platform::CrescentIsland, 0));
  MesaColumn column;
  CHECK(!mesa_column(Xe2Platform::CrescentIsland, &column));
  CHECK(mesa_column(Xe2Platform::NovaLakeS, &column) && column == MesaColumn::NvlU);
  // 14019039974: LNL a0..a1: A0 (revision 0) only; A1 (revision 1), B0 (4) and a release stepping are past the fix.
  CHECK(mesa_workaround_applies(14019039974ull, Xe2Platform::LunarLake, 0));
  CHECK(!mesa_workaround_applies(14019039974ull, Xe2Platform::LunarLake, 1));
  CHECK(!mesa_workaround_applies(14019039974ull, Xe2Platform::LunarLake, 4));
  CHECK(!mesa_workaround_applies(14019039974ull, Xe2Platform::LunarLake, 0x10));
  CHECK(!mesa_workaround_applies(14019039974ull, Xe2Platform::Battlemage, 0));
  // 14019570772: LNL a0..b0: A0 and A1 yes, B0 no.
  CHECK(mesa_workaround_applies(14019570772ull, Xe2Platform::LunarLake, 0));
  CHECK(mesa_workaround_applies(14019570772ull, Xe2Platform::LunarLake, 1));
  CHECK(!mesa_workaround_applies(14019570772ull, Xe2Platform::LunarLake, 4));
  CHECK(!mesa_workaround_applies(12345ull, Xe2Platform::LunarLake, 0));
}

void test_fences() {
  uint32_t buf[4] = {};
  Xe2CommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(mi_mem_fence(w, MemFenceType::Release) && mi_mem_fence(w, MemFenceType::Acquire) && mi_mem_fence(w, MemFenceType::MiWrite));
  CHECK(buf[0] == 0x04800000 && buf[1] == 0x04800001 && buf[2] == 0x04800003 && w.size() == 3);
  CHECK(!mi_mem_fence(w, static_cast<MemFenceType>(2)) && !w.ok() && w.size() == 3);

  uint32_t f[3] = {};
  Xe2CommandWriter w2{ArrayView<uint32_t>(f)};
  CHECK(state_system_mem_fence_address(w2, 0xFEDCBA9876543000ull));
  CHECK(f[0] == 0x61090001 && f[1] == 0x76543000 && f[2] == 0xFEDCBA98);
  Xe2CommandWriter w3{ArrayView<uint32_t>(f)};
  CHECK(!state_system_mem_fence_address(w3, 0x1000 + 0x800) && w3.size() == 0);
  Xe2CommandWriter w4{ArrayView<uint32_t>(f, 2)};
  CHECK(!state_system_mem_fence_address(w4, 0x1000) && w4.size() == 0);
}

void test_sample_pattern() {
  uint32_t b[9] = {};
  Xe2CommandWriter w{ArrayView<uint32_t>(b)};
  CHECK(standard_sample_pattern(w) && w.size() == 9);
  CHECK(b[0] == 0x791C0007);
  // DW8: 2x sample 0 (0.75, 0.75) = 12, sample 1 (0.25, 0.25) = 4; 1x (0.5, 0.5) = 8 at bits 23:20 (X) and 19:16 (Y).
  CHECK(b[8] == 0x008844CC);
  // DW7: 4x (0.375, 0.125) (0.875, 0.375) (0.125, 0.625) (0.625, 0.875) = (6, 2) (14, 6) (2, 10) (10, 14), X in the high nibble.
  CHECK(b[7] == 0xAE2AE662);
  // DW6: 8x samples 0 to 3 (9, 5) (7, 11) (13, 9) (5, 3); DW5: samples 4 to 7 (3, 13) (1, 7) (11, 15) (15, 1).
  CHECK(b[6] == 0x53D97B95 && b[5] == 0xF1BF173D);
  // DW1: 16x samples 0 to 3 (9, 9) (7, 5) (5, 10) (12, 7); DW4: samples 12 to 15 (0, 8) (15, 4) (14, 15) (1, 0).
  CHECK(b[1] == 0xC75A7599 && b[4] == 0x10EFF408);
  Xe2CommandWriter short_w{ArrayView<uint32_t>(b, 8)};
  CHECK(!standard_sample_pattern(short_w) && short_w.size() == 0);
}

void test_state_base_address() {
  ContextStartParams p = params(RenderGeneration::Xe2, Xe2Platform::LunarLake);
  uint32_t b[22] = {};
  Xe2CommandWriter w{ArrayView<uint32_t>(b)};
  CHECK(state_base_address(w, RenderGeneration::Xe2, p.base) && w.size() == 22);
  CHECK(b[0] == 0x61010014);
  // Each base: address | MOCS index 1 (field value 2 at bits 10:4) | modify enable.
  CHECK(b[1] == (0x00000000u | (2u << 4) | 1u) && b[2] == 0x1000);
  CHECK(b[3] == ((2u << 16) | (2u << 23)));   // stateless MOCS, L1 write-back (2)
  CHECK(b[4] == 0x21 && b[5] == 0x2000);
  CHECK(b[6] == (0x1000u | 0x21u) && b[7] == 0x3000);
  CHECK(b[8] == 0x21 && b[9] == 0x4000 && b[10] == 0x21 && b[11] == 0x5000);
  CHECK(b[12] == ((0xFFFFFu << 12) | 1u) && b[13] == ((0x400u << 12) | 1u) && b[14] == ((0x10u << 12) | 1u) && b[15] == ((0x20u << 12) | 1u));
  CHECK(b[16] == 0x21 && b[17] == 0x6000 && b[18] == 0x12345);
  CHECK(b[19] == 0x21 && b[20] == 0x7000 && b[21] == (0x30u << 12));
  // Xe3P "base address disable" (DW3 bit 30); refused before Xe3P.
  StateBaseAddresses s = p.base;
  s.base_address_disable = true;
  Xe2CommandWriter w2{ArrayView<uint32_t>(b)};
  CHECK(state_base_address(w2, RenderGeneration::Xe3P, s) && b[3] == ((1u << 30) | (2u << 16) | (2u << 23)));
  Xe2CommandWriter w3{ArrayView<uint32_t>(b)};
  CHECK(!state_base_address(w3, RenderGeneration::Xe3, s) && w3.size() == 0);
  // Refusals: misaligned base, size beyond 20 bits, a size for an area that has none, no room.
  s = p.base;
  s.dynamic.address |= 0x800;
  Xe2CommandWriter w4{ArrayView<uint32_t>(b)};
  CHECK(!state_base_address(w4, RenderGeneration::Xe2, s));
  s = p.base;
  s.instruction.size_pages = 0x100000;
  Xe2CommandWriter w5{ArrayView<uint32_t>(b)};
  CHECK(!state_base_address(w5, RenderGeneration::Xe2, s));
  s = p.base;
  s.surface.size_pages = 1;
  Xe2CommandWriter w6{ArrayView<uint32_t>(b)};
  CHECK(!state_base_address(w6, RenderGeneration::Xe2, s));
  Xe2CommandWriter w7{ArrayView<uint32_t>(b, 21)};
  CHECK(!state_base_address(w7, RenderGeneration::Xe2, p.base) && w7.size() == 0);
}

void test_btd() {
  BtdState btd;
  btd.memory_backed_buffer = 0x0000123400000400ull;
  btd.dispatch_timeout = 5;
  btd.max_ray_queries = 2;
  btd.scratch_space_buffer = 0x3FFFFF;
  uint32_t b[6] = {};
  Xe2CommandWriter w{ArrayView<uint32_t>(b)};
  CHECK(btd_state(w, RenderGeneration::Xe2, btd) && w.size() == 6);
  CHECK(b[0] == 0x61060004 && b[1] == ((1u << 31) | (2u << 7) | 5u));
  CHECK(b[2] == (0x400u | 6u) && b[3] == 0x1234 && b[4] == (0x3FFFFFu << 10) && b[5] == 0);
  Xe2CommandWriter w2{ArrayView<uint32_t>(b)};
  CHECK(btd_state(w2, RenderGeneration::Xe3, btd) && b[1] == ((1u << 31) | (1u << 30) | (2u << 7) | 5u));
  Xe2CommandWriter w3{ArrayView<uint32_t>(b)};
  CHECK(btd_state(w3, RenderGeneration::Xe3P, btd) && b[1] == ((1u << 30) | (2u << 7) | 5u));
  BtdState bad = btd;
  bad.memory_backed_buffer += 0x200;
  Xe2CommandWriter w4{ArrayView<uint32_t>(b)};
  CHECK(!btd_state(w4, RenderGeneration::Xe2, bad));
  bad = btd;
  bad.per_dss_buffer_size = 7;
  Xe2CommandWriter w5{ArrayView<uint32_t>(b)};
  CHECK(!btd_state(w5, RenderGeneration::Xe2, bad));
  bad = btd;
  bad.dispatch_timeout = 8;
  Xe2CommandWriter w6{ArrayView<uint32_t>(b)};
  CHECK(!btd_state(w6, RenderGeneration::Xe2, bad));
}

void test_render_xe2() {
  ContextStartParams p = params(RenderGeneration::Xe2, Xe2Platform::LunarLake);
  bool ok = false;
  std::vector<uint32_t> dw = emit(EngineClass::Render, kRcsBase, p, &ok);
  CHECK(ok);
  std::vector<Command> cmds = split(ArrayView<const uint32_t>(dw.data(), dw.size()));
  // The order of 11.2 (Lunar Lake: no CACHE_MODE_0, no CHICKEN_RASTER_2, no 3DSTATE_BTD).
  const uint32_t expected[] = {
      0x790A0001, 0x78000002, 0x784C0000, 0x78500003, 0x780D0000, 0x78520004, 0x791C0007,   // step 1
      0x11000001,                                                                         // step 3 CHICKEN_RASTER_1
      0x78260000, 0x78270000, 0x78280000, 0x78290000, 0x782A0000,                         // step 4
      0x11000001,                                                                         // step 5 CS_DEBUG_MODE2
      0x7A000004, 0x61010014, 0x11000001, 0x61090001,                                     // step 6
      0x78220000, 0x78830006,                                                             // step 7
      0x61050001, 0x78770001, 0x787C0001, 0x72000004,                                     // step 8
      0x791E0003,                                                                         // step 9
  };
  CHECK(cmds.size() == sizeof(expected) / sizeof(expected[0]));
  for (uint32_t i = 0; i < cmds.size() && i < sizeof(expected) / sizeof(expected[0]); ++i) {
    if (cmds[i].header != expected[i]) printf("command %u: 0x%08x, expected 0x%08x\n", i, cmds[i].header, expected[i]);
    CHECK(cmds[i].header == expected[i]);
  }
  uint32_t v = 0;
  CHECK(lri_value(dw, 0x6204, &v) && v == 0x00200020);   // AA line quality fix, bit 5 with its mask
  CHECK(lri_value(dw, 0x20D8, &v) && v == 0x00100010);   // CONSTANT_BUFFER address offset disable, bit 4
  CHECK(lri_value(dw, 0x2580, &v) && v == 0x00060002);   // thread-group preemption (1 in bits 2:1), mask 3
  CHECK(!lri_value(dw, 0x7000, &v) && !lri_value(dw, 0x6208, &v));
  // Step 1 contents.
  const Command* dr = find(cmds, 0x78000002);
  CHECK(dr && dw[dr->offset + 1] == 0 && dw[dr->offset + 2] == 0xFFFFFFFF && dw[dr->offset + 3] == 0);
  const Command* ra = find(cmds, 0x78500003);
  CHECK(ra && dw[ra->offset + 1] == (2u << 22) && dw[ra->offset + 2] == 0);
  const Command* aa = find(cmds, 0x790A0001);
  CHECK(aa && dw[aa->offset + 1] == 0 && dw[aa->offset + 2] == 0);
  // Step 6: PIPE_CONTROL with CS stall and render target cache flush; the fence page.
  const Command* pc = find(cmds, 0x7A000004);
  CHECK(pc && dw[pc->offset + 1] == ((1u << 20) | (1u << 12)));
  const Command* fence = find(cmds, 0x61090001);
  CHECK(fence && dw[fence->offset + 1] == 0x56789000 && dw[fence->offset + 2] == 0x1234);
  // Step 7: the null control buffer (SURFTYPE_NULL = 7 in DW1 31:29).
  const Command* cb = find(cmds, 0x78830006);
  CHECK(cb && dw[cb->offset + 1] == (7u << 29));
  for (uint32_t k = 2; cb && k < 8; ++k) CHECK(dw[cb->offset + k] == 0);
  // Step 8: both masks 0xFFFF, UAV coherency = flush data-port L1 (DW2 bit 6); CFE_STATE threads in DW3 31:16.
  const Command* scm = find(cmds, 0x61050001);
  CHECK(scm && dw[scm->offset + 1] == 0xFFFF0000 && dw[scm->offset + 2] == 0xFFFF0040);
  const Command* cfe = find(cmds, 0x72000004);
  CHECK(cfe && dw[cfe->offset + 3] == (160u << 16) && dw[cfe->offset + 1] == 0);
  // Step 9: border mode (bit 10, mask 26), out-of-order RCPB reads (14019857787: bit 11, mask 27), RHWO disable (14024015672:
  // DW3 bit 15, mask 31).
  const Command* mode = find(cmds, 0x791E0003);
  CHECK(mode && dw[mode->offset + 1] == ((1u << 10) | (1u << 26) | (1u << 11) | (1u << 27)));
  CHECK(mode && dw[mode->offset + 2] == 0 && dw[mode->offset + 3] == ((1u << 15) | (1u << 31)) && dw[mode->offset + 4] == 0);
}

void test_render_variants() {
  bool ok = false;
  uint32_t v = 0;
  // Battlemage G31 sets MSAA fast clear in CACHE_MODE_0; G21 does not.
  ContextStartParams g31 = params(RenderGeneration::Xe2, Xe2Platform::Battlemage);
  std::vector<uint32_t> dw = emit(EngineClass::Render, kRcsBase, g31, &ok);
  CHECK(ok && lri_value(dw, 0x7000, &v) && v == 0x00200020);
  ContextStartParams g21 = g31;
  g21.subplatform = Xe2Subplatform::BattlemageG21;
  dw = emit(EngineClass::Render, kRcsBase, g21, &ok);
  CHECK(ok && !lri_value(dw, 0x7000, &v));

  // Panther Lake (Xe3): CHICKEN_RASTER_2 bit 5 cleared through its mask; no 14019857787; 14024015672 still applies.
  ContextStartParams ptl = params(RenderGeneration::Xe3, Xe2Platform::PantherLake);
  ptl.ray_tracing = true;
  ptl.variable_register_allocation = true;
  ptl.dynamic_stack_id = true;
  ptl.stack_id_control = 3;
  dw = emit(EngineClass::Render, kRcsBase, ptl, &ok);
  CHECK(ok && lri_value(dw, 0x6208, &v) && v == 0x00200000);
  std::vector<Command> cmds = split(ArrayView<const uint32_t>(dw.data(), dw.size()));
  const Command* mode = find(cmds, 0x791E0003);
  CHECK(mode && dw[mode->offset + 1] == ((1u << 10) | (1u << 26)) && dw[mode->offset + 3] == ((1u << 15) | (1u << 31)));
  const Command* btd = find(cmds, 0x61060004);
  const Command* sba = find(cmds, 0x61010014);
  CHECK(btd && sba && btd->offset == sba->offset + 22);   // BTD right after STATE_BASE_ADDRESS (step 6)
  const Command* scm = find(cmds, 0x61050001);
  CHECK(scm && dw[scm->offset + 1] == (0xFFFF0000u | (1u << 10)));   // variable register size allocation
  const Command* cfe = find(cmds, 0x72000004);
  CHECK(cfe && dw[cfe->offset + 3] == ((160u << 16) | (1u << 2) | 3u));

  // Nova Lake P (Xe3P): neither 3DSTATE_3D_MODE workaround.
  ContextStartParams nvlp = params(RenderGeneration::Xe3P, Xe2Platform::NovaLakeP);
  dw = emit(EngineClass::Render, kRcsBase, nvlp, &ok);
  cmds = split(ArrayView<const uint32_t>(dw.data(), dw.size()));
  mode = find(cmds, 0x791E0003);
  CHECK(ok && mode && dw[mode->offset + 1] == ((1u << 10) | (1u << 26)) && dw[mode->offset + 3] == 0);
}

void test_compute_and_others() {
  bool ok = false;
  ContextStartParams p = params(RenderGeneration::Xe2, Xe2Platform::LunarLake);
  p.ray_tracing = true;
  std::vector<uint32_t> dw = emit(EngineClass::Compute, kCcsBase, p, &ok);
  CHECK(ok);
  std::vector<Command> cmds = split(ArrayView<const uint32_t>(dw.data(), dw.size()));
  const uint32_t expected[] = {0x61050001, 0x7A000004, 0x61010014, 0x61060004, 0x11000001, 0x61090001, 0x72000004};
  CHECK(cmds.size() == 7);
  for (uint32_t i = 0; i < cmds.size() && i < 7; ++i) CHECK(cmds[i].header == expected[i]);
  CHECK(cmds.size() > 1 && dw[cmds[1].offset + 1] == (1u << 20));   // CS stall, no render-target flush on a compute engine
  uint32_t v = 0;
  CHECK(lri_value(dw, kCcsBase + 0x580, &v) && v == 0x00060002);
  CHECK(!lri_value(dw, 0x6204, &v) && !lri_value(dw, kCcsBase + 0xD8, &v));

  for (EngineClass c : {EngineClass::Copy, EngineClass::Video, EngineClass::VideoEnhance, EngineClass::Other}) {
    ContextStartParams q = p;
    q.max_compute_threads = 0;   // not used outside render and compute
    dw = emit(c, 0x22000, q, &ok);
    CHECK(ok && dw.size() == 3 && dw[0] == 0x61090001 && dw[1] == 0x56789000 && dw[2] == 0x1234);
  }
}

void test_refusals() {
  bool ok = true;
  const ContextStartParams base = params(RenderGeneration::Xe2, Xe2Platform::LunarLake);
  auto refused = [&](EngineClass c, const ContextStartParams& p) {
    std::vector<uint32_t> buf(512, 0);
    Xe2CommandWriter w{ArrayView<uint32_t>(buf.data(), buf.size())};
    return !emit_context_start(w, c, kRcsBase, p) && w.size() == 0 && !w.ok() && context_start_dwords(c, p) == 0;
  };
  ContextStartParams p = base;
  p.fence_page = 0x1080;
  CHECK(refused(EngineClass::Render, p) && refused(EngineClass::Copy, p));
  p = base;
  p.max_compute_threads = 0;
  CHECK(refused(EngineClass::Render, p) && refused(EngineClass::Compute, p));
  p = base;
  p.max_compute_threads = 65536;
  CHECK(refused(EngineClass::Compute, p));
  p = base;
  p.variable_register_allocation = true;   // Xe3 and later
  CHECK(refused(EngineClass::Render, p));
  p = base;
  p.dynamic_stack_id = true;               // Xe3 and later
  CHECK(refused(EngineClass::Compute, p));
  p = base;
  p.stack_id_control = 4;
  CHECK(refused(EngineClass::Compute, p));
  p = base;
  p.ray_tracing = true;
  p.btd.memory_backed_buffer = 0x100;
  CHECK(refused(EngineClass::Render, p));
  p = base;
  p.base.base_address_disable = true;      // Xe3P only
  CHECK(refused(EngineClass::Render, p));
  // Too little room: nothing written, at every size short of the whole sequence.
  const uint32_t need = context_start_dwords(EngineClass::Render, base);
  CHECK(need > 100);
  for (uint32_t room : {0u, 1u, 50u, need - 1}) {
    std::vector<uint32_t> buf(room + 1, 0);
    Xe2CommandWriter w{ArrayView<uint32_t>(buf.data(), room)};
    CHECK(!emit_context_start(w, EngineClass::Render, kRcsBase, base) && w.size() == 0);
  }
  std::vector<uint32_t> buf(need, 0);
  Xe2CommandWriter w{ArrayView<uint32_t>(buf.data(), need)};
  CHECK(emit_context_start(w, EngineClass::Render, kRcsBase, base) && w.size() == need && w.space() == 0);
  (void)ok;
}

}  // namespace

int main() {
  test_mesa_table();
  test_fences();
  test_sample_pattern();
  test_state_base_address();
  test_btd();
  test_render_xe2();
  test_render_variants();
  test_compute_and_others();
  test_refusals();
  if (g_failed != 0) {
    printf("IntelXe2ContextStartTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2ContextStartTest: passed\n");
  return 0;
}
