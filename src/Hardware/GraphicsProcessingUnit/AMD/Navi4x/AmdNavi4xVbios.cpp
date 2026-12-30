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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kPspReady = 0x80000000u;

amd_atom::AtomIpVersion atom_version(IpVersion v) { return amd_atom::AtomIpVersion{v.major, v.minor, v.revision}; }
amd_fw::IpVersion fw_version(IpVersion v) { return amd_fw::IpVersion{v.major, v.minor, v.revision}; }

// A configuration access must lie inside one dword of the 4 KiB space.
bool config_access_ok(uint32_t offset, uint8_t bytes) {
  const bool width = bytes == 1 || bytes == 2 || bytes == 4;
  return width && offset < amd_core::pcicfg::kConfigBytes && (offset & 3u) + bytes <= 4u;
}

uint32_t width_mask(uint8_t bytes) { return bytes == 4 ? kAllOnes : (1u << (8u * bytes)) - 1u; }

// Copies `bytes` from the start of a register window into `out` (dword reads; a tail shorter than a dword byte by byte).
bool copy_window(driver::IRegisterSpace& window, uint64_t bytes, ByteBuffer& out) {
  out.clear();
  if (bytes > window.length()) bytes = window.length();
  if (bytes == 0) return false;
  if (!out.reserve_more(bytes)) [[unlikely]] return false;
  uint64_t at = 0;
  for (; bytes - at >= 4; at += 4) {
    if (!out.put32(window.read32(at))) [[unlikely]] return false;
  }
  for (; at < bytes; ++at) {
    if (!out.put8(window.read8(at))) [[unlikely]] return false;
  }
  return true;
}

// A source whose candidate passes 7.2 (fetch_image's check) but that the image parser cannot open (the ATI string, the master tables) is
// treated as absent here, so the next source is tried instead of the read ending on an image the unit cannot use.
class OpenableSources final : public amd_atom::IAtomImageSources {
 public:
  explicit OpenableSources(amd_atom::IAtomImageSources& inner) : inner_(inner) {}
  bool read(amd_atom::AtomSource source, ByteBuffer& out) override {
    if (!inner_.read(source, out)) return false;
    amd_atom::AmdAtomImage probe;
    if (probe.open(out.view()) != amd_atom::AtomError::None) [[unlikely]] {
      out.clear();
      ++unusable;
      return false;
    }
    return true;
  }
  uint32_t unusable = 0;

 private:
  amd_atom::IAtomImageSources& inner_;
};

}  // namespace

// --- AmdNavi4xWordSpace ------------------------------------------------------------------------------------------------------------------------

uint64_t AmdNavi4xWordSpace::read(uint64_t offset, uint8_t bytes) {
  if (offset >= kBytes || (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8)) [[unlikely]] return 0;
  const uint32_t word = static_cast<uint32_t>(offset / 4), shift = static_cast<uint32_t>(offset & 3u) * 8u;
  if (bytes == 8) {
    if ((offset & 3u) != 0 || word == UINT32_MAX) [[unlikely]] return 0;
    return uint64_t{mmio_.read_word(word)} | uint64_t{mmio_.read_word(word + 1)} << 32;
  }
  if ((offset & 3u) + bytes > 4u) [[unlikely]] return 0;   // an access across two dwords
  return (mmio_.read_word(word) >> shift) & width_mask(bytes);
}

void AmdNavi4xWordSpace::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (offset >= kBytes || (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8)) [[unlikely]] return;
  const uint32_t word = static_cast<uint32_t>(offset / 4), shift = static_cast<uint32_t>(offset & 3u) * 8u;
  if (bytes == 8) {
    if ((offset & 3u) != 0 || word == UINT32_MAX) [[unlikely]] return;
    mmio_.write_word(word, static_cast<uint32_t>(value));
    mmio_.write_word(word + 1, static_cast<uint32_t>(value >> 32));
    return;
  }
  if ((offset & 3u) + bytes > 4u) [[unlikely]] return;
  if (bytes == 4) {
    mmio_.write_word(word, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t mask = width_mask(bytes) << shift;
  mmio_.write_word(word, (mmio_.read_word(word) & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask));
}

// --- AmdNavi4xAtomHost ------------------------------------------------------------------------------------------------------------------------

bool AmdNavi4xAtomHost::read_pll(uint8_t, uint32_t* value) {
  *value = 0;
  return false;
}
bool AmdNavi4xAtomHost::write_pll(uint8_t, uint32_t) { return false; }
bool AmdNavi4xAtomHost::read_mc(uint8_t, uint32_t* value) {
  *value = 0;
  return false;
}
bool AmdNavi4xAtomHost::write_mc(uint8_t, uint32_t) { return false; }

bool AmdNavi4xAtomHost::read_config(uint32_t offset, uint8_t bytes, uint32_t* value) {
  *value = 0;
  if (!config_access_ok(offset, bytes)) [[unlikely]] return false;
  const uint32_t word = pci_.read32(function_, static_cast<uint16_t>(offset & ~3u));
  *value = (word >> (8u * (offset & 3u))) & width_mask(bytes);
  return true;
}

bool AmdNavi4xAtomHost::write_config(uint32_t offset, uint8_t bytes, uint32_t value) {
  if (!config_access_ok(offset, bytes)) [[unlikely]] return false;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~3u);
  const uint32_t shift = 8u * (offset & 3u), mask = width_mask(bytes) << shift;
  uint32_t word = bytes == 4 ? 0 : pci_.read32(function_, aligned);
  // The command register's upper half is the status register, whose bits clear when written with 1: a narrower write to the command
  // half must not write back the status bits it read.
  if (aligned == amd_core::pcicfg::kCommand && bytes != 4 && shift < 16) word &= 0xFFFFu;
  word = (word & ~mask) | ((value << shift) & mask);
  pci_.write32(function_, aligned, word);
  return true;
}

// --- AmdNavi4xVbiosSources -----------------------------------------------------------------------------------------------------------------------

bool AmdNavi4xVbiosSources::read(amd_atom::AtomSource source, ByteBuffer& out) {
  switch (source) {
    case amd_atom::AtomSource::VramBar: return read_vram(out);
    case amd_atom::AtomSource::RomBar: return read_rom_bar(out);
    case amd_atom::AtomSource::RomPort: return read_rom_port(out);
    // ATRM, VFCT and the platform ROM need ACPI and the firmware's hand-over, which a driver unit is not given (header); SPM and the
    // disabled-ROM sequence do not exist for a SOC24 discrete card.
    case amd_atom::AtomSource::Atrm:
    case amd_atom::AtomSource::Vfct:
    case amd_atom::AtomSource::PlatformRom:
    case amd_atom::AtomSource::Spm:
    case amd_atom::AtomSource::DisabledRom: return false;
  }
  return false;
}

bool AmdNavi4xVbiosSources::read_vram(ByteBuffer& out) {
  if (in_.aperture == nullptr) [[unlikely]] return false;
  // A view of the mapped window: the copy is the first 256 KiB of BAR 0 (AtomBios.md 7.1.1), or all of a smaller window.
  return copy_window(*in_.aperture, amd_atom::kVramImageBytes, out);
}

bool AmdNavi4xVbiosSources::read_rom_port(ByteBuffer& out) {
  if (in_.mmio == nullptr) [[unlikely]] return false;
  const SegmentBases& bases = in_.mmio->bases();
  if (!bases.has(reg::Block::kSmuio, 0)) [[unlikely]] return false;
  const uint32_t smuio0 = bases.base[static_cast<uint32_t>(reg::Block::kSmuio)][0];
  const uint32_t nbio5 = bases.has(reg::Block::kNbio, 5) ? bases.base[static_cast<uint32_t>(reg::Block::kNbio)][5] : 0;
  // REGS_ROM_OFFSET_CTRL (NBIO segment 5) lies beyond the register window on real boards: the port's registers go through the word
  // space, which reaches every dword the way the unit's own registers are reached.
  AmdNavi4xWordSpace words(*in_.mmio);
  amd_atom::AtomRomPort port;
  if (amd_atom::rom_port_soc15(words, false, atom_version(in_.smuio), smuio0, atom_version(in_.nbio), nbio5, &port) !=
      amd_atom::AtomError::None) [[unlikely]] {
    return false;
  }
  return amd_atom::read_rom_port(words, port, out) == amd_atom::AtomError::None;
}

bool AmdNavi4xVbiosSources::read_rom_bar(ByteBuffer& out) {
  out.clear();
  if (in_.services == nullptr || in_.services->pci == nullptr) [[unlikely]] return false;
  const IPciBus& pci = *in_.services->pci;
  const uint32_t saved = pci.read32(in_.function, kPciRomAddress);
  if (saved == kAllOnes) [[unlikely]] return false;
  const uint64_t base = saved & kPciRomAddressMask;
  if (base == 0) return false;   // no ROM, or no address assigned to it by the firmware
  // The window's size by the probe of the address bits, with the decoder off.
  pci.write32(in_.function, kPciRomAddress, kPciRomAddressMask);
  const uint32_t mask = pci.read32(in_.function, kPciRomAddress) & kPciRomAddressMask;
  pci.write32(in_.function, kPciRomAddress, saved & ~kPciRomEnable);
  const uint64_t size = mask == 0 ? 0 : uint64_t{~mask} + 1;
  if (size == 0 || size > kRomWindowMaxBytes) [[unlikely]] {
    pci.write32(in_.function, kPciRomAddress, saved);
    return false;
  }
  driver::IRegisterSpace* window = driver::driver_register_space(*in_.services, base, size, rom_storage_);
  bool ok = false;
  if (window != nullptr) {
    pci.write32(in_.function, kPciRomAddress, static_cast<uint32_t>(base) | kPciRomEnable);
    // The first image only: 55 AA and its length in 512-byte units at byte 2 (AtomBios.md 3.1); the 7.2 check is fetch_image's.
    if (window->read8(0) == 0x55 && window->read8(1) == 0xAA) {
      const uint64_t length = uint64_t{window->read8(2)} * kRomImageUnit;
      ok = length != 0 && copy_window(*window, length, out);
    }
  }
  pci.write32(in_.function, kPciRomAddress, saved);   // the decoder as the firmware left it
  if (!ok) out.clear();
  return ok;
}

// --- AmdNavi4xVbios -----------------------------------------------------------------------------------------------------------------------------

const char* vbios_status_name(VbiosStatus status) {
  switch (status) {
    case VbiosStatus::kOk: return "ok";
    case VbiosStatus::kNoImage: return "no video BIOS image";
    case VbiosStatus::kNotAtomfirmware: return "video BIOS is not atomfirmware";
    case VbiosStatus::kNoScratch: return "video BIOS has no scratch base";
    case VbiosStatus::kOutOfMemory: return "out of memory";
    case VbiosStatus::kNotRead: return "video BIOS not read";
    case VbiosStatus::kPostFailed: return "ASIC_Init failed";
  }
  return "?";
}

void AmdNavi4xVbios::clear() {
  image_ = amd_atom::AmdAtomImage();
  image_bytes_.clear();
  plan_ = amd_atom::AtomScratchPlan();
  fetch_ = amd_atom::AtomFetchResult();
  post_ = amd_atom::AtomPostResult();
}

VbiosStatus AmdNavi4xVbios::drop(VbiosStatus status) {
  // The image is given up; what the fetch found stays readable through fetch() for the log.
  const amd_atom::AtomFetchResult fetched = fetch_;
  clear();
  fetch_ = fetched;
  return status;
}

VbiosStatus AmdNavi4xVbios::read(amd_atom::IAtomImageSources& sources, bool posted, bool removable) {
  clear();
  amd_atom::AtomFetchFacts facts;
  facts.removable = removable;
  facts.posted = posted;
  facts.bar0_present = true;
  const amd_atom::AtomFetchOrder order = amd_atom::fetch_order(amd_atom::AtomFetchPolicy::AmdgpuDiscrete, facts);
  OpenableSources openable(sources);
  fetch_ = amd_atom::fetch_image(amd_atom::AtomFetchPolicy::AmdgpuDiscrete, order, openable, image_bytes_);
  fetch_.rejected = static_cast<uint8_t>(fetch_.rejected + openable.unusable);
  if (!fetch_.ok()) [[unlikely]] {
    image_bytes_.clear();
    return fetch_.error == amd_atom::AtomError::OutOfMemory ? VbiosStatus::kOutOfMemory : VbiosStatus::kNoImage;
  }
  if (image_.open(image_bytes_.view()) != amd_atom::AtomError::None) [[unlikely]] return drop(VbiosStatus::kNoImage);
  if (!image_.atomfirmware_header()) [[unlikely]] return drop(VbiosStatus::kNotAtomfirmware);
  // 7.5: the scratch base of an atomfirmware image is firmware_info's; the legacy base is never used for it.
  if (amd_atom::plan_scratch(image_, amd_atom::kAmdgpuLegacyScratchBase, false, &plan_) != amd_atom::AtomError::None ||
      plan_.scratch_base == 0) [[unlikely]] {
    return drop(VbiosStatus::kNoScratch);
  }
  return VbiosStatus::kOk;
}

VbiosStatus AmdNavi4xVbios::post_after_reset(amd_atom::IAmdAtomHost& host, driver::ITimeSource& time) {
  post_ = amd_atom::AtomPostResult();
  if (!valid()) [[unlikely]] return VbiosStatus::kNotRead;
  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter =
      UniquePointer<amd_atom::AmdAtomInterpreter>::make(allocator_, image_, host, time, allocator_);
  if (!interpreter) [[unlikely]] return VbiosStatus::kOutOfMemory;
  amd_atom::AmdAtomInterpreter::Config config;
  config.scratch_bytes = plan_.scratch_bytes;
  const amd_atom::AtomError init = interpreter->initialize(config);
  if (init != amd_atom::AtomError::None) [[unlikely]] {
    post_.error = init;
    return init == amd_atom::AtomError::OutOfMemory ? VbiosStatus::kOutOfMemory : VbiosStatus::kPostFailed;
  }
  amd_atom::AtomPostPlan plan;
  plan.form = amd_atom::AtomPostForm::V2_1;
  plan.test = amd_atom::AtomPostTest::Scratch7;
  plan.scratch_base = plan_.scratch_base;
  post_ = amd_atom::post_after_reset(*interpreter, image_, host, plan);
  if (post_.error != amd_atom::AtomError::None || !post_.posted) [[unlikely]] return VbiosStatus::kPostFailed;
  return VbiosStatus::kOk;
}

// --- AmdNavi4xRegisterFwDevice ----------------------------------------------------------------------------------------------------------------

bool AmdNavi4xRegisterFwDevice::segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const {
  const uint32_t i = static_cast<uint32_t>(ip);
  if (i >= kFwIpCount || instance != 0 || segment >= segments_.count[i]) [[unlikely]] return false;
  *dword_base = segments_.base[i][segment];
  return true;
}

bool AmdNavi4xRegisterFwDevice::allocate(uint64_t, uint64_t, amd_fw::Placement, amd_fw::GpuBuffer* out) {
  *out = amd_fw::GpuBuffer();
  return false;   // no GMC yet: this device has no memory to give
}

void AmdNavi4xRegisterFwDevice::release(amd_fw::GpuBuffer& buffer) { buffer = amd_fw::GpuBuffer(); }

// --- AmdNavi4xMode1 ----------------------------------------------------------------------------------------------------------------------------

const char* mode1_step_name(Mode1Step step) {
  switch (step) {
    case Mode1Step::kNone: return "ok";
    case Mode1Step::kConfig: return "no SMU debug mailbox or PSP for the reset";
    case Mode1Step::kNoScratch: return "no video BIOS scratch base";
    case Mode1Step::kSaveFailed: return "PCI configuration not saved";
    case Mode1Step::kResetFailed: return "mode-1 message not sent";
    case Mode1Step::kRestoreFailed: return "PCI configuration not restored";
    case Mode1Step::kBootloaderTimeout: return "PSP bootloader not ready after reset";
    case Mode1Step::kMemsizeTimeout: return "memory size not ready after reset";
  }
  return "?";
}

Mode1Step AmdNavi4xMode1::run(const Mode1Inputs& inputs) {
  message_sent_ = false;
  if (inputs.scratch_base == 0) [[unlikely]] return Mode1Step::kNoScratch;
  amd_fw::SmuTraits smu;
  amd_fw::PspTraits psp;
  const bool mp1_ok = inputs.mp1.major == 14 && inputs.mp1.minor == 0 && (inputs.mp1.revision == 2 || inputs.mp1.revision == 3);
  if (!mp1_ok || !amd_fw::smu_traits(amd_fw::Chip::Other, fw_version(inputs.mp1), false, &smu) || !smu.has_debug_mailbox ||
      !amd_fw::psp_traits(fw_version(inputs.mp0), &psp) || !mmio_.has(reg::kMpaspSmnC2pmsg35)) [[unlikely]] {
    return Mode1Step::kConfig;
  }
  AmdNavi4xRegisterFwDevice device(mmio_, fw_segments(mmio_.bases()), inputs.vram_bytes);
  if (!amd_fw::resolve_mailbox(device, smu.debug, &debug_)) [[unlikely]] return Mode1Step::kConfig;
  ready_mask_ = psp.ready_mask;
  ready_retries_ = psp.ready_retries == 0 ? 1 : psp.ready_retries;
  scratch_base_ = inputs.scratch_base;
  const uint32_t memsize = mmio_.word(reg::kRccDev0Epf0RccConfigMemsize);
  switch (amd_core::mode1_reset(core_, *this, memsize)) {
    case amd_core::Mode1Status::kOk: return Mode1Step::kNone;
    case amd_core::Mode1Status::kSaveFailed: return Mode1Step::kSaveFailed;
    case amd_core::Mode1Status::kResetFailed: return Mode1Step::kResetFailed;
    case amd_core::Mode1Status::kRestoreFailed: return Mode1Step::kRestoreFailed;
    case amd_core::Mode1Status::kBootloaderTimeout: return Mode1Step::kBootloaderTimeout;
    case amd_core::Mode1Status::kMemsizeTimeout: return Mode1Step::kMemsizeTimeout;
  }
  return Mode1Step::kResetFailed;
}

void AmdNavi4xMode1::set_engine_hung_flag(bool hung) { amd_atom::mark_engine_hung(host_, scratch_base_, hung); }

bool AmdNavi4xMode1::send_mode1() {
  amd_fw::send_debug_message(mmio_.space(), debug_, amd_fw::kDebugMessageMode1Reset, 0);
  message_sent_ = true;
  mmio_.delay_us(kSmuMode1WaitUs);   // MMIO is off-limits while the PMFW resets the chip
  return true;
}

bool AmdNavi4xMode1::wait_psp_bootloader() {
  for (uint32_t attempt = 0; attempt < ready_retries_; ++attempt) {
    if (driver::IRegisterSpace::poll(mmio_.time(), kPspBootloaderPolls, 1,
                                     [&] { return (mmio_.read(reg::kMpaspSmnC2pmsg35) & ready_mask_) == kPspReady; })) {
      return true;
    }
  }
  return false;
}

// --- board facts -----------------------------------------------------------------------------------------------------------------------

VbiosBoardFacts read_vbios_board_facts(const amd_atom::AmdAtomImage& image, uint32_t bios_scratch4) {
  VbiosBoardFacts f;
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image, &info) == amd_atom::AtomError::None) {
    f.sram_ecc = info.sram_ecc();
    f.dynamic_boot_config = info.atomfirmware && (info.capability & kFirmwareCapDynamicBootConfig) != 0;
    if (info.boot_values_present) {
      f.boot_mhz[0] = info.boot_sclk_10khz / 100;
      f.boot_mhz[2] = info.boot_mclk_10khz / 100;
    }
  }
  const amd_atom::AtomTable smu = image.data_table(amd_atom::data::ksmu_info);
  if (smu.present() && smu.frev == 4 && smu.crev == 0) {
    namespace si = amd_atom::fw::atom_smu_info_v4_0;
    const amd_atom::AtomTableReader reader(image, smu);
    f.boot_mhz[1] = reader.u32_or0(si::bootup_socclk_10khz) / 100;
    f.boot_mhz[3] = reader.u32_or0(si::bootup_fclk_10khz) / 100;
    f.boot_mhz[4] = reader.u32_or0(si::bootup_vclk0_10khz) / 100;
    f.boot_mhz[5] = reader.u32_or0(si::bootup_dclk0_10khz) / 100;
    f.boot_mhz[6] = reader.u32_or0(si::bootup_dcefclk_10khz) / 100;
  }
  amd_atom::AtomEccInfo ecc;
  if (amd_atom::ecc_from_umc_info(image, &ecc) == amd_atom::AtomError::None) {
    f.memory_ecc_capable = ecc.capable;
    f.memory_ecc_default_on = ecc.default_on;
  }
  amd_atom::AtomMemoryInfo memory;
  if (amd_atom::memory_from_umc_info(image, bios_scratch4, &memory) == amd_atom::AtomError::None) {
    f.gddr6 = amd_atom::memory_kind(memory) == amd_atom::AtomMemoryKind::Gddr6;
  }
  return f;
}

}  // namespace hardware::amd_navi4x
