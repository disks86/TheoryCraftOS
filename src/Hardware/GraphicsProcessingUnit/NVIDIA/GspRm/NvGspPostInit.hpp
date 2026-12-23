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

// The end of the boot (docs/Hardware/Nvidia/GspRm.md sections 7.2 step 8, 7.3 step 7, 7.5 steps 1 to 4, 9.4): servicing the message queue
// until GSP_INIT_DONE (the sequencer runs on the way through NvGspEventRouter), GET_GSP_STATIC_INFO in both layouts, the 570.144 GPC/TPC and
// memory-system queries, the RM interrupt table with the GSP's own stall vector, and the IRQSCLR write. Step 5 (freeing the boot-only
// memory) belongs to the owner of that memory, step 6 (the host's RM objects) to the object layer. Every reply is untrusted.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspEvents.hpp"

namespace hardware::nv_gsp {

inline constexpr uint32_t kMaxFbRegions = 16;
inline constexpr uint32_t kMaxGpcs = 32;
inline constexpr uint32_t kMaxIntrEntries = 128;
inline constexpr uint64_t kInitDoneTimeoutUs = 5'000'000;   // 6: 5 s (nova)

struct NvGspFbRegion {
  uint64_t base = 0, limit = 0, reserved = 0;
  uint32_t performance = 0;
  bool compressed = false, iso = false, protected_region = false;
  bool usable() const { return reserved == 0 && !protected_region; }   // 7.5 step 1
};

struct NvGspStaticInfo {
  uint32_t internal_client = 0, internal_device = 0, internal_subdevice = 0;
  uint64_t bar1_pde_base = 0, bar2_pde_base = 0;
  uint32_t region_count = 0;
  NvGspFbRegion regions[kMaxFbRegions];
  uint64_t fb_length = 0;
  uint32_t l2_cache_size = 0;
  uint8_t gr_caps[23] = {};
  char gpu_name[65] = {};                // gpuNameString, terminated
  uint64_t displayless_max_pixels = 0;
  bool split_vas = false;                // bSplitVasBetweenServerClientRm
  // GPC/TPC: from the structure on 535.113.01, from the two control calls on 570.144 (7.5 step 2).
  uint32_t gpc_mask = 0;
  uint32_t tpc_mask[kMaxGpcs] = {};

  // The bytes of the usable regions (neither reserved nor protected), limits inclusive.
  [[nodiscard]] uint64_t usable_vram() const;
};
// Decodes GspStaticConfigInfo of the version. False when the reply is shorter than the structure or a region count or region is invalid.
[[nodiscard]] bool nv_gsp_parse_static_info(NvGspVersion version, ConstByteView reply, NvGspStaticInfo* out);

struct NvGspMemsysConfig {
  bool one_to_one_comptag = false, one_to_four_comptag = false, raw_mode_comptag = false, disable_compbit_backing = false;
  bool disable_post_l2_compression = false, ecc_fbpa = false, l2_prefill = false, fbpa_present = false;
  uint64_t l2_cache_size = 0;
  uint32_t compr_page_size = 0, compr_page_shift = 0, ram_type = 0, ltc_count = 0, lts_per_ltc = 0;
};
[[nodiscard]] bool nv_gsp_parse_memsys_config(ConstByteView params, NvGspMemsysConfig* out);

struct NvGspIntrEntry {
  uint16_t engine = 0;   // MC_ENGINE_IDX_* of the bound version
  uint32_t pmc_mask = 0, stall = 0, nonstall = 0;
};
struct NvGspIntrTable {
  uint32_t count = 0;
  NvGspIntrEntry entries[kMaxIntrEntries];
};
[[nodiscard]] bool nv_gsp_parse_intr_table(ConstByteView params, NvGspIntrTable* out);
// The GSP's stall vector (MC_ENGINE_IDX_GSP of the version: 0x31 in 535.113.01, 0x32 in 570.144).
[[nodiscard]] bool nv_gsp_find_gsp_vector(NvGspVersion version, const NvGspIntrTable& table, uint32_t* vector);

enum class NvGspPostInitStep : uint8_t { None, InitDone, StaticInfo, GpcInfo, TpcInfo, Memsys, IntrTable };
[[nodiscard]] const char* nv_gsp_post_init_step_name(NvGspPostInitStep step);

enum class NvGspPostInitStatus : uint8_t {
  Ok,
  Rpc,               // the RPC engine failed (`rpc`); an RM status is mapped into it (`rm_status`)
  BadReply,          // a reply that does not decode (short, a count out of range)
  Timeout,           // no INIT_DONE in time
  SequencerFailed,   // the CPU sequencer failed (`sequencer`): GSP-RM will not finish its boot
};
[[nodiscard]] const char* nv_gsp_post_init_status_name(NvGspPostInitStatus status);

struct NvGspPostInitResult {
  NvGspPostInitStatus status = NvGspPostInitStatus::Ok;
  NvGspRpcStatus rpc = NvGspRpcStatus::Ok;
  uint32_t rm_status = 0;
  NvGspSequencerStatus sequencer = NvGspSequencerStatus::Ok;
  NvGspPostInitStep failed = NvGspPostInitStep::None;
  bool ok() const { return status == NvGspPostInitStatus::Ok; }
};

struct NvGspPostInitInfo {
  NvGspStaticInfo static_info;
  bool memsys_valid = false;      // 570.144
  NvGspMemsysConfig memsys;
  NvGspIntrTable intr;
  uint32_t gsp_vector = 0;
  bool gsp_vector_valid = false;
  // 570.144 (8.5.3): `fwWprLayoutOffset` of the static info, the non-WPR heap and FRTS offsets the FMC (or the booter) chose.
  bool fw_wpr_layout_valid = false;
  uint64_t fw_non_wpr_heap_offset = 0, fw_frts_offset = 0;
};

// Drains the message queue every poll interval until the router has seen INIT_DONE (`timeout_us`) or the sequencer failed.
[[nodiscard]] NvGspPostInitResult nv_gsp_wait_init_done(NvGspRpc& rpc, NvGspEventRouter& router, driver::ITimeSource& time,
                                                        uint64_t timeout_us = kInitDoneTimeoutUs);
// 7.5 steps 1 to 4 (the INIT_DONE wait first). `out` is large (the interrupt table): the caller keeps it in its device object.
[[nodiscard]] NvGspPostInitResult nv_gsp_post_init(NvGspRpc& rpc, NvGspEventRouter& router, NvGspFalcon& gsp, driver::ITimeSource& time,
                                                   NvGspPostInitInfo* out);

}  // namespace hardware::nv_gsp
