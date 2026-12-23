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

// Performance counters of a Vivante GC core (GCSeries.md section 15 "Performance counters", section 17 PM_QUERY_DOM / PM_QUERY_SIG and
// the submission's requests): the domain and signal lists, the query iteration, the exact register writes of a sample (profile selectors,
// per-pipe sums, the cycle counters of GC880/GC2000/GC2100), the request checks (every rule, every single-bit flip of a valid request) and
// the PRE/POST sync-point work with module clock gating. Expected values are worked out by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeVivGcProfile.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kClockBase = 64u << 2;   // HI_CLOCK_CONTROL: FSCALE_VAL 64, nothing else

struct Core {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel hi{"hi", 0x4000, &log};
  FakeVivGcProfile profile{hi};
  VivGcIdentity id;
  Core(uint32_t model, uint32_t pipes, bool pipe_2d = false) {
    id.model = model;
    id.revision = 0x5108;
    id.set(kFeatures_Pipe3d);
    if (pipe_2d) id.set(kFeatures_Pipe2d);
    id.pixel_pipes = pipes;
    hi.define(reg::kHiClockControl).read_only((1u << 16) | (1u << 17)).reset_value(kClockBase | (1u << 16) | (1u << 17));
    hi.define(reg::kPmPowerControls).reset_value(reg::kPmPowerControls_EnableModuleClockGating.mask() | (0x10u << 16));
  }
};

bool same(const char* a, const char* b) { return a && b && strcmp(a, b) == 0; }

void test_lists() {
  const ArrayView<const PerfDomain> d3 = perf_domains(Pipe::ThreeD);
  const char* names[] = {"HI", "PE", "SH", "PA", "SE", "RA", "TX", "MC"};
  const uint64_t counts[] = {7, 4, 9, 6, 2, 7, 9, 3};
  CHECK(d3.size() == 8);
  for (uint32_t i = 0; i < 8 && i < d3.size(); ++i) {
    CHECK(same(d3[i].name, names[i]));
    CHECK(d3[i].signals.size() == counts[i]);
  }
  const ArrayView<const PerfDomain> d2 = perf_domains(Pipe::TwoD);
  CHECK(d2.size() == 1 && same(d2[0].name, "PE") && d2[0].signals.size() == 1 && same(d2[0].signals[0].name, "PIXELS_RENDERED_2D"));
  CHECK(perf_domains(Pipe::None).empty());
  // Spot checks against the register companion's selector values.
  const PerfSignal& texld = d3[2].signals[6];
  CHECK(same(texld.name, "VTX_TEXLD_INST_COUNTER") && texld.selector == 12 && texld.per_pipe && texld.config == 0x470 && texld.field.shift == 24);
  const PerfSignal& culled = d3[3].signals[5];
  CHECK(same(culled.name, "CULLED_COUNTER") && culled.selector == 8 && culled.per_pipe && culled.config == 0x474 && culled.reg == 0x460);
  CHECK(!d3[3].signals[2].per_pipe && d3[3].signals[3].per_pipe);   // PA: the last three per pipe
  CHECK(!d3[2].signals[2].per_pipe && d3[2].signals[3].per_pipe);   // SH: the last six per pipe
  const PerfSignal& axi = d3[0].signals[6];
  CHECK(same(axi.name, "AXI_CYCLES_WRITE_DATA_STALLED") && axi.selector == 2 && axi.config == 0x478 && axi.field.shift == 8 && axi.reg == 0x46C);
  CHECK(d3[0].signals[0].read == PerfRead::Direct && d3[0].signals[0].per_pipe && d3[0].signals[0].reg == 0x40);
  CHECK(d3[7].signals[2].selector == 3 && d3[7].signals[2].reg == 0x468);
  CHECK(d2[0].signals[0].selector == 11 && d2[0].signals[0].per_pipe);
  for (const PerfDomain& domain : d3)
    for (const PerfSignal& signal : domain.signals)
      if (signal.read == PerfRead::Profile) CHECK(signal.field.place(signal.selector) == signal.selector << signal.field.shift);
}

void test_query() {
  Core both(0x3000, 1, true);
  CHECK(perf_query_domain_count(both.id) == 9);
  PerfDomainInfo info;
  CHECK(perf_query_domain_info(both.id, 0, &info) && info.id == 0 && info.next == 1 && same(info.name, "HI") && info.signal_count == 7);
  CHECK(perf_query_domain_info(both.id, 7, &info) && same(info.name, "MC") && info.next == 8);
  CHECK(perf_query_domain_info(both.id, 8, &info) && same(info.name, "PE") && info.signal_count == 1 && info.next == kPerfQueryDomainEnd);
  CHECK(!perf_query_domain_info(both.id, 9, &info));
  CHECK(!perf_query_domain_info(both.id, 0xFF, &info));
  CHECK(!perf_query_domain_info(both.id, 0, nullptr));
  // Iterating as user space does visits every domain once.
  uint32_t visited = 0;
  for (uint32_t iter = 0; iter != kPerfQueryDomainEnd && visited < 20; ++visited) {
    CHECK(perf_query_domain_info(both.id, iter, &info));
    iter = info.next;
  }
  CHECK(visited == 9);
  PerfSignalInfo signal;
  CHECK(perf_query_signal_info(both.id, 2, 0, &signal) && same(signal.name, "SHADER_CYCLES") && signal.next == 1);
  CHECK(perf_query_signal_info(both.id, 2, 8, &signal) && same(signal.name, "PXL_TEXLD_INST_COUNTER") && signal.next == kPerfQuerySignalEnd);
  CHECK(!perf_query_signal_info(both.id, 2, 9, &signal));
  CHECK(!perf_query_signal_info(both.id, 9, 0, &signal));
  CHECK(perf_query_signal_info(both.id, 8, 0, &signal) && same(signal.name, "PIXELS_RENDERED_2D") && signal.next == kPerfQuerySignalEnd);

  VivGcIdentity only_2d;
  only_2d.set(kFeatures_Pipe2d);
  CHECK(perf_query_domain_count(only_2d) == 1);
  CHECK(perf_query_domain_info(only_2d, 0, &info) && same(info.name, "PE") && info.next == kPerfQueryDomainEnd);
  VivGcIdentity none;
  CHECK(perf_query_domain_count(none) == 0 && !perf_query_domain_info(none, 0, &info));
}

void test_sample_profile() {
  Core core(0x3000, 2);
  VivGcHardware hw(core.hi, core.id, core.time);
  // PA INPUT_VTX_COUNTER: not per pipe. The whole CONFIG1 written, then PA_READ.
  const PerfSignal& vtx = perf_domains(Pipe::ThreeD)[3].signals[0];
  CHECK(perf_sample(hw, vtx) == FakeVivGcProfile::value(reg::kMcProfilePaRead, 3, 0));
  CHECK(core.hi.wrote_exactly({{reg::kMcProfileConfig1, 3}}));
  // RA CULLED_QUAD_COUNT: field at bits 23:16, the other fields 0.
  core.hi.clear_log();
  CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[5].signals[6]) == FakeVivGcProfile::value(reg::kMcProfileRaRead, 11, 0));
  CHECK(core.hi.wrote_exactly({{reg::kMcProfileConfig1, 11u << 16}}));

  // PE PIXEL_COUNT_DRAWN_BY_DEPTH_PIPE: per pipe on a two-pipe core.
  core.hi.clear_log();
  core.profile.clear();
  const PerfSignal& drawn = perf_domains(Pipe::ThreeD)[1].signals[3];
  const uint32_t expected = FakeVivGcProfile::value(reg::kMcProfilePeRead, 3, 0) + FakeVivGcProfile::value(reg::kMcProfilePeRead, 3, 1);
  CHECK(perf_sample(hw, drawn) == expected);
  CHECK(core.hi.wrote_exactly({
      {reg::kHiClockControl, kClockBase | (0u << 20)},
      {reg::kMcProfileConfig0, 3u << 16},
      {reg::kHiClockControl, kClockBase | (1u << 20)},
      {reg::kMcProfileConfig0, 3u << 16},
      {reg::kHiClockControl, kClockBase | (0u << 20)},   // pipe 0 selected again
  }));
  const std::vector<FakeVivGcProfile::Read> reads = core.profile.reads();
  CHECK(reads.size() == 2 && reads[0].pipe == 0 && reads[1].pipe == 1 && reads[1].selector == 3);
  CHECK(reg::kHiClockControl_DebugPixelPipe.take(static_cast<uint32_t>(core.hi.peek(reg::kHiClockControl))) == 0);

  // HI TOTAL_WRITE_BYTES8: a direct per-pipe register (no config write).
  core.hi.clear_log();
  CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[0].signals[1]) ==
        FakeVivGcProfile::value(reg::kHiProfileWriteBytes8, 0, 0) + FakeVivGcProfile::value(reg::kHiProfileWriteBytes8, 0, 1));
  CHECK(core.hi.writes_to(reg::kMcProfileConfig0).empty() && core.hi.writes_to(reg::kMcProfileConfig2).empty());
  CHECK(core.hi.writes_to(reg::kHiClockControl).size() == 3);
}

void test_sample_pipes_edge() {
  // pixel_pipes 0 is taken as one pipe; a soft-reset or divider-load bit read back is never written again.
  Core core(0x3000, 0);
  core.hi.poke(reg::kHiClockControl, kClockBase | (1u << 9) | (1u << 12) | (5u << 20) | (1u << 16));
  VivGcHardware hw(core.hi, core.id, core.time);
  const PerfSignal& pe2d = perf_domains(Pipe::TwoD)[0].signals[0];
  CHECK(perf_sample(hw, pe2d) == FakeVivGcProfile::value(reg::kMcProfilePeRead, 11, 0));
  CHECK(core.hi.wrote_exactly({{reg::kHiClockControl, kClockBase}, {reg::kMcProfileConfig0, 11u << 16}, {reg::kHiClockControl, kClockBase}}));
  // More pipes than the 4-bit field: clamped to 16.
  Core many(0x3000, 40);
  VivGcHardware hw_many(many.hi, many.id, many.time);
  (void)perf_sample(hw_many, pe2d);
  CHECK(many.hi.writes_to(reg::kHiClockControl).size() == 17);
}

void test_cycles() {
  for (uint32_t model : {0x880u, 0x2000u, 0x2100u}) {
    Core core(model, 1);
    VivGcHardware hw(core.hi, core.id, core.time);
    CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[0].signals[2]) == FakeVivGcProfile::value(reg::kMcProfileCycleCounter, 0, 0));
    CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[0].signals[3]) == FakeVivGcProfile::value(reg::kHiProfileTotalCycles, 0, 0));
  }
  Core core(0x3000, 1);
  VivGcHardware hw(core.hi, core.id, core.time);
  CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[0].signals[2]) == FakeVivGcProfile::value(reg::kHiProfileTotalCycles, 0, 0));
  CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[0].signals[3]) == FakeVivGcProfile::value(reg::kHiProfileIdleCycles, 0, 0));
  // AXI stalls through CONFIG2's HI field.
  core.hi.clear_log();
  CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[0].signals[4]) == FakeVivGcProfile::value(reg::kMcProfileHiRead, 0, 0));
  CHECK(core.hi.wrote_exactly({{reg::kMcProfileConfig2, 0}}));
  core.hi.clear_log();
  CHECK(perf_sample(hw, perf_domains(Pipe::ThreeD)[0].signals[5]) == FakeVivGcProfile::value(reg::kMcProfileHiRead, 1, 0));
  CHECK(core.hi.wrote_exactly({{reg::kMcProfileConfig2, 1u << 8}}));
}

VivGcPerfRequest request(uint32_t flags, uint32_t domain, uint32_t signal, ArrayView<uint32_t> buffer, uint32_t offset, uint32_t sequence = 7) {
  VivGcPerfRequest r;
  r.flags = flags;
  r.domain = domain;
  r.signal = signal;
  r.buffer = buffer;
  r.read_offset = offset;
  r.sequence = sequence;
  return r;
}

void test_checks() {
  uint32_t storage[8] = {};
  const ArrayView<uint32_t> buffer(storage);
  auto one = [&](const VivGcPerfRequest& r, Pipe pipe = Pipe::ThreeD) { return check_perf_requests(ArrayView<const VivGcPerfRequest>(&r, 1), pipe); };
  CHECK(one(request(kPerfPre, 0, 0, buffer, 1)) == PerfRequestError::None);
  CHECK(one(request(kPerfPost, 7, 2, buffer, 7)) == PerfRequestError::None);
  CHECK(one(request(0, 0, 0, buffer, 1)) == PerfRequestError::BadFlags);
  CHECK(one(request(kPerfPre | kPerfPost, 0, 0, buffer, 1)) == PerfRequestError::BadFlags);
  CHECK(one(request(4, 0, 0, buffer, 1)) == PerfRequestError::BadFlags);
  CHECK(one(request(kPerfPre, 8, 0, buffer, 1)) == PerfRequestError::BadDomain);
  CHECK(one(request(kPerfPre, 1, 0, buffer, 1), Pipe::TwoD) == PerfRequestError::BadDomain);
  CHECK(one(request(kPerfPre, 0, 0, buffer, 1), Pipe::None) == PerfRequestError::BadDomain);
  CHECK(one(request(kPerfPre, 0, 0, buffer, 1), Pipe::TwoD) == PerfRequestError::None);
  CHECK(one(request(kPerfPre, 0, 1, buffer, 1), Pipe::TwoD) == PerfRequestError::BadSignal);
  CHECK(one(request(kPerfPre, 4, 2, buffer, 1)) == PerfRequestError::BadSignal);
  CHECK(one(request(kPerfPre, 0, 0, buffer, 0)) == PerfRequestError::BadOffset);
  CHECK(one(request(kPerfPre, 0, 0, buffer, 8)) == PerfRequestError::BadOffset);
  CHECK(one(request(kPerfPre, 0, 0, ArrayView<uint32_t>(), 1)) == PerfRequestError::BadOffset);
  CHECK(one(request(kPerfPre, 0, 0, buffer.first(1), 1)) == PerfRequestError::BadOffset);
  std::vector<VivGcPerfRequest> many(kMaxPerfRequests + 1, request(kPerfPre, 0, 0, buffer, 1));
  CHECK(check_perf_requests(ArrayView<const VivGcPerfRequest>(many.data(), kMaxPerfRequests), Pipe::ThreeD) == PerfRequestError::None);
  CHECK(check_perf_requests(ArrayView<const VivGcPerfRequest>(many.data(), many.size()), Pipe::ThreeD) == PerfRequestError::TooMany);
  CHECK(check_perf_requests(ArrayView<const VivGcPerfRequest>(), Pipe::None) == PerfRequestError::None);
  CHECK(strcmp(perf_request_error_name(PerfRequestError::BadOffset), "read offset 0 or outside the buffer") == 0);

  // Every single-bit flip of the fields of a valid request: accepted exactly when the rules (written out independently here) hold.
  const VivGcPerfRequest valid = request(kPerfPost, 2, 5, buffer, 3);
  uint32_t accepted = 0, rejected = 0;
  for (uint32_t field = 0; field < 3 + 1; ++field) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      VivGcPerfRequest r = valid;
      uint32_t* target = field == 0 ? &r.flags : field == 1 ? &r.domain : field == 2 ? &r.signal : &r.read_offset;
      *target ^= 1u << bit;
      const uint64_t signals[] = {7, 4, 9, 6, 2, 7, 9, 3};
      const bool ok = (r.flags == 1 || r.flags == 2) && r.domain < 8 && r.signal < signals[r.domain < 8 ? r.domain : 0] && r.read_offset != 0 &&
                      r.read_offset < 8;
      const PerfRequestError error = one(r);
      CHECK((error == PerfRequestError::None) == ok);
      accepted += ok;
      rejected += !ok;
    }
  }
  CHECK(accepted > 0 && rejected > 0);
}

void test_pre_post() {
  Core core(0x3000, 2);
  VivGcHardware hw(core.hi, core.id, core.time);
  uint32_t a[4] = {}, b[4] = {};
  const VivGcPerfRequest requests[] = {
      request(kPerfPre, 3, 0, ArrayView<uint32_t>(a), 1, 11),    // PA INPUT_VTX_COUNTER before
      request(kPerfPost, 3, 0, ArrayView<uint32_t>(a), 2, 11),   // ... and after
      request(kPerfPost, 1, 0, ArrayView<uint32_t>(b), 3, 22),   // PE killed by colour, per pipe, after
  };
  const ArrayView<const VivGcPerfRequest> view(requests);
  const uint32_t gated = reg::kPmPowerControls_EnableModuleClockGating.mask() | (0x10u << 16);
  CHECK(perf_sample_pre(hw, view, Pipe::ThreeD));
  CHECK(a[1] == FakeVivGcProfile::value(reg::kMcProfilePaRead, 3, 0) && a[2] == 0 && b[3] == 0);
  CHECK(a[0] == 0 && b[0] == 0);   // no sequence before the POST samples
  CHECK(core.hi.wrote_exactly({{reg::kPmPowerControls, gated & ~1u}, {reg::kMcProfileConfig1, 3}}));
  std::vector<FakeVivGcProfile::Read> reads = core.profile.reads();
  CHECK(reads.size() == 1 && !reads[0].gating);   // sampled with module clock gating off

  core.hi.clear_log();
  core.profile.clear();
  CHECK(perf_sample_post(hw, view, Pipe::ThreeD));
  CHECK(a[2] == FakeVivGcProfile::value(reg::kMcProfilePaRead, 3, 0));
  CHECK(b[3] == FakeVivGcProfile::value(reg::kMcProfilePeRead, 0, 0) + FakeVivGcProfile::value(reg::kMcProfilePeRead, 0, 1));
  CHECK(a[1] == FakeVivGcProfile::value(reg::kMcProfilePaRead, 3, 0));   // the PRE value stays
  CHECK(a[0] == 11 && b[0] == 22);
  CHECK(core.hi.wrote_exactly({
      {reg::kMcProfileConfig1, 3},
      {reg::kHiClockControl, kClockBase},
      {reg::kMcProfileConfig0, 0},
      {reg::kHiClockControl, kClockBase | (1u << 20)},
      {reg::kMcProfileConfig0, 0},
      {reg::kHiClockControl, kClockBase},
      {reg::kPmPowerControls, gated},   // gating back on after the samples
  }));
  reads = core.profile.reads();
  CHECK(reads.size() == 3);
  for (const FakeVivGcProfile::Read& read : reads) CHECK(!read.gating);
  // A request that does not fit the exec state (never after the check) is skipped and reported.
  uint32_t c[2] = {};
  const VivGcPerfRequest bad[] = {request(kPerfPost, 5, 0, ArrayView<uint32_t>(c), 1, 33)};
  CHECK(!perf_sample_post(hw, ArrayView<const VivGcPerfRequest>(bad), Pipe::TwoD));
  CHECK(c[1] == 0 && c[0] == 33);
}

void test_old_pm_offset() {
  // GC300 before revision 0x2000: the PM block sits 0x100 higher (section 6); the gating switch follows it.
  EventLog log;
  FakeDriverTime time(&log);
  RegisterModel hi("hi", 0x4000, &log);
  FakeVivGcProfile profile(hi, 0x100);
  VivGcIdentity id;
  id.model = kModelGc300;
  id.revision = 0x1000;
  id.set(kFeatures_Pipe2d);
  id.pixel_pipes = 1;
  hi.define(reg::kPmPowerControls + 0x100).reset_value(1);
  VivGcHardware hw(hi, id, time);
  uint32_t buffer[2] = {};
  const VivGcPerfRequest r[] = {request(kPerfPre, 0, 0, ArrayView<uint32_t>(buffer), 1)};
  CHECK(perf_sample_pre(hw, ArrayView<const VivGcPerfRequest>(r), Pipe::TwoD));
  CHECK(hi.peek(reg::kPmPowerControls + 0x100) == 0 && hi.writes_to(reg::kPmPowerControls).empty());
  CHECK(profile.reads().size() == 1 && !profile.reads()[0].gating);
  CHECK(perf_sample_post(hw, ArrayView<const VivGcPerfRequest>(r), Pipe::TwoD));
  CHECK(hi.peek(reg::kPmPowerControls + 0x100) == 1);
}

}  // namespace

int main() {
  test_lists();
  test_query();
  test_sample_profile();
  test_sample_pipes_edge();
  test_cycles();
  test_checks();
  test_pre_post();
  test_old_pm_offset();
  if (g_failed) {
    printf("VivGcPerfTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcPerfTest: all passed\n");
  return 0;
}
