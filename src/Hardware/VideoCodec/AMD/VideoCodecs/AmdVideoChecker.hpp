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

// The kernel's checks of user command streams for the AMD video engines (docs/Hardware/AMD/VideoCodecs.md sections 10.4, 10.5, 10.8.3,
// 10.8.4, 10.9):
//
// - the UVD physical-mode decode IB: packet walk, register whitelist, relocation of every buffer to its physical address, minimum buffer
//   sizes worked out from the decode message, the 256 MB segment rules, and the session handles of create / decode / destroy messages;
// - the VCE IB (physical mode with relocations and the 4 GiB rule, or VM mode with sessions only): packet walk, sessions, create and
//   destroy bookkeeping, image-size checks;
// - the JPEG IB checks of JPEG 2.0 and later and of JPEG 1.0;
// - the instance steering of VCN 3.0 decode rings and VCN 4.0 unified rings of instance 1 and up.
//
// Every IB, message and packet is untrusted: each dword is read through a bounds-checked view, lengths are checked before use, and a
// rejected IB leaves the session tables as they were before it (handles a failed VCE IB allocated are released; UVD create messages, as
// in the reference driver, keep the handle they took even if a later command of the same IB fails, and a later destroy frees it).
//
// Session tables are shared by every submitting thread: each IB is checked under the table's mutex, so a whole IB is one step.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

// A buffer an IB names, as the submitting process's address space maps it.
struct IbBuffer {
  uint64_t device_address = 0;   // the address the engine reaches `address` at in physical mode (bus or MC address)
  uint64_t bytes = 0;            // bytes from `address` to the end of its mapping
  ConstByteView cpu;             // CPU view from `address` on (at most `bytes`), empty when the buffer cannot be mapped for the CPU
};
class IIbResolver {
 public:
  // False when nothing is mapped at `address` (the IB is then rejected).
  [[nodiscard]] virtual bool resolve(uint64_t address, IbBuffer* out) = 0;

 protected:
  ~IIbResolver() = default;
};

// The radeon driver's relocation model (VideoCodecs.Legacy.md 1.9, 2.2): the IB names a buffer by its index in the submission's
// relocation list and an offset in it, and the kernel patches in the absolute address.
class IRelocResolver {
 public:
  // False when `index` lies outside the relocation list. On success `out` describes the buffer from `offset` on (bytes 0 when the
  // offset lies at or past its end).
  [[nodiscard]] virtual bool resolve(uint32_t index, uint64_t offset, IbBuffer* out) = 0;

 protected:
  ~IRelocResolver() = default;
};

enum class CheckStatus : uint8_t {
  Ok,
  BadLength,          // IB length (UVD: not a multiple of 16 dwords) or a packet running past the IB
  BadPacket,          // packet type, size, res or cond not allowed
  BadRegister,        // register not on the whitelist
  BadCommand,         // GPCOM command or VCE packet id not allowed
  Unmapped,           // nothing mapped at an address
  TooSmall,           // buffer smaller than its minimum
  Segment,            // UVD 256 MB rule, VCE 4 GiB rule
  MessageFirst,       // UVD: a buffer command before the message
  NoMessage,          // UVD: no message command at all
  BadMessage,         // message misaligned, too short, not readable or malformed
  BadDimensions,      // UVD decode message: width, height, pitch, DPB count
  BadCodec,           // UVD decode message: stream type not handled
  BadDpb,             // UVD decode message: DPB size below the codec's minimum
  BadHandle,          // zero handle, unknown handle, or a handle of another process
  HandleInUse,        // UVD create of a handle that exists; VCE create of a session that was not new
  NoFreeHandle,       // every slot taken
  NoSession,          // VCE: a packet before the first session packet
  NotCreated,         // VCE: a new session without a create command
  BadImageSize,       // VCE create/encode picture size
  Harvested,          // steering needs instance 0 and it is harvested
  ExtraMessage,       // radeon UVD: a second message in one IB
  AfterDestroy,       // radeon VCE: a packet after a destroy packet
};
const char* check_status_name(CheckStatus status);

// --- 10.4 UVD

inline constexpr uint32_t kUvdMaxSessions = 40;
inline constexpr uint32_t kUvdMessageMinBytes = 3556, kUvdFeedbackMinBytes = 2048, kUvdItScalingMinBytes = 992;

// Registers the IB may name (MMIO dword offsets: GPCOM DATA0, DATA1, CMD, ENGINE_CNTL, NO_OP) and the rules of the engine.
struct UvdCheckConfig {
  uint32_t data0 = 0, data1 = 0, cmd = 0, engine_cntl = 0, no_op = 0;
  bool segment_rule = false;      // UVD 3.1 / 4.2: 256 MB segments, message and feedback in the VCPU buffer's segment
  uint64_t vcpu_buffer = 0;       // the VCPU buffer's address (for the segment rule)
  bool context_buffer = false;    // the firmware has the H.264-perf context buffer (8.3): its macroblock context moves there
};
class UvdSessionTable;
struct RadeonUvdConfig;
[[nodiscard]] CheckStatus radeon_uvd_check_ib(ArrayView<uint32_t> ib, const RadeonUvdConfig& config, IRelocResolver& relocs,
                                              UvdSessionTable& sessions, uint64_t owner);
// Checks the IB and rewrites the DATA0/DATA1 pair before every CMD with the buffer's device address. `owner` identifies the process.
[[nodiscard]] CheckStatus uvd_check_ib(ArrayView<uint32_t> ib, const UvdCheckConfig& config, IIbResolver& resolver, UvdSessionTable& sessions,
                                       uint64_t owner);

// The UVD session slots (10 or 40 per firmware) and the process each handle belongs to.
class UvdSessionTable {
 public:
  explicit UvdSessionTable(uint32_t max_sessions) : max_(max_sessions > kUvdMaxSessions ? kUvdMaxSessions : max_sessions) {}
  UvdSessionTable(const UvdSessionTable&) = delete;
  UvdSessionTable& operator=(const UvdSessionTable&) = delete;
  // Frees every handle `owner` holds (the process closed its device file).
  void release_owner(uint64_t owner);
  uint32_t live() const;
  uint32_t max_sessions() const { return max_; }

 private:
  friend CheckStatus uvd_check_ib(ArrayView<uint32_t>, const UvdCheckConfig&, IIbResolver&, UvdSessionTable&, uint64_t);
  friend CheckStatus radeon_uvd_check_ib(ArrayView<uint32_t>, const RadeonUvdConfig&, IRelocResolver&, UvdSessionTable&, uint64_t);
  [[nodiscard]] CheckStatus create(uint32_t handle, uint64_t owner);
  [[nodiscard]] CheckStatus lookup(uint32_t handle, uint64_t owner) const;
  void destroy(uint32_t handle);

  uint32_t max_;
  uint32_t handle_[kUvdMaxSessions] = {};
  uint64_t owner_[kUvdMaxSessions] = {};
  mutable kernel::Mutex mutex_;
};

// UVD 3.1, 4.2, 5.0 and 6.x (the physical-mode checker; the pre-SOC15 registers of the 10.4 table). False for other models.
[[nodiscard]] bool uvd_check_config(UvdModel model, uint64_t vcpu_buffer, bool context_buffer, UvdCheckConfig* out);

// --- 10.5 VCE

inline constexpr uint32_t kVceMaxSessions = 16;

struct VceCheckConfig {
  bool physical = true;           // relocate buffers (VCE 1-3 without VM); false: the VM-mode check (sessions only)
  bool low4g = true;              // physical mode before VCE 4: every relocated buffer lies below 4 GiB
  bool hw_config_allowed = false; // packet 0x0500000c: Kaveri, Mullins and Carrizo only
};
class VceSessionTable;
[[nodiscard]] CheckStatus radeon_vce_check_ib(ArrayView<uint32_t> ib, IRelocResolver& relocs, VceSessionTable& sessions, uint64_t owner);
// `resolver` is needed in physical mode (may be null in VM mode).
[[nodiscard]] CheckStatus vce_check_ib(ArrayView<uint32_t> ib, const VceCheckConfig& config, IIbResolver* resolver, VceSessionTable& sessions,
                                       uint64_t owner);

class VceSessionTable {
 public:
  VceSessionTable() = default;
  VceSessionTable(const VceSessionTable&) = delete;
  VceSessionTable& operator=(const VceSessionTable&) = delete;
  void release_owner(uint64_t owner);
  uint32_t live() const;

 private:
  friend CheckStatus vce_check_ib(ArrayView<uint32_t>, const VceCheckConfig&, IIbResolver*, VceSessionTable&, uint64_t);
  friend CheckStatus radeon_vce_check_ib(ArrayView<uint32_t>, IRelocResolver&, VceSessionTable&, uint64_t);
  uint32_t handle_[kVceMaxSessions] = {};
  uint64_t owner_[kVceMaxSessions] = {};
  uint64_t image_bytes_[kVceMaxSessions] = {};
  mutable kernel::Mutex mutex_;
};

// --- radeon (VideoCodecs.Legacy.md 1.9 and 2.2): the physical-mode checkers of the radeon kernel driver, for the chips it drives (UVD 1.0
// to 4.2, VCE 1.0 and 2.0). DATA1 / the hi dword carries the relocation index x 4, DATA0 / the lo dword the offset in that buffer.

inline constexpr uint32_t kRadeonUvdSessionsOld = 10, kRadeonUvdSessions = 30;
// Sessions of a radeon UVD firmware: 30 with a header whose version is >= 1.0x37 (major >= 1 and minor >= 0x37), 10 otherwise.
constexpr uint32_t radeon_uvd_sessions(bool has_header, uint32_t major, uint32_t minor) {
  return has_header && major >= 1 && minor >= 0x37 ? kRadeonUvdSessions : kRadeonUvdSessionsOld;
}
struct RadeonUvdConfig {
  uint64_t vcpu_buffer = 0;       // for the 256 MB segment rule of message and feedback
  bool mpeg_allowed = false;      // MPEG-2 and MPEG-4 part 2: from Palm (UVD 2.2 on Sumo) on
};
// Width and height of a radeon decode message are not bounded by radeon; this checker refuses sides above kMaxRadeonSide so that the
// size arithmetic cannot wrap (no UVD 1.0-4.2 stream is larger).
inline constexpr uint32_t kMaxRadeonSide = 16384;

// --- 10.8.3, 10.8.4 JPEG

// JPEG 2.0 to 5.3: res 0; type 0 with cond 0 and type 3 with cond 3 on a register in 0x4000-0x41c2 outside 0x4120-0x412a; type 6 only as
// the exact NOP. The IB is walked in header/value pairs.
[[nodiscard]] CheckStatus jpeg_check_ib(ArrayView<const uint32_t> ib);
// JPEG 1.0: res 0 and cond 0 everywhere; 0x8000-0x803f any type; otherwise type 0 only for the BAR and context registers, type 1 only for
// JPEG_CTX_DATA, type 3 only for JPEG_SOFT_RESET, type 6 only as the exact NOP.
[[nodiscard]] CheckStatus jpeg1_check_ib(ArrayView<const uint32_t> ib);

// --- 10.9 instance steering

enum class Steering : uint8_t { AnyInstance, Instance0 };
// VCN 3.0 decode ring of instance 1 and up: the (register, value) pairs naming DATA0 / DATA1 / CMD (internal offsets: PACKET0 of
// 0x10, 0x11, 0x0f), each message command's create entries. `instance0_harvested` turns a needed pin into Harvested.
[[nodiscard]] CheckStatus vcn3_decode_steering(ArrayView<const uint32_t> ib, IIbResolver& resolver, bool instance0_harvested, Steering* out);
// VCN 4.0 unified ring of instance 1 and up: engine-info packets, the decode package's message, or an AV1 session-init.
[[nodiscard]] CheckStatus vcn4_unified_steering(ArrayView<const uint32_t> ib, IIbResolver& resolver, bool instance0_harvested, Steering* out);

}  // namespace hardware::amd_video
