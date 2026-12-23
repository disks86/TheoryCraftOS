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

// The GPU's SMMU context bank and the address spaces it translates (docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.6, 9, 15.4).
//
//   AdrenoCsLpaeFormat  the VMSAv8-64 stage-1 4 KiB-granule entries of 9.2, for driver::PageTableBuilder
//   AdrenoCsAddressSpace one table: the kernel's (TTBR1 half on A5xx and later, one 32-bit space on A3xx/A4xx) or a process's (TTBR0 half), with
//                        its VA allocator, block selection, soft-pinned ranges, the user-managed (VM_BIND) mode and PRR null mappings
//   AdrenoCsContextBank  the bank's registers: initial programming, the switch to split mode, the whole-context TLB flush, PRR, stall-on-fault and
//                        the terminate sequence, fault capture
//   fault decoding       FSR / FSYNR0 / FSYNR1 block IDs and the UCHE client refinement (15.4), and Linux's stall-on-fault policy
//
// Locking:
//   - AdrenoCsAddressSpace locks itself (a kernel::Mutex): map, unmap and translate may come from any thread, not from an interrupt handler (map
//     allocates, and unmap flushes the TLB, which waits).
//   - AdrenoCsContextBank serializes its register sequences with its own mutex (several address spaces flush through one bank). The fault reads
//     (capture_fault) take no lock: they only read the fault registers, so they are safe from the fault interrupt beside everything else.
//   - Lock order: address space, then context bank.
//
// What this document does not give and the bank needs is listed as an open gap in docs/Hardware/Status/Qualcomm/AdrenoCommandStream.md: the global
// SMMU-500 set-up (stream matching, bank type and format, output size) belongs to the system's SMMU; the MAIR register offsets and the TCR field
// positions besides EPD0/EPD1 are the ARM SMMU architecture's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsGeneration.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::adreno_cs {

// --- 9.2 page-table entries ---
namespace pte {
inline constexpr uint64_t kTypeMask = 3, kTypeBlock = 1, kTypeTableOrPage = 3;
inline constexpr uint32_t kAttrIndxShift = 2;
inline constexpr uint64_t kNs = 1u << 5;
inline constexpr uint64_t kApUnprivileged = 1u << 6;   // AP[1]
inline constexpr uint64_t kApReadOnly = 1u << 7;       // AP[2]
inline constexpr uint32_t kShShift = 8;
inline constexpr uint64_t kShOuter = 2, kShInner = 3;
inline constexpr uint64_t kAf = 1u << 10;
inline constexpr uint64_t kNg = 1u << 11;
inline constexpr uint64_t kAddressMask = 0x0000'FFFF'FFFF'F000ull;   // bits 47:12
inline constexpr uint64_t kXn = 3ull << 53;
inline constexpr uint64_t kNsTable = 1ull << 63;
}  // namespace pte

// MAIR indices and attribute bytes (9.2): 0 non-cacheable normal, 1 write-back cacheable, 2 device, 3 inner non-cacheable / outer cacheable.
inline constexpr uint32_t kMairNonCacheable = 0, kMairWriteBack = 1, kMairDevice = 2, kMairOuterCacheable = 3;
inline constexpr uint64_t kMairValue = 0x44ull | 0xffull << 8 | 0x04ull << 16 | 0xf4ull << 24;

// Mapping flags of this unit (the `flags` argument of map()). The default is a GPU read-write, unprivileged, non-cacheable mapping.
inline constexpr uint32_t kMapReadOnly = 1u << 0;        // MSM_BO_GPU_READONLY: AP[2]
inline constexpr uint32_t kMapPrivileged = 1u << 1;      // MSM_BO_MAP_PRIV: AP[1] clear
inline constexpr uint32_t kMapCachedCoherent = 1u << 2;  // MSM_BO_CACHED_COHERENT: AttrIndx 1, inner shareable
inline constexpr uint32_t kMapFlagsMask = kMapReadOnly | kMapPrivileged | kMapCachedCoherent;

// The attribute bits (everything but the type and the address) of a leaf entry with these flags.
constexpr uint64_t pte_attributes(uint32_t flags) {
  const bool coherent = (flags & kMapCachedCoherent) != 0;
  const uint64_t attr = uint64_t{coherent ? kMairWriteBack : kMairNonCacheable} << pte::kAttrIndxShift;
  const uint64_t sh = (coherent ? pte::kShInner : pte::kShOuter) << pte::kShShift;
  const uint64_t ap = ((flags & kMapPrivileged) ? 0 : pte::kApUnprivileged) | ((flags & kMapReadOnly) ? pte::kApReadOnly : 0);
  return attr | sh | ap | pte::kAf | pte::kNg;
}

// The table shape for an input address size of `ias` bits (32 to 48) with the 4 KiB granule: as many 9-bit levels as needed, the root taking what is
// left. Level 0 of the builder is then the architecture's level 4 - levels.
driver::PageTableShape lpae_shape(uint32_t ias);
constexpr bool ias_supported(uint32_t ias) { return ias >= 32 && ias <= 48; }

class AdrenoCsLpaeFormat final : public driver::IPageTableFormat {
 public:
  // `levels` from lpae_shape(); `coherent_walk`: the SMMU's walker snoops the CPU caches, so no entry needs cleaning.
  AdrenoCsLpaeFormat(uint32_t levels, bool coherent_walk) : first_level_(4 - levels), coherent_walk_(coherent_walk) {}
  uint32_t architecture_level(uint32_t level) const { return first_level_ + level; }
  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;
  // `flags` are kMap* flags. Levels 1 and 2 (architectural) give blocks, level 3 pages.
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t) const override { return (entry & 1) != 0; }
  bool is_block(uint64_t entry, uint32_t level) const override { return architecture_level(level) < 3 && (entry & pte::kTypeMask) == pte::kTypeBlock; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & pte::kAddressMask; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & pte::kAddressMask; }
  void entries_written(ConstByteView entries, bool fresh) const override;

 private:
  uint32_t first_level_;
  bool coherent_walk_;
};

// --- 5.6 context bank registers (byte offsets in the bank) ---
namespace cb {
inline constexpr uint32_t kSctlr = 0x000, kActlr = 0x004, kResume = 0x008, kTtbr0 = 0x020, kTtbr1 = 0x028, kTcr = 0x030, kContextIdr = 0x034;
inline constexpr uint32_t kMair0 = 0x038, kMair1 = 0x03c;   // ARM SMMU architecture (not in the document)
inline constexpr uint32_t kFsr = 0x058, kFar = 0x060, kFsynr0 = 0x068, kFsynr1 = 0x06c;
inline constexpr uint32_t kTlbiAll = 0x618, kTlbSync = 0x7f0, kTlbStatus = 0x7f4;   // 9.3.2
inline constexpr uint32_t kBankBytes = 0x1000;
// SCTLR: M (bit 0, architecture), CFIE 6, CFCFG 7 (stall on fault), HUPCF 8.
inline constexpr uint32_t kSctlrM = 1u << 0, kSctlrCfie = 1u << 6, kSctlrCfcfg = 1u << 7, kSctlrHupcf = 1u << 8;
// ACTLR (Qualcomm): CMTLB 0, CPRE 1, PRR enable 5, prefetch depth 9:8. Linux's value 0x303.
inline constexpr uint32_t kActlrCmtlb = 1u << 0, kActlrCpre = 1u << 1, kActlrPrrEnable = 1u << 5, kActlrPrefetchDeep = 3u << 8;
inline constexpr uint32_t kActlrAdreno = 0x303;
inline constexpr uint32_t kResumeTerminate = 1u << 0;
inline constexpr uint32_t kTlbStatusActive = 1u << 0;
// TCR (EPD0 and EPD1 from the document; the other field positions are the VMSAv8-64 TCR of the ARM architecture).
inline constexpr uint32_t kTcrEpd0 = 1u << 7, kTcrEpd1 = 1u << 23;
inline constexpr uint32_t kTcrT0szShift = 0, kTcrIrgn0Shift = 8, kTcrOrgn0Shift = 10, kTcrSh0Shift = 12, kTcrTg0Shift = 14;
inline constexpr uint32_t kTcrT1szShift = 16, kTcrIrgn1Shift = 24, kTcrOrgn1Shift = 26, kTcrSh1Shift = 28, kTcrTg1Shift = 30;
inline constexpr uint32_t kTcrRgnWbwa = 1, kTcrRgnNc = 0, kTcrTg0_4k = 0, kTcrTg1_4k = 2;
}  // namespace cb
// Global register space 1: CBFRSYNRA(n), bits 15:0 the stream ID of bank n's fault.
inline constexpr uint32_t cbfrsynra(uint32_t bank) { return 0x400 + 4 * bank; }
// The SMMU's GFX PRR registers, from its register base (9.6).
inline constexpr uint32_t kGfxPrrCfgLaddr = 0x6008, kGfxPrrCfgUaddr = 0x600c;

// FSR bits (5.6).
namespace fsr {
inline constexpr uint32_t kTf = 1u << 1, kAff = 1u << 2, kPf = 1u << 3, kEf = 1u << 4, kTlbmcf = 1u << 5, kTlblkf = 1u << 6, kAsf = 1u << 7, kUut = 1u << 8;
inline constexpr uint32_t kSs = 1u << 30, kMulti = 1u << 31;
inline constexpr uint32_t kFaultBits = kTf | kAff | kPf | kEf | kTlbmcf | kTlblkf | kAsf | kUut | kMulti;
}  // namespace fsr

// TCR for the kernel table in TTBR1 and (later) per-process tables in TTBR0, both of `ias` bits. `epd0`: TTBR0 walks disabled (until the first
// per-process table, 9.1). Walk attributes: write-back write-allocate, inner shareable when the walker is coherent, else non-cacheable, outer shareable.
uint32_t tcr_value(uint32_t ias, bool coherent_walk, bool epd0);

// --- Address ranges (9.1) ---
enum class SpaceKind : uint8_t {
  Kernel,    // A5xx and later: the TTBR1 half, addresses with bits 63:ias all ones
  Process,   // A6xx and later: one process's TTBR0 half, from 4 GiB
  Single32,  // A3xx/A4xx: one 32-bit space through TTBR0
};
struct VaRange {
  uint64_t start = 0;
  uint64_t bytes = 0;
};
inline constexpr uint64_t kKernelVaFloor = 16ull << 20;    // max(16 MiB, aperture start)
inline constexpr uint64_t kProcessVaStart = 4ull << 30;
// The range a space of this kind hands out. Process: [4 GiB, 2^ias) or [4 GiB, 8 GiB) with the 4 GB VA quirk (or without the side channel).
// Kernel: from the TTBR1 aperture start to the end of the space but its last page. Single32: [16 MiB, 4 GiB - 4 KiB).
VaRange va_range(SpaceKind kind, uint32_t ias, bool va_4gb_quirk);

enum class VmStatus : uint8_t {
  Ok,
  OutOfMemory,     // a page table or a record could not be allocated
  BadArgument,     // unaligned, empty, outside the space, flags unknown
  NoSpace,         // no free VA range is large enough
  AlreadyMapped,   // part of the range is mapped
  NotMapped,       // no mapping starts at that address
  TlbTimeout,      // the mapping is gone but the TLB flush did not complete
  NotReady,        // initialize() failed or was not called
  WrongMode,       // an operation of the other management mode (kernel-managed vs VM_BIND)
  NoPrr,           // a NULL mapping without a PRR page (9.6)
};
const char* vm_status_name(VmStatus status);

// What flushes the context's TLB after an unmap (9.5): the context bank.
class ITlbFlush {
 public:
  [[nodiscard]] virtual bool flush_tlb() = 0;

 protected:
  ~ITlbFlush() = default;
};

class AdrenoCsAddressSpace {
 public:
  static constexpr uint32_t kMaxRanges = 1024;   // ranges handed out by map() at one time

  // `coherent_walk`: the SMMU walker sees the CPU caches. `user_managed`: VM_BIND mode (17.5): the process picks every address, mappings are made
  // of 4 KiB pages only, and any page-aligned part of a mapping may be unmapped.
  AdrenoCsAddressSpace(allocators::IAllocator& allocator, SpaceKind kind, uint32_t ias, bool coherent_walk, bool va_4gb_quirk = false,
                       bool user_managed = false);
  ~AdrenoCsAddressSpace() = default;
  AdrenoCsAddressSpace(const AdrenoCsAddressSpace&) = delete;
  AdrenoCsAddressSpace& operator=(const AdrenoCsAddressSpace&) = delete;

  // Allocates the root table. False: out of memory, or an ias the format cannot walk.
  [[nodiscard]] bool initialize();
  bool ready() const;
  SpaceKind kind() const { return kind_; }
  bool user_managed() const { return user_managed_; }
  VaRange range() const { return range_; }
  // The table's physical address (0 before initialize()).
  uint64_t root() const;
  // The TTBR value: the root with the ASID in bits 63:48 (Linux uses ASID 0 for every table, 9.3).
  uint64_t ttbr(uint16_t asid = 0) const { return root() | uint64_t{asid} << 48; }
  // The bank whose TLB unmap() flushes; null: no flush (a table that is not installed yet).
  void set_tlb(ITlbFlush* tlb);
  // The PRR page for NULL mappings (9.6); 0: none.
  void set_prr_page(uint64_t physical);

  // Kernel-managed mode: maps [physical, physical + bytes) at an address of its choosing aligned to `alignment` (at least 4 KiB), using the largest
  // block size the alignment of both addresses allows.
  [[nodiscard]] VmStatus map(uint64_t physical, uint64_t bytes, uint32_t flags, uint64_t* iova, uint64_t alignment = 4096);
  // Kernel-managed mode: maps at a user-chosen address (soft-pin, MSM_INFO_SET_IOVA). Kept apart from the allocator's ranges.
  [[nodiscard]] VmStatus map_pinned(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t flags);
  // Kernel-managed mode: takes out the mapping that starts at `iova` (from map() or map_pinned()) and flushes the TLB.
  [[nodiscard]] VmStatus unmap(uint64_t iova);
  // VM_BIND mode: maps with 4 KiB pages at `iova`.
  [[nodiscard]] VmStatus bind(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t flags);
  // VM_BIND mode: every 4 KiB page of [iova, iova + bytes) points at the PRR page (MSM_VM_BIND_OP_MAP_NULL).
  [[nodiscard]] VmStatus bind_null(uint64_t iova, uint64_t bytes, uint32_t flags);
  // VM_BIND mode: takes out every page of the range (pages not mapped are passed over) and flushes the TLB.
  [[nodiscard]] VmStatus unbind(uint64_t iova, uint64_t bytes);

  [[nodiscard]] Optional<uint64_t> translate(uint64_t iova) const;
  // The leaf entry that maps `iova` (for tests and fault reports).
  [[nodiscard]] bool entry_for(uint64_t iova, uint64_t* entry, uint32_t* level) const;
  uint64_t free_bytes() const;
  uint32_t table_count() const;

 private:
  struct Pinned {
    uint64_t iova, bytes;
    bool in_use;
  };
  // The builder's address for a VA of this space (the TTBR1 half folded to its low ias bits); false if `iova` is not in the space.
  bool to_table(uint64_t iova, uint64_t bytes, uint64_t* out) const;
  [[nodiscard]] VmStatus map_locked(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t flags, bool blocks);
  [[nodiscard]] VmStatus flush_locked();
  bool overlaps_locked(uint64_t iova, uint64_t bytes) const;

  mutable kernel::Mutex mutex_;
  SpaceKind kind_;
  uint32_t ias_;
  bool user_managed_;
  bool ias_ok_;
  VaRange range_;
  AdrenoCsLpaeFormat format_;
  driver::PageTableBuilder builder_;
  RangeAllocator<kMaxRanges> ranges_;
  List<Pinned> pinned_;
  ITlbFlush* tlb_ = nullptr;
  uint64_t prr_page_ = 0;
};

// --- PRR eligibility (9.6) ---
// The SMMU node's compatibles: both qcom,smmu-500 and qcom,adreno-smmu, and not qcom,sm8250-smmu-500.
constexpr bool prr_supported(bool qcom_smmu_500, bool qcom_adreno_smmu, bool sm8250_smmu_500) {
  return qcom_smmu_500 && qcom_adreno_smmu && !sm8250_smmu_500;
}

// --- Fault records and decoding (5.6, 15.4) ---
struct SmmuFault {
  uint32_t fsr = 0, fsynr0 = 0, fsynr1 = 0;
  uint64_t far = 0;
  uint16_t stream_id = 0;
  uint64_t ttbr0 = 0;
  uint32_t contextidr = 0;
  bool stalled() const { return (fsr & fsr::kSs) != 0; }
  bool faulted() const { return (fsr & fsr::kFaultBits) != 0; }
};
// FSYNR0 (5.6).
struct FaultSyndrome {
  uint8_t privilege = 0;  // bits 1:0
  bool write = false;     // 4 WNR
  bool pnu = false;       // 5
  bool instruction = false;   // 6
  bool non_secure = false;    // 8
  bool page_table_walk = false;      // 10
  bool address_translation = false;  // 11
  uint8_t context_bank = 0;   // 23:16
};
FaultSyndrome decode_fsynr0(uint32_t fsynr0);
// The FSR fault kind as text ("translation", "permission", ...; the first fault bit set), for the log.
const char* fsr_fault_name(uint32_t fsr);

// The GPU block behind a fault (15.4): FSYNR1 bits 7:0, refined with UCHE_CLIENT_PF (0xe19; 0xe11 on A8xx).
enum class FaultUnit : uint8_t {
  Cp, Ccu, FlagCache, CdpPrefetch, Gmu,
  UcheClient,      // one client of the block-3 list: `client` indexes it
  Tp,              // A6xx block 2 with client bits 2:0 = 0
  TpOrVfd,         // A6xx block 2 otherwise
  Uche,            // A6xx block 1: plain UCHE; A660 family block 1: none of the listed clients
  LpacClient,      // A7xx/A8xx block 8: `client` (1 SP, 4 HLSQ, 7 TP)
  LpacCatchAll,    // A7xx/A8xx block 2
  BrBvCatchAll,    // A7xx/A8xx block 1
  Unknown,
};
struct FaultBlock {
  FaultUnit unit = FaultUnit::Unknown;
  uint8_t block_id = 0;
  uint8_t client = 0;   // UCHE_CLIENT_PF client bits (2:0 on A6xx, 6:0 on the A660 family and later)
};
inline constexpr uint32_t kUcheClientPfA6xx = 0xe19, kUcheClientPfA8xx = 0xe11;
inline constexpr uint32_t kUcheClientPfInit = 0x81;   // written at init
// `a660_family`: the A660 family of A6xx; `client_pf` the value read from UCHE_CLIENT_PF.
FaultBlock decode_fault_block(Generation generation, bool a660_family, uint32_t fsynr1, uint32_t client_pf);
// The A6xx (non-A660) block-3 client names, indexed by client bits 2:0 (index 7: none listed).
const char* a6xx_uche_client_name(uint8_t client);
const char* fault_unit_name(FaultUnit unit);

// Linux's stall-on-fault policy (15.4): stall is on; a fault turns it off for 500 ms and it comes back at the first submit after that, unless a crash
// dump is still waiting to be read. A dump is taken only for a stalled fault (FSR.SS) when none is waiting.
class AdrenoCsStallPolicy {
 public:
  static constexpr uint64_t kStallOffUs = 500'000;
  bool stall_enabled() const { return stall_; }
  bool dump_pending() const { return dump_pending_; }
  // A fault arrived: returns true when a crash dump should be taken. Stall goes off.
  bool on_fault(uint32_t fsr, uint64_t now_us);
  // The dump was read.
  void dump_consumed() { dump_pending_ = false; }
  // At a submit: true when stall should be turned back on now (the caller then writes SCTLR through the bank).
  bool on_submit(uint64_t now_us);

 private:
  bool stall_ = true;
  bool dump_pending_ = false;
  uint64_t off_until_ = 0;
};

// How the bank treats a faulting transaction (15.4, [KGSL]): Linux's stall (CFCFG 1, HUPCF 1), KGSL's "halt on page fault" (CFCFG 1, HUPCF 0), KGSL's
// default (CFCFG 0, HUPCF 1) and chips with the terminate feature (CFCFG 0, HUPCF 0).
enum class FaultMode : uint8_t { LinuxStall, LinuxNoStall, HaltOnFault, TerminateOthersProceed, TerminateFeature };

enum class BankStatus : uint8_t { Ok, Timeout, BadArgument };

// One GPU context bank. `bank` is the bank's register window (kBankBytes), `global1` the SMMU's global register space 1 (for CBFRSYNRA) and `base`
// the SMMU's register base (for the PRR registers); either of the last two may be null when the caller does not use what needs it.
class AdrenoCsContextBank final : public ITlbFlush {
 public:
  static constexpr uint64_t kTlbSyncTimeoutUs = 1'000'000, kTlbSyncIntervalUs = 1;

  AdrenoCsContextBank(driver::IRegisterSpace& bank, driver::ITimeSource& time, uint32_t index = 0, driver::IRegisterSpace* global1 = nullptr,
                      driver::IRegisterSpace* base = nullptr)
      : bank_(bank), time_(time), index_(index), global1_(global1), base_(base) {}

  // Programs the bank for the kernel table only (9.1, 9.2, 5.6): MAIR, TCR with EPD0 set, TTBR1, ACTLR 0x303, then SCTLR (M, CFIE, the mode's CFCFG
  // and HUPCF). Ends with a TLB flush.
  [[nodiscard]] BankStatus attach_kernel(const AdrenoCsAddressSpace& space, uint32_t ias, bool coherent_walk, FaultMode mode = FaultMode::LinuxStall);
  // The first per-process table (9.1): TCR rewritten with EPD0 and EPD1 clear, TTBR0 = the table with ASID 0, TLB flushed. Later tables are installed
  // by the CP (9.3). Calling it again changes only TTBR0.
  [[nodiscard]] BankStatus enter_split_mode(const AdrenoCsAddressSpace& process, uint32_t ias, bool coherent_walk);
  bool split_mode() const { return split_; }
  // 9.5: invalidate the whole context TLB (TLBIALL), then TLBSYNC and wait for TLBSTATUS.SACTIVE to clear.
  [[nodiscard]] bool flush_tlb() override;
  // 9.6: program the PRR page and set ACTLR bit 5 (read-modify-write). Needs `base`.
  [[nodiscard]] BankStatus enable_prr(uint64_t page_physical);

  // 15.4: turn stall-on-fault on or off (CFCFG), keeping HUPCF set (Linux).
  void set_stall(bool on);
  // RESUME: 1 terminates the stalled transaction, 0 retries it.
  void resume(bool terminate);
  // KGSL's stalled-fault handling: clear CFIE so the interrupt does not repeat (FSR stays).
  void mask_fault_interrupt();
  // KGSL's recovery step before halting the bus: SCTLR CFCFG = 0 and HUPCF = 0, FSR = 0xffffffff, RESUME = 1.
  void terminate_stalled();
  // After recovery: clear FSR again and set CFIE back.
  void rearm();
  // Clears the fault bits (write 1s) of a non-stalled fault.
  void clear_fault(uint32_t fsr_value);

  // Reads the fault registers Linux reads (FSR, FSYNR0/1, FAR, CBFRSYNRA, TTBR0, CONTEXTIDR). No lock: safe from the fault interrupt.
  SmmuFault capture_fault() const;
  uint32_t sctlr_shadow() const { return sctlr_; }

 private:
  void write_sctlr(uint32_t value);
  bool flush_locked();
  driver::IRegisterSpace& bank_;
  driver::ITimeSource& time_;
  uint32_t index_;
  driver::IRegisterSpace* global1_;
  driver::IRegisterSpace* base_;
  kernel::Mutex mutex_;
  uint32_t sctlr_ = 0;
  bool split_ = false;
};

// One zero-filled page for NULL mappings (9.6): allocated once, cleaned, kept while any table points at it.
[[nodiscard]] bool allocate_prr_page(allocators::IAllocator& allocator, driver::DmaBuffer& page);

// --- 15.1 the always-on counter ---
inline constexpr uint64_t kAlwaysOnHz = 19'200'000;
// Ticks of the 19.2 MHz always-on counter (or the RBBM timer) to nanoseconds: ticks × 10000 / 192, without overflowing for any 64-bit tick count
// below 2^64 / 10000 × 192.
constexpr uint64_t always_on_to_ns(uint64_t ticks) { return (ticks / 192) * 10000 + (ticks % 192) * 10000 / 192; }
inline constexpr uint64_t kAutoSuspendDelayMs = 66;    // the GPU may suspend after this long without work (15.1)

}  // namespace hardware::adreno_cs
