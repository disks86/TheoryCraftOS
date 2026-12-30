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

// Host test of the GC 11 device bring-up (AmdNavi3xBringUp; Navi3x.md 7.1 steps 1 to 5, 7.2 step 6) over one register model of a Navi 31
// (NBIO 4.3, MMHUB 3.0.0, OSSSYS 6.0, HDP 6, MP0 13.0.0) built from an IP discovery table, with the made-up firmware folder of
// tests/FakeAmdNavi3xFirmware.hpp (the GC block's software init included): the configuration refusals, a discovery table without a block, the reset-before-init check (cold and
// S3, skipped on an APU; the mode-1 reset through the SMU with a reset host, still dirty, a refused save, an MP1 not driven), a missing firmware file, the COMMON, GMC and IH blocks brought up and the PSP's bootloader not answering, with
// everything undone (memory, write-back page, IB pools, every block), allocation failure at every index, and the stages out of order.
//
// The PSP's own model (tests/FakeAmdFwPsp.hpp) reads its buffers through the firmware unit's fake GPU, not through this unit's memory, so
// a load that succeeds end to end is not modelled here (status file, N2).
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xFirmware.hpp"
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBringUp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::DmaArena;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using navi3xtest::FakeNavi3xFirmwareFolder;
namespace amd_core = hardware::amd_core;
namespace hub = hardware::amd_navi3x::reg::hub;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMmBases[2] = {0x1A000, 0x1B000};
constexpr uint32_t kOsssysBase = 0x30000;
constexpr uint32_t kHdpBase = 0x0F20;
constexpr uint32_t kMp0Base = 0x16000;
constexpr uint64_t kVisible = 8ull << 20;

struct Bus final : IIhBusMaster {
  int calls = 0;
  bool enable_bus_mastering() override {
    ++calls;
    return true;
  }
};

// The PCI steps of a reset (IResetHost), logged.
struct ResetLog final : IResetHost {
  std::vector<std::string> log;
  bool save_ok = true;
  void set_engine_hung_flag(bool hung) override { log.push_back(hung ? "hung" : "unhung"); }
  bool save_pci_config() override {
    log.push_back("save");
    return save_ok;
  }
  bool restore_pci_config() override {
    log.push_back("restore");
    return true;
  }
  void set_bus_master(bool enabled) override { log.push_back(enabled ? "bm on" : "bm off"); }
  bool wait_psp_bootloader() override {
    log.push_back("bootloader");
    return true;
  }
};

// The POST after the reset (IAsicPost), counted.
struct PostLog final : IAsicPost {
  int calls = 0;
  bool ok = true;
  std::vector<std::string>* log = nullptr;
  bool post_after_reset() override {
    ++calls;
    if (log) log->push_back("post");
    return ok;
  }
};

void add(amd_core::DiscoveryTable& t, amd_core::Ip ip, IpVersion version, std::vector<uint32_t> bases) {
  amd_core::IpEntry& e = t.entries[t.entry_count++];
  e.hw_id = amd_core::kIpHardwareId[static_cast<uint32_t>(ip)];
  e.version = version;
  e.base_count = static_cast<uint8_t>(bases.size());
  e.bases_listed = e.base_count;
  for (size_t i = 0; i < bases.size(); ++i) e.base[i] = bases[i];
}

struct Rig {
  explicit Rig(Chip chip_id = Chip::kNavi31, bool with_osssys = true) : chip(chip_info(chip_id)), table(std::make_unique<amd_core::DiscoveryTable>()) {
    table->valid = true;
    const bool apu = chip.apu;
    add(*table, amd_core::Ip::kGc, apu ? IpVersion{11, 0, 1, 0, 0} : IpVersion{11, 0, 0, 0, 0}, {0x1260, 0xA000});
    add(*table, amd_core::Ip::kNbio, IpVersion{4, 3, 0, 0, 0},
        std::vector<uint32_t>(FakeAmdNavi3xNbio::kBases, FakeAmdNavi3xNbio::kBases + 6));
    add(*table, amd_core::Ip::kMmhub, IpVersion{3, 0, 0, 0, 0}, {kMmBases[0], kMmBases[1]});
    if (with_osssys) add(*table, amd_core::Ip::kOsssys, IpVersion{6, 0, 0, 0, 0}, {kOsssysBase});
    add(*table, amd_core::Ip::kHdp, IpVersion{6, 0, 0, 0, 0}, {kHdpBase});
    add(*table, amd_core::Ip::kMp0, apu ? IpVersion{13, 0, 4, 0, 0} : IpVersion{13, 0, 0, 0, 0}, {kMp0Base, 0x00DC0000});
    add(*table, amd_core::Ip::kMp1, apu ? IpVersion{13, 0, 4, 0, 0} : IpVersion{13, 0, 0, 0, 0}, {kMp0Base, 0x00DC0000});
    add(*table, amd_core::Ip::kSdma0, apu ? IpVersion{6, 0, 1, 0, 0} : IpVersion{6, 0, 0, 0, 0}, {0x1260, 0xA000});
    folder.fill_gc11(!apu);
    // MMHUB 3.0.0 as the firmware left it: VRAM at 0x80_0000_0000, every invalidation engine acknowledging.
    AmdNavi3xHub probe(nbio_fake.bar, hub::kMmhub3_0_0, HubKind::kMm, ArrayView<const uint32_t>(kMmBases, 2));
    nbio_fake.bar.poke(mm_at(hub::kMmhub3_0_0.fb_location_base), 0x00008000);
    nbio_fake.bar.poke(mm_at(hub::kMmhub3_0_0.fb_offset), 0);
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      nbio_fake.bar.poke(mm_at(hub::kMmhub3_0_0.eng0_ack, e * probe.engine_stride()), 0xFFFF);
      if (hub::kMmhub3_0_0.eng0_sem.present) {
        nbio_fake.bar.define(mm_at(hub::kMmhub3_0_0.eng0_sem, e * probe.engine_stride())).on_read([](uint64_t) -> uint64_t { return 1; });
      }
    }
    config.chip = &chip;
    config.table = table.get();
    config.device_id = apu ? 0x15BF : 0x744C;
    config.pci_revision = 0xC8;
    config.vram_mib = 16384;
    config.vram_cpu = ByteView(vram.data(), vram.size());
    config.reserved_bytes = 0x300000;
    config.doorbells = &doorbells;
    config.doorbell_bus = 0x0000007FE0000000ull;
    config.firmware = &folder;
  }
  static uint64_t mm_at(hub::HubReg r, uint32_t extra = 0) { return (uint64_t{kMmBases[r.segment]} + r.index + extra) * 4; }
  static uint64_t mp0_at(uint32_t index) { return (uint64_t{kMp0Base} + index) * 4; }

  const ChipInfo& chip;
  std::unique_ptr<amd_core::DiscoveryTable> table;
  FakeAmdNavi3xNbio nbio_fake{NbioModel::kNbio43};
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio{nbio_fake.bar, time};
  RegisterModel doorbells{"doorbells", 0x4000};   // the MES aggregated-doorbell page at byte 0x2000
  DmaArena arena;
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVisible, 0x55);
  FakeNavi3xFirmwareFolder folder;
  Bus bus;
  BringUpConfig config;
  AmdNavi3xBringUp bringup{mmio, nbio_fake.bar, bus, time, arena};
};

// Nothing of the bring-up is left: no block, no memory, no write-back page, no device memory.
void check_undone(Rig& r, int line) {
  const bool ok = !r.bringup.initialized() && r.bringup.common() == nullptr && r.bringup.gmc() == nullptr && r.bringup.psp() == nullptr &&
                  r.bringup.ih_block() == nullptr && r.bringup.gc_block() == nullptr && r.bringup.sdma_block() == nullptr && r.bringup.mes_block() == nullptr && r.bringup.nbio() == nullptr && r.bringup.writeback() == nullptr &&
                  !r.bringup.memory().ready() && !r.bringup.ib_pool(0).valid() && r.arena.live_device_allocations() == 0 &&
                  !r.bringup.firmware().loaded();
  if (!ok) {
    printf("FAILED line %d: bring-up not undone\n", line);
    ++g_failed;
  }
}

void test_bad_config() {
  {
    Rig r;
    BringUpConfig c = r.config;
    c.chip = nullptr;
    CHECK(!r.bringup.init(c) && r.bringup.error() == BringUpError::kBadConfig);
  }
  {
    Rig r;
    BringUpConfig c = r.config;
    c.table = nullptr;
    CHECK(!r.bringup.init(c) && r.bringup.error() == BringUpError::kBadConfig);
  }
  {
    Rig r;
    BringUpConfig c = r.config;
    c.vram_cpu = ByteView();
    CHECK(!r.bringup.init(c) && r.bringup.error() == BringUpError::kBadConfig);
  }
  {
    Rig r;
    BringUpConfig c = r.config;
    c.doorbells = nullptr;
    CHECK(!r.bringup.init(c) && r.bringup.error() == BringUpError::kBadConfig);
  }
  {
    Rig r;
    BringUpConfig c = r.config;
    c.firmware = nullptr;
    CHECK(!r.bringup.init(c) && r.bringup.error() == BringUpError::kBadConfig);
  }
  {
    Rig r;
    BringUpConfig c = r.config;
    c.load = amd_core::FirmwareLoadMethod::kDirect;
    CHECK(!r.bringup.init(c) && r.bringup.error() == BringUpError::kBadConfig && r.nbio_fake.total_writes() == 0);
    check_undone(r, __LINE__);
  }
  CHECK(StringView(bring_up_error_name(BringUpError::kNeedsReset)) == StringView("needs a reset before init"));
}

void test_missing_ip() {
  Rig r(Chip::kNavi31, false);
  CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kMissingIp);
  check_undone(r, __LINE__);
  Rig n;
  n.table->entries[1].version = IpVersion{9, 9, 0, 0, 0};   // an NBIO this document does not cover
  CHECK(!n.bringup.init(n.config) && n.bringup.error() == BringUpError::kMissingIp);
  check_undone(n, __LINE__);
}

void test_reset_before_init() {
  // Cold boot, discrete: a PSP bootloader that ran leaves C2PMSG_81 non-zero.
  {
    Rig r;
    r.nbio_fake.bar.poke(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81), 0x1234);
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kNeedsReset && r.bringup.c2pmsg81() == 0x1234);
    CHECK(r.folder.asked.empty());   // decided before any firmware is read
    check_undone(r, __LINE__);
  }
  // S3 resume: the value is read twice 100 ms apart; a change means a reset.
  {
    Rig r;
    uint32_t reads = 0;
    r.nbio_fake.bar.define(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81)).on_read([&reads](uint64_t) -> uint64_t { return 0x10 + reads++; });
    r.config.s3_resume = true;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kNeedsReset);
    CHECK(r.time.now_us() >= 100'000);
  }
  // S3 resume with a steady value: no reset needed; the bring-up goes on (to the PSP, which does not answer here).
  {
    Rig r;
    r.nbio_fake.bar.poke(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81), 0x77);
    r.config.s3_resume = true;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() != BringUpError::kNeedsReset && r.bringup.error() != BringUpError::kResetCheck);
  }
  // An MP0 entry without bases: the question cannot be answered.
  {
    Rig r;
    for (uint32_t i = 0; i < r.table->entry_count; ++i) {
      if (r.table->entries[i].hw_id == amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kMp0)]) r.table->entries[i].base_count = 0;
    }
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kResetCheck);
    check_undone(r, __LINE__);
  }
  // With a reset host: mode 1 through the SMU's debug mailbox (MP1 13.0.0: message 2 in C2PMSG_75), the PCI steps of the host, then the
  // check again; the PMFW's restart clears the bootloader's mark and the bring-up goes on (to the PSP, which does not answer here).
  {
    Rig r;
    ResetLog host;
    uint32_t mark = 0x1234, debug_message = 0;
    r.nbio_fake.bar.define(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81)).on_read([&mark](uint64_t) -> uint64_t { return mark; });
    r.nbio_fake.bar.define(Rig::mp0_at(0x28B)).on_write([&](uint64_t v) {
      debug_message = static_cast<uint32_t>(v);
      mark = 0;
    });
    PostLog post;
    post.log = &host.log;
    r.config.reset_host = &host;
    r.config.post = &post;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() != BringUpError::kNeedsReset && r.bringup.error() != BringUpError::kResetFailed);
    CHECK(r.bringup.error() != BringUpError::kPostFailed);
    CHECK(r.bringup.reset_before_init() && r.bringup.reset_status() == ResetStatus::kOk && debug_message == 2);
    // The POST comes after the whole reset (bootloader awaited, engine-hung flag cleared).
    CHECK(post.calls == 1 && host.log.size() >= 5 && host.log.front() == "hung" && host.log.back() == "post");
    CHECK(host.log[host.log.size() - 2] == "unhung");
    bool bootloader_before_post = false;
    for (const std::string& e : host.log) {
      if (e == "bootloader") bootloader_before_post = true;
      if (e == "post") break;
    }
    CHECK(bootloader_before_post);
    check_undone(r, __LINE__);
    CHECK(r.bringup.smu() == nullptr && r.bringup.smu_block() == nullptr);
  }
  // The reset works but the GPU cannot be POSTed (no IAsicPost, or ASIC_Init fails): refused before any firmware is read.
  for (int with_post = 0; with_post < 2; ++with_post) {
    Rig r;
    ResetLog host;
    PostLog post;
    post.ok = false;
    uint32_t mark = 0x1234;
    r.nbio_fake.bar.define(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81)).on_read([&mark](uint64_t) -> uint64_t { return mark; });
    r.nbio_fake.bar.define(Rig::mp0_at(0x28B)).on_write([&](uint64_t) { mark = 0; });
    r.config.reset_host = &host;
    r.config.post = with_post ? &post : nullptr;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kPostFailed && r.bringup.reset_status() == ResetStatus::kOk);
    CHECK(post.calls == with_post && r.folder.asked.empty());
    check_undone(r, __LINE__);
  }
  CHECK(StringView(bring_up_error_name(BringUpError::kPostFailed)) == StringView("POST after the reset failed"));
  // Still dirty after the reset: refused.
  {
    Rig r;
    ResetLog host;
    PostLog post;
    r.nbio_fake.bar.poke(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81), 0x1234);
    r.config.reset_host = &host;
    r.config.post = &post;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kNeedsReset && r.bringup.reset_before_init());
    CHECK(post.calls == 1);
    CHECK(r.folder.asked.empty());
    check_undone(r, __LINE__);
  }
  // The PCI configuration cannot be saved: the reset fails before anything is written.
  {
    Rig r;
    ResetLog host;
    host.save_ok = false;
    uint32_t debug_message = 0;
    r.nbio_fake.bar.poke(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81), 0x1234);
    r.nbio_fake.bar.define(Rig::mp0_at(0x28B)).on_write([&](uint64_t v) { debug_message = static_cast<uint32_t>(v); });
    r.config.reset_host = &host;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kResetFailed && r.bringup.reset_status() != ResetStatus::kOk);
    CHECK(debug_message == 0);
    check_undone(r, __LINE__);
  }
  // An MP1 this unit does not drive: the reset cannot be made.
  {
    Rig r;
    ResetLog host;
    for (uint32_t i = 0; i < r.table->entry_count; ++i) {
      if (r.table->entries[i].hw_id == amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kMp1)]) {
        r.table->entries[i].version = IpVersion{11, 0, 7, 0, 0};
      }
    }
    r.nbio_fake.bar.poke(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81), 0x1234);
    r.config.reset_host = &host;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kResetFailed &&
          r.bringup.reset_status() == ResetStatus::kNotSupported);
    check_undone(r, __LINE__);
  }
  CHECK(StringView(bring_up_error_name(BringUpError::kResetFailed)) == StringView("reset before init failed"));
  // An APU is never checked.
  {
    Rig r(Chip::kPhoenix1);
    r.nbio_fake.bar.poke(Rig::mp0_at(AmdNavi3xNbio::kMp0C2pmsg81), 0x1234);
    CHECK(!r.bringup.init(r.config) && r.bringup.error() != BringUpError::kNeedsReset);
  }
}

void test_missing_sdma() {
  // Every GC 11 part has SDMA 6: a table without it is refused before any block is built.
  Rig r;
  for (uint32_t i = 0; i < r.table->entry_count; ++i) {
    if (r.table->entries[i].hw_id == amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kSdma0)]) r.table->entries[i].hw_id = 0xFFFF;
  }
  CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kMissingIp);
  check_undone(r, __LINE__);
}

void test_missing_firmware() {
  Rig r;
  r.folder.files.erase("_pfp.bin");
  CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kFirmware);
  CHECK(r.bringup.firmware_error() == FirmwareSetError::kMissing);
  check_undone(r, __LINE__);
  // The registers were left alone apart from the NBIO pair's set-up: no block ran.
  CHECK(r.bus.calls == 0);
}

// COMMON, GMC and IH come up; the PSP's bootloader never reports ready, so the firmware step fails and everything is undone.
void test_psp_silent() {
  Rig r;
  CHECK(!r.bringup.init(r.config));
  CHECK(r.bringup.error() == BringUpError::kSequencer);
  const amd_core::BringUpResult res = r.bringup.sequencer_result();
  if (res.stage != amd_core::BringUpStage::kFirmware || res.block != static_cast<int32_t>(AmdNavi3xBringUp::kPspIndex)) {
    printf("  (stage %d, block %d)\n", static_cast<int>(res.stage), res.block);
  }
  CHECK(!res.ok && res.stage == amd_core::BringUpStage::kFirmware && res.block == static_cast<int32_t>(AmdNavi3xBringUp::kPspIndex));
  CHECK(r.bus.calls == 1);   // the IH came up in phase 1
  // The GC, SDMA and MES blocks are in the list after the SMU (7.1 steps 7, 8 and 10); their software init ran (before the firmware
  // stage) and was undone.
  static_assert(AmdNavi3xBringUp::kGcIndex == AmdNavi3xBringUp::kSmuIndex + 1 && AmdNavi3xBringUp::kSdmaIndex == AmdNavi3xBringUp::kGcIndex + 1 &&
                AmdNavi3xBringUp::kMesIndex == AmdNavi3xBringUp::kSdmaIndex + 1 && AmdNavi3xBringUp::kBlocks == 8);
  check_undone(r, __LINE__);
  // The stages that need a finished init refuse.
  CHECK(!r.bringup.late_init() && !r.bringup.suspend() && !r.bringup.resume());
  r.bringup.fini();
  r.bringup.fini();
  check_undone(r, __LINE__);
}

// 16.5 `amdgpu_user_queue` = 2 reaches the GC block (one gfx ring, no compute rings) and the MES block (every VMID but 0 to the MES);
// the default keeps kernel queues.
void test_kernel_queues_disabled() {
  for (bool disabled : {false, true}) {
    Rig r;
    r.config.kernel_queues_disabled = disabled;
    CHECK(!r.bringup.init(r.config) && r.bringup.error() == BringUpError::kSequencer);
    CHECK(r.bringup.gc_config().kernel_queues_disabled == disabled && r.bringup.mes_config().kernel_queues_disabled == disabled);
    CHECK(r.bringup.gc_config().compute_rings == kMaxKernelComputeRings && r.bringup.gc_config().sdma_instances == 1);
    check_undone(r, __LINE__);
  }
}

void test_out_of_memory() {
  Rig base;
  CHECK(!base.bringup.init(base.config));
  const amd_core::BringUpResult want = base.bringup.sequencer_result();
  bool reached = false;
  for (uint32_t n = 0; n < 400 && !reached; ++n) {
    Rig r;
    r.arena.fail_after(n);
    CHECK(!r.bringup.init(r.config));
    r.arena.clear_failures();
    const BringUpError e = r.bringup.error();
    CHECK(e == BringUpError::kNoMemory || e == BringUpError::kSequencer || e == BringUpError::kFirmware);
    check_undone(r, __LINE__);
    reached = e == BringUpError::kSequencer && r.bringup.sequencer_result().stage == want.stage &&
              r.bringup.sequencer_result().block == want.block;
  }
  CHECK(reached);
}

}  // namespace

int main() {
  test_bad_config();
  test_missing_ip();
  test_reset_before_init();
  test_missing_sdma();
  test_missing_firmware();
  test_psp_silent();
  test_kernel_queues_disabled();
  test_out_of_memory();
  if (g_failed) {
    printf("AmdNavi3xBringUpTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xBringUpTest: all checks passed\n");
  return 0;
}
