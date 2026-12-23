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

// The writeback engines (docs/Hardware/Broadcom/Vc4Display.md sections 10.7 and 13.4, Vc4Display.Downstream.md section 1 "TXP"): the TXP of
// BCM2835/6/7 and BCM2711, the MOP and MOPLET of BCM2712. Each takes the output of one HVS channel run in one-shot mode and writes the composed frame
// to memory.
//
// Three layers:
//  - writeback_registers(): a job (destination, pitch, format, size) checked against the mode and turned into the five register values of 13.4
//    steps 1 to 4. Pure.
//  - Writeback: the engine's registers: arm a frame, the interrupt (clear EI, count the frame), and the disable path (ABORT with the 1 s BUSY poll,
//    POWERDOWN on BCM2835/BCM2711).
//  - WritebackCrtc: the writeback CRTC of 10.7. It has no pixel valve. The HVS channel is enabled (ONESHOT) by the first commit that carries a job, after
//    the engine was armed, because a one-shot channel composes a frame as soon as its head is written. A commit without a job is completed at once in
//    software and does not touch the hardware (the DRM "fake vblank"); its list head is kept and written by the next commit that carries a job.
//
// Locking: the display device serializes every call except Writeback::handle_interrupt(), which may run on another core at any time. The routine
// read-modify-writes DST_CTRL, so it must not run in the middle of a DST_CTRL write sequence: the device holds its interrupt-masking lock around
// arm() (no sleep inside), and calls stop() only with the routine excluded (the engine's line masked at its controller or detached), because stop()
// sleeps in the BUSY poll and a routine that read DST_CTRL before the ABORT write would write GO back after it. The frame counters and the armed flag
// are atomics so that a waiter may read them without the lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHvs.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// The destination formats (13.4). The 565 and 4444 formats are in the TXP's FORMAT field but Linux offers only the eight 24/32-bit ones; they are
// offered here with the codes of Vc4Display.Downstream.md, unverified on hardware.
enum class WritebackFormat : uint8_t {
  Rgb888, Bgr888, Xrgb8888, Argb8888, Xbgr8888, Abgr8888, Rgbx8888, Rgba8888, Bgrx8888, Bgra8888,
  Rgb565, Bgr565, Argb4444, Abgr4444, Rgba4444, Bgra4444,
};
inline constexpr uint32_t kWritebackFormatCount = 16;

struct WritebackFormatInfo {
  uint32_t fourcc;          // the DRM fourcc
  uint8_t code;             // DST_CTRL FORMAT
  uint8_t bytes_per_pixel;
  bool alpha;               // the format carries alpha: ALPHA_ENABLE, else ALPHA_INVERT (padding written as 0xff)
};
const WritebackFormatInfo& writeback_format_info(WritebackFormat format);
[[nodiscard]] Optional<WritebackFormat> writeback_format_from_fourcc(uint32_t fourcc);

inline constexpr uint32_t kWritebackPitchAlignment = 16;     // 13.4: the pitch is a multiple of 16 bytes
inline constexpr uint32_t kWritebackAddressAlignment = 4;    // Downstream 1: DST_PTR alignment for raster output
inline constexpr uint32_t kWritebackTransposeMaxWidth = 1920;   // 13.4, the hardware notes in Linux
inline constexpr uint64_t kWritebackAbortTimeoutUs = 1000000;   // 13.4: BUSY clear after ABORT, 1 s
inline constexpr uint64_t kWritebackAbortPollUs = 1000;

// One frame to write.
struct WritebackJob {
  WritebackFormat format = WritebackFormat::Xrgb8888;
  uint64_t physical = 0;     // CPU physical address of the first byte (translated to the engine's bus address here)
  uint32_t pitch = 0;        // bytes per line
  uint32_t width = 0;        // the framebuffer's size in pixels: the mode's (transposed: the mode's height and width)
  uint32_t height = 0;
  bool transpose = false;    // Downstream 1: a 90-degree rotation; 24-bit formats are refused
};

enum class WritebackStatus : uint8_t {
  Ok,
  SizeMismatch,     // the framebuffer is not the mode's size (13.4)
  BadPitch,         // not a multiple of 16, or shorter than a line
  BadAddress,       // not 4-byte aligned
  OutOfReach,       // outside the chip's DMA window, or above what DST_PTR (and its high byte) can hold
  TooLarge,         // the size does not fit TXP_DIM (12 bits on the BCM2835 family), or a transposed frame wider than 1920
  BadFormat,        // a 24-bit format with transpose
  NotEnabled,       // a commit on a CRTC that is off
  Busy,             // enable() on a running CRTC, or a job while the previous one is still being written
  AbortTimeout,     // BUSY did not clear within 1 s of ABORT (the disable ran to the end anyway)
  HvsRefused,       // the HVS refused the channel (FIFO, list head or size)
  NotPresent,       // BCM2835 family: DST_CTRL does not read PILOT 0x54, VERSION 1; or the window is too small
};
const char* writeback_status_name(WritebackStatus status);

// The register values of 13.4 steps 1 to 4.
struct WritebackRegisters {
  uint32_t dst_ptr = 0;
  uint32_t dst_ptr_high = 0;    // MOP/MOPLET: bus address bits 39:32 (not written on the TXP)
  uint32_t dst_pitch = 0;
  uint32_t dim = 0;
  uint32_t dst_ctrl = 0;
};
// Checks `job` against a mode of `mode_width` x `mode_height` on the engine `info` of `chip` and computes the registers.
[[nodiscard]] WritebackStatus writeback_registers(const ChipInfo& chip, const WritebackInfo& info, uint32_t mode_width, uint32_t mode_height,
                                                  const WritebackJob& job, WritebackRegisters* out);

class Writeback {
 public:
  Writeback(driver::IRegisterSpace& regs, const ChipInfo& chip, const WritebackInfo& info, driver::ITimeSource& time)
      : regs_(regs), chip_(chip), info_(info), time_(time) {}

  // The presence check: the window must hold the engine's registers; on the BCM2835 family DST_CTRL must read PILOT/VERSION (section 1).
  [[nodiscard]] WritebackStatus bind();

  const WritebackInfo& info() const { return info_; }
  const ChipInfo& chip() const { return chip_; }

  // 13.4 steps 1 to 4 for a checked job: DST_PTR (and its high byte), DST_PITCH, DIM, then DST_CTRL with GO and EI. Busy if a frame is still armed.
  [[nodiscard]] WritebackStatus arm(const WritebackRegisters& registers);
  // 13.4 step 6, the fast routine: false if no frame was armed (EI clear: not this engine's). Otherwise clears EI (read-modify-write) and counts the
  // frame. Registers and atomics only.
  bool handle_interrupt();
  // Disable: ABORT and the 1 s BUSY poll if a frame is being written, then POWERDOWN where the engine has it. An armed frame is dropped (its completion
  // counts as failed). Sleeps.
  WritebackStatus stop();

  bool armed() const { return __atomic_load_n(&armed_, __ATOMIC_ACQUIRE); }
  uint32_t frames_done() const { return __atomic_load_n(&frames_done_, __ATOMIC_ACQUIRE); }
  uint32_t frames_aborted() const { return __atomic_load_n(&frames_aborted_, __ATOMIC_ACQUIRE); }

 private:
  driver::IRegisterSpace& regs_;
  const ChipInfo& chip_;
  const WritebackInfo& info_;
  driver::ITimeSource& time_;
  bool armed_ = false;
  uint32_t frames_done_ = 0;
  uint32_t frames_aborted_ = 0;
};

// What a commit on the writeback CRTC did.
struct WritebackCommit {
  WritebackStatus status = WritebackStatus::Ok;
  bool completed_now = false;   // no job: the commit's completion is sent at once (10.7); else it comes with the engine's interrupt
};

class WritebackCrtc {
 public:
  WritebackCrtc(Hvs& hvs, Writeback& engine) : hvs_(hvs), engine_(engine) {}

  // The CRTC on `fifo` (assigned beforehand, 12.1) for a mode of this size, with the first commit's list head and job. Without a job nothing touches
  // the hardware yet (see the header comment).
  [[nodiscard]] WritebackCommit enable(uint32_t width, uint32_t height, uint8_t fifo, uint32_t list_head, const WritebackJob* job);
  // A frame: the new list head and, optionally, a job.
  [[nodiscard]] WritebackCommit commit(uint32_t list_head, const WritebackJob* job);
  // The engine's disable path, then the HVS channel (the encoder goes off before the CRTC). Returns the engine's status.
  WritebackStatus disable();

  bool enabled() const { return fifo_.has_value(); }
  bool channel_running() const { return channel_on_; }
  Optional<uint8_t> fifo() const { return fifo_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  // The newest list head committed (written to the hardware with the next job when the last commit had none).
  uint32_t list_head() const { return pending_head_; }
  Writeback& engine() { return engine_; }

 private:
  [[nodiscard]] WritebackCommit run(uint32_t list_head, const WritebackJob* job);

  Hvs& hvs_;
  Writeback& engine_;
  Optional<uint8_t> fifo_;
  uint32_t width_ = 0, height_ = 0;
  uint32_t pending_head_ = 0;
  bool channel_on_ = false;
};

}  // namespace hardware::vc4_display
