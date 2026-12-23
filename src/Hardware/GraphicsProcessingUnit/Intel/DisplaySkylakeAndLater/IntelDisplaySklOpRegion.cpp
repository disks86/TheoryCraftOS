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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOpRegion.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr char kSignature[16] = {'I', 'n', 't', 'e', 'l', 'G', 'r', 'a', 'p', 'h', 'i', 'c', 's', 'M', 'e', 'm'};
constexpr uint32_t kVbtMagic = 0x54425624u;   // "$VBT" little endian
constexpr uint32_t kVbtHeaderBytes = 48, kVbtSizeOffset = 0x18;
constexpr uint32_t kAsleRequestMask = 0x1FF;
constexpr uint32_t kAsleBacklightRequest = 1u << 1, kAsleBacklightFailed = 1u << 12;
constexpr uint32_t kTcheBacklight = 1u << 1;
constexpr uint32_t kBclpValid = 1u << 31, kCblvValid = 1u << 31;
constexpr uint32_t kDidlEntries = 8, kDid2Entries = 7, kCadlEntries = 8;
constexpr uint32_t kSwsciDefaultMs = 50, kSwsciMaxMs = 1500;
constexpr uint32_t kSwsciExitSuccess = 1;

// 8.6.1 source 3: the SPI flash registers of discrete parts.
constexpr uint32_t kPrimarySpiTrigger = 0x102040, kPrimarySpiAddress = 0x102080, kPrimarySpiRegionId = 0x102084;
constexpr uint32_t kSpiStaticRegions = 0x102090, kOromOffset = 0x1020C0;
constexpr uint32_t kSpiRegionBytes = 2u << 20;
constexpr uint32_t kOromOffsetMask = 0x1F0000u;   // [20:16], used unshifted as a byte offset

// Little-endian bytes at any alignment (the ASLE rvda/rvds fields are only 2-byte aligned).
uint64_t read_bytes(driver::IRegisterSpace& r, uint64_t offset, uint32_t bytes) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < bytes; ++i) value |= uint64_t{r.read8(offset + i)} << (8 * i);
  return value;
}

// The ROM scan of 8.6.1: dword-aligned "$VBT", header and vbt_size inside the ROM, vbt_size bytes copied (rounded up to dwords).
template <class ReadDword>
bool scan_rom(uint64_t size, ReadDword&& read_dword, ByteBuffer& out) {
  out.clear();
  for (uint64_t at = 0; size >= 4 && at <= size - 4; at += 4) {
    if (read_dword(at) != kVbtMagic) continue;
    if (size - at < kVbtHeaderBytes) [[unlikely]] return false;
    const uint32_t vbt_size = read_dword(at + kVbtSizeOffset) & 0xFFFFu;
    if (vbt_size > size - at) [[unlikely]] return false;
    uint64_t copy = (uint64_t{vbt_size} + 3u) & ~uint64_t{3};
    if (copy > size - at) copy = size - at;   // (a size that is not a multiple of 4 at the very end of the ROM)
    if (!out.reserve_more(copy)) [[unlikely]] return false;
    for (uint64_t i = 0; i < copy; i += 4) {
      if (!out.put32(read_dword(at + i))) [[unlikely]] return false;
    }
    out.truncate(vbt_size);
    return true;
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------- PCI config

uint64_t IntelDisplaySklPciConfig::read(uint64_t offset, uint8_t bytes) {
  if ((bytes != 1 && bytes != 2 && bytes != 4) || offset + bytes > length() || (offset & (bytes - 1u))) [[unlikely]] {
    return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * bytes)) - 1;
  }
  const uint32_t dword = bus_.read32(address_, uint16_t(offset & ~3u));
  const uint32_t shift = uint32_t(offset & 3u) * 8;
  return bytes == 4 ? dword : (dword >> shift) & ((1u << (8 * bytes)) - 1u);
}

void IntelDisplaySklPciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if ((bytes != 1 && bytes != 2 && bytes != 4) || offset + bytes > length() || (offset & (bytes - 1u))) [[unlikely]] return;
  const uint16_t aligned = uint16_t(offset & ~3u);
  if (bytes == 4) {
    bus_.write32(address_, aligned, uint32_t(value));
    return;
  }
  const uint32_t shift = uint32_t(offset & 3u) * 8;
  const uint32_t mask = ((1u << (8 * bytes)) - 1u) << shift;
  const uint32_t old = bus_.read32(address_, aligned);
  bus_.write32(address_, aligned, (old & ~mask) | ((uint32_t(value) << shift) & mask));
}

// ---------------------------------------------------------------- OpRegion

const char* opregion_status_name(OpRegionStatus status) {
  switch (status) {
    case OpRegionStatus::Ok: return "ok";
    case OpRegionStatus::NoOpRegion: return "no OpRegion";
    case OpRegionStatus::BadSignature: return "bad OpRegion signature";
    case OpRegionStatus::NoMailbox: return "mailbox not present";
    case OpRegionStatus::NotSupported: return "not supported by the firmware";
    case OpRegionStatus::Busy: return "SWSCI busy";
    case OpRegionStatus::TimedOut: return "SWSCI timed out";
    case OpRegionStatus::Failed: return "SWSCI call failed";
    case OpRegionStatus::BadArgument: return "bad argument";
    case OpRegionStatus::OutOfMemory: return "out of memory";
    case OpRegionStatus::NoPciConfig: return "no PCI config space";
  }
  return "?";
}

OpRegionStatus IntelDisplaySklOpRegion::parse() {
  valid_ = false;
  discovered_ = false;
  gbda_mask_ = sbcb_mask_ = 0;
  if (r_.length() < kBytes) [[unlikely]] return OpRegionStatus::NoOpRegion;
  for (uint32_t i = 0; i < sizeof(kSignature); ++i) {
    if (r_.read8(kHeader + i) != uint8_t(kSignature[i])) [[unlikely]] return OpRegionStatus::BadSignature;
  }
  const uint32_t version = r_.read32(kHeader + 0x14);
  major_ = uint8_t(version >> 24);
  minor_ = uint8_t(version >> 16);
  mboxes_ = r_.read32(kHeader + 0x58);
  valid_ = true;
  return OpRegionStatus::Ok;
}

bool IntelDisplaySklOpRegion::headless() const {
  return valid_ && at_least(2, 3) && (r_.read32(kHeader + 0x60) & kPconHeadless) != 0;
}

OpRegionVbtLocation IntelDisplaySklOpRegion::vbt_location() const {
  OpRegionVbtLocation location;
  if (!valid_) [[unlikely]] return location;
  if (at_least(2, 0) && has_asle()) {
    const uint64_t rvda = read_bytes(r_, kRvda, 8);
    const uint32_t rvds = uint32_t(read_bytes(r_, kRvds, 4));
    if (rvda != 0 && rvds != 0) {
      if (major_ == 2 && minor_ == 0) {
        location.kind = OpRegionVbtLocation::Kind::RawPhysical;
        location.address = rvda;
        location.size = rvds;
        return location;
      }
      // 2.1+: relative to the OpRegion, and beyond it. One inside the OpRegion is not a raw VBT: mailbox 4 is used.
      if (rvda >= kBytes) {
        location.kind = OpRegionVbtLocation::Kind::RawRelative;
        location.address = rvda;
        location.size = rvds;
        return location;
      }
    }
  }
  location.kind = OpRegionVbtLocation::Kind::Mailbox4;
  location.address = kMailbox4;
  location.size = (has_asle_ext() ? kMailbox5 : kBytes) - kMailbox4;
  return location;
}

bool IntelDisplaySklOpRegion::copy(driver::IRegisterSpace& space, uint64_t offset, uint32_t size, ByteBuffer& out) {
  out.clear();
  if (offset > space.length() || size > space.length() - offset) [[unlikely]] return false;
  if (!out.reserve_more(size)) [[unlikely]] return false;
  uint32_t i = 0;
  if ((offset & 3u) == 0) {
    for (; size - i >= 4; i += 4) {
      if (!out.put32(space.read32(offset + i))) [[unlikely]] return false;
    }
  }
  for (; i < size; ++i) {
    if (!out.put8(space.read8(offset + i))) [[unlikely]] return false;
  }
  return true;
}

OpRegionStatus IntelDisplaySklOpRegion::acpi_setup() {
  if (!has_acpi()) [[unlikely]] return OpRegionStatus::NoMailbox;
  r_.write32(kChpd, 1);
  return OpRegionStatus::Ok;
}

OpRegionStatus IntelDisplaySklOpRegion::acpi_ready(ArrayView<const uint32_t> ids) {
  if (!has_acpi()) [[unlikely]] return OpRegionStatus::NoMailbox;
  const uint64_t count = ids.size() < kDidlEntries + kDid2Entries ? ids.size() : kDidlEntries + kDid2Entries;
  for (uint64_t i = 0; i < count; ++i) {
    const uint32_t slot = i < kDidlEntries ? kDidl + 4 * uint32_t(i) : kDid2 + 4 * uint32_t(i - kDidlEntries);
    r_.write32(slot, ids[i]);
  }
  if (count < kDidlEntries) r_.write32(kDidl + 4 * uint32_t(count), 0);
  else if (count < kDidlEntries + kDid2Entries) r_.write32(kDid2 + 4 * uint32_t(count - kDidlEntries), 0);
  const uint64_t active = count < kCadlEntries ? count : kCadlEntries;
  for (uint64_t i = 0; i < active; ++i) r_.write32(kCadl + 4 * uint32_t(i), ids[i]);
  if (active < kCadlEntries) r_.write32(kCadl + 4 * uint32_t(active), 0);
  r_.write32(kCsts, 0);
  r_.write32(kDrdy, 1);
  return ids.size() > count ? OpRegionStatus::BadArgument : OpRegionStatus::Ok;
}

OpRegionStatus IntelDisplaySklOpRegion::acpi_suspend() {
  if (!has_acpi()) [[unlikely]] return OpRegionStatus::NoMailbox;
  r_.write32(kDrdy, 0);
  return OpRegionStatus::Ok;
}

OpRegionStatus IntelDisplaySklOpRegion::asle_setup() {
  if (!has_asle()) [[unlikely]] return OpRegionStatus::NoMailbox;
  r_.write32(kArdy, 0);
  return OpRegionStatus::Ok;
}

OpRegionStatus IntelDisplaySklOpRegion::asle_ready() {
  if (!has_asle()) [[unlikely]] return OpRegionStatus::NoMailbox;
  r_.write32(kTche, kTcheBacklight);
  r_.write32(kArdy, 1);
  return OpRegionStatus::Ok;
}

OpRegionStatus IntelDisplaySklOpRegion::asle_suspend() { return asle_setup(); }

uint32_t IntelDisplaySklOpRegion::handle_asle(IAsleBacklight* backlight) {
  if (!has_asle()) [[unlikely]] return 0;
  const uint32_t requests = r_.read32(kAslc) & kAsleRequestMask;
  if (requests == 0) return 0;
  uint32_t failures = 0;
  // Bits 0 and 2-8 (ambient light, panel fitting, PWM frequency, rotation, button array, convertible, docking, ISCT): accepted.
  if (requests & kAsleBacklightRequest) {
    const uint32_t bclp = r_.read32(kBclp);
    const uint32_t level = bclp & ~kBclpValid;
    if (!(bclp & kBclpValid) || level > 255) [[unlikely]] {
      failures |= kAsleBacklightFailed;
    } else if (backlight) {
      if (!backlight->set_backlight(level, 255)) [[unlikely]] {
        failures |= kAsleBacklightFailed;
      } else {
        r_.write32(kCblv, ((level * 100 + 254) / 255) | kCblvValid);
      }
    }
    // (no backlight sink: the OS drives the backlight natively and the request is ignored)
  }
  r_.write32(kAslc, failures);
  return failures;
}

bool IntelDisplaySklOpRegion::panel_edid(ByteBuffer& out) const {
  out.clear();
  if (!has_asle_ext()) return false;
  const uint32_t blocks = r_.read32(kPhed) & 3u;
  if (blocks == 0 || blocks > 2) return false;   // bddc holds 256 bytes: at most two blocks
  if (!copy(r_, kBddc, blocks * 128, out)) [[unlikely]] return false;
  return true;
}

bool IntelDisplaySklOpRegion::sub_allowed(uint32_t function) const {
  const uint32_t main = (function >> 1) & 0x7Fu, sub = (function >> 8) & 0xFFu;
  if ((main == swsci::kGbda && (sub == swsci::kGbdaSupportedCalls || sub == swsci::kGbdaRequestedCallbacks)) ||
      (main == swsci::kSbcb && sub == swsci::kSbcbSupportedCallbacks)) {
    return true;   // the discovery calls themselves
  }
  if (!discovered_ || sub >= 32) return false;
  if (main == swsci::kGbda) return (gbda_mask_ >> sub) & 1u;
  if (main == swsci::kSbcb) return (sbcb_mask_ >> sub) & 1u;
  return false;
}

OpRegionStatus IntelDisplaySklOpRegion::swsci_call(uint32_t function, uint32_t parm, uint32_t* result) {
  if (!has_swsci()) [[unlikely]] return OpRegionStatus::NoMailbox;
  if (!pci_) [[unlikely]] return OpRegionStatus::NoPciConfig;
  if (!sub_allowed(function)) [[unlikely]] return OpRegionStatus::NotSupported;
  kernel::ScopedMutex hold(swsci_mutex_);
  if (r_.read32(kScic) & 1u) [[unlikely]] return OpRegionStatus::Busy;
  uint32_t dslp = r_.read32(kDslp);
  dslp = dslp == 0 ? kSwsciDefaultMs : dslp > kSwsciMaxMs ? kSwsciMaxMs : dslp;
  r_.write32(kParm, parm);
  r_.write32(kScic, (function & ~1u) | 1u);
  // The rising edge of GSSCIE with SCISEL set raises the SMI/SCI.
  uint16_t swsci = pci_->read16(kPciSwsci);
  if (!(swsci & kSwsciSciSel) || (swsci & kSwsciGssciE)) {
    swsci = uint16_t((swsci | kSwsciSciSel) & ~kSwsciGssciE);
    pci_->write16(kPciSwsci, swsci);
  }
  pci_->write16(kPciSwsci, uint16_t(swsci | kSwsciGssciE));
  uint32_t scic = 0;
  if (!r_.poll32(kScic, 1u, 0, time_, uint64_t{dslp} * 1'000, 1'000, &scic)) [[unlikely]] return OpRegionStatus::TimedOut;
  if (((scic >> 5) & 7u) != kSwsciExitSuccess) [[unlikely]] return OpRegionStatus::Failed;
  if (result) *result = r_.read32(kParm);
  return OpRegionStatus::Ok;
}

OpRegionStatus IntelDisplaySklOpRegion::swsci_discover() {
  if (!has_swsci()) [[unlikely]] return OpRegionStatus::NoMailbox;
  if (!pci_) [[unlikely]] return OpRegionStatus::NoPciConfig;
  uint32_t gbda = 0, sbcb_requested = 0, sbcb_supported = 0, value = 0;
  bool have_requested = false, have_supported = false;
  if (swsci_call(swsci::function(swsci::kGbda, swsci::kGbdaSupportedCalls), 0, &value) == OpRegionStatus::Ok) gbda = (value << 1) | 1u;
  if (swsci_call(swsci::function(swsci::kGbda, swsci::kGbdaRequestedCallbacks), 0, &value) == OpRegionStatus::Ok) {
    sbcb_requested = value;
    have_requested = true;
  }
  if (swsci_call(swsci::function(swsci::kSbcb, swsci::kSbcbSupportedCallbacks), 0, &value) == OpRegionStatus::Ok) {
    sbcb_supported = ((value & ~0xFFFu) << 4) | ((value & 0x7FFu) << 1) | 1u;
    have_supported = true;
  }
  gbda_mask_ = gbda;
  // The callbacks the firmware asked for, else the ones it supports.
  sbcb_mask_ = have_requested ? sbcb_requested : have_supported ? sbcb_supported : 0;
  discovered_ = true;
  return OpRegionStatus::Ok;
}

OpRegionStatus IntelDisplaySklOpRegion::notify_adapter_power(uint32_t d_state) {
  if (d_state > 3) [[unlikely]] return OpRegionStatus::BadArgument;
  constexpr uint32_t kParm[4] = {0, 1, 2, 4};
  return swsci_call(swsci::function(swsci::kSbcb, swsci::kSbcbAdapterPowerState), kParm[d_state], nullptr);
}

bool IntelDisplaySklOpRegion::display_power_parm(uint8_t port, bool dsi, bool internal, bool enable, uint32_t* parm) {
  constexpr uint8_t kPortE = 4;
  const bool no_port_bit = dsi || port == kPortE;
  const uint32_t p = no_port_bit ? 0u : uint32_t(port) + 1u;
  if (p > 4) [[unlikely]] return false;
  const uint32_t type = internal ? 3u : 2u;
  *parm = (no_port_bit ? 0u : 1u << port) | (enable ? 0u : 4u << 8) | (type << (16 + 3 * p));
  return true;
}

OpRegionStatus IntelDisplaySklOpRegion::notify_display_power(uint8_t port, bool dsi, bool internal, bool enable) {
  uint32_t parm = 0;
  if (!display_power_parm(port, dsi, internal, enable, &parm)) [[unlikely]] return OpRegionStatus::BadArgument;
  return swsci_call(swsci::function(swsci::kSbcb, swsci::kSbcbDisplayPowerState), parm, nullptr);
}

OpRegionStatus IntelDisplaySklOpRegion::panel_details(uint8_t* panel_type) {
  uint32_t value = 0;
  const OpRegionStatus status = swsci_call(swsci::function(swsci::kGbda, swsci::kGbdaPanelDetails), 0, &value);
  if (status != OpRegionStatus::Ok) [[unlikely]] return status;
  const uint32_t code = (value >> 8) & 0xFFu;
  if (code == 0) return OpRegionStatus::NotSupported;   // not given
  if (code > 0x10) [[unlikely]] return OpRegionStatus::BadArgument;
  *panel_type = uint8_t(code - 1);
  return OpRegionStatus::Ok;
}

// ---------------------------------------------------------------- ROM sources and the search order

bool vbt_from_spi_flash(driver::IRegisterSpace& gpu, ByteBuffer& out) {
  out.clear();
  if (gpu.length() < uint64_t{kOromOffset} + 4) [[unlikely]] return false;
  const uint32_t region = gpu.read32(kSpiStaticRegions) & 0xFFu;
  gpu.write32(kPrimarySpiRegionId, region);
  const uint32_t start = gpu.read32(kOromOffset) & kOromOffsetMask;
  return scan_rom(kSpiRegionBytes, [&](uint64_t at) {
    gpu.write32(kPrimarySpiAddress, start + uint32_t(at));
    return gpu.read32(kPrimarySpiTrigger);
  }, out);
}

bool vbt_from_option_rom(driver::IRegisterSpace& rom, ByteBuffer& out) {
  return scan_rom(rom.length(), [&](uint64_t at) { return rom.read32(at); }, out);
}

const char* vbt_source_name(VbtSource source) {
  switch (source) {
    case VbtSource::None: return "none";
    case VbtSource::Override: return "override";
    case VbtSource::OpRegionRaw: return "OpRegion raw VBT";
    case VbtSource::OpRegionMailbox4: return "OpRegion mailbox 4";
    case VbtSource::SpiFlash: return "SPI flash";
    case VbtSource::OptionRom: return "option ROM";
    case VbtSource::OutOfMemory: return "out of memory";
  }
  return "?";
}

VbtSource find_vbt(const VbtSources& s, allocators::IAllocator& allocator, IntelDisplaySklVbt& vbt) {
  bool out_of_memory = false;
  auto accept = [&](ConstByteView bytes) {
    const VbtError error = vbt.take(bytes);
    out_of_memory |= error == VbtError::OutOfMemory;
    return error == VbtError::None;
  };
  if (!s.override_file.empty() && accept(s.override_file)) return VbtSource::Override;
  ByteBuffer copy(allocator);
  if (s.opregion && s.opregion->valid() && s.opregion_space) {
    const OpRegionVbtLocation location = s.opregion->vbt_location();
    using Kind = OpRegionVbtLocation::Kind;
    bool copied = false;
    if (location.kind == Kind::RawRelative) copied = IntelDisplaySklOpRegion::copy(*s.opregion_space, location.address, location.size, copy);
    else if (location.kind == Kind::RawPhysical && s.raw_physical) copied = IntelDisplaySklOpRegion::copy(*s.raw_physical, 0, location.size, copy);
    if (copied && accept(copy.view())) return VbtSource::OpRegionRaw;
    // Mailbox 4 (also when a raw VBT was named but could not be read or validated).
    const uint32_t mailbox4_size = (s.opregion->has_asle_ext() ? IntelDisplaySklOpRegion::kMailbox5 : IntelDisplaySklOpRegion::kBytes) -
                                   IntelDisplaySklOpRegion::kMailbox4;
    if (IntelDisplaySklOpRegion::copy(*s.opregion_space, IntelDisplaySklOpRegion::kMailbox4, mailbox4_size, copy) && accept(copy.view())) {
      return VbtSource::OpRegionMailbox4;
    }
  }
  if (s.discrete && s.gpu && vbt_from_spi_flash(*s.gpu, copy) && accept(copy.view())) return VbtSource::SpiFlash;
  if (s.option_rom && vbt_from_option_rom(*s.option_rom, copy) && accept(copy.view())) return VbtSource::OptionRom;
  return out_of_memory ? VbtSource::OutOfMemory : VbtSource::None;
}

}  // namespace hardware::intel_display_skl
