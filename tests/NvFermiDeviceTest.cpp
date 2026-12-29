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

// NvFermiDevice against the board of FakeNvFermiGpu.hpp, single-threaded (tests/KernelStubs.cpp: no thread can be started, so the
// deferred work is pumped):
//  - DEVINIT (NVC0Fermi.md 7.1 step 2, 7.2; VideoBios.md sections 6 and 7): the image found in the PROM window, the CRTC unlock, the boot
//    script's writes in order, the lock; a POSTed board left alone; no image, no init table, a failing script and a dead bus refused
//    before the engines are touched; every truncated prefix and every bit flip of the image's directory, tables and script handled
//    without a crash;
//  - the driving tier: the memory spaces with instance memory at the top of VRAM, PFIFO, the PMC trees armed with the serviced units, a
//    channel, a submission whose fence the host model releases, a cross-channel wait, a mapping, a destroyed channel's fence failing;
//  - the interrupts: a line (MSI with its re-arm), the fast routine (claims only its units, disarms, signals), the deferred work dispatching
//    PTIMER, PBUS, PFIFO and masking a unit nobody services, a lost device; the same without a line (polling);
//  - start() failing at each driving step with everything undone, and stop().
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVbios.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBoard;
namespace vb = hardware::nv_vbios;

namespace {

constexpr uint32_t kCrtcIndex = 0x6013d4, kCrtcData = 0x6013d5;

bool wrote(const drivertest::RegisterModel& r, uint64_t offset, uint64_t value) {
  for (uint64_t v : r.writes_to(offset))
    if (v == value) return true;
  return false;
}

// ---- DEVINIT ----

void devinit_runs_boot_script() {
  FakeFermiBoard board(0xc4, 0x0e22);
  board.unposted();
  NvFermiDevice device(board.arena, board.bar0, board.time);
  NvFermiDeviceConfig config;
  CHECK(device.start(config) == NvFermiStatus::Ok && device.tier() == NvFermiTier::Probe);
  CHECK(device.posted_by_driver());
  const NvFermiDevinitReport& report = device.devinit_report();
  CHECK(report.state == vb::NvVbiosPostState::NeedsPost && report.boot.ok() && report.boot.opcodes == 3);
  const drivertest::RegisterModel& r = board.bar0.regs;
  // The script's two writes, in order, before the engines come out of reset (7.1 steps 2 and 3).
  CHECK(r.wrote_in_order({{0x02240c, 2}, {FakeFermiBoard::kMarker, FakeFermiBoard::kMarkerValue}, {0x000200, 0xffffffffu}}));
  // The PROM window was read with the ROM shadow off (config mirror 0x088050 bit 0 cleared, then set again).
  CHECK(board.bar0.prom_reads > 0 && !r.writes_to(0x088050).empty());
  // The extended CRTC registers unlocked (CR3F = 0x57) and locked again (0x99) around the scripts (VideoBios section 7 steps 2 and 5).
  CHECK(wrote(r, kCrtcIndex, 0x3f) && wrote(r, kCrtcData, 0x57) && wrote(r, kCrtcData, 0x99));
  // The image is not kept: only the device object's own allocations are live.
  device.stop();
  CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
}

void devinit_posted_board_left_alone() {
  FakeFermiBoard board(0xc0, 0x06c0);
  board.bar0.prom = nvfermitest::boot_script_image(FakeFermiBoard::kMarker, 1);
  NvFermiDevice device(board.arena, board.bar0, board.time);
  NvFermiDeviceConfig config;
  CHECK(device.start(config) == NvFermiStatus::Ok);
  CHECK(!device.posted_by_driver() && device.devinit_report().step == NvFermiDevinitStep::Posted);
  CHECK(board.bar0.prom_reads == 0 && board.bar0.regs.writes_to(FakeFermiBoard::kMarker).empty());
  device.stop();
  // A forced POST (after a suspend) runs the scripts on a POSTed board.
  config.force_post = true;
  CHECK(device.start(config) == NvFermiStatus::Ok && device.posted_by_driver() && device.devinit_report().forced);
  CHECK(board.bar0.regs.writes_to(FakeFermiBoard::kMarker) == std::vector<uint64_t>{1});
}

void expect_post_refused(FakeFermiBoard& board, NvFermiStatus expected, const char* text) {
  NvFermiDevice device(board.arena, board.bar0, board.time);
  NvFermiDeviceConfig config;
  CHECK(device.start(config) == expected);
  CHECK(device.failed_step() == NvFermiStartStep::Post && !device.running());
  CHECK(StringView(device.status()).starts_with(text));
  if (!StringView(device.status()).starts_with(text)) printf("  status: %s\n", device.status());
  CHECK(board.bar0.regs.writes_to(0x000200).empty());
  CHECK(board.arena.live_device_allocations() == 0);
}

void devinit_failures() {
  {   // No image anywhere.
    FakeFermiBoard board(0xc4, 0x0e22);
    board.unposted(false);
    expect_post_refused(board, NvFermiStatus::NoFirmware, "not posted: no VBIOS");
  }
  {   // An image without BIT 'I': no init table.
    FakeFermiBoard board(0xc4, 0x0e22);
    board.unposted(true, false);
    expect_post_refused(board, NvFermiStatus::NoFirmware, "not posted: no VBIOS");
  }
  {   // A script with a byte the specification does not define: the run stops there, reported.
    FakeFermiBoard board(0xc4, 0x0e22);
    board.unposted();
    board.bar0.prom[0x409] = 0xfe;
    nvvbiostest::VbiosBuilder fix(0);
    fix.rom = board.bar0.prom;
    fix.fix_checksum(0, 0x1000, 0xfff);
    board.bar0.prom = fix.rom;
    NvFermiDevice device(board.arena, board.bar0, board.time);
    CHECK(device.start(NvFermiDeviceConfig{}) == NvFermiStatus::DeviceError);
    CHECK(device.devinit_report().step == NvFermiDevinitStep::BootScripts);
    CHECK(device.devinit_report().boot.status == vb::NvVbiosScriptStatus::UnknownOpcode && device.devinit_report().boot.offset == 0x409);
    CHECK(StringView(device.status()) == StringView("not posted: a VBIOS init script failed"));
    CHECK(board.bar0.regs.writes_to(0x000200).empty());
    // The CRTC registers are locked again after the failure.
    CHECK(board.bar0.regs.writes_to(kCrtcData).back() == 0x99);
  }
  {   // Out of memory for the shadow buffers.
    FakeFermiBoard board(0xc4, 0x0e22);
    board.unposted();
    board.arena.fail_after(0, false);
    expect_post_refused(board, NvFermiStatus::NoSpace, "not posted: out of memory");
    board.arena.clear_failures();
  }
}

// nvf_devinit on its own: the image's every truncated prefix and every bit flip of its directory, tables and script.
void devinit_damaged_images() {
  const std::vector<uint8_t> good = nvfermitest::boot_script_image(0x00b000, 7);
  NvFermiChip chip = nvfermitest::chip(0xc4);
  uint32_t ran = 0, refused = 0;
  const auto attempt = [&](const std::vector<uint8_t>& image) {
    nvfermitest::FakeFermiBar0 bar0(1, 1);
    bar0.regs.poke(0x000000, 0xc40000a1);
    bar0.regs.define(kCrtcIndex).width(1);
    bar0.regs.define(kCrtcData).width(1);
    bar0.prom = image;
    drivertest::FakeDriverTime time;
    drivertest::DmaArena arena;
    NvFermiVbios vbios(arena);
    NvFermiStatus status = vbios.load(bar0, chip, 27000, NvFermiVbiosSources{});
    if (status == NvFermiStatus::Ok) {
      NvFermiDevinitReport report;
      status = nvf_devinit(chip, bar0, time, vbios, false, &report);
      CHECK(status == NvFermiStatus::Ok || status == NvFermiStatus::NoFirmware || status == NvFermiStatus::DeviceError);
    } else {
      CHECK(status == NvFermiStatus::NoFirmware || status == NvFermiStatus::DeviceError);
    }
    vbios.clear();
    CHECK(arena.live_heap_allocations() == 0);
    ran += status == NvFermiStatus::Ok;
    refused += status != NvFermiStatus::Ok;
  };
  for (size_t length = 0; length < 0x420; length += 7) attempt(std::vector<uint8_t>(good.begin(), good.begin() + length));
  for (size_t at = 0x100; at < 0x413; ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = good;
      flipped[at] = static_cast<uint8_t>(flipped[at] ^ (1u << bit));
      attempt(flipped);
    }
  }
  CHECK(ran > 0 && refused > 0);
  // The dead bus.
  nvfermitest::FakeFermiBar0 bar0(1, 1);
  bar0.regs.set_dead(true);
  drivertest::DmaArena arena;
  drivertest::FakeDriverTime time;
  NvFermiVbios vbios(arena);
  CHECK(vbios.load(bar0, chip, 27000, NvFermiVbiosSources{}) == NvFermiStatus::NoDevice);
  NvFermiDevinitReport report;
  CHECK(nvf_devinit(chip, bar0, time, vbios, true, &report) == NvFermiStatus::NoDevice);
}

// A source the platform hands over (the PCI ROM BAR) is used when BAR0 gives nothing.
void devinit_platform_source() {
  FakeFermiBoard board(0xc4, 0x0e22);
  board.unposted(false);
  const std::vector<uint8_t> image = nvfermitest::boot_script_image(FakeFermiBoard::kMarker, 9);
  NvFermiDevice device(board.arena, board.bar0, board.time);
  NvFermiDeviceConfig config;
  config.vbios.pci_rom = ConstByteView(image.data(), image.size());
  CHECK(device.start(config) == NvFermiStatus::Ok && device.posted_by_driver());
  CHECK(board.bar0.regs.writes_to(FakeFermiBoard::kMarker) == std::vector<uint64_t>{9});
}

// ---- The driving tier ----

void driving() {
  FakeFermiBoard board(0xc0, 0x06c0);
  NvFermiDevice device(board.arena, board.bar0, board.time);
  board.host.device = &device;
  NvFermiDeviceConfig config = board.device_config();
  CHECK(device.start(config) == NvFermiStatus::Ok && device.tier() == NvFermiTier::Driving);
  CHECK(StringView(device.status()).starts_with("running: PFIFO and channels (polled)"));
  const drivertest::RegisterModel& r = board.bar0.regs;
  // Instance memory at the top of the lower heap, as the instance BAR shows it; PFIFO enabled (10.2 step 6) with USERD at kNvfUserdBar1.
  CHECK(device.memory_under_lock() && device.memory_under_lock()->instance().base() == nvfermitest::kInstanceBase);
  CHECK(r.peek(0x002200) == 1 && r.peek(0x002254) == (0x10000000u | (kNvfUserdBar1 >> 12)));
  // The PMC trees armed with the serviced units only (14.1); no MSI re-arm without MSI.
  CHECK(r.peek(0x000640) == 0x52300100u && r.peek(0x000644) == 0 && r.peek(0x000140) == 1 && r.peek(0x000144) == 1);
  CHECK(device.armed_units() == 0x52300100u && !device.line_attached() && !device.work_threaded());
  CHECK(r.writes_to(0x088704).empty());

  uint32_t a = 99, b = 99;
  CHECK(device.create_channel({}, &a) == NvFermiStatus::Ok && device.create_channel({}, &b) == NvFermiStatus::Ok && a != b);
  const uint32_t nop[] = {nvf_push_increasing(0, 0x0100, 1), 0};
  NvFermiSubmission submission;
  submission.kernel = ArrayView<const uint32_t>(nop);
  uint64_t fence = 0;
  CHECK(device.submit(a, submission, &fence) == NvFermiStatus::Ok && fence == 1);
  CHECK(board.host.releases == 1);
  CHECK(device.wait_fence(a, fence, 1000) == driver::FenceStatus::Done);
  // A halted host: the fence times out after the time given (in virtual time), polling meanwhile.
  board.host.halted = true;
  CHECK(device.submit(a, submission, &fence) == NvFermiStatus::Ok && fence == 2);
  const uint64_t before = board.time.now_us();
  CHECK(device.wait_fence(a, fence, 10'000) == driver::FenceStatus::TimedOut);
  CHECK(board.time.now_us() - before >= 10'000);
  board.host.halted = false;
  // Channel b waits for fence 2 of a (ACQ_GEQ, 10.10), then a destroyed channel's fence fails.
  CHECK(device.wait_on(b, a, 2) == NvFermiStatus::Ok);
  CHECK(device.wait_fence(a, 3, 1000) == driver::FenceStatus::Failed);   // never created
  CHECK(device.destroy_channel(a) == NvFermiStatus::Ok);
  CHECK(device.wait_fence(a, 2, 1000) == driver::FenceStatus::Failed);
  CHECK(device.destroy_channel(a) == NvFermiStatus::BadArgument);

  // A buffer of system memory mapped into channel b at a free range, then unmapped.
  driver::DmaBuffer buffer;
  CHECK(buffer.allocate(board.arena, 0x4000, 0x1000));
  NvFermiMapping mapping;
  mapping.aperture = nv_memfifo::NvMemFifoAperture::SystemCoherent;
  mapping.physical = buffer.bus();
  mapping.bytes = 0x4000;
  mapping.page_shift = 12;
  NvFermiMapped mapped;
  uint64_t va = 0;
  CHECK(device.map_channel(b, mapping, &mapped, &va) == NvFermiStatus::Ok && va != 0 && (va & 0xfff) == 0);
  NvFermiVm* vm = device.fifo_under_lock()->channel_vm(b);
  CHECK(vm && vm->space.translate(va).has_value() && vm->space.translate(va).value().physical == buffer.bus());
  CHECK(device.unmap_channel(b, va, 0x4000, mapped) == NvFermiStatus::Ok && !vm->space.translate(va).has_value());
  CHECK(device.map_channel(77, mapping, &mapped, &va) == NvFermiStatus::BadArgument);
  buffer.release();
  // VRAM for buffers.
  nv_memfifo::NvMemFifoVramRequest request;
  request.bytes = 0x20000;
  request.page_bytes = 0x20000;
  const Optional<nv_memfifo::NvMemFifoVramBlock> block = device.allocate_vram(request);
  CHECK(block.has_value() && device.release_vram(block.value().address));

  device.stop();
  CHECK(!device.running() && r.peek(0x000140) == 0 && r.peek(0x002140) == 0);
  CHECK(device.create_channel({}, &a) == NvFermiStatus::BadArgument);
  CHECK(device.wait_fence(b, 1, 10) == driver::FenceStatus::Failed);
  CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
  CHECK(board.bar0.pramin_violations == 0 && r.violations().empty());
}

// ---- Interrupts ----

void interrupts_on_a_line() {
  FakeFermiBoard board(0xc0, 0x06c0);
  NvFermiDevice device(board.arena, board.bar0, board.time);
  NvFermiDeviceConfig config = board.device_config();
  config.interrupts = &board.lines;
  config.line = 1000;
  config.line_level = false;
  config.msi = true;
  CHECK(device.start(config) == NvFermiStatus::Ok && device.line_attached() && board.lines.attached(1000) == 1);
  drivertest::RegisterModel& r = board.bar0.regs;
  // MSI re-armed once at start (4.2: GF100 writes 0xff to mirror 0x704).
  CHECK(r.writes_to(0x088704).size() == 1);
  CHECK(StringView(device.status()).starts_with("running: PFIFO and channels (interrupt line)"));

  // Nothing of ours pending: the routine says no (a shared line) and touches nothing.
  r.clear_log();
  CHECK(!board.lines.raise(1000));
  CHECK(r.writes().empty() && device.interrupt_stats().fast_ignored == 1);

  // The PTIMER alarm (14.10): the fast routine disarms both trees and signals; the deferred work (pumped: no thread here) acknowledges,
  // re-arms and re-arms MSI.
  r.poke(0x000100, 1u << 20);
  r.poke(0x009100, 1);
  CHECK(board.lines.raise(1000));
  CHECK(r.wrote_in_order({{0x000140, 0}, {0x000144, 0}}) && r.peek(0x000140) == 0);
  r.poke(0x000100, 1u << 20);
  device.poll();
  CHECK(r.writes_to(0x009100) == std::vector<uint64_t>{1});
  CHECK(r.peek(0x000140) == 1 && r.peek(0x000144) == 1 && r.writes_to(0x088704).size() == 1);
  NvFermiInterruptStats stats = device.interrupt_stats();
  CHECK(stats.fast_claimed == 1 && stats.runs == 1 && stats.ptimer == 1 && stats.pfifo == 0);

  // PBUS (14.9) and PFIFO (14.3: BIND_ERROR) in one pass, with PGRAPH pending but not serviced: taken out of 0x000640 (14.1).
  r.poke(0x000100, (1u << 28) | (1u << 8) | (1u << 12));
  r.poke(0x001100, 0x2);
  r.poke(0x001140, 0xe);
  r.poke(0x002100, 0x1);
  r.poke(0x00252c, 0x1);
  CHECK(board.lines.raise(1000));
  device.poll();
  stats = device.interrupt_stats();
  CHECK(stats.pbus == 1 && stats.last_pbus.mmio_fault && stats.pfifo == 1 && stats.last_fifo.bind_error);
  CHECK(stats.masked_units == 1 && (r.peek(0x000640) & (1u << 12)) == 0 && device.armed_units() == 0x52300100u);
  r.poke(0x000100, 0);

  // A GPU gone: the routine claims the all-ones status, the deferred work leaves the trees disarmed and stops claiming.
  r.set_dead(true);
  CHECK(board.lines.raise(1000));
  device.poll();
  CHECK(device.interrupt_stats().device_lost && device.armed_units() == 0);
  CHECK(!board.lines.raise(1000));
  r.set_dead(false);
  device.stop();
  CHECK(board.lines.attached(1000) == 0);
}

void interrupts_polled() {
  FakeFermiBoard board(0xd9, 0x1040);
  board.lines.refuse_attach = true;
  NvFermiDevice device(board.arena, board.bar0, board.time);
  NvFermiDeviceConfig config = board.device_config();
  config.interrupts = &board.lines;
  config.line = 7;
  CHECK(device.start(config) == NvFermiStatus::Ok && !device.line_attached());
  drivertest::RegisterModel& r = board.bar0.regs;
  // GPIO line 3 went high (14.7): poll() runs both halves.
  r.poke(0x000100, 1u << 21);
  r.poke(0x00e050, 1u << 3);
  r.poke(0x00e054, 1u << 3);
  device.poll();
  NvFermiInterruptStats stats = device.interrupt_stats();
  CHECK(stats.fast_claimed == 1 && stats.gpio == 1 && r.writes_to(0x00e054) == std::vector<uint64_t>{1u << 3});
  CHECK(r.peek(0x000140) == 1 && r.writes_to(0x088068).empty());   // GF119 MSI mirror untouched without MSI
  r.poke(0x000100, 0);
  device.poll();
  CHECK(device.interrupt_stats().fast_ignored == 1 && device.interrupt_stats().runs == 1);
  device.stop();
}

// ---- start() failures in the driving steps ----

void expect_driving_failure(FakeFermiBoard& board, NvFermiDeviceConfig config, NvFermiStartStep step, NvFermiStatus status) {
  NvFermiDevice device(board.arena, board.bar0, board.time);
  const uint32_t enables = 0x12345678;
  board.bar0.regs.poke(0x000200, enables);
  CHECK(device.start(config) == status);
  CHECK(device.failed_step() == step && !device.running());
  if (device.failed_step() != step) printf("  step: %s\n", nvf_start_step_name(device.failed_step()));
  const drivertest::RegisterModel& r = board.bar0.regs;
  CHECK(r.peek(0x000200) == enables && r.peek(0x000140) == 0 && r.peek(0x000144) == 0 && r.peek(0x002140) == 0);
  CHECK(board.lines.total_attached() == 0);
  CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
}

void start_failures() {
  {   // BAR1 window too small for the USERD array.
    FakeFermiBoard board(0xc0, 0x06c0);
    drivertest::RegisterModel small("bar1", 0x1000);
    NvFermiDeviceConfig config = board.device_config();
    config.bar1 = &small;
    expect_driving_failure(board, config, NvFermiStartStep::MemorySpaces, NvFermiStatus::BadArgument);
  }
  {   // An instance view shorter than the instance range.
    FakeFermiBoard board(0xc0, 0x06c0);
    NvFermiDeviceConfig config = board.device_config();
    config.instance_view = config.instance_view.first(0x10000);
    expect_driving_failure(board, config, NvFermiStartStep::MemorySpaces, NvFermiStatus::BadArgument);
  }
  {   // PFIFO: no PBDMA answers the probe (10.2 step 1).
    FakeFermiBoard board(0xc0, 0x06c0);
    board.bar0.regs.define(0x000204).on_write([&board](uint64_t) { board.bar0.regs.poke(0x000204, 0); });
    NvFermiDeviceConfig config = board.device_config();
    config.interrupts = &board.lines;
    config.line = 3;
    expect_driving_failure(board, config, NvFermiStartStep::Pfifo, NvFermiStatus::NoDevice);
  }
  {   // Memory runs out at every allocation of the driving steps.
    bool started = false;
    for (uint32_t n = 0; n < 300 && !started; ++n) {
      FakeFermiBoard board(0xc0, 0x06c0);
      NvFermiDevice device(board.arena, board.bar0, board.time);
      board.arena.fail_after(n, false);
      started = device.start(board.device_config()) == NvFermiStatus::Ok;
      board.arena.clear_failures();
      if (!started) {
        CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
        CHECK(board.bar0.regs.peek(0x000140) == 0 && board.bar0.regs.peek(0x002140) == 0);
      }
      device.stop();
    }
    CHECK(started);
  }
}

}  // namespace

int main() {
  devinit_runs_boot_script();
  devinit_posted_board_left_alone();
  devinit_failures();
  devinit_damaged_images();
  devinit_platform_source();
  driving();
  interrupts_on_a_line();
  interrupts_polled();
  start_failures();
  return nvfermitest::report("NvFermiDeviceTest");
}
