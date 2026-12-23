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

// Host test of AmdFwTrustedApps (docs/Hardware/AMD/FirmwarePspSmu.md 8.9, Enums sections 19 to 28): the RAS TA (init flags, GECC policy,
// enable / disable, injection with the instance mask, address query, the interface-version, ECC-switch and fatal-error rules), the XGMI TA
// (initialise and capabilities, hive and node ids, topology with peer links, extended links and the reflection, set topology), the RAP TA
// and the secure-display TA, each against tests/FakeAmdFwPsp.hpp with a TA model written here that reads and answers the shared buffer at
// the offsets of the TA interface layouts (typed into this test), plus refusals, failures and four threads on one RAS TA.
#include <stdio.h>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwTrustedApps.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMp0Seg0 = 0x16000, kMp0Seg1 = 0x20000, kMp0Seg2 = 0x30000, kMp0Seg3 = 0x38000;

struct Gpu : FakeAmdFwGpu {
  Gpu() {
    set_segment(Ip::Mp0, 0, kMp0Seg0);
    set_segment(Ip::Mp0, 1, kMp0Seg1);
    set_segment(Ip::Mp0, 2, kMp0Seg2);
    set_segment(Ip::Mp0, 3, kMp0Seg3);
  }
};

uint64_t get(ConstByteView b, uint64_t at, uint32_t bytes) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < bytes; ++i) v |= uint64_t{b[at + i]} << (8 * i);
  return v;
}
void put(ByteView b, uint64_t at, uint64_t v, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

// The PSP with a TA behind it: LOAD_TA records the shared buffer and runs `on_load`, INVOKE_CMD runs `on_invoke` with the TA command id.
struct Rig {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp{gpu, time};
  FakeAmdFwPsp* fake = nullptr;
  uint64_t shared_address = 0;
  std::function<void(ByteView shared)> on_load;
  std::function<void(uint32_t command, ByteView shared, uint8_t* response)> on_invoke;
  std::vector<uint32_t> invoked;   // TA command ids
  int loads = 0, unloads = 0;

  explicit Rig(IpVersion mp0, bool sriov = false) {
    ok = psp.init(mp0, sriov) == PspStatus::Ok;
    fake_storage = std::make_unique<FakeAmdFwPsp>(gpu, psp.regs(), sriov);
    fake = fake_storage.get();
    fake->respond = [this](const FakeAmdFwPsp::Command& c, uint8_t* response) {
      if (c.id == 1) {
        ++loads;
        shared_address = uint64_t{le32(c.body, 12)} | (uint64_t{le32(c.body, 16)} << 32);
        if (on_load) on_load(shared());
      } else if (c.id == 3) {
        invoked.push_back(le32(c.body, 4));
        if (on_invoke) on_invoke(le32(c.body, 4), shared(), response);
      } else if (c.id == 2) {
        ++unloads;
      }
    };
    ok = ok && psp.ring_create() == PspStatus::Ok;
  }
  ByteView shared() { return gpu.buffer_at(shared_address, kTaSharedBytes); }
  bool ok = false;
  std::unique_ptr<FakeAmdFwPsp> fake_storage;
};

const uint8_t kImage[64] = {1, 2, 3};
ConstByteView image() { return ConstByteView(kImage, sizeof(kImage)); }

// ------------------------------------------------------------------------------------------------------------------------------------- RAS

void test_ras_init() {
  Rig rig(ip(13, 0, 0));
  CHECK(rig.ok);
  AmdFwRasTa ras(rig.psp, rig.gpu, false);
  RasOutcome o = ras.enable_features(RasTaBlock::Umc, RasTaErrorType::MultiUncorrectable, true);
  CHECK(o.result == RasResult::NotLoaded);
  CHECK(ras.initialize(ConstByteView(), RasInitFlags{}).result == RasResult::NotSupported);   // no RAS TA image
  std::vector<uint8_t> seen;
  rig.on_load = [&](ByteView s) { seen.assign(s.data(), s.data() + 64); };
  RasInitFlags f;
  f.poison_mode = true;
  f.dgpu_mode = true;
  f.xcc_mask = 0x00FF;
  f.channel_dis_num = 4;
  f.nps_mode = 2;
  f.active_umc_mask = 0x1234567890ABCDEFull;
  f.vram_type = 9;
  o = ras.initialize(image(), f);
  CHECK(o.result == RasResult::Ok && ras.initialized());
  CHECK(rig.loads == 1 && rig.gpu.allocations.size() >= 1);
  CHECK(rig.gpu.allocations.back().bytes == 16384 && rig.gpu.allocations.back().alignment == 4096 &&
        rig.gpu.allocations.back().placement == Placement::VramOrGtt);
  CHECK(seen.size() == 64);
  if (seen.size() == 64) {
    const ConstByteView v(seen.data(), seen.size());
    CHECK_EQ(get(v, 16, 1), 1);           // poison_mode_en
    CHECK_EQ(get(v, 17, 1), 1);           // dgpu_mode
    CHECK_EQ(get(v, 18, 2), 0xFF);        // xcc_mask
    CHECK_EQ(get(v, 20, 1), 4);           // channel_dis_num
    CHECK_EQ(get(v, 21, 1), 2);           // nps_mode
    CHECK_EQ(get(v, 24, 4), 0x90ABCDEF);  // active_umc_mask
    CHECK_EQ(get(v, 28, 1), 9);           // vram_type
    CHECK_EQ(get(v, 32, 4), 0x12345678);  // ext_umc_mask
    CHECK_EQ(get(v, 0, 8) | get(v, 8, 8), 0);   // header cleared
  }
  CHECK(ras.terminate() == PspStatus::Ok && rig.unloads == 1 && !ras.initialized());
  CHECK(ras.terminate() == PspStatus::Ok && rig.unloads == 1);

  // The TA refuses its set-up: the session is unloaded again and not used.
  rig.on_load = [](ByteView s) { put(s, 8, 0xA00E, 4); };
  o = ras.initialize(image(), f);
  CHECK(o.result == RasResult::TaStatus && o.ras_status == 0xA00E && !ras.initialized() && rig.unloads == 2);
  // A PSP that does not answer.
  rig.on_load = nullptr;
  rig.fake->drop_fences = true;
  o = ras.initialize(image(), f);
  CHECK(o.result == RasResult::PspFailed && o.psp == PspStatus::Timeout && !ras.initialized());
  rig.fake->drop_fences = false;
  // A non-zero PSP status on the load is a warning: the TA is used.
  rig.fake->response_status = 0x1;
  o = ras.initialize(image(), f);
  CHECK(o.result == RasResult::Ok && o.psp == PspStatus::CommandFailed && ras.initialized());
  rig.fake->response_status = 0;

  // SR-IOV: not driven.
  Rig vf(ip(13, 0, 0));
  AmdFwRasTa ras_vf(vf.psp, vf.gpu, true);
  CHECK(ras_vf.initialize(image(), f).result == RasResult::NotSupported && vf.loads == 0);
  GeccAction action;
  CHECK(ras_vf.apply_gecc_policy(true, GeccPolicy{}, &action) == PspStatus::NotSupported);
  // No shared buffer: NoMemory.
  Rig nomem(ip(13, 0, 0));
  AmdFwRasTa ras_nomem(nomem.psp, nomem.gpu, false);
  nomem.gpu.fail_allocations_after = 0;
  o = ras_nomem.initialize(image(), f);
  CHECK(o.result == RasResult::PspFailed && o.psp == PspStatus::NoMemory && nomem.loads == 0);
}

void test_ras_commands() {
  Rig rig(ip(13, 0, 6));
  CHECK(rig.ok);
  AmdFwRasTa ras(rig.psp, rig.gpu, false);
  CHECK(ras.initialize(image(), RasInitFlags{}).result == RasResult::Ok);
  std::vector<uint8_t> in;
  uint32_t status = 0, if_version = 0;
  uint8_t out_flags[3] = {};
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    CHECK_EQ(get(s, 0, 4), command);   // cmd_id in the buffer matches the invoked command
    in.assign(s.data() + 16, s.data() + 64);
    put(s, 8, status, 4);
    put(s, 12, if_version, 4);
    for (uint32_t i = 0; i < 3; ++i) s[1040 + i] = out_flags[i];
  };
  RasOutcome o = ras.enable_features(RasTaBlock::Gfx, RasTaErrorType::MultiUncorrectable, true);
  CHECK(o.result == RasResult::Ok && rig.invoked.back() == 0);
  CHECK(le32(in, 0) == 2 && le32(in, 4) == 4);
  o = ras.enable_features(RasTaBlock::Umc, RasTaErrorType::Poison, false);
  CHECK(o.result == RasResult::Ok && rig.invoked.back() == 1 && le32(in, 0) == 0 && le32(in, 4) == 8);
  // A RAS status is reported, not hidden.
  status = 0xA014;
  o = ras.enable_features(RasTaBlock::Sdma, RasTaErrorType::Parity, true);
  CHECK(o.result == RasResult::TaStatus && o.ras_status == 0xA014);
  status = 0;

  // Injection: the instance mask in sub-block bits 31:12.
  RasTriggerError e;
  e.block = RasTaBlock::Gfx;
  e.type = RasTaErrorType::SingleCorrectable;
  e.sub_block_index = 0x23;
  e.address = 0x1122334455667788ull;
  e.value = 0x99;
  o = ras.trigger_error(e, 0x5);
  CHECK(o.result == RasResult::Ok && rig.invoked.back() == 2);
  CHECK(le32(in, 0) == 2 && le32(in, 4) == 2 && le32(in, 8) == (0x23u | (0x5u << 12)));
  CHECK((uint64_t{le32(in, 16)} | (uint64_t{le32(in, 20)} << 32)) == 0x1122334455667788ull && le32(in, 24) == 0x99);
  o = ras.trigger_error(e, 0xFFFFFFFFu);
  CHECK(le32(in, 8) == (0x23u | 0xFFFFF000u));
  status = 0xA01A;
  CHECK(ras.trigger_error(e, 1).result == RasResult::AccessDenied);
  status = 0xA005;
  CHECK(ras.trigger_error(e, 1).result == RasResult::TaStatus);
  // After a fatal-error interrupt the TA's answer is not reliable: the injection counts as done.
  ras.set_fatal_error(true);
  o = ras.trigger_error(e, 1);
  CHECK(o.result == RasResult::Ok && o.ras_status == 0);
  ras.set_fatal_error(false);
  status = 0;
  // The ECC switch is off: RAS not available.
  out_flags[1] = 1;
  o = ras.enable_features(RasTaBlock::Umc, RasTaErrorType::MultiUncorrectable, true);
  CHECK(o.result == RasResult::TaStatus && o.ras_status == 0xA003 && o.flags.inject_switch_disabled);
  out_flags[1] = 0;
  out_flags[2] = 1;
  o = ras.enable_features(RasTaBlock::Umc, RasTaErrorType::MultiUncorrectable, true);
  CHECK(o.result == RasResult::Ok && o.flags.register_access_failed);
  out_flags[2] = 0;
  // A newer TA interface is refused.
  if_version = 1;
  CHECK(ras.enable_features(RasTaBlock::Umc, RasTaErrorType::MultiUncorrectable, true).result == RasResult::UnsupportedInterface);
  if_version = 0;

  // Address query: MCA to PA.
  RasQueryAddress q;
  q.type = RasAddressType::McaToPa;
  q.mca.error_address = 0xABCDEF012345ull;
  q.mca.channel = 3;
  q.mca.umc = 5;
  q.mca.node = 1;
  q.mca.socket = 2;
  rig.on_invoke = [&](uint32_t, ByteView s, uint8_t*) {
    in.assign(s.data() + 16, s.data() + 64);
    put(s, 8, status, 4);
    put(s, 1040 + 8, 0x1111, 8);
    put(s, 1040 + 16, 7, 4);
    put(s, 1040 + 20, 8, 4);
    put(s, 1040 + 24, 9, 4);
    put(s, 1040 + 28, 10, 4);
    put(s, 1040 + 32, 0x7654321000ull, 8);
    put(s, 1040 + 40, 13, 4);
    put(s, 1040 + 44, 14, 4);
  };
  RasQueryAddress r;
  o = ras.query_address(q, &r);
  CHECK(o.result == RasResult::Ok && rig.invoked.back() == 5);
  CHECK(le32(in, 0) == 0 && (uint64_t{le32(in, 8)} | (uint64_t{le32(in, 12)} << 32)) == 0xABCDEF012345ull);
  CHECK(le32(in, 16) == 3 && le32(in, 20) == 5 && le32(in, 24) == 1 && le32(in, 28) == 2);
  CHECK(r.mca.error_address == 0x1111 && r.mca.channel == 7 && r.mca.umc == 8 && r.mca.node == 9 && r.mca.socket == 10);
  CHECK(r.pa.address == 0x7654321000ull && r.pa.bank == 13 && r.pa.channel_index == 14);
  // PA to MCA, with the physical address in.
  q.type = RasAddressType::PaToMca;
  q.pa.address = 0xDEAD000;
  q.pa.bank = 4;
  q.pa.channel_index = 6;
  CHECK(ras.query_address(q, &r).result == RasResult::Ok);
  CHECK(le32(in, 0) == 1 && le32(in, 32) == 0xDEAD000 && le32(in, 40) == 4 && le32(in, 44) == 6);
  // Any non-zero status fails the query and leaves the answer alone.
  RasQueryAddress untouched;
  untouched.pa.bank = 0x55;
  status = 0xA002;
  CHECK(ras.query_address(q, &untouched).result == RasResult::TaStatus && untouched.pa.bank == 0x55);
  status = 0;
  rig.fake->response_status = 0x7;
  o = ras.query_address(q, &untouched);
  CHECK(o.result == RasResult::PspFailed && untouched.pa.bank == 0x55);
  rig.fake->response_status = 0;
  CHECK(rig.gpu.mmio.violations().empty());
}

void test_gecc() {
  GeccPolicy p;
  p.umc_ras_supported = true;
  // Enabled and not the default: left alone.
  CHECK(gecc_action(1, p) == GeccAction::None);
  // RAS wanted (default or forced): enable unless on.
  p.default_ecc_enabled = true;
  CHECK(gecc_action(1, p) == GeccAction::None);
  CHECK(gecc_action(0, p) == GeccAction::Enable);
  CHECK(gecc_action(kGeccUnknown, p) == GeccAction::Enable);
  p.default_ecc_enabled = false;
  p.ras_forced_on = true;
  CHECK(gecc_action(0, p) == GeccAction::Enable);
  // Not wanted: disable unless off.
  p.ras_forced_on = false;
  CHECK(gecc_action(0, p) == GeccAction::None);
  CHECK(gecc_action(kGeccUnknown, p) == GeccAction::Disable);
  p.umc_ras_supported = false;
  p.default_ecc_enabled = true;
  CHECK(gecc_action(1, p) == GeccAction::Disable);   // no UMC RAS: GECC off
  CHECK(gecc_action(0, p) == GeccAction::None);

  // Through the PSP: Get answers 0, the default wants ECC: Set GECC (config 1, valid 1).
  Rig rig(ip(13, 0, 0));
  CHECK(rig.ok);
  AmdFwRasTa ras(rig.psp, rig.gpu, false);
  GeccPolicy want;
  want.default_ecc_enabled = true;
  want.umc_ras_supported = true;
  rig.fake->response_specific0 = 0;
  GeccAction action = GeccAction::None;
  CHECK(ras.apply_gecc_policy(true, want, &action) == PspStatus::Ok && action == GeccAction::Enable);
  CHECK(rig.fake->commands.size() >= 2);
  if (rig.fake->commands.size() >= 2) {
    const auto& get_cmd = rig.fake->commands[rig.fake->commands.size() - 2];
    const auto& set_cmd = rig.fake->commands.back();
    CHECK(get_cmd.id == 0x22 && le32(get_cmd.body, 4) == 2);
    CHECK(set_cmd.id == 0x22 && le32(set_cmd.body, 4) == 1 && le32(set_cmd.body, 8) == 1 && le32(set_cmd.body, 12) == 1);
  }
  // Already on: only the Get.
  const size_t before = rig.fake->commands.size();
  rig.fake->response_specific0 = 1;
  CHECK(ras.apply_gecc_policy(true, want, &action) == PspStatus::Ok && action == GeccAction::None && rig.fake->commands.size() == before + 1);
  // A failed Get counts as unknown: not wanted -> Set 0.
  rig.fake->response_status = 0x5;
  GeccPolicy off;
  off.umc_ras_supported = true;
  CHECK(ras.apply_gecc_policy(true, off, &action) == PspStatus::CommandFailed);   // the Set also answered 5
  rig.fake->response_status = 0;
  rig.fake->response_specific0 = 0xFF;   // a configuration other than 0 and 1: not wanted -> Set 0
  CHECK(ras.apply_gecc_policy(true, off, &action) == PspStatus::Ok && action == GeccAction::Disable);
  CHECK(le32(rig.fake->commands.back().body, 8) == 0 && le32(rig.fake->commands.back().body, 12) == 0);
  // No dynamic boot configuration: nothing sent.
  const size_t n = rig.fake->commands.size();
  CHECK(ras.apply_gecc_policy(false, want, &action) == PspStatus::Ok && action == GeccAction::None && rig.fake->commands.size() == n);
}

void test_ras_threads() {
  Rig rig(ip(13, 0, 0));
  CHECK(rig.ok);
  AmdFwRasTa ras(rig.psp, rig.gpu, false);
  CHECK(ras.initialize(image(), RasInitFlags{}).result == RasResult::Ok);
  std::atomic<int> mismatches{0}, failures{0};
  // Every thread sends its own block with a type derived from it; the TA checks that the pair arrived whole.
  rig.on_invoke = [&](uint32_t, ByteView s, uint8_t*) {
    const uint32_t block = static_cast<uint32_t>(get(s, 16, 4));
    const uint32_t type = static_cast<uint32_t>(get(s, 20, 4));
    if (type != (1u << (block % 4))) ++mismatches;
  };
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 50; ++i) {
        const RasOutcome o = ras.enable_features(static_cast<RasTaBlock>(t), static_cast<RasTaErrorType>(1u << t), (i & 1) != 0);
        if (o.result != RasResult::Ok) ++failures;
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(mismatches.load() == 0 && failures.load() == 0 && rig.invoked.size() == 200);
}

// ------------------------------------------------------------------------------------------------------------------------------------ XGMI

struct Hive : IXgmiHive {
  std::vector<std::pair<uint64_t, XgmiNode>> calls;
  void reflect(uint64_t source, const XgmiNode& info) override { calls.emplace_back(source, info); }
};

void test_xgmi() {
  Rig rig(ip(13, 0, 6));
  CHECK(rig.ok);
  XgmiOptions opt;
  opt.mp0 = ip(13, 0, 6);
  AmdFwXgmiTa xgmi(rig.psp, rig.gpu, opt);
  uint64_t id = 0;
  CHECK(xgmi.hive_id(&id) == PspStatus::NoRing);
  CHECK(xgmi.initialize(ConstByteView(), false) == PspStatus::NotSupported);
  uint8_t extend_flag_seen = 0xFF;
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    if (command == 0) {
      extend_flag_seen = s[12];
      s[13] = 1;   // caps: extended peer links
    }
  };
  CHECK(xgmi.initialize(image(), true) == PspStatus::Ok);
  CHECK(extend_flag_seen == 1 && xgmi.caps() == 1 && xgmi.extended_link_info());
  CHECK(xgmi.peer_links_supported() && !xgmi.extended_data_supported());
  // Re-initialise without a load.
  CHECK(xgmi.initialize(ConstByteView(), false, false) == PspStatus::Ok && rig.loads == 1 && extend_flag_seen == 0);

  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    if (command == 2) put(s, 1048, 0xAAAABBBBCCCCDDDDull, 8);
    if (command == 1) put(s, 1048, 0x1000, 8);
  };
  CHECK(xgmi.hive_id(&id) == PspStatus::Ok && id == 0xAAAABBBBCCCCDDDDull);
  // Topology before the node id is known: the reflection (13.0.6) cannot be made.
  Hive hive;
  XgmiTopology t;
  t.num_nodes = 2;
  t.nodes[0].node_id = 0x1000;
  t.nodes[1].node_id = 0x2000;
  CHECK(xgmi.topology(2, &t, false, &hive) == PspStatus::BadArgument);
  CHECK(xgmi.node_id(&id) == PspStatus::Ok && id == 0x1000);
  CHECK(xgmi.topology(2, &t, false, nullptr) == PspStatus::BadArgument);   // no hive

  std::vector<uint8_t> topo_in, link_in;
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    if (command == 3) {
      topo_in.assign(s.data() + 16, s.data() + 16 + 8 + 2 * 16);
      put(s, 1048, 2, 4);
      put(s, 1048 + 8, 0x1000, 8);
      s[1048 + 8 + 8] = 0;      // self: no hops
      s[1048 + 8 + 9] = 1;
      put(s, 1048 + 8 + 12, 0xFFFFFFFFu, 4);
      put(s, 1048 + 24, 0x2000, 8);
      s[1048 + 24 + 8] = 1;     // one hop
      s[1048 + 24 + 9] = 1;
      put(s, 1048 + 24 + 12, 3, 4);
    } else if (command == 12) {   // GET_EXTEND_PEER_LINKS: node ids in the output union, 32-byte records
      link_in.assign(s.data() + 1048, s.data() + 1048 + 8 + 2 * 32);
      s[1048 + 8 + 8] = 0;
      s[1048 + 40 + 8] = 2;       // two links to 0x2000
      s[1048 + 40 + 9] = 4;       // port pair 0: dst 4, src 5
      s[1048 + 40 + 10] = 5;
      s[1048 + 40 + 11] = 6;
      s[1048 + 40 + 12] = 7;
    }
  };
  t.nodes[1].num_hops = 9;
  t.nodes[1].sdma_engine = 2;
  CHECK(xgmi.topology(2, &t, false, &hive) == PspStatus::Ok);
  CHECK(topo_in.size() == 40);
  if (topo_in.size() == 40) {
    CHECK(le32(topo_in, 0) == 2 && le32(topo_in, 8) == 0x1000 && le32(topo_in, 24) == 0x2000 && topo_in[24 + 8] == 9);
    CHECK(le32(topo_in, 24 + 12) == 2);
  }
  CHECK(link_in.size() == 72);
  if (link_in.size() == 72) CHECK(le32(link_in, 0) == 2 && le32(link_in, 8) == 0x1000 && le32(link_in, 40) == 0x2000);
  CHECK(t.num_nodes == 2 && t.nodes[1].num_hops == 1 && t.nodes[1].sharing && t.nodes[1].sdma_engine == 3);
  CHECK(t.nodes[0].sdma_engine == -1 && t.nodes[0].num_hops == 0);   // self: no hops answered, none kept
  CHECK(t.nodes[1].num_links == 2 && t.nodes[1].ports[0].dst == 4 && t.nodes[1].ports[0].src == 5 && t.nodes[1].ports[1].dst == 6);
  // Reflected: only the node with hops, with this device as the source.
  CHECK(hive.calls.size() == 1 && hive.calls[0].first == 0x1000 && hive.calls[0].second.node_id == 0x2000);
  // 13.0.6 keeps the links a reflection already set: a second query with fewer links does not lower them.
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    if (command == 3) {
      put(s, 1048, 2, 4);
      put(s, 1048 + 24, 0x2000, 8);
      s[1048 + 24 + 8] = 1;
    } else if (command == 12) {
      s[1048 + 40 + 8] = 1;
    }
  };
  CHECK(xgmi.topology(2, &t, false, &hive) == PspStatus::Ok && t.nodes[1].num_links == 2);
  // Extended data accumulates links.
  CHECK(xgmi.topology(2, &t, true, &hive) == PspStatus::Ok && t.nodes[1].num_links == 3);

  // Limits and answers that do not fit.
  CHECK(xgmi.topology(65, &t, false, &hive) == PspStatus::BadArgument);
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    if (command == 3) put(s, 1048, 65, 4);
  };
  CHECK(xgmi.topology(2, &t, false, &hive) == PspStatus::BadArgument);
  // A TA status fails the command.
  rig.on_invoke = [&](uint32_t, ByteView s, uint8_t*) { put(s, 8, 7, 4); };
  CHECK(xgmi.hive_id(&id) == PspStatus::CommandFailed && xgmi.last_status() == 7);

  // Set topology: sharing on every node.
  std::vector<uint8_t> set_in;
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    if (command == 4) set_in.assign(s.data() + 16, s.data() + 16 + 8 + 2 * 16);
  };
  t.nodes[0].sharing = false;
  CHECK(xgmi.set_topology(2, t) == PspStatus::Ok && rig.invoked.back() == 4);
  if (set_in.size() == 40) CHECK(le32(set_in, 0) == 2 && set_in[8 + 9] == 1 && set_in[24 + 9] == 1 && set_in[24 + 8] == t.nodes[1].num_hops);
  CHECK(xgmi.set_topology(65, t) == PspStatus::BadArgument);
  CHECK(xgmi.terminate() == PspStatus::Ok && rig.unloads == 1 && !xgmi.initialized());

  // 13.0.2 with an old TA: no link query; peer links (not extended) with a new one.
  Rig old(ip(13, 0, 2));
  XgmiOptions o2;
  o2.mp0 = ip(13, 0, 2);
  o2.ta_version = 0x2000000A;
  AmdFwXgmiTa x2(old.psp, old.gpu, o2);
  CHECK(x2.initialize(image(), false) == PspStatus::Ok && !x2.peer_links_supported() && x2.extended_data_supported());
  XgmiTopology t2;
  t2.num_nodes = 1;
  CHECK(x2.topology(1, &t2, false, nullptr) == PspStatus::Ok);
  CHECK(old.invoked.size() == 2 && old.invoked.back() == 3);
  Rig fresh(ip(13, 0, 2));
  o2.ta_version = 0x2000000B;
  AmdFwXgmiTa x3(fresh.psp, fresh.gpu, o2);
  CHECK(x3.initialize(image(), false) == PspStatus::Ok && x3.peer_links_supported() && !x3.extended_link_info());
  std::vector<uint8_t> peer_in;
  fresh.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    if (command == 3) {
      put(s, 1048, 1, 4);
      put(s, 1048 + 8, 0x77, 8);
      s[1048 + 16] = 1;
    } else if (command == 11) {   // GET_PEER_LINKS: 16-byte records
      peer_in.assign(s.data() + 1048, s.data() + 1048 + 24);
      s[1048 + 8 + 8] = 3;
    }
  };
  XgmiTopology t3;
  t3.num_nodes = 1;
  CHECK(x3.topology(1, &t3, false, nullptr) == PspStatus::Ok);   // no reflection on 13.0.2 without extended data
  CHECK(fresh.invoked.back() == 11 && t3.nodes[0].num_links == 3 && t3.nodes[0].ports[0].dst == 0);
  if (peer_in.size() == 24) CHECK(le32(peer_in, 0) == 1 && le32(peer_in, 8) == 0x77);
  // SR-IOV: the extended-link capability comes from the host, not the TA.
  XgmiOptions vf;
  vf.mp0 = ip(13, 0, 6);
  vf.sriov = true;
  vf.sriov_extended_links = false;
  Rig vrig(ip(13, 0, 6));
  AmdFwXgmiTa xv(vrig.psp, vrig.gpu, vf);
  vrig.on_invoke = [](uint32_t, ByteView s, uint8_t*) { s[13] = 1; };
  CHECK(xv.initialize(image(), false) == PspStatus::Ok && xv.caps() == 1 && !xv.extended_link_info());
}

void test_xgmi_reflect() {
  XgmiTopology mirror;
  mirror.num_nodes = 2;
  mirror.nodes[0].node_id = 0x2000;
  mirror.nodes[1].node_id = 0x1000;
  XgmiNode info;
  info.node_id = 0x2000;
  info.num_hops = 1;
  info.sharing = true;
  info.num_links = 2;
  info.ports[0] = {4, 5};
  info.ports[1] = {6, 7};
  xgmi_reflect(mirror, 0x1000, info);
  CHECK(mirror.nodes[1].num_hops == 1 && mirror.nodes[1].sharing && mirror.nodes[1].num_links == 2);
  CHECK(mirror.nodes[1].ports[0].src == 4 && mirror.nodes[1].ports[0].dst == 5 && mirror.nodes[1].ports[1].src == 6);
  CHECK(mirror.nodes[0].num_hops == 0 && mirror.nodes[0].num_links == 0);   // only the source's entry
  // No links: hops and sharing only.
  info.num_links = 0;
  info.num_hops = 2;
  xgmi_reflect(mirror, 0x1000, info);
  CHECK(mirror.nodes[1].num_hops == 2 && mirror.nodes[1].num_links == 2);
  // A count above the port array is bounded.
  info.num_links = 200;
  xgmi_reflect(mirror, 0x1000, info);
  CHECK(mirror.nodes[1].num_links == 200);
  // A node count above the array is bounded; an unknown source changes nothing.
  mirror.num_nodes = 1000;
  xgmi_reflect(mirror, 0x9999, info);
}

// ------------------------------------------------------------------------------------------------------------------------------------- RAP

void test_rap() {
  Rig rig(ip(13, 0, 0));
  CHECK(rig.ok);
  AmdFwRapTa rap(rig.psp, rig.gpu, false);
  RapValidation v;
  CHECK(rap.validate_l0(&v).result == RapResult::NotLoaded);
  CHECK(rap.initialize(ConstByteView()).result == RapResult::NotSupported);
  uint32_t status = 1;
  uint32_t method = 0;
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    CHECK_EQ(get(s, 0, 4), command);
    method = static_cast<uint32_t>(get(s, 4, 4));
    put(s, 12, status, 4);
    if (command == 2) {
      for (uint32_t i = 0; i < 6; ++i) put(s, 24 + 4 * i, 100 + i, 4);
    }
  };
  RapOutcome o = rap.initialize(image());
  CHECK(o.result == RapResult::Ok && rap.initialized() && rig.invoked.back() == 1 && method == 1);
  o = rap.validate_l0(&v);
  CHECK(o.result == RapResult::Ok && rig.invoked.back() == 2 && method == 1);
  CHECK(v.last_subsection == 100 && v.total == 101 && v.valid == 102 && v.last_address == 103 && v.last_value == 104 && v.last_expected == 105);
  status = 7;   // validation failed
  o = rap.validate_l0(&v);
  CHECK(o.result == RapResult::TaStatus && o.rap_status == 7);
  CHECK(rap.terminate() == PspStatus::Ok && rig.unloads == 1);
  // INITIALIZE answering anything but success unloads the TA and frees its buffer.
  status = 6;
  const int live = rig.gpu.live_buffers();
  o = rap.initialize(image());
  CHECK(o.result == RapResult::TaStatus && o.rap_status == 6 && !rap.initialized() && rig.unloads == 2 && rig.gpu.live_buffers() == live - 1);
  Rig vf(ip(13, 0, 0));
  AmdFwRapTa rap_vf(vf.psp, vf.gpu, true);
  CHECK(rap_vf.initialize(image()).result == RapResult::NotSupported);
}

// -------------------------------------------------------------------------------------------------------------------------- Secure display

void test_secure_display() {
  Rig rig(ip(13, 0, 0));
  CHECK(rig.ok);
  AmdFwSecureDisplayTa sd(rig.psp, rig.gpu, false);
  uint8_t i2c[15] = {};
  CHECK(sd.send_roi_crc(0, ByteView(i2c, 15)).result == SecureDisplayResult::NotLoaded);
  CHECK(sd.initialize(image(), false).result == SecureDisplayResult::NotSupported && rig.loads == 0);   // no display hardware
  uint32_t answer = 0xAB, status = 0;
  uint32_t status_before = 0xFFFF;
  std::vector<uint8_t> in;
  rig.on_invoke = [&](uint32_t command, ByteView s, uint8_t*) {
    CHECK_EQ(get(s, 0, 4), command);
    status_before = static_cast<uint32_t>(get(s, 4, 4));
    in.assign(s.data() + 16, s.data() + 32);
    put(s, 4, status, 4);
    if (command == 1) put(s, 32, answer, 4);
    for (uint32_t i = 0; i < 16; ++i) s[32 + i] = command == 1 ? s[32 + i] : static_cast<uint8_t>(0xC0 + i);
  };
  SecureDisplayOutcome o = sd.initialize(image(), true);
  CHECK(o.result == SecureDisplayResult::Ok && sd.initialized() && rig.invoked.back() == 1 && status_before == 1);
  o = sd.send_roi_crc(2, ByteView(i2c, 15));
  CHECK(o.result == SecureDisplayResult::Ok && rig.invoked.back() == 2 && le32(in, 0) == 2);
  CHECK(i2c[0] == 0xC0 && i2c[14] == 0xCE);
  uint8_t i2c2[16] = {};
  o = sd.send_roi_crc_v2(3, 5, ByteView(i2c2, 16));
  CHECK(o.result == SecureDisplayResult::Ok && rig.invoked.back() == 3 && le32(in, 0) == 3 && in[4] == 5 && i2c2[15] == 0xCF);
  // Refusals: PHY 4, buffer sizes.
  CHECK(sd.send_roi_crc(4, ByteView(i2c, 15)).result == SecureDisplayResult::BadArgument);
  CHECK(sd.send_roi_crc(0, ByteView(i2c2, 16)).result == SecureDisplayResult::BadArgument);
  CHECK(sd.send_roi_crc_v2(0, 0, ByteView(i2c, 15)).result == SecureDisplayResult::BadArgument);
  // A TA error leaves the output alone.
  status = 6;
  uint8_t keep[15] = {0x11};
  o = sd.send_roi_crc(1, ByteView(keep, 15));
  CHECK(o.result == SecureDisplayResult::TaStatus && o.status == 6 && keep[0] == 0x11);
  status = 0;
  CHECK(sd.terminate() == PspStatus::Ok && rig.unloads == 1);
  // A query that does not answer 0xAB: the TA is unloaded.
  answer = 0xAC;
  o = sd.initialize(image(), true);
  CHECK(o.result == SecureDisplayResult::QueryFailed && !sd.initialized() && rig.unloads == 2);
  // A query that answers a status: unloaded as well.
  answer = 0xAB;
  status = 1;
  o = sd.initialize(image(), true);
  CHECK(o.result == SecureDisplayResult::TaStatus && !sd.initialized() && rig.unloads == 3);
  status = 0;
  // A load with a non-zero PSP status is not used.
  rig.fake->response_status = 0x3;
  o = sd.initialize(image(), true);
  CHECK(o.result == SecureDisplayResult::PspFailed && o.psp == PspStatus::CommandFailed && !sd.initialized() && rig.unloads == 4);
  rig.fake->response_status = 0;
}

}  // namespace

int main() {
  test_ras_init();
  test_ras_commands();
  test_gecc();
  test_ras_threads();
  test_xgmi();
  test_xgmi_reflect();
  test_rap();
  test_secure_display();
  if (g_failed) {
    printf("AmdFwTrustedAppsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwTrustedAppsTest: all passed\n");
  return 0;
}
