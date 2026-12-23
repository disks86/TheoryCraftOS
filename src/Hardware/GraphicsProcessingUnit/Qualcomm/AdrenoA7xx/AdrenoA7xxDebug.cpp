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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDebug.hpp"

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"

namespace hardware::adreno_a7xx {

using Dumper = adreno_gmu::AdrenoGmuCrashDumper;

namespace {

bool fits(driver::RegisterField field, uint32_t value) { return field.bits >= 32 || (value >> field.bits) == 0; }

// The dumper refuses an entry it cannot take without adding it; the entries of one helper must go in together, so their room is checked
// first: Ok, ScriptFull (entries) or DataFull (the read's data).
Dumper::Status room_for(const Dumper& dumper, uint32_t entries, uint32_t read_dwords) {
  if (dumper.entries() >= Dumper::kMaxEntries - 1 || entries > Dumper::kMaxEntries - 1 - dumper.entries()) [[unlikely]]
    return Dumper::Status::ScriptFull;   // one entry stays free for the end entry
  if (dumper.data_used() > Dumper::kDataBytes || read_dwords > (Dumper::kDataBytes - dumper.data_used()) / 4) [[unlikely]]
    return Dumper::Status::DataFull;
  return Dumper::Status::Ok;
}

}  // namespace

bool crash_dump_aperture(Pipe pipe, uint32_t cluster, uint32_t context, uint32_t* value) {
  using namespace reg::gpu;
  const uint32_t pipe_value = static_cast<uint32_t>(pipe);
  if (!fits(kCpApertureCntlCd_Pipe, pipe_value) || !fits(kCpApertureCntlCd_Cluster, cluster) || !fits(kCpApertureCntlCd_Context, context))
      [[unlikely]]
    return false;
  *value = kCpApertureCntlCd_Pipe.place(pipe_value) | kCpApertureCntlCd_Cluster.place(cluster) | kCpApertureCntlCd_Context.place(context);
  return true;
}

Dumper::Status add_banked_read(Dumper& dumper, Pipe pipe, uint32_t cluster, uint32_t context, uint32_t reg, uint32_t dwords,
                               uint32_t* data_offset) {
  uint32_t aperture = 0;
  if (!crash_dump_aperture(pipe, cluster, context, &aperture)) [[unlikely]] return Dumper::Status::BadRegister;
  if (reg > Dumper::kMaxRegister) [[unlikely]] return Dumper::Status::BadRegister;
  if (dwords == 0 || dwords > Dumper::kMaxCount) [[unlikely]] return Dumper::Status::BadCount;
  if (dwords - 1 > Dumper::kMaxRegister - reg) [[unlikely]] return Dumper::Status::BadRegister;
  if (!dumper.allocated()) [[unlikely]] return Dumper::Status::NotAllocated;
  const Dumper::Status room = room_for(dumper, 3, dwords);
  if (room != Dumper::Status::Ok) [[unlikely]] return room;
  Dumper::Status status = dumper.add_write(reg::gpu::kCpApertureCntlCd, aperture);
  if (status != Dumper::Status::Ok) [[unlikely]] return status;
  status = dumper.add_read(reg, dwords, data_offset);
  if (status != Dumper::Status::Ok) [[unlikely]] return status;
  return dumper.add_write(reg::gpu::kCpApertureCntlCd, 0);
}

bool sp_read_select(const SpReadSelect& s, uint32_t* value) {
  using namespace reg::gpu;
  if (!fits(kSpReadSel_Sptp, s.sptp) || !fits(kSpReadSel_Usptp, s.usptp) || !fits(kSpReadSel_Statetype, s.state_type) ||
      !fits(kSpReadSel_Pipe, s.pipe) || !fits(kSpReadSel_Location, s.location) || !fits(kSpReadSel_Slice, s.slice) ||
      !fits(kSpReadSel_Context, s.context)) [[unlikely]]
    return false;
  *value = kSpReadSel_Sptp.place(s.sptp) | kSpReadSel_Usptp.place(s.usptp) | kSpReadSel_Statetype.place(s.state_type) |
           kSpReadSel_Pipe.place(s.pipe) | kSpReadSel_Location.place(s.location) | kSpReadSel_Slice.place(s.slice) |
           kSpReadSel_Context.place(s.context);
  return true;
}

Dumper::Status add_sp_read(Dumper& dumper, const SpReadSelect& select, uint32_t offset, uint32_t dwords, uint32_t* data_offset) {
  uint32_t selector = 0;
  if (!sp_read_select(select, &selector)) [[unlikely]] return Dumper::Status::BadRegister;
  if (dwords == 0 || offset >= kSpReadApertureDwords || dwords > kSpReadApertureDwords - offset) [[unlikely]] return Dumper::Status::BadCount;
  if (!dumper.allocated()) [[unlikely]] return Dumper::Status::NotAllocated;
  const Dumper::Status room = room_for(dumper, 4, dwords);
  if (room != Dumper::Status::Ok) [[unlikely]] return room;
  Dumper::Status status = dumper.add_write(reg::gpu::kSpReadSel, selector);
  if (status != Dumper::Status::Ok) [[unlikely]] return status;
  status = dumper.add_write(reg::gpu::kSpDbgCntl, kSpDbgCntlRead);
  if (status != Dumper::Status::Ok) [[unlikely]] return status;
  status = dumper.add_read(reg::gpu::kSpAhbReadAperture + offset, dwords, data_offset);
  if (status != Dumper::Status::Ok) [[unlikely]] return status;
  return dumper.add_write(reg::gpu::kSpDbgCntl, 0);
}

bool debugbus_selector(const ChipConfig& chip, uint32_t block, uint8_t index, uint32_t* value) {
  // A7xx: PING_BLK_SEL[24:16]; the A702 keeps the A6xx layout PING_BLK_SEL[15:8].
  const driver::RegisterField blk = has_bv_pipe(chip) ? reg::cx_dbgc_a7xx::kCfgDbgbusSelA_PingBlkSel : reg::cx_dbgc::kCfgDbgbusSelA_PingBlkSel;
  if (!fits(blk, block)) [[unlikely]] return false;
  *value = reg::cx_dbgc::kCfgDbgbusSelA_PingIndex.place(index) | blk.place(block);
  return true;
}

bool read_gx_debugbus(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, driver::ITimeSource& time, uint32_t block, uint8_t index,
                      DebugbusSample* out) {
  uint32_t selector = 0;
  if (!debugbus_selector(chip, block, index, &selector)) [[unlikely]] return false;
  using namespace reg::gpu;
  static_assert(kDbgcCfgDbgbusSelD == kDbgcCfgDbgbusSelA + 3, "SEL_A..D are consecutive");
  for (uint32_t sel = kDbgcCfgDbgbusSelA; sel <= kDbgcCfgDbgbusSelD; ++sel) map.gpu_write(sel, selector);
  time.delay_us(kDebugbusSettleUs);
  out->trace_buf2 = map.gpu_read(kDbgcCfgDbgbusTraceBuf2);
  out->trace_buf1 = map.gpu_read(kDbgcCfgDbgbusTraceBuf1);
  return true;
}

bool read_cx_debugbus(driver::IRegisterSpace& cx_dbgc, const ChipConfig& chip, driver::ITimeSource& time, uint32_t block, uint8_t index,
                      DebugbusSample* out) {
  using namespace reg::cx_dbgc;
  if (cx_dbgc.length() < uint64_t{kCfgDbgbusTraceBuf2} * 4 + 4) [[unlikely]] return false;
  uint32_t selector = 0;
  if (!debugbus_selector(chip, block, index, &selector)) [[unlikely]] return false;
  static_assert(kCfgDbgbusSelD == kCfgDbgbusSelA + 3, "SEL_A..D are consecutive");
  for (uint32_t sel = kCfgDbgbusSelA; sel <= kCfgDbgbusSelD; ++sel) cx_dbgc.write32(uint64_t{sel} * 4, selector);
  time.delay_us(kDebugbusSettleUs);
  out->trace_buf2 = cx_dbgc.read32(uint64_t{kCfgDbgbusTraceBuf2} * 4);
  out->trace_buf1 = cx_dbgc.read32(uint64_t{kCfgDbgbusTraceBuf1} * 4);
  return true;
}

}  // namespace hardware::adreno_a7xx
