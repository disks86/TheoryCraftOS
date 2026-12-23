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

// The VCPU buffer across a suspend (docs/Hardware/AMD/VideoCodecs.md section 15.5). The firmware keeps its session state in the VCPU
// buffer, so the driver copies the whole buffer to system memory before the power goes and writes it back on resume:
//
// - UVD before Polaris (UVD below 6.3) only when a session handle is open; Polaris, Vega M and every later UVD always. VCN always, per
//   instance that is not harvested (the caller keeps one AmdVideoVcpuSave per instance).
// - After a RAS fatal interrupt the copy is skipped because the buffer is then corrupt: UVD stores zeros in its place (the resume writes
//   them back), VCN saves nothing; VCN also saves nothing during a PCIe DPC recovery.
// - Resume with a saved copy: written back, then dropped. Without one: the firmware image at offset 0 when the driver loaded it (the PSP
//   loads it otherwise: nothing is copied) and the rest of the buffer zeroed; UVD's sessions are then gone, so its fences in flight are
//   completed (the caller fails them with AmdVideoRing::abandon_all).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video {

enum class VcpuEngine : uint8_t { Uvd, Vcn };

struct AmdVideoSuspendInfo {
  VcpuEngine engine = VcpuEngine::Vcn;
  IpVersion version;            // the UVD version (Polaris and later from 6.3), or the VCN version
  bool session_open = false;    // UVD before Polaris: a session handle is open
  bool ras_fatal = false;       // a RAS fatal interrupt was seen
  bool dpc_recovery = false;    // a PCIe DPC recovery is running (VCN)
};

enum class SuspendSave : uint8_t {
  Copied,    // the buffer was copied
  Zeros,     // UVD after a RAS fatal error: zeros stored in its place
  Skipped,   // nothing saved (no session on an old UVD, VCN after RAS fatal or during DPC)
};

enum class ResumeLoad : uint8_t {
  Restored,     // the saved copy was written back
  Reloaded,     // no copy: firmware at 0 (driver-loaded) and the rest zeroed
};

struct ResumeResult {
  ResumeLoad load = ResumeLoad::Reloaded;
  bool fail_fences = false;   // UVD without a saved copy: its sessions are gone, fail the fences in flight
};

enum class SuspendStatus : uint8_t { Ok, BadConfig, NoMemory };

// UVD 6.3 (Polaris 10/11/12, Vega M) and later save always; older UVD only with an open session.
constexpr bool uvd_saves_always(IpVersion uvd) { return uvd.major > 6 || (uvd.major == 6 && uvd.minor >= 3); }

class AmdVideoVcpuSave {
 public:
  explicit AmdVideoVcpuSave(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~AmdVideoVcpuSave() { drop(); }
  AmdVideoVcpuSave(const AmdVideoVcpuSave&) = delete;
  AmdVideoVcpuSave& operator=(const AmdVideoVcpuSave&) = delete;

  // `vcpu`: the whole VCPU buffer (device memory; invalidated before it is read). A copy from an earlier suspend that was never resumed
  // is replaced. NoMemory leaves nothing saved (the resume then reloads).
  [[nodiscard]] SuspendStatus suspend(ConstByteView vcpu, const AmdVideoSuspendInfo& info, SuspendSave* what);
  // `firmware`: the image the driver loads at offset 0 (empty when the PSP loads it). BadConfig (nothing written) when the saved copy
  // or the firmware does not fit the buffer. The buffer is cleaned after it is written.
  [[nodiscard]] SuspendStatus resume(ByteView vcpu, ConstByteView firmware, VcpuEngine engine, ResumeResult* result);

  bool saved() const { return !copy_.empty(); }
  uint64_t saved_bytes() const { return copy_.size(); }

 private:
  void drop();

  allocators::IAllocator& allocator_;
  ArrayView<uint8_t> copy_;
};

}  // namespace hardware::amd_video
