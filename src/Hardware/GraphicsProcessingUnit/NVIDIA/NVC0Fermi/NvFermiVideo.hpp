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

// Video decoding on the Fermi video engines (status file L2; docs/Hardware/Nvidia/NVC0Fermi.Video.md, NVE0Kepler.Video.md 3-9), on a
// driving NvFermiDevice whose MSVLD, MSPDEC and MSPPP run NVIDIA's firmware (13.3, L1):
//
//   - NvFermiVdEngine: the hardware of one decoding session. One channel (Video.md 3) with the engine contexts of the three engines
//     (13.3), the objects bound on subchannels 5, 6 and 7 and the codec selected (NvFermiVp setup); the buffers of Kepler 4 in VRAM, each
//     its own block mapped into the channel with kind 0xfe (the CPU-written ones, and the output surfaces, also into BAR1 with the same
//     kind through the owner's window); on VP4 the codec's vuc microcode in its 16 KiB buffer. Per picture: the bitstream and parameters
//     written through BAR1 into the bitstream buffer of the frame's parity (two in rotation, as the intermediate buffers), the BAR flush,
//     then one submission carrying BSP, VP and PPP, each stage releasing a semaphore in the fence page that the next stage's host acquire
//     (SEMAPHOREA-D, ACQ_GEQ: 10.10) waits for, so the order does not depend on the puller rule envytools leaves unverified (Video.md 3).
//     The CPU waits for the channel's fence, checks the three semaphores and the status area (Kepler 7), and reads the NV12 picture out
//     of the two field layers PPP wrote (block linear through a kinded BAR1 mapping: the plain GOB layout of 9.4). A bitstream that does
//     not fit grows the bitstream buffers in 1 MiB steps (and the intermediate buffers with them).
//   - NvFermiVideoCodec: the hardware::IVideoCodecDevice of the instance. It offers H.264, VC-1 and MPEG-1/2 when all three engines are
//     up and, on VP4 (GF100-GF116), the codec's vuc file is found through the firmware source (Video.md 2) and passes its checks; VP5
//     (GF117, GF119) needs none. The sessions are in NvFermiVideoSessions.hpp.
//   - Hardware slots: a reference slot (Kepler 4) holds a picture only while it is a reference; every decoded picture is read back to the
//     CPU at once, so pictures waiting for display order take no slot.
//
// Lifetime: the codec device belongs to the instance; sessions belong to their callers and keep the shared state alive. detach() (the
// instance's stop and suspend) closes every open session's channel and memory while the device still drives and cuts the sessions off:
// their later calls fail (Invalid) and they keep only their CPU memory.
//
// Threads: each session is used by one caller at a time; sessions of different callers may run at once (each has its own channel). The
// shared state (BAR1 range, the list of open engines, the device pointer) is under one mutex, which a session holds for each call into the
// device; NvFermiDevice::wait_fence drops the device's own lock while it waits.
// x86-64 only: the media codecs (src/Hardware/VideoCodec) are linked into the x86-64 kernel alone, so on the other images these files
// are empty and the instance offers no video_codec() (status file: integration requests).
#pragma once

#if defined(__x86_64__)
#define NVF_VIDEO_CODEC 1
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBar1Window.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVp.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_fermi {

// The three video engines: their engine-context bits for NvFermiChannelConfig::engines and their bits in NvFermiEnginesUp::video.
inline constexpr uint8_t kNvfVdChannelEngines = (1u << static_cast<uint8_t>(NvFermiFalconId::Msvld)) |
                                                (1u << static_cast<uint8_t>(NvFermiFalconId::Mspdec)) |
                                                (1u << static_cast<uint8_t>(NvFermiFalconId::Msppp));
inline constexpr uint8_t kNvfVdEnginesUp = 7;
// The fence page: BSP's semaphore at +0x00, VP's at +0x10, PPP's at +0x20 (the offsets of Video.md 3's fence check).
inline constexpr uint32_t kNvfVdFenceBsp = 0x00;
inline constexpr uint32_t kNvfVdFenceVp = 0x10;
inline constexpr uint32_t kNvfVdFencePpp = 0x20;
inline constexpr uint32_t kNvfVdMaxSessions = 8;

enum class NvFermiVdFailure : uint8_t {
  None = 0,
  Detached,       // the codec device was detached (the instance stopped or suspended)
  NotOpen,
  BadArgument,    // a picture the protocol builders refuse (NvFermiVp)
  OutOfMemory,    // VRAM, BAR1, address space or host memory
  GpuFailed,      // a submission refused, a fence that did not come, a killed channel, a semaphore not written: the engine is lost
  Unsupported,    // the engines are not up, or the stream is beyond them
  DecodeError,    // the firmware reported an error for the picture (Kepler 7: VP status above 1); the engine stays usable
};
const char* nvf_vd_failure_name(NvFermiVdFailure failure);

// What the sessions share: the device, the BAR1 window and range, the engines that are open. Held by a SharedPointer.
class NvFermiVdShared {
 public:
  NvFermiVdShared(NvFermiDevice& device, INvFermiBar1Window& window) : device_(&device), window_(&window) {}
  kernel::Mutex& lock() { return lock_; }
  // Under lock(): the device, null once detached.
  NvFermiDevice* device() const { return device_; }
  INvFermiBar1Window& window() { return *window_; }
  RangeAllocator<64>& bar1() { return bar1_; }
  uint64_t wait_us() const { return wait_us_; }
  [[nodiscard]] bool configure(uint64_t bar1_start, uint64_t bar1_bytes, uint64_t wait_us, uint32_t max_sessions);
  uint32_t max_sessions() const { return max_sessions_; }

 private:
  friend class NvFermiVideoCodec;
  friend class NvFermiVdEngine;
  kernel::Mutex lock_;
  NvFermiDevice* device_;
  INvFermiBar1Window* window_;
  RangeAllocator<64> bar1_;
  uint64_t wait_us_ = 2'000'000;
  uint32_t max_sessions_ = kNvfVdMaxSessions;
  class NvFermiVdEngine* open_[kNvfVdMaxSessions] = {};
};

// A buffer of the decoder: its VRAM block, its channel mapping and (cpu) its BAR1 mapping.
struct NvFermiVdArea {
  nv_memfifo::NvMemFifoVramBlock block;
  bool allocated = false;
  uint64_t bytes = 0;
  uint64_t va = 0;
  NvFermiMapped gpu;
  bool gpu_mapped = false;
  uint64_t bar1 = 0;
  NvFermiMapped bar1_map;
  bool bar1_mapped = false;
  ByteView cpu;
};

// One picture for NvFermiVdEngine::decode. Exactly one of the parameter pointers is set (the session's codec).
struct NvFermiVdPicture {
  ArrayView<const ConstByteView> slices;   // the picture's data (H.264: one view per slice NAL, start codes added; others: as stored)
  bool add_start_codes = false;
  uint32_t slice_count = 1;                // the command word's count (H.264: the slices; the others 1)
  const NvFermiVpMpeg12Picture* mpeg12 = nullptr;
  const NvFermiVpVc1Picture* vc1 = nullptr;
  const NvFermiVpH264Picture* h264 = nullptr;
  uint8_t target_slot = 0;
  uint8_t ref_slots[kNvfVpMaxReferences] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                            0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  uint8_t vc1_pquant = 0;                  // PPP's 0x0400 (VC-1)
  bool mpeg2_frame_structure_4 = false;
};

class NvFermiVdEngine {
 public:
  explicit NvFermiVdEngine(SharedPointer<NvFermiVdShared> shared) : shared_(static_cast<SharedPointer<NvFermiVdShared>&&>(shared)) {}
  ~NvFermiVdEngine() { close(); }
  NvFermiVdEngine(const NvFermiVdEngine&) = delete;
  NvFermiVdEngine& operator=(const NvFermiVdEngine&) = delete;

  // The channel, the buffers and the setup of Video.md 3 for a stream of `width` x `height` with `max_references` slots. `ucode`: the
  // checked vuc image on VP4 (empty on VP5); `ucode_sizes` its fw_sizes word. False (failure() says why, nothing kept) when detached,
  // the engines are not up, the layout is refused, memory runs out or the setup does not run.
  [[nodiscard]] bool open(NvFermiVpCodec codec, uint32_t width, uint32_t height, uint32_t max_references, ConstByteView ucode,
                          uint32_t ucode_sizes);
  void close();
  bool is_open() const { return open_; }
  bool lost() const { return lost_; }
  // The codec device was detached (the instance stopped or suspended): nothing can open any more.
  bool detached() const;
  NvFermiVdFailure failure() const { return failure_; }
  const NvFermiVpLayout& layout() const { return layout_; }
  uint32_t sequence() const { return sequence_; }
  const NvFermiVpStatus& last_status() const { return status_; }
  uint32_t channel() const { return channel_; }
  uint64_t bitstream_bytes() const { return bits_[0].bytes; }

  // Decodes one picture into its target slot and converts it into the output surfaces. False: the picture was refused (BadArgument,
  // the engine is still usable), or the engine is lost (GpuFailed, Detached: every later call fails too).
  [[nodiscard]] bool decode(const NvFermiVdPicture& picture);
  // One row of the NV12 picture the last decode() converted: `plane` 0 luma (row `row` of the frame, bytes from column `x`), 1 the
  // interleaved CbCr (row `row` of the half-height chroma, bytes from byte `x`), `out.size()` bytes. False when nothing was decoded, the
  // engine is lost or the row leaves the picture.
  [[nodiscard]] bool read_row(uint32_t plane, uint32_t row, uint32_t x, ByteView out);

  // For the tests.
  uint64_t ref_va() const { return ref_.va; }
  uint64_t fence_va() const { return fence_.va; }
  uint64_t bitstream_va(uint32_t parity) const { return bits_[parity & 1].va; }
  uint64_t output_luma_va() const { return luma_.va; }
  uint64_t output_chroma_va() const { return chroma_.va; }
  const NvFermiVpOutputLayout& output_layout() const { return output_; }

 private:
  friend class NvFermiVideoCodec;   // detach() calls forget()
  // Under the shared lock.
  [[nodiscard]] bool fail(NvFermiVdFailure failure);
  [[nodiscard]] bool lose(NvFermiVdFailure failure);
  [[nodiscard]] bool allocate(uint64_t bytes, bool cpu, NvFermiVdArea& area);
  void release(NvFermiVdArea& area);
  [[nodiscard]] bool grow_bitstream(uint64_t stream_bytes);
  [[nodiscard]] bool submit_and_wait(ArrayView<const NvFermiPushMethod> methods);
  void close_locked();
  void forget();   // the device stopped: only the bookkeeping goes

  SharedPointer<NvFermiVdShared> shared_;
  bool open_ = false, lost_ = false, channel_live_ = false, registered_ = false;
  NvFermiVdFailure failure_ = NvFermiVdFailure::None;
  NvFermiVpCodec codec_ = NvFermiVpCodec::H264;
  NvFermiVpLayout layout_;
  NvFermiVpOutputLayout output_;
  uint32_t channel_ = 0;
  uint32_t sequence_ = 0;
  uint32_t ucode_sizes_ = 0;
  bool decoded_ = false;
  NvFermiVpStatus status_;
  NvFermiVdArea bits_[2], inter_[2], ref_, bitplane_, ucode_, luma_, chroma_, fence_;
  NvFermiVdArea* surface_of(uint32_t plane) { return plane == 0 ? &luma_ : &chroma_; }

  NvFermiPushMethod methods_[kNvfVpBspMaxMethods + kNvfVpVpMaxMethods + kNvfVpPppMaxMethods + 8];
  uint32_t words_[2 * (kNvfVpBspMaxMethods + kNvfVpVpMaxMethods + kNvfVpPppMaxMethods + 8)];
};

struct NvFermiVdConfig {
  uint64_t bar1_start = 0;          // the BAR1 range the sessions map their CPU buffers into (4 KiB aligned, outside the other users')
  uint64_t bar1_bytes = 0;
  uint64_t wait_us = 2'000'000;     // one picture's fence
  uint32_t max_sessions = kNvfVdMaxSessions;     // engines open at once (1 .. kNvfVdMaxSessions)
  driver::IFirmwareSource* firmware = nullptr;   // the VP4 vuc files (Video.md 2)
};

class NvFermiVideoCodec final : public IVideoCodecDevice {
 public:
  NvFermiVideoCodec(allocators::IAllocator& allocator, NvFermiDevice& device, INvFermiBar1Window& window);
  ~NvFermiVideoCodec() { detach(); }
  NvFermiVideoCodec(const NvFermiVideoCodec&) = delete;
  NvFermiVideoCodec& operator=(const NvFermiVideoCodec&) = delete;

  // Works out what can be offered: the three engines up, the generation, the vuc files on VP4. False (status() says why) when nothing
  // can be decoded on the engines; the device then offers nothing.
  [[nodiscard]] bool initialize(const NvFermiVdConfig& config);
  // Closes every open session's hardware and cuts the sessions off (the instance calls it before the device stops).
  void detach();
  const char* status() const { return status_; }

  // IHardware / IVideoCodecDevice. initialize() reports what initialize(config) found; shutdown() is detach().
  const char* name() const override { return "NVIDIA Fermi video decoder"; }
  bool initialize() override { return ready_; }
  void shutdown() override { detach(); }
  const VideoCodecInfo& info() const override { return info_; }
  UniquePointer<IVideoDecoder> create_decoder(const DecoderConfig& config) override;
  UniquePointer<IVideoEncoder> create_encoder(const EncoderConfig& config) override;
  const char* engine_summary() const override { return summary_; }
  const char* firmware_status() const override { return status_; }
  uint64_t gpu_memory_bytes() const override { return vram_bytes_; }

  // For the tests and sessions.
  NvFermiVideo generation() const { return generation_; }
  bool codec_ready(NvFermiVpCodec codec) const;
  ConstByteView ucode(NvFermiVpCodec codec) const;
  uint32_t ucode_sizes(NvFermiVpCodec codec) const;
  const SharedPointer<NvFermiVdShared>& shared() const { return shared_; }

 private:
  allocators::IAllocator& allocator_;
  NvFermiDevice& device_;
  SharedPointer<NvFermiVdShared> shared_;
  VideoCodecInfo info_;
  NvFermiVideo generation_ = NvFermiVideo::Vp4;
  bool ready_ = false;
  // VP4 microcode per family: MPEG-1/2, VC-1, H.264.
  ByteBuffer ucode_[3];
  uint32_t ucode_sizes_[3] = {};
  bool codec_ok_[3] = {};
  uint64_t vram_bytes_ = 0;
  const char* status_ = "not initialised";
  const char* summary_ = "";
};

}  // namespace hardware::nv_fermi

#endif  // defined(__x86_64__)
