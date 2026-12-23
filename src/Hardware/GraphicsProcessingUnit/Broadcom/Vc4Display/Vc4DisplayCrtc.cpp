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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayCrtc.hpp"

namespace hardware::vc4_display {

const char* crtc_status_name(CrtcStatus status) {
  switch (status) {
    case CrtcStatus::Ok: return "ok";
    case CrtcStatus::BadMode: return "mode refused by the pixel valve";
    case CrtcStatus::HvsRefused: return "HVS channel refused";
    case CrtcStatus::EncoderConfigure: return "encoder pre-configure failed";
    case CrtcStatus::EncoderEnable: return "encoder pre-enable failed";
    case CrtcStatus::EncoderPostEnable: return "encoder post-enable failed";
    case CrtcStatus::Busy: return "CRTC already enabled";
  }
  return "?";
}

const char* handover_name(Handover handover) {
  switch (handover) {
    case Handover::NotHdmi: return "not an HDMI pixel valve";
    case Handover::NotRunning: return "not running";
    case Handover::NoFifo: return "no FIFO connected";
    case Handover::PowerFailed: return "encoder could not be powered";
    case Handover::ShutDown: return "shut down";
  }
  return "?";
}

CrtcStatus Crtc::enable(const DisplayMode& mode, uint8_t fifo, uint32_t list_head) {
  if (fifo_) [[unlikely]] return CrtcStatus::Busy;
  const Encoder kind = encoder_.kind();
  if (pv_.check(mode, kind) != PvStatus::Ok) [[unlikely]] return CrtcStatus::BadMode;
  ChannelMode channel;
  channel.width = mode.hdisplay;
  channel.height = mode.vdisplay;
  channel.interlaced = mode.interlaced;

  // 1
  pv_.enable_vblank();
  // 2
  if (!hvs_.enable_channel(fifo, list_head, channel)) [[unlikely]] {
    pv_.disable_vblank();
    return CrtcStatus::HvsRefused;
  }
  // 3
  if (!encoder_.pre_configure(mode)) [[unlikely]] {
    (void)hvs_.disable_channel(fifo);
    pv_.disable_vblank();
    return CrtcStatus::EncoderConfigure;
  }
  // 4 (checked above, so it cannot refuse here), 5
  if (pv_.configure(mode, kind) != PvStatus::Ok) [[unlikely]] {
    encoder_.power_down();
    (void)hvs_.disable_channel(fifo);
    pv_.disable_vblank();
    return CrtcStatus::BadMode;
  }
  pv_.enable();
  // 6
  if (!encoder_.pre_enable(mode)) [[unlikely]] {
    encoder_.post_disable();
    pv_.reset();
    (void)hvs_.disable_channel(fifo);
    encoder_.power_down();
    pv_.disable_vblank();
    return CrtcStatus::EncoderEnable;
  }
  // 7
  pv_.video_on();
  // 8
  if (!encoder_.post_enable(mode)) [[unlikely]] {
    (void)run_disable(fifo);
    return CrtcStatus::EncoderPostEnable;
  }
  fifo_ = fifo;
  mode_ = mode;
  return CrtcStatus::Ok;
}

bool Crtc::run_disable(uint8_t fifo) {
  // 1, 2 (the 1 ms poll and the 20 ms wait)
  const bool video_stopped = pv_.video_off();
  // 3
  encoder_.post_disable();
  // 4
  pv_.reset();
  // 5
  (void)hvs_.disable_channel(fifo);
  // 6
  encoder_.power_down();
  // The vblank interrupt enabled by 12.4 step 1 goes off last, once nothing can raise it any more.
  pv_.disable_vblank();
  return video_stopped;
}

bool Crtc::disable() {
  if (!fifo_) return true;
  const uint8_t fifo = *fifo_;
  fifo_.reset();
  return run_disable(fifo);
}

Handover Crtc::take_over_from_firmware() {
  if (!pv_.info().hdmi_handover) return Handover::NotHdmi;
  if (!pv_.running_for_handover()) return Handover::NotRunning;
  const Optional<uint8_t> fifo = hvs_.fifo_of_output(pv_.info().hvs_output);
  if (!fifo) return Handover::NoFifo;
  if (!encoder_.take_over()) [[unlikely]] return Handover::PowerFailed;
  (void)run_disable(*fifo);
  return Handover::ShutDown;
}

}  // namespace hardware::vc4_display
