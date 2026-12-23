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

// The writeback engines of Vc4Display (W1; docs/Hardware/Broadcom/Vc4Display.md sections 10.7 and 13.4, Vc4Display.Downstream.md section 1) against
// register models: the format table, the register values of a job on the BCM2835 TXP (12-bit TXP_DIM), the BCM2711 TXP (1 GiB window), the BCM2712
// MOP and MOPLET (high address byte, size - 1, no byte enable on the MOPLET), every refusal; the exact write order of a frame; the interrupt (EI
// cleared, frame counted, not ours when nothing is armed); the disable path (ABORT, the 1 s BUSY poll running out, POWERDOWN only on the TXP); the
// presence check; and the writeback CRTC (no-job commits completed in software without touching the hardware, the engine armed before the one-shot
// head write, the channel enabled with ONESHOT on the first job, the disable order, and each failure leaving nothing armed). Expected words are worked
// out by hand.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayWriteback.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using WS = WritebackStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kPilotVersion = 0x54400000;   // PILOT 0x54 [31:24], VERSION 1 [23:22]

// The index of the first event containing `text`, or -1.
int64_t find_part(const EventLog& log, const std::string& text) {
  for (uint64_t i = 0; i < log.events.size(); ++i)
    if (log.events[i].find(text) != std::string::npos) return static_cast<int64_t>(i);
  return -1;
}

const WritebackInfo& engine_of(Chip chip, const char* compatible) { return *writeback_by_compatible(chip_info(chip), compatible); }

WritebackJob job(WritebackFormat format, uint64_t physical, uint32_t pitch, uint32_t width, uint32_t height) {
  WritebackJob j;
  j.format = format;
  j.physical = physical;
  j.pitch = pitch;
  j.width = width;
  j.height = height;
  return j;
}

void formats() {
  CHECK(writeback_format_info(WritebackFormat::Rgb888).code == 9 && writeback_format_info(WritebackFormat::Rgb888).bytes_per_pixel == 3);
  CHECK(writeback_format_info(WritebackFormat::Bgr888).code == 8);
  CHECK(writeback_format_info(WritebackFormat::Xrgb8888).code == 13 && !writeback_format_info(WritebackFormat::Xrgb8888).alpha);
  CHECK(writeback_format_info(WritebackFormat::Argb8888).code == 13 && writeback_format_info(WritebackFormat::Argb8888).alpha);
  CHECK(writeback_format_info(WritebackFormat::Xbgr8888).code == 12 && writeback_format_info(WritebackFormat::Abgr8888).code == 12);
  CHECK(writeback_format_info(WritebackFormat::Rgbx8888).code == 15 && writeback_format_info(WritebackFormat::Rgba8888).code == 15);
  CHECK(writeback_format_info(WritebackFormat::Bgrx8888).code == 14 && writeback_format_info(WritebackFormat::Bgra8888).code == 14);
  CHECK(writeback_format_info(WritebackFormat::Rgb565).code == 7 && writeback_format_info(WritebackFormat::Bgr565).code == 6);
  CHECK(writeback_format_info(WritebackFormat::Abgr4444).code == 0 && writeback_format_info(WritebackFormat::Argb4444).code == 1);
  CHECK(writeback_format_info(WritebackFormat::Bgra4444).code == 2 && writeback_format_info(WritebackFormat::Rgba4444).code == 3);
  // DRM fourcc: 'X' 'R' '2' '4' little endian.
  CHECK(writeback_format_from_fourcc(0x34325258) && *writeback_format_from_fourcc(0x34325258) == WritebackFormat::Xrgb8888);
  CHECK(writeback_format_from_fourcc(0x34324152) && *writeback_format_from_fourcc(0x34324152) == WritebackFormat::Rgba8888);
  for (uint32_t i = 0; i < kWritebackFormatCount; ++i) {
    const WritebackFormat f = static_cast<WritebackFormat>(i);
    const Optional<WritebackFormat> back = writeback_format_from_fourcc(writeback_format_info(f).fourcc);
    CHECK(back && *back == f);
  }
  CHECK(!writeback_format_from_fourcc(0x3231564e));   // NV12: not a writeback format
}


void registers_txp_bcm2835() {
  const ChipInfo& chip = chip_info(Chip::Bcm2835);
  const WritebackInfo& txp = engine_of(Chip::Bcm2835, "brcm,bcm2835-txp");
  WritebackRegisters r;
  CHECK(writeback_registers(chip, txp, 640, 480, job(WritebackFormat::Xrgb8888, 0x100000, 2560, 640, 480), &r) == WS::Ok);
  CHECK(r.dst_ptr == 0x40100000);                 // bus = physical + 0x40000000 (section 4)
  CHECK(r.dst_ptr_high == 0);
  CHECK(r.dst_pitch == 2560);
  CHECK(r.dim == ((480u << 16) | 640));
  // GO 1 | EI 4 | FORMAT 13 << 8 | BYTE_ENABLE 0xf << 16 | ALPHA_INVERT 1 << 12.
  CHECK(r.dst_ctrl == 0x000f1d05);
  CHECK(writeback_registers(chip, txp, 640, 480, job(WritebackFormat::Argb8888, 0x100000, 2560, 640, 480), &r) == WS::Ok);
  CHECK(r.dst_ctrl == 0x001f0d05);                // ALPHA_ENABLE 1 << 20 instead of ALPHA_INVERT
  CHECK(writeback_registers(chip, txp, 640, 480, job(WritebackFormat::Rgb888, 0x100000, 1920, 640, 480), &r) == WS::Ok);
  CHECK(r.dst_ctrl == 0x000f1905);
  // The 12-bit TXP_DIM of the BCM2835 family: 4095 fits, 4096 does not.
  CHECK(writeback_registers(chip, txp, 4095, 2, job(WritebackFormat::Rgb565, 0, 8192, 4095, 2), &r) == WS::Ok);
  CHECK(r.dim == ((2u << 16) | 4095));
  CHECK(writeback_registers(chip, txp, 4096, 2, job(WritebackFormat::Rgb565, 0, 8192, 4096, 2), &r) == WS::TooLarge);
  CHECK(writeback_registers(chip, txp, 2, 4096, job(WritebackFormat::Rgb565, 0, 16, 2, 4096), &r) == WS::TooLarge);
  // Outside the 512 MiB window.
  CHECK(writeback_registers(chip, txp, 640, 480, job(WritebackFormat::Xrgb8888, 0x20000000, 2560, 640, 480), &r) == WS::OutOfReach);
  // The last line ends past the window although the first byte lies inside.
  CHECK(writeback_registers(chip, txp, 640, 480, job(WritebackFormat::Xrgb8888, 0x20000000 - 2560 * 100, 2560, 640, 480), &r) == WS::OutOfReach);
  CHECK(writeback_registers(chip, txp, 640, 480, job(WritebackFormat::Xrgb8888, 0x20000000 - 2560 * 480, 2560, 640, 480), &r) == WS::Ok);
}

void registers_refusals() {
  const ChipInfo& chip = chip_info(Chip::Bcm2711);
  const WritebackInfo& txp = engine_of(Chip::Bcm2711, "brcm,bcm2835-txp");
  WritebackRegisters r;
  r.dst_ctrl = 0x1234;
  const auto check = [&](const WritebackJob& j, uint32_t w = 1920, uint32_t h = 1080) { return writeback_registers(chip, txp, w, h, j, &r); };
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1000, 7680, 1920, 1080)) == WS::Ok);
  CHECK(r.dst_ptr == 0xc0001000);                 // BCM2711 bus offset 0xc0000000
  CHECK(r.dim == ((1080u << 16) | 1920));
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1000, 7680, 1919, 1080)) == WS::SizeMismatch);
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1000, 7680, 1920, 1081)) == WS::SizeMismatch);
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1000, 7680, 0, 0), 0, 0) == WS::SizeMismatch);
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1000, 7688, 1920, 1080)) == WS::BadPitch);    // not a multiple of 16
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1000, 7664, 1920, 1080)) == WS::BadPitch);    // shorter than a line
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1000, 7696, 1920, 1080)) == WS::Ok);          // longer is fine
  CHECK(check(job(WritebackFormat::Rgb888, 0x1000, 5760, 1920, 1080)) == WS::Ok);
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x1002, 7680, 1920, 1080)) == WS::BadAddress);
  CHECK(check(job(WritebackFormat::Xrgb8888, 0x40000000, 7680, 1920, 1080)) == WS::OutOfReach);   // above the low 1 GiB
  CHECK(check(job(static_cast<WritebackFormat>(kWritebackFormatCount), 0x1000, 7680, 1920, 1080)) == WS::BadFormat);
  // Transposed: the framebuffer is vdisplay wide and hdisplay high; no 24-bit formats; at most 1920 wide.
  WritebackJob t = job(WritebackFormat::Xrgb8888, 0x1000, 4320, 1080, 1920);
  t.transpose = true;
  CHECK(check(t) == WS::Ok);
  CHECK(r.dim == ((1080u << 16) | 1920));         // TXP_DIM is the mode's size
  CHECK(r.dst_ctrl == (0x000f1d05 | reg::kTxpTranspose));
  WritebackJob t24 = t;
  t24.format = WritebackFormat::Rgb888;
  t24.pitch = 3248;
  CHECK(check(t24) == WS::BadFormat);
  WritebackJob wide = job(WritebackFormat::Rgb565, 0x1000, 2176, 1080, 2560);
  wide.transpose = true;
  CHECK(check(wide, 2560, 1080) == WS::TooLarge);
  WritebackJob untransposed = t;
  untransposed.width = 1920;
  untransposed.height = 1080;
  CHECK(check(untransposed) == WS::SizeMismatch);
  CHECK(r.dst_ctrl == (0x000f1d05 | reg::kTxpTranspose));   // refusals leave the output alone
}

void registers_bcm2712() {
  for (Chip c : {Chip::Bcm2712C0, Chip::Bcm2712D0}) {
    const ChipInfo& chip = chip_info(c);
    const WritebackInfo& mop = engine_of(c, "brcm,bcm2712-mop");
    const WritebackInfo& moplet = engine_of(c, "brcm,bcm2712-moplet");
    WritebackRegisters r;
    CHECK(writeback_registers(chip, mop, 1920, 1080, job(WritebackFormat::Xrgb8888, 0x912345000ull, 7680, 1920, 1080), &r) == WS::Ok);
    CHECK(r.dst_ptr == 0x12345000 && r.dst_ptr_high == 0x9);
    CHECK(r.dim == ((1079u << 16) | 1919));       // height - 1, width - 1
    CHECK(r.dst_ctrl == 0x000f1d05);              // MOP has BYTE_ENABLE
    CHECK(writeback_registers(chip, moplet, 1920, 1080, job(WritebackFormat::Abgr8888, 0x2000, 7680, 1920, 1080), &r) == WS::Ok);
    CHECK(r.dst_ptr == 0x2000 && r.dst_ptr_high == 0);
    CHECK(r.dst_ctrl == 0x00100c05);              // MOPLET: no BYTE_ENABLE; ALPHA_ENABLE, FORMAT 12
    // 16-bit fields minus one: 65536 fits as 65535.
    CHECK(writeback_registers(chip, mop, 65536, 1, job(WritebackFormat::Rgb565, 0, 131072, 65536, 1), &r) == WS::Ok);
    CHECK(r.dim == 0xffff);
    // The HVS DMA mask is 36 bits.
    CHECK(writeback_registers(chip, mop, 16, 16, job(WritebackFormat::Xrgb8888, uint64_t{1} << 36, 64, 16, 16), &r) == WS::OutOfReach);
  }
  // A size field of 16 bits without the minus one (BCM2711 TXP): 65535 fits, 65536 does not.
  WritebackRegisters r;
  const WritebackInfo& txp = engine_of(Chip::Bcm2711, "brcm,bcm2835-txp");
  CHECK(writeback_registers(chip_info(Chip::Bcm2711), txp, 65536, 1, job(WritebackFormat::Rgb565, 0, 131072, 65536, 1), &r) == WS::TooLarge);
}

struct EngineRig {
  EventLog log;
  const ChipInfo& chip;
  const WritebackInfo& info;
  RegisterModel regs;
  FakeDriverTime time{&log};
  Writeback engine;
  EngineRig(Chip c, const char* compatible, uint64_t window)
      : chip(chip_info(c)), info(engine_of(c, compatible)), regs("txp", window, &log), engine(regs, chip, info, time) {
    regs.define(reg::kTxpDstCtrl).reset_value(info.engine == Encoder::Txp ? kPilotVersion : 0);
  }
};

void engine_frame() {
  EngineRig rig(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
  CHECK(rig.engine.bind() == WS::Ok);
  CHECK(!rig.engine.handle_interrupt());          // nothing armed: not ours, nothing written
  CHECK(rig.regs.write_count() == 0);
  WritebackRegisters r;
  CHECK(writeback_registers(rig.chip, rig.info, 640, 480, job(WritebackFormat::Xrgb8888, 0x100000, 2560, 640, 480), &r) == WS::Ok);
  CHECK(rig.engine.arm(r) == WS::Ok);
  CHECK(rig.regs.wrote_exactly({{reg::kTxpDstPtr, 0xc0100000}, {reg::kTxpDstPitch, 2560}, {reg::kTxpDim, (480u << 16) | 640},
                                {reg::kTxpDstCtrl, 0x000f1d05}}));
  CHECK(rig.engine.armed());
  CHECK(rig.engine.arm(r) == WS::Busy);           // one frame at a time
  CHECK(rig.regs.write_count() == 4);
  // 13.4 step 6: EI cleared by read-modify-write, the frame counted.
  CHECK(rig.engine.handle_interrupt());
  CHECK(rig.regs.writes_to(reg::kTxpDstCtrl).back() == 0x000f1d01);
  CHECK(!rig.engine.armed() && rig.engine.frames_done() == 1);
  CHECK(!rig.engine.handle_interrupt());          // a second, spurious call
  CHECK(rig.engine.frames_done() == 1);
  CHECK(rig.engine.arm(r) == WS::Ok);
  CHECK(rig.engine.handle_interrupt() && rig.engine.frames_done() == 2);
  CHECK(rig.regs.violations().empty());
}

void engine_mop_frame() {
  EngineRig rig(Chip::Bcm2712D0, "brcm,bcm2712-mop", 0x28);
  CHECK(rig.engine.bind() == WS::Ok);             // no PILOT check on the MOP
  WritebackRegisters r;
  CHECK(writeback_registers(rig.chip, rig.info, 1920, 1080, job(WritebackFormat::Xrgb8888, 0x912345000ull, 7680, 1920, 1080), &r) == WS::Ok);
  CHECK(rig.engine.arm(r) == WS::Ok);
  CHECK(rig.regs.wrote_exactly({{reg::kTxpDstPtr, 0x12345000}, {reg::kTxpDstPtrHighMop, 0x9}, {reg::kTxpDstPitch, 7680},
                                {reg::kTxpDim, (1079u << 16) | 1919}, {reg::kTxpDstCtrl, 0x000f1d05}}));
  EngineRig let(Chip::Bcm2712C0, "brcm,bcm2712-moplet", 0x20);
  CHECK(let.engine.bind() == WS::Ok);
  CHECK(writeback_registers(let.chip, let.info, 64, 32, job(WritebackFormat::Bgr888, 0x512345000ull, 192, 64, 32), &r) == WS::Ok);
  CHECK(let.engine.arm(r) == WS::Ok);
  CHECK(let.regs.wrote_exactly({{reg::kTxpDstPtr, 0x12345000}, {reg::kTxpDstPtrHighMoplet, 0x5}, {reg::kTxpDstPitch, 192},
                                {reg::kTxpDim, (31u << 16) | 63}, {reg::kTxpDstCtrl, 0x00001805}}));
  CHECK(rig.regs.violations().empty() && let.regs.violations().empty());
}

void engine_bind() {
  EngineRig good(Chip::Bcm2835, "brcm,bcm2835-txp", 0x20);
  CHECK(good.engine.bind() == WS::Ok);
  EngineRig wrong(Chip::Bcm2835, "brcm,bcm2835-txp", 0x20);
  wrong.regs.poke(reg::kTxpDstCtrl, 0x55400000);   // PILOT wrong
  CHECK(wrong.engine.bind() == WS::NotPresent);
  wrong.regs.poke(reg::kTxpDstCtrl, 0x54800000);   // VERSION 2
  CHECK(wrong.engine.bind() == WS::NotPresent);
  EngineRig dead(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
  dead.regs.set_dead(true);
  CHECK(dead.engine.bind() == WS::NotPresent);
  EngineRig small(Chip::Bcm2711, "brcm,bcm2835-txp", 0x10);
  CHECK(small.engine.bind() == WS::NotPresent);
  EngineRig mop_small(Chip::Bcm2712C0, "brcm,bcm2712-mop", 0x20);   // the high byte at 0x24 lies outside
  CHECK(mop_small.engine.bind() == WS::NotPresent);
  CHECK(good.regs.write_count() == 0 && wrong.regs.write_count() == 0);
}

void engine_stop() {
  // Idle: POWERDOWN only (BCM2835/BCM2711).
  {
    EngineRig rig(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
    CHECK(rig.engine.stop() == WS::Ok);
    CHECK(rig.regs.wrote_exactly({{reg::kTxpDstCtrl, reg::kTxpPowerdown}}));
    CHECK(rig.time.total_delay_us() == 0);
  }
  // Busy: ABORT, BUSY clears 3 ms later, then POWERDOWN; the armed frame counts as aborted.
  {
    EngineRig rig(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
    WritebackRegisters r;
    CHECK(writeback_registers(rig.chip, rig.info, 64, 64, job(WritebackFormat::Xrgb8888, 0, 256, 64, 64), &r) == WS::Ok);
    CHECK(rig.engine.arm(r) == WS::Ok);
    rig.regs.poke_bits(reg::kTxpDstCtrl, reg::kTxpBusy);
    rig.regs.define(reg::kTxpDstCtrl).on_write([&](uint64_t value) {
      if ((value & reg::kTxpAbort) == 0) return;
      rig.regs.poke_bits(reg::kTxpDstCtrl, reg::kTxpBusy);   // BUSY is the hardware's: a write does not clear it
      rig.time.at(3000, [&] { rig.regs.poke(reg::kTxpDstCtrl, kPilotVersion); });
    });
    const uint64_t from = rig.regs.write_count();
    CHECK(rig.engine.stop() == WS::Ok);
    CHECK(rig.regs.wrote_exactly({{reg::kTxpDstCtrl, reg::kTxpAbort}, {reg::kTxpDstCtrl, reg::kTxpPowerdown}}, from));
    CHECK(rig.time.total_delay_us() >= 3000 && rig.time.total_delay_us() < 10000);
    CHECK(!rig.engine.armed() && rig.engine.frames_aborted() == 1 && rig.engine.frames_done() == 0);
    CHECK(!rig.engine.handle_interrupt());        // EI is gone with POWERDOWN
  }
  // BUSY never clears: the 1 s poll runs out, POWERDOWN is written all the same.
  {
    EngineRig rig(Chip::Bcm2835, "brcm,bcm2835-txp", 0x20);
    rig.regs.poke(reg::kTxpDstCtrl, kPilotVersion | reg::kTxpBusy);
    rig.regs.define(reg::kTxpDstCtrl).on_write([&](uint64_t) { rig.regs.poke_bits(reg::kTxpDstCtrl, reg::kTxpBusy); });
    CHECK(rig.engine.stop() == WS::AbortTimeout);
    CHECK(rig.time.total_delay_us() >= kWritebackAbortTimeoutUs);
    CHECK(rig.regs.writes_to(reg::kTxpDstCtrl).front() == reg::kTxpAbort);
    CHECK(rig.regs.writes_to(reg::kTxpDstCtrl).back() == reg::kTxpPowerdown);
  }
  // MOP/MOPLET: no POWERDOWN; an armed frame's EI is cleared so the line stays quiet.
  {
    EngineRig rig(Chip::Bcm2712D0, "brcm,bcm2712-moplet", 0x20);
    CHECK(rig.engine.stop() == WS::Ok);
    CHECK(rig.regs.write_count() == 0);
    WritebackRegisters r;
    CHECK(writeback_registers(rig.chip, rig.info, 64, 64, job(WritebackFormat::Xrgb8888, 0, 256, 64, 64), &r) == WS::Ok);
    CHECK(rig.engine.arm(r) == WS::Ok);
    const uint64_t from = rig.regs.write_count();
    CHECK(rig.engine.stop() == WS::Ok);
    CHECK(rig.regs.wrote_exactly({{reg::kTxpDstCtrl, 0}}, from));
    CHECK(!rig.engine.handle_interrupt());
  }
}

struct CrtcRig {
  EventLog log;
  const ChipInfo& chip;
  RegisterModel hvs_regs;
  RegisterModel txp_regs;
  FakeDriverTime time{&log};
  Hvs hvs;
  Writeback engine;
  WritebackCrtc crtc;
  CrtcRig(Chip c, const char* compatible, uint64_t window)
      : chip(chip_info(c)), hvs_regs("hvs", chip.hvs_window_bytes, &log), txp_regs("txp", window, &log), hvs(hvs_regs, chip),
        engine(txp_regs, chip, *writeback_by_compatible(chip, compatible), time), crtc(hvs, engine) {
    if (chip.generation != Generation::Gen6) {
      hvs_regs.define(reg::kScalerDispstat).write_one_to_clear();
      for (uint32_t x = 0; x < kFifoCount; ++x) hvs_regs.define(reg::scaler_dispstatx(x)).reset_value(reg::kScalerDispstatxEmpty);
    } else {
      hvs_regs.define(reg::kScaler6CxmSize).reset_value(8192).read_only();
    }
    txp_regs.define(reg::kTxpDstCtrl).reset_value(engine.info().engine == Encoder::Txp ? kPilotVersion : 0);
    CHECK(hvs.bring_up(KernelSet::Mainline) == HvsStatus::Ok);
    CHECK(engine.bind() == WS::Ok);
    log.clear();
  }
  std::string hvsw(uint32_t offset, uint32_t value) { return "hvs w " + hex(offset) + " " + hex(value); }
  std::string txpw(uint32_t offset, uint32_t value) { return "txp w " + hex(offset) + " " + hex(value); }
};

void crtc_gen5() {
  CrtcRig rig(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
  const uint32_t ctrl2 = reg::scaler_dispctrlx(2);
  // Enable without a job: completed in software, nothing written anywhere.
  WritebackCommit c = rig.crtc.enable(640, 480, 2, 200, nullptr);
  CHECK(c.status == WS::Ok && c.completed_now);
  CHECK(rig.crtc.enabled() && !rig.crtc.channel_running() && rig.crtc.list_head() == 200);
  CHECK(find_part(rig.log, " w ") < 0);
  CHECK(rig.crtc.enable(640, 480, 2, 200, nullptr).status == WS::Busy);
  // The first job: the engine is armed, then the channel enabled in one-shot mode with the head.
  const WritebackJob j = job(WritebackFormat::Xrgb8888, 0x100000, 2560, 640, 480);
  c = rig.crtc.commit(210, &j);
  CHECK(c.status == WS::Ok && !c.completed_now);
  CHECK(rig.crtc.channel_running() && rig.crtc.list_head() == 210);
  CHECK(rig.log.in_order({
      rig.txpw(reg::kTxpDstPtr, 0xc0100000),
      rig.txpw(reg::kTxpDstCtrl, 0x000f1d05),
      rig.hvsw(reg::scaler_displistx(2), 210),
      rig.hvsw(ctrl2, reg::kScalerDispctrlxReset),
      rig.hvsw(ctrl2, reg::kScalerDispctrlxEnable | reg::kScaler5DispctrlxWidth.place(640) | reg::kScaler5DispctrlxHeight.place(480) |
                          reg::kScaler5DispctrlxOneshot),
  }));
  // Still being written: the next job waits.
  CHECK(rig.crtc.commit(220, &j).status == WS::Busy);
  CHECK(rig.engine.handle_interrupt() && rig.engine.frames_done() == 1);
  // The next frame: engine, then only the head.
  rig.log.clear();
  c = rig.crtc.commit(230, &j);
  CHECK(c.status == WS::Ok && !c.completed_now);
  CHECK(rig.log.in_order({rig.txpw(reg::kTxpDstCtrl, 0x000f1d05), rig.hvsw(reg::scaler_displistx(2), 230)}));
  CHECK(rig.log.find(rig.hvsw(ctrl2, reg::kScalerDispctrlxReset)) < 0);
  // A frame without a job between: no write.
  CHECK(rig.engine.handle_interrupt());
  rig.log.clear();
  c = rig.crtc.commit(240, nullptr);
  CHECK(c.status == WS::Ok && c.completed_now && rig.crtc.list_head() == 240);
  CHECK(find_part(rig.log, " w ") < 0);
  // A refused job changes nothing.
  const WritebackJob bad = job(WritebackFormat::Xrgb8888, 0x100000, 2560, 641, 480);
  CHECK(rig.crtc.commit(250, &bad).status == WS::SizeMismatch);
  CHECK(find_part(rig.log, " w ") < 0 && !rig.engine.armed());
  CHECK(rig.crtc.commit(rig.hvs.dlist().words(), &j).status == WS::HvsRefused);
  CHECK(find_part(rig.log, " w ") < 0 && !rig.engine.armed());
  // Disable: the engine first (POWERDOWN), then the channel.
  c = rig.crtc.commit(260, &j);
  CHECK(c.status == WS::Ok);
  rig.log.clear();
  CHECK(rig.crtc.disable() == WS::Ok);
  CHECK(rig.log.in_order({rig.txpw(reg::kTxpDstCtrl, reg::kTxpPowerdown), rig.hvsw(ctrl2, 0)}));
  CHECK((rig.hvs_regs.peek(ctrl2) & reg::kScalerDispctrlxEnable) == 0);
  CHECK(!rig.crtc.enabled() && !rig.engine.armed() && rig.engine.frames_aborted() == 1);
  CHECK(rig.crtc.commit(270, &j).status == WS::NotEnabled);
  CHECK(rig.crtc.disable() == WS::Ok);            // off already: nothing
  CHECK(rig.hvs_regs.violations().empty() && rig.txp_regs.violations().empty());
}

void crtc_failures() {
  // The HVS refuses the size after the engine was armed: the engine is stopped again and the CRTC stays off.
  {
    CrtcRig rig(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
    const WritebackJob huge = job(WritebackFormat::Rgb565, 0, 16384, 8192, 2);   // TXP_DIM holds 8192, the GEN5 channel width 8191
    const WritebackCommit c = rig.crtc.enable(8192, 2, 2, 100, &huge);
    CHECK(c.status == WS::HvsRefused && !c.completed_now);
    CHECK(!rig.crtc.enabled() && !rig.engine.armed() && !rig.crtc.channel_running());
    CHECK(rig.txp_regs.writes_to(reg::kTxpDstCtrl).back() == reg::kTxpPowerdown);
    CHECK((rig.hvs_regs.peek(reg::scaler_dispctrlx(2)) & reg::kScalerDispctrlxEnable) == 0);
    // It can be enabled afterwards.
    const WritebackJob ok = job(WritebackFormat::Rgb565, 0, 1280, 640, 480);
    CHECK(rig.crtc.enable(640, 480, 2, 100, &ok).status == WS::Ok);
  }
  // A refused first job leaves the CRTC off.
  {
    CrtcRig rig(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
    const WritebackJob misaligned = job(WritebackFormat::Xrgb8888, 0x100002, 2560, 640, 480);
    CHECK(rig.crtc.enable(640, 480, 2, 100, &misaligned).status == WS::BadAddress);
    CHECK(!rig.crtc.enabled() && find_part(rig.log, " w ") < 0);
    CHECK(rig.crtc.enable(0, 480, 2, 100, nullptr).status == WS::HvsRefused);
    CHECK(rig.crtc.enable(640, 480, 3, 100, nullptr).status == WS::HvsRefused);
    CHECK(!rig.crtc.enabled());
  }
  // The engine never finishes the abort: disable reports it and still turns the channel off.
  {
    CrtcRig rig(Chip::Bcm2711, "brcm,bcm2835-txp", 0x20);
    const WritebackJob j = job(WritebackFormat::Xrgb8888, 0, 256, 64, 64);
    CHECK(rig.crtc.enable(64, 64, 2, 100, &j).status == WS::Ok);
    rig.txp_regs.poke_bits(reg::kTxpDstCtrl, reg::kTxpBusy);
    rig.txp_regs.define(reg::kTxpDstCtrl).on_write([&](uint64_t) { rig.txp_regs.poke_bits(reg::kTxpDstCtrl, reg::kTxpBusy); });
    CHECK(rig.crtc.disable() == WS::AbortTimeout);
    CHECK(!rig.crtc.enabled() && (rig.hvs_regs.peek(reg::scaler_dispctrlx(2)) & reg::kScalerDispctrlxEnable) == 0);
  }
}

void crtc_gen6_moplet() {
  CrtcRig rig(Chip::Bcm2712D0, "brcm,bcm2712-moplet", 0x20);
  const WritebackJob j = job(WritebackFormat::Argb8888, 0x812340000ull, 1024, 256, 128);
  const WritebackCommit c = rig.crtc.enable(256, 128, 1, 300, &j);
  CHECK(c.status == WS::Ok && !c.completed_now);
  const uint32_t ctrl0 = reg::scaler6_dispx_ctrl0(true, 1);
  CHECK(rig.log.in_order({rig.txpw(reg::kTxpDstPtr, 0x12340000), rig.txpw(reg::kTxpDstPtrHighMoplet, 0x8),
                          rig.txpw(reg::kTxpDstCtrl, 0x00100d05)}));
  CHECK((rig.hvs_regs.peek(ctrl0) & reg::kScaler6DispxCtrl0Enb) != 0);
  CHECK(find_part(rig.log, "txp w 0xc ") < find_part(rig.log, "hvs w " + hex(ctrl0) + " "));
  CHECK(rig.engine.handle_interrupt());
  CHECK(rig.crtc.disable() == WS::Ok);
  CHECK((rig.hvs_regs.peek(ctrl0) & reg::kScaler6DispxCtrl0Enb) == 0);
  CHECK(rig.txp_regs.writes_to(reg::kTxpDstCtrl).back() == 0x00100d01);   // no POWERDOWN on the MOPLET; EI cleared by the interrupt
}

}  // namespace

int main() {
  formats();
  registers_txp_bcm2835();
  registers_refusals();
  registers_bcm2712();
  engine_frame();
  engine_mop_frame();
  engine_bind();
  engine_stop();
  crtc_gen5();
  crtc_failures();
  crtc_gen6_moplet();
  if (g_failed) {
    printf("Vc4DisplayWritebackTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayWritebackTest: all passed\n");
  return 0;
}
