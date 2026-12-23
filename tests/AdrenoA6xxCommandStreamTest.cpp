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

// Host test of the shared command-stream pieces (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.1, 11.2, 11.4, 11.8, 11.10, section 16), decoded back
// through the PM4 header decoder: events and their value rule, the barrier order and its refusals, the blit quirk brackets per part, the
// draw-state groups and their pass masks, the state restore register by register, the CCU placement after CP_WAIT_FOR_IDLE, compute dispatch,
// the section-16 decisions, and every refusal (nothing appended, the writer failed).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using adreno_cs::Generation;
using drivertest::DmaArena;
namespace op = hardware::adreno_cs::op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;
const EventTarget kTarget{0x10000, 7};

StreamDevice device(uint16_t revn) {
  const Optional<StreamDevice> d = stream_device(revn, 0);
  if (!d) {
    printf("FAILED: no stream device for %u\n", revn);
    ++g_failed;
    return StreamDevice{};
  }
  return *d;
}

// Runs `emit` on a fresh writer and expects a refusal that appends nothing.
template <typename F>
void expect_refused(int line, F emit) {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit(w);
  if (w.ok() || list.count() != 0) {
    printf("FAILED line %d: not refused (ok %d, %llu dwords)\n", line, w.ok(), (unsigned long long)list.count());
    ++g_failed;
  }
}

void test_devices() {
  CHECK(stream_device(630, 0).has_value());
  CHECK(stream_device(660, 0).has_value());
  CHECK(!stream_device(0x7777, 0).has_value());
  const StreamDevice d = device(630);
  CHECK(d.params != nullptr && d.properties != nullptr && d.magic != nullptr);
  CHECK(d.properties->QCTDD04536579);
  CHECK(device(618).properties->blit_wfi_quirk);
  CHECK(device(660).lrz_fast_clear());
}

void test_events() {
  CHECK(is_a6xx_event(0x25) && is_a6xx_event(0x3f) && is_a6xx_event(0x04));
  CHECK(!is_a6xx_event(64) && !is_a6xx_event(255));
  CHECK(event_writes_value(Event::CacheFlushTs) && event_writes_value(Event::PcCcuFlushColorTs) && event_writes_value(Event::RbDoneTs));
  CHECK(!event_writes_value(Event::LrzClear) && !event_writes_value(Event::CacheInvalidate) && !event_writes_value(Event::DebugLabel));

  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_event(w, Event::LrzClear);
  emit_event(w, Event::CacheFlushTs, kTarget, true);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);
  CHECK_EQ(s.items.size(), 2);
  CHECK_EQ(s.items[0].opcode, op::kCpEventWrite);
  CHECK_EQ(s.items[0].payload.size(), 1);
  CHECK_EQ(s.items[0].payload[0], 0x25);
  CHECK_EQ(s.items[1].payload.size(), 4);
  CHECK_EQ(s.items[1].payload[0], 0x04u | 1u << 30 | 1u << 31);
  CHECK_EQ(s.items[1].payload[1], 0x10000);
  CHECK_EQ(s.items[1].payload[2], 0);
  CHECK_EQ(s.items[1].payload[3], 7);

  uint8_t unknown = 0;
  while (unknown < 64 && is_a6xx_event(unknown)) ++unknown;
  CHECK(unknown < 64);
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_event(o, static_cast<Event>(unknown)); });
  expect_refused(__LINE__, [](StreamWriter& o) { emit_event(o, Event::CacheFlushTs); });                    // no target
  expect_refused(__LINE__, [](StreamWriter& o) { emit_event(o, Event::CacheFlushTs, EventTarget{0x10002, 0}); });   // unaligned
  expect_refused(__LINE__, [](StreamWriter& o) { emit_event(o, Event::LrzFlush, kTarget); });               // a plain event with a target
}

void test_barrier() {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  Barrier b;
  b.ccu_color_clean = b.ccu_depth_clean = b.ccu_color_invalidate = b.ccu_depth_invalidate = true;
  b.uche_clean = b.uche_invalidate = b.wait_mem_writes = b.wait_for_idle = b.wait_for_me = true;
  emit_barrier(w, b, kTarget);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);
  const std::vector<uint32_t> want = {0x1d, 0x1c, 0x19, 0x18, 0x04, 0x31};
  CHECK(s.events() == want);
  CHECK_EQ(s.items.size(), 9);
  CHECK_EQ(s.items[6].opcode, op::kCpWaitMemWrites);
  CHECK_EQ(s.items[7].opcode, op::kCpWaitForIdle);
  CHECK_EQ(s.items[8].opcode, op::kCpWaitForMe);

  const Barrier r = render_to_sample_barrier();
  CHECK(r.ccu_color_clean && r.uche_invalidate && !r.ccu_color_invalidate && !r.uche_clean);

  expect_refused(__LINE__, [](StreamWriter& o) { emit_barrier(o, Barrier{}, kTarget); });
  expect_refused(__LINE__, [](StreamWriter& o) {
    Barrier x;
    x.ccu_color_invalidate = true;
    emit_barrier(o, x, kTarget);
  });
  expect_refused(__LINE__, [](StreamWriter& o) {
    Barrier x;
    x.ccu_depth_invalidate = true;
    emit_barrier(o, x, kTarget, false, true);
  });
  expect_refused(__LINE__, [](StreamWriter& o) {   // a clean needs its time-stamp target
    Barrier x;
    x.ccu_color_clean = true;
    emit_barrier(o, x, EventTarget{});
  });
  // A clean CCU may be invalidated alone (the command-stream start).
  List<uint32_t> l2(g_arena);
  StreamWriter w2(Generation::A6xx, l2);
  Barrier x;
  x.ccu_color_invalidate = x.ccu_depth_invalidate = true;
  emit_barrier(w2, x, EventTarget{}, false, false);
  CHECK(w2.ok());
  CHECK(fakeadreno6::parse(l2).events() == (std::vector<uint32_t>{0x19, 0x18}));
}

void test_blit_quirks() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    const StreamDevice d = device(630);
    emit_blit_begin_quirks(w, *d.properties);
    emit_blit_end_quirks(w, *d.properties);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.items.size(), 4);
    CHECK_EQ(s.items[0].opcode, op::kCpWaitForIdle);
    CHECK_EQ(s.items[1].opcode, op::kCpRegRmw);
    CHECK_EQ(s.items[1].payload.size(), 3);
    CHECK_EQ(s.items[1].payload[0] & 0x3ffff, kRbDbgEcoCntl);
    CHECK_EQ(s.items[1].payload[1], ~kRbDbgEcoBlitBit);
    CHECK_EQ(s.items[1].payload[2], kRbDbgEcoBlitBit);
    CHECK_EQ(s.items[2].opcode, op::kCpWaitForIdle);
    CHECK_EQ(s.items[3].opcode, op::kCpRegRmw);
    CHECK_EQ(s.items[3].payload[1], ~kRbDbgEcoBlitBit);
    CHECK_EQ(s.items[3].payload[2], 0);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    const StreamDevice d = device(618);
    emit_blit_begin_quirks(w, *d.properties);
    emit_blit_end_quirks(w, *d.properties);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.items.size(), 1);
    CHECK_EQ(s.items[0].opcode, op::kCpWaitForIdle);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    const StreamDevice d = device(660);
    emit_blit_begin_quirks(w, *d.properties);
    emit_blit_end_quirks(w, *d.properties);
    CHECK(w.ok());
    CHECK_EQ(list.count(), 0);
  }
}

void test_draw_state() {
  using adreno_cs::kDrawStateFlagBinning;
  using adreno_cs::kDrawStateFlagGmem;
  using adreno_cs::kDrawStateFlagSysmem;
  const uint32_t all = kDrawStateFlagBinning | kDrawStateFlagGmem | kDrawStateFlagSysmem;
  CHECK_EQ(state_group_passes(StateGroup::FsTex), kDrawStateFlagGmem | kDrawStateFlagSysmem);
  CHECK_EQ(state_group_passes(StateGroup::FsBindless), kDrawStateFlagGmem | kDrawStateFlagSysmem);
  CHECK_EQ(state_group_passes(StateGroup::Prog), kDrawStateFlagGmem | kDrawStateFlagSysmem);
  CHECK_EQ(state_group_passes(StateGroup::ProgInterp), kDrawStateFlagGmem | kDrawStateFlagSysmem);
  CHECK_EQ(state_group_passes(StateGroup::ProgBinning), kDrawStateFlagBinning);
  CHECK_EQ(state_group_passes(StateGroup::PrimModeSysmem), kDrawStateFlagSysmem | kDrawStateFlagBinning);
  CHECK_EQ(state_group_passes(StateGroup::PrimModeGmem), kDrawStateFlagGmem);
  CHECK_EQ(state_group_passes(StateGroup::Vbo), all);
  CHECK_EQ(state_group_passes(StateGroup::Lrz), all);
  CHECK_EQ(state_group_passes(static_cast<StateGroup>(30)), 0);

  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  const StateGroupBinding bindings[] = {{StateGroup::FsTex, 0x123456780ull, 12}, {StateGroup::Vbo, 0, 0}, {StateGroup::ProgBinning, 0x2000, 3}};
  emit_draw_state(w, ArrayView<const StateGroupBinding>(bindings, 3), 32);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK_EQ(s.items.size(), 1);
  CHECK_EQ(s.items[0].opcode, op::kCpSetDrawState);
  CHECK_EQ(s.items[0].payload.size(), 9);
  const std::vector<uint32_t>& p = s.items[0].payload;
  CHECK_EQ(p[0] & 0xffff, 12);
  CHECK_EQ((p[0] >> 24) & 0x1f, 15);
  CHECK_EQ(p[0] & all, kDrawStateFlagGmem | kDrawStateFlagSysmem);
  CHECK_EQ(p[1], 0x23456780u);
  CHECK_EQ(p[2], 0x1);
  CHECK_EQ((p[3] >> 24) & 0x1f, 7);
  CHECK((p[3] & adreno_cs::kDrawStateFlagDisable) != 0);
  CHECK_EQ(p[3] & 0xffff, 0);
  CHECK_EQ(p[6] & all, kDrawStateFlagBinning);

  expect_refused(__LINE__, [](StreamWriter& o) { emit_draw_state(o, ArrayView<const StateGroupBinding>(), 32); });
  expect_refused(__LINE__, [](StreamWriter& o) {
    const StateGroupBinding b[] = {{StateGroup::Blend, 0x1000, 0}};
    emit_draw_state(o, ArrayView<const StateGroupBinding>(b, 1), 32);
  });
  expect_refused(__LINE__, [](StreamWriter& o) {
    const StateGroupBinding b[] = {{StateGroup::Blend, 0, 4}};
    emit_draw_state(o, ArrayView<const StateGroupBinding>(b, 1), 32);
  });
  expect_refused(__LINE__, [](StreamWriter& o) {
    const StateGroupBinding b[] = {{static_cast<StateGroup>(30), 0x1000, 4}};
    emit_draw_state(o, ArrayView<const StateGroupBinding>(b, 1), 32);
  });
  expect_refused(__LINE__, [](StreamWriter& o) {
    const StateGroupBinding b[] = {{StateGroup::Blend, 0x1000, 4}};
    emit_draw_state(o, ArrayView<const StateGroupBinding>(b, 1), 16);
  });
}

void check_state_restore(uint16_t revn) {
  const StreamDevice d = device(revn);
  if (d.properties == nullptr) return;
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_state_restore(w, d, 0x80000080ull);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.ok);
  CHECK(!s.items.empty() && s.items[0].opcode == op::kCpSetMode);
  CHECK_EQ(s.items[0].payload[0], 0);
  const std::vector<uint32_t> ev = s.events();
  CHECK(ev.size() >= 3 && ev[0] == 0x19 && ev[1] == 0x18 && ev[2] == 0x31);
  const int update = s.find_reg(kSpUpdateCntl);
  const int wfi = s.find_packet(op::kCpWaitForIdle);
  CHECK(update > 0 && wfi > update);
  CHECK_EQ(s.reg(kSpUpdateCntl), sp_update_cntl_all());
  // The magic registers come right after the wait, in table order, with their values.
  size_t at = static_cast<size_t>(wfi) + 1;
  for (const tables::MagicRegister& m : d.magic->registers) {
    CHECK(at < s.items.size() && s.items[at].is_reg && s.items[at].reg == m.offset && s.items[at].value == m.value);
    ++at;
  }
  CHECK_EQ(s.reg(kSpPerfctrShaderMask), 0x3f);
  CHECK_EQ(s.reg(kHlsqUnknownBe00), 0x80);
  CHECK_EQ(s.reg(kRbModeCntl), 0x10);
  CHECK_EQ(s.reg(kGrasModeCntl), 2);
  CHECK_EQ(s.reg(kVfdModeCntl), 3);
  CHECK_EQ(s.reg(kVpcSoOverride), 1);
  CHECK_EQ(s.reg(kSpRegProgId3), 0xfcfc);
  CHECK_EQ(s.reg(kGrasScCntl), kGrasScCntl_Ccusinglecachelinesize.place(2));
  for (uint32_t r = kRbUnknown8818; r < kRbUnknown8818 + 7; ++r) CHECK_EQ(s.reg(r), 0);
  CHECK_EQ(s.has_reg(kTpl1UnknownB605), !d.properties->is_a702);
  if (!d.properties->is_a702) CHECK_EQ(s.reg(kTpl1UnknownB605), 0x44);
  CHECK_EQ(s.has_reg(kSpPsCntl0), d.properties->has_early_preamble);
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(s.reg(kVfdVertexBufferSize + i * 4), 0);
  CHECK_EQ(s.reg(kTpl1GfxBorderColorBase), 0x80000080u);
  CHECK_EQ(s.reg(kTpl1GfxBorderColorBase + 1), 0);
  CHECK_EQ(s.reg(kTpl1CsBorderColorBase), 0x80000080u);
  CHECK_EQ(s.reg(kPcDgenSuConservativeRasCntl), 0);
  // The draw states are disabled, and RB_CCU_CNTL (sysmem) is the last write.
  const int ds = s.find_packet(op::kCpSetDrawState);
  CHECK(ds > 0 && (s.items[ds].payload[0] & adreno_cs::kDrawStateFlagDisableAll) != 0);
  CcuPlacement sysmem;
  CHECK(ccu_placement(d.gmem, CcuMode::Sysmem, false, &sysmem));
  CHECK(s.items.back().is_reg && s.items.back().reg == kRbCcuCntl && s.items.back().value == sysmem.rb_ccu_cntl);
  CHECK(s.find_reg(kRbCcuCntl) > ds);
}

void test_state_restore() {
  check_state_restore(630);
  check_state_restore(660);
  check_state_restore(618);
  check_state_restore(702);
  CHECK(device(702).properties == nullptr || device(702).properties->is_a702);
  const StreamDevice d = device(630);
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_state_restore(o, d, 0); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_state_restore(o, d, 0x80000040ull); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_state_restore(o, StreamDevice{}, 0x1000); });
}

void test_ccu() {
  const StreamDevice d = device(630);
  for (const CcuMode mode : {CcuMode::Sysmem, CcuMode::Gmem}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_ccu_placement(w, d.gmem, mode, false);
    emit_ccu_placement(w, d.gmem, mode, false, false);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CcuPlacement want;
    CHECK(ccu_placement(d.gmem, mode, false, &want));
    CHECK_EQ(s.items.size(), 3);
    CHECK_EQ(s.items[0].opcode, op::kCpWaitForIdle);
    CHECK(s.items[1].is_reg && s.items[1].reg == kRbCcuCntl && s.items[1].value == want.rb_ccu_cntl);
    CHECK(s.items[2].is_reg && s.items[2].reg == kRbCcuCntl);
  }
  GmemDevice tiny = d.gmem;
  tiny.gmem_bytes = 0;
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_ccu_placement(o, tiny, CcuMode::Gmem, false); });
}

void test_compute() {
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    ComputeProgramState ps{1, 2, 3, 4, 5, 6, 7};
    emit_compute_program_state(w, ps);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    const uint32_t order[] = {kSpCsConfig, kSpCsConstConfig, kSpCsWgeCntl, kSpCsWieCntl0, kSpCsWieCntl1, kSpPsWaveCntl, kSpCsCntl1};
    CHECK_EQ(s.items.size(), 7);
    for (uint32_t i = 0; i < 7 && i < s.items.size(); ++i) CHECK(s.items[i].reg == order[i] && s.items[i].value == i + 1);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    Dispatch d;
    d.local[0] = 64; d.local[1] = 2; d.local[2] = 1;
    d.groups[0] = 10; d.groups[1] = 3; d.groups[2] = 2;
    d.offset[0] = 5; d.offset[1] = 6; d.offset[2] = 7;
    d.dimensions = 2;
    emit_dispatch(w, d);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(s.ok);
    CHECK_EQ(s.items[0].opcode, op::kCpSetMarker);
    CHECK_EQ(s.items[0].payload[0] & 0xf, adreno_cs::enums::a6xx_marker::kRm6Compute);
    CHECK_EQ(s.reg(kSpCsNdrange0), kSpCsNdrange0_Kerneldim.place(2) | kSpCsNdrange0_Localsizex.place(63) | kSpCsNdrange0_Localsizey.place(1));
    CHECK_EQ(s.reg(kSpCsNdrange0 + 1), 640);
    CHECK_EQ(s.reg(kSpCsNdrange0 + 2), 5);
    CHECK_EQ(s.reg(kSpCsNdrange0 + 3), 6);
    CHECK_EQ(s.reg(kSpCsNdrange0 + 4), 6);
    CHECK_EQ(s.reg(kSpCsNdrange0 + 5), 2);
    CHECK_EQ(s.reg(kSpCsNdrange0 + 6), 7);
    CHECK_EQ(s.reg(kSpCsKernelGroupX), 1);
    CHECK_EQ(s.reg(kSpCsKernelGroupX + 2), 1);
    const int exec = s.find_packet(op::kCpExecCs);
    CHECK(exec > 0);
    CHECK(s.items[exec].payload == (std::vector<uint32_t>{0, 10, 3, 2}));
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    Dispatch d;
    d.local[0] = 1024; d.local[1] = 4; d.local[2] = 2;
    d.indirect = 0x1'0000'0004ull;
    emit_dispatch(w, d);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    const int exec = s.find_packet(op::kCpExecCsIndirect);
    CHECK(exec > 0 && s.find_packet(op::kCpExecCs) < 0);
    CHECK(s.items[exec].payload == (std::vector<uint32_t>{0, 4, 1, (1023u << 2) | (3u << 12) | (1u << 22)}));
  }
  auto refused = [](Dispatch d, int line) { expect_refused(line, [&](StreamWriter& o) { emit_dispatch(o, d); }); };
  Dispatch bad;
  bad.local[0] = 0; refused(bad, __LINE__);
  bad = Dispatch{}; bad.local[1] = 1025; refused(bad, __LINE__);
  bad = Dispatch{}; bad.groups[2] = 0; refused(bad, __LINE__);
  bad = Dispatch{}; bad.dimensions = 0; refused(bad, __LINE__);
  bad = Dispatch{}; bad.dimensions = 4; refused(bad, __LINE__);
  bad = Dispatch{}; bad.local[0] = 1024; bad.groups[0] = 0x400000; refused(bad, __LINE__);   // 2^32 invocations
  bad = Dispatch{}; bad.indirect = 0x1002; refused(bad, __LINE__);
}

void test_section16() {
  const StreamDevice gen1 = device(630), gen4 = device(660), a702 = device(702);
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_indirect_draw_prelude(w, *gen1.properties);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.items.size(), gen1.properties->indirect_draw_wfm_quirk ? 1 : 0);
    CHECK(gen1.properties->indirect_draw_wfm_quirk);
    if (!s.items.empty()) CHECK_EQ(s.items[0].opcode, op::kCpWaitForMe);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_indirect_draw_prelude(w, *gen4.properties);
    CHECK_EQ(list.count(), gen4.properties->indirect_draw_wfm_quirk ? 2 : 0);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_draw_auto_stride(w, 48);
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(s.reg(kPcAutoVertexStride), 48);
  }
  expect_refused(__LINE__, [](StreamWriter& o) { emit_draw_auto_stride(o, kPcAutoVertexStride_Value.mask() + 1); });

  PassContents zero_draws;
  zero_draws.indirect_multi_draw_with_zero_vertices_possible = true;
  PassContents predicated;
  predicated.conditional_rendering_starts_inside = true;
  CHECK(pass_needs_sysmem(*gen1.properties, zero_draws));
  CHECK(pass_needs_sysmem(*gen1.properties, predicated));
  CHECK(!pass_needs_sysmem(*gen1.properties, PassContents{}));
  if (a702.properties != nullptr) {
    CHECK(!pass_needs_sysmem(*a702.properties, zero_draws));
    CHECK(!pass_needs_sysmem(*a702.properties, predicated));
  }
}

void test_failed_writer_stays_failed() {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_barrier(w, Barrier{}, kTarget);
  CHECK(!w.ok());
  const uint64_t before = list.count();
  emit_event(w, Event::LrzClear);
  emit_state_restore(w, device(630), 0x1000);
  Dispatch d;
  emit_dispatch(w, d);
  CHECK(!w.ok());
  CHECK_EQ(list.count(), before);
}

}  // namespace

int main() {
  test_devices();
  test_events();
  test_barrier();
  test_blit_quirks();
  test_draw_state();
  test_state_restore();
  test_ccu();
  test_compute();
  test_section16();
  test_failed_writer_stays_failed();
  if (g_failed != 0) {
    printf("AdrenoA6xxCommandStreamTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxCommandStreamTest: all passed\n");
  return 0;
}
