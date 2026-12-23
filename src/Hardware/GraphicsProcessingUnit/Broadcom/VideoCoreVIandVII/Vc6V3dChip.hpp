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

// Which V3D a device-tree node is and what its identification registers say (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 1, 4 and
// 7.1 steps 1-2, 7-9): the four compatibles with their register windows and interrupts, the decoded HUB_IDENT1-3 and core IDENT0-2 words, the
// checks the probe makes, and the revision-dependent behaviour of section 1 as plain flags.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/StringView.hpp"

namespace hardware::vc6_v3d {

enum class Vc6V3dSoc : uint8_t { Bcm7268, Bcm7278, Bcm2711, Bcm2712 };

// One row of the compatible table of section 1 and the bus resources of section 4.
struct Vc6V3dChipInfo {
  Vc6V3dSoc soc;
  StringView compatible;
  uint32_t version;              // 33, 41, 42, 71 (major * 10 + minor)
  uint32_t hub_bytes;            // the smallest hub window the unit accepts
  uint32_t core_bytes;           // the smallest core 0 window (it reaches the CSD and error registers)
  bool needs_gca;                // below 4.1
  bool needs_sms;                // 7.1
  bool bridge_without_reset;     // 3.3 and 4.1: the `bridge` window is mapped when the node has no `resets`
  bool shared_interrupt;         // 4.2: one line for hub and core
};

// Section 1: BCM7268 3.3, BCM7278 4.1, BCM2711 4.2, BCM2712 7.1. The window sizes are the smallest that reach every register the unit uses
// (hub: MMU_DEBUG_INFO at 0x1238; core: ERR_STAT at 0xf20; sms: TEE_CS at 0x400; gca: SAFE_SHUTDOWN_ACK at 0xb4; bridge: SW_INIT_1 at 0xc).
inline constexpr uint32_t kHubMinBytes = 0x1240, kCoreMinBytes = 0xF24, kSmsMinBytes = 0x404, kGcaMinBytes = 0xB8, kBridgeMinBytes = 0x10;
inline constexpr Vc6V3dChipInfo kChips[] = {
    {Vc6V3dSoc::Bcm7268, "brcm,7268-v3d", 33, kHubMinBytes, kCoreMinBytes, true, false, true, false},
    {Vc6V3dSoc::Bcm7278, "brcm,7278-v3d", 41, kHubMinBytes, kCoreMinBytes, false, false, true, false},
    {Vc6V3dSoc::Bcm2711, "brcm,2711-v3d", 42, kHubMinBytes, kCoreMinBytes, false, false, false, true},
    {Vc6V3dSoc::Bcm2712, "brcm,2712-v3d", 71, kHubMinBytes, kCoreMinBytes, false, true, false, false},
};
inline constexpr StringView kCompatibles[] = {"brcm,7268-v3d", "brcm,7278-v3d", "brcm,2711-v3d", "brcm,2712-v3d"};
static_assert(sizeof(kCompatibles) / sizeof(kCompatibles[0]) == sizeof(kChips) / sizeof(kChips[0]));

// The row of the first compatible of `device` that is in the table; nullptr when none is.
const Vc6V3dChipInfo* chip_for(const driver::PlatformDevice& device);

// What section 7.1 steps 1-2 take from the node: the windows by name and the interrupts (the first is the hub's, the optional second the core's).
struct Vc6V3dNodeResources {
  const driver::PlatformRange* hub = nullptr;
  const driver::PlatformRange* core = nullptr;
  const driver::PlatformRange* sms = nullptr;      // 7.1
  const driver::PlatformRange* gca = nullptr;      // below 4.1
  const driver::PlatformRange* bridge = nullptr;   // 3.3 and 4.1 without a reset controller
  const driver::PlatformInterrupt* hub_interrupt = nullptr;
  const driver::PlatformInterrupt* core_interrupt = nullptr;   // nullptr: the hub line carries both (BCM2711)
  bool has_reset = false;
  bool has_clock = false;
  bool has_power_domain = false;
};

enum class NodeError : uint8_t { None, NoHub, NoCore, NoSms, NoGca, NoBridge, WindowTooSmall, NoInterrupt };
const char* node_error_name(NodeError error);

// Finds the windows the version needs (hub and core0 always; sms from 7.1; gca below 4.1; bridge on 3.3/4.1 when there is no `resets`), checks
// their sizes, and the interrupts. A window without a name is not accepted: the binding requires reg-names.
[[nodiscard]] NodeError parse_node(const driver::PlatformDevice& device, const Vc6V3dChipInfo& chip, Vc6V3dNodeResources* out);

// The identification registers, read once and decoded (section 1).
struct Vc6V3dIdentity {
  uint32_t hub_ident1 = 0, hub_ident2 = 0, hub_ident3 = 0, core_ident0 = 0, core_ident1 = 0, core_ident2 = 0;
  // HUB_IDENT1
  uint32_t tver = 0, rev = 0, cores = 0, hosts = 0;
  bool with_l3c = false, with_tfu = false, with_tsy = false, with_mso = false;
  // HUB_IDENT2, HUB_IDENT3
  uint32_t l3c_kib = 0;
  bool with_mmu = false;
  uint32_t ip_index = 0, ip_revision = 0, compat_revision = 0;
  // Core IDENT0-2
  uint32_t core_version_major = 0, core_version_minor = 0, slices = 0, qpus_per_slice = 0, tmus_per_slice = 0, semaphores = 0, vpm_size_field = 0;
  bool bcg_int = false;

  uint32_t version() const { return tver * 10 + rev; }                                   // Linux's view (hub)
  uint32_t core_version() const { return core_version_major * 10 + core_version_minor; }   // Mesa's view (core)
  uint32_t qpus() const { return slices * qpus_per_slice; }
  // Section 11.6: Mesa's unit (8 KiB); Linux's header says 1 KiB (Open gaps). The unit follows Mesa.
  uint32_t vpm_bytes() const { return vpm_size_field * 8 * 1024; }
};

// Reads HUB_IDENT1-3 and core IDENT0-2 (the device must be powered and clocked).
Vc6V3dIdentity read_identity(driver::IRegisterSpace& hub, driver::IRegisterSpace& core);
Vc6V3dIdentity decode_identity(uint32_t hub1, uint32_t hub2, uint32_t hub3, uint32_t core0, uint32_t core1, uint32_t core2);

enum class IdentityError : uint8_t {
  None,
  NoAnswer,          // every word read all-ones or zero: the block is not powered or not there
  VersionMismatch,   // TVER * 10 + REV is not the compatible's version (Linux only warns; this unit refuses: the register layout depends on it)
  CoreMismatch,      // the core's IDENT0/IDENT1 version disagrees with the hub's
  NoMmu,             // HUB_IDENT2.WITH_MMU clear: every client goes through the MMU (section 9), there is no other way to give the GPU memory
  NoCores,           // NCORES is 0
};
const char* identity_error_name(IdentityError error);
[[nodiscard]] IdentityError check_identity(const Vc6V3dIdentity& identity, const Vc6V3dChipInfo& chip);

// The revision-dependent behaviour of section 1 ("Revision-dependent behaviour" and "Capabilities that differ between 4.2 and 7.1").
struct Vc6V3dFeatures {
  uint32_t version = 0;
  uint32_t revision = 0;
  bool csd_cfg4_is_batch_count = false;   // 7.1 rev >= 6: CFG4 is the number of batches, not batches - 1
  bool float_unpack_max0 = false;         // 7.1 rev >= 7, or rev 6 with compat_rev >= 4
  bool unpack_saturate = false;           // 4.5.7 and later
  bool draw_index_record = false;         // 7.1 rev >= 10
  bool gfxh1461_fixed = false;            // 4.3.18 and later
  bool needs_default_attributes = false;  // v <= 42
  bool has_csd = false;                   // the CSD and CACHE_CLEAN queues exist from 4.1
  bool has_tfu = false;                   // HUB_IDENT1.WITH_TFU
  bool has_perfmon = false;               // SUPPORTS_PERFMON: from 4.1
  bool has_gca = false;                   // below 4.1
  bool has_sms = false;                   // 7.1
  bool misccfg_ovrtmuout = false;         // below 4.1 (section 7.2)
  bool l2t_flush_wait_before_clean = false;   // below 7.1 (GFXH-1897)
  uint32_t counter_sources = 0;           // 87 on 4.2, 93 on 7.1, 0 otherwise
  uint32_t render_targets = 0;            // 4 or 8
  uint32_t max_framebuffer = 0;           // 4096 or 7680
  uint32_t clipper_xy_granularity = 0;    // 256 or 64 (sub-pixel steps of Clipper XY Scaling)
  uint32_t cle_readahead = 0;             // 256 or 1024 bytes
  uint32_t mmu_cache_clear_bit = 0;       // MMUC_CONTROL.CLEAR: bit 3 below 7.1, bit 11 on 7.1
};
Vc6V3dFeatures features_of(const Vc6V3dIdentity& identity);

// Whether (major, minor, revision) is at least (want_major, want_minor, want_revision), as the "4.5.7 and later" rules of section 1 compare.
constexpr bool version_at_least(uint32_t major, uint32_t minor, uint32_t revision, uint32_t want_major, uint32_t want_minor, uint32_t want_revision) {
  if (major != want_major) return major > want_major;
  if (minor != want_minor) return minor > want_minor;
  return revision >= want_revision;
}

}  // namespace hardware::vc6_v3d
