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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

namespace hardware::amd_atom {

namespace {

// Bits 31:30 of a start address are operation flags; the rest is the address in KB (7.5).
constexpr uint32_t kFlagShift = 30;
constexpr uint32_t kAddressMask = 0x3FFFFFFF;

// Reads a field of a table found at `t`; false when the table is too short for it.
bool field32(const AmdAtomImage& image, const AtomTable& t, AtomField field, uint32_t* out) {
  if (field.end() > t.size) [[unlikely]] return false;
  return image.u32(t.offset + field.offset, out);
}
bool field16(const AmdAtomImage& image, const AtomTable& t, AtomField field, uint16_t* out) {
  if (field.end() > t.size) [[unlikely]] return false;
  return image.u16(t.offset + field.offset, out);
}

void reserve(AtomScratchPlan* plan, uint32_t start_kb, uint64_t size_kb) {
  if (size_kb == 0 || plan->reservation_count >= 2) return;
  AtomVramReservation& r = plan->reservations[plan->reservation_count++];
  r.offset = uint64_t{start_kb & kAddressMask} << 10;
  r.bytes = size_kb << 10;
}

void plan_legacy(const AmdAtomImage& image, AtomScratchPlan* plan) {
  const AtomTable t = image.data_table(data::kVRAM_UsageByFirmware);
  if (!t.present()) return;
  namespace usage = legacy::ATOM_VRAM_USAGE_BY_FIRMWARE;
  namespace info = legacy::ATOM_FIRMWARE_VRAM_RESERVE_INFO;
  const AtomField start{usage::asFirmwareVramReserveInfo.offset + info::ulStartAddrUsedByFirmware.offset, 4};
  const AtomField size{usage::asFirmwareVramReserveInfo.offset + info::usFirmwareUseInKb.offset, 2};
  uint32_t start_kb = 0;
  uint16_t size_kb = 0;
  if (!field32(image, t, start, &start_kb) || !field16(image, t, size, &size_kb)) [[unlikely]] return;
  if ((start_kb >> kFlagShift) == legacy::ATOM_VRAM_BLOCK_SRIOV_MSG_SHARE_RESERVATION) {
    reserve(plan, start_kb, size_kb);
    return;
  }
  if (size_kb != 0) plan->scratch_bytes = uint32_t{size_kb} * 1024;
}

void plan_atomfirmware(const AmdAtomImage& image, bool sriov_vf, AtomScratchPlan* plan) {
  const AtomTable t = image.data_table(data::kVRAM_UsageByFirmware);
  if (!t.present()) return;
  if (t.crev <= 1) {
    namespace v21 = fw::vram_usagebyfirmware_v2_1;
    uint32_t start_kb = 0;
    uint16_t firmware_kb = 0, driver_kb = 0;
    if (!field32(image, t, v21::start_address_in_kb, &start_kb) || !field16(image, t, v21::used_by_firmware_in_kb, &firmware_kb) ||
        !field16(image, t, v21::used_by_driver_in_kb, &driver_kb)) [[unlikely]]
      return;
    if ((start_kb >> kFlagShift) == legacy::ATOM_VRAM_BLOCK_SRIOV_MSG_SHARE_RESERVATION) {
      reserve(plan, start_kb, firmware_kb);
      return;
    }
    // 7.5 step 5: a size of 0 keeps the default, as on legacy images.
    if (driver_kb != 0) plan->scratch_bytes = uint32_t{driver_kb} << 10;
    return;
  }
  // 2.2 and later: the scratch keeps the default size; the two regions are reserved on a virtual function only.
  if (!sriov_vf) return;
  namespace v22 = fw::vram_usagebyfirmware_v2_2;
  uint32_t fw_start = 0, drv_start = 0, drv_kb = 0;
  uint16_t fw_kb = 0;
  if (!field32(image, t, v22::fw_region_start_address_in_kb, &fw_start) || !field16(image, t, v22::used_by_firmware_in_kb, &fw_kb) ||
      !field32(image, t, v22::driver_region0_start_address_in_kb, &drv_start) ||
      !field32(image, t, v22::used_by_driver_region0_in_kb, &drv_kb)) [[unlikely]]
    return;
  const uint32_t no_reservation = legacy::ATOM_VRAM_BLOCK_NEEDS_NO_RESERVATION << kFlagShift;
  if ((fw_start & no_reservation) == 0) reserve(plan, fw_start, fw_kb);
  if ((drv_start & no_reservation) == 0) reserve(plan, drv_start, drv_kb);
}

}  // namespace

AtomError plan_scratch(const AmdAtomImage& image, uint32_t legacy_scratch_base, bool sriov_vf, AtomScratchPlan* plan) {
  *plan = AtomScratchPlan();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  plan->atomfirmware = image.atomfirmware_header();
  if (!plan->atomfirmware) {
    plan->scratch_base = legacy_scratch_base;
    plan_legacy(image, plan);
    return AtomError::None;
  }
  // atomfirmware: every firmware_info revision (3.1-3.5) has firmware_capability at 0x10 and bios_scratch_reg_startaddr at 0x18.
  const AtomTable info = image.data_table(data::kFirmwareInfo);
  if (!info.present()) [[unlikely]] return info.error == AtomError::None ? AtomError::TableMissing : info.error;
  namespace fi = fw::atom_firmware_info_v3_1;
  if (!field32(image, info, fi::bios_scratch_reg_startaddr, &plan->scratch_base) ||
      !field32(image, info, fi::firmware_capability, &plan->firmware_capability)) [[unlikely]] {
    *plan = AtomScratchPlan();
    return AtomError::BadRevision;
  }
  plan_atomfirmware(image, sriov_vf, plan);
  return AtomError::None;
}

void init_scratch_registers(IAmdAtomHost& host, uint32_t scratch_base, bool clear_dpms) {
  const uint32_t s2_clear = legacy::ATOM_S2_VRI_BRIGHT_ENABLE | (clear_dpms ? legacy::ATOM_S2_DEVICE_DPMS_STATE : 0u);
  const uint32_t s2 = host.read_register(scratch_base + 2);
  host.write_register(scratch_base + 2, s2 & ~s2_clear);
  const uint32_t s6 = host.read_register(scratch_base + 6);
  host.write_register(scratch_base + 6, s6 | legacy::ATOM_S6_ACC_BLOCK_DISPLAY_SWITCH);
}

bool needs_post_scratch(IAmdAtomHost& host, uint32_t scratch_base) {
  return (host.read_register(scratch_base + 7) & legacy::ATOM_S7_ASIC_INIT_COMPLETE_MASK) == 0;
}

namespace {
// 7.4 radeon (byte offsets in the document; the host takes dword indices).
constexpr uint32_t kRadeonCrtcGenCntl = 0x50, kRadeonCrtc2GenCntl = 0x3F8, kRadeonCrtcEnBit = 1u << 25;
constexpr uint32_t kAvivoD1CrtcControl = 0x6080, kAvivoD2CrtcControl = 0x6880;
constexpr uint32_t kDce4CrtcControl = 0x6E70;
constexpr uint32_t kDce4CrtcOffsets[6] = {0x0, 0xC00, 0x9800, 0xA400, 0xB000, 0xBC00};
constexpr uint32_t kR600ConfigMemsize = 0x5428, kLegacyConfigMemsize = 0xF8;
constexpr uint32_t dword(uint32_t byte_offset) { return byte_offset >> 2; }
}  // namespace

AtomError radeon_is_posted(IAmdAtomHost& host, const AtomRadeonPostCheck& check, bool* posted) {
  *posted = false;
  if (check.display == AtomRadeonDisplay::Dce4 && (check.crtc_count == 0 || check.crtc_count > 6)) [[unlikely]] return AtomError::BadArgument;
  uint32_t enabled = 0;
  switch (check.display) {
    case AtomRadeonDisplay::None: break;
    case AtomRadeonDisplay::Legacy:
      enabled = (host.read_register(dword(kRadeonCrtcGenCntl)) | host.read_register(dword(kRadeonCrtc2GenCntl))) & kRadeonCrtcEnBit;
      break;
    case AtomRadeonDisplay::Avivo:
      enabled = (host.read_register(dword(kAvivoD1CrtcControl)) | host.read_register(dword(kAvivoD2CrtcControl))) & 1u;
      break;
    case AtomRadeonDisplay::Dce4: {
      uint32_t ored = 0;
      for (uint32_t i = 0; i < check.crtc_count; ++i) ored |= host.read_register(dword(kDce4CrtcControl + kDce4CrtcOffsets[i]));
      enabled = ored & 1u;
      break;
    }
  }
  if (enabled != 0) {
    *posted = true;
    return AtomError::None;
  }
  // Step 3: non-zero CONFIG_MEMSIZE means posted.
  *posted = host.read_register(dword(check.r600_or_later ? kR600ConfigMemsize : kLegacyConfigMemsize)) != 0;
  return AtomError::None;
}

AtomError boot_clocks(const AmdAtomImage& image, uint32_t* sclk_10khz, uint32_t* mclk_10khz) {
  *sclk_10khz = 0;
  *mclk_10khz = 0;
  const AtomTable info = image.data_table(data::kFirmwareInfo);
  if (!info.present()) [[unlikely]] return AtomError::NoClocks;
  namespace fi = fw::atom_firmware_info_v3_1;   // the same offsets as the legacy default clocks (7.6 step 1)
  uint32_t sclk = 0, mclk = 0;
  if (!field32(image, info, fi::bootup_sclk_in10khz, &sclk) || !field32(image, info, fi::bootup_mclk_in10khz, &mclk)) [[unlikely]]
    return AtomError::NoClocks;
  if (sclk == 0 || mclk == 0) [[unlikely]] return AtomError::NoClocks;
  *sclk_10khz = sclk;
  *mclk_10khz = mclk;
  return AtomError::None;
}

AtomError asic_init_legacy(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, bool speed_fan_control, AtomRun* run) {
  uint32_t sclk = 0, mclk = 0;
  const AtomError clocks = boot_clocks(image, &sclk, &mclk);
  if (clocks != AtomError::None) [[unlikely]] return clocks;
  const AtomTable init = image.command_table(command::kASIC_Init);
  if (!init.present()) [[unlikely]] return init.error;
  uint32_t ps[16] = {};
  ps[0] = sclk;
  ps[1] = mclk;
  AtomRun result = interpreter.execute(command::kASIC_Init, ArrayView<uint32_t>(ps, 16));
  if (result.ok() && speed_fan_control && image.command_table(command::kSpeedFanControl).present()) {
    uint32_t zeroed[16] = {};
    result = interpreter.execute(command::kSpeedFanControl, ArrayView<uint32_t>(zeroed, 16));
  }
  if (run) *run = result;
  return result.error;
}

AtomError asic_init_v2_1(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t memflag, AtomRun* run) {
  uint32_t sclk = 0, mclk = 0;
  const AtomError clocks = boot_clocks(image, &sclk, &mclk);
  if (clocks != AtomError::None) [[unlikely]] return clocks;
  const AtomTable init = image.command_table(command::kASIC_Init);
  if (!init.present()) [[unlikely]] return init.error;
  if (init.frev != 2 || init.crev < 1) [[unlikely]] return AtomError::BadRevision;
  constexpr uint32_t kWords = fw::asic_init_ps_allocation_v2_1::kSize / 4;
  static_assert(kWords == 18, "2 parameter dwords and 16 reserved dwords (7.6)");
  uint32_t ps[kWords] = {};
  ps[0] = (sclk & 0x00FFFFFFu) | (fw::b3NORMAL_ENGINE_INIT << 24);
  ps[1] = (mclk & 0x00FFFFFFu) | (uint32_t{memflag} << 24);
  const AtomRun result = interpreter.execute(command::kASIC_Init, ArrayView<uint32_t>(ps, kWords));
  if (run) *run = result;
  return result.error;
}

AtomError save_scratch_registers(IAmdAtomHost& host, uint32_t scratch_base, uint32_t count, AtomScratchSave* save) {
  *save = AtomScratchSave();
  if (count == 0 || count > kMaxScratchRegisters) [[unlikely]] return AtomError::BadArgument;
  save->base = scratch_base;
  save->count = static_cast<uint8_t>(count);
  for (uint32_t i = 0; i < count; ++i) save->values[i] = host.read_register(scratch_base + i);
  return AtomError::None;
}

void restore_scratch_registers(IAmdAtomHost& host, const AtomScratchSave& save) {
  const uint32_t count = save.count <= kMaxScratchRegisters ? save.count : kMaxScratchRegisters;
  for (uint32_t i = 0; i < count; ++i) host.write_register(save.base + i, save.values[i]);
}

void mark_engine_hung(IAmdAtomHost& host, uint32_t scratch_base, bool hung) {
  const uint32_t s3 = host.read_register(scratch_base + 3);
  const uint32_t want = hung ? (s3 | legacy::ATOM_S3_ASIC_GUI_ENGINE_HUNG) : (s3 & ~legacy::ATOM_S3_ASIC_GUI_ENGINE_HUNG);
  if (want != s3) host.write_register(scratch_base + 3, want);
}

namespace {
AtomPostResult run_asic_init(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomPostPlan& plan) {
  AtomPostResult result;
  result.needed = true;
  // amdgpu always posts with memflag 0 (7.6 v2.1 step 4): the frame buffer is not assumed to survive.
  result.error = plan.form == AtomPostForm::V2_1 ? asic_init_v2_1(interpreter, image, 0, &result.run)
                                                 : asic_init_legacy(interpreter, image, plan.speed_fan_control, &result.run);
  result.posted = result.error == AtomError::None;
  return result;
}
}  // namespace

AtomPostResult post_on_resume(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, IAmdAtomHost& host, const AtomPostPlan& plan) {
  const bool needed = plan.test == AtomPostTest::Scratch7 ? needs_post_scratch(host, plan.scratch_base)
                                                          : needs_post_memsize(host.read_register(plan.config_memsize));
  if (!needed) return AtomPostResult();   // (the usual case: the GPU kept its power)
  return run_asic_init(interpreter, image, plan);
}

AtomPostResult post_after_reset(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, IAmdAtomHost& host, const AtomPostPlan& plan) {
  AtomPostResult result = run_asic_init(interpreter, image, plan);
  if (result.posted) mark_engine_hung(host, plan.scratch_base, false);
  return result;
}

}  // namespace hardware::amd_atom
