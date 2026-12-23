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

// The GMU firmware start of the Adreno GMU unit (AdrenoGmu/AdrenoGmuBoot, docs/Hardware/Qualcomm/AdrenoGmu.md section 7.4) against the GMU
// firmware model (tests/FakeAdrenoGmuFirmware.hpp): the register sequence of each generation in order, the old-firmware handshake, the A8xx
// versions from the image metadata, and a failure at every step with what it leaves behind.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuMemory.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::RegisterModel;
using Write = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
constexpr uint64_t kGmuOffset = 0x1a000 * 4;
const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }
void put32(Bytes& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void block(Bytes& out, uint32_t address, uint32_t bytes, uint32_t type, uint32_t value, uint8_t fill = 0x10) {
  put32(out, address);
  put32(out, bytes);
  put32(out, type);
  put32(out, value);
  for (uint32_t i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(fill + i));
}

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  drivertest::FakeDriverTime time;
  AdrenoGmuRegisterMap map;
  const ChipInfo& info;
  PowerControl power;
  FakeAdrenoGmuFirmware firmware;
  drivertest::FakeAdrenoGmuMemory memory;
  AdrenoGmuBuffers buffers;
  AdrenoGmuRpmh rpmh;
  AdrenoGmuOob oob;
  Bytes file;
  AdrenoGmuImage image;
  GmuStartInput input;

  World(uint32_t id, bool with_cx = true)
      : info(chip(id)), power(chip(id).power),
        firmware(gmu, kGmuOffset, power == PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy : FakeAdrenoGmuFirmware::Scheme::V2) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, with_cx ? &cx : nullptr};
    if (map.bind(info, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    if (buffers.allocate(info, power, memory) != AdrenoGmuBuffers::Status::Ok) printf("buffers failed\n");
    oob.bind(map, time, power);
    if (power == PowerControl::LegacyGmu) {
      for (uint32_t i = 0; i < 16; ++i) put32(file, 0xc0de0000u + i);
      if (image.parse_raw(ConstByteView(file.data(), file.size())) != GmuImageStatus::Ok) printf("parse failed\n");
    } else {
      block(file, 0, 0, AdrenoGmuImage::kCoreVersion, 0x30020001);
      block(file, 0, 0x10, 0, 0);
      block(file, dtcm_gmu_address(info) + 0x100, 0x8, 0, 0);
      if (image.parse_blocks(ConstByteView(file.data(), file.size()), buffers.layout()) != GmuImageStatus::Ok) printf("parse failed\n");
    }
    gmu.poke(g(reg::gmu::kGmuCoreFwVersion), 0x30020001);
    input.chip = &info;
    input.power = power;
    input.idle = default_idle_level(info);
    input.image = &image;
    input.buffers = &buffers;
    input.top_gx_vote = 0x00c00305;
  }
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
  static uint64_t p(uint32_t r) { return uint64_t{r} * 4; }
  GmuStartReport start() { return start_gmu_firmware(map, rpmh, oob, time, input); }
};

void test_constants() {
  CHECK(ahb_fence_range(chip(0x06050002)) == 0x80a008a0 && ahb_fence_range(chip(0x43050a01)) == 0x80c808a0);
  CHECK(ahb_fence_range(chip(0x44050001)) == 0x80c808c0 && ahb_fence_range(chip(0x06010200)) == 0x80a008a0);
  CHECK(log_buffer_word(0x60005000, 16 * 1024) == 0x60005003);
}

void test_a740() {
  using namespace reg::gmu;
  World w(0x43050a01);
  const GmuStartReport r = w.start();
  CHECK(r.ok() && r.handshake.mask == 0x1ff && r.handshake.value == 0x100 && r.core_version == 0x30020001 && w.rpmh.firmware_started());
  const IAdrenoGmuMemory::Mapping& hfi = w.buffers.buffer(AdrenoGmuBuffers::kHfi);
  const IAdrenoGmuMemory::Mapping& log = w.buffers.buffer(AdrenoGmuBuffers::kLog);
  CHECK(w.gmu.wrote_in_order({{w.g(kGpuGmuCxGmuCxFalnextIntfA6xx), 1}, {w.g(kGpuGmuCxGmuCxFalIntfA6xx), 1},
                              {w.g(kGmuCm3ItcmStart), 0x13121110}, {w.g(kGmuCm3ItcmStart + 3), 0x1f1e1d1c},
                              {w.g(kGmuCm3DtcmStart + 0x40), 0x13121110}, {w.g(kGmuCm3DtcmStart + 0x41), 0x17161514},
                              {w.g(kGmuCm3FwInitResult), 0}, {w.g(kGmuCm3BootConfig), 2},
                              {w.g(kGmuHfiQtblAddr), hfi.gmu_address}, {w.g(kGmuHfiQtblInfo), 1},
                              {w.g(kGmuAhbFenceRange0), 0x80c808a0}, {w.g(kGmuCm3Cfg), 0x4052},
                              {w.g(kGmuGeneral10A7xx), gmu_chip_id(w.info)}, {w.g(kGmuGeneral8A7xx), log_buffer_word(log.gmu_address, log.bytes)},
                              {w.g(kGmuSysBusConfig), 1}, {w.g(kGmuIcacheConfig), 1}, {w.g(kGmuDcacheConfig), 1},
                              {w.g(kGmuCm3Sysreset), 1}, {w.g(kGmuGeneral9A7xx), 0}, {w.g(kGmuCm3Sysreset), 0},
                              {w.g(kGmuHfiCtrlInit), 1}}));
  CHECK(w.cx.wrote_exactly({{reg::cx_misc::kCxMiscTcmRetCntl * 4, 1}}));
  // The GBIF list of the chip, in order, and nothing after it on A7xx (no A8xx or A722 additions, no A6xx GBIF_HALT write).
  std::vector<Write> gbif;
  for (const tables::RegisterValue& e : w.info.gbif->entries) gbif.push_back({World::p(e.offset), e.value});
  CHECK(w.gpu.wrote_exactly(gbif));
  // A7xx skips the A6xx power-collapse registers.
  CHECK(w.gmu.writes_to(w.g(kGmuPwrColInterFrameCtrl)).empty() && w.firmware.boots_seen == 1 && w.firmware.violations.empty());
  CHECK(w.map.bad_accesses() == 0);
}

void test_a630_legacy() {
  using namespace reg::gmu;
  World w(0x06030001);
  w.gmu.poke(w.g(kGmuSptpracPwrClkStatusA6xx), 0x28);
  const GmuStartReport r = w.start();
  CHECK(r.ok() && r.boot_slumber_held && r.sptprac_enabled);
  CHECK(w.gmu.wrote_in_order({{w.g(kGmuGeneral7), 1}, {w.g(kGmuCm3ItcmStart), 0xc0de0000}, {w.g(kGmuCm3ItcmStart + 15), 0xc0de000f},
                              {w.g(kGmuAhbFenceRange0), 0x80a008a0}, {w.g(kGmuHfiSfrAddr), 0x06030100},
                              {w.g(kGpuGmuCxGmuPwrColCpMsg), log_buffer_word(w.buffers.buffer(AdrenoGmuBuffers::kLog).gmu_address, 16 * 1024)},
                              {w.g(kGmuPwrColInterFrameCtrl), 0x9c40400}, {w.g(kGmuRpmhCtrl), 0xf11},
                              {w.g(kGmuCm3Sysreset), 1}, {w.g(kGpuGmuCxGmuPwrColCpResp), 0}, {w.g(kGmuCm3Sysreset), 0},
                              {w.g(kGmuBootSlumberOption), 0}, {w.g(kGmuGxVoteIdx), 0x05}, {w.g(kGmuMxVoteIdx), 0x03},
                              {w.g(kGmuHost2gmuIntrSet), 1u << 22}, {w.g(kGmuGxSptpracPowerControl), 0x778000}, {w.g(kGmuHfiCtrlInit), 1}}));
  // No FAL10 veto on the A630 family; no GBIF on the A630 (no GBIF_HALT write either).
  CHECK(w.gmu.writes_to(w.g(kGpuGmuCxGmuCxFalIntfA6xx)).empty() && w.gpu.writes_to(World::p(reg::gpu::kGbifHalt)).empty());
  CHECK(w.firmware.held_requests.count(22) == 1);
  // The firmware older than 0x20010004 answers 0xbabeface.
  World old(0x06030001);
  old.gmu.poke(old.g(kGmuSptpracPwrClkStatusA6xx), 0x28);
  old.gmu.poke(old.g(kGmuCoreFwVersion), 0x20010004);
  old.firmware.handshake = 0xbabeface;
  const GmuStartReport o = old.start();
  CHECK(o.ok() && o.handshake.mask == 0xffffffff && o.handshake.value == 0xbabeface);
}

void test_a6xx_gmu() {
  using namespace reg::gmu;
  World w(0x06050002);   // A650: HFI v2, FAL10 veto, GENERAL_7, GBIF_HALT = 0 after the list, no SPTPRAC from the host
  CHECK(w.start().ok());
  CHECK(w.gmu.writes_to(w.g(kGpuGmuCxGmuCxFalIntfA6xx)).size() == 1 && w.gmu.peek(w.g(kGmuGeneral7)) == 1);
  CHECK(w.gpu.writes().back().offset == World::p(reg::gpu::kGbifHalt) && w.gpu.writes().back().value == 0);
  CHECK(w.gmu.writes_to(w.g(kGmuGxSptpracPowerControl)).empty());
  World a722(0x43020100);   // A722: bits 31:29 of GBIF_CX_CONFIG = 2 after the list
  a722.gpu.poke(World::p(reg::gpu::kGbifCxConfig), 0xe0000001);
  CHECK(a722.start().ok());
  CHECK(a722.gpu.peek(World::p(reg::gpu::kGbifCxConfig)) >> 29 == 2);
}

void test_a8xx() {
  using namespace reg::gmu;
  World w(0x44050001);
  // An image whose capability data says the versions come from the metadata: CORE_FW_VERSION is not read.
  w.file.clear();
  block(w.file, 0, 0, AdrenoGmuImage::kCoreVersion, 0x40010002);
  block(w.file, 0, 0x10, 0, 0);
  block(w.file, 0x10004200, 4, AdrenoGmuImage::kCommonCaps, 0, 0x01);
  CHECK(w.image.parse_blocks(ConstByteView(w.file.data(), w.file.size()), w.buffers.layout()) == GmuImageStatus::Ok);
  const GmuStartReport r = w.start();
  CHECK(r.ok() && r.core_version == 0x40010002 && w.gmu.read_count(w.g(kGmuCoreFwVersion)) == 0);
  CHECK(w.gmu.wrote_in_order({{w.g(kGpuGmuCxGmuCxFalnextIntfA8xx), 1}, {w.g(kGpuGmuCxGmuCxFalIntfA8xx), 1},
                              {w.g(kGmuAhbFenceRange0), 0x80c808c0}, {w.g(kGmuGeneral10A8xx), gmu_chip_id(w.info)},
                              {w.g(kGmuMrcGbifQosCtrl), 0x33}, {w.g(kGmuCm3Sysreset), 1}, {w.g(kGmuGeneral9A8xx), 0}}));
  CHECK(w.gpu.wrote_in_order({{World::p(reg::gpu::kGbifCxConfig), 0x20023000}, {World::p(reg::gpu::kGbifHalt), 8}}));
  CHECK(w.cx.writes().empty() && w.gmu.writes_to(w.g(kGmuGeneral7)).empty());
  // Without the capability the DTCM word is read.
  World d(0x44050001);
  CHECK(d.start().ok() && d.gmu.read_count(d.g(kGmuCoreFwVersion)) == 1);
}

void test_failures() {
  using namespace reg::gmu;
  {
    World w(0x43050a01);
    w.input.image = nullptr;
    CHECK(w.start().failed == GmuStartStep::Input && w.gmu.writes().empty());
    w.input.image = &w.image;
    w.input.power = PowerControl::Wrapper;
    CHECK(w.start().failed == GmuStartStep::Input);
    AdrenoGmuBuffers empty;
    w.input.power = PowerControl::Gmu;
    w.input.buffers = &empty;
    CHECK(w.start().failed == GmuStartStep::Input && w.gmu.writes().empty());
  }
  {
    World w(0x43050a01, false);
    CHECK(w.start().failed == GmuStartStep::TcmRetention && w.gmu.writes_to(w.g(kGmuCm3Sysreset)).empty());
  }
  {
    World w(0x43050a01);   // the RSC was put to sleep and does not wake
    w.rpmh.mark_firmware_started();
    w.rscc.poke(reg::rscc::kGpuRsccRscStatus0Drv0 * 4, 1u << 16);
    CHECK(w.rpmh.stop(w.map, w.info, w.time) == RpmhStatus::Ok && w.rpmh.asleep());
    const GmuStartReport r = w.start();
    CHECK(r.failed == GmuStartStep::RscStart && r.rsc == RpmhStatus::Timeout && w.gmu.writes_to(w.g(kGmuCm3ItcmStart)).empty());
    CHECK(StringView(gmu_start_step_name(r.failed)).size() > 0);
  }
  {
    World w(0x43050a01);   // an image parsed against another layout
    Bytes other;
    block(other, 0x60c00000, 8, 0, 0);
    GmuLayout layout = w.buffers.layout();
    CHECK(layout.add_buffer(0x60c00000, 0x1000));
    CHECK(w.image.parse_blocks(ConstByteView(other.data(), other.size()), layout) == GmuImageStatus::Ok);
    const GmuStartReport r = w.start();
    CHECK(r.failed == GmuStartStep::Load && r.load == GmuLoadStatus::NotParsed && w.gmu.writes_to(w.g(kGmuCm3Sysreset)).empty());
  }
  {
    World w(0x43050a01);   // the core never answers: 100 ms, the RSC counts as started
    w.firmware.boots = false;
    const GmuStartReport r = w.start();
    CHECK(r.failed == GmuStartStep::Handshake && w.rpmh.firmware_started() && w.time.total_delay_us() >= kHandshakeTimeoutUs);
    CHECK(w.gmu.writes_to(w.g(kGmuHfiCtrlInit)).empty());
  }
  {
    World w(0x43050a01);   // HFI never starts: 10 ms
    w.firmware.hfi_starts = false;
    const GmuStartReport r = w.start();
    CHECK(r.failed == GmuStartStep::HfiStart && w.time.total_delay_us() >= kHfiStartTimeoutUs && w.time.total_delay_us() < kHfiStartTimeoutUs + 200);
  }
  {
    World w(0x06030001);   // legacy: the BOOT_SLUMBER request is not acknowledged
    w.firmware.oob_answers = false;
    const GmuStartReport r = w.start();
    CHECK(r.failed == GmuStartStep::LegacyGxRail && r.oob == OobStatus::Timeout && !r.boot_slumber_held);
  }
  {
    World w(0x06030001);   // legacy: SPTPRAC does not come up
    const GmuStartReport r = w.start();
    CHECK(r.failed == GmuStartStep::Sptprac && r.boot_slumber_held && !r.sptprac_enabled);
    World s(0x06030001);   // at IFPC/SPTP the host does not touch SPTPRAC
    s.input.idle = IdleLevel::Sptp;
    CHECK(s.start().ok() && s.gmu.writes_to(s.g(kGmuGxSptpracPowerControl)).empty());
  }
}

// KGSL's additions (AdrenoGmu.Hfi.md section 3).
void test_kgsl_a8xx() {
  using namespace reg::gmu;
  World w(0x44050001);   // A830
  w.gmu.poke(w.g(kGmuCxGmuPowerCounterSelectXoclk0), 0x20);
  w.input.kgsl.enabled = true;
  w.input.kgsl.gpu_revision = kgsl_gpu_revision(w.info);
  w.input.kgsl.vrb_address = 0x60100000;
  w.input.kgsl.log_write_index = 0x123;
  w.input.kgsl.throttle = ThrottleCounters::Bcl;
  w.input.kgsl.lsr = true;   // A6xx only: no AO_INTERRUPT_EN write here
  const GmuStartReport r = w.start();
  CHECK(r.ok() && kgsl_gpu_revision(w.info) == 0x080000);
  // RPMH_POWER_STATE = 0xf comes first, before the FAL10 veto.
  CHECK(w.gmu.writes().front().offset == w.g(kGpuGmuCxGmuRpmhPowerStateA8xx) && w.gmu.writes().front().value == 0xf);
  CHECK(w.gmu.wrote_in_order({{w.g(kGpuGmuCxGmuRpmhPowerStateA8xx), 0xf}, {w.g(kGpuGmuCxGmuCxFalnextIntfA8xx), 1},
                              {w.g(kGmuGeneral11), 0x60100000}, {w.g(kGmuGeneral10A8xx), 0x08000000},
                              {w.g(kGmuCxGmuPowerCounterSelectXoclk0), 0x19171320}, {w.g(kGmuCm3Sysreset), 1},
                              {w.g(kGmuGeneral9A8xx), 0x123}, {w.g(kGmuCm3Sysreset), 0}}));
  CHECK(w.gmu.writes_to(w.g(kGmuAoSpareCntl)).empty() && w.gmu.writes_to(w.g(kGmuAoInterruptEn)).empty());
  // The A840 and A810 revisions; chips the document gives no KGSL name keep the Linux chip id.
  CHECK(kgsl_gpu_revision(chip(0x44050a01)) == 0x080200 && kgsl_gpu_revision(chip(0x44010000)) == 0x080300);
  CHECK(kgsl_gpu_revision(chip(0x44051401)) == 0 && kgsl_gpu_revision(chip(0x43050a01)) == 0);
  CHECK(kgsl_revision_word(0x080201) == 0x08020100 && kgsl_revision_word(0x081100) == 0x08110000);
  KgslBootRegisters none;
  none.enabled = true;
  CHECK(boot_chip_id_word(chip(0x44051401), none) == gmu_chip_id(chip(0x44051401)));
  // With KGSL off nothing of this is written, whatever the other fields say.
  World linux_form(0x44050001);
  linux_form.input.kgsl = w.input.kgsl;
  linux_form.input.kgsl.enabled = false;
  CHECK(linux_form.start().ok());
  CHECK(linux_form.gmu.writes_to(linux_form.g(kGpuGmuCxGmuRpmhPowerStateA8xx)).empty());
  CHECK(linux_form.gmu.writes_to(linux_form.g(kGmuGeneral10A8xx)) == std::vector<uint64_t>({gmu_chip_id(linux_form.info)}));
  CHECK(linux_form.gmu.writes_to(linux_form.g(kGmuGeneral9A8xx)) == std::vector<uint64_t>({0}));
  CHECK(linux_form.gmu.writes_to(linux_form.g(kGmuCxGmuPowerCounterSelectXoclk0)).empty());
  CHECK(linux_form.gmu.writes_to(linux_form.g(kGmuGeneral11)).size() == 0);
}

void test_kgsl_a7xx_a6xx() {
  using namespace reg::gmu;
  constexpr uint32_t kGeneral11A7xx = 0x1f9d0;
  {
    World w(0x43050a01);   // A740: GENERAL_11 at 0x1f9d0, the Linux chip id even with a revision given, BCL counters, no AO_SPARE_CNTL
    w.gmu.poke(w.g(kGmuCxGmuPowerCounterSelect0), 0xffffff20);
    w.input.kgsl.enabled = true;
    w.input.kgsl.gpu_revision = 0x070200;
    w.input.kgsl.vrb_address = 0x60200000;
    w.input.kgsl.throttle = ThrottleCounters::Bcl;
    CHECK(w.start().ok());
    CHECK(w.gmu.wrote_in_order({{w.g(kGeneral11A7xx), 0x60200000}, {w.g(kGmuGeneral10A7xx), gmu_chip_id(w.info)},
                                {w.g(kGmuCxGmuPowerCounterSelect0), 0x19171320}}));
    CHECK(w.gmu.writes_to(w.g(kGmuAoSpareCntl)).empty() && w.gmu.writes_to(w.g(kGpuGmuCxGmuRpmhPowerStateA6xx)).empty());
  }
  {
    World w(0x06050002);   // A650 with LM and LSR: its own LM countables, AO_SPARE_CNTL = 1, AO_INTERRUPT_EN = bit 1
    w.gmu.poke(w.g(kGmuCxGmuPowerCounterSelect0), 0x20);
    w.input.kgsl.enabled = true;
    w.input.kgsl.throttle = ThrottleCounters::Lm;
    w.input.kgsl.lsr = true;
    w.input.kgsl.vrb_address = 0x60300000;
    w.input.kgsl.log_write_index = 9;
    CHECK(w.start().ok());
    CHECK(w.gmu.wrote_in_order({{w.g(kGmuHfiQtblInfo), 1}, {w.g(kGmuAoInterruptEn), 2}, {w.g(kGmuAhbFenceRange0), 0x80a008a0},
                                {w.g(kGeneral11A7xx), 0x60300000}, {w.g(kGmuHfiSfrAddr), gmu_chip_id(w.info)},
                                {w.g(kGmuCxGmuPowerCounterSelect0), 0x0f161020}, {w.g(kGmuAoSpareCntl), 1},
                                {w.g(kGmuCm3Sysreset), 1}, {w.g(kGpuGmuCxGmuPwrColCpResp), 9}}));
  }
  {
    World w(0x06040001);   // A640 LM countables
    w.input.kgsl.enabled = true;
    w.input.kgsl.throttle = ThrottleCounters::Lm;
    CHECK(w.start().ok() && w.gmu.peek(w.g(kGmuCxGmuPowerCounterSelect0)) >> 8 == 0x191510);
    CHECK(throttle_counter_select(w.info, ThrottleCounters::None) == 0);
  }
  {
    World w(0x06060001);   // the A660 variant: the high nibble of the patch level in bits 31:28
    w.input.kgsl.enabled = true;
    w.input.kgsl.a660_variant = true;
    w.input.kgsl.device_chip_id = 0x060600f1;
    CHECK(w.start().ok());
    CHECK(w.gmu.writes_to(w.g(kGmuHfiSfrAddr)) == std::vector<uint64_t>({(gmu_chip_id(w.info) & 0x0fffffffu) | 0xf0000000u}));
    CHECK(gmu_chip_id(w.info) >> 28 == 0);
  }
  {
    World w(0x43050a01);   // LM outside A6xx is refused before any write
    w.input.kgsl.enabled = true;
    w.input.kgsl.throttle = ThrottleCounters::Lm;
    CHECK(w.start().failed == GmuStartStep::Input && w.gmu.writes().empty());
    World v(0x06050002);   // the A660 variant flag on another chip
    v.input.kgsl.enabled = true;
    v.input.kgsl.a660_variant = true;
    CHECK(v.start().failed == GmuStartStep::Input && v.gmu.writes().empty());
  }
}

// The log write index survives a stop: the RSC stop reads it back, the next KGSL boot writes it.
void test_log_index_retained() {
  using namespace reg::gmu;
  World w(0x43050a01);
  w.rscc.poke(reg::rscc::kGpuRsccRscStatus0Drv0 * 4, 1u << 16);
  CHECK(w.start().ok() && w.rpmh.saved_log_write_index() == 0);
  w.gmu.poke(w.g(kGmuGeneral9A7xx), 0x2a);
  CHECK(w.rpmh.stop(w.map, w.info, w.time) == RpmhStatus::Ok && w.rpmh.saved_log_write_index() == 0x2a);
  // A second stop without a start reads nothing new.
  w.gmu.poke(w.g(kGmuGeneral9A7xx), 0x55);
  CHECK(w.rpmh.stop(w.map, w.info, w.time) == RpmhStatus::Ok && w.rpmh.saved_log_write_index() == 0x2a);
  w.rscc.poke(reg::rscc::kRsccSeqBusyDrv0 * 4, 0);
  w.gmu.poke(w.g(kGmuRsccControlAck), 0x2);
  w.input.kgsl.enabled = true;
  w.input.kgsl.log_write_index = w.rpmh.saved_log_write_index();
  CHECK(w.start().ok());
  const std::vector<uint64_t> index_writes = w.gmu.writes_to(w.g(kGmuGeneral9A7xx));
  CHECK(index_writes.size() == 2 && index_writes[0] == 0 && index_writes[1] == 0x2a);
}

}  // namespace

// Section 7.2 step 7: the warm/cold choice per generation, and a warm start that skips the load and keeps the rest of the sequence.
void test_warm_boot() {
  using namespace reg::gmu;
  World a740(0x43050a01);
  CHECK(choose_boot_kind(a740.map, a740.info, a740.power, true) == GmuBootKind::Cold);   // retention register reads 0
  a740.cx.poke(reg::cx_misc::kCxMiscTcmRetCntl * 4, 1);
  CHECK(choose_boot_kind(a740.map, a740.info, a740.power, false) == GmuBootKind::Cold);  // not allowed: always cold
  CHECK(choose_boot_kind(a740.map, a740.info, a740.power, true) == GmuBootKind::Warm);
  World no_cx(0x43050a01, false);
  CHECK(choose_boot_kind(no_cx.map, no_cx.info, no_cx.power, true) == GmuBootKind::Cold);
  World a830(0x44050001);
  a830.cx.poke(reg::cx_misc::kCxMiscTcmRetCntl * 4, 1);
  CHECK(choose_boot_kind(a830.map, a830.info, a830.power, true) == GmuBootKind::Warm);
  World a630(0x06030001);
  CHECK(choose_boot_kind(a630.map, a630.info, a630.power, true) == GmuBootKind::Cold);
  a630.gmu.poke(a630.g(kGmuGeneral7), 1);
  CHECK(choose_boot_kind(a630.map, a630.info, a630.power, true) == GmuBootKind::Warm);
  World a650(0x06050002);   // a newer A6xx: always cold
  a650.gmu.poke(a650.g(kGmuGeneral7), 1);
  CHECK(choose_boot_kind(a650.map, a650.info, a650.power, true) == GmuBootKind::Cold);

  // A warm start writes nothing into the TCMs and otherwise runs every step.
  a740.input.boot = GmuBootKind::Warm;
  const GmuStartReport r = a740.start();
  CHECK(r.ok() && !r.loaded && a740.firmware.boots_seen == 1);
  for (const Write& write : a740.gmu.writes()) {
    CHECK(write.offset < a740.g(kGmuCm3ItcmStart) || write.offset >= a740.g(kGmuCm3DtcmStart + 0x1000));
  }
  CHECK(a740.gmu.wrote_in_order({{a740.g(kGmuCm3FwInitResult), 0}, {a740.g(kGmuCm3BootConfig), 2}, {a740.g(kGmuCm3Sysreset), 1},
                                 {a740.g(kGmuCm3Sysreset), 0}, {a740.g(kGmuHfiCtrlInit), 1}}));
  World cold(0x43050a01);
  const GmuStartReport c = cold.start();
  CHECK(c.ok() && c.loaded);
}

int main() {
  test_warm_boot();
  test_kgsl_a8xx();
  test_kgsl_a7xx_a6xx();
  test_log_index_retained();
  test_constants();
  test_a740();
  test_a630_legacy();
  test_a6xx_gmu();
  test_a8xx();
  test_failures();
  if (g_failed) {
    printf("AdrenoGmuBootTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuBootTest: all passed\n");
  return 0;
}
