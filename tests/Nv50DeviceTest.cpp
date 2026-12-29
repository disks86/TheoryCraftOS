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

// The device as a whole against the board model (tests/FakeNv50Board.hpp), from docs/Hardware/Nvidia/NV50Tesla.md 7.1, 14 and 15.5:
// the bring-up of every chip in the order of 7.1, the posted test, a start failing at each step with everything undone, allocation
// failure at every index, the interrupt service (MSI armed and re-armed through the BAR0 mirror or the configuration space, PTIMER,
// PBUS, GPIO, PFIFO with 0x2500 saved and restored, DMA_PUSHER and MMU faults stopping their channel, PGRAPH traps counted against the
// channel), storms (an engine held in reset, PGRAPH reset, polling), PGRAPH recovery with the context images set back, a hung PGRAPH
// found by the TLB flush, a device that falls off the bus, and polling without an interrupt line. Single-threaded (KernelStubs): the
// deferred pass runs from poll().
#include <string.h>
#include <string>
#include <vector>
#include "FakeNv50Board.hpp"
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Device.hpp"

using namespace hardware::nv_nv50;
namespace mf = hardware::nv_memfifo;
using drivertest::RegisterModel;
using nv50test::FakeNv50Board;
using nv50test::kMiB;
using S = Nv50FifoStatus;

namespace {

struct Messages final : INv50MessageTarget {
  bool program_message(uint32_t vector) override {
    ++programmed;
    last_vector = vector;
    return true;
  }
  void clear_message() override { ++cleared; }
  void rearm_through_config() override { ++config_rearms; }
  int programmed = 0, cleared = 0, config_rearms = 0;
  uint32_t last_vector = 0;
};

struct Rig {
  explicit Rig(uint16_t chipset) : board(chipset), device(board.arena, board.bar0, board.time, board.vram) {}
  Nv50DeviceConfig config() const {
    Nv50DeviceConfig c;
    c.pci_device_id = FakeNv50Board::default_device(board.chipset);
    c.bar1_bytes = nv50test::kBar1Bytes;
    c.bar3_bytes = nv50test::kBar3Bytes;
    return c;
  }
  bool start() { return device.start(config()); }
  FakeNv50Board board;
  Nv50Device device;
};

size_t first_write(const RegisterModel& bar0, uint64_t offset, size_t from = 0) {
  const std::vector<RegisterModel::Write> w = bar0.writes();
  for (size_t i = from; i < w.size(); ++i) {
    if (w[i].offset == offset) return i;
  }
  return SIZE_MAX;
}
size_t first_write_of(const RegisterModel& bar0, uint64_t offset, uint64_t value) {
  const std::vector<RegisterModel::Write> w = bar0.writes();
  for (size_t i = 0; i < w.size(); ++i) {
    if (w[i].offset == offset && w[i].value == value) return i;
  }
  return SIZE_MAX;
}

// 7.1: identify, posted test, PMC, PBUS, PTIMER, PFB, PRAMIN + BARs, PFIFO, PGRAPH, in that order; INTR_EN_0 stays 0 until armed.
void bring_up(uint16_t chipset) {
  Rig r(chipset);
  CHECK(r.start());
  CHECK(r.device.running() && r.device.failed_step() == Nv50StartStep::Done);
  const RegisterModel& b = r.board.bar0;
  const size_t pmc = first_write_of(b, 0x200, 0xffffffffu);
  const size_t pbus = first_write_of(b, 0x1140, 0x00010008u);
  const size_t timer = first_write(b, 0x9220);
  const size_t fb = first_write(b, 0x100c08);
  const size_t pramin = first_write(b, 0x1700);
  const size_t bar3 = first_write(b, 0x1708);
  const size_t fifo = first_write(b, 0x2140);
  const size_t ctxprog = first_write(b, 0x400324);
  CHECK(pmc != SIZE_MAX && pmc < pbus && pbus < timer && timer < fb && fb < pramin && pramin < bar3 && bar3 < fifo && fifo < ctxprog &&
        ctxprog != SIZE_MAX);
  // The VGA lock is opened and closed again around the posted test, before anything else is written (7.1 step 3).
  CHECK(first_write(b, 0x6013d4) < pmc);
  // INTR_EN_0 is only ever written 0 during the start.
  for (uint64_t v : b.writes_to(0x140)) CHECK(v == 0);
  // The engines this unit does not drive are held in reset (PMC.ENABLE bits cleared), PGRAPH and PFIFO are not.
  const Nv50Chip chip = nv50test::chip(chipset);
  const uint32_t enable = static_cast<uint32_t>(b.peek(0x200));
  CHECK((enable & chip.enable_bits(Nv50Engine::Pgraph)) == chip.enable_bits(Nv50Engine::Pgraph));
  CHECK((enable & 0x100u) != 0);
  // (on GT215 PMPEG shares its bits with MSPPP, which is then out of reset with it: an unloaded falcon that cannot interrupt)
  const bool gt215_mpeg = chipset == 0xa3;
  for (Nv50Engine e : {Nv50Engine::Pvp, Nv50Engine::Pbsp, Nv50Engine::Ce0, Nv50Engine::Msppp}) {
    if (e == Nv50Engine::Msppp && gt215_mpeg) continue;
    if (nv50_has(chip.engines, e) && chip.enable_bits(e) != 0) CHECK((enable & chip.enable_bits(e)) == 0);
  }
  // PMPEG and PCRYPT are started after PGRAPH (7.1 step 12, 13.2, 13.4) when the chip has them.
  const Nv50EngineSet media = chip.engines & (nv50_engine_bit(Nv50Engine::Pmpeg) | nv50_engine_bit(Nv50Engine::Pcrypt));
  CHECK(r.device.active_engines() == (nv50_engine_bit(Nv50Engine::Pgraph) | nv50_engine_bit(Nv50Engine::Pfifo) | media));
  for (Nv50Engine e : {Nv50Engine::Pmpeg, Nv50Engine::Pcrypt}) {
    if (nv50_has(media, e)) CHECK((enable & chip.enable_bits(e)) == chip.enable_bits(e));
  }
  if (nv50_has(media, Nv50Engine::Pmpeg)) {
    CHECK(first_write_of(b, 0xb300, 0x00801ec1) > ctxprog && first_write_of(b, 0xb300, 0x00801ec1) != SIZE_MAX);
    CHECK(b.peek(0xb140) == 0xffffffffu);
  } else {
    CHECK(b.writes_to(0xb300).empty());
  }
  if (nv50_has(media, Nv50Engine::Pcrypt)) {
    CHECK(first_write_of(b, 0x102140, 0xffffffbf) > ctxprog && first_write_of(b, 0x102140, 0xffffffbf) != SIZE_MAX);
  } else {
    CHECK(b.writes_to(0x102140).empty());
  }
  CHECK(r.device.fb().vram.size == nv50test::kBoardVram);
  // The instance heap: 16 MiB (all of BAR3), 1 MiB aligned, at the top of the first heap.
  const Nv50InstmemConfig& im = r.device.instmem()->config();
  CHECK(im.heap_bytes == 16 * kMiB && (im.heap_address & (kMiB - 1)) == 0);
  CHECK(im.heap_address + im.heap_bytes <= r.device.fb().vram.heaps[0].end());
  CHECK(im.stolen_base == (r.board.integrated ? nv50test::kStolenBase : 0));
  CHECK(r.device.context_image_bytes() > 0 && r.device.context_image_bytes() % 4 == 0);
  CHECK(b.violations().empty() && r.board.vram.violations == 0);
  // A channel with its PGRAPH context set to the initial values.
  uint32_t id = 0;
  CHECK(r.device.open_channel(&id) == S::Ok && id == 1);
  CHECK(r.device.fifo()->has_context(id, Nv50FifoEngine::Graph));
  CHECK(r.device.create_object(id, 0xbeef3d, chip.row->class_3d) == S::Ok);
  CHECK(r.device.start_channel(id, 0x1000000, 512) == S::Ok);
  CHECK(r.device.close_channel(id) == S::Ok);
  const uint64_t device_allocations = r.board.arena.live_device_allocations();
  r.device.stop();
  CHECK(!r.device.running() && r.board.arena.live_device_allocations() < device_allocations);
  CHECK(b.writes_to(0x140).back() == 0 && b.writes_to(0x1708).back() == 0);
  CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
}

void refusals() {
  {
    // A board its VBIOS did not post (CR00 = CR1A = 0): the start fails before PMC is touched.
    Rig r(0x84);
    r.board.crtc[0x00] = 0;
    r.board.crtc[0x1a] = 0;
    CHECK(!r.start() && r.device.failed_step() == Nv50StartStep::Post && !r.device.running());
    CHECK(r.board.bar0.writes_to(0x200).empty() && r.board.bar0.writes_to(0x140).empty());
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // A secondary GPU without display (0x154c bit 2 clear) always needs the scripts (7.1 step 3).
    Rig r(0x94);
    r.board.bar0.poke(0x154c, 0x260);
    CHECK(!r.start() && r.device.failed_step() == Nv50StartStep::Post);
  }
  {
    // Another family behind the same id: nothing written.
    Rig r(0x84);
    r.board.bar0.poke(0x0, 0x04000000);   // NV40
    CHECK(!r.start() && r.device.failed_step() == Nv50StartStep::Identify);
    CHECK(r.board.bar0.write_count() == 0);
  }
  {
    Rig r(0x84);
    r.board.bar0.set_dead(true);
    CHECK(!r.start() && r.device.failed_step() == Nv50StartStep::Identify);
    CHECK(r.device.status()[0] != '\0');
  }
}

void check_undone(Rig& r, Nv50StartStep step) {
  CHECK(!r.device.running() && r.device.failed_step() == step);
  CHECK(r.board.bar0.writes_to(0x140).back() == 0);
  CHECK(r.board.arena.live_device_allocations() == 0);
  CHECK(r.board.arena.live_heap_allocations() == 0);
}

void step_failures() {
  {
    Rig r(0x84);
    r.board.bar0.poke(0x10020c, 0);   // no VRAM
    CHECK(!r.start());
    check_undone(r, Nv50StartStep::Fb);
  }
  {
    Rig r(0x84);
    r.board.vram.refuse_pramin = true;
    CHECK(!r.start());
    check_undone(r, Nv50StartStep::Instmem);
  }
  {
    Rig r(0x84);
    r.board.vram.refuse_bar3 = true;
    CHECK(!r.start());
    check_undone(r, Nv50StartStep::Instmem);
    CHECK(r.board.bar0.writes_to(0x1708).back() == 0 && r.board.bar0.writes_to(0x170c).back() == 0);
  }
  {
    // The runlist update never ends (10.5): PFIFO fails, the BARs are disabled again.
    Rig r(0x84);
    r.board.bar0.define(0x32ec).on_read([](uint64_t v) -> uint64_t { return v | 0x100; });
    CHECK(!r.start());
    check_undone(r, Nv50StartStep::Fifo);
    CHECK(r.board.bar0.writes_to(0x1708).back() == 0);
  }
  {
    // VRAM too small for the instance heap.
    Rig r(0x84);
    Nv50DeviceConfig c = r.config();
    c.instmem_bytes = 63 * kMiB;
    CHECK(!r.device.start(c));
    check_undone(r, Nv50StartStep::Instmem);
  }
  {
    // A failed start can be followed by a good one.
    Rig r(0x84);
    r.board.bar0.poke(0x10020c, 0);
    CHECK(!r.start());
    r.board.bar0.poke(0x10020c, static_cast<uint32_t>(nv50test::kBoardVram));
    CHECK(r.start() && r.device.running());
  }
}

void allocation_failures() {
  bool done = false;
  for (uint32_t n = 0; !done && n < 400; ++n) {
    Rig r(0x94);
    r.board.arena.fail_after(n);
    const bool started = r.start();
    r.board.arena.clear_failures();
    if (!started) {
      CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
      CHECK(r.device.failed_step() != Nv50StartStep::Done);
      continue;
    }
    done = true;
    r.device.stop();
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  CHECK(done);
}

// 14.1 with MSI: armed after start, the fast routine disarms and defers, the pass handles and re-arms (section 4).
void msi_service(uint16_t chipset, bool rearm_through_config) {
  Rig r(chipset);
  CHECK(r.start());
  Messages m;
  CHECK(!r.device.interrupt());   // not armed yet: not this device's
  CHECK(r.device.enable_interrupts(&m));
  RegisterModel& b = r.board.bar0;
  CHECK(b.writes_to(0x140).back() == 1 && !r.device.polling());
  CHECK(m.config_rearms == (rearm_through_config ? 1 : 0));
  CHECK(b.writes_to(0x088068).size() == (rearm_through_config ? 0u : 1u));
  // PTIMER alarm.
  b.poke(0x9140, 1);
  b.poke(0x9100, 1);
  b.clear_log();
  CHECK(r.device.interrupt());
  CHECK(b.wrote_exactly({{0x140, 0}}));
  CHECK(r.device.poll());   // the deferred pass (no thread here)
  CHECK(b.peek(0x9100) == 0 && b.writes_to(0x140).back() == 1);
  CHECK(r.device.stats().timer_alarms == 1 && r.device.stats().passes == 1);
  CHECK(m.config_rearms == (rearm_through_config ? 2 : 0));
  // An MSI with nothing pending is still re-armed.
  b.clear_log();
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(b.writes_to(0x140).back() == 1 && r.device.stats().unclaimed == 0);
  // PBUS MMIO fault (14.5).
  b.poke(0x1100, 0x8);
  b.poke(0x9084, 0x00123402);
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(b.peek(0x1100) == 0 && r.device.stats().mmio_faults == 1);
  // GPIO: line 3 rose.
  b.poke(0xe050, 0xffffffffu);
  b.poke(0xe054, 1u << 3);
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(r.device.stats().gpio == 1 && (r.device.stats().gpio_rising & (1u << 3)) != 0 && b.peek(0xe054) == 0);
  r.device.stop();
  CHECK(!r.device.interrupt());
}

// I5 in the device: the sensor started after PTIMER, the PBUS bit 16 route to the hysteresis handler on G84, polling on GT215, the
// clock read, and the sensor stopped with the device.
void thermal() {
  {
    Rig r(0x84);
    RegisterModel& b = r.board.bar0;
    b.poke(0x021000 + 0x1a8, 1);
    b.poke(0x020400, 61);
    CHECK(r.start() && r.device.thermal_status() == Nv50ThermStatus::Ok);
    CHECK(first_write(b, 0x020000) > first_write(b, 0x9220) && b.peek(0x020000) == 0x3ff && b.peek(0x0204c4) == 90);
    int32_t c = 0;
    CHECK(r.device.temperature(&c) == Nv50ThermStatus::Ok && c == 61);
    CHECK(r.device.temperature(nullptr) == Nv50ThermStatus::BadArgument);
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    b.poke(0x020400, 92);
    b.poke(0x020100, 0x8);
    b.poke(0x001100, 0x10000);
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(b.peek(0x0204c4) == 87 && r.device.thermal_state().interrupts == 1 && (r.device.thermal_state().active & 0x8) != 0);
    CHECK(b.writes_to(0x020100).back() == 0xffffffffu && b.peek(0x001100) == 0);
    Nv50Clocks clocks;
    CHECK(r.device.clocks(&clocks) && !r.device.clocks(nullptr));
    uint32_t percent = 0;
    CHECK(r.device.fan_percent(&percent) == Nv50ThermStatus::NoFan);   // the board's VBIOS has no fan GPIO
    r.device.stop();
    CHECK(b.peek(0x020000) == 0);
    CHECK(r.device.temperature(&c) == Nv50ThermStatus::NoSensor && !r.device.clocks(&clocks));
  }
  {
    Rig r(0xa3);
    RegisterModel& b = r.board.bar0;
    b.poke(0x021000 + 0x1a8, 1);
    b.poke(0x020400, 100);
    CHECK(r.start() && r.device.thermal_status() == Nv50ThermStatus::Ok && b.writes_to(0x020000).empty());
    int32_t c = 0;
    CHECK(r.device.temperature(&c) == Nv50ThermStatus::Ok && c == 100 && (r.device.thermal_state().active & 0x2) != 0);
  }
  {
    // Without the fuse the device still starts.
    Rig r(0x94);
    CHECK(r.start() && r.device.thermal_status() == Nv50ThermStatus::NoSensor);
  }
}

void fifo_faults() {
  Rig r(0x84);
  CHECK(r.start());
  Messages m;
  CHECK(r.device.enable_interrupts(&m));
  uint32_t id = 0;
  CHECK(r.device.open_channel(&id) == S::Ok && r.device.start_channel(id, 0x2000000, 256) == S::Ok);
  RegisterModel& b = r.board.bar0;
  // DMA_PUSHER on the channel (14.2): handled with 0x2500 saved, 0 and restored; the channel is stopped (15.5).
  b.poke(0x2500, 1);
  b.poke(0x3204, id);
  b.poke(0x3228, 4u << 29);
  b.poke(0x2100, 1u << 12);
  b.clear_log();
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(b.wrote_in_order({{0x2500, 0}, {0x2100, 1u << 12}, {0x2500, 1}}));
  CHECK(r.device.channel_faulted(id) && r.device.stats().dma_pusher == 1 && r.device.stats().channel_faults == 1);
  CHECK(b.wrote_in_order({{0x2600 + 4u * id, b.writes_to(0x2600 + 4u * id).at(0)}, {0x2600 + 4u * id, 0}}));
  CHECK((b.writes_to(0x2600 + 4u * id).at(0) & 0x80000000u) == 0);   // stopped first (bit 31 clear), then unbound
  CHECK(!r.device.fifo()->channel_running(id) && !r.device.fifo()->has_context(id, Nv50FifoEngine::Graph));
  CHECK(r.device.start_channel(id, 0x2000000, 256) == S::BadArgument);
  CHECK(r.device.close_channel(id) == S::Ok);

  // An MMU fault (14.4) on a second channel: read through the index register, acknowledged, the channel stopped.
  uint32_t second = 0;
  CHECK(r.device.open_channel(&second) == S::Ok && r.device.start_channel(second, 0x2000000, 256) == S::Ok);
  const Nv50Object block = r.device.fifo()->instance_block(second);
  r.board.latch_trap(block.address, 0x00, 0x02, 0x0a, 0x12'3456'7000ull);
  r.board.forced = 1u << 12;   // the faulting client's unit bit (PGRAPH) is what makes the FB check run
  b.clear_log();
  CHECK(r.device.interrupt() && r.device.poll());
  r.board.forced = 0;
  CHECK(r.board.trap_acks == 1 && r.device.stats().fb_faults == 1 && r.device.channel_faulted(second));
  const mf::NvMemFifoNv50Trap trap = r.device.last_vm_trap();
  CHECK(trap.instance == block.address && trap.address == 0x12'3456'7000ull && trap.read && trap.reason == 2 && trap.client == 0x0a);
  CHECK(r.device.close_channel(second) == S::Ok);
  r.device.stop();
}

// K1: PCOUNTER through the device: initialised at start (every domain in single mode, the record target off), record mode into one of the
// owner's channels through its DMA object, and the record target released before that channel is closed or faulted.
void pcounter() {
  using P = Nv50PcounterStatus;
  Rig r(0x94);
  RegisterModel& b = r.board.bar0;
  Nv50PcounterConfig single;
  CHECK(r.device.pcounter_start(0, single) == P::NotConfigured);   // not running
  CHECK(r.start());
  Messages m;
  CHECK(r.device.enable_interrupts(&m));
  CHECK(r.device.pcounter_status() == P::Ok);
  for (uint32_t d = 0; d < 8; ++d) CHECK(first_write_of(b, nv50_pc_reg(kPcCtrl, d), 0) != SIZE_MAX);
  CHECK(first_write_of(b, kPcRecordChan, 0) != SIZE_MAX && first_write_of(b, kPcGctrl, 0) != SIZE_MAX);
  CHECK(r.device.pcounter_start(1, single) == P::Ok);
  Nv50PcounterSample sample;
  CHECK(r.device.pcounter_read(1, &sample) == P::Ok && r.device.pcounter_stop(1) == P::Ok);
  CHECK(r.device.pcounter_start(8, single) == P::NoDomain);

  uint32_t id = 0;
  CHECK(r.device.open_channel(&id) == S::Ok && r.device.start_channel(id, 0x2000000, 256) == S::Ok);
  const mf::NvMemFifoDmaObject dma = mf::nvmf_dma_object_defaults(r.device.memfifo(), mf::NvMemFifoDmaTarget::Vm, 0, 0xffffffffffull);
  CHECK(r.device.create_dma_object(id, 0xcafe0001, dma) == S::Ok);
  CHECK(r.device.create_object(id, 0xcafe0002, 0x502d) == S::Ok);
  Nv50PcounterConfig record;
  record.mode = Nv50PcounterMode::Record;
  CHECK(r.device.pcounter_start_record(2, record, id, 0xcafe0009, 0x100000, 4096) == P::BadArgument);   // no such handle
  CHECK(r.device.pcounter_start_record(2, record, id, 0xcafe0002, 0x100000, 4096) == P::BadArgument);   // not a DMA object
  CHECK(r.device.pcounter_start_record(2, record, 99, 0xcafe0001, 0x100000, 4096) == P::BadArgument);   // no such channel
  b.clear_log();
  CHECK(r.device.pcounter_start_record(2, record, id, 0xcafe0001, 0x100000, 4096) == P::Ok && r.device.pcounter_recording());
  const Nv50Object block = r.device.fifo()->instance_block(id);
  const Optional<uint32_t> offset = r.device.fifo()->dma_object(id, 0xcafe0001);
  CHECK(offset.has_value() && b.writes_to(kPcRecordDma).size() == 1 && b.writes_to(kPcRecordDma).at(0) == offset.value());
  CHECK(b.writes_to(kPcRecordChan).size() == 1 && b.writes_to(kPcRecordChan).at(0) == ((block.address >> 12) | kPcRecordChanValid));
  // Closing the channel unbinds the record target before the channel is unbound from PFIFO.
  b.clear_log();
  CHECK(r.device.close_channel(id) == S::Ok && !r.device.pcounter_recording());
  const size_t unbound = first_write_of(b, kPcRecordChan, 0);
  CHECK(unbound != SIZE_MAX && unbound < first_write_of(b, 0x2600 + 4u * id, 0));

  // An MMU fault on the recording channel releases it too.
  CHECK(r.device.open_channel(&id) == S::Ok && r.device.start_channel(id, 0x2000000, 256) == S::Ok);
  CHECK(r.device.create_dma_object(id, 0xcafe0001, dma) == S::Ok);
  CHECK(r.device.pcounter_start_record(3, record, id, 0xcafe0001, 0x200000, 4096) == P::Ok);
  r.board.latch_trap(r.device.fifo()->instance_block(id).address, 0x0b, 0x02, 0x0f, 0x200000);
  r.board.forced = 1u << 12;
  CHECK(r.device.interrupt() && r.device.poll());
  r.board.forced = 0;
  CHECK(r.device.channel_faulted(id) && !r.device.pcounter_recording());
  CHECK(r.device.pcounter_start_record(3, record, id, 0xcafe0001, 0x200000, 4096) == P::BadArgument);   // a faulted channel
  CHECK(r.device.close_channel(id) == S::Ok);
  r.device.stop();
  CHECK(r.device.pcounter_start(0, single) == P::NotConfigured && r.device.pcounter_status() == P::NotConfigured);
}

void graph_errors() {
  Rig r(0x94);
  CHECK(r.start());
  Messages m;
  CHECK(r.device.enable_interrupts(&m));
  uint32_t id = 0;
  CHECK(r.device.open_channel(&id) == S::Ok && r.device.start_channel(id, 0x2000000, 256) == S::Ok);
  RegisterModel& b = r.board.bar0;
  const Nv50Object block = r.device.fifo()->instance_block(id);
  // A DATA_ERROR (14.3 step 2) of the channel.
  b.poke(0x40032c, static_cast<uint32_t>(block.address >> 12));
  b.poke(0x400110, 0x0d);
  b.poke(0x400100, 1u << 20);
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(b.peek(0x400100) == 0 && r.device.graph_errors(id) == 1 && r.device.stats().graph_data_errors == 1);
  CHECK(r.device.last_graph_interrupt().data_error_code == 0x0d);
  // An M2MF trap.
  b.poke(0x400108, 0x2);
  b.poke(0x406800, 0x2);
  b.poke(0x400100, 1u << 21);
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(r.device.graph_errors(id) == 2 && r.device.stats().graph_traps == 1 && !r.device.channel_faulted(id));
  CHECK(b.wrote_in_order({{0x400040, 2}, {0x400040, 0}, {0x406800, 0xc0000000u}}));
  r.device.stop();
}

uint32_t vram_word(const Nv50Object& o, uint64_t at) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{o.view[at + i]} << (8 * i);
  return v;
}

// PMPEG and PCRYPT on a running device (13.2, 13.4, 10.8): the context comes with the first object of the class, the interrupts are
// served and acknowledged, PCRYPT's errors are counted against the channel, and a PMPEG that never goes idle is left in reset.
void media() {
  {
    Rig r(0x84);
    CHECK(r.start());
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    RegisterModel& b = r.board.bar0;
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    CHECK(!r.device.fifo()->has_context(id, Nv50FifoEngine::Mpeg));
    CHECK(r.device.create_object(id, 0x1000, 0x8274) == S::Ok);
    const Nv50Object mpeg = r.device.fifo()->context_image(id, Nv50FifoEngine::Mpeg);
    CHECK(mpeg.valid() && mpeg.bytes == 512 && (mpeg.address & 0xfff) == 0);
    for (uint64_t at = 0; at < 512; at += 4) CHECK(vram_word(mpeg, at) == (at == 0x70 ? 0x00801ec1u : at == 0x7c ? 0x37cu : 0u));
    // A second object of the class shares the context; the same handle again is refused and leaves the context alone.
    CHECK(r.device.create_object(id, 0x1001, 0x8274) == S::Ok);
    CHECK(r.device.create_object(id, 0x1001, 0x8274) == S::Exists);
    CHECK(r.device.fifo()->context_image(id, Nv50FifoEngine::Mpeg).address == mpeg.address);
    // PCRYPT: a 256-byte zeroed context.
    CHECK(r.device.create_object(id, 0x2000, 0x74c1) == S::Ok);
    const Nv50Object crypt = r.device.fifo()->context_image(id, Nv50FifoEngine::Crypt);
    CHECK(crypt.valid() && crypt.bytes == 256);
    for (uint64_t at = 0; at < 256; at += 4) CHECK(vram_word(crypt, at) == 0);
    // A class of an engine this unit does not start (PVP): refused.
    CHECK(r.device.create_object(id, 0x3000, 0x7476) == S::BadArgument);

    // PMPEG's first-bind interrupt (INTR_0 bit 0).
    b.define(0xb100).write_one_to_clear();
    b.poke(0xb100, 1u << 24);
    b.poke(0xb230, 0x20);
    b.poke(0xb234, 0);
    r.board.forced = 1u << 0;
    b.define(0xb100).on_write([&r](uint64_t) { r.board.forced &= ~1u; });
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(r.device.stats().mpeg == 1 && r.device.stats().mpeg_binds == 1 && r.device.stats().mpeg_errors == 0);
    CHECK(b.peek(0xb308) == 0x100 && b.peek(0xb100) == 0 && b.peek(0xb230) == 1 && r.device.stats().unclaimed == 0);
    // PCRYPT ILLEGAL_MTHD on the channel (INTR_0 bit 14).
    const Nv50Object block = r.device.fifo()->instance_block(id);
    b.define(0x102130).write_one_to_clear();
    b.define(0x102130).on_write([&r](uint64_t) { r.board.forced &= ~(1u << 14); });
    b.poke(0x102130, 0x2);
    b.poke(0x102188, static_cast<uint32_t>(block.address >> 12));
    b.poke(0x102190, 0x500);
    r.board.forced = 1u << 14;
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(r.device.stats().crypt == 1 && r.device.stats().crypt_errors == 1 && r.device.media_errors(id) == 1);
    CHECK(r.device.last_crypt_interrupt().method == 0x500 && b.peek(0x102130) == 0 && b.peek(0x10200c) == 0x10);
    // QUERY: an event, no channel error.
    b.poke(0x102130, 0x80);
    r.board.forced = 1u << 14;
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(r.device.stats().crypt_queries == 1 && r.device.media_errors(id) == 1);
    // Close: both contexts are kicked out and freed with the channel; stop turns the engines' interrupts off.
    CHECK(r.device.close_channel(id) == S::Ok);
    r.device.stop();
    CHECK(b.peek(0xb140) == 0 && b.peek(0x102140) == 0);
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // G80: PMPEG (3174) without PCRYPT.
    Rig r(0x50);
    CHECK(r.start());
    CHECK(nv50_has(r.device.active_engines(), Nv50Engine::Pmpeg) && !nv50_has(r.device.active_engines(), Nv50Engine::Pcrypt));
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok && r.device.create_object(id, 0x10, 0x3174) == S::Ok);
    CHECK(r.device.create_object(id, 0x11, 0x74c1) == S::BadArgument);
    CHECK(r.device.close_channel(id) == S::Ok);
    r.device.stop();
  }
  {
    // A PMPEG that stays busy: the device starts without it (held in reset), PCRYPT still runs.
    Rig r(0x84);
    r.board.bar0.poke(0xb200, 1);
    CHECK(r.start());
    CHECK(!nv50_has(r.device.active_engines(), Nv50Engine::Pmpeg) && nv50_has(r.device.active_engines(), Nv50Engine::Pcrypt));
    CHECK((r.board.bar0.peek(0x200) & 0x00400002u) == 0 && r.board.bar0.peek(0xb140) == 0);
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok && r.device.create_object(id, 0x10, 0x8274) == S::BadArgument);
    r.device.stop();
  }
  {
    // Fused off (0x1540 bit 30 clear: no PMPEG or PCRYPT): never touched.
    Rig r(0x84);
    r.board.bar0.poke(0x1540, (0x3u << 24) | (0x3u << 16) | 0x3u);
    CHECK(r.start());
    CHECK(r.board.bar0.writes_to(0xb300).empty() && r.board.bar0.writes_to(0x102140).empty());
    r.device.stop();
  }
  {
    // Instance memory runs out for the context: the object is refused and nothing is left behind.
    Rig r(0x94);
    CHECK(r.start());
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    std::vector<Nv50Object> taken;
    for (uint32_t i = 0; i < 100000; ++i) {
      const Optional<Nv50Object> o = r.device.instmem()->allocate(0x1000, 0x1000);
      if (!o.has_value()) break;
      taken.push_back(o.value());
    }
    CHECK(!taken.empty());
    CHECK(r.device.create_object(id, 0x10, 0x8274) == S::OutOfMemory);
    CHECK(!r.device.fifo()->has_context(id, Nv50FifoEngine::Mpeg) && !r.device.fifo()->lookup(id, 0x10).has_value());
    // With room again the same object is made.
    for (const Nv50Object& o : taken) (void)r.device.instmem()->release(o);
    CHECK(r.device.create_object(id, 0x10, 0x8274) == S::Ok && r.device.fifo()->has_context(id, Nv50FifoEngine::Mpeg));
    r.device.stop();
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
}

// The falcon engines (8.2, 13.5): G98 with SEC's images from the owner, MSVLD's self-bootstrapping image and MSPPP's data / code pair
// from the firmware source, and no images for MSPDEC. Loads, starts, interrupts (SEC's dispatch error and query, MSVLD's halt),
// contexts, and the stop.
void falcons() {
  const uint8_t sec_code[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  const uint8_t sec_data[4] = {0xaa, 0xbb, 0xcc, 0xdd};
  static uint8_t msvld_image[300];
  for (uint32_t i = 0; i < sizeof(msvld_image); ++i) msvld_image[i] = static_cast<uint8_t>(i * 7 + 1);
  const uint8_t msppp_code[4] = {0x11, 0x22, 0x33, 0x44};
  const uint8_t msppp_data[4] = {0x55, 0x66, 0x77, 0x88};
  const hardware::driver::MemoryFirmwareSource::Image images[] = {
      {StringView("nouveau/nv98_fuc084"), ConstByteView(msvld_image, sizeof(msvld_image))},
      {StringView("nouveau/nv98_fuc086d"), ConstByteView(msppp_data, sizeof(msppp_data))},
      {StringView("nouveau/nv98_fuc086c"), ConstByteView(msppp_code, sizeof(msppp_code))},
  };
  hardware::driver::MemoryFirmwareSource source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 3));
  Rig r(0x98);
  RegisterModel& b = r.board.bar0;
  for (uint32_t base : {0x84000u, 0x85000u, 0x86000u, 0x87000u}) {
    b.poke(base + 0x108, 0x40 | (0x20u << 9));        // HWCFG: 16 KiB IMEM, 8 KiB DMEM
    b.define(base + 0x004).clears(base + 0x008);      // IRQSCLR clears IRQSTAT
  }
  b.poke(0x87008, 0x10);                              // SEC's boot ROM has halted (8.2 step 2, version 0)
  Nv50DeviceConfig c = r.config();
  c.falcons.source = &source;
  c.falcons.sec_code = ConstByteView(sec_code, sizeof(sec_code));
  c.falcons.sec_data = ConstByteView(sec_data, sizeof(sec_data));
  CHECK(r.device.start(c));
  const Nv50EngineSet active = r.device.active_engines();
  CHECK(nv50_has(active, Nv50Engine::Sec) && nv50_has(active, Nv50Engine::Msvld) && nv50_has(active, Nv50Engine::Msppp));
  CHECK(!nv50_has(active, Nv50Engine::Mspdec) && r.device.falcon_state(Nv50Engine::Mspdec) == Nv50FalconState::NoFirmware);
  CHECK(r.device.falcon_state(Nv50Engine::Sec) == Nv50FalconState::Running);
  // MSPDEC is held in reset; the others are not.
  CHECK((b.peek(0x200) & 0x01020000u) == 0 && (b.peek(0x200) & 0x04008000u) == 0x04008000u && (b.peek(0x200) & 0x00400002u) == 0x00400002u);
  CHECK(b.writes_to(0x85100).empty());
  // SEC: the boot-ROM halt acknowledged, interrupts masked, the version-0 PIO upload of code then data (zero-padded), the start.
  CHECK(b.wrote_in_order({{0x87004, 0x10}, {0x87014, 0xffffffffu}, {0x87ff8, 0x00100000}, {0x87ff4, 0x04030201}, {0x87ff4, 0x08070605},
                          {0x87ff8, 0}, {0x87ff4, 0xddccbbaa}, {0x8710c, 1}, {0x87104, 0}, {0x87100, 2}, {0x87048, 3}}));
  CHECK(b.writes_to(0x87010).empty());   // SEC gets no video interrupt routing
  // MSVLD: the image in a 256-byte aligned VRAM buffer, DMA'd in, then the start and the video routing (8.2 steps 4-6).
  const std::vector<uint64_t> base = b.writes_to(0x84110);
  CHECK(base.size() == 1);
  const uint64_t buffer = base.empty() ? 0 : base[0] << 8;
  CHECK(b.wrote_in_order({{0x84618, 0x04000000}, {0x8411c, 0}, {0x84110, buffer >> 8}, {0x84114, 0}, {0x84118, 0x6610}, {0x8410c, 1},
                          {0x84100, 2}, {0x84048, 3}, {0x84010, 0xffd2}, {0x8401c, 0xfff2}}));
  uint8_t* vram = r.board.vram.data();
  CHECK(buffer + 512 <= r.board.vram.size() && memcmp(vram + buffer, msvld_image, sizeof(msvld_image)) == 0);
  for (uint64_t i = sizeof(msvld_image); i < 512 && buffer + 512 <= r.board.vram.size(); ++i) CHECK(vram[buffer + i] == 0);
  // MSPPP: the data / code pair by PIO.
  CHECK(b.wrote_in_order({{0x86ff8, 0x00100000}, {0x86ff4, 0x44332211}, {0x86ff8, 0}, {0x86ff4, 0x88776655}, {0x86100, 2}}));

  Messages m;
  CHECK(r.device.enable_interrupts(&m));
  uint32_t id = 0;
  CHECK(r.device.open_channel(&id) == S::Ok);
  CHECK(r.device.create_object(id, 0x10, 0x88b4) == S::Ok);   // SEC
  const Nv50Object sec_ctx = r.device.fifo()->context_image(id, Nv50FifoEngine::Crypt);
  CHECK(sec_ctx.valid() && sec_ctx.bytes == 256);
  CHECK(r.device.create_object(id, 0x11, 0x88b1) == S::Ok);   // MSVLD
  CHECK(r.device.fifo()->context_image(id, Nv50FifoEngine::Bsp).bytes == 256);
  CHECK(r.device.create_object(id, 0x12, 0x88b2) == S::BadArgument);   // MSPDEC: not running

  // SEC ILLEGAL_MTHD (code 0) on method 0x340, subchannel 2 (13.5 step 3), on this channel.
  const Nv50Object block = r.device.fifo()->instance_block(id);
  b.poke(0x8701c, 0x40);
  b.poke(0x87040, ((0x340u >> 2) << 16) | (2u << 27) | 0);
  b.poke(0x87044, 0x1234);
  b.poke(0x87050, static_cast<uint32_t>(block.address >> 12));
  b.poke(0x87008, 0x40);
  r.board.forced = 1u << 14;
  b.define(0x87004).on_write([&r](uint64_t) { r.board.forced &= ~(1u << 14); });
  CHECK(r.device.interrupt() && r.device.poll());
  const Nv50FalconInterrupt fi = r.device.last_falcon_interrupt();
  CHECK(fi.method_error && fi.dispatch.status == hardware::nv_falcon::NvFalconDispatchStatus::IllegalMethod && fi.dispatch.method == 0x340 &&
        fi.dispatch.subchannel == 2 && fi.dispatch.data == 0x1234);
  CHECK(r.device.media_errors(id) == 1 && r.device.stats().falcon_method_errors == 1 && (b.peek(0x87008) & 0x40) == 0);
  CHECK(r.device.stats().unclaimed == 0);
  // SEC QUERY (code 3): an event.
  b.poke(0x87040, 3);
  b.poke(0x87008, 0x40);
  r.board.forced = 1u << 14;
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(r.device.stats().falcon_queries == 1 && r.device.media_errors(id) == 1);
  // MSVLD halted (bit 4, routed to the host by 0xfff2).
  b.define(0x84004).on_write([&r](uint64_t) { r.board.forced &= ~(1u << 15); });
  b.poke(0x8401c, 0xfff2);
  b.poke(0x84008, 0x10);
  r.board.forced = 1u << 15;
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(r.device.falcon_state(Nv50Engine::Msvld) == Nv50FalconState::Halted && r.device.stats().falcon_halts == 1);
  CHECK(b.peek(0x84008) == 0);
  // Bits the engine routes to its own microcode (0, 2, 3 under 0xfff2) are not the host's.
  b.poke(0x84008, 0x1);
  r.board.forced = 1u << 15;
  const uint64_t falcon_before = r.device.stats().falcon;
  CHECK(r.device.interrupt() && r.device.poll());
  CHECK(r.device.stats().falcon == falcon_before && b.peek(0x84008) == 1);
  r.board.forced = 0;

  CHECK(r.device.close_channel(id) == S::Ok);
  r.device.stop();
  // 8.2 step 7: ITFEN bits 1:0 cleared and every interrupt masked on each running engine; the bootstrap buffer freed.
  CHECK((b.peek(0x87048) & 3) == 0 && b.writes_to(0x87014).back() == 0xffffffffu);
  CHECK((b.peek(0x84048) & 3) == 0 && (b.peek(0x86048) & 3) == 0);
  CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
}

void falcon_failures() {
  {
    // GT215: the copy engine with the owner's microcode (version from HWCFG1: 0 here, so the PIO upload); no video images at all.
    Rig r(0xa3);
    const uint8_t ce_code[4] = {9, 9, 9, 9};
    r.board.bar0.poke(0x104108, 0x40 | (0x20u << 9));
    Nv50DeviceConfig c = r.config();
    c.falcons.ce_code = ConstByteView(ce_code, sizeof(ce_code));
    CHECK(r.device.start(c));
    CHECK(nv50_has(r.device.active_engines(), Nv50Engine::Ce0) && !nv50_has(r.device.active_engines(), Nv50Engine::Msvld));
    CHECK(r.board.bar0.peek(0x104048) == 3 && (r.board.bar0.peek(0x200) & 0x00802000u) == 0x00802000u);
    // MSPPP has no images but shares its reset bits with PMPEG, which runs: it is left out of reset, stopped, interrupts masked.
    CHECK(r.device.falcon_state(Nv50Engine::Msppp) == Nv50FalconState::NoFirmware && nv50_has(r.device.active_engines(), Nv50Engine::Pmpeg));
    CHECK((r.board.bar0.peek(0x200) & 0x00400002u) == 0x00400002u);
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok && r.device.create_object(id, 0x1, 0x85b5) == S::Ok);
    CHECK(r.device.fifo()->context_image(id, Nv50FifoEngine::Ce0).bytes == 256);
    r.device.stop();
  }
  {
    // An image too large for the falcon's IMEM: the engine fails, is held in reset, and the device runs without it.
    Rig r(0x98);
    static uint8_t big[0x5000];
    r.board.bar0.poke(0x87108, 0x40 | (0x20u << 9));
    r.board.bar0.poke(0x87008, 0x10);
    Nv50DeviceConfig c = r.config();
    c.falcons.sec_code = ConstByteView(big, sizeof(big));
    CHECK(r.device.start(c));
    CHECK(r.device.falcon_state(Nv50Engine::Sec) == Nv50FalconState::Failed && !nv50_has(r.device.active_engines(), Nv50Engine::Sec));
    CHECK((r.board.bar0.peek(0x200) & 0x02004000u) == 0);
    r.device.stop();
  }
  {
    // SEC's boot ROM never halts (8.2 step 2): Failed after 2 s.
    Rig r(0x98);
    const uint8_t code[4] = {1, 2, 3, 4};
    Nv50DeviceConfig c = r.config();
    c.falcons.sec_code = ConstByteView(code, sizeof(code));
    CHECK(r.device.start(c));
    CHECK(r.device.falcon_state(Nv50Engine::Sec) == Nv50FalconState::Failed);
    r.device.stop();
  }
}

// The VP2 xtensa engines (8.3, 13.3) on G84: PVP with its image from the firmware source, PBSP without one. The load sequence word by
// word, the image in a 0x1000-aligned 0x40000-byte VRAM buffer, the boot interrupt that opens the FIFO interface, faults and the
// watchdog, the 0x10000-byte context, the stop.
void xtensas() {
  static uint8_t vp_image[300];
  for (uint32_t i = 0; i < sizeof(vp_image); ++i) vp_image[i] = static_cast<uint8_t>(i * 5 + 3);
  const hardware::driver::MemoryFirmwareSource::Image images[] = {
      {StringView("nouveau/nv84_xuc00f"), ConstByteView(vp_image, sizeof(vp_image))},
  };
  hardware::driver::MemoryFirmwareSource source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 1));
  {
    Rig r(0x84);
    RegisterModel& b = r.board.bar0;
    Nv50DeviceConfig c = r.config();
    c.falcons.source = &source;
    CHECK(r.device.start(c));
    CHECK(nv50_has(r.device.active_engines(), Nv50Engine::Pvp) && !nv50_has(r.device.active_engines(), Nv50Engine::Pbsp));
    CHECK(r.device.xtensa_state(Nv50Engine::Pvp) == Nv50XtensaState::Loaded);
    CHECK(r.device.xtensa_state(Nv50Engine::Pbsp) == Nv50XtensaState::NoFirmware);
    // PVP out of reset, PBSP held in reset and never written.
    CHECK((b.peek(0x200) & 0x01020000u) == 0x01020000u && (b.peek(0x200) & 0x04008000u) == 0);
    CHECK(b.writes_to(0x103d10).empty() && b.writes_to(0x103c20).empty());
    // 8.3 steps 2-7.
    const std::vector<uint64_t> region = b.writes_to(0xfcc0);
    CHECK(region.size() == 1);
    const uint64_t buffer = region.empty() ? 0 : region[0] << 8;
    CHECK((buffer & 0xfff) == 0 && buffer != 0);
    const uint32_t boot0 = static_cast<uint32_t>(b.peek(0x0));
    CHECK(b.wrote_in_order({{0xfd10, 0x1fffffff}, {0xfd08, 0x0fffffff}, {0xfd28, 0x9c544}, {0xfc20, 0x3f}, {0xfd84, 0x3f},
                            {0xfcc0, buffer >> 8}, {0xfcc4, 0x1c}, {0xfcc8, 0x400}, {0xfde0, boot0}, {0xfce8, 0xf}, {0xfc20, 0x3f},
                            {0xfd84, 0x3f}}));
    CHECK(b.writes_to(0xfd94).empty());   // the FIFO interface stays closed until the microcode has booted
    uint8_t* vram = r.board.vram.data();
    CHECK(buffer + 0x40000 <= r.board.vram.size());
    if (buffer + 0x40000 <= r.board.vram.size()) {
      CHECK(memcmp(vram + buffer, vp_image, sizeof(vp_image)) == 0);
      bool zero = true;
      for (uint64_t i = sizeof(vp_image); i < 0x40000; ++i) zero &= vram[buffer + i] == 0;
      CHECK(zero);
    }

    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    CHECK(r.device.create_object(id, 0x10, 0x7476) == S::Ok);
    const Nv50Object ctx = r.device.fifo()->context_image(id, Nv50FifoEngine::Vp);
    CHECK(ctx.valid() && ctx.bytes == 0x10000);
    for (uint64_t at = 0; at < 0x10000; at += 0x400) CHECK(vram_word(ctx, at) == 0);
    CHECK(r.device.create_object(id, 0x11, 0x74b0) == S::BadArgument);   // PBSP: not loaded
    const Nv50Object block = r.device.fifo()->instance_block(id);

    // An X2H interrupt before the microcode reports itself booted: acknowledged, the FIFO interface stays closed.
    b.define(0xfc20).write_one_to_clear();
    b.define(0xfc20).on_write([&r](uint64_t) { r.board.forced &= ~(1u << 17); });
    b.poke(0xfc28, static_cast<uint32_t>(block.address >> 12));
    b.poke(0xfc20, 0x4);
    r.board.forced = 1u << 17;
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(r.device.stats().xtensa == 1 && r.device.stats().xtensa_booted == 0 && b.peek(0xfc20) == 0 && b.writes_to(0xfd94).empty());
    CHECK(r.device.last_xtensa_interrupt().x2h && r.device.stats().unclaimed == 0);
    // Booted (0xd04 = 0x10001, 0xd0c = 0x200, a channel current, nothing left): FIFO_CTRL = 0x111 (8.3 step 8).
    b.poke(0xfd04, 0x10001);
    b.poke(0xfd0c, 0x200);
    b.poke(0xfc20, 0x4);
    r.board.forced = 1u << 17;
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(b.peek(0xfd94) == 0x111 && r.device.stats().xtensa_booted == 1);
    CHECK(r.device.xtensa_state(Nv50Engine::Pvp) == Nv50XtensaState::Running && r.device.last_xtensa_interrupt().fifo_opened);
    // VM fault and limit fault: counted against the channel the engine ran.
    b.poke(0xfc20, 0x8);
    r.board.forced = 1u << 17;
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(r.device.stats().xtensa_faults == 1 && r.device.media_errors(id) == 1 && r.device.last_xtensa_interrupt().vm_fault);
    b.poke(0xfd3c, 0x12345600);
    b.poke(0xfc20, 0x20);
    r.board.forced = 1u << 17;
    CHECK(r.device.interrupt() && r.device.poll());
    const Nv50XtensaInterrupt limit = r.device.last_xtensa_interrupt();
    CHECK(limit.limit_fault && limit.limit_address == 0x12345600 && limit.instance == block.address && r.device.media_errors(id) == 2);
    // The watchdog: the engine hung.
    b.poke(0xfc20, 0x10);
    r.board.forced = 1u << 17;
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(r.device.xtensa_state(Nv50Engine::Pvp) == Nv50XtensaState::Hung && r.device.stats().xtensa_watchdogs == 1);
    r.board.forced = 0;

    CHECK(r.device.close_channel(id) == S::Ok);
    b.clear_log();
    r.device.stop();
    // 8.3 step 9.
    CHECK(b.wrote_in_order({{0xfd84, 0}, {0xfd94, 0}}));
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // Both images, PBSP's one byte too large: PBSP fails and is held in reset, PVP runs with the BSP clock-gating value unused.
    static uint8_t too_big[0x40001];
    const hardware::driver::MemoryFirmwareSource::Image both[] = {
        {StringView("nouveau/nv84_xuc00f"), ConstByteView(vp_image, sizeof(vp_image))},
        {StringView("nouveau/nv84_xuc103"), ConstByteView(too_big, sizeof(too_big))},
    };
    hardware::driver::MemoryFirmwareSource two(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(both, 2));
    Rig r(0x94);
    Nv50DeviceConfig c = r.config();
    c.falcons.source = &two;
    CHECK(r.device.start(c));
    CHECK(r.device.xtensa_state(Nv50Engine::Pbsp) == Nv50XtensaState::Failed && r.device.xtensa_state(Nv50Engine::Pvp) == Nv50XtensaState::Loaded);
    CHECK((r.board.bar0.peek(0x200) & 0x04008000u) == 0 && r.board.bar0.writes_to(0x103d28).empty());
    r.device.stop();
  }
  {
    // A PBSP image that fits exactly (0x40000 bytes): loaded with the BSP clock gating; the boot opens FIFO_CTRL with 0x1111.
    static uint8_t exact[0x40000];
    const hardware::driver::MemoryFirmwareSource::Image bsp[] = {{StringView("nouveau/nv84_xuc103"), ConstByteView(exact, sizeof(exact))}};
    hardware::driver::MemoryFirmwareSource one(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(bsp, 1));
    Rig r(0x84);
    RegisterModel& b = r.board.bar0;
    b.define(0x103c20).write_one_to_clear();
    Nv50DeviceConfig c = r.config();
    c.falcons.source = &one;
    CHECK(r.device.start(c));
    CHECK(r.device.xtensa_state(Nv50Engine::Pbsp) == Nv50XtensaState::Loaded && b.peek(0x103d28) == 0x90044);
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    // Booted with INTR already clear: the handler still opens the FIFO interface (nvkm checks on every pass).
    b.poke(0x103d04, 0x10001);
    b.poke(0x103d0c, 0x200);
    b.poke(0x103c28, 0x1234);
    r.board.forced = 1u << 15;
    b.define(0x103d94).on_write([&r](uint64_t) { r.board.forced &= ~(1u << 15); });
    CHECK(r.device.interrupt() && r.device.poll());
    CHECK(b.peek(0x103d94) == 0x1111 && r.device.xtensa_state(Nv50Engine::Pbsp) == Nv50XtensaState::Running);
    r.device.stop();
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // An allocation failure at every index with PVP's image: the device either does not start (everything undone) or starts with PVP
    // loaded or left out (its image could not be read: NoFirmware; its VRAM buffer could not be had: Failed), and nothing is left behind.
    bool loaded = false;
    for (uint32_t n = 0; n < 400 && !loaded; ++n) {
      Rig r(0x84);
      Nv50DeviceConfig c = r.config();
      c.falcons.source = &source;
      r.board.arena.fail_after(n);
      const bool started = r.device.start(c);
      r.board.arena.clear_failures();
      if (started) {
        const Nv50XtensaState state = r.device.xtensa_state(Nv50Engine::Pvp);
        CHECK(state != Nv50XtensaState::Running && state != Nv50XtensaState::Hung);   // (Absent: no memory for the engines' record)
        if (state != Nv50XtensaState::Loaded) CHECK((r.board.bar0.peek(0x200) & 0x01020000u) == 0 && r.board.bar0.writes_to(0xfd10).empty());
        loaded = state == Nv50XtensaState::Loaded;
        r.device.stop();
      }
      CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
    }
    CHECK(loaded);
  }
}

// 9.2 (D3b): the compression tag pool. 0x100320 = count - 1; a compressed mapping takes its cells from one allocation of the pool and
// lands in the PTE's tag and mode fields; the IGPs have no pool.
void comptags() {
  {
    Rig r(0x94);
    r.board.bar0.poke(0x100320, 0x3f);   // 64 cells
    CHECK(r.start());
    CHECK(r.device.comptag_cells() == 64);
    // SINGLE: one cell per 64 KiB; DOUBLE: two.
    const Optional<uint32_t> a = r.device.allocate_comptags(0x40000, 1);
    const Optional<uint32_t> b = r.device.allocate_comptags(0x20000, 2);
    CHECK(a.has_value() && b.has_value());
    CHECK(!r.device.allocate_comptags(0x10000, 0).has_value() && !r.device.allocate_comptags(0x10000, 3).has_value());
    CHECK(!r.device.allocate_comptags(0, 1).has_value());
    CHECK(!r.device.allocate_comptags(65 * 0x10000ull, 1).has_value());   // more than the pool
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    mf::NvMemFifoMapRequest map;
    map.va = 0x20000000;
    map.bytes = 0x40000;
    map.physical = 0x400000;
    map.page_shift = 16;
    map.kind = 0x70;
    map.nv50_comp = 1;
    map.tags = true;
    map.comptag_first = a.value_or(0);
    CHECK(r.device.map(id, map) == S::Ok);
    const Optional<mf::NvMemFifoTranslation> t = r.device.fifo()->vm(id)->translate(map.va + 0x30000);
    CHECK(t.has_value() && t.value().pte.comp_mode == 1 && t.value().pte.kind == 0x70);
    // The fourth 64 KiB page's cell (MemoryAndFifo writes each page's own tag into a run: status file R2).
    CHECK(t.has_value() && t.value().pte.comptag == a.value_or(0) + 3);
    CHECK(r.device.unmap(id, map.va, map.bytes) == S::Ok);
    // Cells outside any allocation, a range running past its allocation, system memory, compression without tags: refused.
    mf::NvMemFifoMapRequest bad = map;
    bad.comptag_first = 60;
    CHECK(r.device.map(id, bad) == S::BadArgument);
    bad = map;
    bad.comptag_first = a.value_or(0) + 1;
    CHECK(r.device.map(id, bad) == S::BadArgument);
    bad = map;
    bad.aperture = mf::NvMemFifoAperture::SystemCoherent;
    CHECK(r.device.map(id, bad) == S::BadArgument);
    bad = map;
    bad.tags = false;
    CHECK(r.device.map(id, bad) != S::Ok);
    // DOUBLE mode over b's four cells.
    mf::NvMemFifoMapRequest twice = map;
    twice.bytes = 0x20000;
    twice.nv50_comp = 2;
    twice.comptag_first = b.value_or(0);
    CHECK(r.device.map(id, twice) == S::Ok);
    const Optional<mf::NvMemFifoTranslation> t2 = r.device.fifo()->vm(id)->translate(twice.va + 0x10000);
    CHECK(t2.has_value() && t2.value().pte.comp_mode == 2 && t2.value().pte.comptag == b.value_or(0) + 2);
    CHECK(r.device.unmap(id, twice.va, twice.bytes) == S::Ok);
    // Release: once only, then the cells are free again.
    CHECK(r.device.release_comptags(a.value_or(0)) && !r.device.release_comptags(a.value_or(0)));
    CHECK(r.device.map(id, map) == S::BadArgument);   // its cells are no longer the owner's
    CHECK(r.device.allocate_comptags(0x40000, 1).has_value());
    CHECK(r.device.close_channel(id) == S::Ok);
    r.device.stop();
    CHECK(!r.device.allocate_comptags(0x10000, 1).has_value());   // not running
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // No tags (0x100320 = 0) and an IGP: no pool.
    Rig r(0x84);
    CHECK(r.start());
    CHECK(r.device.comptag_cells() == 0 && !r.device.allocate_comptags(0x10000, 1).has_value());
    r.device.stop();
    Rig igp(0xaa);
    igp.board.bar0.poke(0x100320, 0x3f);
    CHECK(igp.start());
    CHECK(igp.device.comptag_cells() == 0 && !igp.device.allocate_comptags(0x10000, 1).has_value());
    igp.device.stop();
  }
}

// 15.5 suspend and resume (I6): the channels stay open across the sleep. Suspend stops and kicks them, saves the whole instance heap and
// disables the BARs; the test then scribbles over the heap (VRAM is not kept) and resume puts everything back, rebinds the channel and
// reloads the context program and the media engines.
void suspend_resume(uint16_t chipset) {
  static uint8_t vp_image[64];
  const hardware::driver::MemoryFirmwareSource::Image images[] = {{StringView("nouveau/nv84_xuc00f"), ConstByteView(vp_image, sizeof(vp_image))}};
  hardware::driver::MemoryFirmwareSource source(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images, 1));
  Rig r(chipset);
  RegisterModel& b = r.board.bar0;
  b.define(0x088068).width(1);   // the MSI re-arm byte in the BAR0 mirror of the configuration space (section 4)
  Nv50DeviceConfig c = r.config();
  c.falcons.source = &source;
  CHECK(r.device.start(c));
  Messages m;
  CHECK(r.device.enable_interrupts(&m));
  const Nv50Chip chip = nv50test::chip(chipset);
  uint32_t id = 0;
  CHECK(r.device.open_channel(&id) == S::Ok);
  CHECK(r.device.create_object(id, 0x3d, chip.row->class_3d) == S::Ok);
  mf::NvMemFifoMapRequest map;
  map.va = 0x1000000;
  map.bytes = 0x10000;
  map.physical = 0x200000;
  map.page_shift = 16;
  CHECK(r.device.map(id, map) == S::Ok);
  CHECK(r.device.start_channel(id, 0x1000000, 512) == S::Ok);
  const uint32_t table = static_cast<uint32_t>(b.peek(0x2600 + 4 * id));
  CHECK((table & 0x80000000u) != 0);
  const Nv50Object block = r.device.fifo()->instance_block(id);
  const Nv50Object graph = r.device.fifo()->context_image(id, Nv50FifoEngine::Graph);
  const Nv50InstmemConfig im = r.device.instmem()->config();
  const Optional<mf::NvMemFifoTranslation> mapped = r.device.fifo()->vm(id)->translate(map.va);
  CHECK(mapped.has_value() && block.valid());

  b.clear_log();
  CHECK(r.device.suspend());
  CHECK(r.device.suspended() && !r.device.running() && r.device.failed_step() == Nv50StartStep::Done);
  CHECK(std::string(r.device.status()) == "suspended");
  // Disarmed, the channel stopped then unbound, its PGRAPH context kicked (its six words kept), the BARs disabled.
  CHECK(b.writes_to(0x140).back() == 0);
  CHECK(b.wrote_in_order({{0x2600 + 4 * id, table & 0x7fffffffu}, {0x2600 + 4 * id, 0}}));
  CHECK(b.peek(0x1708) == 0 && b.peek(0x170c) == 0);
  // The context kick of 10.8 (0xb860 on G80, 0x2520 on G84+), the image still attached.
  CHECK(!b.writes_to(chipset == 0x50 ? 0xb860 : 0x2520).empty());
  CHECK(r.device.fifo()->has_context(id, Nv50FifoEngine::Graph));
  // Every channel call is refused while suspended; the fast routine says "not mine".
  uint32_t other = 0;
  CHECK(r.device.open_channel(&other) == S::NotReady && r.device.kick(id, 1) == S::NotReady && r.device.map(id, map) == S::NotReady);
  CHECK(!r.device.interrupt());
  CHECK(!r.device.start(c));   // not over a suspended device
  // The heap as the device left it, then VRAM loses it.
  uint8_t* vram = r.board.vram.data();
  std::vector<uint8_t> before(vram + im.heap_address, vram + im.heap_address + im.heap_bytes);
  memset(vram + im.heap_address, 0x5a, im.heap_bytes);
  b.poke(0x2600 + 4 * id, 0);

  b.clear_log();
  // (the board model is posted and has no VBIOS image: a resume that must POST is suspend_failures')
  const bool resumed = r.device.resume(c);
  CHECK(resumed);
  if (!resumed) return;
  CHECK(r.device.running() && !r.device.suspended() && r.device.stats().resumes == 1);
  CHECK(memcmp(vram + im.heap_address, before.data(), im.heap_bytes) == 0);
  // PRAMIN onto the heap before the BAR registers; the BARs back; PFIFO initialised; the channel bound then started again; PGRAPH's
  // context program uploaded again; PVP loaded again.
  CHECK(b.wrote_in_order({{0x1700, im.heap_address >> 16}}));
  CHECK(first_write(b, 0x1700) < first_write(b, 0x1708) && b.peek(0x1708) != 0);
  CHECK(b.wrote_in_order({{0x2600 + 4 * id, table & 0x7fffffffu}, {0x2600 + 4 * id, table}}));
  CHECK(first_write(b, 0x2140) != SIZE_MAX && first_write(b, 0x400324) != SIZE_MAX);
  CHECK(b.writes_to(0xfcc0).size() == (nv50_has(chip.engines, Nv50Engine::Pvp) ? 1u : 0u));
  CHECK(r.device.fifo()->context_image(id, Nv50FifoEngine::Graph).address == graph.address);
  // The channel's VM and objects survived: the mapping still translates, the object is still in RAMHT.
  const Optional<mf::NvMemFifoTranslation> t = r.device.fifo()->vm(id)->translate(map.va);
  CHECK(t.has_value() && mapped.has_value() && t.value().pte.address == mapped.value().pte.address);
  CHECK(r.device.fifo()->lookup(id, 0x3d).has_value() && r.device.kick(id, 2) == S::Ok);
  CHECK(r.device.enable_interrupts(&m));
  CHECK(r.device.close_channel(id) == S::Ok);
  r.device.stop();
  CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  CHECK(b.violations().empty() && r.board.vram.violations == 0);
}

void suspend_failures() {
  {
    // No memory for the heap copy: the suspend fails and the device is stopped.
    Rig r(0x94);
    CHECK(r.start());
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    r.board.arena.fail_after(0);
    CHECK(!r.device.suspend());
    r.board.arena.clear_failures();
    CHECK(!r.device.running() && !r.device.suspended() && r.device.failed_step() == Nv50StartStep::Instmem);
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
    CHECK(!r.device.suspend());   // not running
    CHECK(r.start());             // starts again from scratch
    r.device.stop();
  }
  {
    // Another chip answers after the sleep: resume fails at identification, everything is freed.
    Rig r(0x94);
    CHECK(r.start());
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    CHECK(r.device.suspend());
    r.board.bar0.poke(0x0, (0x96u << 20) | 0xa1);
    CHECK(!r.device.resume(r.config()));
    CHECK(r.device.failed_step() == Nv50StartStep::Identify && !r.device.running() && !r.device.suspended());
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // The VideoBios resume rule asks for a POST, and there is no VBIOS image to run: resume fails at devinit.
    Rig r(0x84);
    CHECK(r.start());
    CHECK(r.device.suspend());
    Nv50DeviceConfig c = r.config();
    c.force_post = true;
    CHECK(!r.device.resume(c) && r.device.failed_step() == Nv50StartStep::Post);
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // A device that does not answer after the sleep.
    Rig r(0x84);
    CHECK(r.start());
    CHECK(r.device.suspend());
    r.board.bar0.poke(0x0, 0xffffffffu);
    CHECK(!r.device.resume(r.config()) && r.device.failed_step() == Nv50StartStep::Identify);
    r.device.stop();
    CHECK(r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
  }
  {
    // Stopped while suspended: everything is freed.
    Rig r(0xa3);
    CHECK(r.start());
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    CHECK(r.device.suspend());
    r.device.stop();
    CHECK(!r.device.suspended() && r.board.arena.live_device_allocations() == 0 && r.board.arena.live_heap_allocations() == 0);
    // A resume of a device that is not suspended only says whether it runs.
    CHECK(!r.device.resume(r.config()));
  }
}

void storms() {
  {
    // The display (bit 26) keeps interrupting and nothing here can hold it: after kStormPasses the device stops arming and polls.
    Rig r(0x94);
    CHECK(r.start());
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    r.board.forced = 1u << 26;
    for (uint32_t i = 0; i < Nv50Device::kStormPasses; ++i) {
      CHECK(r.device.interrupt());
      CHECK(r.device.poll());
    }
    CHECK(r.device.polling() && (r.device.stats().masked_bits & (1u << 26)) != 0);
    CHECK(r.board.bar0.writes_to(0x140).back() == 0 && !r.device.interrupt());
    CHECK(r.device.stats().unclaimed == Nv50Device::kStormPasses && r.device.stats().last_unclaimed == (1u << 26));
    // Polling goes on serving the units.
    r.board.bar0.poke(0x9140, 1);
    r.board.bar0.poke(0x9100, 1);
    CHECK(r.device.poll() && r.device.stats().timer_alarms == 1);
    r.device.stop();
  }
  {
    // A video engine's bit (0, PMPEG on G84) that keeps coming: the engine is held in reset and the device stays armed.
    Rig r(0x84);
    CHECK(r.start());
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    r.board.forced = 1u << 0;
    for (uint32_t i = 0; i < Nv50Device::kStormPasses; ++i) CHECK(r.device.interrupt() && r.device.poll());
    CHECK(!r.device.polling() && (r.device.stats().masked_bits & 1u) != 0);
    CHECK((r.board.bar0.peek(0x200) & 0x00400002u) == 0 && r.board.bar0.writes_to(0x140).back() == 1);
    // PMPEG is out of the device: its interrupts off, no new objects of its class.
    CHECK(!nv50_has(r.device.active_engines(), Nv50Engine::Pmpeg) && r.board.bar0.peek(0xb140) == 0);
    uint32_t id = 0;
    CHECK(r.device.open_channel(&id) == S::Ok);
    CHECK(r.device.create_object(id, 0x3174, 0x8274) == S::BadArgument);
    CHECK(!r.device.fifo()->has_context(id, Nv50FifoEngine::Mpeg));
    r.device.stop();
  }
  {
    // GT215: bit 0 is PMPEG's and MSPPP's, which share their reset bits (5.1): both leave together.
    Rig r(0xa3);
    CHECK(r.start());
    CHECK(nv50_has(r.device.active_engines(), Nv50Engine::Pmpeg));
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    r.board.forced = 1u << 0;
    for (uint32_t i = 0; i < Nv50Device::kStormPasses; ++i) CHECK(r.device.interrupt() && r.device.poll());
    CHECK(!nv50_has(r.device.active_engines(), Nv50Engine::Pmpeg) && (r.board.bar0.peek(0x200) & 0x00400002u) == 0);
    r.device.stop();
  }
  {
    // PGRAPH keeps interrupting after its handler (a status that will not clear): it is reset and initialised again.
    Rig r(0x84);
    CHECK(r.start());
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    r.board.bar0.define(0x400100).write_one_to_clear(0);   // the status bit sticks
    r.board.bar0.poke(0x400100, 1u << 0);
    for (uint32_t i = 0; i < Nv50Device::kStormPasses; ++i) CHECK(r.device.interrupt() && r.device.poll());
    CHECK(r.device.stats().graph_resets == 1 && r.board.graph_resets >= 1 && !r.device.polling());
    r.device.stop();
  }
}

void graph_recovery() {
  Rig r(0xa0);
  CHECK(r.start());
  uint32_t a = 0, c = 0;
  CHECK(r.device.open_channel(&a) == S::Ok && r.device.open_channel(&c) == S::Ok);
  const Nv50Object image = r.device.fifo()->context_image(a, Nv50FifoEngine::Graph);
  CHECK(image.valid() && image.bytes == r.device.context_image_bytes());
  std::vector<uint8_t> initial(image.view.data(), image.view.data() + image.bytes);
  for (uint64_t i = 0; i < image.bytes; ++i) image.view[i] = static_cast<uint8_t>(i * 7);   // the context as PGRAPH left it
  CHECK(!r.device.graph_context_lost(a));
  RegisterModel& b = r.board.bar0;
  b.clear_log();
  CHECK(r.device.recover_graph() == Nv50GrStatus::Ok);
  // The reset pulse of PGRAPH's ENABLE bits (5.1), then the init of 7.4 with the context program uploaded again.
  const Nv50Chip chip = nv50test::chip(0xa0);
  const uint32_t bits = chip.enable_bits(Nv50Engine::Pgraph);
  const std::vector<uint64_t> enable = b.writes_to(0x200);
  CHECK(enable.size() == 2 && (enable[0] & bits) == 0 && (enable[1] & bits) == bits);
  CHECK(first_write(b, 0x200) < first_write(b, 0x400324));
  CHECK(std::vector<uint8_t>(image.view.data(), image.view.data() + image.bytes) == initial);
  CHECK(r.device.graph_context_lost(a) && r.device.graph_context_lost(c) && !r.device.graph_context_lost(5));
  CHECK(r.device.stats().graph_resets == 1);
  r.device.stop();
}

void hung_graph_tlb_flush() {
  Rig r(0x94);
  CHECK(r.start());
  uint32_t id = 0;
  CHECK(r.device.open_channel(&id) == S::Ok);
  r.board.bar0.poke(0x400380, 1);   // a unit of PGRAPH busy, and it stays busy until PGRAPH is reset
  mf::NvMemFifoMapRequest map;
  map.va = 0x2000000;
  map.bytes = 0x10000;
  map.physical = 0x100000;
  map.page_shift = 16;
  const uint64_t before = r.board.time.total_delay_us();
  CHECK(r.device.map(id, map) == S::Ok);
  CHECK(r.board.time.total_delay_us() - before >= 2'000'000);   // the idle wait ran out first (9.3)
  CHECK(r.device.stats().graph_resets == 1 && r.device.graph_context_lost(id));
  CHECK(r.board.bar0.writes_to(0x400500).back() == 0x00010001u);   // method intake back on
  r.device.stop();
}

void lost_and_polling() {
  {
    Rig r(0x84);
    CHECK(r.start());
    Messages m;
    CHECK(r.device.enable_interrupts(&m));
    CHECK(r.device.interrupt());
    r.board.bar0.set_dead(true);
    CHECK(r.device.poll());
    CHECK(r.device.stats().device_lost && !r.device.interrupt());
    r.board.bar0.set_dead(false);
    r.device.stop();
  }
  {
    // No interrupt line: the device polls (no thread here: poll() runs the pass), and never arms INTR_EN_0.
    Rig r(0x84);
    CHECK(r.start());
    CHECK(r.device.enable_interrupts(nullptr));
    CHECK(r.device.polling() && !r.device.threaded());
    r.board.bar0.poke(0x9140, 1);
    r.board.bar0.poke(0x9100, 1);
    CHECK(!r.device.interrupt());
    CHECK(r.device.poll() && r.device.stats().timer_alarms == 1);
    for (uint64_t v : r.board.bar0.writes_to(0x140)) CHECK(v == 0);
    r.device.stop();
    CHECK(!r.device.poll());
  }
}

}  // namespace

int main() {
  for (uint16_t chipset : nv50test::kChipsets) bring_up(chipset);
  refusals();
  step_failures();
  allocation_failures();
  msi_service(0x84, true);    // G84: re-armed through the configuration space
  msi_service(0x94, false);   // G94: through the BAR0 mirror
  thermal();
  fifo_faults();
  pcounter();
  graph_errors();
  media();
  falcons();
  falcon_failures();
  xtensas();
  comptags();
  for (uint16_t chipset : {0x50, 0x84, 0x94, 0xa3, 0xaa}) suspend_resume(chipset);
  suspend_failures();
  storms();
  graph_recovery();
  hung_graph_tlb_flush();
  lost_and_polling();
  return nv50test::report("Nv50DeviceTest");
}
