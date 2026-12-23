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

// DCN 3.5+ IPS (DisplayCore.md 15.5, Sequences 5.4): the driver signals of every policy, the IDLE_OPT commands, the shared-state blocks
// found by id, allow idle (drained ring, signals, NOTIFY_IDLE not waited for), exit idle with and without IPS2 commit, IPS v2, the
// "previous signals all 0" rule, the SMU and DMUB failure paths, the commit and power-up timeouts, the D-state command, and the new
// DMUB ring helpers (post, wait_idle, resync_inbox, wait_powered) against the DMCUB register model.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdDisplayDmub.hpp"
#include "FakeAmdDisplaySmu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayIps.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using St = AmdDisplayIpsStatus;
using P = AmdDisplayIpsPolicy;

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// A started DCN 3.5 DMCUB with its buffer, the firmware's shared-state blocks, and an APU SMU.
struct Rig {
  RegisterModel mmio{"dcn", 0x100000};
  RegisterModel mp{"mp", 0x100000};
  FakeDriverTime time;
  AmdDisplayIdentity identity = amd_display_identify_by_ip(3, 5, 0, uint16_t(AmdGpuFamily::Gc1150), 1, 0x1900);
  AmdDisplayRegisterMap map;
  FakeAmdDisplayDmub fake;
  AmdDisplayDmub dmub;
  std::vector<uint8_t> file;
  AmdDisplayDmubImage image;
  AmdDisplayDmubLayout layout;
  std::vector<uint8_t> memory;
  std::vector<uint8_t> vbios = std::vector<uint8_t>(0x800, 0xAB);
  DmubStartParams params;
  AmdDisplaySmuMailbox smu_mailbox{mp, time, SmuMailboxKind::Apu};
  FakeAmdDisplaySmu smu{mp, SmuMailboxKind::Apu};
  uint8_t* mailbox = nullptr;
  uint8_t* shared = nullptr;
  bool started = false;

  explicit Rig(uint32_t fw_block = 0, uint32_t driver_block = 1, bool headers = true)
      : map(mmio, amd_display_register_table(identity.version), amd_display_default_segments(identity)), fake(mmio, map),
        dmub(map, time, identity.version) {
    file = fake_dmub_file({});
    if (amd_display_parse_dmub_image(ConstByteView(file.data(), file.size()), &image) != AmdDisplayDmubImageError::Ok) printf("rig: bad image\n");
    if (!amd_display_dmub_layout(image, uint32_t(vbios.size()), &layout)) printf("rig: bad layout\n");
    memory.assign(layout.total_bytes, 0xEE);
    uint64_t cc = 0;
    if (map.offset(R::CcDcPipeDis, 0, &cc)) mmio.poke(cc, map.field(Fd::CcDcPipeDis_DcDmcubEnable).mask());
    fake.install();
    mailbox = memory.data() + layout.window[uint32_t(DmubWindow::Mailbox)].offset;
    shared = memory.data() + layout.window[uint32_t(DmubWindow::SharedState)].offset;
    fake.mailbox = mailbox;
    params.image = &image;
    params.layout = &layout;
    params.memory = ByteView(memory.data(), memory.size());
    params.gpu_address = 0x0000008000100000ull;
    params.vbios = ConstByteView(vbios.data(), vbios.size());
    started = dmub.start(params) == DmubStatus::Ok;
    // The firmware's feature headers.
    if (headers) {
      shared[fw_block * 256] = 1;
      shared[driver_block * 256] = 2;
    }
  }
  uint32_t fw_word_offset(uint32_t block = 0) const { return block * 256 + 8; }
  void set_fw(uint32_t value, uint32_t block = 0) { __atomic_store_n(reinterpret_cast<uint32_t*>(shared + fw_word_offset(block)), value, __ATOMIC_RELEASE); }
  uint32_t fw(uint32_t block = 0) const { return __atomic_load_n(reinterpret_cast<const uint32_t*>(shared + fw_word_offset(block)), __ATOMIC_ACQUIRE); }
  uint32_t driver_word(uint32_t block = 1) const { return le32(shared + block * 256 + 8); }
  uint64_t at(R reg, uint32_t instance = 0) const { return fake.at(reg, instance); }
};

AmdDisplayIpsConfig config(P policy) {
  AmdDisplayIpsConfig c;
  c.policy = policy;
  return c;
}

void test_signals_and_commands() {
  CHECK(amd_display_ips_default_policy(AmdDisplayVersion::Dcn35) == P::RcgInActiveIps2InOff);
  CHECK(amd_display_ips_default_policy(AmdDisplayVersion::Dcn36) == P::RcgInActiveIps2InOff);
  CHECK(amd_display_ips_default_policy(AmdDisplayVersion::Dcn31) == P::Disabled && amd_display_ips_default_policy(AmdDisplayVersion::Dcn401) == P::Disabled);
  CHECK(amd_display_ips_driver_signals(config(P::Disabled), false) == 0);
  CHECK(amd_display_ips_driver_signals(config(P::Enabled), true) == 0x9F);
  CHECK(amd_display_ips_driver_signals(config(P::DynamicDisabled), false) == 0x9F);
  CHECK(amd_display_ips_driver_signals(config(P::Ips1Disabled), false) == 0x12);
  CHECK(amd_display_ips_driver_signals(config(P::Ips2Disabled), false) == 0x13);
  CHECK(amd_display_ips_driver_signals(config(P::Ips2Z10Disabled), false) == 0x17);
  CHECK(amd_display_ips_driver_signals(config(P::RcgInActiveIps2InOff), false) == 0x9F);
  CHECK(amd_display_ips_driver_signals(config(P::RcgInActiveIps2InOff), true) == 0x12);
  CHECK(amd_display_ips_driver_signals(config(P::Z8RetentionDisabled), false) == 0x1F);
  AmdDisplayIpsConfig c = config(P::Ips2Disabled);
  c.rcg = AmdDisplayIpsRcg::Both;
  CHECK(amd_display_ips_driver_signals(c, false) == 0x73);
  c.rcg = AmdDisplayIpsRcg::Ips1Only;
  CHECK(amd_display_ips_driver_signals(c, false) == 0x53);
  c.rcg = AmdDisplayIpsRcg::Ips0Only;
  c.in_vpb = true;
  CHECK(amd_display_ips_driver_signals(c, false) == 0x133);
  c.in_vpb_z8 = true;
  CHECK(amd_display_ips_driver_signals(c, false) == 0x333);

  uint8_t cmd[64];
  memset(cmd, 0xCC, sizeof(cmd));
  amd_display_build_notify_idle(true, true, ByteView(cmd, 64));
  CHECK(le32(cmd) == (0x48u | 2u << 8 | 60u << 24) && cmd[4] == 1 && cmd[5] == 1 && cmd[6] == 0 && cmd[63] == 0);
  amd_display_build_dc_power_state(kDcPowerStateD3, ByteView(cmd, 64));
  CHECK(le32(cmd) == (0x48u | 3u << 8 | 4u << 24) && cmd[4] == 8 && cmd[5] == 0);
}

void test_bind() {
  {
    Rig rig(3, 1);
    CHECK(rig.started);
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
    CHECK(ips.bind() == St::Ok);
    rig.set_fw(kIpsFwDetectionRequired, 3);
    CHECK(ips.detection_required() && ips.firmware_signals() == kIpsFwDetectionRequired);
  }
  {
    Rig rig(0, 0, false);
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
    CHECK(ips.bind() == St::NotSupported);   // no headers
    CHECK(ips.allow_idle(false) == St::NotSupported && ips.exit_idle() == St::NotSupported);
    rig.shared[0] = 1;
    CHECK(ips.bind() == St::NotSupported);   // the driver block missing
    // An explicit view; a misaligned one; one shorter than a block.
    std::vector<uint32_t> words(128, 0);
    ByteView own(reinterpret_cast<uint8_t*>(words.data()), 512);
    own[0] = 2;
    own[256] = 1;
    CHECK(ips.bind(own) == St::Ok);
    CHECK(ips.bind(own.subview(1, 300)) == St::BadArgument);
    CHECK(ips.bind(own.subview(0, 255)) == St::NotSupported);
  }
}

void test_allow_idle() {
  Rig rig;
  AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::RcgInActiveIps2InOff));
  CHECK(ips.bind() == St::Ok);
  // The firmware does not consume now: allow idle must not wait for its own command.
  rig.fake.consume = false;
  CHECK(ips.allow_idle(false) == St::Ok && ips.idle_allowed());
  CHECK(rig.driver_word() == 0x9F && ips.driver_signals() == 0x9F);
  CHECK(le32(rig.mailbox) == (0x48u | 2u << 8 | 60u << 24) && rig.mailbox[4] == 1);
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxWptr, 1)) == 64 && rig.mmio.peek(rig.at(R::DmcubInboxRptr, 1)) == 0);
  // The ring has not drained: the next allow idle waits and fails.
  CHECK(ips.allow_idle(true) == St::DmubFailed && ips.dmub_status() == DmubStatus::Timeout);
  rig.mmio.poke(rig.at(R::DmcubInboxRptr, 1), 64);
  rig.fake.consume = true;
  CHECK(ips.allow_idle(true) == St::Ok && rig.driver_word() == 0x12);
  // Disabled: nothing.
  AmdDisplayIps off(rig.dmub, rig.smu_mailbox, rig.time, config(P::Disabled));
  CHECK(off.bind() == St::Ok && off.allow_idle(false) == St::NotSupported && off.exit_idle() == St::Ok);
}

void test_exit_ips2() {
  Rig rig;
  AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
  CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
  // The firmware went to IPS2 (and IPS1); the second DispIPS2Exit brings it back; IPS1 clears 1 ms after NOTIFY_IDLE(0).
  rig.set_fw(kIpsFwIps2Commit | kIpsFwIps1Commit | kIpsFwInIdle);
  uint32_t exits = 0;
  rig.smu.answer = [&](const FakeAmdDisplaySmu::Message& m) {
    if (m.id == kSmuDispIps2Exit && ++exits == 2) rig.set_fw(rig.fw() & ~kIpsFwIps2Commit);
    return FakeAmdDisplaySmu::Reply{};
  };
  // The ring position after the power-down is lost; the resync restores it.
  rig.mmio.poke(rig.at(R::DmcubInboxRptr, 1), 0);
  rig.mmio.poke(rig.at(R::DmcubInboxWptr, 1), 0);
  const uint64_t start = rig.time.total_delay_us();
  rig.time.at(5000, [&] { rig.set_fw(rig.fw() & ~kIpsFwIps1Commit); });
  CHECK(ips.exit_idle() == St::Ok && !ips.idle_allowed());
  CHECK(rig.driver_word() == 0);
  CHECK(rig.smu.seen.size() == 2 && rig.smu.seen[0].id == 0x19 && rig.smu.seen[1].id == 0x19);
  // The resync wrote 64 to both pointers, then NOTIFY_IDLE(0) went into slot 1.
  CHECK(rig.mmio.writes_to(rig.at(R::DmcubInboxRptr, 1)).size() >= 1 && rig.mmio.writes_to(rig.at(R::DmcubInboxRptr, 1)).back() == 64);
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxWptr, 1)) == 128);
  CHECK(le32(rig.mailbox + 64) == (0x48u | 2u << 8 | 60u << 24) && rig.mailbox[64 + 4] == 0);
  // 2000 us + 800 us before the second message; the IPS1 wait ends at 5 ms.
  CHECK(rig.time.total_delay_us() - start >= 5000);
}

void test_exit_variants() {
  {
    // No IPS2 commit: one SMU message, no resync.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
    const size_t rptr_writes = rig.mmio.writes_to(rig.at(R::DmcubInboxRptr, 1)).size();
    CHECK(ips.exit_idle() == St::Ok && rig.smu.seen.size() == 1);
    CHECK(rig.mmio.writes_to(rig.at(R::DmcubInboxRptr, 1)).size() == rptr_writes);
  }
  {
    // IPS v2: no SMU at all.
    Rig rig;
    AmdDisplayIpsConfig c = config(P::Enabled);
    c.ips_v2 = true;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, c);
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok && ips.exit_idle() == St::Ok && rig.smu.seen.empty());
  }
  {
    // Only IPS1 was allowed: no SMU, but the IPS1 wait.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Ips1Disabled));
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
    rig.set_fw(kIpsFwIps1Commit);
    rig.time.at(300, [&] { rig.set_fw(0); });
    const uint64_t start = rig.time.total_delay_us();
    CHECK(ips.exit_idle() == St::Ok && rig.smu.seen.empty() && rig.time.total_delay_us() - start >= 300);
  }
  {
    // Never allowed (previous signals 0): the full exit, both waits.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Ips1Disabled));
    CHECK(ips.bind() == St::Ok);
    CHECK(ips.exit_idle() == St::Ok && rig.smu.seen.size() == 1);
  }
  {
    // IPS1 never clears: Timeout after 500 ms.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
    rig.set_fw(kIpsFwIps1Commit);
    const uint64_t start = rig.time.total_delay_us();
    CHECK(ips.exit_idle() == St::Timeout && rig.time.total_delay_us() - start >= 500'000);
  }
  {
    // IPS2 never clears after the second message.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
    rig.set_fw(kIpsFwIps2Commit);
    CHECK(ips.exit_idle() == St::Timeout && rig.smu.seen.size() == 2);
  }
  {
    // The SMU refuses.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
    rig.smu.answer = [](const FakeAmdDisplaySmu::Message&) { return FakeAmdDisplaySmu::Reply{0xFD, 0}; };
    CHECK(ips.exit_idle() == St::SmuFailed && rig.driver_word() == 0);
  }
  {
    // The DMUB does not power up: DAL firmware without hw_power_init_done.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Ips1Disabled));
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
    rig.mmio.poke(rig.at(R::DmcubScratch, 0), kDmubBootDalFirmware | kDmubBootMailboxReady);
    CHECK(ips.exit_idle() == St::DmubFailed && ips.dmub_status() == DmubStatus::Timeout);
    // Non-DAL firmware needs only mailbox ready.
    rig.mmio.poke(rig.at(R::DmcubScratch, 0), kDmubBootMailboxReady);
    CHECK(rig.dmub.wait_powered(10) == DmubStatus::Ok);
    // DMCUB_ENABLE off.
    rig.mmio.poke(rig.at(R::DmcubCntl), rig.mmio.peek(rig.at(R::DmcubCntl)) & ~uint64_t(rig.map.field(Fd::DmcubCntl_DmcubEnable).mask()));
    CHECK(rig.dmub.wait_powered(10) == DmubStatus::Timeout);
  }
  {
    // NOTIFY_IDLE(0) not consumed.
    Rig rig;
    AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Ips1Disabled));
    CHECK(ips.bind() == St::Ok && ips.allow_idle(false) == St::Ok);
    rig.fake.consume = false;
    CHECK(ips.exit_idle() == St::DmubFailed && ips.dmub_status() == DmubStatus::Timeout);
  }
}

void test_power_state_and_ring() {
  Rig rig;
  AmdDisplayIps ips(rig.dmub, rig.smu_mailbox, rig.time, config(P::Enabled));
  CHECK(ips.bind() == St::Ok);
  CHECK(ips.set_power_state(true) == St::Ok);
  CHECK(le32(rig.mailbox) == (0x48u | 3u << 8 | 4u << 24) && rig.mailbox[4] == kDcPowerStateD3);
  CHECK(ips.set_power_state(false) == St::Ok && rig.mailbox[64 + 4] == kDcPowerStateD0);
  // The ring helpers' argument and state checks.
  const uint8_t odd[10] = {};
  CHECK(rig.dmub.post(ConstByteView(odd, 10)) == DmubStatus::BadArgument && rig.dmub.post({}) == DmubStatus::BadArgument);
  CHECK(rig.dmub.wait_idle(10) == DmubStatus::Ok);
  // Hung firmware.
  rig.mmio.poke(rig.at(R::DmcubInboxRptr, 1), 0x4000);
  CHECK(rig.dmub.wait_idle(10) == DmubStatus::Hung);
  CHECK(ips.set_power_state(false) == St::DmubFailed && ips.dmub_status() == DmubStatus::Hung);
  // Not started.
  RegisterModel mmio("dcn", 0x100000);
  FakeDriverTime time;
  const AmdDisplayIdentity id = amd_display_identify_by_ip(3, 5, 0, uint16_t(AmdGpuFamily::Gc1150), 1, 0x1900);
  AmdDisplayRegisterMap map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id));
  AmdDisplayDmub idle(map, time, id.version);
  uint8_t cmd[64] = {};
  CHECK(idle.post(ConstByteView(cmd, 64)) == DmubStatus::NotStarted && idle.wait_idle(10) == DmubStatus::NotStarted);
  CHECK(idle.resync_inbox() == DmubStatus::NotStarted && idle.shared_state().size() == 0);
}

// 15.6: the firmware lost in a GPU reset, and an inbox that stops moving.
void test_reset_and_hang() {
  Rig rig;
  bool lost = true;
  CHECK(rig.dmub.check_reset(&lost) == DmubStatus::Ok && !lost && rig.dmub.started());
  bool stalled = true;
  CHECK(rig.dmub.check_inbox_progress(1000, &stalled) == DmubStatus::Ok && !stalled);   // nothing pending
  // A command the firmware does not take: stalled.
  rig.fake.consume = false;
  uint8_t cmd[64] = {};
  CHECK(rig.dmub.post(ConstByteView(cmd, 64)) == DmubStatus::Ok);
  const uint64_t start = rig.time.total_delay_us();
  CHECK(rig.dmub.check_inbox_progress(1000, &stalled) == DmubStatus::Ok && stalled && rig.time.total_delay_us() - start == 1000);
  // It moves within the window: not stalled.
  rig.time.at(500, [&] { rig.mmio.poke(rig.at(R::DmcubInboxRptr, 1), 64); });
  CHECK(rig.dmub.check_inbox_progress(1000, &stalled) == DmubStatus::Ok && !stalled);
  rig.mmio.poke(rig.at(R::DmcubInboxRptr, 1), 0x5000);
  CHECK(rig.dmub.check_inbox_progress(1000, &stalled) == DmubStatus::Hung);
  // The reset: SCRATCH0 = 0, the ring unusable until start() again.
  rig.mmio.poke(rig.at(R::DmcubScratch, 0), 0);
  CHECK(rig.dmub.check_reset(&lost) == DmubStatus::Ok && lost && !rig.dmub.started());
  CHECK(rig.dmub.post(ConstByteView(cmd, 64)) == DmubStatus::NotStarted);
  CHECK(rig.dmub.check_inbox_progress(10, &stalled) == DmubStatus::NotStarted);
  rig.fake.consume = true;
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok && rig.dmub.execute(ConstByteView(cmd, 64)) == DmubStatus::Ok);
}

}  // namespace

int main() {
  test_signals_and_commands();
  test_bind();
  test_allow_idle();
  test_exit_ips2();
  test_exit_variants();
  test_power_state_and_ring();
  test_reset_and_hang();
  if (g_failed) {
    printf("AmdDisplayIpsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayIpsTest: all passed\n");
  return 0;
}
