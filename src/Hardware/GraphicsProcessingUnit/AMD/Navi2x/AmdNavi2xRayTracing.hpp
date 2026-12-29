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

// Ray-tracing hardware of GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.10, "RT 1.1"): the 4-dword BVH resource descriptor (with the MALL
// LLC_NOALLOC and big-page bits of 11.5), node pointers (8-byte units with the node type in the low 3 bits, 64-bit pointers turned back
// into sign-extended addresses), the node layouts the hardware reads (box with 32-bit and 16-bit bounds, triangle), the result words of
// the two triangle return modes, and the operands of IMAGE_BVH_INTERSECT_RAY / IMAGE_BVH64_INTERSECT_RAY (MIMG opcodes 0xE6 / 0xE7 on
// GFX10.3) as the GcnShaderIsa unit's assembler takes them. Floats cross every interface as IEEE bit patterns (no floating point in
// kernel code). Pure functions of their arguments.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kBvhDescriptorDwords = 4;
inline constexpr uint32_t kBvhInvalidNode = 0xFFFFFFFFu;
inline constexpr uint32_t kBvhDescriptorType = 8;
inline constexpr uint64_t kBvhMaxSize = (1ull << 42) - 1;   // "all memory" (the Vulkan driver's value)
inline constexpr uint8_t kBvhIntersectRayOpcode = 0xE6, kBvh64IntersectRayOpcode = 0xE7;

// Node types the hardware understands (6 and 7 are driver conventions the shader handles itself, never passed to the instruction).
enum class BvhNodeType : uint8_t { kTriangle = 0, kBox16 = 4, kBox32 = 5, kInstance = 6, kProcedural = 7 };
inline constexpr bool bvh_node_type_hardware(BvhNodeType t) {
  return t == BvhNodeType::kTriangle || t == BvhNodeType::kBox16 || t == BvhNodeType::kBox32;
}

struct BvhDescriptor {
  uint64_t base_address = 0;        // 256-byte aligned, below 2^48 (0 with 64-bit node pointers covers all memory)
  uint32_t box_growing_ulps = 0;    // 8 bits
  bool box_sort = false;            // return the children of a box sorted by distance
  uint64_t size = kBvhMaxSize;      // node count - 1, 42 bits
  bool triangle_barycentrics = true;   // return mode 1 {t_num, t_denom, i_num, j_num}; false: {t_num, t_denom, triangle_id, hit_status}
  uint32_t llc_noalloc = 0;         // 2 bits (11.5)
  bool big_page = false;            // only when every page of the BVH is at least 64 KiB (11.5)
};
[[nodiscard]] bool pack_bvh_descriptor(const BvhDescriptor& d, ArrayView<uint32_t> out);

// A 64-bit node pointer: (node byte address >> 3) | type. The node must be 64-byte aligned and below 2^48 (or a sign-extended upper-half
// address). Empty otherwise.
[[nodiscard]] Optional<uint64_t> bvh_node_pointer64(uint64_t node_address, BvhNodeType type);
// A 32-bit node index relative to the descriptor's base (IMAGE_BVH_INTERSECT_RAY). Empty when the offset does not fit.
[[nodiscard]] Optional<uint32_t> bvh_node_pointer32(uint64_t base_address, uint64_t node_address, BvhNodeType type);
// The address and type of a 64-bit pointer: type bits cleared, << 3, sign-extended from bit 47.
uint64_t bvh_node_address(uint64_t pointer);
inline BvhNodeType bvh_node_type(uint64_t pointer) { return static_cast<BvhNodeType>(pointer & 7u); }

// Node layouts (little-endian dwords). Unused children hold kBvhInvalidNode.
inline constexpr uint32_t kBvhBox32Dwords = 32, kBvhBox16Dwords = 16, kBvhTriangleDwords = 16;
struct BvhBox32 {
  uint32_t children[4] = {kBvhInvalidNode, kBvhInvalidNode, kBvhInvalidNode, kBvhInvalidNode};
  uint32_t bounds[4][6] = {};       // per child: min x, y, z, max x, y, z (float bits)
  uint32_t flags = 0;               // driver use
};
struct BvhBox16 {
  uint32_t children[4] = {kBvhInvalidNode, kBvhInvalidNode, kBvhInvalidNode, kBvhInvalidNode};
  uint16_t bounds[4][6] = {};       // per child: min x, y, z, max x, y, z (half-float bits)
};
struct BvhTriangle {
  uint32_t vertices[3][3] = {};     // x, y, z per vertex (float bits)
  uint32_t triangle_id = 0;         // byte 48
  uint32_t geometry_id = 0;         // byte 52 bits 27:0
  uint32_t geometry_flags = 0;      // byte 52 bits 31:28
  uint32_t id = 0;                  // byte 60
};
[[nodiscard]] bool write_bvh_box32(const BvhBox32& node, ArrayView<uint32_t> out);
[[nodiscard]] bool write_bvh_box16(const BvhBox16& node, ArrayView<uint32_t> out);
[[nodiscard]] bool write_bvh_triangle(const BvhTriangle& node, ArrayView<uint32_t> out);

// The four result dwords of a triangle node.
struct BvhTriangleResult {
  uint32_t t_num = 0, t_denom = 0;  // float bits: t = t_num / t_denom; front facing when t_denom > 0
  uint32_t i_num = 0, j_num = 0;    // mode 1: barycentrics (/ t_denom)
  uint32_t triangle_id = 0;         // mode 0
  bool hit = false;                 // mode 0: hit_status
};
BvhTriangleResult bvh_triangle_result(const uint32_t (&words)[4], bool barycentrics);

// The operands of an intersect instruction (11.10): DMASK 0xF, D16 0, R128 1, UNRM 1, DIM 0 (1D), LWE 0, TFE 0, SSAMP 0; address VGPRs in
// order node pointer (1 or 2), extent, origin xyz, direction xyz, inverse direction xyz: 11 / 12 VGPRs, or 8 / 9 with A16 (direction and
// inverse direction as packed halves). Any VGPRs may be given (the NSA form is chosen when they are not consecutive).
struct BvhIntersect {
  bool bvh64 = false;
  bool a16 = false;
  amd_isa::Operand vdata;                   // the first of four result VGPRs
  ArrayView<const amd_isa::Operand> vaddr;  // the address VGPRs, in order
  uint32_t srsrc = 0;                       // the first SGPR of the BVH descriptor (a multiple of 4)
};
// The number of address VGPRs the form takes.
constexpr uint32_t bvh_address_vgprs(bool bvh64, bool a16) { return (a16 ? 8u : 11u) + (bvh64 ? 1u : 0u); }
// The opcode and arguments for AmdIsaAssembler::mimg; false for a wrong operand count, a non-VGPR operand or an unaligned SGPR.
[[nodiscard]] bool bvh_intersect_args(const BvhIntersect& in, amd_isa::Mimg* op, amd_isa::ImageArgs* args);

}  // namespace hardware::amd_navi2x
