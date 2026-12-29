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

// PGRAPH in a driving NvFermiDevice (NVC0Fermi.md 7.1 step 8, 7.6, 7.7, 11.2, 11.3, 11.8, 14.4) against the board of FakeNvFermiGpu.hpp
// with its PGRAPH/FECS model (NVIDIA's firmware), single-threaded:
//  - bring-up: the four images read by name, the init sequence and the firmware with its sizes, the golden context generated on a kernel
//    channel (BIND_POINTER of that channel, the save into its buffer, the image kept), the kernel channel and buffer given back, PGRAPH
//    armed in PMC and its classes offered;
//  - a channel with a PGRAPH context: the image a copy of the golden one with NVIDIA's header, the patch list in its buffer naming the
//    global buffers at this channel's VAs (shared VRAM, privileged where 11.2 says), RAMFC 0x210/0x214; a channel without one;
//    destruction giving the memory back;
//  - without the firmware (no source, one image missing), PGRAPH stays off and the device drives PFIFO alone; FECS that never starts and a
//    save that never ends leave nothing behind; a context that does not fit in instance memory destroys its channel again;
//  - ZBC through the device (11.8); a PGRAPH error that kills its channel through 10.11 with the 7.7 reset as PGRAPH's reinit;
//  - stop() giving back every allocation.
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUapi.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBoard;

namespace {

// NVIDIA's four images for GF100 (contents are the model's business: any bytes within the falcon limits).
struct Firmware {
  std::vector<uint8_t> fecs_code = std::vector<uint8_t>(0x400, 0x11), fecs_data = std::vector<uint8_t>(0x100, 0x22),
                       gpccs_code = std::vector<uint8_t>(0x300, 0x33), gpccs_data = std::vector<uint8_t>(0x80, 0x44);
  driver::MemoryFirmwareSource::Image images[4] = {
      {StringView("nouveau/nvc0_fuc409c"), ConstByteView(fecs_code.data(), fecs_code.size())},
      {StringView("nouveau/nvc0_fuc409d"), ConstByteView(fecs_data.data(), fecs_data.size())},
      {StringView("nouveau/fuc41ac"), ConstByteView(gpccs_code.data(), gpccs_code.size())},   // the name without the prefix (8.2 fallback)
      {StringView("nouveau/nvc0_fuc41ad"), ConstByteView(gpccs_data.data(), gpccs_data.size())}};
  driver::MemoryFirmwareSource source{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 4)};
  driver::MemoryFirmwareSource first_three{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 3)};
};

uint32_t get32(ByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}
uint32_t get32(ConstByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}

// A board whose PGRAPH answers, with the device and the firmware wired in.
struct Rig {
  explicit Rig(bool pgraph = true) {
    if (pgraph) board.with_pgraph();
    board.host.device = &device;
    board.graph.device = &device;
    config = board.device_config();
    config.firmware = &firmware.source;
  }
  FakeFermiBoard board{0xc0, 0x06c0};
  NvFermiDevice device{board.arena, board.bar0, board.time};
  Firmware firmware;
  NvFermiDeviceConfig config;
};

NvFermiChannelConfig graph_channel() {
  NvFermiChannelConfig c;
  c.graph = true;
  return c;
}

void bring_up() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
  CHECK(rig.device.engines_up().gr && rig.device.gr_step() == NvFermiGraphStep::Done && rig.device.gr_status() == NvFermiStatus::Ok);
  CHECK(StringView(rig.device.status()).starts_with("running: PFIFO and channels (polled), PGRAPH up"));
  CHECK(rig.device.gr_context_bytes() == 0x2000);
  const drivertest::RegisterModel& r = rig.board.bar0.regs;
  // 8.2 then 11.3: the watchdog, the three sizes, BIND_POINTER of the kernel channel, WFI_GOLDEN_SAVE.
  CHECK(rig.board.graph.commands == (std::vector<uint32_t>{0x21, 0x10, 0x16, 0x25, 0x03, 0x09}));
  CHECK(rig.board.graph.saves_done == 1);
  // 7.6 step 1 before the lists, the firmware gate around the load, the golden sequence's gate, then PGRAPH armed (14.1).
  CHECK(r.wrote_in_order({{0x000260, 0}, {0x000260, 1}, {0x409100, 2}, {0x404170, 0x12}, {0x000260, 0}, {0x000260, 1}}));
  CHECK((r.peek(0x000640) & (1u << 12)) != 0 && (rig.device.armed_units() & (1u << 12)) != 0);
  NvFermiGraph* graph = rig.device.graph_under_lock();
  CHECK(graph != nullptr && graph->ready() && graph->info().zcull_bytes == 0x800 && graph->info().pm_bytes == 0x1000);
  // The golden image: the save's pattern after the header, NVIDIA's header word 0x1c = 1 written before the save (11.3 step 6).
  const ConstByteView golden = graph->golden();
  CHECK(golden.size() == 0x2000 && golden[0x40] == static_cast<uint8_t>(0x5a + 0x40) && golden[0x1fff] == static_cast<uint8_t>(0x5a + 0x1fff));
  CHECK(get32(golden, 0x1c) == 1);
  // The kernel channel is gone again (channel 0 free), and the classes of 1.4 for GF100 are offered.
  CHECK(rig.device.fifo_under_lock()->channel_state(0) == NvFermiChannelState::Free && graph->contexts() == 0);
  NvFermiUapiDevice uapi(rig.device);
  const NvFermiClassList classes = uapi.classes();
  CHECK(classes.contains(0x9097) && classes.contains(0x90c0) && classes.contains(0x902d) && classes.contains(0x9039));
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
}

void channel_context() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.engines_up().gr);
  NvFermiGraph* graph = rig.device.graph_under_lock();
  NvFermiFifo* fifo = rig.device.fifo_under_lock();
  const uint64_t used_before = rig.device.vram_in_use();
  uint32_t a = 99, b = 99, plain = 99;
  CHECK(rig.device.create_channel(graph_channel(), &a) == NvFermiStatus::Ok);
  CHECK(rig.device.create_channel(graph_channel(), &b) == NvFermiStatus::Ok);
  CHECK(rig.device.create_channel({}, &plain) == NvFermiStatus::Ok);
  CHECK(graph->attached(a) && graph->attached(b) && !graph->attached(plain) && graph->contexts() == 2);
  const ConstByteView golden = graph->golden();
  for (uint32_t id : {a, b}) {
    const ByteView image = graph->context_view(id);
    CHECK(image.size() == 0x2000);
    // A copy of the golden image with NVIDIA's patch-list header (11.2 item 3).
    CHECK(image[0x40] == golden[0x40] && image[0x1fff] == golden[0x1fff] && get32(image, 0x100) == get32(golden, 0x100));
    const uint32_t pairs = get32(image, 0x10);
    CHECK(pairs == 10 + 1 + 15);   // GF100-class: buffers, 0x405830 and one per TPC (15)
    CHECK(get32(image, 0x1c) == 1 && get32(image, 0x20) == 0 && get32(image, 0x28) == 0 && get32(image, 0xf4) == 0);
    const uint64_t patch_va = get32(image, 0x14) | uint64_t{get32(image, 0x18)} << 32;
    NvFermiVm* vm = fifo->channel_vm(id);
    const Optional<nv_memfifo::NvMemFifoTranslation> patch = vm->space.translate(patch_va);
    CHECK(patch.has_value() && patch.value().pte.privileged && patch.value().pte.aperture == nv_memfifo::NvMemFifoAperture::Vram);
    // The first pair names the page pool at this channel's VA, mapped privileged onto the shared VRAM block.
    const uint64_t at = patch.value().physical;
    CHECK(rig.board.bar0.vram32(at) == 0x40800c);
    const uint64_t pool_va = uint64_t{rig.board.bar0.vram32(at + 4)} << 8;
    const Optional<nv_memfifo::NvMemFifoTranslation> pool = vm->space.translate(pool_va);
    CHECK(pool.has_value() && pool.value().pte.privileged && pool.value().page_shift == 12);
    // The attribute buffer (0x418810 = 0x80000000 | VA >> 12) is not privileged.
    const uint64_t attrib_va = uint64_t{rig.board.bar0.vram32(at + 9 * 8 + 4) & 0x0fffffffu} << 12;
    CHECK(rig.board.bar0.vram32(at + 9 * 8) == 0x419848);
    const Optional<nv_memfifo::NvMemFifoTranslation> attrib = vm->space.translate(attrib_va);
    CHECK(attrib.has_value() && !attrib.value().pte.privileged);
    // RAMFC 0x210/0x214 = image VA | 4 (10.3).
    const uint64_t inst = fifo->channel_instance(id);
    CHECK(rig.board.bar0.vram32(inst + 0x210) == (static_cast<uint32_t>(graph->context_va(id)) | 4u));
    CHECK(rig.board.bar0.vram32(inst + 0x214) == static_cast<uint32_t>(graph->context_va(id) >> 32));
  }
  // The global buffers are shared: both channels' page-pool PTEs point at the same VRAM.
  {
    auto pool_physical = [&](uint32_t id) {
      const ByteView image = graph->context_view(id);
      NvFermiVm* vm = fifo->channel_vm(id);
      const uint64_t patch_va = get32(image, 0x14) | uint64_t{get32(image, 0x18)} << 32;
      const uint64_t at = vm->space.translate(patch_va).value().physical;
      return vm->space.translate(uint64_t{rig.board.bar0.vram32(at + 4)} << 8).value().physical;
    };
    CHECK(pool_physical(a) == pool_physical(b));
  }
  CHECK(rig.board.bar0.vram32(fifo->channel_instance(plain) + 0x210) == 0);
  // Destroying gives the context back; the global buffers stay for the next channel.
  CHECK(rig.device.destroy_channel(a) == NvFermiStatus::Ok && !graph->attached(a) && graph->contexts() == 1);
  CHECK(rig.device.destroy_channel(b) == NvFermiStatus::Ok && rig.device.destroy_channel(plain) == NvFermiStatus::Ok);
  CHECK(graph->contexts() == 0 && rig.device.vram_in_use() == used_before);
  CHECK(rig.device.create_channel(graph_channel(), &a) == NvFermiStatus::Ok && graph->attached(a));
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
}

void without_firmware() {
  // No firmware source: PGRAPH is not tried.
  {
    Rig rig;
    rig.config.firmware = nullptr;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
    CHECK(!rig.device.engines_up().gr && rig.device.gr_step() == NvFermiGraphStep::None);
    CHECK(StringView(rig.device.status()).ends_with("PGRAPH not up: no firmware source"));
    CHECK(rig.board.graph.commands.empty() && (rig.device.armed_units() & (1u << 12)) == 0);
  }
  // One image missing: NoFirmware naming it (with the nvXX_ prefix), nothing written to PGRAPH, the device drives PFIFO.
  {
    Rig rig;
    rig.config.firmware = &rig.firmware.first_three;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
    CHECK(rig.device.gr_step() == NvFermiGraphStep::Firmware && rig.device.gr_status() == NvFermiStatus::NoFirmware);
    CHECK(rig.device.gr_missing_firmware().view().equals(StringView("nouveau/nvc0_fuc41ad")));
    CHECK(StringView(rig.device.status()).ends_with("(gr_missing_firmware)"));
    CHECK(rig.board.bar0.regs.writes_to(0x400500).empty() && rig.board.graph.commands.empty());
    uint32_t id = 99;
    CHECK(rig.device.create_channel(graph_channel(), &id) == NvFermiStatus::Unsupported && id == 99);
    CHECK(rig.device.create_channel({}, &id) == NvFermiStatus::Ok);
    uint8_t index = 7;
    const uint32_t v[4] = {};
    CHECK(rig.device.zbc_color(0x18, v, v, &index) == NvFermiStatus::Unsupported && index == 0);
    CHECK(rig.device.gr_context_bytes() == 0);
    NvFermiUapiDevice uapi(rig.device);
    CHECK(uapi.classes().count == 1);   // the channel class only
  }
}

void bring_up_failures() {
  uint64_t used_without = 0;
  {
    Rig rig;
    rig.config.firmware = &rig.firmware.first_three;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
    used_without = rig.device.vram_in_use();
  }
  // FECS never comes up: the init step times out; the global buffers went back.
  {
    Rig rig;
    rig.board.graph.starts = false;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.tier() == NvFermiTier::Driving);
    CHECK(rig.device.gr_step() == NvFermiGraphStep::Init && rig.device.gr_status() == NvFermiStatus::Timeout);
    CHECK(!rig.device.engines_up().gr && rig.device.vram_in_use() == used_without);
    CHECK(StringView(rig.device.status()).ends_with("PGRAPH bring-up failed (gr_step, gr_status)"));
    rig.device.stop();
    CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
  }
  // The save never ends: the golden step times out; the kernel channel and its buffer are given back.
  {
    Rig rig;
    rig.board.graph.saves = false;
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok);
    CHECK(rig.device.gr_step() == NvFermiGraphStep::Golden && rig.device.gr_status() == NvFermiStatus::Timeout);
    CHECK(rig.device.fifo_under_lock()->channel_state(0) == NvFermiChannelState::Free && rig.device.vram_in_use() == used_without);
    // The rollback of 11.3: the gate open again and RAMFC cleared (the channel is gone anyway).
    CHECK(rig.board.bar0.regs.peek(0x000260) == 1);
    uint32_t id = 99;
    CHECK(rig.device.create_channel(graph_channel(), &id) == NvFermiStatus::Unsupported);
  }
  // A context too large for what is left of instance memory: the channel is destroyed again and nothing leaks.
  {
    Rig rig;
    rig.board.graph.context_bytes = 0x200000;   // 2 MiB per channel in a 16 MiB instance range
    CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.engines_up().gr);
    NvFermiGraph* graph = rig.device.graph_under_lock();
    std::vector<uint32_t> ids;
    NvFermiStatus status = NvFermiStatus::Ok;
    for (uint32_t i = 0; i < 16 && status == NvFermiStatus::Ok; ++i) {
      uint32_t id = 99;
      status = rig.device.create_channel(graph_channel(), &id);
      if (status == NvFermiStatus::Ok) ids.push_back(id);
    }
    CHECK(status == NvFermiStatus::NoSpace && !ids.empty() && graph->contexts() == ids.size());
    // The failed channel's slot is free again; a channel without PGRAPH still fits.
    uint32_t next = 99;
    CHECK(rig.device.fifo_under_lock()->channel_state(static_cast<uint32_t>(ids.size())) == NvFermiChannelState::Free);
    CHECK(rig.device.create_channel({}, &next) == NvFermiStatus::Ok && next == ids.size());
    for (uint32_t id : ids) CHECK(rig.device.destroy_channel(id) == NvFermiStatus::Ok);
    CHECK(graph->contexts() == 0);
    // After giving them back, as many fit again.
    uint32_t again = 0;
    for (size_t i = 0; i < ids.size(); ++i) {
      uint32_t id = 99;
      if (rig.device.create_channel(graph_channel(), &id) == NvFermiStatus::Ok) ++again;
    }
    CHECK(again == ids.size());
    rig.device.stop();
    CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
  }
}

void zbc() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.engines_up().gr);
  const drivertest::RegisterModel& r = rig.board.bar0.regs;
  // The defaults of 11.8 occupy colours 1-4 and depths 1-2: a new A8R8G8B8 colour gets 5.
  const uint32_t ds[4] = {0x3f000000u, 0, 0, 0x3f800000u}, l2[4] = {0x80, 0, 0, 0xff};
  uint8_t index = 0;
  rig.board.bar0.regs.clear_log();
  CHECK(rig.device.zbc_color(0x18, ds, l2, &index) == NvFermiStatus::Ok && index == 5);
  CHECK(r.wrote_in_order({{0x405804, 0x3f000000u}, {0x405810, 0x3f800000u}, {0x405814, 0x18}, {0x405820, 5}, {0x405824, 4}}));
  CHECK((r.peek(0x17ea44) & 0xf) == 5 && r.peek(0x17ea48) == 0x80 && r.peek(0x17ea54) == 0xff);
  // The same value again: the same index, no new entry.
  uint8_t same = 0;
  CHECK(rig.device.zbc_color(0x18, ds, l2, &same) == NvFermiStatus::Ok && same == 5);
  // A format outside the list of 11.8, and the same data-stream value with another L2 value.
  const uint32_t other[4] = {1, 2, 3, 4};
  CHECK(rig.device.zbc_color(0x03, ds, l2, &index) == NvFermiStatus::BadArgument && index == 0);
  CHECK(rig.device.zbc_color(0x18, ds, other, &index) == NvFermiStatus::BadArgument);
  // Depth (FP32 only): 0.5 gets 3.
  CHECK(rig.device.zbc_depth(0x01, 0x3f000000u, 0x3f000000u, &index) == NvFermiStatus::Ok && index == 3);
  CHECK(r.peek(0x405818) == 0x3f000000u && r.peek(0x40581c) == 1 && r.peek(0x405824) == 5 && r.peek(0x17ea58) == 0x3f000000u);
  CHECK(rig.device.zbc_depth(0x02, 0, 0, &index) == NvFermiStatus::BadArgument);
  // The table holds 15 colours: 6 to 15 fit, the next is NoSpace.
  NvFermiStatus status = NvFermiStatus::Ok;
  uint32_t added = 0;
  for (uint32_t i = 0; i < 11 && status == NvFermiStatus::Ok; ++i) {
    const uint32_t v[4] = {i + 100, 0, 0, 0};
    status = rig.device.zbc_color(0x28, v, v, &index);
    added += status == NvFermiStatus::Ok;
  }
  CHECK(added == 10 && status == NvFermiStatus::NoSpace);
  // The table is kept for the next init sequence (7.6 step 16 writes it all).
  CHECK(rig.device.graph_under_lock()->zbc().color(5).format == 0x18);
  // Through the user interface (section 17, FERMI_A ZBC_COLOR / ZBC_DEPTH): EINVAL for a bad format, ENOSPC when full.
  NvFermiUapiDevice uapi(rig.device);
  CHECK(uapi.zbc_color(0x18, ds, l2, &index) == nv_memfifo::NvMemFifoErrno::Ok && index == 5);
  CHECK(uapi.zbc_color(0x03, ds, l2, &index) == nv_memfifo::NvMemFifoErrno::Einval);
  const uint32_t full[4] = {999, 0, 0, 0};
  CHECK(uapi.zbc_color(0x28, full, full, &index) == nv_memfifo::NvMemFifoErrno::Enospc);
  CHECK(uapi.zbc_depth(0x01, 0x3f000000u, 0x3f000000u, &index) == nv_memfifo::NvMemFifoErrno::Ok && index == 3);
  rig.device.stop();
  CHECK(uapi.zbc_depth(0x01, 0, 0, &index) == nv_memfifo::NvMemFifoErrno::Enodev);
}

void error_recovery() {
  Rig rig;
  CHECK(rig.device.start(rig.config) == NvFermiStatus::Ok && rig.device.engines_up().gr);
  uint32_t id = 99, other = 99;
  CHECK(rig.device.create_channel(graph_channel(), &id) == NvFermiStatus::Ok);
  CHECK(rig.device.create_channel(graph_channel(), &other) == NvFermiStatus::Ok);
  drivertest::RegisterModel& r = rig.board.bar0.regs;
  const uint64_t inst = rig.device.fifo_under_lock()->channel_instance(id);
  // 14.4: ILLEGAL_CLASS on the channel that is current in FECS (0x409b00).
  r.poke(0x409b00, 0x80000000u | static_cast<uint32_t>(inst >> 12));
  r.poke(0x400100, kNvfGrIllegalClass);
  rig.board.graph.commands.clear();
  r.clear_log();
  rig.device.poll();
  const NvFermiInterruptStats stats = rig.device.interrupt_stats();
  CHECK(stats.pgraph == 1 && stats.gr_channel_errors == 1 && stats.last_gr.illegal_class && stats.last_gr.channel_instance == inst);
  // 10.11 killed it, with PGRAPH reset by 7.7 (HALT_PIPELINE, the PMC pulse, the init sequence and the firmware again).
  CHECK(stats.recoveries == 1 && stats.channels_killed == 1 && stats.gr_recoveries == 1);
  CHECK(rig.device.fifo_under_lock()->channel_state(id) == NvFermiChannelState::Dead);
  CHECK(rig.device.fifo_under_lock()->channel_state(other) == NvFermiChannelState::Live);
  CHECK(!rig.board.graph.commands.empty() && rig.board.graph.commands.front() == 0x04);
  CHECK(r.wrote_in_order({{0x400500, 0x00010001}, {0x409100, 2}}));
  CHECK(rig.device.engines_up().gr && rig.device.graph_under_lock()->recoveries() == 1);
  CHECK(r.peek(0x400100) == 0 && (rig.device.armed_units() & (1u << 12)) != 0);
  // The dead channel's context goes when it is destroyed.
  CHECK(rig.device.destroy_channel(id) == NvFermiStatus::Ok && rig.device.graph_under_lock()->contexts() == 1);

  // A reset whose firmware does not come back takes PGRAPH away: masked, classes gone.
  rig.board.graph.starts = false;
  const uint64_t inst2 = rig.device.fifo_under_lock()->channel_instance(other);
  r.poke(0x409b00, 0x80000000u | static_cast<uint32_t>(inst2 >> 12));
  r.poke(0x400100, kNvfGrIllegalClass);
  rig.device.poll();
  CHECK(!rig.device.engines_up().gr && rig.device.gr_status() == NvFermiStatus::DeviceError);
  CHECK((rig.device.armed_units() & (1u << 12)) == 0 && (r.peek(0x000640) & (1u << 12)) == 0);
  uint32_t later = 99;
  CHECK(rig.device.create_channel(graph_channel(), &later) == NvFermiStatus::Unsupported);
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == 0 && rig.board.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  bring_up();
  channel_context();
  without_firmware();
  bring_up_failures();
  zbc();
  error_recovery();
  return nvfermitest::report("NvFermiGraphTest");
}
