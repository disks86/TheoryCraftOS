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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"

namespace hardware::vc4_display {

namespace {

// Section 12.1, BCM2835/6/7: output n = FIFO n; PV1 is fed from FIFO 2 through DSP3_MUX.
constexpr PixelValveInfo kBcm2835PixelValves[] = {
    {"brcm,bcm2835-pixelvalve0", 0, 0b001, 0, 2, {{Encoder::Dsi0, 0}, {Encoder::Dpi, 1}}, 64, 1, false},
    {"brcm,bcm2835-pixelvalve1", 1, 0b100, 2, 2, {{Encoder::Dsi1, 0}, {Encoder::Smi, 1}}, 64, 1, false},
    {"brcm,bcm2835-pixelvalve2", 2, 0b010, 1, 2, {{Encoder::Hdmi0, 1}, {Encoder::Vec, 2}}, 64, 1, false},
};
// BCM2711.
constexpr PixelValveInfo kBcm2711PixelValves[] = {
    {"brcm,bcm2711-pixelvalve0", 0, 0b001, 0, 2, {{Encoder::Dsi0, 0}, {Encoder::Dpi, 1}}, 64, 1, false},
    {"brcm,bcm2711-pixelvalve1", 1, 0b111, 3, 2, {{Encoder::Dsi1, 0}, {Encoder::Smi, 1}}, 64, 1, false},
    {"brcm,bcm2711-pixelvalve2", 2, 0b111, 4, 1, {{Encoder::Hdmi0, 0}, {Encoder::None, 0}}, 256, 2, true},
    {"brcm,bcm2711-pixelvalve3", 3, 0b010, 1, 1, {{Encoder::Vec, 2}, {Encoder::None, 0}}, 64, 1, false},
    {"brcm,bcm2711-pixelvalve4", 4, 0b111, 5, 1, {{Encoder::Hdmi1, 0}, {Encoder::None, 0}}, 64, 2, true},
};
// BCM2712 (both steppings). The HDMI pixel valves use CLK_SELECT 0 (section 8 step 3).
constexpr PixelValveInfo kBcm2712PixelValves[] = {
    {"brcm,bcm2712-pixelvalve0", 0, 0b001, 0, 1, {{Encoder::Hdmi0, 0}, {Encoder::None, 0}}, 64, 1, true},
    {"brcm,bcm2712-pixelvalve1", 1, 0b010, 1, 1, {{Encoder::Hdmi1, 0}, {Encoder::None, 0}}, 64, 1, true},
};

constexpr WritebackInfo kTxpBcm2835[] = {
    {"brcm,bcm2835-txp", Encoder::Txp, 0b100, 2, true, true, false, 0, false, 12},
};
constexpr WritebackInfo kTxpBcm2711[] = {
    {"brcm,bcm2835-txp", Encoder::Txp, 0b100, 2, true, true, false, 0, false, 16},
};
constexpr WritebackInfo kWritebackBcm2712[] = {
    {"brcm,bcm2712-mop", Encoder::Mop, 0b100, 2, true, false, true, reg::kTxpDstPtrHighMop, true, 16},
    {"brcm,bcm2712-moplet", Encoder::Moplet, 0b010, 4, false, false, true, reg::kTxpDstPtrHighMoplet, true, 16},
};

constexpr uint64_t kMiB = 1024 * 1024;

// COB splits (sections 7.2 and 7.3), per FIFO 0, 1, 2. GEN4 writes TOP as the last pixel; GEN5 and GEN6 as the end.
constexpr ChipInfo kChips[] = {
    {Chip::Bcm2835, Generation::Gen4, "BCM2835", 0x6000, reg::kScalerDlistStart, 4096, 48 * 1024, 32, {12288, 6144, 0}, {20735, 12287, 6143}, 2048, 2048,
     {0x40000000, 512 * kMiB}, 3, kBcm2835PixelValves, 1, kTxpBcm2835, 1, {162000000, 0}},
    {Chip::Bcm2837, Generation::Gen4, "BCM2836/BCM2837", 0x6000, reg::kScalerDlistStart, 4096, 48 * 1024, 32, {12288, 6144, 0}, {20735, 12287, 6143}, 2048,
     2048, {0xc0000000, 0x3f000000}, 3, kBcm2835PixelValves, 1, kTxpBcm2835, 1, {162000000, 0}},
    {Chip::Bcm2711, Generation::Gen5, "BCM2711", 0x8000, reg::kScaler5DlistStart, 4096, 60 * 1024, 64, {24608, 12304, 0}, {44416, 24592, 12288}, 7680, 7680,
     {0xc0000000, 1024 * kMiB}, 5, kBcm2711PixelValves, 1, kTxpBcm2711, 2, {600000000, 340000000}},
    {Chip::Bcm2712C0, Generation::Gen6, "BCM2712 C0", 0x1a000, 0x4000, 0, 1024, 1, {19216, 3856, 0}, {34560, 19200, 3840}, 8192, 8192,
     {0, uint64_t{1} << 36}, 2, kBcm2712PixelValves, 2, kWritebackBcm2712, 2, {600000000, 600000000}},
    {Chip::Bcm2712D0, Generation::Gen6, "BCM2712 D0", 0x1a000, 0x4000, 0, 1024, 1, {19216, 3856, 0}, {34560, 19200, 3840}, 8192, 8192,
     {0, uint64_t{1} << 36}, 2, kBcm2712PixelValves, 2, kWritebackBcm2712, 2, {600000000, 600000000}},
    {Chip::Cygnus, Generation::Gen4, "Cygnus", 0x6000, reg::kScalerDlistStart, 4096, 48 * 1024, 32, {12288, 6144, 0}, {20735, 12287, 6143}, 2048, 2048,
     {0, 0}, 0, nullptr, 0, nullptr, 0, {0, 0}},
};

}  // namespace

Optional<TopNode> top_node_from_compatible(StringView compatible) {
  if (compatible.equals("brcm,bcm2835-vc4")) return TopNode{Generation::Gen4, Chip::Bcm2837, true};
  if (compatible.equals("brcm,cygnus-vc4")) return TopNode{Generation::Gen4, Chip::Cygnus, false};
  if (compatible.equals("brcm,bcm2711-vc5")) return TopNode{Generation::Gen5, Chip::Bcm2711, true};
  if (compatible.equals("brcm,bcm2712-vc6")) return TopNode{Generation::Gen6, Chip::Bcm2712C0, true};
  return {};
}

Optional<TopNode> top_node_from_hvs_compatible(StringView compatible) {
  if (compatible.equals("brcm,bcm2835-hvs")) return TopNode{Generation::Gen4, Chip::Bcm2837, true};
  if (compatible.equals("brcm,bcm2711-hvs")) return TopNode{Generation::Gen5, Chip::Bcm2711, true};
  if (compatible.equals("brcm,bcm2712-hvs")) return TopNode{Generation::Gen6, Chip::Bcm2712C0, true};
  return {};
}

Optional<Chip> chip_from_soc_compatible(StringView compatible) {
  if (compatible.equals("brcm,bcm2835")) return Chip::Bcm2835;
  if (compatible.equals("brcm,bcm2836") || compatible.equals("brcm,bcm2837")) return Chip::Bcm2837;
  if (compatible.equals("brcm,bcm2711")) return Chip::Bcm2711;
  if (compatible.equals("brcm,bcm2712")) return Chip::Bcm2712C0;
  return {};
}

Chip stepping_from_version(uint32_t scaler6_version) {
  return reg::kScaler6VersionField.take(scaler6_version) == kVersionD0 ? Chip::Bcm2712D0 : Chip::Bcm2712C0;
}

uint32_t read_stepping(driver::IRegisterSpace& hvs) { return reg::kScaler6VersionField.take(hvs.read32(reg::kScaler6Version)); }

const char* encoder_name(Encoder encoder) {
  constexpr const char* kNames[] = {"none", "DSI0", "DSI1", "DPI", "SMI", "HDMI0", "HDMI1", "VEC", "TXP", "MOP", "MOPLET"};
  const uint32_t index = static_cast<uint32_t>(encoder);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

const ChipInfo& chip_info(Chip chip) {
  for (const ChipInfo& info : kChips)
    if (info.chip == chip) return info;
  return kChips[0];   // every Chip value is in the table (Vc4DisplayChipTest checks it)
}

const PixelValveInfo* pixel_valve_by_compatible(const ChipInfo& chip, StringView compatible) {
  for (const PixelValveInfo& pv : ArrayView<const PixelValveInfo>(chip.pixel_valves, chip.pixel_valve_count))
    if (compatible.equals(pv.compatible)) return &pv;
  return nullptr;
}

const WritebackInfo* writeback_by_compatible(const ChipInfo& chip, StringView compatible) {
  for (const WritebackInfo& wb : ArrayView<const WritebackInfo>(chip.writebacks, chip.writeback_count))
    if (compatible.equals(wb.compatible)) return &wb;
  return nullptr;
}

Optional<uint8_t> clk_select_for(const PixelValveInfo& pv, Encoder encoder) {
  for (uint32_t i = 0; i < pv.encoder_count && i < 2; ++i)
    if (pv.encoders[i].encoder == encoder) return pv.encoders[i].clk_select;
  return {};
}

Optional<uint64_t> hvs_bus_address(const ChipInfo& chip, uint64_t physical, uint64_t bytes) {
  if (bytes == 0 || physical > chip.dma.bytes || bytes > chip.dma.bytes - physical) [[unlikely]] return {};
  return chip.dma.bus_offset + physical;
}

bool dsi_present(driver::IRegisterSpace& dsi, DsiPort port) {
  const uint32_t offset = port == DsiPort::Dsi0 ? reg::kDsi0Id : reg::kDsi1Id;
  if (dsi.length() < offset + 4) [[unlikely]] return false;
  return dsi.read32(offset) == reg::kDsiIdValue;
}

bool dpi_present(driver::IRegisterSpace& dpi) {
  if (dpi.length() < reg::kDpiId + 4) [[unlikely]] return false;
  return dpi.read32(reg::kDpiId) == reg::kDpiIdValue;
}

bool txp_present(driver::IRegisterSpace& txp) {
  if (txp.length() < reg::kTxpDstCtrl + 4) [[unlikely]] return false;
  const uint32_t control = txp.read32(reg::kTxpDstCtrl);
  return (control >> 24) == kTxpPilot && ((control >> 22) & 3) == kTxpVersion;
}

bool rp1_video_out_present(driver::IRegisterSpace& video_out) {
  constexpr uint32_t kBlockId = 0x24;   // Vc4Display.Rp1.md section 3
  if (video_out.length() < kBlockId + 4) [[unlikely]] return false;
  return video_out.read32(kBlockId) == kRp1VideoOutBlockId;
}

}  // namespace hardware::vc4_display
