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

// The unit through the driver registry (Vc4V3dRegistration): a Raspberry Pi 3 with the unit's own power path (the firmware mailbox for the V3D domain
// and clock, the PM block for the reset), the same with the platform's resource control, polling, a BCM2835 window, a Cygnus, and start() failing at
// each step - register block, firmware silent or refusing, wrong identification, no PM block, memory running out at every allocation - with
// everything undone (no domain, no clock, no line, no memory). Built twice: with tests/HostThreads.cpp (Vc4V3dRegistrationTest) and with
// tests/KernelStubs.cpp (Vc4V3dRegistrationPumpTest: no thread starts, everything happens in poll()).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include "FakeVc4V3dBoard.hpp"
#include "FakeVc4V3dRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegistration.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using drivertest::FakeVc4V3dBlock;
using drivertest::FakeVc4V3dRig;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool contains(const char* text, const char* part) { return text && strstr(text, part) != nullptr; }
bool logged(const FakeVc4V3dRig& rig, const std::string& line) { return std::find(rig.log.begin(), rig.log.end(), line) != rig.log.end(); }

struct Machine {
  driver::DriverRegistry registry;
  std::unique_ptr<driver::DriverHost> host;
  driver::DriverHost::Started started;

  Machine(FakeVc4V3dRig& rig, bool platform_resources = false) {
    register_vc4_v3d(registry);
    host = std::make_unique<driver::DriverHost>(registry, rig.services(platform_resources));
    started = host->start_platform_devices(rig.bus);
  }
  Vc4V3dInstance* instance() {
    if (host->count() != 1) return nullptr;
    driver::IDriverInstance* i = host->instance(0);
    return i && strcmp(i->name(), "Broadcom VideoCore IV 3D (V3D 2.x)") == 0 ? static_cast<Vc4V3dInstance*>(i) : nullptr;
  }
};

// Everything off and given back once the host is gone.
void expect_all_off(FakeVc4V3dRig& rig) {
  CHECK(rig.firmware.domain_state[11] == 0 && rig.firmware.clock_on == 0);
  CHECK(!rig.grafx_on() && !rig.block.powered());
  CHECK(rig.lines.total_attached() == 0 && rig.resources.all_off());
  CHECK(rig.arena.live_device() == 0 && rig.arena.live_heap() == 0);
  CHECK(rig.pm.bad_password_writes == 0 && rig.bad_messages == 0);
}

// One clear-and-bin job through the started instance, and its fence.
void run_job(FakeVc4V3dRig& rig, Vc4V3dDevice& device) {
  // With real threads the waits sleep in real time, so the model finishes lists on a thread of its own; without, on the fake clock.
  if (device.threaded() && rig.block.completion != FakeVc4V3dBlock::Completion::Thread) rig.block.start_completion_thread();
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  if (!color) return;
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(rig.arena, color, true);
  uint64_t seqno = 0;
  CHECK(job.run(device, &seqno) == SubmitError::None);
  const driver::FenceStatus status = device.wait(seqno, 2'000'000);
  CHECK(status == driver::FenceStatus::Done);
  if (status != driver::FenceStatus::Done) {
    printf("  wait: %d, job error %u\n", static_cast<int>(status), static_cast<unsigned>(device.last_job_error()));
    for (const std::string& line : rig.block.violations()) printf("  violation: %s\n", line.c_str());
    const Vc4V3dStatistics st = device.statistics();
    printf("  hangs %llu resets %llu failed %llu oom %llu powerups %llu lists %zu\n", (unsigned long long)st.hangs, (unsigned long long)st.resets, (unsigned long long)st.jobs_failed, (unsigned long long)st.out_of_memory, (unsigned long long)st.power_ups, rig.block.lists().size());
  }
  const std::vector<FakeVc4V3dBlock::List> lists = rig.block.lists();
  CHECK(lists.size() >= 2);
  // The addresses the threads were given are bus addresses in the SoC's window.
  for (const FakeVc4V3dBlock::List& list : lists) CHECK(list.start >= rig.bus_offset && list.end > list.start);
  CHECK(device.destroy_buffer(color) == BufferError::None);
}

void firmware_path() {
  auto rig = std::make_unique<FakeVc4V3dRig>();
  rig->block.completion = FakeVc4V3dBlock::Completion::Clock;
  {
    Machine machine(*rig);
    CHECK(machine.started.matched == 1 && machine.started.started == 1);
    Vc4V3dInstance* v3d = machine.instance();
    CHECK(v3d != nullptr);
    if (!v3d) return;
    printf("  status: %s\n", v3d->status());
    CHECK(contains(v3d->status(), "running: V3D 2.1, 3 slices of 4 QPUs, interrupts, power by the firmware"));
    CHECK(!contains(v3d->status(), "no reset line") && !contains(v3d->status(), "clock left"));
    CHECK(v3d->power_path() == Vc4V3dInstance::PowerPath::Unit && v3d->has_mailbox() && v3d->has_pm_block());
    CHECK(v3d->window().bus_offset == 0xc0000000 && v3d->window().bytes == 0x3f000000);
    // Section 8: the domain interface is probed, then domain 11 and clock 5 go on, in that order.
    CHECK(logged(*rig, "fw get-domain 23") && logged(*rig, "fw domain 11 1") && logged(*rig, "fw clock 5 1"));
    CHECK(rig->block.powered() && rig->lines.attached(FakeVc4V3dRig::kLine));
    CHECK(rig->block.regs.writes_to(FakeVc4V3dBlock::kBpoa).size() >= 1 && rig->block.regs.writes_to(FakeVc4V3dBlock::kBpos).size() >= 1);
    Vc4V3dDevice& device = v3d->device();
    run_job(*rig, device);
    CHECK(device.statistics().jobs_done == 1);
#if defined(VC4_V3D_GRAPHICS_DEVICE)
    // The unit's IGraphicsDevice on the started device, with its built-in programs validated.
    graphics::IGraphicsDevice* gd = v3d->graphics_device();
    CHECK(gd != nullptr && gd->info().kind == graphics::DeviceKind::Gpu && gd->create_command_buffer() != nullptr);
#endif

    // Autosuspend (section 15): 40 ms after the last job the clock and then the domain go off.
    rig->time.advance(kAutosuspendUs + kHousekeepingUs);
    device.poll();
    CHECK(!rig->block.powered() && rig->firmware.domain_state[11] == 0 && rig->firmware.clock_on == 0);

    // A hang is reset through the PM block (the reset line of a Pi tree): the V3D sub-domain off and on, the ASB bridges around it.
    if (!device.threaded()) {
      rig->log.clear();
      rig->block.hang(0);
      Vc4V3dBuffer* color = nullptr;
      CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
      drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(rig->arena, color, true);
      uint64_t seqno = 0;
      CHECK(job.run(device, &seqno) == SubmitError::None);
      CHECK(device.wait(seqno, 5'000'000) == driver::FenceStatus::Done);   // binned again after the reset
      CHECK(device.statistics().hangs == 1 && device.statistics().resets == 1 && device.statistics().reset_failures == 0);
      CHECK(logged(*rig, "slave stop") && logged(*rig, "master stop") && logged(*rig, "master go") && logged(*rig, "slave go"));
      CHECK(rig->pm.grafx() & (1u << 6));   // V3DRSTN set again
      CHECK(device.destroy_buffer(color) == BufferError::None);
    }

    // System sleep and wake through the host.
    CHECK(machine.host->suspend_all() == 1);
    CHECK(contains(v3d->status(), "suspended") && !rig->block.powered() && rig->firmware.domain_state[11] == 0);
    CHECK(machine.host->resume_all() == 1);
    CHECK(contains(v3d->status(), "running: resumed"));
    run_job(*rig, device);
    machine.host->stop_all();
    CHECK(machine.host->count() == 0);   // (stop_all drops the instances)
    const std::vector<std::string> v = rig->block.violations();
    for (const std::string& line : v) printf("  violation: %s\n", line.c_str());
    CHECK(v.empty());
  }
  expect_all_off(*rig);
}

void platform_path() {
  auto rig = std::make_unique<FakeVc4V3dRig>();
  rig->block.completion = FakeVc4V3dBlock::Completion::Clock;
  {
    Machine machine(*rig, true);
    Vc4V3dInstance* v3d = machine.instance();
    CHECK(v3d != nullptr);
    if (!v3d) return;
    CHECK(contains(v3d->status(), "power by the platform") && v3d->power_path() == Vc4V3dInstance::PowerPath::Platform);
    CHECK(!v3d->has_mailbox() && !v3d->has_pm_block() && rig->log.empty());   // nothing of the unit's own power path was touched
    CHECK(rig->platform_domain == 1 && rig->platform_clock == 1 && rig->block.powered());
    run_job(*rig, v3d->device());
    machine.host->stop_all();
  }
  expect_all_off(*rig);
}

void polled() {
  auto rig = std::make_unique<FakeVc4V3dRig>();
  rig->lines.refuse_attach = true;
  rig->block.completion = FakeVc4V3dBlock::Completion::Clock;
  {
    Machine machine(*rig);
    Vc4V3dInstance* v3d = machine.instance();
    CHECK(v3d && contains(v3d->status(), ", polled,") && !v3d->device().interrupt_driven());
    if (v3d) run_job(*rig, v3d->device());
  }
  expect_all_off(*rig);
}

void bcm2835_window() {
  auto rig = std::make_unique<FakeVc4V3dRig>();
  rig->set_soc("brcm,bcm2835", 0x40000000);
  rig->block.completion = FakeVc4V3dBlock::Completion::Clock;
  {
    Machine machine(*rig);
    Vc4V3dInstance* v3d = machine.instance();
    CHECK(v3d && v3d->window().bus_offset == 0x40000000 && v3d->window().bytes == 0x20000000);
    if (v3d) run_job(*rig, v3d->device());
  }
  expect_all_off(*rig);
}

void cygnus() {
  {
    auto rig = std::make_unique<FakeVc4V3dRig>(true);
    rig->power_cygnus();
    rig->block.completion = FakeVc4V3dBlock::Completion::Clock;
    {
      Machine machine(*rig);
      Vc4V3dInstance* v3d = machine.instance();
      CHECK(v3d != nullptr);
      if (v3d) {
        printf("  status: %s\n", v3d->status());
        CHECK(contains(v3d->status(), "running: V3D 2.6") && contains(v3d->status(), "power left as the firmware set it"));
        CHECK(contains(v3d->status(), "no reset line") && contains(v3d->status(), "clock left to the firmware"));
        CHECK(v3d->power_path() == Vc4V3dInstance::PowerPath::Untouched && v3d->window().bus_offset == 0);
        run_job(*rig, v3d->device());
      }
    }
    CHECK(rig->lines.total_attached() == 0 && rig->arena.live_device() == 0 && rig->arena.live_heap() == 0);
  }
  {
    // A Cygnus node over a V3D 2.1: the version the compatible implies does not match.
    auto rig = std::make_unique<FakeVc4V3dRig>(true);
    rig->block.regs.define(FakeVc4V3dBlock::kIdent1).reset_value(0x00102431);
    rig->power_cygnus();
    driver::DriverRegistry registry;
    register_vc4_v3d(registry);
    driver::DriverHost host(registry, rig->services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig->bus);
    CHECK(started.matched == 1 && started.started == 0 && host.count() == 0);
    CHECK(rig->lines.total_attached() == 0);
  }
}

// start() through the instance itself, so that the status of a failed start can be read.
struct Direct {
  driver::DriverBindContext context;
  std::unique_ptr<Vc4V3dInstance> instance;
  Direct(FakeVc4V3dRig& rig, bool platform_resources = false) {
    context.services = rig.services(platform_resources);
    context.platform_device = rig.bus.device(rig.v3d_node);
    instance = std::make_unique<Vc4V3dInstance>(context);
  }
};

void start_failures() {
  {
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->lend_v3d = false;
    {
      Direct d(*rig);
      CHECK(!d.instance->start() && contains(d.instance->status(), "register block could not be mapped"));
    }
    expect_all_off(*rig);
  }
  {
    // The firmware does not answer: no domain interface, so the PM block powers GRAFX; its V3D sequence needs the firmware clock, which fails.
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->mailbox_answers = false;
    {
      Direct d(*rig);
      CHECK(!d.instance->start());
      printf("  status: %s\n", d.instance->status());
      CHECK(contains(d.instance->status(), "no power"));
      CHECK((rig->pm.grafx() & 0x65) == 0);   // GRAFX switched off again: POWUP, ISPOW, ISFUNC and V3DRSTN clear (INRUSH stays)
    }
    expect_all_off(*rig);
  }
  {
    // The firmware refuses SET_DOMAIN_STATE.
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->firmware.refuse_domain = true;
    {
      Direct d(*rig);
      CHECK(!d.instance->start() && contains(d.instance->status(), "no power"));
    }
    CHECK(rig->firmware.clock_on == 0 && rig->lines.total_attached() == 0 && rig->arena.live_device() == 0 && rig->arena.live_heap() == 0);
  }
  {
    // The clock does not come on (the answer says "does not exist").
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->firmware.clock_missing = true;
    {
      Direct d(*rig);
      CHECK(!d.instance->start() && contains(d.instance->status(), "no power"));
    }
    expect_all_off(*rig);
  }
  {
    // IDENT0 is not V3D's: the power is dropped again (section 7 step 5).
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->block.regs.define(FakeVc4V3dBlock::kIdent0).reset_value(0x12345678);
    {
      Direct d(*rig);
      CHECK(!d.instance->start() && contains(d.instance->status(), "does not identify as V3D 2.1"));
      CHECK(logged(*rig, "fw domain 11 1") && logged(*rig, "fw domain 11 0"));
    }
    expect_all_off(*rig);
  }
  {
    // The platform's power domain fails.
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->resources.fail("power_on", "", driver::ResourceStatus::Failed);
    {
      Direct d(*rig, true);
      CHECK(!d.instance->start() && contains(d.instance->status(), "no power: the platform"));
    }
    expect_all_off(*rig);
  }
  {
    // No PM block (its windows are not lent): the firmware powers the block, and a hang cannot be reset.
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->lend_pm = false;
    {
      Direct d(*rig);
      CHECK(d.instance->start());
      CHECK(!d.instance->has_pm_block() && contains(d.instance->status(), "power by the firmware") && contains(d.instance->status(), "no reset line"));
      d.instance->stop();
    }
    expect_all_off(*rig);
  }
  {
    // A provider whose second window is not the ASB (BRDG_ID wrong): not used as the PM block.
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->pm.asb.define(reg::kAsbBridgeId).reset_value(0);
    {
      Direct d(*rig);
      CHECK(d.instance->start() && !d.instance->has_pm_block());
      CHECK(rig->pm.asb.writes().empty() && rig->pm.pm.writes().empty());
      d.instance->stop();
    }
    expect_all_off(*rig);
  }
  {
    // No mailbox and no lent resource control: the PM block cannot pulse the clock, nothing powers the block, and IDENT0 reads all-ones.
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->lend_mailbox = false;
    {
      Direct d(*rig);
      CHECK(!d.instance->start() && !d.instance->has_mailbox());
      printf("  status: %s\n", d.instance->status());
      CHECK(contains(d.instance->status(), "does not identify"));
    }
    expect_all_off(*rig);
  }
}

void allocation_failures() {
  uint32_t n = 0;
  for (; n < 200; ++n) {
    auto rig = std::make_unique<FakeVc4V3dRig>();
    rig->arena.fail_after(n);
    bool started;
    {
      Machine machine(*rig);
      started = machine.started.started == 1;
      if (started) {
        Vc4V3dInstance* v3d = machine.instance();
        CHECK(v3d && contains(v3d->status(), "running"));
      }
      rig->arena.clear_failures();
    }
    expect_all_off(*rig);
    if (started) break;
  }
  CHECK(n > 3 && n < 200);   // (the instance, the mailbox, the power path and the device all allocate)
}

}  // namespace

int main() {
  firmware_path();
  platform_path();
  polled();
  bcm2835_window();
  cygnus();
  start_failures();
  allocation_failures();
  if (g_failed) {
    printf("Vc4V3dRegistrationTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("Vc4V3dRegistrationTest: all passed\n");
  return 0;
}
