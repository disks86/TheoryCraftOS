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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRayTracing.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint64_t kUpperHalf = 0xFFFF000000000000ull;

// A canonical address: below 2^48, or an upper-half address whose bits 63:48 are all set together with bit 47.
constexpr bool canonical(uint64_t address) {
  return address < kAddressLimit || ((address & kUpperHalf) == kUpperHalf && (address >> 47 & 1u) != 0);
}

}  // namespace

bool pack_bvh_descriptor(const BvhDescriptor& d, ArrayView<uint32_t> out) {
  if (d.base_address >= kAddressLimit || (d.base_address & 0xFF) != 0 || d.box_growing_ulps > 0xFF || d.size > kBvhMaxSize ||
      d.llc_noalloc > 3 || out.size() < kBvhDescriptorDwords) [[unlikely]] {
    return false;
  }
  const uint64_t base = d.base_address >> 8;   // 40 bits
  out[0] = static_cast<uint32_t>(base);
  out[1] = static_cast<uint32_t>(base >> 32) | d.box_growing_ulps << 23 | uint32_t{d.box_sort} << 31;
  out[2] = static_cast<uint32_t>(d.size);
  out[3] = static_cast<uint32_t>(d.size >> 32) | uint32_t{d.triangle_barycentrics} << 24 | d.llc_noalloc << 25 |
           uint32_t{d.big_page} << 27 | kBvhDescriptorType << 28;
  return true;
}

Optional<uint64_t> bvh_node_pointer64(uint64_t node_address, BvhNodeType type) {
  if (!canonical(node_address) || (node_address & 63) != 0 || static_cast<uint32_t>(type) > 7) [[unlikely]] return {};
  return (node_address & (kAddressLimit - 1)) >> 3 | static_cast<uint64_t>(type);
}

Optional<uint32_t> bvh_node_pointer32(uint64_t base_address, uint64_t node_address, BvhNodeType type) {
  if (node_address < base_address || (node_address & 63) != 0 || static_cast<uint32_t>(type) > 7) [[unlikely]] return {};
  const uint64_t pointer = (node_address - base_address) >> 3 | static_cast<uint64_t>(type);
  if (pointer >= kBvhInvalidNode) [[unlikely]] return {};   // the offset does not fit (0xFFFFFFFF is the invalid pointer)
  return static_cast<uint32_t>(pointer);
}

uint64_t bvh_node_address(uint64_t pointer) {
  const uint64_t address = (pointer & ~uint64_t{7}) << 3;
  const uint64_t low = address & (kAddressLimit - 1);
  return (low >> 47 & 1u) != 0 ? low | kUpperHalf : low;
}

bool write_bvh_box32(const BvhBox32& n, ArrayView<uint32_t> out) {
  if (out.size() < kBvhBox32Dwords) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) out[i] = n.children[i];
  for (uint32_t c = 0; c < 4; ++c) {
    for (uint32_t k = 0; k < 6; ++k) out[4 + c * 6 + k] = n.bounds[c][k];
  }
  out[28] = n.flags;
  out[29] = out[30] = out[31] = 0;
  return true;
}

bool write_bvh_box16(const BvhBox16& n, ArrayView<uint32_t> out) {
  if (out.size() < kBvhBox16Dwords) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) out[i] = n.children[i];
  // 4 x 6 halves = 12 dwords, two halves per dword, low half first.
  for (uint32_t h = 0; h < 24; h += 2) {
    const uint32_t lo = n.bounds[h / 6][h % 6], hi = n.bounds[(h + 1) / 6][(h + 1) % 6];
    out[4 + h / 2] = lo | hi << 16;
  }
  return true;
}

bool write_bvh_triangle(const BvhTriangle& n, ArrayView<uint32_t> out) {
  if (out.size() < kBvhTriangleDwords || n.geometry_id > 0x0FFFFFFFu || n.geometry_flags > 0xF) [[unlikely]] return false;
  for (uint32_t v = 0; v < 3; ++v) {
    for (uint32_t k = 0; k < 3; ++k) out[v * 3 + k] = n.vertices[v][k];
  }
  out[9] = out[10] = out[11] = 0;
  out[12] = n.triangle_id;
  out[13] = n.geometry_id | n.geometry_flags << 28;
  out[14] = 0;
  out[15] = n.id;
  return true;
}

BvhTriangleResult bvh_triangle_result(const uint32_t (&w)[4], bool barycentrics) {
  BvhTriangleResult r;
  r.t_num = w[0];
  r.t_denom = w[1];
  if (barycentrics) {
    r.i_num = w[2];
    r.j_num = w[3];
  } else {
    r.triangle_id = w[2];
    r.hit = w[3] != 0;
  }
  return r;
}

bool bvh_intersect_args(const BvhIntersect& in, amd_isa::Mimg* op, amd_isa::ImageArgs* args) {
  if (in.vaddr.size() != bvh_address_vgprs(in.bvh64, in.a16) || in.vdata.kind != amd_isa::OperandKind::Vgpr || (in.srsrc & 3) != 0)
      [[unlikely]] {
    return false;
  }
  for (const amd_isa::Operand& v : in.vaddr) {
    if (v.kind != amd_isa::OperandKind::Vgpr) [[unlikely]] return false;
  }
  amd_isa::ImageArgs a;
  a.vdata = in.vdata;
  a.vaddr = in.vaddr;
  a.srsrc = in.srsrc;
  a.ssamp = 0;
  a.dmask = 0xF;
  a.dim = 0;
  a.unrm = true;
  a.r128 = true;
  a.a16 = in.a16;
  a.d16 = false;
  a.tfe = false;
  a.lwe = false;
  *op = in.bvh64 ? amd_isa::Mimg::image_bvh64_intersect_ray : amd_isa::Mimg::image_bvh_intersect_ray;
  *args = a;
  return true;
}

}  // namespace hardware::amd_navi2x
