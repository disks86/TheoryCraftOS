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

// One A8xx GPU with its memory for the tests above the register level: the DmaArena, a kernel address space over it, the unit's GPU-buffer
// allocator, the register rig (FakeAdrenoA8xxRig), the CP model (FakeAdrenoA8xxCp) reaching memory through the address space, the GMU's OOB
// handshake (the GPU vote and the perf-counter vote acknowledged at once unless `oob_answers` is false), the probe-time buffers and the power-up
// list, and an AdrenoA8xxCp to run hw_init with.
#pragma once
#include <stdint.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA8xxCp.hpp"
#include "FakeAdrenoA8xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace drivertest {

struct FakeAdrenoA8xxBoard {
  static constexpr uint32_t kOobGpuSet = 1u << 30, kOobGpuAck = 1u << 31;
  static constexpr uint32_t kOobPerfSet = 1u << 28, kOobPerfAck = 1u << 30;

  explicit FakeAdrenoA8xxBoard(const hardware::adreno_a8xx::ChipInfo& chip_info, uint64_t arena_bytes = 128ull << 20)
      : arena(arena_bytes), space(arena, hardware::adreno_cs::SpaceKind::Kernel, 48, true), memory(arena, space), rig(chip_info) {
    space_ok = space.initialize();
    cp = std::make_unique<FakeAdrenoA8xxCp>(rig.gpu, [this](uint64_t address, uint64_t bytes) { return resolve(address, bytes); });
    rig.gmu_define(hardware::adreno_gmu::reg::gmu::kGmuHost2gmuIntrSet).on_write([this](uint64_t value) {
      if (!oob_answers) return;
      if ((value & kOobGpuSet) != 0) rig.gmu_poke(hardware::adreno_gmu::reg::gmu::kGmuGmu2hostIntrInfo, kOobGpuAck);
      if ((value & kOobPerfSet) != 0) rig.gmu_poke(hardware::adreno_gmu::reg::gmu::kGmuGmu2hostIntrInfo, kOobPerfAck);
    });
    oob.bind(rig.map, rig.time, hardware::adreno_gmu::PowerControl::Gmu);
    (void)rig.aperture.set_slice_mask(hardware::adreno_a8xx::all_slices(chip_info));
    hw = std::make_unique<hardware::adreno_a8xx::AdrenoA8xxCp>(rig.aperture, rig.map, oob, rig.time, arena);
  }
  uint8_t* resolve(uint64_t address, uint64_t bytes) {
    if (bytes == 0) return nullptr;
    const Optional<uint64_t> first = space.translate(address);
    const Optional<uint64_t> last = space.translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(first.value()));
  }
  std::vector<uint8_t> sqe_file() const {
    std::vector<uint8_t> file(64);
    for (size_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i + 1);
    return file;
  }
  bool prepare(uint32_t rings, bool aqe = false, bool sysprof = false) {
    hardware::adreno_a8xx::BufferConfig config;
    config.rings = rings;
    config.record_bytes = 64 * 1024;   // small records: the tests look at the header, not the CP's save area
    config.aqe_record_bytes = aqe ? 16 * 1024 : 0;
    config.sysprof = sysprof;
    if (buffers.allocate(memory, config) != hardware::adreno_a8xx::BufferStatus::Ok) return false;
    const std::vector<uint8_t> sqe = sqe_file();
    std::vector<uint8_t> aqe_image(aqe ? 16 : 0, 0xa5);
    if (buffers.load_microcode(memory, ConstByteView(sqe.data(), sqe.size()), ConstByteView(aqe_image.data(), aqe_image.size())) !=
        hardware::adreno_a8xx::BufferStatus::Ok)
      return false;
    return power_up_list.allocate(memory) == hardware::adreno_gmu::AdrenoGmuPowerUpList::Status::Ok;
  }
  hardware::adreno_a8xx::CpStartInput input(bool sysprof = false) {
    hardware::adreno_a8xx::CpStartInput in;
    in.chip = &rig.chip;
    in.buffers = &buffers;
    in.power_up_list = &power_up_list;
    in.global_ttbr0 = space.ttbr();
    in.sysprof = sysprof;
    return in;
  }
  // prepare() and hw_init in one.
  bool bring_up(uint32_t rings, bool sysprof = false) {
    return prepare(rings, false, sysprof) && hw->start(input(sysprof)).ok();
  }

  drivertest::DmaArena arena;
  hardware::adreno_cs::AdrenoCsAddressSpace space;
  hardware::adreno_a8xx::AdrenoA8xxGpuMemory memory;
  FakeAdrenoA8xxRig rig;
  std::unique_ptr<FakeAdrenoA8xxCp> cp;
  hardware::adreno_gmu::AdrenoGmuOob oob;
  hardware::adreno_a8xx::AdrenoA8xxBuffers buffers;
  hardware::adreno_gmu::AdrenoGmuPowerUpList power_up_list;
  std::unique_ptr<hardware::adreno_a8xx::AdrenoA8xxCp> hw;
  bool space_ok = false;
  bool oob_answers = true;
};

}  // namespace drivertest
