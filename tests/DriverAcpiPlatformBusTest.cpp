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

// Host test of the platform bus built from the ACPI namespace (src/Hardware/Driver/AcpiPlatformBus.cpp): a small DSDT assembled byte by byte is loaded
// into the real AML interpreter and the device records are compared with what it says; the resource template reader is also given every kind of
// descriptor, and templates cut short at every length and with every bit flipped.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include <string>
#include <vector>
#include "Hardware/Acpi/AmlInterpreter.hpp"
#include "Hardware/Driver/AcpiPlatformBus.hpp"

using namespace hardware::driver;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::vector<void*> blocks;
  int64_t fail_after = -1;
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    void* p = aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
    blocks.push_back(p);
    return p;
  }
  void deallocate(void*) override {}
  ~TestAllocator() {
    for (void* p : blocks) free(p);
  }
};

struct NoRegions final : acpi::IAmlHost {
  bool region_read(const acpi::RegionAccess&, uint64_t*) override { return false; }
  bool region_write(const acpi::RegionAccess&, uint64_t) override { return false; }
};

// --- AML, byte by byte.
typedef std::vector<uint8_t> Bytes;
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes r;
  for (const Bytes& p : parts) r.insert(r.end(), p.begin(), p.end());
  return r;
}
Bytes b(std::initializer_list<uint8_t> v) { return Bytes(v); }
Bytes path(const char* s) {
  Bytes r;
  if (*s == '\\') r.push_back(0x5C), ++s;
  for (int i = 0; i < 4; ++i) r.push_back(static_cast<uint8_t>(*s ? *s++ : '_'));
  return r;
}
Bytes pkg(const Bytes& body) {
  Bytes r;
  const uint32_t n = static_cast<uint32_t>(body.size());
  if (n + 1 < 64) {
    r.push_back(static_cast<uint8_t>(n + 1));
  } else if (n + 2 < 4096) {
    const uint32_t t = n + 2;
    r.push_back(static_cast<uint8_t>(0x40 | (t & 0xF)));
    r.push_back(static_cast<uint8_t>(t >> 4));
  } else {
    const uint32_t t = n + 3;
    r.push_back(static_cast<uint8_t>(0x80 | (t & 0xF)));
    r.push_back(static_cast<uint8_t>(t >> 4));
    r.push_back(static_cast<uint8_t>(t >> 12));
  }
  r.insert(r.end(), body.begin(), body.end());
  return r;
}
Bytes num(uint64_t v) {
  if (v == 0) return b({0x00});
  if (v == 1) return b({0x01});
  if (v <= 0xFF) return b({0x0A, static_cast<uint8_t>(v)});
  if (v <= 0xFFFF) return b({0x0B, static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)});
  return b({0x0C, static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
}
Bytes str(const char* s) {
  Bytes r = b({0x0D});
  while (*s) r.push_back(static_cast<uint8_t>(*s++));
  r.push_back(0);
  return r;
}
Bytes name_def(const char* n, const Bytes& value) { return cat({b({0x08}), path(n), value}); }
Bytes method(const char* n, const Bytes& body) { return cat({b({0x14}), pkg(cat({path(n), b({0}), body}))}); }
Bytes ret(const Bytes& v) { return cat({b({0xA4}), v}); }
Bytes device(const char* n, const Bytes& body) { return cat({b({0x5B, 0x82}), pkg(cat({path(n), body}))}); }
Bytes scope(const char* n, const Bytes& body) { return cat({b({0x10}), pkg(cat({path(n), body}))}); }
Bytes package(uint8_t count, const Bytes& elements) { return cat({b({0x12}), pkg(cat({b({count}), elements}))}); }
Bytes buffer(const Bytes& init) { return cat({b({0x11}), pkg(cat({num(init.size()), init}))}); }
Bytes make_table(const Bytes& aml) {
  Bytes t(36, 0);
  memcpy(&t[0], "DSDT", 4);
  const uint32_t length = static_cast<uint32_t>(36 + aml.size());
  for (int i = 0; i < 4; ++i) t[4 + i] = static_cast<uint8_t>(length >> (8 * i));
  t[8] = 2;
  t.insert(t.end(), aml.begin(), aml.end());
  return t;
}

// --- Resource descriptors (ACPI 6.4, section 6.4).
Bytes le(uint64_t v, int bytes) {
  Bytes r;
  for (int i = 0; i < bytes; ++i) r.push_back(static_cast<uint8_t>(v >> (8 * i)));
  return r;
}
Bytes large(uint8_t tag, const Bytes& body) { return cat({b({static_cast<uint8_t>(0x80 | tag)}), le(body.size(), 2), body}); }
Bytes memory32_fixed(uint32_t base, uint32_t length) { return large(0x06, cat({b({1}), le(base, 4), le(length, 4)})); }
Bytes memory32(uint32_t minimum, uint32_t maximum, uint32_t length) { return large(0x05, cat({b({1}), le(minimum, 4), le(maximum, 4), le(0x1000, 4), le(length, 4)})); }
Bytes memory24(uint16_t minimum, uint16_t length) { return large(0x01, cat({b({1}), le(minimum, 2), le(minimum, 2), le(0, 2), le(length, 2)})); }
// Word (tag 8), DWord (7) or QWord (0x0A) address space; `space` 0 memory, 1 I/O, 2 bus numbers.
Bytes address_space(uint8_t tag, int width, uint8_t space, uint64_t minimum, uint64_t translation, uint64_t length) {
  return large(tag, cat({b({space, 0x0C, 0x00}), le(0, width), le(minimum, width), le(minimum + length - 1, width), le(translation, width), le(length, width)}));
}
Bytes extended_address(uint8_t space, uint64_t minimum, uint64_t translation, uint64_t length) {
  return large(0x0B, cat({b({space, 0x0C, 0x00, 1, 0}), le(0, 8), le(minimum, 8), le(minimum + length - 1, 8), le(translation, 8), le(length, 8), le(0, 8)}));
}
Bytes extended_irq(uint8_t flags, std::initializer_list<uint32_t> numbers) {
  Bytes body = b({flags, static_cast<uint8_t>(numbers.size())});
  for (const uint32_t n : numbers) body = cat({body, le(n, 4)});
  return large(0x09, body);
}
Bytes small_irq(uint16_t mask) { return cat({b({0x22}), le(mask, 2)}); }
Bytes small_irq(uint16_t mask, uint8_t flags) { return cat({b({0x23}), le(mask, 2), b({flags})}); }
Bytes io_port(uint16_t base, uint8_t length) { return cat({b({0x47, 1}), le(base, 2), le(base, 2), b({1, length})}); }
const Bytes kEndTag = b({0x79, 0x00});

ConstByteView view_of(const Bytes& bytes) { return ConstByteView(bytes.data(), bytes.size()); }
std::string str_of(StringView v) { return std::string(v.data(), v.size()); }

void test_resources() {
  // One of every kind the reader takes, and kinds it skips between them.
  const std::vector<Bytes> parts = {memory32_fixed(0xFDAB0000, 0x1000), io_port(0x60, 1), address_space(0x0A, 8, 0, 0x8'0000'0000, 0, 0x10000), address_space(0x07, 4, 0, 0xE0000000, 0, 0x100000),
                         memory32(0xFED40000, 0xFED40000, 0x5000), memory24(0x00F0, 0x10), extended_address(0, 0x40'0000'0000, 0x1000, 0x2000),
                         address_space(0x08, 2, 2, 0, 0, 0x100),          // bus numbers: not memory
                         address_space(0x07, 4, 1, 0x1000, 0, 0x100),     // an I/O window: not memory
                         address_space(0x08, 2, 0, 0x8000, 0xFFFF, 0x10), // a "negative" translation in 16 bits is taken as the number it is
                         memory32_fixed(0x1000, 0),                       // unused: left out
                         large(0x04, b({1, 2, 3})),                       // vendor data
                         extended_irq(0x01, {142}), extended_irq(0x07, {200, 201}), small_irq(1u << 5), small_irq((1u << 9) | (1u << 3), 0x18), kEndTag,
                         memory32_fixed(0xDEAD0000, 0x1000)};             // after the end tag: not read
  Bytes all;
  std::vector<bool> boundary;   // boundary[n]: a template of the first n bytes is whole descriptors (or has the end tag)
  bool ended = false;
  for (const Bytes& part : parts) {
    boundary.push_back(true);
    boundary.insert(boundary.end(), part.size() - 1, ended);
    all.insert(all.end(), part.begin(), part.end());
    ended = ended || part == kEndTag;
  }
  PlatformDevice d;
  uint32_t dropped = 0;
  CHECK(acpi_resources_to_device(view_of(all), d, &dropped) && dropped == 0);
  CHECK(d.range_count == 7 && d.interrupt_count == 6);
  const uint64_t expected[7][2] = {{0xFDAB0000, 0x1000}, {0x8'0000'0000, 0x10000}, {0xE0000000, 0x100000}, {0xFED40000, 0x5000}, {0xF000, 0x1000}, {0x40'0000'1000, 0x2000}, {0x8000 + 0xFFFF, 0x10}};
  for (uint32_t i = 0; i < 7 && i < d.range_count; ++i) CHECK(d.ranges[i].base == expected[i][0] && d.ranges[i].bytes == expected[i][1] && d.ranges[i].name.empty());
  CHECK(d.interrupts[0].number == 142 && d.interrupts[0].level && d.interrupts[0].active_high);        // level, active high (a GIC SPI)
  CHECK(d.interrupts[1].number == 200 && !d.interrupts[1].level && !d.interrupts[1].active_high && d.interrupts[2].number == 201);
  CHECK(d.interrupts[3].number == 5 && !d.interrupts[3].level && d.interrupts[3].active_high);          // the ISA default
  CHECK(d.interrupts[4].number == 3 && d.interrupts[4].level && !d.interrupts[4].active_high && d.interrupts[5].number == 9);

  // More than a record holds: the first ones are kept, the rest counted.
  Bytes many;
  for (uint32_t i = 0; i < 11; ++i) many = cat({many, memory32_fixed(0x1000 * (i + 1), 0x100)});
  many = cat({many, extended_irq(0x01, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10}), small_irq(0xFFFF)});
  PlatformDevice full;
  dropped = 0;
  CHECK(acpi_resources_to_device(view_of(many), full, &dropped));   // (no end tag: accepted)
  CHECK(full.range_count == 8 && full.ranges[7].base == 0x8000 && full.interrupt_count == 8 && full.interrupts[7].number == 8 && dropped == 3 + 2 + 16);

  // An empty template, an end tag alone, an interrupt count beyond the descriptor.
  PlatformDevice none;
  dropped = 0;
  CHECK(acpi_resources_to_device(ConstByteView(), none, &dropped) && acpi_resources_to_device(view_of(kEndTag), none, &dropped) && none.range_count == 0 && dropped == 0);
  const Bytes lying = large(0x09, cat({b({0x01, 3}), le(77, 4)}));
  CHECK(acpi_resources_to_device(view_of(lying), none, &dropped) && none.interrupt_count == 1 && none.interrupts[0].number == 77 && dropped == 1);

  // Cut at every length: a cut inside a descriptor is an error, a cut between two is a shorter template. Never a read past the exact-size copy.
  for (uint64_t length = 0; length < all.size(); ++length) {
    const Bytes cut(all.begin(), all.begin() + static_cast<long>(length));
    PlatformDevice part;
    dropped = 0;
    if (acpi_resources_to_device(view_of(cut), part, &dropped) != boundary[length]) {
      printf("FAILED: a template cut to %llu bytes was %s\n", static_cast<unsigned long long>(length), boundary[length] ? "refused" : "accepted");
      ++g_failed;
    }
    CHECK(part.range_count <= 7 && part.interrupt_count <= 6 && dropped == 0);
  }
  // Every bit flipped: any outcome, inside the buffer and inside the record.
  for (uint64_t bit = 0; bit < all.size() * 8; ++bit) {
    Bytes flipped = all;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    PlatformDevice part;
    dropped = 0;
    (void)acpi_resources_to_device(view_of(flipped), part, &dropped);
    CHECK(part.range_count <= PlatformDevice::kMaxRanges && part.interrupt_count <= PlatformDevice::kMaxInterrupts);
  }
}

Bytes machine_aml() {
  const Bytes npu_crs = cat({address_space(0x0A, 8, 0, 0xFDAB0000, 0, 0x1000), memory32_fixed(0xFDAB1000, 0x1000), memory32_fixed(0xFDAB3000, 0x1000), extended_irq(0x01, {142}), kEndTag});
  Bytes eleven;
  for (uint32_t i = 0; i < 11; ++i) eleven = cat({eleven, memory32_fixed(0x10000 * (i + 1), 0x100)});
  return scope("\\_SB", cat({
      device("NPU0", cat({name_def("_HID", str("RKCP0001")), name_def("_CID", package(2, cat({str("PNP0D80"), num(0x0A0CD041)}))), name_def("_UID", num(3)),
                          name_def("_CRS", buffer(npu_crs))})),
      device("NPU1", cat({name_def("_HID", str("RKCP0001")), name_def("_UID", str("7")), method("_STA", ret(num(0x0F))),
                          method("_CRS", ret(buffer(cat({memory32_fixed(0xFDAC0000, 0x1000), extended_irq(0x01, {143}), kEndTag}))))})),
      // Not present and not functioning: listed as disabled, its _CRS not asked for, the device below it not listed.
      device("OFF0", cat({name_def("_HID", str("RKCP0001")), name_def("_STA", num(0)), name_def("_CRS", buffer(npu_crs)), device("CHLD", name_def("_HID", str("TEST0001")))})),
      // Functioning but not present (a bus without a device of its own): disabled, what is below it is listed.
      device("HALF", cat({name_def("_HID", str("TEST0002")), name_def("_STA", num(0x08)), name_def("_CRS", buffer(npu_crs)),
                          device("KID", cat({name_def("_HID", str("TEST0003")), name_def("_UID", str("abc"))}))})),
      // Present but not functioning.
      device("BRKN", cat({name_def("_HID", str("TEST0004")), name_def("_STA", num(0x01)), name_def("_CRS", buffer(cat({memory32_fixed(0x5000, 0x10), kEndTag})))})),
      device("PCI0", cat({name_def("_HID", num(0x080AD041)), name_def("_CID", num(0x030AD041)),
                          device("GFX0", name_def("_ADR", num(0x00020000))),   // a PCI function: no _HID, not a platform device
                          device("I2C0", cat({name_def("_HID", str("AMDI0010")), name_def("_CRS", buffer(cat({memory32_fixed(0xFEDC2000, 0x1000), small_irq(1u << 10, 0x01), kEndTag}))),
                                              device("TPD0", cat({name_def("_HID", str("PNP0C50")), name_def("_UID", num(1))}))}))})),
      device("MANY", cat({name_def("_HID", str("TEST0005")), name_def("_CID", package(5, cat({str("A"), str("B"), str("C"), str("D"), str("E")}))), name_def("_CRS", buffer(eleven))})),
      device("LONG", cat({name_def("_HID", str("ABCDEFGHIJKLMNOPQRSTUVWXYZ")), name_def("_CRS", buffer(b({0x86, 0x09, 0x00, 1, 2})))})),   // an ID too long, a template cut short
      device("NOID", name_def("_UID", num(9))),
  }));
}

void test_bus() {
  TestAllocator allocator;
  NoRegions host;
  acpi::AmlInterpreter aml(allocator, host);
  AcpiPlatformBus bus(allocator);
  CHECK(bus.build(aml) && bus.device_count() == 0 && bus.device(0) == nullptr);   // nothing loaded yet

  const Bytes table = make_table(machine_aml());
  CHECK(aml.load_table(view_of(table)));
  CHECK(bus.build(aml));
  const char* const names[] = {"\\_SB.NPU0", "\\_SB.NPU1", "\\_SB.OFF0", "\\_SB.HALF", "\\_SB.HALF.KID", "\\_SB.BRKN", "\\_SB.PCI0", "\\_SB.PCI0.I2C0", "\\_SB.PCI0.I2C0.TPD0", "\\_SB.MANY", "\\_SB.LONG"};
  CHECK(bus.device_count() == 11);
  for (uint32_t i = 0; i < 11 && i < bus.device_count(); ++i) {
    if (str_of(bus.device(i)->name.view()) != names[i]) {
      printf("FAILED: device %u is \"%s\", expected \"%s\"\n", i, str_of(bus.device(i)->name.view()).c_str(), names[i]);
      ++g_failed;
    }
    CHECK(bus.device(i)->phandle == 0 && bus.device(i)->node == 0 && bus.device(i)->reference_count == 0);
  }
  CHECK(bus.device(11) == nullptr && bus.by_phandle(0) == nullptr && bus.by_phandle(1) == nullptr);

  const PlatformDevice* npu0 = bus.find_hid("RKCP0001");
  CHECK(npu0 != nullptr);
  if (npu0) {
    CHECK(str_of(npu0->name.view()) == "\\_SB.NPU0" && npu0->hid.equals("RKCP0001") && npu0->uid == 3 && npu0->enabled && npu0->compatible_index == 0);
    CHECK(npu0->compatible_count == 3 && npu0->compatible[0].equals("RKCP0001") && npu0->compatible[1].equals("PNP0D80") && npu0->compatible[2].equals("PNP0C0A"));
    CHECK(npu0->range_count == 3 && npu0->ranges[0].base == 0xFDAB0000 && npu0->ranges[0].bytes == 0x1000 && npu0->ranges[1].base == 0xFDAB1000 && npu0->ranges[2].base == 0xFDAB3000);
    CHECK(npu0->interrupt_count == 1 && npu0->interrupts[0].number == 142 && npu0->interrupts[0].level && npu0->interrupts[0].active_high);
    ConstByteView raw;
    CHECK(!bus.property(*npu0, "anything", &raw));
  }
  const PlatformDevice* npu1 = bus.find_hid("RKCP0001", 1);
  CHECK(npu1 && npu1->uid == 7 && npu1->enabled && npu1->compatible_index == 1 && npu1->compatible_count == 1 && npu1->range_count == 1 && npu1->ranges[0].base == 0xFDAC0000 &&
        npu1->interrupts[0].number == 143);
  const PlatformDevice* off = bus.find_hid("RKCP0001", 2);
  CHECK(off && !off->enabled && off->compatible_index == 2 && off->range_count == 0 && off->interrupt_count == 0 && bus.find_hid("RKCP0001", 3) == nullptr);
  CHECK(bus.find_hid("TEST0001") == nullptr);
  const PlatformDevice* half = bus.find_hid("TEST0002");
  CHECK(half && !half->enabled && half->range_count == 0);
  const PlatformDevice* kid = bus.find_hid("TEST0003");
  CHECK(kid && kid->enabled && kid->uid == 0 && kid->range_count == 0);
  const PlatformDevice* broken = bus.find_hid("TEST0004");
  CHECK(broken && !broken->enabled && broken->range_count == 1 && broken->ranges[0].base == 0x5000);
  const PlatformDevice* pci = bus.find_hid("PNP0A08");
  CHECK(pci && pci->compatible_count == 2 && pci->is_compatible("PNP0A03") && bus.find_compatible("PNP0A03") == pci && bus.find_compatible("PNP0A08") == pci);
  const PlatformDevice* i2c = bus.find_compatible("AMDI0010");
  CHECK(i2c && i2c->range_count == 1 && i2c->ranges[0].base == 0xFEDC2000 && i2c->interrupt_count == 1 && i2c->interrupts[0].number == 10 && !i2c->interrupts[0].level &&
        i2c->interrupts[0].active_high);
  const PlatformDevice* touchpad = bus.find_hid("PNP0C50");
  CHECK(touchpad && touchpad->uid == 1 && str_of(touchpad->name.view()) == "\\_SB.PCI0.I2C0.TPD0");
  const PlatformDevice* many = bus.find_hid("TEST0005");
  CHECK(many && many->compatible_count == 4 && many->is_compatible("C") && !many->is_compatible("D") && many->range_count == 8 && many->ranges[7].base == 0x80000);
  const PlatformDevice* longid = bus.find_hid("ABCDEFGHIJKLMNO");
  CHECK(longid && longid->hid.size() == 15 && longid->range_count == 0);
  // MANY: two IDs too many (one count) and three ranges; LONG: the ID cut, and the template.
  CHECK(bus.truncated() == 1 + 3 + 1 + 1);

  // Building again gives the same; memory running out gives an empty bus.
  CHECK(bus.build(aml) && bus.device_count() == 11 && bus.truncated() == 6);
  TestAllocator stingy;
  stingy.fail_after = 0;
  AcpiPlatformBus none(stingy);
  CHECK(!none.build(aml) && none.device_count() == 0);
}

}  // namespace

int main() {
  test_resources();
  test_bus();
  if (g_failed) {
    printf("DriverAcpiPlatformBusTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("DriverAcpiPlatformBusTest: all passed\n");
  return 0;
}
