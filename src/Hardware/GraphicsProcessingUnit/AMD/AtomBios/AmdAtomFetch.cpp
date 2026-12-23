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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"

namespace hardware::amd_atom {

namespace {

namespace vfct = fw::uefi_acpi_vfct;
namespace vfct_image = fw::vfct_image_header;

constexpr uint32_t kAcpiLengthOffset = 4;   // amd_acpi_description_header.tableLength
constexpr char kAtiSignature[] = " 761295520";
constexpr uint32_t kAtiSignatureLength = 10;

// Little-endian reads of untrusted bytes; false outside the view.
bool le16(ConstByteView bytes, uint64_t at, uint16_t* out) {
  ConstByteView part;
  if (!bytes.try_subview(at, 2, &part)) [[unlikely]] return false;
  *out = static_cast<uint16_t>(part[0] | (part[1] << 8));
  return true;
}
bool le32(ConstByteView bytes, uint64_t at, uint32_t* out) {
  ConstByteView part;
  if (!bytes.try_subview(at, 4, &part)) [[unlikely]] return false;
  *out = uint32_t{part[0]} | (uint32_t{part[1]} << 8) | (uint32_t{part[2]} << 16) | (uint32_t{part[3]} << 24);
  return true;
}
void put_le32(ByteView bytes, uint64_t at, uint32_t value) {
  ByteView part = bytes.subview(at, 4);
  part[0] = static_cast<uint8_t>(value);
  part[1] = static_cast<uint8_t>(value >> 8);
  part[2] = static_cast<uint8_t>(value >> 16);
  part[3] = static_cast<uint8_t>(value >> 24);
}

// A 32-bit register at a byte offset lies inside the space.
bool fits(const driver::IRegisterSpace& mmio, uint64_t byte_offset) {
  const uint64_t length = mmio.length();
  return length >= 4 && byte_offset <= length - 4;
}
// The same for a dword index (the overflow of index x 4 cannot happen in 64 bits).
bool fits_dword(const driver::IRegisterSpace& mmio, uint32_t index) { return fits(mmio, uint64_t{index} * 4); }

// ------------------------------------------------------------------------------------------------------------------------------------
// The save / change / restore engine of 7.1.3. Each step names one register and the bits it clears and sets; all registers are read first,
// then written as (saved & ~clear) | set, and restore() writes every saved value back in the order they were changed.

enum class Space : uint8_t { Mmio, Smc };

struct Step {
  Space space;
  uint32_t address;   // Mmio: byte offset; Smc: SMC indirect address
  uint32_t clear;
  uint32_t set;
};

class RegisterPlan {
 public:
  static constexpr uint32_t kMaxSteps = 16;

  // `smc_index`/`smc_data` are byte offsets of the SMC indirect pair (used only by Smc steps).
  RegisterPlan(driver::IRegisterSpace& mmio, uint32_t smc_index, uint32_t smc_data) : mmio_(mmio), smc_index_(smc_index), smc_data_(smc_data) {}

  void add(Space space, uint32_t address, uint32_t clear, uint32_t set) {
    if (count_ >= kMaxSteps) [[unlikely]] {
      overflow_ = true;
      return;
    }
    steps_[count_++] = Step{space, address, clear, set};
  }

  // Every register of the plan can be reached. Checked before anything is touched.
  bool reachable() const {
    if (overflow_) [[unlikely]] return false;
    for (uint32_t i = 0; i < count_; ++i) {
      const Step& s = steps_[i];
      const bool ok = s.space == Space::Mmio ? fits(mmio_, s.address) : fits(mmio_, smc_index_) && fits(mmio_, smc_data_);
      if (!ok) [[unlikely]] return false;
    }
    return true;
  }

  void save() {
    for (uint32_t i = 0; i < count_; ++i) saved_[i] = read(steps_[i]);
  }
  // Writes the changes of steps [first, last); change() writes them all.
  void change(uint32_t first, uint32_t last) {
    for (uint32_t i = first; i < last && i < count_; ++i) write(steps_[i], (saved_[i] & ~steps_[i].clear) | steps_[i].set);
  }
  void change() { change(0, count_); }
  uint32_t count() const { return count_; }
  void restore() {
    for (uint32_t i = 0; i < count_; ++i) write(steps_[i], saved_[i]);
  }

 private:
  uint32_t read(const Step& s) {
    if (s.space == Space::Mmio) return mmio_.read32(s.address);
    driver::IndexedRegisters smc(mmio_, smc_index_, smc_data_);
    return smc.read(s.address);
  }
  void write(const Step& s, uint32_t value) {
    if (s.space == Space::Mmio) {
      mmio_.write32(s.address, value);
      return;
    }
    driver::IndexedRegisters smc(mmio_, smc_index_, smc_data_);
    smc.write(s.address, value);
  }

  driver::IRegisterSpace& mmio_;
  uint32_t smc_index_, smc_data_;
  Step steps_[kMaxSteps] = {};
  uint32_t saved_[kMaxSteps] = {};
  uint32_t count_ = 0;
  bool overflow_ = false;
};

// Register places (AtomBios.md 5.2 and 7.1.3).
constexpr uint32_t dword(uint32_t index) { return index * 4; }

// amdgpu SI/CIK/VI, dword indices.
constexpr uint32_t kBusCntl = 0x1508, kBiosRomDis = 1u << 1;
constexpr uint32_t kD1VgaControl = 0xCC, kD2VgaControl = 0xCE, kVgaModeAndTiming = (1u << 0) | (1u << 8);
constexpr uint32_t kVgaRenderControl = 0xC0, kVstatusCntl = 3u << 16;
constexpr uint32_t kSiRomCntl = 0x580, kSckOverwrite = 1u << 1;
constexpr uint32_t kSmcRomCntl = 0xC0600000, kSmcRomIndex = 0xC0600010, kSmcRomData = 0xC0600014;
constexpr uint32_t kCikSmcIndex = 0x80, kCikSmcData = 0x81, kViSmcIndex = 0x1AC, kViSmcData = 0x1AD;
constexpr uint32_t kSiRomIndex = 0x2A, kSiRomData = 0x2B;

// radeon, byte offsets.
constexpr uint32_t kAvivoD1VgaControl = 0x330, kAvivoD2VgaControl = 0x338, kAvivoVgaRenderControl = 0x300;
constexpr uint32_t kViphControl = 0xC40, kViphEn = 1u << 21;
constexpr uint32_t kR600BusCntl = 0x5420;
constexpr uint32_t kR600RomCntl = 0x1600, kSckPrescaleCrystalMask = 0xFu << 28, kSckPrescaleCrystal1 = 1u << 28;
constexpr uint32_t kCgSpllFuncCntl = 0x600, kSpllBypassEn = 1u << 3;
constexpr uint32_t kCgSpllStatus = 0x60C, kSpllChgStatus = 1u << 1;
constexpr uint32_t kR600GeneralPwrmgt = 0x618, kOpenDrainPads = 1u << 11;
constexpr uint32_t kR600LowerGpioEnable = 0x710, kGpioBit10 = 0x400;
constexpr uint32_t kR600VidLowerGpioCntl[4] = {0x718, 0x71C, 0x720, 0x724};   // CTXSW, HIGH, MEDIUM, LOW
constexpr uint32_t kSepromCntl1 = 0x1C0, kSckPrescaleMask = 0xFFu << 24, kSckPrescale0C = 0x0Cu << 24;
constexpr uint32_t kGpiopadA = 0x19C, kGpiopadEn = 0x1A0, kGpiopadMask = 0x198;
constexpr uint32_t kRv370BusCntl = 0x4C, kRv370BiosDisRom = 1u << 2;
constexpr uint32_t kRadeonBusCntl = 0x30, kRadeonBiosDisRom = 1u << 12;
constexpr uint32_t kCrtcGenCntl = 0x50, kCrtcEn = 1u << 25, kCrtcDispReqEnB = 1u << 26, kCrtcExtDispEn = 1u << 24;
constexpr uint32_t kCrtc2GenCntl = 0x3F8;
constexpr uint32_t kCrtcExtCntl = 0x54, kCrtcCrtOn = 1u << 15, kCrtcSyncTristat = 1u << 11, kCrtcDisplayDis = 1u << 10;
constexpr uint32_t kFp2GenCntl = 0x288, kFp2On = 1u << 2;
constexpr uint16_t kDeviceQy = 0x5159;

void add_avivo_vga(RegisterPlan& plan) {
  plan.add(Space::Mmio, kAvivoD1VgaControl, kVgaModeAndTiming, 0);
  plan.add(Space::Mmio, kAvivoD2VgaControl, kVgaModeAndTiming, 0);
  plan.add(Space::Mmio, kAvivoVgaRenderControl, kVstatusCntl, 0);
}
void add_vip_off(RegisterPlan& plan) { plan.add(Space::Mmio, kViphControl, kViphEn, 0); }

bool starts_with_rom_signature(ConstByteView bytes) {
  uint8_t a = 0, b = 0;
  return bytes.try_get(0, &a) && bytes.try_get(1, &b) && a == 0x55 && b == 0xAA;
}

// The SMUIO versions of 5.2 and the dword offsets of their ROM_INDEX / ROM_DATA in segment 0 (index 0 means no port).
struct SmuioPort {
  AtomIpVersion version;
  uint16_t index;
  uint16_t data;
};
constexpr SmuioPort kSmuioPorts[] = {
    {{9, 0, 0}, 0x28, 0x29},    {{9, 0, 1}, 0x28, 0x29},    {{10, 0, 0}, 0x28, 0x29},   {{10, 0, 1}, 0x28, 0x29},  {{10, 0, 2}, 0x28, 0x29},
    {{11, 0, 0}, 0xE4, 0xE5},   {{11, 0, 2}, 0xE4, 0xE5},   {{11, 0, 3}, 0xE4, 0xE5},   {{11, 0, 4}, 0xE4, 0xE5},  {{11, 0, 7}, 0xE4, 0xE5},
    {{11, 0, 8}, 0xE4, 0xE5},   {{11, 0, 6}, 0xE5, 0xE6},   {{11, 0, 10}, 0xE5, 0xE6},  {{11, 0, 11}, 0xE5, 0xE6}, {{11, 5, 0}, 0xE5, 0xE6},
    {{11, 5, 2}, 0xE5, 0xE6},   {{13, 0, 1}, 0xE5, 0xE6},   {{13, 0, 2}, 0xE5, 0xE6},   {{13, 0, 9}, 0xE5, 0xE6},  {{13, 0, 10}, 0xE5, 0xE6},
    {{13, 0, 6}, 0xE4, 0xE5},   {{13, 0, 8}, 0xE4, 0xE5},   {{14, 0, 0}, 0xE4, 0xE5},   {{14, 0, 1}, 0xE4, 0xE5},  {{14, 0, 2}, 0xE4, 0xE5},
    {{15, 0, 8}, 0xE4, 0xE5},
};
// The NBIO/NBIF versions whose REGS_ROM_OFFSET_CTRL Linux reads (5.2).
constexpr AtomIpVersion kNbioWithRomOffset[] = {{4, 3, 0}, {4, 3, 1}, {6, 3, 1}, {7, 11, 4}, {6, 3, 2}, {7, 10, 0}};
constexpr uint32_t kRomOffsetMask = 0x7F;
constexpr uint32_t kRomOffsetShift = 17;

// Points the port at `address` and reads `dwords` dwords into `dest` (little-endian). The registers were checked by the caller.
void read_port(driver::IRegisterSpace& mmio, const AtomRomPort& port, uint32_t address, ByteView dest) {
  const uint64_t dwords = dest.size() / 4;
  uint64_t data_offset = 0;
  switch (port.kind) {
    case AtomRomPortKind::Si:
      mmio.write32(dword(kSiRomIndex), address);
      data_offset = dword(kSiRomData);
      break;
    case AtomRomPortKind::Cik:
    case AtomRomPortKind::Vi: {
      const bool cik = port.kind == AtomRomPortKind::Cik;
      const uint32_t index = dword(cik ? kCikSmcIndex : kViSmcIndex);
      data_offset = dword(cik ? kCikSmcData : kViSmcData);
      mmio.write32(index, kSmcRomIndex);
      mmio.write32(data_offset, address);
      mmio.write32(index, kSmcRomData);
      break;
    }
    case AtomRomPortKind::Soc15:
      mmio.write32(dword(port.index_register), address);
      data_offset = dword(port.data_register);
      break;
  }
  // The data register auto-increments; no delay or status poll between reads (7.1.2 step 4).
  for (uint64_t i = 0; i < dwords; ++i) put_le32(dest, i * 4, mmio.read32(data_offset));
}

bool port_reachable(const driver::IRegisterSpace& mmio, const AtomRomPort& port) {
  switch (port.kind) {
    case AtomRomPortKind::Si: return fits_dword(mmio, kSiRomIndex) && fits_dword(mmio, kSiRomData);
    case AtomRomPortKind::Cik: return fits_dword(mmio, kCikSmcIndex) && fits_dword(mmio, kCikSmcData);
    case AtomRomPortKind::Vi: return fits_dword(mmio, kViSmcIndex) && fits_dword(mmio, kViSmcData);
    case AtomRomPortKind::Soc15: return fits_dword(mmio, port.index_register) && fits_dword(mmio, port.data_register);
  }
  return false;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------
// Order and acceptance

AtomFetchOrder fetch_order(AtomFetchPolicy policy, const AtomFetchFacts& facts) {
  AtomFetchOrder order;
  auto add = [&order](AtomSource source) {
    if (order.count < kMaxFetchSources) order.sources[order.count++] = source;
  };
  switch (policy) {
    case AtomFetchPolicy::AmdgpuApu:
      add(AtomSource::Vfct);
      add(AtomSource::VramBar);
      add(AtomSource::RomBar);
      add(AtomSource::PlatformRom);
      break;
    case AtomFetchPolicy::AmdgpuDiscrete:
      if (!facts.removable) add(AtomSource::Atrm);
      add(AtomSource::Vfct);
      add(AtomSource::Spm);
      if (facts.posted && facts.bar0_present) add(AtomSource::VramBar);
      if (facts.rom_shadow_or_boot_vga) {
        add(AtomSource::RomBar);
        add(AtomSource::PlatformRom);
      } else {
        add(AtomSource::PlatformRom);
        add(AtomSource::RomBar);
      }
      add(AtomSource::RomPort);
      add(AtomSource::DisabledRom);
      break;
    case AtomFetchPolicy::Radeon:
      if (!facts.igp) add(AtomSource::Atrm);
      add(AtomSource::Vfct);
      if (facts.igp || facts.posted) add(AtomSource::VramBar);
      add(AtomSource::RomBar);
      add(AtomSource::DisabledRom);
      add(AtomSource::PlatformRom);
      break;
  }
  return order;
}

AtomFetchResult fetch_image(AtomFetchPolicy policy, const AtomFetchOrder& order, IAtomImageSources& sources, ByteBuffer& out) {
  AtomFetchResult result;
  const uint32_t count = order.count < kMaxFetchSources ? order.count : kMaxFetchSources;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomSource source = order.sources[i];
    out.clear();
    ++result.tried;
    if (!sources.read(source, out)) continue;   // (an absent source is ordinary: most machines have only one or two)
    if (policy == AtomFetchPolicy::Radeon) {
      if (out.size() == 0 || !starts_with_rom_signature(out.view())) {
        ++result.rejected;
        continue;
      }
      // radeon checks the rest of 7.2 once, on the image it chose, and tries nothing else when that fails.
      const AtomError error = AmdAtomImage::validate(out.view());
      result.source = source;
      if (error != AtomError::None) [[unlikely]] {
        out.clear();
        result.error = error;
        return result;
      }
      result.error = AtomError::None;
      return result;
    }
    if (AmdAtomImage::validate(out.view()) != AtomError::None) {
      ++result.rejected;
      continue;
    }
    result.source = source;
    result.error = AtomError::None;
    return result;
  }
  out.clear();
  result.error = AtomError::NoImage;
  return result;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// VFCT

AtomError find_vfct_image(ConstByteView table, const AtomPciIdentity& gpu, AtomVfctImage* found) {
  uint32_t declared = 0;
  if (!le32(table, kAcpiLengthOffset, &declared)) [[unlikely]] return AtomError::TableMalformed;
  const uint64_t length = declared < table.size() ? declared : table.size();
  if (length < kVfctMinBytes) [[unlikely]] return AtomError::TableMalformed;
  uint32_t first = 0;
  if (!le32(table, vfct::vbiosimageoffset.offset, &first)) [[unlikely]] return AtomError::TableMalformed;

  uint64_t offset = first;
  while (offset < length) {
    if (vfct_image::kSize > length - offset) [[unlikely]] return AtomError::TableMalformed;
    const ConstByteView header = table.subview(offset, vfct_image::kSize);
    AtomVfctImage image;
    uint32_t image_length = 0;
    (void)le32(header, vfct_image::pcibus.offset, &image.bus);   // (inside the 28 bytes just taken)
    (void)le32(header, vfct_image::pcidevice.offset, &image.device);
    (void)le32(header, vfct_image::pcifunction.offset, &image.function);
    (void)le16(header, vfct_image::vendorid.offset, &image.vendor_id);
    (void)le16(header, vfct_image::deviceid.offset, &image.device_id);
    (void)le16(header, vfct_image::ssvid.offset, &image.subsystem_vendor);
    (void)le16(header, vfct_image::ssid.offset, &image.subsystem_id);
    (void)le32(header, vfct_image::revision.offset, &image.revision);
    (void)le32(header, vfct_image::imagelength.offset, &image_length);
    const uint64_t body = offset + vfct_image::kSize;
    if (image_length > length - body) [[unlikely]] return AtomError::TableMalformed;
    const bool match = image.vendor_id == gpu.vendor_id && image.device_id == gpu.device_id && image.bus == gpu.bus &&
                       image.device == gpu.device && image.function == gpu.function;
    if (match) {
      image.image = table.subview(body, image_length);
      *found = image;
      return AtomError::None;
    }
    offset = body + image_length;
  }
  return AtomError::NoImage;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// ATRM, VRAM copy

AtomAtrmRead read_atrm(IAtomAtrm& atrm, ByteBuffer& out) {
  AtomAtrmRead result;
  out.clear();
  for (uint32_t offset = 0; offset < kAtrmMaxBytes; offset += kAtrmPieceBytes) {
    const uint64_t before = out.size();
    if (!atrm.call_atrm(offset, kAtrmPieceBytes, out)) break;   // (the end of the method's data, or no method)
    uint64_t got = out.size() - before;
    if (got > kAtrmPieceBytes) [[unlikely]] {
      out.truncate(before + kAtrmPieceBytes);
      got = kAtrmPieceBytes;
    }
    if (got < kAtrmPieceBytes) break;
    ++result.full_pieces;
  }
  result.error = out.size() ? AtomError::None : AtomError::NoImage;
  return result;
}

AtomError copy_vram_image(ConstByteView region, ByteBuffer& out) {
  out.clear();
  if (region.empty()) [[unlikely]] return AtomError::NoImage;
  const uint64_t bytes = region.size() < kVramImageBytes ? region.size() : kVramImageBytes;
  if (!out.append(region.first(bytes))) [[unlikely]] return AtomError::OutOfMemory;
  return AtomError::None;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// ROM port

bool smuio_rom_port_offsets(AtomIpVersion smuio, uint32_t* index_offset, uint32_t* data_offset) {
  for (const SmuioPort& entry : kSmuioPorts) {
    if (entry.version.is(smuio.major, smuio.minor, smuio.revision)) {
      *index_offset = entry.index;
      *data_offset = entry.data;
      return true;
    }
  }
  return false;   // (13.0.3, 13.0.11, 15.0.0, 15.0.3, 15.0.5 and unknown versions have no port)
}

bool nbio_has_rom_offset(AtomIpVersion nbio) {
  for (const AtomIpVersion& v : kNbioWithRomOffset) {
    if (v.is(nbio.major, nbio.minor, nbio.revision)) return true;
  }
  return false;
}

uint32_t rom_start_from_offset_ctrl(AtomIpVersion nbio, uint32_t rom_offset_ctrl) {
  if (!nbio_has_rom_offset(nbio)) return 0;
  uint32_t field = rom_offset_ctrl & kRomOffsetMask;
  // NBIO 6.3.2 reads one less than where the image starts (5.2).
  if (nbio.is(6, 3, 2)) field += 1;
  return field << kRomOffsetShift;
}

AtomError rom_port_soc15(driver::IRegisterSpace& mmio, bool apu, AtomIpVersion smuio, uint32_t smuio_segment0, AtomIpVersion nbio,
                         uint32_t nbio_segment5, AtomRomPort* port) {
  if (apu) [[unlikely]] return AtomError::BadArgument;   // APUs carry the VBIOS in the system BIOS: no SMUIO port (5.2)
  uint32_t index = 0, data = 0;
  if (!smuio_rom_port_offsets(smuio, &index, &data)) [[unlikely]] return AtomError::BadArgument;
  uint32_t index_register = 0, data_register = 0;
  if (__builtin_add_overflow(smuio_segment0, index, &index_register) || __builtin_add_overflow(smuio_segment0, data, &data_register)) [[unlikely]] {
    return AtomError::BadArgument;
  }
  if (!fits_dword(mmio, index_register) || !fits_dword(mmio, data_register)) [[unlikely]] return AtomError::BadArgument;
  uint32_t start = 0;
  if (nbio_has_rom_offset(nbio)) {
    uint32_t ctrl_register = 0;
    if (__builtin_add_overflow(nbio_segment5, kRomOffsetCtrl, &ctrl_register) || !fits_dword(mmio, ctrl_register)) [[unlikely]] {
      return AtomError::BadArgument;
    }
    start = rom_start_from_offset_ctrl(nbio, mmio.read32(dword(ctrl_register)));
  }
  *port = AtomRomPort{AtomRomPortKind::Soc15, index_register, data_register, start};
  return AtomError::None;
}

AtomError read_rom_port(driver::IRegisterSpace& mmio, const AtomRomPort& port, ByteBuffer& out) {
  out.clear();
  if (!port_reachable(mmio, port)) [[unlikely]] return AtomError::BadArgument;
  const uint32_t start = port.kind == AtomRomPortKind::Soc15 ? port.start_address : 0;

  uint8_t header[kRomPortHeaderBytes] = {};
  const ByteView header_view(header, sizeof(header));
  read_port(mmio, port, start, header_view);
  if (header[0] != 0x55 || header[1] != 0xAA) [[unlikely]] return AtomError::NoRomSignature;
  for (uint32_t i = 0; i < kAtiSignatureLength; ++i) {
    if (header[AmdAtomImage::kAtiSignatureOffset + i] != static_cast<uint8_t>(kAtiSignature[i])) [[unlikely]] return AtomError::NoAtiSignature;
  }
  // Byte 2 x 512 is already a multiple of 4; the rounding of 7.1.2 step 3 is kept for the rule's sake.
  const uint32_t length = (uint32_t{header[2]} * 512 + 3) & ~3u;
  if (length == 0) [[unlikely]] return AtomError::TooShort;
  if (!out.append_unwritten(length)) [[unlikely]] return AtomError::OutOfMemory;
  read_port(mmio, port, start, out.writable_view());
  const AtomError error = AmdAtomImage::validate(out.view());
  if (error != AtomError::None) [[unlikely]] {
    out.clear();
    return error;
  }
  return AtomError::None;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Disabled ROM

AtomError read_disabled_rom_amdgpu(driver::IRegisterSpace& mmio, AtomAmdgpuRomFamily family, bool has_display, IAtomRomBar& rom, ByteBuffer& out) {
  out.clear();
  const bool vi = family == AtomAmdgpuRomFamily::Vi;
  RegisterPlan plan(mmio, dword(vi ? kViSmcIndex : kCikSmcIndex), dword(vi ? kViSmcData : kCikSmcData));
  plan.add(Space::Mmio, dword(kBusCntl), kBiosRomDis, 0);
  if (has_display) {
    plan.add(Space::Mmio, dword(kD1VgaControl), kVgaModeAndTiming, 0);
    plan.add(Space::Mmio, dword(kD2VgaControl), kVgaModeAndTiming, 0);
    plan.add(Space::Mmio, dword(kVgaRenderControl), kVstatusCntl, 0);
  }
  if (family == AtomAmdgpuRomFamily::Si) plan.add(Space::Mmio, dword(kSiRomCntl), 0, kSckOverwrite);
  else plan.add(Space::Smc, kSmcRomCntl, 0, kSckOverwrite);
  if (!plan.reachable()) [[unlikely]] return AtomError::BadArgument;

  plan.save();
  plan.change();
  const bool copied = rom.copy_rom_bar(out);
  plan.restore();
  if (!copied) [[unlikely]] {
    out.clear();
    return AtomError::NoImage;
  }
  const AtomError error = AmdAtomImage::validate(out.view());
  if (error != AtomError::None) [[unlikely]] {
    out.clear();
    return error;
  }
  return AtomError::None;
}

AtomError read_disabled_rom_radeon(driver::IRegisterSpace& mmio, const AtomRadeonRomFacts& facts, IAtomRomBar& rom, driver::ITimeSource& time,
                                   ByteBuffer& out) {
  out.clear();
  RegisterPlan plan(mmio, 0, 0);   // (radeon's sequences have no SMC steps)
  bool rv730 = false;
  switch (facts.family) {
    case AtomRadeonRomFamily::Igp:
      return AtomError::BadArgument;   // the IGP step is the VRAM copy, which the caller reads as that source
    case AtomRadeonRomFamily::Barts:
      plan.add(Space::Mmio, kR600BusCntl, kBiosRomDis, 0);
      if (facts.has_display) add_avivo_vga(plan);
      plan.add(Space::Mmio, kR600RomCntl, 0, kSckOverwrite);
      break;
    case AtomRadeonRomFamily::R700:
      add_vip_off(plan);
      plan.add(Space::Mmio, kR600BusCntl, kBiosRomDis, 0);
      add_avivo_vga(plan);
      // RV730 clears SCK_OVERWRITE after switching the SPLL to bypass; the SPLL register is handled outside the plan for its two polls.
      rv730 = facts.rv730;
      plan.add(Space::Mmio, kR600RomCntl, rv730 ? kSckOverwrite : 0, rv730 ? 0 : kSckOverwrite);
      break;
    case AtomRadeonRomFamily::R600:
      add_vip_off(plan);
      plan.add(Space::Mmio, kR600BusCntl, kBiosRomDis, 0);
      add_avivo_vga(plan);
      plan.add(Space::Mmio, kR600RomCntl, kSckPrescaleCrystalMask, kSckPrescaleCrystal1 | kSckOverwrite);
      plan.add(Space::Mmio, kR600GeneralPwrmgt, kOpenDrainPads, 0);
      for (uint32_t reg : kR600VidLowerGpioCntl) plan.add(Space::Mmio, reg, kGpioBit10, 0);
      plan.add(Space::Mmio, kR600LowerGpioEnable, 0, kGpioBit10);
      break;
    case AtomRadeonRomFamily::Avivo:
      plan.add(Space::Mmio, kSepromCntl1, kSckPrescaleMask, kSckPrescale0C);
      plan.add(Space::Mmio, kGpiopadA, 0xFFFFFFFFu, 0);
      plan.add(Space::Mmio, kGpiopadEn, 0xFFFFFFFFu, 0);
      plan.add(Space::Mmio, kGpiopadMask, 0xFFFFFFFFu, 0);
      add_vip_off(plan);
      plan.add(Space::Mmio, kRv370BusCntl, kRv370BiosDisRom, 0);
      add_avivo_vga(plan);
      break;
    case AtomRadeonRomFamily::Legacy:
      plan.add(Space::Mmio, kSepromCntl1, kSckPrescaleMask, kSckPrescale0C);
      add_vip_off(plan);
      if (facts.pcie) plan.add(Space::Mmio, kRv370BusCntl, kRv370BiosDisRom, 0);
      else plan.add(Space::Mmio, kRadeonBusCntl, kRadeonBiosDisRom, 0);
      plan.add(Space::Mmio, kCrtcGenCntl, kCrtcEn, kCrtcDispReqEnB | kCrtcExtDispEn);
      if (facts.dual_crtc) plan.add(Space::Mmio, kCrtc2GenCntl, kCrtcEn, kCrtcDispReqEnB);
      plan.add(Space::Mmio, kCrtcExtCntl, kCrtcCrtOn, kCrtcSyncTristat | kCrtcDisplayDis);
      if (facts.device_id == kDeviceQy) plan.add(Space::Mmio, kFp2GenCntl, kFp2On, 0);
      break;
  }
  if (!plan.reachable()) [[unlikely]] return AtomError::BadArgument;
  if (rv730 && (!fits(mmio, kCgSpllFuncCntl) || !fits(mmio, kCgSpllStatus))) [[unlikely]] return AtomError::BadArgument;

  plan.save();
  const uint32_t spll_saved = rv730 ? mmio.read32(kCgSpllFuncCntl) : 0;
  AtomError error = AtomError::None;
  bool copied = false;
  if (rv730) {
    // RV730 (7.1.3): VIP, BUS_CNTL and the VGA bits first, then the SPLL to bypass and its status wait, and only then ROM_CNTL (the plan's
    // last step). Linux waits without a limit; this wait is bounded.
    plan.change(0, plan.count() - 1);
    mmio.write32(kCgSpllFuncCntl, spll_saved | kSpllBypassEn);
    if (!mmio.poll32(kCgSpllStatus, kSpllChgStatus, kSpllChgStatus, time, kSpllPollTimeoutUs, kSpllPollIntervalUs)) [[unlikely]] {
      error = AtomError::Timeout;
    } else {
      plan.change(plan.count() - 1, plan.count());
      copied = rom.copy_rom_bar(out);
    }
  } else {
    plan.change();
    copied = rom.copy_rom_bar(out);
  }
  if (rv730) {
    // Restore: CG_SPLL_FUNC_CNTL first, then wait for the change again, then the rest.
    mmio.write32(kCgSpllFuncCntl, spll_saved);
    if (!mmio.poll32(kCgSpllStatus, kSpllChgStatus, kSpllChgStatus, time, kSpllPollTimeoutUs, kSpllPollIntervalUs)) [[unlikely]] {
      if (error == AtomError::None) error = AtomError::Timeout;
    }
  }
  plan.restore();
  if (error != AtomError::None) [[unlikely]] {
    out.clear();
    return error;
  }
  if (!copied) [[unlikely]] {
    out.clear();
    return AtomError::NoImage;
  }
  if (!starts_with_rom_signature(out.view())) [[unlikely]] {
    out.clear();
    return AtomError::NoRomSignature;
  }
  return AtomError::None;
}

}  // namespace hardware::amd_atom
