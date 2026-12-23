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

// Display clocks, DCCG and power gating (DisplayCore.md 15.1 to 15.3, 16) against register models: DENTIST divider arithmetic, the
// DID-127 FIFO correction, DPP DTO values, timer dividers with the S0i3 marker, the SMU mailboxes and their result codes, and the
// power-gate state machine with its timeouts.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using W = RegisterModel::Write;

void test_dentist_math() {
  CHECK(amd_display_dentist_quarters(0x07) == 0 && amd_display_dentist_quarters(0x80) == 0);
  CHECK(amd_display_dentist_quarters(0x08) == 8);      // 2.00
  CHECK(amd_display_dentist_quarters(0x3F) == 63);     // 15.75
  CHECK(amd_display_dentist_quarters(0x40) == 64);     // 16.0
  CHECK(amd_display_dentist_quarters(0x5F) == 126);    // 31.5
  CHECK(amd_display_dentist_quarters(0x60) == 128);    // 32
  CHECK(amd_display_dentist_quarters(0x7D) == 244);    // 61
  CHECK(amd_display_dentist_quarters(0x7E) == 248);    // 62
  CHECK(amd_display_dentist_quarters(0x7F) == 512);    // 128
  // Strictly increasing: the DID search relies on it.
  for (uint32_t did = 0x09; did <= 0x7F; ++did) CHECK(amd_display_dentist_quarters(did) > amd_display_dentist_quarters(did - 1));
  const uint32_t vco = 3'600'000;
  CHECK(amd_display_dentist_clock_khz(vco, 0x18) == 600'000);
  CHECK(amd_display_dentist_clock_khz(vco, 0x7F) == 28'125);
  CHECK(amd_display_dentist_clock_khz(vco, 0x05) == 0);
  CHECK(amd_display_dentist_did(vco, 600'000) == 0x18);
  CHECK(amd_display_dentist_did(vco, 0) == 0x7F);
  CHECK(amd_display_dentist_did(vco, 1) == 0x7F);
  CHECK(amd_display_dentist_did(vco, 2'000'000) == 0x08);   // above VCO / 2: the fastest divider
  // At least the target, as close as the dividers allow.
  for (uint32_t target = 30'000; target <= 1'800'000; target += 7'919) {
    const uint32_t did = amd_display_dentist_did(vco, target);
    CHECK(amd_display_dentist_clock_khz(vco, did) >= target);
    if (did < 0x7F) CHECK(amd_display_dentist_clock_khz(vco, did + 1) < target);
  }
}

struct Rig {
  RegisterModel mmio{"dcn", 0x100000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  AmdDisplayClocks clocks;
  explicit Rig(AmdDisplayIdentity id)
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), clocks(map, time, id.version) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t mask(Fd f) const { return map.field(f).mask(); }
  uint32_t place(Fd f, uint32_t v) const { return map.field(f).place(v); }
};

AmdDisplayIdentity navi10() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 1, 0x731F); }
AmdDisplayIdentity renoir() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Rv), 0x91, 0x1636); }

void test_dispclk() {
  Rig rig(navi10());
  const uint64_t dentist = rig.at(R::DentistDispclkCntl);
  const uint32_t done = rig.mask(Fd::DentistDispclkCntl_DentistDispclkChgDone) | rig.mask(Fd::DentistDispclkCntl_DentistDppclkChgDone);
  rig.mmio.define(dentist).read_only(done).reset_value(done | rig.place(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0x20));
  CHECK(rig.clocks.set_dispclk_did(0x18, {}) == ClockStatus::Ok);
  CHECK(rig.map.field(Fd::DentistDispclkCntl_DentistDispclkWdivider).take(uint32_t(rig.mmio.peek(dentist))) == 0x18);
  CHECK(rig.clocks.set_dppclk_did(0x30) == ClockStatus::Ok);
  CHECK(rig.map.field(Fd::DentistDispclkCntl_DentistDppclkWdivider).take(uint32_t(rig.mmio.peek(dentist))) == 0x30);
  CHECK(rig.clocks.set_dispclk_did(0x07, {}) == ClockStatus::BadArgument);
  CHECK(rig.clocks.set_dispclk_did(0x80, {}) == ClockStatus::BadArgument);
  CHECK(rig.clocks.set_dppclk_did(0x05) == ClockStatus::BadArgument);

  // Entering 127: DID 126 first, then 12 - N pixels added on each active OTG (N = average level / 4 = 10), then 127.
  const AmdDisplayActiveStream streams[] = {{1, 2}};
  rig.mmio.poke(rig.at(R::DigFifoStatus, 2), rig.place(Fd::DigFifoStatus_DigFifoCalAverageLevel, 40));
  rig.mmio.clear_log();
  CHECK(rig.clocks.set_dispclk_did(0x7F, ArrayView<const AmdDisplayActiveStream>(streams, 1)) == ClockStatus::Ok);
  const std::vector<uint64_t> dentist_writes = rig.mmio.writes_to(dentist);
  CHECK(dentist_writes.size() == 2);
  if (dentist_writes.size() == 2) {
    CHECK(rig.map.field(Fd::DentistDispclkCntl_DentistDispclkWdivider).take(uint32_t(dentist_writes[0])) == 0x7E);
    CHECK(rig.map.field(Fd::DentistDispclkCntl_DentistDispclkWdivider).take(uint32_t(dentist_writes[1])) == 0x7F);
  }
  const uint32_t add = rig.mask(Fd::OtgPixelRateCntl_OtgNAddPixel);
  const uint32_t drop = rig.mask(Fd::OtgPixelRateCntl_OtgNDropPixel);
  uint32_t adds = 0, drops = 0;
  for (uint64_t value : rig.mmio.writes_to(rig.at(R::OtgPixelRateCntl, 1))) {
    adds += (value & add) != 0;
    drops += (value & drop) != 0;
  }
  CHECK(adds == 2 && drops == 0);
  const uint64_t change = rig.at(R::DispclkFreqChangeCntl);
  const uint32_t ovr = rig.mask(Fd::DispclkFreqChangeCntl_DccgFifoErrdetOvrEn);
  const std::vector<uint64_t> ovr_writes = rig.mmio.writes_to(change);
  CHECK(ovr_writes.size() == 2 && (ovr_writes[0] & ovr) != 0 && (ovr_writes[1] & ovr) == 0);
  // The correction runs between the DID-126 write and the final write.
  CHECK(rig.mmio.wrote_in_order({W{dentist, dentist_writes[0]}, W{change, ovr_writes[0]}, W{change, ovr_writes[1]}, W{dentist, dentist_writes[1]}}));

  // Leaving 127: N - 4 = 6 pixels dropped, no DID-126 step.
  rig.mmio.clear_log();
  CHECK(rig.clocks.set_dispclk_did(0x20, ArrayView<const AmdDisplayActiveStream>(streams, 1)) == ClockStatus::Ok);
  adds = drops = 0;
  for (uint64_t value : rig.mmio.writes_to(rig.at(R::OtgPixelRateCntl, 1))) {
    adds += (value & add) != 0;
    drops += (value & drop) != 0;
  }
  CHECK(adds == 0 && drops == 6);
  CHECK(rig.mmio.writes_to(dentist).size() == 1);
  // A low FIFO level gives no negative count.
  rig.mmio.poke(rig.at(R::DigFifoStatus, 2), rig.place(Fd::DigFifoStatus_DigFifoCalAverageLevel, 4));
  CHECK(rig.clocks.set_dispclk_did(0x7F, ArrayView<const AmdDisplayActiveStream>(streams, 1)) == ClockStatus::Ok);
  rig.mmio.clear_log();
  CHECK(rig.clocks.set_dispclk_did(0x40, ArrayView<const AmdDisplayActiveStream>(streams, 1)) == ClockStatus::Ok);
  drops = 0;
  for (uint64_t value : rig.mmio.writes_to(rig.at(R::OtgPixelRateCntl, 1))) drops += (value & drop) != 0;
  CHECK(drops == 0);

  // CHG_DONE never set: 50 us x 2000.
  Rig stuck(navi10());
  const uint64_t before = stuck.time.total_delay_us();
  CHECK(stuck.clocks.set_dispclk_did(0x18, {}) == ClockStatus::Timeout);
  CHECK(stuck.time.total_delay_us() - before >= 100'000);
  CHECK(stuck.clocks.set_dppclk_did(0x18) == ClockStatus::Timeout);
  // Later versions go through the SMU.
  Rig dcn31(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0));
  CHECK(dcn31.clocks.set_dispclk_did(0x18, {}) == ClockStatus::NotSupported);
}

void test_dpp_dto() {
  Rig rig(navi10());
  CHECK(rig.clocks.set_dpp_dto(2, 300'000, 600'000) == ClockStatus::Ok);
  const uint32_t param = uint32_t(rig.mmio.peek(rig.at(R::DppclkDtoParam, 2)));
  CHECK(rig.map.field(Fd::DppclkDtoParam_DppclkNDtoPhase).take(param) == 128);   // ceil(255 * 0.5)
  CHECK(rig.map.field(Fd::DppclkDtoParam_DppclkNDtoModulo).take(param) == 0xFF);
  CHECK((rig.mmio.peek(rig.at(R::DppclkDtoCtrl)) & rig.mask(Fd::DppclkDtoCtrl_Dppclk2DtoEnable)) != 0);
  CHECK(rig.clocks.set_dpp_dto(1, 900'000, 600'000) == ClockStatus::Ok);   // capped at 0xFF
  CHECK(rig.map.field(Fd::DppclkDtoParam_DppclkNDtoPhase).take(uint32_t(rig.mmio.peek(rig.at(R::DppclkDtoParam, 1)))) == 0xFF);
  rig.mmio.clear_log();
  CHECK(rig.clocks.set_dpp_dto(2, 0, 600'000) == ClockStatus::Ok);   // pipe off: only the enable is cleared
  CHECK(rig.mmio.writes_to(rig.at(R::DppclkDtoParam, 2)).empty());
  CHECK((rig.mmio.peek(rig.at(R::DppclkDtoCtrl)) & rig.mask(Fd::DppclkDtoCtrl_Dppclk2DtoEnable)) == 0);
  CHECK((rig.mmio.peek(rig.at(R::DppclkDtoCtrl)) & rig.mask(Fd::DppclkDtoCtrl_Dppclk1DtoEnable)) != 0);
  CHECK(rig.clocks.set_dpp_dto(6, 1, 1) == ClockStatus::BadArgument);
  CHECK(rig.clocks.set_dpp_dto(0, 1, 0) == ClockStatus::BadArgument);
  Rig rn(renoir());   // four pipes
  CHECK(rn.clocks.set_dpp_dto(4, 1, 1) == ClockStatus::MissingRegister);
}

void test_timer_dividers() {
  Rig nv(navi10());
  CHECK(nv.clocks.init_timer_dividers() == ClockStatus::Ok);
  CHECK(nv.mmio.peek(nv.at(R::MicrosecondTimeBaseDiv)) == 0x00120264);
  CHECK(nv.mmio.peek(nv.at(R::MillisecondTimeBaseDiv)) == 0x001186A0);
  CHECK(nv.mmio.peek(nv.at(R::DispclkFreqChangeCntl)) == 0x0E01003C);
  CHECK(nv.map.field(Fd::MicrosecondTimeBaseDiv_MicrosecondTimeBaseDiv).take(0x00120264) == 100);
  CHECK(nv.map.field(Fd::MillisecondTimeBaseDiv_MillisecondTimeBaseDiv).take(0x001186A0) == 100000);
  Rig rn(renoir());
  bool skipped = true;
  CHECK(rn.clocks.init_timer_dividers(&skipped) == ClockStatus::Ok && !skipped);
  CHECK(rn.mmio.peek(rn.at(R::MicrosecondTimeBaseDiv)) == 0x00120230 && rn.mmio.peek(rn.at(R::MillisecondTimeBaseDiv)) == 0x0010BB80);
  Rig s0i3(renoir());
  s0i3.mmio.poke(s0i3.at(R::MicrosecondTimeBaseDiv), 0x00120464);
  CHECK(s0i3.clocks.init_timer_dividers(&skipped) == ClockStatus::Ok && skipped);
  CHECK(s0i3.mmio.writes().empty());
  Rig dcn31(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0));
  CHECK(dcn31.clocks.init_timer_dividers() == ClockStatus::NotSupported);
}

void test_power_gating() {
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn10, PgBlock::Hubp, 3) == 6);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn10, PgBlock::Dpp, 3) == 7);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn10, PgBlock::Dsc, 0) == -1);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn30, PgBlock::Dpp, 5) == 11);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn20, PgBlock::Dsc, 5) == 21);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn20, PgBlock::Hubp, 6) == -1);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn35, PgBlock::Dpp, 2) == 2);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn36, PgBlock::Dsc, 3) == 19);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn351, PgBlock::IoClocks, 0) == 22);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn35, PgBlock::Planes, 0) == 24);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn35, PgBlock::Hpo, 0) == 25);
  CHECK(amd_display_pg_domain(AmdDisplayVersion::Dcn31, PgBlock::Hubp, 0) == -1);

  // DCN 2.0: gate HUBP 1 (domain 2), the status reaches 2, IP_REQUEST_EN set around it and restored.
  Rig rig(navi10());
  const uint64_t status = rig.at(R::DomainPgStatus, 2);
  const uint64_t config = rig.at(R::DomainPgConfig, 2);
  const Fd gate_field = rig.map.has_field(Fd::DomainPgConfig_DomainNPowerGate) ? Fd::DomainPgConfig_DomainNPowerGate : Fd::DomainPgConfig_DomainPowerGate;
  const Fd status_field = rig.map.has_field(Fd::DomainPgStatus_DomainNPgfsmPwrStatus) ? Fd::DomainPgStatus_DomainNPgfsmPwrStatus
                                                                                       : Fd::DomainPgStatus_DomainPgfsmPwrStatus;
  const uint32_t gate = rig.mask(gate_field);
  rig.mmio.define(config).on_write([&](uint64_t value) {
    rig.mmio.poke(status, (value & gate) != 0 ? rig.place(status_field, 2) : 0);
  });
  CHECK(rig.clocks.power_gate_block(PgBlock::Hubp, 1, true) == ClockStatus::Ok);
  CHECK((rig.mmio.peek(config) & gate) != 0);
  const uint64_t request = rig.at(R::DcIpRequestCntl);
  const uint32_t enable = rig.mask(Fd::DcIpRequestCntl_IpRequestEn);
  CHECK(rig.mmio.wrote_in_order({W{request, enable}, W{config, gate}, W{request, 0}}));
  CHECK(rig.clocks.power_gate_block(PgBlock::Hubp, 1, false) == ClockStatus::Ok);
  CHECK((rig.mmio.peek(config) & gate) == 0);
  // A state machine that never answers: 1 ms on DCN 2.0.
  Rig stuck(navi10());
  stuck.mmio.define(stuck.at(R::DomainPgStatus, 3)).read_only();
  const uint64_t before = stuck.time.total_delay_us();
  CHECK(stuck.clocks.power_gate_block(PgBlock::Dpp, 1, true) == ClockStatus::Timeout);
  CHECK(stuck.time.total_delay_us() - before >= 1000 && stuck.time.total_delay_us() - before < 2000);
  CHECK(stuck.clocks.power_gate_block(PgBlock::Planes, 0, true) == ClockStatus::NotSupported);
  // DCN 3.5: a forced-on domain is left alone; HUBP/DPP wait 10 ms.
  Rig dcn35(amd_display_identify_by_ip(3, 5, 0, 0, 0, 0));
  const Fd forceon = dcn35.map.has_field(Fd::DomainPgConfig_DomainNPowerForceon) ? Fd::DomainPgConfig_DomainNPowerForceon
                                                                                  : Fd::DomainPgConfig_DomainPowerForceon;
  CHECK(dcn35.map.has_field(forceon));
  dcn35.mmio.poke(dcn35.at(R::DomainPgConfig, 1), dcn35.mask(forceon));
  CHECK(dcn35.clocks.power_gate_block(PgBlock::Hubp, 1, true) == ClockStatus::Ok);
  CHECK(dcn35.mmio.writes().empty());
  const uint64_t start = dcn35.time.total_delay_us();
  CHECK(dcn35.clocks.power_gate_block(PgBlock::Dpp, 2, true) == ClockStatus::Timeout);
  CHECK(dcn35.time.total_delay_us() - start >= 10'000);
}

void test_smu_mailbox() {
  RegisterModel mmio("mp", 0x100000);
  FakeDriverTime time;
  AmdDisplaySmuMailbox apu(mmio, time, SmuMailboxKind::Apu);
  CHECK(apu.message_offset() == 0x58A0C && apu.argument_offset() == (0x16000 + 0x293) * 4 && apu.response_offset() == (0x16000 + 0x29B) * 4);
  // Previous message never done: give up.
  CHECK(apu.send(0x4, 600) == ClockStatus::Busy);
  CHECK(mmio.writes().empty());
  // The SMU answers 1 and returns a value in the argument register.
  uint32_t answer = 1;
  mmio.poke(apu.response_offset(), 1);
  mmio.define(apu.message_offset()).on_write([&](uint64_t) {
    mmio.poke(apu.argument_offset(), 1234);
    mmio.poke(apu.response_offset(), answer);
  });
  uint32_t value = 0;
  CHECK(apu.send(0x4, 600, &value) == ClockStatus::Ok && value == 1234);
  CHECK(mmio.wrote_in_order({W{apu.response_offset(), 0}, W{apu.argument_offset(), 600}, W{apu.message_offset(), 0x4}}));
  answer = 0xFF;
  CHECK(apu.send(0x6, 1) == ClockStatus::Failed);
  CHECK(mmio.peek(apu.response_offset()) == 1);   // rewritten to OK on an APU
  answer = 0xFE;
  CHECK(apu.send(0x6, 1) == ClockStatus::UnknownCommand);
  mmio.poke(apu.response_offset(), 1);
  answer = 0xFD;
  CHECK(apu.send(0x6, 1) == ClockStatus::Rejected);
  mmio.poke(apu.response_offset(), 1);
  answer = 0xFC;
  CHECK(apu.send(0x6, 1) == ClockStatus::Busy);
  mmio.poke(apu.response_offset(), 1);
  answer = 0;   // never answers: 10 us x 200000
  const uint64_t before = time.total_delay_us();
  CHECK(apu.send(0x6, 1) == ClockStatus::Timeout);
  CHECK(time.total_delay_us() - before >= 2'000'000);

  RegisterModel dmmio("mmio", 0x100000);
  AmdDisplaySmuMailbox dgpu(dmmio, time, SmuMailboxKind::DiscreteGpu);
  CHECK(dgpu.message_offset() == 0x1628A * 4 && dgpu.argument_offset() == 0x16273 * 4 && dgpu.response_offset() == 0x16274 * 4);
  dmmio.poke(dgpu.response_offset(), 1);
  dmmio.define(dgpu.message_offset()).on_write([&](uint64_t) { dmmio.poke(dgpu.response_offset(), 0xFF); });
  CHECK(dgpu.send(0x10, amd_display_smu_clock_argument(9, 600)) == ClockStatus::Failed);
  CHECK(dmmio.peek(dgpu.argument_offset()) == (9u << 16 | 600));
  CHECK(dmmio.peek(dgpu.response_offset()) == 0xFF);   // the dGPU path does not rewrite it
}

}  // namespace

int main() {
  test_dentist_math();
  test_dispclk();
  test_dpp_dto();
  test_timer_dividers();
  test_power_gating();
  test_smu_mailbox();
  if (g_failed != 0) {
    printf("AmdDisplayClocksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayClocksTest: all passed\n");
  return 0;
}
