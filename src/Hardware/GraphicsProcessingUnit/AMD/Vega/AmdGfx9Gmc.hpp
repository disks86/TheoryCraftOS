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

// The memory controller of a GFX9 GPU (docs/Hardware/AMD/Vega.md 7.2 and 9): the frame-buffer location, offset and XGMI node of 7.2
// steps 1-3 and 9.2, the MC windows (through AmdgpuCore's placement of AmdgpuCore.md 9.2), the GART table and its kernel PTEs (9.1),
// the PTE flags and the MTYPE choice of 9.4 (including the GC 9.4.1 / 9.4.2 locality rules AmdgpuCore leaves to this unit), the HDP
// init, invalidate, light sleep and RAS counter of 7.2 step 5.4 / 10.4 / 15.2, the hardware init of 7.2 step 5 in order, the per-VMID
// and PASID TLB flushes of 9.6 over every hub, and the decode of the VM fault interrupt of 9.7.
//
// What other owners do inside 7.2 step 5 is reached through IGmcPlatform: releasing legacy VGA (the display owner: the VGA registers of
// DCE 12 / DCN are in no Vega companion), asking the SMU to power-gate the MMHUB, and the UMC RAS init of 9.8.
//
// Locking: the hubs serialize their own registers (AmdGfx9Hub); the HDP read-modify-writes take this object's mutex. Thread context only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Hub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9VramAccess.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

enum class GmcStatus : uint8_t {
  kOk,
  kAbsent,         // the chip has no such part, or the companions do not describe it (status file, open gaps)
  kBadValue,       // a register or argument value outside its range (XGMI node, table size, address)
  kDeviceLost,     // the device reads all-ones
  kGoldenFailed,   // 7.2 step 5.1
  kPlatformFailed, // an IGmcPlatform step reported failure
  kHubFailed,      // a hub step failed (see the hub status)
  kNoRoom,         // the MC windows do not fit (AmdgpuCore placement)
};

// 9.2: the XGMI registers of the GFXHUB 1.1 copy (GC segment 0) and their fields.
namespace xgmi_reg {
inline constexpr uint32_t kLfbCntlVega20 = 0x977;
inline constexpr uint32_t kLfbSizeVega20 = 0x978;
inline constexpr uint32_t kLfbCntlArcturus = 0x978;   // Arcturus and Aldebaran
inline constexpr uint32_t kLfbSizeArcturus = 0x979;
inline constexpr reg::Field kPfLfbRegion{0, 4};
inline constexpr reg::Field kPfMaxRegion{4, 4};
inline constexpr reg::Field kPfLfbSize{0, 17};
}  // namespace xgmi_reg

// 7.2 step 5.4 / 10.4 / 15.2: HDP 4.x registers (HDP segment 0) and the fields this unit writes. The field positions of MISC_CNTL and
// MMHUB_CNTL are not in the companions (gap G-HDPFIELDS; taken from the HDP 4.0 register header).
namespace hdp_reg {
inline constexpr uint32_t kNonsurfaceBase = 0x40;
inline constexpr uint32_t kNonsurfaceBaseHi = 0x42;
inline constexpr uint32_t kReadCacheInvalidate = 0xD1;
inline constexpr uint32_t kMiscCntl = 0xD3;
inline constexpr uint32_t kMemPower = 0xD4;          // HDP_MEM_POWER_LS (4.0.x, 4.1.0/4.1.1) or HDP_MEM_POWER_CTRL (the others)
inline constexpr uint32_t kMmhubCntl = 0xD5;
inline constexpr uint32_t kEdcCnt = 0xD6;
inline constexpr reg::Field kMiscFlushInvalidateCache{0, 1};
inline constexpr reg::Field kMiscReadBufferWatermark{14, 2};
inline constexpr reg::Field kMmhubCntlGcc{1, 1};
inline constexpr uint32_t kMemPowerLsEnable = 1u << 0;                                   // HDP_MEM_POWER_LS.LS_ENABLE
inline constexpr uint32_t kMemPowerCtrlLsBits = (1u << 0) | (1u << 1) | (1u << 16) | (1u << 17);   // IPH / RC CTRL_EN and LS_EN
}  // namespace hdp_reg

struct XgmiInfo {
  bool enabled = false;          // PF_MAX_REGION != 0
  uint32_t node_id = 0;          // PF_LFB_REGION
  uint32_t node_count = 1;       // PF_MAX_REGION + 1
  uint64_t segment_bytes = 0;    // PF_LFB_SIZE << 24
};

// 7.2 steps 1-3.
struct FbInfo {
  uint64_t fb_location_base = 0;   // MC_VM_FB_LOCATION_BASE << 24 (before the XGMI node offset)
  uint64_t fb_location_top = 0;    // MC_VM_FB_LOCATION_TOP << 24 (the last 16 MiB unit)
  uint64_t vram_base_offset = 0;   // MC_VM_FB_OFFSET << 24
  uint64_t vram_bytes = 0;         // RCC_CONFIG_MEMSIZE MiB
  XgmiInfo xgmi;
};

// 9.4: where a mapping's memory is.
enum class MemoryLocation : uint8_t {
  kLocalVram,      // VRAM of this GPU
  kPeerVramHive,   // VRAM of another GPU of the same XGMI hive
  kPeerVramPcie,   // VRAM of another GPU over PCIe
  kSystem,         // system memory
};
struct MappingRequest {
  MemoryLocation location = MemoryLocation::kLocalVram;
  bool uncached = false, coherent = false, ext_coherent = false;
  bool readable = true, writeable = false, executable = false;
  bool prt = false;                // a PRT mapping: PRT set, VALID clear
  bool cpu_attached_xgmi = false;  // GC 9.4.2 attached to the CPU over XGMI (local VRAM is then SNOOPED)
};
struct MtypeChoice {
  amd_core::Mtype mtype = amd_core::Mtype::kNc;
  bool snooped = false;
};
// 9.4 for GC 9.0 to 9.4.2 (9.4.3 and later are Vega.Mi300.md). WC and RW share encoding 1 on GC 9.
MtypeChoice choose_mtype(Chip chip, const MappingRequest& request);
// The GC 9 MTYPE field (bits 58:57): NC 0, WC/RW 1, CC 2, UC 3.
uint64_t gfx9_mtype_bits(amd_core::Mtype mtype);
// The flag bits of a user PTE (VALID, SYSTEM, SNOOPED, EXECUTABLE, READABLE, WRITEABLE, MTYPE; PRT with VALID clear); bits 52/53 are 0.
uint64_t user_pte_flags(Chip chip, const MappingRequest& request);
// 9.1: a kernel GART entry: MTYPE UC | EXECUTABLE | VALID | READABLE (| WRITEABLE) (| SYSTEM | SNOOPED for system pages).
uint64_t gart_pte_flags(bool system, bool writeable);

// 9.1: the GART table: one level of 8-byte PTEs covering the aperture. The table lives either in memory the caller maps for the CPU
// (attach) or in VRAM (attach_vram, 7.2 step 4: the normal place on a part with VRAM), written through AmdGfx9VramAccess. Unbound entries
// are 0 (not VALID): with the fault default on, accesses there go to the dummy page. After bind / unbind of a table in VRAM the caller
// flushes the HDP (10.4) before it flushes the TLB (9.6), so that the walker reads what the CPU wrote.
class AmdGfx9Gart {
 public:
  // The table size for an aperture of `gart_bytes` (gart_bytes / 4096 entries of 8 bytes).
  static constexpr uint64_t table_bytes(uint64_t gart_bytes) { return (gart_bytes >> 12) * 8; }

  // `table` must hold table_bytes(gart_bytes) bytes (one entry per GPU page), `table_mc` is its MC address (4 KiB aligned).
  [[nodiscard]] GmcStatus attach(ArrayView<uint64_t> table, uint64_t table_mc, uint64_t gart_start, uint64_t gart_bytes);
  // The same with the table at VRAM byte offset `table_offset` (4 KiB aligned, inside VRAM): every entry is cleared through `vram`.
  [[nodiscard]] GmcStatus attach_vram(AmdGfx9VramAccess& vram, uint64_t table_offset, uint64_t table_mc, uint64_t gart_start,
                                      uint64_t gart_bytes);
  bool attached() const { return pages_ != 0; }
  bool in_vram() const { return vram_ != nullptr; }
  uint64_t table_offset() const { return vram_offset_; }
  uint64_t pages() const { return pages_; }
  uint64_t gart_start() const { return gart_start_; }
  uint64_t gart_bytes() const { return pages_ << 12; }
  // CONTEXT0_PAGE_TABLE_BASE_ADDR: the table's MC address with VALID.
  uint64_t pde() const { return table_mc_ | amd_core::pte::kValid; }
  // Writes one PTE per page from `first_page` (bus or VRAM addresses, 4 KiB aligned, inside the PTE address mask). Nothing is written
  // when any page is out of range or misaligned.
  [[nodiscard]] GmcStatus bind(uint64_t first_page, ArrayView<const uint64_t> page_addresses, bool system, bool writeable);
  // `count` contiguous pages from `first_address` (the form of one DMA block).
  [[nodiscard]] GmcStatus bind_contiguous(uint64_t first_page, uint64_t first_address, uint64_t count, bool system, bool writeable);
  [[nodiscard]] GmcStatus unbind(uint64_t first_page, uint64_t count);
  // The MC address of a GART page.
  uint64_t page_mc(uint64_t page) const { return gart_start_ + (page << 12); }
  uint64_t entry(uint64_t page) const;

 private:
  [[nodiscard]] bool put(uint64_t page, uint64_t value);

  ArrayView<uint64_t> table_;
  AmdGfx9VramAccess* vram_ = nullptr;
  uint64_t vram_offset_ = 0;
  uint64_t table_mc_ = 0;
  uint64_t gart_start_ = 0;
  uint64_t pages_ = 0;
};

// 9.7: a decoded VM fault interrupt (client VMC 0x12, UTCL2 0x1B, VMC1 0x06 on Arcturus; source 0).
inline constexpr uint32_t kClientVmc = 0x12;
inline constexpr uint32_t kClientUtcl2 = 0x1B;
inline constexpr uint32_t kClientVmc1 = 0x06;
struct VmFaultIv {
  HubId hub = HubId::kGfx;
  uint64_t address = 0;
  bool retry = false, read = false, write = false, execute = false;
  uint16_t cam_entry = 0;
};
// False for a client that is not a VM fault client of the chip or fewer than three source-data words.
[[nodiscard]] bool decode_vm_fault_iv(Chip chip, uint32_t client_id, ArrayView<const uint32_t> src_data, VmFaultIv* out);

// What other owners do in 7.2 step 5.
class IGmcPlatform {
 public:
  // Step 5.2 (chips with display): VGA_HDP_CONTROL.VGA_MEMORY_DISABLE = 1 and VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL = 0.
  [[nodiscard]] virtual bool release_legacy_vga() = 0;
  // Step 5.3 (Raven, Raven2): ask the SMU to power-gate the MMHUB when idle.
  [[nodiscard]] virtual bool request_mmhub_power_gating() = 0;
  // Step 5.7 (Vega 20, Arcturus, Aldebaran): UMC RAS init (9.8).
  [[nodiscard]] virtual bool umc_init() = 0;

 protected:
  constexpr IGmcPlatform() = default;
  ~IGmcPlatform() = default;
};

// The parameters of 7.2 step 5.
struct GmcInitParams {
  amd_core::McLayout layout;       // from place_windows()
  uint64_t gart_pde = 0;           // AmdGfx9Gart::pde(), or the PDB0's PDE
  uint64_t scratch_page = 0, dummy_page = 0;
  bool pdb0 = false, xgmi_cpu_attached = false;
  bool retry_faults = false;
  bool fault_redirect = true;      // 9.5: the *_PROTECTION_FAULT_ENABLE_DEFAULT value
  uint32_t die_id = 0;             // Aldebaran's golden die table (6.5)
};

class AmdGfx9Gmc {
 public:
  AmdGfx9Gmc(amd_core::AmdCoreMmio& mmio, Chip chip, uint8_t rev_id, const Bases& bases, bool virtual_function);
  AmdGfx9Gmc(const AmdGfx9Gmc&) = delete;
  AmdGfx9Gmc& operator=(const AmdGfx9Gmc&) = delete;

  Chip chip() const { return chip_; }
  AmdGfx9Hub& hub(HubId id) { return id == HubId::kGfx ? gfx_ : (id == HubId::kMm0 ? mm0_ : mm1_); }
  uint32_t hub_count() const { return chip_ == Chip::kArcturus ? 3 : 2; }

  // 9.2: MC_VM_XGMI_LFB_CNTL / SIZE (Vega 20, Arcturus, Aldebaran; kAbsent elsewhere). kBadValue for a node ID above the chip's
  // largest (3, 7, 15) or above PF_MAX_REGION, or a hive without a segment size.
  [[nodiscard]] GmcStatus read_xgmi(XgmiInfo* out);
  // 7.2 steps 1-3: FB location (MMHUB copy), FB offset (GFXHUB copy), VRAM size from NBIO, the XGMI node.
  [[nodiscard]] GmcStatus read_fb(AmdGfx9Nbio& nbio, FbInfo* out);
  // 7.2 step 4: the MC windows. `extra_gart_bytes` is the SMU's private buffer (or 0), `pdb0` the CPU-attached XGMI mode.
  [[nodiscard]] GmcStatus place_windows(const FbInfo& fb, uint64_t extra_gart_bytes, bool agp_requested, bool pdb0,
                                        amd_core::McLayout* out) const;
  // The hub geometry of the chip (9.3).
  VmGeometry geometry() const { return vm_geometry(chip_, rev_id_); }

  // 7.2 step 5.4: HDP init (HDP_MMHUB_CNTL.HDP_MMHUB_GCC on Arcturus; not on a VF: FLUSH_INVALIDATE_CACHE, the HDP 4.4.0 read-buffer
  // watermark, the non-surface base), then the HDP flush.
  [[nodiscard]] GmcStatus hdp_init(AmdGfx9Nbio& nbio, uint64_t vram_start);
  // 10.4: the MMIO HDP read-cache invalidate (write 1, read back); nothing on HDP 4.4.0.
  [[nodiscard]] GmcStatus hdp_invalidate();
  // 15.2: HDP light sleep when the chip's flags include HDP LS (kOk with nothing written otherwise); written only when it changes.
  [[nodiscard]] GmcStatus set_hdp_light_sleep(bool enable);
  // 7.2: HDP_EDC_CNT on the RAS chips: the uncorrectable count added to `uncorrectable`, then cleared (written 0 on HDP 4.4.0; the read
  // clears it on earlier versions). kAbsent on chips without RAS.
  [[nodiscard]] GmcStatus query_hdp_ras(uint32_t* uncorrectable);

  // 7.2 step 5 in order (golden, VGA, MMHUB power gating, HDP, fault defaults, VMID 0 flush, UMC, GART enable GFXHUB then MMHUB(s)).
  [[nodiscard]] GmcStatus hw_init(AmdGfx9Gc& gc, AmdGfx9Nbio& nbio, IGmcPlatform& platform, const GmcInitParams& params,
                                  HubStatus* hub_status = nullptr);
  // GART disable: GFXHUB, then the MMHUB(s) (9.5 "Disable"), and the fault interrupts off.
  [[nodiscard]] GmcStatus gart_disable();
  // 9.7: the fault interrupts of every hub.
  [[nodiscard]] GmcStatus set_fault_interrupts(bool enable);

  // 9.6: flush one VMID on one hub (or every hub), with the Vega 20 hive heavyweight flush first. Through the KIQ once one is
  // attached (AmdGfx9Hub::kiq_flush), else through MMIO engine 17.
  [[nodiscard]] HubStatus flush_vmid(uint32_t vmid, HubId id, FlushType type);
  [[nodiscard]] HubStatus flush_vmid_all_hubs(uint32_t vmid, FlushType type);
  // 9.6 PASID flush. With a KIQ attached: INVALIDATE_TLBS (PASID, FLUSH_TYPE, ALL_HUB) and its fence on the KIQ ring, preceded by the
  // same request with FLUSH_TYPE 2 on a Vega 20 hive; `flushed` is then 0 (the CP resolves the PASID). Without the KIQ: the register
  // walk, every VMID 1-15 whose ATC_VMID0_PASID_MAPPING is VALID with this PASID flushed on GFXHUB, or on every hub when `all_hubs`;
  // `flushed` (may be null) receives the VMID mask.
  [[nodiscard]] HubStatus flush_pasid(uint32_t pasid, FlushType type, bool all_hubs, uint32_t* flushed = nullptr);
  // 9.6: the KIQ the flushes go through once its ring is ready (the bring-up attaches it at the end of a successful init or resume,
  // which on a VF is "at run time"; it detaches it before its fini). `write_wait` is the 8.3 MEC gate (mec_write_wait_supported). Null
  // detaches; a detach waits for a flush that is using the KIQ.
  void attach_kiq(amd_core::AmdCoreKiq* kiq, bool write_wait);
  bool kiq_attached();
  // Whether the Vega 20 hive rule applies (set by read_xgmi()).
  bool hive_heavyweight_first() const { return chip_ == Chip::kVega20 && xgmi_nodes_ > 1; }

 private:
  [[nodiscard]] bool hdp_word(uint32_t index, uint32_t* out) const;

  amd_core::AmdCoreMmio& mmio_;
  Chip chip_;
  uint8_t rev_id_;
  Bases bases_;
  bool virtual_function_;
  uint32_t xgmi_nodes_ = 1;
  AmdGfx9Hub gfx_;
  AmdGfx9Hub mm0_;
  AmdGfx9Hub mm1_;
  kernel::Mutex hdp_mutex_;
  kernel::Mutex kiq_mutex_;                  // guards kiq_ and is held while a flush uses it
  amd_core::AmdCoreKiq* kiq_ = nullptr;
  bool kiq_write_wait_ = false;
};

}  // namespace hardware::amd_gfx9
