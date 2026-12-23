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

// What a VC4/VC5/VC6 display is made of on each chip (docs/Hardware/Broadcom/Vc4Display.md sections 1, 4, 7, 9 and 12.1): the generation and stepping,
// the blocks and how they are wired (which FIFOs feed which pixel valve, which encoders a pixel valve drives and with which CLK_SELECT), the sizes of the
// on-chip memories, the COB split, the largest framebuffer, and how a physical address becomes the bus address the HVS reads. Pure data and pure functions,
// plus the presence checks that read an ID register.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::vc4_display {

enum class Generation : uint8_t { Gen4, Gen5, Gen6 };

// The chip, as far as the display cares. BCM2836 and BCM2837 share everything here; BCM2835 differs only in its DMA alias. Cygnus has the GEN4 HVS
// compatible but no display node (section 1): it is recognised and refused.
enum class Chip : uint8_t { Bcm2835, Bcm2837, Bcm2711, Bcm2712C0, Bcm2712D0, Cygnus };

// The generation picked by the top-level DRM node's compatible, or by the HVS node's (section 1). Empty for anything else.
struct TopNode {
  Generation generation;
  Chip chip;            // Bcm2712C0 for "brcm,bcm2712-vc6" until the stepping is read (stepping_from_version)
  bool has_display;     // false for Cygnus
};
[[nodiscard]] Optional<TopNode> top_node_from_compatible(StringView compatible);
[[nodiscard]] Optional<TopNode> top_node_from_hvs_compatible(StringView compatible);
// The SoC from the root node's compatible ("brcm,bcm2835", "brcm,bcm2836", "brcm,bcm2837", "brcm,bcm2711", "brcm,bcm2712"), for the DMA alias of a GEN4
// chip; empty if unknown.
[[nodiscard]] Optional<Chip> chip_from_soc_compatible(StringView compatible);

// BCM2712: SCALER6_VERSION[7:0] 0x53 is C0, 0x54 D0; Linux treats anything but 0x54 as C0, and so does this unit.
inline constexpr uint32_t kVersionC0 = 0x53, kVersionD0 = 0x54;
Chip stepping_from_version(uint32_t scaler6_version);
uint32_t read_stepping(driver::IRegisterSpace& hvs);   // the raw VERSION[7:0]

// The encoders a pixel valve can drive (section 12.1).
enum class Encoder : uint8_t { None, Dsi0, Dsi1, Dpi, Smi, Hdmi0, Hdmi1, Vec, Txp, Mop, Moplet };
const char* encoder_name(Encoder encoder);

inline constexpr uint32_t kFifoCount = 3;          // three HVS channels on every chip
inline constexpr uint32_t kMaxPixelValves = 5;

struct PixelValveEncoder {
  Encoder encoder;
  uint8_t clk_select;    // PV_CONTROL.CLK_SELECT for that encoder
};

struct PixelValveInfo {
  const char* compatible;        // "brcm,bcm2711-pixelvalve2"
  uint8_t index;                 // pixelvalve<index>
  uint8_t fifo_mask;             // the FIFOs the HVS output can be fed from (bit n = FIFO n)
  uint8_t hvs_output;            // the HVS output number (mux index)
  uint8_t encoder_count;
  PixelValveEncoder encoders[2];
  uint16_t fifo_depth;           // bytes
  uint8_t pixels_per_clock;
  bool hdmi_handover;            // section 8 step 3: the firmware may have left it running (the HDMI pixel valves of BCM2711/2712)
};

// The writeback engines (TXP on BCM2835/BCM2711, MOP and MOPLET on BCM2712): a channel with no pixel valve (section 13.4).
struct WritebackInfo {
  const char* compatible;
  Encoder engine;
  uint8_t fifo_mask;
  uint8_t hvs_output;
  bool byte_enable;     // TXP and MOP have BYTE_ENABLE; MOPLET has not
  bool power_down;      // DST_CTRL.POWERDOWN on disable (BCM2835/BCM2711 only)
  bool high_address;    // a high-address register (MOP 0x24, MOPLET 0x1c)
  uint16_t high_address_offset;
  bool minus_one_size;  // MOP/MOPLET take height - 1 and width - 1 in TXP_DIM
  uint16_t dim_field_bits;   // width of the WIDTH and HEIGHT fields of TXP_DIM: 12 on the BCM2835 family (Broadcom txp.h), 16 otherwise
};

// How the HVS (and the TXP, and HDMI audio DMA) sees memory (section 4, DMA address translation).
struct DmaWindow {
  uint64_t bus_offset;      // bus address of physical 0
  uint64_t bytes;           // physical [0, bytes) is reachable
};

struct ChipInfo {
  Chip chip;
  Generation generation;
  const char* name;
  uint64_t hvs_window_bytes;      // the size of the HVS register window (0x6000 / 0x8000 / 0x1a000)
  uint32_t dlist_offset;          // display-list SRAM inside the HVS window
  uint32_t dlist_words;           // GEN4/GEN5 4096; GEN6: 0 here, read from SCALER6_CXM_SIZE
  uint32_t lbm_units;             // GEN4 48 Ki words, GEN5 60 Ki words, GEN6 1024 "lines"
  uint32_t lbm_alignment;         // in units
  uint32_t cob_base[kFifoCount];  // section 7.2 step 6 / 7.3 step 8, in pixels
  uint32_t cob_top[kFifoCount];
  uint32_t max_fb_width, max_fb_height;
  DmaWindow dma;
  uint8_t pixel_valve_count;
  const PixelValveInfo* pixel_valves;
  uint8_t writeback_count;
  const WritebackInfo* writebacks;
  uint8_t hdmi_count;
  uint64_t hdmi_max_tmds_hz[2];   // per HDMI port
};

const ChipInfo& chip_info(Chip chip);
inline bool is_gen6(Chip chip) { return chip == Chip::Bcm2712C0 || chip == Chip::Bcm2712D0; }

// The pixel valve of a chip by its devicetree compatible, or null (also for "brcm,bcm2712-pixelvalve2", which has no driver data: section 1).
const PixelValveInfo* pixel_valve_by_compatible(const ChipInfo& chip, StringView compatible);
const WritebackInfo* writeback_by_compatible(const ChipInfo& chip, StringView compatible);
// The CLK_SELECT a pixel valve uses for an encoder; empty if the pixel valve cannot drive it.
[[nodiscard]] Optional<uint8_t> clk_select_for(const PixelValveInfo& pv, Encoder encoder);

// The bus address the HVS uses for [physical, physical + bytes); empty if any of it lies outside the chip's DMA window (on BCM2711 the HVS reaches only the
// low 1 GiB). On BCM2712 the HVS is behind an IOMMU and the address given is the IOMMU address: it must fit in 36 bits.
[[nodiscard]] Optional<uint64_t> hvs_bus_address(const ChipInfo& chip, uint64_t physical, uint64_t bytes);

// Presence checks (section 1, run-time identification).
inline constexpr uint32_t kTxpPilot = 0x54, kTxpVersion = 1;
inline constexpr uint32_t kRp1VideoOutBlockId = 0x564f4346;   // "VOCF"
enum class DsiPort : uint8_t { Dsi0, Dsi1 };
[[nodiscard]] bool dsi_present(driver::IRegisterSpace& dsi, DsiPort port);
[[nodiscard]] bool dpi_present(driver::IRegisterSpace& dpi);
// The BCM2835-family TXP: DST_CTRL PILOT [31:24] = 0x54 and VERSION [23:22] = 1. No source shows the BCM2712 MOP/MOPLET values: do not use it there.
[[nodiscard]] bool txp_present(driver::IRegisterSpace& txp);
[[nodiscard]] bool rp1_video_out_present(driver::IRegisterSpace& video_out);

}  // namespace hardware::vc4_display
