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

// The load/store controller (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.5, the Opcodes companion's LSC enumerations; checklist item
// G8): the 32-bit descriptor of Gen12.5 and later with its message and response lengths, the extended descriptor of each address type
// (flat, BTI, BSS/SS with the Xe2 base-offset immediate, 2D block), fences with Wa_14012437816, transposed block access, scratch as a
// surface, and the Xe3P 64-bit descriptors of SENDG (load/store/atomic, typed, 2D block, fence). The SFIDs are UGM 15, TGM 13, SLM 14,
// and from Xe2 URB 6 (IntelEuUrb builds the URB form on top of this).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

namespace hardware::intel_eu {

// --- Opcode properties ------------------------------------------------------------------------------------------------------------------

enum class LscOpClass : uint8_t { Load, Store, LoadCmask, StoreCmask, Atomic, Fence, Block2dLoad, Block2dStore, LoadStatus, StateInfo, Other };
// The class of an opcode on `g`, or empty for an opcode the generation does not have (0x28 to 0x2A from Xe2; the IGA-only opcodes whose
// payload the document does not give are `Other`).
[[nodiscard]] Optional<LscOpClass> lsc_op_class(Generation g, uint8_t opcode);
// Atomic operand vectors: 0 for increment, decrement and atomic load; 2 for the compare-exchanges; 1 otherwise. Empty for a non-atomic.
[[nodiscard]] Optional<uint8_t> lsc_atomic_operands(uint8_t opcode);
// The vector size code of n elements per address (1, 2, 3, 4, 8, 16, 32, 64), and back.
[[nodiscard]] Optional<uint8_t> lsc_vector_code(uint32_t elements);
uint32_t lsc_vector_elements(uint8_t code);
// Bytes of one data lane in the registers (D8U32, D16U32 and D16BF32 use 32-bit lanes); 0 for an unknown code.
uint32_t lsc_data_lane_bytes(uint8_t data_size);
// Bytes of one address: A16 2, A32 4, A64 8; 0 for an unknown code.
uint32_t lsc_address_bytes(uint8_t addr_size);
// Whether a cache-control code exists on `g` for a load (or a store/atomic): Gen12.5 the 3-bit table, Xe2 and later the 4-bit table.
bool lsc_cache_valid(Generation g, bool store, uint8_t cache);

// --- The 32-bit descriptor (Gen12.5 and later) -------------------------------------------------------------------------------------------

struct LscMessage {
  uint8_t sfid = enums::kSfidUgm;     // UGM, TGM, SLM; URB from Xe2
  uint8_t opcode = enums::kLscOpLoad;
  uint8_t addr_size = enums::kLscAddrSizeA32;
  uint8_t data_size = enums::kLscDataSizeD32;
  uint32_t elements = 1;              // vector size: 1, 2, 3, 4, 8, 16, 32, 64 (LOAD, STORE, atomics)
  uint8_t cmask = 0;                  // channel mask, 1 to 15 (the *_CMASK opcodes)
  bool transpose = false;             // one address, a contiguous block (LOAD and STORE only; execution size 1)
  uint8_t cache = 0;
  uint8_t surface_type = enums::kLscAddrSurftypeFlat;
  uint8_t channels = 16;              // execution size: addresses sent
  bool atomic_returns = true;         // an atomic whose result is used has a response
};

// Lengths of an LSC message (11.11.5): mlen = ceil(address bytes x channels / register bytes) (typed: U, V, R, LOD, four UD vectors);
// rlen = ceil(data lane bytes x elements x channels / register bytes) for loads and atomics that return, 0 for stores; ex_mlen the data
// payload (stores and atomic operands) in the same units. Transposed: one address, one block of elements.
struct LscLengths {
  uint8_t mlen = 0, rlen = 0, ex_mlen = 0;
  constexpr bool operator==(const LscLengths&) const = default;
};
[[nodiscard]] Optional<LscLengths> lsc_lengths(Generation g, const LscMessage& m);

// The descriptor (as a Descriptor for build_send: bits 18:0, bit 19 and bits 30:29 of the 32-bit value) with the lengths of lsc_lengths.
// Empty for what the generation or the opcode does not allow: an SFID that is not an LSC one, a transpose of anything but LOAD/STORE or
// with more than one channel, a channel mask on a non-CMASK opcode, a vector size on a CMASK opcode, an unknown cache code, a surface
// type the SFID cannot use (SLM is flat, TGM not flat, URB flat), lengths beyond the fields. The fence and the 2D block messages have
// their own builders below.
[[nodiscard]] Optional<Descriptor> lsc_descriptor(Generation g, const LscMessage& m);
// The raw 32-bit value of a descriptor built here (for the tests and for a register descriptor).
[[nodiscard]] Optional<uint32_t> lsc_descriptor_value(Generation g, const LscMessage& m);

struct LscDescriptorFields {
  uint8_t opcode = 0, addr_size = 0, data_size = 0, vector_code = 0, cmask = 0, cache = 0, surface_type = 0, mlen = 0, rlen = 0;
  bool transpose = false;
  constexpr bool operator==(const LscDescriptorFields&) const = default;
};
// The fields of a 32-bit LSC descriptor as the hardware reads them (vector code or channel mask by opcode class).
LscDescriptorFields parse_lsc_descriptor(Generation g, uint32_t desc);

// --- Fences -------------------------------------------------------------------------------------------------------------------------

struct LscFence {
  uint8_t sfid = enums::kSfidUgm;
  uint8_t scope = enums::kLscFenceThreadgroup;
  uint8_t flush = enums::kLscFlushTypeNone;
  bool route_to_lsc = false;          // bit 18, backup routing
  // Wa_14012437816 (DG2, ATS-M, ARL-U): a scope wider than local with flush type "none" uses flush type 6. The family unit knows the
  // platform and sets this.
  bool wa_14012437816 = false;
};
// mlen 1, rlen 1 (the kernel must read the response). Empty before Gen12.5, for an unknown scope or flush type, or an SFID without
// fences (URB fences on Gen12.5 use the pre-LSC URB opcode 9: IntelEuUrb).
[[nodiscard]] Optional<Descriptor> lsc_fence_descriptor(Generation g, const LscFence& f);
// The flush type the hardware gets after the workaround.
uint8_t lsc_fence_flush(const LscFence& f);

// --- 2D block messages ---------------------------------------------------------------------------------------------------------------

struct LscBlock2d {
  bool store = false;
  uint8_t data_size = enums::kLscDataSizeD32;
  bool vnni = false;                  // bit 7 (loads)
  bool transpose = false;             // bit 15
  uint8_t cache = 0;
  uint8_t mlen = 1, rlen = 0;         // the block payload's lengths are the caller's (the document gives no layout)
};
[[nodiscard]] Optional<Descriptor> lsc_block2d_descriptor(Generation g, const LscBlock2d& b);

// --- Extended descriptors ------------------------------------------------------------------------------------------------------------

// FLAT: a signed 20-bit base offset in bits 31:12 (Xe2 and later; 0 on Gen12.5), a multiple of 4.
[[nodiscard]] Optional<uint32_t> lsc_ex_flat(Generation g, int32_t base_offset);
// BTI: the binding table index in bits 31:24 and a signed 12-bit base offset in bits 23:12 (Xe2 and later; 0 on Gen12.5).
[[nodiscard]] Optional<uint32_t> lsc_ex_bti(Generation g, uint8_t binding_table_index, int32_t base_offset);
// BSS and SS take the surface state offset in a register (bits 31:6); on Xe2 and later a signed 17-bit base offset rides in the spare
// immediate bits of the instruction: offset[16:4] in bits 31:19 and offset[3:0] in bits 15:12 (SendFields::ex_desc_extra).
[[nodiscard]] Optional<uint32_t> lsc_ss_base_offset_bits(Generation g, int32_t base_offset);
// 2D block: signed 10-bit X offset in bits 21:12 and Y offset in bits 31:22.
[[nodiscard]] Optional<uint32_t> lsc_ex_block2d(Generation g, int32_t x_offset, int32_t y_offset);

// --- Code --------------------------------------------------------------------------------------------------------------------------

// The surface state offset of scratch (11.11.5): AND a0.2, r0.5, 0xfffffc00, then on Xe2 and later (or with the extended bindless
// surface offset) SHR a0.2, a0.2, 4. The SEND then takes the extended descriptor from a0.2 (address type SS, transposed accesses).
[[nodiscard]] Optional<InstructionSequence> lsc_scratch_surface_code(const DeviceTraits& device, bool extended_bindless_offset);

// --- Xe3P 64-bit descriptors (SENDG) --------------------------------------------------------------------------------------------------

struct LscDescriptor64 {
  uint8_t opcode = enums::kLscOpLoad;           // bits 5:0
  uint32_t elements = 1;                        // vector size, bits 9:7 (non-CMASK)
  bool transpose = false;                       // bit 10 (non-CMASK)
  uint8_t cmask = 0;                            // bits 10:7 (CMASK)
  uint8_t data_size = enums::kLscDataSizeD32;   // bits 13:11
  uint8_t addr_type_size = 0;                   // bits 15:14
  uint8_t cache = 0;                            // bits 19:16
  uint8_t surface_index = 0;                    // bits 26:22, stateful only
  int32_t global_offset = 0;                    // stateless: 22 bits at 43:22; stateful: 17 bits at 43:27
  uint8_t index_scale = 0;                      // bits 45:44
  constexpr bool operator==(const LscDescriptor64&) const = default;
};
// Whether `sfid` with `addr_type_size` is the stateless form (SLM, URB, UGM with a flat 64-bit base) or stateful (TGM, UGM A32 index).
bool lsc64_stateless(uint8_t sfid, uint8_t addr_type_size);
// Empty on a generation without SENDG, for an SFID/address-type combination 11.11.5 does not name, an offset outside its field, a
// surface index on a stateless message, or an index scale where data size x vector size exceeds 32 bytes.
[[nodiscard]] Optional<uint64_t> lsc_descriptor64(Generation g, uint8_t sfid, const LscDescriptor64& d);
[[nodiscard]] Optional<LscDescriptor64> parse_lsc_descriptor64(uint8_t sfid, uint64_t desc);

// Typed (TGM) fields of the 64-bit descriptor: 16-bit address input (14), 16-bit return (15), R/V/U offsets (33:30, 37:34, 41:38), and for
// quad loads and stores the surface type hint in place of the data size (13:11, 0 to 6).
struct LscTyped64 {
  uint8_t opcode = enums::kLscOpLoadCmask;
  uint8_t cmask = 0xF;
  uint8_t data_size_or_hint = 0;
  bool half_address = false, half_return = false;
  uint8_t cache = 0;
  uint8_t surface_index = 0;
  int8_t offset_r = 0, offset_v = 0, offset_u = 0;
  constexpr bool operator==(const LscTyped64&) const = default;
};
[[nodiscard]] Optional<uint64_t> lsc_typed_descriptor64(Generation g, const LscTyped64& d);
[[nodiscard]] Optional<LscTyped64> parse_lsc_typed_descriptor64(uint64_t desc);

// 2D block, 64-bit: VNNI (9), transpose (10), data size, address type (UGM: flat A64 with A64 index; TGM: stateful A32 index), cache,
// signed 12-bit X offset (33:22, elements) and Y offset (45:34, rows).
struct LscBlock2d64 {
  bool store = false;
  bool vnni = false, transpose = false;
  uint8_t data_size = enums::kLscDataSizeD32;
  uint8_t cache = 0;
  int16_t x_offset = 0, y_offset = 0;
  constexpr bool operator==(const LscBlock2d64&) const = default;
};
[[nodiscard]] Optional<uint64_t> lsc_block2d_descriptor64(Generation g, uint8_t sfid, const LscBlock2d64& d);
[[nodiscard]] Optional<LscBlock2d64> parse_lsc_block2d_descriptor64(uint8_t sfid, uint64_t desc);

// Fence, 64-bit: opcode 31, flush type in 10:8, scope in 13:11.
[[nodiscard]] Optional<uint64_t> lsc_fence_descriptor64(Generation g, const LscFence& f);

}  // namespace hardware::intel_eu
