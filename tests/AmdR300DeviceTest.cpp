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

// The device of the R300 unit (AMD/R300/AmdR300Device) on the board model of tests/FakeAmdR300Board.hpp: docs/Hardware/AMD/R300.md 7.1
// (cold start in order, the BIOS read through the expansion ROM, posting, sizing, the GART table and the CP buffers), 7.2 (the start-up
// sequence of every group, with the order rules of the R400 group and the bus-master steps), 7.7 (shutdown, suspend) and resume, 10.5
// and 10.6 (indirect buffers and fences executed by the CP model through the GART the driver programmed), 14 (the message line, the
// MSI re-arm, and the polling fallback), 15.3 (lock-up detection and recovery), and the failure paths: every one leaves the board as it
// was (nothing allocated, CP and GART off, no line attached, the PCI command register restored), including an allocation failure at
// every step. The threaded case runs submitters and waiters against interrupts and was also built with -fsanitize=thread. Built with
// tests/KernelStubs.cpp and AMD_R300_PUMP (AmdR300DevicePumpTest) the fence work has no thread and runs from the device's wait loops.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdR300Board.hpp"
#include "FakeAmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300BiosSources.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Device.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;
namespace at = amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

std::vector<uint8_t> atom_rom(uint16_t device) {
  at::ImageBuilder b;
  std::vector<uint8_t> firmware(89 - 4, 0);
  auto u32 = [&](uint32_t off, uint32_t v) { for (int i = 0; i < 4; ++i) firmware.at(off - 4 + i) = static_cast<uint8_t>(v >> (8 * i)); };
  auto u16 = [&](uint32_t off, uint32_t v) { firmware.at(off - 4) = static_cast<uint8_t>(v), firmware.at(off - 3) = static_cast<uint8_t>(v >> 8); };
  u32(0x08, 50000), u32(0x0C, 40000), u32(0x18, 110000), u32(0x1C, 120000), u32(0x20, 130000), u32(0x38, 50000);
  u16(0x3C, 1000), u16(0x3E, 3000), u16(0x42, 1100), u16(0x44, 3100), u16(0x46, 40000), u16(0x4A, 2000), u16(0x4C, 4000), u16(0x52, 2700);
  (void)b.data(hardware::amd_atom::data::kFirmwareInfo, firmware, 1, 4);
  // ASIC_Init: REG[0x100] = PS[0] (the default engine clock), so a test can see that it ran.
  (void)b.command(0, {at::kMove + at::kDReg, at::attr(at::kSPs), 0x00, 0x01, 0, at::kEot}, 0, 64);
  std::vector<uint8_t> out = b.build();
  out[0x18] = 0xC0, out[0x19] = 0x01;
  out[0x1C0] = 'P', out[0x1C1] = 'C', out[0x1C2] = 'I', out[0x1C3] = 'R';
  out[0x1C0 + 0x14] = 0;
  return finish_rom(out, device);
}

std::vector<uint8_t> combios_rom(uint16_t device) { return finish_rom(CombiosRomBuilder().image, device); }

std::vector<uint8_t> rom_for(uint16_t device) {
  AmdR300Chip chip;
  BusFacts bus;
  if (!AmdR300Chip::identify(device, bus, &chip)) return {};
  return chip.avivo() || chip.group() == Group::R400 ? atom_rom(device) : combios_rom(device);
}

FakeAmdR300Board::Config config(uint16_t device, bool pcie, bool msi = false) {
  FakeAmdR300Board::Config c;
  c.device = device;
  c.pcie = pcie;
  c.msi = msi;
  c.rom = rom_for(device);
  return c;
}

// The device with the board's kernel-side BIOS sources, as the instance builds them.
struct Rig {
  explicit Rig(const FakeAmdR300Board::Config& c, bool use_interrupts = true, uint64_t fence_timeout_us = 10'000'000)
      : board(c), sources(source_config()), device(board.chip(), environment(use_interrupts, fence_timeout_us)) {
    board.attach(&device);
  }
  AmdR300BiosSources::Config source_config() {
    AmdR300BiosSources::Config s;
    s.pci = &board.pci;
    s.function = board.info().address;
    s.vendor_id = 0x1002;
    s.device_id = board.info().device_id;
    s.mapper = &board;
    s.aperture = ConstByteView(board.aperture().data(), board.aperture().size());
    return s;
  }
  DeviceEnvironment environment(bool use_interrupts, uint64_t fence_timeout_us) {
    DeviceEnvironment e = board.environment(&sources);
    e.options.use_interrupts = use_interrupts;
    e.options.fence_timeout_us = fence_timeout_us;
    return e;
  }
  uint32_t writes_to(uint32_t reg) const { return static_cast<uint32_t>(board.mmio.writes_to(reg).size()); }
  bool cp_wrote(uint32_t reg, uint32_t value) const {
    for (const auto& w : board.cp.cp_writes()) if (w.first == reg && w.second == value) return true;
    return false;
  }
  int64_t first_write(uint32_t reg, uint32_t value_mask = 0, uint32_t value = 0) const {
    const std::vector<RegisterModel::Write> writes = board.mmio.writes();
    for (size_t i = 0; i < writes.size(); ++i) {
      if (writes[i].offset == reg && (writes[i].value & value_mask) == value) return static_cast<int64_t>(i);
    }
    return -1;
  }
  bool fence_round_trip() {
    uint64_t fence = 0;
    if (!device.emit_fence(&fence)) return false;
    return device.wait_fence(fence, 1'000'000) == ar::FenceWait::Done && device.last_fence_completed() >= fence;
  }
  // An indirect buffer in the GTT that writes `value` to scratch register 6 (unused by the device).
  bool indirect_buffer_writes(uint32_t value) {
    GpuBuffer ib;
    if (device.buffers().create(Domain::Gtt, 4096, 4096, &ib) != BufferStatus::Ok) return false;
    const uint32_t words[8] = {packet::type0(0x15E0 + 6 * 4, 1), value, packet::kType2, packet::kType2,
                               packet::kType2, packet::kType2, packet::kType2, packet::kType2};
    memcpy(ib.cpu.data(), words, sizeof(words));
    uint64_t fence = 0;
    const bool submitted = device.submit_indirect_buffer(ib.gpu_address, 8, &fence);
    const bool done = submitted && device.wait_fence(fence, 1'000'000) == ar::FenceWait::Done;
    device.buffers().destroy(ib);
    return done && board.mmio.peek(0x15E0 + 6 * 4) == value;
  }

  FakeAmdR300Board board;
  AmdR300BiosSources sources;
  AmdR300Device device;
};

void check_stopped(Rig& rig, uint32_t command_before) {
  CHECK(!rig.device.running() && !rig.device.interrupt_attached());
  CHECK(rig.board.arena.live_device_allocations() == 0);
  CHECK(rig.board.mmio.peek(0x0740) == 0 && rig.board.mmio.peek(0x0744) == 0);   // CP_CSQ_CNTL, CP_CSQ_MODE: CP off
  CHECK(rig.board.mmio.peek(0x0040) == 0);                                        // GEN_INT_CNTL: interrupts off
  CHECK((rig.board.pci.dword(0x04) & 0x6u) == (command_before & 0x6u));
  CHECK(rig.board.lines.total_attached() == 0);
}

void test_groups() {
  struct Case {
    uint16_t device;
    bool pcie;
    Group group;
    GartKind gart;
  };
  const Case cases[] = {
      {0x4E44, false, Group::R300, GartKind::Pci},   {0x5B60, true, Group::R300, GartKind::Pcie},  {0x4A49, false, Group::R400, GartKind::Pci},
      {0x5548, true, Group::R400, GartKind::Pcie},   {0x5954, true, Group::Rs400, GartKind::Chipset}, {0x7140, true, Group::Rv515, GartKind::Pcie},
      {0x7100, true, Group::R520, GartKind::Pcie},   {0x793F, true, Group::Rs600, GartKind::Rs600}, {0x791E, true, Group::Rs690, GartKind::Chipset},
  };
  for (const Case& c : cases) {
    Rig rig(config(c.device, c.pcie));
    CHECK(rig.board.chip().group() == c.group && rig.board.chip().gart_kind() == c.gart);
    const uint32_t command = rig.board.pci.dword(0x04);
    const DeviceError error = rig.device.start();
    if (error != DeviceError::None) printf("  device %04X: %s\n", c.device, device_error_name(error));
    CHECK(error == DeviceError::None && rig.device.running() && strcmp(rig.device.status(), "running") == 0);
    CHECK(rig.device.bios_present());
    if (rig.device.memory().real_size != (32u << 20) || rig.device.layout().gtt_size != (32u << 20)) printf("  %04X real %llu gtt %llu\n", c.device, (unsigned long long)rig.device.memory().real_size, (unsigned long long)rig.device.layout().gtt_size);
    CHECK(rig.device.memory().real_size == (32u << 20) && rig.device.layout().gtt_size == (32u << 20));
    CHECK((rig.board.pci.dword(0x04) & 0x6u) == 0x6u);   // memory decode and bus mastering
    CHECK(rig.fence_round_trip());
    CHECK(rig.indirect_buffer_writes(0x12345678u + c.device));
    CHECK(rig.board.cp.executed_ibs() >= 2 && rig.board.cp.faults() == 0 && rig.board.faults() == 0);
    CHECK(!rig.device.interrupt_attached());   // no MSI capability on this board: polled
    rig.device.stop();
    check_stopped(rig, command);
  }
}


// 7.2: the order of the steps per group, the bus-master writes, HOST_PATH_CNTL, the ring start, the R420 resync.
void test_order() {
  {  // R300 on PCI: common clear, MC program, GPU init, BUS_CNTL bit 6, PCI GART, CP.
    Rig rig(config(0x4E44, false));
    rig.board.mmio.poke(0x0030, 1u << 6);   // BUS_CNTL: bus mastering disabled by the firmware
    rig.board.mmio.poke(0x0130, 0x00000123);
    CHECK(rig.device.start() == DeviceError::None);
    const int64_t clear = rig.first_write(0x0420), mc = rig.first_write(0x0148), tile = rig.first_write(0x4018);
    const int64_t bus = rig.first_write(0x0030, 1u << 6, 0), gart = rig.first_write(0x01D0, 1u, 1u), ring = rig.first_write(0x0704);
    CHECK(clear >= 0 && mc > clear && tile > mc && bus > tile && gart > bus && ring > gart);
    CHECK((rig.board.mmio.peek(0x0030) & (1u << 6)) == 0);
    CHECK(rig.device.host_path_cntl() == rig.board.mmio.peek(0x0130));
    CHECK(rig.cp_wrote(0x1724, 0x33));                         // 7.6 step 1, from the ring
    CHECK(rig.cp_wrote(0x4018, rig.device.gpu_init().tile_config));
    CHECK(rig.fence_round_trip());
    // 10.6: the fence invalidates the host read buffer with the saved value.
    CHECK(rig.cp_wrote(0x0130, rig.device.host_path_cntl() | (1u << 27)) && rig.cp_wrote(0x0130, rig.device.host_path_cntl()));
    CHECK(rig.first_write(0x0778) < 0 && !rig.cp_wrote(0x0778, 0x15E0 + 8));   // no resync outside the R400 group
  }
  {  // R420 on PCI: the GART before the pipe init, BUS_CNTL bit 6 once at load (not again on resume), the CP resync, DC_FINISH at suspend.
    Rig rig(config(0x4A49, false));
    rig.board.mmio.poke(0x0030, 1u << 6);
    CHECK(rig.device.start() == DeviceError::None);
    const int64_t gart = rig.first_write(0x01D0, 1u, 1u), tile = rig.first_write(0x4018), ga = rig.first_write(0x4274);
    CHECK(gart >= 0 && ga > gart && tile > gart);
    CHECK((rig.board.mmio.peek(0x0030) & (1u << 6)) == 0);
    bool resync = false;
    for (const auto& w : rig.board.cp.cp_writes()) resync |= w.first == 0x0778;
    CHECK(resync);
    rig.board.mmio.poke(0x0030, 1u << 6);
    CHECK(rig.device.suspend());
    CHECK(rig.cp_wrote(0x4E4C, 1u << 4));                      // 7.7 step 1
    CHECK(rig.device.resume() == DeviceError::None);
    CHECK((rig.board.mmio.peek(0x0030) & (1u << 6)) != 0);      // not written again on resume
    CHECK(rig.fence_round_trip());
  }
  {  // RS480: BUS_CNTL after the GPU init and again inside the chipset GART enable.
    Rig rig(config(0x5954, true));
    rig.board.mmio.poke(0x0030, 1u << 6);
    CHECK(rig.device.start() == DeviceError::None);
    const int64_t tile = rig.first_write(0x4018), bus = rig.first_write(0x0030, 1u << 6, 0);
    CHECK(tile >= 0 && bus > tile && rig.writes_to(0x0030) >= 2);
  }
  {  // RV515: no common clear (AVIVO display), the R500 ring start (no GB_TILE_CONFIG, VAP_INDEX_OFFSET and 0x20C8 written).
    Rig rig(config(0x7140, true));
    CHECK(rig.device.start() == DeviceError::None);
    CHECK(rig.first_write(0x0420) < 0 && rig.first_write(0x0C40) < 0);
    CHECK(rig.cp_wrote(0x208C, 0) && rig.cp_wrote(0x20C8, 0) && !rig.cp_wrote(0x4018, rig.device.gpu_init().tile_config));
  }
}

// 14 with a message line: MSI programmed and enabled, the line attached, the fence completed by the interrupt, the re-arm of each form.
void test_message_interrupts() {
  struct Case {
    uint16_t device;
    uint32_t rearm_reg, rearm_bit;
  };
  const Case cases[] = {{0x7140, 0x0160, 1u << 0}, {0x5B60, 0x0160, 1u << 0}, {0x5954, 0x01D0, 1u << 3}, {0x791E, 0x0030, 1u << 20}};
  for (const Case& c : cases) {
    Rig rig(config(c.device, true, true));
    CHECK(rig.device.start() == DeviceError::None);
    CHECK(rig.device.interrupt_attached() && rig.device.msi());
    CHECK((rig.board.pci.dword(0x80) & (1u << 16)) != 0);                  // MSI enable in the message control
    CHECK(rig.board.pci.dword(0x84) == 0xFEE00000u);                        // destination core 0
    CHECK(rig.board.lines.attached(rig.device.interrupt_line()) == 1);
    CHECK((rig.board.mmio.peek(0x0040) & (1u << 25)) != 0);                // the software interrupt enabled
    CHECK(rig.fence_round_trip());
    CHECK(rig.board.software_interrupts() >= 1 && rig.device.irq().fence_interrupts() >= 1);
    CHECK(rig.board.lines.raised(rig.device.interrupt_line()) >= 1);
    const std::vector<uint64_t> rearm = rig.board.mmio.writes_to(c.rearm_reg);
    bool set = false;
    for (uint64_t v : rearm) set |= (v & c.rearm_bit) != 0;
    CHECK(set);
    rig.device.stop();
    CHECK((rig.board.pci.dword(0x80) & (1u << 16)) == 0 && rig.board.lines.total_attached() == 0);
    CHECK(rig.board.arena.live_device_allocations() == 0);
  }
  {  // The platform refuses the line: MSI switched off again, the device polls.
    Rig rig(config(0x7140, true, true));
    rig.board.lines.refuse_attach = true;
    CHECK(rig.device.start() == DeviceError::None);
    CHECK(!rig.device.interrupt_attached() && !rig.device.msi() && (rig.board.pci.dword(0x80) & (1u << 16)) == 0);
    CHECK(rig.fence_round_trip() && rig.indirect_buffer_writes(7));
  }
  {  // No message lines left, and interrupts not wanted: polled.
    Rig none(config(0x7140, true, true));
    none.board.lines.message_lines_left = 0;
    CHECK(none.device.start() == DeviceError::None && !none.device.interrupt_attached() && none.fence_round_trip());
    Rig off(config(0x7140, true, true), false);
    CHECK(off.device.start() == DeviceError::None && !off.device.interrupt_attached() && off.fence_round_trip());
  }
}

// 7.7 and the head of 7.2: suspend stops the CP, the interrupts and the GART; resume brings the GART table back from its shadow (a
// PCIE table in video memory lost its contents) and runs the sequence again.
void test_suspend_resume() {
  for (uint16_t device : {uint16_t{0x5B60}, uint16_t{0x4E44}, uint16_t{0x793F}, uint16_t{0x791E}}) {
    Rig rig(config(device, device != 0x4E44, true));
    CHECK(rig.device.start() == DeviceError::None && rig.fence_round_trip());
    uint64_t fence = 0;
    CHECK(rig.device.emit_fence(&fence));
    CHECK(rig.device.suspend() && !rig.device.running());
    CHECK(rig.device.last_fence_completed() >= fence);             // drained before the sleep
    CHECK(rig.board.mmio.peek(0x0740) == 0 && rig.board.mmio.peek(0x0040) == 0 && !rig.device.gart()->enabled());
    std::vector<uint8_t> lost(rig.board.aperture().size(), 0);
    memcpy(rig.board.aperture().data(), lost.data(), lost.size());  // video memory forgot everything
    rig.board.pci.set_dword(0x04, 0x0003);                          // and the firmware turned bus mastering off
    CHECK(rig.device.resume() == DeviceError::None && rig.device.running());
    CHECK((rig.board.pci.dword(0x04) & 0x4u) != 0);
    CHECK(rig.fence_round_trip() && rig.indirect_buffer_writes(0xABCD0000u | device));
    CHECK(rig.board.cp.faults() == 0);
    CHECK(rig.device.resume() == DeviceError::None);                // not suspended: nothing to do
  }
}

// 15.3: a CP that stops while the engine is busy is found by the fence wait; recovery fails the lost work and starts again.
void test_lockup_and_recover() {
  Rig rig(config(0x4E44, false), true, 2000);
  CHECK(rig.device.start() == DeviceError::None);
  rig.board.cp.set_hung(true);
  rig.board.mmio.poke(0x0E40, 64 | (1u << 31));   // GUI active: the engine is still busy
  uint64_t fence = 0;
  CHECK(rig.device.emit_fence(&fence));
  CHECK(rig.device.wait_fence(fence, 1'000'000) == ar::FenceWait::Deadlock);
  rig.board.cp.set_hung(false);
  CHECK(rig.device.recover() == DeviceError::None && rig.device.running());
  rig.board.mmio.poke(0x0E40, 64);
  CHECK(rig.device.wait_fence(fence, 1000) == ar::FenceWait::Deadlock);   // failed: the waiter learns the work was lost
  CHECK(rig.fence_round_trip());
  // A wait that is only slow times out (the engine is idle, so it is no lock-up).
  rig.board.cp.set_hung(true);
  CHECK(rig.device.emit_fence(&fence));
  CHECK(rig.device.wait_fence(fence, 5000) == ar::FenceWait::TimedOut);
  rig.board.cp.set_hung(false);
}

void test_failures() {
  {  // No microcode: refused before anything is touched.
    FakeAmdR300Board::Config c = config(0x4E44, false);
    Rig rig(c);
    driver::MemoryFirmwareSource empty(ArrayView<const driver::MemoryFirmwareSource::Image>{});
    DeviceEnvironment e = rig.environment(true, 10'000'000);
    e.firmware = &empty;
    AmdR300Device device(rig.board.chip(), e);
    CHECK(device.start() == DeviceError::NoFirmware && strcmp(device.status(), "no CP microcode") == 0);
    CHECK(rig.board.pci.config_write_count() == 0 && rig.board.mmio.writes().empty());
  }
  {  // Registers that read all ones.
    Rig rig(config(0x4E44, false));
    rig.board.mmio.set_dead(true);
    CHECK(rig.device.start() == DeviceError::DeviceLost && rig.board.pci.config_write_count() == 0);
  }
  {  // An AVIVO part without its AtomBIOS, and a legacy card that is not posted and has no BIOS to post it with.
    FakeAmdR300Board::Config c = config(0x7140, true);
    c.rom.clear();
    Rig rig(c);
    const uint32_t command = rig.board.pci.dword(0x04);
    CHECK(rig.device.start() == DeviceError::NoBios);
    check_stopped(rig, command);
    FakeAmdR300Board::Config d = config(0x4E44, false);
    d.rom.clear();
    d.posted = false;
    Rig cold(d);
    cold.board.mmio.poke(0x00F8, 0);   // the posted test also takes a set CONFIG_MEMSIZE as posted
    CHECK(cold.device.start() == DeviceError::NoBios);
    check_stopped(cold, command);
    FakeAmdR300Board::Config e = config(0x4E44, false);
    e.rom.clear();                    // posted, no BIOS: the legacy card runs on the fallback clocks
    Rig warm(e);
    CHECK(warm.device.start() == DeviceError::None && !warm.device.bios_present() && !warm.device.clocks().from_bios);
  }
  {  // An AVIVO part that is not posted: ASIC_Init runs (it writes the default engine clock to register 0x100 << 2).
    FakeAmdR300Board::Config c = config(0x7140, true);
    c.posted = false;
    Rig rig(c);
    rig.board.mmio.poke(0x00F8, 0);
    CHECK(rig.device.start() == DeviceError::None && rig.device.post_report().ran);
    CHECK(rig.device.memory().real_size == (8u << 20));   // 9.1 step 2: CONFIG_MEMSIZE still 0 after the post: 8 MiB
    CHECK(rig.board.mmio.peek(0x0400) == 50000);
  }
  {  // A CP that runs nothing: the ring test fails and everything is undone.
    Rig rig(config(0x5B60, true, true));
    const uint32_t command = rig.board.pci.dword(0x04);
    rig.board.cp.set_hung(true);
    CHECK(rig.device.start() == DeviceError::RingTest && strcmp(rig.device.status(), "ring test failed") == 0);
    check_stopped(rig, command);
    CHECK(rig.device.gart() == nullptr);   // given back with its table
    CHECK((rig.board.pci.dword(0x80) & (1u << 16)) == 0);
    rig.board.cp.set_hung(false);
    CHECK(rig.device.start() == DeviceError::None && rig.fence_round_trip());   // and it can start again
  }
  {  // A chip identified with the AGP GART (the option asked for AGP): there is no bridge driver.
    Rig rig(config(0x4E44, false));
    BusFacts bus;
    bus.agp_capability = true, bus.agp_requested = true;
    AmdR300Chip agp;
    CHECK(AmdR300Chip::identify(0x4E44, bus, &agp) && agp.gart_kind() == GartKind::Agp);
    AmdR300Device device(agp, rig.environment(true, 10'000'000));
    CHECK(device.start() == DeviceError::AgpNotDriven && rig.board.pci.config_write_count() == 0);
  }
  {  // Without the aperture a PCIE GART table (video memory) has nowhere to go.
    Rig rig(config(0x5B60, true));
    DeviceEnvironment e = rig.environment(true, 10'000'000);
    e.aperture = ByteView();
    AmdR300Device device(rig.board.chip(), e);
    CHECK(device.start() == DeviceError::Gart && rig.board.arena.live_device_allocations() == 0);
  }
  {  // Not started: nothing to submit or wait for.
    Rig rig(config(0x4E44, false));
    uint64_t fence = 0;
    CHECK(!rig.device.emit_fence(&fence) && rig.device.wait_fence(1, 10) == ar::FenceWait::Deadlock);
    CHECK(rig.device.suspend() && rig.device.resume() == DeviceError::NotStarted && rig.device.recover() == DeviceError::NotStarted);
    CHECK(device_error_name(DeviceError::IbTest)[0] != '?');
  }
}

// Every allocation of the start failing in turn: each failure is reported and leaves nothing behind.
void test_allocation_failures() {
  for (uint16_t device : {uint16_t{0x5B60}, uint16_t{0x4E44}, uint16_t{0x791E}}) {
    bool started = false;
    for (uint32_t n = 0; n < 200 && !started; ++n) {
      Rig rig(config(device, device != 0x4E44, true));
      const uint32_t command = rig.board.pci.dword(0x04);
      rig.board.arena.fail_after(n);
      const DeviceError error = rig.device.start();
      rig.board.arena.clear_failures();
      if (error == DeviceError::None) {
        started = true;
        CHECK(rig.fence_round_trip());
        rig.device.stop();
      } else {
        // The firmware source's and the BIOS sources' own copies cannot say why they failed: a missing file or image is reported.
        const bool expected = error == DeviceError::OutOfMemory || error == DeviceError::NoFirmware || error == DeviceError::NoBios;
        CHECK(expected);
        if (!expected) printf("  %04X n=%u: %s\n", device, n, device_error_name(error));
      }
      check_stopped(rig, command);
    }
    CHECK(started);
  }
}

// Submitters and waiters on four threads with the message line raised by the CP model and by a thread of spurious raises.
// 7.2 step 12 and 7.7: the HDMI audio block of RS600/RS690 taken over after the CP start (codec off), a mode set with audio taking the
// format-change interrupt, the format-change event reaching the block, and the block shut down before the CP stop; no audio writes
// on a chip without the block.
void test_hdmi_audio() {
  for (uint16_t device : {uint16_t{0x793F}, uint16_t{0x791E}}) {
    Rig rig(config(device, true));
    rig.board.mmio.poke(0x7300, 0x8F000000u);   // AZ_HOT_PLUG_CONTROL: the codec left on by the firmware
    CHECK(rig.device.start() == DeviceError::None);
    const int64_t ring = rig.first_write(0x0704), codec = rig.first_write(0x7300);
    CHECK(ring >= 0 && codec > ring);
    CHECK(rig.board.mmio.peek(0x7300) == 0 && rig.device.audio().started() && !rig.device.audio().active());
    HdmiOutput out;
    out.encoder = AvivoEncoder::Tmdsa;
    out.mode.clock_khz = 74250;
    out.mode.hdisplay = 1280, out.mode.vdisplay = 720, out.mode.htotal = 1650, out.mode.vtotal = 750;
    out.audio = true;
    CHECK(rig.device.audio().mode_set(out) == AudioStatus::Ok);
    CHECK((rig.board.mmio.peek(0x7408) & (1u << 28)) != 0);   // the format-change interrupt enabled through the IRQ counts
    CHECK(rig.board.mmio.peek(0x7300) == 0x8F000000u && (rig.board.mmio.peek(0x7400) & 1u) != 0);
    // A format change: the handler acknowledges it and the event updates the block.
    rig.board.mmio.poke(0x73C0, (3u << 4) | 1u);
    rig.board.mmio.poke_bits(0x7404, 1u << 28);   // HDMI0_STATUS: format-change trigger
    rig.device.poll();
    rig.board.mmio.poke_bits(0x7404, 0, 1u << 28);
    CHECK(rig.first_write(0x7408, 1u << 29, 1u << 29) >= 0);   // acknowledged by the handler
    for (uint32_t i = 0; i < 2000 && rig.device.audio().format_changes() == 0; ++i) {   // the event work may run in a thread
      rig.device.poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(rig.device.audio().format_changes() == 1 && rig.device.audio().source().bits_per_sample == 24);
    rig.board.mmio.clear_log();
    rig.device.stop();
    const int64_t block_off = rig.first_write(0x7400, 1u, 0), cp_off = rig.first_write(0x0740, ~0u, 0);
    CHECK(block_off >= 0 && cp_off > block_off);
    CHECK(rig.board.mmio.peek(0x7300) == 0 && (rig.board.mmio.peek(0x7400) & 1u) == 0 && (rig.board.mmio.peek(0x7880) & 4u) == 0);
    CHECK(!rig.device.audio().started());
  }
  Rig rig(config(0x7140, true));
  CHECK(rig.device.start() == DeviceError::None);
  CHECK(rig.first_write(0x7300) < 0 && !rig.device.audio().started());
  rig.device.stop();
}

[[maybe_unused]] void test_threads() {   // (not called in AmdR300DevicePumpTest)
  Rig rig(config(0x7140, true, true));
  CHECK(rig.device.start() == DeviceError::None && rig.device.interrupt_attached());
  constexpr uint32_t kThreads = 4, kFences = 60;
  std::atomic<uint32_t> done{0};
  std::atomic<bool> stop{false};
  std::thread noise([&] {
    while (!stop.load()) rig.board.lines.raise(rig.device.interrupt_line());
  });
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      for (uint32_t i = 0; i < kFences; ++i) {
        uint64_t fence = 0;
        if (!rig.device.emit_fence(&fence)) continue;
        if (rig.device.wait_fence(fence, 10'000'000) == ar::FenceWait::Done) done.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  stop.store(true);
  noise.join();
  CHECK(done.load() == kThreads * kFences);
  CHECK(rig.device.last_fence_completed() >= kThreads * kFences && rig.board.cp.faults() == 0);
  rig.device.stop();
  CHECK(rig.board.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_hdmi_audio();
  test_groups();
  test_order();
  test_message_interrupts();
  test_suspend_resume();
  test_lockup_and_recover();
  test_failures();
  test_allocation_failures();
#ifndef AMD_R300_PUMP
  test_threads();   // (AmdR300DevicePumpTest: the same cases where no thread can start; the fence work runs from the wait loops)
#endif
  if (g_failed != 0) {
    printf("AmdR300DeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300DeviceTest: all passed\n");
  return 0;
}
