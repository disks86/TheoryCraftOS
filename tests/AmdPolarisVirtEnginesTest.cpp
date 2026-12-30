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
// Host test of the engines in an SR-IOV virtual function (docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.5 with 18, 8.3, 8.4, 13.2,
// 15.1, 15.6, 15.7): a Tonga and a Fiji virtual function whose register BAR sits behind the host mailbox model
// (tests/FakeAmdPolarisMailbox.hpp), with the GPU, CP and SDMA models of tests/FakeAmdPolarisBoard.hpp; the SDMA engines look at their
// polled write-pointer shadows on every tick of the fake clock, as an engine in a virtual function does.
//
// Checked: the whole bring-up runs inside the init access (requests 1 then 2; with a silent host nothing reaches the GART); the guest golden tables (xgpu) are written and the native ones are not; no MC firmware is loaded; nothing is gated (no
// clock-gating message to the SMC); the SDMA rings are published by polling (doorbells off, poll enabled) and pass their ring and IB
// tests; a graphics recovery asks the host for a reset (request 5) and initialises again with the access (1, 2); a host FLR announced
// through IH source 135 is waited for and recovered by a full re-bring-up with the same GART table; suspend and stop run inside the
// fini access (3, 4); a host that does not answer fails the start at the memory step with nothing left on; a physical function of the
// same chip runs the native path.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdPolarisBoard.hpp"
#include "FakeAmdPolarisMailbox.hpp"
#include "FakeAmdPolarisScene.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using namespace fakepolaris;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kVirtualFunction = 1u | 1u << 31;   // BIF_IOV_FUNC_IDENTIFIER: FUNC_IDENTIFIER and IOV_ENABLE
constexpr uint32_t kPhysicalFunction = 1u << 31;       // IOV_ENABLE only

void chip_files(Files& f, Chip chip) {
  const ChipInfo& info = chip_info(chip);
  const struct {
    Image image;
    std::vector<uint8_t> file;
  } images[] = {{Image::Pfp, gfx_file(0x30, 0, 0)}, {Image::Me, gfx_file(0x31, 0, 0)}, {Image::Ce, gfx_file(0x32, 0, 0)},
                {Image::Mec, gfx_file(0x33, 0x100, 0x10)}, {Image::Mec2, gfx_file(0x34, 0x100, 0x10)}, {Image::Rlc, rlc_file()},
                {Image::Sdma0, sdma_file()}, {Image::Sdma1, sdma_file()}, {Image::Mc, mc_file()}};
  for (const auto& entry : images) {
    if (image_used(info, entry.image)) f.files[first_name(chip, entry.image)] = entry.file;
  }
  f.files[chip == Chip::Tonga ? "amdgpu/tonga_smc.bin" : "amdgpu/fiji_smc.bin"] = smc_file();
}

// A Tonga or Fiji board whose register BAR is reached through the host's mailbox.
struct GuestBoard : BoardHardware {
  GuestBoard(Chip chip_, uint32_t identifier)
      : BoardHardware(chip_),
        mailbox(gpu, bar),
        identified(identify(identifier)),
        access(mailbox, time, chip_info(chip_)),
        engines(arena, access, &doorbells, &files),
        guest_vram(kernel_vram_bytes(chip_info(chip_))) {
    chip_files(files, chip_);
    cp.check_mec_range = chip_ != Chip::Tonga;   // 7.4.7 step 4: Tonga does not program the MEC doorbell range
    gart_of = [this] { return engines.gart(); };
    BiosGfxCounts counts{4, 1, 4, 8, 8, 16};
    if (!gfx_config(chip_info(chip), &counts, &config.gfx)) printf("FAILED: gfx_config\n");
    config.vram = &guest_vram;
    config.kernel_vram_offset = 0;
    config.fb = fb_range(0x00FF00F4);
    config.identity.chip = chip;
    config.identity.device = chip_ == Chip::Tonga ? 0x692F : 0x7300;
    config.identity.revision = 0;
    config.num_kcq = 2;
    poll_sdma();
  }
  ~GuestBoard() { engines.stop(); }
  // BIF_IOV_FUNC_IDENTIFIER before the engines are made: they detect the function in their constructor.
  bool identify(uint32_t identifier) {
    gpu.poke(reg::kBifIovFuncIdentifier, identifier);
    return true;
  }
  // An engine in a virtual function reads its polled write-pointer shadow (13.2, 13.5); here on every 5 us of the fake clock.
  void poll_sdma() {
    sdma.poll(0);
    sdma.poll(1);
    time.at(5, [this] { poll_sdma(); });
  }
  std::vector<uint32_t> requests_since(size_t from) {
    const std::vector<uint32_t> all = mailbox.requests();
    return from < all.size() ? std::vector<uint32_t>(all.begin() + static_cast<long>(from), all.end()) : std::vector<uint32_t>{};
  }
  uint32_t clock_gating_messages() {
    uint32_t n = 0;
    for (const auto& message : gpu.messages()) {
      n += message.first == amd_fw::ppsmc::smu7_ppsmc::PPSMC_MSG_EnableClockGatingFeature;
      n += message.first == amd_fw::ppsmc::smu7_ppsmc::PPSMC_MSG_DisableClockGatingFeature;
    }
    return n;
  }
  bool wrote(const tables::GoldenEntry& entry) { return !gpu.writes_to(entry.reg).empty(); }

  FakeAmdPolarisMailbox mailbox;
  bool identified;
  AmdPolarisAccess access;
  AmdPolarisEngines engines;
  FakeAmdPolarisVram guest_vram;   // the kernel block of this chip (Tonga and Fiji have a larger GART than Polaris 10)
  EngineConfig config;
};

// The IH entries as the IH writes them (the ring the IH registers name, the write pointer into its shadow).
void push_ih(GuestBoard& b, std::initializer_list<std::pair<uint32_t, uint32_t>> entries) {
  if (!b.ih_on()) {
    printf("FAILED: push_ih with the IH off\n");
    ++g_failed;
    return;
  }
  uint8_t* ring = driver::dma_pointer(uint64_t{b.gpu.peek(reg::kIhRbBase)} << 8);
  uint8_t* shadow = driver::dma_pointer(uint64_t{b.gpu.peek(reg::kIhRbWptrAddrLo)} | uint64_t{b.gpu.peek(reg::kIhRbWptrAddrHi)} << 32);
  const uint32_t bytes = 4u << reg::kIhRbCntl_RbSize.take(b.gpu.peek(reg::kIhRbCntl));
  uint32_t wptr = b.engines.ih().read_pointer();
  for (const auto& e : entries) {
    const uint32_t words[4] = {e.first, e.second, 0, 0};
    memcpy(ring + (wptr & (bytes - 1)), words, sizeof(words));
    wptr = (wptr + 16) & (bytes - 1);
  }
  __atomic_store_n(reinterpret_cast<uint32_t*>(shadow), wptr, __ATOMIC_RELEASE);
}

bool start(GuestBoard& b) {
  if (b.engines.load_firmware(Variants{}) != FirmwareSetStatus::Done) {
    printf("firmware: %s\n", b.engines.firmware().failed_name());
    return false;
  }
  const bool started = b.engines.start(b.config);
  if (!started) printf("bring-up stopped at %s: %s\n", engine_stage_name(b.engines.stage()), b.engines.detail());
  return started;
}

void test_guest_bring_up(Chip chip) {
  GuestBoard b(chip, kVirtualFunction);
  CHECK(b.engines.virtual_function());
  CHECK(start(b));
  CHECK(b.engines.running());
  CHECK(b.gart_on() && b.ih_on());
  // 13.5 step 1: init access around the whole bring-up.
  CHECK(b.mailbox.requests() == (std::vector<uint32_t>{1, 2}));
  // The guest golden tables, not the native ones (the first entry of each list differs between them on these chips).
  if (chip == Chip::Tonga) {
    CHECK(b.wrote(tables::xgpu::kXgpuTongaGoldenSettingsA11[0]));
    CHECK(b.wrote(tables::xgpu::kXgpuTongaGoldenCommonAll[0]));
  } else {
    CHECK(b.wrote(tables::xgpu::kXgpuFijiGoldenSettingsA10[0]));
    CHECK(b.wrote(tables::xgpu::kXgpuFijiGoldenCommonAll[0]));
  }
  // 8.4: no MC firmware in a virtual function (the sequencer's program port is never written).
  CHECK(b.gpu.writes_to(reg::kMcSeqSupPgm).empty());
  // 15.1: nothing gated.
  CHECK_EQ(b.clock_gating_messages(), 0);
  // 8.3: the firmware load ran (LoadUcodes once).
  uint32_t load_ucodes = 0;
  for (const auto& message : b.gpu.messages()) load_ucodes += message.first == 0x254;
  CHECK_EQ(load_ucodes, 1);
  // 13.2 / 13.5: the SDMA rings are polled, not rung; both engines ran their ring and IB tests.
  for (uint32_t engine = 0; engine < 2; ++engine) {
    const uint32_t base = engine * 0x200;
    CHECK_EQ(b.gpu.peek(reg::kSdma0GfxRbWptrPollCntl + base) & 1, 1);
    CHECK_EQ(b.gpu.peek(reg::kSdma0GfxDoorbell + base) & (1u << 28), 0);
    CHECK(b.sdma.runs(engine) >= 2);
  }
  CHECK_EQ(b.sdma.unknown_packets(), 0);
  CHECK_EQ(b.sdma.bad_addresses(), 0);
  // 13.4 / 12: no ACP and no display in a virtual function.
  CHECK(b.engines.counters().acp_status == AcpStatus::NotPresent);
  // The CP: the compute queues mapped through the KIQ.
  CHECK_EQ(b.cp.mapped().size(), 2);
  CHECK_EQ(b.cp.unknown_packets(), 0);
  CHECK_EQ(b.guest_vram.violations(), 0);

  // 13.5 step 3: a graphics recovery asks the host for a reset, then initialises again inside the access.
  size_t mark = b.mailbox.requests().size();
  CHECK(b.engines.recover_graphics());
  CHECK(b.engines.running());
  CHECK(b.requests_since(mark) == (std::vector<uint32_t>{5, 1, 2}));
  CHECK_EQ(b.engines.counters().recoveries, 1);
  CHECK_EQ(b.cp.mapped().size(), 2);
  CHECK_EQ(b.clock_gating_messages(), 0);

  // 13.5 step 4: the host announces an FLR (event 2 through IH source 135) and completes it after the acknowledgement.
  mark = b.mailbox.requests().size();
  const uint32_t acknowledged = b.mailbox.acknowledged();
  b.mailbox.post(2, true);
  b.mailbox.queue(3, false);
  push_ih(b, {{reg::kSrcBifPfVfMsgbufValid, 0}});
  CHECK(b.engines.interrupt_pending());
  CHECK(b.engines.process_interrupts() >= 1);
  if (!b.engines.running()) printf("FLR recovery stopped at %s: %s\n", engine_stage_name(b.engines.stage()), b.engines.detail());
  CHECK(b.engines.running());
  CHECK(b.mailbox.acknowledged() > acknowledged);
  CHECK(b.requests_since(mark) == (std::vector<uint32_t>{1, 2}));
  CHECK_EQ(b.engines.counters().recoveries, 2);
  CHECK(b.gart_on() && b.ih_on());
  CHECK_EQ(b.cp.mapped().size(), 2);
  // The acknowledgement interrupt (138) is counted only.
  push_ih(b, {{reg::kSrcBifVfPfMsgbufAck, 0}});
  CHECK_EQ(b.engines.process_interrupts(), 1);
  CHECK(b.engines.running());

  // 15.7 with 13.5 step 2: suspend inside the fini access; resume inside the init access.
  mark = b.mailbox.requests().size();
  b.engines.suspend();
  CHECK(!b.engines.running() && !b.gart_on() && !b.ih_on());
  CHECK(b.requests_since(mark) == (std::vector<uint32_t>{3, 4}));
  mark = b.mailbox.requests().size();
  CHECK(b.engines.resume());
  CHECK(b.engines.running());
  CHECK(b.requests_since(mark) == (std::vector<uint32_t>{1, 2}));

  // Stop: fini access, everything off and freed.
  mark = b.mailbox.requests().size();
  b.engines.stop();
  CHECK(b.requests_since(mark) == (std::vector<uint32_t>{3, 4}));
  CHECK(!b.gart_on() && !b.ih_on());
  CHECK_EQ(b.arena.live_device_allocations(), 0);
  CHECK_EQ(b.clock_gating_messages(), 0);
  // A new start after the stop goes through the init access again.
  mark = b.mailbox.requests().size();
  CHECK(b.engines.start(b.config));
  CHECK(b.requests_since(mark) == (std::vector<uint32_t>{1, 2}));
}

// A host that does not answer: the start fails at the memory step before anything is written, with nothing on and nothing held.
void test_silent_host() {
  {
    GuestBoard b(Chip::Tonga, kVirtualFunction);
    b.mailbox.silent = true;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.gpu.clear_log();
    CHECK(!b.engines.start(b.config));
    CHECK(b.engines.stage() == EngineStage::Memory);
    CHECK(strcmp(b.engines.detail(), virt_status_name(VirtStatus::NoAnswer)) == 0);
    CHECK(!b.gart_on() && !b.ih_on());
    CHECK_EQ(b.arena.live_device_allocations(), 0);
    CHECK(b.gpu.writes_to(reg::kVmContext0Cntl).empty());
  }
  {
    // A host that does not acknowledge.
    GuestBoard b(Chip::Fiji, kVirtualFunction);
    b.mailbox.ack_stuck = true;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    CHECK(!b.engines.start(b.config));
    CHECK(b.engines.stage() == EngineStage::Memory);
    CHECK(strcmp(b.engines.detail(), virt_status_name(VirtStatus::NoAck)) == 0);
    CHECK_EQ(b.arena.live_device_allocations(), 0);
  }
  {
    // The guest reset is asked for but the host never reports it complete: the recovery fails and says so, the blocks stay down.
    GuestBoard b(Chip::Tonga, kVirtualFunction);
    CHECK(start(b));
    b.mailbox.no_flr_complete = true;
    CHECK(!b.engines.recover_graphics());
    CHECK(!b.engines.running());
    CHECK(b.engines.stage() == EngineStage::Memory);
    CHECK(!b.gart_on() && !b.ih_on());
  }
}

// The physical function of an SR-IOV Tonga and a passed-through Fiji run the native path: no mailbox traffic, native golden tables.
void test_not_virtual() {
  for (const uint32_t identifier : {kPhysicalFunction, 0u}) {
    GuestBoard b(identifier ? Chip::Tonga : Chip::Fiji, identifier);
    CHECK(!b.engines.virtual_function());
    CHECK(start(b));
    CHECK(b.mailbox.requests().empty());
    if (identifier) {
      CHECK(b.wrote(tables::gfx::kGoldenSettingsTongaA11[0]));
      CHECK(!b.gpu.writes_to(reg::kMcSeqSupPgm).empty());   // 8.4: the native path loads the MC firmware
    } else {
      CHECK(b.wrote(tables::gfx::kGoldenSettingsFijiA10[0]));
    }
    for (uint32_t engine = 0; engine < 2; ++engine) CHECK_EQ(b.gpu.peek(reg::kSdma0GfxRbWptrPollCntl + engine * 0x200) & 1, 0);
    b.engines.stop();
    CHECK(b.mailbox.requests().empty());
  }
}

#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
// J1 in a virtual function: the 3D device's jobs (AmdPolarisDeviceQueue) carry the SR-IOV metadata of 10.9. Each job writes, before
// CONTEXT_CONTROL, a zeroed vi_ce_ib_state through the CE (engine 2, destination 8, write-confirm) at the CE payload of the queue's
// context-save area, and before its draw-engine IB a vi_de_ib_state through the PFP (engine 1) at the DE payload whose GDS backup
// address is the CSA + 4096; the IB is preemptible (PRE_ENB). The chained-IB layouts (10 and 27 dwords) when the CE and PFP feature
// versions are both at least 46 (the board's firmware), the plain ones (4 and 17) with an older CE.
void test_graphics_jobs(Chip chip, bool old_ce) {
  GuestBoard b(chip, kVirtualFunction);
  if (old_ce) b.files.files[first_name(chip, Image::Ce)] = gfx_file(0x20, 0, 0);
  CHECK(start(b));
  if (!b.engines.running()) return;
  const bool chained = pm4_metadata_chained(b.engines.firmware().ce().feature_version, b.engines.firmware().pfp().feature_version);
  CHECK(chained == !old_ce);
  {
    AmdPolarisDeviceQueue queue(b.arena, b.engines);
    GdChip gd_chip;
    gd_chip.info = &chip_info(chip);
    gd_chip.gfx = b.config.gfx;
    gd_chip.raster = b.engines.constants().raster.first();
    AmdPolarisGraphicsDevice device(b.arena, gd_chip, queue);
    CHECK(device.initialize());
    Scene scene(device);
    CHECK(scene.ready());
    b.cp.clear_draws();
    for (uint32_t job = 0; job < 2; ++job) {
      const bool submitted = scene.submit();
      if (!submitted) printf("  submit: %s at line %u\n", gd_failure_name(device.failure()), device.last_submit_failure());
      CHECK(submitted);
    }
    CHECK(scene.cleared());
    CHECK_EQ(queue.jobs(), 2);
    CHECK_EQ(b.cp.unknown_packets(), 0);
    CHECK_EQ(b.cp.bad_addresses(), 0);
    CHECK_EQ(b.cp.draws().size(), 4);
    const std::vector<FakeAmdPolarisCp::MetadataWrite> meta = b.cp.metadata_writes();
    CHECK_EQ(meta.size(), 4);   // CE then DE, for each job
    const uint32_t ce_dwords = chained ? reg::vi_ce_ib_state_chained_ib::kDwords : reg::vi_ce_ib_state::kDwords;
    const uint32_t de_dwords = chained ? reg::vi_de_ib_state_chained_ib::kDwords : reg::vi_de_ib_state::kDwords;
    const uint32_t de_offset = (chained ? reg::vi_gfx_meta_data_chained_ib::kDePayload : reg::vi_gfx_meta_data::kDePayload) * 4;
    const uint32_t backup_lo = chained ? reg::vi_de_ib_state_chained_ib::kGdsBackupAddrlo : reg::vi_de_ib_state::kGdsBackupAddrlo;
    const uint32_t backup_hi = chained ? reg::vi_de_ib_state_chained_ib::kGdsBackupAddrhi : reg::vi_de_ib_state::kGdsBackupAddrhi;
    for (size_t i = 0; i + 1 < meta.size(); i += 2) {
      const FakeAmdPolarisCp::MetadataWrite& ce = meta[i];
      const FakeAmdPolarisCp::MetadataWrite& de = meta[i + 1];
      const uint64_t csa = ce.address;   // the CE payload is at offset 0
      CHECK_EQ(ce.engine, 2);
      CHECK_EQ(ce.confirm, 1);
      CHECK_EQ(ce.values.size(), ce_dwords);
      bool zero = true;
      for (const uint32_t v : ce.values) zero = zero && v == 0;
      CHECK(zero);
      CHECK_EQ(csa & 4095, 0);
      CHECK_EQ(de.engine, 1);
      CHECK_EQ(de.confirm, 1);
      CHECK_EQ(de.address, csa + de_offset);
      CHECK_EQ(de.values.size(), de_dwords);
      if (de.values.size() == de_dwords) {
        CHECK_EQ(de.values[backup_lo], static_cast<uint32_t>(csa + kPm4CsaGdsBackupOffset));
        CHECK_EQ(de.values[backup_hi], static_cast<uint32_t>((csa + kPm4CsaGdsBackupOffset) >> 32));
        uint32_t others = 0;
        for (uint32_t k = 0; k < de_dwords; ++k) others |= (k == backup_lo || k == backup_hi) ? 0 : de.values[k];
        CHECK_EQ(others, 0);
      }
      // The metadata landed in the context-save area.
      uint32_t stored = 0xFFFFFFFFu;
      CHECK(b.cp.read_dword(de.address + uint64_t{backup_lo} * 4, &stored));
      CHECK_EQ(stored, static_cast<uint32_t>(csa + kPm4CsaGdsBackupOffset));
    }
    if (meta.size() == 4) CHECK_EQ(meta[0].address, meta[2].address);   // one context-save area for the queue
    for (const FakeAmdPolarisCp::IbRecord& ib : b.cp.ib_log()) {
      CHECK(!ib.constant);
      CHECK_EQ((ib.control >> 21) & 1, 1);   // PRE_ENB
      CHECK_EQ((ib.control >> 24) & 0xF, 0);
    }
    CHECK_EQ(b.cp.ib_log().size(), 2);
  }
  b.engines.stop();
  CHECK_EQ(b.arena.live_device_allocations(), 0);
}
#endif

}  // namespace

int main() {
#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
  test_graphics_jobs(Chip::Tonga, false);
  test_graphics_jobs(Chip::Fiji, true);
#endif
  test_guest_bring_up(Chip::Tonga);
  test_guest_bring_up(Chip::Fiji);
  test_silent_host();
  test_not_virtual();
  if (g_failed) {
    printf("AmdPolarisVirtEnginesTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisVirtEnginesTest: all passed\n");
  return 0;
}
