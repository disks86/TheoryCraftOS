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

// DisplayPort MST on a DDI (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.5):
//
//   dp_pbn / dp_mst_slots   the PBN of a stream and the time slots it takes on a link (64 per MTP, slot 0 kept for 8b/10b)
//   mst_allowed             where MST is offered (not eDP, not port A below 12, not port E below 11)
//   IntelDisplaySklMst      the streams of one port: the slot table, the sink's payload table (DPCD), the port brought up with the
//                           first stream and down with the last (IntelDisplaySklDpPort), and per stream the enable/disable order of
//                           12.5.5 (VFREQ, the ADL-P CHICKEN_MISC_3 workarounds, TRANS_DDI_FUNC_CTL, VRR, ACT, FEC, CHICKEN_TRANS
//                           FEC stall, TRANSCONF).
//
// The sink side is the DPCD payload table of the first branch device. Branch devices further down are reached with the DisplayPort
// sideband messages (ALLOCATE_PAYLOAD, ENUM_PATH_RESOURCES), which the document does not describe: see the status file's open gaps.
// Not synchronised: the port's streams belong to one commit at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"

namespace hardware::intel_display_skl {

// PBN of a stream: pixel clock (kHz) x bits per pixel (x16, so DSC's fractional bpp fits) with the 0.6 % margin of the DisplayPort
// standard, in units of 54/64 MB/s, rounded up; with FEC the FEC overhead is added.
[[nodiscard]] uint32_t dp_pbn(uint32_t pixel_clock_khz, uint32_t bpp_x16, bool fec);
// The time slots `pbn` needs on a link of `port_clock` x `lanes` (8b/10b or 128b/132b by the rate), rounded up. 0 for a link of no
// bandwidth.
[[nodiscard]] uint32_t dp_mst_slots(uint32_t pbn, uint32_t port_clock, uint8_t lanes);
[[nodiscard]] bool mst_allowed(const DisplayInfo& info, uint8_t port, DdiOutput output);
// The compressed bpp (1/16 units, whole bits) the 72-bit DSC-to-DP interface carries on a 128b/132b link below version 20 (12.5.5):
// symbol clock (port_clock x 10 / 32) x 72 bits x the 128b/132b coding efficiency (96.71 %), over the pixel clock with 3 % overhead.
// 0 means no cap (8b/10b, version 20+, an uncompressed stream).
[[nodiscard]] uint32_t mst_dpt_max_bpp_x16(const DisplayInfo& info, uint32_t port_clock, uint32_t pixel_clock_khz, bool dsc);

// The per-stream steps other layers own.
class IMstStreamHooks {
 public:
  virtual bool trans_clock(uint8_t transcoder, bool on) = 0;      // TRANS_CLK_SEL
  virtual bool m_n(uint8_t transcoder, uint32_t slots) = 0;      // the transcoder's data M/N with TU = slots (12.1)
  virtual bool vrr(uint8_t transcoder, bool on) = 0;
  virtual bool transcoder_enable(uint8_t transcoder) = 0;        // TRANSCONF
  virtual void transcoder_disable(uint8_t transcoder) = 0;

 protected:
  IMstStreamHooks() = default;
  ~IMstStreamHooks() = default;
};

struct MstStream {
  uint8_t transcoder = kTranscoderA;
  uint32_t pixel_clock_khz = 0;
  uint32_t bpp_x16 = 24 * 16;
  uint8_t bpc = 8;
  bool hsync_high = false, vsync_high = false;
  uint32_t msa_misc = 0;
  bool dsc = false;   // the stream is DSC compressed (bpp_x16 is the compressed bpp): the 72-bit interface cap applies
};

enum class [[nodiscard]] MstStatus : uint8_t {
  Ok, NotAllowed, TooManyStreams, NoSlots, Busy, NotFound, Port, FuncCtl, Clock, MN, Payload, Act, SinkAct, Vrr, Fec, Transcoder, DscInterface,
};
const char* mst_status_name(MstStatus status);

class IntelDisplaySklMst {
 public:
  static constexpr uint32_t kMaxStreams = 4;

  // `port` is the DP enable sequence of the port; `config` the port's (link.mst set, func.transcoder = the master).
  IntelDisplaySklMst(driver::IRegisterSpace& registers, IntelDisplaySklDdi& ddi, IntelDisplaySklDpPort& port, IDpcdAux& aux, driver::ITimeSource& time,
                     const DisplayInfo& info)
      : r_(registers), ddi_(ddi), port_(port), aux_(aux), time_(time), info_(info) {}

  // A stream: the first one brings the port up (link training included) with `config`; then the stream is enabled in the order of
  // 12.5.5. On a failure the stream's steps are undone, and the port too when it was brought up for it.
  [[nodiscard]] MstStatus enable_stream(const DpPortConfig& config, const BufTransView& table, const SignalLevelRequest& levels, IDdiHooks& port_hooks,
                                        IPhyLevels* phy_levels, const MstStream& stream, IMstStreamHooks& hooks);
  // Disables a stream; the last one takes the port down.
  [[nodiscard]] MstStatus disable_stream(const DpPortConfig& config, IDdiHooks& port_hooks, uint8_t transcoder, IMstStreamHooks& hooks);

  uint32_t stream_count() const { return count_; }
  // The slots in use (bit n = slot n).
  uint64_t slot_mask() const { return slots_; }
  // The first slot and the count of a transcoder's stream; false when it has none.
  bool stream_slots(uint8_t transcoder, uint8_t* start, uint8_t* count) const;

 private:
  struct Active {
    uint8_t transcoder = 0xFF, vcpi = 0, start = 0, count = 0;
  };
  bool allocate(uint8_t count, uint8_t* start) const;
  void chicken_misc3(const DpPortConfig& config, uint8_t transcoder, bool on);
  void stream_off(const DpPortConfig& config, const Active& a, IMstStreamHooks& hooks, bool clear_func);

  driver::IRegisterSpace& r_;
  IntelDisplaySklDdi& ddi_;
  IntelDisplaySklDpPort& port_;
  IDpcdAux& aux_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  Active active_[kMaxStreams];
  uint32_t count_ = 0;
  uint64_t slots_ = 0;
};

}  // namespace hardware::intel_display_skl
