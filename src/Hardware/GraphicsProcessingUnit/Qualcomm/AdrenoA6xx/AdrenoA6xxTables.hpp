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

// The per-chip tables of docs/Hardware/Qualcomm/AdrenoA6xx.Tables.md sections 1 to 4. Generated from that document by generate_tables.py
// beside this file; do not edit by hand.
//
// Section 1 (HWCG and GBIF lists) is programmed from the AdrenoGmu unit's copy of the same lists (adreno_gmu::ChipInfo::clock_gating); this
// file keeps only each list's length and an FNV-1a hash of its (offset, value) pairs so that a test can prove the two copies agree.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a6xx::tables {

// ---- Section 1: HWCG / GBIF lists (length, hash over offset and value, each as 4 little-endian bytes).
struct ListDigest {
  const char* name;
  uint32_t length;
  uint64_t fnv1a;
};
inline constexpr ListDigest kHwcgDigests[] = {
    {"a612_hwcg", 46, 0x35e9e8e145ab1959ull},
    {"a615_hwcg", 63, 0xf25786e5d809ea00ull},
    {"a620_hwcg", 49, 0x92e59b35c92c5f42ull},
    {"a630_hwcg", 105, 0xad4a98080d04cd42ull},
    {"a640_hwcg", 49, 0x695e604923944e28ull},
    {"a650_hwcg", 49, 0x92e59b35c92c5f42ull},
    {"a660_hwcg", 49, 0x7fb43c632252ef28ull},
    {"a690_hwcg", 50, 0x25f51bdb7367d6d4ull},
    {"a640_gbif", 4, 0x1402b46321a2cca1ull},
    {"a702_hwcg", 55, 0x7ba93154cc8d2191ull},
};

// ---- Section 2: CP protect tables. entries[0 .. n-2] go to CP_PROTECT[0 .. n-2], entries[n-1] to CP_PROTECT[slots - 1] (AdrenoA6xx.md 7.4).
struct ProtectRow {
  uint32_t first;   // first register
  uint32_t last;    // last register (0xffffffff: to the end of the space)
  bool block_reads;
  uint32_t value;   // the encoded CP_PROTECT value
};
struct ProtectTable {
  const char* name;
  uint32_t slots;   // count_max
  ArrayView<const ProtectRow> rows;
};
inline constexpr ProtectRow kA630ProtectRows[] = {
    {0x00000, 0x000004ff, false, 0x13fc0000},
    {0x00501, 0x00000506, false, 0x00140501},
    {0x0050b, 0x000007ff, false, 0x0bd0050b},
    {0x0050e, 0x0000050e, true, 0x8000050e},
    {0x00510, 0x00000510, true, 0x80000510},
    {0x00534, 0x00000534, true, 0x80000534},
    {0x00800, 0x00000882, true, 0x82080800},
    {0x008a0, 0x000008a8, true, 0x802008a0},
    {0x008ab, 0x000008cf, true, 0x809008ab},
    {0x008de, 0x0000098c, false, 0x02b808de},
    {0x00900, 0x0000094d, true, 0x81340900},
    {0x0098d, 0x00000bff, true, 0x89c8098d},
    {0x00e00, 0x00000e01, true, 0x80040e00},
    {0x00e03, 0x00000e0f, true, 0x80300e03},
    {0x03c00, 0x00003cc3, true, 0x830c3c00},
    {0x03cc4, 0x00005cc3, false, 0x7ffc3cc4},
    {0x08630, 0x000087ff, true, 0x873c8630},
    {0x08e00, 0x00008e00, true, 0x80008e00},
    {0x08e08, 0x00008e08, true, 0x80008e08},
    {0x08e50, 0x00008e6f, true, 0x807c8e50},
    {0x09624, 0x000097ff, true, 0x876c9624},
    {0x09e70, 0x00009e71, true, 0x80049e70},
    {0x09e78, 0x00009fff, true, 0x861c9e78},
    {0x0a630, 0x0000a7ff, true, 0x873ca630},
    {0x0ae02, 0x0000ae02, true, 0x8000ae02},
    {0x0ae50, 0x0000b17f, true, 0x8cbcae50},
    {0x0b604, 0x0000b604, true, 0x8000b604},
    {0x0be02, 0x0000be03, true, 0x8004be02},
    {0x0be20, 0x0000d5ff, true, 0xdf7cbe20},
    {0x0f000, 0x0000fbff, true, 0xaffcf000},
    {0x0fc00, 0x00011bff, false, 0x7ffcfc00},
    {0x11c00, 0xffffffff, true, 0x80011c00},
};
inline constexpr ProtectTable kA630Protect{"a630_protect", 32, ArrayView<const ProtectRow>(kA630ProtectRows)};
inline constexpr ProtectRow kA650ProtectRows[] = {
    {0x00000, 0x000004ff, false, 0x13fc0000},
    {0x00501, 0x00000506, false, 0x00140501},
    {0x0050b, 0x000007ff, false, 0x0bd0050b},
    {0x0050e, 0x0000050e, true, 0x8000050e},
    {0x00510, 0x00000510, true, 0x80000510},
    {0x00534, 0x00000534, true, 0x80000534},
    {0x00800, 0x00000882, true, 0x82080800},
    {0x008a0, 0x000008a8, true, 0x802008a0},
    {0x008ab, 0x000008cf, true, 0x809008ab},
    {0x008de, 0x0000098c, false, 0x02b808de},
    {0x00900, 0x0000094d, true, 0x81340900},
    {0x0098d, 0x00000bff, true, 0x89c8098d},
    {0x00e00, 0x00000e01, true, 0x80040e00},
    {0x00e03, 0x00000e0f, true, 0x80300e03},
    {0x03c00, 0x00003cc3, true, 0x830c3c00},
    {0x03cc4, 0x00005cc3, false, 0x7ffc3cc4},
    {0x08630, 0x000087ff, true, 0x873c8630},
    {0x08e00, 0x00008e00, true, 0x80008e00},
    {0x08e08, 0x00008e08, true, 0x80008e08},
    {0x08e50, 0x00008e6f, true, 0x807c8e50},
    {0x08e80, 0x000090ff, true, 0x89fc8e80},
    {0x09624, 0x000097ff, true, 0x876c9624},
    {0x09e60, 0x00009e71, true, 0x80449e60},
    {0x09e78, 0x00009fff, true, 0x861c9e78},
    {0x0a630, 0x0000a7ff, true, 0x873ca630},
    {0x0ae02, 0x0000ae02, true, 0x8000ae02},
    {0x0ae50, 0x0000b17f, true, 0x8cbcae50},
    {0x0b604, 0x0000b604, true, 0x8000b604},
    {0x0b608, 0x0000b60f, true, 0x801cb608},
    {0x0be02, 0x0000be03, true, 0x8004be02},
    {0x0be20, 0x0000d5ff, true, 0xdf7cbe20},
    {0x0f000, 0x0000fbff, true, 0xaffcf000},
    {0x0fc00, 0x00011bff, false, 0x7ffcfc00},
    {0x18400, 0x0001a3ff, true, 0xfffd8400},
    {0x1a800, 0x0001c7ff, true, 0xfffda800},
    {0x1f400, 0x0001f843, true, 0x910df400},
    {0x1f844, 0x0001f8bf, false, 0x01edf844},
    {0x1f887, 0x0001f8a2, true, 0x806df887},
    {0x1f8c0, 0xffffffff, true, 0x8001f8c0},
};
inline constexpr ProtectTable kA650Protect{"a650_protect", 48, ArrayView<const ProtectRow>(kA650ProtectRows)};
inline constexpr ProtectRow kA660ProtectRows[] = {
    {0x00000, 0x000004ff, false, 0x13fc0000},
    {0x00501, 0x00000506, false, 0x00140501},
    {0x0050b, 0x000007ff, false, 0x0bd0050b},
    {0x0050e, 0x0000050e, true, 0x8000050e},
    {0x00510, 0x00000510, true, 0x80000510},
    {0x00534, 0x00000534, true, 0x80000534},
    {0x00800, 0x00000882, true, 0x82080800},
    {0x008a0, 0x000008a8, true, 0x802008a0},
    {0x008ab, 0x000008cf, true, 0x809008ab},
    {0x008de, 0x0000098c, false, 0x02b808de},
    {0x00900, 0x0000094d, true, 0x81340900},
    {0x0098d, 0x00000bff, true, 0x89c8098d},
    {0x00e00, 0x00000e01, true, 0x80040e00},
    {0x00e03, 0x00000e0f, true, 0x80300e03},
    {0x03c00, 0x00003cc3, true, 0x830c3c00},
    {0x03cc4, 0x00005cc3, false, 0x7ffc3cc4},
    {0x08630, 0x000087ff, true, 0x873c8630},
    {0x08e00, 0x00008e00, true, 0x80008e00},
    {0x08e08, 0x00008e08, true, 0x80008e08},
    {0x08e50, 0x00008e6f, true, 0x807c8e50},
    {0x08e80, 0x000090ff, true, 0x89fc8e80},
    {0x09624, 0x000097ff, true, 0x876c9624},
    {0x09e60, 0x00009e71, true, 0x80449e60},
    {0x09e78, 0x00009fff, true, 0x861c9e78},
    {0x0a630, 0x0000a7ff, true, 0x873ca630},
    {0x0ae02, 0x0000ae02, true, 0x8000ae02},
    {0x0ae50, 0x0000af7f, true, 0x84bcae50},
    {0x0b604, 0x0000b604, true, 0x8000b604},
    {0x0b608, 0x0000b60e, true, 0x8018b608},
    {0x0be02, 0x0000be03, true, 0x8004be02},
    {0x0be20, 0x0000bf7f, true, 0x857cbe20},
    {0x0d000, 0x0000d5ff, true, 0x97fcd000},
    {0x0f000, 0x0000fbff, true, 0xaffcf000},
    {0x0fc00, 0x00011bff, false, 0x7ffcfc00},
    {0x18400, 0x0001a3ff, true, 0xfffd8400},
    {0x1a400, 0x0001c3ff, true, 0xfffda400},
    {0x1f400, 0x0001f843, true, 0x910df400},
    {0x1f844, 0x0001f8bf, false, 0x01edf844},
    {0x1f860, 0x0001f860, true, 0x8001f860},
    {0x1f887, 0x0001f8a2, true, 0x806df887},
    {0x1f8c0, 0xffffffff, true, 0x8001f8c0},
};
inline constexpr ProtectTable kA660Protect{"a660_protect", 48, ArrayView<const ProtectRow>(kA660ProtectRows)};
inline constexpr ProtectRow kA690ProtectRows[] = {
    {0x00000, 0x000004ff, false, 0x13fc0000},
    {0x00501, 0x00000502, false, 0x00040501},
    {0x0050b, 0x000007ff, false, 0x0bd0050b},
    {0x0050e, 0x0000050e, true, 0x8000050e},
    {0x00510, 0x00000510, true, 0x80000510},
    {0x00534, 0x00000534, true, 0x80000534},
    {0x00800, 0x00000882, true, 0x82080800},
    {0x008a0, 0x000008a8, true, 0x802008a0},
    {0x008ab, 0x000008cf, true, 0x809008ab},
    {0x008de, 0x0000098c, false, 0x02b808de},
    {0x00900, 0x0000094d, true, 0x81340900},
    {0x0098d, 0x00000bff, true, 0x89c8098d},
    {0x00e00, 0x00000e01, true, 0x80040e00},
    {0x00e03, 0x00000e0f, true, 0x80300e03},
    {0x03c00, 0x00003cc3, true, 0x830c3c00},
    {0x03cc4, 0x00005cc3, false, 0x7ffc3cc4},
    {0x08630, 0x000087ff, true, 0x873c8630},
    {0x08e00, 0x00008e00, true, 0x80008e00},
    {0x08e08, 0x00008e0f, true, 0x801c8e08},
    {0x08e50, 0x00008e6f, true, 0x807c8e50},
    {0x08e80, 0x000090ff, true, 0x89fc8e80},
    {0x09624, 0x000097ff, true, 0x876c9624},
    {0x09e60, 0x00009e71, true, 0x80449e60},
    {0x09e78, 0x00009fff, true, 0x861c9e78},
    {0x0a630, 0x0000a7ff, true, 0x873ca630},
    {0x0ae02, 0x0000ae02, true, 0x8000ae02},
    {0x0ae50, 0x0000af7f, true, 0x84bcae50},
    {0x0b604, 0x0000b604, true, 0x8000b604},
    {0x0b608, 0x0000b60e, true, 0x8018b608},
    {0x0be02, 0x0000be03, true, 0x8004be02},
    {0x0be20, 0x0000bf7f, true, 0x857cbe20},
    {0x0d000, 0x0000d5ff, true, 0x97fcd000},
    {0x0f000, 0x0000fbff, true, 0xaffcf000},
    {0x0fc00, 0x00011bff, false, 0x7ffcfc00},
    {0x11c00, 0xffffffff, true, 0x80011c00},
};
inline constexpr ProtectTable kA690Protect{"a690_protect", 48, ArrayView<const ProtectRow>(kA690ProtectRows)};

// ---- Section 3: the Mesa device table. A matcher is a GPU id (gpu != 0) or a chip id whose top 16 bits 0xffff mean "any speed bin".
struct DeviceMatcher {
  uint32_t gpu_id;    // 0: match on chip_id
  uint64_t chip_id;
  const char* name;   // the Mesa name, or ""
};
struct DeviceParams {
  ArrayView<const DeviceMatcher> matchers;
  const char* templates;   // property templates applied in order (section 3)
  uint32_t gmem_bytes;
  uint8_t num_ccu;
  uint16_t tile_align_w, tile_align_h;
  uint16_t tile_max_w, tile_max_h;
  uint8_t vsc_pipes;
  uint32_t cs_shared_mem_bytes;
  uint8_t wave_granularity;
  uint32_t fibers_per_sp;
  uint8_t highest_bank_bit;
  uint8_t ubwc_swizzle;
  uint8_t macrotile_mode;
};
inline constexpr DeviceMatcher kDevice0Matchers[] = {
    {605, 0, ""},
    {610, 0, ""},
};
inline constexpr DeviceMatcher kDevice1Matchers[] = {
    {608, 0, ""},
    {612, 0, ""},
    {613, 0, ""},
};
inline constexpr DeviceMatcher kDevice2Matchers[] = {
    {615, 0, ""},
    {616, 0, ""},
    {618, 0, ""},
    {619, 0, ""},
};
inline constexpr DeviceMatcher kDevice3Matchers[] = {
    {620, 0, ""},
};
inline constexpr DeviceMatcher kDevice4Matchers[] = {
    {0, 0xffff06020100ull, "FD621"},
    {0, 0xffff06020300ull, "Adreno623"},
};
inline constexpr DeviceMatcher kDevice5Matchers[] = {
    {630, 0, ""},
};
inline constexpr DeviceMatcher kDevice6Matchers[] = {
    {640, 0, ""},
};
inline constexpr DeviceMatcher kDevice7Matchers[] = {
    {680, 0, ""},
};
inline constexpr DeviceMatcher kDevice8Matchers[] = {
    {650, 0, ""},
};
inline constexpr DeviceMatcher kDevice9Matchers[] = {
    {0, 0x00be06030500ull, "Adreno 8c Gen 3"},
    {0, 0x007506030500ull, "Adreno 7c+ Gen 3"},
    {0, 0x006006030500ull, "Adreno 7c+ Gen 3 Lite"},
    {0, 0x00ac06030500ull, "FD643"},
    {0, 0xffff06030500ull, "Adreno 7c+ Gen 3"},
};
inline constexpr DeviceMatcher kDevice10Matchers[] = {
    {660, 0, ""},
};
inline constexpr DeviceMatcher kDevice11Matchers[] = {
    {0, 0x000006060201ull, "FD644"},
    {0, 0xffff06060300ull, "FD663"},
};
inline constexpr DeviceMatcher kDevice12Matchers[] = {
    {690, 0, ""},
    {0, 0xffff06090000ull, "FD690"},
};
inline constexpr DeviceMatcher kDevice13Matchers[] = {
    {702, 0, ""},
    {0, 0x00b207000200ull, "FD702"},
    {0, 0xffff07000200ull, "FD702"},
    {0, 0xffff07000400ull, "Adreno (TM) 704"},
};
inline constexpr DeviceParams kDeviceTable[] = {
    {ArrayView<const DeviceMatcher>(kDevice0Matchers), "a6xx_base, a6xx_gen1_low", 135168, 1, 32, 16, 1024, 1024, 16, 16384, 1, 2048, 13, 0x7, 0},
    {ArrayView<const DeviceMatcher>(kDevice1Matchers), "a6xx_base, a6xx_gen1_low, override(reg_size_vec4=32)", 135168, 1, 32, 16, 1024, 1024, 16, 16384, 1, 2048, 13, 0x7, 0},
    {ArrayView<const DeviceMatcher>(kDevice2Matchers), "a6xx_base, a6xx_gen1, override(blit_wfi_quirk=true)", 524288, 1, 32, 32, 1024, 1024, 32, 32768, 2, 2048, 14, 0x6, 0},
    {ArrayView<const DeviceMatcher>(kDevice3Matchers), "a6xx_base, a6xx_gen1, override(draw_auto_stale_stride_quirk=false, predicated_binning_quirk=false, indirect_multi_binning_quirk=false)", 524288, 1, 32, 16, 1024, 1024, 32, 32768, 2, 2048, 15, 0x6, 1},
    {ArrayView<const DeviceMatcher>(kDevice4Matchers), "a6xx_base, a6xx_gen3, override(lrz_track_quirk=false)", 524288, 1, 96, 16, 1024, 1024, 32, 32768, 2, 4096, 15, 0x6, 1},
    {ArrayView<const DeviceMatcher>(kDevice5Matchers), "a6xx_base, a6xx_gen1, override(QCTDD04536579=true)", 1048576, 2, 32, 16, 1024, 1024, 32, 32768, 2, 2048, 15, 0x6, 0},
    {ArrayView<const DeviceMatcher>(kDevice6Matchers), "a6xx_base, a6xx_gen2", 1048576, 2, 32, 16, 1024, 1024, 32, 32768, 2, 8192, 15, 0x6, 0},
    {ArrayView<const DeviceMatcher>(kDevice7Matchers), "a6xx_base, a6xx_gen2", 2097152, 4, 64, 32, 1024, 1024, 32, 32768, 2, 8192, 15, 0x6, 0},
    {ArrayView<const DeviceMatcher>(kDevice8Matchers), "a6xx_base, a6xx_gen3", 1179648, 3, 96, 16, 1024, 1024, 32, 32768, 2, 4096, 16, 0x6, 1},
    {ArrayView<const DeviceMatcher>(kDevice9Matchers), "a6xx_base, a6xx_gen4", 524288, 2, 32, 16, 1024, 1024, 32, 32768, 2, 4096, 14, 0x6, 1},
    {ArrayView<const DeviceMatcher>(kDevice10Matchers), "a6xx_base, a6xx_gen4", 1572864, 3, 96, 16, 1024, 1024, 32, 32768, 2, 4096, 16, 0x6, 1},
    {ArrayView<const DeviceMatcher>(kDevice11Matchers), "a6xx_base, a6xx_gen4", 1572864, 3, 96, 16, 1024, 1024, 32, 32768, 2, 8192, 15, 0x6, 1},
    {ArrayView<const DeviceMatcher>(kDevice12Matchers), "a6xx_base, a6xx_gen4, override(broken_ds_ubwc_quirk=true)", 4194304, 8, 64, 32, 1024, 1024, 32, 32768, 2, 4096, 16, 0x6, 1},
    {ArrayView<const DeviceMatcher>(kDevice13Matchers), "a6xx_base, a6xx_gen1_low, override(reg_size_vec4=64, has_cp_reg_write=false, has_gmem_fast_clear=true, sysmem_per_ccu_depth_cache_size=8 KiB, sysmem_per_ccu_color_cache_size=8 KiB, gmem_ccu_color_cache_fraction=HALF, supports_double_threadsize=true, prim_alloc_threshold=1, storage_16bit=true, is_a702=true, draw_auto_stale_stride_quirk=false, predicated_binning_quirk=false, indirect_multi_binning_quirk=false)", 131072, 1, 32, 16, 1024, 1024, 16, 16384, 1, 2048, 15, 0x6, 1},
};

// ---- Section 3, resolved: every property of the templates and override() lists, applied in order to each device-table row (later
// assignments win). A property no template of a row names is false / 0. Sizes ("64 KiB") are bytes; fractions are kCcuFraction*;
// decimals ("1.0") are thousandths.
inline constexpr uint8_t kCcuFractionFull = 0, kCcuFractionHalf = 1, kCcuFractionQuarter = 2, kCcuFractionEighth = 3;
struct DeviceProperties {
  bool blit_wfi_quirk;
  bool broken_ds_ubwc_quirk;
  bool broken_msaa_z24s8_ubwc_quirk;
  bool depth_bounds_require_depth_test_quirk;
  bool draw_auto_stale_stride_quirk;
  bool enable_lrz_fast_clear;
  bool has_8bpp_ubwc;
  bool has_astc_hdr;
  bool has_cp_reg_write;
  bool has_dp2acc;
  bool has_dp4acc;
  bool has_early_preamble;
  bool has_fs_tex_prefetch;
  bool has_getfiberid;
  bool has_gmem_fast_clear;
  bool has_hw_multiview;
  bool has_isam_v;
  bool has_legacy_pipeline_shading_rate;
  bool has_lpac;
  bool has_lrz_dir_tracking;
  bool has_lrz_feedback;
  bool has_movs;
  bool has_pc_dgen_so_cntl;
  bool has_per_view_viewport;
  bool has_pred_bit;
  bool has_sad;
  bool has_sample_locations;
  bool has_sampler_minmax;
  bool has_scalar_alu;
  bool has_sel_b_fneg;
  bool has_separate_chroma_filter;
  bool has_ssbo_imm_offsets;
  bool has_tex_filter_cubic;
  bool has_ubwc_linear_mipmap_fallback;
  bool has_z24uint_s8uint;
  bool indirect_draw_wfm_quirk;
  bool indirect_multi_binning_quirk;
  bool is_a702;
  bool lrz_track_quirk;
  bool prede_nop_quirk;
  bool predicated_binning_quirk;
  bool predtf_nop_quirk;
  bool QCTDD04536579;
  bool QCTDD05884411;
  bool QCTDD06363318;
  bool round_robin_errata;
  bool storage_16bit;
  bool supports_double_threadsize;
  bool supports_multiview_mask;
  bool tess_use_shared;
  uint8_t gmem_ccu_color_cache_fraction;
  uint8_t gmem_ccu_depth_cache_fraction;
  uint32_t instr_cache_size;
  uint32_t line_width_max;   // thousandths
  uint32_t line_width_min;   // thousandths
  uint32_t max_draw_states;
  uint32_t max_sets;
  uint32_t max_storage_buffer_range_bytes;
  uint32_t max_texel_buffer_range_elements;
  uint32_t num_xfb_streams;
  uint32_t prim_alloc_threshold;
  uint32_t reg_size_vec4;
  uint32_t sysmem_per_ccu_color_cache_size;
  uint32_t sysmem_per_ccu_depth_cache_size;
  uint32_t vs_max_inputs_count;
};
inline constexpr DeviceProperties kDeviceProperties[] = {
    {false, false, false, true, true, false, true, false, true, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, true, true, false, false, false, true, false, false, true, true, false, false, false, false, false, 1, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 1, 7, 48, 8192, 8192, 16},
    {false, false, false, true, true, false, true, false, true, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, true, true, false, false, false, true, false, false, true, true, false, false, false, false, false, 1, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 1, 7, 32, 8192, 8192, 16},
    {true, false, false, true, true, false, true, true, true, false, false, false, true, false, true, true, false, false, false, false, false, false, false, false, false, false, false, true, false, false, false, false, false, false, false, true, true, false, false, false, true, false, false, true, true, false, false, true, false, false, 2, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 96, 65536, 65536, 32},
    {false, false, false, true, false, false, true, true, true, false, false, false, true, false, true, true, false, false, false, false, false, false, false, false, false, false, false, true, false, false, false, false, false, false, false, true, false, false, false, false, false, false, false, true, true, false, false, true, false, false, 2, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 96, 65536, 65536, 32},
    {false, false, false, false, false, true, false, true, true, true, false, true, true, false, true, true, false, false, false, true, true, false, true, true, true, false, true, true, true, false, true, false, true, false, true, false, false, false, false, true, false, false, false, true, true, true, true, true, true, true, 2, 2, 127, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 64, 65536, 65536, 32},
    {false, false, false, true, true, false, true, true, true, false, false, false, true, false, true, true, false, false, false, false, false, false, false, false, false, false, false, true, false, false, false, false, false, false, false, true, true, false, false, false, true, false, true, true, true, false, false, true, false, false, 2, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 96, 65536, 65536, 32},
    {false, false, true, true, true, false, false, true, true, false, false, false, true, false, true, true, false, false, false, false, false, false, false, false, false, false, false, true, false, false, false, false, false, false, true, true, true, false, false, false, true, false, false, true, true, false, false, true, true, false, 2, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 96, 65536, 65536, 32},
    {false, false, true, true, true, false, false, true, true, false, false, false, true, false, true, true, false, false, false, false, false, false, false, false, false, false, false, true, false, false, false, false, false, false, true, true, true, false, false, false, true, false, false, true, true, false, false, true, true, false, 2, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 96, 65536, 65536, 32},
    {false, false, false, false, false, true, false, true, true, true, false, true, true, false, true, true, false, false, false, true, true, false, true, true, true, false, true, true, true, false, true, false, true, false, true, false, false, false, true, true, false, false, false, true, true, true, true, true, true, true, 2, 2, 127, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 64, 65536, 65536, 32},
    {false, false, false, false, false, true, false, true, false, true, true, false, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, false, false, false, false, true, false, true, false, false, true, true, true, true, true, true, 2, 2, 127, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 64, 65536, 65536, 32},
    {false, false, false, false, false, true, false, true, false, true, true, false, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, false, false, false, false, true, false, true, false, false, true, true, true, true, true, true, 2, 2, 127, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 64, 65536, 65536, 32},
    {false, false, false, false, false, true, false, true, false, true, true, false, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, false, false, false, false, true, false, true, false, false, true, true, true, true, true, true, 2, 2, 127, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 64, 65536, 65536, 32},
    {false, true, false, false, false, true, false, true, false, true, true, false, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, false, false, false, false, true, false, true, false, false, true, true, true, true, true, true, 2, 2, 127, 1000, 1000, 32, 5, 134217728, 134217728, 4, 7, 64, 65536, 65536, 32},
    {false, false, false, true, false, false, true, false, false, false, false, false, false, false, true, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, true, false, true, false, false, false, false, false, true, true, false, true, true, false, false, 1, 2, 64, 1000, 1000, 32, 5, 134217728, 134217728, 1, 1, 64, 8192, 8192, 16},
};
static_assert(sizeof(kDeviceProperties) / sizeof(kDeviceProperties[0]) == sizeof(kDeviceTable) / sizeof(kDeviceTable[0]));

// The "magic" register values user space writes once per command stream (section 3), per device-table row.
struct MagicRegister {
  uint32_t offset;
  uint32_t value;
};
struct MagicSet {
  ArrayView<const DeviceMatcher> matchers;
  ArrayView<const MagicRegister> registers;
};
inline constexpr DeviceMatcher kMagic0Matchers[] = {
    {605, 0, ""},
    {610, 0, ""},
};
inline constexpr MagicRegister kMagic0Registers[] = {{0x09804, 0x0000000f}, {0x09805, 0x00000000}, {0x0a0f8, 0x00000000}, {0x0b600, 0x00000000}, {0x08600, 0x00000000}, {0x0ae03, 0x00000000}, {0x0ae00, 0x00000000}, {0x0be04, 0x00000000}, {0x09600, 0x00000000}, {0x00e12, 0x10000000}, {0x08e01, 0x00000001}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic1Matchers[] = {
    {608, 0, ""},
    {612, 0, ""},
    {613, 0, ""},
};
inline constexpr MagicRegister kMagic1Registers[] = {{0x09804, 0x0000000f}, {0x09805, 0x00000000}, {0x0a0f8, 0x00000000}, {0x0b600, 0x00000000}, {0x08600, 0x00000000}, {0x0ae03, 0x00000000}, {0x0ae00, 0x00000000}, {0x0be04, 0x00000000}, {0x09600, 0x00000000}, {0x00e12, 0x10000000}, {0x08e01, 0x00000001}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic2Matchers[] = {
    {615, 0, ""},
    {616, 0, ""},
    {618, 0, ""},
    {619, 0, ""},
};
inline constexpr MagicRegister kMagic2Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000000}, {0x0a0f8, 0x00000000}, {0x0b600, 0x00108000}, {0x08600, 0x00000880}, {0x0ae03, 0x00000430}, {0x0ae00, 0x00000000}, {0x0be04, 0x00080000}, {0x09600, 0x00000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000001}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic3Matchers[] = {
    {620, 0, ""},
};
inline constexpr MagicRegister kMagic3Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000000}, {0x0a0f8, 0x00000000}, {0x0b600, 0x01008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00000400}, {0x0ae00, 0x01000000}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000000}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic4Matchers[] = {
    {0, 0xffff06020100ull, "FD621"},
    {0, 0xffff06020300ull, "Adreno623"},
};
inline constexpr MagicRegister kMagic4Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000000}, {0x0a0f8, 0x00000000}, {0x0b600, 0x01008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001400}, {0x0ae00, 0x03000000}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000000}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic5Matchers[] = {
    {630, 0, ""},
};
inline constexpr MagicRegister kMagic5Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000001}, {0x0a0f8, 0x00000001}, {0x0b600, 0x00108000}, {0x08600, 0x00000880}, {0x0ae03, 0x00001430}, {0x0ae00, 0x00000000}, {0x0be04, 0x00080000}, {0x09600, 0x00000000}, {0x00e12, 0x10000001}, {0x08e01, 0x00000001}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic6Matchers[] = {
    {640, 0, ""},
};
inline constexpr MagicRegister kMagic6Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000001}, {0x0a0f8, 0x00000001}, {0x0b600, 0x00008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00000420}, {0x0ae00, 0x00000000}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000001}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic7Matchers[] = {
    {680, 0, ""},
};
inline constexpr MagicRegister kMagic7Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000003}, {0x0a0f8, 0x00000003}, {0x0b600, 0x00108000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001430}, {0x0ae00, 0x00000000}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000001}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic8Matchers[] = {
    {650, 0, ""},
};
inline constexpr MagicRegister kMagic8Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000002}, {0x0a0f8, 0x00000002}, {0x0b600, 0x01008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001400}, {0x0ae00, 0x01000000}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000000}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic9Matchers[] = {
    {0, 0x00be06030500ull, "Adreno 8c Gen 3"},
    {0, 0x007506030500ull, "Adreno 7c+ Gen 3"},
    {0, 0x006006030500ull, "Adreno 7c+ Gen 3 Lite"},
    {0, 0x00ac06030500ull, "FD643"},
    {0, 0xffff06030500ull, "Adreno 7c+ Gen 3"},
};
inline constexpr MagicRegister kMagic9Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000001}, {0x0a0f8, 0x00000001}, {0x0b600, 0x05008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001400}, {0x0ae00, 0x00000006}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000000}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic10Matchers[] = {
    {660, 0, ""},
};
inline constexpr MagicRegister kMagic10Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000002}, {0x0a0f8, 0x00000002}, {0x0b600, 0x05008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001400}, {0x0ae00, 0x01000000}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000000}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic11Matchers[] = {
    {0, 0x000006060201ull, "FD644"},
    {0, 0xffff06060300ull, "FD663"},
};
inline constexpr MagicRegister kMagic11Registers[] = {{0x09804, 0x0000001f}, {0x09805, 0x00000002}, {0x0a0f8, 0x00000002}, {0x0b600, 0x05008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001400}, {0x0ae00, 0x00000006}, {0x0be04, 0x00000000}, {0x09600, 0x02000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000000}, {0x08e04, 0x04100000}};
inline constexpr DeviceMatcher kMagic12Matchers[] = {
    {690, 0, ""},
    {0, 0xffff06090000ull, "FD690"},
};
inline constexpr MagicRegister kMagic12Registers[] = {{0x0aaf2, 0x00c00000}, {0x09804, 0x0000001f}, {0x09805, 0x00000007}, {0x0a0f8, 0x00000007}, {0x0b600, 0x04c00000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001400}, {0x0ae00, 0x01200000}, {0x0be04, 0x00000000}, {0x09600, 0x02000400}, {0x00e12, 0x00000001}, {0x08e01, 0x00000000}, {0x08e04, 0x00100000}};
inline constexpr DeviceMatcher kMagic13Matchers[] = {
    {702, 0, ""},
    {0, 0x00b207000200ull, "FD702"},
    {0, 0xffff07000200ull, "FD702"},
    {0, 0xffff07000400ull, "Adreno (TM) 704"},
};
inline constexpr MagicRegister kMagic13Registers[] = {{0x09804, 0x0000000f}, {0x09805, 0x00000000}, {0x0a0f8, 0x00000000}, {0x0b600, 0x00008000}, {0x08600, 0x00000000}, {0x0ae03, 0x00001400}, {0x0ae00, 0x00000000}, {0x0be04, 0x02000000}, {0x09600, 0x00000000}, {0x00e12, 0x00000001}, {0x08e01, 0x00000001}, {0x08e04, 0x00100000}};
inline constexpr MagicSet kMagicSets[] = {
    {ArrayView<const DeviceMatcher>(kMagic0Matchers), ArrayView<const MagicRegister>(kMagic0Registers)},
    {ArrayView<const DeviceMatcher>(kMagic1Matchers), ArrayView<const MagicRegister>(kMagic1Registers)},
    {ArrayView<const DeviceMatcher>(kMagic2Matchers), ArrayView<const MagicRegister>(kMagic2Registers)},
    {ArrayView<const DeviceMatcher>(kMagic3Matchers), ArrayView<const MagicRegister>(kMagic3Registers)},
    {ArrayView<const DeviceMatcher>(kMagic4Matchers), ArrayView<const MagicRegister>(kMagic4Registers)},
    {ArrayView<const DeviceMatcher>(kMagic5Matchers), ArrayView<const MagicRegister>(kMagic5Registers)},
    {ArrayView<const DeviceMatcher>(kMagic6Matchers), ArrayView<const MagicRegister>(kMagic6Registers)},
    {ArrayView<const DeviceMatcher>(kMagic7Matchers), ArrayView<const MagicRegister>(kMagic7Registers)},
    {ArrayView<const DeviceMatcher>(kMagic8Matchers), ArrayView<const MagicRegister>(kMagic8Registers)},
    {ArrayView<const DeviceMatcher>(kMagic9Matchers), ArrayView<const MagicRegister>(kMagic9Registers)},
    {ArrayView<const DeviceMatcher>(kMagic10Matchers), ArrayView<const MagicRegister>(kMagic10Registers)},
    {ArrayView<const DeviceMatcher>(kMagic11Matchers), ArrayView<const MagicRegister>(kMagic11Registers)},
    {ArrayView<const DeviceMatcher>(kMagic12Matchers), ArrayView<const MagicRegister>(kMagic12Registers)},
    {ArrayView<const DeviceMatcher>(kMagic13Matchers), ArrayView<const MagicRegister>(kMagic13Registers)},
};

// ---- Section 4: UBWC per SoC. version 0: no UBWC (A702 / A704).
inline constexpr uint32_t kUbwcFlagDisableSwizzleLevel2 = 1u << 0;
struct UbwcSocRow {
  const char* soc;          // machine compatible
  const char* gpu;          // the GPU column, as written
  uint32_t version;
  uint8_t highest_bank_bit;
  uint32_t flags;
};
inline constexpr UbwcSocRow kUbwcSocs[] = {
    {"qcom,qcm2290", "07000200", 0x00000000, 15, 0},
    {"qcom,qcm6490", "635.0", 0x30010000, 14, 0},
    {"qcom,qcs8300", "623.0", 0x40000000, 16, 0},
    {"qcom,sa8155p", "640.1", 0x30000000, 15, 0},
    {"qcom,sa8540p", "690.0", 0x40000000, 16, 0},
    {"qcom,sa8775p", "663.0", 0x40000000, 13, 1},
    {"qcom,sar2130p", "621.0", 0x30010000, 13, 0},
    {"qcom,sc7180", "618.0", 0x20000000, 14, 0},
    {"qcom,sc7280", "635.0", 0x30010000, 14, 0},
    {"qcom,sc8180x", "680.1", 0x30010000, 16, 0},
    {"qcom,sc8280xp", "690.0", 0x40000000, 16, 0},
    {"qcom,sdm670", "615.0", 0x20000000, 14, 0},
    {"qcom,sdm845", "630.2", 0x20000000, 15, 0},
    {"qcom,shikra", "07000400", 0x00000000, 15, 0},
    {"qcom,sm4250", "610.0", 0x10000000, 14, 0},
    {"qcom,sm6115", "610.0", 0x10000000, 14, 0},
    {"qcom,sm6125", "(A610; named in the kernel catalog, no GPU node in the trees)", 0x10000000, 14, 0},
    {"qcom,sm6150", "612.0", 0x20000000, 14, 0},
    {"qcom,sm6350", "619.0", 0x20000000, 14, 0},
    {"qcom,sm6375", "(A619, chip id 0x06010901 from the kernel catalog machine match; no GPU node in the trees)", 0x20000000, 14, 0},
    {"qcom,sm7125", "618.0", 0x20000000, 14, 0},
    {"qcom,sm7150", "(A618, chip id 0x06010800 from the kernel catalog machine match)", 0x20000000, 14, 0},
    {"qcom,sm7225", "619.0", 0x20000000, 14, 0},
    {"qcom,sm7325", "635.0", 0x30010000, 14, 0},
    {"qcom,sm8150", "640.1", 0x30000000, 15, 0},
    {"qcom,sm8250", "650.2", 0x40000000, 16, 0},
    {"qcom,sm8350", "660.1", 0x40000000, 16, 0},
};

}  // namespace hardware::adreno_a6xx::tables
