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

// The trusted applications of docs/Hardware/AMD/FirmwarePspSmu.md section 8.9 above the LOAD_TA / INVOKE_CMD / UNLOAD_TA commands of
// AmdFwPsp: the RAS, XGMI, RAP and secure-display TAs, each with its 16 KiB shared buffer (4 KiB aligned, VRAM or GTT) and its command
// flows; the command and status numbers come from FirmwarePspSmu.Enums.md sections 19 to 28 (AmdFwEnums.hpp).
//
// The shared-buffer layouts are not in the document (8.9 outlines only the RAS one); they are the TA interface headers' (ta_ras_if.h,
// ta_xgmi_if.h, ta_rap_if.h, ta_secureDisplay_if.h of the reference driver, read only, not copied), laid out by the C rules for x86-64 and
// recorded in the status file. The offsets below are those layouts.
//
// Each TA object keeps one mutex around its shared buffer: a command fills the buffer, invokes and reads the answer under it, so two
// threads never interleave on one buffer. The PSP ring itself is serialised by AmdFwPsp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

inline constexpr uint64_t kTaSharedAlignment = 4096;

// One TA session and its shared buffer.
class TaContext {
 public:
  TaContext(AmdFwPsp& psp, IAmdFwDevice& device) : psp_(psp), device_(device) {}
  ~TaContext();
  TaContext(const TaContext&) = delete;
  TaContext& operator=(const TaContext&) = delete;

  // Allocates the shared buffer once (NoMemory on failure).
  [[nodiscard]] PspStatus prepare();
  ByteView shared() const { return shared_.cpu; }
  // LOAD_TA with the shared buffer. The session counts as loaded only on Ok.
  [[nodiscard]] PspStatus load(ConstByteView image);
  [[nodiscard]] PspStatus invoke(uint32_t command);
  // UNLOAD_TA when loaded; Ok when nothing is loaded.
  [[nodiscard]] PspStatus unload();
  void release_shared();
  bool loaded() const { return loaded_; }
  uint32_t session() const { return session_; }
  uint32_t response_status() const { return response_.status; }   // the PSP's status of the last command

 private:
  AmdFwPsp& psp_;
  IAmdFwDevice& device_;
  GpuBuffer shared_;
  uint32_t session_ = 0;
  bool loaded_ = false;
  PspResponse response_;
};

// ------------------------------------------------------------------------------------------------------------------------------------- RAS
// ta_ras_shared_memory: cmd_id +0, resp_id +4, ras_status +8, if_version +12, input union +16 (1 KiB), output union +1040 (1 KiB).
namespace ras_layout {
inline constexpr uint32_t kCommand = 0, kResponse = 4, kStatus = 8, kIfVersion = 12, kInput = 16, kOutput = 1040, kBytes = 2064;
inline constexpr uint32_t kHostIfVersion = 0;   // RAS_TA_HOST_IF_VER: a TA reporting a newer interface is refused
// Sub-block index bits 31:12 carry the device-instance mask of an injection (AMDGPU_RAS_INST_SHIFT / _MASK).
inline constexpr uint32_t kInstanceShift = 12, kInstanceMask = 0xFFFFF000u;
}  // namespace ras_layout

enum class RasAddressType : uint32_t { McaToPa = 0, PaToMca = 1 };

struct RasInitFlags {
  bool poison_mode = false;
  bool dgpu_mode = false;         // not CPU-connected and not an APP APU
  uint16_t xcc_mask = 0;
  uint8_t channel_dis_num = 0;    // twice the number of half-used memory channels
  uint8_t nps_mode = 0;           // TA_RAS_UNKNOWN_MODE 0, NPS1 1, NPS2 2, NPS4 4, NPS8 8
  uint64_t active_umc_mask = 0;   // low half in active_umc_mask, high half in ext_umc_mask
  uint8_t vram_type = 0;
};
struct RasTriggerError {
  RasTaBlock block = RasTaBlock::Umc;
  RasTaErrorType type = RasTaErrorType::None;
  uint32_t sub_block_index = 0;
  uint64_t address = 0;
  uint64_t value = 0;
};
struct RasMcaAddress {
  uint64_t error_address = 0;
  uint32_t channel = 0, umc = 0, node = 0, socket = 0;
};
struct RasPhysicalAddress {
  uint64_t address = 0;
  uint32_t bank = 0, channel_index = 0;
};
struct RasQueryAddress {
  RasAddressType type = RasAddressType::McaToPa;   // input only
  RasMcaAddress mca;
  RasPhysicalAddress pa;
};
struct RasOutputFlags {
  bool init_success = false, inject_switch_disabled = false, register_access_failed = false;
};

enum class RasResult : uint8_t {
  Ok,
  NotLoaded,             // no RAS TA session (initialize first)
  NotSupported,          // SR-IOV (a VF does not drive the RAS TA), or no RAS TA image
  PspFailed,             // the PSP command failed (`psp`)
  TaStatus,              // the TA answered with a non-zero RAS status (`ras_status`)
  AccessDenied,          // injection into a critical region (TA_RAS_STATUS__TEE_ERROR_ACCESS_DENIED)
  UnsupportedInterface,  // the TA's if_version is newer than this driver's
  BadArgument,
};
struct RasOutcome {
  RasResult result = RasResult::Ok;
  PspStatus psp = PspStatus::Ok;
  uint32_t ras_status = 0;
  RasOutputFlags flags;
};

// 8.9 "on init the driver may set the GECC boot configuration": the decision of the RAS TA bring-up. `boot_config` is the Get answer, or
// kGeccUnknown when the Get failed or dynamic boot configuration is not supported.
inline constexpr uint32_t kGeccUnknown = 0xFF;
enum class GeccAction : uint8_t { None, Enable /* Set GECC */, Disable /* Set 0 */ };
struct GeccPolicy {
  bool default_ecc_enabled = false;   // the chip enables ECC by default
  bool ras_forced_on = false;          // the user asked for RAS (amdgpu_ras_enable = 1)
  bool umc_ras_supported = false;
};
GeccAction gecc_action(uint32_t boot_config, const GeccPolicy& policy);

class AmdFwRasTa {
 public:
  AmdFwRasTa(AmdFwPsp& psp, IAmdFwDevice& device, bool sriov) : context_(psp, device), psp_(psp), sriov_(sriov) {}

  // The GECC step of the bring-up (before the TA load): Get, then Set GECC / Set 0 as gecc_action() decides. `action` reports what was done.
  [[nodiscard]] PspStatus apply_gecc_policy(bool dynamic_boot_config, const GeccPolicy& policy, GeccAction* action);
  // Zeroes the shared buffer, writes the init flags, loads the TA. Initialised only when the load is Ok and the RAS status is 0; a load
  // the TA answered with a non-zero RAS status is unloaded again.
  [[nodiscard]] RasOutcome initialize(ConstByteView image, const RasInitFlags& flags);
  bool initialized() const { return initialized_; }
  [[nodiscard]] RasOutcome enable_features(RasTaBlock block, RasTaErrorType type, bool enable);
  // `instance_mask` (the physical instances of the block) goes into sub-block index bits 31:12.
  [[nodiscard]] RasOutcome trigger_error(const RasTriggerError& error, uint32_t instance_mask);
  // Translates an MCA address to a physical one or back. Fails on any non-zero PSP or RAS status.
  [[nodiscard]] RasOutcome query_address(const RasQueryAddress& in, RasQueryAddress* out);
  [[nodiscard]] PspStatus terminate();

  // A RAS fatal-error interrupt was seen (amdgpu_ras_intr_triggered): the TA's answers are no longer reliable, so the status checks are
  // skipped and an injection counts as done. Set from the interrupt path; read under the TA mutex.
  void set_fatal_error(bool seen) { __atomic_store_n(&fatal_error_, seen, __ATOMIC_RELEASE); }

 private:
  [[nodiscard]] RasOutcome send(RasTaCommand command);

  TaContext context_;
  AmdFwPsp& psp_;
  kernel::Mutex mutex_;
  bool sriov_;
  bool initialized_ = false;
  bool fatal_error_ = false;
};

// ------------------------------------------------------------------------------------------------------------------------------------- XGMI
// ta_xgmi_shared_memory: cmd_id +0, resp_id +4, xgmi_status +8, flag_extend_link_record +12, caps_flag +13, input union +16 (1032 bytes),
// output union +1048 (2056 bytes). Node info 16 bytes (node_id +0, num_hops +8, is_sharing_enabled +9, sdma_engine +12); peer link 16 bytes
// (node_id +0, num_links +8); extended peer link 32 bytes (node_id +0, num_links +8, port pairs {dst, src} from +9).
namespace xgmi_layout {
inline constexpr uint32_t kCommand = 0, kResponse = 4, kStatus = 8, kExtendFlag = 12, kCaps = 13, kInput = 16, kOutput = 1048, kBytes = 3104;
inline constexpr uint32_t kMaxNodes = 64, kMaxPorts = 8;
inline constexpr uint32_t kNodesAt = 8, kNodeBytes = 16, kPeerBytes = 16, kExtendedPeerBytes = 32;
inline constexpr uint8_t kCapsExtendedPeerLinks = 1;   // EXTEND_PEER_LINK_INFO_CMD_FLAG
}  // namespace xgmi_layout

struct XgmiPort {
  uint8_t dst = 0, src = 0;
};
struct XgmiNode {
  uint64_t node_id = 0;
  uint8_t num_hops = 0;
  bool sharing = false;
  int32_t sdma_engine = -1;   // TA_XGMI_ASSIGNED_SDMA_ENGINE__NOT_ASSIGNED
  uint8_t num_links = 0;
  XgmiPort ports[xgmi_layout::kMaxPorts];
};
struct XgmiTopology {
  uint32_t num_nodes = 0;
  XgmiNode nodes[xgmi_layout::kMaxNodes];
};

// The hive-level reflection of extended topology data (a TA that ran out of link records keeps one direction only): in `mirror` (the
// topology of the device whose node id is `info.node_id`), the entry of `source_node` takes the hop count and sharing flag of `info`, and
// its links with source and destination ports swapped, unless `info` has no links.
void xgmi_reflect(XgmiTopology& mirror, uint64_t source_node, const XgmiNode& info);

// The hive the TA's device belongs to: called for every node whose information must be reflected. Implemented by the family unit, which
// owns the topology of every device of the hive.
class IXgmiHive {
 public:
  virtual void reflect(uint64_t source_node, const XgmiNode& info) = 0;

 protected:
  ~IXgmiHive() = default;
};

struct XgmiOptions {
  IpVersion mp0;
  uint32_t ta_version = 0;            // the XGMI TA's firmware version (the TA container descriptor)
  bool sriov = false;
  bool sriov_extended_links = false;  // SR-IOV: the host says the TA supports extended peer links
  bool connected_to_cpu = false;
};

class AmdFwXgmiTa {
 public:
  AmdFwXgmiTa(AmdFwPsp& psp, IAmdFwDevice& device, const XgmiOptions& options) : context_(psp, device), options_(options) {}

  // Loads the TA (unless `load` is false: a re-initialisation of a loaded session) and sends INITIALIZE with the extended-record flag;
  // keeps the capability flags the TA answers with.
  [[nodiscard]] PspStatus initialize(ConstByteView image, bool extended_data, bool load = true);
  bool initialized() const { return context_.loaded(); }
  uint8_t caps() const { return caps_; }
  bool extended_link_info() const;
  // Peer-link queries: MP0 13.0.2 with a TA of 0x2000000B or later, and MP0 13.0.6 and later.
  bool peer_links_supported() const;
  // Extended topology data: MP0 13.0.2 not connected to a CPU.
  bool extended_data_supported() const;

  [[nodiscard]] PspStatus hive_id(uint64_t* id);
  [[nodiscard]] PspStatus node_id(uint64_t* id);
  // GET_TOPOLOGY_INFO for the first `devices` nodes of `topology`, then GET_PEER_LINKS or GET_EXTEND_PEER_LINKS where supported, with the
  // reflection of 13.0.6 / 13.0.14 / SR-IOV / extended data through `hive` with this device's node id (node_id() must have run; `hive`
  // may be null when nothing needs reflecting). BadArgument for more than 64 nodes, a TA answer of more than 64, or a missing hive.
  // A non-zero xgmi_status fails every XGMI command with CommandFailed (last_status()).
  [[nodiscard]] PspStatus topology(uint32_t devices, XgmiTopology* topology, bool extended_data, IXgmiHive* hive);
  // SET_TOPOLOGY_INFO: every node with sharing enabled.
  [[nodiscard]] PspStatus set_topology(uint32_t devices, const XgmiTopology& topology);
  [[nodiscard]] PspStatus terminate();
  uint32_t last_status() const { return last_status_; }   // xgmi_status of the last command

 private:
  [[nodiscard]] PspStatus invoke(XgmiTaCommand command);

  TaContext context_;
  XgmiOptions options_;
  kernel::Mutex mutex_;
  uint8_t caps_ = 0;
  uint32_t last_status_ = 0;
  uint64_t own_node_ = 0;
  bool have_own_node_ = false;
};

// -------------------------------------------------------------------------------------------------------------------------------------- RAP
// ta_rap_shared_memory: cmd_id +0, validation_method_id +4, resp_id +8, rap_status +12, input +16 (8 bytes), output +24 (six u32), reserved.
namespace rap_layout {
inline constexpr uint32_t kCommand = 0, kMethod = 4, kResponse = 8, kStatus = 12, kInput = 16, kOutput = 24, kBytes = 112;
inline constexpr uint32_t kMethodA = 1;
}  // namespace rap_layout

struct RapValidation {
  uint32_t last_subsection = 0, total = 0, valid = 0, last_address = 0, last_value = 0, last_expected = 0;
};
enum class RapResult : uint8_t { Ok, NotLoaded, NotSupported, PspFailed, TaStatus, BadArgument };
struct RapOutcome {
  RapResult result = RapResult::Ok;
  PspStatus psp = PspStatus::Ok;
  uint32_t rap_status = 0;   // TA_RAP_STATUS__SUCCESS is 1
};

class AmdFwRapTa {
 public:
  AmdFwRapTa(AmdFwPsp& psp, IAmdFwDevice& device, bool sriov) : context_(psp, device), sriov_(sriov) {}
  // Load, then INITIALIZE; anything but success unloads the TA and frees its buffer.
  [[nodiscard]] RapOutcome initialize(ConstByteView image);
  bool initialized() const { return context_.loaded(); }
  [[nodiscard]] RapOutcome validate_l0(RapValidation* out);
  [[nodiscard]] PspStatus terminate();

 private:
  [[nodiscard]] RapOutcome invoke(RapTaCommand command, RapValidation* out);
  TaContext context_;
  kernel::Mutex mutex_;
  bool sriov_;
};

// --------------------------------------------------------------------------------------------------------------------------- Secure display
// ta_securedisplay_cmd: cmd_id +0, status +4, reserved +8, input +16 (16 bytes: phy_id +0, roi_idx +4), output +32 (16 bytes: query_cmd_ret,
// or the I2C buffer of 15 / 16 bytes).
namespace securedisplay_layout {
inline constexpr uint32_t kCommand = 0, kStatus = 4, kInput = 16, kOutput = 32, kBytes = 48;
inline constexpr uint32_t kQueryAnswer = 0xAB;   // TA_SECUREDISPLAY_QUERY_CMD_RET
inline constexpr uint32_t kPhyCount = 4;
inline constexpr uint32_t kI2cBytes = 15, kI2cBytesV2 = 16;
}  // namespace securedisplay_layout

enum class SecureDisplayResult : uint8_t { Ok, NotLoaded, NotSupported, PspFailed, TaStatus, QueryFailed, BadArgument };
struct SecureDisplayOutcome {
  SecureDisplayResult result = SecureDisplayResult::Ok;
  PspStatus psp = PspStatus::Ok;
  uint32_t status = 0;
};

class AmdFwSecureDisplayTa {
 public:
  AmdFwSecureDisplayTa(AmdFwPsp& psp, IAmdFwDevice& device, bool sriov) : context_(psp, device), sriov_(sriov) {}
  // Load (refused without display hardware), then QUERY_TA, which must answer success and 0xAB; otherwise the TA is unloaded.
  [[nodiscard]] SecureDisplayOutcome initialize(ConstByteView image, bool has_display);
  bool initialized() const { return context_.loaded(); }
  // SEND_ROI_CRC (15-byte I2C buffer) for PHY 0 to 3, and SEND_ROI_CRC_V2 (16 bytes) with the region index.
  [[nodiscard]] SecureDisplayOutcome send_roi_crc(uint32_t phy, ByteView i2c);
  [[nodiscard]] SecureDisplayOutcome send_roi_crc_v2(uint32_t phy, uint8_t roi, ByteView i2c);
  [[nodiscard]] PspStatus terminate();

 private:
  [[nodiscard]] SecureDisplayOutcome run(SecureDisplayTaCommand command, uint32_t phy, uint8_t roi, ByteView i2c);
  TaContext context_;
  kernel::Mutex mutex_;
  bool sriov_;
};

}  // namespace hardware::amd_fw
