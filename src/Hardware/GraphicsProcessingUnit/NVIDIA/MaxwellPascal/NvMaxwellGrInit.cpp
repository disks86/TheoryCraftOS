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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrPorts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {

namespace {

constexpr uint32_t kGrFifoAccess = 0x400500, kGrFifoAccessOn = 0x00010001;
constexpr uint32_t kGrFecsExceptions = 0x409c24;
constexpr uint32_t kFbMmuCtrl = 0x100c80, kFbMmuDebugCtrl = 0x100cc4, kFbMmuDebugWr = 0x100cc8, kFbMmuDebugRd = 0x100ccc;
constexpr uint32_t kFbActiveLtcs = 0x100800, kFbActiveLtcs2 = 0x100804;
constexpr uint32_t kGpcMmuCtrl = 0x418880, kGpcMmuPmUnitMask = 0x418890, kGpcMmuPmReqMask = 0x418894, kGpcMmuDebugCtrl = 0x4188b0;
constexpr uint32_t kGpcMmuDebugWr = 0x4188b4, kGpcMmuDebugRd = 0x4188b8, kGpcMmuActiveLtcs = 0x4188ac;
constexpr uint32_t kGrPeStreamMaster = 0x503018;
constexpr uint32_t kGrZropFbps = 0x408850, kGrCropFbps = 0x408958;
constexpr uint32_t kGrSwdxPesMask = 0x4181d0;
constexpr uint32_t kGrFecsScrub = 0x40910c, kGrGpccsScrub = 0x41a10c, kGrScrubPending = 0x6;
constexpr uint32_t kGrCtxswEnable = 0x40802c;
constexpr uint32_t kExceptionAll = 0xc0000000u;

// The six exception enables of step 21 (and the GM20B order).
constexpr uint32_t kExceptionEnables[] = {0x400108, 0x400138, 0x400118, 0x400130, 0x40011c, 0x400134};

constexpr bool gm107_gr(const NvMaxwellChip& chip) { return chip.gr == NvMaxwellGr::Gm107; }
constexpr bool gm200_gr(const NvMaxwellChip& chip) { return chip.gr == NvMaxwellGr::Gm200; }
constexpr bool gp102_family(const NvMaxwellChip& chip) {
  return chip.gr == NvMaxwellGr::Gp102 || chip.gr == NvMaxwellGr::Gp104 || chip.gr == NvMaxwellGr::Gp107 || chip.gr == NvMaxwellGr::Gp108;
}

// Register access that keeps the first failure: after it, nothing more is read or written.
class Sequence {
 public:
  Sequence(driver::IRegisterSpace& bar0) : bar0_(bar0) {}

  void write(uint32_t offset, uint32_t value) {
    if (status_ == NvMaxwellStatus::Ok) bar0_.write32(offset, value);
  }
  void update(uint32_t offset, uint32_t mask, uint32_t value) {
    if (status_ != NvMaxwellStatus::Ok) return;
    const NvMaxwellStatus s = nvmaxwell_update(bar0_, offset, mask, value);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] status_ = s;
  }
  uint32_t read(uint32_t offset) {
    if (status_ != NvMaxwellStatus::Ok) return 0;
    const uint32_t value = bar0_.read32(offset);
    const NvMaxwellStatus s = nvmaxwell_check_read(value);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] status_ = s;
    return value;
  }
  void apply(const NvMaxwellRegWrites& writes) {
    if (status_ == NvMaxwellStatus::Ok) writes.apply(bar0_);
  }
  void fail(NvMaxwellStatus s) {
    if (status_ == NvMaxwellStatus::Ok) status_ = s;
  }
  NvMaxwellStatus status() const { return status_; }
  driver::IRegisterSpace& bar0() { return bar0_; }

 private:
  driver::IRegisterSpace& bar0_;
  NvMaxwellStatus status_ = NvMaxwellStatus::Ok;
};

NvMaxwellStatus from_script(nv_vbios::NvVbiosScriptStatus status) {
  using S = nv_vbios::NvVbiosScriptStatus;
  switch (status) {
    case S::Ok: return NvMaxwellStatus::Ok;
    case S::Unsupported: return NvMaxwellStatus::Unsupported;
    case S::PllFailed:
    case S::MemoryFailed: return NvMaxwellStatus::FirmwareError;
    case S::UnknownOpcode:
    case S::Truncated:
    case S::BadOperand:
    case S::TooDeep:
    case S::TooLong: return NvMaxwellStatus::BadFirmware;
  }
  return NvMaxwellStatus::BadFirmware;
}

// BIT 'P' version 2 and the dword at `field`; false when there is no such token or the token is too short for the field.
bool bit_p_dword(const nv_vbios::NvVbiosBit& bit, uint32_t field, uint32_t* out) {
  nv_vbios::NvVbiosBitToken token;
  if (!bit.find('P', 2, &token)) return false;
  return bit.read32(token, field, out);
}

uint32_t le32_at(ConstByteView bytes, uint64_t at) {
  return uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
}

NvMaxwellStatus wait_idle(Sequence& seq, driver::ITimeSource& time, uint32_t gr_engine) {
  if (seq.status() != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  const NvMaxwellStatus s = nvmaxwell_gr_wait_idle(seq.bar0(), time, gr_engine);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] seq.fail(s);
  return seq.status();
}

// Step 10 (and the GM20B order): the active FBP count into bits 3:0 of the ZROP and CROP registers.
void active_fbps(const NvMaxwellChip& chip, Sequence& seq, NvMaxwellGrInitReport* report) {
  uint32_t n = 0;
  if (gm107_gr(chip) || chip.gr == NvMaxwellGr::Gm20b) n = seq.read(reg::kRingEnumFbp);
  else if (gm200_gr(chip)) n = seq.read(reg::kRingEnumLtc);
  else n = seq.read(reg::kRingEnumLtc) & 0xfu;
  report->fbp_count = n;
  seq.update(kGrZropFbps, 0xfu, n);
  seq.update(kGrCropFbps, 0xfu, n);
}

NvMaxwellStatus load_zbc(Sequence& seq, NvMaxwellZbc& zbc, NvMaxwellGrInitReport* report) {
  if (seq.status() != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  const bool empty = zbc.used(NvMaxwellZbcKind::Color) == 0 && zbc.used(NvMaxwellZbcKind::Depth) == 0 &&
                     zbc.used(NvMaxwellZbcKind::Stencil) == 0;
  if (empty) {
    const NvMaxwellStatus s = zbc.add_defaults(seq.bar0());
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    report->zbc_defaults_added = true;
  }
  // Every entry again, and the unused ones disabled: after a GR reset the tables are not what the manager holds.
  return zbc.reload(seq.bar0());
}

NvMaxwellStatus run_gr_script(const NvMaxwellChip& chip, Sequence& seq, const nv_vbios::NvVbiosScriptEnvironment& env, uint32_t address,
                              NvMaxwellGrInitReport* report) {
  if (seq.status() != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  // 0x619444 is a display register; a chip without a display engine has nothing there to keep (status file, decisions).
  const bool save = chip.has_display();
  const uint32_t saved = save ? seq.read(kGrScriptSavedRegister) : 0;
  if (seq.status() != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  nv_vbios::NvVbiosScriptInterpreter interpreter(env);
  report->script = interpreter.run(address);
  report->script_ran = true;
  if (save) seq.bar0().write32(kGrScriptSavedRegister, saved);
  const NvMaxwellStatus s = from_script(report->script.status);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] seq.fail(s);
  return seq.status();
}

struct Prepared {
  NvMaxwellP0260 p0260;
  Optional<uint32_t> script;
  uint32_t fecs_exceptions = 0;
  uint32_t swdx = 0;
};

NvMaxwellStatus check_inputs(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellGrInitInputs& in, Prepared* p) {
  if (!in.topology || !in.scratch || !in.zbc) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (in.gr_engine > kMaxGrEngineId) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const NvMaxwellGrTopology& t = *in.topology;
  if (t.gpc_nr == 0 || t.gpc_nr > kMaxGpcs || t.tpc_total == 0 || t.tpc_total > kMaxTpcTotal || t.ppc_nr > kMaxPpcs) [[unlikely]]
    return NvMaxwellStatus::BadTopology;
  uint32_t sum = 0;
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    if (t.tpc_nr[g] > kMaxTpcsPerGpc) [[unlikely]] return NvMaxwellStatus::BadTopology;
    sum += t.tpc_nr[g];
  }
  if (sum != t.tpc_total) [[unlikely]] return NvMaxwellStatus::BadTopology;
  if (gm107_gr(chip)) {
    if (!in.nonctx.empty()) [[unlikely]] return NvMaxwellStatus::BadArgument;   // the built-in list is used
    if (!in.gm107_debug_write.has_value() || !in.gm107_debug_read.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  } else if (in.nonctx.empty()) [[unlikely]] {
    return NvMaxwellStatus::NoFirmware;
  } else if (!nvmaxwell_gr_list_valid(in.nonctx)) [[unlikely]] {
    return NvMaxwellStatus::BadArgument;
  }
  NvMaxwellStatus s = nvmaxwell_gr_fecs_exceptions(chip, in.nouveau_firmware, &p->fecs_exceptions);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (gm107_gr(chip) || gm200_gr(chip)) {
    if (!in.rom || !in.bit) [[unlikely]] return NvMaxwellStatus::BadArgument;
    s = nvmaxwell_read_p0260(*in.rom, *in.bit, &p->p0260);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  if (gm107_gr(chip)) {
    s = nvmaxwell_read_gr_script(*in.rom, *in.bit, &p->script);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    if (p->script.has_value()) {
      const nv_vbios::NvVbiosScriptEnvironment* env = in.scripts;
      if (!env || env->bar0 != &bar0 || env->chipset != chip.chipset || env->rom != in.rom || !env->time || !env->vga) [[unlikely]]
        return NvMaxwellStatus::BadArgument;
    }
  }
  if (gp102_family(chip)) {
    s = nvmaxwell_gr_swdx_pes_mask(chip, t, &p->swdx);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  // The ZCULL words (step 8) are computed now, so a topology they refuse stops the init before its first write.
  return nvmaxwell_gr_zcull(chip, t, in.scratch);
}

NvMaxwellStatus dgpu_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellGrInitInputs& in,
                          const Prepared& p, NvMaxwellGrInitReport* report) {
  const NvMaxwellGrTopology& t = *in.topology;
  // 1. GP107/GP108: GR held in reset for 50 ms (16); nothing on the other chips.
  NvMaxwellStatus s = nvmaxwell_gr_reset_quirk(chip, bar0, time);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  Sequence seq(bar0);
  // 2. Stop FIFO access.
  seq.update(kGrFifoAccess, 0x00010001u, 0);
  // 3. GPC MMU.
  if (gm107_gr(chip)) {
    seq.write(kGpcMmuCtrl, 0);
    seq.write(kGpcMmuPmUnitMask, 0);
    seq.write(kGpcMmuPmReqMask, 0);
    seq.write(kGpcMmuDebugWr, in.gm107_debug_write.value());
    seq.write(kGpcMmuDebugRd, in.gm107_debug_read.value());
  } else {
    const uint32_t ctrl = seq.read(kFbMmuCtrl);
    seq.write(kGpcMmuCtrl, ctrl & 0xf0001fffu);
    seq.write(kGpcMmuPmUnitMask, 0);
    seq.write(kGpcMmuPmReqMask, 0);
    const uint32_t wr = seq.read(kFbMmuDebugWr);
    seq.write(kGpcMmuDebugWr, wr);
    const uint32_t rd = seq.read(kFbMmuDebugRd);
    seq.write(kGpcMmuDebugRd, rd);
    const uint32_t dbg = seq.read(kFbMmuDebugCtrl);
    seq.write(kGpcMmuDebugCtrl, dbg);
  }
  if (seq.status() != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  // 4. The register list.
  s = nvmaxwell_gr_write_list(bar0, gm107_gr(chip) ? ArrayView<const NvMaxwellGrListEntry>(kNvMaxwellGm107GrInit) : in.nonctx);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // 5. Idle.
  if (wait_idle(seq, time, in.gr_engine) != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  // 6. GM107/GM200: the VBIOS P0260 values.
  if (gm107_gr(chip) || gm200_gr(chip)) {
    nvmaxwell_write_p0260(bar0, p.p0260);
    report->p0260 = p.p0260;
  }
  // 7. PE is the stream master.
  seq.update(kGrPeStreamMaster, 1u, 1u);
  // 8. ZCULL (computed by check_inputs).
  seq.apply(*in.scratch);
  // 9. Active LTCs.
  const uint32_t ltcs = seq.read(kFbActiveLtcs);
  seq.write(reg::gpc_bcast(0x08ac), ltcs);
  if (!gm107_gr(chip)) {
    const uint32_t ltcs2 = seq.read(kFbActiveLtcs2);
    seq.write(reg::gpc_bcast(0x033c), ltcs2);
  }
  // 10. Active FBPs for ZROP / CROP.
  active_fbps(chip, seq, report);
  // 11. GM107: the second VBIOS step.
  if (gm107_gr(chip) && p.script.has_value()) {
    if (run_gr_script(chip, seq, *in.scripts, p.script.value(), report) != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  }
  // 12. GP102..GP108: the SWDX PES mask.
  if (gp102_family(chip)) {
    seq.write(kGrSwdxPesMask, p.swdx);
    report->swdx_pes_mask = p.swdx;
  }
  // 13.
  seq.write(kGrFifoAccess, kGrFifoAccessOn);
  seq.write(0x400100, 0xffffffffu);
  seq.write(0x40013c, 0xffffffffu);
  seq.write(0x400124, 2);
  // 14. FECS exceptions.
  seq.write(kGrFecsExceptions, p.fecs_exceptions);
  report->fecs_exceptions = p.fecs_exceptions;
  // 15. GM200+.
  if (!gm107_gr(chip)) {
    seq.write(0x405848, 0xc0000000u);
    seq.update(0x40584c, 1u, 1u);
  }
  // 16.
  seq.write(0x404000, kExceptionAll);
  seq.write(0x404600, kExceptionAll);
  seq.write(0x408030, kExceptionAll);
  seq.write(0x406018, kExceptionAll);
  seq.write(0x404490, kExceptionAll);
  seq.write(0x407020, 0x40000000u);
  seq.write(0x405840, kExceptionAll);
  seq.write(0x405844, 0x00ffffffu);
  seq.update(0x419cc0, 1u << 3, 1u << 3);
  // 17. GP100 only.
  if (chip.gr == NvMaxwellGr::Gp100) seq.update(0x419c9c, 3u << 16, 3u << 16);
  // 18. PPCs.
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    for (uint32_t ppc = 0; ppc < t.ppc_nr; ++ppc) {
      if (t.ppc_present(g, ppc)) seq.write(reg::ppc_unit(g, ppc, 0x038), kExceptionAll);
    }
  }
  // 19. GPCs and their TPCs.
  const uint32_t sm_mask = chip.is_pascal() ? 0x00000105u : 0x00000005u;
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    seq.write(reg::gpc_unit(g, 0x0420), kExceptionAll);
    seq.write(reg::gpc_unit(g, 0x0900), kExceptionAll);
    seq.write(reg::gpc_unit(g, 0x1028), kExceptionAll);
    seq.write(reg::gpc_unit(g, 0x0824), kExceptionAll);
    for (uint32_t tpc = 0; tpc < t.tpc_nr[g]; ++tpc) {
      seq.write(reg::tpc_unit(g, tpc, 0x508), 0xffffffffu);
      seq.write(reg::tpc_unit(g, tpc, 0x50c), 0xffffffffu);
      seq.write(reg::tpc_unit(g, tpc, 0x224), kExceptionAll);
      seq.write(reg::tpc_unit(g, tpc, 0x084), kExceptionAll);
      seq.write(reg::tpc_unit(g, tpc, 0x430), kExceptionAll);
      seq.write(reg::tpc_unit(g, tpc, 0x644), 0x00dffffeu);
      seq.write(reg::tpc_unit(g, tpc, 0x64c), sm_mask);
    }
    seq.write(reg::gpc_unit(g, 0x2c90), 0xffffffffu);
    seq.write(reg::gpc_unit(g, 0x2c94), 0xffffffffu);
  }
  // 20. ROPs.
  for (uint32_t u = 0; u < t.rop_nr; ++u) {
    seq.write(reg::rop_unit(u, 0x144), 0x40000000u);
    seq.write(reg::rop_unit(u, 0x070), 0x40000000u);
    seq.write(reg::rop_unit(u, 0x204), 0xffffffffu);
    seq.write(reg::rop_unit(u, 0x208), 0xffffffffu);
  }
  // 21.
  for (uint32_t offset : kExceptionEnables) seq.write(offset, 0xffffffffu);
  // 22. Maxwell only.
  if (!chip.is_pascal()) seq.write(0x400054, 0x2c350f63u);
  // 23. ZBC.
  return load_zbc(seq, *in.zbc, report);
}

NvMaxwellStatus gm20b_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellGrInitInputs& in, const Prepared& p,
                           NvMaxwellGrInitReport* report, const NvMaxwellChip& chip) {
  const NvMaxwellGrTopology& t = *in.topology;
  Sequence seq(bar0);
  seq.write(kGrCtxswEnable, 1);
  NvMaxwellStatus s = nvmaxwell_gr_write_list(bar0, in.nonctx);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  // FECS and GPCCS memory scrubbing (bits 2:1 clear, 2 s each).
  s = nvmaxwell_poll(bar0, time, kGrFecsScrub, kGrScrubPending, 0);
  if (s == NvMaxwellStatus::Ok) s = nvmaxwell_poll(bar0, time, kGrGpccsScrub, kGrScrubPending, 0);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (wait_idle(seq, time, in.gr_engine) != NvMaxwellStatus::Ok) [[unlikely]] return seq.status();
  // GPC MMU with the 7.3 values.
  const uint32_t ctrl = seq.read(kFbMmuCtrl);
  seq.write(kGpcMmuCtrl, ctrl & 0xf000187fu);
  seq.write(kGpcMmuPmUnitMask, 0);
  seq.write(kGpcMmuPmReqMask, 0);
  const uint32_t dbg = seq.read(kFbMmuDebugCtrl);
  seq.write(kGpcMmuDebugCtrl, dbg);
  const uint32_t wr = seq.read(kFbMmuDebugWr);
  seq.write(kGpcMmuDebugWr, wr);
  const uint32_t rd = seq.read(kFbMmuDebugRd);
  seq.write(kGpcMmuDebugRd, rd);
  const uint32_t ltcs = seq.read(kFbActiveLtcs);
  seq.write(kGpcMmuActiveLtcs, ltcs);
  seq.update(kGrPeStreamMaster, 1u, 1u);
  seq.apply(*in.scratch);
  active_fbps(chip, seq, report);
  seq.write(kGrFifoAccess, kGrFifoAccessOn);
  seq.write(0x400100, 0xffffffffu);
  seq.write(0x40013c, 0xffffffffu);
  seq.write(kGrFecsExceptions, p.fecs_exceptions);
  report->fecs_exceptions = p.fecs_exceptions;
  seq.write(0x404000, kExceptionAll);
  seq.write(0x404600, kExceptionAll);
  seq.write(0x419e44, 0x00dffffeu);
  seq.write(0x419e4c, 0x00000005u);
  seq.write(0x419d0c, 2);
  seq.write(0x41ac94, (((1u << t.tpc_total) - 1u) & 0xffu) << 16);
  for (uint32_t offset : kExceptionEnables) seq.write(offset, 0xffffffffu);
  return load_zbc(seq, *in.zbc, report);
}

}  // namespace

NvMaxwellStatus nvmaxwell_read_p0260(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosBit& bit, NvMaxwellP0260* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = NvMaxwellP0260{};
  uint32_t table = 0;
  if (!bit_p_dword(bit, kBitPP0260Field, &table) || table == 0) return NvMaxwellStatus::Ok;   // no table
  uint8_t version = 0, header = 0, count = 0, extra = 0;
  if (!rom.rd8(table, &version)) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  out->version = version;
  if (version != kP0260Version) return NvMaxwellStatus::Ok;   // another layout: not used
  if (!rom.rd8(uint64_t{table} + 1, &header) || !rom.rd8(uint64_t{table} + 2, &count) || !rom.rd8(uint64_t{table} + 3, &extra)) [[unlikely]]
    return NvMaxwellStatus::BadFirmware;
  if (header < 4) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  // Entries and extra entries, 4 bytes each, right after the header; every byte must be in the image before any of it is used.
  ConstByteView body;
  if (!rom.view(uint64_t{table} + header, (uint64_t{count} + extra) * 4, &body)) [[unlikely]] {
    out->version = 0;
    return NvMaxwellStatus::BadFirmware;
  }
  const uint32_t used = count < kP0260Pairs ? count : kP0260Pairs;
  for (uint32_t e = 0; e < used; ++e) out->control[e] = le32_at(body, uint64_t{e} * 4);
  out->entries = static_cast<uint8_t>(used);
  out->ignored = static_cast<uint8_t>(count - used);
  out->extra = body.subview(uint64_t{count} * 4);
  out->present = true;
  return NvMaxwellStatus::Ok;
}

void nvmaxwell_write_p0260(driver::IRegisterSpace& bar0, const NvMaxwellP0260& table) {
  if (!table.present) return;
  const uint32_t extras = table.extra_count();
  for (uint32_t e = 0; e < table.entries && e < kP0260Pairs; ++e) {
    bar0.write32(kP0260Control[e], table.control[e]);
    for (uint32_t x = 0; x < extras; ++x) bar0.write32(kP0260Data[e], le32_at(table.extra, uint64_t{x} * 4));
  }
}

NvMaxwellStatus nvmaxwell_read_gr_script(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosBit& bit, Optional<uint32_t>* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = Optional<uint32_t>();
  uint32_t table = 0;
  if (!bit_p_dword(bit, kBitPGrScriptField, &table) || table == 0) return NvMaxwellStatus::Ok;
  uint8_t version = 0, header = 0;
  if (!rom.rd8(table, &version) || !rom.rd8(uint64_t{table} + 1, &header)) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  if (version != kGrScriptTableVersion || header < kGrScriptTableMinHeader) return NvMaxwellStatus::Ok;
  uint32_t script = 0;
  if (!rom.rd32(uint64_t{table} + 4, &script)) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  if (script != 0) *out = script;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_fecs_exceptions(const NvMaxwellChip& chip, bool nouveau_firmware, uint32_t* value) {
  if (!value) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (chip.gr == NvMaxwellGr::Gm20b) {
    if (nouveau_firmware) [[unlikely]] return NvMaxwellStatus::BadArgument;
    *value = 0x000f0000u;
    return NvMaxwellStatus::Ok;
  }
  if (gm107_gr(chip) || gm200_gr(chip)) {
    *value = nouveau_firmware ? 0x000e0001u : 0x000e0000u;
    return NvMaxwellStatus::Ok;
  }
  if (nouveau_firmware || chip.gr == NvMaxwellGr::Gp10b) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *value = 0x000e0002u;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                  const NvMaxwellGrInitInputs& inputs, NvMaxwellGrInitReport* report) {
  if (!report) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *report = NvMaxwellGrInitReport{};
  if (chip.gr == NvMaxwellGr::Gp10b) [[unlikely]] return NvMaxwellStatus::Unsupported;   // 7.9 has no GP10B sequence (status file, gaps)
  Prepared prepared;
  const NvMaxwellStatus s = check_inputs(chip, bar0, inputs, &prepared);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (chip.gr == NvMaxwellGr::Gm20b) return gm20b_init(bar0, time, inputs, prepared, report, chip);
  return dgpu_init(chip, bar0, time, inputs, prepared, report);
}

}  // namespace hardware::nv_maxwell
