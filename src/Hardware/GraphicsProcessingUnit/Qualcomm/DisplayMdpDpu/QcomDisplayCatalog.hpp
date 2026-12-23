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

// The DPU hardware catalog (docs/Hardware/Qualcomm/DisplayMdpDpu.md section 1.2 and DisplayMdpDpu.Catalog.md): which blocks a DPU core
// version has, where each lies in the `mdp` register region, what it can do and which interrupt bits it raises. The data itself is
// generated from the companion (QcomDisplayCatalogData.hpp, by generate_tables.py); this header holds the types and the lookups.
//
// Block ids follow the document's numbering (LM_0 = 0, PINGPONG_0 = 0, INTF_0 = 0, ...). An id that does not exist is kNoBlock.
// Interrupts are numbered as in section 14.2: `1 + 32 * register + bit`, 0 = none (see QcomDisplayInterrupts.hpp for the registers).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

inline constexpr uint8_t kNoBlock = 0xff;
using IrqIndex = uint16_t;   // 1 + 32 * register + bit; 0 = none

// The interrupt registers of section 14.2, by their index `r`.
enum class IrqRegister : uint8_t {
  Top0 = 0, Top0Intr2 = 1, Top0Hist = 2,
  Intf0 = 3, Intf1, Intf2, Intf3, Intf4, Intf5, Intf6, Intf7, Intf8,
  Intf1Tear = 12, Intf2Tear = 13, Ad4_0 = 14, Ad4_1 = 15,
};
inline constexpr uint32_t kIrqRegisterCount = 16;
constexpr IrqIndex irq_index(IrqRegister reg, uint32_t bit) { return static_cast<IrqIndex>(1 + 32 * static_cast<uint32_t>(reg) + bit); }
constexpr uint32_t irq_register(IrqIndex irq) { return (uint32_t{irq} - 1) / 32; }
constexpr uint32_t irq_bit(IrqIndex irq) { return (uint32_t{irq} - 1) % 32; }

// --- feature bits (catalog feature names; composite masks are expanded by the generator)
namespace feature {
// SSPP
inline constexpr uint32_t kSsppQos = 1u << 0, kSsppCdp = 1u << 1, kSsppTsPrefill = 1u << 2, kSsppTsPrefillRec1 = 1u << 3,
                          kSsppExclRect = 1u << 4, kSsppCsc = 1u << 5, kSsppCsc10Bit = 1u << 6, kSsppScalerQseed2 = 1u << 7,
                          kSsppScalerQseed3Compatible = 1u << 8, kSsppScalerRgb = 1u << 9, kSsppSmartDmaV2 = 1u << 10,
                          kSsppCursor = 1u << 11, kSsppInlineRotation = 1u << 12;
// LM
inline constexpr uint32_t kMixerSourceSplit = 1u << 0;
// CTL
inline constexpr uint32_t kCtlSplitDisplay = 1u << 0;
// DSC
inline constexpr uint32_t kDscNative42xEn = 1u << 0;
// WB
inline constexpr uint32_t kWbLineMode = 1u << 0, kWbUbwc = 1u << 1, kWbYuvConfig = 1u << 2, kWbPipeAlpha = 1u << 3, kWbXyRoiOffset = 1u << 4,
                          kWbQos = 1u << 5, kWbQos8Lvl = 1u << 6, kWbCdp = 1u << 7;
// VBIF
inline constexpr uint32_t kVbifQosRemap = 1u << 0, kVbifQosOtLimit = 1u << 1;
}  // namespace feature

// --- blocks
enum class SsppId : uint8_t { Vig0, Vig1, Vig2, Vig3, Rgb0, Rgb1, Rgb2, Rgb3, Dma0, Dma1, Dma2, Dma3, Dma4, Dma5, Cursor0, Cursor1 };
inline constexpr uint32_t kSsppIdCount = 16;
enum class SsppType : uint8_t { Vig, Rgb, Dma };
// Which sub-block layout a pipe has (DisplayMdpDpu.md 5.6, 5.7, 5.8): its scaler, and where the scaler and the CSC lie.
enum class ScalerKind : uint8_t { None, Qseed2, Qseed3, Rgb };

// A clock-force control (TOP clk_ctrls): `reg` 0 means the client has none.
struct ClockControl {
  uint16_t reg;
  uint8_t bit;
};

// The client names of TOP clk_ctrls entries.
enum class ClockClient : uint8_t { Vig0, Vig1, Vig2, Vig3, Rgb0, Rgb1, Rgb2, Rgb3, Dma0, Dma1, Dma2, Dma3, Dma4, Dma5, Cursor0, Cursor1, Wb2, RegDma };
struct ClockControlEntry {
  ClockClient client;
  ClockControl control;
};

struct SsppConfig {
  uint32_t base, len;
  uint32_t features;
  uint32_t scaler_version;      // catalog encoding major << 16 | minor (QSEED3 family), 0 otherwise
  uint16_t scaler_base, scaler_len;   // from the pipe base; 0 = no scaler
  uint16_t csc_base;            // from the pipe base; 0 = no CSC
  SsppId id;
  SsppType type;
  ScalerKind scaler;
  uint8_t xin_id;
  bool rec0_rec1;               // DPU 13 split layout (5.6.2)
  ClockControl clock;           // per-pipe clock force (DPU < 9), resolved from TOP clk_ctrls
};

inline constexpr uint32_t kMaxBlendStages = 12;
struct LmConfig {
  uint32_t base, len;
  uint32_t features;
  uint8_t id, pair, pingpong, dspp;
  uint8_t stage_count;
  uint16_t stage_base[kMaxBlendStages];
};

struct DsppConfig {
  uint32_t base, len;
  uint32_t pcc_version, gc_version;
  uint16_t pcc_base, pcc_len, gc_base, gc_len;
  uint8_t id;
};

// PINGPONG ids 0..7 are PINGPONG_0..7; 8..11 are PINGPONG_CWB_0..3.
inline constexpr uint8_t kPingpongCwbFirst = 8;
struct PingpongConfig {
  uint32_t base, len;
  uint32_t dither_version;
  uint16_t dither_base, dither_len;   // 0 = no dither block
  IrqIndex irq_done, irq_rdptr;
  uint8_t id, merge_3d;
};

struct Merge3dConfig {
  uint32_t base, len;
  uint8_t id;
};

struct DscConfig {
  uint32_t base, len;
  uint32_t features;
  uint16_t enc_base, enc_len, ctl_base, ctl_len;   // DSC 1.2 sub-blocks; enc_len 0 = a DSC 1.1 encoder
  uint8_t id;
};

enum class IntfType : uint8_t { None, Dsi, Dp, Hdmi };
inline constexpr uint8_t kNoController = 0xff;
struct IntfConfig {
  uint32_t base, len;
  IrqIndex irq_underrun, irq_vsync, irq_tear_rdptr;
  uint8_t id;
  IntfType type;
  uint8_t controller;               // DSI or DP controller index, kNoController when none
  uint8_t prog_fetch_lines_worst_case;
};

struct WbConfig {
  uint32_t base, len;
  uint32_t features;
  uint32_t max_linewidth;
  IrqIndex irq_done;
  uint8_t id, xin_id;
  ClockControl clock;
};

struct CwbConfig {
  uint32_t base, len;
  uint8_t id;
};

struct CtlConfig {
  uint32_t base, len;
  uint32_t features;
  IrqIndex irq_start;
  uint8_t id;
};

struct CdmConfig {
  uint32_t base, len;   // len 0 = no CDM
};

struct DynamicOt {
  uint64_t pixels_per_second;
  uint32_t ot_limit;
};
struct VbifConfig {
  uint32_t len;
  uint32_t default_ot_rd_limit, default_ot_wr_limit;
  uint32_t features;
  uint32_t xin_halt_timeout_us;
  uint32_t qos_rp_remap_size;
  ArrayView<const DynamicOt> dynamic_ot_rd, dynamic_ot_wr;
  ArrayView<const uint8_t> qos_rt, qos_nrt;     // priority level per remap level
  ArrayView<const uint8_t> memtype;             // per client
};

struct QosLutEntry {
  uint32_t fill_level;   // 0 matches anything
  uint64_t lut;
};
enum class QosUsage : uint8_t { Linear = 0, Macrotile = 1, NonRealTime = 2 };
struct PerfConfig {
  uint64_t max_bw_low, max_bw_high;           // kB/s
  uint64_t min_core_ib, min_llcc_ib, min_dram_ib;
  uint32_t min_prefill_lines;
  uint32_t danger_lut[3], safe_lut[3];       // by QosUsage
  ArrayView<const QosLutEntry> qos_lut[3];   // by QosUsage
  bool cdp_read[2], cdp_write[2];            // [0] real time, [1] non real time
  uint32_t clk_inefficiency_factor, bw_inefficiency_factor;
};

struct CapsConfig {
  uint32_t max_mixer_width;
  uint32_t max_mixer_blendstages;
  uint32_t max_linewidth;
  uint32_t pixel_ram_size;
  uint32_t max_hdeci_exp, max_vdeci_exp;
  bool has_src_split, has_dim_layer, has_idle_pc, has_3d_merge;
};

struct MdpConfig {
  uint32_t len;
  ArrayView<const ClockControlEntry> clock_controls;
};

// One DPU core version.
struct Catalog {
  uint8_t major, minor;
  const char* soc;                  // SoC name as the catalog section names it ("SDM845")
  const char* compatible;           // the SoC part of the devicetree compatible ("sdm845")
  const CapsConfig* caps;
  const MdpConfig* mdp;
  const VbifConfig* vbif;
  const PerfConfig* perf;
  CdmConfig cdm;
  ArrayView<const CtlConfig> ctl;
  ArrayView<const SsppConfig> sspp;
  ArrayView<const LmConfig> lm;
  ArrayView<const DsppConfig> dspp;
  ArrayView<const PingpongConfig> pingpong;
  ArrayView<const Merge3dConfig> merge_3d;
  ArrayView<const DscConfig> dsc;
  ArrayView<const WbConfig> wb;
  ArrayView<const CwbConfig> cwb;
  ArrayView<const IntfConfig> intf;

  // --- the version gates of section 5.1
  bool at_least(uint8_t want_major, uint8_t want_minor = 0) const { return major > want_major || (major == want_major && minor >= want_minor); }
  bool lm_const_alpha() const { return major >= 4; }              // one CONST_ALPHA register (else FG/BG_ALPHA)
  bool hdmi_dp_core_select() const { return major == 4 || major == 5; }
  bool ctl_v1() const { return major >= 5; }                      // active registers, sub-block flush, tear check in INTF
  bool tear_in_intf() const { return major >= 5; }
  bool watchdog_in_intf() const { return major >= 8; }
  bool dsc_1_2() const { return major >= 7; }
  bool dspp_sub_flush() const { return major >= 7; }
  bool ctl_group_id() const { return major >= 7; }
  bool fetch_pipe_active() const { return major >= 7; }
  bool separate_rec1_ubwc() const { return major >= 8; }
  bool per_pipe_clock() const { return major >= 9; }
  bool layer_ext4() const { return major >= 9; }
  bool lm_source_select() const { return major >= 12; }           // blend sources in the LM, PIPE_ACTIVE / LAYER_ACTIVE in the CTL
  bool sspp_v13() const { return major >= 13; }

  // --- lookups (null when the block does not exist)
  const SsppConfig* find_sspp(SsppId id) const;
  const LmConfig* find_lm(uint8_t id) const;
  const DsppConfig* find_dspp(uint8_t id) const;
  const PingpongConfig* find_pingpong(uint8_t id) const;
  const Merge3dConfig* find_merge_3d(uint8_t id) const;
  const DscConfig* find_dsc(uint8_t id) const;
  const IntfConfig* find_intf(uint8_t id) const;
  const CtlConfig* find_ctl(uint8_t id) const;
  const WbConfig* find_wb(uint8_t id) const;
  const CwbConfig* find_cwb(uint8_t id) const;
  // The INTF of a controller: the first INTF of `type` whose controller index is `controller`.
  const IntfConfig* find_intf_for(IntfType type, uint8_t controller) const;
};

// Every catalog entry, in the companion's order (ascending version).
ArrayView<const Catalog> catalogs();
// The entry for MDSS_HW_VERSION major.minor; null when the version has none.
const Catalog* find_catalog(uint8_t major, uint8_t minor);
// The entry for the SoC part of a devicetree compatible ("sdm845", case-insensitive); null when unknown.
const Catalog* find_catalog_by_soc(StringView soc);

}  // namespace hardware::qcom_display
