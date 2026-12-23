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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicFamily.hpp"

namespace hardware::qcom_aic {
namespace {

// 8.3: the AIC100 images, image ID = the number in the name.
constexpr SaharaImage kAic100Images[] = {
    {1, "qcom/aic100/fw1.bin"}, {2, "qcom/aic100/fw2.bin"}, {4, "qcom/aic100/fw4.bin"},  {5, "qcom/aic100/fw5.bin"},
    {6, "qcom/aic100/fw6.bin"}, {8, "qcom/aic100/fw8.bin"}, {9, "qcom/aic100/fw9.bin"}, {10, "qcom/aic100/fw10.bin"},
};

// 8.3: the AIC200 images by image ID.
constexpr SaharaImage kAic200Images[] = {
    {5, "qcom/aic200/uefi.elf"},         {12, "qcom/aic200/aic200-nsp.bin"},  {23, "qcom/aic200/aop.mbn"},
    {32, "qcom/aic200/tz.mbn"},          {33, "qcom/aic200/hypvm.mbn"},       {38, "qcom/aic200/xbl_config.elf"},
    {39, "qcom/aic200/aic200_abl.elf"},  {40, "qcom/aic200/apdp.mbn"},        {41, "qcom/aic200/devcfg.mbn"},
    {42, "qcom/aic200/sec.elf"},         {43, "qcom/aic200/aic200-hlos.elf"}, {49, "qcom/aic200/shrm.elf"},
    {50, "qcom/aic200/cpucp.elf"},       {51, "qcom/aic200/aop_devcfg.mbn"},  {54, "qcom/aic200/qupv3fw.elf"},
    {57, "qcom/aic200/cpucp_dtbs.elf"},  {62, "qcom/aic200/uefi_dtbs.elf"},   {63, "qcom/aic200/xbl_ac_config.mbn"},
    {64, "qcom/aic200/tz_ac_config.mbn"}, {65, "qcom/aic200/hyp_ac_config.mbn"}, {66, "qcom/aic200/pdp.elf"},
    {67, "qcom/aic200/pdp_cdb.elf"},     {68, "qcom/aic200/sdi.mbn"},         {69, "qcom/aic200/dcd.mbn"},
    {73, "qcom/aic200/gearvm.mbn"},      {74, "qcom/aic200/sti.bin"},         {76, "qcom/aic200/tz_qti_config.mbn"},
    {78, "qcom/aic200/pvs.bin"},
};

// 1.2.
constexpr FamilyConfig kFamilies[] = {
    {Family::Aic100, "AIC100", 0b010101, 0, 2, "qcom/aic100/sbl.bin", false, 0, true, false, true, ArrayView<const SaharaImage>(kAic100Images)},
    {Family::Aic200, "AIC200", 0b010111, 1, 2, "qcom/aic200/sbl.bin", true, 512u * 1024u, true, true, false, ArrayView<const SaharaImage>(kAic200Images)},
    {Family::Aic200Vf, "AIC200_VF", 0b010111, 1, 2, nullptr, false, 0, false, false, false, ArrayView<const SaharaImage>()},
};

}  // namespace

const DeviceId* find_device(uint16_t vendor, uint16_t device) {
  if (vendor != kVendorQualcomm) return nullptr;
  for (const DeviceId& id : kDeviceIds)
    if (id.device == device) return &id;
  return nullptr;
}

const FamilyConfig& family_config(Family family) {
  const uint32_t index = static_cast<uint32_t>(family);
  return kFamilies[index < 3 ? index : 0];
}

bool family_has_channel(const FamilyConfig& config, const reg::ChannelPair& pair) {
  switch (config.family) {
    case Family::Aic100:
      return pair.aic100;
    case Family::Aic200:
      return pair.aic200;
    case Family::Aic200Vf:
      return pair.aic200_vf;
  }
  return false;
}

const reg::ChannelPair* channel_pair(uint32_t channel) {
  for (const reg::ChannelPair& pair : reg::kChannelPairs)
    if (pair.uplink == channel || pair.downlink == channel) return &pair;
  return nullptr;
}

StringView sahara_image_file(const FamilyConfig& config, uint32_t id) {
  for (const SaharaImage& image : config.sahara_images)
    if (image.id == id) return StringView(image.file);
  return StringView();
}

}  // namespace hardware::qcom_aic
