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

// SR-IOV (GuCHuC/IntelUcVf, IntelUcPf, IntelUcRelay; docs/Hardware/Intel/GuCHuC.SrIov.md 1 to 5) against the GuC models:
//   - the VF bootstrap of section 2 over the MMIO model of FakeIntelUcSriov.hpp: detection, the reset with its 10 attempts, every accept
//     rule of the version match, each configuration KLV with its length, MBZ and value checks, the repeated handshake, CT inside the VF's
//     GGTT range, the register accesses a VF is allowed;
//   - the relay from the VF side: handshake, run-time registers in pages of 16, BUSY, RETRY, failures, time-outs, malformed events;
//   - the PF side: the KLV buffer of a full push (exact dwords), every range check, the clear-then-push order and the applied-count check,
//     the PF's own GGTT, the vGT policies, VIRTUAL_CTRL_REG, the run-time register lists, the relay service (handshake negotiation,
//     QUERY_RUNTIME paging and errors, undisclosed errors, the debug test loop), adverse events, fair shares;
//   - a VF and a PF talking through both CT models (the GuC relaying), and four VF threads sharing one relay.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcVf.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
// HXG headers of relay messages: written by the host (the PF or VF driver), so the origin bit is clear.
constexpr uint32_t kSuccess = 0x70000000u, kFailure = 0x60000000u, kBusy = 0x30000000u, kRetry = 0x50000000u;
constexpr uint64_t kVfGgttStart = 0x10000000, kVfGgttSize = 0x4000000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool media_gt = false, bool discrete = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  p.discrete = discrete;
  p.virtual_function = true;
  return p;
}
UcPlatform lnl() { return platform(UcPlatformId::LunarLake, 2004); }
UcPlatform tgl() { return platform(UcPlatformId::TigerLake, 1200); }

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }

// ===================================================================== VF side

struct VfOwner final : IUcVfOwner {
  std::atomic<int> events{0}, fast_failed{0}, resets{0}, relay_work{0}, migrated_calls{0};
  void on_guc_event(uint16_t, uint32_t, ArrayView<const uint32_t>) override { ++events; }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override { ++fast_failed; }
  void reset_requested() override { ++resets; }
  void relay_work_ready() override { ++relay_work; }
  void migrated() override { ++migrated_calls; }
  bool migration_fixups(int64_t, bool) override { return true; }
};

struct VfRig {
  FakeDriverTime own_time;
  FakeDriverTime& time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  UcMemirq memirq{ggtt};   // graphics IP 12.50 and later: the VF's interrupt source
  FakeIntelUcCtGuc model;
  FakeIntelUcVfMmio vf;
  UcPlatform p;
  VfOwner owner;
  UcVfGuc guc_vf;
  // The PF behind the relay: (relay id, relay message) -> relay messages to send back (each becomes a GUC2VF_RELAY_FROM_PF event).
  std::function<std::vector<std::vector<uint32_t>>(uint32_t, const std::vector<uint32_t>&)> pf;
  // Run-time registers the default PF serves.
  std::vector<std::pair<uint32_t, uint32_t>> runtime = {{0x0d00, 0x11}, {0x9118, 0x22}, {0xc1dc, 0x33}};
  uint16_t pf_major = 1, pf_minor = 0;
  std::vector<std::vector<uint32_t>> relayed;   // relay messages the VF sent

  explicit VfRig(UcPlatform platform_, FakeDriverTime* shared = nullptr)
      : time(shared ? *shared : own_time), guc(time, false, platform_.media_gt), model(guc, ggtt), p(platform_),
        guc_vf(UcVfResources{&guc.gt, &time, &ggtt, uc_guc_uses_memirq(platform_) ? &memirq : nullptr}, owner, p) {
    guc.gt.poke(kVfCapReg, 1);
    ggtt.next_ggtt = kVfGgttStart;
    if (uc_guc_uses_memirq(p)) CHECK(memirq.init(1, kVfGgttStart, kVfGgttStart + kVfGgttSize) == UcMemirqStatus::Ok);
    vf.provision(kVfGgttStart, kVfGgttSize, 1024, 0);
    vf.klvs[0x3001] = {1};
    vf.klvs[0x3000] = {0x50004};
    model.other_mmio = [this](const std::vector<uint32_t>& request) { return vf.handle(request); };
    pf = [this](uint32_t, const std::vector<uint32_t>& m) { return default_pf(m); };
    model.on_message = [this](const Message& m) -> std::vector<Message> {
      std::vector<Message> out;
      const uint32_t type = m.hxg[0] >> 28 & 7;
      if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
      if ((m.hxg[0] & 0xFFFF) == 0x5103 && m.hxg.size() >= 3) {
        const uint32_t rid = m.hxg[1];
        const std::vector<uint32_t> message(m.hxg.begin() + 2, m.hxg.end());
        relayed.push_back(message);
        for (const std::vector<uint32_t>& reply : pf(rid, message)) {
          std::vector<uint32_t> payload = {rid};
          payload.insert(payload.end(), reply.begin(), reply.end());
          out.push_back(FakeIntelUcCtGuc::event(0x5102, payload));
        }
      }
      return out;
    };
  }

  std::vector<std::vector<uint32_t>> default_pf(const std::vector<uint32_t>& m) {
    const uint32_t action = m[0] & 0xFFFF;
    if (action == 0x0001) return {{kSuccess, uint32_t{pf_major} << 16 | pf_minor}};
    if (action == 0x0101) {
      const uint32_t limit = m[0] >> 16 & 0xFFF, start = m[1];
      const uint32_t total = static_cast<uint32_t>(runtime.size());
      const uint32_t count = start > total ? 0 : (total - start < limit ? total - start : limit);
      std::vector<uint32_t> reply = {kSuccess | count, total - start - count};
      for (uint32_t i = 0; i < count; ++i) {
        reply.push_back(runtime[start + i].first);
        reply.push_back(runtime[start + i].second);
      }
      return {reply};
    }
    return {{kFailure | 56}};
  }
  // Every register write the VF made, as offsets.
  bool writes_only_transport() const {
    for (const RegisterModel::Write& w : guc.gt.writes()) {
      const bool data = w.offset >= 0x190240 && w.offset < 0x190250;
      const bool media_data = w.offset >= 0x190310 && w.offset < 0x190320;
      const bool doorbell = w.offset == 0x1901F0 || w.offset == 0x190304;
      if (!(data || media_data || doorbell)) {
        printf("  VF wrote 0x%llx\n", static_cast<unsigned long long>(w.offset));
        return false;
      }
    }
    return true;
  }
};

void test_vf_detection() {
  {
    VfRig rig(lnl());
    rig.guc.gt.poke(kVfCapReg, 0);
    CHECK(!uc_detect_vf(rig.guc.gt));
    CHECK(rig.guc_vf.init() == UcVfStatus::NotVf);
    CHECK(rig.guc_vf.failure().step == UcVfStep::Detect && rig.vf.requests().empty());
  }
  {
    VfRig rig(platform(UcPlatformId::MeteorLake, 1270));   // no SR-IOV in xe
    CHECK(rig.guc_vf.init() == UcVfStatus::NotVf);
  }
  UcPlatform dg2 = platform(UcPlatformId::Dg2, 1255, false, true);
  CHECK(!uc_has_sriov(dg2));
  dg2.pci_device = 0x56C1;   // ATS-M
  CHECK(uc_has_sriov(dg2));
  CHECK(uc_has_sriov(tgl()) && uc_has_sriov(platform(UcPlatformId::CrescentIsland, 3511)) && !uc_has_sriov(platform(UcPlatformId::Dg1, 1210)));
  CHECK(uc_vf_abi_wanted(tgl()) == (UcVfAbiVersion{0, 1, 1, 0}) && uc_vf_abi_wanted(platform(UcPlatformId::Pvc, 1260)) == (UcVfAbiVersion{0, 1, 1, 0}));
  CHECK(uc_vf_abi_wanted(lnl()) == (UcVfAbiVersion{0, 1, 2, 0}));
}

void test_vf_bootstrap() {
  VfRig rig(lnl());
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  CHECK(rig.guc_vf.running());
  // Order of the MMIO requests: reset, version, then the keys of 2.3.
  const std::vector<std::vector<uint32_t>> requests = rig.vf.requests();
  CHECK(requests.size() == 8);
  CHECK(requests.size() >= 2 && requests[0] == std::vector<uint32_t>({0x00005507, 0, 0, 0}));
  CHECK(requests.size() >= 2 && requests[1][0] == 0x00005500 && requests[1][1] == 0x00010200);   // asks for 1.2
  CHECK(rig.vf.keys() == std::vector<uint16_t>({0x0001, 0x0002, 0x0004, 0x0006, 0x3001, 0x3000}));
  CHECK(rig.guc_vf.version() == (UcVfAbiVersion{0, 1, 27, 3}));
  const UcVfConfig& c = rig.guc_vf.config();
  CHECK(c.ggtt_start == kVfGgttStart && c.ggtt_size == kVfGgttSize && c.contexts == 1024 && c.doorbells == 0 && c.lmem_size == 0);
  CHECK(c.has_group_scheduling && c.group_scheduling && c.has_gmd_id && c.gmd_id == 0x50004 && !c.has_paging_engines);
  // CT inside the VF's GGTT range.
  CHECK(rig.model.enabled());
  CHECK(rig.model.h2g_ring_ggtt() >= kVfGgttStart && rig.model.h2g_ring_ggtt() < kVfGgttStart + kVfGgttSize);
  CHECK(rig.model.g2h_ring_ggtt() >= kVfGgttStart && rig.model.g2h_ring_ggtt() + rig.model.g2h_size() <= kVfGgttStart + kVfGgttSize);
  // Relay: handshake (1.0), then the run-time registers.
  CHECK(rig.relayed.size() == 2);
  CHECK(rig.relayed.size() == 2 && rig.relayed[0] == std::vector<uint32_t>({0x00000001, 0x00010000}));
  CHECK(rig.relayed.size() == 2 && rig.relayed[1] == std::vector<uint32_t>({0x00100101, 0}));   // limit 16, start 0
  CHECK(rig.guc_vf.relay_major() == 1 && rig.guc_vf.relay_minor() == 0);
  CHECK(rig.guc_vf.runtime_count() == 3 && rig.guc_vf.runtime_register(0x9118) == 0x22 && rig.guc_vf.runtime_register(0xc1dc) == 0x33);
  CHECK(rig.guc_vf.runtime_register(0x9134) == 0);   // not served: 0
  // A VF touches nothing but the MMIO transport: no GuC load registers, WOPCM, forcewake or GDRST.
  CHECK(rig.writes_only_transport());
  CHECK(rig.guc.resets == 0 && rig.guc.copies.empty());
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty() && rig.guc.violations().empty());
  CHECK(rig.guc_vf.init() == UcVfStatus::WrongPhase);
  // An interrupt drains the G2H ring; software interrupt 0 reports a migration.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {1})));
  rig.guc_vf.handle_interrupt(0x8000);
  CHECK(rig.owner.events == 1);
  rig.guc_vf.handle_interrupt(0x0001);
  CHECK(rig.owner.migrated_calls == 1);
  rig.guc_vf.shutdown(true);
  CHECK(!rig.guc_vf.running() && !rig.model.enabled());
}

void test_vf_tgl_and_media() {
  {
    VfRig rig(tgl());
    rig.vf.own_minor = 1;
    rig.vf.own_patch = 0;
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    const std::vector<std::vector<uint32_t>> requests = rig.vf.requests();
    CHECK(requests.size() >= 2 && requests[1][1] == 0x00010100);   // asks for 1.1
    CHECK(rig.vf.keys() == std::vector<uint16_t>({0x0001, 0x0002, 0x0004, 0x0006}));   // no GMD_ID before 12.70, no 0x3001 below 1.26
  }
  {
    // A discrete part: LMEM on the primary GT, not on the media GT.
    VfRig rig(platform(UcPlatformId::Battlemage, 2001, false, true));
    rig.vf.klvs[0x0003] = {0x40000000, 0};
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    CHECK(rig.guc_vf.config().lmem_size == 0x40000000);
    const std::vector<uint16_t> keys = rig.vf.keys();
    CHECK(keys.size() >= 3 && keys[2] == 0x0003);
    VfRig media(platform(UcPlatformId::Battlemage, 2001, true, true));
    media.runtime = {{0x380d00, 5}};
    CHECK(media.guc_vf.init() == UcVfStatus::Ok);
    for (uint16_t key : media.vf.keys()) CHECK(key != 0x0003);
    CHECK(media.guc_vf.runtime_register(0x0d00) == 5);   // offsets of the media GT carry its base
    CHECK(media.writes_only_transport());
  }
  {
    VfRig rig(platform(UcPlatformId::Battlemage, 2001, false, true));
    rig.vf.klvs[0x0003] = {0, 0};
    CHECK(rig.guc_vf.init() == UcVfStatus::NotProvisioned);   // LMEM size 0
    CHECK(rig.guc_vf.failure().step == UcVfStep::Config);
  }
  {
    // VF ABI 1.36: paging engines.
    VfRig rig(lnl());
    rig.vf.own_minor = 36;
    rig.vf.klvs[0x3003] = {2};
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    CHECK(rig.guc_vf.config().has_paging_engines && rig.guc_vf.config().paging_engines == 2);
  }
}

void test_vf_reset_retries() {
  {
    VfRig rig(lnl());
    rig.vf.lose_resets = 9;   // the transport reports each lost (after its own resends)
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    CHECK(rig.vf.reset_requests() > 9);
  }
  {
    VfRig rig(lnl());
    rig.vf.lose_resets = 1000;
    CHECK(rig.guc_vf.init() == UcVfStatus::ResetTimeout);
    CHECK(rig.guc_vf.failure().step == UcVfStep::Reset && rig.vf.match_requests() == 0);
    // 10 attempts, each with the transport's own resends (kMmioLostResends + 1 sends).
    CHECK(rig.vf.reset_requests() == kVfResetAttempts * (kMmioLostResends + 1));
  }
  {
    VfRig rig(lnl());
    rig.vf.fail_reset = true;   // a refusal is final
    CHECK(rig.guc_vf.init() == UcVfStatus::Transport);
    CHECK(rig.vf.reset_requests() == 1 && rig.guc_vf.failure().mmio == UcMmioStatus::Failure && rig.guc_vf.failure().error == 0x30);
  }
}

void test_vf_version_rules() {
  struct Case {
    uint32_t reply;
    UcVfStatus expected;
  };
  const Case cases[] = {
      {0x00020000, UcVfStatus::ProtocolError},   // major above the one asked for
      {0x00000900, UcVfStatus::NoPackage},       // another major
      {0x00010100, UcVfStatus::TooOld},          // 1.1 on Lunar Lake (minimum 1.2)
      {0x00010200, UcVfStatus::Ok},
      {0x01011A05, UcVfStatus::Ok},              // a branch and a higher minor are fine
  };
  for (const Case& c : cases) {
    VfRig rig(lnl());
    rig.vf.use_reply_version = true;
    rig.vf.reply_version = c.reply;
    CHECK(rig.guc_vf.init() == c.expected);
    if (c.expected != UcVfStatus::Ok) {
      // The query is repeated with every field 0, to report what the GuC offers.
      const std::vector<uint32_t> asked = rig.vf.asked();
      CHECK(asked.size() == 2 && asked[1] == 0);
      CHECK(rig.guc_vf.failure().step == UcVfStep::Version && uc_vf_abi_pack(rig.guc_vf.failure().offered) == c.reply);
      CHECK(!rig.model.enabled());
    }
  }
  {
    // A repeated handshake asks for the agreed version and must find it.
    VfRig rig(lnl());
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    rig.guc_vf.shutdown(true);
    rig.vf.clear_log();
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    CHECK(rig.vf.asked().size() == 1 && rig.vf.asked()[0] == 0x00011B00);   // 1.27 (the patch is not sent)
    rig.guc_vf.shutdown(true);
    rig.vf.own_minor = 28;
    CHECK(rig.guc_vf.init() == UcVfStatus::RemoteChanged);
  }
  {
    VfRig rig(lnl());
    rig.vf.klv_fail[0x0001] = 0x30;   // (any MMIO failure after the version)
    CHECK(rig.guc_vf.init() == UcVfStatus::Transport && rig.guc_vf.failure().key == 0x0001 && rig.guc_vf.failure().error == 0x30);
  }
}

void test_vf_config_checks() {
  struct Case {
    std::function<void(FakeIntelUcVfMmio&)> setup;
    UcVfStatus expected;
    uint16_t key;
  };
  const Case cases[] = {
      {[](FakeIntelUcVfMmio& v) { v.klv_extra_header[0x0001] = 1u << 16; }, UcVfStatus::ProtocolError, 0x0001},   // MBZ 27:16
      {[](FakeIntelUcVfMmio& v) { v.klv_length[0x0001] = 3; }, UcVfStatus::Overflow, 0x0001},
      {[](FakeIntelUcVfMmio& v) { v.klv_length[0x0002] = 1; }, UcVfStatus::NoData, 0x0002},
      {[](FakeIntelUcVfMmio& v) { v.klvs[0x0002] = {0, 0}; }, UcVfStatus::NotProvisioned, 0x0002},
      {[](FakeIntelUcVfMmio& v) { v.klvs[0x0001] = {0x10000800, 0}; }, UcVfStatus::BadValue, 0x0002},   // not 4 KiB aligned
      {[](FakeIntelUcVfMmio& v) { v.klvs[0x0001] = {0xFFFFF000, 0xFFFFFFFF}; }, UcVfStatus::BadValue, 0x0002},   // wraps
      {[](FakeIntelUcVfMmio& v) { v.klvs[0x0004] = {0}; }, UcVfStatus::NotProvisioned, 0x0006},
      {[](FakeIntelUcVfMmio& v) { v.klv_length[0x0004] = 2; }, UcVfStatus::Overflow, 0x0004},
      {[](FakeIntelUcVfMmio& v) { v.klvs[0x3001] = {2}; }, UcVfStatus::BadValue, 0x3001},
      {[](FakeIntelUcVfMmio& v) { v.klv_length[0x3001] = 0; }, UcVfStatus::NoData, 0x3001},
  };
  for (const Case& c : cases) {
    VfRig rig(lnl());
    c.setup(rig.vf);
    CHECK(rig.guc_vf.init() == c.expected);
    CHECK(rig.guc_vf.failure().step == UcVfStep::Config && rig.guc_vf.failure().key == c.key);
    CHECK(!rig.model.enabled() && rig.model.self_configs().empty());
  }
  {
    // GMD_ID is not fatal.
    VfRig rig(lnl());
    rig.vf.klv_fail[0x3000] = 0x30;
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    CHECK(!rig.guc_vf.config().has_gmd_id);
  }
}

void test_vf_requery() {
  VfRig rig(lnl());
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  const uint64_t old_ring = rig.model.h2g_ring_ggtt();
  // The PF moved the range (a migration, 9.2 step 5): same size, new start; the CT buffers follow it.
  rig.guc_vf.shutdown(false);
  const uint64_t moved = kVfGgttStart + 0x8000000;
  rig.vf.provision(moved, kVfGgttSize, 1024, 0);
  rig.ggtt.next_ggtt = moved;
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  CHECK(rig.guc_vf.ggtt_shift() == 0x8000000);
  CHECK(rig.model.h2g_ring_ggtt() >= moved && rig.model.h2g_ring_ggtt() != old_ring);
  // A different size, context or doorbell count is a remote change.
  rig.guc_vf.shutdown(false);
  rig.vf.provision(moved, kVfGgttSize * 2, 1024, 0);
  CHECK(rig.guc_vf.init() == UcVfStatus::RemoteChanged);
  rig.vf.provision(moved, kVfGgttSize, 512, 0);
  CHECK(rig.guc_vf.init() == UcVfStatus::RemoteChanged);
  rig.vf.provision(moved, kVfGgttSize, 1024, 4);
  CHECK(rig.guc_vf.init() == UcVfStatus::RemoteChanged);
  rig.vf.provision(moved, kVfGgttSize, 1024, 0);
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  CHECK(rig.ggtt.violations().empty() && rig.model.violations().empty());
}

void test_vf_ct_range() {
  // The GGTT owner hands out a block outside the VF's range: the channel refuses it.
  VfRig rig(lnl());
  rig.ggtt.next_ggtt = kVfGgttStart + kVfGgttSize;
  CHECK(rig.guc_vf.init() == UcVfStatus::OutOfMemory);
  CHECK(rig.guc_vf.failure().step == UcVfStep::Ct && rig.guc_vf.failure().ct == UcCtStatus::OutOfMemory);
  CHECK(rig.ggtt.live() == 1);   // (only the memirq page the owner holds)
  VfRig refused(lnl());
  refused.model.refuse_control = true;
  CHECK(refused.guc_vf.init() == UcVfStatus::Ct);
}

void test_vf_relay_paths() {
  {
    // Run-time registers in pages of 16: 20 registers, two requests.
    VfRig rig(lnl());
    rig.runtime.clear();
    for (uint32_t i = 0; i < 20; ++i) rig.runtime.push_back({0x9100 + 4 * i, 100 + i});
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    CHECK(rig.relayed.size() == 3 && rig.relayed[2] == std::vector<uint32_t>({0x00100101, 16}));
    CHECK(rig.guc_vf.runtime_count() == 20 && rig.guc_vf.runtime_register(0x9100 + 4 * 19) == 119);
  }
  struct Case {
    std::function<std::vector<std::vector<uint32_t>>(const std::vector<uint32_t>&)> runtime_reply;
    UcVfStatus expected;
  };
  const Case cases[] = {
      {[](const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kSuccess | 2, 0, 0xd00, 1}}; }, UcVfStatus::ProtocolError},   // count != pairs
      {[](const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kSuccess | 1, 0, 0xd00}}; }, UcVfStatus::ProtocolError},     // odd
      {[](const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kSuccess, 5}}; }, UcVfStatus::ProtocolError},                // no progress
      {[](const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kSuccess, 40}}; }, UcVfStatus::Overflow},                    // too many
      {[](const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kFailure | 13}}; }, UcVfStatus::Relay},
  };
  for (const Case& c : cases) {
    VfRig rig(lnl());
    rig.pf = [&rig, &c](uint32_t, const std::vector<uint32_t>& m) {
      if ((m[0] & 0xFFFF) == 0x0101) return c.runtime_reply(m);
      return rig.default_pf(m);
    };
    CHECK(rig.guc_vf.init() == c.expected);
    CHECK(rig.guc_vf.failure().step == UcVfStep::Runtime);
  }
  {
    // The second page disagrees with the first.
    VfRig rig(lnl());
    rig.pf = [&rig](uint32_t, const std::vector<uint32_t>& m) -> std::vector<std::vector<uint32_t>> {
      if ((m[0] & 0xFFFF) != 0x0101) return rig.default_pf(m);
      if (m[1] == 0) return {{kSuccess | 1, 2, 0xd00, 1}};
      return {{kSuccess | 1, 5, 0x9118, 2}};
    };
    CHECK(rig.guc_vf.init() == UcVfStatus::ProtocolError);
  }
  // Handshake answers.
  const uint32_t handshake_replies[] = {0x00000000, 0x00020000, 0x00010001};   // 0.0, another major, a minor above the one asked for
  for (uint32_t version : handshake_replies) {
    VfRig rig(lnl());
    rig.pf_major = static_cast<uint16_t>(version >> 16);
    rig.pf_minor = static_cast<uint16_t>(version);
    CHECK(rig.guc_vf.init() == UcVfStatus::ProtocolError);
    CHECK(rig.guc_vf.failure().step == UcVfStep::Handshake);
  }
  {
    // A failure with its error and hint.
    VfRig rig(lnl());
    rig.pf = [](uint32_t, const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kFailure | 5u << 16 | 22}}; };
    CHECK(rig.guc_vf.init() == UcVfStatus::Relay);
    CHECK(rig.guc_vf.failure().relay == UcRelayStatus::Failure && rig.guc_vf.failure().error == 22 && rig.guc_vf.failure().hint == 5);
  }
  {
    // No reply: 2.5 s, then the handshake fails and CT goes down.
    VfRig rig(lnl());
    rig.pf = [](uint32_t, const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{}; };
    const uint64_t before = rig.time.now_us();
    CHECK(rig.guc_vf.init() == UcVfStatus::Relay);
    CHECK(rig.guc_vf.failure().relay == UcRelayStatus::Timeout);
    CHECK(rig.time.now_us() - before >= kRelayTimeoutUs);
    CHECK(!rig.model.enabled());
  }
  {
    // BUSY keeps the request waiting (a new 2.5 s each time), then the answer arrives.
    VfRig rig(lnl());
    CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
    UcRelay& relay = *rig.guc_vf.relay();
    rig.pf = [&rig](uint32_t rid, const std::vector<uint32_t>&) {
      for (uint32_t i = 1; i <= 3; ++i) rig.model.post_later(2'000'000ull * i, FakeIntelUcCtGuc::event(0x5102, {rid, kBusy}));
      rig.model.post_later(7'000'000, FakeIntelUcCtGuc::event(0x5102, {rid, kSuccess | 7, 0xAB}));
      return std::vector<std::vector<uint32_t>>{};
    };
    const uint32_t request[] = {0x0000DEB1};
    uint32_t response[4] = {};
    UcRelayReply reply;
    CHECK(relay.request(0, ArrayView<const uint32_t>(request, 1), ArrayView<uint32_t>(response, 4), &reply) == UcRelayStatus::Ok);
    CHECK(reply.busy == 3 && reply.data0 == 7 && reply.length == 1 && response[0] == 0xAB);
    // RETRY resends with the same relay id.
    uint32_t sends = 0;
    std::vector<uint32_t> rids;
    rig.pf = [&](uint32_t rid, const std::vector<uint32_t>&) {
      rids.push_back(rid);
      return std::vector<std::vector<uint32_t>>{{++sends < 3 ? kRetry : kSuccess}};
    };
    CHECK(relay.request(0, ArrayView<const uint32_t>(request, 1), ArrayView<uint32_t>(response, 4), &reply) == UcRelayStatus::Ok);
    CHECK(reply.retries == 2 && rids.size() == 3 && rids[0] == rids[1] && rids[1] == rids[2]);
    rig.pf = [](uint32_t, const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kRetry}}; };
    CHECK(relay.request(0, ArrayView<const uint32_t>(request, 1), ArrayView<uint32_t>(response, 4), &reply) == UcRelayStatus::RetryExhausted);
    CHECK(reply.retries == kRelayMaxRetries);
    // A reply longer than the buffer.
    rig.pf = [](uint32_t, const std::vector<uint32_t>&) { return std::vector<std::vector<uint32_t>>{{kSuccess, 1, 2, 3, 4, 5}}; };
    CHECK(relay.request(0, ArrayView<const uint32_t>(request, 1), ArrayView<uint32_t>(response, 4), &reply) == UcRelayStatus::ResponseTooLong);
    // Bad requests are refused before anything is sent.
    const size_t sent_before = rig.relayed.size();
    const uint32_t not_request[] = {0x20000001};   // a fast request
    CHECK(relay.request(0, ArrayView<const uint32_t>(not_request, 1), ArrayView<uint32_t>(), &reply) == UcRelayStatus::BadRequest);
    CHECK(relay.request(1, ArrayView<const uint32_t>(request, 1), ArrayView<uint32_t>(), &reply) == UcRelayStatus::BadRequest);   // a VF talks to 0 only
    CHECK(relay.request(0, ArrayView<const uint32_t>(), ArrayView<uint32_t>(), &reply) == UcRelayStatus::BadRequest);
    std::vector<uint32_t> huge(kRelayMaxDwords + 1, 0);
    CHECK(relay.request(0, ArrayView<const uint32_t>(huge.data(), huge.size()), ArrayView<uint32_t>(), &reply) == UcRelayStatus::BadRequest);
    CHECK(rig.relayed.size() == sent_before);
    // Malformed and unmatched relay events are counted and dropped.
    const UcRelayCounters before = relay.counters();
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5102, {})));               // too short
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5102, {9, 0x80000000u | kSuccess})));   // origin GuC
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5102, {12345, kSuccess})));    // nobody waits for it
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5102, {1, 0x40000000})));      // HXG type 4
    rig.guc_vf.handle_interrupt(0x8000);
    const UcRelayCounters after = relay.counters();
    CHECK(after.malformed == before.malformed + 3 && after.unmatched == before.unmatched + 1);
    CHECK(rig.owner.events == 0);   // relay events never reach the owner
    // A request from the PF is refused (xe's PF sends none).
    CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5102, {77, 0x00000123})));
    rig.guc_vf.handle_interrupt(0x8000);
    CHECK(rig.owner.relay_work == 1);
    const size_t relayed = rig.relayed.size();
    relay.process_incoming();
    CHECK(rig.relayed.size() == relayed + 1 && rig.relayed.back() == std::vector<uint32_t>({kFailure}));   // undisclosed, hint 0
    // reset() ends a waiting request.
    rig.pf = [&relay](uint32_t, const std::vector<uint32_t>&) {
      relay.reset();
      return std::vector<std::vector<uint32_t>>{};
    };
    CHECK(relay.request(0, ArrayView<const uint32_t>(request, 1), ArrayView<uint32_t>(response, 4), &reply) == UcRelayStatus::NotReady);
    rig.guc_vf.shutdown(true);
    CHECK(relay.request(0, ArrayView<const uint32_t>(request, 1), ArrayView<uint32_t>(response, 4), &reply) == UcRelayStatus::NotReady);
    CHECK(rig.model.violations().empty());
  }
}

void test_vf_relay_threads() {
  VfRig rig(lnl());
  CHECK(rig.guc_vf.init() == UcVfStatus::Ok);
  // The "PF" echoes every request's payload.
  rig.pf = [](uint32_t, const std::vector<uint32_t>& m) {
    std::vector<uint32_t> reply = {kSuccess | static_cast<uint32_t>(m.size())};
    reply.insert(reply.end(), m.begin() + 1, m.end());
    return std::vector<std::vector<uint32_t>>{reply};
  };
  UcRelay& relay = *rig.guc_vf.relay();
  std::atomic<int> good{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 40; ++i) {
        const uint32_t request[] = {0x0000DEB1 | 0xE0000, t, i, t * 1000 + i};
        uint32_t response[3] = {};
        UcRelayReply reply;
        const UcRelayStatus status = relay.request(0, ArrayView<const uint32_t>(request, 4), ArrayView<uint32_t>(response, 3), &reply);
        if (status == UcRelayStatus::Ok && reply.length == 3 && response[0] == t && response[1] == i && response[2] == t * 1000 + i) ++good;
      }
    });
  }
  std::atomic<bool> stop{false};
  std::thread interrupts([&] {
    while (!stop) rig.guc_vf.handle_interrupt(0x8000);
  });
  for (std::thread& thread : threads) thread.join();
  stop = true;
  interrupts.join();
  CHECK(good == 160);
  CHECK(relay.counters().unmatched == 0 && rig.model.violations().empty());
}

// ===================================================================== PF side

struct PfOwner final : IUcPfOwner {
  std::function<void()> on_work;
  int work = 0;
  void relay_work_ready() override {
    ++work;
    if (on_work) on_work();
  }
};

struct PfListener final : IUcCtListener {
  UcPfSriov* pf = nullptr;
  int other = 0;
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    if (!pf || !pf->on_event(action, data0, payload)) ++other;
  }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override {}
  void on_broken(UcCtBreak) override {}
};

struct PfRig {
  FakeDriverTime own_time;
  FakeDriverTime& time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  PfOwner owner;
  PfListener listener;
  UcPfSriov pf;
  std::vector<std::vector<uint32_t>> buffers;   // the KLV buffers the GuC read, one per UPDATE_VF_CFG / UPDATE_VGT_POLICY
  std::vector<Message> relay_out;               // PF2GUC_RELAY_TO_VF messages
  int64_t applied_override = -1;
  std::function<void(const Message&)> on_relay_out;

  static UcPfOptions options(uint32_t vfs, bool debug = false, bool disclose = false) {
    UcPfOptions o;
    o.vfs = vfs;
    o.debug_relay = debug;
    o.disclose_relay_errors = disclose;
    return o;
  }
  explicit PfRig(UcPlatform platform_, UcPfOptions o = options(4), FakeDriverTime* shared = nullptr, UcVersion fw = UcVersion{70, 53, 0, 0})
      : time(shared ? *shared : own_time), guc(time, false, platform_.media_gt), model(guc, ggtt), p(platform_), mmio(guc.gt, time, p),
        ct(mmio, ggtt, time, p, 0x200000, 0xFEE00000), pf(guc.gt, time, ct, ggtt, owner, p, fw, 0x200000, 0xFEE00000, o) {
    listener.pf = &pf;
    ct.set_listener(&listener);
    model.on_message = [this](const Message& m) -> std::vector<Message> {
      const uint32_t action = m.hxg[0] & 0xFFFF;
      if (action == 0x5503 || action == 0x5502) {
        const size_t at = action == 0x5503 ? 2 : 1;
        const uint64_t address = m.hxg[at] | uint64_t{m.hxg[at + 1]} << 32;
        const uint32_t size = m.hxg[at + 2];
        std::vector<uint32_t> klvs;
        const uint8_t* bytes = size ? ggtt.at(address, uint64_t{size} * 4) : nullptr;
        for (uint32_t i = 0; bytes && i < size; ++i) klvs.push_back(le32(bytes + 4 * i));
        buffers.push_back(klvs);
        uint32_t count = 0;
        for (size_t i = 0; i < klvs.size(); i += 1 + (klvs[i] & 0xFFFF)) ++count;
        if (applied_override >= 0) count = static_cast<uint32_t>(applied_override);
        return {FakeIntelUcCtGuc::reply_success(m.fence, count)};
      }
      if (action == 0x5101) {
        relay_out.push_back(m);
        if (on_relay_out) on_relay_out(m);
      }
      if ((m.hxg[0] >> 28 & 7) == 0) return {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
      return {};
    };
  }
  // A relay message from VF `vfid` as the GuC delivers it.
  void from_vf(uint32_t vfid, uint32_t rid, std::vector<uint32_t> message) {
    std::vector<uint32_t> payload = {vfid, rid};
    payload.insert(payload.end(), message.begin(), message.end());
    CHECK(model.post(FakeIntelUcCtGuc::event(0x5100, payload)));
    ct.receive();
  }
  // The relay message of the last PF2GUC_RELAY_TO_VF (after VFID and relay id).
  std::vector<uint32_t> last_reply(uint32_t* vfid = nullptr, uint32_t* rid = nullptr) const {
    if (relay_out.empty()) return {};
    const Message& m = relay_out.back();
    if (vfid) *vfid = m.hxg[1];
    if (rid) *rid = m.hxg[2];
    return std::vector<uint32_t>(m.hxg.begin() + 3, m.hxg.end());
  }
};

UcVfProvisioning sample_vf() {
  UcVfProvisioning vf;
  vf.ggtt_start = 0x10000000;
  vf.ggtt_size = 0x4000000;
  vf.first_context = 256;
  vf.contexts = 1024;
  vf.first_doorbell = 16;
  vf.doorbells = 8;
  vf.exec_quantum_ms = 20;
  vf.preempt_timeout_us = 50000;
  vf.priority = UcVfPriority::High;
  for (uint32_t i = 0; i < kUcVfThresholds; ++i) vf.thresholds[i] = 10 + i;
  return vf;
}

void test_pf_build() {
  UcPfBuildContext context;
  context.guc = UcVersion{70, 53, 0, 0};
  uint32_t out[kUcVfConfigMaxDwords] = {};
  uint32_t dwords = 0, klvs = 0;
  uint16_t bad = 0;
  CHECK(uc_pf_build_vf_config(sample_vf(), context, ArrayView<uint32_t>(out, kUcVfConfigMaxDwords), &dwords, &klvs, &bad) == UcPfStatus::Ok);
  const std::vector<uint32_t> expected = {
      0x00010002, 0x10000000, 0,  0x00020002, 0x04000000, 0,   // GGTT start, size
      0x8A0B0001, 256,  0x00040001, 1024,                      // first context, contexts
      0x8A0A0001, 16,   0x00060001, 8,                         // first doorbell, doorbells
      0x8A010001, 20,   0x8A020001, 50000,                     // quantum, timeout
      0x8A0C0001, 2,                                           // priority High (not the default Low)
      0x8A030001, 10, 0x8A040001, 11, 0x8A050001, 12, 0x8A060001, 13, 0x8A070001, 14, 0x8A080001, 15, 0x8A0D0001, 16};
  CHECK(std::vector<uint32_t>(out, out + dwords) == expected);
  CHECK(klvs == 16);
  // Before 70.53 no multi-LRC threshold; the default priority is left out; unprovisioned resources leave out their KLVs but the counts.
  context.guc = UcVersion{70, 52, 9, 0};
  UcVfProvisioning partial;
  partial.priority = UcVfPriority::Low;
  CHECK(uc_pf_build_vf_config(partial, context, ArrayView<uint32_t>(out, kUcVfConfigMaxDwords), &dwords, &klvs, &bad) == UcPfStatus::Ok);
  const std::vector<uint32_t> partial_expected = {0x00040001, 0, 0x00060001, 0, 0x8A010001, 0, 0x8A020001, 0, 0x8A030001, 0, 0x8A040001, 0,
                                                  0x8A050001, 0, 0x8A060001, 0, 0x8A070001, 0, 0x8A080001, 0};
  CHECK(std::vector<uint32_t>(out, out + dwords) == partial_expected);
  // Under "schedule if idle" Normal is the default and Low is sent.
  context.sched_if_idle = true;
  CHECK(uc_pf_build_vf_config(partial, context, ArrayView<uint32_t>(out, kUcVfConfigMaxDwords), &dwords, &klvs, &bad) == UcPfStatus::Ok);
  CHECK(dwords == partial_expected.size() + 2 && out[8] == 0x8A0C0001 && out[9] == 0);
  context.sched_if_idle = false;
  // Engine groups: the two arrays instead of the single values; LMEM and the tile mask on a discrete primary GT.
  context.discrete = true;
  UcVfProvisioning groups = sample_vf();
  groups.lmem_size = 0x40000000;
  groups.tile_mask = 1;
  groups.group_count = 3;
  for (uint32_t g = 0; g < 3; ++g) {
    groups.group_exec_quantum_ms[g] = 5 + g;
    groups.group_preempt_timeout_us[g] = 900 + g;
  }
  CHECK(uc_pf_build_vf_config(groups, context, ArrayView<uint32_t>(out, kUcVfConfigMaxDwords), &dwords, &klvs, &bad) == UcPfStatus::Ok);
  const std::vector<uint32_t> head = {0x00010002, 0x10000000, 0, 0x00020002, 0x04000000, 0, 0x8A0B0001, 256, 0x00040001, 1024, 0x8A0A0001, 16,
                                      0x00060001, 8, 0x00030002, 0x40000000, 0, 0x00050001, 1, 0x8A0E0003, 5, 6, 7, 0x8A0F0003, 900, 901, 902,
                                      0x8A0C0001, 2};
  CHECK(std::vector<uint32_t>(out, out + head.size()) == head);

  // Every range of 3.2.
  struct Case {
    std::function<void(UcVfProvisioning&, UcPfBuildContext&)> change;
    uint16_t key;
  };
  const Case cases[] = {
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.ggtt_start += 0x800; }, 0x0001},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.ggtt_size += 0x800; }, 0x0002},
      {[](UcVfProvisioning& v, UcPfBuildContext& c) { c.ggtt_64k = true; v.ggtt_start += 0x1000; }, 0x0001},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.ggtt_start = 0xFFFFFFFFFFFF0000ull; }, 0x0002},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.lmem_size = 0x40000000; }, 0x0003},   // integrated
      {[](UcVfProvisioning& v, UcPfBuildContext& c) { c.discrete = true; v.lmem_size = 0x100000; }, 0x0003},
      {[](UcVfProvisioning& v, UcPfBuildContext& c) { c.discrete = c.media_gt = true; v.lmem_size = 0x200000; }, 0x0003},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.contexts = 65536; v.first_context = 0; }, 0x0004},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.first_context = 65000; v.contexts = 1000; }, 0x0004},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.first_context = 65536; v.contexts = 0; }, 0x0004},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.doorbells = 256; v.first_doorbell = 0; }, 0x0006},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.first_doorbell = 250; v.doorbells = 7; }, 0x0006},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.exec_quantum_ms = 100001; }, 0x8A01},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.preempt_timeout_us = 100000001; }, 0x8A02},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.group_count = 9; }, 0x8A0E},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.group_count = 2; v.group_exec_quantum_ms[1] = 100001; }, 0x8A0E},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.group_count = 2; v.group_preempt_timeout_us[0] = 100000001; }, 0x8A0F},
      {[](UcVfProvisioning& v, UcPfBuildContext&) { v.priority = static_cast<UcVfPriority>(3); }, 0x8A0C},
  };
  for (const Case& c : cases) {
    UcVfProvisioning v = sample_vf();
    UcPfBuildContext ctx;
    ctx.guc = UcVersion{70, 53, 0, 0};
    c.change(v, ctx);
    CHECK(uc_pf_build_vf_config(v, ctx, ArrayView<uint32_t>(out, kUcVfConfigMaxDwords), &dwords, &klvs, &bad) == UcPfStatus::BadConfig);
    CHECK(bad == c.key && dwords == 0);
  }
  // The limits themselves are accepted.
  UcVfProvisioning limits = sample_vf();
  limits.exec_quantum_ms = kUcVfMaxExecQuantumMs;
  limits.preempt_timeout_us = kUcVfMaxPreemptTimeoutUs;
  limits.first_context = 0;
  limits.contexts = 65535;
  limits.first_doorbell = 1;
  limits.doorbells = 255;
  CHECK(uc_pf_build_vf_config(limits, context, ArrayView<uint32_t>(out, kUcVfConfigMaxDwords), &dwords, &klvs, &bad) == UcPfStatus::Ok);
  // A short buffer.
  CHECK(uc_pf_build_vf_config(sample_vf(), context, ArrayView<uint32_t>(out, 10), &dwords, &klvs, &bad) == UcPfStatus::BadConfig);

  // The generated tables match 3.2 and 4.4.
  CHECK(sizeof(sriov::kUcVfConfigKlvs) / sizeof(sriov::kUcVfConfigKlvs[0]) == 20);
  for (const sriov::UcVfConfigKlv& k : sriov::kUcVfConfigKlvs) {
    if (k.key == 0x0001 || k.key == 0x0002 || k.key == 0x0003) CHECK(k.min_dwords == 2 && k.max_dwords == 2);
    if (k.key == 0x8A0E || k.key == 0x8A0F) CHECK(k.min_dwords == 1 && k.max_dwords == 8);
  }
  CHECK(uc_runtime_list(tgl()) && uc_runtime_list(tgl())->count == 7);
  CHECK(uc_runtime_list(platform(UcPlatformId::Dg2, 1255))->count == 8);
  CHECK(uc_runtime_list(platform(UcPlatformId::Pvc, 1260))->offsets[6] == 0x9148);
  CHECK(uc_runtime_list(lnl())->count == 13 && uc_runtime_list(lnl())->offsets[12] == 0x9154);
  CHECK(uc_runtime_list(platform(UcPlatformId::PantherLake, 3000))->count == 14 && uc_runtime_list(platform(UcPlatformId::PantherLake, 3000))->offsets[13] == 0x9130);
  CHECK(uc_runtime_list(platform(UcPlatformId::CrescentIsland, 3511))->count == 15);
  CHECK(uc_runtime_list(platform(UcPlatformId::Dg1, 1210)) == nullptr);
}

void test_pf_policies_build() {
  UcVgtPolicies policies;
  policies.sched_if_idle = true;
  policies.adverse_sample_period_ms = 1000;
  policies.reset_after_vf_switch = true;
  uint32_t out[kUcVgtPolicyMaxDwords] = {};
  uint32_t dwords = 0, klvs = 0;
  CHECK(uc_pf_build_vgt_policies(policies, ArrayView<uint32_t>(out, kUcVgtPolicyMaxDwords), &dwords, &klvs) == UcPfStatus::Ok);
  CHECK(std::vector<uint32_t>(out, out + dwords) == std::vector<uint32_t>({0x80010001, 1, 0x80020001, 1000, 0x8D000001, 1}) && klvs == 3);
  policies.send_engine_groups = true;
  policies.group_count = 2;
  policies.classes = 3;
  policies.group_masks[0][0] = 1;
  policies.group_masks[1][2] = 6;
  CHECK(uc_pf_build_vgt_policies(policies, ArrayView<uint32_t>(out, kUcVgtPolicyMaxDwords), &dwords, &klvs) == UcPfStatus::Ok);
  CHECK(std::vector<uint32_t>(out, out + dwords) ==
        std::vector<uint32_t>({0x80010001, 1, 0x80020001, 1000, 0x80040006, 1, 0, 0, 0, 0, 6, 0x8D000001, 1}));
  policies.group_count = 0;   // an empty value turns grouping off
  CHECK(uc_pf_build_vgt_policies(policies, ArrayView<uint32_t>(out, kUcVgtPolicyMaxDwords), &dwords, &klvs) == UcPfStatus::Ok);
  CHECK(out[4] == 0x80040000 && dwords == 7);
  policies.group_count = 9;
  CHECK(uc_pf_build_vgt_policies(policies, ArrayView<uint32_t>(out, kUcVgtPolicyMaxDwords), &dwords, &klvs) == UcPfStatus::BadConfig);
  policies.group_count = 1;
  policies.classes = 0;
  CHECK(uc_pf_build_vgt_policies(policies, ArrayView<uint32_t>(out, kUcVgtPolicyMaxDwords), &dwords, &klvs) == UcPfStatus::BadConfig);
}

void test_pf_provision() {
  PfRig rig(lnl());
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  CHECK(rig.pf.provision(2, sample_vf()) == UcPfStatus::Ok);
  // Clear first (address 0, size 0), then one push with every KLV.
  const std::vector<Message> got = rig.model.received();
  CHECK(got.size() == 2);
  CHECK(got.size() == 2 && got[0].hxg == std::vector<uint32_t>({0x00005503, 2, 0, 0, 0}));
  CHECK(got.size() == 2 && got[1].hxg.size() == 5 && got[1].hxg[0] == 0x00005503 && got[1].hxg[1] == 2 && got[1].hxg[4] == 34);
  CHECK(rig.buffers.size() == 2 && rig.buffers[0].empty() && rig.buffers[1].size() == 34 && rig.buffers[1][0] == 0x00010002);
  CHECK(rig.pf.applied() == 16);
  CHECK(rig.ggtt.live() == 2);   // only the CT buffers: the KLV buffer was given back
  // Fewer applied than sent: rejected.
  rig.applied_override = 15;
  CHECK(rig.pf.provision(2, sample_vf()) == UcPfStatus::Rejected);
  rig.applied_override = -1;
  // VF numbers.
  CHECK(rig.pf.provision(0, sample_vf()) == UcPfStatus::BadVf);
  CHECK(rig.pf.provision(5, sample_vf()) == UcPfStatus::BadVf);   // 4 VFs enabled
  CHECK(rig.pf.clear(5) == UcPfStatus::BadVf);
  CHECK(rig.pf.clear(0) == UcPfStatus::Ok);
  // A bad value is caught before anything is sent.
  const size_t sent = rig.model.received().size();
  UcVfProvisioning bad = sample_vf();
  bad.exec_quantum_ms = 200000;
  CHECK(rig.pf.provision(1, bad) == UcPfStatus::BadConfig && rig.pf.bad_key() == 0x8A01);
  CHECK(rig.model.received().size() == sent);
  // No memory for the buffer (the clear went out, the push did not).
  rig.ggtt.fail_after(0);
  CHECK(rig.pf.provision(1, sample_vf()) == UcPfStatus::OutOfMemory);
  rig.ggtt.fail_after(-1);
  // The GuC refuses.
  rig.model.on_message = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0xC, 0)}; };
  CHECK(rig.pf.provision(1, sample_vf()) == UcPfStatus::Transport && rig.pf.ct_status() == UcCtStatus::Failure);
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
}

void test_pf_self_and_policies() {
  PfRig rig(tgl());
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  CHECK(rig.pf.provision_pf(0x200000, 0xFEC00000) == UcPfStatus::Ok);
  CHECK(rig.buffers.size() == 1 && rig.buffers[0] == std::vector<uint32_t>({0x00010002, 0x200000, 0, 0x00020002, 0xFEC00000, 0}));
  CHECK(rig.model.received().back().hxg[1] == 0);   // VFID 0
  CHECK(rig.pf.provision_pf(0x200800, 0x1000) == UcPfStatus::BadConfig);
  UcVgtPolicies policies;
  policies.sched_if_idle = true;
  CHECK(rig.pf.set_policies(policies) == UcPfStatus::Ok);
  CHECK(rig.model.received().back().hxg.size() == 4 && rig.model.received().back().hxg[0] == 0x00005502);
  CHECK(rig.buffers.back() == std::vector<uint32_t>({0x80010001, 1, 0x80020001, 0, 0x8D000001, 0}));
  // With "schedule if idle" in force, a VF at Normal priority sends no priority KLV.
  UcVfProvisioning vf = sample_vf();
  vf.priority = UcVfPriority::Normal;
  CHECK(rig.pf.provision(1, vf) == UcPfStatus::Ok);
  for (size_t i = 0; i < rig.buffers.back().size(); i += 1 + (rig.buffers.back()[i] & 0xFFFF)) CHECK(rig.buffers.back()[i] >> 16 != 0x8A0C);
  rig.applied_override = 1;
  CHECK(rig.pf.set_policies(policies) == UcPfStatus::Rejected);
  // enable(): GUEST_GTT_UPDATE_EN on graphics IP 12.00, the run-time registers.
  rig.guc.gt.poke(kVirtualCtrlReg, 0x3);
  rig.guc.gt.poke(0x9118, 0xAAAA);
  CHECK(rig.pf.enable() == UcPfStatus::Ok);
  CHECK(rig.guc.gt.peek(kVirtualCtrlReg) == 0x103);
  CHECK(rig.pf.runtime_count() == 7);
  // Not on later platforms.
  PfRig lunar(lnl());
  CHECK(lunar.pf.enable() == UcPfStatus::Ok);
  CHECK(lunar.guc.gt.writes_to(kVirtualCtrlReg).empty() && lunar.pf.runtime_count() == 13);
  PfRig mtl(platform(UcPlatformId::MeteorLake, 1270));
  CHECK(mtl.pf.enable() == UcPfStatus::NotSupported);
  PfRig none(lnl(), PfRig::options(0));
  CHECK(none.pf.enable() == UcPfStatus::NotSupported);
}

void test_pf_relay_service() {
  PfRig rig(lnl(), PfRig::options(4));
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  rig.guc.gt.poke(0x9118, 0x1234);
  rig.guc.gt.poke(0x9154, 0x5678);
  CHECK(rig.pf.enable() == UcPfStatus::Ok);
  // QUERY_RUNTIME before the handshake: refused (undisclosed).
  rig.from_vf(3, 10, {0x00100101, 0});
  CHECK(rig.owner.work == 1);
  rig.pf.process_relay();
  uint32_t vfid = 0, rid = 0;
  CHECK(rig.last_reply(&vfid, &rid) == std::vector<uint32_t>({kFailure}) && vfid == 3 && rid == 10);
  // Handshake: any, an older major, a newer major, the same major.
  struct Hs {
    uint32_t wanted;
    std::vector<uint32_t> reply;
  };
  const Hs handshakes[] = {
      {0x00000000, {kSuccess, 0x00010000}},
      {0x00050003, {kSuccess, 0x00010000}},   // newer: this PF's latest
      {0x00010007, {kSuccess, 0x00010000}},   // same major: common minor
      {0x00000001, {kFailure}},               // older than the base 1.0
  };
  for (const Hs& h : handshakes) {
    rig.from_vf(2, 11, {0x00000001, h.wanted});
    rig.pf.process_relay();
    CHECK(rig.last_reply() == h.reply);
  }
  uint16_t major = 0, minor = 0;
  CHECK(rig.pf.negotiated(2, &major, &minor) && major == 1 && minor == 0);
  CHECK(!rig.pf.negotiated(3, &major, &minor));
  rig.from_vf(2, 12, {0x00000001});   // wrong length
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kFailure}));
  // Disclosed errors (a debug PF).
  PfRig debug(lnl(), PfRig::options(4, true, true));
  CHECK(debug.ct.enable() == UcCtStatus::Ok);
  CHECK(debug.pf.enable() == UcPfStatus::Ok);
  debug.from_vf(1, 1, {0x00000001});
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 90}));   // message size
  debug.from_vf(1, 2, {0x01000001, 0});   // MBZ set
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 71}));
  debug.from_vf(1, 3, {0x00100101, 0});
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 13}));   // not negotiated: permission denied
  debug.from_vf(1, 4, {0x00000001, 0x00000001});
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 1}));    // operation not permitted
  debug.from_vf(1, 5, {0x00000077});
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 56}));   // invalid request code
  // Run-time registers, paged.
  debug.from_vf(1, 6, {0x00000001, 0x00010000});
  debug.pf.process_relay();
  debug.from_vf(1, 7, {0x00050101, 0});   // at most 5 pairs from 0
  debug.pf.process_relay();
  std::vector<uint32_t> page = debug.last_reply();
  CHECK(page.size() == 12 && page[0] == (kSuccess | 5) && page[1] == 8 && page[2] == 0x0d00 && page[4] == 0x9114);
  debug.from_vf(1, 8, {0x00000101, 10});   // no limit, from 10
  debug.pf.process_relay();
  page = debug.last_reply();
  CHECK(page.size() == 8 && page[0] == (kSuccess | 3) && page[1] == 0 && page[6] == 0x9154 && page[7] == 0);
  debug.from_vf(1, 9, {0x00000101, 13});   // the end: nothing
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kSuccess, 0}));
  debug.from_vf(1, 10, {0x00000101, 14});   // past the end
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 34}));
  debug.from_vf(1, 11, {0x00000101, 0, 0});
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 90}));
  debug.from_vf(1, 12, {0x00000101});
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 71}));
  // A media GT reports its offsets with the media base.
  PfRig media(platform(UcPlatformId::LunarLake, 2004, true), PfRig::options(4, false, true));
  CHECK(media.ct.enable() == UcCtStatus::Ok);
  media.guc.gt.poke(0x0d00, 0x99);
  CHECK(media.pf.enable() == UcPfStatus::Ok);
  media.from_vf(1, 1, {0x00000001, 0x00010000});
  media.from_vf(1, 2, {0x00010101, 0});
  media.pf.process_relay();
  CHECK(media.last_reply() == std::vector<uint32_t>({kSuccess | 1, 12, 0x380d00, 0x99}));
  // Fast requests get a reply only on failure; events none.
  const size_t replies = debug.relay_out.size();
  debug.from_vf(1, 13, {0x20000001, 0x00010000});   // a fast request: not served (EOPNOTSUPP)
  debug.from_vf(1, 14, {0x10000001});               // an event
  debug.pf.process_relay();
  CHECK(debug.relay_out.size() == replies + 1 && debug.last_reply() == std::vector<uint32_t>({kFailure | 95}));
  // Bad senders: VF 0, a VF above 63, origin GuC, short events.
  const UcRelayCounters before = debug.pf.relay().counters();
  debug.from_vf(0, 15, {0x00000001, 0});
  debug.from_vf(64, 16, {0x00000001, 0});
  debug.from_vf(1, 17, {0x80000001, 0});
  CHECK(debug.model.post(FakeIntelUcCtGuc::event(0x5100, {1, 2})));
  debug.ct.receive();
  CHECK(debug.pf.relay().counters().malformed == before.malformed + 4);
  debug.from_vf(4, 18, {0x00000001, 0});   // enabled VFs only (4): VF 4 is served
  debug.from_vf(5, 18, {0x00000001, 0});   // VF 5 is not enabled
  debug.pf.process_relay();
  CHECK(debug.last_reply() == std::vector<uint32_t>({kFailure | 13}));
  CHECK(rig.model.violations().empty() && debug.model.violations().empty());
}

void test_pf_testloop_and_queue() {
  PfRig rig(lnl(), PfRig::options(2, true, true));
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  CHECK(rig.pf.enable() == UcPfStatus::Ok);
  rig.from_vf(1, 1, {0x0000DEB1});   // NOP
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kSuccess}));
  rig.from_vf(1, 2, {0x000EDEB1, 7, 8});   // ECHO
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kSuccess | 3, 7, 8}));
  rig.from_vf(1, 3, {0x000FDEB1});   // FAIL
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kFailure | 133}));
  // BUSY: answered BUSY (and kept queued) for 5 s after the window opened, then success.
  rig.from_vf(1, 4, {0x000BDEB1});
  const int work = rig.owner.work;
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kBusy}) && rig.owner.work == work + 1);
  rig.time.advance(5'000'001);
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kSuccess}));
  rig.from_vf(1, 5, {0x000DDEB1});   // RETRY inside the new window
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kRetry}));
  rig.from_vf(2, 6, {0x0001DEB1});   // an unknown opcode
  rig.pf.process_relay();
  CHECK(rig.last_reply() == std::vector<uint32_t>({kFailure | 56}));
  // Without the debug switch the test loop is refused.
  PfRig production(lnl(), PfRig::options(2, false, true));
  CHECK(production.ct.enable() == UcCtStatus::Ok);
  production.from_vf(1, 1, {0x0000DEB1});
  production.pf.process_relay();
  CHECK(production.last_reply() == std::vector<uint32_t>({kFailure | 111}));
  // A full queue: requests beyond the slots are answered RETRY at once with a fast request.
  for (uint32_t i = 0; i < kRelayIncomingSlots + 2; ++i) production.from_vf(1, 100 + i, {0x00000001, 0});
  CHECK(production.pf.relay().counters().queue_full == 2);
  const std::vector<Message> got = production.model.received();
  uint32_t fast_retries = 0;
  for (const Message& m : got) fast_retries += m.hxg[0] == 0x20005101 && m.hxg.size() == 4 && m.hxg[3] == kRetry;
  CHECK(fast_retries == 2);
  production.pf.process_relay();
  CHECK(production.relay_out.size() == 1 + 2 + kRelayIncomingSlots);
  // forget(): the queued messages of that VF are dropped.
  for (uint32_t i = 0; i < 3; ++i) production.from_vf(2, 200 + i, {0x00000001, 0});
  production.from_vf(1, 300, {0x00000001, 0});
  production.pf.forget(2);
  const size_t before = production.relay_out.size();
  production.pf.process_relay();
  CHECK(production.relay_out.size() == before + 1 && production.relay_out.back().hxg[1] == 1);
  CHECK(rig.model.violations().empty() && production.model.violations().empty());
}

void test_pf_adverse_events() {
  PfRig rig(lnl());
  CHECK(rig.ct.enable() == UcCtStatus::Ok);
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5104, {3, 0x8A05})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5104, {3, 0x8A05})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5104, {3, 0x8A0D})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5104, {0, 0x8A05})));   // not a VF
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5104, {3})));           // short
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {1})));           // not ours
  rig.ct.receive();
  CHECK(rig.pf.adverse_events(3, UcVfThreshold::PageFault) == 2 && rig.pf.adverse_events(3, UcVfThreshold::MultiLrc) == 1);
  CHECK(rig.pf.adverse_events(3, UcVfThreshold::CatError) == 0 && rig.pf.adverse_events(1, UcVfThreshold::PageFault) == 0);
  CHECK(rig.listener.other == 1);
  rig.pf.forget(3);
  CHECK(rig.pf.adverse_events(3, UcVfThreshold::PageFault) == 0);
}

void test_pf_fair_share() {
  UcPfResources r;
  r.ggtt_start = 0x200000;
  r.ggtt_end = 0xFEE00000;
  r.lmem = 16ull << 30;
  UcVfProvisioning a, b;
  CHECK(uc_pf_fair_share(r, 4, 1, &a) && uc_pf_fair_share(r, 4, 4, &b));
  CHECK(a.first_context == 256 && a.contexts == (65536 - 256) / 4 && b.first_context == 256 + 3 * a.contexts);
  CHECK(b.first_context + b.contexts <= 65536);
  CHECK(a.ggtt_start == 0x200000 + kUcPfSpareGgtt && (a.ggtt_size & 0xFFF) == 0 && b.ggtt_start == a.ggtt_start + 3 * a.ggtt_size);
  CHECK(b.ggtt_start + b.ggtt_size <= r.ggtt_end);
  CHECK(a.lmem_size == (((16ull << 30) - kUcPfSpareLmem) / 4 & ~((2ull << 20) - 1)) && a.doorbells == 0);
  // The shares are valid pushes.
  UcPfBuildContext context;
  context.discrete = true;
  uint32_t out[kUcVfConfigMaxDwords];
  uint32_t dwords, klvs;
  uint16_t bad;
  CHECK(uc_pf_build_vf_config(b, context, ArrayView<uint32_t>(out, kUcVfConfigMaxDwords), &dwords, &klvs, &bad) == UcPfStatus::Ok);
  r.ggtt_64k = true;
  r.ggtt_start = 0x201000;
  CHECK(uc_pf_fair_share(r, 63, 63, &a) && (a.ggtt_start & 0xFFFF) == 0 && (a.ggtt_size & 0xFFFF) == 0);
  CHECK(!uc_pf_fair_share(r, 0, 1, &a) && !uc_pf_fair_share(r, 4, 5, &a) && !uc_pf_fair_share(r, 64, 1, &a) && !uc_pf_fair_share(r, 4, 0, &a));
  r.contexts = 256;
  CHECK(!uc_pf_fair_share(r, 1, 1, &a));
  r.contexts = 65536;
  r.lmem = 64ull << 20;   // under the PF's spare
  CHECK(!uc_pf_fair_share(r, 1, 1, &a));
  r.lmem = 0;
  r.ggtt_end = r.ggtt_start + kUcPfSpareGgtt;
  CHECK(!uc_pf_fair_share(r, 1, 1, &a));
}

// ===================================================================== VF and PF together

void test_end_to_end() {
  FakeDriverTime time;
  PfRig pf(lnl(), PfRig::options(4), &time);
  VfRig vf(lnl(), &time);
  CHECK(pf.ct.enable() == UcCtStatus::Ok);
  pf.guc.gt.poke(0x9118, 0x00FF00FF);
  pf.guc.gt.poke(0xc1dc, 0x7);
  CHECK(pf.pf.enable() == UcPfStatus::Ok);
  constexpr uint32_t kVf = 3;
  // The GuC: a VF's RELAY_TO_PF becomes RELAY_FROM_VF at the PF, and the PF's RELAY_TO_VF becomes RELAY_FROM_PF at the VF.
  vf.model.on_message = [&](const Message& m) -> std::vector<Message> {
    if ((m.hxg[0] & 0xFFFF) == 0x5103) {
      std::vector<uint32_t> payload = {kVf};
      payload.insert(payload.end(), m.hxg.begin() + 1, m.hxg.end());
      (void)pf.model.post(FakeIntelUcCtGuc::event(0x5100, payload));
      time.at(0, [&] { pf.ct.receive(); });   // the PF's interrupt
    }
    return {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
  };
  pf.on_relay_out = [&](const Message& m) {
    CHECK(m.hxg[1] == kVf);
    std::vector<uint32_t> payload(m.hxg.begin() + 2, m.hxg.end());
    (void)vf.model.post(FakeIntelUcCtGuc::event(0x5102, payload));
  };
  pf.owner.on_work = [&] { time.at(0, [&] { pf.pf.process_relay(); }); };   // the PF's worker
  CHECK(vf.guc_vf.init() == UcVfStatus::Ok);
  uint16_t major = 0, minor = 0;
  CHECK(pf.pf.negotiated(kVf, &major, &minor) && major == 1 && minor == 0);
  CHECK(vf.guc_vf.runtime_count() == 13);
  CHECK(vf.guc_vf.runtime_register(0x9118) == 0x00FF00FF && vf.guc_vf.runtime_register(0xc1dc) == 7 && vf.guc_vf.runtime_register(0x9154) == 0);
  CHECK(pf.model.violations().empty() && vf.model.violations().empty());
}

}  // namespace

int main() {
  test_vf_detection();
  test_vf_bootstrap();
  test_vf_tgl_and_media();
  test_vf_reset_retries();
  test_vf_version_rules();
  test_vf_config_checks();
  test_vf_requery();
  test_vf_ct_range();
  test_vf_relay_paths();
  test_vf_relay_threads();
  test_pf_build();
  test_pf_policies_build();
  test_pf_provision();
  test_pf_self_and_policies();
  test_pf_relay_service();
  test_pf_testloop_and_queue();
  test_pf_adverse_events();
  test_pf_fair_share();
  test_end_to_end();
  if (g_failed) {
    printf("IntelUcSriovTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcSriovTest: all passed\n");
  return 0;
}
