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

// Host test of the Navi 4x INFO answers (docs/Hardware/AMD/Navi4x.md section 17, 13.1, 10.3, 15.7; AmdgpuCore's amd_info_ioctl):
// the pure tables (IP blocks, codecs, queue buffers, memory types, the video BIOS facts with a gfx_info and umc_info table), an
// identification-only device (nothing valid, runtime resume refused), and the whole bring-up against the card model: blocks and
// rings, firmware versions through FW_VERSION, every sensor through SENSOR (metrics fields written into the SMU model, the deep-sleep
// rule, the performance-state clocks from the DPM tables and DriverReportedClocks), memory with the kernel's pinned buffers,
// DEV_INFO (topology, clocks, memory type), READ_MMR_REG, VBIOS, RAS, video caps, the VRAM-lost counter across suspend and resume,
// the answers after stop, and four threads querying while the device suspends and resumes.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xBoard.hpp"
#include "FakeAmdNavi4xEngines.hpp"
#include "FakeAmdNavi4xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInfo.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xBoard;
using hardware::amd_core::InfoBlock;
using hardware::amd_core::InfoFirmware;
using hardware::amd_core::InfoSensor;
namespace d = hardware::amd_core::uapi::drm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kOut = 0x10000;
constexpr uint32_t kTimerRefclk = 10000;   // 100 MHz in 10 kHz units

struct File final : hardware::amd_core::IAmdInfoFile {
  std::vector<uint8_t> user = std::vector<uint8_t>(4096, 0);
  bool copy_to_user(uint64_t address, ConstByteView bytes) override {
    if (address < kOut || address - kOut + bytes.size() > user.size()) return false;
    memcpy(user.data() + (address - kOut), bytes.data(), bytes.size());
    return true;
  }
  hardware::amd_core::AmdInfoGpuvmFault gpuvm_fault() override { return {}; }
  bool in_partition() override { return false; }
  int partition_instances(hardware::amd_core::InfoPartitionBlock, uint32_t*) override { return -22; }
  uint32_t u32(uint32_t at) const { uint32_t v; memcpy(&v, user.data() + at, 4); return v; }
  uint64_t u64(uint32_t at) const { uint64_t v; memcpy(&v, user.data() + at, 8); return v; }
};

// drm_amdgpu_info: return pointer, size, query, then the query's words.
int ask(hardware::amd_core::IAmdInfoDevice& device, File& file, uint32_t query, uint32_t size, std::initializer_list<uint32_t> words = {}) {
  uint8_t args[32] = {};
  const uint64_t out = kOut;
  memcpy(args, &out, 8);
  memcpy(args + 8, &size, 4);
  memcpy(args + 12, &query, 4);
  uint32_t at = 16;
  for (uint32_t w : words) {
    memcpy(args + at, &w, 4);
    at += 4;
  }
  std::fill(file.user.begin(), file.user.end(), 0);
  return hardware::amd_core::amd_info_ioctl(ConstByteView(args, sizeof(args)), device, file);
}

int sensor(hardware::amd_core::IAmdInfoDevice& device, File& file, uint32_t type, uint32_t* value) {
  const int r = ask(device, file, d::kAmdgpuInfoSensor, 4, {type});
  *value = file.u32(0);
  return r;
}

// The Navi 4x VBIOS of the other tests plus gfx_info 3.0 (the timer reference) and umc_info 4.0 (GDDR6, 16 channels of 16 bits).
std::vector<uint8_t> vbios_with_memory() {
  using namespace amdatomtest;
  namespace atom = hardware::amd_atom;
  ImageBuilder b;
  b.bytes()[ImageBuilder::kRomHeader + 2] = 2;
  b.data(atom::data::kFirmwareInfo, drivertest::navi4x_firmware_info(drivertest::kNavi4xScratchBase), 3, 1);
  std::vector<uint8_t> gfx(136 - 4, 0);
  for (uint32_t i = 0; i < 4; ++i) gfx[0x28 - 4 + i] = uint8_t(kTimerRefclk >> (8 * i));
  b.data(atom::data::kgfx_info, gfx, 3, 0);
  std::vector<uint8_t> umc(84 - 4, 0);
  umc[0x1A - 4] = 0x70;   // GDDR6
  umc[0x40 - 4] = 16;     // channels
  umc[0x41 - 4] = 4;      // 1 << 4 = 16 bits each
  b.data(atom::data::kumc_info, umc, 4, 0);
  return b.build();
}

void test_tables() {
  // 13.1.
  const auto dec = video_decode_codecs(), enc = video_encode_codecs();
  CHECK(dec.size() == 5 && enc.size() == 3);
  CHECK(dec[0].type == d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc && dec[0].max_width == 4096 && dec[0].max_level == 52);
  CHECK(dec[1].type == d::kAmdgpuInfoVideoCapsCodecIdxHevc && dec[1].max_width == 8192 && dec[1].max_height == 4352 && dec[1].max_level == 186);
  CHECK(dec[1].max_pixels_per_frame == 8192u * 4352u);
  CHECK(dec[4].type == d::kAmdgpuInfoVideoCapsCodecIdxJpeg && dec[4].max_width == 16384 && dec[4].max_height == 16384);
  CHECK(enc[2].type == d::kAmdgpuInfoVideoCapsCodecIdxAv1 && enc[2].max_level == 0);
  // 10.3.
  const auto s = gfx_shadow_info();
  CHECK(s.shadow_size == 73728 && s.shadow_alignment == 256 && s.csa_size == 484 && s.csa_alignment == 256 && s.eop_size == 2048 &&
        s.eop_alignment == 256);
  CHECK(sdma_csa_info().size == 32 && sdma_csa_info().alignment == 4);
  // 9.2 memory kinds.
  using K = hardware::amd_atom::AtomMemoryKind;
  CHECK(info_vram_type(K::Gddr6) == d::kAmdgpuVramTypeGddr6 && info_vram_type(K::Hbm3) == d::kAmdgpuVramTypeHbm);
  CHECK(info_vram_type(K::Hbm3e) == d::kAmdgpuVramTypeHbm3e && info_vram_type(K::Unknown) == d::kAmdgpuVramTypeUnknown);
  CHECK(info_vram_type(K::Lpddr5) == d::kAmdgpuVramTypeLpddr5 && info_vram_type(K::Ddr3) == d::kAmdgpuVramTypeDdr3);
  // Blocks.
  const IpVersion gc{12, 0, 1}, sdma{7, 0, 1}, vcn{5, 0, 0}, none{};
  auto b = info_block(gc, sdma, 2, vcn, 1, true, InfoBlock::kGfx);
  CHECK(b.present && b.valid && b.major == 12 && b.minor == 0 && b.discovery == 0x0C0001 && b.instances == 1);
  b = info_block(gc, sdma, 2, vcn, 1, false, InfoBlock::kSdma);
  CHECK(b.present && !b.valid && b.major == 7 && b.discovery == 0x070001 && b.instances == 2);
  b = info_block(gc, sdma, 2, vcn, 1, true, InfoBlock::kJpeg);
  CHECK(b.present && !b.valid && b.major == 5 && b.instances == 1 && b.rings_per_instance == 1);
  b = info_block(gc, sdma, 2, none, 0, true, InfoBlock::kVcn);
  CHECK(!b.present && !b.valid && b.instances == 0);
  for (InfoBlock w : {InfoBlock::kUvd, InfoBlock::kVce, InfoBlock::kVpe}) CHECK(!info_block(gc, sdma, 2, vcn, 1, true, w).present);

  // The video BIOS facts.
  std::vector<uint8_t> image = vbios_with_memory();
  hardware::amd_atom::AmdAtomImage atom;
  CHECK(atom.open(ConstByteView(image.data(), image.size())) == hardware::amd_atom::AtomError::None);
  VbiosInfoFacts f = read_vbios_info_facts(atom, 0x3);
  CHECK(f.xclk_10khz == kTimerRefclk && f.boot_sclk_10khz == 250000 && f.boot_mclk_10khz == 125000);
  CHECK(f.vram_type == d::kAmdgpuVramTypeGddr6 && f.vram_bit_width == 256);
  // The image without those tables: only the boot clocks.
  std::vector<uint8_t> plain = drivertest::make_navi4x_vbios();
  hardware::amd_atom::AmdAtomImage atom2;
  CHECK(atom2.open(ConstByteView(plain.data(), plain.size())) == hardware::amd_atom::AtomError::None);
  f = read_vbios_info_facts(atom2, 0);
  CHECK(f.xclk_10khz == 0 && f.vram_type == 0 && f.vram_bit_width == 0 && f.boot_sclk_10khz == 250000);
}

void test_identification_only() {
  FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
  board.put_discovery(drivertest::make_navi4x_discovery());
  drivertest::DmaArena arena(64ull << 20);
  hardware::driver::DriverBindContext context = board.context(arena);
  AmdNavi4xDevice device(context);
  CHECK(device.start() && device.engines() == nullptr);
  auto& info = device.info();
  File file;
  CHECK(!info.accel_working() && info.runtime_resume() == info_errno::kEnodev);
  CHECK(ask(info, file, d::kAmdgpuInfoAccelWorking, 4) == 0 && file.u32(0) == 0);
  CHECK(info.block(InfoBlock::kGfx).present && !info.block(InfoBlock::kGfx).valid);
  CHECK(info.user_rings(d::kAmdgpuHwIpGfx) == 0 && info.firmware(InfoFirmware::kMe, 0).version == 0);
  uint32_t v = 0;
  CHECK(info.read_sensor(InfoSensor::kGpuTemp, &v) == hardware::amd_core::info_err::kEnoent && !info.dpm_enabled());
  CHECK(!info.ras_features().has_value() && info.vbios().empty() && !info.vbios_atom().has_value());
  const auto m = info.memory();
  CHECK(m.real_vram == device.facts().vram_bytes && m.vram_pinned == 0 && m.gtt_size == 0);
  hardware::amd_core::AmdInfoDeviceState state;
  info.device_state(state);
  CHECK(state.family == d::kAmdgpuFamilyGc1200 && state.device_id == 0x7550 && !state.dpm_enabled && state.cu_active_number == 0);
  uint32_t reg = 0;
  CHECK(!info.mmr().read(0, 0, 0, &reg));   // no engines: nothing readable
}

struct Card {
  FakeNavi4xBoard board{0x7550, 0xC0, 64ull << 20};
  drivertest::FakeNavi4xFirmwareSource firmware;
  drivertest::DmaArena arena{192ull << 20};
};

void test_running() {
  Card card;
  FakeNavi4xBoard& board = card.board;
  board.put_discovery(drivertest::make_navi4x_discovery());
  board.put_vram(0, vbios_with_memory());
  board.gpu.regs.poke((drivertest::kNavi4xScratchBase + 4) * 4, 0x3);   // BIOS_SCRATCH_4: memory vendor 3
  drivertest::arm_navi4x_bringup(board.gpu);
  drivertest::put_navi4x_firmware(card.firmware);
  const uint64_t heap = card.arena.live_heap_allocations();
  {
    hardware::driver::DriverBindContext context = board.context(card.arena);
    context.services.firmware = &card.firmware;
    AmdNavi4xDevice device(context);
    drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(board.aperture);
    // DriverReportedClocks: base 2400 MHz, game 2600 MHz (both below the GFXCLK table's 2970 top level).
    const uint32_t base = 0x540 + drivertest::navi4x_pptable_offset("SkuTable.DriverReportedClocks.BaseClockAc");
    const uint32_t game = 0x540 + drivertest::navi4x_pptable_offset("SkuTable.DriverReportedClocks.GameClockAc");
    CHECK(base == 0x540 + hardware::amd_navi4x::smu14::kPptableBaseClockAcOffset &&
          game == 0x540 + hardware::amd_navi4x::smu14::kPptableGameClockAcOffset);   // the generated offsets agree with FirmwarePspSmu's
    machine.smu->combo[base] = uint8_t(2400), machine.smu->combo[base + 1] = uint8_t(2400 >> 8);
    machine.smu->combo[game] = uint8_t(2600), machine.smu->combo[game + 1] = uint8_t(2600 >> 8);
    CHECK(device.start());
    if (device.error() != StartError::kNone) printf("  bring-up: %s\n", device.status());
    AmdNavi4xEngines* e = device.engines();
    CHECK(e && e->running());
    if (!e) return;
    auto& info = device.info();
    File file;
    CHECK(info.accel_working() && info.runtime_resume() == 0 && info.dpm_enabled());
    CHECK(ask(info, file, d::kAmdgpuInfoAccelWorking, 4) == 0 && file.u32(0) == 1);

    // Blocks and rings.
    CHECK(info.block(InfoBlock::kGfx).valid && info.block(InfoBlock::kSdma).valid && info.block(InfoBlock::kSdma).instances == 2);
    CHECK(info.user_rings(d::kAmdgpuHwIpGfx) == 1 && info.user_rings(d::kAmdgpuHwIpCompute) == 4 && info.user_rings(d::kAmdgpuHwIpDma) == 2);
    CHECK(info.user_rings(d::kAmdgpuHwIpVcnDec) == 0 && info.userq_slots(d::kAmdgpuHwIpGfx) == 0);

    // FW_VERSION through the ioctl.
    const auto& v = e->firmware_versions();
    CHECK(v.pfp != 0 && v.me != 0 && v.mec != 0);
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwGfxPfp, 0, 0}) == 0 && file.u32(0) == v.pfp &&
          file.u32(4) == v.pfp_feature);
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwGfxMec, 0, 0}) == 0 && file.u32(0) == v.mec);
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwGfxMec, 0, 1}) == 0 && file.u32(0) == 0);
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSdma, 0, 1}) == 0 && file.u32(0) == v.sdma);
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSdma, 0, 2}) == -22);   // two engines
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwImu, 0, 0}) == 0 && file.u32(0) == v.imu && file.u32(4) == 0);
    const uint32_t mes = e->mes() ? e->mes()->version_word(0) : 0;
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwMes, 0, 0}) == 0 && file.u32(0) == (mes & 0xFFF) &&
          file.u32(4) == (mes >> 24));
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSmc, 0, 0}) == 0 && file.u32(0) == e->smu()->firmware_version());
    const PspVersions& p = e->psp()->versions();
    CHECK(ask(info, file, d::kAmdgpuInfoFwVersion, 8, {d::kAmdgpuInfoFwSos, 0, 0}) == 0 && file.u32(0) == p.sos && file.u32(4) == p.sos_feature);
    CHECK(info.firmware(InfoFirmware::kCe, 0).version == 0 && info.firmware(InfoFirmware::kVcn, 0).version == 0);

    // SENSOR: the metrics fields as the PMFW writes them.
    drivertest::FakeNavi4xSmu& smu = *machine.smu;
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.AverageGfxActivity", 3));
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.AverageGfxclkFrequencyPreDs", 2500));
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.AverageGfxclkFrequencyPostDs", 120));
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.CurrClock[2]", 1258));
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.AverageSocketPower", 220));
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.AvgVoltage[0]", 912));
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.AvgTemperature[0]", 58));
    board.gpu.time.advance(2000);
    uint32_t value = 0;
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorGfxSclk, &value) == 0 && value == 120);   // deep sleep: the post-DS clock, MHz
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorGfxMclk, &value) == 0 && value == 1258);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorGpuTemp, &value) == 0 && value == 58000);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorGpuLoad, &value) == 0 && value == 3);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorGpuAvgPower, &value) == 0 && value == 220);   // watts
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorVddgfx, &value) == 0 && value == 912);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorStablePstateGfxSclk, &value) == 0 && value == 2400);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorPeakPstateGfxSclk, &value) == 0 && value == 2600);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorStablePstateGfxMclk, &value) == 0 && value == 1258);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorPeakPstateGfxMclk, &value) == 0 && value == 1258);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorGpuInputPower, &value) == -22);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorVddnb, &value) == -22);
    // Busy: the pre-deep-sleep clock.
    CHECK(drivertest::navi4x_set_metric(smu, "SmuMetrics.AverageGfxActivity", 6));
    board.gpu.time.advance(2000);
    CHECK(sensor(info, file, d::kAmdgpuInfoSensorGfxSclk, &value) == 0 && value == 2500);
    CHECK(info.read_sensor(InfoSensor::kGfxSclk, &value) == 0 && value == 250000);   // 10 kHz at the interface

    // Memory: the reservation, the GART table and the kernel's buffers are pinned.
    const auto m = info.memory();
    const MemoryPlan& plan = e->memory().plan();
    CHECK(m.real_vram == plan.vram.bytes && m.visible_vram == plan.visible_bytes && m.gtt_size == 512ull << 20);
    CHECK(m.vram_pinned >= plan.gart_table_bytes && m.visible_pinned <= m.vram_pinned && m.vram_usage == m.vram_pinned);
    CHECK(m.gart_pinned > 0 && m.gart_pinned % 4096 == 0 && m.gtt_usage == m.gart_pinned);
    CHECK(ask(info, file, d::kAmdgpuInfoVramLostCounter, 4) == 0 && file.u32(0) == 0);

    // DEV_INFO.
    hardware::amd_core::AmdInfoDeviceState state;
    info.device_state(state);
    CHECK(state.xclk_10khz == kTimerRefclk && state.dpm_enabled && state.vram_type == d::kAmdgpuVramTypeGddr6 && state.vram_bit_width == 256);
    CHECK(state.dpm_sclk_min == 500 * 100 && state.dpm_sclk_max == 2970 * 100 && state.dpm_mclk_min == 96 * 100 && state.dpm_mclk_max == 1258 * 100);
    CHECK(state.default_sclk == 250000 && state.default_mclk == 125000);
    CHECK(state.cu_active_number == e->topology().cu_count && state.backend_enable_mask == e->topology().rb_mask && state.cu_active_number > 0);
    CHECK(ask(info, file, d::kAmdgpuInfoDevInfo, d::drm_amdgpu_info_device::kSize) == 0);
    CHECK(file.u32(d::drm_amdgpu_info_device::vram_type.offset) == d::kAmdgpuVramTypeGddr6 &&
          file.u32(d::drm_amdgpu_info_device::vram_bit_width.offset) == 256 && file.u32(d::drm_amdgpu_info_device::family.offset) == 0x98);
    CHECK(!info.gfx_shadow(true).has_value() && info.gfx_shadow(false).has_value());

    // READ_MMR_REG through the 15.6 list: GRBM_STATUS reads what the model holds; a register off the list is refused.
    const uint32_t status = board.gpu.word(reg::kGrbmStatus);
    board.gpu.regs.poke(board.gpu.at(reg::kGrbmStatus), 0x12345678);
    uint32_t r = 0;
    CHECK(info.mmr().read(0xFFFFFFFFu, 0xFFFFFFFFu, status, &r) && r == 0x12345678);
    CHECK(!info.mmr().read(0xFFFFFFFFu, 0xFFFFFFFFu, board.gpu.word(reg::kRlcSafeMode), &r));

    // VBIOS, RAS, video caps, timestamp.
    CHECK(info.vbios().size() == device.vbios()->bytes().size() && info.vbios_atom().has_value());
    CHECK(info.vbios_atom().value().version == 0x00010203);
    const Optional<uint64_t> ras = info.ras_features();
    CHECK(ras.has_value() == (e->umc() != nullptr));
    if (ras.has_value()) CHECK((ras.value() & 0xFFFFFFFFu) == d::kAmdgpuInfoRasEnabledUmc && (ras.value() >> 32) == d::kAmdgpuInfoRasEnabledUmc);
    CHECK(info.video_codecs(false).has_value() && info.video_codecs(false).value().size() == 5 && info.video_codecs(true).value().size() == 3);
    CHECK(ask(info, file, d::kAmdgpuInfoTimestamp, 8) == 0);

    // 15.5: a resume counts as lost video memory; while suspended the hardware queries are refused.
    CHECK(device.suspend());
    CHECK(!info.accel_working() && info.runtime_resume() == info_errno::kEbusy && !info.dpm_enabled());
    CHECK(ask(info, file, d::kAmdgpuInfoTimestamp, 8) == info_errno::kEbusy);
    machine.restart_mes();
    CHECK(device.resume() && info.accel_working());
    CHECK(ask(info, file, d::kAmdgpuInfoVramLostCounter, 4) == 0 && file.u32(0) == 1);

    // Four threads ask while the device sleeps and wakes.
    std::atomic<bool> done{false};
    std::atomic<uint64_t> answers{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&] {
        File f;
        while (!done.load()) {
          uint32_t value2 = 0;
          (void)sensor(info, f, d::kAmdgpuInfoSensorGpuTemp, &value2);
          (void)info.memory();
          hardware::amd_core::AmdInfoDeviceState s;
          info.device_state(s);
          answers.fetch_add(1);
        }
      });
    }
    for (int round = 0; round < 3; ++round) {
      CHECK(device.suspend());
      machine.restart_mes();
      CHECK(device.resume());
    }
    done.store(true);
    for (auto& t : threads) t.join();
    CHECK(answers.load() > 0 && machine.all_errors().empty());
    CHECK(ask(info, file, d::kAmdgpuInfoVramLostCounter, 4) == 0 && file.u32(0) == 4);

    device.stop();
    CHECK(!info.accel_working() && info.runtime_resume() == info_errno::kEnodev && info.memory().vram_pinned == 0);
    CHECK(info.firmware(InfoFirmware::kPfp, 0).version == 0);
  }
  CHECK(card.arena.live_heap_allocations() == heap);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_tables();
  test_identification_only();
  test_running();
  if (g_failed) {
    printf("AmdNavi4xInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xInfoTest: all passed\n");
  return 0;
}
