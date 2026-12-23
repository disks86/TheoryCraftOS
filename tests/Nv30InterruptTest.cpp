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

// The top-level interrupt handler and the PCI side of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 4, 5, 7 step 16, 14)
// against the register and VRAM models, a fake PCI bus and FakeInterruptLines, without threads (KernelStubs: the thread half is pumped):
// the fast routine's masking, the dispatch of every PMC bit to its unit, the acknowledgements, INTR_EN back to 1 and the MSI re-arm by
// both methods; the MSI decision (chip, BR02, big-endian host, no lines, attach refused); polling; a device that fell off the bus; the
// BAR sizing with a 64-bit BAR1; the AGP host-bridge quirks and the AGP reset order.
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Interrupt.hpp"

using namespace hardware::nv_nv30;
using hardware::IPciBus;
using hardware::PciAddress;
using hardware::PciDeviceInfo;

namespace {

constexpr uint64_t kVram = 64ull << 20;

// A PCI bus of a host bridge and the GPU. Configuration dwords are kept per function; BARs answer the sizing protocol with their size
// mask; the AGP capability (id 2) is at 0x44 when asked for. Assumptions: writes to the status half of 0x04 are ignored; BAR low bits
// (type, prefetch) are read-only.
class FakePci final : public IPciBus {
 public:
  struct Function {
    PciDeviceInfo info{};
    mutable std::map<uint16_t, uint32_t> config;
    uint64_t bar_size[6] = {};
    uint32_t bar_flags[6] = {};
    bool agp = false;
    mutable std::vector<std::pair<uint16_t, uint32_t>> writes;
  };
  std::vector<Function> functions;

  Function& add(uint8_t bus, uint16_t vendor, uint16_t device, uint8_t cls, uint8_t sub) {
    Function f;
    f.info = {{bus, 0, 0}, vendor, device, cls, sub, 0};
    functions.push_back(f);
    return functions.back();
  }
  void set_bar(Function& f, uint8_t index, uint64_t base, uint64_t size, uint32_t flags) {
    f.bar_size[index] = size;
    f.bar_flags[index] = flags;
    f.config[0x10 + 4 * index] = static_cast<uint32_t>(base) | flags;
    if ((flags & 6u) == 4u) {
      f.bar_size[index + 1] = size;
      f.bar_flags[index + 1] = 0xffffffffu;   // upper half
      f.config[0x10 + 4 * (index + 1)] = static_cast<uint32_t>(base >> 32);
    }
  }
  const char* name() const override { return "fake-nv30-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(functions.size()); }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index >= functions.size()) return false;
    *out = functions[index].info;
    return true;
  }
  const Function* find(PciAddress a) const {
    for (const Function& f : functions)
      if (f.info.address.bus == a.bus && f.info.address.device == a.device) return &f;
    return nullptr;
  }
  uint32_t read32(PciAddress a, uint16_t offset) const override {
    const Function* f = find(a);
    if (!f) return 0xffffffffu;
    const auto it = f->config.find(offset);
    return it == f->config.end() ? 0 : it->second;
  }
  void write32(PciAddress a, uint16_t offset, uint32_t value) const override {
    const Function* f = find(a);
    if (!f) return;
    f->writes.push_back({offset, value});
    if (offset >= 0x10 && offset < 0x28) {
      const uint32_t index = (offset - 0x10) / 4;
      if (f->bar_flags[index] == 0xffffffffu) {   // upper half of a 64-bit BAR
        const uint64_t mask = ~(f->bar_size[index] - 1);
        f->config[offset] = value == 0xffffffffu ? static_cast<uint32_t>(mask >> 32) : value;
        return;
      }
      if (f->bar_size[index] == 0) {
        f->config[offset] = 0;
        return;
      }
      const uint32_t mask = static_cast<uint32_t>(~(f->bar_size[index] - 1));
      f->config[offset] = (value == 0xffffffffu ? mask : (value & mask)) | f->bar_flags[index];
      return;
    }
    if (offset == 0x04) value &= 0xffff;
    f->config[offset] = value;
  }
  uint64_t memory_bar(PciAddress a, uint8_t index) const override { return read32(a, 0x10 + 4 * index) & ~0xfu; }
  uint16_t find_capability(PciAddress a, uint8_t id) const override {
    const Function* f = find(a);
    return f && id == 2 && f->agp ? 0x44 : 0;
  }
};

class FakeTarget final : public Nv30MessageTarget {
 public:
  bool refuse = false;
  bool programmed = false;
  uint32_t vector = 0;
  uint32_t cleared = 0;
  bool program_message(uint32_t v) override {
    if (refuse) return false;
    programmed = true;
    vector = v;
    return true;
  }
  void clear_message() override {
    programmed = false;
    ++cleared;
  }
};

struct Board {
  explicit Board(uint8_t chipset) : chip(nv30test::chip(chipset)), vram(kVram, chip.ramin_reversal_unit), instmem(arena) {
    bar0.hook = &vram;
    for (uint32_t offset : {0x002100u, 0x400100u, 0x00b100u, 0x009100u, 0x001100u, 0x001104u, 0x600100u, 0x602100u, 0x008100u}) {
      bar0.registers.define(offset).write_one_to_clear();
    }
    bar0.registers.poke(0x000200, 0xffffffff);
    Nv30InstmemConfig config;
    config.vram_bytes = kVram;
    config.pbus_units = 0x0300;
    CHECK(instmem.initialize(chip, bar0, config) == Nv30Status::Ok);
    CHECK(objects.initialize(chip, instmem) == Nv30Status::Ok);
    CHECK(fifo.initialize(chip, bar0, instmem, objects) == Nv30Status::Ok);
    Nv30GraphConfig graph_config;
    graph_config.bar1_bytes = 256ull << 20;
    CHECK(graph.initialize(chip, bar0, instmem, graph_config) == Nv30Status::Ok);
    if (chip.has_mpeg) CHECK(mpeg.initialize(chip, bar0, instmem, time) == Nv30Status::Ok);
    Nv30InterruptUnits units;
    units.fifo = &fifo;
    units.software = &software;
    units.graph = &graph;
    units.mpeg = chip.has_mpeg ? &mpeg : nullptr;
    irq.configure(chip, bar0, units, &Board::sink, this);
    bar0.registers.clear_log();
  }
  static void sink(void* context, const Nv30InterruptReport& r) {
    Board* b = static_cast<Board*>(context);
    b->reports.push_back(r);
  }
  Nv30Chip chip;
  drivertest::DmaArena arena;
  nv30test::Bar0Model bar0;
  nv30test::Nv30VramModel vram;
  drivertest::FakeDriverTime time;
  Nv30Instmem instmem;
  Nv30Objects objects;
  Nv30Fifo fifo;
  Nv30SoftwareObjects software;
  Nv30Graph graph;
  Nv30Mpeg mpeg;
  Nv30Interrupts irq;
  std::vector<Nv30InterruptReport> reports;
};

void fast_routine_and_polling() {
  Board b(0x30);   // no MSI: polled
  b.irq.install(nullptr, nullptr, nullptr, {}, 0x0301, false);
  CHECK(!b.irq.message_signalled() && !b.irq.threaded());
  b.irq.enable();
  CHECK(b.bar0.registers.peek(0x000140) == 1);
  // Nothing pending: not ours, nothing masked, no pass.
  b.bar0.registers.poke(0x000100, 0);
  CHECK(!Nv30Interrupts::fast_routine(&b.irq));
  CHECK(!b.irq.poll());
  CHECK(b.bar0.registers.peek(0x000140) == 1 && b.irq.serviced() == 0);
  // PTIMER alarm: masked by the fast routine, handled by the thread half, acknowledged, INTR_EN back to 1.
  b.bar0.registers.poke(0x000100, 0x00100000);
  b.bar0.registers.poke(0x009100, 1);
  b.bar0.registers.poke(0x009140, 1);
  b.bar0.registers.clear_log();
  CHECK(b.irq.poll());
  CHECK(b.bar0.registers.writes_to(0x000140).size() == 2);
  CHECK(b.bar0.registers.writes_to(0x000140)[0] == 0 && b.bar0.registers.writes_to(0x000140)[1] == 1);
  CHECK(b.bar0.registers.wrote_in_order({{0x000140, 0}, {0x009100, 1}, {0x000140, 1}}));
  CHECK(b.reports.size() == 1 && b.reports[0].timer_alarm && b.reports[0].pmc == 0x00100000 && b.reports[0].unclaimed == 0);
  CHECK(b.irq.serviced() == 1);
  // Gone from the bus: the fast routine refuses it and remembers.
  b.bar0.set_dead(true);
  CHECK(!Nv30Interrupts::fast_routine(&b.irq));
  CHECK(b.irq.gone());
  Nv30InterruptReport r;
  CHECK(!b.irq.service(&r) && r.device_gone);
  b.bar0.set_dead(false);
  b.irq.uninstall();
  CHECK(b.bar0.registers.peek(0x000140) == 0);
}

void dispatch() {
  Board b(0x40);   // has PMPEG, PVIDEO, MSI through the mirror
  b.irq.install(nullptr, nullptr, nullptr, {}, 0x0040, false);
  // Every source at once.
  b.bar0.registers.poke(0x000100, 0x93111111);
  b.bar0.registers.poke(0x00b100, 1u << 0);           // PMPEG SYNC
  b.bar0.registers.poke(0x002100, kNv30PfifoRunoutOverflow);
  b.bar0.registers.poke(0x400100, kNv30PgraphNotify);
  b.bar0.registers.poke(0x400140, 0xffffffff);
  b.bar0.registers.poke(0x00013c + 0x400000, 0xffffffff);
  b.bar0.registers.poke(0x009100, 1);
  b.bar0.registers.poke(0x009140, 1);
  b.bar0.registers.poke(0x008100, 0x11);
  b.bar0.registers.poke(0x001100, 1u << 0);           // PBUS bus error
  b.bar0.registers.poke(0x001140, 0xffffffff);
  b.bar0.registers.clear_log();
  CHECK(Nv30Interrupts::fast_routine(&b.irq));
  CHECK(b.irq.poll());
  CHECK(b.reports.size() == 1);
  const Nv30InterruptReport& r = b.reports.back();
  CHECK(r.mpeg && r.mpeg_report.sync);
  CHECK(r.fifo && r.fifo_report.runout == kNv30PfifoRunoutOverflow);
  CHECK(r.graph && (r.graph_report.intr & kNv30PgraphNotify) != 0);
  CHECK(r.timer_alarm);
  CHECK(r.vblank[0] && r.vblank[1]);
  CHECK(r.pvideo == 0x11);
  CHECK(r.bus && r.bus_report.bus_error);
  CHECK(r.software);
  CHECK(r.unclaimed == 0x10);                         // PMEDIA
  // Acknowledgements at each unit, PMEDIA held in reset, the software bit cleared, INTR_EN last.
  CHECK(b.bar0.registers.peek(0x600100) == 0 && b.bar0.registers.peek(0x602100) == 0);
  CHECK(b.bar0.registers.peek(0x008100) == 0);
  CHECK(b.bar0.registers.peek(0x000200) == (0xffffffffu & ~0x10u));
  CHECK(b.bar0.registers.writes_to(0x000100).back() == 0);
  const auto writes = b.bar0.registers.writes();
  CHECK(!writes.empty() && writes.back().offset == 0x000140 && writes.back().value == 1);
  // A chip without an overlay leaves PVIDEO to... nobody: held in reset (bit 28) and reported.
  Board c(0x43);
  c.irq.install(nullptr, nullptr, nullptr, {}, 0x0140, false);
  c.bar0.registers.poke(0x000100, 0x00010000);
  CHECK(Nv30Interrupts::fast_routine(&c.irq) && c.irq.poll());
  CHECK(c.reports.back().unclaimed == 0x00010000 && c.reports.back().pvideo == 0);
  CHECK((c.bar0.registers.peek(0x000200) & (1u << 28)) == 0);
  // A unit that is not set up (no PMPEG object given) on a chip that has one: held in reset.
  Board d(0x31);
  Nv30InterruptUnits units;
  d.irq.configure(d.chip, d.bar0, units, &Board::sink, &d);
  d.irq.install(nullptr, nullptr, nullptr, {}, 0x0311, false);
  d.bar0.registers.poke(0x000100, 0x00000001);
  CHECK(Nv30Interrupts::fast_routine(&d.irq) && d.irq.poll());
  CHECK(d.reports.back().unclaimed == 1 && (d.bar0.registers.peek(0x000200) & 2u) == 0);
}

void message_interrupts() {
  // NV43: MSI allowed, re-armed through the mirror after each pass.
  {
    Board b(0x43);
    drivertest::FakeInterruptLines lines;
    FakeTarget target;
    b.irq.install(&lines, &target, nullptr, {}, 0x0140, false);
    CHECK(b.irq.message_signalled());
    CHECK(target.programmed && target.vector == 0x40);
    CHECK(lines.attached(1000) == 1);
    b.bar0.registers.poke(0x000100, 0x01000000);
    b.bar0.registers.clear_log();
    CHECK(lines.raise(1000));
    CHECK(b.bar0.registers.peek(0x000140) == 0);   // masked until the thread half runs
    CHECK(b.irq.poll());
    CHECK(b.reports.back().vblank[0]);
    CHECK(b.bar0.registers.wrote_in_order({{0x000140, 0}, {0x600100, 1}, {0x000140, 1}, {0x088068, 0xff}}));
    // Not ours: the line is shared.
    b.bar0.registers.poke(0x000100, 0);
    CHECK(!lines.raise(1000));
    CHECK(lines.unhandled(1000) == 1);
    b.irq.uninstall();
    CHECK(lines.attached(1000) == 0 && target.cleared == 1);
  }
  // NV46: through configuration space; without the PCI bus, no MSI.
  {
    Board b(0x46);
    FakePci pci;
    auto& gpu = pci.add(1, 0x10de, 0x01d1, 0x03, 0x00);
    gpu.config[0x68] = 0x12345600;
    drivertest::FakeInterruptLines lines;
    FakeTarget target;
    b.irq.install(&lines, &target, nullptr, {1, 0, 0}, 0x01d1, false);
    CHECK(!b.irq.message_signalled() && !target.programmed);
    b.irq.install(&lines, &target, &pci, {1, 0, 0}, 0x01d1, false);
    CHECK(b.irq.message_signalled());
    b.bar0.registers.poke(0x000100, 0x00100000);
    CHECK(lines.raise(1000));
    CHECK(b.irq.poll());
    CHECK(pci.functions[0].config[0x68] == 0x123456ff);
    CHECK(b.bar0.registers.writes_to(0x088068).empty());
    b.irq.uninstall();   // before the lines go
  }
  // Not allowed: Rankine (no re-arm method), behind a BR02 bridge, a big-endian host; no lines left; attach refused; target refuses.
  struct Case {
    uint8_t chipset;
    uint16_t device;
    bool big_endian;
    uint32_t lines_left;
    bool refuse_attach;
    bool refuse_target;
  };
  const Case cases[] = {{0x36, 0x0341, false, 8, false, false}, {0x45, 0x00f1, false, 8, false, false}, {0x43, 0x0140, true, 8, false, false},
                        {0x43, 0x0140, false, 0, false, false}, {0x43, 0x0140, false, 8, true, false},  {0x43, 0x0140, false, 8, false, true},
                        {0x4e, 0x0240, false, 8, false, false}};
  for (const Case& c : cases) {
    Board b(c.chipset);
    drivertest::FakeInterruptLines lines;
    lines.message_lines_left = c.lines_left;
    lines.refuse_attach = c.refuse_attach;
    FakeTarget target;
    target.refuse = c.refuse_target;
    b.irq.install(&lines, &target, nullptr, {}, c.device, c.big_endian);
    CHECK(!b.irq.message_signalled());
    CHECK(!target.programmed);
    CHECK(lines.total_attached() == 0);
    // Polling still works.
    b.bar0.registers.poke(0x000100, 0x80000000);
    CHECK(b.irq.poll() && b.reports.back().software);
    b.irq.uninstall();
  }
}

void pci_bars() {
  FakePci pci;
  pci.add(0, 0x8086, 0x2580, 0x06, 0x00);
  auto& gpu = pci.add(1, 0x10de, 0x0040, 0x03, 0x00);
  pci.set_bar(gpu, 0, 0xfd000000, 16ull << 20, 0);
  pci.set_bar(gpu, 1, 0x4000000000ull, 256ull << 20, 0xc);   // 64-bit prefetchable
  pci.set_bar(gpu, 3, 0xfc000000, 16ull << 20, 0);
  gpu.config[0x04] = 0x00100000;
  Nv30PciBars bars;
  CHECK(nv30_pci_bars(nv30test::chip(0x40), pci, {1, 0, 0}, &bars) == Nv30Status::Ok);
  CHECK(bars.registers.base == 0xfd000000 && bars.registers.bytes == 16ull << 20);
  CHECK(bars.vram.index == 1 && bars.vram.is64 && bars.vram.prefetchable && bars.vram.base == 0x4000000000ull && bars.vram.bytes == 256ull << 20);
  CHECK(bars.has_instance && bars.instance.index == 3 && bars.instance.bytes == 16ull << 20);   // skips the 64-bit BAR1
  // Everything put back as it was.
  CHECK(gpu.config[0x10] == 0xfd000000 && gpu.config[0x14] == 0x0000000c && gpu.config[0x18] == 0x40 && gpu.config[0x1c] == 0xfc000000);
  CHECK(gpu.config[0x04] == 0);   // status half written as 0
  // Rankine: no instance aperture looked for.
  CHECK(nv30_pci_bars(nv30test::chip(0x35), pci, {1, 0, 0}, &bars) == Nv30Status::Ok && !bars.has_instance);
  // BAR0 too small or missing.
  FakePci small;
  auto& g2 = small.add(1, 0x10de, 0x0040, 0x03, 0x00);
  small.set_bar(g2, 0, 0xfd000000, 8ull << 20, 0);
  small.set_bar(g2, 1, 0xe0000000, 256ull << 20, 8);
  CHECK(nv30_pci_bars(nv30test::chip(0x40), small, {1, 0, 0}, &bars) == Nv30Status::NoDevice);
  FakePci none;
  none.add(1, 0x10de, 0x0040, 0x03, 0x00);
  CHECK(nv30_pci_bars(nv30test::chip(0x40), none, {1, 0, 0}, &bars) == Nv30Status::NoDevice);
  // Enable: memory and bus mastering.
  gpu.config[0x04] = 0x0;
  nv30_pci_enable(pci, {1, 0, 0});
  CHECK(gpu.config[0x04] == 0x6);
  gpu.writes.clear();
  nv30_pci_enable(pci, {1, 0, 0});
  CHECK(gpu.writes.empty());   // already on
}

void agp() {
  {
    FakePci pci;
    pci.add(0, 0x1106, 0x0691, 0x06, 0x00);
    auto& gpu = pci.add(1, 0x10de, 0x0311, 0x03, 0x00);
    CHECK(nv30_agp_mode(pci, {1, 0, 0}, 0x0311) == Nv30AgpMode::NotAgp);
    gpu.agp = true;
    CHECK(nv30_agp_mode(pci, {1, 0, 0}, 0x0311) == Nv30AgpMode::Limit2x);
    CHECK(nv30_agp_mode(pci, {1, 0, 0}, 0x0312) == Nv30AgpMode::Normal);
  }
  {
    FakePci pci;
    pci.add(0, 0x1039, 0x0761, 0x06, 0x00);
    auto& gpu = pci.add(1, 0x10de, 0x0221, 0x03, 0x00);
    gpu.agp = true;
    CHECK(nv30_agp_mode(pci, {1, 0, 0}, 0x0221) == Nv30AgpMode::Disabled);
  }
  // The reset sequence through the mirror (NV3x at 0x001800, NV4x at 0x088000).
  for (uint8_t chipset : {0x31, 0x40}) {
    const Nv30Chip chip = nv30test::chip(chipset);
    nv30test::Bar0Model bar0;
    const uint32_t m = chip.pci_mirror;
    bar0.registers.poke(m + 0x4c, 0x1f000312);
    bar0.registers.poke(m + 0x04, 0x02b00007);
    bar0.registers.poke(0x000200, 0xffffffff);
    nv30_agp_reset(chip, bar0);
    CHECK(bar0.registers.wrote_exactly({{m + 0x4c, 0x1f000302}, {m + 0x04, 0x0003}, {m + 0x4c, 0}, {0x000200, 0xfffeeeff}, {0x000200, 0xffffffff},
                                        {m + 0x04, 0x0007}}));
  }
}

}  // namespace

int main() {
  fast_routine_and_polling();
  dispatch();
  message_interrupts();
  pci_bars();
  agp();
  return nv30test::report("Nv30InterruptTest");
}
