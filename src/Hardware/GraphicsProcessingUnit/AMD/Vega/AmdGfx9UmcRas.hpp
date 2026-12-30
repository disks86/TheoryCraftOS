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

// The memory RAS of docs/Hardware/AMD/Vega.md 9.8 (UMC) and 9.2 (XGMI / WAFL PCS), for Vega 20 (UMC 6.1.1), Arcturus (UMC 6.1.2) and
// Aldebaran (UMC 6.7.0, XGMI 6.1.0):
//   - the per-channel register addresses (channel_offset x channel + 0x40000 x UMC instance on the UMC segment base, the UMC 6.7 grouping
//     of its 32 channels into 8 register groups of 4), reached over SMN through AmdCoreMmio's PCIE pair;
//   - the RSMU UMC index mode of Vega 20 / Arcturus cleared around every access and restored, and Arcturus' DF C-state disallow around a
//     query (through IUmcPlatform, the SMU owner);
//   - the counter initialisation (both chip selects, EccErrInt on UMC 6.1), the query (EccErrCnt per chip select, the STATUST0
//     correctable and uncorrectable rules of each UMC version, the counter reset after the walk) and the error-address pass with the
//     physical-address conversion of each version (the UMC 6.7 bit-12 hash and its 16 retired pages) and the STATUST0 clear;
//   - the Aldebaran firmware query path from the SMU ECC table (versions 1 and 2) and the SMU version that selects it;
//   - UMC 6.7 poison mode (EccCtrl.UCFatalEn of UMC 0 channel 0);
//   - the XGMI / WAFL PCS error status registers of 9.2: the query (non-correctable mask on Aldebaran, one uncorrectable error per listed
//     status bit) and the reset (all ones, then 0).
//
// The UMC 6.7 code runs only when the GPU is not attached to the CPU over XGMI (the CPU's MCA then owns the errors): every UMC call is
// kAbsent there.
//
// Locking: one kernel::Mutex per object covers a whole init, query or reset, because the chip-select selection and the RSMU index mode
// are read-modify-writes that two callers must not interleave. SMN accesses sleep on AmdCoreMmio's own mutex, so every method is for
// thread context (the deferred part of a RAS interrupt).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_gfx9 {

enum class UmcStatus : uint8_t {
  kOk,
  kAbsent,           // the chip has no UMC RAS / PCS RAS, or (UMC 6.7) the GPU is attached to the CPU over XGMI
  kBadArgument,      // a missing platform object, an out-of-range index or a table version the chip does not use
  kBadTable,         // the SMU ECC table is shorter than its version needs
  kSmnFailed,        // the PCIE index/data pair could not be used
  kDeviceLost,       // a 64-bit status register read all ones
};

// 9.8 register indices (dwords, relative to the channel's register base) and fields.
namespace umc_reg {
inline constexpr uint32_t kSegmentBase = 0x14000;            // UMC instance 0 (Vega 20 segment 0, Arcturus segment 1, Aldebaran segment 0)
inline constexpr uint32_t kInstanceStride = 0x40000;
inline constexpr uint32_t kEccErrCntSel61 = 0x360;
inline constexpr uint32_t kEccErrCnt61 = 0x361;
inline constexpr uint32_t kEccErrCntSel67 = 0x328;
inline constexpr uint32_t kEccErrCnt67 = 0x329;
inline constexpr uint32_t kEccCtrl67 = 0x053;
inline constexpr uint32_t kStatusT0 = 0x3C2;
inline constexpr uint32_t kAddrT0 = 0x3C4;
inline constexpr uint32_t kMisc0T0 = 0x3C6;
inline constexpr uint32_t kIpidT0 = 0x3CA;
inline constexpr uint32_t kSyndT0 = 0x3CC;

inline constexpr uint32_t kCntSelCsMask = 0xF;               // EccErrCntCsSel [3:0]
inline constexpr uint32_t kCntSelIntShift = 12;              // EccErrInt [13:12]
inline constexpr uint32_t kCntSelIntMask = 0x3u << kCntSelIntShift;
inline constexpr uint32_t kCntSelEnable = 1u << 15;          // EccErrCntEn (left as found)
inline constexpr uint32_t kCntMask = 0xFFFF;                 // EccErrCnt [15:0]
inline constexpr uint32_t kCounterInitial = 0;               // 0xFFFF maximum minus the 0xFFFF threshold
inline constexpr uint32_t kEccCtrlUcFatalEn = 1u << 8;

inline constexpr uint32_t kStatusErrorCodeExtShift = 16;     // ErrorCodeExt [21:16]
inline constexpr uint64_t kStatusErrorCodeExtMask = 0x3F;
inline constexpr uint64_t kStatusSramCorrectableExt = 6;
inline constexpr uint64_t kStatusDeferred = uint64_t{1} << 44;
inline constexpr uint64_t kStatusUecc = uint64_t{1} << 45;
inline constexpr uint64_t kStatusCecc = uint64_t{1} << 46;
inline constexpr uint64_t kStatusTcc = uint64_t{1} << 55;
inline constexpr uint64_t kStatusPcc = uint64_t{1} << 57;
inline constexpr uint64_t kStatusUc = uint64_t{1} << 61;
inline constexpr uint64_t kStatusVal = uint64_t{1} << 63;
inline constexpr uint64_t kStatusUncorrectable = kStatusDeferred | kStatusUecc | kStatusPcc | kStatusUc | kStatusTcc;

inline constexpr uint64_t kAddrErrorAddrMask = (uint64_t{1} << 56) - 1;   // ErrorAddr [55:0]
inline constexpr uint32_t kAddrLsbShift = 56;                              // LSB [61:56] (UMC 6.1 only)
inline constexpr uint64_t kAddrLsbMask = 0x3F;

// RSMU_UMC_INDEX_REGISTER_NBIF_VG20_GPU: RSMU base 0x12000 (AmdgpuCore.IpBlocks.md) + 0x0D91, bit 31 RSMU_UMC_INDEX_MODE_EN.
inline constexpr uint32_t kRsmuUmcIndexDword = 0x12000 + 0x0D91;
inline constexpr uint32_t kRsmuUmcIndexModeEn = 1u << 31;
}  // namespace umc_reg

// The UMC layout of a chip (9.8 table). `register_groups` / `register_channels` are what the addresses are built from; `umcs` /
// `channels` are the logical instance x channel grid the channel-index table and the ECC table use (equal except on UMC 6.7).
struct UmcGeometry {
  uint8_t umcs = 0, channels = 0;
  uint32_t channel_offset = 0;
  uint32_t ecc_cnt_sel = 0, ecc_cnt = 0;
  bool umc67 = false;
};
Optional<UmcGeometry> umc_geometry(Chip chip);

// The channel register base (dwords) of logical UMC `umc`, channel `channel`. On UMC 6.7 index = umc x 8 + channel, register UMC =
// index / 4, register channel = index mod 4. Empty for a position outside the chip's grid or a chip without UMC RAS.
Optional<uint32_t> umc_channel_dword(Chip chip, uint32_t umc, uint32_t channel);
// The channel index (0-31) of the 9.8 tables; `die` picks the UMC 6.7 table (bit 0 of the SMUIO die ID). Empty as above.
Optional<uint32_t> umc_channel_index(Chip chip, uint32_t die, uint32_t umc, uint32_t channel);

// The data-fabric address hashes that UMC 6.7's bit 12 depends on (read by the data-fabric owner).
struct UmcDfHash {
  bool hash_64k = false, hash_2m = false, hash_1g = false;
};

// 7.5 step 4 and 9.8: the DF 3.6 address-hash settings (DF_CS_UMC_AON0_DfGlobalCtrl GlbHashIntlvCtl64K [20], 2M [21], 1G [22],
// DF segment 0 index 0xFE). They give the TCP hash of GC 9.4.1 / 9.4.2 (TCP_ADDR_CONFIG ENABLE64KHASH / 2MHASH / 1GHASH) and the hash
// terms of the UMC 6.7 address conversion. `read_df_hash` is empty on a chip whose DF is not 3.6 (Vega 20, Arcturus, Aldebaran have
// it) and for an all-ones read (a lost device); the caller then keeps every hash off.
UmcDfHash df_hash_from_global_ctrl(uint32_t df_global_ctrl);
[[nodiscard]] Optional<UmcDfHash> read_df_hash(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases);

// 9.8 address conversion. UMC 6.1: ((err & ~0xFF) << 5) | (channel index << 8) | (err & 0xFF). UMC 6.7: the same with bit 12 replaced
// by (channel index >> 4) ^ PA[20] (64 KiB hash) ^ PA[25] (2 MiB hash) ^ PA[34] (1 GiB hash).
uint64_t umc61_physical_address(uint64_t err, uint32_t channel_index);
uint64_t umc67_physical_address(uint64_t err, uint32_t channel_index, const UmcDfHash& hash);
// The 16 pages one UMC 6.7 error retires: bits 19:17 cleared and set to 0-7, each also with bit 34 flipped (order: column c, then the
// same with bit 34 flipped, for c = 0..7).
inline constexpr uint32_t kUmc67RetiredPages = 16;
void umc67_retired_addresses(uint64_t physical_address, uint64_t (&out)[kUmc67RetiredPages]);

// 9.8 STATUST0 rules.
bool umc_status_uncorrectable(uint64_t status);
// The +1 correctable rule: UMC 6.1 needs ErrorCodeExt = 6 (an SRAM correctable error), Val and CECC; UMC 6.7 Val and CECC.
bool umc_status_correctable(uint64_t status, bool umc67);

// One recorded error address. Uncorrectable records are pages to retire (UMC 6.1: one per error; UMC 6.7: 16); correctable records
// (UMC 6.7 ECC table version 2 only) are the converted address of the last correctable error, for the log, one per channel.
struct UmcErrorRecord {
  uint64_t address = 0;
  uint8_t umc = 0, channel = 0, channel_index = 0;
  bool uncorrectable = true;
};

// The result of a query. `records` counts every address found, also those beyond the output given for them.
struct UmcQuery {
  uint64_t correctable = 0, uncorrectable = 0;
  uint32_t records = 0;
  bool df_cstate_failed = false;   // Arcturus: the SMU refused a DF C-state message (the query still ran, as the reference driver does)
};

// 9.8 firmware query path (Aldebaran): the SMU ECC table (TABLE_ECCINFO = 7), 32 entries, version 1 from SMU 0x00442A00 (24 bytes each:
// status u64, address u64, ce_count_lo_chip u16, ce_count_hi_chip u16, padding u32), version 2 from 0x00443700 (adds the last
// correctable-error address u64: 32 bytes). Entry index = umc x 8 + channel.
inline constexpr uint32_t kSmuTableEccInfo = 7;
inline constexpr uint32_t kEccTableEntries = 32;
inline constexpr uint32_t kSmuEccTableV1 = 0x00442A00;
inline constexpr uint32_t kSmuEccTableV2 = 0x00443700;
inline constexpr uint32_t kEccTableEntryBytesV1 = 24;
inline constexpr uint32_t kEccTableEntryBytesV2 = 32;
// 0 (read the registers), 1 or 2 for an Aldebaran SMU firmware version; 0 on other chips.
uint32_t umc_ecc_table_version(Chip chip, uint32_t smu_version);

struct UmcEccEntry {
  uint64_t status = 0, address = 0, ce_address = 0;
  uint16_t ce_count_lo_chip = 0, ce_count_hi_chip = 0;
};
// Entry `index` of a table of `version` (1 or 2); kBadTable when `table` is shorter than that entry's end, kBadArgument for an index or
// version outside the layout.
[[nodiscard]] UmcStatus parse_ecc_entry(ConstByteView table, uint32_t version, uint32_t index, UmcEccEntry* out);

// The SMU message Arcturus needs around a query (9.8): DF C-states disallowed, then allowed again.
class IUmcPlatform {
 public:
  [[nodiscard]] virtual bool set_df_cstate_allowed(bool allowed) = 0;

 protected:
  constexpr IUmcPlatform() = default;
  ~IUmcPlatform() = default;
};

struct UmcRasParams {
  uint32_t die_id = 0;              // SMUIO die ID (UMC 6.7: bit 0 picks the channel-index table)
  bool cpu_attached_xgmi = false;   // UMC 6.7 RAS is not used on a CPU-attached part
  UmcDfHash hash;                   // UMC 6.7 address conversion
  IUmcPlatform* platform = nullptr; // required on Arcturus for query()
};

class AmdGfx9UmcRas {
 public:
  // Uses the PCIE_INDEX2 / PCIE_DATA2 pair of NBIO segment 0 (7.1 step 1), as AmdGfx9Nbio does.
  AmdGfx9UmcRas(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, const UmcRasParams& params);
  AmdGfx9UmcRas(const AmdGfx9UmcRas&) = delete;
  AmdGfx9UmcRas& operator=(const AmdGfx9UmcRas&) = delete;

  // True on Vega 20, Arcturus and Aldebaran.
  static bool supported(Chip chip);

  // Counter initialisation of every channel (7.2 step 5.7). Sends no SMU message (also on Arcturus, which needs the platform object
  // for query() only).
  [[nodiscard]] UmcStatus init();
  // The register query of every channel: counts, then the counter reset, then the error-address pass (with the STATUST0 clear of each
  // channel whose status was non-zero). Addresses go to `records` (at most records.size(); `out->records` counts them all).
  [[nodiscard]] UmcStatus query(UmcQuery* out, ArrayView<UmcErrorRecord> records);
  // The firmware path (Aldebaran, `version` from umc_ecc_table_version): the same counting and addresses from the SMU ECC table, no
  // register access.
  [[nodiscard]] UmcStatus query_ecc_table(ConstByteView table, uint32_t version, UmcQuery* out, ArrayView<UmcErrorRecord> records) const;
  // UMC 6.7 poison mode: true when EccCtrl.UCFatalEn of UMC 0 channel 0 is 0. kAbsent on UMC 6.1.
  [[nodiscard]] UmcStatus poison_mode(bool* enabled);

 private:
  struct IndexMode {
    bool was_enabled = false;
  };
  [[nodiscard]] bool rsmu_enter(IndexMode* mode);
  [[nodiscard]] bool rsmu_leave(const IndexMode& mode);
  [[nodiscard]] UmcStatus usable(bool needs_platform) const;
  [[nodiscard]] UmcStatus init_locked();
  [[nodiscard]] UmcStatus count_channel(uint32_t dword, UmcQuery* out);
  [[nodiscard]] UmcStatus address_channel(uint32_t dword, uint32_t umc, uint32_t channel, UmcQuery* out,
                                          ArrayView<UmcErrorRecord> records);
  void add_uncorrectable_address(uint64_t err, uint32_t umc, uint32_t channel, UmcQuery* out, ArrayView<UmcErrorRecord> records) const;
  void add_record(const UmcErrorRecord& record, UmcQuery* out, ArrayView<UmcErrorRecord> records) const;
  [[nodiscard]] bool select_chip(uint32_t dword, uint32_t chip_select);

  amd_core::AmdCoreMmio& mmio_;
  Chip chip_;
  Optional<UmcGeometry> geometry_;
  UmcRasParams params_;
  kernel::Mutex mutex_;
};

// 9.2 XGMI / WAFL PCS error status registers (SMN byte addresses).
struct PcsLink {
  uint32_t status = 0;
  uint32_t mask = 0;          // non-correctable mask register (Aldebaran), 0 for none
  bool xgmi3x16 = false;      // the Aldebaran XGMI status layout; otherwise GOPX16 / GOPX1
  bool wafl = false;
};
// The status bits counted in each layout (9.2: ClearBERAccum and BERAccumulator are not error flags).
inline constexpr uint32_t kPcsGopx16ErrorBits = 0x003FBFE3u;   // bits 0, 1, 5-13, 15-21
inline constexpr uint32_t kPcsXgmi3x16ErrorBits = 0x1FFFFFFFu; // bits 0-28
inline constexpr uint32_t kPcsMaxLinks = 10;
// The chip's links in the order of 9.2 (XGMI first, then WAFL); empty view on a chip without PCS RAS.
ArrayView<const PcsLink> pcs_links(Chip chip);

struct PcsQuery {
  uint64_t uncorrectable = 0;
  uint32_t links_in_error = 0;   // bit i: link i of pcs_links() had a counted bit
};

class AmdGfx9PcsRas {
 public:
  AmdGfx9PcsRas(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases);
  AmdGfx9PcsRas(const AmdGfx9PcsRas&) = delete;
  AmdGfx9PcsRas& operator=(const AmdGfx9PcsRas&) = delete;

  // Every status register: on Aldebaran the bits of its mask register removed, then one uncorrectable error per counted bit set.
  [[nodiscard]] UmcStatus query(PcsQuery* out);
  // 0xFFFFFFFF and then 0 to every status register.
  [[nodiscard]] UmcStatus reset();

 private:
  amd_core::AmdCoreMmio& mmio_;
  ArrayView<const PcsLink> links_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_gfx9
