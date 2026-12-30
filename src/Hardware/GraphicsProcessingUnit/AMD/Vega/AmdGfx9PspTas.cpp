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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PspTas.hpp"

namespace hardware::amd_gfx9 {
namespace {

// Little-endian dwords in the shared buffer. The offsets are layout constants; the bounds are still checked (the buffer comes from
// the loader).
[[nodiscard]] bool put32(ByteView b, uint64_t at, uint32_t value) {
  ByteView s;
  if (!b.try_subview(at, 4, &s)) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) s[i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}
uint32_t get32(ConstByteView b, uint64_t at) {
  ConstByteView s;
  if (!b.try_subview(at, 4, &s)) [[unlikely]] return 0xFFFFFFFFu;
  return uint32_t{s[0]} | (uint32_t{s[1]} << 8) | (uint32_t{s[2]} << 16) | (uint32_t{s[3]} << 24);
}
[[nodiscard]] bool clear(ByteView b, uint32_t bytes) {
  ByteView s;
  if (!b.try_subview(0, bytes, &s)) [[unlikely]] return false;
  s.fill(0);
  return true;
}

// INVOKE_CMD with the HDP flushed before (the PSP reads what the CPU wrote) and invalidated after (the CPU reads what the TA wrote).
// A non-zero response status is a warning on bare metal (FirmwarePspSmu.md 6.4): the TA's status decides.
[[nodiscard]] bool invoke(amd_fw::AmdFwPsp& psp, amd_fw::IAmdFwDevice& device, uint32_t session, uint32_t command) {
  device.hdp_flush();
  const amd_fw::PspStatus status = psp.invoke_ta(session, command);
  device.hdp_invalidate();
  return status == amd_fw::PspStatus::Ok || status == amd_fw::PspStatus::CommandFailed;
}

TaStart start_rap(amd_fw::AmdFwPsp& psp, amd_fw::IAmdFwDevice& device, uint32_t session, ByteView b) {
  using namespace amd_fw::rap_layout;
  const uint32_t command = static_cast<uint32_t>(amd_fw::RapTaCommand::Initialize);
  if (!clear(b, kBytes) || !put32(b, kCommand, command) || !put32(b, kMethod, kMethodA)) [[unlikely]] return TaStart::kNoSharedBuffer;
  if (!invoke(psp, device, session, command)) [[unlikely]] return TaStart::kPspFailed;
  if (get32(b, kStatus) != static_cast<uint32_t>(amd_fw::RapTaStatus::Success)) [[unlikely]] return TaStart::kTaStatus;
  return TaStart::kStarted;
}

TaStart start_secure_display(amd_fw::AmdFwPsp& psp, amd_fw::IAmdFwDevice& device, uint32_t session, ByteView b) {
  using namespace amd_fw::securedisplay_layout;
  const uint32_t command = static_cast<uint32_t>(amd_fw::SecureDisplayTaCommand::QueryTa);
  // The status starts as a generic failure, so a TA that writes nothing is not read as success.
  const uint32_t preset = static_cast<uint32_t>(amd_fw::SecureDisplayTaStatus::GenericFailure);
  if (!clear(b, kBytes) || !put32(b, kCommand, command) || !put32(b, kStatus, preset)) [[unlikely]] return TaStart::kNoSharedBuffer;
  if (!invoke(psp, device, session, command)) [[unlikely]] return TaStart::kPspFailed;
  if (get32(b, kStatus) != static_cast<uint32_t>(amd_fw::SecureDisplayTaStatus::Success)) [[unlikely]] return TaStart::kTaStatus;
  if (get32(b, kOutput) != kQueryAnswer) [[unlikely]] return TaStart::kNoAnswer;
  return TaStart::kStarted;
}

uint8_t ras_vram_type(const VbiosFacts& vbios) {
  if (!vbios.memory_present) return 0;   // AMDGPU_VRAM_TYPE_UNKNOWN
  switch (amd_atom::memory_kind(vbios.memory)) {
    case amd_atom::AtomMemoryKind::Hbm2:
    case amd_atom::AtomMemoryKind::Hbm2e: return kRasVramTypeHbm;
    case amd_atom::AtomMemoryKind::Ddr4: return kRasVramTypeDdr4;
    default: return 0;
  }
}

}  // namespace

Gfx9RasConfig gfx9_ras_config(Chip chip, const VbiosFacts* vbios, const amd_atom::AtomEccInfo* ecc) {
  const ChipInfo& info = chip_info(chip);
  Gfx9RasConfig c;
  c.umc = ecc != nullptr && ecc->capable;
  c.sram = vbios != nullptr && (vbios->firmware_capability & kFirmwareCapSramEcc) != 0;
  c.enabled = info.ras && (c.umc || c.sram);
  c.dynamic_boot_config = c.enabled && vbios != nullptr && (vbios->firmware_capability & kFirmwareCapDynamicBootConfig) != 0;
  // The GECC rule (FirmwarePspSmu status (f)). "ECC enabled by default" comes from umc_info 3.3 / 4.0 only; the GFX9 boards carry 3.1 or
  // 3.2, where that default stays off whatever the table's ECC bit says (G-GECCDEFAULT). No setting forces RAS on.
  c.gecc.default_ecc_enabled = false;
  c.gecc.ras_forced_on = false;
  c.gecc.umc_ras_supported = c.umc;
  // The RAS TA's init flags: a discrete GPU (none of the RAS chips is an APU, and no GFX9 part is attached to the CPU over XGMI here),
  // one XCC, every memory channel fully used, no NPS mode (GC 9.4.3 and later only), no UMC mask (it comes from the IP discovery table,
  // which the RAS chips do not use, 4.2), the memory type. Poison mode is the device's to set (UMC 6.7 only, AmdGfx9UmcRas).
  c.flags.poison_mode = false;
  c.flags.dgpu_mode = !info.apu;
  c.flags.xcc_mask = 1;
  c.flags.channel_dis_num = 0;
  c.flags.nps_mode = 0;
  c.flags.active_umc_mask = 0;
  c.flags.vram_type = vbios != nullptr ? ras_vram_type(*vbios) : 0;
  return c;
}

const char* ta_start_name(TaStart result) {
  switch (result) {
    case TaStart::kStarted: return "started";
    case TaStart::kNotHere: return "not started by the loader";
    case TaStart::kNoSharedBuffer: return "shared buffer too small";
    case TaStart::kPspFailed: return "PSP did not answer";
    case TaStart::kTaStatus: return "TA failed";
    case TaStart::kNoAnswer: return "TA gave no query answer";
  }
  return "unknown";
}

TaStart start_loader_ta(amd_fw::AmdFwPsp& psp, amd_fw::IAmdFwDevice& device, amd_fw::TaImage ta, uint32_t session, ByteView shared) {
  switch (ta) {
    case amd_fw::TaImage::Hdcp:
    case amd_fw::TaImage::Dtm: return TaStart::kStarted;   // the display driver's (DisplayCore.md); nothing at load
    case amd_fw::TaImage::Rap: return start_rap(psp, device, session, shared);
    case amd_fw::TaImage::SecureDisplay: return start_secure_display(psp, device, session, shared);
    default: break;   // RAS: the device's (D57); XGMI: the hive code or a VF; ASD and XGMI_AUX are not TAs of step 14
  }
  return TaStart::kNotHere;
}

}  // namespace hardware::amd_gfx9
