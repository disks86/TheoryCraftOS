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

// Host tests only: the GMU side of an Adreno A6xx GMU part (docs/Hardware/Qualcomm/AdrenoA6xx.md 4.1, 4.2, 7.1, 8.2, 9.6, 15.1, 15.6), for
// AdrenoA6xxGmuPower:
//
// - the register files of the GPU block, the `gmu` window, the RSCC, the PDC and its sequencer and CX MISC (RegisterModel), the bus-halt
//   acknowledgements following their requests (GBIF on later parts, VBIF XIN on the A630 family), the legacy SPTPRAC and GX status on;
// - the GMU firmware model of the AdrenoGmu unit's tests (tests/FakeAdrenoGmuFirmware.hpp) in the chip's scheme (legacy HFI v1 on the A630
//   family, v2 elsewhere) on the `gmu` window, the RSC answering where the chip has it, and the GMU address-space model behind the buffers;
// - an RPMh command database with the gfx / mx / cx / xo rails and the SH0 / MC0 / ACV / CN0 BCMs;
// - the platform: the GMU node's clocks, `cx` and `gx` domains and its `hfi` / `gmu` interrupts, the GPU node's `gfx-mem` path, the resource
//   control, the interrupt lines, the secure world, the LLCC, an AOSS mailbox and a domain provider;
// - the GMU image as a memory firmware source: raw ITCM contents on the A630 family, a block image (core version, one ITCM block) elsewhere.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeAdrenoGmuCommandDb.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuMemory.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeA6xxGmuAoss final : public hardware::adreno_gmu::IAdrenoGmuAoss {
 public:
  bool accepts = true;
  std::vector<std::string> messages;
  bool send(StringView message) override {
    messages.emplace_back(message.data(), message.size());
    return accepts;
  }
};

class FakeA6xxGmuDomains final : public hardware::adreno_gmu::IAdrenoGmuDomains {
 public:
  hardware::driver::ResourceStatus answer = hardware::driver::ResourceStatus::Ok;
  std::vector<std::string> calls;
  hardware::driver::ResourceStatus force_off_and_wait(const hardware::driver::PlatformDevice& device, StringView domain,
                                                      uint64_t timeout_us) override {
    calls.push_back(std::string(device.name.c_str()) + " " + std::string(domain.data(), domain.size()) + " " + std::to_string(timeout_us));
    return answer;
  }
  hardware::driver::ResourceStatus synchronized_off(const hardware::driver::PlatformDevice&, StringView) override {
    return hardware::driver::ResourceStatus::Unsupported;
  }
};

class FakeA6xxGmuHeap final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
};

class FakeAdrenoA6xxGmuBoard {
 public:
  static constexpr uint64_t kGmuOffset = 0x1a000 * 4;
  static constexpr uint32_t kHfiIrq = 304, kAoIrq = 305;
  static uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel pdc{"gmu_pdc", 0x40000};
  RegisterModel pdc_seq{"gmu_pdc_seq", 0x1000};
  RegisterModel cx{"cx_mem", 0x2000};
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl resources{log};
  FakeInterruptLines lines{&log};
  FakeAdrenoGmuMemory memory;
  FakeAdrenoGmuCommandDb db;
  FakeAdrenoGmuSecureWorld secure;
  FakeAdrenoGmuLlcc llcc;
  FakeA6xxGmuAoss aoss;
  FakeA6xxGmuDomains domains;
  FakeA6xxGmuHeap heap;
  hardware::driver::PlatformDevice gmu_device, gpu_device;
  hardware::adreno_a6xx::ChipInfo chip;
  hardware::adreno_gmu::AdrenoGmuRegisterMap map;
  FakeAdrenoGmuFirmware firmware;
  std::vector<uint8_t> image;
  std::string image_name;
  hardware::driver::MemoryFirmwareSource::Image images[1];
  hardware::driver::MemoryFirmwareSource source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 1)};
  std::vector<hardware::adreno_gmu::OperatingPoint> gpu_points, gmu_points;
  hardware::adreno_a6xx::GmuPowerConfig config;

  static hardware::adreno_a6xx::ChipInfo find(uint32_t chip_id) {
    hardware::adreno_a6xx::ChipInfo info;
    if (!hardware::adreno_a6xx::find_chip(chip_id, {}, &info)) printf("chip %08x not in the catalog\n", chip_id);
    return info;
  }
  static FakeAdrenoGmuFirmware::Scheme scheme(const hardware::adreno_a6xx::ChipInfo& info) {
    return info.gmu && info.gmu->power == hardware::adreno_gmu::PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy
                                                                                         : FakeAdrenoGmuFirmware::Scheme::V2;
  }

  explicit FakeAdrenoA6xxGmuBoard(uint32_t chip_id) : chip(find(chip_id)), firmware(gmu, kGmuOffset, scheme(chip)) {
    using Kind = hardware::driver::PlatformReferenceKind;
    namespace greg = hardware::adreno_gmu::reg;
    (void)gmu_device.name.assign("gmu@3d6a000");
    (void)gpu_device.name.assign("gpu@3d00000");
    for (const char* clock : {"gmu", "cxo", "axi", "memnoc"}) add(gmu_device, Kind::Clock, clock);
    add(gmu_device, Kind::PowerDomain, "cx");
    add(gmu_device, Kind::PowerDomain, "gx");
    add_irq(gmu_device, "hfi", kHfiIrq);
    add_irq(gmu_device, "gmu", kAoIrq);
    add(gpu_device, Kind::Interconnect, "gfx-mem");

    hardware::adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, &pdc, &pdc_seq, &cx};
    if (map.bind(*chip.gmu, chip.gmu->power, spaces) != hardware::adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    switch (hardware::adreno_gmu::rscc_location(*chip.gmu)) {
      case hardware::adreno_gmu::RsccLocation::Resource: firmware.attach_rscc(rscc, hardware::adreno_gmu::rsc_stop_status_bit(*chip.gmu), {}); break;
      case hardware::adreno_gmu::RsccLocation::GmuWindow:
        firmware.attach_rscc(gmu, hardware::adreno_gmu::rsc_stop_status_bit(*chip.gmu), {}, 0x23000);
        break;
      case hardware::adreno_gmu::RsccLocation::GpuBlock:
        firmware.attach_rscc(gpu, hardware::adreno_gmu::rsc_stop_status_bit(*chip.gmu), {}, 0x50000);
        break;
    }
    gmu.poke(map.gmu_byte(greg::gmu::kGmuCoreFwVersion), 0x30020001);
    gmu.poke(map.gmu_byte(greg::gmu::kGmuSptpracPwrClkStatusA6xx), 0x28);   // legacy: SPTPRAC reports on, and GX on
    // The firmware leaves its slumber state when it boots: the legacy GX-rail request (BOOT_SLUMBER_OPTION = 0) and the v2 HFI start find it
    // active again (RPMH_POWER_STATE 0, AdrenoGmu.md 15.5), so the idle wait of the next slumber can succeed.
    gmu.define(map.gmu_byte(greg::gmu::kGmuBootSlumberOption)).on_write([this](uint64_t v) {
      if (v == 0) gmu.poke(map.gmu_byte(map.set().rpmh_power_state), 0);
    });
    // Halt acknowledgements follow their requests (15.5).
    using namespace greg::gpu;
    for (auto pair : {std::pair<uint32_t, uint32_t>{kGbifHalt, kGbifHaltAck}, {map.set().rbbm_gbif_halt, map.set().rbbm_gbif_halt_ack},
                      {kVbifXinHaltCtrl0, kVbifXinHaltCtrl1}})
      gpu.define(W(pair.first)).on_write([this, pair](uint64_t v) { gpu.poke(W(pair.second), v); });

    // cmd-db: ARC corners and BCMs.
    const std::vector<uint16_t> corners{16, 48, 64, 128, 192, 256, 320, 384, 416};
    db.add_rail("gfx.lvl", 0x30000, corners);
    db.add_rail("mx.lvl", 0x30010, corners);
    db.add_rail("cx.lvl", 0x30020, corners);
    db.add_rail("xo.lvl", 0x30030, {0, 1});
    db.add_bcm("SH0", 0x50000, 1000000, 16, 0);
    db.add_bcm("MC0", 0x50004, 1000000, 4, 0);
    db.add_bcm("ACV", 0x50008, 1, 1, 1);
    db.add_bcm("CN0", 0x5000c, 1000, 4, 0);
    llcc.scids = {{hardware::adreno_gmu::LlcSlice::Gpu, 3}, {hardware::adreno_gmu::LlcSlice::GpuHtw, 4}};

    // Speed bin 0 allows the first three points; the 900 MHz point is bin 1 only.
    gpu_points = {{257'000'000, 64, 2'136'718, 0, 1}, {427'000'000, 128, 6'074'218, 0, 1}, {710'000'000, 256, 12'000'000, 0, 1},
                  {900'000'000, 384, 16'500'000, 0, 2}};
    gmu_points = {{200'000'000, 48, 0, 0, 0}};
    build_image();

    config.map = &map;
    config.chip = chip;
    config.time = &time;
    config.platform = {&resources, &gmu_device, &gpu_device, "gfx-mem", &domains};
    config.gpu_points = ArrayView<const hardware::adreno_gmu::OperatingPoint>(gpu_points.data(), gpu_points.size());
    config.gmu_points = ArrayView<const hardware::adreno_gmu::OperatingPoint>(gmu_points.data(), gmu_points.size());
    config.supported_hw = 1;
    config.mmu500 = true;
    config.firmware = &source;
    config.allocator = &heap;
    config.gmu_memory = &memory;
    config.command_db = &db;
    config.aoss = &aoss;
    config.llcc = &llcc;
    config.secure = &secure;
    config.interrupts = &lines;
  }

  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }
  bool legacy() const { return chip.gmu->power == hardware::adreno_gmu::PowerControl::LegacyGmu; }
  // The points the config refers to were replaced: refresh the views.
  void refresh_points() {
    config.gpu_points = ArrayView<const hardware::adreno_gmu::OperatingPoint>(gpu_points.data(), gpu_points.size());
    config.gmu_points = ArrayView<const hardware::adreno_gmu::OperatingPoint>(gmu_points.data(), gmu_points.size());
  }

  // Raw ITCM contents (A630 family) or a block image: core-version metadata and one ITCM block.
  void build_image() {
    image.clear();
    if (legacy()) {
      for (uint32_t i = 0; i < 64; ++i) put32(0xc0de0000u + i);
    } else {
      block(0, 0, hardware::adreno_gmu::AdrenoGmuImage::kCoreVersion, 0x30020001, {});
      block(0, 0x10, 0, 0, std::vector<uint8_t>(0x10, 0x5a));
    }
    publish();
  }
  void publish() {
    image_name = std::string("qcom/") + (chip.gmu->gmu_firmware ? chip.gmu->gmu_firmware : "none");
    images[0].name = StringView(image_name.data(), image_name.size());
    images[0].bytes = ConstByteView(image.data(), image.size());
  }
  void remove_image() { images[0].name = StringView("none"); }

  // The HFI memory is known to the firmware model once prepare() mapped it.
  void connect_hfi(const hardware::adreno_a6xx::AdrenoA6xxGmuPower& power) {
    const auto& hfi = power.buffers().buffer(hardware::adreno_gmu::AdrenoGmuBuffers::kHfi);
    firmware.set_hfi_memory(hfi.host.data(), hfi.bytes, hfi.gmu_address);
  }

  std::vector<FakeAdrenoGmuFirmware::Message> received(uint32_t id) const {
    std::vector<FakeAdrenoGmuFirmware::Message> out;
    for (const auto& m : firmware.received)
      if (m.id == id) out.push_back(m);
    return out;
  }

  void put32(uint32_t value) {
    for (int i = 0; i < 4; ++i) image.push_back(static_cast<uint8_t>(value >> (8 * i)));
  }

 private:
  static void add(hardware::driver::PlatformDevice& device, hardware::driver::PlatformReferenceKind kind, const char* name) {
    hardware::driver::PlatformReference reference;
    reference.kind = kind;
    (void)reference.name.assign(name);
    device.references[device.reference_count++] = reference;
  }
  static void add_irq(hardware::driver::PlatformDevice& device, const char* name, uint32_t number) {
    hardware::driver::PlatformInterrupt irq;
    (void)irq.name.assign(name);
    irq.number = number;
    device.interrupts[device.interrupt_count++] = irq;
  }
  void block(uint32_t address, uint32_t bytes, uint32_t type, uint32_t value, std::vector<uint8_t> payload) {
    put32(address);
    put32(bytes);
    put32(type);
    put32(value);
    image.insert(image.end(), payload.begin(), payload.end());
  }
};

}  // namespace drivertest
