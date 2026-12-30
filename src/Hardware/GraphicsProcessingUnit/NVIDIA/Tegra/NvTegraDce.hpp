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

// The CPU side of the Tegra234/Tegra264 Display Controller Engine (docs/Hardware/Nvidia/Tegra.Display234.md 5 and 6): the Cortex-R5 that runs the
// display resource manager. The CPU reaches it through the HSP block of the DCE aperture (shared mailboxes, shared semaphore 0, interrupt enables) and
// three IVC channels in one DMA buffer (admin, RM, RM notify).
//
// start() runs the bootstrap of 5.5: boot complete (or ask for the READY interrupt), the queue buffer, the boot commands of 5.4 on mailbox 6 (replies on
// mailbox 7), the admin channel handshake, the admin VERSION / IPC_CREATE / SET_LOGGING / RM_BOOTSTRAP sequence of 5.7 and the RM and notify channel
// handshakes. After it the RPCs of 6.1 go over the RM channel, one at a time (synchronous send and receive), and the events of 6.3 arrive on the notify
// channel and are handed to INvTegraDceEvents from poll() or the deferred work the mailbox interrupt starts.
//
// The firmware itself is started by the boot loader on a production boot (5.6, and the document's open gap "who loads the DCE firmware"); this class
// waits for it and never loads it.
//
// Thread safety: the RPCs are serialized by one mutex, the mailbox servicing by another (lock order: RPC, then mailboxes; the notify channel has its own,
// taken without the others). The interrupt routine only disarms the HSP interrupt and signals the deferred work; all servicing runs in threads.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIvc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

class INvTegraGpuIommu;

enum class NvTegraDceSoc : uint8_t { Tegra234, Tegra264 };

// The HSP block the CPU uses (5.1; Tegra.IntegratedGpuRegisters.md 6.4 and 6.5, HSP 0 on Tegra264).
struct NvTegraDceLayout {
  uint32_t interrupt_enable;   // IE0; IE(i) = + 4i
  uint32_t interrupt_status;   // IR
  uint32_t mailbox;            // SM0; SM(i) = + 0x8000·i, its full interrupt enable + 4, empty + 8
  uint32_t semaphore;          // SS0 state; SS(i) = + 0x10000·i, set + 4, clear + 8

  constexpr uint32_t ie(uint32_t i) const { return interrupt_enable + 4 * i; }
  constexpr uint32_t sm(uint32_t i) const { return mailbox + 0x8000 * i; }
  constexpr uint32_t sm_full_ie(uint32_t i) const { return sm(i) + 4; }
  constexpr uint32_t sm_empty_ie(uint32_t i) const { return sm(i) + 8; }
  constexpr uint32_t ss_state(uint32_t i) const { return semaphore + 0x10000 * i; }
  constexpr uint32_t ss_set(uint32_t i) const { return ss_state(i) + 4; }
  constexpr uint32_t ss_clear(uint32_t i) const { return ss_state(i) + 8; }
  // The aperture must reach the last register used (SS3 clear).
  constexpr uint64_t bytes_needed() const { return uint64_t{ss_clear(3)} + 4; }
};
inline constexpr NvTegraDceLayout kDceLayoutTegra234 = {0x150100, 0x150304, 0x160000, 0x1A0000};
inline constexpr NvTegraDceLayout kDceLayoutTegra264 = {0x100100, 0x100304, 0x110000, 0x150000};
// (Checked against rows of the register tables.)
static_assert(kDceLayoutTegra234.sm(7) == 0x198000 && kDceLayoutTegra234.sm_empty_ie(3) == 0x178008 && kDceLayoutTegra234.ss_clear(3) == 0x1D0008);
static_assert(kDceLayoutTegra264.sm(7) == 0x148000 && kDceLayoutTegra264.sm_full_ie(4) == 0x130004 && kDceLayoutTegra264.ss_set(2) == 0x170004);
static_assert(kDceLayoutTegra234.ie(1) == 0x150104 && kDceLayoutTegra264.ie(7) == 0x10011C);
constexpr const NvTegraDceLayout& dce_layout(NvTegraDceSoc soc) { return soc == NvTegraDceSoc::Tegra234 ? kDceLayoutTegra234 : kDceLayoutTegra264; }

namespace dce {
inline constexpr uint32_t kCpuInterrupt = 1;   // the CPU uses HSP IE(1) (5.3)
inline constexpr uint32_t kFullInterruptShift = 8;   // IR / IE bit of mailbox i's full interrupt: i + 8

// Shared semaphore 0: the boot status (5.2).
namespace boot {
inline constexpr uint32_t kRequestInterrupt = 1u << 31, kWaitDebugger = 1u << 30, kSc7Resume = 1u << 29, kTcmCopyDone = 1u << 15,
                          kHardwareInitDone = 1u << 14, kMpuInitDone = 1u << 13, kCacheInitDone = 1u << 12, kR5InitDone = 1u << 11,
                          kDriverInitDone = 1u << 10, kMainStarted = 1u << 9, kTaskInitStarted = 1u << 8, kTaskInitDone = 1u << 7,
                          kHalted = 1u << 1, kComplete = 1u << 0;
}

// Mailboxes (5.3).
inline constexpr uint32_t kMailboxFromRm = 0, kMailboxToRm = 1, kMailboxFromNotify = 2, kMailboxToNotify = 3, kMailboxFromAdmin = 4,
                          kMailboxToAdmin = 5, kMailboxBoot = 6, kMailboxInterrupt = 7;
inline constexpr uint32_t kMailboxFull = 1u << 31;   // a word not yet taken; an IVC doorbell is this bit alone
// The mailboxes the CPU receives on, and their IE(1) bits.
inline constexpr uint32_t kReceiveMailboxes[4] = {kMailboxFromRm, kMailboxFromNotify, kMailboxFromAdmin, kMailboxInterrupt};
inline constexpr uint32_t kReceiveMask =
    (1u << (kMailboxFromRm + kFullInterruptShift)) | (1u << (kMailboxFromNotify + kFullInterruptShift)) |
    (1u << (kMailboxFromAdmin + kFullInterruptShift)) | (1u << (kMailboxInterrupt + kFullInterruptShift));

// The interrupt word (mailbox 7): bit 31 pending, 30:27 type, 23:0 status.
inline constexpr uint32_t word_type(uint32_t word) { return (word >> 27) & 0xF; }
inline constexpr uint32_t word_status(uint32_t word) { return word & 0xFFFFFF; }
inline constexpr uint32_t kTypeInterrupt = 0, kTypeBootReply = 1;
inline constexpr uint32_t kIrqReady = 1u << 23, kIrqLogOverflow = 1u << 22, kIrqLogReady = 1u << 21, kIrqCrashLog = 1u << 20, kIrqAbort = 1u << 19,
                          kIrqSc7Entered = 1u << 18;
// A boot-command reply with bit 23 set is an error; its code is in the low bits (5.4).
inline constexpr uint32_t kBootReplyError = 1u << 23;
enum BootError : uint32_t { kBadCommand = 1, kUnimplemented = 2, kIpcSetup = 3, kInvalidFrames = 4, kIpcCreate = 5, kLocked = 6 };

// Boot commands (5.4, interface version 2): bit 31 GO, 30:27 command, 25 HILO, 24 RDWR, 19:0 parameter.
enum BootCommand : uint32_t {
  kVersion = 0, kSetSid = 1, kChannelInit = 2, kSetAddr = 3, kGetFsize = 4, kSetNframes = 5, kReset = 6, kLock = 7, kSetAstLength = 8, kSetAstIova = 9,
  kSetFsize = 0xA,
};
inline constexpr uint32_t kBootGo = 1u << 31, kBootHigh = 1u << 25, kBootWrite = 1u << 24, kBootParameterMask = 0xFFFFF;
inline constexpr uint32_t boot_command(uint32_t command, uint32_t parameter, uint32_t flags = 0) {
  return kBootGo | (command & 0xF) << 27 | flags | (parameter & kBootParameterMask);
}

// Admin commands (5.7, version 4).
enum AdminCommand : uint32_t {
  kAdminVersion = 0x00, kAdminHostVersion = 0x01, kAdminGetFwVersion = 0x02, kAdminEcho = 0x03, kAdminMemMap = 0x04, kAdminMemInfo = 0x05,
  kAdminIpcInfo = 0x06, kAdminIpcCreate = 0x07, kAdminPrepareSc7 = 0x08, kAdminEnterSc7 = 0x09, kAdminSetLogging = 0x0A, kAdminGetLogInfo = 0x0B,
  kAdminLockChanges = 0x0C, kAdminRmBootstrap = 0x15, kAdminRmBootstrap2 = 0x19,
};
// IPC types (5.7).
enum IpcType : uint32_t { kIpcAdmin = 0, kIpcRm = 1, kIpcHdcp = 2, kIpcRmNotify = 3, kIpcBpmp = 4 };
// SET_LOGGING flags (5.7).
inline constexpr uint32_t kLogClear = 1, kLogSetIova = 2, kLogSetLevel = 4;
// The log buffer and level nv-oot gives SET_LOGGING (dce-os-utils.c, dce-logging.c; recorded in the status file as facts the document leaves open).
inline constexpr uint32_t kLogBufferBytes = 512u << 10, kLogLevelDefault = 0xFFFFFFFF;

// The channels (5.8), in the order of the queue buffer.
struct Channel {
  uint32_t ipc_type;
  uint32_t frames;
  uint32_t frame_bytes;
  uint32_t to_mailbox, from_mailbox;
};
inline constexpr Channel kChannels[3] = {
    {kIpcAdmin, 4, 2048, kMailboxToAdmin, kMailboxFromAdmin},
    {kIpcRm, 1, 4096, kMailboxToRm, kMailboxFromRm},
    {kIpcRmNotify, 4, 4096, kMailboxToNotify, kMailboxFromNotify},
};
inline constexpr uint32_t kAdmin = 0, kRm = 1, kNotify = 2;
// The queue buffer: every channel's receive queue then transmit queue, packed; rounded up to a power of two (5.5 step 2).
constexpr uint64_t queue_buffer_used() {
  uint64_t bytes = 0;
  for (const Channel& c : kChannels) bytes += 2 * ivc::queue_bytes(c.frame_bytes, c.frames);
  return bytes;
}
constexpr uint64_t queue_buffer_bytes() {
  uint64_t size = 1;
  while (size < queue_buffer_used()) size <<= 1;
  return size;
}
static_assert(queue_buffer_used() == 58112 && queue_buffer_bytes() == 65536);

inline constexpr uint64_t kWaitUs = 10'000'000;   // every wait of the protocol (5.5 step 1)

// RPCs (6.1): the GSP header rpc_message_header_v03_00, then the parameters.
inline constexpr uint32_t kRpcHeaderVersion = 0x03000000, kRpcSignature = 0x43505256, kRpcHeaderBytes = 32;
enum RpcFunction : uint32_t { kRpcFree = 10, kRpcDupObject = 21, kRpcRmControl = 76, kRpcRmAlloc = 103, kRpcDceRmInit = 168 };
enum RpcEvent : uint32_t { kEventPostEvent = 0x1003, kEventRgLineIntr = 0x1007, kEventDisplayModeset = 0x1011 };
inline constexpr uint32_t kRpcDceRmInitBytes = 24;   // rpc_dce_rm_init_v01_00
inline constexpr uint32_t kRpcAllocHeaderBytes = 32, kRpcControlHeaderBytes = 24, kRpcFreeBytes = 16;
inline constexpr uint32_t kMaxRpcBytes = 4096 - ivc::kMessageHeaderBytes;   // one frame of the RM channel

// The controls the CPU itself sends (6.2).
inline constexpr uint32_t kCtrlGetBuildVersionV2 = 0x0000013E;          // NV0000_CTRL_CMD_SYSTEM_GET_BUILD_VERSION_V2
inline constexpr uint32_t kCtrlLowPowerModeEnter = 0x20800AE9;          // NV2080_CTRL_INTERNAL_GPU_CLIENT_LOW_POWER_MODE_ENTER
inline constexpr uint32_t kBuildVersionBytes = 4 * 256 + 8;             // four 256-byte strings, two u32 change list numbers
inline constexpr uint32_t kLowPowerModeBytes = 8;                       // NvBool bInPMTransition; u32 newPMLevel
inline constexpr uint32_t kPowerLevelSuspend = 3, kPowerLevelHibernate = 7;
}  // namespace dce

// The events of the notify channel (6.3), for whoever drives the display above the RM (NVKMS's place).
struct NvTegraDcePostEvent {
  uint32_t client = 0, event = 0, notify_index = 0, data = 0;
  uint16_t info16 = 0;
  uint32_t status = 0;
  bool notify_list = false;
};
class INvTegraDceEvents {
 public:
  // `data` is the event's data (eventDataSize bytes), valid during the call.
  virtual void post_event(const NvTegraDcePostEvent& event, ConstByteView data) = 0;
  virtual void rg_line_interrupt(uint32_t head, uint32_t rg_interrupt) = 0;
  // The memory bandwidth the coming mode needs (8.4).
  virtual void display_modeset(bool start, uint32_t iso_kbps, uint32_t floor_kbps) = 0;

 protected:
  constexpr INvTegraDceEvents() = default;
  ~INvTegraDceEvents() = default;
};

// The clock limits DCE_RM_INIT carries (6.2 step 1): `nvidia,max-disp-clk-rate-khz` (DISPPLL, SPPLL0 CLKOUTA) and `nvidia,max-hub-clk-rate-khz`.
struct NvTegraDceClockLimits {
  uint32_t disppll_khz = 0, sppll0_clkouta_khz = 0, hub_sppll0_clkoutb_khz = 0;
};

class NvTegraDce {
 public:
  enum class Error : uint8_t {
    None,
    BadConfig,      // no registers, aperture too small, no allocator or time source
    NoMemory,       // the queue or log buffer, or its IOMMU mapping
    BootTimeout,    // the firmware never reported boot complete / READY
    Aborted,        // the firmware reported an abort or a crash (interrupt word bits 19, 20)
    MailboxBusy,    // a "to" mailbox was never released
    BootCommand,    // a boot command was refused (boot_error() has the code)
    Timeout,        // a channel handshake or a reply did not come
    Channel,        // an IVC channel is corrupt or was reset by the firmware
    Admin,          // an admin command returned an error (admin_error() has it)
    Rpc,            // the RPC header's rpc_result was not 0 (rpc_result() has it)
    BadReply,       // a reply too short or of the wrong function
    TooLarge,       // parameters that do not fit one RM frame
    NotRunning,     // start() has not succeeded, or the DCE is stopped
  };

  struct Config {
    driver::IRegisterSpace* registers = nullptr;   // the DCE aperture (`reg` of the dce node)
    NvTegraDceSoc soc = NvTegraDceSoc::Tegra234;
    driver::ITimeSource* time = nullptr;
    allocators::IAllocator* allocator = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // optional: without a line the DCE is polled
    bool has_line = false;
    uint32_t line = 0;
    bool level = true, active_high = true;
    uint32_t stream_id = 0;                // the DCE's stream id (SET_SID, SET_LOGGING)
    INvTegraGpuIommu* iommu = nullptr;     // optional: the DCE's IOMMU domain; buffers are mapped at their bus address (IOVA = bus address)
    INvTegraDceEvents* events = nullptr;   // optional
  };

  NvTegraDce() = default;
  ~NvTegraDce() { stop(); }
  NvTegraDce(const NvTegraDce&) = delete;
  NvTegraDce& operator=(const NvTegraDce&) = delete;

  // The bootstrap of 5.5. On failure nothing is left: buffers freed and unmapped, the HSP interrupts disabled, the line detached.
  [[nodiscard]] Error start(const Config& config);
  // Disables the HSP interrupts, stops the event work, frees the buffers. The firmware keeps running (it is not the CPU's to stop).
  void stop();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }   // (read by the deferred work: start() and release() store it)
  // Without an interrupt line (or a thread): services the mailboxes and delivers events. Safe to call at any time.
  void poll();

  // RPCs (6.1, 6.2). `params` is updated in place with the reply's parameters. `*status` is the RM status inside the reply (alloc, control, free).
  [[nodiscard]] Error rm_init(bool init, bool from_resume, const NvTegraDceClockLimits& limits, uint32_t* internal_client);
  [[nodiscard]] Error rm_alloc(uint32_t client, uint32_t parent, uint32_t object, uint32_t class_id, ByteView params, uint32_t* status);
  [[nodiscard]] Error rm_control(uint32_t client, uint32_t object, uint32_t command, ByteView params, uint32_t* status);
  [[nodiscard]] Error rm_free(uint32_t client, uint32_t parent, uint32_t object, uint32_t* status);

  uint32_t boot_interface_version() const { return boot_version_; }
  uint32_t admin_interface_version() const { return admin_version_; }
  uint32_t firmware_frame_bytes() const { return firmware_frame_bytes_; }
  uint32_t boot_error() const { return boot_error_; }
  uint32_t admin_error() const { return admin_error_; }
  uint32_t rpc_result() const { return rpc_result_; }
  // The step that failed last (for the instance's status), or null.
  const char* failed_step() const { return failed_step_; }
  // Counters of what was dropped or noticed: events of unknown function, replies that did not match, log overflows, crash logs.
  uint32_t unknown_events() const { return __atomic_load_n(&unknown_events_, __ATOMIC_RELAXED); }
  uint32_t stray_replies() const { return __atomic_load_n(&stray_replies_, __ATOMIC_RELAXED); }
  uint32_t log_overflows() const { return __atomic_load_n(&log_overflows_, __ATOMIC_RELAXED); }
  bool sc7_entered() const { return __atomic_load_n(&sc7_entered_, __ATOMIC_ACQUIRE); }
  bool aborted() const { return __atomic_load_n(&aborted_, __ATOMIC_ACQUIRE); }
  uint64_t queue_iova() const { return queue_.bus(); }

 private:
  static bool interrupt_routine(void* context);
  static void deferred(void* context);

  Error fail(const char* step, Error error);
  void release();
  // Reads every full "from" mailbox the CPU listens on, releases it and records the word; re-arms the HSP interrupt. Under mailbox_lock_.
  void service();
  void record(uint32_t mailbox, uint32_t word);
  // The next interrupt word of `type` (FIFO), waiting up to 10 s. Interrupt words of the other type are handled on the way.
  Error wait_word(uint32_t type, uint32_t* word);
  Error send_mailbox(uint32_t mailbox, uint32_t value);
  Error boot_command(uint32_t command, uint32_t parameter, uint32_t flags, uint32_t* reply);
  Error boot_address(uint32_t command, uint64_t address, uint32_t flags);
  Error establish(uint32_t channel);
  // One admin command and its reply (5.7): `args` follow the command word at offset 8; the reply's results follow its error word at offset 8.
  Error admin(uint32_t command, ConstByteView args, ByteView results);
  // One RPC on the RM channel: `payload` in place, replaced by the reply's payload; `*reply_bytes` its size.
  Error rpc(uint32_t function, ByteView payload, uint32_t request_bytes, uint32_t* reply_bytes);
  // The doorbell count of a channel's "from" mailbox, taken.
  bool take_doorbell(uint32_t channel);
  void deliver_events();
  bool map(const driver::DmaBuffer& buffer);
  void unmap(const driver::DmaBuffer& buffer);

  Config config_{};
  NvTegraDceLayout layout_{};
  driver::DmaBuffer queue_, log_;
  bool queue_mapped_ = false, log_mapped_ = false;
  NvTegraIvc channels_[3];
  bool attached_ = false;
  driver::DeferredWork work_;
  bool running_ = false;   // only through running() and set_running()
  void set_running(bool value) { __atomic_store_n(&running_, value, __ATOMIC_RELEASE); }

  kernel::Mutex rpc_lock_;       // one RPC (or admin command) at a time
  kernel::Mutex mailbox_lock_;   // the HSP registers and what service() records
  kernel::Mutex notify_lock_;    // the notify channel's reader
  // Recorded by service() (under mailbox_lock_).
  static constexpr uint32_t kWordQueue = 16;
  uint32_t words_[kWordQueue] = {};
  uint32_t word_head_ = 0, word_count_ = 0;
  uint32_t doorbells_[3] = {};   // per channel: "from" mailbox words not yet taken
  bool ready_ = false;

  uint32_t boot_version_ = 0, admin_version_ = 0, firmware_frame_bytes_ = 0, boot_error_ = 0, admin_error_ = 0, rpc_result_ = 0;
  uint32_t sequence_ = 0;
  const char* failed_step_ = nullptr;
  uint32_t unknown_events_ = 0, stray_replies_ = 0, log_overflows_ = 0;
  bool sc7_entered_ = false, aborted_ = false;
  uint8_t rpc_buffer_[dce::kMaxRpcBytes] = {};       // the RM channel's message (under rpc_lock_)
  uint8_t payload_buffer_[dce::kMaxRpcBytes] = {};   // the parameters of an alloc or control call (under rpc_lock_)
  uint8_t admin_buffer_[2048] = {};                  // the admin channel's message (under rpc_lock_)
  uint8_t event_buffer_[dce::kMaxRpcBytes] = {};     // the notify channel's message (under notify_lock_)
};

const char* dce_error_name(NvTegraDce::Error error);

}  // namespace hardware::nv_tegra
