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

// The MES of GC 11 and later (docs/Hardware/AMD/AmdgpuCore.md 10.9, with the submission protocol of Navi3x.md 10.2 and Navi4x.md 10.4,
// the frame layouts of AmdgpuCore.Mes.md): the frame encoder over the generated per-API layouts, the feature gates on the scheduler
// version word, the command time-outs, the SET_HW_RESOURCES / SET_HW_RESOURCES_1 contents, the cooperative-mode master XCC, the pipe a
// command goes to, and AmdCoreMes, which sends commands on one MES pipe's ring: each command frame carries a completion slot (value 1),
// and is followed by a QUERY_SCHEDULER_STATUS frame whose completion is the ring fence, so that the fence is written even when the command
// fails. The MES pipes' own start-up (CP_MES_CNTL, the MQDs, the HQD registers) is the family document's (Navi3x.md 7.5, Navi4x.md 7.4).
//
// Locking: one mutex per pipe covers the fence sequence, the ring reservation and the commit (try_lock when the caller cannot sleep); the
// wait for the fence runs outside it. Each command takes its own write-back slot for the completion value; a command that timed out keeps
// its slot (the MES may still write it).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMesTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// --- generations and gates (10.9) --------------------------------------------------------------------------------------------------------
enum class MesGeneration : uint8_t { kMes11, kMes12, kMes12_1 };
// GC 11.x: MES 11 (API v11); GC 12.0.x: MES 12; GC 12.1.x: MES 12 with the GC 12.1 rules (both API v12). Absent before GC 11 and after 12.
[[nodiscard]] Optional<MesGeneration> mes_generation(IpVersion gc);
const mes::MesLayout& mes_layout(MesGeneration generation);

struct MesFeatures {
  bool map_legacy_queues = false;          // kernel queues mapped by ADD_QUEUE (map_legacy_kq)
  bool set_hw_resources_1 = false;         // the scheduler pipe receives SET_HW_RESOURCES_1
  bool remove_queue_after_reset = false;   // REMOVE_QUEUE.remove_queue_after_reset
  bool suspend_resume_all = false;         // SUSPEND / RESUME of all gangs
  bool change_config = false;              // MISC CHANGE_CONFIG
  bool notify_work_on_unmapped = false;    // MISC NOTIFY_WORK_ON_UNMAPPED_QUEUE
  bool queue_reset = false;                // per-queue reset by the MES (RESET)
  bool suspend_sdma_with_all = false;      // SUSPEND.suspend_all_sdma_gangs (GC 12.1)
  bool wptr_mc_address = false;            // ADD_QUEUE.wptr_addr is the MC (GART) address (API version >= 2)
  bool debugger_trap_flag = false;         // SET_SHADER_DEBUGGER carries trap_en (API version >= 14)
  bool invalidate_tlbs = false;            // the INV_TLBS command exists (API v12)
};
// The gates of 10.9 on the scheduler version word (8: bits 11:0 firmware, 23:12 API). GC 12.1 follows the MES 12 rules except where
// the document names GC 12.1.
MesFeatures mes_features(MesGeneration generation, uint32_t scheduler_version_word);

// 10.9: 2.1 s per command; on a VF 9 s (15 VFs * 600 ms); 100 times longer under emulation.
uint64_t mes_command_timeout_us(bool sriov, bool emulation);

// Which pipe a command goes to (Navi4x.md 10.4): with the unified MES, MISC (except SET_SHADER_DEBUGGER), INV_TLBS and the mapping of the
// MES's own queues go to the KIQ pipe, everything else to the scheduler pipe; without it everything goes to the scheduler pipe.
enum class MesCommand : uint8_t {
  kSetHwResources, kSetHwResources1, kQueryStatus, kAddQueue, kRemoveQueue, kReset, kSuspend, kResume, kMisc, kSetShaderDebugger,
  kUpdateRootPageTable, kInvalidateTlbs, kMapMesQueue,
};
MesPipe mes_pipe_for(MesCommand command, bool unified);

// --- SET_HW_RESOURCES and its helpers ---------------------------------------------------------------------------------------------------
// HQDs the MES may use on a pipe: every queue except the first ceil(kernel_rings / pipes), which the kernel keeps (Navi3x.md 10.2). Absent
// for zero pipes or more than 32 queues per pipe.
[[nodiscard]] Optional<uint32_t> mes_hqd_mask(uint32_t queues_per_pipe, uint32_t kernel_rings, uint32_t pipes);
inline constexpr uint32_t kMesSdmaHqdMask = 0xFC;   // SDMA queues 2 to 7 (0 and 1 are the kernel's)
// The aggregated doorbell of a priority level (0 low .. 4 real-time): the MES doorbell page's first slot + 2 * level.
constexpr uint32_t mes_aggregated_doorbell(uint32_t page_first_slot, uint32_t level) { return page_first_slot + 2 * level; }
// oversubscription_timer: MES 11 writes 50 only on a VF; MES 12 writes 50 from scheduler version 0x8B (0 before).
uint32_t mes_oversubscription_timer(MesGeneration generation, bool sriov, uint32_t scheduler_version);

struct MesHwResources {
  uint32_t vmid_mask_mmhub = 0, vmid_mask_gfxhub = 0;
  uint32_t gds_size = 0;
  uint32_t paging_vmid = 0;
  uint32_t compute_hqd_mask[8] = {};
  uint32_t gfx_hqd_mask[2] = {};
  uint32_t sdma_hqd_mask[2] = {};
  uint32_t aggregated_doorbells[5] = {};
  uint64_t scheduler_context_address = 0;      // zeroed 4 KiB page
  uint64_t query_status_fence_address = 0;     // 4 KiB page
  uint32_t gc_base[8] = {}, mmhub_base[8] = {}, osssys_base[8] = {};
  bool disable_reset = true;
  bool use_different_vmid_compute = true;
  bool disable_mes_log = true;
  bool enable_level_process_quantum_check = true;
  bool enable_reg_active_poll = true;
  bool use_rs64mem_for_proc_gang_ctx = false;
  bool event_logging = false;                  // enable_mes_event_int_logging with event_log_address
  uint64_t event_log_address = 0;
  bool limit_single_process = false;
  uint32_t unmapped_doorbell_handling = 0;     // API v12 only (Navi4x.md 7.4: 2); must be 0 on v11
  uint32_t oversubscription_timer = 0;
};

// SET_HW_RESOURCES_1 per the table of 10.9.
struct MesHwResources1 {
  uint64_t resource_page = 0;       // GPU address of the pipe's 4 KiB resource page
  bool sriov_mes_info = false;      // MES 11 on a VF whose host offers "MES info" (host feature bit 8): the 128-page info area follows
  bool kiq_pipe = false;            // sent on the KIQ pipe (MES 12 unified, GC 12.1)
  uint32_t kiq_firmware_version = 0;
  bool cooperative = false;         // GC 12.1 cooperative mode
  uint64_t coop_shared_address = 0; // the master XCC's shared command buffer
};
inline constexpr uint32_t kMesInfoPages = 128;
inline constexpr uint32_t kMesInfoBytes = kMesInfoPages * 4096;
// Whether SET_HW_RESOURCES_1 is sent on `pipe` (10.9 "When sent"). `unified`: the unified MES (MES 12).
bool mes_sends_hw_resources_1(MesGeneration generation, MesPipe pipe, uint32_t scheduler_version, bool unified);

// Cooperative mode (GC 12.1 with more than one XCC in SPX, DPX or QPX) and the master XCC of a partition.
enum class XccPartition : uint8_t { kSpx, kDpx, kTpx, kQpx, kCpx };
bool mes_cooperative_mode(MesGeneration generation, uint32_t num_xcc, XccPartition mode);
[[nodiscard]] Optional<uint32_t> mes_master_xcc(XccPartition mode, uint32_t xcc, uint32_t num_xcc);

// Per-queue and per-process memory (10.9).
inline constexpr uint32_t kMesContextBytes = 4096;          // gang context, process context
inline constexpr uint32_t kMesMaxProcessIndices = 128;      // firmware that keeps contexts itself
inline constexpr uint32_t kMesMaxGangIndices = 512;
// (mqd_size + 32) rounded up to a page; absent on overflow.
[[nodiscard]] Optional<uint32_t> mes_mqd_buffer_bytes(uint32_t mqd_size);

// 10.11 user-queue priority (flags bits 1:0: normal-low, low, normal-high, high) as a MES level (normal, low, medium, high).
uint32_t mes_priority_of_user_queue(const mes::MesLayout& layout, uint32_t flags);

// --- frames --------------------------------------------------------------------------------------------------------------------------------
// One 64-dword frame. Failures are sticky: a field the API does not have, a value wider than its field, or an array index beyond the
// field's count marks the frame bad, and a bad frame is never sent.
class AmdCoreMesFrame {
 public:
  static constexpr uint32_t kWords = 64;
  explicit AmdCoreMesFrame(const mes::MesLayout& layout) : layout_(layout) {}

  // Zeroes the frame and writes the header: type = scheduler, opcode, size 64. An opcode the API does not have marks the frame bad.
  void begin(uint32_t opcode);
  void put(const mes::MesField& field, uint64_t value, uint32_t index = 0);
  void put_flag(const mes::MesField& field, bool value) { put(field, value ? 1u : 0u); }
  // A field the API may lack: written when present, otherwise the value must be 0 (else the frame is bad).
  void put_optional(const mes::MesField& field, uint64_t value);
  uint64_t get(const mes::MesField& field, uint32_t index = 0) const;
  void refuse() { ok_ = false; }

  bool ok() const { return ok_; }
  uint32_t opcode() const { return (words_[0] >> 4) & 0xFF; }
  ArrayView<const uint32_t> words() const { return ArrayView<const uint32_t>(words_, kWords); }
  const mes::MesLayout& layout() const { return layout_; }

 private:
  const mes::MesLayout& layout_;
  uint32_t words_[kWords] = {};
  bool ok_ = false;
};
// The header word of a frame.
constexpr uint32_t mes_header(uint32_t type, uint32_t opcode) { return (type & 0xF) | (opcode & 0xFF) << 4 | 64u << 12; }

// Navi4x.md 10.4: a failed command leaves the low 32 bits of its completion slot 0 and the high 32 bits: bits 7:0 message error, 15:8
// opcode, 23:16 MISC sub-opcode, 30:24 category (1 API error, 2 scheduling error, 3 unknown), bit 31 set.
struct MesError {
  bool reported = false;
  uint8_t detail = 0, opcode = 0, misc_opcode = 0, category = 0;
};
MesError decode_mes_error(uint32_t high_word);

// --- commands ------------------------------------------------------------------------------------------------------------------------------
enum class MesStatus : uint8_t { kOk, kFailed, kTimeout, kBusy, kNoRoom, kNoWriteback, kBadRequest, kUnsupported, kNotReady };
enum class MesQueueType : uint8_t { kGfx, kCompute, kSdma };
enum class MesHub : uint8_t { kGfx, kMm };

struct MesUserQueue {
  uint32_t pasid = 0;
  uint64_t page_table_base = 0;         // page-directory value of the process
  uint64_t va_end_pages = 0;            // highest page frame - 1
  uint64_t process_context_address = 0; // zeroed 4 KiB pages
  uint64_t gang_context_address = 0;
  uint32_t gang_priority = 1;           // a MesLayout priority value (gang_global_priority_level)
  uint32_t doorbell_offset = 0;
  uint64_t mqd_address = 0;
  uint64_t wptr_mc_address = 0;         // the write-pointer shadow's GART address (API >= 2)
  uint64_t wptr_va = 0;                 // and its process virtual address (API < 2)
  MesQueueType type = MesQueueType::kCompute;
  uint32_t vm_context_cntl = 0;
  uint32_t ring_size_dwords = 0;        // in gds_size
  uint32_t gws_base = 0, gws_size = 0;
  uint64_t trap_handler_address = 0, tma_address = 0;
  bool trap_enable = false, skip_process_ctx_clear = false, kfd_process = false, aql_queue = false, exclusively_scheduled = false;
  bool tmz = false;
  bool context_indices = false;         // the firmware keeps the contexts: process/gang array indices instead
  uint32_t process_index = 0, gang_index = 0;
};
inline constexpr uint64_t kMesProcessQuantum = 100000;
inline constexpr uint64_t kMesGangQuantum = 10000;

struct MesLegacyQueue {
  uint32_t pipe = 0, queue = 0;
  uint32_t doorbell_offset = 0;
  uint64_t mqd_address = 0;
  uint64_t wptr_address = 0;
  MesQueueType type = MesQueueType::kCompute;
  bool scheduler_queue = false;         // the MES scheduler queue itself (queue type 3, mapped on the KIQ pipe)
};

struct MesLegacyGfxReset {
  uint32_t pipe = 0, queue = 0, vmid = 0;
  uint64_t mqd_address = 0;
  uint32_t doorbell_offset = 0;
  uint64_t wptr_address = 0;
};

struct MesShaderDebugger {
  uint64_t process_context_address = 0;
  bool single_memop = false, single_alu_op = false, process_ctx_flush = false;
  uint32_t spi_gdbg_per_vmid_cntl = 0;
  uint32_t tcp_watch_cntl[4] = {};
  bool trap_enable = false;
};

class AmdCoreMes {
 public:
  struct Config {
    MesGeneration generation = MesGeneration::kMes11;
    uint32_t version_word = 0;   // this pipe's version word (CP_MES_GP3_LO)
    bool sriov = false;
    bool emulation = false;
  };
  static constexpr uint32_t kFirstPollUs = 5000;
  static constexpr uint32_t kFastPollStepUs = 10;
  static constexpr uint32_t kSlowPollStepUs = 1000;
  static constexpr uint32_t kHungQueueWords = 8;   // RESET hang detection: 4 doorbell offsets, 4 queue words

  // `ring` is the pipe's ring (type kMes, initialized), `fences` the fence sequence on its fence slot.
  AmdCoreMes(AmdCoreRing& ring, AmdCoreFences& fences, const Config& config);
  AmdCoreMes(const AmdCoreMes&) = delete;
  AmdCoreMes& operator=(const AmdCoreMes&) = delete;

  const mes::MesLayout& layout() const { return layout_; }
  const MesFeatures& features() const { return features_; }
  MesGeneration generation() const { return config_.generation; }
  // After the pipe was (re)started and its version read again.
  void set_version_word(uint32_t word);
  // The error the last failed command reported (API v12), or none.
  MesError last_error() const { return decode_mes_error(__atomic_load_n(&last_error_word_, __ATOMIC_RELAXED)); }

  // Sends a built frame whose api_status is at `status_addr` / `status_value`; `completion` gets the 64-bit completion slot value.
  [[nodiscard]] MesStatus submit(AmdCoreMesFrame& frame, const mes::MesField& status_addr, const mes::MesField& status_value,
                                 bool can_sleep = true, uint64_t* completion = nullptr);

  [[nodiscard]] MesStatus set_hw_resources(const MesHwResources& resources);
  [[nodiscard]] MesStatus set_hw_resources_1(const MesHwResources1& resources);
  // QUERY_SCHEDULER_STATUS GET_CTX_ARRAY_SIZE: the firmware's process and gang context array sizes.
  [[nodiscard]] MesStatus query_context_array_sizes(uint32_t* processes, uint32_t* gangs);
  // QUERY_SCHEDULER_STATUS CHECK_HEALTHY: the word the firmware writes.
  [[nodiscard]] MesStatus query_healthy(uint32_t* healthy);
  // QUERY_SCHEDULER_STATUS as a liveness test (Navi4x.md 7.4 step 5).
  [[nodiscard]] MesStatus query_status();

  [[nodiscard]] MesStatus add_queue(const MesUserQueue& queue);
  [[nodiscard]] MesStatus map_legacy_queue(const MesLegacyQueue& queue);
  [[nodiscard]] MesStatus remove_queue(uint32_t doorbell_offset, uint64_t gang_context_address, MesQueueType type, bool after_reset,
                                       bool context_indices = false, uint32_t gang_index = 0);
  [[nodiscard]] MesStatus unmap_legacy_queue(uint32_t pipe, uint32_t queue, uint32_t doorbell_offset, MesQueueType type, bool after_reset);
  [[nodiscard]] MesStatus preempt_legacy_gfx_queue(uint32_t pipe, uint32_t queue, uint32_t doorbell_offset, uint64_t trailing_fence_address,
                                                   uint32_t trailing_fence_value);
  [[nodiscard]] MesStatus reset_queue(MesQueueType type, uint32_t doorbell_offset);
  [[nodiscard]] MesStatus reset_legacy_gfx_queue(const MesLegacyGfxReset& queue);
  // RESET with hang detection: `hung` receives the 8 words the firmware wrote (doorbell offsets 0..3, queue information 4..7).
  [[nodiscard]] MesStatus detect_hung_queues(MesQueueType type, bool then_reset, uint32_t (&hung)[kHungQueueWords]);
  [[nodiscard]] MesStatus suspend_all(uint64_t fence_address, uint32_t fence_value, bool include_sdma = false);
  [[nodiscard]] MesStatus suspend_gang(uint64_t gang_context_address, uint32_t doorbell_offset, uint64_t fence_address, uint32_t fence_value);
  [[nodiscard]] MesStatus resume_all();
  [[nodiscard]] MesStatus resume_gang(uint64_t gang_context_address, uint32_t doorbell_offset);

  [[nodiscard]] MesStatus write_register(uint32_t reg, uint32_t value, bool can_sleep = true);
  [[nodiscard]] MesStatus read_register(uint32_t reg, uint32_t* value, bool can_sleep = true);
  // WAIT_REG_MEM: wait until (reg & mask) == (reference & mask).
  [[nodiscard]] MesStatus wait_register(uint32_t reg, uint32_t reference, uint32_t mask, bool can_sleep = true);
  // Write `reference` to `write_reg`, then wait until (wait_reg & mask) == (reference & mask).
  [[nodiscard]] MesStatus write_then_wait(uint32_t write_reg, uint32_t wait_reg, uint32_t reference, uint32_t mask, bool can_sleep = true);
  // 9.7 with the MES running: REQ written and the ACK bit awaited by the firmware (the semaphore stays with the hub code).
  [[nodiscard]] MesStatus flush_vmid(const RingVmFlush& flush, bool can_sleep = true);
  [[nodiscard]] MesStatus change_config_limit_single_process(bool limit);
  [[nodiscard]] MesStatus notify_work_on_unmapped_queue();
  [[nodiscard]] MesStatus set_shader_debugger(const MesShaderDebugger& debugger);
  [[nodiscard]] MesStatus update_root_page_table(uint64_t page_table_base, uint64_t process_context_address);
  // 9.7 flush by PASID through the MES (INV_TLBS: inv_sel 0, the PASID in inv_sel_id). API v11 has no such command.
  [[nodiscard]] MesStatus invalidate_tlbs(uint32_t pasid, uint32_t flush_type, MesHub hub, bool can_sleep = true);

 private:
  uint32_t queue_type(MesQueueType type) const;
  MesStatus misc_reg(uint32_t op, uint32_t reference, uint32_t mask, uint32_t reg1, uint32_t reg2, bool can_sleep);
  MesStatus query(uint32_t subopcode, uint32_t* out1, uint32_t* out2);
  MesStatus wait(uint64_t sequence, bool can_sleep);

  AmdCoreRing& ring_;
  AmdCoreFences& fences_;
  Config config_;
  const mes::MesLayout& layout_;
  MesFeatures features_;
  uint32_t last_error_word_ = 0;   // the high word of the last failed completion (atomic)
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_core
