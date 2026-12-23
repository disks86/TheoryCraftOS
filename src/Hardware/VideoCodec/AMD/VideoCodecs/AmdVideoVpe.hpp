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

// The AMD Video Processing Engine (docs/Hardware/AMD/VideoCodecs.Vpe.md): versions and capabilities (1), the register map of each
// version with the 6.1.1 overrides (4.1), doorbells (4.2), interrupt sources (4.3), the firmware container and file names (8), the
// direct and PSP microcode load (8.3), the ring start and stop and collaborate mode (7), the kernel ring commands with the fence, sync
// and register-access framing of collaborate mode (10.2), the user-mode command-buffer builders of vpelib's descriptor formats (10.3),
// DPM set-up, the new-context notification, idle gating and preemption (15), and the user-interface constants (17).
//
// The pipeline register image inside configuration descriptors (section 11) is not built here: the descriptors carry whatever
// register packets the caller supplies (open gap of the document). Not thread-safe: one object per VPE block, driven under the family
// unit's ring lock.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_video {

// --- 1. Versions

enum class VpeModel : uint8_t {
  None,
  Vpe61,      // 6.1.0, 6.1.3 (vpe_v6_1.c)
  Vpe611,     // 6.1.1: two instances in collaborate mode, five relocated registers
  Vpe20,      // 2.0.0, 2.2.0 (vpe_v2_0.c)
  Vpe30,      // 3.0.0, 3.0.1 (vpe_v2_0.c code with the 3.0 header)
};
// The kernel model of a discovery version; None for 6.1.2 (no kernel block) and anything unknown.
VpeModel vpe_model(IpVersion version);
uint32_t vpe_instances(VpeModel model);                 // 2 on 6.1.1, else 1 (0 for None)
inline constexpr uint32_t kVpeMaxInstances = 2;

enum class VpeLevel : uint8_t { None, Vpe10, Vpe11, Vpe20, Vpe22 };
// Mesa's vpelib level: 6.1.0 / 6.1.3 -> 1.0, 6.1.1 / 6.1.2 -> 1.1, 2.0.0 -> 2.0, 2.2.0 -> 2.2; VPE 3.0 is unknown to Mesa (None).
VpeLevel vpe_level(IpVersion version);

struct VpeCaps {
  uint32_t min_size = 16, max_size = 10240;
  bool rotation = false, vertical_flip = false, global_alpha = false, luma_key = false, sharpening = false;
  bool yuv_outputs = false;       // NV12, P010, P012, YUYV, UYVY
  bool packed_inputs = false;     // P012, YUYV, UYVY and the RGB formats
  bool horizontal_flip = true;
};
VpeCaps vpe_caps(VpeLevel level);

// --- 4.1 Registers (dword offsets in segment 0 of each instance's base)

inline constexpr uint32_t kVpeAbsent = 0xFFFFFFFFu;
struct VpeRegisterMap {
  uint32_t ucode_addr, ucode_data, f32_cntl, pg_cntl, collaborate_cntl, collaborate_cfg, cntl, cntl2, queue_reset_req, pub_dummy2,
      ucode1_checksum, ucode_checksum, status2, status6, rb_cntl, rb_base, rb_base_hi, rb_rptr, rb_rptr_hi, rb_wptr, rb_wptr_hi,
      rb_rptr_addr_hi, rb_rptr_addr_lo, minor_ptr_update, doorbell, doorbell_offset, ib_cntl, preempt, q5_dummy3, q5_dummy4,
      q6_dummy3, q6_dummy4, q7_dummy1, q7_dummy2, q7_dummy3;
};
// False for VpeModel::None.
[[nodiscard]] bool vpe_register_map(VpeModel model, VpeRegisterMap* out);

namespace vpe_bits {
inline constexpr uint32_t kCntlTrapEnable = 1u << 0, kCntlUmschIntEnable = 1u << 10;
inline constexpr uint32_t kCntl2IbFifoWatermarkShift = 18, kCntl2IbFifoWatermarkMask = 3u << 18;
inline constexpr uint32_t kPgEn = 1u << 0;
inline constexpr uint32_t kF32Halt = 1u << 0, kF32Th0ChecksumClr = 1u << 8, kF32Th1ChecksumClr = 1u << 12, kF32Th1Reset = 1u << 13;
inline constexpr uint32_t kF32ResetValue = 0x08084001u;
inline constexpr uint32_t kInstrPtrMask = 0x3FFFu << 2;   // STATUS2.TH0F32_INSTR_PTR, STATUS6.TH1F32_INSTR_PTR
inline constexpr uint32_t kCollaborateModeEn = 1u << 0;
inline constexpr uint32_t kCfgMasterIdMask = 7u, kCfgMasterEn = 1u << 3, kCfgSlave0IdShift = 4, kCfgSlave0IdMask = 7u << 4,
                          kCfgSlave0En = 1u << 7;
inline constexpr uint32_t kRbEnable = 1u << 0, kRbSizeShift = 1, kRbSizeMask = 0x1Fu << 1, kRptrWritebackEnable = 1u << 12,
                          kRbPriv = 1u << 23, kRbVmidMask = 0xFu << 24;
inline constexpr uint32_t kIbEnable = 1u << 0, kDoorbellEnable = 1u << 28, kDoorbellOffsetMask = 0x3FFFFFFu << 2,
                          kMinorPtrUpdateEnable = 1u << 0, kQueue0Reset = 1u << 0;
}  // namespace vpe_bits

// --- 4.2 Doorbells, 4.3 interrupts, 8 firmware, 17 user interface

inline constexpr uint32_t kVpeDoorbell64 = 0x190;                  // AMDGPU_NAVI10_DOORBELL64_VPE
inline constexpr uint32_t kVpeDoorbellIndex = kVpeDoorbell64 << 1; // in 32-bit units; instance i at + 4 x i
inline constexpr uint32_t kVpeDoorbellRangeSize = 4;
inline constexpr uint32_t kVpeIhClient = 0x18, kVpeIhClient1 = 0x11;   // VPE1 is defined but never registered
enum class VpeSource : uint8_t {
  AtomicReturn = 0, Trap = 1, SrbmWriteProtection = 2, ContextEmpty = 3, Preemption = 4, QueueHang = 5, AtomicTimeout = 6,
  PollTimeout = 7, VmHole = 8, MmhubNack3 = 9, MmhubNack2 = 10, InvalidDoorbell = 11, IbPreemption = 12,
};
inline constexpr uint32_t kVpeHwIp = 9, kVpeInfoFw = 0x1C, kVpeIbStartAlign = 256, kVpeIbSizeAlign = 4;
inline constexpr uint32_t kPspFwTypeVpeCtx = 100, kPspFwTypeVpeCtl = 101, kPspFwTypeVpe = 102;
inline constexpr uint32_t kVpeThread1UcodeOffset = 0x8000;
inline constexpr uint64_t kVpeCsaBytes = 64, kVpeCsaOffset = 3 * 4096;
inline constexpr uint32_t kVpeIdleTimeoutUs = 1'000'000;
inline constexpr uint32_t kVpeSmuDpmWorkaroundVersion = 0x0A640500;

// "amdgpu/vpe_<maj>_<min>_<rev>[_p|_l].bin" for the versions of 8.1 (2.2.0 and 3.0.x are named though no file exists).
[[nodiscard]] bool vpe_firmware_name(IpVersion version, SigningVariant signing, FirmwareName* out);

struct VpeFirmware {
  FirmwareHeader header;
  uint32_t feature_version = 0;
  uint32_t ctx_jt_offset = 0, ctx_jt_size = 0, ctl_jt_offset = 0, ctl_jt_size = 0;
  ConstByteView ctx;     // thread 0 image (at ucode_array_offset_bytes, ctx_ucode_size_bytes)
  ConstByteView ctl;     // thread 1 image (at ctl_ucode_offset, ctl_ucode_size_bytes)
};
// Header version 1.x, at least 0x40 header bytes, both images inside the file and a whole number of dwords.
[[nodiscard]] FirmwareError parse_vpe_firmware(ConstByteView file, VpeFirmware* out);

// The SMU messages that power the block (6): SMU 14.0.0 and 15.0.0.
enum class VpeSmu : uint8_t { V14_0_0, V15_0_0 };
uint32_t vpe_smu_power_message(VpeSmu smu, bool up);

// The CSA address the INDIRECT command carries (9): with mid-command-buffer preemption, a non-zero VMID and no SR-IOV, the fourth CSA
// page; else 0.
constexpr uint64_t vpe_csa_address(bool mcbp, uint32_t vmid, bool sriov, uint64_t csa_base) {
  return (mcbp && vmid != 0 && !sriov) ? csa_base + kVpeCsaOffset : 0;
}
// The ring size for `submissions` in flight of 1024 dwords each, rounded up to a power of two; 0 when it does not fit 32 bits.
uint32_t vpe_ring_bytes(uint32_t submissions);

// --- What the family unit provides

class AmdVideoVpePlatform {
 public:
  // SMU message with parameter 0 (PowerUpVpe / PowerDownVpe); false when the SMU refuses.
  [[nodiscard]] virtual bool smu_message(uint32_t message, uint32_t parameter) = 0;
  // PSP "IP firmware load" of `type` from the driver's command page holding `command` (8.3). False when the PSP refuses.
  [[nodiscard]] virtual bool psp_ip_firmware_load(uint32_t type, ArrayView<const uint32_t> command) = 0;
  // NBIO's VPE doorbell aperture of an instance (size 0 disables it).
  virtual void set_doorbell_range(uint32_t instance, uint32_t index, uint32_t size) = 0;
  // A 64-bit doorbell write (the byte write pointer).
  virtual void doorbell64(uint32_t index, uint64_t value) = 0;

 protected:
  AmdVideoVpePlatform() = default;
  ~AmdVideoVpePlatform() = default;
};

// --- 15 DPM

struct VpeDpmSettings {
  uint32_t levels[4] = {};        // vmin, vmid, vnorm, vmax
  uint32_t pratio = 0;            // VPEC_QUEUE6_DUMMY4
  bool enabled = false;
};
// The levels and ratios from the SMU's SOCCLK and VPECLK tables (same length, at most 64 entries). enabled false when a level is 0.
[[nodiscard]] bool vpe_dpm_settings(ArrayView<const uint32_t> socclk, ArrayView<const uint32_t> vpeclk, VpeDpmSettings* out);
// One unsigned 1.8 ratio rounded to nearest, 0 when the integer part exceeds 1 or the divisor is 0.
uint32_t vpe_pratio(uint32_t numerator, uint32_t denominator);

// --- The engine

struct VpeConfig {
  IpVersion version;
  bool psp_load = true;
  bool dpm = true;
  VpeSmu smu = VpeSmu::V14_0_0;
  uint32_t smu_firmware_version = 0;    // for the 6.1.1 gating workaround
  bool use_doorbell = true;
  uint64_t ring = 0;                    // MC address, 256-byte aligned
  uint32_t ring_bytes = 0;              // power of two, 1 KiB to 128 MiB (RB_SIZE is 5 bits of log2 dwords)
  uint64_t rptr_writeback = 0;          // 4-byte aligned
};

enum class VpeStatus : uint8_t { Ok, BadConfig, Busy, PspRefused, SmuRefused, Timeout, RegisterFault, DpmDisabled };
const char* vpe_status_name(VpeStatus status);

class AmdVideoVpe {
 public:
  // `instances[i]` is instance i's register space with its discovery base; `count` instances (1, or 2 on 6.1.1).
  AmdVideoVpe(AmdVideoRegisters* const* instances, uint32_t count, AmdVideoVpePlatform& platform, driver::ITimeSource& time)
      : platform_(platform), time_(time) {
    for (uint32_t i = 0; i < count && i < kVpeMaxInstances; ++i) regs_[i] = instances[i];
    count_ = count;
  }

  [[nodiscard]] VpeStatus check(const VpeConfig& config) const;
  // 8.3 and 7 step 2: the microcode load (PSP or direct), UMSCH interrupt off, the 2.0/3.0 IB FIFO watermark, collaborate mode on
  // 6.1.1, and DPM from the SMU clock tables (a DPM failure leaves DPM off and is not an error, as in the driver).
  [[nodiscard]] VpeStatus load_microcode(const VpeConfig& config, const VpeFirmware& firmware, ArrayView<const uint32_t> socclk,
                                         ArrayView<const uint32_t> vpeclk);
  [[nodiscard]] VpeStatus set_collaborate(const VpeConfig& config, bool enable);
  [[nodiscard]] VpeStatus configure_dpm(const VpeConfig& config, ArrayView<const uint32_t> socclk, ArrayView<const uint32_t> vpeclk);
  // 7 step 3 on every instance.
  [[nodiscard]] VpeStatus start_ring(const VpeConfig& config);
  [[nodiscard]] VpeStatus stop(const VpeConfig& config);
  // 14: VPEC_CNTL.TRAP_ENABLE on instance 0.
  [[nodiscard]] VpeStatus enable_trap(const VpeConfig& config, bool enable);
  // The write pointer in dwords: the doorbell (both in collaborate mode) as bytes, or RB_WPTR/_HI of every instance.
  [[nodiscard]] VpeStatus set_wptr(const VpeConfig& config, uint64_t wptr_dwords);
  uint64_t rptr_dwords(const VpeConfig& config);

  // 15: power through the SMU (when DPM is on) and the new-context toggle.
  [[nodiscard]] VpeStatus ungate(const VpeConfig& config);
  [[nodiscard]] VpeStatus gate(const VpeConfig& config);
  [[nodiscard]] VpeStatus notify_new_context(const VpeConfig& config);
  // The DPM level the firmware requests (VPEC_QUEUE7_DUMMY1).
  uint32_t requested_dpm_level(const VpeConfig& config);
  // Preemption: PREEMPT = 1, poll `fence` (a word the trailing fence writes) for `sequence` in 1 us steps up to `timeout_us`,
  // PREEMPT = 0. The trailing fence itself goes on the ring before (vpe_emit_fence with sequence + 1).
  [[nodiscard]] VpeStatus preempt(const VpeConfig& config, const volatile uint32_t* fence, uint32_t sequence, uint32_t timeout_us);

 private:
  [[nodiscard]] VpeStatus direct_load(VpeModel model, const VpeFirmware& firmware);
  [[nodiscard]] VpeStatus psp_load(const VpeRegisterMap& map);
  [[nodiscard]] VpeStatus finish() const;
  static reg::Reg r(uint32_t dword) { return reg::Reg{dword, 0, false}; }
  void update(uint32_t instance, uint32_t dword, uint32_t mask, uint32_t value);

  AmdVideoRegisters* regs_[kVpeMaxInstances] = {};
  uint32_t count_ = 0;
  AmdVideoVpePlatform& platform_;
  driver::ITimeSource& time_;
};

// The idle policy of 15 (begin_use / end_use / idle work), times in microseconds from the caller's clock.
enum class VpePowerAction : uint8_t { None, UngateAndNotify, Gate };
class VpeIdlePolicy {
 public:
  // First use of a new submission: cancels the timer; UngateAndNotify when no context is running.
  VpePowerAction begin_use();
  // The submission was queued: the timer is re-armed to now + 1 s.
  void end_use(uint64_t now_us);
  // The timer: re-armed while fences are outstanding or (6.1.1 with old SMU firmware) while the requested DPM level is non-zero.
  VpePowerAction timer(uint64_t now_us, uint32_t outstanding_fences, bool hold_for_dpm_level);
  bool context_running() const { return running_; }
  bool armed() const { return armed_; }
  uint64_t deadline_us() const { return deadline_; }

 private:
  bool running_ = false, armed_ = false;
  uint64_t deadline_ = 0;
};
// True when the 6.1.1 workaround applies (SMU firmware older than 0x0A640500).
constexpr bool vpe_hold_gate_for_dpm(VpeModel model, uint32_t smu_firmware_version) {
  return model == VpeModel::Vpe611 && smu_firmware_version < kVpeSmuDpmWorkaroundVersion;
}

// --- 10.2 Kernel ring commands

namespace vpe_op {
inline constexpr uint32_t kNop = 0x0, kVpeDesc = 0x1, kPlaneCfg = 0x2, kVpepCfg = 0x3, kIndirect = 0x4, kFence = 0x5, kTrap = 0x6,
                          kRegWrite = 0x7, kPollRegmem = 0x8, kCondExe = 0x9, kAtomic = 0xA, kPredExe = 0xB, kCollabSync = 0xC,
                          kTimestamp = 0xD, kQueryResolve = 0xF;
}  // namespace vpe_op
constexpr uint32_t vpe_header(uint32_t opcode, uint32_t sub_opcode) { return (opcode & 0xFF) | ((sub_opcode & 0xFF) << 8); }
inline constexpr uint32_t kVpeKernelSyncIndex = 0xABCD;

// A run of `count` NOP dwords (1 to 16384): the first carries count - 1 in bits 29:16.
[[nodiscard]] bool vpe_nop(DwordWriter& w, uint32_t count);
// NOPs up to the next 16-dword boundary of `ring_position` (the write pointer in dwords).
[[nodiscard]] bool vpe_pad(DwordWriter& w, uint64_t ring_position);
[[nodiscard]] bool vpe_indirect(DwordWriter& w, uint32_t vmid, uint64_t ib, uint32_t length_dwords, uint64_t csa);
[[nodiscard]] bool vpe_fence(DwordWriter& w, uint64_t address, uint32_t value);
void vpe_trap(DwordWriter& w);
void vpe_collab_sync(DwordWriter& w, uint32_t index);
[[nodiscard]] bool vpe_pred_exe(DwordWriter& w, uint32_t device_select, uint32_t count);
struct VpePoll {
  bool memory = false;
  uint64_t address = 0;           // memory: 4-byte aligned address; register: the dword offset
  uint32_t reference = 0, mask = 0xFFFFFFFFu;
  uint32_t interval = 0, retries = 0;   // 16 and 12 bits
};
[[nodiscard]] bool vpe_poll_regmem(DwordWriter& w, const VpePoll& poll);
[[nodiscard]] bool vpe_reg_write(DwordWriter& w, uint32_t reg_dword, uint32_t value);
// COND_EXE with a placeholder count; `*count_index` is the dword to patch with the number of dwords to skip.
[[nodiscard]] bool vpe_cond_exe(DwordWriter& w, uint64_t address, uint64_t* count_index);

// The ring framing of 10.2: the fence (two FENCEs for a 64-bit sequence), TRAP when an interrupt is wanted, COLLAB_SYNC in
// collaborate mode; register write and wait, predicated to instance 0 in collaborate mode; the pipeline sync on the fence memory.
[[nodiscard]] bool vpe_emit_fence(DwordWriter& w, bool collaborate, uint64_t address, uint64_t sequence, bool sequence64, bool trap);
[[nodiscard]] bool vpe_emit_reg_write(DwordWriter& w, bool collaborate, uint32_t reg_dword, uint32_t value);
[[nodiscard]] bool vpe_emit_reg_wait(DwordWriter& w, bool collaborate, uint32_t reg_dword, uint32_t reference, uint32_t mask);
[[nodiscard]] bool vpe_emit_pipeline_sync(DwordWriter& w, uint64_t fence_address, uint32_t sequence);
// 18: the ring test (FENCE 0xDEADBEEF to the slot) and the IB test's IB (FENCE 0xDEADBEEF and 4 NOPs).
inline constexpr uint32_t kVpeTestValue = 0xDEADBEEFu;
[[nodiscard]] bool vpe_ring_test(DwordWriter& w, uint64_t slot);
[[nodiscard]] bool vpe_test_ib(DwordWriter& w, uint64_t slot);

// --- 10.3 User-mode command buffer (vpelib formats)

// The count-down of segment `index` of `segments` (vertical slices) with `pipes` pipes taking consecutive segments per pass
// (pipes 1 below VPE 2.0): ceil((segments - index) / pipes) - 1. False when it does not fit the level's field (4, 5, 8 bits).
[[nodiscard]] bool vpe_count_down(VpeLevel level, uint32_t index, uint32_t segments, uint32_t pipes, uint32_t* out);

struct VpeDescriptorRef {
  uint64_t address = 0;
  bool reuse = false;   // configuration descriptors only
  uint8_t tmz = 0;      // 1 bit below VPE 2.0, 4 bits on 2.0
};
// VPE_DESC: one pass; 1 to 256 configuration descriptors. 1.x: 4-byte aligned addresses, reuse bit 1, TMZ bit 0; 2.0: 64-byte aligned,
// TMZ bits 3:0, reuse bit 5 (the writer's, the one that reaches the hardware).
[[nodiscard]] bool vpe_desc(DwordWriter& w, VpeLevel level, uint32_t count_down, const VpeDescriptorRef& plane,
                            ArrayView<const VpeDescriptorRef> configs);

struct VpePlane {
  uint64_t address = 0;           // 256-byte aligned
  uint32_t pitch = 0;             // in elements, at least 1
  uint32_t x = 0, y = 0, width = 0, height = 0;
  uint32_t element_size = 0;      // 0 = 8, 1 = 16, 2 = 32, 3 = 64 bits per element
  uint32_t swizzle = 0;           // 5 bits
  uint32_t rotation_or_mirror = 0;   // plane 0 only: rotation (source) or mirror (destination), 2 bits; on 2.0 the scan pattern, 3 bits
  uint8_t tmz = 0;                // plane 0 only
};
// PLANE_CFG for one source stream and one destination stream (sub-opcode 0), 1 to 2 planes each (3 on VPE 2.0), no compression or
// histograms on VPE 2.0. NPD1 carries the real value (0), not the NPD0 copy of the header macro defect.
[[nodiscard]] bool vpe_plane_desc(DwordWriter& w, VpeLevel level, ArrayView<const VpePlane> sources, ArrayView<const VpePlane> destinations);

// VPEP_CFG direct (sub-opcode 0): the header's dword count is patched by finish(); each packet is a header (INC, register dword,
// data size - 1) and its data. At most 256 KiB in all.
class VpeDirectConfig {
 public:
  explicit VpeDirectConfig(DwordWriter& w);
  [[nodiscard]] bool packet(uint32_t reg_dword, bool increment, ArrayView<const uint32_t> data);
  [[nodiscard]] bool finish();

 private:
  DwordWriter& w_;
  uint64_t header_ = 0;
  bool ok_ = true;
};
inline constexpr uint64_t kVpeDirectConfigMaxBytes = 256 * 1024;

struct VpeIndirectDestination {
  uint32_t index_reg = 0, start_index = 0, data_reg = 0;   // register dword offsets
};
// VPEP_CFG indirect (sub-opcode 1): 1 to 16 destinations, an array of 1 to 2^19 dwords at a 64-byte aligned address.
[[nodiscard]] bool vpe_indirect_config(DwordWriter& w, uint64_t array, uint32_t array_dwords, ArrayView<const VpeIndirectDestination> dests);
// VPEP_CFG 3D LUT (sub-opcode 2, VPE 2.0 only).
[[nodiscard]] bool vpe_3dlut_config(DwordWriter& w, VpeLevel level, bool address_mode, bool pitch_mode, uint64_t address,
                                    uint32_t compression_mode, uint8_t tmz, uint32_t size);

inline constexpr uint32_t kVpeMessageNewContext = 0;
void vpe_firmware_message(DwordWriter& w, uint16_t message);
[[nodiscard]] bool vpe_set_predication(DwordWriter& w, bool polarity, uint64_t address, uint32_t governed_dwords);
[[nodiscard]] bool vpe_timestamp(DwordWriter& w, uint64_t address);
[[nodiscard]] bool vpe_query_resolve(DwordWriter& w, uint32_t dwords, uint64_t read_address, uint64_t write_address);

}  // namespace hardware::amd_video
