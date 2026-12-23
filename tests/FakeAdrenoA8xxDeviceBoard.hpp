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

// One whole A8xx GPU for the GMU and device tests: every model the unit's device talks to, wired together.
//
//   gpu        the banked GPU block (FakeAdrenoA8xxGpu), with the RSCC window at +0x50000 split off into its own register model (the GMU
//              firmware model drives the RSC through it), the RBBM interrupt registers unbanked (assumption A6), RBBM_INT_CLEAR_CMD clearing
//              RBBM_INT_0_STATUS, and the halt acknowledgements following their requests (GBIF_HALT_ACK, RBBM_GBIF_HALT_ACK);
//   cp         the CP ring model (FakeAdrenoA8xxCp) reaching GPU memory through the device's kernel address space; a new RBBM_INT_0_STATUS bit
//              pulls the GPU line;
//   gmu        the GMU window and the GMU firmware model (FakeAdrenoGmuFirmware, HFI v2: boot handshake 0x100, every HFI message acknowledged,
//              the OOB votes, slumber, the RSC);
//   power      the GMU's power state as the host reads it: GX is on while an OOB vote is held or `gx_forced_on`, and RPMH_POWER_STATE reads the
//              chip's idle level (IFPC, or ACTIVE on the x285 family) otherwise (GMU_PWR_CLK_STATUS, or CX_MISC_GFX_PWR_CLK_STATUS on the A850
//              family, report GX off then);
//   memory     a DmaArena for the GPU buffers and the page tables, the GMU's address space (FakeAdrenoGmuMemory);
//   platform   the resource control (every clock, domain and bandwidth call logged), the two device-tree nodes, the interrupt lines, cmd-db with
//              the rails and BCMs of the chip, the secure world, the LLCC, the firmware files (SQE, GMU block image, AQE where the chip has one);
//   smmu       the GPU's context bank as a register model (its TLB sync reads idle).
//
// Assumptions of this board (beyond those of the models it uses): the GX status follows the OOB votes only (a real GMU also powers GX for a
// doorbell); the halt acknowledgements come at once; cmd-db's corners are made up (16 to 256) and the OPPs pick from them.
#pragma once
#include <stdint.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA8xxCp.hpp"
#include "FakeAdrenoA8xxGpu.hpp"
#include "FakeAdrenoA8xxRig.hpp"
#include "FakeAdrenoGmuCommandDb.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuMemory.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxResources.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// The GPU window as the unit sees it: the RSCC part goes to its own model, the rest to the banked GPU block.
class FakeAdrenoA8xxSplitWindow final : public hardware::driver::IRegisterSpace {
 public:
  FakeAdrenoA8xxSplitWindow(FakeAdrenoA8xxGpu& gpu, RegisterModel& rscc, uint64_t rscc_base) : gpu_(gpu), rscc_(rscc), base_(rscc_base) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset >= base_ && offset - base_ < rscc_.length()) return rscc_.read(offset - base_, bytes);
    return gpu_.read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (offset >= base_ && offset - base_ < rscc_.length()) {
      rscc_.write(offset - base_, bytes, value);
      return;
    }
    gpu_.write(offset, bytes, value);
  }
  uint64_t length() const override { return gpu_.length(); }

 private:
  FakeAdrenoA8xxGpu& gpu_;
  RegisterModel& rscc_;
  uint64_t base_;
};

// The GMU window as the unit sees it. A write of HFI_QTBL_ADDR also tells the GMU firmware model where the queue table lives in host memory
// (the model reads the queues through the GMU's address space, which FakeAdrenoGmuMemory holds).
class FakeAdrenoA8xxGmuWindow final : public hardware::driver::IRegisterSpace {
 public:
  FakeAdrenoA8xxGmuWindow(RegisterModel& gmu, uint64_t gmu_offset, FakeAdrenoGmuFirmware& firmware, FakeAdrenoGmuMemory& memory)
      : gmu_(gmu), offset_(gmu_offset), firmware_(firmware), memory_(memory) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return gmu_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (offset == uint64_t{FakeAdrenoGmuFirmware::kHfiQtblAddr} * 4 - offset_) {
      const uint32_t address = static_cast<uint32_t>(value);
      for (auto& [start, region] : memory_.regions) {
        if (address >= start && address - start < region.bytes) {
          firmware_.set_hfi_memory(region.memory.data() + (address - start), region.bytes - (address - start), address);
          break;
        }
      }
    }
    gmu_.write(offset, bytes, value);
  }
  uint64_t length() const override { return gmu_.length(); }

 private:
  RegisterModel& gmu_;
  uint64_t offset_;
  FakeAdrenoGmuFirmware& firmware_;
  FakeAdrenoGmuMemory& memory_;
};

struct FakeAdrenoA8xxDeviceBoard {
  static constexpr uint64_t kGmuOffset = FakeAdrenoA8xxRig::kGmuOffset, kGmuBytes = FakeAdrenoA8xxRig::kGmuBytes;
  static constexpr uint32_t kGpuIrq = 332, kHfiIrq = 336, kGmuIrq = 337, kSmmuIrq = 700;
  static constexpr uint64_t kGpuBase = 0x3d00000;

  explicit FakeAdrenoA8xxDeviceBoard(const hardware::adreno_a8xx::ChipInfo& chip_info, uint64_t arena_bytes = 256ull << 20)
      : chip(chip_info), arena(arena_bytes), window(gpu, rscc, hardware::adreno_a8xx::kRsccOffset),
        firmware(gmu, kGmuOffset, FakeAdrenoGmuFirmware::Scheme::V2), gmu_window(gmu, kGmuOffset, firmware, gmu_memory) {
    namespace g = hardware::adreno_a8xx::reg::gpu;
    const hardware::adreno_gmu::ChipInfo& gmu_info = *hardware::adreno_a8xx::gmu_chip(chip);
    gpu.unbanked = {g::kRbbmInt0Status, g::kRbbmIntClearCmd, g::kRbbmMiscStatus};
    // The register numbers of this chip (the AdrenoGmu register set), from a map of the board's own.
    hardware::adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces;
    spaces.gpu = &window;
    spaces.gmu = &gmu_window;
    spaces.gmu_offset = kGmuOffset;
    spaces.cx_misc = &cx_mem;
    map_ok = names.bind(gmu_info, hardware::adreno_gmu::PowerControl::Gmu, spaces) == hardware::adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    firmware.attach_rscc(rscc, hardware::adreno_gmu::rsc_stop_status_bit(gmu_info), {});
    // GX and the GMU power level as the OOB votes leave them.
    const uint32_t idle_level = static_cast<uint32_t>(hardware::adreno_gmu::default_idle_level(gmu_info));
    gmu.define(names.gmu_byte(names.set().rpmh_power_state)).on_read([this, idle_level](uint64_t) -> uint64_t {
      return gx_on() ? 0u : idle_level;
    });
    const uint32_t off_mask = names.set().gx_off_mask;
    gmu.define(names.gmu_byte(names.set().gx_status)).on_read([this, off_mask](uint64_t) -> uint64_t { return gx_on() ? 0u : off_mask; });
    cx_mem.define(uint64_t{hardware::adreno_gmu::reg::cx_misc::kCxMiscGfxPwrClkStatus} * 4).on_read([this](uint64_t) -> uint64_t {
      return gx_on() ? 0u : 0x18u;
    });
    cx_mem.poke(uint64_t{hardware::adreno_gmu::reg::cx_misc::kCxMiscSliceEnableFinal} * 4, slice_fuse);

    cp = std::make_unique<FakeAdrenoA8xxCp>(gpu, [this](uint64_t address, uint64_t bytes) { return resolve(address, bytes); });
    cp->also_on_write = [this](uint32_t reg, uint32_t, uint32_t, uint32_t value) {
      if (reg == g::kRbbmIntClearCmd) gpu.poke(g::kRbbmInt0Status, gpu.peek(g::kRbbmInt0Status) & ~value);
      if (reg == g::kRbbmGbifHalt) gpu.poke(g::kRbbmGbifHaltAck, value);
      if (reg == g::kGbifHalt) gpu.poke(g::kGbifHaltAck, value == 0 ? 0 : (gpu.peek(g::kGbifHaltAck) | value));
    };
    cp->interrupt = [this] { (void)lines.raise(kGpuIrq); };

    // The device tree's two nodes with what the GMU power cycle switches.
    (void)gpu_node.name.assign("gpu@3d00000");
    (void)gmu_node.name.assign("gmu@3d6a000");
    using Kind = hardware::driver::PlatformReferenceKind;
    for (StringView clock : hardware::adreno_a8xx::gmu_clock_names(chip)) add(gmu_node, Kind::Clock, clock);
    add(gmu_node, Kind::PowerDomain, "cx");
    add(gmu_node, Kind::PowerDomain, "gx");
    add(gpu_node, Kind::Interconnect, "gfx-mem");

    // cmd-db: the rails and the chip's BCMs (and CN0 for the generated table).
    cmd_db.add_rail("gfx.lvl", 0x30000, {16, 48, 64, 128, 192, 256});
    cmd_db.add_rail("mx.lvl", 0x30010, {16, 48, 64, 128, 192, 256, 320});
    cmd_db.add_rail("cx.lvl", 0x30020, {16, 48, 64, 128});
    for (uint32_t i = 0; i < gmu_info.bcms.count; ++i) cmd_db.add_bcm(gmu_info.bcms.bcm[i].name, 0x50000 + 0x10 * i, 1000, 4, 0);
    cmd_db.add_bcm("CN0", 0x50100, 1000, 4, 0);
    // The GPU and GMU OPP tables.
    gpu_points[0] = {300'000'000, 64, 2'000'000, 0, 0};
    gpu_points[1] = {600'000'000, 128, 6'000'000, 0, 0};
    gpu_points[2] = {900'000'000, 256, 12'000'000, 0, 0};
    gmu_points[0] = {200'000'000, 48, 0, 0, 0};
    llcc.scids = {{hardware::adreno_gmu::LlcSlice::Gpu, 3}, {hardware::adreno_gmu::LlcSlice::GpuHtw, 5}};

    // The firmware files.
    const hardware::adreno_a8xx::FirmwareNames files = hardware::adreno_a8xx::firmware_names(chip);
    for (uint32_t i = 0; i < 64; ++i) sqe_file.push_back(static_cast<uint8_t>(i + 1));
    block(gmu_file, 0, 0, hardware::adreno_gmu::AdrenoGmuImage::kCoreVersion, 0x30020001);
    block(gmu_file, 0, 0x10, 0, 0);
    aqe_file.assign(16, 0xa5);
    sqe_name = std::string(files.sqe.data(), files.sqe.size());
    gmu_name = std::string(files.gmu.data(), files.gmu.size());
    aqe_name = std::string(files.aqe.data(), files.aqe.size());
    images.push_back({StringView(sqe_name.data(), sqe_name.size()), ConstByteView(sqe_file.data(), sqe_file.size())});
    images.push_back({StringView(gmu_name.data(), gmu_name.size()), ConstByteView(gmu_file.data(), gmu_file.size())});
    if (!aqe_name.empty())
      images.push_back({StringView(aqe_name.data(), aqe_name.size()), ConstByteView(aqe_file.data(), aqe_file.size())});
    source = std::make_unique<hardware::driver::MemoryFirmwareSource>(
        ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
  }

  static void add(hardware::driver::PlatformDevice& device, hardware::driver::PlatformReferenceKind kind, StringView name) {
    hardware::driver::PlatformReference reference;
    reference.kind = kind;
    (void)reference.name.assign(name);
    device.references[device.reference_count++] = reference;
  }
  static void put32(std::vector<uint8_t>& out, uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
  }
  static void block(std::vector<uint8_t>& out, uint32_t address, uint32_t bytes, uint32_t type, uint32_t value) {
    put32(out, address);
    put32(out, bytes);
    put32(out, type);
    put32(out, value);
    for (uint32_t i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(0x10 + i));
  }

  bool gx_on() const { return gx_forced_on || !firmware.held_requests.empty(); }
  void set_slice_fuse(uint32_t value) {
    slice_fuse = value;
    cx_mem.poke(uint64_t{hardware::adreno_gmu::reg::cx_misc::kCxMiscSliceEnableFinal} * 4, value);
  }

  uint8_t* resolve(uint64_t address, uint64_t bytes) {
    hardware::adreno_a8xx::AdrenoA8xxDevice* owner = active ? active : &device;
    hardware::adreno_cs::AdrenoCsAddressSpace* space = owner->kernel_space();
    if (!space || bytes == 0) return nullptr;
    const Optional<uint64_t> first = space->translate(address);
    const Optional<uint64_t> last = space->translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(first.value()));
  }

  hardware::adreno_a8xx::GmuSoc soc() {
    hardware::adreno_a8xx::GmuSoc s;
    s.memory = &gmu_memory;
    s.command_db = &cmd_db;
    s.secure = with_secure ? &secure : nullptr;
    s.llcc = &llcc;
    s.domains = nullptr;
    s.resources = &resources;
    s.gmu_node = &gmu_node;
    s.gpu_node = &gpu_node;
    s.interconnect = "gfx-mem";
    s.gpu_points = ArrayView<const hardware::adreno_gmu::OperatingPoint>(gpu_points, 3);
    s.gmu_points = ArrayView<const hardware::adreno_gmu::OperatingPoint>(gmu_points, 1);
    return s;
  }

  hardware::adreno_a8xx::DeviceConfig config(uint32_t rings = 4) {
    hardware::adreno_a8xx::DeviceConfig c;
    c.chip = &chip;
    c.chip_id = chip.chip_id;
    c.allocator = &arena;
    c.time = &time;
    c.interrupts = &lines;
    c.firmware = source.get();
    c.gpu = &window;
    c.gmu = &gmu_window;
    c.gmu_offset = kGmuOffset;
    c.cx_mem = &cx_mem;
    c.smmu_bank = &bank;
    c.lines = {true, true, true, true, kGpuIrq, kHfiIrq, kGmuIrq, kSmmuIrq};
    c.soc = soc();
    c.ubwc.major = 5;
    c.ubwc.minor = 0;
    c.ubwc.highest_bank_bit = 16;
    c.rings = rings;
    c.ias = 48;
    c.coherent_walk = true;
    return c;
  }

  // Everything the board saw that breaks a model's rule.
  std::vector<std::string> violations() const {
    std::vector<std::string> out = gpu.violations();
    for (const std::string& v : firmware.violations) out.push_back("gmu firmware: " + v);
    for (const std::string& v : gmu_memory.violations) out.push_back("gmu memory: " + v);
    for (const auto& v : gmu.violations()) out.push_back("gmu: " + v);
    for (const auto& v : rscc.violations()) out.push_back("rscc: " + v);
    for (const auto& v : cx_mem.violations()) out.push_back("cx_mem: " + v);
    return out;
  }

  const hardware::adreno_a8xx::ChipInfo& chip;
  DmaArena arena;
  FakeAdrenoA8xxGpu gpu;
  RegisterModel rscc{"rscc", 0x10000};
  FakeAdrenoA8xxSplitWindow window;
  RegisterModel gmu{"gmu", kGmuBytes};
  RegisterModel cx_mem{"cx_mem", 0x2000};
  RegisterModel bank{"smmu_cb", hardware::adreno_cs::cb::kBankBytes};
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl resources{log};
  FakeInterruptLines lines;
  FakeAdrenoGmuMemory gmu_memory;
  FakeAdrenoGmuFirmware firmware;
  FakeAdrenoA8xxGmuWindow gmu_window;
  FakeAdrenoGmuCommandDb cmd_db;
  FakeAdrenoGmuSecureWorld secure;
  FakeAdrenoGmuLlcc llcc;
  hardware::driver::PlatformDevice gpu_node, gmu_node;
  hardware::adreno_gmu::OperatingPoint gpu_points[3], gmu_points[1];
  hardware::adreno_gmu::AdrenoGmuRegisterMap names;
  bool map_ok = false;
  bool with_secure = true;
  bool gx_forced_on = false;
  uint32_t slice_fuse = 0x7;
  std::vector<uint8_t> sqe_file, gmu_file, aqe_file;
  std::string sqe_name, gmu_name, aqe_name;
  std::vector<hardware::driver::MemoryFirmwareSource::Image> images;
  std::unique_ptr<hardware::driver::MemoryFirmwareSource> source;
  std::unique_ptr<FakeAdrenoA8xxCp> cp;
  // The device whose kernel space the CP model reads GPU memory through: `device`, unless a test starts another one (the registration's).
  hardware::adreno_a8xx::AdrenoA8xxDevice* active = nullptr;
  // (Last: destroyed first, while every model it uses still exists.)
  hardware::adreno_a8xx::AdrenoA8xxDevice device;
};

}  // namespace drivertest
