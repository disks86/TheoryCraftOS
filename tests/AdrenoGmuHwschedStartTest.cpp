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
// KGSL's HWSCHED start sequence and warm boot (AdrenoGmu/AdrenoGmuHwschedStart, docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 6, 9.1 and
// 9.8) against the HWSCHED firmware model tests/FakeAdrenoGmuHwsched.hpp: the exact message order with every feature, the minimal order, the
// DCVS_DATA and GMU_SCALING_DATA tables word by word, requests served during START, GET_VALUE(GMU_WARMBOOT), the RECORD bit on exactly the
// recorded messages (replies included), the recorded second START, QUERY_SCRATCH, the GPU boot recording, a warm boot that replays both
// recordings, a forced cold boot, a failure at every message (recording off, both recordings forgotten), and the input refusals.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuHwsched.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwschedStart.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuCounters;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::FakeAdrenoGmuHwsched;
using drivertest::FakeAdrenoGmuHwschedEvents;
using drivertest::FakeAdrenoGmuRequestMemory;
using drivertest::RegisterModel;
using Words = std::vector<uint32_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kHfiGmuAddress = 0x60010000;
constexpr uint32_t kA830 = 0x44050001, kA840 = 0x44050a01;
constexpr uint32_t kGmuScratch = 0x00010000, kGpuScratch = 0x00011000;
constexpr uint32_t kHfi25 = 0x20050000;

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  std::vector<uint32_t> hfi_memory = std::vector<uint32_t>(AdrenoGmuHfiQueues::kBufferBytes / 4);
  const ChipInfo* chip;
  AdrenoGmuRegisterMap map;
  AdrenoGmuHfiQueues queues;
  AdrenoGmuHfiChannel channel;
  FakeAdrenoGmuFirmware firmware;
  FakeAdrenoGmuHwsched model{firmware};
  FakeAdrenoGmuRequestMemory memory;
  FakeAdrenoGmuCounters counters;
  FakeAdrenoGmuHwschedEvents events;
  AdrenoGmuHwschedServer server;
  AdrenoGmuWarmboot warmboot;

  explicit World(uint32_t chip_id, bool status_words = false)
      : chip(find_chip(chip_id, {})), firmware(gmu, kGmuOffset, FakeAdrenoGmuFirmware::Scheme::V2) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    if (map.bind(*chip, chip->power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    ByteView view(reinterpret_cast<uint8_t*>(hfi_memory.data()), AdrenoGmuHfiQueues::kBufferBytes);
    if (!queues.init(view, kHfiGmuAddress, HfiVersion::V2)) printf("init failed\n");
    firmware.set_hfi_memory(view.data(), AdrenoGmuHfiQueues::kBufferBytes, kHfiGmuAddress);
    channel.bind(map, queues, time);
    if (status_words) {
      firmware.with_status = true;
      channel.set_firmware_hfi_version(kHfi25);
    }
    HwschedWindows windows;
    if (!default_hwsched_windows(*chip, &windows)) printf("no windows\n");
    if (!server.bind(channel, queues, map, memory, events, &counters, windows, false)) printf("server bind failed\n");
    warmboot.set_scratch({kGmuScratch, kWarmbootScratchBytes}, {kGpuScratch, kWarmbootScratchBytes});
  }
  Words ids() const {
    Words out;
    for (const auto& m : firmware.received)
      if (m.type == 0) out.push_back(m.id);
    return out;
  }
  // Commands (not replies) from index `from` on.
  std::vector<FakeAdrenoGmuFirmware::Message> commands(size_t from = 0) const {
    std::vector<FakeAdrenoGmuFirmware::Message> out;
    for (const auto& m : firmware.received)
      if (m.type == 0) out.push_back(m);
    out.erase(out.begin(), out.begin() + static_cast<long>(from < out.size() ? from : out.size()));
    return out;
  }
  bool clean() const { return model.violations.empty() && firmware.violations.empty() && memory.violations.empty() && map.bad_accesses() == 0; }
};

FrequencyTable table_of(std::initializer_list<uint64_t> hz) {
  FrequencyTable t;
  for (uint64_t f : hz) t.entry[t.count++].hz = f;
  return t;
}

// Everything a start needs; `full` turns every optional part on.
struct Inputs {
  FrequencyTable gpu = table_of({0, 300'000'000, 600'000'000}), gmu = table_of({0, 200'000'000, 500'000'000});
  uint32_t gx[3] = {1, 2, 3}, cx[3] = {4, 5, 6}, dep[3] = {7, 8, 9};
  BandwidthTable bw;
  DcvsBusLevel bus[2] = {{1, 0, 2}, {3, 2, 4}};
  uint32_t ddr[5] = {200, 400, 800, 1600, 3200};
  uint32_t thresholds[3] = {0, 3, 0};
  GmuDcvsData dcvs;
  HfiValue logs[2] = {{kValueLogStreamEnable, 0, 1}, {kValueLogGroup, 0, 0xff}};
  HwschedStartInput input;
  explicit Inputs(bool full) {
    bw.levels = 1, bw.ddr_commands = 3, bw.cnoc_commands = 1;
    input.perf = PerfTableInput{&gpu, &gmu, gx, cx, dep};
    input.bandwidth = &bw;
    input.default_perf_index = 2;
    input.default_bandwidth_word = 0x10003;
    if (!full) return;
    gpu.entry[2].acd_level = 0xa0;
    dcvs.gpu_levels = 3;
    dcvs.default_level = 1;
    dcvs.bus_width = 4;
    dcvs.ddr_channels = 2;
    dcvs.bus = ArrayView<const DcvsBusLevel>(bus, 2);
    dcvs.ddr_frequencies = ddr;
    dcvs.gmu_thresholds = thresholds;
    input.gmu_dcvs = &dcvs;
    input.bcl = true;
    input.bcl_data = kBclDataA840;
    input.ifpc = true;
    input.minbw = true;
    input.thermal = true;
    input.slice_mask = 0x7;
    input.kprof = input.lsr = input.perf_counters_in_use = input.dms = input.bail_out_timer = input.gmu_stats = true;
    input.log_values = logs;
    input.hw_fence = input.preemption = input.lpac = input.aqe = input.soft_reset = input.fast_context_destroy = input.dcvs_profile = true;
  }
};

// The CP bring-up of the family unit: one ISSUE_CMD_RAW.
struct CpInit final : IAdrenoGmuGpuBoot {
  HfiResult result = HfiResult::Ok;
  uint32_t calls = 0;
  HfiResult initialize_cp(AdrenoGmuHfiChannel& channel) override {
    ++calls;
    if (result != HfiResult::Ok) return result;
    const uint32_t packet[] = {0x70d10008, 0xff};
    return channel.send(kHfiIssueCmdRaw, packet);
  }
};

// The id sequence of a cold start with every feature on (A840), without warm boot.
const Words kFullSequence{15, 3, 11, 15, 15, 11, 7, 13, 11, 11, 8, 11, 15, 11, 11, 11, 9, 11, 11, 11, 11, 11, 11, 11, 13, 13, 14,
                          11, 11, 11, 11, 11, 11, 11, 10, 30};
// The FEATURE_CTRL ids and data in that sequence.
const Words kFullFeatures{kFeatureDcvs, kFeatureAcd, kFeatureBcl, kFeatureClx, kFeatureIffPclx, kFeatureIfpc, kFeatureMinBw, kFeatureThermal,
                          kFeatureHwsched, kFeatureKprof, kFeatureLsr, kFeaturePerfNoRetain, kFeatureDms, kFeatureBailOutTimer,
                          kFeatureGmuStats, kFeatureHwFence, kFeaturePreemption, kFeatureLpac, kFeatureAqe, kFeatureSoftReset,
                          kFeatureFastCtxDestroy, kFeatureDcvsProfile};

void test_tables() {
  Inputs in(true);
  HfiPayload p;
  CHECK(build_dcvs_data_table(in.dcvs, &p));
  const Words dcvs{0, 7, 1, 4, 3, 1, 4, 2, 3, 3, 0, 0, 0, 1, 0, 2, 3, 2, 4, 1, 5, 200, 400, 800, 1600, 3200};
  CHECK(Words(p.word, p.word + p.count) == dcvs);
  CHECK(build_gmu_scaling_table(in.dcvs, &p) && Words(p.word, p.word + p.count) == Words({0, 9, 1, 1, 1, 1, 3, 0, 3, 0}));
  // Refusals: counts that disagree, an index that is not a DDR level, min > default, a default level out of range, no DDR levels.
  GmuDcvsData bad = in.dcvs;
  bad.gpu_levels = 4;
  CHECK(!build_dcvs_data_table(bad, &p) && p.count == 0);
  bad = in.dcvs;
  DcvsBusLevel out_of_range[2] = {{1, 0, 5}, {3, 2, 4}};
  bad.bus = ArrayView<const DcvsBusLevel>(out_of_range, 2);
  CHECK(!build_dcvs_data_table(bad, &p));
  DcvsBusLevel unordered[2] = {{1, 2, 2}, {3, 2, 4}};
  bad.bus = ArrayView<const DcvsBusLevel>(unordered, 2);
  CHECK(!build_dcvs_data_table(bad, &p));
  bad = in.dcvs;
  bad.default_level = 3;
  CHECK(!build_dcvs_data_table(bad, &p));
  bad = in.dcvs;
  bad.ddr_frequencies = ArrayView<const uint32_t>();
  CHECK(!build_dcvs_data_table(bad, &p));
  bad.gmu_thresholds = ArrayView<const uint32_t>();
  CHECK(!build_gmu_scaling_table(bad, &p));
  uint32_t many[9] = {};
  bad.gmu_thresholds = many;
  CHECK(!build_gmu_scaling_table(bad, &p));
  CHECK(kgsl_bcl_data(*find_chip(kA840, {})) == 0x001f4ba7 && kgsl_bcl_data(*find_chip(kA830, {})) == 1);
}

void test_cold_full() {
  World w(kA840);
  Inputs in(true);
  w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindRingBuffer, kMemGpuAccess | kMemGmuAccess, 0x1000, 5));
  w.model.start_requests.push_back(w.model.make_counter(2, 3));
  const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
  CHECK(r.result == HfiResult::Ok && !r.warm && !r.warmboot_enabled && r.failed_message == 0xffffffffu);
  CHECK(r.sent_acd && r.sent_clx && r.sent_limits && r.sent_thermal && r.sent_gmu_dcvs && r.sent_gmu_scaling && !r.dms_missing);
  CHECK(w.ids() == kFullSequence);
  Words features;
  for (const auto& m : w.commands())
    if (m.id == kHfiFeatureCtrl) features.push_back(m.payload[0]);
  CHECK(features == kFullFeatures);
  const auto c = w.commands();
  // Data words of Hfi.md 6.
  CHECK(c[2].payload == Words({kFeatureDcvs, 1, 3}) && c[3].payload[1] == kTableDcvs && c[4].payload[1] == kTableGmuDcvs);
  CHECK(c[7].payload == Words({kValueLogEventOn, 44, 0}) && c[8].payload == Words({kFeatureBcl, 1, 0x001f4ba7}));
  CHECK(c[13].payload == Words({kFeatureIfpc, 1, 0x1680}) && c[14].payload == Words({kFeatureMinBw, 1, 0x11e00}));
  CHECK(c[20].payload == Words({kFeaturePerfNoRetain, 0, 0}) && c[23].payload == Words({kFeatureGmuStats, 1, 4}));
  CHECK(c[24].payload == Words({kValueLogStreamEnable, 0, 1}) && c[25].payload == Words({kValueLogGroup, 0, 0xff}) && c[26].payload == Words({0}));
  CHECK(c[17].payload == Words({kFeatureHwsched, 1, 0}) && c[33].payload == Words({kFeatureDcvsProfile, 1, 0}));
  CHECK(c[35].payload == Words({1, 2, 0x10003}));
  // Nothing recorded without warm boot; the requests were served during START; the server now runs.
  CHECK(w.model.record_flags.empty() && w.model.replies.size() == 2 && w.memory.calls.size() == 1 && w.model.starts_executed == 1);
  CHECK(w.server.phase() == AdrenoGmuHwschedServer::Phase::Running && w.clean());
  CHECK(!w.warmboot.queried() && !w.warmboot.possible());
}

void test_cold_minimal() {
  World w(kA830);
  Inputs in(false);
  in.input.default_votes = false;
  const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
  CHECK(r.result == HfiResult::Ok && !r.sent_acd && !r.sent_clx && !r.sent_thermal && !r.sent_gmu_dcvs);
  CHECK(w.ids() == Words({15, 3, 11, 14, 10}) && w.commands()[2].payload == Words({kFeatureHwsched, 1, 0}) && w.clean());
  // DMS on a firmware without it: "no entry" is not an error.
  World d(kA830, true);
  Inputs din(false);
  din.input.dms = true;
  d.model.feature_answers[kFeatureDms].status = 8;
  const HwschedStartReport dr = start_hwsched(d.channel, d.server, d.warmboot, *d.chip, din.input);
  CHECK(dr.result == HfiResult::Ok && dr.dms_missing && d.ids() == Words({15, 3, 11, 11, 14, 10, 30}));
  // Any other feature the firmware does not know fails the start.
  World k(kA830, true);
  din.input.dms = false;
  din.input.kprof = true;
  k.model.feature_answers[kFeatureKprof].status = 8;
  const HwschedStartReport kr = start_hwsched(k.channel, k.server, k.warmboot, *k.chip, din.input);
  CHECK(kr.result == HfiResult::NotSupported && kr.failed_message == kHfiFeatureCtrl && k.server.phase() == AdrenoGmuHwschedServer::Phase::Stopped);
}

// Cold boot with warm boot, then the GPU boot, then a warm boot that replays both.
void test_warm_boot_cycle() {
  World w(kA840);
  Inputs in(true);
  in.input.warmboot_allowed = true;
  w.model.warmboot_supported = true;
  w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindScratch, kMemGmuAccess, 0x1000, 5));
  const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
  CHECK(r.result == HfiResult::Ok && r.warmboot_enabled && !r.warm && w.warmboot.queried() && w.warmboot.enabled());
  Words expected{12, 154};
  expected.insert(expected.end(), kFullSequence.begin(), kFullSequence.end() - 1);   // up to START
  expected.insert(expected.end(), {10, 154, 30});
  CHECK(w.ids() == expected);
  const auto c = w.commands();
  CHECK(c[1].payload == Words({kWarmbootVersion, 0, kGmuScratch, 4096}));
  CHECK(c[c.size() - 2].payload == Words({kWarmbootVersion, 2, kGmuScratch, 4096}));
  // The second START carries NOP|RECORD and was only recorded; the first ran the requests.
  const auto& second = c[c.size() - 3];
  CHECK(second.id == kHfiStart && second.flags() == (kHfiHeaderNop | kHfiHeaderRecord) && w.model.starts_recorded == 1 &&
        w.model.starts_executed == 1);
  // RECORD on every message between SET_SCRATCH and QUERY_SCRATCH except START, GET_VALUE, the vote and WARMBOOT_CMD, the MEM_ALLOC reply
  // included (the model reports any message without it).
  CHECK(w.model.recordings[kGmuScratch].size() == kFullSequence.size() - 2 + 1 + 1);   // tables and features, the reply, the NOP START
  CHECK(w.warmboot.gmu_init_recorded() && !w.warmboot.possible() && w.channel.recording() && w.clean());

  // The GPU boot: SET_SCRATCH, the CP init (recorded), QUERY_SCRATCH; recording ends.
  CpInit cp;
  const size_t before = w.commands().size();
  const HwschedGpuBootReport g = boot_gpu_hwsched(w.channel, w.warmboot, cp);
  CHECK(g.result == HfiResult::Ok && !g.warm && cp.calls == 1 && !w.channel.recording());
  const auto gc = w.commands(before);
  CHECK(gc.size() == 3 && gc[0].id == kHfiWarmbootCmd && gc[0].payload[1] == 0 && gc[0].payload[2] == kGpuScratch && gc[1].id == kHfiIssueCmdRaw &&
        gc[1].flags() == kHfiHeaderRecord && gc[2].payload[1] == 2 && gc[2].flags() == 0);
  CHECK(w.model.recordings[kGpuScratch] == Words({kHfiIssueCmdRaw}) && w.warmboot.possible() && w.clean());
  // After the GPU boot nothing carries RECORD.
  HfiPayload p;
  CHECK(build_context_timestamp(1, 2, &p) && w.channel.send(kHfiTsNotify, p) == HfiResult::Ok && w.commands().back().flags() == 0);

  // Slumber and resume: the warm boot replays both recordings, sends no tables and no START.
  w.server.stop();
  const size_t warm_from = w.commands().size();
  const HwschedStartReport warm = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
  CHECK(warm.result == HfiResult::Ok && warm.warm && warm.warmboot_enabled && w.server.phase() == AdrenoGmuHwschedServer::Phase::Running);
  const HwschedGpuBootReport warm_gpu = boot_gpu_hwsched(w.channel, w.warmboot, cp);
  CHECK(warm_gpu.result == HfiResult::Ok && warm_gpu.warm && cp.calls == 1);
  const auto wc = w.commands(warm_from);
  CHECK(wc.size() == 3 && wc[0].id == kHfiWarmbootCmd && wc[0].payload == Words({kWarmbootVersion, 1, kGmuScratch, 4096}) &&
        wc[1].id == kHfiGxBwPerfVote && wc[2].payload == Words({kWarmbootVersion, 1, kGpuScratch, 4096}));
  CHECK(w.model.replays == 2 && w.memory.calls.size() == 1 && w.clean());

  // A recovery forces a cold boot: the whole sequence again (no GET_VALUE: the answer is known), recorded anew.
  w.warmboot.force_cold_boot(true);
  const size_t cold_from = w.commands().size();
  const HwschedStartReport cold = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
  CHECK(cold.result == HfiResult::Ok && !cold.warm && w.commands(cold_from)[0].id == kHfiWarmbootCmd && w.commands(cold_from)[0].payload[1] == 0);
  // The firmware asks for its buffer again and gets the same one.
  CHECK(w.memory.calls.size() == 1 && w.model.replies.back().words[8] == w.model.replies.front().words[8]);
  CHECK(!w.warmboot.possible() && boot_gpu_hwsched(w.channel, w.warmboot, cp).result == HfiResult::Ok && cp.calls == 2);
  CHECK(!w.warmboot.possible());   // still forced cold
  w.warmboot.force_cold_boot(false);
  CHECK(w.warmboot.possible() && w.clean());
}

void test_warm_boot_failures() {
  // The firmware does not support warm boot: asked once, never again, nothing recorded.
  {
    World w(kA830);
    Inputs in(false);
    in.input.warmboot_allowed = true;
    CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::Ok);
    CHECK(w.ids() == Words({12, 15, 3, 11, 14, 10, 30}) && w.warmboot.queried() && !w.warmboot.enabled() && w.model.record_flags.empty());
    CpInit cp;
    CHECK(boot_gpu_hwsched(w.channel, w.warmboot, cp).result == HfiResult::Ok && w.ids().back() == kHfiIssueCmdRaw);
    w.model.warmboot_supported = true;
    CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::Ok && w.ids()[8] == 15);
  }
  // GET_VALUE unknown to the firmware (status 8): no warm boot, the start goes on.
  {
    World w(kA830, true);
    Inputs in(false);
    in.input.warmboot_allowed = true;
    w.model.warmboot_value_unknown = true;
    const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
    CHECK(r.result == HfiResult::Ok && w.warmboot.queried() && !w.warmboot.enabled() && !r.warmboot_enabled);
  }
  // No scratch buffers with warm boot enabled: refused before WARMBOOT_CMD.
  {
    World w(kA830);
    Inputs in(false);
    in.input.warmboot_allowed = true;
    w.model.warmboot_supported = true;
    w.warmboot.set_scratch({}, {});
    const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
    CHECK(r.result == HfiResult::BadMessage && r.failed_message == kHfiWarmbootCmd && w.ids() == Words({12}) && !w.channel.recording());
  }
  // The recorded second START is refused: the GMU half is not counted as recorded, recording ends, the server stops.
  {
    World w(kA830);
    Inputs in(false);
    in.input.warmboot_allowed = true;
    w.model.warmboot_supported = true;
    w.model.fail_command = 7;   // GET_VALUE, SET_SCRATCH, PERF, BW, HWSCHED, CORE_FW_START, START, then the NOP START (index 7)
    const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
    CHECK(r.result == HfiResult::Rejected && r.failed_message == kHfiStart && !w.warmboot.gmu_init_recorded() && !w.channel.recording());
    CHECK(w.server.phase() == AdrenoGmuHwschedServer::Phase::Stopped && w.channel.request_handler() == nullptr);
  }
  // EXEC_SCRATCH refused on a warm boot: the recordings are forgotten and the next boot is cold.
  {
    World w(kA830);
    Inputs in(false);
    in.input.warmboot_allowed = true;
    w.model.warmboot_supported = true;
    CpInit cp;
    CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::Ok);
    CHECK(boot_gpu_hwsched(w.channel, w.warmboot, cp).result == HfiResult::Ok && w.warmboot.possible());
    w.model.closed[kGmuScratch] = false;   // the firmware lost its recording
    const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
    CHECK(r.warm && r.result == HfiResult::Rejected && r.failed_message == kHfiWarmbootCmd && !w.warmboot.possible());
    const size_t from = w.commands().size();
    CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::Ok && w.commands(from)[0].payload[1] == 0);
    // The GPU half failing to replay forgets both recordings too.
    CHECK(boot_gpu_hwsched(w.channel, w.warmboot, cp).result == HfiResult::Ok && w.warmboot.possible());
    CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::Ok);
    w.model.closed[kGpuScratch] = false;
    const HwschedGpuBootReport g = boot_gpu_hwsched(w.channel, w.warmboot, cp);
    CHECK(g.warm && g.result == HfiResult::Rejected && g.failed_message == kHfiWarmbootCmd && !w.warmboot.possible() && !w.channel.recording());
  }
  // The CP init fails: recording off, nothing counted as recorded.
  {
    World w(kA830);
    Inputs in(false);
    in.input.warmboot_allowed = true;
    w.model.warmboot_supported = true;
    CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::Ok);
    CpInit cp;
    cp.result = HfiResult::Timeout;
    const HwschedGpuBootReport g = boot_gpu_hwsched(w.channel, w.warmboot, cp);
    CHECK(g.result == HfiResult::Timeout && g.failed_message == kFailedCpInit && !w.channel.recording() && !w.warmboot.gmu_init_recorded());
  }
}

// A failure at every message of the full warm-boot-enabled cold start: the sequence stops there, names the message, ends the recording,
// forgets the recordings and stops the server.
void test_failure_at_every_message() {
  World probe(kA840, true);
  Inputs in(true);
  in.input.warmboot_allowed = true;
  probe.model.warmboot_supported = true;
  CHECK(start_hwsched(probe.channel, probe.server, probe.warmboot, *probe.chip, in.input).result == HfiResult::Ok);
  const Words all = probe.ids();
  CHECK(all.size() == kFullSequence.size() + 4);
  for (uint32_t i = 0; i < all.size(); ++i) {
    World w(kA840, true);
    w.model.warmboot_supported = true;
    w.model.fail_command = static_cast<int>(i);
    const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input);
    CHECK(r.result == HfiResult::Rejected && r.failed_message == all[i]);
    CHECK(w.ids().size() == i + 1 && !w.channel.recording() && !w.warmboot.gmu_init_recorded());
    CHECK(w.server.phase() == AdrenoGmuHwschedServer::Phase::Stopped);
    if (r.result != HfiResult::Rejected || r.failed_message != all[i]) printf("  at message %u (id %u)\n", i, all[i]);
  }
}

void test_input_refusals() {
  World w(kA830);
  Inputs in(false);
  in.input.minbw = true;   // MINBW without IFPC
  CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::BadMessage && w.ids().empty());
  in.input.ifpc = true;
  in.input.ifpc_hysteresis = 0x0e00;   // below 200 us
  CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::BadMessage && w.ids().empty());
  in.input.ifpc_hysteresis = 0x10000;
  CHECK(start_hwsched(w.channel, w.server, w.warmboot, *w.chip, in.input).result == HfiResult::BadMessage);
  Inputs none(false);
  none.input.bandwidth = nullptr;
  const HwschedStartReport r = start_hwsched(w.channel, w.server, w.warmboot, *w.chip, none.input);
  CHECK(r.result == HfiResult::BadMessage && r.failed_message == kHfiBwTable && w.ids().empty());
  // A DCVS table the message cannot carry: refused when its turn comes, after PERF and BW and DCVS.
  Inputs bad(true);
  bad.dcvs.gpu_levels = 9;
  World a(kA840);
  const HwschedStartReport b = start_hwsched(a.channel, a.server, a.warmboot, *a.chip, bad.input);
  CHECK(b.result == HfiResult::BadMessage && b.failed_message == kHfiTable && a.ids() == Words({15, 3, 11}));
  // A START that is never acknowledged, and the GMU's ERR during START.
  World t(kA830);
  Inputs plain(false);
  t.model.start_answers = false;
  const HwschedStartReport tr = start_hwsched(t.channel, t.server, t.warmboot, *t.chip, plain.input);
  CHECK(tr.result == HfiResult::Timeout && tr.failed_message == kHfiStart);
  World e(kA830);
  e.model.start_requests.push_back(e.model.make_message(kHfiError, {1}));
  const HwschedStartReport er = start_hwsched(e.channel, e.server, e.warmboot, *e.chip, plain.input);
  CHECK(er.result == HfiResult::FirmwareError && er.failed_message == kHfiStart && e.events.errors.size() == 1);
}

}  // namespace

int main() {
  test_tables();
  test_cold_full();
  test_cold_minimal();
  test_warm_boot_cycle();
  test_warm_boot_failures();
  test_failure_at_every_message();
  test_input_refusals();
  if (g_failed) {
    printf("AdrenoGmuHwschedStartTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuHwschedStartTest: all passed\n");
  return 0;
}
