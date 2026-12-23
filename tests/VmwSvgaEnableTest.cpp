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

// Device enable and shutdown (Svga.md 7.1 steps 14, 19, 20 and 7.2) against the device model: the exact register writes and their order on both
// personalities, the TRACES decision, restoring what was saved (also when the FIFO set-up fails), the driver id with and without SVGA_CAP2_DX2, the idle
// wait and its timeout, and the interrupt mask and status at the end.
#include <stdint.h>
#include <stdio.h>
#include <utility>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeVmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnable.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Writes = std::vector<std::pair<uint32_t, uint32_t>>;

// The writes after `from` that touch the given registers, in order.
Writes filtered(const Writes& all, size_t from, std::vector<uint32_t> keep) {
  Writes out;
  for (size_t i = from; i < all.size(); ++i)
    for (uint32_t k : keep)
      if (all[i].first == k) out.push_back(all[i]);
  return out;
}

void test_svga2_enable_and_disable() {
  DeviceConfig c;
  FakeVmwSvgaDevice device(c);
  device.reg_ref(reg::kRegEnable) = 1;       // the firmware's mode was on
  device.reg_ref(reg::kRegTraces) = 1;
  VmwSvgaRegisterFile registers(Personality::Svga2, device);
  FakeDriverTime time;
  VmwSvgaFifo fifo(registers, device.fifo(), time);
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, &device.fifo(), true, info) == IdentifyStatus::Ok);
  const size_t start = device.register_writes.size();
  VmwSvgaSavedRegisters saved;
  const VmwSvgaEnableResult result = enable_device(registers, info, &fifo, true, saved);
  CHECK(result.status == EnableStatus::Ok);
  CHECK(saved.saved && saved.enable == 1 && saved.config_done == 0 && saved.traces == 1);
  CHECK(result.traces == 0);   // a command path exists: no traces
  CHECK(fifo.configured());
  const Writes w = filtered(device.register_writes, start, {reg::kRegEnable, reg::kRegTraces, reg::kRegConfigDone});
  const Writes expected = {{reg::kRegEnable, 3}, {reg::kRegTraces, 0}, {reg::kRegConfigDone, 1}};
  CHECK(w == expected);
  CHECK(result.fence == 0);

  // The fence the counter starts from is the device's.
  CHECK(fifo.write(ConstByteView()) == FifoStatus::BadSize);
  device.set_fifo_word(reg::kFifoFence, 41);
  CHECK(read_device_fence(registers, &fifo) == 41);

  // Step 19 without DX2: nothing written.
  const size_t before_id = device.register_writes.size();
  CHECK(!identify_driver(registers, info, 0x0A000000));
  CHECK(device.register_writes.size() == before_id);

  show_device(registers);
  CHECK(device.reg_value(reg::kRegEnable) == 1);
  hide_device(registers);
  CHECK(device.reg_value(reg::kRegEnable) == 3);

  // Shutdown: SYNC, BUSY polled to 0, fence, CONFIG_DONE, ENABLE, TRACES restored, IRQMASK 0, status acknowledged.
  device.busy_reads = 3;
  device.pending_irq = reg::kIrqflagAnyFence;
  registers.write(reg::kRegIrqmask, reg::kIrqflagAnyFence);
  const size_t before_down = device.register_writes.size();
  const VmwSvgaDisableResult down = disable_device(registers, info, &fifo, saved, time, 10'000'000);
  CHECK(down.idle);
  CHECK(down.fence == 41);
  const Writes d = filtered(device.register_writes, before_down,
                            {reg::kRegSync, reg::kRegConfigDone, reg::kRegEnable, reg::kRegTraces, reg::kRegIrqmask});
  const Writes expected_down = {{reg::kRegSync, 1}, {reg::kRegConfigDone, 0}, {reg::kRegEnable, 1}, {reg::kRegTraces, 1}, {reg::kRegIrqmask, 0}};
  CHECK(d == expected_down);
  CHECK(device.pending_irq == 0);
  CHECK(!fifo.configured());
}

void test_svga2_traces_and_no_fifo() {
  // No FIFO memory and no command buffers: no command path, so TRACES = 1 when the device can.
  DeviceConfig c;
  c.fifo_bytes = 0;
  FakeVmwSvgaDevice device(c);
  VmwSvgaRegisterFile registers(Personality::Svga2, device);
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);
  CHECK(!info.has_command_path);
  VmwSvgaSavedRegisters saved;
  const VmwSvgaEnableResult result = enable_device(registers, info, nullptr, false, saved);
  CHECK(result.status == EnableStatus::Ok);
  CHECK(result.traces == 1);
  CHECK(device.reg_value(reg::kRegTraces) == 1);
  CHECK(device.config_done_writes == 0);   // no FIFO: no CONFIG_DONE on SVGA II
  CHECK(read_device_fence(registers, nullptr) == 0);

  // Without the TRACES capability it stays 0.
  DeviceConfig c2 = c;
  c2.capabilities &= ~reg::kCapTraces;
  FakeVmwSvgaDevice device2(c2);
  VmwSvgaRegisterFile registers2(Personality::Svga2, device2);
  CHECK(identify(registers2, nullptr, true, info) == IdentifyStatus::Ok);
  CHECK(enable_device(registers2, info, nullptr, false, saved).traces == 0);
}

void test_fifo_failure_restores() {
  DeviceConfig c;
  c.fifo_bytes = 8 * 1024;   // too small a ring
  FakeVmwSvgaDevice device(c);
  device.reg_ref(reg::kRegEnable) = 1;
  VmwSvgaRegisterFile registers(Personality::Svga2, device);
  FakeDriverTime time;
  VmwSvgaFifo fifo(registers, device.fifo(), time);
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, &device.fifo(), true, info) == IdentifyStatus::Ok);
  VmwSvgaSavedRegisters saved;
  const VmwSvgaEnableResult result = enable_device(registers, info, &fifo, true, saved);
  CHECK(result.status == EnableStatus::FifoFailed);
  CHECK(result.fifo == FifoSetupStatus::TooSmall);
  CHECK(device.reg_value(reg::kRegEnable) == 1);
  CHECK(device.reg_value(reg::kRegConfigDone) == 0);
  CHECK(device.reg_value(reg::kRegTraces) == 0);
}

void test_svga3() {
  DeviceConfig c;
  c.personality = Personality::Svga3;
  c.max_id = reg::kId3;
  c.capabilities = reg::kCapGbobjects | reg::kCapCommandBuffers | reg::kCapCap2Register | reg::kCapIrqmask | reg::kCapTraces;
  c.capabilities2 = reg::kCap2Dx2;
  c.fifo_bytes = 0;
  FakeVmwSvgaDevice device(c);
  device.fence_register = 1234;
  VmwSvgaRegisterFile registers(Personality::Svga3, device);
  FakeDriverTime time;
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);
  const size_t start = device.register_writes.size();
  VmwSvgaSavedRegisters saved;
  const VmwSvgaEnableResult result = enable_device(registers, info, nullptr, false, saved);
  CHECK(result.status == EnableStatus::Ok);
  CHECK(result.fence == 1234);
  CHECK(result.traces == 0);
  const Writes w = filtered(device.register_writes, start, {reg::kRegEnable, reg::kRegTraces, reg::kRegConfigDone});
  const Writes expected = {{reg::kRegEnable, 3}, {reg::kRegTraces, 0}, {reg::kRegConfigDone, 1}};
  CHECK(w == expected);

  // Step 19 with DX2: id, three versions, submit.
  const size_t before_id = device.register_writes.size();
  CHECK(identify_driver(registers, info, 0x0A000000));
  const Writes id = filtered(device.register_writes, before_id,
                             {reg::kRegGuestDriverId, reg::kRegGuestDriverVersion1, reg::kRegGuestDriverVersion2, reg::kRegGuestDriverVersion3});
  const Writes expected_id = {{reg::kRegGuestDriverId, reg::kRegGuestDriverIdUnknown}, {reg::kRegGuestDriverVersion1, 0x0A000000},
                              {reg::kRegGuestDriverVersion2, kDriverVersion},          {reg::kRegGuestDriverVersion3, 0},
                              {reg::kRegGuestDriverId, reg::kRegGuestDriverIdSubmit}};
  CHECK(id == expected_id);

  // A device that never goes idle: the wait gives up at the timeout and the registers are restored all the same.
  device.busy_reads = 0xFFFFFFFF;
  const uint64_t t0 = time.now_us();
  const VmwSvgaDisableResult down = disable_device(registers, info, nullptr, saved, time, 2'000'000);
  CHECK(!down.idle);
  CHECK(time.now_us() - t0 >= 2'000'000);
  CHECK(down.fence == 1234);
  CHECK(device.reg_value(reg::kRegConfigDone) == 0);
  CHECK(device.reg_value(reg::kRegEnable) == 0);
  CHECK(device.reg_value(reg::kRegIrqmask) == 0);
}

void test_dead_device_shutdown() {
  // A device that disappeared: BUSY reads all-ones, the wait ends at the timeout, nothing crashes.
  DeviceConfig c;
  FakeVmwSvgaDevice device(c);
  VmwSvgaRegisterFile registers(Personality::Svga2, device);
  FakeDriverTime time;
  VmwSvgaDeviceInfo info;
  CHECK(identify(registers, nullptr, true, info) == IdentifyStatus::Ok);
  VmwSvgaSavedRegisters saved;
  CHECK(enable_device(registers, info, nullptr, false, saved).status == EnableStatus::Ok);
  device.dead = true;
  CHECK(!wait_device_idle(registers, time, 50'000));
  const VmwSvgaDisableResult down = disable_device(registers, info, nullptr, saved, time, 50'000);
  CHECK(!down.idle);
}

}  // namespace

int main() {
  test_svga2_enable_and_disable();
  test_svga2_traces_and_no_fifo();
  test_fifo_failure_restores();
  test_svga3();
  test_dead_device_shutdown();
  if (g_failed) {
    printf("VmwSvgaEnableTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaEnableTest: all passed\n");
  return 0;
}
