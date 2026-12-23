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

// Host tests only: the unit's layers assembled over the device model, as the device core will assemble them: FifoRig (SVGA II, commands through the
// FIFO) and CbRig (SVGA3, commands through command buffers), each with identification, enable, interrupts (polled, or with a line) and fences.
#pragma once
#include <stdint.h>
#include <atomic>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIrq.hpp"

namespace vmwsvgatest {

using namespace hardware::vmw_svga;

struct RigMessageTarget final : IVmwSvgaMessageTarget {
  bool program_message(uint32_t) override { return true; }
  void clear_message() override {}
};

// A guest-backed SVGA3 device with command buffers, DX and SM 4.0 (so all six OTables).
inline DeviceConfig svga3_gb_config() {
  DeviceConfig c;
  c.personality = Personality::Svga3;
  c.max_id = reg::kId3;
  c.capabilities = reg::kCapIrqmask | reg::kCapCommandBuffers | reg::kCapGmr2 | reg::kCapPitchlock | reg::kCap3d | reg::kCapCap2Register |
                   reg::kCapGbobjects | reg::kCapDx | reg::kCapScreenObject2;
  c.capabilities2 = reg::kCap2GrowOtable;
  c.devcaps.assign(reg::kDevcapMax, 0);
  c.devcaps[reg::kDevcap3d] = 1;
  c.devcaps[reg::kDevcapDxcontext] = 1;
  return c;
}

// The interrupt listener and drop hook of a rig, as a member object of their own. A rig that derived from the interfaces itself would have its
// vtable pointer rewritten as each destructor level starts, while the thread half (stopped only in the rig's destructor body) may still call
// through it: ThreadSanitizer reports that, rightly. A member keeps its vtable pointer until the members go, after the thread half has stopped.
template <class Rig>
struct RigIrqForward final : IVmwSvgaIrqListener, IVmwSvgaCbDropHook {
  explicit RigIrqForward(Rig& rig) : rig_(rig) {}
  void on_irq_flags(uint32_t flags) override { rig_.handle_irq_flags(flags); }
  void buffer_dropped() override { rig_.handle_buffer_dropped(); }

 private:
  Rig& rig_;
};

struct FifoRig {
  explicit FifoRig(const DeviceConfig& c) : device(c), registers(c.personality, device), fifo(registers, device.fifo(), time), irq(registers, time),
                                              fences(registers, &fifo, irq, time), sink(fifo) {}
  ~FifoRig() { irq.uninstall(); }
  void handle_irq_flags(uint32_t flags) {
    if (flags & (reg::kIrqflagAnyFence | reg::kIrqflagFenceGoal | reg::kIrqflagRegFenceGoal)) fences.update();
  }
  bool bring_up() {
    if (identify(registers, &device.fifo(), true, info) != IdentifyStatus::Ok) return false;
    const VmwSvgaEnableResult enabled = enable_device(registers, info, &fifo, false, saved);
    if (enabled.status != EnableStatus::Ok) return false;
    (void)irq.install(info.has(reg::kCapIrqmask), nullptr, nullptr, &forward);
    fences.start(info, enabled.fence, &sink);
    return true;
  }
  drivertest::DmaArena arena;
  FakeVmwSvgaDevice device;
  VmwSvgaRegisterFile registers;
  drivertest::FakeDriverTime time;
  VmwSvgaFifo fifo;
  VmwSvgaIrq irq;
  VmwSvgaFences fences;
  VmwSvgaFifoSink sink;
  VmwSvgaDeviceInfo info;
  VmwSvgaSavedRegisters saved;
  void handle_buffer_dropped() {}
  RigIrqForward<FifoRig> forward{*this};
};

struct CbRig {
  explicit CbRig(const DeviceConfig& c, uint64_t arena_bytes = 64ull << 20)
      : arena(arena_bytes), device(c), registers(c.personality, device), irq(registers, time), cbs(registers, arena, irq),
        fences(registers, nullptr, irq, time) {
    device.arena = &arena;
    device.cb_mob_supported = true;
  }
  ~CbRig() { irq.uninstall(); }
  void handle_irq_flags(uint32_t flags) {
    if (flags & (reg::kIrqflagCommandBuffer | reg::kIrqflagError)) cbs.process();
    if (flags & (reg::kIrqflagAnyFence | reg::kIrqflagRegFenceGoal)) fences.update();
  }
  void handle_buffer_dropped() {
    ++drops;
    fences.note_commands_lost();
  }
  bool bring_up(bool with_line = false, bool pool = true) {
    if (identify(registers, nullptr, true, info) != IdentifyStatus::Ok) return false;
    const VmwSvgaEnableResult enabled = enable_device(registers, info, nullptr, false, saved);
    if (enabled.status != EnableStatus::Ok) return false;
    if (with_line) device.interrupt_line = [this] { (void)lines.raise(irq.line()); };
    (void)irq.install(info.has(reg::kCapIrqmask), with_line ? &lines : nullptr, with_line ? &target : nullptr, &forward);
    cbs.set_drop_hook(&forward);
    if (cbs.start(info) != CbStatus::Ok) return false;
    if (pool && cbs.enable_pool() != CbStatus::Ok) return false;
    fences.start(info, enabled.fence, &cbs);
    return true;
  }
  drivertest::DmaArena arena;
  FakeVmwSvgaDevice device;
  VmwSvgaRegisterFile registers;
  drivertest::FakeDriverTime time;
  drivertest::FakeInterruptLines lines;
  RigMessageTarget target;
  VmwSvgaIrq irq;
  VmwSvgaCommandBuffers cbs;
  VmwSvgaFences fences;
  VmwSvgaDeviceInfo info;
  VmwSvgaSavedRegisters saved;
  std::atomic<int> drops{0};
  RigIrqForward<CbRig> forward{*this};
};

// The executed commands with id `id`, in order.
inline std::vector<std::vector<uint32_t>> executed_with(const FakeVmwSvgaDevice& d, uint32_t id) {
  std::vector<std::vector<uint32_t>> out;
  for (const auto& e : d.executed)
    if (e.id == id) out.push_back(e.words);
  return out;
}

}  // namespace vmwsvgatest
