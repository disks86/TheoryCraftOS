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

// PGRAPH host-side code against docs/Hardware/Nvidia/NV50Tesla.md 7.4, 9.3 and 14.3: the init sequence as an exact write list for the
// G80, GT200 and GT215 layouts (TP strides, TP slots beyond the chip's count, the three zcull variants), context-program checks, the TLB
// flush with and without the idle wait (busy units, idle timeout, flush timeout), and the interrupt handler: nothing pending, DATA_ERROR,
// every trap unit with its exact clearing writes, MP execution errors, the PROP CUDA access word, unknown trap bits and the final
// acknowledge with the PM3 flag.
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Gr.hpp"

using namespace hardware::nv_nv50;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Writes = std::vector<RegisterModel::Write>;
using G = Nv50GrStatus;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

hardware::nv_memfifo::NvMemFifoChip memfifo(uint16_t chipset) {
  hardware::nv_memfifo::NvMemFifoChip c;
  if (!hardware::nv_memfifo::nvmf_describe_chip(chipset, &c)) ++nv50test::g_failed;
  return c;
}

Writes init_head() {
  return {{0x40008c, 4},          {0x400804, 0xc0000000}, {0x406800, 0xc0000000}, {0x400c04, 0xc0000000},
          {0x401800, 0xc0000000}, {0x405018, 0xc0000000}, {0x402000, 0xc0000000}};
}
Writes init_tail(const std::vector<uint32_t>& program, Writes zcull) {
  Writes w = {{0x400108, 0xffffffff}, {0x400138, 0xffffffff}, {0x400100, 0xffffffff}, {0x40013c, 0xffffffff}, {0x400500, 0x00010001},
              {0x400324, 0}};
  for (uint32_t word : program) w.push_back({0x400328, word});
  for (uint32_t reg : {0x400824u, 0x400828u, 0x40082cu, 0x400830u, 0x40032cu, 0x400330u}) w.push_back({reg, 0});
  for (const auto& z : zcull) w.push_back(z);
  for (uint32_t i = 0; i < 8; ++i)
    for (uint32_t k = 0; k < 4; ++k) w.push_back({0x402c20 + i * 0x10 + k * 4, 0});
  return w;
}

void init() {
  const std::vector<uint32_t> program = {0x00100000 | (3u << 16) | 0x40, 0x0060000c};
  const ArrayView<const uint32_t> view(program.data(), program.size());
  {   // G80, TPs 0 and 1, plus bit 9 (beyond the 8 slots, ignored).
    RegisterModel bar0("bar0", kBar0);
    CHECK(nv50_gr_init(nv50test::chip(0x50), bar0, 0x0203, view) == G::Ok);
    Writes want = init_head();
    for (uint32_t tp : {0u, 1u})
      for (uint32_t base : {0x408900u, 0x408e08u, 0x408314u}) want.push_back({base + (tp << 12), 0xc0000000});
    const Writes tail = init_tail(program, {{0x402ca8, 0x800}});
    want.insert(want.end(), tail.begin(), tail.end());
    CHECK(bar0.wrote_exactly(want));
    CHECK(bar0.violations().empty());
  }
  {   // GT200: 0x800 stride, TP 9 is a real slot; zcull 0x802.
    RegisterModel bar0("bar0", kBar0);
    CHECK(nv50_gr_init(nv50test::chip(0xa0), bar0, 0x0201, view) == G::Ok);
    Writes want = init_head();
    for (uint32_t tp : {0u, 9u})
      for (uint32_t base : {0x408600u, 0x408708u, 0x40831cu}) want.push_back({base + (tp << 11), 0xc0000000});
    const Writes tail = init_tail(program, {{0x402ca8, 0x802}});
    want.insert(want.end(), tail.begin(), tail.end());
    CHECK(bar0.wrote_exactly(want));
  }
  {   // GT215: zcull 0x402cc0 = 0 then 0x402ca8 = 2. No TPs: no per-TP writes.
    RegisterModel bar0("bar0", kBar0);
    CHECK(nv50_gr_init(nv50test::chip(0xa3), bar0, 0, view) == G::Ok);
    Writes want = init_head();
    const Writes tail = init_tail(program, {{0x402cc0, 0}, {0x402ca8, 2}});
    want.insert(want.end(), tail.begin(), tail.end());
    CHECK(bar0.wrote_exactly(want));
  }
  {   // Context-program checks: nothing is written for a bad one.
    RegisterModel bar0("bar0", kBar0);
    std::vector<uint32_t> big(513, 0x0060000c);
    CHECK(nv50_gr_init(nv50test::chip(0x84), bar0, 1, ArrayView<const uint32_t>(big.data(), big.size())) == G::BadCtxprog);
    big.resize(512);
    CHECK(nv50_ctxprog_valid(ArrayView<const uint32_t>(big.data(), big.size())));
    big[100] = 0xff400000;   // an unpatched forward branch
    CHECK(nv50_gr_init(nv50test::chip(0x84), bar0, 1, ArrayView<const uint32_t>(big.data(), big.size())) == G::BadCtxprog);
    CHECK(bar0.write_count() == 0);
    CHECK(nv50_ctxprog_valid(ArrayView<const uint32_t>()));
  }
}

void units_idle() {
  CHECK(nv50_gr_units_idle(0, 0, 0));
  CHECK(!nv50_gr_units_idle(1, 0, 0));
  CHECK(!nv50_gr_units_idle(0, 1u << 12, 0));   // field 4 of 0x400384 (TPC_MP)
  CHECK(!nv50_gr_units_idle(0, 0, 1u << 21));   // field 7 of 0x400388 (ROP)
  CHECK(nv50_gr_units_idle(2, 3u << 3, 7u << 6));   // states other than 1 are not "busy"
  CHECK(!nv50_gr_units_idle(1u << 27, 0, 0));   // field 9
  CHECK(nv50_gr_units_idle(0xc0000000u, 0, 0));    // bits 31:30 are no field
}

void tlb_flush() {
  using hardware::nv_memfifo::NvMemFifoChip;
  {   // G80: a plain flush of client 0.
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(0x100c80).self_clearing(1, 2);
    CHECK(nv50_gr_tlb_flush(nv50test::chip(0x50), memfifo(0x50), bar0, time) == G::Ok);
    CHECK(bar0.wrote_exactly({{0x100c80, 1}}));
  }
  {   // G84: method intake off, wait for the units (busy twice), flush, intake on.
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(kGrFifoControl).reset_value(kGrFifoAccept);
    bar0.define(kGrStatusUnits0).script({1, 0});
    bar0.define(kGrStatusUnits1).script({0, 1u << 3, 0});
    bar0.define(0x100c80).self_clearing(1, 1);
    CHECK(nv50_gr_tlb_flush(nv50test::chip(0x84), memfifo(0x84), bar0, time) == G::Ok);
    CHECK(bar0.wrote_exactly({{kGrFifoControl, 0x00010000}, {0x100c80, 1}, {kGrFifoControl, 0x00010001}}));
    CHECK(bar0.read_count(kGrStatusUnits2) >= 3);
  }
  {   // MCP79/7A: no idle wait.
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(kGrStatusUnits0).reset_value(1);
    bar0.define(0x100c80).self_clearing(1);
    CHECK(nv50_gr_tlb_flush(nv50test::chip(0xac), memfifo(0xac), bar0, time) == G::Ok);
    CHECK(bar0.wrote_exactly({{0x100c80, 1}}) && bar0.read_count(kGrStatusUnits0) == 0);
  }
  {   // A unit stays busy: no flush, intake back on, 2 s waited.
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(kGrFifoControl).reset_value(kGrFifoAccept);
    bar0.define(kGrStatusUnits2).reset_value(1u << 9);
    CHECK(nv50_gr_tlb_flush(nv50test::chip(0x96), memfifo(0x96), bar0, time) == G::Timeout);
    CHECK(bar0.writes_to(0x100c80).empty() && bar0.peek(kGrFifoControl) == kGrFifoAccept);
    CHECK(time.total_delay_us() >= 2'000'000);
  }
  {   // The flush itself never finishes.
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(kGrFifoControl).reset_value(kGrFifoAccept);
    bar0.define(0x100c80).read_only(1).reset_value(1);
    CHECK(nv50_gr_tlb_flush(nv50test::chip(0xa0), memfifo(0xa0), bar0, time) == G::Timeout);
    CHECK(bar0.peek(kGrFifoControl) == kGrFifoAccept);
  }
  {   // A description of another generation.
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    CHECK(nv50_gr_tlb_flush(nv50test::chip(0x50), memfifo(0xc0), bar0, time) == G::Unsupported);
  }
}

void gr_board(RegisterModel& bar0) {
  bar0.define(kGrIntr).write_one_to_clear();
  bar0.define(kGrTrap).write_one_to_clear();
  bar0.define(kGrCtxCur).reset_value(0x80001234);
  bar0.define(kGrTrappedAddr).reset_value((5u << 16) | 0x1a04);
  bar0.define(kGrTrappedData).reset_value(0xdead);
  bar0.define(kGrTrappedClass).reset_value(0x8297);
}

void intr_basic() {
  const Nv50Chip g84 = nv50test::chip(0x84);
  RegisterModel bar0("bar0", kBar0);
  gr_board(bar0);
  Nv50GrInterrupt r;
  CHECK(!nv50_gr_intr(g84, bar0, 0x3, 0x3, &r) && bar0.write_count() == 0);
  // ILLEGAL_MTHD with a DATA_ERROR: reported, acknowledged.
  bar0.poke(kGrIntr, kGrIntrIllegalMthd | kGrIntrDataError);
  bar0.define(kGrDataError).reset_value(0x12);
  bar0.define(kGrCtxFlags0).reset_value(0x80000001);
  CHECK(nv50_gr_intr(g84, bar0, 0x3, 0x3, &r));
  CHECK(r.status == (kGrIntrIllegalMthd | kGrIntrDataError) && r.channel_instance == 0x1234 && r.subchannel == 5 && r.method == 0x1a04 &&
        r.data == 0xdead && r.object_class == 0x8297 && r.data_error && r.data_error_code == 0x12 && r.trap == 0);
  CHECK(r.reported == kGrIntrIllegalMthd);
  CHECK(bar0.wrote_exactly({{kGrIntr, kGrIntrIllegalMthd | kGrIntrDataError}, {kGrFifoControl, kGrFifoAccept}, {kGrCtxFlags0, 1}}));
  CHECK(bar0.peek(kGrIntr) == 0);
  CHECK(strcmp(nv50_gr_data_error_name(0x12), "RT_LINEAR_WITH_ZETA") == 0 && strcmp(nv50_gr_data_error_name(0x2e), "CP_NO_BLOCKDIM_LATCH") == 0);
  CHECK(strcmp(nv50_gr_data_error_name(0x01), "?") == 0);
  // Without PM3 set the flag word is not written.
  bar0.poke(kGrCtxFlags0, 0);
  bar0.poke(kGrIntr, kGrIntrNotify);
  bar0.clear_log();
  CHECK(nv50_gr_intr(g84, bar0, 0x3, 0x3, nullptr));
  CHECK(bar0.wrote_exactly({{kGrIntr, kGrIntrNotify}, {kGrFifoControl, kGrFifoAccept}}));
  CHECK(bar0.violations().empty());
}

void intr_unit_traps() {
  const Nv50Chip g84 = nv50test::chip(0x84);
  RegisterModel bar0("bar0", kBar0);
  gr_board(bar0);
  bar0.define(kGrDispatchTrap).reset_value(0x80000003);
  bar0.define(0x400808).reset_value(0x80031a04);
  bar0.define(0x40080c).reset_value(0x11);
  bar0.define(0x400810).reset_value(0x22);
  bar0.define(0x400848).reset_value(0x33);
  bar0.define(0x40084c).reset_value(0x44);
  bar0.define(0x40085c).reset_value(0x55);
  bar0.define(kGrDispatchCond).reset_value(0x43);
  bar0.define(kGrM2mfTrap).reset_value(0x6);
  for (uint32_t i = 0; i < 4; ++i) bar0.define(0x406804 + 4 * i).reset_value(0x100 + i);
  bar0.define(kGrVfetchTrap).reset_value(1);
  bar0.define(0x400c00).reset_value(0x200);
  bar0.define(kGrStrmoutTrap).reset_value(1);
  bar0.define(kGrCcacheTrap).reset_value(1);
  bar0.define(kGrClipidTrap).reset_value(0x77);
  bar0.poke(kGrIntr, kGrIntrTrap);
  bar0.poke(kGrTrap, 0x3f | 0x400);   // the six unit traps and one unknown bit
  Nv50GrInterrupt r;
  CHECK(nv50_gr_intr(g84, bar0, 0, 0, &r));
  CHECK(r.trap == 0x43f && r.unknown_traps == 0x400 && r.reported == 0);
  CHECK(r.dispatch_status == 3 && r.dispatch_method_fault && r.dispatch_method == 0x80031a04 && r.dispatch_data[0] == 0x11 &&
        r.dispatch_data[1] == 0x22 && r.dispatch_848 == 0x33 && r.dispatch_query_fault && r.query_address == 0x44 && r.query_data == 0x55);
  CHECK(r.m2mf.status == 6 && r.m2mf.detail[0] == 0x100 && r.m2mf.detail[3] == 0x103 && r.vfetch.status == 1 && r.vfetch.detail[0] == 0x200);
  CHECK(r.strmout.status == 1 && r.ccache.status == 1 && r.clipid_status == 0x77);
  const Writes want = {
      {kGrFifoControl, 0},      {0x400808, 0},           {kGrDispatchCond, 3},    {0x400848, 0},           {0x40084c, 0},
      {kGrDispatchTrap, 0xc0000000}, {kGrTrap, 0x001},   {kGrDisable, 2},         {kGrDisable, 0},         {kGrM2mfTrap, 0xc0000000},
      {kGrTrap, 0x002},         {kGrVfetchTrap, 0xc0000000}, {kGrTrap, 0x004},    {kGrDisable, 0x80},      {kGrDisable, 0},
      {kGrStrmoutTrap, 0xc0000000}, {kGrTrap, 0x008},    {kGrCcacheTrap, 0xc0000000}, {kGrTrap, 0x010},    {kGrClipidTrap, 0xc0000000},
      {kGrTrap, 0x020},         {kGrTrap, 0x400},        {kGrIntr, kGrIntrTrap},  {kGrFifoControl, kGrFifoAccept}};
  CHECK(bar0.wrote_exactly(want));
  CHECK(bar0.peek(kGrTrap) == 0 && bar0.peek(kGrIntr) == 0);
  CHECK(strcmp(nv50_gr_trap_name(kGrTrapProp), "PROP") == 0 && strcmp(nv50_gr_trap_name(0x400), "?") == 0 &&
        strcmp(nv50_gr_trap_name(3), "?") == 0 && strcmp(nv50_gr_trap_name(0), "?") == 0);
  // DISPATCH with only the query bit: the method registers are left alone.
  bar0.poke(kGrDispatchTrap, 0x2);
  bar0.poke(kGrIntr, kGrIntrTrap);
  bar0.poke(kGrTrap, kGrTrapDispatch);
  bar0.clear_log();
  CHECK(nv50_gr_intr(g84, bar0, 0, 0, &r) && !r.dispatch_method_fault && r.dispatch_query_fault);
  CHECK(bar0.wrote_exactly({{kGrFifoControl, 0}, {0x40084c, 0}, {kGrDispatchTrap, 0xc0000000}, {kGrTrap, 1}, {kGrIntr, kGrIntrTrap},
                            {kGrFifoControl, kGrFifoAccept}}));
  CHECK(bar0.violations().empty());
}

void intr_tp_traps(uint16_t chipset) {
  const Nv50Chip c = nv50test::chip(chipset);
  const uint32_t shift = c.tp_shift;
  RegisterModel bar0("bar0", kBar0);
  gr_board(bar0);
  // TP 1: texture fault; TP 2: MP error on MP 1 and a stack limit; TP 2: PROP CUDA global read; TP 3 (not enabled): would trap.
  bar0.define(c.tex_trap + (1u << shift)).reset_value(0x2);
  for (uint32_t i = 1; i <= 4; ++i) bar0.define(c.tex_trap + (1u << shift) + 4 * i).reset_value(0x1000 + i);
  bar0.define(c.mp_trap + (2u << shift)).reset_value((1u << 17) | (1u << 6));
  const uint32_t mp1 = c.mp_block + (2u << shift) + (1u << 7);
  bar0.define(mp1 + 0x10).reset_value(0xabc);
  bar0.define(mp1 + 0x14).reset_value(0x10);   // INVALID_OPCODE
  bar0.define(mp1 + 0x24).reset_value(0x07001234);
  bar0.define(mp1 + 0x70).reset_value(0x10000001);
  bar0.define(mp1 + 0x74).reset_value(0x20000002);
  const uint32_t prop = c.prop_trap + (2u << shift);
  bar0.define(prop).reset_value(1u << 7);
  bar0.define(prop + 0x08).reset_value(0x89abc000);
  bar0.define(prop + 0x0c).reset_value(0x12);
  bar0.define(prop + 0x10).reset_value(0x80000000u | (0x15u << 24));
  bar0.define(c.tex_trap + (3u << shift)).reset_value(0x2);
  bar0.poke(kGrIntr, kGrIntrTrap);
  bar0.poke(kGrTrap, kGrTrapTexture | kGrTrapMp | kGrTrapProp);
  Nv50GrInterrupt r;
  CHECK(nv50_gr_intr(c, bar0, 0x0007, 0x3, &r));
  CHECK(r.texture[1].status == 2 && r.texture[1].detail[0] == 0x1001 && r.texture[1].detail[3] == 0x1004 && r.texture[0].status == 0 &&
        r.texture[3].status == 0);
  CHECK(r.mp[2].status == ((1u << 17) | (1u << 6)) && r.mp_error_count == 1);
  CHECK(r.mp_errors[0].tp == 2 && r.mp_errors[0].mp == 1 && r.mp_errors[0].status == 0x10 && r.mp_errors[0].pc == 0x001234 &&
        r.mp_errors[0].warp == 7 && r.mp_errors[0].instruction[0] == 0x10000001 && r.mp_errors[0].instruction[1] == 0x20000002);
  CHECK(r.prop[2].status == (1u << 7) && r.prop_fault[2].address == 0x1289abc000ull &&
        r.prop_fault[2].cuda == Nv50GrCudaAccess::GlobalRead && r.prop_fault[2].low_bits == 0x15);
  const Writes want = {{c.tex_trap + (1u << shift), 0xc0000000}, {kGrTrap, kGrTrapTexture}, {mp1 + 0x10, 0xabc}, {mp1 + 0x14, 0},
                       {c.mp_trap + (2u << shift), 0xc0000000}, {kGrTrap, kGrTrapMp},     {prop, 0xc0000000},   {kGrTrap, kGrTrapProp},
                       {kGrIntr, kGrIntrTrap},                  {kGrFifoControl, kGrFifoAccept}};
  CHECK(bar0.wrote_exactly(want));
  CHECK(bar0.read_count(c.tex_trap + (3u << shift)) == 0);   // TP 3 is not enabled
  // A CUDA global write.
  bar0.poke(prop, 1u << 7);
  bar0.poke(prop + 0x10, 0x4 | (0x1bu << 7));
  bar0.poke(kGrIntr, kGrIntrTrap);
  bar0.poke(kGrTrap, kGrTrapProp);
  CHECK(nv50_gr_intr(c, bar0, 0x0004, 0x3, &r));
  CHECK(r.prop_fault[2].cuda == Nv50GrCudaAccess::GlobalWrite && r.prop_fault[2].low_bits == 0x1b);
  // A PROP fault without CUDA_FAULT carries no access kind.
  bar0.poke(prop, 1u << 6);
  bar0.poke(kGrIntr, kGrIntrTrap);
  bar0.poke(kGrTrap, kGrTrapProp);
  CHECK(nv50_gr_intr(c, bar0, 0x0004, 0x3, &r) && r.prop_fault[2].cuda == Nv50GrCudaAccess::None);
  CHECK(bar0.violations().empty());
}

void intr_many_mp_errors() {
  // Every MP of 16 TPs reports an error: the report keeps 64 and every MP is still cleared.
  const Nv50Chip c = nv50test::chip(0xa0);
  RegisterModel bar0("bar0", kBar0);
  gr_board(bar0);
  for (uint32_t tp = 0; tp < 16; ++tp) {
    bar0.define(c.mp_trap + (tp << c.tp_shift)).reset_value(1u << 16);
    for (uint32_t mp = 0; mp < 4; ++mp) bar0.define(c.mp_block + (tp << c.tp_shift) + (mp << 7) + 0x14).reset_value(1);
  }
  bar0.poke(kGrIntr, kGrIntrTrap);
  bar0.poke(kGrTrap, kGrTrapMp);
  Nv50GrInterrupt r;
  CHECK(nv50_gr_intr(c, bar0, 0xffff, 0xf, &r));
  CHECK(r.mp_error_count == 64);
  for (uint32_t tp = 0; tp < 16; ++tp)
    for (uint32_t mp = 0; mp < 4; ++mp) CHECK(bar0.peek(c.mp_block + (tp << c.tp_shift) + (mp << 7) + 0x14) == 0);
}

}  // namespace

int main() {
  init();
  units_idle();
  tlb_flush();
  intr_basic();
  intr_unit_traps();
  intr_tp_traps(0x84);
  intr_tp_traps(0xa0);
  intr_many_mp_errors();
  return nv50test::report("Nv50GrTest");
}
