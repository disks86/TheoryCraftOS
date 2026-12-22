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

#include "Hardware/Driver/AcpiPlatformBus.hpp"
#include "Hardware/Acpi/AmlInterpreter.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::driver {

namespace {

constexpr uint32_t kMaxPathDepth = 32;
constexpr uint32_t kNameBytes = 4;   // a namespace segment

// Resource descriptor tags (ACPI 6.4, section 6.4.2 and 6.4.3).
constexpr uint8_t kSmallIrq = 0x04, kSmallEnd = 0x0F;
constexpr uint8_t kLargeMemory24 = 0x01, kLargeMemory32 = 0x05, kLargeMemory32Fixed = 0x06, kLargeDWord = 0x07, kLargeWord = 0x08, kLargeExtendedIrq = 0x09,
                  kLargeQWord = 0x0A, kLargeExtendedAddress = 0x0B;
constexpr uint8_t kAddressSpaceMemory = 0;

// _STA bits.
constexpr uint64_t kStaPresent = 1u << 0, kStaFunctioning = 1u << 3;

template <class Text>
bool keep(Text& out, StringView text) {
  if (out.assign(text)) return true;
  (void)out.assign(text.first(out.capacity()));
  return false;
}

// The child of `node` with this four-character name (the node's own, not one found further up as an AML name search would).
acpi::Node* child(const acpi::AmlInterpreter& aml, const acpi::Node* node, const char (&name)[kNameBytes + 1]) {
  for (acpi::Node* c = aml.first_child(node); c; c = aml.next_sibling(c)) {
    const char* have = aml.name_of(c);
    bool same = have != nullptr;
    for (uint32_t i = 0; same && i < kNameBytes; ++i) same = have[i] == name[i];
    if (same) return c;
  }
  return nullptr;
}

// A _HID or _CID value as text: a string as it is, an integer as the EISA ID it encodes.
bool id_text(const acpi::Value& value, FixedString<16>* out, bool* cut) {
  if (value.kind == acpi::ValueKind::String && value.bytes && value.length != 0) {
    *cut = !keep(*out, StringView(reinterpret_cast<const char*>(value.bytes), value.length));   // (bytes of a string value are characters)
    return true;
  }
  if (value.kind == acpi::ValueKind::Integer) {
    char text[8] = {};
    acpi::eisa_id_to_string(static_cast<uint32_t>(value.integer), text);
    *cut = !out->assign(StringView(text, 7));
    return true;
  }
  return false;
}

void add_range(PlatformDevice& device, uint64_t base, uint64_t bytes, uint32_t* dropped) {
  if (bytes == 0) return;   // (a descriptor the firmware left unused)
  if (device.range_count == PlatformDevice::kMaxRanges) [[unlikely]] {
    ++*dropped;
    return;
  }
  PlatformRange& range = device.ranges[device.range_count++];
  range.base = base;
  range.bytes = bytes;
}

void add_interrupt(PlatformDevice& device, uint32_t number, bool level, bool active_high, uint32_t* dropped) {
  if (device.interrupt_count == PlatformDevice::kMaxInterrupts) [[unlikely]] {
    ++*dropped;
    return;
  }
  PlatformInterrupt& line = device.interrupts[device.interrupt_count++];
  line.number = number;
  line.level = level;
  line.active_high = active_high;
}

// An address space descriptor's numbers are `width` bytes each.
uint64_t read_le(ByteReader& in, uint32_t width) { return width == 2 ? in.le16() : width == 4 ? in.le32() : in.le64(); }

// The body of one large descriptor.
void large_descriptor(uint8_t tag, ByteReader in, PlatformDevice& device, uint32_t* dropped) {
  switch (tag) {
    case kLargeMemory24: {
      in.skip(1);
      const uint64_t minimum = in.le16();
      in.skip(4);
      const uint64_t length = in.le16();
      if (in.ok()) add_range(device, minimum << 8, length << 8, dropped);   // (address bits 8 to 23, length in 256 byte units)
      break;
    }
    case kLargeMemory32: {
      in.skip(1);
      const uint64_t minimum = in.le32();
      in.skip(8);
      const uint64_t length = in.le32();
      if (in.ok()) add_range(device, minimum, length, dropped);
      break;
    }
    case kLargeMemory32Fixed: {
      in.skip(1);
      const uint64_t base = in.le32();
      const uint64_t length = in.le32();
      if (in.ok()) add_range(device, base, length, dropped);
      break;
    }
    case kLargeWord:
    case kLargeDWord:
    case kLargeQWord:
    case kLargeExtendedAddress: {
      const uint32_t width = tag == kLargeWord ? 2 : tag == kLargeDWord ? 4 : 8;
      const uint8_t space = in.u8();
      in.skip(tag == kLargeExtendedAddress ? 4 : 2);   // general and type flags (and the extended form's revision and reserved byte)
      in.skip(width);                                  // granularity
      const uint64_t minimum = read_le(in, width);
      in.skip(width);                                  // maximum
      const uint64_t translation = read_le(in, width);
      const uint64_t length = read_le(in, width);
      // The minimum is on the far side of a translating bridge; the CPU's address is that plus the translation offset (unsigned: it may be "negative").
      if (in.ok() && space == kAddressSpaceMemory) add_range(device, minimum + translation, length, dropped);
      break;
    }
    case kLargeExtendedIrq: {
      const uint8_t flags = in.u8();
      const uint32_t count = in.u8();
      const bool level = (flags & 0x02) == 0, active_high = (flags & 0x04) == 0;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t number = in.le32();
        if (!in.ok()) [[unlikely]] {
          ++*dropped;   // the table says more interrupts than the descriptor holds
          break;
        }
        add_interrupt(device, number, level, active_high, dropped);
      }
      break;
    }
    default:
      break;   // (I/O ports, GPIO and serial bus connections, vendor data: not a platform device's memory or interrupt)
  }
}

}  // namespace

bool acpi_resources_to_device(ConstByteView crs, PlatformDevice& device, uint32_t* dropped) {
  ByteReader in(crs);
  while (in.remaining() != 0) {
    const uint8_t first = in.u8();
    if ((first & 0x80) == 0) {
      const uint8_t tag = (first >> 3) & 0x0F;
      const uint32_t length = first & 0x07;
      ConstByteView body;
      if (!crs.try_subview(crs.size() - in.remaining(), length, &body)) [[unlikely]] {
        return false;
      }
      in.skip(length);
      if (tag == kSmallEnd) return true;
      if (tag == kSmallIrq && length >= 2) {
        ByteReader irq(body);
        uint32_t mask = irq.le16();
        // Without the flags byte the interrupt is edge triggered and active high (the ISA default).
        const uint8_t flags = length >= 3 ? irq.u8() : 0x01;
        const bool level = (flags & 0x01) == 0, active_high = (flags & 0x08) == 0;
        while (mask != 0) {
          add_interrupt(device, static_cast<uint32_t>(__builtin_ctz(mask)), level, active_high, dropped);
          mask &= mask - 1;
        }
      }
      continue;
    }
    const uint32_t length = in.le16();
    ConstByteView body;
    if (!in.ok() || !crs.try_subview(crs.size() - in.remaining(), length, &body)) [[unlikely]] {
      return false;
    }
    in.skip(length);
    large_descriptor(first & 0x7F, ByteReader(body), device, dropped);
  }
  return true;
}

void AcpiPlatformBus::describe(acpi::AmlInterpreter& aml, acpi::Node* node, acpi::Node* hid, bool present, bool functioning, PlatformDevice& device) {
  device.enabled = present && functioning;

  // The path, from the root down.
  const acpi::Node* chain[kMaxPathDepth];
  uint32_t depth = 0;
  for (const acpi::Node* at = node; at && at != aml.root() && depth < kMaxPathDepth; at = aml.parent(at)) chain[depth++] = at;
  bool whole = device.name.assign("\\");
  for (uint32_t i = depth; i-- > 0;) {
    const char* segment = aml.name_of(chain[i]);
    uint32_t length = kNameBytes;
    while (length > 1 && segment[length - 1] == '_') --length;
    whole = whole && device.name.append(StringView(segment, length)) && (i == 0 || device.name.append("."));
  }
  truncated_ += !whole;

  // Values the interpreter returns are valid until its next evaluation: each one is copied out before the next.
  acpi::Value value;
  bool cut = false;
  if (aml.evaluate(hid, nullptr, 0, &value) && id_text(value, &device.hid, &cut)) {
    truncated_ += cut;
    truncated_ += !keep(device.compatible[device.compatible_count++], device.hid.view());
  } else {
    ++truncated_;
  }
  if (acpi::Node* cid = child(aml, node, "_CID"); cid && aml.evaluate(cid, nullptr, 0, &value)) {
    const bool list = value.kind == acpi::ValueKind::Package && value.elements;
    const uint32_t count = list ? value.length : 1;
    for (uint32_t i = 0; i < count; ++i) {
      FixedString<16> id;
      if (!id_text(list ? value.elements[i] : value, &id, &cut)) continue;
      if (device.compatible_count == PlatformDevice::kMaxCompatibles) [[unlikely]] {
        ++truncated_;
        break;
      }
      truncated_ += cut;
      truncated_ += !keep(device.compatible[device.compatible_count++], id.view());
    }
  }
  if (acpi::Node* uid = child(aml, node, "_UID"); uid && aml.evaluate(uid, nullptr, 0, &value)) {
    if (value.kind == acpi::ValueKind::Integer) {
      device.uid = static_cast<uint32_t>(value.integer);
    } else if (value.kind == acpi::ValueKind::String && value.bytes) {
      uint64_t number = 0;
      bool digits = value.length != 0 && value.length <= 9;
      for (uint32_t i = 0; digits && i < value.length; ++i) {
        const uint32_t digit = static_cast<uint32_t>(value.bytes[i]) - '0';
        digits = digit < 10;
        number = number * 10 + digit;
      }
      device.uid = digits ? static_cast<uint32_t>(number) : 0;
    }
  }
  if (!present) return;   // (the resources of a device that is not there must not be asked for)
  if (acpi::Node* crs = child(aml, node, "_CRS")) {
    uint32_t dropped = 0;
    const bool read = aml.evaluate(crs, nullptr, 0, &value) && value.kind == acpi::ValueKind::Buffer && (value.bytes || value.length == 0) &&
                      acpi_resources_to_device(ConstByteView(value.bytes, value.length), device, &dropped);
    truncated_ += dropped + !read;
  }
}

bool AcpiPlatformBus::build(acpi::AmlInterpreter& aml) {
  devices_.clear();
  truncated_ = 0;
  kernel::ScopedRecursiveMutex guard(aml.mutex());   // values are used after the evaluation that made them
  acpi::Node* const root = aml.root();
  if (!root) [[unlikely]] {
    return true;   // nothing loaded: a bus without devices
  }
  // Depth first, in namespace order, without recursion: down to the first child, else along to the next sibling of the node or of an ancestor.
  acpi::Node* node = aml.first_child(root);
  while (node) {
    bool descend = true;
    if (aml.is_device(node)) {
      uint64_t status = kStaPresent | kStaFunctioning;
      if (acpi::Node* sta = child(aml, node, "_STA")) {
        if (!aml.evaluate_integer(sta, &status)) status = kStaPresent | kStaFunctioning;   // (a _STA that cannot run says nothing)
      }
      const bool present = (status & kStaPresent) != 0, functioning = (status & kStaFunctioning) != 0;
      descend = present | functioning;
      if (acpi::Node* hid = child(aml, node, "_HID")) {
        PlatformDevice* device = devices_.emplace_back();
        if (!device) [[unlikely]] {
          devices_.clear();
          return false;
        }
        describe(aml, node, hid, present, functioning, *device);
      }
    }
    acpi::Node* next = descend ? aml.first_child(node) : nullptr;
    while (!next && node && node != root) {
      next = aml.next_sibling(node);
      if (!next) node = aml.parent(node);
    }
    node = next;
  }
  // The position of each device among those with the same first ID.
  const ArrayView<PlatformDevice> all = devices_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    uint32_t before = 0;
    for (uint64_t j = 0; j < i; ++j) before += all[j].compatible_count != 0 && all[i].compatible_count != 0 && all[j].compatible[0].equals(all[i].compatible[0].view());
    all[i].compatible_index = before;
  }
  return true;
}

}  // namespace hardware::driver
