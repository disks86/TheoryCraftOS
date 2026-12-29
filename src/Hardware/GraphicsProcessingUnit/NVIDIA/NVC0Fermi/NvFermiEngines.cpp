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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiEngines.hpp"

namespace hardware::nv_fermi {
namespace {

using nv_falcon::NvFalconEngine;
using nv_falcon::NvFalconStatus;

// 8 (Falcon bases), 15.1 (enables), 13.1 and 13.3 (interrupts, classes, RAMFC pointers, runlists), 8.5 (CE instance).
constexpr NvFermiFalconInfo kInfo[kNvfEngineFalcons] = {
    {"ce0", NvFalconEngine::Ce, 0x104000, 1u << 6, 1u << 5, kNvfClassCopy0, 0x230, 4, 0},
    {"ce1", NvFalconEngine::Ce, 0x105000, 1u << 7, 1u << 6, kNvfClassCopy1, 0x240, 5, 1},
    {"msvld", NvFalconEngine::Msvld, 0x084000, 1u << 15, 1u << 15, kNvfClassMsvld, 0x270, 3, 0},
    {"mspdec", NvFalconEngine::Mspdec, 0x085000, 1u << 17, 1u << 17, kNvfClassMspdec, 0x250, 1, 0},
    {"msppp", NvFalconEngine::Msppp, 0x086000, 1u << 1, 1u << 0, kNvfClassMsppp, 0x260, 2, 0},
};

}  // namespace

const NvFermiFalconInfo& nvf_falcon_info(NvFermiFalconId id) {
  const uint32_t i = static_cast<uint32_t>(id);
  return kInfo[i < kNvfEngineFalcons ? i : 0];
}

bool nvf_falcon_present(const NvFermiChip& chip, const NvFermiEngineFuses& fuses, NvFermiFalconId id) {
  switch (id) {
    case NvFermiFalconId::Ce0: return (nvf_usable_copy_engines(chip, fuses) & kNvfCopyEngine0) != 0;
    case NvFermiFalconId::Ce1: return (nvf_usable_copy_engines(chip, fuses) & kNvfCopyEngine1) != 0;
    case NvFermiFalconId::Msvld: return !fuses.msvld;
    case NvFermiFalconId::Mspdec:
    case NvFermiFalconId::Msppp: return !fuses.mspdec_msppp;
  }
  return false;
}

nv_falcon::NvFalconChip nvf_falcon_chip(const NvFermiChip& chip) {
  nv_falcon::NvFalconChip out;
  if (!nv_falcon::nv_falcon_chip(chip.chipset, &out)) {
    // (Every Fermi chipset is in the Falcon unit's table; this keeps the facts the legacy engine reads if one were not.)
    out.chipset = chip.chipset;
    out.generation = nv_falcon::NvFalconGeneration::Unsecured;
  }
  return out;
}

nv_falcon::NvFalconConfig nvf_falcon_config(NvFermiFalconId id) {
  const NvFermiFalconInfo& info = nvf_falcon_info(id);
  nv_falcon::NvFalconConfig config;
  config.name = info.name;
  config.engine = info.engine;
  config.base = info.base;
  config.pmc_enable = info.pmc_enable;
  config.pmc_interrupt = info.pmc_interrupt;
  config.instance = info.instance;
  config.scrub = nv_falcon::NvFalconScrub::None;   // 8.1 has no scrub wait for these falcons
  return config;
}

NvFermiStatus nvf_status_of_falcon(NvFalconStatus status) {
  switch (status) {
    case NvFalconStatus::Ok: return NvFermiStatus::Ok;
    case NvFalconStatus::Timeout: return NvFermiStatus::Timeout;
    case NvFalconStatus::OutOfRange:
    case NvFalconStatus::OutOfMemory:
    case NvFalconStatus::QueueFull: return NvFermiStatus::NoSpace;
    case NvFalconStatus::NoFirmware: return NvFermiStatus::NoFirmware;
    case NvFalconStatus::Unsupported: return NvFermiStatus::Unsupported;
    case NvFalconStatus::DeviceLost: return NvFermiStatus::NoDevice;
    case NvFalconStatus::BadArgument:
    case NvFalconStatus::NotProbed:
    case NvFalconStatus::BadImage: return NvFermiStatus::BadArgument;
    case NvFalconStatus::NoSignature:
    case NvFalconStatus::FirmwareError:
    case NvFalconStatus::PrivBlocked:
    case NvFalconStatus::Protocol: return NvFermiStatus::DeviceError;
  }
  return NvFermiStatus::DeviceError;
}

NvFermiStatus nvf_video_read_firmware(driver::IFirmwareSource* source, const NvFermiChip& chip, NvFermiFalconId id, ByteBuffer& code, ByteBuffer& data,
                                      bool* self_bootstrap, FixedString<64>* missing) {
  if (!self_bootstrap || !nvf_falcon_is_video(id)) [[unlikely]] return NvFermiStatus::BadArgument;
  nv_falcon::NvFalconLegacyImages images;
  const NvFalconStatus status = nv_falcon::nv_falcon_legacy_read_firmware(source, chip.chipset, nvf_falcon_info(id).base, code, data, &images, missing);
  if (status != NvFalconStatus::Ok) return nvf_status_of_falcon(status);   // (no firmware installed is an ordinary outcome)
  *self_bootstrap = images.self_bootstrap;
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiEngineFalcon::start(ConstByteView code, ConstByteView data) {
  if (legacy_.started() || code.empty()) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFalconStatus status = legacy_.init();
  if (status == NvFalconStatus::Ok) status = legacy_.load(code, data);
  if (status == NvFalconStatus::Ok) status = legacy_.start();
  return nvf_status_of_falcon(status);
}

NvFermiStatus NvFermiEngineFalcon::start_self_bootstrap(uint64_t vram_address) {
  if (legacy_.started() || (vram_address & 0xff) != 0 || (vram_address >> 40) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFalconStatus status = legacy_.init();
  if (status == NvFalconStatus::Ok) status = legacy_.load_self_bootstrap(vram_address);
  if (status == NvFalconStatus::Ok) status = legacy_.start();
  return nvf_status_of_falcon(status);
}

void NvFermiEngineFalcon::stop() { legacy_.stop(); }

}  // namespace hardware::nv_fermi
