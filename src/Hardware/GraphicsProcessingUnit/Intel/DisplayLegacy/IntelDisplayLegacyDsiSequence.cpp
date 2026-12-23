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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiSequence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyGpioTables.hpp"

namespace hardware::intel_display_legacy {

namespace {

// Element opcodes (block 53).
constexpr uint8_t kElemEnd = 0, kElemSendPacket = 1, kElemDelay = 2, kElemGpio = 3, kElemI2c = 4, kElemSpi = 5, kElemPmic = 6;
constexpr uint32_t kMaxPanelEntries = 6;

uint32_t le16(ConstByteView data, uint64_t offset) { return uint32_t{data[offset]} | uint32_t{data[offset + 1]} << 8; }
uint32_t le32(ConstByteView data, uint64_t offset) {
  return uint32_t{data[offset]} | uint32_t{data[offset + 1]} << 8 | uint32_t{data[offset + 2]} << 16 | uint32_t{data[offset + 3]} << 24;
}

// The length of a version 1/2 element after its opcode, read from `data` at `offset` (just past the opcode); empty for an opcode whose
// length is unknown or an element that runs past `data`.
Optional<uint64_t> v12_element_length(uint8_t opcode, ConstByteView data, uint64_t offset) {
  const uint64_t left = offset <= data.size() ? data.size() - offset : 0;
  uint64_t length = 0;
  switch (opcode) {
    case kElemSendPacket:
      if (left < 4) [[unlikely]] return {};
      length = 4 + uint64_t{le16(data, offset + 2)};
      break;
    case kElemDelay: length = 4; break;
    case kElemGpio: length = 2; break;
    case kElemI2c:
      if (left < 7) [[unlikely]] return {};
      length = 7 + uint64_t{data[offset + 6]};
      break;
    default: return {};
  }
  if (length > left) [[unlikely]] return {};
  return length;
}

// The size a version 3 element of a known opcode must have (empty: the size is not fixed by the opcode alone, or the opcode is
// unknown).
Optional<uint64_t> v3_expected_length(uint8_t opcode, ConstByteView element) {
  switch (opcode) {
    case kElemSendPacket:
      if (element.size() < 4) [[unlikely]] return uint64_t{4};
      return 4 + uint64_t{le16(element, 2)};
    case kElemDelay: return uint64_t{4};
    case kElemGpio: return uint64_t{3};
    case kElemI2c:
      if (element.size() < 7) [[unlikely]] return uint64_t{7};
      return 7 + uint64_t{element[6]};
    case kElemPmic: return uint64_t{15};
    default: return {};
  }
}

// Walks one sequence starting at its ID byte; returns the offset just past it and its element view, or empty when malformed.
bool walk_sequence(uint8_t version, ConstByteView entry, uint64_t start, uint64_t* next, ConstByteView* elements) {
  if (version >= 3) {
    if (entry.size() - start < 5) [[unlikely]] return false;
    const uint64_t size = le32(entry, start + 1);
    const uint64_t first = start + 5;
    if (size > entry.size() - first) [[unlikely]] return false;
    const ConstByteView body = entry.subview(first, size);
    uint64_t pos = 0;
    while (pos < body.size()) {
      const uint8_t opcode = body[pos++];
      if (opcode == kElemEnd) {
        if (pos != body.size()) [[unlikely]] return false;   // the end byte must close the sequence's size exactly
        *elements = body;
        *next = first + size;
        return true;
      }
      if (pos >= body.size()) [[unlikely]] return false;
      const uint64_t length = body[pos++];
      if (length > body.size() - pos) [[unlikely]] return false;
      pos += length;
    }
    return false;   // no end byte
  }
  const uint64_t first = start + 1;
  uint64_t pos = first;
  while (pos < entry.size()) {
    const uint8_t opcode = entry[pos++];
    if (opcode == kElemEnd) {
      *elements = entry.subview(first, pos - first);
      *next = pos;
      return true;
    }
    const Optional<uint64_t> length = v12_element_length(opcode, entry, pos);
    if (!length.has_value()) [[unlikely]] return false;
    pos += length.value();
  }
  return false;
}

}  // namespace

const char* dsi_sequences_status_name(DsiSequencesStatus status) {
  switch (status) {
    case DsiSequencesStatus::Ok: return "ok";
    case DsiSequencesStatus::NoBlock: return "no MIPI sequence block";
    case DsiSequencesStatus::BadVersion: return "unsupported sequence block version";
    case DsiSequencesStatus::NoPanelEntry: return "no entry for the panel";
    case DsiSequencesStatus::Malformed: return "malformed sequence block";
  }
  return "unknown";
}

DsiSequencesStatus DsiSequences::parse(ConstByteView block, uint8_t panel_id, DsiSequences* out) {
  *out = DsiSequences{};
  if (block.empty()) [[unlikely]] return DsiSequencesStatus::NoBlock;
  const uint8_t version = block[0];
  if (version == 0 || version >= 4) [[unlikely]] return DsiSequencesStatus::BadVersion;
  ConstByteView data;
  if (version >= 3) {
    if (block.size() < 5) [[unlikely]] return DsiSequencesStatus::Malformed;
    const uint64_t size = le32(block, 1);
    if (size > block.size() - 5) [[unlikely]] return DsiSequencesStatus::Malformed;
    data = block.subview(5, size);
  } else {
    data = block.subview(1);
  }

  // The panel entries: ID, then a u16 (v1/v2) or u32 (v3) size.
  const uint64_t header = version >= 3 ? 5 : 3;
  ConstByteView entry;
  bool found = false;
  uint64_t pos = 0;
  for (uint32_t i = 0; i < kMaxPanelEntries && !found; ++i) {
    if (pos == data.size()) break;
    if (data.size() - pos < header) [[unlikely]] return DsiSequencesStatus::Malformed;
    const uint8_t id = data[pos];
    const uint64_t size = version >= 3 ? le32(data, pos + 1) : le16(data, pos + 1);
    pos += header;
    if (size > data.size() - pos) [[unlikely]] return DsiSequencesStatus::Malformed;
    if (id == panel_id) {
      entry = data.subview(pos, size);
      found = true;
    }
    pos += size;
  }
  if (!found) return DsiSequencesStatus::NoPanelEntry;

  DsiSequences parsed;
  parsed.version = version;
  uint64_t at = 0;
  while (at < entry.size()) {
    const uint8_t id = entry[at];
    if (id == 0) break;   // MIPI_SEQ_END
    if (id >= kDsiSequenceCount) [[unlikely]] return DsiSequencesStatus::Malformed;
    uint64_t next = 0;
    ConstByteView elements;
    if (!walk_sequence(version, entry, at, &next, &elements)) [[unlikely]] return DsiSequencesStatus::Malformed;
    parsed.sequence[id] = elements;   // a repeated ID: the later one is used (as the reference)
    at = next;
  }
  *out = parsed;
  return DsiSequencesStatus::Ok;
}

bool DsiSequences::fixup(bool video_mode) {
  if (!video_mode || version >= 3 || !has(DsiSequenceId::InitOtp) || !has(DsiSequenceId::AssertReset) || has(DsiSequenceId::DeassertReset)) {
    return false;
  }
  const ConstByteView otp = of(DsiSequenceId::InitOtp);
  uint64_t pos = 0;
  while (pos < otp.size()) {
    const uint8_t opcode = otp[pos];
    if (opcode == kElemDelay) {
      pos += 5;
    } else if (opcode == kElemGpio) {
      pos += 3;
    } else if (opcode == kElemSendPacket) {
      if (pos == 0) return false;
      sequence[static_cast<uint8_t>(DsiSequenceId::DeassertReset)] = otp.first(pos);
      sequence[static_cast<uint8_t>(DsiSequenceId::InitOtp)] = otp.subview(pos);
      fixed_up = true;
      return true;
    } else {
      return false;
    }
  }
  return false;
}

// ---- PMIC

Optional<uint16_t> pmic_register_of(PmicKind kind, uint16_t i2c_address, uint32_t reg) {
  if (reg > 0xFF) [[unlikely]] return {};
  switch (kind) {
    case PmicKind::CrystalCove:
      if (i2c_address != crystal_cove::kI2cAddress) [[unlikely]] return {};
      return static_cast<uint16_t>(reg);
    case PmicKind::Axp288:
      if (i2c_address != 0x34) [[unlikely]] return {};
      return static_cast<uint16_t>(reg);
    case PmicKind::WhiskeyCove:
      if (i2c_address > 0xFF) [[unlikely]] return {};
      return static_cast<uint16_t>(i2c_address << 8 | reg);
    case PmicKind::DollarCoveTi:
      if (i2c_address != 0x5E) [[unlikely]] return {};
      return static_cast<uint16_t>(reg);
  }
  return {};
}

DisplayStatus pmic_update(IDsiPmic& pmic, uint16_t reg, uint8_t value, uint8_t mask) {
  const bool semaphore = pmic.kind() == PmicKind::Axp288;
  if (semaphore) {
    const DisplayStatus held = pmic.acquire_punit_bus();
    if (held != DisplayStatus::Ok) [[unlikely]] return held;
  }
  uint8_t old = 0;
  DisplayStatus status = pmic.read(reg, &old);
  if (status == DisplayStatus::Ok) status = pmic.write(reg, static_cast<uint8_t>((old & ~mask) | (value & mask)));
  if (semaphore) pmic.release_punit_bus();
  return status;
}

// ---- GPIO

DisplayStatus DsiSocGpio::set_valleyview(uint8_t pin, bool level) {
  const gpio::ValleyviewPad* pad = nullptr;
  for (const gpio::ValleyviewPad& candidate : gpio::kValleyviewNorthCore) {
    if (candidate.pin == pin) pad = &candidate;
  }
  if (pad == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  driver::IRegisterSpace* space = communities_.valleyview_north;
  if (space == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
  const uint64_t base = uint64_t{pad->pad} * 16;
  // CONF0 bits 2:0 must select function 0 (GPIO) on the north-core community.
  const uint32_t conf0 = space->read32(base);
  if ((conf0 & 7u) != 0) space->write32(base, conf0 & ~7u);
  // VAL: input and output buffers enabled (bits 2:1, active low, cleared), bit 0 the level, in one write.
  const uint32_t val = space->read32(base + 8);
  space->write32(base + 8, (val & ~7u) | (level ? 1u : 0u));
  return DisplayStatus::Ok;
}

DisplayStatus DsiSocGpio::set_cherryview(uint8_t community, uint8_t pin, bool level) {
  if (community >= 4) [[unlikely]] return DisplayStatus::InvalidArgument;
  const gpio::CherryviewCommunity& c = gpio::kCherryviewCommunities[community];
  const gpio::CherryviewPad* pad = nullptr;
  for (const gpio::CherryviewPad& candidate : ArrayView<const gpio::CherryviewPad>(c.pads, c.pad_count)) {
    if (candidate.pin == pin) pad = &candidate;
  }
  if (pad == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  driver::IRegisterSpace* space = communities_.cherryview[community];
  if (space == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
  constexpr uint32_t kLocked = 1u << 31, kGpioEnable = 1u << 15, kTxState = 1u << 1;
  constexpr uint32_t kCfgMask = 7u << 8, kCfgGpo = 1u << 8, kCfgGpi = 2u << 8, kCfgHiZ = 3u << 8;
  constexpr uint32_t kTriggering = 0xFFu;   // PADCTRL1 interrupt/wake configuration 3:0 and RX/TX inversion 7:4
  const uint64_t ctrl0 = pad->padctrl0;
  const uint64_t ctrl1 = ctrl0 + 4;
  const uint32_t p1 = space->read32(ctrl1);
  if (p1 & kLocked) {
    if ((space->read32(ctrl0) & kGpioEnable) == 0) [[unlikely]] return DisplayStatus::WrongState;
  } else {
    space->write32(ctrl1, p1 & ~kTriggering);
    uint32_t p0 = space->read32(ctrl0) | kGpioEnable;
    if ((p0 & kCfgMask) == kCfgHiZ) p0 = (p0 & ~kCfgMask) | kCfgGpi;
    space->write32(ctrl0, p0);
  }
  uint32_t p0 = space->read32(ctrl0);
  p0 = level ? (p0 | kTxState) : (p0 & ~kTxState);
  space->write32(ctrl0, p0);
  space->write32(ctrl0, (p0 & ~kCfgMask) | kCfgGpo);
  return DisplayStatus::Ok;
}

DisplayStatus DsiSocGpio::run_element(uint8_t version, ConstByteView element) {
  const uint64_t needed = version >= 3 ? 3 : 2;
  if (element.size() < needed) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint8_t number = version >= 3 ? element[1] : element[0];
  const uint8_t value = version >= 3 ? element[2] : element[1];
  const uint8_t source = version == 2 ? static_cast<uint8_t>((value >> 1) & 3u) : 0;
  const bool level = (value & 1u) != 0;
  if (platform_ == Platform::Valleyview) {
    // Source 1 (south core) is not supported by the reference; 2 and 3 are unknown.
    if (source != 0) [[unlikely]] return DisplayStatus::NotAvailable;
    return set_valleyview(number, level);
  }
  if (platform_ == Platform::Cherryview) {
    if (version >= 3) {
      for (uint8_t i = 4; i-- > 0;) {
        const uint16_t base = gpio::kCherryviewCommunities[i].vbt_base;
        if (number >= base) return set_cherryview(i, static_cast<uint8_t>(number - base), level);
      }
      return DisplayStatus::InvalidArgument;
    }
    if (source != 0 || number >= gpio::kCherryviewCommunities[1].vbt_base) [[unlikely]] return DisplayStatus::InvalidArgument;
    return set_cherryview(0, number, level);
  }
  return DisplayStatus::WrongPlatform;
}

// ---- The runner

DsiSequenceRunner::DsiSequenceRunner(const DisplayIo& io, const DsiSequences& sequences, const DsiSequenceSetup& setup)
    : io_(io), sequences_(sequences), setup_(setup), fifo_(io), gpio_(io.platform(), setup.gpio) {}

uint8_t DsiSequenceRunner::port_of(uint8_t sequence_port) const {
  const uint8_t ports = setup_.ports & (kDsiPortA | kDsiPortC);
  if (ports == kDsiPortC) return 1;
  if (ports == kDsiPortA) return 0;
  return sequence_port != 0 ? 1 : 0;
}

DisplayStatus DsiSequenceRunner::send_packet(ConstByteView element) {
  if (element.size() < 4) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint8_t flags = element[0];
  const uint8_t type = element[1];
  const uint64_t length = le16(element, 2);
  ConstByteView payload;
  if (!element.try_subview(4, length, &payload)) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint8_t port = port_of(static_cast<uint8_t>((flags >> 3) & 3u));
  const uint8_t channel = static_cast<uint8_t>((flags >> 1) & 3u);
  const DsiTransfer transfer = (flags & 1u) ? DsiTransfer::HighSpeed : DsiTransfer::LowPower;
  uint64_t parameters = 0;
  switch (type) {
    case dsi_type::kGenericShortWrite0: parameters = 0; break;
    case dsi_type::kGenericShortWrite1: parameters = 1; break;
    case dsi_type::kGenericShortWrite2: parameters = 2; break;
    case dsi_type::kDcsShortWrite0: parameters = 1; break;   // the DCS command byte
    case dsi_type::kDcsShortWrite1: parameters = 2; break;
    case dsi_type::kGenericLongWrite:
    case dsi_type::kDcsLongWrite: parameters = length; break;
    default:
      // Read requests (and any other type) are not executed (section 12.22.1).
      ++skipped_;
      return DisplayStatus::Ok;
  }
  if (payload.size() < parameters) [[unlikely]] return DisplayStatus::InvalidArgument;
  DisplayStatus status = fifo_.send(port, transfer, type, channel, payload.first(parameters));
  if (status == DisplayStatus::Ok) {
    ++packets_;
    status = fifo_.wait_empty(port);
  }
  return status;
}

DisplayStatus DsiSequenceRunner::i2c_element(ConstByteView element) {
  if (element.size() < 7) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint8_t bus = element[2];
  const uint16_t address = static_cast<uint16_t>(le16(element, 3));
  const uint8_t length = element[6];
  ConstByteView data;
  if (!element.try_subview(7, length, &data)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (setup_.i2c == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
  // One write: the register byte, then the payload (at most 255 bytes).
  uint8_t buffer[256];
  const ByteView out(buffer, 1u + length);
  out[0] = element[5];
  if (!out.subview(1).copy_from(data)) [[unlikely]] return DisplayStatus::InvalidArgument;
  return setup_.i2c->write(bus, address, out);
}

DisplayStatus DsiSequenceRunner::pmic_element(ConstByteView element) {
  if (element.size() < 15) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint16_t address = static_cast<uint16_t>(le16(element, 1));
  const uint32_t reg = le32(element, 3);
  const uint32_t value = le32(element, 7);
  const uint32_t mask = le32(element, 11);
  if (setup_.pmic == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
  const Optional<uint16_t> pmic_reg = pmic_register_of(setup_.pmic->kind(), address, reg);
  if (!pmic_reg.has_value() || mask > 0xFF) [[unlikely]] return DisplayStatus::InvalidArgument;
  return pmic_update(*setup_.pmic, pmic_reg.value(), static_cast<uint8_t>(value & mask), static_cast<uint8_t>(mask));
}

DisplayStatus DsiSequenceRunner::run_elements(ConstByteView elements) {
  const uint8_t version = sequences_.version;
  DisplayStatus first_failure = DisplayStatus::Ok;
  auto note = [&first_failure](DisplayStatus status) {
    if (status != DisplayStatus::Ok && first_failure == DisplayStatus::Ok) first_failure = status;
  };
  uint64_t pos = 0;
  while (pos < elements.size()) {
    const uint8_t opcode = elements[pos++];
    if (opcode == kElemEnd) break;
    ConstByteView element;
    if (version >= 3) {
      if (pos >= elements.size()) [[unlikely]] return DisplayStatus::InvalidArgument;
      const uint64_t length = elements[pos++];
      if (!elements.try_subview(pos, length, &element)) [[unlikely]] return DisplayStatus::InvalidArgument;
      pos += length;
      const Optional<uint64_t> expected = v3_expected_length(opcode, element);
      if (!expected.has_value()) {
        ++skipped_;   // SPI (not executed by the reference) and unknown opcodes: skipped by their size
        continue;
      }
      if (expected.value() != length) [[unlikely]] {
        note(DisplayStatus::InvalidArgument);   // the element did not consume exactly its size: the sequence stops
        return first_failure;
      }
    } else {
      const Optional<uint64_t> length = v12_element_length(opcode, elements, pos);
      if (!length.has_value()) [[unlikely]] {
        note(DisplayStatus::InvalidArgument);   // an unknown opcode stops the sequence (its length is unknown)
        return first_failure;
      }
      element = elements.subview(pos, length.value());
      pos += length.value();
    }
    switch (opcode) {
      case kElemSendPacket: note(send_packet(element)); break;
      case kElemDelay: io_.delay_us(le32(element, 0)); break;
      case kElemGpio: note(gpio_.run_element(version, element)); break;
      case kElemI2c: note(i2c_element(element)); break;
      case kElemPmic: note(pmic_element(element)); break;
      case kElemSpi:
      default: ++skipped_; break;
    }
  }
  return first_failure;
}

DisplayStatus DsiSequenceRunner::panel_gpio(bool level) {
  if (setup_.board == DsiBoardControl::Pmic) {
    if (setup_.pmic == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
    // Crystal Cove virtual GPIO 94; other PMICs have no panel-enable GPIO in the reference's lookup.
    if (setup_.pmic->kind() != PmicKind::CrystalCove) return DisplayStatus::Ok;
    return pmic_update(*setup_.pmic, crystal_cove::kGpioPanelControl, level ? 1 : 0, 1);
  }
  if (io_.platform() == Platform::Valleyview) return gpio_.set_valleyview(11, level);   // PANEL1_BKLTCTL pad
  return DisplayStatus::Ok;                                                             // Cherryview SoC boards: none
}

DisplayStatus DsiSequenceRunner::backlight_gpio(bool level) {
  if (setup_.board == DsiBoardControl::Soc && io_.platform() == Platform::Valleyview) return gpio_.set_valleyview(10, level);   // PANEL1_BKLTEN
  return DisplayStatus::Ok;
}

DisplayStatus DsiSequenceRunner::run(DsiSequenceId id) {
  packets_ = 0;
  skipped_ = 0;
  DisplayStatus status = DisplayStatus::Ok;
  auto note = [&status](DisplayStatus s) {
    if (s != DisplayStatus::Ok && status == DisplayStatus::Ok) status = s;
  };
  if (id == DsiSequenceId::PowerOn) note(panel_gpio(true));
  if (id == DsiSequenceId::BacklightOn) note(backlight_gpio(true));
  if (sequences_.has(id)) note(run_elements(sequences_.of(id)));
  if (id == DsiSequenceId::PowerOff) note(panel_gpio(false));
  if (id == DsiSequenceId::BacklightOff) note(backlight_gpio(false));
  return status;
}

DisplayStatus DsiSequenceRunner::take_over(bool panel_on) {
  DisplayStatus status = panel_gpio(panel_on);
  const DisplayStatus backlight = backlight_gpio(panel_on);
  return status != DisplayStatus::Ok ? status : backlight;
}

}  // namespace hardware::intel_display_legacy
