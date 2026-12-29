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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBarrier.hpp"

namespace hardware::amd_polaris {
namespace {

uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

constexpr uint32_t kCbDestBases = pm4::kBitCb0DestBaseEna | pm4::kBitCb1DestBaseEna | pm4::kBitCb2DestBaseEna | pm4::kBitCb3DestBaseEna |
                                  pm4::kBitCb4DestBaseEna | pm4::kBitCb5DestBaseEna | pm4::kBitCb6DestBaseEna | pm4::kBitCb7DestBaseEna;
constexpr uint32_t kL2Actions = pm4::kBitTcActionEna | pm4::kBitTcl1ActionEna | pm4::kBitTcWbActionEna;
// The L2 actions of step 6 as end-of-pipe event bits (step 4: TC_ACTION_ENA | TC_WB_ACTION_ENA folded into the event).
constexpr uint32_t kEopL2Actions = pm4::kBitEopTcActionEn | pm4::kBitEopTcWbActionEn;

uint32_t event_word(uint32_t event, uint32_t index, uint32_t actions) {
  return (event & 0x3F) << pm4::kShiftEventType | (index & 0xF) << pm4::kShiftEventIndex | actions;
}

}  // namespace

uint32_t barrier_coher_cntl(uint32_t flags, bool l2_in_eop) {
  uint32_t cntl = 0;
  if (flags & barrier::kFlushCbData) cntl |= pm4::kBitCbActionEna | kCbDestBases;
  if (flags & barrier::kFlushDbData) cntl |= pm4::kBitDbActionEna | pm4::kBitDbDestBaseEna;
  if (flags & barrier::kInvIcache) cntl |= pm4::kBitShIcacheActionEna;
  if (flags & barrier::kInvKcache) cntl |= pm4::kBitShKcacheActionEna;
  if (flags & barrier::kInvL1) cntl |= pm4::kBitTcl1ActionEna;
  if (flags & barrier::kInvL2) cntl |= l2_in_eop ? pm4::kBitTcl1ActionEna : kL2Actions;   // L1 is still invalidated here
  if ((flags & barrier::kWbL2) && !l2_in_eop) cntl |= pm4::kBitTcWbActionEna | kCoherTcNcActionEna;
  return cntl;
}

bool pm4_end_of_pipe(AmdPolarisCommandWriter& writer, uint32_t event, uint32_t actions, uint64_t address, uint32_t data_sel,
                     uint64_t data) {
  if ((address & 3) != 0 || data_sel > 2 || (data_sel == 2 && (address & 7) != 0)) [[unlikely]] return false;
  const uint32_t body[] = {event_word(event, kEventIndexEop, actions), lo32(address), (hi32(address) & 0xFFFF) | data_sel << pm4::kShiftDataSel,
                           lo32(data), hi32(data)};
  return pm4_packet(writer, pm4::kOpEventWriteEop, ArrayView<const uint32_t>(body, 5));
}

bool pm4_release_mem(AmdPolarisCommandWriter& writer, uint32_t event, uint32_t actions, uint64_t address, uint32_t data_sel, uint64_t data) {
  if ((address & 3) != 0 || data_sel > 2 || (data_sel == 2 && (address & 7) != 0)) [[unlikely]] return false;
  const uint32_t body[] = {event_word(event, kEventIndexEop, actions), data_sel << pm4::kShiftDataSel, lo32(address), hi32(address),
                           lo32(data), hi32(data)};
  return pm4_packet(writer, pm4::kOpReleaseMem, ArrayView<const uint32_t>(body, 6));
}

bool pm4_end_of_shader(AmdPolarisCommandWriter& writer, uint32_t event, uint64_t address, uint32_t data_sel, uint32_t data) {
  if ((event != kEventCsDone && event != kEventPsDone) || (address & 3) != 0 || data_sel > 2) [[unlikely]] return false;
  const uint32_t body[] = {event_word(event, kEventIndexEos, 0), lo32(address), (hi32(address) & 0xFFFF) | data_sel << 29, data};
  return pm4_packet(writer, pm4::kOpEventWriteEos, ArrayView<const uint32_t>(body, 4));
}

bool pm4_barrier(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t flags, BarrierState& state) {
  if ((flags & ~barrier::kAll) != 0 || ring == Pm4Ring::Kiq) [[unlikely]] return false;
  const bool graphics = ring == Pm4Ring::Graphics;
  if (!graphics && (flags & barrier::kGraphicsOnly) != 0) [[unlikely]] return false;
  // GFX8: a metadata-only L2 invalidation goes into the end-of-pipe event, so it waits for the end of pipe.
  if (flags & barrier::kInvL2Metadata) flags |= barrier::kWaitEndOfPipe;
  const bool end_of_pipe = (flags & barrier::kWaitEndOfPipe) != 0;
  if (end_of_pipe && ((state.counter_address & 3) != 0 || (graphics && (state.eop_bug_address & 3) != 0))) [[unlikely]] return false;
  const bool l2_wanted = (flags & (barrier::kInvL2 | barrier::kWbL2 | barrier::kInvL2Metadata)) != 0;
  const bool l2_in_eop = end_of_pipe && l2_wanted;
  const uint64_t start = writer.size();
  bool ok = true;
  // Step 1: colour buffers.
  if (flags & barrier::kFlushCbMeta) ok = ok && pm4_event_write(writer, kEventFlushAndInvCbMeta, 0);
  if (flags & barrier::kFlushCbData) ok = ok && pm4_end_of_pipe(writer, kEventFlushAndInvCbDataTs, 0, state.eop_bug_address, 0, 0);
  // Step 2: depth buffers.
  if (flags & barrier::kFlushDbMeta) ok = ok && pm4_event_write(writer, kEventFlushAndInvDbMeta, 0);
  // Step 3: shader waits. On GFX8 a CB/DB flush brings a VS flush when no PS flush is asked for (SURFACE_SYNC's CB/DB actions do nothing
  // without a bound target).
  const bool target_flush = (flags & (barrier::kFlushCbData | barrier::kFlushCbMeta | barrier::kFlushDbData | barrier::kFlushDbMeta)) != 0;
  if (flags & barrier::kWaitPs) {
    ok = ok && pm4_event_write(writer, kEventPsPartialFlush, kEventIndexPartialFlush);
  } else if ((flags & barrier::kWaitVs) || target_flush) {
    ok = ok && pm4_event_write(writer, kEventVsPartialFlush, kEventIndexPartialFlush);
  }
  if (flags & barrier::kWaitCs) ok = ok && pm4_event_write(writer, kEventCsPartialFlush, kEventIndexPartialFlush);
  // Step 4: end of pipe, with the L2 actions folded in.
  if (end_of_pipe) {
    const uint32_t value = state.counter + 1;   // kept in state only when the whole barrier was written
    const uint32_t actions = l2_in_eop ? kEopL2Actions : 0;
    if (graphics) {
      ok = ok && pm4_end_of_pipe(writer, kEventBottomOfPipeTs, 0, state.eop_bug_address, 1, 0);   // the GFX7/GFX8 dummy event
      ok = ok && pm4_end_of_pipe(writer, kEventBottomOfPipeTs, actions, state.counter_address, 1, value);
    } else {
      ok = ok && pm4_release_mem(writer, kEventBottomOfPipeTs, actions, state.counter_address, 1, value);
    }
    Pm4WaitRegMem wait;
    wait.compare = Pm4Compare::Equal;
    wait.memory = true;
    wait.engine = Pm4Engine::Me;
    wait.address = state.counter_address;
    wait.reference = value;
    wait.mask = 0xFFFFFFFF;
    wait.interval = 4;
    ok = ok && pm4_wait_reg_mem(writer, wait);
  }
  // Step 5: stream-out and VGT.
  if (flags & barrier::kStreamoutSync) ok = ok && pm4_event_write(writer, kEventStreamoutSync, 0);
  if (flags & barrier::kVgtFlush) ok = ok && pm4_event_write(writer, kEventVgtFlush, 0);
  // Step 6: the cache operation; bit 31 of the control word selects the ME.
  const uint32_t cntl = barrier_coher_cntl(flags, l2_in_eop);
  if (cntl != 0) {
    if (graphics) {
      const uint32_t body[] = {cntl | kCoherEngineMe, 0xFFFFFFFF, 0, 0xA};
      ok = ok && pm4_packet(writer, pm4::kOpSurfaceSync, ArrayView<const uint32_t>(body, 4));
    } else {
      const uint32_t body[] = {cntl | kCoherEngineMe, 0xFFFFFFFF, 0xFF, 0, 0, 0xA};
      ok = ok && pm4_packet(writer, pm4::kOpAcquireMem, ArrayView<const uint32_t>(body, 6));
    }
  }
  // Step 7.
  if (flags & barrier::kPfpSyncMe) ok = ok && pm4_pfp_sync_me(writer);
  if (!ok) [[unlikely]] {
    writer.abandon(start);
    return false;
  }
  if (end_of_pipe) state.counter += 1;
  return true;
}

}  // namespace hardware::amd_polaris
