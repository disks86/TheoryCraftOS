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

// Display clock requests per version (DisplayCore.md 15.1, Tables section 4, Dcn60.md 5.1 and 5.5) against a model of the SMU mailbox:
// the generated message sets, the route of every version, the APU messages and their MHz rounding, the dGPU SetHardMinByFreq family
// with each version's PPCLK ids, the DCN 6.0 DALSMC mailbox (four arguments, the unchecked first wait, the optimised DISPCLK request,
// the Get and ReturnHardMinStatus confirmation polls and their 1 s limit), failures passed up, and the DCN 3.2 DISPCLK change with the
// SMU-side DID-126 step and the FIFO correction.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdDisplaySmu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClockRequests.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using V = AmdDisplayVersion;
using M = AmdSmuMsg;
using Set = AmdSmuMessageSet;
using C = AmdPpClock;
using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using Reply = FakeAmdDisplaySmu::Reply;
using Message = FakeAmdDisplaySmu::Message;

bool sent(const Message& m, uint32_t id, uint32_t arg0) { return m.id == id && m.args[0] == arg0; }

void test_message_sets() {
  CHECK(amd_display_smu_message_id(Set::Dcn10, M::SetDispclkFreq) == 0x04);
  CHECK(amd_display_smu_message_id(Set::Dcn10, M::SetDprefclkFreq) == 0x05);
  CHECK(amd_display_smu_message_id(Set::Dcn10, M::SetDppclkFreq) == 0);
  CHECK(amd_display_smu_message_id(Set::Dcn21, M::SetDppclkFreq) == 0x07);
  CHECK(amd_display_smu_message_id(Set::Dcn21, M::SetDisplayCount) == 0x0C);
  CHECK(amd_display_smu_message_id(Set::Dcn31, M::SetDppclkFreq) == 0x06);
  CHECK(amd_display_smu_message_id(Set::Dcn31, M::SetDtbClk) == 0x17);
  CHECK(amd_display_smu_message_id(Set::Dcn315, M::SetDtbClk) == 0x0A);
  CHECK(amd_display_smu_message_id(Set::Dcn316, M::SetDtbClk) == 0x15);   // SetDtbclkFreq
  CHECK(amd_display_smu_message_id(Set::Dcn315, M::GetSmuVersion) == 0x02);   // GetPmfwVersion
  CHECK(amd_display_smu_message_id(Set::Dcn35, M::QueryIPS2Support) == 0x1C);
  CHECK(amd_display_smu_message_id(Set::Dcn42, M::SetDispclkFreq) == 0x03);
  CHECK(amd_display_smu_message_id(Set::Dcn30Dgpu, M::SetMinDeepSleepDcfclk) == 0x0D);   // SetMinDeepSleepDcefclk
  CHECK(amd_display_smu_message_id(Set::Dcn30Dgpu, M::SetDisplayRefreshFromMall) == 0x0F);
  CHECK(amd_display_smu_message_id(Set::Dcn32Dgpu, M::SetDisplayRefreshFromMall) == 0);
  CHECK(amd_display_smu_message_id(Set::Dcn32Dgpu, M::SetDisplayCount) == 0x0E);   // NumOfDisplays
  CHECK(amd_display_smu_message_id(Set::Dcn401Dgpu, M::GetNumUmcChannels) == 0x1C);
  CHECK(amd_display_smu_message_id(Set::Dcn60, M::SetDispclkFreq) == 0x03);
  CHECK(amd_display_smu_message_id(Set::Dcn60, M::IndicatePstateStatus) == 0x1C);
  CHECK(amd_display_smu_message_id(Set::Dcn60, M::ReturnHardMinStatus) == 0x19);
  CHECK(amd_display_smu_message_id(Set::Count, M::SetDispclkFreq) == 0);
  CHECK(amd_display_smu_message_id(Set::Dcn60, M::Count) == 0);
  CHECK(strcmp(amd_display_smu_message_name(M::SetHardMinByFreq), "SetHardMinByFreq") == 0);
  CHECK(strcmp(amd_display_smu_message_name(M::Count), "") == 0);
}

void test_routes() {
  struct Row {
    V version;
    bool present;
    SmuMailboxKind kind;
    Set set;
  };
  const Row rows[] = {
      {V::Dcn10, true, SmuMailboxKind::Apu, Set::Dcn10},        {V::Dcn101, true, SmuMailboxKind::Apu, Set::Dcn10},
      {V::Dcn21, true, SmuMailboxKind::Apu, Set::Dcn21},        {V::Dcn301, true, SmuMailboxKind::Apu, Set::Dcn301},
      {V::Dcn31, true, SmuMailboxKind::Apu, Set::Dcn31},        {V::Dcn314, true, SmuMailboxKind::Apu, Set::Dcn314},
      {V::Dcn315, true, SmuMailboxKind::Apu, Set::Dcn315},      {V::Dcn316, true, SmuMailboxKind::Apu, Set::Dcn316},
      {V::Dcn35, true, SmuMailboxKind::Apu, Set::Dcn35},        {V::Dcn36, true, SmuMailboxKind::Apu, Set::Dcn35},
      {V::Dcn30, true, SmuMailboxKind::DiscreteGpu, Set::Dcn30Dgpu}, {V::Dcn303, true, SmuMailboxKind::DiscreteGpu, Set::Dcn30Dgpu},
      {V::Dcn321, true, SmuMailboxKind::DiscreteGpu, Set::Dcn32Dgpu}, {V::Dcn401, true, SmuMailboxKind::DiscreteGpu, Set::Dcn401Dgpu},
      {V::Dcn60, true, SmuMailboxKind::Dalsmc, Set::Dcn60},
      {V::Dcn20, false, SmuMailboxKind::Apu, Set::Count},       {V::Dcn201, false, SmuMailboxKind::Apu, Set::Count},
      {V::Dcn42, false, SmuMailboxKind::Apu, Set::Count},       {V::Dcn421, false, SmuMailboxKind::Apu, Set::Count},
      {V::Dce112, false, SmuMailboxKind::Apu, Set::Count},      {V::Unknown, false, SmuMailboxKind::Apu, Set::Count},
  };
  for (const Row& row : rows) {
    const Optional<AmdDisplaySmuRoute> route = amd_display_smu_route(row.version);
    CHECK(route.has_value() == row.present);
    if (route.has_value() && row.present) CHECK(route.value().mailbox == row.kind && route.value().set == row.set);
  }
  CHECK(amd_display_pp_clock_id(V::Dcn30, C::Dispclk) == 9 && amd_display_pp_clock_id(V::Dcn30, C::Dcfclk) == 8);
  CHECK(amd_display_pp_clock_id(V::Dcn30, C::Dppclk) == -1 && amd_display_pp_clock_id(V::Dcn30, C::Dtbclk) == 12);
  CHECK(amd_display_pp_clock_id(V::Dcn30, C::Pixclk) == 10 && amd_display_pp_clock_id(V::Dcn30, C::Phyclk) == 11);
  CHECK(amd_display_pp_clock_id(V::Dcn32, C::Dispclk) == 8 && amd_display_pp_clock_id(V::Dcn32, C::Dppclk) == 9);
  CHECK(amd_display_pp_clock_id(V::Dcn32, C::Dprefclk) == 10 && amd_display_pp_clock_id(V::Dcn32, C::Dcfclk) == 11);
  CHECK(amd_display_pp_clock_id(V::Dcn32, C::Phyclk) == -1);
  CHECK(amd_display_pp_clock_id(V::Dcn401, C::Dispclk) == 6 && amd_display_pp_clock_id(V::Dcn401, C::Dtbclk) == 10);
  CHECK(amd_display_pp_clock_id(V::Dcn401, C::Dclk1) == -1 && amd_display_pp_clock_id(V::Dcn401, C::Uclk) == 2);
  CHECK(amd_display_pp_clock_id(V::Dcn31, C::Dispclk) == -1);
}

void test_apu() {
  RegisterModel mmio("mp", 0x100000);
  FakeDriverTime time;
  FakeAmdDisplaySmu smu(mmio, SmuMailboxKind::Apu);
  smu.answer = [](const Message& m) { return Reply{1, m.id == 0x04 || m.id == 0x06 ? m.args[0] : 0}; };
  AmdDisplayClockRequests clocks(mmio, time, V::Dcn31);
  CHECK(clocks.available());
  uint32_t actual = 0;
  CHECK(clocks.set_dispclk(600'001, &actual) == ClockStatus::Ok && actual == 601'000);   // rounded up to whole MHz
  CHECK(clocks.set_dppclk(400'000, &actual) == ClockStatus::Ok && actual == 400'000);
  CHECK(clocks.set_hard_min_dcfclk(300'500) == ClockStatus::Ok);
  CHECK(clocks.set_deep_sleep_dcfclk(8'000) == ClockStatus::Ok);
  CHECK(clocks.set_dtbclk(600'000) == ClockStatus::Ok);
  CHECK(clocks.set_dtbclk(0) == ClockStatus::Ok);
  CHECK(clocks.set_display_count(2) == ClockStatus::Ok);
  CHECK(clocks.set_idle_optimizations(1) == ClockStatus::Ok);
  CHECK(smu.seen.size() == 8);
  if (smu.seen.size() == 8) {
    CHECK(sent(smu.seen[0], 0x04, 601) && sent(smu.seen[1], 0x06, 400) && sent(smu.seen[2], 0x07, 301) && sent(smu.seen[3], 0x08, 8));
    CHECK(sent(smu.seen[4], 0x17, 1) && sent(smu.seen[5], 0x17, 0) && sent(smu.seen[6], 0x0B, 2) && sent(smu.seen[7], 0x12, 1));
  }
  // dGPU-only requests and an unknown command.
  CHECK(clocks.set_hard_min(C::Dispclk, 600) == ClockStatus::NotSupported);
  CHECK(clocks.set_display_refresh_from_mall(true, 1, 1) == ClockStatus::NotSupported);
  smu.answer = [](const Message&) { return Reply{0xFE, 0}; };
  CHECK(clocks.set_dispclk(600'000) == ClockStatus::UnknownCommand);
  mmio.poke(0x16000 * 4 + 0x29B * 4, 1);
  smu.answer = [](const Message&) { return Reply{0xFF, 0}; };
  CHECK(clocks.set_dppclk(600'000) == ClockStatus::Failed);
  CHECK(mmio.peek((0x16000 + 0x29B) * 4) == 1);   // rewritten to OK so the next message does not wait

  // DCN 1.0 has neither DPPCLK nor DCFCLK messages; DPREFCLK it has.
  RegisterModel rmmio("mp", 0x100000);
  FakeAmdDisplaySmu raven(rmmio, SmuMailboxKind::Apu);
  raven.answer = [](const Message& m) { return Reply{1, m.args[0]}; };
  AmdDisplayClockRequests rv(rmmio, time, V::Dcn10);
  CHECK(rv.set_dppclk(400'000) == ClockStatus::NotSupported);
  CHECK(rv.set_hard_min_dcfclk(400'000) == ClockStatus::NotSupported);
  CHECK(rv.set_dtbclk(1) == ClockStatus::NotSupported);
  CHECK(raven.seen.empty());
  CHECK(rv.set_dprefclk(600'000, &actual) == ClockStatus::Ok && actual == 600'000 && sent(raven.seen[0], 0x05, 600));
  // DCN 3.1.6's DTB switch is SetDtbclkFreq (0x15), with the same on/off argument.
  RegisterModel smmio("mp", 0x100000);
  FakeAmdDisplaySmu s316(smmio, SmuMailboxKind::Apu);
  AmdDisplayClockRequests c316(smmio, time, V::Dcn316);
  uint32_t version = 0;
  s316.answer = [](const Message& m) { return Reply{1, m.id == 0x02 ? 0x00450A00u : 0}; };
  CHECK(c316.set_dtbclk(1) == ClockStatus::Ok && sent(s316.seen.back(), 0x15, 1));
  CHECK(c316.firmware_version(&version) == ClockStatus::Ok && version == 0x00450A00 && sent(s316.seen.back(), 0x02, 0));
}

void test_dgpu() {
  FakeDriverTime time;
  {
    RegisterModel mmio("mmio", 0x100000);
    FakeAmdDisplaySmu smu(mmio, SmuMailboxKind::DiscreteGpu);
    smu.answer = [](const Message& m) { return Reply{1, m.id == 0x0B ? 2000u : m.id == 0x0C ? 2500u : 0u}; };
    AmdDisplayClockRequests clocks(mmio, time, V::Dcn30);
    CHECK(clocks.set_dispclk(500'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 9u << 16 | 500));
    CHECK(clocks.set_hard_min_dcfclk(400'001) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 8u << 16 | 401));
    CHECK(clocks.set_dtbclk(600'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 12u << 16 | 600));
    CHECK(clocks.set_deep_sleep_dcfclk(8'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x0D, 8));
    CHECK(clocks.set_display_count(3) == ClockStatus::Ok && sent(smu.seen.back(), 0x0E, 3));
    CHECK(clocks.set_hard_max(C::Uclk, 1000) == ClockStatus::Ok && sent(smu.seen.back(), 0x0A, 2u << 16 | 1000));
    uint32_t mhz = 0;
    CHECK(clocks.dpm_frequency(C::Uclk, 3, &mhz) == ClockStatus::Ok && mhz == 2000 && sent(smu.seen.back(), 0x0B, 2u << 16 | 3));
    CHECK(clocks.dc_mode_max_frequency(C::Dispclk, &mhz) == ClockStatus::Ok && mhz == 2500 && sent(smu.seen.back(), 0x0C, 9u << 16));
    CHECK(clocks.set_display_refresh_from_mall(true, 5, 3) == ClockStatus::Ok && sent(smu.seen.back(), 0x0F, 3u << 7 | 5u << 1 | 1));
    const size_t count = smu.seen.size();
    CHECK(clocks.set_dppclk(400'000) == ClockStatus::NotSupported);   // DCN 3.0 has no DPPCLK id
    CHECK(clocks.set_dprefclk(600'000) == ClockStatus::NotSupported);
    CHECK(clocks.set_display_refresh_from_mall(true, 64, 0) == ClockStatus::BadArgument);
    CHECK(clocks.set_display_refresh_from_mall(true, 0, 1u << 25) == ClockStatus::BadArgument);
    CHECK(clocks.set_hard_min(C::Dispclk, 0x10000) == ClockStatus::BadArgument);
    CHECK(clocks.dpm_frequency(C::Uclk, 0x10000, &mhz) == ClockStatus::BadArgument);
    CHECK(clocks.set_hard_min(C::Dprefclk, 100) == ClockStatus::NotSupported);
    CHECK(smu.seen.size() == count);
    smu.answer = [](const Message&) { return Reply{0xFD, 0}; };
    CHECK(clocks.set_dispclk(500'000) == ClockStatus::Rejected);
    CHECK(mmio.peek(0x16274 * 4) == 0xFD);   // the dGPU path leaves the response as it is
  }
  {
    RegisterModel mmio("mmio", 0x100000);
    FakeAmdDisplaySmu smu(mmio, SmuMailboxKind::DiscreteGpu);
    AmdDisplayClockRequests clocks(mmio, time, V::Dcn32);
    CHECK(clocks.set_dispclk(1'200'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 8u << 16 | 1200));
    CHECK(clocks.set_dppclk(800'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 9u << 16 | 800));
    CHECK(clocks.set_hard_min_dcfclk(500'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 11u << 16 | 500));
    CHECK(clocks.set_display_refresh_from_mall(true, 1, 1) == ClockStatus::NotSupported);
  }
  {
    RegisterModel mmio("mmio", 0x100000);
    FakeAmdDisplaySmu smu(mmio, SmuMailboxKind::DiscreteGpu);
    AmdDisplayClockRequests clocks(mmio, time, V::Dcn401);
    CHECK(clocks.set_dispclk(1'000'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 6u << 16 | 1000));
    CHECK(clocks.set_dppclk(1'000'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 7u << 16 | 1000));
    CHECK(clocks.set_dtbclk(600'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x09, 10u << 16 | 600));
    CHECK(clocks.set_deep_sleep_dcfclk(10'000) == ClockStatus::Ok && sent(smu.seen.back(), 0x0D, 10));
  }
}

void test_dalsmc() {
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x100000);
  FakeAmdDisplaySmu smu(mmio, SmuMailboxKind::Dalsmc);
  AmdDisplaySmuMailbox probe(mmio, time, SmuMailboxKind::Dalsmc);
  CHECK(probe.message_offset() == 0x162A2 * 4 && probe.response_offset() == 0x162A3 * 4);
  CHECK(probe.argument_offset(0) == 0x162A4 * 4 && probe.argument_offset(3) == 0x162A7 * 4);
  AmdDisplayClockRequests clocks(mmio, time, V::Dcn60);

  // DISPCLK 600.5 MHz: 600 first; the SMU sets 600000 kHz, below the request, so 601; then GetDispclkFreq until it reaches 601 MHz.
  uint32_t get_calls = 0;
  smu.answer = [&](const Message& m) -> Reply {
    if (m.id == 0x03) return Reply{1, m.args[0] * 1000};
    if (m.id == 0x1A) return Reply{1, ++get_calls < 3 ? 590'000u : 600'500u};
    return Reply{};
  };
  uint32_t actual = 0;
  CHECK(clocks.set_dispclk(600'500, &actual) == ClockStatus::Ok && actual == 601'000);
  CHECK(smu.seen.size() == 5);
  if (smu.seen.size() == 5) {
    CHECK(sent(smu.seen[0], 0x03, 600) && sent(smu.seen[1], 0x03, 601));
    CHECK(smu.seen[0].args[1] == 0 && smu.seen[0].args[2] == 0 && smu.seen[0].args[3] == 0);
    CHECK(smu.seen[2].id == 0x1A && smu.seen[4].id == 0x1A);
  }
  // A clock that is met by the rounded-down request is not sent twice.
  smu.seen.clear();
  get_calls = 10;
  CHECK(clocks.set_dispclk(600'000) == ClockStatus::Ok && smu.seen.size() == 2);

  // The reported clock never reaches the request: 500 us polls for 1 s.
  smu.seen.clear();
  smu.answer = [](const Message& m) { return Reply{1, m.id == 0x1B ? 100'000u : m.args[0] * 1000}; };
  uint64_t before = time.total_delay_us();
  CHECK(clocks.set_dppclk(400'000) == ClockStatus::Timeout);
  CHECK(time.total_delay_us() - before >= 1'000'000 && smu.seen.size() >= 1000 && sent(smu.seen[0], 0x04, 400));
  // A Get that fails ends the wait with its status.
  smu.answer = [](const Message& m) { return Reply{m.id == 0x0F ? 0xFFu : 1u, m.args[0] * 1000}; };
  before = time.total_delay_us();
  CHECK(clocks.set_dtbclk(600'000) == ClockStatus::Failed && time.total_delay_us() - before < 1'000'000);
  CHECK(mmio.peek(0x162A3 * 4) == 0xFF);   // DALSMC does not rewrite a failure

  // Hard minimum DCFCLK: ReturnHardMinStatus until non-zero.
  smu.seen.clear();
  uint32_t status_calls = 0;
  smu.answer = [&](const Message& m) { return Reply{1, m.id == 0x19 ? (++status_calls >= 3 ? 1u : 0u) : 0u}; };
  CHECK(clocks.set_hard_min_dcfclk(800'000) == ClockStatus::Ok);
  CHECK(smu.seen.size() == 4 && sent(smu.seen[0], 0x05, 800) && smu.seen[3].id == 0x19);
  smu.answer = [](const Message&) { return Reply{1, 0}; };
  before = time.total_delay_us();
  CHECK(clocks.set_hard_min_dcfclk(800'000) == ClockStatus::Timeout && time.total_delay_us() - before >= 1'000'000);
  // A failed Set is not confirmed.
  smu.seen.clear();
  smu.answer = [](const Message&) { return Reply{0xFC, 0}; };
  CHECK(clocks.set_dispclk(500'000) == ClockStatus::Busy && smu.seen.size() == 1);
  smu.answer = [](const Message& m) { return Reply{1, m.args[0]}; };
  CHECK(clocks.set_idle_optimizations(7) == ClockStatus::Ok && sent(smu.seen.back(), 0x0D, 7));
  CHECK(clocks.set_display_count(1) == ClockStatus::NotSupported);   // DCN 6.0 has no such message
  // Four arguments go out as given.
  const uint32_t qos[4] = {2, 1000, 2000, 3000};
  CHECK(clocks.send4(M::UpdateUtmQosParams, qos) == ClockStatus::Ok);
  CHECK(smu.seen.back().id == 0x15 && smu.seen.back().args[1] == 1000 && smu.seen.back().args[3] == 3000);

  // The first wait's outcome is not checked: a response stuck at 0 delays the message but does not stop it.
  RegisterModel stuck("mmio", 0x100000);
  FakeAmdDisplaySmu silent(stuck, SmuMailboxKind::Dalsmc, 0);
  AmdDisplayClockRequests late(stuck, time, V::Dcn60);
  uint32_t pmfw = 0;
  silent.answer = [](const Message&) { return Reply{1, 0x10203}; };
  CHECK(late.firmware_version(&pmfw) == ClockStatus::Ok && pmfw == 0x10203 && silent.seen.size() == 1);
  // The other mailboxes refuse arguments beyond the first.
  RegisterModel apu_mmio("mp", 0x100000);
  AmdDisplaySmuMailbox apu(apu_mmio, time, SmuMailboxKind::Apu);
  CHECK(apu.send4(0x04, qos) == ClockStatus::BadArgument && apu_mmio.writes().empty());
  CHECK(apu.send(0, 1) == ClockStatus::BadArgument);
}

void test_not_supported() {
  FakeDriverTime time;
  const V versions[] = {V::Dcn20, V::Dcn201, V::Dcn42, V::Dce112, V::Unknown};
  for (const V v : versions) {
    RegisterModel mmio("mmio", 0x100000);
    AmdDisplayClockRequests clocks(mmio, time, v);
    CHECK(!clocks.available());
    CHECK(clocks.set_dispclk(600'000) == ClockStatus::NotSupported);
    CHECK(clocks.set_dppclk(600'000) == ClockStatus::NotSupported);
    CHECK(clocks.set_hard_min_dcfclk(600'000) == ClockStatus::NotSupported);
    CHECK(clocks.set_dtbclk(600'000) == ClockStatus::NotSupported);
    CHECK(clocks.set_display_count(1) == ClockStatus::NotSupported);
    CHECK(mmio.writes().empty());
  }
}

// DCN 3.2: the SMU owns DENTIST; entering DID 127 asks for the DID-126 clock first and adds pixels, leaving it drops pixels first.
void test_dcn32_did127() {
  RegisterModel mmio("display", 0x1000000);
  FakeDriverTime time;
  const AmdDisplayIdentity id = amd_display_identify_by_ip(3, 2, 0, 0, 0, 0);
  AmdDisplayRegisterMap map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id));
  AmdDisplayClocks clocks(map, time, id.version);
  FakeAmdDisplaySmu smu(mmio, SmuMailboxKind::DiscreteGpu);
  AmdDisplayClockRequests requests(mmio, time, id.version);
  auto at = [&](R reg, uint32_t instance = 0) {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  };
  const uint64_t dentist = at(R::DentistDispclkCntl);
  CHECK(dentist != ~uint64_t{0} && dentist != 0x1628A * 4);
  const driver::RegisterField did = map.field(Fd::DentistDispclkCntl_DentistDispclkWdivider);
  mmio.poke(dentist, did.place(0x20));
  // The SMU moves DENTIST: the DID follows the requested clock.
  const uint32_t vco = 3'600'000;
  smu.answer = [&](const Message& m) {
    if (m.id == 0x09 && (m.args[0] >> 16) == 8) mmio.poke(dentist, did.place(amd_display_dentist_did(vco, (m.args[0] & 0xFFFF) * 1000)));
    return Reply{};
  };
  // DCN 3.2's companion has no DIG_FIFO_STATUS: a crossing with an active DIG stream is refused before any request.
  const AmdDisplayActiveStream streams[] = {{1, 2}};
  CHECK(!clocks.fifo_correction_possible(ArrayView<const AmdDisplayActiveStream>(streams, 1)));
  CHECK(clocks.fifo_correction_possible({}));
  CHECK(requests.set_dispclk_with_fifo_correction(clocks, 28'125, vco, ArrayView<const AmdDisplayActiveStream>(streams, 1)) ==
        ClockStatus::MissingRegister);
  CHECK(smu.seen.empty() && did.take(uint32_t(mmio.peek(dentist))) == 0x20);
  // Not crossing DID 127: the streams need no correction, the request goes out.
  CHECK(requests.set_dispclk_with_fifo_correction(clocks, 400'000, vco, ArrayView<const AmdDisplayActiveStream>(streams, 1)) == ClockStatus::Ok);
  CHECK(smu.seen.size() == 1 && sent(smu.seen[0], 0x09, 8u << 16 | 400));
  // Entering 127 (28125 kHz) with no DIG stream: the DID-126 clock first (4 x 3.6 GHz / 248 = 58064 kHz -> 58 MHz), then 29 MHz.
  smu.seen.clear();
  CHECK(requests.set_dispclk_with_fifo_correction(clocks, 28'125, vco, {}) == ClockStatus::Ok);
  CHECK(smu.seen.size() == 2);
  if (smu.seen.size() == 2) CHECK(sent(smu.seen[0], 0x09, 8u << 16 | 58) && sent(smu.seen[1], 0x09, 8u << 16 | 29));
  // Leaving 127: one request.
  mmio.poke(dentist, did.place(0x7F));
  smu.seen.clear();
  CHECK(requests.set_dispclk_with_fifo_correction(clocks, 600'000, vco, {}) == ClockStatus::Ok);
  CHECK(smu.seen.size() == 1 && sent(smu.seen[0], 0x09, 8u << 16 | 600));
  // The DID-126 request failing ends the change there.
  smu.answer = [](const Message&) { return Reply{0xFF, 0}; };
  smu.seen.clear();
  CHECK(requests.set_dispclk_with_fifo_correction(clocks, 28'125, vco, {}) == ClockStatus::Failed && smu.seen.size() == 1);
  CHECK(requests.set_dispclk_with_fifo_correction(clocks, 0, vco, {}) == ClockStatus::BadArgument);
  CHECK(requests.set_dispclk_with_fifo_correction(clocks, 600'000, 0, {}) == ClockStatus::BadArgument);
  // Only DCN 3.2 runs it here (DCN 2.x writes DENTIST itself).
  AmdDisplayClockRequests dcn30(mmio, time, V::Dcn30);
  CHECK(dcn30.set_dispclk_with_fifo_correction(clocks, 600'000, vco, {}) == ClockStatus::NotSupported);
}

}  // namespace

int main() {
  test_message_sets();
  test_routes();
  test_apu();
  test_dgpu();
  test_dalsmc();
  test_not_supported();
  test_dcn32_did127();
  if (g_failed == 0) printf("AmdDisplayClockRequestsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
