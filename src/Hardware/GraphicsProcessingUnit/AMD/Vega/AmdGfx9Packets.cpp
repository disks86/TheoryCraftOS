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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Packets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Structures.hpp"

namespace hardware::amd_gfx9 {

namespace {

namespace core = amd_core;
namespace g9 = core::packet::pm4_gfx9;
namespace g10 = core::packet::pm4_gfx10;
using core::AmdCorePm4Writer;

constexpr bool same(const char* a, const char* b) {
  while (*a && *a == *b) ++a, ++b;
  return *a == *b;
}
constexpr int gfx9_opcode(const char* name) {
  for (const core::packet::Pm4Opcode& entry : g9::kOpcodes) {
    if (same(entry.name, name)) return entry.opcode;
  }
  return -1;
}
// The opcodes of AmdGfx9Packets.hpp against AmdgpuCore's GFX9 opcode table (AmdgpuCore.Packets.md).
static_assert(gfx9_opcode("INDIRECT_BUFFER_CONST") == packets::kIndirectBufferConst);
static_assert(gfx9_opcode("INDIRECT_BUFFER") == packets::kIndirectBuffer);
static_assert(gfx9_opcode("WRITE_DATA") == packets::kWriteData);
static_assert(gfx9_opcode("EVENT_WRITE") == packets::kEventWrite);
static_assert(gfx9_opcode("RELEASE_MEM") == packets::kReleaseMem);
static_assert(gfx9_opcode("ACQUIRE_MEM") == packets::kAcquireMem);
static_assert(gfx9_opcode("SET_CONFIG_REG") == packets::kSetConfigReg);
static_assert(gfx9_opcode("CONTEXT_CONTROL") == packets::kContextControl);
static_assert(gfx9_opcode("NOP") == packets::kNop);
static_assert(gfx9_opcode("RUN_CLEANER_SHADER") == packets::kRunCleanerShader);
static_assert(gfx9_opcode("RUN_CLEANER_SHADER_9_0") == packets::kRunCleanerShader90);
static_assert(g10::set_config_reg::kStart == 0x2000);

// 10.7 RELEASE_MEM dword 1 cache actions (AmdCorePacketTables.hpp, GFX9 layout).
constexpr uint32_t kTcWb = g9::release_mem::kEopTcWbActionEn.place(1), kTcNc = g9::release_mem::kEopTcNcActionEn.place(1),
                   kTcl1 = g9::release_mem::kEopTcl1ActionEn.place(1), kTc = g9::release_mem::kEopTcActionEn.place(1),
                   kTcMd = g9::release_mem::kEopTcMdActionEn.place(1), kExec = g9::release_mem::kEopExec.place(1);
constexpr uint32_t kDataSel32 = 1, kDataSel64 = 2, kIntSelConfirmed = 2;
// 10.7 memory sync CP_COHER_CNTL.
constexpr uint32_t kCoherCntl = 1u << g9::acquire_mem::kCpCoherCntlShIcacheActionEnaShift |
                                1u << g9::acquire_mem::kCpCoherCntlShKcacheActionEnaShift |
                                1u << g9::acquire_mem::kCpCoherCntlTcActionEnaShift |
                                1u << g9::acquire_mem::kCpCoherCntlTcl1ActionEnaShift |
                                1u << g9::acquire_mem::kCpCoherCntlTcWbActionEnaShift;
static_assert(kCoherCntl == 0x28C40000u, "SH_ICACHE 29, SH_KCACHE 27, TC 23, TCL1 22, TC_WB 18");
// WRITE_DATA control fields.
constexpr uint32_t kWrConfirm = g10::write_data::kWrConfirm.place(1);
constexpr uint32_t write_data_control(uint32_t engine, uint32_t dst, bool confirm) {
  return dst << g10::write_data::kWriteDataDstSelShift | (confirm ? kWrConfirm : 0u) | engine << g10::write_data::kWriteDataEngineSelShift;
}
static_assert(write_data_control(packets::kEngineCe, packets::kDstSelCeDeMemory, true) == 0x80100800u);
// KIQ fence interrupt (10.7): 0x20000000 to CPC_INT_STATUS (GENERIC2_INT_STATUS, source 178).
static_assert(reg::gc::kCpcIntStatus_Generic2IntStatus.place(1) == 0x20000000u);

constexpr uint32_t field_max(driver::RegisterField field) { return field.mask() >> field.shift; }
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// A composite emitter checks its whole size first, so a writer without room fails before any of it is written.
bool room_for(AmdCorePm4Writer& w, uint32_t words) {
  if (!w.ok() || w.room() < words) [[unlikely]] {
    w.refuse();
    return false;
  }
  return true;
}

bool refuse(AmdCorePm4Writer& w) {
  w.refuse();
  return false;
}

void header(AmdCorePm4Writer& w, uint8_t opcode, uint32_t count) { w.word(core::pm4::type3_header(opcode, count)); }

void event_write(AmdCorePm4Writer& w, uint32_t event, uint32_t index) {
  header(w, packets::kEventWrite, 0);
  w.word(g10::event_write::kEventType.place(event) | g10::event_write::kEventIndex.place(index));
}

}  // namespace

bool AmdGfx9Packets::chip_has_graphics() const { return chip_info(gc_.chip()).graphics; }

bool AmdGfx9Packets::write_wait_supported() const {
  return gfx() ? me_write_wait_supported(gc_.chip(), cp_) : mec_write_wait_supported(gc_.chip(), cp_);
}

bool AmdGfx9Packets::fence(AmdCorePm4Writer& w, const FenceRequest& f) const {
  const uint64_t align = f.wide ? 7 : 3;
  if ((f.address & align) != 0 || (!f.wide && f.sequence > 0xFFFFFFFFull)) [[unlikely]] return refuse(w);
  if (!room_for(w, packets::kFenceWords)) [[unlikely]] return false;
  const uint32_t actions = f.writeback_only ? (kTcNc | kTcWb) : (kTcl1 | kTc | kTcMd | kTcWb);
  header(w, packets::kReleaseMem, 6);
  w.word(packets::kEventCacheFlushAndInvTs << g10::release_mem::kEventTypeShift |
         packets::kEventIndexEop << g10::release_mem::kEventIndexShift | actions | (f.exec ? kExec : 0u));
  w.word((f.wide ? kDataSel64 : kDataSel32) << g10::release_mem::kDataSelShift |
         (f.interrupt ? kIntSelConfirmed : 0u) << g10::release_mem::kIntSelShift);
  w.word(lo32(f.address));
  w.word(hi32(f.address));
  w.word(lo32(f.sequence));
  w.word(hi32(f.sequence));
  w.word(0);
  return w.ok();
}

bool AmdGfx9Packets::memory_sync(AmdCorePm4Writer& w) const {
  if (kind_ == RingKind::kKiq) [[unlikely]] return refuse(w);
  if (!room_for(w, packets::kMemSyncWords)) [[unlikely]] return false;
  header(w, packets::kAcquireMem, 5);
  w.word(kCoherCntl);
  w.word(packets::kAcquireSize);
  w.word(packets::kAcquireSizeHi);
  w.word(0);
  w.word(0);
  w.word(packets::kAcquirePollInterval);
  return w.ok();
}

bool AmdGfx9Packets::pipeline_sync(AmdCorePm4Writer& w, uint64_t fence_address, uint32_t sequence) const {
  if (kind_ == RingKind::kKiq || (fence_address & 3) != 0) [[unlikely]] return refuse(w);
  if (!room_for(w, gfx() ? packets::kGfxPipelineSyncWords : packets::kComputePipelineSyncWords)) [[unlikely]] return false;
  if (gfx()) {
    event_write(w, packets::kEventVsPartialFlush, packets::kEventIndexPartialFlush);
    event_write(w, packets::kEventPsPartialFlush, packets::kEventIndexPartialFlush);
  }
  event_write(w, packets::kEventCsPartialFlush, packets::kEventIndexPartialFlush);
  w.wait_memory(fence_address, sequence, 0xFFFFFFFFu, core::WaitFunction::kEqual, packets::kPipelineSyncInterval,
                gfx() ? core::CpEngine::kPfp : core::CpEngine::kMe);
  return w.ok();
}

bool AmdGfx9Packets::write_register(AmdCorePm4Writer& w, uint32_t reg, uint32_t value) const {
  switch (kind_) {
    case RingKind::kGfx: w.write_register(reg, value, core::CpEngine::kPfp, true, false); break;
    case RingKind::kKiq: w.write_register(reg, value, core::CpEngine::kMe, false, true); break;
    case RingKind::kCompute: w.write_register(reg, value, core::CpEngine::kMe, true, false); break;
  }
  return w.ok();
}

bool AmdGfx9Packets::wait_register(AmdCorePm4Writer& w, uint32_t reg, uint32_t reference, uint32_t mask) const {
  w.wait_register(reg, reference, mask, core::WaitFunction::kEqual, packets::kRegisterWaitInterval, core::CpEngine::kMe);
  return w.ok();
}

bool AmdGfx9Packets::write_then_wait(AmdCorePm4Writer& w, uint32_t write_reg, uint32_t wait_reg, uint32_t value, uint32_t mask) const {
  if (write_wait_supported()) {
    w.write_then_wait(write_reg, wait_reg, value, mask, packets::kRegisterWaitInterval, gfx() ? core::CpEngine::kPfp : core::CpEngine::kMe);
    return w.ok();
  }
  if (!room_for(w, 12)) [[unlikely]] return false;
  return write_register(w, write_reg, value) && wait_register(w, wait_reg, mask, mask);
}

bool AmdGfx9Packets::read_register(AmdCorePm4Writer& w, uint32_t reg, uint64_t address) const {
  if (kind_ != RingKind::kKiq) [[unlikely]] return refuse(w);
  w.copy_register_to_memory(reg, address);
  return w.ok();
}

bool AmdGfx9Packets::kiq_fence(AmdCorePm4Writer& w, uint64_t address, uint32_t sequence, bool interrupt) const {
  uint32_t status = 0;
  if (kind_ != RingKind::kKiq || !gc_.gc_word(reg::gc::kCpcIntStatus, &status)) [[unlikely]] return refuse(w);
  w.kiq_fence(address, sequence, interrupt, status);
  return w.ok();
}

bool AmdGfx9Packets::vm_flush(AmdCorePm4Writer& w, const RingFlush& f) const {
  const uint32_t bytes = f.sem_byte | f.base_lo_byte | f.base_hi_byte | f.req_byte | f.ack_byte;
  if (kind_ == RingKind::kKiq || (bytes & 3) != 0) [[unlikely]] return refuse(w);
  const uint32_t words = (f.semaphore ? 7u + 5u : 0u) + 5u + 5u + (write_wait_supported() ? 7u : 12u) + (gfx() ? 2u : 0u);
  if (!room_for(w, words)) [[unlikely]] return false;
  // 9.6 ring side: step 1, the semaphore (reading 1 acquires it).
  if (f.semaphore && !wait_register(w, f.sem_byte / 4, 1, 1)) [[unlikely]] return false;
  // Step 2: the page-directory address of the context.
  if (!write_register(w, f.base_lo_byte / 4, f.pde_lo) || !write_register(w, f.base_hi_byte / 4, f.pde_hi)) [[unlikely]] return false;
  // Step 3: REQ, then ACK bit vmid.
  if (!write_then_wait(w, f.req_byte / 4, f.ack_byte / 4, f.request, f.ack_mask)) [[unlikely]] return false;
  // Step 4: release the semaphore.
  if (f.semaphore && !write_register(w, f.sem_byte / 4, 0)) [[unlikely]] return false;
  // 10.7: the PFP must not fetch with the old translation.
  if (gfx()) w.pfp_sync_me();
  return w.ok();
}

bool AmdGfx9Packets::gds_switch(AmdCorePm4Writer& w, const GdsAssignment& g) const {
  const GdsInfo info = gds_info(gc_.chip());
  const bool bad_gds = g.gds_base > info.gds_bytes || g.gds_size > info.gds_bytes - g.gds_base;
  const bool bad_gws = g.gws_base > info.gws_entries || g.gws_size > info.gws_entries - g.gws_base ||
                       g.gws_base > field_max(reg::gc::kGdsGwsVmid0_Base) || g.gws_size > field_max(reg::gc::kGdsGwsVmid0_Size);
  const bool bad_oa = g.oa_base > info.oa_counters || g.oa_size > info.oa_counters - g.oa_base;
  if (kind_ == RingKind::kKiq || g.vmid >= kVmidCount || bad_gds || bad_gws || bad_oa) [[unlikely]] return refuse(w);
  uint32_t base = 0, size = 0, gws = 0, oa = 0;
  if (!gc_.gc_word(reg::gc::kGdsVmid0Base, &base) || !gc_.gc_word(reg::gc::kGdsVmid0Size, &size) ||
      !gc_.gc_word(reg::gc::kGdsGwsVmid0, &gws) || !gc_.gc_word(reg::gc::kGdsOaVmid0, &oa)) [[unlikely]] {
    return refuse(w);
  }
  if (!room_for(w, packets::kGdsSwitchWords)) [[unlikely]] return false;
  // A contiguous mask of oa_size counters from oa_base (oa_base + oa_size <= 16, so the shifts stay inside 32 bits).
  const uint32_t oa_mask = (1u << (g.oa_size + g.oa_base)) - (1u << g.oa_base);
  w.write_register(base + 2 * g.vmid, g.gds_base, core::CpEngine::kMe, false);
  w.write_register(size + 2 * g.vmid, g.gds_size, core::CpEngine::kMe, false);
  w.write_register(gws + g.vmid, g.gws_size << 16 | g.gws_base, core::CpEngine::kMe, false);
  w.write_register(oa + g.vmid, oa_mask, core::CpEngine::kMe, false);
  return w.ok();
}

bool AmdGfx9Packets::gfx_ib(AmdCorePm4Writer& w, const GfxIb& ib, const DeMeta* de) const {
  core::IbOptions options;
  options.vmid = ib.vmid;
  options.preemptible = ib.preemptible;
  options.pre_resume = ib.pre_resume;
  const Optional<uint32_t> control = w.ib_control(ib.words, options);
  const bool needs_de = !ib.constant_engine && ib.vmid != 0 && ib.preemptible;
  if (!gfx() || !chip_has_graphics() || !control || (ib.address & 3) != 0 || (needs_de && de == nullptr)) [[unlikely]] return refuse(w);
  if (!room_for(w, packets::kGfxIbWords + (needs_de ? packets::kDeMetaWords : 0u))) [[unlikely]] return false;
  if (needs_de && !de_meta(w, *de)) [[unlikely]] return false;
  header(w, ib.constant_engine ? packets::kIndirectBufferConst : packets::kIndirectBuffer, 2);
  w.word(lo32(ib.address));
  w.word(hi32(ib.address));
  w.word(control.value());
  return w.ok();
}

bool AmdGfx9Packets::compute_ib(AmdCorePm4Writer& w, uint64_t address, uint32_t words, uint32_t vmid, bool reset_gds_wave_id) const {
  core::IbOptions options;
  options.compute = true;
  options.vmid = vmid;
  const Optional<uint32_t> control = w.ib_control(words, options);
  const GdsInfo info = gds_info(gc_.chip());
  uint32_t wave_id_reg = 0;
  const bool bad_reset = reset_gds_wave_id && (info.gds_bytes == 0 || !gc_.gc_word(reg::gc::kGdsComputeMaxWaveId, &wave_id_reg) ||
                                               wave_id_reg < g10::set_config_reg::kStart);
  if (kind_ != RingKind::kCompute || !control || (address & 3) != 0 || bad_reset) [[unlikely]] return refuse(w);
  if (!room_for(w, reset_gds_wave_id ? packets::kComputeIbWords : packets::kGfxIbWords)) [[unlikely]] return false;
  if (reset_gds_wave_id) {
    // SET_CONFIG_REG takes the register relative to the config space start; GDS_COMPUTE_MAX_WAVE_ID lies above the range end the
    // packet table gives (0x2C00), so AmdgpuCore's set_register would refuse it (decision D47).
    header(w, packets::kSetConfigReg, 1);
    w.word(wave_id_reg - g10::set_config_reg::kStart);
    w.word(info.compute_max_wave_id);
  }
  header(w, packets::kIndirectBuffer, 2);
  w.word(lo32(address));
  w.word(hi32(address));
  w.word(control.value());
  return w.ok();
}

bool AmdGfx9Packets::context_control(AmdCorePm4Writer& w, bool context_switch, bool load_ce_ram) const {
  if (!gfx() || !chip_has_graphics()) [[unlikely]] return refuse(w);
  if (!room_for(w, packets::kContextControlWords)) [[unlikely]] return false;
  uint32_t word = packets::kContextLoadEnable;
  word |= context_switch ? (packets::kContextLoadGlobal | packets::kContextLoadCsSh | packets::kContextLoadPerContext) : 0u;
  word |= load_ce_ram ? packets::kContextLoadCeRam : 0u;
  header(w, packets::kContextControl, 1);
  w.word(word);
  w.word(0);
  return w.ok();
}

bool AmdGfx9Packets::cleaner_shader(AmdCorePm4Writer& w, bool installed) const {
  if (kind_ == RingKind::kKiq || !installed || !cleaner_shader_supported(gc_.chip(), cp_)) [[unlikely]] return refuse(w);
  if (!room_for(w, packets::kCleanerShaderWords)) [[unlikely]] return false;
  header(w, gc_.chip() == Chip::kAldebaran ? packets::kRunCleanerShader : packets::kRunCleanerShader90, 0);
  w.word(0);
  return w.ok();
}

void AmdGfx9Packets::write_data_memory(AmdCorePm4Writer& w, uint32_t engine, uint32_t dst, uint64_t address,
                                       ArrayView<const uint32_t> payload, uint32_t count, uint32_t status_word, uint32_t status) {
  header(w, packets::kWriteData, count + 2);
  w.word(write_data_control(engine, dst, true));
  w.word(lo32(address));
  w.word(hi32(address));
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t value = i < payload.size() ? payload[i] : 0u;
    w.word(i == status_word ? status : value);
  }
}

bool AmdGfx9Packets::ce_meta(AmdCorePm4Writer& w, const CsaParams& csa, ArrayView<const uint32_t> saved) const {
  constexpr uint32_t kWords = structs::gfx_meta_data::kCePayloadWords;
  static_assert(kWords == structs::ce_ib_state::kWords && packets::kCeMetaWords == kWords + 4);
  const bool bad_saved = !saved.empty() && saved.size() != kWords;
  if (!gfx() || !chip_has_graphics() || (csa.address & 3) != 0 || csa.bytes < 4ull * structs::gfx_meta_data::kWords || bad_saved ||
      csa.address > ~csa.bytes) [[unlikely]] {
    return refuse(w);
  }
  if (!room_for(w, packets::kCeMetaWords)) [[unlikely]] return false;
  write_data_memory(w, packets::kEngineCe, packets::kDstSelCeDeMemory, csa.address + 4ull * structs::gfx_meta_data::kCePayload, saved,
                    kWords, kNoPatch, 0);
  return w.ok();
}

Optional<uint64_t> AmdGfx9Packets::gds_backup_address(const CsaParams& csa, uint32_t gds_bytes) {
  const uint64_t meta = 4ull * structs::gfx_meta_data::kWords;
  if (csa.address > ~csa.bytes || csa.bytes < meta || gds_bytes > csa.bytes - meta) [[unlikely]] return {};
  const uint64_t backup = csa.address + csa.bytes - gds_bytes;
  if ((backup & (packets::kPageBytes - 1)) != 0) [[unlikely]] return {};
  return backup;
}

bool AmdGfx9Packets::de_meta(AmdCorePm4Writer& w, const DeMeta& de) const {
  constexpr uint32_t kWords = structs::gfx_meta_data::kDePayloadWords;
  static_assert(kWords == structs::de_ib_state::kWords && packets::kDeMetaWords == kWords + 4);
  const bool resume = !de.saved.empty();
  const Optional<uint64_t> backup = gds_backup_address(de.csa, gds_info(gc_.chip()).gds_bytes);
  if (!gfx() || !chip_has_graphics() || (de.csa.address & 3) != 0 || !backup || (resume && de.saved.size() != kWords)) [[unlikely]] {
    return refuse(w);
  }
  if (!room_for(w, packets::kDeMetaWords)) [[unlikely]] return false;
  uint32_t payload[kWords] = {};
  if (resume) {
    for (uint32_t i = 0; i < kWords; ++i) payload[i] = de.saved[i];
    payload[structs::de_ib_state::kIbCompletionStatus] = packets::kIbCompletionPreempted;
  }
  payload[structs::de_ib_state::kGdsBackupAddrlo] = lo32(backup.value());
  payload[structs::de_ib_state::kGdsBackupAddrhi] = hi32(backup.value());
  write_data_memory(w, packets::kEnginePfp, packets::kDstSelCeDeMemory, de.csa.address + 4ull * structs::gfx_meta_data::kDePayload,
                    ArrayView<const uint32_t>(payload, kWords), kWords, kNoPatch, 0);
  return w.ok();
}

bool AmdGfx9Packets::gfx_vmid_reset_tail(AmdCorePm4Writer& w, uint64_t fence_address, uint32_t first, uint32_t second) const {
  uint32_t vmid_reset = 0;
  if (!gfx() || !chip_has_graphics() || (fence_address & 3) != 0 || !gc_.gc_word(reg::gc::kCpVmidReset, &vmid_reset)) [[unlikely]] {
    return refuse(w);
  }
  if (!room_for(w, packets::kGfxVmidResetTailWords)) [[unlikely]] return false;
  FenceRequest f;
  f.address = fence_address;
  f.sequence = first;
  if (!fence(w, f)) [[unlikely]] return false;
  w.wait_memory(fence_address, first, 0xFFFFFFFFu, core::WaitFunction::kEqual, packets::kPipelineSyncInterval, core::CpEngine::kMe);
  if (!write_register(w, vmid_reset, 0)) [[unlikely]] return false;
  event_write(w, packets::kEventEnableLegacyPipeline, packets::kEventIndexOther);
  f.sequence = second;
  if (!fence(w, f)) [[unlikely]] return false;
  w.wait_memory(fence_address, second, 0xFFFFFFFFu, core::WaitFunction::kEqual, packets::kPipelineSyncInterval, core::CpEngine::kPfp);
  return w.ok();
}

bool AmdGfx9Packets::insert_nops(AmdCorePm4Writer& w, uint32_t n) {
  if (!room_for(w, n)) [[unlikely]] return false;
  if (n >= 2) {
    const uint32_t count = n - 2 < packets::kNopMaxCount ? n - 2 : packets::kNopMaxCount;
    header(w, packets::kNop, count);
    for (uint32_t i = 0; i <= count; ++i) w.word(core::pm4::kPaddingNop);
    n -= count + 2;
  }
  w.pad(n);
  return w.ok();
}

bool AmdGfx9Packets::align_ring(AmdCorePm4Writer& w) {
  // The words up to the next multiple of 256 (0 when already aligned).
  return insert_nops(w, (0u - w.position()) & (packets::kRingAlignWords - 1));
}

PreemptStatus preempt_gfx_ring(AmdGfx9Gc& gc, core::AmdCoreKiq& kiq, core::AmdCoreRing& ring, uint32_t trail_sequence, uint64_t timeout_us) {
  if (!chip_info(gc.chip()).graphics || ring.type() != core::RingType::kGfx || !ring.ready() || !ring.config().use_doorbell) [[unlikely]] {
    return PreemptStatus::kBadArgument;
  }
  core::AmdCoreWriteback& writeback = ring.writeback();
  const uint64_t trail_address = ring.slot_address(ring.trail_slot());
  // Step 1: the condition to "skip", then the trailing fence.
  uint32_t start = 0;
  if (ring.begin(packets::kFenceWords, &start) != core::RingError::kNone) [[unlikely]] return PreemptStatus::kNoRoom;
  writeback.write(ring.cond_exec_slot(), 0);
  AmdCorePm4Writer w(ring.words(), start, packets::kFenceWords, core::CpGeneration::kGfx9);
  FenceRequest f;
  f.address = trail_address;
  f.sequence = trail_sequence;
  f.interrupt = true;
  f.exec = true;
  const AmdGfx9Packets emitter(gc, RingKind::kGfx, CpVersions{});
  if (!emitter.fence(w, f)) [[unlikely]] {
    ring.undo();
    writeback.write(ring.cond_exec_slot(), 1);
    return PreemptStatus::kNoRoom;
  }
  ring.commit(w.written());
  // Step 2.
  core::UnmapQueue unmap;
  unmap.action = core::UnmapAction::kPreemptNoUnmap;
  unmap.engine = core::KiqEngine::kGfx;
  unmap.doorbell_slot = ring.config().doorbell_slot;
  unmap.fence_address = trail_address;
  unmap.fence_value = trail_sequence;
  PreemptStatus status = PreemptStatus::kOk;
  if (kiq.unmap_queue(unmap) != core::KiqStatus::kOk) [[unlikely]] {
    status = PreemptStatus::kKiqFailed;
  } else {
    // Step 3.
    driver::ITimeSource& clock = gc.time();
    const uint64_t begin = clock.now_us();
    while (writeback.read(ring.trail_slot()) != trail_sequence) {
      if (clock.now_us() - begin >= timeout_us) [[unlikely]] {
        status = PreemptStatus::kTimeout;
        break;
      }
      clock.delay_us(1);
    }
  }
  // Step 4, also after a failure: no VMID left with a preemption request, the ring executes again.
  gc.write(reg::gc::kCpVmidPreempt, 0);
  writeback.write(ring.cond_exec_slot(), 1);
  return status;
}

}  // namespace hardware::amd_gfx9
