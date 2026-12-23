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
// GT set-up pieces of Xe2Xe3.md: the sequence workarounds of 16.1 and 16.2 (IntelXe2Quirks), the engine defaults and the idle-delay
// adjustment of 7.5 (IntelXe2EngineSetup), the workaround steps of 7.2 (IntelXe2GtSteps) and the cache flushes of 9.7
// (IntelXe2Flush), against the register and steering model of tests/FakeIntelXe2Device.hpp. Expected values are worked out here from
// the document's tables.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2EngineSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Flush.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GtSteps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kMedia = 0x380000;

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media, uint8_t graphics_rev = 0, uint8_t media_rev = 0,
                        uint8_t pci_rev = 0) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  CHECK(identify(pci, pci_rev, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, graphics_rev),
                 FakeIntelXe2Device::gmd(media / 100, media % 100, media_rev), &id) == IdentifyStatus::Ok);
  return id;
}

// --- 16.1, 16.2

void test_quirks() {
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  const Xe2Identity ptl_a = identity_of(0xB080, 3000, 3000, 0, kStepA0);
  const Xe2Identity ptl_b = identity_of(0xB080, 3000, 3000, 0, kStepB0);
  const Xe2Identity nvlp_a = identity_of(0xD750, 3510, 3500, kStepA0, 0, 0);
  const Xe2Identity nvlp_b = identity_of(0xD750, 3510, 3500, kStepB0, 0, 4);
  const Xe2Identity cri = identity_of(0x674C, 3511, 3503);

  Xe2DeviceWorkarounds d = device_workarounds(lnl);
  CHECK(d.dummy_read_writes_15015404425 && d.display_ggtt_22019338487 && !d.min_frequency_1200_14022085890);
  d = device_workarounds(bmg);
  CHECK(!d.dummy_read_writes_15015404425 && d.min_frequency_1200_14022085890 && !d.l2_compute_side_14026539277);
  CHECK(device_workarounds(ptl_a).dummy_read_writes_15015404425 && !device_workarounds(ptl_b).dummy_read_writes_15015404425);
  CHECK(device_workarounds(nvlp_a).l2_compute_side_14026539277 && !device_workarounds(nvlp_b).l2_compute_side_14026539277);
  d = device_workarounds(cri);
  CHECK(d.mert_buffer_in_lmem_14026633728 && d.mert_mpec8_only_14026746987 && d.refuse_latency_measure_14026779378);
  CHECK(!device_workarounds(lnl).mert_buffer_in_lmem_14026633728);
  CHECK(!device_workarounds(Xe2Identity{}).dummy_read_writes_15015404425);

  // Lunar Lake: graphics 20.04, media 20.00.
  Xe2GtWorkarounds g = gt_workarounds(lnl, Gt::Primary);
  CHECK(g.gsc_load_all_wells_14018094691 && !g.ggtt_dummy_writes_22019338487 && !g.l2_ways_16023588340);
  CHECK(g.render_image_state_14019789679 && g.idle_delay_below_maxcnt_16023105232 && g.idle_delay_min_14025941587);
  CHECK(g.guc_quiesce_before_reset_14025883347 && g.guc_flag_900e_14025515070 && !g.eu_stall_handshake_14027054324);
  Xe2GtWorkarounds m = gt_workarounds(lnl, Gt::Media);
  CHECK(m.ggtt_dummy_writes_22019338487 && m.idle_delay_below_maxcnt_16023105232 && m.idle_delay_min_14025941587);
  CHECK(m.stolen_below_psmi_14019821291 && !m.no_vcs_subwell_gating_14020316580 && m.guc_flag_900e_14025515070);
  CHECK(!m.gsc_load_all_wells_14018094691 && !m.l2_ways_16023588340);   // graphics conditions do not match on the media GT
  // Battlemage: graphics 20.01, media 13.01.
  g = gt_workarounds(bmg, Gt::Primary);
  CHECK(g.ggtt_dummy_writes_22019338487 && g.l2_ways_16023588340 && g.gsc_load_all_wells_14018094691);
  CHECK(!g.guc_quiesce_before_reset_14025883347 && !g.guc_flag_900e_14025515070);
  m = gt_workarounds(bmg, Gt::Media);
  CHECK(m.no_vcs_subwell_gating_14020316580 && m.guc_quiesce_before_reset_14025883347 && m.guc_flag_900e_14025515070);
  CHECK(m.stolen_below_psmi_14019821291 && !m.ggtt_dummy_writes_22019338487);
  // Panther Lake: media 30.00 A0 has the GGTT workaround, B0 not; graphics 30.00 has 900E.
  CHECK(gt_workarounds(ptl_a, Gt::Media).ggtt_dummy_writes_22019338487 && !gt_workarounds(ptl_b, Gt::Media).ggtt_dummy_writes_22019338487);
  CHECK(gt_workarounds(ptl_a, Gt::Primary).guc_flag_900e_14025515070 && !gt_workarounds(ptl_a, Gt::Primary).render_image_state_14019789679);
  CHECK(!gt_workarounds(ptl_a, Gt::Media).stolen_below_psmi_14019821291);
  // Nova Lake P: graphics 35.10 (900E only before B0), media 35.00 (no cached page tables, 900E, quiesce).
  CHECK(gt_workarounds(nvlp_a, Gt::Primary).guc_flag_900e_14025515070 && !gt_workarounds(nvlp_b, Gt::Primary).guc_flag_900e_14025515070);
  CHECK(!gt_workarounds(nvlp_a, Gt::Primary).idle_delay_below_maxcnt_16023105232 && gt_workarounds(nvlp_a, Gt::Primary).idle_delay_min_14025941587);
  m = gt_workarounds(nvlp_a, Gt::Media);
  CHECK(m.no_cached_page_tables_16029380221 && m.guc_flag_900e_14025515070 && m.guc_quiesce_before_reset_14025883347);
  CHECK(!m.idle_delay_below_maxcnt_16023105232 && m.idle_delay_min_14025941587);
  // Crescent Island: graphics 35.11, media 35.03.
  CHECK(gt_workarounds(cri, Gt::Primary).eu_stall_handshake_14027054324 && gt_workarounds(cri, Gt::Primary).idle_delay_min_14025941587);
  CHECK(gt_workarounds(cri, Gt::Media).idle_delay_min_14025941587 && !gt_workarounds(cri, Gt::Media).guc_quiesce_before_reset_14025883347);

  // 9.4.2: Nova Lake P has cached page tables, but its media 35.00 turns them off; nobody else has them.
  CHECK(!page_tables_cached(nvlp_a) && !page_tables_cached(lnl) && !page_tables_cached(bmg) && !page_tables_cached(Xe2Identity{}));
  const Xe2Identity nvlp_other_media = identity_of(0xD750, 3510, 3503);
  CHECK(page_tables_cached(nvlp_other_media));
}

// --- 7.5

void test_engine_defaults() {
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  CHECK(cmd_cctl_value(3, 3) == 0x3F7E0306u && cmd_cctl_value(3, 4) == 0x3F7E0308u);

  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  bool rcu = false;
  program_engine_defaults(mmio, lnl, EngineId::Rcs0, false, &rcu);
  CHECK(rcu);
  CHECK(dev.regs.wrote_exactly({{0x20C4, 0x3F7E0306u}, {0x2098, 0xFFFFFFFFu}, {0x229C, 0x00080008u}, {0x20D4, 0x00800080u},
                                {0x14800, 0x00010001u}}));
  // The first compute engine after it does not write RCU_MODE again; integrated compute keeps the uncached read override.
  uint64_t from = dev.regs.write_count();
  program_engine_defaults(mmio, lnl, EngineId::Ccs0, false, &rcu);
  CHECK(dev.regs.wrote_exactly({{0x1A0C4, 0x3F7E0306u}, {0x1A098, 0xFFFFFFFFu}, {0x1A29C, 0x00080008u}, {0x1A0D4, 0x00800080u}}, from));
  // Discrete compute: the write-back read override; MSI-X sets bit 13 of GFX_MODE. A fresh device writes RCU_MODE through ccs0.
  rcu = false;
  from = dev.regs.write_count();
  program_engine_defaults(mmio, bmg, EngineId::Ccs0, true, &rcu);
  CHECK(dev.regs.wrote_exactly({{0x1A0C4, 0x3F7E0308u}, {0x1A098, 0xFFFFFFFFu}, {0x1A29C, 0x20082008u}, {0x1A0D4, 0x00800080u},
                                {0x14800, 0x00010001u}}, from));
  // Discrete copy and media engines keep the uncached index; media engines are reached at + 0x380000; no RCU_MODE.
  rcu = false;
  from = dev.regs.write_count();
  program_engine_defaults(mmio, bmg, EngineId::Bcs0, true, &rcu);
  program_engine_defaults(mmio, bmg, EngineId::Vcs0, true, &rcu);
  CHECK(!rcu);
  CHECK(dev.regs.wrote_exactly({{0x220C4, 0x3F7E0306u}, {0x22098, 0xFFFFFFFFu}, {0x2229C, 0x20082008u}, {0x220D4, 0x00800080u},
                                {0x5400C4, 0x3F7E0306u}, {0x540098, 0xFFFFFFFFu}, {0x54029C, 0x20082008u}, {0x5400D4, 0x00800080u}},
                               from));
  // Without a flag RCU_MODE is never written.
  from = dev.regs.write_count();
  program_engine_defaults(mmio, bmg, EngineId::Rcs0, false, nullptr);
  CHECK(dev.regs.writes_to(0x14800).size() == 2 && dev.regs.write_count() == from + 4);
  // Crescent Island's uncached MOCS index is 1, its write-back 4.
  const Xe2Identity cri = identity_of(0x674C, 3511, 3503);
  CHECK(engine_defaults(cri, EngineId::Ccs0, false).cmd_cctl == cmd_cctl_value(1, 4));
  CHECK(engine_defaults(cri, EngineId::Bcs1, false).cmd_cctl == cmd_cctl_value(1, 1));

  // 7.2 step 14: the status page.
  from = dev.regs.write_count();
  CHECK(program_status_page(mmio, EngineId::Vecs0, 0x12345000));
  CHECK(dev.regs.wrote_exactly({{0x548080, 0x12345000u}}, from));
  CHECK(!program_status_page(mmio, EngineId::Rcs0, 0x12345800) && !program_status_page(mmio, EngineId::Rcs0, 0x100000000ull));
  CHECK(dev.regs.write_count() == from + 1);

  // Timing defaults.
  const Xe2EngineTimeouts t = engine_timeouts(EngineId::Rcs0);
  CHECK(t.job_timeout_ms == 5000 && t.timeslice_us == 1000 && t.preempt_timeout_us == 640000);
  CHECK(engine_timeouts(EngineId::Gsccs0).preempt_timeout_us == 640000);
  CHECK(clamp_preempt_timeout(EngineId::Gsccs0, 100000) == 600000 && clamp_preempt_timeout(EngineId::Ccs1, 100000) == 100000);
  CHECK(clamp_preempt_timeout(EngineId::Gsccs0, 700000) == 700000);
}

void test_idle_delay() {
  const Xe2Clock clock = decode_clock(0u << 3);   // 24 MHz: one unit is 8 x 83.333 ns = 666.664 ns
  CHECK(clock.valid && clock.timestamp_base_ps == 83333);
  // 14025941587: 5000 ns needs 8 units (7 units are 4666 ns).
  Xe2IdleDelay r = adjust_idle_delay(3, 1000, clock, true, false);
  CHECK(r.changed && r.idledly == 8);
  r = adjust_idle_delay(0x80000002u, 1000, clock, true, false);   // bit 31 kept without 16023105232
  CHECK(r.changed && r.idledly == 0x80000008u);
  r = adjust_idle_delay(8, 1000, clock, true, false);             // already long enough
  CHECK(!r.changed && r.idledly == 8);
  r = adjust_idle_delay(20, 1000, clock, true, false);
  CHECK(!r.changed);
  // 16023105232: bit 31 cleared; max count 5 (3200 ns): 10 units (6667 ns) lowered to 4 (2667 ns, 5 would be 3333).
  r = adjust_idle_delay(0x8000000Au, 5, clock, false, true);
  CHECK(r.changed && r.idledly == 4);
  r = adjust_idle_delay(0x80000009u, 100, clock, false, true);    // below 64 us: only bit 31
  CHECK(r.changed && r.idledly == 9);
  r = adjust_idle_delay(9, 100, clock, false, true);
  CHECK(!r.changed);
  r = adjust_idle_delay(5, 0, clock, false, true);                // an unprogrammed max count: 0
  CHECK(r.changed && r.idledly == 0);
  // Exactly equal is not strictly below: 4800 ns of max count (7.5 units) against 8 units... and an exact multiple.
  const Xe2Clock clock25 = decode_clock(3u << 3);                 // 25 MHz: 640 ns per unit, the same as a max-count unit
  CHECK(clock25.valid && clock25.timestamp_base_ps == 80000);
  r = adjust_idle_delay(10, 10, clock25, false, true);            // 6400 ns == 6400 ns: lowered to 9
  CHECK(r.changed && r.idledly == 9);
  // Both: the minimum first, then 16023105232 wins.
  r = adjust_idle_delay(0x80000002u, 5, clock, true, true);
  CHECK(r.changed && r.idledly == 4);
  r = adjust_idle_delay(0x80000002u, 1000, clock, true, true);
  CHECK(r.changed && r.idledly == 8);
  // Other bits of the register survive; no workaround or no clock: nothing.
  r = adjust_idle_delay(0x40200002u, 1000, clock, true, true);
  CHECK(r.changed && r.idledly == 0x40200008u);   // bit 21 is not part of the delay
  CHECK(!adjust_idle_delay(3, 1000, clock, false, false).changed);
  CHECK(!adjust_idle_delay(3, 1000, decode_clock(7u << 3), true, true).changed);

  // Through the registers.
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.poke(0x2000 + 0x23C, 0x80000003u);
  dev.regs.poke(0x2000 + 0x54, 1000);
  CHECK(apply_idle_delay(mmio, EngineId::Rcs0, clock, true, true));
  CHECK(dev.regs.wrote_exactly({{0x223C, 8}}));
  CHECK(!apply_idle_delay(mmio, EngineId::Rcs0, clock, true, true));   // now right: no write
  dev.regs.poke(kMedia + 0x1C0000 + 0x23C, 0x80000002u);
  dev.regs.poke(kMedia + 0x1C0000 + 0x54, 3);
  CHECK(apply_idle_delay(mmio, EngineId::Vcs0, clock, true, true));    // raised to 8 units, then floored below 1920 ns: 2 units
  CHECK(dev.regs.peek(kMedia + 0x1C0000 + 0x23C) == 2 && dev.regs.writes_to(kMedia + 0x1C023C).size() == 1);
  CHECK(!apply_idle_delay(mmio, EngineId::Rcs0, decode_clock(7u << 3), true, true));
  CHECK(!apply_idle_delay(mmio, EngineId::Rcs0, clock, false, false));
  const uint64_t writes = dev.regs.write_count();
  dev.regs.set_dead(true);
  CHECK(!apply_idle_delay(mmio, EngineId::Rcs0, clock, true, true));
  CHECK(dev.regs.write_count() == writes);
  CHECK(dev.regs.violations().empty());
}

// --- 7.2 steps 4, 5, 10

void add_primary_replicated(FakeIntelXe2Device& dev, uint32_t offset, uint32_t value) {
  dev.add_replicated(0, offset, {{0, 0}, {0, 1}, {1, 0}, {2, 3}}, value);
}

bool all_instances(FakeIntelXe2Device& dev, uint32_t offset, uint32_t want) {
  const std::pair<uint32_t, uint32_t> present[] = {{0, 0}, {0, 1}, {1, 0}, {2, 3}};
  for (const auto& p : present) {
    uint32_t v = 0;
    if (!dev.instance_value(offset, p.first, p.second, &v) || v != want) return false;
  }
  return true;
}

void test_gt_steps() {
  {
    // Battlemage (20.01): the L2 host ways on the primary GT; nothing on the media GT; no one-way coherency below 30.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_steering(0);
    dev.add_steering(kMedia);
    add_primary_replicated(dev, 0x4194, 0x1);
    add_primary_replicated(dev, 0xB1AC, 0x0);
    const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
    IntelXe2Steering steering(mmio, time, 2001, 1301);
    Xe2GtStepsApplied a = apply_gt_workaround_steps(steering, mmio, bmg, Gt::Primary, true);
    CHECK(a.l2_host_ways && !a.one_way_coherency && !a.l2_compute_side);
    CHECK(all_instances(dev, 0x4194, 0x41) && all_instances(dev, 0xB1AC, 0xF));
    const uint64_t from = dev.regs.write_count();
    a = apply_gt_workaround_steps(steering, mmio, bmg, Gt::Media, true);
    CHECK(!a.l2_host_ways && !a.one_way_coherency && !a.l2_compute_side && dev.regs.write_count() == from);
    // Unload / suspend: CG_DIS_CNTLBUS cleared, the class-of-service mask left alone.
    CHECK(clear_l2_host_ways(steering, gt_workarounds(bmg, Gt::Primary)));
    CHECK(all_instances(dev, 0x4194, 0x01) && all_instances(dev, 0xB1AC, 0xF));
    CHECK(!clear_l2_host_ways(steering, gt_workarounds(identity_of(0x64A0, 2004, 2000), Gt::Primary)));
    CHECK(dev.protocol_errors() == 0 && !dev.semaphore_held(0));
  }
  {
    // Panther Lake (30.00) with flat CCS: one-way coherency on both GTs.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_steering(0);
    dev.add_steering(kMedia);
    add_primary_replicated(dev, 0x4194, 0x2);
    add_primary_replicated(dev, 0x47E4, 0x1);
    dev.add_replicated(kMedia, kMedia + 0x4194, {{0, 0}}, 0x4);
    dev.regs.poke(0x3847E4, 0x1);
    const Xe2Identity ptl = identity_of(0xB080, 3000, 3000);
    IntelXe2Steering steering(mmio, time, 3000, 3000);
    Xe2GtStepsApplied a = apply_gt_workaround_steps(steering, mmio, ptl, Gt::Primary, true);
    CHECK(!a.l2_host_ways && a.one_way_coherency && !a.l2_compute_side);
    CHECK(all_instances(dev, 0x4194, 0x8002) && all_instances(dev, 0x47E4, 0x4001));
    a = apply_gt_workaround_steps(steering, mmio, ptl, Gt::Media, true);
    CHECK(a.one_way_coherency);
    uint32_t v = 0;
    CHECK(dev.instance_value(kMedia + 0x4194, 0, 0, &v) && v == 0x8004);
    CHECK(dev.regs.peek(0x3847E4) == 0x4001 && dev.regs.writes_to(0x3847E4).size() == 1);
    // Without flat CCS (the firmware disabled it), or below version 30: nothing.
    const uint64_t from = dev.regs.write_count();
    CHECK(!apply_compressed_one_way_coherency(steering, mmio, Gt::Primary, 3000, false));
    CHECK(!apply_compressed_one_way_coherency(steering, mmio, Gt::Primary, 2004, true));
    CHECK(dev.regs.write_count() == from);
    CHECK(dev.protocol_errors() == 0);
  }
  {
    // Nova Lake P A0: L2COMPUTESIDECTRL bits 2:1 cleared on the primary GT; B0 and the media GT: nothing.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_steering(0);
    add_primary_replicated(dev, 0xB1C0, 0x7);
    const Xe2Identity a0 = identity_of(0xD750, 3510, 3500, kStepA0, 0, 0);
    const Xe2Identity b0 = identity_of(0xD750, 3510, 3500, kStepB0, 0, 4);
    IntelXe2Steering steering(mmio, time, 3510, 3500);
    CHECK(!apply_l2_compute_side(steering, Gt::Media, device_workarounds(a0)));
    CHECK(!apply_l2_compute_side(steering, Gt::Primary, device_workarounds(b0)));
    CHECK(all_instances(dev, 0xB1C0, 0x7));
    Xe2GtStepsApplied a = apply_gt_workaround_steps(steering, mmio, a0, Gt::Primary, false);
    CHECK(a.l2_compute_side && !a.l2_host_ways && !a.one_way_coherency);
    CHECK(all_instances(dev, 0xB1C0, 0x1));
    CHECK(dev.protocol_errors() == 0);
  }
}

// --- 9.7

struct RecordingCap final : IXe2FrequencyCap {
  bool answer = true;
  std::vector<uint32_t> caps;
  uint32_t restores = 0;
  bool cap_max(uint32_t mhz) override {
    caps.push_back(mhz);
    return answer;
  }
  void restore_max() override { ++restores; }
};

void test_flushes() {
  const Xe2Identity lnl = identity_of(0x64A0, 2004, 2000);
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  const Xe2Identity bmg2 = identity_of(0xE20B, 2002, 1301);   // a discrete 20.xx without 16023588340
  const Xe2Identity ptl = identity_of(0xB080, 3000, 3000);
  const Xe2Identity cri = identity_of(0x674C, 3511, 3503);
  CHECK(display_flush_kind(lnl) == FlushKind::None && display_flush_kind(ptl) == FlushKind::None);
  CHECK(display_flush_kind(cri) == FlushKind::None && display_flush_kind(Xe2Identity{}) == FlushKind::None);
  CHECK(display_flush_kind(bmg) == FlushKind::GlobalL2 && display_flush_kind(bmg2) == FlushKind::TransientDisplay);

  {
    // Battlemage 20.01: the L2 flush, with the primary GT's GT well held around it.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_xe2_wells();
    dev.regs.define(0xB404).self_clearing(1u, 2);
    IntelXe2Forcewake fw(mmio, time, bmg, media_ip_engines(1301));
    RecordingCap cap;
    IntelXe2Flush flush(mmio, fw, time, bmg, &cap, 2850);
    CHECK(flush.kind() == FlushKind::GlobalL2);
    CHECK(flush.flush_for_display() == FlushStatus::Ok);
    CHECK(dev.regs.wrote_in_order({{0xA188, 0x00010001u}, {0xB404, 1}}));
    time.advance(2'000);   // the well is released after its hold time (IntelMemForcewake)
    fw.gt(Gt::Primary).release_idle();
    CHECK(dev.regs.writes_to(0xA188).back() == 0x00010000u);
    CHECK(cap.caps.empty());   // the frequency cap is for the TD flush only
    // After display page tables: the same flush.
    const uint64_t from = dev.regs.writes_to(0xB404).size();
    CHECK(flush.flush_after_display_tables() == FlushStatus::Ok && dev.regs.writes_to(0xB404).size() == from + 1);
    // Serialising write.
    CHECK(flush.serialize_local_memory_writes() && dev.regs.writes_to(0x1901F8) == std::vector<uint64_t>{0});
    // The bit never clears: 1 ms, busy-waiting (no step above 10 us), then Timeout with the well released.
    dev.regs.define(0xB404).self_clearing(0);
    dev.regs.poke(0xB404, 1);
    const uint64_t start = time.now_us();
    CHECK(flush.flush_for_display() == FlushStatus::Timeout);
    CHECK(time.now_us() - start >= 1000 && flush.timeouts() == 1);
    time.advance(2'000);
    fw.gt(Gt::Primary).release_idle();
    CHECK(dev.regs.writes_to(0xA188).back() == 0x00010000u);
    // A dead device: the well cannot be taken, nothing is written.
    const uint64_t writes = dev.regs.writes_to(0xB404).size();
    dev.regs.set_dead(true);
    CHECK(flush.flush_for_display() == FlushStatus::Forcewake);
    CHECK(dev.regs.writes_to(0xB404).size() == writes);
    dev.regs.set_dead(false);
  }
  {
    // A discrete 20.02: the TD flush, polled for 300 us; nothing after display tables.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_xe2_wells();
    dev.regs.define(0xB418).self_clearing(1u, 1);
    IntelXe2Forcewake fw(mmio, time, bmg2, media_ip_engines(1301));
    IntelXe2Flush flush(mmio, fw, time, bmg2, nullptr, 3000);
    CHECK(flush.flush_for_display() == FlushStatus::Ok);
    CHECK(dev.regs.wrote_in_order({{0xA188, 0x00010001u}, {0xB418, 1}}));
    CHECK(flush.cap_failures() == 0);   // 22019338487 does not apply to 20.02
    CHECK(flush.flush_after_display_tables() == FlushStatus::Ok && dev.regs.writes_to(0xB404).empty());
    dev.regs.define(0xB418).self_clearing(0);
    dev.regs.poke(0xB418, 1);
    const uint64_t start = time.now_us();
    CHECK(flush.flush_for_display() == FlushStatus::Timeout);
    const uint64_t waited = time.now_us() - start;
    CHECK(waited >= 300 && waited < 1000);
    time.advance(2'000);
    fw.gt(Gt::Primary).release_idle();
    CHECK(dev.regs.writes_to(0xA188).back() == 0x00010000u);
  }
  {
    // Integrated parts and version 35: nothing is written.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    IntelXe2Mmio mmio(dev.regs, false);
    dev.add_xe2_wells();
    IntelXe2Forcewake fw(mmio, time, lnl, media_ip_engines(2000));
    IntelXe2Flush flush(mmio, fw, time, lnl);
    CHECK(flush.flush_for_display() == FlushStatus::Ok && flush.flush_after_display_tables() == FlushStatus::Ok);
    CHECK(!flush.serialize_local_memory_writes());
    CHECK(dev.regs.write_count() == 0);
    IntelXe2Forcewake fw2(mmio, time, cri, media_ip_engines(3503));
    IntelXe2Flush flush2(mmio, fw2, time, cri);
    CHECK(flush2.flush_for_display() == FlushStatus::Ok && flush2.serialize_local_memory_writes());
    CHECK(dev.regs.wrote_exactly({{0x1901F8, 0}}));
  }
  CHECK(flush_status_name(FlushStatus::Timeout) != nullptr);
}

void test_l2_flush_threads() {
  // Every L2 flush is serialised: four threads, each flush sees its own request clear.
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.add_xe2_wells();
  dev.regs.define(0xB404).self_clearing(1u, 1);
  const Xe2Identity bmg = identity_of(0xE20B, 2001, 1301);
  IntelXe2Forcewake fw(mmio, time, bmg, media_ip_engines(1301));
  IntelXe2Flush flush(mmio, fw, time, bmg);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 50; ++i) CHECK(flush.flush_for_display() == FlushStatus::Ok);
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(dev.regs.writes_to(0xB404).size() == 200 && flush.timeouts() == 0);
  time.advance(2'000);
  fw.gt(Gt::Primary).release_idle();
  CHECK(dev.regs.peek(0xA188) == 0);   // every reference to the GT well was dropped
}

}  // namespace

int main() {
  test_quirks();
  test_engine_defaults();
  test_idle_delay();
  test_gt_steps();
  test_flushes();
  test_l2_flush_threads();
  if (g_failed) {
    printf("IntelXe2GtSetupTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2GtSetupTest: all passed\n");
  return 0;
}
