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

// Host tests only: the PowerVR Rogue firmware heap, its init objects, the firmware model (FakePvrRogueFwProcessor.hpp) and a PvrRogueFwRuntime wired
// together as the device wires them, for the tests of the firmware protocol.
#pragma once
#include <stdint.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakePvrRogueFwProcessor.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueInterrupts.hpp"

namespace pvrtest {

using namespace hardware::pvr_rogue;

inline FirmwareProcessor to_processor(FwProc proc) {
  switch (proc) {
    case FwProc::Meta: return FirmwareProcessor::Meta;
    case FwProc::Mips: return FirmwareProcessor::Mips;
    case FwProc::RiscV: return FirmwareProcessor::RiscV;
  }
  return FirmwareProcessor::None;
}

inline PvrRogueDeviceInfo device_info(bool roguexe_safety) {
  PvrRogueDeviceInfo info;
  info.set(Feature::SlcSizeInKilobytes, 2);
  info.set(Feature::NumClusters, 2);
  info.set(Feature::PhysBusWidth, 40);
  if (roguexe_safety) {
    info.set(Feature::Roguexe);
    info.set(Feature::EccRams, 1);
  }
  return info;
}

// A heap, the init objects, the firmware model and the runtime, wired as the device will wire them.
struct Bench {
  drivertest::DmaArena arena;
  drivertest::RegisterModel regs{"pvr", 0x40000};
  drivertest::FakeDriverTime time;
  PvrRogueDeviceInfo info;
  PvrRogueFirmwareHeap heap{arena};
  PvrRogueFwInit objects{arena};
  FakePvrRogueFwProcessor firmware;
  PvrRogueFwRuntime runtime;
  FirmwareProcessor processor;
  bool ok = false;

  explicit Bench(FwProc proc, bool safety = false, uint32_t trace_groups = 0)
      : info(device_info(safety)), firmware(proc, regs, arena), runtime(regs, time, objects, to_processor(proc), safety_events_supported(info)),
        processor(to_processor(proc)) {
    if (heap.initialize(processor, 40) != FwMemoryError::None) return;
    FwInitInputs inputs;
    inputs.info = &info;
    inputs.core_clock_hz = 500'000'000;
    inputs.coremem_data_fw_address = 0x12345000;
    inputs.trace_groups = trace_groups;
    if (objects.create(heap, inputs) != FwMemoryError::None) return;
    if (processor == FirmwareProcessor::Mips) {
      std::vector<uint64_t> pages;
      for (uint32_t i = 0; i < heap.mips_page_table().page_count(); ++i) pages.push_back(heap.mips_page_table().page_physical(i));
      firmware.set_mips_pages(pages);
    } else {
      firmware.set_catalogue(heap.catalogue_physical());
    }
    ok = true;
  }
  bool boot() {
    time.at(2000, [this] { (void)firmware.boot(); });
    return runtime.wait_for_boot() == FwStatus::Ok;
  }
  ~Bench() {
    objects.destroy();
    heap.shutdown();
  }
};

}  // namespace pvrtest
