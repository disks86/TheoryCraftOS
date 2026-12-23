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
// GFX8 firmware (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 8): the file names of 8.1 (with the Polaris `_2` images and the
// MC selection), the container formats of 8.2 that the FirmwarePspSmu unit does not parse (rlc v2.0, sdma v1.0/v1.1, mc v1.0; gfx v1.0
// and smc v1.0 come from that unit), the feature gates, the SMU 7 table of contents of 8.3, the RLC save/restore list processing of
// 8.5 and the CP jump-table buffer size of 7.4.5. Everything that reads a file takes untrusted bytes and checks every offset.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// ------------------------------------------------------------------------------------------------------------------ 8.1 names

enum class Image : uint8_t { Pfp, Me, Ce, Mec, Mec2, Rlc, Sdma0, Sdma1, Mc, Count };
inline constexpr uint32_t kImageCount = static_cast<uint32_t>(Image::Count);
const char* image_suffix(Image image);   // "pfp", "me", "ce", "mec", "mec2", "rlc", "sdma", "sdma1", "mc"

// Whether the chip has the image: MEC2 not on Stoney and Topaz, SDMA1 not on Stoney, MC on Tonga, Polaris 10/11/12 (8.1) and Topaz
// (`topaz_mc.bin`, 7.8).
bool image_used(const ChipInfo& info, Image image);
// MEC2's absence is not an error (8.1).
inline bool image_optional(Image image) { return image == Image::Mec2; }

// The names to try, in order ("amdgpu/polaris10_pfp_2.bin", then "amdgpu/polaris10_pfp.bin").
struct FirmwareCandidates {
  amd_fw::FirmwareName names[2];
  uint32_t count = 0;
};
// Polaris 12 without the P23 kicker picks its MC image from MC_IO_DEBUG_UP_159 (MC IO debug space): read it first.
bool needs_mc_io_debug_probe(const ChipInfo& info, const Variants& variants);
inline constexpr uint32_t kPolaris12Mc32Signature = 0x05B4DC40;
// False when the chip has no such image. `mc_io_debug_up159` is used only when needs_mc_io_debug_probe().
[[nodiscard]] bool firmware_candidates(const ChipInfo& info, const Variants& variants, Image image, uint32_t mc_io_debug_up159,
                                       FirmwareCandidates* out);

// ------------------------------------------------------------------------------------------------------------------ 8.2 containers

struct RlcV2 {
  amd_fw::CommonHeader header;
  ConstByteView payload;
  uint32_t feature_version = 0, jt_offset = 0, jt_size = 0;
  uint32_t save_and_restore_offset = 0, clear_state_descriptor_offset = 0, avail_scratch_ram_locations = 0;
  uint32_t reg_restore_list_size = 0, reg_list_format_start = 0, reg_list_format_separate_start = 0, starting_offsets_start = 0;
  uint32_t reg_list_format_size_bytes = 0, reg_list_format_array_offset_bytes = 0;
  uint32_t reg_list_size_bytes = 0, reg_list_array_offset_bytes = 0;
  uint32_t reg_list_format_separate_size_bytes = 0, reg_list_format_separate_array_offset_bytes = 0;
  uint32_t reg_list_separate_size_bytes = 0, reg_list_separate_array_offset_bytes = 0;
  // The arrays, each a whole number of dwords inside the file (offsets from the start of the file).
  ConstByteView format, restore, format_separate, restore_separate;
  ConstByteView jump_table;   // payload + jt_offset * 4, jt_size dwords
};
inline constexpr uint32_t kRlcV2HeaderBytes = amd_fw::kCommonHeaderBytes + 18 * 4;
// Header version 2.x. Truncated, SizeMismatch, BadVersion, BadOffset (an array or the jump table outside the file or payload, or
// an array size that is not a multiple of 4).
[[nodiscard]] amd_fw::HeaderError parse_rlc_v2(ConstByteView file, RlcV2* out);

struct SdmaV1 {
  amd_fw::CommonHeader header;
  ConstByteView payload;
  uint32_t feature_version = 0, change_version = 0, jt_offset = 0, jt_size = 0;
  uint32_t digest_size = 0;   // v1.1
  ConstByteView jump_table;
};
// Header version 1.0 or 1.1.
[[nodiscard]] amd_fw::HeaderError parse_sdma_v1(ConstByteView file, SdmaV1* out);

struct McV1 {
  amd_fw::CommonHeader header;
  ConstByteView payload;                // the training program, whole dwords
  ConstByteView io_debug;               // (index, data) dword pairs
  uint32_t io_debug_pairs = 0;
  // One pair; false past the end.
  bool pair(uint32_t i, uint32_t* index, uint32_t* data) const;
};
// Header version 1.x; the I/O debug array a whole number of 8-byte pairs inside the file, the program a whole number of dwords.
[[nodiscard]] amd_fw::HeaderError parse_mc_v1(ConstByteView file, McV1* out);

// The four-byte little-endian word `i` of a dword array; 0 past the end (the parsers make every array whole dwords).
uint32_t word_at(ConstByteView words, uint64_t i);
inline uint64_t word_count(ConstByteView words) { return words.size() / 4; }

// Feature gates (8.2).
inline bool chained_ib_under_sriov(uint32_t ce_feature, uint32_t pfp_feature) { return ce_feature >= 46 && pfp_feature >= 46; }
inline bool load_context_reg_supported(uint32_t me_feature) { return me_feature >= 41; }
inline bool pfp_query_path(uint32_t pfp_feature) { return pfp_feature >= 49; }

// ------------------------------------------------------------------------------------------------------------------ 8.3 SMU 7 TOC

enum class UcodeId : uint16_t {
  Smu = 0, Sdma0 = 1, Sdma1 = 2, CpCe = 3, CpPfp = 4, CpMe = 5, CpMec = 6, CpMecJt1 = 7, CpMecJt2 = 8, GmconReng = 9, RlcG = 10,
  IhRegRestore = 11, Vbios = 12, MiscMetadata = 13, SmuSk = 14, RlcScratch = 32, RlcSrmAram = 33, RlcSrmDram = 34, MecStorage = 35,
  VbiosParameters = 36,
};
inline constexpr uint32_t ucode_bit(UcodeId id) { return 1u << static_cast<uint32_t>(id); }

// The SMC messages of steps 4 to 6.
inline constexpr uint16_t kMsgDrvDramAddrHi = 0x250, kMsgDrvDramAddrLo = 0x251, kMsgSmuDramAddrHi = 0x252, kMsgSmuDramAddrLo = 0x253;
inline constexpr uint16_t kMsgLoadUcodes = 0x254;

inline constexpr uint32_t kTocMaxEntries = 12;
// The document says 24 bytes, but its own field list adds up to 28 (status file, open gaps): the field list is used.
inline constexpr uint32_t kTocEntryBytes = 28;
inline constexpr uint32_t kTocHeaderBytes = 8;
inline constexpr uint32_t kTocBytes = kTocHeaderBytes + kTocMaxEntries * kTocEntryBytes;
inline constexpr uint32_t kSriovDigestBytes = 20;

// The entry order of step 2 (MEC_STORAGE last, only under SR-IOV).
struct TocOrder {
  UcodeId ids[10];
  uint32_t count = 0;
};
TocOrder toc_order(bool sriov);
// Step 6: RLC_G | SDMA0 | SDMA1 | CP_CE | CP_ME | CP_PFP | CP_MEC (0x47E); Topaz adds CP_MEC_JT1 | CP_MEC_JT2.
uint32_t load_ucode_mask(Chip chip);
// Step 4 is skipped on Topaz and in a virtual function.
inline bool sends_smu_dram_address(Chip chip, bool sriov) { return chip != Chip::Topaz && !sriov; }

struct TocImage {
  UcodeId id;
  uint32_t ucode_version;   // truncated to 16 bits in the entry
  uint64_t gpu_address;
  uint32_t size_bytes;
};
// Writes the table into `out` (at least 8 + 28 * entries bytes): structure_version 1, num_entries, the entries with flags 1 for RLC_G
// and CP_MEC, data_size_byte less 20 under SR-IOV. False (nothing usable in `out`) for more than 12 entries, a short `out`, or an SR-IOV
// image smaller than its digest.
[[nodiscard]] bool build_smu7_toc(ArrayView<const TocImage> images, bool sriov, ByteView out, uint32_t* bytes_written);

// ------------------------------------------------------------------------------------------------------------------ 8.5 RLC lists

inline constexpr uint32_t kRlcDirectListWords = 14;
inline constexpr uint32_t kRlcSelectorSlots = 8;    // a count that reaches it is fatal: at most 7 selectors
inline constexpr uint32_t kRlcBlockSlots = 10;      // at most 9 indirect blocks
inline constexpr uint32_t kRlcListTerminator = 0xFFFFFFFFu;

enum class RlcListError : uint8_t { None, BadSize, Truncated, TooManySelectors, TooManyBlocks };
const char* rlc_list_error_name(RlcListError error);

struct RlcListLayout {
  uint32_t selectors[kRlcSelectorSlots] = {};
  uint32_t selector_count = 0;
  uint32_t block_starts[kRlcBlockSlots] = {};
  uint32_t block_count = 0;
};
// Step 1: copies `format` (the rlc v2.0 format array) into `out` (exactly its word count), replacing the third word of every indirect
// entry by the selector's index in the unique-selector table. BadSize: `out` has another size, or the format is shorter than the
// direct list. Truncated: an entry or a block that the array ends inside of.
[[nodiscard]] RlcListError process_register_list_format(ConstByteView format, ArrayView<uint32_t> out, RlcListLayout* layout);
// Steps 2 to 6: the restore list into SRM ARAM, the processed format into GPM scratch, the restore-list length, the block starts and
// the selector index registers.
void upload_rlc_lists(AmdPolarisAccess& access, const RlcV2& rlc, ArrayView<const uint32_t> format, const RlcListLayout& layout);

// ------------------------------------------------------------------------------------------------------------------ 7.4.5

// The CP jump-table buffer of Carrizo and Stoney: align(96 * 5 * 4, 2048) + 64 KiB; 0 on the other chips (they have none).
uint32_t cp_jump_table_buffer_bytes(Chip chip);
// The jump tables it holds: CE, PFP, ME, MEC, and MEC2 on Carrizo.
uint32_t cp_jump_table_count(Chip chip);

}  // namespace hardware::amd_polaris
