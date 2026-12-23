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

// The address-space rules of an amdgpu-generation device (docs/Hardware/AMD/AmdgpuCore.md sections 4.3 and 9): the addressing limits of
// each generation (DMA mask, MC and VA width, PTE address mask), PCIe atomics and the compute firmware thresholds, the placement of the MC
// windows (VRAM, GART, AGP, the pre-OS reservation), MC-to-bus translation and the VA hole, the page-table geometry with translate-further,
// the PTE and PDE encodings with the MTYPE choice of each generation, the PRT, no-retry and retry-resolution entries, the XGMI context-0
// PDB0, retry-fault and TMZ defaults, the reserved virtual ranges, and the VMID partition.
//
// Everything here is a pure function of its arguments: no state, no allocation, usable from any context.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// The memory-controller generation (9): GMC 6 to 8 by family, then the GC major version, GC 12 split at 12.1.
enum class GmcGeneration : uint8_t { kUnknown, kGmc6, kGmc7, kGmc8, kGc9, kGc10, kGc11, kGc12_0, kGc12_1 };
GmcGeneration gmc_generation(Family family, IpVersion gc);
constexpr bool gmc_is_legacy(GmcGeneration g) { return g == GmcGeneration::kGmc6 || g == GmcGeneration::kGmc7 || g == GmcGeneration::kGmc8; }
constexpr bool gmc_is_gc12(GmcGeneration g) { return g == GmcGeneration::kGc12_0 || g == GmcGeneration::kGc12_1; }

inline constexpr uint64_t kKiB = 1024, kMiB = kKiB * 1024, kGiB = kMiB * 1024, kTiB = kGiB * 1024;

// A6: what the bus, the MC and the per-process VM can address (4.3, 9.1, 9.2).
struct AddressingProfile {
  uint8_t dma_mask_bits = 0;     // the DMA mask the driver sets
  uint8_t mc_bits = 0;           // the MC address width
  uint8_t va_bits = 0;           // the per-process GPU virtual address width
  uint64_t pte_address_mask = 0; // the page-address field of a PTE (bits 47:12, or 51:12 on GC 12.1)
  constexpr uint64_t mc_mask() const { return mc_bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << mc_bits) - 1; }
};
// False for kUnknown.
[[nodiscard]] bool addressing_profile(GmcGeneration generation, IpVersion gc, AddressingProfile* out);

// --- A7: PCIe atomics (4.3) ------------------------------------------------------------------------------------------------------------
struct AtomicsDevice {
  Family family = Family::kUnknown;
  Chip chip = Chip::kUnknown;
  IpVersion gc;
  bool apu = false;
  bool virtual_function = false;
  bool xgmi_cpu_attached = false;   // a GC 12.1 part attached to the CPU over XGMI
};
struct AtomicsPlan {
  bool request = false;           // ask the root port for AtomicOp completion (COMP32 and COMP64)
  bool assumed_supported = false; // supported without the request (internal atomic path)
};
AtomicsPlan pcie_atomics_plan(const AtomicsDevice& device);
// Whether the device has PCIe atomics given the plan and the root port's answer to the request (`request_granted`, ignored if no request).
constexpr bool pcie_atomics_supported(const AtomicsPlan& plan, bool request_granted) {
  return plan.assumed_supported || (plan.request && request_granted);
}
// The compute topology's link flags (17.2.2): the GPU's I/O link reports no atomics when they are not supported (always on Hawaii); the
// CPU's link to the GPU when the GPU's DEVCAP2 has neither AtomicOp completer bit. XGMI links always report atomics.
struct AtomicsLinkFlags {
  bool gpu_link_no_atomics = false;   // NO_ATOMICS_32_BIT and NO_ATOMICS_64_BIT on the GPU's I/O link
  bool cpu_link_no_atomics = false;   // the same flags on the CPU's link to the GPU
};
AtomicsLinkFlags atomics_link_flags(const AtomicsDevice& device, bool atomics_supported, bool devcap2_completer32, bool devcap2_completer64,
                                    bool xgmi_link);
// Whether the device's compute firmware needs PCIe atomics: CIK and VI compute devices except Hawaii and except on a VF, and GC 10.1.1 and
// later (not GC 9 or 10.1.0).
bool compute_needs_atomics(const AtomicsDevice& device);
// The MEC firmware version from which compute works without atomics, or empty when no version does (CIK/VI, GC 11 F32 firmware, GC 13
// and later, and the versions that never needed atomics).
[[nodiscard]] Optional<uint32_t> mec_atomics_free_version(IpVersion gc, bool rs64_firmware);
// Whether the device is offered to the compute stack (4.3, last item).
bool compute_offered(const AtomicsDevice& device, bool atomics_supported, uint32_t mec_firmware_version, bool rs64_firmware);

// --- E1: MC windows (9.2) ------------------------------------------------------------------------------------------------------------
inline constexpr uint64_t kAgpDisabledStart = 0xFFFFFFFFFFFFull;
inline constexpr uint64_t kVmReservedVram = 8 * kMiB;   // AMDGPU_VM_RESERVED_VRAM (9.2 step 5)

enum class GartPlacement : uint8_t { kHigh, kLow, kBestFit };
GartPlacement gart_placement(GmcGeneration generation);
// The default GART size before the SMU's private buffer is added (1 GiB on the scan-out-from-GART APUs, else 512 MiB); empty on GMC 6 to 8,
// whose default the per-generation documents give.
[[nodiscard]] Optional<uint64_t> default_gart_bytes(GmcGeneration generation, IpVersion gc);

struct McLayoutInput {
  GmcGeneration generation = GmcGeneration::kUnknown;
  IpVersion gc;
  uint64_t fb_location_base = 0;    // MC_VM_FB_LOCATION_BASE << 24
  uint64_t vram_bytes = 0;
  uint64_t gart_bytes = 0;          // the total wanted (default_gart_bytes + the SMU private buffer, or a module option)
  bool virtual_function = false;
  bool agp_requested = false;       // the module option asking for an AGP aperture
  // XGMI hive: the node's physical index and the per-node segment size (0 when not in a hive).
  uint32_t xgmi_physical_node = 0;
  uint32_t xgmi_node_count = 0;
  uint64_t xgmi_node_segment_bytes = 0;
  bool pdb0 = false;                // context 0 uses a PDB0 level (9.11: hub attached to the CPU over XGMI, GC 9.4.x and 12.1)
};
struct McLayout {
  uint64_t vram_start = 0, vram_end = 0;
  uint64_t gart_start = 0, gart_end = 0, gart_bytes = 0;
  uint64_t agp_start = kAgpDisabledStart, agp_end = 0, agp_bytes = 0;
  uint64_t max_mc = 0;
  bool agp_enabled() const { return agp_bytes != 0; }
};
enum class McLayoutError : uint8_t { kNone, kUnknownGeneration, kNoVram, kNoGart, kVramOutsideMc, kNoRoomForGart };
// Places the windows of 9.2 steps 1 to 3.
[[nodiscard]] McLayoutError place_mc_windows(const McLayoutInput& input, McLayout* out);

// 9.2 step 4: the pre-OS frame-buffer reservation from VRAM offset 0.
struct StolenVramInput {
  bool virtual_function = false;
  bool has_display = true;
  uint64_t scanout_bytes = 0;       // the frame buffer the video BIOS or firmware left scanning out
  uint64_t vram_bytes = 0;
  bool keep_9mib = false;           // Vega 10, Raven, Renoir, Apple boards with VRAM at MC 0
};
struct StolenVram {
  uint64_t first_bytes = 0;         // reserved from offset 0 (at most 9 MiB)
  uint64_t rest_bytes = 0;          // the part beyond 9 MiB, reserved separately right after it
  constexpr uint64_t total() const { return first_bytes + rest_bytes; }
};
StolenVram stolen_vram(const StolenVramInput& input);
// Whether the part may use seamless boot (taking over the firmware's display): not those that keep the 9 MiB.
constexpr bool seamless_boot_allowed(bool keep_9mib) { return !keep_9mib; }
// Which chips keep at least 9 MiB (the Apple-board case is the caller's: VRAM at MC 0 on an Apple machine).
bool stolen_vram_keeps_9mib(Chip chip, IpVersion gc, bool apple_vram_at_mc0);
// 9.2 step 5: the VRAM size user mode may take and is told about.
constexpr uint64_t user_visible_vram(uint64_t vram_bytes) { return vram_bytes > kVmReservedVram ? vram_bytes - kVmReservedVram : 0; }

// --- E2: MC to bus, the VA hole (9.1) ------------------------------------------------------------------------------------------------
// bus = mc - vram_start + vram_base_offset (MC_VM_FB_OFFSET << 24); false for an MC address outside the VRAM window.
[[nodiscard]] bool vram_mc_to_bus(const McLayout& layout, uint64_t fb_offset_register, uint64_t mc, uint64_t* bus);
// The first address of the hole and the first address above it for a VA width (48: 0x0000800000000000, 0xFFFF800000000000).
constexpr uint64_t va_hole_start(uint8_t va_bits) { return uint64_t{1} << (va_bits - 1); }
constexpr uint64_t va_hole_end(uint8_t va_bits) { return ~uint64_t{0} << (va_bits - 1); }
// The address the page table indexes (upper half folded down), or empty for an address in the hole.
[[nodiscard]] Optional<uint64_t> va_fold(uint64_t address, uint8_t va_bits);
// The canonical (sign-extended) form of a folded address.
constexpr uint64_t va_canonical(uint64_t folded, uint8_t va_bits) {
  const uint64_t top = uint64_t{1} << (va_bits - 1);
  return (folded & top) ? folded | ~((top << 1) - 1) : folded;
}

// --- E3: page-table geometry (9.3, 9.5) ----------------------------------------------------------------------------------------------
// Level numbering of the hardware names: 0 = PTB, 1 = PDB0, 2 = PDB1, 3 = PDB2, 4 = PDB3.
enum class PtLevel : uint8_t { kPtb = 0, kPdb0 = 1, kPdb1 = 2, kPdb2 = 3, kPdb3 = 4 };
struct PageTableGeometry {
  uint8_t levels = 0;               // levels including the PTB
  uint8_t block_size = 9;           // log2 of the PTB entries
  uint8_t root_index_bits = 0;      // entries of the root are 1 << root_index_bits
  uint8_t va_bits = 0;              // the bits the table translates
  bool translate_further = false;
  uint64_t vm_bytes = 0;
  uint64_t max_pfn = 0;             // vm_bytes >> 12
  // The context register values (9.3, 9.5, 9.6 step 8) and VM_L2_CNTL3 (9.5).
  uint8_t page_table_depth = 0;
  uint8_t page_table_block_size = 0;
  uint8_t bank_select = 9;
  uint8_t bigk_fragment_size = 6;
  constexpr PtLevel root_level() const { return static_cast<PtLevel>(levels - 1); }
  // log2 of the bytes one entry of `level` covers: 12 + block_size + 9 * (level - 1) for a directory, 12 for the PTB.
  constexpr uint32_t entry_shift(PtLevel level) const {
    return level == PtLevel::kPtb ? 12u : 12u + block_size + 9u * (static_cast<uint32_t>(level) - 1);
  }
};
// Whether translate-further is used (9.5): Raven/Picasso with PCI revision >= 2 (GC 9.1.0, 9.2.2), GC 9.4.1 to 9.4.4, 9.5.0 and 12.1.
bool uses_translate_further(IpVersion gc, uint8_t pci_revision);
// The geometry of a per-process VM on GC 9 and later. GMC 6 to 8 take `legacy_block_size` (derived from the VM size by the per-generation
// documents) and `legacy_vm_bytes`; false if those are missing or the generation is unknown.
[[nodiscard]] bool page_table_geometry(GmcGeneration generation, IpVersion gc, uint8_t pci_revision, PageTableGeometry* out,
                                       uint8_t legacy_block_size = 0, uint64_t legacy_vm_bytes = 0);

// --- E4: PTE and PDE bits (9.4) ------------------------------------------------------------------------------------------------------
namespace pte {
inline constexpr uint64_t kValid = 1ull << 0;
inline constexpr uint64_t kSystem = 1ull << 1;
inline constexpr uint64_t kSnooped = 1ull << 2;
inline constexpr uint64_t kTmz = 1ull << 3;
inline constexpr uint64_t kExecutable = 1ull << 4;
inline constexpr uint64_t kReadable = 1ull << 5;
inline constexpr uint64_t kWriteable = 1ull << 6;
inline constexpr uint32_t kFragmentShift = 7;
inline constexpr uint64_t kFragmentMask = 0x1Full << kFragmentShift;
inline constexpr uint64_t kSoftwareMask = 3ull << 52;
// GC 9 to 11.
inline constexpr uint64_t kPrt = 1ull << 51;            // the hardware TILED bit
inline constexpr uint64_t kPdePte = 1ull << 54;         // in a PDB0 entry: a large-page PTE
inline constexpr uint64_t kLog = 1ull << 55;
inline constexpr uint64_t kTranslateFurther = 1ull << 56;
inline constexpr uint64_t kNoAlloc = 1ull << 58;        // GC 10.3 and later GC 10/11 parts
inline constexpr uint32_t kMtypeShiftGc9 = 57;          // 2 bits
inline constexpr uint32_t kMtypeShiftGc10 = 48;         // 3 bits (GC 10, 11)
inline constexpr uint32_t kBfsShift = 59;               // PDE bits 63:59
// GC 12.
inline constexpr uint32_t kMtypeShiftGc12 = 54;         // 2 bits
inline constexpr uint64_t kPrtGc12 = 1ull << 56;
inline constexpr uint64_t kDccGc12 = 1ull << 58;
inline constexpr uint64_t kBusAtomicsGc12_1 = 1ull << 59;
inline constexpr uint64_t kIsPteGc12 = 1ull << 63;      // every leaf PTE, and PDE_PTE in a PDB0 entry
inline constexpr uint32_t kBfsShiftGc12 = 58;           // PDE bits 62:58
inline constexpr uint64_t kPdeAddressMask = 0x0000FFFFFFFFFFC0ull;   // PDE bits 47:6
}  // namespace pte

enum class Mtype : uint8_t { kNc, kWc, kCc, kRw, kUc };
// The MTYPE field of a generation, or empty when the generation has no such value (WC/CC on GC 12, RW outside GC 9 and GC 12.1, any
// MTYPE on GMC 6 to 8 whose per-generation documents give it).
[[nodiscard]] Optional<uint64_t> mtype_bits(GmcGeneration generation, Mtype mtype);
// The MTYPE a field holds (the inverse of mtype_bits), or empty for a reserved value.
[[nodiscard]] Optional<Mtype> mtype_of(GmcGeneration generation, uint64_t entry);

// What a mapping asks for, and what the buffer is.
struct MappingFlags {
  bool readable = true, writeable = false, executable = false;
  bool system = false;              // the address is a bus address (system memory)
  bool snooped = false;
  bool tmz = false;
  bool noalloc = false;             // the request's NOALLOC (do not allocate in the MALL)
  Mtype mtype = Mtype::kNc;         // the request's MTYPE (default NC)
  uint8_t fragment = 0;
};
struct BufferKind {
  bool coherent = false, ext_coherent = false, uncached = false;
  bool gfx12_dcc = false;           // created with the GFX 12 DCC flag
  bool local_vram = false;          // VRAM of this same device (GC 12.1 locality)
  bool npa = false;                 // the GC 12.1 "NPA" placement
};
// GC 12.1 locality options (9.4): AID stepping A1, single-partition mode, the overrides of the local and remote types, PCIe atomics.
struct Gc12_1Policy {
  bool aid_a1 = false;
  bool spx = true;
  Optional<Mtype> local_override;   // NC or RW
  Optional<Mtype> remote_override;  // NC
  bool root_port_atomics = false;
};
enum class PteError : uint8_t { kNone, kUnknownGeneration, kBadMtype, kNoallocRefused, kGc9_4Locality, kBadFragment };
// The flag bits of a user mapping's PTE (everything but the address), applying the MTYPE choice of 9.4: GC 10/11 take the request (UC for a
// COHERENT, EXT_COHERENT or UNCACHED buffer) and NOALLOC; GC 12.0 takes NC or UC only (others give NC), refuses NOALLOC (bit 58 is DCC
// there) and sets DCC for DCC buffers; GC 12.1 applies the locality rule, SNOOPED and BUS_ATOMICS; GC 9.4.x compute parts choose by
// locality in the Vega document (kGc9_4Locality: the caller resolves the MTYPE and calls with `resolved_mtype`); other GC 9 parts take the
// request. On GC 12 IS_PTE is set. `noalloc` on a GC 12.0 request returns kNoallocRefused (the mapping should be refused or the request
// dropped by the caller).
[[nodiscard]] PteError user_pte_flags(GmcGeneration generation, IpVersion gc, const MappingFlags& request, const BufferKind& buffer,
                                      const Gc12_1Policy& policy, uint64_t* flags, bool resolved_mtype = false);
// A kernel GART entry or a doorbell/MMIO mapping: UC, VALID, READABLE, WRITEABLE (EXECUTABLE when asked), SYSTEM and SNOOPED as given.
[[nodiscard]] bool kernel_pte_flags(GmcGeneration generation, bool system, bool snooped, bool executable, uint64_t* flags);
// A leaf PTE: the page address (4 KiB aligned, within the PTE address mask) with `flags`. False for a misaligned or too-wide address.
[[nodiscard]] bool make_pte(const AddressingProfile& profile, uint64_t page_address, uint64_t flags, uint64_t* entry);

// A PDE: the next table's address (bits 47:6) with VALID, SYSTEM/SNOOPED as given, and the BFS of the table it points at. GC 12.1 always
// sets SNOOPED and refuses (false) an address outside the 52-bit PTE address mask. Translate-further (9.5): a PDB1 entry pointing at a PDB0
// gets BFS 9; a PDB0 entry pointing at a PTB gets the TF bit (GC 9 encoding, not GC 12.1).
struct PdeRequest {
  uint64_t table_address = 0;
  PtLevel level = PtLevel::kPdb0;   // the level of the table that holds this entry
  bool system = false, snooped = false;
  uint8_t bfs = 0;
};
[[nodiscard]] bool make_pde(GmcGeneration generation, const AddressingProfile& profile, const PageTableGeometry& geometry,
                            const PdeRequest& request, uint64_t* entry);
// A large-page PTE in a PDB0 entry (2 MiB or larger): PDE_PTE (bit 54, bit 63 on GC 12) with the leaf flags. Under translate-further
// (GC 9) PDE_PTE is cleared, and an entry that is not VALID gets bit 12 of its address set.
[[nodiscard]] bool make_pdb0_large_pte(GmcGeneration generation, const AddressingProfile& profile, const PageTableGeometry& geometry,
                                       uint64_t page_address, uint64_t flags, uint64_t* entry);
// Which bits mark a PDB0 entry as a large page in this generation.
uint64_t pde_pte_bit(GmcGeneration generation);
uint32_t bfs_shift(GmcGeneration generation);

// --- E5: PRT, no-retry and retry-resolution entries (9.5) -----------------------------------------------------------------------------
// A null-PRT page: PRT | SNOOPED | LOG | SYSTEM with VALID clear (GC 12: PRT | SNOOPED | SYSTEM | IS_PTE). Empty before GC 9 (PRT works
// through VM_PRT_CNTL there).
[[nodiscard]] Optional<uint64_t> prt_entry(GmcGeneration generation);
// The entry that fails an access fast while retry faults are on (a leaf PTE with address 0): VALID | SYSTEM | PRT on GC 9 and 11, SYSTEM |
// SNOOPED on GC 12, no flag at all on GC 10. Empty on GMC 6 to 8 (their marker bit is the per-generation documents').
[[nodiscard]] Optional<uint64_t> no_retry_entry(GmcGeneration generation);
// The single 4 KiB entry written to resolve a retry fault: the no-retry entry for a compute process; for a graphics process the dummy page
// with VALID | SNOOPED | SYSTEM | EXECUTABLE | READABLE | WRITEABLE when "never stop on faults" is set, else address 0 with VALID |
// SNOOPED | SYSTEM (silent retry). GC 12 leaf entries also get IS_PTE.
[[nodiscard]] bool retry_resolution_entry(GmcGeneration generation, const AddressingProfile& profile, bool compute_process,
                                          bool never_stop_on_faults, uint64_t dummy_page_bus, uint64_t* entry);

// --- E13: context 0 over XGMI (9.11) -------------------------------------------------------------------------------------------------
// Fills the PDB0 of context 0: entry i < n is a large-page PTE for VRAM [i * span, (i + 1) * span) of the hive (span = 2^block << 21,
// UC | VALID | READABLE | WRITEABLE | SNOOPED | FRAGMENT(block + 9) | PDE_PTE), entry n points at the GART PTB (VALID | SNOOPED, BFS 0).
// `vram_mc_start` is the MC address of the first node's VRAM (0 under PDB0). False when the table is too small or an address is too wide.
[[nodiscard]] bool fill_xgmi_pdb0(GmcGeneration generation, const AddressingProfile& profile, uint8_t block, uint64_t vram_mc_start,
                                  uint64_t hive_vram_bytes, uint64_t gart_ptb_address, ArrayView<uint64_t> pdb0, uint32_t* used = nullptr);

// --- E12: retry faults, TMZ, reserved VA (9.10) --------------------------------------------------------------------------------------
// Whether retry faults are off by default (noretry = 1) for this GC version; a VF whose host forbids XNACK and GC 12.1 never have them.
bool retry_faults_default_off(IpVersion gc);
enum class RetryRequest : uint8_t { kDefault, kEnable, kDisable };   // the noretry module option: unset, 0, 1
bool retry_faults_enabled(IpVersion gc, RetryRequest request, bool vf_xnack_forbidden);
enum class TmzSupport : uint8_t { kNone, kExperimental, kDefaultOn };
TmzSupport tmz_support(IpVersion gc);
// The reserved ranges of each process VM: the null page area at 0 and, from the top of the lower half downward, CSA, seq64 and trap handler.
struct ReservedVa {
  uint64_t null_start = 0, null_bytes = 64 * kKiB;
  uint64_t csa_start = 0, csa_bytes = 2 * kMiB;
  uint64_t seq64_start = 0, seq64_bytes = 2 * kMiB;
  uint64_t trap_start = 0, trap_bytes = 64 * kKiB;
};
ReservedVa reserved_va(uint8_t va_bits);

// --- E10: VMIDs (9.8) ---------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kVmidCount = 16;
struct VmidPolicy {
  bool kernel_queues_disabled = false;     // all work through the MES (on GC 9: GFX, JPEG and VCN kernel queues off and no SDMA kernel submission)
};
uint32_t first_kfd_vmid(IpVersion gc, const VmidPolicy& policy);
struct VmidPartition {
  uint16_t graphics_mask = 0;   // VMIDs 1 to first_kfd_vmid - 1
  uint16_t compute_mask = 0;    // GFXHUB: first_kfd_vmid to 15
  uint16_t mmhub_user_mask = 0; // MMHUB user-queue pool (8 to 15; GC 12.1 without 15)
  uint8_t npa_vmid = 0;         // GC 12.1: 15, kept for the NPA mappings; 0 otherwise
};
VmidPartition vmid_partition(IpVersion gc, const VmidPolicy& policy);

}  // namespace hardware::amd_core
