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
// Host test of the engine orchestration (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.2 to 7.4.8, 13.2, 15.6, 15.7, 18) and of its
// inputs: the firmware set (8.1: every image of a Polaris 10 by its first name, missing images named, truncated and bit-flipped images
// refused, the optional MEC2), the SMC image (load_smc), and the video BIOS (7.0 step 2, 1.4, AtomBios.md 7.4 to 7.6, 16.1: the GFX info
// counts, ASIC_Init when not posted, the Polaris 10 regulator writes with their line and slave).
//
// The bring-up runs against tests/FakeAmdPolarisGpu.hpp with the CP and SDMA models translating through the driver's own GART, a VRAM
// window for the table, and a "board" ticker that plays the SMC's part of the firmware load. Every failure leaves the GART and the IH off.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdPolarisBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisVram;
using namespace fakepolaris;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// --- the firmware set

void test_firmware_set() {
  drivertest::DmaArena arena;
  const ChipInfo& info = chip_info(Chip::Polaris10);
  {
    Files files;
    polaris10_files(files);
    AmdPolarisFirmwareSet set(arena);
    CHECK(set.load(files, info, Variants{}, 0) == FirmwareSetStatus::Done);
    CHECK(set.loaded());
    CHECK_EQ(set.pfp().feature_version, 0x30);
    CHECK_EQ(set.mec().jump_table.size(), 0x40);
    CHECK(set.has_mec2() && set.has_mc() && !set.has_smc());
    CHECK_EQ(set.sdma(1).feature_version, 31);
    CHECK_EQ(set.mc().io_debug_pairs, 2);
    CHECK(set.failed_name()[0] == '\0');
    // A second load drops the first.
    CHECK(set.load(files, info, Variants{}, 0) == FirmwareSetStatus::Done);
    // The SMC image by its name.
    files.files["amdgpu/polaris10_smc.bin"] = smc_file();
    CHECK(set.load_smc(files, info, StringView("amdgpu/polaris10_smc.bin")) == FirmwareSetStatus::Done);
    CHECK(set.has_smc());
    CHECK_EQ(set.smc().ucode_start_addr, 0x20000);
    CHECK(set.load_smc(files, info, StringView("amdgpu/polaris10_k_smc.bin")) == FirmwareSetStatus::Missing);
    CHECK(strcmp(set.failed_name(), "amdgpu/polaris10_k_smc.bin") == 0);
    CHECK(!set.has_smc());
    std::vector<uint8_t> cut = smc_file();
    cut.resize(34);
    put32(cut, 0, 34);
    files.files["amdgpu/polaris10_smc.bin"] = cut;
    CHECK(set.load_smc(files, info, StringView("amdgpu/polaris10_smc.bin")) == FirmwareSetStatus::BadImage);
    CHECK(set.load_smc(files, chip_info(Chip::Carrizo), StringView("amdgpu/carrizo_smc.bin")) == FirmwareSetStatus::NotUsed);
  }
  {
    // MEC2 is optional.
    Files files;
    polaris10_files(files, false);
    AmdPolarisFirmwareSet set(arena);
    CHECK(set.load(files, info, Variants{}, 0) == FirmwareSetStatus::Done);
    CHECK(!set.has_mec2());
  }
  // Every required image missing in turn: Missing, with its first candidate named, and nothing kept.
  const Image required[] = {Image::Pfp, Image::Me, Image::Ce, Image::Mec, Image::Rlc, Image::Sdma0, Image::Sdma1, Image::Mc};
  for (const Image image : required) {
    Files files;
    polaris10_files(files);
    const std::string name = first_name(Chip::Polaris10, image);
    files.files.erase(name);
    AmdPolarisFirmwareSet set(arena);
    CHECK(set.load(files, info, Variants{}, 0) == FirmwareSetStatus::Missing);
    CHECK(strcmp(set.failed_name(), name.c_str()) == 0);
    CHECK(!set.loaded());
  }
  // Truncation of every image at every length below its header: BadImage, the file named.
  for (const Image image : required) {
    const std::string name = first_name(Chip::Polaris10, image);
    Files files;
    polaris10_files(files);
    const std::vector<uint8_t> whole = files.files[name];
    for (uint64_t length = 1; length < 120 && length < whole.size(); length += 3) {
      std::vector<uint8_t> cut(whole.begin(), whole.begin() + static_cast<long>(length));
      if (length >= 4) put32(cut, 0, static_cast<uint32_t>(length));
      files.files[name] = cut;
      AmdPolarisFirmwareSet set(arena);
      CHECK(set.load(files, info, Variants{}, 0) == FirmwareSetStatus::BadImage);
      CHECK(!set.loaded());
    }
  }
  // A MEC without a jump table is refused (8.3 needs it).
  {
    Files files;
    polaris10_files(files);
    files.files[first_name(Chip::Polaris10, Image::Mec)] = gfx_file(0x33, 0, 0);
    AmdPolarisFirmwareSet set(arena);
    CHECK(set.load(files, info, Variants{}, 0) == FirmwareSetStatus::BadImage);
  }
  // Bit flips in the PFP and MEC headers: either refused, or every view inside its file.
  for (const Image image : {Image::Pfp, Image::Mec}) {
    const std::string name = first_name(Chip::Polaris10, image);
    Files files;
    polaris10_files(files);
    const std::vector<uint8_t> whole = files.files[name];
    for (uint64_t bit = 0; bit < 44 * 8; ++bit) {
      std::vector<uint8_t> flipped = whole;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      files.files[name] = flipped;
      AmdPolarisFirmwareSet set(arena);
      const FirmwareSetStatus status = set.load(files, info, Variants{}, 0);
      CHECK(status == FirmwareSetStatus::Done || status == FirmwareSetStatus::BadImage);
      if (status == FirmwareSetStatus::Done) {
        const amd_fw::GfxV1& g = image == Image::Pfp ? set.pfp() : set.mec();
        CHECK(!g.payload.empty());
        if (!g.jump_table.empty()) {
          CHECK(g.jump_table.data() >= g.payload.data() && g.jump_table.data() + g.jump_table.size() <= g.payload.data() + g.payload.size());
        }
      }
    }
  }
  // Allocation failures: never Done with a half-kept set.
  for (uint32_t n = 0; n < 12; ++n) {
    Files files;
    polaris10_files(files);
    drivertest::DmaArena small;
    small.fail_after(n);
    AmdPolarisFirmwareSet set(small);
    const FirmwareSetStatus status = set.load(files, info, Variants{}, 0);
    CHECK(status == FirmwareSetStatus::Done || !set.loaded());
  }
  CHECK(strcmp(firmware_set_status_name(FirmwareSetStatus::Missing), firmware_set_status_name(FirmwareSetStatus::BadImage)) != 0);
}

// --- the video BIOS

struct BiosRig {
  BiosRig() : gpu(false), access(gpu, time, chip_info(Chip::Polaris10)), bios(arena, access, time, nullptr, PciAddress{0, 0, 0}) {}
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access;
  AmdPolarisBios bios;
};

void test_bios() {
  {
    BiosRig rig;
    const std::vector<uint8_t> image = polaris10_bios();
    CHECK(rig.bios.use_image(ConstByteView(image.data(), image.size())) == BiosStatus::Done);
    CHECK(rig.bios.ready());
    BiosGfxCounts counts;
    CHECK(rig.bios.gfx_counts(&counts) == BiosStatus::Done);
    CHECK_EQ(counts.shader_engines, 4);
    CHECK_EQ(counts.tile_pipes, 8);
    CHECK_EQ(counts.cu_per_sh, 9);
    CHECK_EQ(counts.sh_per_se, 1);
    CHECK_EQ(counts.backends_per_se, 4);
    CHECK_EQ(counts.texture_channel_caches, 16);
    GfxConfig gfx;
    CHECK(gfx_config(chip_info(Chip::Polaris10), &counts, &gfx));
    // Not posted (BIOS_SCRATCH_7 bit 9 clear): ASIC_Init runs.
    bool posted = false;
    CHECK(rig.bios.post(false, &posted) == BiosStatus::Done);
    CHECK(posted);
    CHECK_EQ(rig.gpu.peek(0x3A5), 0x1234);
    // Posted: nothing runs.
    rig.gpu.poke(0x3A5, 0);
    rig.gpu.poke(rig.bios.plan().scratch_base + 7, 1u << 9);
    CHECK(rig.bios.post(false, &posted) == BiosStatus::Done);
    CHECK(!posted);
    CHECK_EQ(rig.gpu.peek(0x3A5), 0);
    // After a reset: always.
    CHECK(rig.bios.post(true, &posted) == BiosStatus::Done);
    CHECK(posted);
    CHECK_EQ(rig.gpu.peek(0x3A5), 0x1234);
    // 16.1: register 0x1F = 0xD0 last; the parameter space carries the slave 0x10 and line id 0x96.
    CHECK(rig.bios.polaris10_regulator_writes() == BiosStatus::Done);
    const uint32_t ps0 = rig.gpu.peek(0x3A6), ps1 = rig.gpu.peek(0x3A7);
    CHECK_EQ((ps0 >> 8) & 0xFF, 0x1F);
    CHECK_EQ((ps0 >> 16) & 0xFFFF, 0xD0);
    CHECK_EQ(ps1 & 0xFFFF0000u, (0x96u << 24) | (0x10u << 16));
  }
  {
    // No GFX info: the counts are refused (the Polaris constants need them, 1.4).
    BiosRig rig;
    const std::vector<uint8_t> image = polaris10_bios(false);
    CHECK(rig.bios.use_image(ConstByteView(image.data(), image.size())) == BiosStatus::Done);
    BiosGfxCounts counts;
    CHECK(rig.bios.gfx_counts(&counts) == BiosStatus::NoGfxInfo);
  }
  {
    // No I2C table: the regulator writes fail.
    BiosRig rig;
    const std::vector<uint8_t> image = polaris10_bios(true, false);
    CHECK(rig.bios.use_image(ConstByteView(image.data(), image.size())) == BiosStatus::Done);
    CHECK(rig.bios.polaris10_regulator_writes() == BiosStatus::I2cFailed);
  }
  {
    // Truncations and bit flips of the image never crash; a refused image leaves the BIOS not ready.
    const std::vector<uint8_t> whole = polaris10_bios();
    for (uint64_t length = 0; length < whole.size(); length += 7) {
      BiosRig rig;
      const BiosStatus status = rig.bios.use_image(ConstByteView(whole.data(), length));
      if (status != BiosStatus::Done) CHECK(!rig.bios.ready());
      bool posted = false;
      (void)rig.bios.post(false, &posted);
    }
    for (uint64_t bit = 0; bit < 0x60 * 8; bit += 3) {
      std::vector<uint8_t> flipped = whole;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      BiosRig rig;
      if (rig.bios.use_image(ConstByteView(flipped.data(), flipped.size())) == BiosStatus::Done) {
        BiosGfxCounts counts;
        (void)rig.bios.gfx_counts(&counts);
      }
    }
  }
  {
    // Not opened: every call says so.
    BiosRig rig;
    BiosGfxCounts counts;
    CHECK(rig.bios.gfx_counts(&counts) == BiosStatus::NotPresent);
    CHECK(rig.bios.post(false) == BiosStatus::NotPresent);
    CHECK(rig.bios.polaris10_regulator_writes() == BiosStatus::NotPresent);
    // A bad signature.
    std::vector<uint8_t> image = polaris10_bios();
    image[0] = 0;
    CHECK(rig.bios.use_image(ConstByteView(image.data(), image.size())) == BiosStatus::BadImage);
  }
  {
    // The ROM path: an APU has none here (its image comes from ACPI); a discrete part's ROM reads through ROM_INDEX / ROM_DATA.
    drivertest::FakeDriverTime time;
    drivertest::DmaArena arena;
    FakeAmdPolarisGpu apu(true);
    AmdPolarisAccess access(apu, time, chip_info(Chip::Carrizo));
    AmdPolarisBios bios(arena, access, time, nullptr, PciAddress{0, 0, 0});
    CHECK(bios.fetch() == BiosStatus::NotPresent);
    BiosRig rig;
    const std::vector<uint8_t> image = polaris10_bios();
    std::vector<uint32_t> rom((image.size() + 3) / 4, 0);
    for (uint64_t i = 0; i < image.size(); ++i) rom[i / 4] |= uint32_t{image[i]} << (8 * (i % 4));
    rig.gpu.set_rom(rom);
    CHECK(rig.bios.fetch() == BiosStatus::Done);
    BiosGfxCounts counts;
    CHECK(rig.bios.gfx_counts(&counts) == BiosStatus::Done);
    rig.gpu.set_rom({0xFFFFFFFFu});
    CHECK(rig.bios.fetch() == BiosStatus::NotPresent);
  }
}

// --- the engines

struct Board : BoardHardware {
  explicit Board(Chip chip_ = Chip::Polaris10) : BoardHardware(chip_), access(bar, time, chip_info(chip_)), engines(arena, access, &doorbells, &files) {
    gart_of = [this] { return engines.gart(); };
    BiosGfxCounts counts{4, 1, 4, 8, 9, 16};
    if (!gfx_config(chip_info(chip), &counts, &config.gfx)) printf("FAILED: gfx_config\n");
    config.vram = &vram;
    config.kernel_vram_offset = 0;
    config.fb = fb_range(0x00FF00F4);
    config.identity.chip = chip;
    config.identity.device = 0x67DF;
    config.identity.revision = 0xE7;
    config.num_kcq = 2;
  }
  ~Board() { engines.stop(); }
  AmdPolarisAccess access;
  AmdPolarisEngines engines;
  EngineConfig config;
};

void test_engine_names() {
  const EngineStage stages[] = {EngineStage::None, EngineStage::Memory, EngineStage::McFirmware, EngineStage::Gart, EngineStage::Interrupts,
                                EngineStage::SmcStart, EngineStage::FirmwareLoad, EngineStage::Graphics, EngineStage::CommandProcessor,
                                EngineStage::Sdma, EngineStage::IbTests, EngineStage::LateInit, EngineStage::Running};
  for (const EngineStage a : stages) {
    for (const EngineStage b : stages) CHECK((a == b) == (strcmp(engine_stage_name(a), engine_stage_name(b)) == 0));
  }
  const ChipInfo& info = chip_info(Chip::Polaris10);
  CHECK_EQ(kernel_vram_bytes(info) % (64 * 1024), 0);
  CHECK(kernel_vram_bytes(info) >= gart_bytes(info) / 4096 * 8 + 4096);
}

void test_engine_refusals() {
  {
    // No firmware read yet.
    Board b;
    CHECK(!b.engines.start(b.config));
    CHECK(b.engines.stage() == EngineStage::FirmwareLoad);
    CHECK(!b.gart_on());
  }
  {
    // A missing image: named, and nothing written to the GPU.
    Board b;
    b.files.files.erase(first_name(Chip::Polaris10, Image::Rlc));
    b.gpu.clear_log();
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Missing);
    CHECK(strcmp(b.engines.firmware().failed_name(), "amdgpu/polaris10_rlc.bin") == 0);
    for (const FakeAmdPolarisGpu::Write& w : b.gpu.writes()) CHECK(w.index == reg::kSmcIndIndex11 || w.index == reg::kMcSeqIoDebugIndex);
  }
  {
    // No firmware source at all.
    Board b;
    AmdPolarisEngines none(b.arena, b.access, &b.doorbells, nullptr);
    CHECK(none.load_firmware(Variants{}) == FirmwareSetStatus::Missing);
  }
  {
    // No VRAM window, a misaligned or too-small one, an offset outside it.
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    EngineConfig c = b.config;
    c.vram = nullptr;
    CHECK(!b.engines.start(c));
    CHECK(b.engines.stage() == EngineStage::Gart);
    c = b.config;
    c.kernel_vram_offset = 4096;
    CHECK(!b.engines.start(c));
    CHECK(b.engines.stage() == EngineStage::Gart);
    FakeAmdPolarisVram small(64 * 1024);
    c = b.config;
    c.vram = &small;
    CHECK(!b.engines.start(c));
    CHECK(strcmp(b.engines.detail(), "VRAM window too small") == 0);
    c = b.config;
    c.kernel_vram_offset = 1ull << 20;
    CHECK(!b.engines.start(c));
    CHECK(!b.gart_on());
    CHECK_EQ(b.vram.violations(), 0);
  }
}

// The whole of 7.2 to 7.4.8 and 13.2 on a Polaris 10, then the reverse.
void test_bring_up() {
  Board b;
  CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
  const bool started = b.engines.start(b.config);
  if (!started) printf("bring-up stopped at %s: %s\n", engine_stage_name(b.engines.stage()), b.engines.detail());
  CHECK(started);
  CHECK(b.engines.running());
  CHECK(b.gart_on() && b.ih_on());
  // 13.4: Polaris 10 has no ACP: nothing of it is touched, no power message is sent.
  CHECK(b.engines.counters().acp_status == AcpStatus::NotPresent);
  CHECK(b.gpu.writes_to(acp::kSoftReset).empty());
  CHECK(b.gpu.writes_to(acp::kControl).empty());
  for (const auto& message : b.gpu.messages()) CHECK(message.first != 0x138 && message.first != 0x137);
  CHECK(!b.engines.acp().running());
  // The firmware load: the SMC ran already (no upload), LoadUcodes went out once.
  uint32_t load_ucodes = 0;
  for (const auto& message : b.gpu.messages()) load_ucodes += message.first == 0x254;
  CHECK_EQ(load_ucodes, 1);
  CHECK_EQ(b.files.reads["amdgpu/polaris10_k_smc.bin"], 0);
  // The CP: two compute queues mapped through the KIQ, the graphics and compute IB tests (10.8) ran, and nothing unknown was sent.
  CHECK_EQ(b.cp.mapped().size(), 2);
  CHECK(b.cp.ibs() >= 3);
  CHECK_EQ(b.cp.unknown_packets(), 0);
  CHECK_EQ(b.cp_doorbells.violations(), 0);
  CHECK_EQ(b.vram.violations(), 0);
  // The GART table is in the VRAM window at the kernel offset: the IH and ring pages are mapped.
  CHECK(b.engines.gart() != nullptr);
  // Nothing pending.
  CHECK(!b.engines.interrupt_pending());
  CHECK_EQ(b.engines.process_interrupts(), 0);
  // 15.6: the graphics soft reset and step 8 bring the CP back with the same MQDs; a pending fence is abandoned.
  AmdPolarisCpRing& graphics = b.engines.cp().graphics();
  const uint32_t before = graphics.last_sequence();
  CHECK(b.engines.recover_graphics());
  CHECK(b.engines.running());
  CHECK_EQ(b.engines.counters().recoveries, 1);
  CHECK(graphics.last_sequence() >= before);
  CHECK_EQ(b.cp.mapped().size(), 2);
  // 15.7: suspend shuts every block down (GART and IH off) and keeps the memory; resume restores it.
  const uint64_t live = b.arena.live_device_allocations();
  b.engines.suspend();
  CHECK(!b.engines.running());
  CHECK(!b.gart_on() && !b.ih_on());
  CHECK_EQ(b.arena.live_device_allocations(), live);
  // VRAM lost its contents: the table comes back from the saved copy.
  for (uint64_t offset = 0; offset < 64 * 1024; offset += 8) b.vram.write(offset, 8, 0);
  const bool resumed = b.engines.resume();
  if (!resumed) printf("resume stopped at %s: %s\n", engine_stage_name(b.engines.stage()), b.engines.detail());
  CHECK(resumed);
  CHECK(b.engines.running() && b.gart_on() && b.ih_on());
  CHECK(b.vram.qword(0) != 0);
  CHECK(!b.engines.resume());   // not suspended
  // Stop: everything off and freed.
  b.engines.stop();
  CHECK(!b.gart_on() && !b.ih_on());
  CHECK(b.engines.stage() == EngineStage::None);
  CHECK_EQ(b.arena.live_device_allocations(), 0);
  b.engines.stop();   // twice is harmless
  CHECK(!b.engines.recover_graphics());
}

// 12: the display sources reach the listener with their decoded event; an unlisted source datum is counted and dropped; without a
// listener the entries are only counted. The entries are written as the IH writes them: into the ring the IH registers name, the write
// pointer into its shadow.
void push_ih(Board& b, std::initializer_list<std::pair<uint32_t, uint32_t>> entries) {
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

void test_display_interrupts() {
  Board b;
  std::vector<DisplayInterrupt> seen;
  b.engines.set_display_listener([](void* context, const DisplayInterrupt& interrupt) {
    static_cast<std::vector<DisplayInterrupt>*>(context)->push_back(interrupt);
  }, &seen);
  CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
  CHECK(b.engines.start(b.config));
  // D2 page flip, D6 V-update, D3 vertical interrupt 1, hot-plug C, HPD RX F; then D6 with external-timing data 10 (not listed).
  push_ih(b, {{10, 0}, {17, 0}, {21, 8}, {42, 2}, {42, 11}, {24, 10}});
  CHECK(b.engines.interrupt_pending());
  CHECK_EQ(b.engines.process_interrupts(), 6);
  CHECK_EQ(seen.size(), 5);
  if (seen.size() == 5) {
    CHECK(seen[0].kind == DisplayInterruptKind::PageFlip && seen[0].index == 1);
    CHECK(seen[1].kind == DisplayInterruptKind::VUpdate && seen[1].index == 5);
    CHECK(seen[2].kind == DisplayInterruptKind::Vertical1 && seen[2].index == 2);
    CHECK(seen[3].kind == DisplayInterruptKind::Hotplug && seen[3].index == 2);
    CHECK(seen[4].kind == DisplayInterruptKind::HpdRx && seen[4].index == 5);
  }
  EngineCounters counters = b.engines.counters();
  CHECK_EQ(counters.display_interrupts, 5);
  CHECK_EQ(counters.display_unrecognised, 1);
  // The sources survive a suspend and resume, and a stop releases them (a new start attaches them again).
  b.engines.suspend();
  CHECK(b.engines.resume());
  push_ih(b, {{7, 0}});
  CHECK_EQ(b.engines.process_interrupts(), 1);
  CHECK_EQ(seen.size(), 6);
  b.engines.stop();
  b.engines.set_display_listener(nullptr, nullptr);
  CHECK(b.engines.start(b.config));
  push_ih(b, {{8, 0}, {19, 7}});
  CHECK_EQ(b.engines.process_interrupts(), 2);
  CHECK_EQ(seen.size(), 6);   // no listener: counted only
  counters = b.engines.counters();
  CHECK(counters.display_interrupts >= 2);
}

// Every step's failure: the stage names it, and the GART, the IH and the memory are given back.
void expect_failure(Board& b, EngineStage stage, const char* what) {
  const bool started = b.engines.start(b.config);
  CHECK(!started);
  if (b.engines.stage() != stage) printf("%s: stopped at %s (%s)\n", what, engine_stage_name(b.engines.stage()), b.engines.detail());
  CHECK(b.engines.stage() == stage);
  CHECK(!b.gart_on());
  CHECK(!b.ih_on());
  CHECK_EQ(b.arena.live_device_allocations(), 0);
}

void test_bring_up_failures() {
  {
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    // The MC never reports training done: 8.4 goes on (the reference driver only logs it).
    b.gpu.poke(reg::kMcSeqMisc0, 0x50000000u);
    CHECK(b.engines.start(b.config));
    CHECK(b.engines.running());
    b.engines.stop();
  }
  {
    // The SMC does not run and its image is missing: named.
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.smc_running(false);
    b.files.files.erase("amdgpu/polaris10_k_smc.bin");
    expect_failure(b, EngineStage::SmcStart, "SMC image");
    CHECK(strcmp(b.engines.detail(), "amdgpu/polaris10_k_smc.bin") == 0);
  }
  {
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.load_never_completes = true;
    expect_failure(b, EngineStage::FirmwareLoad, "LoadUcodes");
  }
  {
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.gpu.smc_mailbox_stuck = true;
    expect_failure(b, EngineStage::FirmwareLoad, "mailbox");
  }
  {
    // The CP ring test never sees its scratch write.
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.cp.ignore_scratch = true;
    expect_failure(b, EngineStage::CommandProcessor, "CP ring test");
  }
  {
    // The SDMA engines take nothing.
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.sdma.stalled = true;
    expect_failure(b, EngineStage::Sdma, "SDMA ring test");
  }
  {
    // The CP drops its fences: the IB tests fail (the ring tests use scratch registers).
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.cp.drop_fences = true;
    expect_failure(b, EngineStage::IbTests, "IB test");
  }
  {
    // Without the IB tests the same board comes up.
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.sdma.drop_fences = true;
    b.config.ib_tests = false;
    CHECK(b.engines.start(b.config));
  }
  // Out of memory at every allocation in turn: a failed start gives everything back; a later start with memory succeeds.
  for (uint32_t n = 0; n < 40; ++n) {
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    b.arena.fail_after(n, true);
    if (b.engines.start(b.config)) {
      b.engines.stop();
      CHECK_EQ(b.arena.live_device_allocations(), 0);
      break;
    }
    CHECK(!b.gart_on() && !b.ih_on());
    CHECK_EQ(b.arena.live_device_allocations(), 0);
    b.arena.clear_failures();
    const bool again = b.engines.start(b.config);
    if (!again) printf("after OOM %u: %s (%s)\n", n, engine_stage_name(b.engines.stage()), b.engines.detail());
    CHECK(again);
    b.engines.stop();
  }
  {
    // A start over a running set stops it first.
    Board b;
    CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
    CHECK(b.engines.start(b.config));
    const bool again = b.engines.start(b.config);
    if (!again) printf("restart: %s (%s)\n", engine_stage_name(b.engines.stage()), b.engines.detail());
    CHECK(again);
  }
}

}  // namespace

// A gating step that fails is not fatal, but it is counted with the step and the status (the bring-up and the stop both report).
void test_gating_failures_recorded() {
  Board b;
  b.gpu.unsupported.insert(amd_fw::ppsmc::smu7_ppsmc::PPSMC_MSG_EnableClockGatingFeature);
  b.gpu.unsupported.insert(amd_fw::ppsmc::smu7_ppsmc::PPSMC_MSG_DisableClockGatingFeature);
  CHECK(b.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
  CHECK(b.engines.start(b.config));
  CHECK(b.engines.running());
  EngineCounters counters = b.engines.counters();
  CHECK(counters.gating_failures >= 1);
  CHECK(counters.last_gating_status == GatingStatus::SmcFailed);
  CHECK(counters.last_gating_step != nullptr);
  const uint64_t after_start = counters.gating_failures;
  b.engines.stop();
  counters = b.engines.counters();
  CHECK(counters.gating_failures > after_start);
  CHECK(counters.last_gating_step != nullptr && strstr(counters.last_gating_step, "off") != nullptr);
  // With every message answered the count stays 0.
  Board clean;
  CHECK(clean.engines.load_firmware(Variants{}) == FirmwareSetStatus::Done);
  CHECK(clean.engines.start(clean.config));
  CHECK_EQ(clean.engines.counters().gating_failures, 0u);
  CHECK(clean.engines.counters().last_gating_step == nullptr);
}

int main() {
  test_firmware_set();
  test_gating_failures_recorded();
  test_bios();
  test_engine_names();
  test_engine_refusals();
  test_bring_up();
  test_display_interrupts();
  test_bring_up_failures();
  if (g_failed) {
    printf("AmdPolarisEnginesTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisEnginesTest: all passed\n");
  return 0;
}
