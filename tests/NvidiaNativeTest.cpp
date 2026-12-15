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

// Host-side tests for NvidiaNative, the glue that puts the Nvkm parts together for NvidiaGpu: the read-only start (BAR0 mapped, the chip from
// BOOT_0, nothing written), the GPUs it leaves alone (powered down, unknown, no mapper), the BAR1 VRAM heap of the display takeover, and the
// takeover's refusals before any register is written (Ampere and later, a firmware framebuffer outside BAR1, no room).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mutex>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NvidiaNative.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "NvBiosImages.hpp"
#include "NvTestCard.hpp"

namespace hardware {
void delay_us(uint64_t) {}   // (the drivers' pauses: nothing to wait for against host memory)
}  // namespace hardware

using namespace hardware;
using namespace hardware::nv;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// The fake card's PCI function with a configuration space for BAR1: a 64-bit memory BAR of `bytes`, as the PCI specification describes sizing
// (ones written to a BAR read back with its size's low bits 0). Everything else goes to the card.
struct SizedBus final : IPciBus {
  const FakeCard& card;
  uint64_t bytes;
  mutable uint32_t command = 0x00100007, bar[2];   // (status in the upper half)
  mutable uint32_t sized_while_decoding = 0;
  SizedBus(const FakeCard& c, uint64_t b) : card(c), bytes(b) {
    bar[0] = static_cast<uint32_t>(c.bar1_address()) | 0xc;                        // 64-bit, prefetchable
    bar[1] = static_cast<uint32_t>(c.bar1_address() >> 32);
  }
  bool as_found() const { return command == 7 && memory_bar({}, 1) == ((uint64_t{bar[1]} << 32) | (bar[0] & ~0xfu)); }
  const char* name() const override { return "sized bus"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t reg) const override { return reg == 0x04 ? command : reg == 0x14 ? bar[0] : reg == 0x18 ? bar[1] : 0; }
  void write32(PciAddress, uint16_t reg, uint32_t v) const override {
    if (reg == 0x04) command = v;
    if (reg != 0x14 && reg != 0x18) return;
    if (command & 2) ++sized_while_decoding;
    const uint64_t mask = v == 0xffffffffu ? ~(bytes - 1) : ~uint64_t{0};          // (the address itself need not be aligned here: host memory)
    bar[(reg - 0x14) / 4] = reg == 0x14 ? (v & static_cast<uint32_t>(mask) & ~0xfu) | 0xc : v & static_cast<uint32_t>(mask >> 32);
  }
  uint64_t memory_bar(PciAddress a, uint8_t index) const override { return card.memory_bar(a, index); }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
};

static void test_start() {
  TestAllocator a;
  {
    // A Kepler GK104 (chipset 0xe4): identified, nothing written to BAR0.
    FakeCard card(1u << 20);
    card.bar0[0] = 0x0e4000a1;
    const std::vector<uint32_t> before = card.bar0;
    NvidiaNative native(context_for(card, a), a);
    CHECK(native.start());
    CHECK(native.chip().family == Family::Kepler && native.chip().chipset == 0xe4 && native.chip().display_native && !native.chip().needs_gsp);
    CHECK(strcmp(native.status(), "identified") == 0);
    size_t changed = 0;
    for (size_t i = 0; i < before.size(); ++i) changed += before[i] != card.bar0[i];
    CHECK(changed == 0);                                           // read-only
    CHECK(native.temperature_millicelsius() >= -1);               // (whatever the zeroed sensor says, no crash)
  }
  {
    // Powered down (all ones) or not answering at all (zero): left alone.
    FakeCard card(1u << 20);
    card.bar0[0] = 0xFFFFFFFFu;
    NvidiaNative native(context_for(card, a), a);
    CHECK(!native.start() && strstr(native.status(), "does not answer"));
    card.bar0[0] = 0;
    NvidiaNative zero(context_for(card, a), a);
    CHECK(!zero.start());
  }
  {
    // A chipset nobody knows; no register mapper; BAR0 that cannot be mapped.
    FakeCard card(1u << 20);
    card.bar0[0] = 0x1ff000a1;
    NvidiaNative native(context_for(card, a), a);
    CHECK(!native.start() && strstr(native.status(), "does not know"));
    GpuContext none = context_for(card, a);
    none.registers = nullptr;
    NvidiaNative unmapped(none, a);
    CHECK(!unmapped.start());
    card.map_ok = false;
    card.bar0[0] = 0x0e4000a1;
    NvidiaNative refused(context_for(card, a), a);
    CHECK(!refused.start() && strstr(refused.status(), "BAR0"));
  }
  CHECK(a.live == 0);
}

struct MutexLock final : INvLock {
  std::mutex m;
  void lock() override { m.lock(); }
  void unlock() override { m.unlock(); }
};

static void test_bar1_heap() {
  std::vector<uint8_t> window(8u << 20, 0xEE);
  MutexLock lock;
  Bar1VramMemory memory(ByteView(window.data(), window.size()), 2u << 20, 8u << 20, lock);
  CHECK(memory.init() && memory.vram_bytes() == (8u << 20));
  GpuMemory a = memory.allocate(MemoryTarget::Vram, 65536, 65536);
  CHECK(a.valid() && a.gpu_address >= (2u << 20) && a.gpu_address % 65536 == 0 && a.cpu.size() == 65536);
  CHECK(a.cpu.data() == window.data() + a.gpu_address && a.cpu[0] == 0 && a.cpu[65535] == 0);   // zeroed, at BAR1 + offset
  GpuMemory b = memory.allocate(MemoryTarget::Vram, 4096, 256);
  CHECK(b.valid() && (b.gpu_address + 4096 <= a.gpu_address || b.gpu_address >= a.gpu_address + 65536));
  CHECK(!memory.allocate(MemoryTarget::SystemCoherent, 4096, 256).valid());          // (no system memory here)
  CHECK(!memory.allocate(MemoryTarget::Vram, 7u << 20, 256).valid());                 // more than the window has
  CHECK(!memory.allocate(MemoryTarget::Vram, 0, 256).valid());
  memory.release(a);
  CHECK(!a.valid());
  GpuMemory c = memory.allocate(MemoryTarget::Vram, 65536, 65536);
  CHECK(c.valid());
  memory.release(c);
  memory.release(b);
  memory.release(b);                                                                   // (twice: nothing happens)
  Bar1VramMemory nothing(ByteView(window.data(), window.size()), 9u << 20, 8u << 20, lock);
  CHECK(!nothing.init());                                                              // the first offset past the window
}

static void test_engage_refusals() {
  TestAllocator a;
  {
    // Ampere (GA102, chipset 0x172): known, but its display is behind the GSP: refused, BAR0 untouched.
    FakeCard card(1u << 20);
    card.bar0[0] = 0x172000a1;
    NvidiaNative native(context_for(card, a), a);
    CHECK(native.start() && native.chip().needs_gsp && !native.chip().display_native);
    const std::vector<uint32_t> before = card.bar0;
    NvFirmwareFramebuffer fb;
    std::vector<uint8_t> pixels(1024 * 768 * 4);
    fb.pixels = ByteView(pixels.data(), pixels.size());
    fb.width = 1024;
    fb.height = 768;
    fb.pitch_bytes = 4096;
    ByteView memory;
    CHECK(!native.engage(fb, card.bar1_address(), &memory) && strstr(native.status(), "GSP") && !native.engaged());
    size_t changed = 0;
    for (size_t i = 0; i < before.size(); ++i) changed += before[i] != card.bar0[i];
    CHECK(changed == 0);
  }
  {
    // Kepler, but the firmware's framebuffer is not in BAR1, or there is no room after it in BAR1's first 256 MiB.
    FakeCard card(1u << 20);
    card.bar0[0] = 0x0e4000a1;
    GpuContext context = context_for(card, a);
    const SizedBus bus(card, 256u << 20);
    context.pci = &bus;
    NvidiaNative native(context, a);
    CHECK(native.start());
    std::vector<uint8_t> pixels(1024 * 768 * 4);
    NvFirmwareFramebuffer fb;
    fb.pixels = ByteView(pixels.data(), pixels.size());
    fb.width = 1024;
    fb.height = 768;
    fb.pitch_bytes = 4096;
    ByteView memory;
    CHECK(!native.engage(fb, card.bar1_address() - 4096, &memory) && strstr(native.status(), "not in BAR1"));
    CHECK(!native.engage(fb, card.bar1_address() + (250u << 20), &memory) && strstr(native.status(), "no room"));
    CHECK(!native.engaged() && bus.as_found() && bus.sized_while_decoding == 0);        // (the BAR and the command register put back)
    // A BAR1 of 8 MiB: an address 12 MiB into it is not in it, and one 6 MiB into it has no room after it.
    const SizedBus small(card, 8u << 20);
    context.pci = &small;
    NvidiaNative native8(context, a);
    CHECK(native8.start() && !native8.engage(fb, card.bar1_address() + (12u << 20), &memory) && strstr(native8.status(), "not in BAR1"));
    CHECK(!native8.engage(fb, card.bar1_address() + (6u << 20), &memory) && strstr(native8.status(), "no room in BAR1"));
    // A bus that cannot say (every register reads 0): refused, not assumed.
    NvidiaNative unknown(context_for(card, a), a);
    CHECK(unknown.start() && !unknown.engage(fb, card.bar1_address(), &memory) && strstr(unknown.status(), "length"));
    native.disengage();                                                                // (nothing engaged: nothing to do)
  }
  CHECK(a.live == 0);
}

static void test_bar_length() {
  FakeCard card(4096);
  for (const uint64_t bytes : {uint64_t{16} << 20, uint64_t{256} << 20, uint64_t{32} << 30}) {
    const SizedBus bus(card, bytes);
    CHECK(pci_memory_bar_bytes(bus, {}, 1) == bytes && bus.as_found() && bus.sized_while_decoding == 0);
    CHECK(pci_memory_bar_bytes(bus, {}, 0) == 0 && pci_memory_bar_bytes(bus, {}, 6) == 0);
  }
  SizedBus odd(card, 256u << 20);
  odd.bar[0] |= 1;                                                                      // an I/O BAR
  CHECK(pci_memory_bar_bytes(odd, {}, 1) == 0 && odd.command == 0x00100007);
  odd.bar[0] = 0xffffffffu;                                                             // the function is gone
  CHECK(pci_memory_bar_bytes(odd, {}, 1) == 0 && odd.command == 0x00100007);
}

// A card whose PRAMIN window shows `vram` at 0x001700 << 16 (nv50_instobj_rd32_slow) and whose BAR1 is separate memory unless it is the same.
struct LinearCard final : INvRegisters {
  std::vector<uint8_t>& vram;
  uint32_t window = 0x20, bar1_instance = 0, bar1_register = 0x001704, flush_register = 0x070000;
  bool flush_stuck = false;
  uint32_t flushes = 0, others = 0;
  explicit LinearCard(std::vector<uint8_t>& v) : vram(v) {}
  uint32_t read32(uint32_t off) override {
    if (off == 0x001700) return window;
    if (off == bar1_register) return bar1_instance;
    if (off == flush_register) return flush_stuck ? 2 : 0;
    const uint64_t at = (uint64_t{window} << 16) + off - 0x700000;
    uint32_t v = 0xffffffffu;
    if (off >= 0x700000 && off < 0x800000 && at + 4 <= vram.size()) memcpy(&v, vram.data() + at, 4);
    return v;
  }
  void write32(uint32_t off, uint32_t v) override {
    if (off == 0x001700) window = v;
    else if (off == flush_register) flushes += v == 1;
    else ++others;
  }
  void delay_us(uint32_t) override {}
};

static void test_bar1_is_vram() {
  const Chip kepler = identify_chip(0x0e4000a1, 0), g80 = identify_chip(0x050000a1, 0), tu104 = identify_chip(0x164000a1, 0x16400000);
  // what is driven by default: Tesla to Pascal; and nothing at all in this build, which has no TCOS_NVIDIA_NATIVE
  CHECK(native_by_default(kepler) && native_by_default(g80) && native_by_default(identify_chip(0x134000a1, 0)) && !native_by_default(tu104));
  CHECK(!native_by_default(identify_chip(0x140000a1, 0)) && !native_by_default(identify_chip(0x172000a1, 0)) && !native_by_default(identify_chip(0x0ea000a1, 0)));
  CHECK(!native_enabled(kepler));
  std::vector<uint8_t> vram(4u << 20), elsewhere(4u << 20, 0x77);
  for (size_t i = 0; i < vram.size(); ++i) vram[i] = static_cast<uint8_t>(i * 7);
  const std::vector<uint8_t> before = vram;
  const ByteView linear(vram.data(), vram.size()), other(elsewhere.data(), elsewhere.size());
  {
    LinearCard card(vram);
    for (const uint64_t at : {uint64_t{0}, uint64_t{0x123454}, uint64_t{(4u << 20) - 4}}) CHECK(bar1_shows_vram(card, kepler, linear, at));
    CHECK(vram == before && card.window == 0x20 && card.others == 0 && card.flushes >= 6);          // everything put back
    CHECK(!bar1_shows_vram(card, kepler, other, 0x123454) && elsewhere == std::vector<uint8_t>(4u << 20, 0x77) && card.window == 0x20);
    CHECK(!bar1_shows_vram(card, kepler, linear, 4u << 20) && !bar1_shows_vram(card, kepler, linear, 2));
    card.flush_stuck = true;
    CHECK(!bar1_shows_vram(card, kepler, linear, 0x1000) && vram == before);
  }
  {
    LinearCard card(vram);
    card.flush_register = 0x00330c;                                                      // nv50_bar_flush: the G80's own
    CHECK(bar1_shows_vram(card, g80, linear, 0x1000) && card.others == 0);
  }
  const struct { const Chip& chip; uint32_t reg; } registers[] = {{g80, 0x001708}, {kepler, 0x001704}, {tu104, 0xb80f40}};
  for (const auto& r : registers) {
    LinearCard card(vram);
    card.bar1_register = r.reg;
    card.bar1_instance = 0x40000123;
    CHECK(bar1_is_physical(card, r.chip));
    card.bar1_instance |= 0x80000000u;
    CHECK(!bar1_is_physical(card, r.chip));
  }
}

// A card that passes every read-only check but whose BAR1 is not VRAM: the takeover stops there, and the display engine was not written to.
static void test_engage_not_linear() {
  TestAllocator a;
  {
    FakeCard card(128u << 20);
    card.bar0[0] = 0x0e4000a1;
    card.bar0[0x022438 / 4] = card.bar0[0x02243c / 4] = 1;
    card.bar0[0x11020c / 4] = 1024;
    GpuContext context = context_for(card, a);
    const SizedBus bus(card, 128u << 20);
    context.pci = &bus;
    NvidiaNative native(context, a);
    CHECK(native.start());
    std::vector<uint8_t> pixels(1024 * 768 * 4);
    NvFirmwareFramebuffer fb;
    fb.pixels = ByteView(pixels.data(), pixels.size());
    fb.width = 1024;
    fb.height = 768;
    fb.pitch_bytes = 4096;
    ByteView memory;
    const std::vector<uint32_t> before = card.bar0;
    card.bar0[0x001704 / 4] = 0x80000040;
    CHECK(!native.engage(fb, card.bar1_address(), &memory) && strstr(native.status(), "page tables"));
    card.bar0[0x001704 / 4] = 0;
    CHECK(card.bar0 == before);
    CHECK(!native.engage(fb, card.bar1_address(), &memory) && strstr(native.status(), "linearly") && !native.engaged());
    card.bar0[0x070000 / 4] = 0;                                                         // (the flush, the one register written)
    CHECK(card.bar0 == before);
    CHECK(card.bar1 == std::vector<uint8_t>(128u << 20, 0));
  }
  CHECK(a.live == 0);
}

// The video BIOS read at start through the real fetch (the PROM source here: the image where BAR0 0x300000 shows the ROM), the board's
// connectors listed from it, and the registers the fetch touches put back as they were.
static void test_bios_and_connectors() {
  TestAllocator a;
  {
    FakeCard card(1u << 20);
    card.bar0[0] = 0x0e4000a1;                                    // GK104
    const Bytes image = kepler_image(false);
    memcpy(reinterpret_cast<uint8_t*>(card.bar0.data()) + 0x300000, image.data(), image.size());
    card.bar0[0x088050 / 4] = 1;                                  // the firmware left the ROM shadow on
    card.bar0[0x001700 / 4] = 0x1234;                             // and the PRAMIN window here
    NvidiaNative native(context_for(card, a), a);
    CHECK(native.start());
    CHECK(native.bios_source() == BiosSource::Prom && native.board_result().has_dcb);
    CHECK(native.board().output_count >= 4 && native.board().connector_count == 3 && native.board().i2c_count >= 3);
    CHECK(card.bar0[0x088050 / 4] == 1 && card.bar0[0x001700 / 4] == 0x1234);   // put back
    CHECK(native.connector_count() == 3);
    const NvidiaNative::Connector* dp = native.connector(0);
    const NvidiaNative::Connector* hdmi = native.connector(1);
    const NvidiaNative::Connector* dvi = native.connector(2);
    CHECK(dp && dp->dcb_type == 0x46 && dp->displayport && hdmi && hdmi->dcb_type == 0x61 && !hdmi->displayport && dvi && dvi->dcb_type == 0x30);
    CHECK(!dp->connected && dp->edid_bytes == 0);                 // (nothing answers on these buses: no monitor)
    CHECK(!native.connector(3) && native.connectors().size() == 3);
    CHECK(!native.refresh_connectors());                          // nothing changed
  }
  {
    // No image anywhere: no board tables, no connectors; the chip and the rest still work.
    FakeCard card(1u << 20);
    card.bar0[0] = 0x0e4000a1;
    NvidiaNative native(context_for(card, a), a);
    CHECK(native.start() && native.bios_source() == BiosSource::None && native.connector_count() == 0 && native.board().connector_count == 0);
  }
  CHECK(a.live == 0);
}

static void test_connector_helpers() {
  CHECK(connector_type_for_dcb(0x46) == ConnectorType::DisplayPort && connector_type_for_dcb(0x61) == ConnectorType::Hdmi &&
        connector_type_for_dcb(0x30) == ConnectorType::Dvi && connector_type_for_dcb(0x47) == ConnectorType::Internal &&
        connector_type_for_dcb(0x00) == ConnectorType::Vga && connector_type_for_dcb(0xEE) == ConnectorType::Unknown);
  char name[16];
  connector_label(ConnectorType::DisplayPort, 2, ArrayView<char>(name));
  CHECK(strcmp(name, "DP-2") == 0);
  connector_label(ConnectorType::Internal, 1, ArrayView<char>(name));
  CHECK(strcmp(name, "eDP-1") == 0);
  connector_label(ConnectorType::Hdmi, 12, ArrayView<char>(name));
  CHECK(strcmp(name, "HDMI-12") == 0);
  char tiny[4];
  connector_label(ConnectorType::DisplayPort, 123, ArrayView<char>(tiny));
  CHECK(strlen(tiny) == 3);                                        // cut to fit, terminated

  // Order: the firmware's display (its EDID) first, then the other connected ones, then the rest.
  static NvidiaNative::Connector list[4];
  for (auto& c : list) c = NvidiaNative::Connector();
  list[0].connected = false;
  list[1].connected = true;
  list[1].edid_bytes = 128;
  memset(list[1].edid, 0x11, 128);
  list[2].connected = true;
  list[2].edid_bytes = 128;
  memset(list[2].edid, 0x22, 128);
  list[3].connected = false;
  uint8_t firmware[128];
  memset(firmware, 0x22, sizeof firmware);
  uint8_t order[8];
  CHECK(order_connectors(ArrayView<const NvidiaNative::Connector>(list), ConstByteView(firmware), ArrayView<uint8_t>(order)) == 4);
  CHECK(order[0] == 2 && order[1] == 1 && order[2] == 0 && order[3] == 3);
  CHECK(order_connectors(ArrayView<const NvidiaNative::Connector>(list), ConstByteView(), ArrayView<uint8_t>(order)) == 4);
  CHECK(order[0] == 1 && order[1] == 2 && order[2] == 0);           // (no firmware EDID: the connected ones in the board's order)
  memset(firmware, 0x33, sizeof firmware);
  CHECK(order_connectors(ArrayView<const NvidiaNative::Connector>(list), ConstByteView(firmware), ArrayView<uint8_t>(order)) == 4 && order[0] == 1);
  uint8_t two[2];
  CHECK(order_connectors(ArrayView<const NvidiaNative::Connector>(list), ConstByteView(), ArrayView<uint8_t>(two)) == 2);   // cut to fit
}

int main() {
  test_start();
  test_bar1_heap();
  test_engage_refusals();
  test_bar_length();
  test_bar1_is_vram();
  test_engage_not_linear();
  test_bios_and_connectors();
  test_connector_helpers();
  printf("NvidiaNativeTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
