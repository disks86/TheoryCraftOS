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

// The VCN "fw_shared" mailbox and the firmware log (docs/Hardware/AMD/VideoCodecs.SharedMemory.md, VideoCodecs.md sections 7.6, 7.8,
// 7.10, 8.4): the three generations of the structure (VCN 1.0-3.x, 4.x, 5.x), how the driver fills it before the VCPU boots, the
// queue-mode handshakes around ring programming, the SR-IOV ring setup, and the reader of the firmware's log ring.
//
// The structure lives in DMA memory the firmware writes too, so every access is a single relaxed atomic load or store of the field's
// own width at its own offset (a byte for the queue-mode words, which are not dword aligned), never a cached copy. Offsets come from the
// companion's tables; the view handed in is bounds-checked once when the accessor is built.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

enum class FwSharedKind : uint8_t { Vcn1To3, Vcn4, Vcn5 };
// The structure a VCN version uses: amdgpu_fw_shared before VCN 4, amdgpu_vcn4_fw_shared on VCN 4.x, amdgpu_vcn5_fw_shared from VCN 5.0.
FwSharedKind fw_shared_kind(IpVersion vcn);
uint32_t fw_shared_bytes(FwSharedKind kind);        // 92, 148, 532
uint32_t fw_shared_log_offset(FwSharedKind kind);   // offset of fw_log: 0x48, 0x20, 0x20

namespace fwshared {
// present_flag_0 bits.
inline constexpr uint32_t kUnifiedQueue = 1u << 2, kDrmKeyInject = 1u << 4, kRb = 1u << 6, kMultiQueue = 1u << 8, kSwRing = 1u << 9,
                          kFwLogging = 1u << 10, kSmuVersionInfo = 1u << 11, kSmuDpmInterface = 1u << 11, kVfRbSetup = 1u << 14,
                          kVfRbDecouple = 1u << 15;
// Queue-mode bits (fw_queue_mode).
inline constexpr uint8_t kQueueRingReset = 1, kQueueDpgHoldOff = 2;
inline constexpr uint8_t kSmuDgpu = 0, kSmuApu = 1;
inline constexpr uint8_t kDrmKeyAsdHandshaking = 2;
inline constexpr uint32_t kRbEnabled = 1;          // rb_setup.is_rb_enabled_flags
inline constexpr uint32_t kMaxRbSetup = 4;
}  // namespace fwshared

// The queues whose mode word the ring programming toggles: the VCN 1-3 multi-queue words and the VCN 4+ unified queue.
enum class SharedQueue : uint8_t { Decode, EncodeGeneral, EncodeLowLatency, EncodeRealtime, Unified };

struct FwSharedInit {
  IpVersion vcn;
  bool apu = false;          // VCN 4/5 smu_dpm_interface type
  bool sriov = false;        // VCN 4.0.5: VF_RB_SETUP from the start
  bool log = false;          // firmware logging into the log area after the structure
  uint64_t log_bus = 0;      // bus address of the log area (fw_shared bus address + page_align(structure))
  uint32_t log_bytes = 0;    // size of the log area, header included
};

class FwShared {
 public:
  FwShared() = default;
  // `memory` is the CPU view of the NC0 window: the structure at 0, the log (if any) at page_align(structure). False if too short.
  [[nodiscard]] static bool bind(ByteView memory, FwSharedKind kind, FwShared* out);

  FwSharedKind kind() const { return kind_; }
  // Clears the structure and fills it as the driver does before the first boot of the VCPU:
  //   VCN 1.0: nothing set. VCN 2.x: MULTI_QUEUE. VCN 3.x: SW_RING (the software ring stays disabled), MULTI_QUEUE, RB, SMU_VERSION_INFO
  //   with smu_interface_type 1 on 3.1.1 and 2 on 3.1.2. VCN 4.0.x and 4.0.5/4.0.6: UNIFIED_QUEUE with sq.is_enabled, SMU_DPM_INTERFACE
  //   (APU 1, dGPU 0), DRM key workaround method 2 on 4.0.2, 4.0.5 and 4.0.6, VF_RB_SETUP on 4.0.5 under SR-IOV. VCN 4.0.3, 5.0.1, 5.0.2:
  //   UNIFIED_QUEUE only. VCN 5.0.0 and 5.3: UNIFIED_QUEUE and SMU_DPM_INTERFACE. Logging adds FW_LOGGING, fw_log and the log header.
  // False (nothing written) for a version the catalog does not know or a log area that does not fit.
  [[nodiscard]] bool initialize(const FwSharedInit& init) const;

  uint32_t present_flags() const;
  void set_present_flags(uint32_t bits) const;      // OR
  void clear_present_flags(uint32_t bits) const;    // AND NOT
  // The queue-mode word of a queue: false for a queue this structure does not have (multi-queue words before VCN 4, sq from VCN 4).
  [[nodiscard]] bool queue_mode(SharedQueue queue, uint8_t* out) const;
  [[nodiscard]] bool set_queue_mode(SharedQueue queue, uint8_t bits) const;
  [[nodiscard]] bool clear_queue_mode(SharedQueue queue, uint8_t bits) const;
  bool unified_queue_enabled() const;               // sq.is_enabled (VCN 4+), false before

  // The decode ring's pointers in the VCN 1-3 structure (`rb`, at 0x30): VCN 3.0 mirrors the decode write pointer there (the firmware
  // reads it when FW_SHARED_FLAG_0_RB is present). False on the VCN 4+ structures, which have no such member.
  [[nodiscard]] bool set_rb_rptr(uint32_t rptr) const;
  [[nodiscard]] bool set_rb_wptr(uint32_t wptr) const;
  [[nodiscard]] bool rb_pointers(uint32_t* rptr, uint32_t* wptr) const;

  // SR-IOV ring setup (7.10; VCN 4+): rb_addr_lo/hi, rb_size in dwords, RB_ENABLED, VF_RB_SETUP.
  [[nodiscard]] bool set_ring(uint64_t ring_address, uint32_t ring_dwords) const;
  // Ring decouple (VCN 4.0 only): rb_info[slot] (0 for instance 0, 2 for instance 1), decouple.is_enabled = 1, VF_RB_DECOUPLE.
  [[nodiscard]] bool set_decoupled_ring(uint32_t slot, uint64_t ring_address, uint32_t ring_dwords) const;

  // fw_log member.
  struct LogInfo {
    bool enabled = false;
    uint64_t address = 0;
    uint32_t bytes = 0;
  };
  LogInfo log_info() const;

 private:
  ByteView memory_;
  FwSharedKind kind_ = FwSharedKind::Vcn1To3;
};

// --- Firmware log (8.4): header {rptr, wptr, buffer_size, header_size, wrapped}, then the text ring. Read and write positions are byte
// offsets from the start of the log area; the text occupies [header_size, buffer_size) and the writer wraps back to header_size.

inline constexpr uint32_t kFwLogHeaderBytes = 20;
inline constexpr uint32_t kFwLogDefaultBytes = 32 * 1024;   // AMDGPU_VCNFW_LOG_SIZE

// Writes the header of an empty log (rptr = wptr = header size). False if `log` is shorter than `bytes` or `bytes` is not above the header.
[[nodiscard]] bool fw_log_initialize(ByteView log, uint32_t bytes);

enum class FwLogStatus : uint8_t { Ok, Empty, BadHeader };
// Copies up to out.size() bytes of unread text into `out` (oldest first, across the wrap) and advances rptr by what was copied. A header
// whose sizes or positions do not fit the area (the firmware's or a corrupted write) is reported as BadHeader and nothing is read.
[[nodiscard]] FwLogStatus fw_log_read(ByteView log, ByteView out, uint64_t* copied);

}  // namespace hardware::amd_video
