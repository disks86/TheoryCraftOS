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

// The Gen8 device table, engines, features and limits (docs/Hardware/Intel/Gen8Broadwell.md 1.1 to 1.3, 5.1) and the fuse decoding,
// R_PWR_CLK_STATE and thread fields (5.9, 11.5, 11.6), including reads through the uncore against the register model, a dead device
// and a well that never wakes.
#include <stdio.h>
#include "FakeIntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Topology.hpp"

using namespace hardware::intel_gen8;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_device_table() {
  CHECK(gen8_device_count() == 28);
  uint32_t bdw = 0, chv = 0;
  for (uint32_t i = 0; i < gen8_device_count(); ++i) {
    const Gen8DeviceInfo& d = gen8_device_at(i);
    CHECK(gen8_find_device(d.device_id) == &d);
    if (d.platform == Gen8Platform::Broadwell) {
      ++bdw;
      // 1.1: bits 5:4 give the GT level, the low nibble the form factor.
      const uint32_t level = (d.device_id >> 4) & 3;
      CHECK(static_cast<uint32_t>(d.gt) == level);
      CHECK((d.device_id & 0xFFC0) == 0x1600);
    } else {
      ++chv;
      CHECK(d.device_id >= 0x22b0 && d.device_id <= 0x22b3);
      CHECK(d.form_factor == Gen8FormFactor::SoC);
    }
  }
  CHECK(bdw == 24 && chv == 4);
  CHECK(gen8_find_device(0x1916) == nullptr);   // Skylake
  CHECK(gen8_find_device(0x1600) == nullptr);
  CHECK(gen8_find_device(0x22b4) == nullptr);

  const Gen8DeviceInfo* hd5500 = gen8_find_device(0x1616);
  CHECK(hd5500 && hd5500->gt == Gen8Gt::Gt2 && hd5500->form_factor == Gen8FormFactor::Ult);
  CHECK(hd5500 && hd5500->max_slices * hd5500->max_subslices_per_slice * hd5500->max_eus_per_subslice == 24);
  const Gen8DeviceInfo* iris = gen8_find_device(0x1622);
  CHECK(iris && iris->gt == Gen8Gt::Gt3 && iris->has_vcs1);
  CHECK(iris && iris->max_slices * iris->max_subslices_per_slice * iris->max_eus_per_subslice == 48);
  const Gen8DeviceInfo* gt1 = gen8_find_device(0x1606);
  CHECK(gt1 && gt1->max_slices * gt1->max_subslices_per_slice * gt1->max_eus_per_subslice == 12);
  const Gen8DeviceInfo* reserved = gen8_find_device(0x163e);
  CHECK(reserved && reserved->gt == Gen8Gt::Reserved && reserved->gt_level == 3 && !reserved->has_vcs1);
  const Gen8DeviceInfo* braswell = gen8_find_device(0x22b1);
  CHECK(braswell && braswell->max_subslices_per_slice * braswell->max_eus_per_subslice == 16);
  CHECK(gen8_find_device(0x160e)->form_factor == Gen8FormFactor::Ulx);
  CHECK(gen8_find_device(0x161a)->form_factor == Gen8FormFactor::Server);
  CHECK(gen8_find_device(0x162d)->form_factor == Gen8FormFactor::Workstation);
  CHECK(gen8_find_device(0x162b)->form_factor == Gen8FormFactor::UltIris);
}

void test_engines() {
  const Gen8EngineInfo& rcs = gen8_engine_info(Gen8Engine::Rcs);
  CHECK(rcs.base == 0x2000 && rcs.reset_bit == 2 && rcs.interrupt_bank == 0 && rcs.interrupt_shift == 0 && rcs.tlb_control == 0x4260);
  const Gen8EngineInfo& vcs1 = gen8_engine_info(Gen8Engine::Vcs1);
  CHECK(vcs1.base == 0x1c000 && vcs1.reset_bit == (1u << 7) && vcs1.interrupt_bank == 1 && vcs1.interrupt_shift == 16);
  CHECK(vcs1.engine_class == EngineClass::Video && vcs1.instance == 1);
  const Gen8EngineInfo& bcs = gen8_engine_info(Gen8Engine::Bcs);
  CHECK(bcs.base == 0x22000 && bcs.reset_bit == 8 && bcs.interrupt_shift == 16 && bcs.cherryview_domain == Gen8ForcewakeDomain::Render);
  const Gen8EngineInfo& vecs = gen8_engine_info(Gen8Engine::Vecs);
  CHECK(vecs.base == 0x1a000 && vecs.reset_bit == 16 && vecs.interrupt_bank == 3 && vecs.cherryview_domain == Gen8ForcewakeDomain::Media);

  const Gen8DeviceInfo& gt2 = *gen8_find_device(0x1616);
  const Gen8DeviceInfo& gt3 = *gen8_find_device(0x1626);
  CHECK(!gen8_has_engine(gt2, Gen8Engine::Vcs1) && gen8_has_engine(gt3, Gen8Engine::Vcs1));
  CHECK(!gen8_has_engine(gt2, Gen8Engine::Count));
  const Gen8EngineClasses c = gen8_engine_classes(gen8_engines(gt3));
  CHECK(c.render == 1 && c.video == 3 && c.video_enhance == 1 && c.copy == 1);
  const Gen8EngineClasses c2 = gen8_engine_classes(gen8_engines(gt2));
  CHECK(c2.video == 1);
  CHECK(gen8_engine_name(Gen8Engine::Count)[0] == 'u');
}

void test_features_and_limits() {
  const Gen8DeviceInfo& bdw = *gen8_find_device(0x1616);
  const Gen8DeviceInfo& chv = *gen8_find_device(0x22b0);
  const Gen8Features fb = gen8_features(bdw), fc = gen8_features(chv);
  CHECK(fb.ppgtt_levels == 4 && fb.ppgtt_address_bits == 48 && fb.has_llc && fb.forcewake_domains == 1 && fb.mesa_platform_id == 11);
  CHECK(fc.ppgtt_levels == 3 && fc.ppgtt_address_bits == 32 && !fc.has_llc && fc.forcewake_domains == 2 && fc.mesa_platform_id == 13);
  CHECK(fc.frequency_through_punit && !fb.frequency_through_punit);

  const Gen8Limits l1 = gen8_limits(*gen8_find_device(0x1602));
  const Gen8Limits l2 = gen8_limits(bdw);
  const Gen8Limits l3 = gen8_limits(*gen8_find_device(0x162a));
  const Gen8Limits lc = gen8_limits(chv);
  CHECK(l1.l3_banks == 2 && l2.l3_banks == 4 && l3.l3_banks == 8 && lc.l3_banks == 2);
  CHECK(l1.max_cs_threads_per_subslice == 42 && l2.max_cs_threads_per_subslice == 56 && l3.max_cs_threads_per_subslice == 56 &&
        lc.max_cs_threads_per_subslice == 42);
  CHECK(l1.max_urb_entries[3] == 690 && l2.max_urb_entries[3] == 960 && lc.max_urb_entries[0] == 640);
  CHECK(l2.min_urb_entries[0] == 64 && lc.min_urb_entries[1] == 1);
  CHECK(lc.max_vs_threads == 80 && lc.max_ps_threads == 128 && l2.max_ps_threads == 384);

  const Gen8ThreadFields f = thread_fields(l2);
  CHECK(f.vs == 503 && f.gs == 251 && f.ps_per_psd == 62);

  const hardware::intel_mem::IntelMemDevice d = gen8_mem_device(bdw, 9, true);
  CHECK(d.platform == Platform::Broadwell && d.has_edram && d.mobile && d.revision == 9);
  const hardware::intel_mem::IntelMemDevice dc = gen8_mem_device(chv, 0, true);
  CHECK(dc.platform == Platform::Cherryview && !dc.has_edram);
  CHECK(!gen8_mem_device(*gen8_find_device(0x161a), 0, false).mobile);
}

void test_fuses() {
  Gen8Topology t;
  // GT2: slice 0 enabled, no subslice disabled, no EU disabled.
  CHECK(decode_broadwell(1u << 25, 0, 0, 0, &t) == MemStatus::Ok);
  CHECK(t.slices == 1 && t.subslices == 3 && t.eus == 24 && t.max_eus_per_subslice == 8 && t.uniform && !t.slice_power_gating);
  // GT3: slices 0 and 1, subslice 2 disabled, slice 1 subslice 0 loses two EUs (bits 24, 25 of EU_DISABLE0).
  CHECK(decode_broadwell((3u << 25) | (4u << 21), 0x03000000u, 0, 0, &t) == MemStatus::Ok);
  CHECK(t.slices == 2 && t.subslices == 4 && t.eus == 30 && !t.uniform && t.slice_power_gating);
  CHECK(t.eu_mask[1][0] == 0xFC && t.subslice_mask[1] == 3);
  // Slice 2 from EU_DISABLE1 high and EU_DISABLE2 low.
  CHECK(decode_broadwell(4u << 25, 0, 0xFFFF0000u, 0, &t) == MemStatus::Ok);
  CHECK(t.subslice_mask[2] == 0x4 && t.eus == 8);   // subslices 0 and 1 of slice 2 have no EU left
  CHECK(decode_broadwell(4u << 25, 0, 0xFFFF0000u, 0x0Fu, &t) == MemStatus::Ok);
  CHECK(t.eu_mask[2][2] == 0xF0 && t.eus == 4);
  CHECK(decode_broadwell(4u << 25, 0, 0xFFFF0000u, 0xFFu, &t) == MemStatus::Invalid);
  // Nothing left, dead.
  CHECK(decode_broadwell(0, 0, 0, 0, &t) == MemStatus::Invalid);
  CHECK(decode_broadwell(1u << 25 | 7u << 21, 0, 0, 0, &t) == MemStatus::Invalid);
  CHECK(decode_broadwell(0xFFFFFFFFu, 0, 0, 0, &t) == MemStatus::Dead);

  // Cherryview: both subslices, ss0 row 1 loses 2 EUs.
  CHECK(decode_cherryview(0x3u << 20, &t) == MemStatus::Ok);
  CHECK(t.subslices == 2 && t.eus == 14 && t.subslice_power_gating && t.eu_power_gating);
  CHECK(decode_cherryview(1u << 11, &t) == MemStatus::Ok);
  CHECK(t.subslices == 1 && t.eus == 8 && !t.subslice_power_gating);
  CHECK(decode_cherryview((1u << 11) | (0xFCu << 16), &t) == MemStatus::Ok);
  CHECK(t.eus == 2 && !t.eu_power_gating);
  CHECK(decode_cherryview(3u << 10, &t) == MemStatus::Invalid);
  CHECK(decode_cherryview(0xFFFFFFFFu, &t) == MemStatus::Dead);
}

void test_read_topology() {
  {
    drivertest::IntelGen8Rig rig(0x1626);
    rig.gt.regs.poke(0x9120, (1u << 25));
    rig.gt.regs.poke(0x9134, 0x00000100u);   // slice 0 subslice 1 EU 0 off
    rig.gt.regs.poke(0x120010, 1);           // eDRAM
    Gen8Topology t;
    CHECK(read_topology(rig.uncore, rig.info, &t) == MemStatus::Ok);
    CHECK(t.eus == 23 && t.has_edram);
    CHECK(rig.gt.regs.violations().empty());
  }
  {
    drivertest::IntelGen8Rig rig(0x22b0);
    rig.gt.regs.poke(0x182168, 1u << 10);
    Gen8Topology t;
    CHECK(read_topology(rig.uncore, rig.info, &t) == MemStatus::Ok);
    CHECK(t.subslices == 1 && t.subslice_mask[0] == 2);
    CHECK(compute_threads_per_subslice(rig.info, t, Gen8ComputeThreadPolicy::Mainline) == 42);
    CHECK(compute_threads_per_subslice(rig.info, t, Gen8ComputeThreadPolicy::Topology) == 56);
    CHECK(vfe_max_threads(42, t) == 41);
  }
  {
    drivertest::IntelGen8Rig rig(0x1616);
    rig.gt.regs.set_dead(true);
    Gen8Topology t;
    const MemStatus s = read_topology(rig.uncore, rig.info, &t);
    CHECK(s == MemStatus::Dead || s == MemStatus::NoWake);
  }
  {
    drivertest::IntelGen8Rig rig(0x1616);
    rig.gt.wells_answer = false;
    Gen8Topology t;
    CHECK(read_topology(rig.uncore, rig.info, &t) == MemStatus::NoWake);
  }
}

void test_power_clock_state() {
  Gen8Topology t;
  CHECK(decode_cherryview(0, &t) == MemStatus::Ok);
  uint32_t v = 1;
  CHECK(encode_power_clock_state(t, {}, &v) == MemStatus::Ok && v == 0);
  CHECK(encode_power_clock_state(t, {1, 1, 4, 8}, &v) == MemStatus::Ok);
  CHECK(v == ((1u << 31) | (1u << 18) | (1u << 15) | (1u << 11) | (1u << 8) | (8u << 4) | 4u));
  CHECK(encode_power_clock_state(t, {0, 0, 2, 2}, &v) == MemStatus::Ok && v == ((1u << 31) | (2u << 4) | 2u));
  CHECK(encode_power_clock_state(t, {2, 0, 0, 0}, &v) == MemStatus::BadArgument);   // one slice only
  CHECK(encode_power_clock_state(t, {0, 3, 0, 0}, &v) == MemStatus::BadArgument);   // two subslices
  CHECK(encode_power_clock_state(t, {0, 0, 5, 4}, &v) == MemStatus::BadArgument);   // min > max
  CHECK(encode_power_clock_state(t, {0, 0, 0, 9}, &v) == MemStatus::BadArgument);   // more EUs than a subslice has
  Gen8Topology empty;
  CHECK(vfe_max_threads(56, empty) == 0);
}

}  // namespace

int main() {
  test_device_table();
  test_engines();
  test_features_and_limits();
  test_fuses();
  test_read_topology();
  test_power_clock_state();
  if (g_failed) {
    printf("IntelGen8IdentityTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8IdentityTest: all passed\n");
  return 0;
}
