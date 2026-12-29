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

// RAS error counters for user space and the Crescent Island system-controller path (docs/Hardware/Intel/Xe2Xe3.md 14.5.5, 14.5.6).
//
// 14.5.5: the two counter nodes of the DRM RAS netlink family ("drm-ras", group "error-report"), each with the five error ids. Two
// backends:
//   - Driver: the counters IntelXe2HwError keeps from the SG error trees (the Ponte Vecchio layout, HwErrorMode::Trees); clearing sets
//     them to 0; there are no thresholds;
//   - Controller: Crescent Island; every query, clear and threshold operation is a system-controller command (IntelUcSysctrl) with the
//     severity and component translated, and the controller's statuses turned into errors.
// Battlemage, the integrated parts and virtual functions have no nodes (backend None).
// The netlink attribute layouts of the family's requests, replies and events are encoded and parsed here; the generic-netlink socket
// and the family registration belong to the OS's netlink layer (integration request in the status file).
//
// 14.5.6: the recovery policy over "get SoC error" at the end of probe and from the PCIe error handler (with its effects: runtime
// survivability, the cold-reset wedge), the upstream-port AER set-up, the PCIe error-handler steps, gpu_health, and the decision of
// device-memory page offlining. Step 2 (the GuC's local uncorrectable errors) is IntelUc's submission backend with the opt-in that
// IntelXe2Gt describes per GT; ras_local_error_log_level() gives the logging rule of Crescent Island.
//
// Threads: every operation of IntelXe2Ras may be called from any thread (never from interrupt context: the controller is polled). The
// controller's RAS commands are serialised by one mutex so that the status a command left is read by the same caller; all RAS commands
// of a device must go through this object. The Driver backend reads and clears IntelXe2HwError's atomics.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSysctrl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2HwError.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Survivability.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_xe2 {

// --- The netlink family (14.5.5)
inline constexpr char kDrmRasFamily[] = "drm-ras";
inline constexpr char kDrmRasGroup[] = "error-report";
enum class DrmRasCommand : uint8_t {
  ListNodes = 1,          // dump
  GetErrorCounter = 2,    // do (node and error id) or dump (node id)
  ClearErrorCounter = 3,
  ErrorEvent = 4,         // multicast
  GetErrorThreshold = 5,
  SetErrorThreshold = 6,
};
// Node attributes.
inline constexpr uint16_t kDrmRasNodeId = 1, kDrmRasNodeDeviceName = 2, kDrmRasNodeName = 3, kDrmRasNodeType = 4;
inline constexpr uint32_t kDrmRasNodeTypeErrorCounter = 1;
// Counter attributes.
inline constexpr uint16_t kDrmRasCounterNodeId = 1, kDrmRasCounterErrorId = 2, kDrmRasCounterErrorName = 3, kDrmRasCounterErrorValue = 4,
                          kDrmRasCounterErrorThreshold = 5;
// Event attributes.
inline constexpr uint16_t kDrmRasEventDeviceName = 1, kDrmRasEventNodeId = 2, kDrmRasEventNodeName = 3, kDrmRasEventErrorId = 4,
                          kDrmRasEventErrorName = 5, kDrmRasEventErrorValue = 6;

// Xe's nodes and error ids.
inline constexpr uint32_t kRasNodeCount = 2;
inline constexpr uint32_t kRasNodeCorrectable = 0, kRasNodeUncorrectable = 1;
inline constexpr uint32_t kRasErrorCount = 5;
inline constexpr uint32_t kRasErrorCoreCompute = 1, kRasErrorSocInternal = 2, kRasErrorDeviceMemory = 3, kRasErrorPcie = 4,
                          kRasErrorFabric = 5;
const char* ras_node_name(uint32_t node_id);     // null for an unknown id
const char* ras_error_name(uint32_t error_id);   // null for an unknown id

// The errors a RAS operation reports, with their Linux errno numbers for the netlink layer.
enum class Xe2RasError : uint8_t {
  Ok,
  NotPermitted,      // EPERM: every command of the family needs the administrator
  NoEntry,           // ENOENT: no such node
  InvalidArgument,   // EINVAL: missing attribute, unknown error id, controller status 1
  NotSupported,      // EOPNOTSUPP: no nodes on this device, no thresholds here, controller status 2
  TimedOut,          // ETIMEDOUT: controller status 3, the mailbox did not answer
  IoError,           // EIO: controller status 4, a reply of the wrong length
  NoSpace,           // ENOSPC: controller status 5; also a reply buffer too small for the attributes
  Protocol,          // EPROTO: any other controller status, a malformed reply
};
int32_t ras_errno(Xe2RasError error);   // 0 for Ok, else the positive errno
const char* ras_error_text(Xe2RasError error);
// A controller status field (GscServices 4.4) as an error: 0 Ok, 1 to 5 as listed, other values Protocol.
Xe2RasError ras_controller_status_error(uint32_t status);
// A failed UcSysctrl call as an error (CommandStatus takes `ras_status`).
Xe2RasError ras_sysctrl_error(intel_uc::UcSysctrlStatus status, uint32_t ras_status);

// Netlink-id translation to the controller's values (14.5.5 table). False for an id without a counterpart.
[[nodiscard]] bool ras_controller_severity(uint32_t node_id, intel_uc::UcRasSeverity* out);
[[nodiscard]] bool ras_controller_component(uint32_t error_id, intel_uc::UcRasComponent* out);
// The way back, for events. Severity 3 (informational) and component 3 (reserved) have no netlink id.
[[nodiscard]] bool ras_node_from_controller(intel_uc::UcRasSeverity severity, uint32_t* node_id);
[[nodiscard]] bool ras_error_from_controller(intel_uc::UcRasComponent component, uint32_t* error_id);

// The PCI address the nodes are named after.
struct Xe2PciAddress {
  uint16_t domain = 0;
  uint8_t bus = 0, slot = 0, function = 0;   // slot 0-31, function 0-7
};
inline constexpr uint32_t kRasDeviceNameBytes = 13;   // "dddd:bb:ss.f" and the terminating zero

enum class Xe2RasBackend : uint8_t { None, Driver, Controller };
// Crescent Island physical functions: Controller; a part whose hardware errors use the SG trees (HwErrorMode::Trees): Driver; others
// (Battlemage, integrated parts, any virtual function): None.
Xe2RasBackend ras_backend(const Xe2Identity& identity, HwErrorMode mode, bool virtual_function);

struct Xe2RasNode {
  uint32_t node_id = 0;
  const char* node_name = nullptr;
  uint32_t node_type = kDrmRasNodeTypeErrorCounter;
};
struct Xe2RasCounter {
  uint32_t node_id = 0, error_id = 0;
  const char* error_name = nullptr;
  uint32_t value = 0;
};
struct Xe2RasEvent {
  uint32_t node_id = 0, error_id = 0;
  const char* node_name = nullptr;
  const char* error_name = nullptr;
  uint32_t value = 0;
};

// The attributes of a request (absent ones are not `has_`).
struct DrmRasRequest {
  bool has_node_id = false, has_error_id = false, has_threshold = false;
  uint32_t node_id = 0, error_id = 0, threshold = 0;
};
// Parses the attribute stream of a request (after the generic-netlink header): records of u16 length (header included), u16 type,
// payload padded to 4 bytes (the flag bits 15:14 of the type are ignored). Strict, as generic netlink validates a new family: false on
// a record that runs past the end or is shorter than its header, an attribute type the requests do not have (0, 3, 4, above 5), a
// u32 attribute whose payload is not 4 bytes, or bytes left over after the last record.
[[nodiscard]] bool drm_ras_parse_request(ConstByteView attributes, DrmRasRequest* out);
// Reply and event attributes. False (with the writer failed) when `out` has no room.
[[nodiscard]] bool drm_ras_put_node(ByteWriter& out, StringView device_name, const Xe2RasNode& node);
[[nodiscard]] bool drm_ras_put_counter(ByteWriter& out, const Xe2RasCounter& counter);
[[nodiscard]] bool drm_ras_put_threshold(ByteWriter& out, const Xe2RasCounter& counter, uint32_t threshold);
[[nodiscard]] bool drm_ras_put_event(ByteWriter& out, StringView device_name, const Xe2RasEvent& event);

// Receives the error-event messages (to the "error-report" group).
class IXe2RasEventSink {
 public:
  virtual void error_event(StringView device_name, const Xe2RasEvent& event) = 0;

 protected:
  ~IXe2RasEventSink() = default;
};

class IntelXe2Ras {
 public:
  // `counters` must be given for Driver, `sysctrl` (mapped by its owner) for Controller; both may be null for None.
  IntelXe2Ras(Xe2RasBackend backend, IntelXe2HwError* counters, intel_uc::UcSysctrl* sysctrl, const Xe2PciAddress& address);
  IntelXe2Ras(const IntelXe2Ras&) = delete;
  IntelXe2Ras& operator=(const IntelXe2Ras&) = delete;

  Xe2RasBackend backend() const { return backend_; }
  StringView device_name() const { return StringView(name_, kRasDeviceNameBytes - 1); }
  uint32_t node_count() const { return backend_ == Xe2RasBackend::None ? 0u : kRasNodeCount; }

  // list-nodes, one dump entry (`index` < node_count()).
  [[nodiscard]] Xe2RasError node(bool admin, uint32_t index, Xe2RasNode* out) const;
  // get-error-counter, do.
  [[nodiscard]] Xe2RasError get_counter(bool admin, uint32_t node_id, uint32_t error_id, Xe2RasCounter* out);
  // get-error-counter, dump: every counter of the node, error ids 1 to 5 (`out` has room for kRasErrorCount). `*count` gets the
  // counters filled before a failure.
  [[nodiscard]] Xe2RasError dump_counters(bool admin, uint32_t node_id, ArrayView<Xe2RasCounter> out, uint32_t* count);
  [[nodiscard]] Xe2RasError clear_counter(bool admin, uint32_t node_id, uint32_t error_id);
  // Thresholds: Controller backend, correctable node only.
  [[nodiscard]] Xe2RasError get_threshold(bool admin, uint32_t node_id, uint32_t error_id, uint32_t* threshold);
  // `*applied` gets the threshold the controller reports it set.
  [[nodiscard]] Xe2RasError set_threshold(bool admin, uint32_t node_id, uint32_t error_id, uint32_t threshold, uint32_t* applied);

  // A do-command (get-error-counter do, clear, get-threshold, set-threshold) from its attribute stream; the reply attributes go to
  // `reply` (none for clear). Dumps (list-nodes, get-error-counter dump) are node() and dump_counters(), one message per entry.
  [[nodiscard]] Xe2RasError execute(DrmRasCommand command, bool admin, ConstByteView attributes, ByteWriter& reply);

  // 14.5.5 last paragraph: a "get pending event" reply of type 1 (threshold crossed). Classes with a severity outside 1-3 or a component
  // outside 1-6 are dropped; for the first class of each component the counter is read again and one error-event goes to `sink`.
  // Classes without a netlink id (informational severity, reserved component) send nothing. Returns the events sent.
  uint32_t threshold_crossed(const intel_uc::UcSysctrlEvent& event, IXe2RasEventSink& sink);
  // The controller's interrupt (GFX_MSTR_IRQ bit 11), from a thread: the pending events (at most 16), each threshold event through
  // threshold_crossed(). `*events_sent` gets the error-events sent.
  [[nodiscard]] Xe2RasError controller_interrupt(uint32_t msix_vector, uint8_t function, IXe2RasEventSink& sink, uint32_t* events_sent);

  // 14.5.6 step 5, gpu_health (Controller backend only, NotSupported elsewhere). Reading sends "get health" and writes the word and a
  // newline into `out` (room for kGpuHealthTextBytes), `*length` the text's length without the zero. Writing takes one of the words
  // (InvalidArgument otherwise) and sends "set health"; `*resulting` gets the health the controller reports.
  [[nodiscard]] Xe2RasError health_read(ArrayView<char> out, uint32_t* length);
  [[nodiscard]] Xe2RasError health_write(StringView text, intel_uc::UcRasHealth* resulting);

  // Diagnostics.
  uint32_t failed_event_reads() const { return __atomic_load_n(&failed_event_reads_, __ATOMIC_RELAXED); }
  uint32_t dropped_event_classes() const { return __atomic_load_n(&dropped_classes_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] Xe2RasError check(bool admin, uint32_t node_id, uint32_t error_id) const;
  [[nodiscard]] Xe2RasError read(uint32_t node_id, uint32_t error_id, uint32_t* value);

  const Xe2RasBackend backend_;
  IntelXe2HwError* const counters_;
  intel_uc::UcSysctrl* const sysctrl_;
  char name_[kRasDeviceNameBytes] = {};
  kernel::Mutex mutex_;   // the controller's RAS commands with the status they leave
  uint32_t failed_event_reads_ = 0, dropped_classes_ = 0;
};

// --- 14.5.6 step 1: the recovery policy at the end of probe and in the PCIe handler's "MMIO enabled" step.
enum class Xe2RasRecovery : uint8_t {
  Recovered,    // nothing to do, or only logged
  Reset,        // a device reset is needed
  Disconnect,   // runtime survivability or the cold-reset wedge: the device is disconnected
};
const char* ras_recovery_name(Xe2RasRecovery recovery);
// Runs UcSysctrl::process_errors() and carries out what it asks for: a CSC firmware error enters runtime survivability (through
// `survivability`, which declares the vendor-specific wedge) and disconnects; an IEH power-unit error declares the device wedged until
// a cold reset and disconnects; a reset need is returned for the caller to perform.
Xe2RasRecovery ras_recover(intel_uc::UcSysctrl& sysctrl, IntelXe2Survivability& survivability, IXe2WedgeSink& wedge);

// --- 14.5.6 step 2: the GuC's local uncorrectable errors are logged at debug level on Crescent Island (the hardware cannot tell a GT
// translation fault from a RAS error there), at error level elsewhere.
enum class Xe2LogLevel : uint8_t { Debug, Error };
Xe2LogLevel ras_local_error_log_level(Xe2Platform platform);

// --- 14.5.6 step 3: upstream-port AER (PCI Express extended capabilities, standard layout).
inline constexpr uint16_t kPcieExtCapAer = 0x0001;
inline constexpr uint32_t kPcieExtCapStart = 0x100, kPcieConfigBytes = 0x1000;
inline constexpr uint32_t kAerUncorrectableStatus = 0x04, kAerUncorrectableMask = 0x08, kAerUncorrectableSeverity = 0x0C;
inline constexpr uint32_t kAerUncorrectableInternal = 1u << 22;
// The offset of a PCI Express extended capability in a 4 KiB configuration space, 0 when absent. The list is followed for at most
// (4096 - 256) / 4 entries; a next pointer below 0x100, unaligned or past the space ends it.
uint32_t pcie_find_ext_capability(driver::IRegisterSpace& config, uint16_t id);
enum class Xe2AerSetup : uint8_t { Configured, NoAer };
// On the configuration space of the switch upstream port (two bridges above the GPU function): clears a pending uncorrectable internal
// error (write 1 to clear), makes it non-fatal, unmasks it. The caller then saves the port's state (PCI layer). NoAer leaves it alone.
Xe2AerSetup ras_configure_upstream_aer(driver::IRegisterSpace& port_config);

// --- 14.5.6 step 4: the PCIe error handlers.
enum class Xe2PciChannel : uint8_t { Normal, Frozen, PermanentFailure };
enum class Xe2PciErsResult : uint8_t { CanRecover, NeedReset, Disconnect, Recovered };
const char* pci_ers_result_name(Xe2PciErsResult result);

// What the handlers ask of the device instance (M1) and the PCI layer.
class IXe2PciRecoveryHost {
 public:
  virtual void mark_wedged() = 0;              // the device-wide wedged mark (submissions fail)
  virtual void wedge_all_gts() = 0;            // every GT declared wedged
  virtual void disable_pci_device() = 0;
  virtual void restore_pci_state() = 0;
  [[nodiscard]] virtual bool enable_pci_device() = 0;
  [[nodiscard]] virtual bool reprobe() = 0;    // remove and probe the driver again
  virtual void clear_wedged() = 0;

 protected:
  ~IXe2PciRecoveryHost() = default;
};

struct Xe2PciRecoveryState {
  bool boot_survivability = false;   // the device came up in boot survivability (15.6)
  bool wedged = false;               // already wedged
  bool wedge_on_any_hang = false;    // the administrator's wedge mode "on any hang, no reset"
};

// One per device. `wedge` takes the "no recovery" wedge of the wedge mode "on any hang, no reset" and the cold-reset wedge of the
// recovery policy. `sysctrl` and `survivability` serve the "MMIO enabled" step; a part without a system controller passes null for
// both and that step reports Recovered.
class IntelXe2PciRecovery {
 public:
  IntelXe2PciRecovery(IXe2PciRecoveryHost& host, IXe2WedgeSink& wedge, intel_uc::UcSysctrl* sysctrl, IntelXe2Survivability* survivability)
      : host_(host), wedge_(wedge), sysctrl_(sysctrl), survivability_(survivability) {}

  Xe2PciErsResult error_detected(Xe2PciChannel channel, const Xe2PciRecoveryState& state);
  Xe2PciErsResult mmio_enabled(const Xe2PciRecoveryState& state);
  Xe2PciErsResult slot_reset();
  void resume();
  // The new instance stays marked wedged from a successful slot reset until resume.
  bool wedged_until_resume() const { return __atomic_load_n(&held_wedged_, __ATOMIC_ACQUIRE); }

 private:
  void prepare_for_reset();

  IXe2PciRecoveryHost& host_;
  IXe2WedgeSink& wedge_;
  intel_uc::UcSysctrl* const sysctrl_;
  IntelXe2Survivability* const survivability_;
  bool held_wedged_ = false;
};

// --- 14.5.6 step 5: the words of gpu_health (IntelXe2Ras::health_read / health_write).
inline constexpr uint32_t kGpuHealthTextBytes = 10;   // "critical\n" and a zero
const char* gpu_health_word(intel_uc::UcRasHealth health);
// "ok", "warning" or "critical", optionally followed by one newline.
[[nodiscard]] bool gpu_health_parse(StringView text, intel_uc::UcRasHealth* out);

// --- 14.5.6 step 6: device-memory page offlining.
inline constexpr uint64_t kVramOfflinePageBytes = 4096;
class IXe2VramReserver {
 public:
  // Takes the page at device physical address `address` (page aligned) out of the VRAM allocator for good. False when it cannot.
  [[nodiscard]] virtual bool reserve_page(uint64_t address) = 0;

 protected:
  ~IXe2VramReserver() = default;
};
enum class Xe2PageOffline : uint8_t {
  Reserved,           // the page is no longer handed out
  Disabled,           // the per-device switch turned offlining off
  OutsideVram,        // not in the tile's memory: ignored
  NeedsBusReset,      // in the stolen areas above the usable memory: cannot be reserved, ask for a secondary bus reset
  ReserveFailed,      // the allocator could not take the page (already in use)
};
const char* page_offline_name(Xe2PageOffline result);
// `address` is rounded down to its page. `disabled` is the configfs switch, read on Crescent Island only.
Xe2PageOffline ras_offline_page(const Xe2LocalMemory& local, Xe2Platform platform, bool disabled, uint64_t address,
                                IXe2VramReserver& reserver);

}  // namespace hardware::intel_xe2
