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

// Host tests only: the GMU side of an Adreno A7xx board, written from docs/Hardware/Qualcomm/AdrenoA7xx.md sections 4, 7.2, 8.2, 14.4, 15.2,
// 15.4 and 15.7:
//
// - the register files of the GPU, GMU, RSCC, PDC and CX MISC windows (RegisterModel), with the bus-halt acknowledgements following their
//   requests (15.8);
// - the GMU firmware model of the AdrenoGmu unit's tests (boot handshake, HFI acknowledgements, OOB acknowledgements, slumber, the RSC) on the
//   `gmu` window, and the GMU address space model behind the GMU buffers;
// - an RPMh command database with the rails and BCMs of section 15.4 (corner lists in the ARC layout, BCM unit / width / VCD);
// - the platform: the GMU node's clocks and `cx` / `gx` domains and the GPU node's `gfx-mem` path in a FakeResourceControl, the secure world,
//   the LLCC, an AOSS mailbox, and the GMU image as a memory firmware source;
// - BoardResources as read_board() would give them, with the operating points of the test.
//
// The GMU image is a block image (AdrenoGmu.md section 8.4): a core-version metadata block, one ITCM block, and a DTCM block that writes the
// HFI version word at CM3_DTCM_START + 0xffc.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeAdrenoGmuCommandDb.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuMemory.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxGmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeA7xxAoss final : public hardware::adreno_gmu::IAdrenoGmuAoss {
 public:
  bool accepts = true;
  std::vector<std::string> messages;
  bool send(StringView message) override {
    messages.emplace_back(message.data(), message.size());
    return accepts;
  }
};

class FakeA7xxHeap final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
};

class FakeAdrenoA7xxGmuBoard {
 public:
  static constexpr uint64_t kGmuOffset = 0x1a000 * 4;
  static uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }
  static constexpr uint32_t kHfiVersion = 0x20040000;   // HFI 2.4: acknowledgements without the status word

  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  RegisterModel pdc{"gmu_pdc", 0x10000};
  RegisterModel cx{"cx_mem", 0x2000};
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl resources{log};
  FakeAdrenoGmuMemory memory;
  FakeAdrenoGmuCommandDb db;
  FakeAdrenoGmuSecureWorld secure;
  FakeAdrenoGmuLlcc llcc;
  FakeA7xxAoss aoss;
  FakeA7xxHeap heap;
  hardware::driver::PlatformDevice gmu_device, gpu_device;
  hardware::adreno_a7xx::Identity identity;
  hardware::adreno_gmu::AdrenoGmuRegisterMap map;
  FakeAdrenoGmuFirmware firmware;
  hardware::adreno_a7xx::BoardResources board;
  std::vector<uint8_t> image;
  std::string image_name;
  std::vector<uint8_t> sqe;          // the SQE image (section 8.1), for the device tests
  std::string sqe_name;
  hardware::driver::MemoryFirmwareSource::Image images[2];
  hardware::driver::MemoryFirmwareSource source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 2)};
  hardware::adreno_a7xx::GmuProbeInput input;

  explicit FakeAdrenoA7xxGmuBoard(uint32_t chip_id)
      : identity(hardware::adreno_a7xx::identify_chip_id(chip_id)), firmware(gmu, kGmuOffset, FakeAdrenoGmuFirmware::Scheme::V2) {
    using Kind = hardware::driver::PlatformReferenceKind;
    namespace greg = hardware::adreno_gmu::reg;
    const bool wrapper = !hardware::adreno_a7xx::has_gmu(*identity.chip);
    (void)gmu_device.name.assign(wrapper ? "gmu-wrapper@596a000" : "gmu@3d6a000");
    (void)gpu_device.name.assign("gpu@3d00000");
    if (wrapper) {
      for (const char* clock : {"gmu", "cxo", "axi", "memnoc"}) add(gmu_device, Kind::Clock, clock);
      for (const char* clock : {"core", "iface", "mem_iface"}) add(gpu_device, Kind::Clock, clock);
    } else {
      for (const char* clock : {"gmu", "cxo", "axi", "memnoc", "ahb", "hub"}) add(gmu_device, Kind::Clock, clock);
    }
    add(gmu_device, Kind::PowerDomain, "cx");
    add(gmu_device, Kind::PowerDomain, "gx");
    add(gpu_device, Kind::Interconnect, "gfx-mem");

    hardware::adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, wrapper ? nullptr : &rscc, wrapper ? nullptr : &pdc,
                                                             nullptr, wrapper ? nullptr : &cx};
    if (map.bind(*identity.gmu, identity.gmu->power, spaces) != hardware::adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    if (!wrapper) firmware.attach_rscc(rscc, hardware::adreno_gmu::rsc_stop_status_bit(*identity.gmu), {});
    gmu.poke(map.gmu_byte(greg::gmu::kGmuCoreFwVersion), 0x30020001);
    // Halt acknowledgements follow their requests (15.8).
    for (auto pair : {std::pair<uint32_t, uint32_t>{greg::gpu::kGbifHalt, greg::gpu::kGbifHaltAck},
                      {map.set().rbbm_gbif_halt, map.set().rbbm_gbif_halt_ack}})
      gpu.define(W(pair.first)).on_write([this, pair](uint64_t v) { gpu.poke(W(pair.second), v); });

    // cmd-db: ARC corners and the BCMs of section 15.4.
    const std::vector<uint16_t> corners{16, 48, 56, 64, 80, 96, 128, 144, 192, 224, 256, 320, 336, 384, 416};
    db.add_rail("gfx.lvl", 0x30000, corners);
    db.add_rail("mx.lvl", 0x30010, corners);
    db.add_rail("cx.lvl", 0x30020, corners);
    db.add_rail("xo.lvl", 0x30030, {0, 1});
    db.add_bcm("SH0", 0x50000, 1000000, 16, 0);
    db.add_bcm("MC0", 0x50004, 1000000, 4, 0);
    db.add_bcm("ACV", 0x50008, 1, 1, 1);
    db.add_bcm("CN0", 0x5000c, 1000, 4, 0);

    llcc.scids = {{hardware::adreno_gmu::LlcSlice::Gpu, 3}, {hardware::adreno_gmu::LlcSlice::GpuHtw, 4}};

    // BoardResources (section 4) as read_board() leaves them.
    board.gmu_node = &gmu_device;
    board.wrapper = wrapper;
    board.has_cx_mem = !wrapper;
    board.has_interconnect = true;
    board.has_hub_clock = !wrapper;
    set_gpu_opps({{220'000'000, 64, 2'136'718, 0, 0}, {500'000'000, 128, 6'074'218, 0, 0}, {680'000'000, 192, 16'500'000, 0, 0},
                  {900'000'000, 256, 16'500'000, 0, 2}});
    set_gmu_opps({{200'000'000, 48, 0, 0, 0}, {500'000'000, 96, 0, 0, 0}});

    if (!wrapper) build_image(kHfiVersion, true);
    build_sqe();
    input.chip = identity.chip;
    input.gmu_chip = identity.gmu;
    input.board = &board;
    input.supported_hw = 1;
    input.map = &map;
    input.time = &time;
    input.resources = &resources;
    input.gpu_device = &gpu_device;
    input.firmware = &source;
    input.gmu_memory = &memory;
    input.command_db = &db;
    input.aoss = &aoss;
    input.llcc = &llcc;
    input.secure = &secure;
  }

  uint64_t g(uint32_t reg) const { return map.gmu_byte(reg); }

  void set_gpu_opps(std::vector<hardware::adreno_gmu::OperatingPoint> points) {
    board.gpu_opps = {};
    for (const auto& point : points) board.gpu_opps.point[board.gpu_opps.count++] = point;
  }
  void set_gmu_opps(std::vector<hardware::adreno_gmu::OperatingPoint> points) {
    board.gmu_opps = {};
    for (const auto& point : points) board.gmu_opps.point[board.gmu_opps.count++] = point;
  }

  // The GMU image: core version metadata, one ITCM block, and (with `dtcm_version`) a DTCM block holding the HFI version word, else that word
  // as a metadata block.
  void build_image(uint32_t hfi_version, bool dtcm_version) {
    image.clear();
    block(0, 0, hardware::adreno_gmu::AdrenoGmuImage::kCoreVersion, 0x30020001, {});
    block(0, 0x10, 0, 0, std::vector<uint8_t>(0x10, 0x5a));
    const uint32_t dtcm = hardware::adreno_gmu::dtcm_gmu_address(*identity.gmu);
    if (dtcm_version) {
      block(dtcm + hardware::adreno_a7xx::kDtcmHfiVersionOffset - 4, 8, 0, 0,
            {0x11, 0x22, 0x33, 0x44, uint8_t(hfi_version), uint8_t(hfi_version >> 8), uint8_t(hfi_version >> 16), uint8_t(hfi_version >> 24)});
    } else {
      block(0, 0, hardware::adreno_gmu::AdrenoGmuImage::kHfiVersion, hfi_version, {});
    }
    publish();
  }
  void publish() {
    image_name = std::string("qcom/") + identity.gmu->gmu_firmware;
    images[0].name = StringView(image_name.data(), image_name.size());
    images[0].bytes = ConstByteView(image.data(), image.size());
  }
  void remove_image() { images[0].name = StringView("none"); }
  // A SQE image the version check of AdrenoGmu.md 8.2 accepts: the dword the CP does not fetch, the version NOP, then code.
  void build_sqe() {
    sqe.clear();
    for (uint32_t v : {0u, 0x01740123u, 0x01000040u, 0u, 0x10000000u, 0x10000001u, 0x10000002u, 0x10000003u})
      for (int i = 0; i < 4; ++i) sqe.push_back(static_cast<uint8_t>(v >> (8 * i)));
    sqe_name = std::string("qcom/") + identity.gmu->sqe_firmware;
    images[1].name = StringView(sqe_name.data(), sqe_name.size());
    images[1].bytes = ConstByteView(sqe.data(), sqe.size());
  }
  void remove_sqe() { images[1].name = StringView("none-sqe"); }

  // The HFI memory is known to the firmware model once the probe mapped it.
  void connect_hfi(const hardware::adreno_a7xx::AdrenoA7xxGmu& gmu_object) {
    const auto& hfi = gmu_object.buffers().buffer(hardware::adreno_gmu::AdrenoGmuBuffers::kHfi);
    firmware.set_hfi_memory(hfi.host.data(), hfi.bytes, hfi.gmu_address);
  }

  // The messages the firmware got with `id`.
  std::vector<FakeAdrenoGmuFirmware::Message> received(uint32_t id) const {
    std::vector<FakeAdrenoGmuFirmware::Message> out;
    for (const auto& m : firmware.received)
      if (m.id == id) out.push_back(m);
    return out;
  }

 private:
  static void add(hardware::driver::PlatformDevice& device, hardware::driver::PlatformReferenceKind kind, const char* name) {
    hardware::driver::PlatformReference reference;
    reference.kind = kind;
    (void)reference.name.assign(name);
    device.references[device.reference_count++] = reference;
  }
  void put32(uint32_t value) {
    for (int i = 0; i < 4; ++i) image.push_back(static_cast<uint8_t>(value >> (8 * i)));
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
