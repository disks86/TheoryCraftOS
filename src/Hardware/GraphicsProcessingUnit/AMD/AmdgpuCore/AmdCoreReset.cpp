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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_core {

namespace {

bool listed(uint32_t version, ArrayView<const uint32_t> list) {
  for (uint32_t v : list) {
    if (v == version) return true;
  }
  return false;
}

constexpr uint32_t kSoc15Mode2[] = {ip_version(10, 0, 0), ip_version(10, 0, 1), ip_version(12, 0, 0), ip_version(12, 0, 1)};
constexpr uint32_t kSoc15Baco[] = {ip_version(9, 0, 0), ip_version(11, 0, 2)};
constexpr uint32_t kSoc15Link[] = {ip_version(13, 0, 6), ip_version(13, 0, 12), ip_version(13, 0, 14)};
constexpr uint32_t kNvMode2[] = {ip_version(11, 5, 0), ip_version(11, 5, 2), ip_version(13, 0, 1), ip_version(13, 0, 3), ip_version(13, 0, 5),
                                 ip_version(13, 0, 8)};
constexpr uint32_t kNvMode1[] = {ip_version(11, 0, 7), ip_version(11, 0, 11), ip_version(11, 0, 12), ip_version(11, 0, 13)};
constexpr uint32_t kSoc21Mode1[] = {ip_version(13, 0, 0), ip_version(13, 0, 7), ip_version(13, 0, 10)};
constexpr uint32_t kSoc21Mode2[] = {ip_version(13, 0, 4), ip_version(13, 0, 11), ip_version(14, 0, 0), ip_version(14, 0, 1), ip_version(14, 0, 4),
                                    ip_version(14, 0, 5), ip_version(15, 0, 0), ip_version(15, 0, 5), ip_version(15, 0, 9)};
constexpr uint32_t kSoc24Mode1[] = {ip_version(14, 0, 2), ip_version(14, 0, 3)};

template <uint64_t N>
ArrayView<const uint32_t> view(const uint32_t (&list)[N]) {
  return ArrayView<const uint32_t>(list, N);
}

ResetMethod baco_or_mode1(bool baco) { return baco ? ResetMethod::kBaco : ResetMethod::kMode1; }

ResetMethod default_method(const ResetMethodInputs& in) {
  const uint32_t mp1 = in.mp1.base();
  switch (in.soc) {
    case SocClass::kSoc15:
      if (listed(mp1, view(kSoc15Mode2))) return ResetMethod::kMode2;
      if (listed(mp1, view(kSoc15Baco))) return baco_or_mode1(in.baco_supported);
      if (mp1 == ip_version(13, 0, 2)) return in.hub_on_cpu_xgmi ? ResetMethod::kMode2 : ResetMethod::kMode1;
      if (listed(mp1, view(kSoc15Link))) {
        if (in.pcie_link_reset_in_progress) return ResetMethod::kLink;
        if (in.gpu_recovery_option == 4 || in.gpu_recovery_option == 5) return ResetMethod::kMode2;
        return in.apu ? ResetMethod::kMode2 : ResetMethod::kMode1;
      }
      return ResetMethod::kMode1;
    case SocClass::kNv:
      if (listed(mp1, view(kNvMode2))) return ResetMethod::kMode2;
      if (listed(mp1, view(kNvMode1))) return ResetMethod::kMode1;
      return baco_or_mode1(in.baco_supported);
    case SocClass::kSoc21:
      if (listed(mp1, view(kSoc21Mode1))) return ResetMethod::kMode1;
      if (listed(mp1, view(kSoc21Mode2))) return ResetMethod::kMode2;
      return baco_or_mode1(in.baco_supported);
    case SocClass::kSoc24:
      if (listed(mp1, view(kSoc24Mode1))) return ResetMethod::kMode1;
      return baco_or_mode1(in.baco_supported);
    case SocClass::kLegacy:
    case SocClass::kUnknown: return ResetMethod::kLegacy;
  }
  return ResetMethod::kLegacy;
}

}  // namespace

SocClass soc_class(Family family, IpVersion gc) {
  if (family_is_legacy(family)) return SocClass::kLegacy;
  switch (gc.major) {
    case 9: return SocClass::kSoc15;
    case 10: return SocClass::kNv;
    case 11: return SocClass::kSoc21;
    case 12: return SocClass::kSoc24;
    default: return SocClass::kUnknown;
  }
}

const char* reset_method_name(ResetMethod method) {
  switch (method) {
    case ResetMethod::kLegacy: return "legacy";
    case ResetMethod::kMode1: return "mode1";
    case ResetMethod::kMode2: return "mode2";
    case ResetMethod::kBaco: return "baco";
    case ResetMethod::kLink: return "link";
    case ResetMethod::kPci: return "pci";
  }
  return "?";
}

ResetMethod select_reset_method(const ResetMethodInputs& in) {
  if (in.soc == SocClass::kLegacy || in.soc == SocClass::kUnknown) return ResetMethod::kLegacy;
  if (in.forced) {
    if (in.soc == SocClass::kSoc15 && in.hub_on_cpu_xgmi) return ResetMethod::kMode2;
    const ResetMethod forced = in.forced.value();
    const bool accepted = forced == ResetMethod::kMode1 || forced == ResetMethod::kMode2 || forced == ResetMethod::kBaco ||
                          (forced == ResetMethod::kPci && (in.soc == SocClass::kSoc15 || in.soc == SocClass::kNv));
    if (accepted) return forced;
  }
  return default_method(in);
}

bool vega20_baco_supported(uint32_t psp_sos_version, bool ras_enabled, uint32_t smu_firmware_version) {
  if (psp_sos_version < 0x80067) return false;
  return !(ras_enabled && smu_firmware_version <= 0x283400);
}

bool reset_always_loses_vram(ResetMethod method) {
  return method == ResetMethod::kLegacy || method == ResetMethod::kLink || method == ResetMethod::kBaco || method == ResetMethod::kMode1;
}

bool ResetMagic::record(ConstByteView gart_table) {
  if (gart_table.size() < kResetMagicBytes) [[unlikely]] return false;
  ArrayView<uint8_t>(bytes_, kResetMagicBytes).copy_from(gart_table.first(kResetMagicBytes));
  recorded_ = true;
  return true;
}

bool ResetMagic::matches(ConstByteView gart_table) const {
  if (!recorded_ || gart_table.size() < kResetMagicBytes) [[unlikely]] return false;
  uint32_t differ = 0;
  for (uint32_t i = 0; i < kResetMagicBytes; ++i) differ |= uint32_t(bytes_[i] ^ gart_table[i]);
  return differ == 0;
}

bool vram_lost_after_reset(ResetMethod method, const ResetMagic& magic, ConstByteView gart_table) {
  return reset_always_loses_vram(method) || !magic.matches(gart_table);
}

bool need_reset_on_init(const ResetOnInitInputs& in) {
  const bool sign_of_life = in.psp_sign_of_life != 0;
  switch (in.soc) {
    case SocClass::kNv:
    case SocClass::kSoc21:
    case SocClass::kSoc24: return !in.apu && sign_of_life;
    case SocClass::kSoc15:
      if (in.mc_needs_reset || in.psp_tos_reload_needed) return true;
      return in.passed_through && !in.apu && sign_of_life;
    case SocClass::kLegacy:
    case SocClass::kUnknown: return false;
  }
  return false;
}

bool fiji_smc_forces_post(const ConstByteView* smc_image) {
  if (!smc_image) return true;
  ConstByteView word;
  if (!smc_image->try_subview(69 * 4, 4, &word)) [[unlikely]] return true;
  ByteReader in(word);
  return in.le32() < kFijiSmcMinimumVersion;
}

bool need_post(const PostInputs& in) {
  if (in.virtual_function || in.bios_skipped) return false;
  if (in.fiji_passed_through && in.fiji_smc_forces_post) return true;
  if (in.minimal_xgmi_bringup) return false;
  if (in.reset_just_done) return true;
  if (in.family != Family::kSi) return in.atom_scratch_uninitialized;
  return in.config_memsize == 0 || in.config_memsize == 0xFFFFFFFFu;
}

bool post_waits_for_psp_bootloader(IpVersion gc) {
  const uint32_t v = gc.base();
  return v == ip_version(9, 4, 3) || v == ip_version(9, 4, 4) || v == ip_version(9, 5, 0) || v >= ip_version(11, 0, 0);
}

Mode1Status mode1_reset(AmdCoreMmio& mmio, IMode1Platform& platform, uint32_t memsize_word, uint32_t timeout_us) {
  platform.set_engine_hung_flag(true);
  if (!platform.save_pci_config()) [[unlikely]] return Mode1Status::kSaveFailed;
  platform.set_bus_master(false);
  const bool reset = platform.send_mode1();
  // The configuration space is restored after a failed message too, so the function stays reachable.
  const bool restored = platform.restore_pci_config();
  if (!reset) [[unlikely]] return Mode1Status::kResetFailed;
  if (!restored) [[unlikely]] return Mode1Status::kRestoreFailed;
  if (!platform.wait_psp_bootloader()) [[unlikely]] return Mode1Status::kBootloaderTimeout;
  bool ready = false;
  for (uint32_t i = 0; i < timeout_us; ++i) {
    if (mmio.read(memsize_word) != kMemsizeNotReady) {
      ready = true;
      break;
    }
    mmio.time().delay_us(1);
  }
  if (!ready) [[unlikely]] return Mode1Status::kMemsizeTimeout;
  platform.set_engine_hung_flag(false);
  return Mode1Status::kOk;
}

}  // namespace hardware::amd_core
