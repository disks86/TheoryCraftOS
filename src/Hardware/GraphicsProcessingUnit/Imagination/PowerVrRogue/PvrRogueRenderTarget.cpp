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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsb.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFloat.hpp"

namespace hardware::pvr_rogue {

namespace {

constexpr uint32_t kPageBytes = 4096;            // PM physical page
constexpr uint32_t kRtcEntryBytes = 256;         // one render-target cache
constexpr uint32_t kRtcAlignment = 64;
constexpr uint32_t kTailPointerBytes = 8;
constexpr uint32_t kTpcLineBytes = 64;
constexpr uint32_t kRegionBaseAlignment = 64;    // simple internal parameter format
constexpr uint32_t kRegionStrideUnit = 4096;     // layered rendering
constexpr uint32_t kMlistEntryBytes = 4, kPmAddressSpaces = 2;
constexpr uint32_t kPtEntries = 512, kPdEntries = 512, kPcEntries = 1024;
constexpr uint64_t kMaxFreeListPages = (uint64_t{2} << 30) / kPageBytes;   // 2 GiB of 4 KiB pages per list

// The document's ISP merge constants as the nearest binary32 values (what 0.267949f and 1.732051f are), and 16.0f.
constexpr uint32_t kMergeLower = 0x3E89309C, kMergeUpper = 0x3FDDB3D9;
constexpr uint32_t kMergeScaleFactor = 16;

constexpr uint64_t div_up(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }
constexpr uint64_t round_up(uint64_t a, uint64_t b) { return div_up(a, b) * b; }
constexpr uint64_t next_pow2(uint64_t v) { return v <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(v - 1)); }

struct Decoded {
  uint32_t mant;
  int32_t exp;
};
// A positive finite binary32 as mant * 2^exp.
constexpr Decoded decode_positive(uint32_t bits) {
  const uint32_t e = (bits >> 23) & 0xFF, f = bits & 0x7FFFFF;
  return e == 0 ? Decoded{f, -149} : Decoded{f | 0x800000, static_cast<int32_t>(e) - 150};
}

// constant / size, rounded once (Mesa: a float constant divided by (float)size; sizes below 2^24 convert exactly).
bool constant_over(uint32_t constant, uint32_t size, uint32_t* out) {
  const Decoded c = decode_positive(constant);
  return f32::from_ratio(c.mant, size, c.exp, false, out);
}

// (size * 16) / (upper - lower), each step rounded once as float arithmetic does.
bool merge_scale(uint32_t size, uint32_t* out) {
  const uint32_t scaled = f32::from_uint(uint64_t{size} * kMergeScaleFactor);
  const uint32_t range = f32::sub(kMergeUpper, kMergeLower);
  const Decoded n = decode_positive(scaled), d = decode_positive(range);
  if (d.mant == 0) [[unlikely]] return false;
  return f32::from_ratio(n.mant, d.mant, n.exp - d.exp, false, out);
}

}  // namespace

bool rt_sizing(const PvrRogueDeviceInfo& info, const RtSizingArgs& args, RtSizing* out) {
  RtSizing r;
  const uint64_t tile_x = info.value(Feature::TileSizeX), tile_y = info.value(Feature::TileSizeY);
  if (tile_x == 0 || tile_y == 0 || tile_x > 256 || tile_y > 256) [[unlikely]] return false;
  if (args.width == 0 || args.height == 0 || args.layers == 0 || args.width > 65536 || args.height > 65536 || args.layers > 2048) [[unlikely]]
    return false;
  if (args.free_list_pages == 0 || args.free_list_pages > 2 * kMaxFreeListPages) [[unlikely]] return false;
  switch (args.samples) {
    case 1: r.samples_x = 1, r.samples_y = 1; break;
    case 2: r.samples_x = 1, r.samples_y = 2; break;
    case 4: r.samples_x = 2, r.samples_y = 2; break;
    case 8: r.samples_x = 2, r.samples_y = 4; break;
    default: return false;   // user space renders only 1, 2, 4 and 8 samples (section 19, "Needs a hardware test" 6)
  }
  const bool simple = info.has(Feature::SimpleInternalParameterFormat);
  const uint64_t version = info.value(Feature::SimpleParameterFormatVersion);
  const bool format2 = version == 2;
  // The simple internal parameter format is version 2 on every core the document lists.
  if (simple && !format2) [[unlikely]] return false;
  const uint32_t layers = args.layers;

  // Macrotiles (section 10, "HWRT data sets", for mtile_x1).
  const uint64_t tiles_x = div_up(args.width, tile_x), tiles_y = div_up(args.height, tile_y);
  const uint64_t mtile_x1 = simple ? div_up(tiles_x, 8) * 2 : round_up(div_up(tiles_x, 4), 4);
  const uint64_t mtile_y1 = simple ? div_up(tiles_y, 8) * 2 : round_up(div_up(tiles_y, 4), 4);
  r.mtiles_x = r.mtiles_y = (!simple || format2) ? 4 : 1;
  r.tiles_per_mtile_x = static_cast<uint32_t>(mtile_x1 * r.samples_x);
  r.tiles_per_mtile_y = static_cast<uint32_t>(mtile_y1 * r.samples_y);
  const uint64_t grid_x = uint64_t{r.mtiles_x} * r.tiles_per_mtile_x, grid_y = uint64_t{r.mtiles_y} * r.tiles_per_mtile_y;

  // Virtual heap table and render-target caches.
  uint64_t vheap = uint64_t{csb::cr::kPmVheapTableSize} * 4;
  if (layers > 1) {
    vheap = round_up(vheap, kRtcAlignment);
    const uint32_t caches = 3 + (info.has(Quirk::Brn48545) ? 1 : 0);   // TEAC, TE, VCE (+ TE)
    r.rtc_offset = static_cast<uint32_t>(vheap);
    r.rtc_bytes = caches * kRtcEntryBytes;
  }
  r.vheap_table_bytes = csb::cr::kPmVheapTableSize * 4;
  r.vheap_rtc_bytes = static_cast<uint32_t>(vheap) + r.rtc_bytes;

  // Tail-pointer cache.
  const uint64_t side = next_pow2(grid_x) > next_pow2(grid_y) ? next_pow2(grid_x) : next_pow2(grid_y);
  uint64_t tpc = side * side;
  if (format2) tpc /= 4;   // one entry per 2x2 tile group
  tpc *= kTailPointerBytes;
  if (layers > 1) {
    tpc = round_up(tpc, kPageBytes);
    if (tpc / kPageBytes > 0xFFFFFFFFu) [[unlikely]] return false;
    r.tpc_stride = static_cast<uint32_t>(tpc / kPageBytes);
    tpc *= layers;
  }
  r.tpc_size = tpc;
  r.tpc_buffer_bytes = round_up(tpc, kTpcLineBytes);

  // MMU list per RT data.
  const uint64_t pt = div_up(args.free_list_pages, kPtEntries), pd = div_up(pt, kPdEntries), pc = div_up(pd, kPcEntries);
  r.mlist_bytes = static_cast<uint32_t>(round_up((pc + pd + pt) * kPmAddressSpaces * kMlistEntryBytes, kPageBytes));

  // Macrotile array per RT data.
  r.macrotile_array_bytes = simple ? 0 : r.mtiles_x * r.mtiles_y * 8;

  // Region headers per RT data.
  const uint32_t header_bytes = (simple && format2) ? 6 : 5;
  const uint32_t group = format2 ? 2 : 1;
  uint64_t region = (grid_x / group) * (grid_y / group) * header_bytes;   // each axis divided first
  if (simple) region = round_up(region, kRegionBaseAlignment);
  if (layers > 1) region = round_up(region, kRegionStrideUnit);
  r.region_header_stride = region;
  r.region_header_bytes = region * layers;

  // The CREATE_HWRT_DATASET region-header size.
  uint64_t rgn = uint64_t{r.tiles_per_mtile_x} * r.tiles_per_mtile_y;
  if (simple) {
    rgn *= uint64_t{r.mtiles_x} * r.mtiles_y;
    if (format2) rgn /= 4;
  } else {
    rgn = div_up(rgn * header_bytes, 4);
  }
  if (rgn > 0xFFFFFFFFu) [[unlikely]] return false;
  r.rgn_header_size = static_cast<uint32_t>(rgn);

  // ISP merge values.
  r.isp_merge = args.ern42307 && !(info.has(Feature::Roguexe) && tile_x == 16);
  if (r.isp_merge) {
    const bool ok = constant_over(kMergeLower, args.width, &r.isp_merge_lower_x) && constant_over(kMergeUpper, args.width, &r.isp_merge_upper_x) &&
                    constant_over(kMergeLower, args.height, &r.isp_merge_lower_y) && constant_over(kMergeUpper, args.height, &r.isp_merge_upper_y) &&
                    merge_scale(args.width, &r.isp_merge_scale_x) && merge_scale(args.height, &r.isp_merge_scale_y);
    if (!ok) [[unlikely]] return false;
  }
  *out = r;
  return true;
}

}  // namespace hardware::pvr_rogue
