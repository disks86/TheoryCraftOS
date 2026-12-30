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

// Mode setting of an R600/R700 (docs/Hardware/AMD/R600R700.md 12 and 18 step 5): the AVIVO/DCE CRTCs, PLLs and encoders driven through
// the ATOM command tables with the sequences of RadeonKmsCore section 12 (AmdRadeonAtomCrtc, AmdRadeonAtomPll, AmdRadeonAtomEncoder,
// AmdRadeonScanout), plus what this document adds: the FMT bit-depth block of DCE3 (12.2) and the hot-plug pins (12.1).
//
// One mode set for one CRTC follows the order of RadeonKmsCore 12.6 and 12.10: encoder prepare (DIG pick, BIOS output lock, SelectCRTC_
// Source, FMT), CRTC prepare (lock, DPMS off), PLL choice (12.7) and programming (12.8), timing (SetCRTC_UsingDTDTiming, or SetCRTC_Timing
// with it before DCE3 as AmdRadeonAtomCrtc decides), the surface (12.6), overscan and scaler (12.9), the encoder's mode set, CRTC commit
// (DPMS on, unlock), encoder commit (DPMS on, output lock released), then the LUT (an identity ramp). Disabling a CRTC runs the encoder
// disable, CRTC DPMS off and the PLL off rule of 12.6.
//
// Detection: the EDID over the connector's DDC line (bit-banged, RadeonKmsCore 12.11; the module default of the reference driver), then,
// without an EDID, DAC load detection for an analog connector and the hot-plug pin for a digital one; an LVDS panel is present when the
// BIOS describes its native mode (LCD_Info). Modes come from the EDID (AmdR600Outputs), the panel's native mode, or the DMT fallback.
// A connector that shares its DDC pair through a router (12.11 "DDC router") has its DDC path selected before the read, and its
// clock/data path in the encoder prepare.
//
// DisplayPort and eDP (RadeonKmsCore 12.10, 12.12), and the DP bridges (Nutmeg, Travis): the hot-plug pin first (not for eDP, whose pin
// is panel power), the sink type from DPEncoderService, then for a DP or eDP sink its DPCD capabilities (and DPCD 0x00D) and the EDID over
// I2C-over-AUX through AmdR600DpAux; a passive DP-to-DVI/HDMI adapter is read over the DDC lines and driven as TMDS. Modes are checked
// with dp_mode_valid; the mode set takes the first link of dp_link_config, and the encoder's DPMS-on trains it (dp_train_link through
// the DIG encoder actions or DPEncoderService, AmdRadeonAtomDpTables). hotplug() re-detects the outputs on the pins of a hot-plug event
// and retrains a running link whose status is no longer good (dp_needs_retrain).
//
// External encoders: an output whose path goes through an external encoder or bridge runs ExternalEncoderControl with its enum id in
// the encoder sequences of RadeonKmsCore 12.10 (AmdRadeonAtomEncoder).
//
// HDMI with audio (12.3): with AmdR600Audio given, an HDMI sink runs in HDMI mode; the encoder's audio hooks route the HDMI block (on
// DCE3 the block of the DIG encoder, on DCE2 a free block with the encoder's stream: TMDSA, LVTMA, DVOA, DDIA), tell the block whether
// the sink takes audio, enable it and run the 12.3 mode set with the AVI infoframe of the mode; disable turns the block off again.
//
// Locking: every call takes the mode-set lock (thread context; the ATOM interpreter may sleep). crtc_from_object() takes no lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EdidAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Audio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Dp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Info.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Outputs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kCrtcCount = 2;            // D1 and D2 on every AVIVO chip
inline constexpr uint32_t kEdidBytes = 512;          // the base block and three extensions (i2c_edid::kMaxExtensions)
inline constexpr uint32_t kSingleLinkKhz = 165000;   // TMDS single link (RadeonKmsCore 12.10)
inline constexpr uint32_t kScanoutPitchAlign = 64;   // pixels: the 256-byte linear-aligned pitch of a 32-bit surface (9.4)

// What the BIOS says about the display (AtomBios.md 12.11, 12.12, 15.3), read once at start.
struct AmdR600KmsConfig {
  amd_radeon::PllLimits pixel_pll;      // the pixel PLLs' limits (FirmwareInfo) with the AVIVO divider ranges
  uint32_t max_pixel_clock_khz = 400000;
  bool gpu_backlight = false;           // ATOM_BIOS_INFO_BL_CONTROLLED_BY_GPU
  bool has_panel = false;               // LCD_Info describes an LVDS panel
  AmdR600Mode panel_mode;               // its native mode
  uint8_t lcd_misc = 0;                 // ucLVDS_Misc
  bool panel_ss = false;                // the panel's spread spectrum (PPLL_SS_Info entry ucSS_Id)
  amd_radeon::RadeonSpreadSpectrum panel_spread;
};

enum class AmdR600KmsStatus : uint8_t {
  Ok,
  BadOutput,      // no such output
  BadCrtc,        // no such CRTC
  BadMode,        // the mode is not one the output can drive (check_mode)
  Unsupported,    // an output this layer cannot drive: a DisplayPort link without an AUX transport or a DDC record
  NoEncoder,      // the output has no encoder for the sink (an analog sink on a digital-only connector, ...)
  NoPll,          // no pixel PLL is free (12.7)
  AtomFailed,     // a command table failed or is missing
  BadSurface,     // the frame buffer does not fit the scan-out rules (12.6)
  NoLink,         // DisplayPort: the sink gave no capabilities, or no link configuration carries the mode
  LinkFailed,     // DisplayPort: link training failed (the CRTC is left off)
};
const char* kms_status_name(AmdR600KmsStatus status);

enum class AmdR600ModeCheck : uint8_t { Ok, Invalid, ClockHigh, TooLarge, NotPanelMode };

// The scan-out buffer: a linear 32-bit XRGB surface at a GPU (MC) address.
struct AmdR600Framebuffer {
  uint64_t address = 0;
  uint32_t width = 0, height = 0, pitch_pixels = 0;
};

// What the mode setter uses besides the tables. Both may be null: DisplayPort outputs are then Unsupported, HDMI sinks run in DVI mode.
struct AmdR600KmsServices {
  IAmdR600AuxTransport* aux = nullptr;   // ProcessAuxChannelTransaction (AmdR600AtomAuxTransport)
  AmdR600Audio* audio = nullptr;         // the HDMI blocks (12.3)
};

inline constexpr uint32_t kNoAudioBlock = 0xFFFFFFFFu;

// Reads the display facts of the BIOS. False when FirmwareInfo is missing or not a legacy revision (mode setting is then impossible).
[[nodiscard]] bool read_kms_config(const amd_atom::AmdAtomImage& image, AmdR600KmsConfig* out);

class AmdR600Kms final : public IAmdR600CrtcObjects {
 public:
  // KMS object ids of the CRTCs (section 17 CRTC_FROM_ID): kCrtcObjectBase + index.
  static constexpr uint32_t kCrtcObjectBase = 1;

  // Everything must outlive the object. `outputs` is copied.
  AmdR600Kms(AmdR600Mmio& mmio, amd_radeon::IAmdRadeonAtomRunner& runner, allocators::IAllocator& allocator, const AmdR600Outputs& outputs,
             const AmdR600KmsConfig& config, const AmdR600KmsServices& services = AmdR600KmsServices());
  ~AmdR600Kms();
  AmdR600Kms(const AmdR600Kms&) = delete;
  AmdR600Kms& operator=(const AmdR600Kms&) = delete;

  // Driver start and resume (RadeonKmsCore 7.5, 12.10): the BIOS scratch start-up values and the transmitter INIT of every DIG encoder.
  void initialize();

  uint32_t output_count() const { return outputs_.count; }
  const AmdR600Output& output(uint32_t index) const { return outputs_.outputs[index < outputs_.count ? index : 0]; }

  // Detection (see the header). Returns whether a sink is there; the EDID, if any, is kept for the mode list.
  bool detect(uint32_t output);
  bool connected(uint32_t output) const;
  bool digital_sink(uint32_t output) const;
  // The kept EDID: copies at most out.size() bytes and returns the EDID's length (0: none).
  uint32_t copy_edid(uint32_t output, ByteView out) const;
  // The modes the output can drive for its sink (EDID, panel or fallback), each passing check_mode; returns how many.
  uint32_t modes(uint32_t output, ArrayView<AmdR600Mode> out) const;
  AmdR600ModeCheck check_mode(uint32_t output, const AmdR600Mode& mode) const;

  [[nodiscard]] AmdR600KmsStatus set_mode(uint32_t output, uint32_t crtc, const AmdR600Mode& mode, const AmdR600Framebuffer& fb);
  [[nodiscard]] AmdR600KmsStatus disable(uint32_t crtc);
  // 12.2: a page flip of a running CRTC to another surface of the same size (vertical-blank synchronised).
  [[nodiscard]] AmdR600KmsStatus flip(uint32_t crtc, uint64_t address);

  // DisplayPort: the sink's capabilities as detection read them (valid false when the output has no DP sink).
  Dpcd::Capabilities dp_capabilities(uint32_t output) const;
  // The link a running CRTC's DisplayPort output was trained to (lanes 0: none).
  amd_radeon::RadeonDpLink dp_link(uint32_t crtc) const;
  // The running CRTC's output is in HDMI mode, and the HDMI block it uses (kNoAudioBlock when none).
  bool hdmi_mode(uint32_t crtc) const;
  uint32_t audio_block(uint32_t crtc) const;
  // The last answer of the HDMI block (Ok when nothing failed).
  AmdR600AudioStatus last_audio_status() const;

  // 12.1 hot plug: the pins of the outputs that are not panels are enabled with their polarity and the interrupt references taken in
  // `irq`; disable_hotplug() gives them back (the destructor does too, so `irq` must outlive this object while enabled).
  void enable_hotplug(amd_radeon::AmdRadeonIrq& irq);
  void disable_hotplug();
  uint32_t hotplug_pins() const;
  // The hot-plug work (IAmdRadeonIrqEvents::hotplug): every output on `pins` (bit per pin) is detected again, and a running DisplayPort
  // link on them that lost its status is retrained. Returns the outputs (bit per index) whose connection changed.
  uint32_t hotplug(uint32_t pins);
  // 12.12: the link status of the CRTC's DisplayPort output read from the sink, the link retrained when it is no longer good. Ok for a
  // CRTC that runs no DisplayPort output or whose link is good.
  [[nodiscard]] AmdR600KmsStatus check_link(uint32_t crtc);

  bool crtc_enabled(uint32_t crtc) const;
  uint32_t crtc_output(uint32_t crtc) const;   // the output a running CRTC drives (kMaxOutputs when off)
  // The AtomCall of the step that failed last (Ok when none), for the status text.
  amd_radeon::AtomCall last_atom_error() const { return last_atom_; }

  bool crtc_from_object(uint32_t object_id, uint32_t* index) override;

 private:
  struct Sink {
    bool connected = false, digital = false, hdmi = false, audio = false;
    bool dp = false;                 // a DisplayPort or eDP sink answered over AUX (caps valid)
    uint8_t dp_sink_type = 0;        // CONNECTOR_OBJECT_ID_* of the sink (DP connectors)
    uint8_t edp_config_cap = 0;      // DPCD 0x00D
    Dpcd::Capabilities caps;
    EdidAudio::Info audio_info;
    uint32_t edid_bytes = 0;
    uint8_t edid[kEdidBytes] = {};
  };
  struct Crtc {
    bool enabled = false;
    uint32_t output = kMaxOutputs;
    amd_radeon::RadeonPll pll = amd_radeon::RadeonPll::None;
    AmdR600Mode mode;
    AmdR600Framebuffer fb;
    amd_radeon::AtomEncoderState encoder;
    amd_radeon::RadeonDpLink link;
    uint32_t audio_block = kNoAudioBlock;
    AmdR600HdmiStream stream = AmdR600HdmiStream::Tmdsa;
  };
  // What the audio hooks do for one CRTC (12.3).
  struct AudioPlan {
    bool on = false;
    uint32_t block = kNoAudioBlock;
    AmdR600HdmiStream stream = AmdR600HdmiStream::Tmdsa;
    bool sink_audio = false;
    uint8_t avi[17] = {};
    AmdR600AudioMode mode;
  };
  class Hooks final : public amd_radeon::IAmdRadeonEncoderHooks {
   public:
    Hooks(AmdR600Kms& kms, uint32_t output, IDpcdAux* aux, const amd_radeon::DpTrainRequest* train, AudioPlan* audio)
        : kms_(kms), output_(output), aux_(aux), train_(train), audio_(audio) {}
    bool hpd_sense(uint8_t hpd) override;
    IDpcdAux* dpcd() override { return aux_; }
    bool train_link(amd_radeon::IAmdRadeonDpTables& tables) override;
    void program_fmt(const amd_radeon::AtomEncoderState& state) override;
    bool select_router_port() override;
    void audio_dpms(bool on) override;
    void audio_mode_set() override;
    void hdmi_disable() override;
    bool link_failed() const { return link_failed_; }

   private:
    AmdR600Kms& kms_;
    uint32_t output_;
    IDpcdAux* aux_;
    const amd_radeon::DpTrainRequest* train_;
    AudioPlan* audio_;
    bool link_failed_ = false;
  };

  [[nodiscard]] AmdR600KmsStatus build_encoder(uint32_t output, uint32_t crtc, const AmdR600Mode& mode, amd_radeon::RadeonPll pll,
                                               amd_radeon::AtomEncoderState* out, amd_radeon::RadeonDpLink* link) const;
  [[nodiscard]] AmdR600KmsStatus disable_locked(uint32_t crtc);
  [[nodiscard]] AmdR600KmsStatus atom_fail(amd_radeon::AtomCall call);
  [[nodiscard]] AmdR600KmsStatus check_link_locked(uint32_t crtc);
  uint32_t others(uint32_t crtc, amd_radeon::PllUser* out) const;
  AmdR600ModeCheck check_locked(uint32_t output, const AmdR600Mode& mode) const;
  void load_identity_lut(uint32_t crtc);
  // The output's AUX channel in `slot` (null when it has no DisplayPort link, no DDC record or there is no transport).
  IDpcdAux* aux_for(uint32_t output, Optional<AmdR600DpAux>& slot) const;
  bool can_reach_dp(const AmdR600Output& o) const { return services_.aux != nullptr && o.has_ddc; }
  void detect_dp(uint32_t output, Sink& sink);
  [[nodiscard]] bool read_edid(II2cBus& bus, Sink& sink);
  [[nodiscard]] bool select_router(const AmdR600Output& o, bool clock_data_path);
  amd_radeon::DpTrainRequest train_request(const Sink& sink, const amd_radeon::AtomEncoderState& state, const amd_radeon::RadeonDpLink& link);
  void plan_audio(uint32_t output, uint32_t crtc, const AmdR600Mode& mode, const amd_radeon::AtomEncoderState& state, AudioPlan* plan) const;
  void note_audio(AmdR600AudioStatus status) {
    if (status != AmdR600AudioStatus::Ok) [[unlikely]] last_audio_ = status;
  }

  AmdR600Mmio& mmio_;
  amd_radeon::IAmdRadeonAtomRunner& runner_;
  allocators::IAllocator& allocator_;
  AmdR600Outputs outputs_;
  AmdR600KmsConfig config_;
  amd_radeon::AmdRadeonBiosScratch scratch_;
  amd_radeon::AmdRadeonAtomCrtc atom_crtc_;
  amd_radeon::AmdRadeonAtomEncoder encoder_;
  amd_radeon::AmdRadeonDigBlocks digs_;
  amd_radeon::AmdRadeonI2cDevice i2c_;
  amd_radeon::AmdRadeonScanoutShared scanout_shared_;
  amd_radeon::AmdRadeonScanout scanout0_, scanout1_;
  mutable kernel::Mutex lock_;
  Sink sinks_[kMaxOutputs];
  Crtc crtcs_[kCrtcCount];
  amd_radeon::AtomCall last_atom_ = amd_radeon::AtomCall::Ok;
  AmdR600AudioStatus last_audio_ = AmdR600AudioStatus::Ok;
  AmdR600KmsServices services_;
  amd_radeon::AmdRadeonIrq* hotplug_irq_ = nullptr;   // taken under lock_; the get/put calls run outside it
  uint32_t hotplug_pins_ = 0;
};

}  // namespace hardware::amd_r600
