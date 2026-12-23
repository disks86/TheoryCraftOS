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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint32_t kGrStatusRefresh = 0x400700;   // read to refresh; bit 2: a bundle is still being processed
constexpr uint32_t kGrBusy = 0x40060c;            // bit 0: PGRAPH busy
constexpr uint32_t kPfifoGrStatus = 0x002640;     // PFIFO engine status of PGRAPH (10.8)
constexpr uint32_t kEngineBusy = 1u << 28;
constexpr uint32_t kEngineCtxswPending = (1u << 14) | (1u << 12);

constexpr uint32_t kIcmdData = 0x400204;
constexpr uint32_t kIcmdAddress = 0x400200;
constexpr uint32_t kIcmdControl = 0x400208;      // 0x80000000 while the bundle port is open
constexpr uint32_t kIcmdDraining = 1u << 2;      // 0x400700 bit 2
constexpr uint32_t kMthdData = 0x40448c;
constexpr uint32_t kMthdAddress = 0x404488;

constexpr uint32_t kGrFifoAccess = 0x400500;      // bit 0 FIFO access, bit 16 front end
constexpr uint64_t kDebugBufferLimit = uint64_t{1} << 40;   // >> 8 must fit the 32-bit register
constexpr uint64_t kDebugBufferAlign = 0x1000;

}  // namespace

bool nvf_gr_idle_now(driver::IRegisterSpace& bar0) {
  (void)bar0.read32(kGrStatusRefresh);
  if ((bar0.read32(reg::kPmcEnable) & reg::kEnablePgraph) == 0) return true;
  if ((bar0.read32(kGrBusy) & 1u) != 0) return false;
  const uint32_t status = bar0.read32(kPfifoGrStatus);
  return !((status & kEngineBusy) != 0 && (status & kEngineCtxswPending) != 0);
}

NvFermiStatus nvf_gr_wait_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  const bool idle = driver::IRegisterSpace::poll(time, kNvfWaitUs, kNvfPollIntervalUs, [&] { return nvf_gr_idle_now(bar0); });
  if (!idle) [[unlikely]] return NvFermiStatus::Timeout;
  return NvFermiStatus::Ok;
}

void nvf_gr_write_list(driver::IRegisterSpace& bar0, const tables::List& list) {
  for (const tables::Row& row : list.rows) {
    for (uint32_t i = 0; i < row.count; ++i) bar0.write32(row.address + i * uint32_t{row.stride}, row.value);
  }
}

void nvf_gr_write_lists(driver::IRegisterSpace& bar0, tables::Lists lists) {
  for (const tables::List* list : lists) nvf_gr_write_list(bar0, *list);
}

NvFermiStatus nvf_gr_upload_icmd(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const tables::List& icmd) {
  bar0.write32(kIcmdControl, 0x80000000u);
  NvFermiStatus status = NvFermiStatus::Ok;
  bool first = true;
  uint32_t last = 0;
  for (const tables::Row& row : icmd.rows) {
    if (first || row.value != last) {
      bar0.write32(kIcmdData, row.value);
      last = row.value;
      first = false;
    }
    for (uint32_t i = 0; i < row.count; ++i) {
      const uint32_t address = row.address + i * uint32_t{row.stride};
      bar0.write32(kIcmdAddress, address);
      if ((address & 0xffffu) == 0xe100u) {
        status = nvf_gr_wait_idle(bar0, time);
        if (status != NvFermiStatus::Ok) [[unlikely]] break;
      }
      if (!bar0.poll32(kGrStatusRefresh, kIcmdDraining, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] {
        status = NvFermiStatus::Timeout;
        break;
      }
    }
    if (status != NvFermiStatus::Ok) [[unlikely]] break;
  }
  bar0.write32(kIcmdControl, 0);
  return status;
}

void nvf_gr_upload_mthd(driver::IRegisterSpace& bar0, ArrayView<const tables::ClassList> lists) {
  bool first = true;
  uint32_t last = 0;
  for (const tables::ClassList& cls : lists) {
    for (const tables::Row& row : cls.list->rows) {
      if (first || row.value != last) {
        bar0.write32(kMthdData, row.value);
        last = row.value;
        first = false;
      }
      for (uint32_t i = 0; i < row.count; ++i) {
        const uint32_t method = row.address + i * uint32_t{row.stride};
        bar0.write32(kMthdAddress, 0x80000000u | cls.class_id | method << 14);
      }
    }
  }
}

void nvf_gr_chip_extras(const NvFermiChip& chip, driver::IRegisterSpace& bar0) {
  const bool gf117 = chip.gr == NvFermiGr::Gf117;
  if (!(gf117 || chip.gr == NvFermiGr::Gf108 || chip.gr == NvFermiGr::Gf119)) return;
  bar0.update32(0x418c6c, 0x00000001u, 0x00000001u);
  bar0.update32(0x41980c, 0x00000010u, 0x00000010u);
  if (gf117) {
    bar0.update32(0x41be08, 0x00000004u, 0x00000004u);
  } else {
    bar0.update32(0x419814, 0x00000004u, 0x00000004u);
  }
  bar0.update32(0x4064c0, 0x80000000u, 0x80000000u);
  bar0.update32(0x405800, 0x08000000u, 0x08000000u);
  bar0.update32(0x419c00, 0x00000008u, 0x00000008u);
}

NvFermiStatus nvf_gr_init_hw(const NvFermiChip& chip, const NvFermiGrTopology& t, const NvFermiZbc& zbc, const NvFermiGrInitParams& params,
                             driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (chip.lists == nullptr) [[unlikely]] return NvFermiStatus::BadArgument;
  if ((params.mmu_wr | params.mmu_rd) % kDebugBufferAlign != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (params.mmu_wr >= kDebugBufferLimit || params.mmu_rd >= kDebugBufferLimit) [[unlikely]] return NvFermiStatus::BadArgument;
  if (t.gpc_nr == 0 || t.tpc_total == 0) [[unlikely]] return NvFermiStatus::BadArgument;

  // 1. FIFO access and the front end off.
  bar0.update32(kGrFifoAccess, 0x00010001u, 0);
  // 2. GPC MMU.
  bar0.write32(0x418880, bar0.read32(0x100c80) & 0x00000001u);
  bar0.write32(0x4188a4, 0x03000000u);
  bar0.write32(0x418888, 0);
  bar0.write32(0x418894, 0);
  bar0.write32(0x41888c, 0);
  bar0.write32(0x418890, 0);
  bar0.write32(0x4188b4, static_cast<uint32_t>(params.mmu_wr >> 8));
  bar0.write32(0x4188b8, static_cast<uint32_t>(params.mmu_rd >> 8));
  // 3. The init lists, then idle.
  nvf_gr_write_lists(bar0, chip.lists->init);
  const NvFermiStatus idle = nvf_gr_wait_idle(bar0, time);
  if (idle != NvFermiStatus::Ok) [[unlikely]] return idle;
  // 4. GF108.
  if (chip.gr == NvFermiGr::Gf108) bar0.write32(0x405a14, 0x80000000u);
  // 5. The first TPC is the VSC stream master.
  bar0.update32(nvf_tpc_unit(0, 0, 0x05c), 0x00000001u, 0x00000001u);
  // 6. Zcull.
  nvf_gr_write_zcull(chip, t, bar0);
  // 7. The hub's partition configuration to the GPCs.
  bar0.write32(nvf_gpc_bcast(0x08ac), bar0.read32(0x100800));
  // 8. Front end and FIFO access on.
  bar0.write32(kGrFifoAccess, 0x00010001u);
  // 9. Interrupts.
  bar0.write32(0x400100, 0xffffffffu);
  bar0.write32(0x40013c, 0xffffffffu);
  bar0.write32(0x400124, 0x00000002u);
  // 10. FECS interrupt-up enable.
  bar0.write32(0x409c24, params.firmware == NvFermiCtxFirmware::BuiltIn ? 0x000e0001u : 0x000e0000u);
  // 11. Trap enables ("enable and reset").
  constexpr uint32_t kTraps[] = {0x404000, 0x404600, 0x408030, 0x40601c, 0x406018, 0x404490, 0x405840};
  for (uint32_t trap : kTraps) bar0.write32(trap, 0xc0000000u);
  bar0.write32(0x405844, 0x00ffffffu);
  // 12. L1C traps.
  bar0.update32(0x419cc0, 0x00000008u, 0x00000008u);
  for (uint8_t g = 0; g < t.gpc_nr; ++g) {
    for (uint8_t tpc = 0; tpc < t.tpc_nr[g]; ++tpc) bar0.write32(nvf_tpc_unit(g, tpc, 0x48c), 0xc0000000u);
  }
  bar0.update32(0x419eb4, 0x00001000u, 0x00001000u);
  // 13. GPC and TPC traps and error enables.
  for (uint8_t g = 0; g < t.gpc_nr; ++g) {
    bar0.write32(nvf_gpc_unit(g, 0x0420), 0xc0000000u);
    bar0.write32(nvf_gpc_unit(g, 0x0900), 0xc0000000u);
    bar0.write32(nvf_gpc_unit(g, 0x1028), 0xc0000000u);
    bar0.write32(nvf_gpc_unit(g, 0x0824), 0xc0000000u);
    for (uint8_t tpc = 0; tpc < t.tpc_nr[g]; ++tpc) {
      bar0.write32(nvf_tpc_unit(g, tpc, 0x508), 0xffffffffu);
      bar0.write32(nvf_tpc_unit(g, tpc, 0x50c), 0xffffffffu);
      bar0.write32(nvf_tpc_unit(g, tpc, 0x224), 0xc0000000u);
      bar0.write32(nvf_tpc_unit(g, tpc, 0x084), 0xc0000000u);
      bar0.write32(nvf_tpc_unit(g, tpc, 0x644), 0x001ffffeu);
      bar0.write32(nvf_tpc_unit(g, tpc, 0x64c), 0x0000000fu);
    }
    bar0.write32(nvf_gpc_unit(g, 0x2c90), 0xffffffffu);
    bar0.write32(nvf_gpc_unit(g, 0x2c94), 0xffffffffu);
  }
  // 14. ROP units.
  for (uint8_t r = 0; r < t.rop_nr; ++r) {
    bar0.write32(nvf_rop_unit(r, 0x144), 0x40000000u);
    bar0.write32(nvf_rop_unit(r, 0x070), 0x40000000u);
    bar0.write32(nvf_rop_unit(r, 0x204), 0xffffffffu);
    bar0.write32(nvf_rop_unit(r, 0x208), 0xffffffffu);
  }
  // 15. Trap reporting.
  constexpr uint32_t kReports[] = {0x400108, 0x400138, 0x400118, 0x400130, 0x40011c, 0x400134};
  for (uint32_t report : kReports) bar0.write32(report, 0xffffffffu);
  bar0.write32(0x400054, 0x34ce3464u);
  // 16. Zero-bandwidth clears.
  zbc.write_all(bar0);
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
