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

// MSI-X of the virtio-gpu PCI function (docs/Hardware/Virtual/VirtioGpu.md sections 4 "Interrupts" and 14) against tests/FakeVgpuDevice.hpp:
// the kernel's PciMsix programs the model's table through VgpuPciMessages, the device takes a vector for configuration changes and one per
// queue (or one for both queues), completions and display changes arrive as messages and the ISR byte is never read; every fallback (no
// capability, a table or a line supply too small, attach refused, the device refusing a queue vector, an APIC id that does not fit), and
// teardown, suspend and resume with the same lines.
#include <stdint.h>
#include <stdio.h>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeVgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransport.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Fake = FakeVgpuDevice;
using Mode = VgpuDevice::InterruptMode;

// One PCI machine: the model, its windows lent to the transport, the kernel's MSI-X target over the model's configuration space and table.
struct Rig {
  DmaArena memory;
  Fake fake{memory};
  FakeDriverTime time;
  FakeInterruptLines lines;
  driver::DriverServices services;
  Optional<VgpuPciTransport> pci;
  Optional<VgpuPciMessages> messages;
  explicit Rig(uint64_t destination = 0) {
    // FakeInterruptLines hands out lines from 1000 with vector 0x40 + (number - 1000); a message's data word is that vector.
    fake.raise_message = [this](uint32_t data) { (void)lines.raise(1000 + (data - 0x40)); };
    services.allocator = &memory;
    services.time = &time;
    services.pci = &fake.pci();
    services.register_spaces = &fake.spaces();
    pci.emplace(services, fake.pci_info());
    messages.emplace(fake.pci(), fake.mapper(), fake.pci_info().address, destination);
  }
  VgpuDevice::Settings settings() {
    VgpuDevice::Settings s;
    s.allocator = &memory;
    s.time = &time;
    s.interrupts = &lines;
    s.messages = &messages.value();
    return s;
  }
  uint32_t isr_reads() {
    uint32_t n = 0;
    for (const Fake::Access& a : fake.accesses()) n += a.window == "isr" && !a.write;
    return n;
  }
};

bool no_violations(Fake& fake) {
  const std::vector<std::string> v = fake.violations();
  for (const std::string& s : v) printf("  device model: %s\n", s.c_str());
  return v.empty();
}

void test_per_queue() {
  Rig rig;
  CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
  CHECK(rig.messages.value().message_slots() == 3);
  VgpuDevice device(rig.pci.value(), rig.settings());
  rig.fake.clear_accesses();
  CHECK(device.start());
  CHECK(device.interrupt_mode() == Mode::MsixPerQueue);
  CHECK(device.interrupts_attached());
  CHECK(rig.fake.msix_enabled());
  CHECK(rig.fake.config_vector() == 0);
  CHECK(rig.fake.queue_vector(0) == 1);
  CHECK(rig.fake.queue_vector(1) == 2);
  CHECK(rig.lines.attached(1000) == 1 && rig.lines.attached(1001) == 1 && rig.lines.attached(1002) == 1);
  // Bring-up (display information, EDID) completed through messages on the control queue's vector; the ISR was never read.
  CHECK(rig.fake.messages_sent() > 0);
  CHECK(rig.lines.raised(1001) > 0);
  CHECK(rig.isr_reads() == 0);
  // A display change arrives on the configuration vector and is handled (events_clear written).
  const uint32_t events_before = device.config_events();
  rig.fake.scanouts[0].width = 1920;
  rig.fake.scanouts[0].height = 1080;
  rig.fake.display_event();
  for (int i = 0; i < 2000 && rig.fake.events_cleared() == 0; ++i) {
    device.poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(rig.lines.raised(1000) == 1);
  CHECK(rig.fake.events_cleared() == 1);
  CHECK(device.config_events() == events_before + 1);
  VgpuScanout s;
  CHECK(device.scanout(0, &s) && s.width == 1920 && s.height == 1080);
  CHECK(rig.isr_reads() == 0);
  CHECK(rig.lines.unhandled(1000) == 0 && rig.lines.unhandled(1001) == 0);
  device.stop();
  CHECK(!rig.fake.msix_enabled());
  CHECK(rig.lines.total_attached() == 0);
  CHECK(device.interrupt_mode() == Mode::Polling);
  CHECK(rig.fake.status() == 0);
  CHECK(no_violations(rig.fake));
  CHECK(rig.memory.live_device_allocations() == 0);
}

void test_shared_queue_vector() {
  {
    // A table of two entries: configuration on entry 0, both queues on entry 1.
    Rig rig;
    rig.fake.msix_entries = 2;
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    CHECK(device.interrupt_mode() == Mode::MsixSharedQueue);
    CHECK(rig.fake.config_vector() == 0 && rig.fake.queue_vector(0) == 1 && rig.fake.queue_vector(1) == 1);
    CHECK(rig.lines.attached(1000) == 1 && rig.lines.attached(1001) == 1 && rig.lines.attached(1002) == 0);
    CHECK(rig.isr_reads() == 0);
    device.stop();
    CHECK(rig.lines.total_attached() == 0);
    CHECK(no_violations(rig.fake));
  }
  {
    // Three entries but only two lines left: shared too.
    Rig rig;
    rig.lines.message_lines_left = 2;
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    CHECK(device.interrupt_mode() == Mode::MsixSharedQueue);
    device.stop();
  }
}

// Every case where MSI-X cannot be used ends in polling the ISR, with MSI-X left off and nothing attached.
void test_fallbacks() {
  auto polled = [](Rig& rig, VgpuDevice& device) {
    CHECK(device.interrupt_mode() == Mode::Polling);
    CHECK(!device.interrupts_attached());
    CHECK(!rig.fake.msix_enabled());
    CHECK(rig.lines.total_attached() == 0);
    CHECK(rig.fake.config_vector() == 0xFFFF && rig.fake.queue_vector(0) == 0xFFFF && rig.fake.queue_vector(1) == 0xFFFF);
    device.poll();   // polling: the wait loops' idle hook reads the ISR byte
    CHECK(rig.isr_reads() > 0);
    VgpuScanout s;
    CHECK(device.scanout(0, &s) && s.width == 1280);
  };
  {
    Rig rig;
    rig.fake.msix_entries = 0;   // no capability
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    CHECK(rig.messages.value().message_slots() == 0);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    polled(rig, device);
    CHECK(rig.lines.message_lines_left == 8);   // nothing allocated for nothing
  }
  {
    Rig rig;
    rig.fake.msix_entries = 1;   // one entry is not enough for configuration and queues
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    polled(rig, device);
  }
  {
    Rig rig;
    rig.lines.message_lines_left = 1;
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    polled(rig, device);
  }
  {
    Rig rig;
    rig.lines.refuse_attach = true;
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    polled(rig, device);
  }
  {
    Rig rig(0x100);   // an APIC id beyond physical destination mode
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    polled(rig, device);
  }
  {
    // The device takes the configuration vector but answers 0xffff for a queue's: the bring-up starts again without MSI-X.
    Rig rig;
    rig.fake.refuse_queue_vectors = true;
    CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
    VgpuDevice device(rig.pci.value(), rig.settings());
    CHECK(device.start());
    polled(rig, device);
    CHECK(rig.fake.resets() >= 3);   // first attempt, its failure, the second attempt
    CHECK(no_violations(rig.fake));
    device.stop();
    CHECK(rig.memory.live_device_allocations() == 0);
  }
}

void test_suspend_resume() {
  Rig rig;
  CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
  VgpuDevice device(rig.pci.value(), rig.settings());
  CHECK(device.start());
  CHECK(rig.lines.message_lines_left == 5);
  CHECK(device.suspend());
  CHECK(!rig.fake.msix_enabled());
  CHECK(rig.lines.total_attached() == 0);
  CHECK(device.resume());
  // The same three lines again (they cannot be given back, so none are taken anew).
  CHECK(rig.lines.message_lines_left == 5);
  CHECK(device.interrupt_mode() == Mode::MsixPerQueue);
  CHECK(rig.fake.config_vector() == 0 && rig.fake.queue_vector(0) == 1 && rig.fake.queue_vector(1) == 2);
  CHECK(rig.lines.attached(1000) == 1 && rig.lines.attached(1001) == 1 && rig.lines.attached(1002) == 1);
  CHECK(device.refresh_display());
  CHECK(rig.isr_reads() == 0);
  device.stop();
  CHECK(rig.lines.total_attached() == 0);
  CHECK(no_violations(rig.fake));
}

// A message whose table entry the kernel masked is not sent; the unit's own wait loops still reap the answer.
void test_masked_entry_still_completes() {
  Rig rig;
  CHECK(rig.pci.value().open() == VgpuPciTransport::Open::Ok);
  VgpuDevice device(rig.pci.value(), rig.settings());
  CHECK(device.start());
  rig.messages.value().clear_messages();   // MSI-X off behind the device's back: its vectors become unusable
  CHECK(device.refresh_display());           // answered all the same: wait loops reap the used ring
  device.stop();
  CHECK(no_violations(rig.fake));
}

}  // namespace

int main() {
  test_per_queue();
  test_shared_queue_vector();
  test_fallbacks();
  test_suspend_resume();
  test_masked_entry_still_completes();
  if (g_failed) {
    printf("VgpuMsixTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VgpuMsixTest: all passed\n");
  return 0;
}
