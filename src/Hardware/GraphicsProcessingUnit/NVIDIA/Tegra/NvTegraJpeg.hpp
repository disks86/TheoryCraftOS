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

// JPEG decoding on NVJPG through host1x (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.5, 3 "NVJPG class E7D0", 6), behind IVideoCodecDevice.
//
//  - nvjpg_parse: the marker structure of one JPEG file (ITU T.81 B.2): the frame header, the quantisation and Huffman tables in force at the scan,
//    the restart interval and where the entropy-coded data lies. It decides whether the engine is given the picture (sequential Huffman, 8-bit,
//    one component or three in one interleaved scan with the chroma at 1x1 and the luma at 1x1, 2x1, 1x2 or 2x2, 8-bit quantisers, tables the
//    engine's symbol table holds, up to 16384 x 16384). A file without a DHT segment uses the tables of T.81 K.3 (Motion JPEG, as the AVI
//    convention allows).
//  - nvjpg_picture_setup: nvjpg_drv_pic_param_s for a parsed picture and its output surface: the picture and MCU sizes, the sampling, the restart
//    interval, one block control, one pair of Huffman tables (MINCODE/VALPTR by code length, then the symbols) and one quantiser selector per
//    component, the quantisers of the four table slots, the plane strides and the position of the entropy-coded data. Every convention the
//    document leaves open (the enumerations, the table layouts, the packet info) is a gap in the status file ("NVJPG decode details").
//  - NvTegraJpegDecoder: the IVideoDecoder. Each packet is one picture: the file goes into the bitstream buffer as it is, the engine writes three
//    pitch-linear planes at the coded sampling into one surface, the CPU reads them back and brings the chroma to 4:2:0 (the average of each pair
//    or square of samples), and converts to the configured output. A file the engine is not given, or a picture that fails on the engine (no job,
//    a timeout, an error in nvjpg_dec_status), is decoded by the CPU decoder (JpegDecoder); a picture the engine reports damaged that the CPU
//    cannot decode either keeps the engine's (concealed) picture. Each packet that is a decodable JPEG gives its picture.
//  - NvTegraJpegDevice: one NVJPG engine as a video codec device (Motion JPEG decode). Encoding is not offered: the document's
//    nvjpg_drv_pic_param_s has no encoder part (status file, gap "NVJPG encode").
//
// Concurrency: as the NVDEC decoders (NvTegraVideo.hpp): a decoder is used by one thread at a time, the link serializes the engine, and the device
// may be shut down under live decoders, which then refuse every packet.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraJpegTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Hardware/VideoCodec/IVideoDecoder.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::nv_tegra {

// The sampling of a picture, as DEC_FRAME_PARAM_s.component, .stream_chroma_mode and PDMA_PIC_INFO_s.chroma_mode code it.
enum class NvTegraJpegSampling : uint8_t {
  Grey = 0,      // one component
  Yuv420 = 1,    // luma 2x2, chroma 1x1
  Yuv422H = 2,   // luma 2x1
  Yuv422V = 3,   // luma 1x2
  Yuv444 = 4,    // all 1x1
};
const char* nvjpg_sampling_name(NvTegraJpegSampling sampling);

enum class NvTegraJpegVerdict : uint8_t {
  Engine,    // the engine is given it: the picture is filled
  Cpu,       // a JPEG the engine is not given (progressive, 12-bit, arithmetic, several scans, other sampling, 16-bit quantisers, large tables, DNL)
  Invalid,   // not a JPEG this parser can follow (truncated headers, a segment that contradicts itself, no frame or no scan)
};

inline constexpr uint32_t kNvjpgMaxDimension = 16384;
inline constexpr uint32_t kNvjpgDcSymbols = 12, kNvjpgAcSymbols = 162;   // what one component's part of dec_huff_symbol holds (12 + 162 = 174)

struct NvTegraJpegHuffman {
  uint8_t counts[16] = {};                 // codes of length 1..16 (T.81 BITS)
  uint8_t symbols[kNvjpgAcSymbols] = {};   // HUFFVAL, in code order
  uint32_t symbol_count = 0;
};

struct NvTegraJpegComponent {
  uint8_t id = 0, h = 1, v = 1;   // h and v are the sampling inside the scan's MCU (1x1 for the only component of a grey picture)
  uint8_t quant = 0;              // Tq
  uint8_t dc = 0, ac = 0;         // Td and Ta of the scan
};

struct NvTegraJpegPicture {
  uint32_t width = 0, height = 0;
  uint32_t component_count = 0;   // 1 or 3
  NvTegraJpegComponent components[3];
  NvTegraJpegSampling sampling = NvTegraJpegSampling::Grey;
  uint32_t max_h = 1, max_v = 1;
  uint32_t mcu_width = 0, mcu_height = 0;   // MCUs across and down
  uint32_t restart_interval = 0;            // MCUs, 0 for none
  uint8_t quant[4][64] = {};                // the quantisers of each table slot in the order they are coded (zig-zag)
  NvTegraJpegHuffman dc[3], ac[3];          // the tables each component's scan selects, in component order
  uint64_t scan_offset = 0, scan_bytes = 0; // the entropy-coded data in the file (restart markers included, up to the EOI marker or the end)
};

[[nodiscard]] NvTegraJpegVerdict nvjpg_parse(ConstByteView file, NvTegraJpegPicture* picture);

// The canonical codes of a table (T.81 C.2, F.2.2.3): for length L (1..16) the first code of that length (also when none has it: the value the
// first would take) and the index of its first symbol. False when the table over-subscribes the code space.
struct NvTegraJpegCodes {
  uint32_t mincode[16] = {};
  uint32_t valptr[16] = {};
};
[[nodiscard]] bool nvjpg_codes(const NvTegraJpegHuffman& table, NvTegraJpegCodes* codes);

// The output surface: luma, then chroma U and V (absent for grey), pitch linear, each plane's pitch and start a multiple of 256 bytes, the planes
// padded to whole MCUs.
struct NvTegraJpegSurface {
  uint32_t luma_pitch = 0, luma_rows = 0;
  uint32_t chroma_pitch = 0, chroma_rows = 0;   // 0 for grey
  uint64_t chroma_u_offset = 0, chroma_v_offset = 0;
  uint64_t bytes = 0;
};
[[nodiscard]] Optional<NvTegraJpegSurface> nvjpg_surface(const NvTegraJpegPicture& picture);

// nvjpg_drv_pic_param_s (zeroed first). `bitstream_offset` is where the entropy-coded data starts in the bitstream buffer. False when `out` is
// smaller than the structure, a table over-subscribes its codes or a value does not fit its field.
[[nodiscard]] bool nvjpg_picture_setup(const NvTegraJpegPicture& picture, const NvTegraJpegSurface& surface, uint32_t bitstream_offset, ByteView out);

// SET_CONTROL_PARAMS: GPTIMER_ON (as the NVDEC programs set it).
uint32_t nvjpg_control_params();

struct NvTegraJpegStatus {
  uint32_t bytes_offset = 0, mcu_x = 0, mcu_y = 0, cycle_count = 0, error_status = 0;
  bool clean() const { return error_status == 0; }
};
[[nodiscard]] Optional<NvTegraJpegStatus> nvjpg_read_status(ConstByteView status);
// The name of an NVJPG error or interrupt code of cle7d0.h; null when it has none.
const char* nvjpg_error_name(uint32_t value);

struct NvTegraJpegStatistics {
  uint64_t pictures = 0;      // decoded by the engine
  uint64_t failed = 0;        // engine jobs that did not run or finish (the CPU decoded the picture)
  uint64_t damaged = 0;       // the engine reported an error (the CPU decoded the picture, or the engine's was kept)
  uint64_t cpu_pictures = 0;  // files the engine is not given
};

class NvTegraJpegDecoder final : public IVideoDecoder {
 public:
  NvTegraJpegDecoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config);
  NvTegraJpegDecoder(const NvTegraJpegDecoder&) = delete;
  NvTegraJpegDecoder& operator=(const NvTegraJpegDecoder&) = delete;

  // The session's hardware. False (and the decoder must not be used) when the configuration is not Motion JPEG or the engine, a channel, a
  // syncpoint or memory is not to be had; error() says which.
  [[nodiscard]] bool prepare();
  NvTegraNvdecSession::Error error() const { return error_; }

  VideoCodec codec() const override { return VideoCodec::Mjpeg; }
  SubmitResult submit(const VideoPacket& packet) override;
  bool receive(VideoFrame* frame) override;
  void flush() override {}
  void reset() override { pending_ = false; }
  VideoFormat output_format() const override;
  VideoCodecStatistics statistics() const override;

  const NvTegraJpegStatistics& engine_statistics() const { return engine_stats_; }
  const NvTegraJpegStatus& last_status() const { return last_status_; }
  const NvTegraNvdecSession& session() const { return session_; }

 private:
  enum class EngineResult : uint8_t { Decoded, Damaged, Failed };
  EngineResult decode_on_engine(ConstByteView file, const NvTegraJpegPicture& picture);
  [[nodiscard]] bool read_back(const NvTegraJpegPicture& picture, const NvTegraJpegSurface& surface, ConstByteView planes);
  [[nodiscard]] bool decode_on_cpu(ConstByteView file);

  DecoderConfig config_;
  NvTegraNvdecSession session_;
  NvTegraNvdecSession::Error error_ = NvTegraNvdecSession::Error::Closed;
  bool prepared_ = false;
  JpegDecoder cpu_;
  VideoFrameBuffer i420_;
  VideoFrameBuffer out_;
  NvTegraJpegPicture picture_;   // (the parse of the packet being decoded: kept off the stack)
  bool pending_ = false;
  int64_t pts_ = 0;
  uint32_t picture_index_ = 0;
  NvTegraJpegStatus last_status_;
  NvTegraJpegStatistics engine_stats_;
  VideoCodecStatistics stats_;
};

// One NVJPG engine as a video codec device.
class NvTegraJpegDevice final : public IVideoCodecDevice {
 public:
  NvTegraJpegDevice() = default;
  ~NvTegraJpegDevice() { shutdown(); }
  NvTegraJpegDevice(const NvTegraJpegDevice&) = delete;
  NvTegraJpegDevice& operator=(const NvTegraJpegDevice&) = delete;

  // False (nothing kept) when the configuration lacks host1x, its SoC or the allocator, does not name an NVJPG class, or memory ran out. The
  // configuration's setup size and status method are set here.
  [[nodiscard]] bool start(const NvTegraNvdecLink::Config& config);
  bool running() const { return link_ && link_->alive(); }
  uint32_t sessions() const { return link_ ? link_->sessions() : 0; }

  const char* name() const override { return "nv-tegra-nvjpg"; }
  bool initialize() override { return running(); }
  void shutdown() override;

  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_.c_str(); }
  const char* last_error() const { return last_error_; }

 private:
  SharedPointer<NvTegraNvdecLink> link_;
  allocators::IAllocator* allocator_ = nullptr;
  VideoCodecInfo info_;
  FixedString<64> summary_;
  const char* last_error_ = "";
};

}  // namespace hardware::nv_tegra
