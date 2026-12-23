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

// The VBIF (DisplayMdpDpu.md 5.14) against register models: memory types, the OT limit sequence (write gather, limit field, halt
// request, acknowledge poll, unconditional halt clear) including the halt timeout on the fake clock and the client clock forced in
// the TOP model around the halt, the dynamic OT table, the QoS remap registers and the error clear.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayVbif.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static void test_memory_types() {
  const Catalog& c = *find_catalog(4, 0);   // 14 clients of type 3
  RegisterModel vbif("vbif", 0x1040);
  vbif.define(0x160).reset_value(0x88888888u);   // bit 3 of each nibble is not the field
  FakeDriverTime time;
  Vbif v(vbif, *c.vbif, time);
  v.init_memory_types();
  CHECK(vbif.peek(0x160) == 0xbbbbbbbbu && vbif.peek(0x164) == 0x00333333u);
  CHECK(vbif.writes_to(0x160).size() == 8 && vbif.writes_to(0x164).size() == 6);
  // SM8550: 16 clients, CONF1 full.
  const Catalog& c9 = *find_catalog(9, 0);
  RegisterModel vbif9("vbif", 0x1040);
  Vbif v9(vbif9, *c9.vbif, time);
  v9.init_memory_types();
  CHECK(vbif9.peek(0x164) == 0x33333333u && vbif.violations().empty());
}

static void test_ot_limit() {
  const Catalog& c = *find_catalog(3, 0);   // MSM8998: default limits 32/32, halt timeout 16384 us, dynamic OT
  const VbifConfig& cfg = *c.vbif;
  CHECK(cfg.default_ot_rd_limit == 32 && cfg.xin_halt_timeout_us == 16384);
  // A read client, xin 5: IN_RD_LIM_CONF1 bits [15:8]; the halt is acknowledged on the second poll.
  {
    RegisterModel vbif("vbif", 0x1040);
    FakeDriverTime time;
    vbif.define(0x0b4).reset_value(0x11000022u);
    vbif.define(0x204).script({0, 1u << 5});
    Vbif v(vbif, cfg, time);
    CHECK(v.set_ot_limit({5, false, false, 0, 0, 0}, nullptr, ClockClientRef{}) == OtResult::Updated);
    CHECK(vbif.wrote_exactly({{0x0b4, 0x11002022u}, {0x200, 1u << 5}, {0x200, 0}}));
    CHECK(time.total_delay_us() == 500);
    // Same limit again: nothing written.
    vbif.clear_log();
    CHECK(v.set_ot_limit({5, false, false, 0, 0, 0}, nullptr, ClockClientRef{}) == OtResult::Unchanged && vbif.write_count() == 0);
  }
  // A write client: WRITE_GATHER_EN first, IN_WR_LIM_CONF; halt never acknowledged -> HaltTimeout, halt request cleared anyway.
  {
    RegisterModel vbif("vbif", 0x1040);
    FakeDriverTime time;
    vbif.define(0x0ac).reset_value(0x1);
    Vbif v(vbif, cfg, time);
    CHECK(v.set_ot_limit({10, true, false, 0, 0, 0}, nullptr, ClockClientRef{}) == OtResult::HaltTimeout);
    CHECK(vbif.wrote_exactly({{0x0ac, 0x401}, {0x0c8, 32u << 16}, {0x200, 1u << 10}, {0x200, 0}}));
    CHECK(time.total_delay_us() >= 16384 && time.total_delay_us() < 16384 + 1000);
    CHECK(vbif.peek(0x200) == 0);
  }
  // The client clock forced on in the TOP around the halt and released after (SDM845-style TOP control of the client).
  {
    const Catalog& c845 = *find_catalog(4, 0);
    RegisterModel mdp("mdp", 0x200000);
    RegisterModel vbif("vbif", 0x1040);
    FakeDriverTime time;
    vbif.define(0x204).reset_value(0xffff);
    Top top(mdp, c845);
    Vbif v(vbif, cfg, time);
    CHECK(v.set_ot_limit({0, false, false, 0, 0, 0}, &top, ClockClientRef::for_sspp(SsppId::Vig0)) == OtResult::Updated);
    CHECK(mdp.wrote_exactly({{0x2ac, 1}, {0x2ac, 0}}) && mdp.peek(0x2ac) == 0);
    // Already forced by someone else: left on.
    mdp.poke(0x2ac, 1);
    mdp.clear_log();
    vbif.poke(0x0b0, 0);
    CHECK(v.set_ot_limit({0, false, false, 0, 0, 0}, &top, ClockClientRef::for_sspp(SsppId::Vig0)) == OtResult::Updated);
    CHECK(mdp.write_count() == 0 && mdp.peek(0x2ac) == 1);
    // A client without a force control: no forcing, still updated.
    vbif.poke(0x0b0, 0);
    CHECK(v.set_ot_limit({0, false, false, 0, 0, 0}, &top, ClockClientRef::for_wb(2)) == OtResult::Updated);
  }
  // Limit 0 (SDM845 defaults): nothing but the write gather bit.
  {
    const Catalog& c845 = *find_catalog(4, 0);
    RegisterModel vbif("vbif", 0x1040);
    FakeDriverTime time;
    Vbif v(vbif, *c845.vbif, time);
    CHECK(v.set_ot_limit({3, true, false, 0, 0, 0}, nullptr, ClockClientRef{}) == OtResult::Unchanged);
    CHECK(vbif.wrote_exactly({{0x0ac, 1u << 3}}));
    CHECK(v.set_ot_limit({16, false, false, 0, 0, 0}, nullptr, ClockClientRef{}) == OtResult::BadClient);
  }
  // Dynamic OT for writeback to a display: the first entry whose pixel rate is not exceeded.
  {
    RegisterModel vbif("vbif", 0x1040);
    FakeDriverTime time;
    Vbif v(vbif, cfg, time);
    CHECK(v.ot_limit_for({0, true, true, 1920, 1080, 30}) == 2);     // 62208000
    CHECK(v.ot_limit_for({0, true, true, 1920, 1080, 31}) == 4);
    CHECK(v.ot_limit_for({0, false, true, 3840, 2160, 30}) == 16);   // 248832000
    CHECK(v.ot_limit_for({0, false, true, 3840, 2160, 60}) == 32);   // beyond the table: the default
    CHECK(v.ot_limit_for({0, false, false, 1920, 1080, 30}) == 32);  // not WFD
    // SDM845 has no dynamic OT feature.
    Vbif v845(vbif, *find_catalog(4, 0)->vbif, time);
    CHECK(v845.ot_limit_for({0, true, true, 1920, 1080, 30}) == 0);
  }
}

static void test_qos_remap_and_errors() {
  const Catalog& c = *find_catalog(4, 0);   // RT {3,3,4,4,5,5,6,6}, remap size 0x40
  RegisterModel vbif("vbif", 0x1040);
  FakeDriverTime time;
  Vbif v(vbif, *c.vbif, time);
  CHECK(v.set_qos_remap(9, true, nullptr, ClockClientRef{}) == BlockError::None);   // xin 9: high register, shift 4
  const std::vector<uint64_t> level7 = vbif.writes_to(0x550 + 8 * 7 + 4);
  CHECK(level7.size() == 1 && level7[0] == 6u << 4);
  CHECK(vbif.peek(0x550 + 4) == 3u << 4 && vbif.peek(0x550 + 0x40 + 4) == 3u << 4 && vbif.peek(0x550 + 0x40 + 8 * 7 + 4) == 6u << 4);
  CHECK(vbif.write_count() == 16);
  CHECK(v.set_qos_remap(2, false, nullptr, ClockClientRef{}) == BlockError::None && vbif.peek(0x550 + 8 * 3) == 3u << 8);
  CHECK(v.set_qos_remap(16, true, nullptr, ClockClientRef{}) == BlockError::BadArgument);
  // MSM8998 (remap size 0x20, 4 levels): xin 0 level 1 = 2.
  RegisterModel vbif8("vbif", 0x1040);
  Vbif v8(vbif8, *find_catalog(3, 0)->vbif, time);
  CHECK(v8.set_qos_remap(0, true, nullptr, ClockClientRef{}) == BlockError::None && vbif8.peek(0x558) == 2 && vbif8.peek(0x578) == 2);
  CHECK(vbif8.write_count() == 8);
  // A VBIF without the remap feature.
  for (const Catalog& any : catalogs()) {
    if (any.vbif->features & feature::kVbifQosRemap) continue;
    Vbif none(vbif8, *any.vbif, time);
    CHECK(none.set_qos_remap(0, true, nullptr, ClockClientRef{}) == BlockError::Unsupported);
  }

  vbif.define(0x190).reset_value(0x5);
  vbif.define(0x194).reset_value(0x9);
  vbif.clear_log();
  const VbifErrors errors = v.clear_errors();
  CHECK(errors.pending == 5 && errors.source == 9 && vbif.wrote_exactly({{0x19c, 0xffffffffu}}));
}

int main() {
  test_memory_types();
  test_ot_limit();
  test_qos_remap_and_errors();
  if (g_failed != 0) {
    printf("QcomDisplayVbifTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayVbifTest: all passed\n");
  return 0;
}
