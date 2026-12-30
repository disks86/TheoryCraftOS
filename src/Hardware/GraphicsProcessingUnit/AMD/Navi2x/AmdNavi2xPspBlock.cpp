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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPspBlock.hpp"

namespace hardware::amd_navi2x {

bool AmdNavi2xPspBlock::sw_init() {
  report_ = amd_fw::PspLoadReport();
  status_ = psp_.init(chip_, request_);
  if (status_ != PspFwStatus::kOk) [[unlikely]] return false;
  return true;
}

bool AmdNavi2xPspBlock::load(bool resume) {
  report_ = amd_fw::PspLoadReport();
  status_ = psp_.load(false, resume, &report_);
  if (status_ != PspFwStatus::kOk) [[unlikely]] return false;
  loaded_ = true;
  return true;
}

bool AmdNavi2xPspBlock::suspend() {
  // 15.7 step 3: the PSP is always-on hardware and keeps its firmware through S0ix.
  if (s0ix_ || !loaded_) return true;
  loaded_ = false;   // the ring is stopped whatever the TAs answered
  status_ = psp_.suspend();
  if (status_ != PspFwStatus::kOk) [[unlikely]] return false;
  return true;
}

bool AmdNavi2xPspBlock::resume() {
  // 15.7 step 6: skipped after an S0ix suspend that left the firmware in place.
  if (s0ix_ && loaded_) return true;
  return load(true);
}

void AmdNavi2xPspBlock::hw_fini() {
  // The teardown is the suspend of 7.2; its outcome is kept in status() and changes nothing for the rest of the teardown.
  if (!loaded_) return;
  loaded_ = false;
  status_ = psp_.suspend();
}

uint64_t AmdNavi2xPspBlock::vcn_tmr_address(uint32_t instance) const {
  if (instance > 1 || !loaded_) [[unlikely]] return 0;
  const amd_fw::UcodeId id = instance == 0 ? amd_fw::UcodeId::Vcn : amd_fw::UcodeId::Vcn1;
  return report_.tmr_address[static_cast<uint32_t>(id)];
}

uint32_t AmdNavi2xPspBlock::psp_version() const {
  // The reference hands the DMCUB the sOS firmware version (status file, open gaps): the FW_VERSION answer of the sOS file.
  const PspFileVersions versions = psp_.file_versions();
  const amd_core::AmdInfoFirmware* sos = versions.find(amd_core::InfoFirmware::kSos);
  return sos != nullptr ? sos->version : 0;
}

bool AmdNavi2xPspBlock::vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const {
  const FirmwareVersion v = psp_.version(FwFile::kVcn);
  if (!v.present) return false;
  for (const amd_fw::PspUcode& u : psp_.ucodes()) {
    if (u.id != amd_fw::UcodeId::Vcn && u.id != amd_fw::UcodeId::Vcn1) continue;
    *ucode_bytes = u.size;
    *ucode_version = v.version;
    return true;
  }
  return false;
}

bool AmdNavi2xPspBlock::load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) {
  if (instance > 1 || !loaded_ || address == 0 || bytes == 0) [[unlikely]] return false;
  const amd_fw::PspFwType type = instance == 0 ? amd_fw::PspFwType::Vcn0Ram : amd_fw::PspFwType::Vcn1Ram;
  return psp_.psp().load_ip_fw(address, bytes, static_cast<uint32_t>(type)) == amd_fw::PspStatus::Ok;
}

}  // namespace hardware::amd_navi2x
