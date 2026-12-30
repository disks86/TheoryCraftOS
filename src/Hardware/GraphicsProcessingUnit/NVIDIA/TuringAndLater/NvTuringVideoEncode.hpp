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

// NVENC and NVJPG of docs/Hardware/Nvidia/TuringAndLater.md 13.4: their methods and memory structures as NVIDIA publishes them
// (TuringAndLater.VideoMethods.md, TuringAndLater.VideoStructures.md). The common methods (SET_APPLICATION_ID, the watchdog, the
// completion semaphore, EXECUTE) are NvTuringVideoDecode's, which writes them for every video engine; this file adds what is
// particular to the two engines:
//
// - the per-picture setup structures of NVENC (`nvenc_h264_drv_pic_setup_s` 512 bytes, `nvenc_h265_drv_pic_setup_s` 1024,
//   `nvenc_av1_drv_pic_setup_s` 768) with the magic word of the firmware interface version (13.4: 0xc5b70006 NVENC 7.0, 0xc4b70006
//   7.2, 0xc7b70006 7.3, 0xc8b70006 8.0, 0xc9b70006 8.2; the firmware compares the upper 24 bits and rejects a mismatch with
//   ENC_ERROR_H264_BAD_MAGIC) and the gpTimer timeout, the NVJPG picture parameters (`nvjpg_drv_pic_param_s`, 4672 bytes);
// - every buffer-address method of the three NVENC classes and the two NVJPG classes, resolved per class: the same buffer sits at
//   different offsets in different classes (SET_UCODE_STATE 0x0000 on 0xc9b7 but 0x050c on 0xc5b7/0xc7b7; the VP9 buffers 0x04a8-
//   0x04c4 on 0xc9b7 but 0x0528-0x0548 before it; NVJPG's picture buffers single on 0xe7d0 and per core on 0xc9d1), and a buffer a
//   class does not have is refused;
// - SET_CONTROL_PARAMS, SET_PICTURE_INDEX and the multi-core methods (SET_TOTAL_CORE_NUM, SET_PER_CORE_SET_CORE_INDEX);
// - the status the engines write back: `nvenc_pic_stat_s` (the first member of `nvenc_stat_data_s`) and `nvjpg_dec_status` /
//   `nvjpg_enc_status` (32 bytes each), bounds-checked.
//
// What the document does not give, and this file therefore does not invent (status file, Open gaps): the order of methods of an
// encode and the sizes of its buffers (19: no open driver drives either engine), the CODEC_TYPE values of SET_CONTROL_PARAMS other
// than H264 = 3, and the unit of the buffer-address methods. The address methods are written as NVDEC's are (13.2: the GPU virtual
// address shifted right by 8, so 256-byte aligned and below 2^40), the convention the structures themselves use for their surface
// offsets ("in units of 256" in `nvenc_*_surface_cfg_s`) and the starting point 19 names for settling the sequence on hardware.
//
// The builders append a whole group of methods or nothing (NvTuringPushGroup). Pure functions of their arguments.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

// ---- NVENC ----

enum class NvTuringNvencCodec : uint8_t { H264, H265, Av1 };

// The firmware interface versions 13.4 names, oldest first.
enum class NvTuringNvencInterface : uint8_t { V7_0, V7_2, V7_3, V8_0, V8_2 };

// The magic word of the interface version (13.4).
[[nodiscard]] uint32_t nv_turing_nvenc_magic(NvTuringNvencInterface interface);
// The firmware's test: the upper 24 bits of `magic` are those of the interface version (the low byte is a compatible revision).
[[nodiscard]] bool nv_turing_nvenc_magic_accepted(uint32_t magic, NvTuringNvencInterface interface);

// The size in bytes of the codec's setup structure: 512 (H.264), 1024 (H.265), 768 (AV1).
[[nodiscard]] uint32_t nv_turing_nvenc_setup_bytes(NvTuringNvencCodec codec);
// SET_APPLICATION_ID of the codec: NVENC_H264 1, NVENC_H265 3, NVENC_AV1 7.
[[nodiscard]] uint32_t nv_turing_nvenc_application(NvTuringNvencCodec codec);

// Starts a setup structure: `words` (exactly the codec's size) zeroed, the magic word at offset 0 and gpTimer_timeout_val (0x1fc for
// H.264, 0x30c for H.265, 0x2f8 for AV1). The timeout must not be 0 (a hung encode would never time out). False, the words zeroed when
// their size is right, for a view of another size or a zero timeout.
[[nodiscard]] bool nv_turing_nvenc_setup_begin(ArrayView<uint32_t> words, NvTuringNvencCodec codec, NvTuringNvencInterface interface,
                                               uint32_t gptimer_timeout);

// What the firmware checks before it uses a setup structure: the size and the magic word of the interface it runs.
[[nodiscard]] bool nv_turing_nvenc_setup_accepted(ArrayView<const uint32_t> words, NvTuringNvencCodec codec, NvTuringNvencInterface interface);

// The buffers the NVENC address methods point at (VideoMethods companion, NVENC, 0x0000 and 0x0400 to 0x077c). `index` selects a
// reference picture (RefLuma, RefChroma: 0 to 15) or a core (the PerCore* buffers: 0 to kNvTuringNvencMaxCores - 1); 0 otherwise.
enum class NvTuringNvencBuffer : uint8_t {
  RefLuma,               // SET_IN_REF_PIC<i>_LUMA              all
  RefChroma,             // SET_IN_REF_PIC<i>_CHROMA            all
  Av1ProbabilityIn,      // SET_IN_AV1_PROBABILITY_DATA         0xc9b7
  Av1ProbabilityOut,     // SET_OUT_AV1_PROBABILITY_DATA        0xc9b7
  EntropyAboveCtx,       // SET_IOENTROPY_ABOVE_CTX_DATA        0xc9b7
  EntropyAboveMv,        // SET_IOENTROPY_ABOVE_MV_DATA         0xc9b7
  DeblockTopRow,         // SET_IODEBLOCK_TOPROW                0xc9b7
  DeblockLeftColumn,     // SET_IODEBLOCK_LEFTCOLUMN            0xc9b7
  CdefLeftColumn,        // SET_IOCDEF_LEFTCOLUMN               0xc9b7
  LrLeftColumn,          // SET_IOLR_LEFTCOLUMN                 0xc9b7
  SsimRdoInputDenorm,    // SET_IN_SSIMRDO_INPUT_DENORM         0xc9b7
  SsimRdoOutputDenorm,   // SET_IN_SSIMRDO_OUTPUT_DENORM        0xc9b7
  Vp9Probability,        // SET_IN_VP9_PROBABILITY_DATA         0x04a8 on 0xc9b7, 0x0528 on 0xc5b7/0xc7b7
  Vp9CurTemporal,        // SET_IN_VP9_CUR_TEMPORAL_DATA        0x04ac / 0x052c
  Vp9RefTemporal,        // SET_IN_VP9_REF_TEMPORAL_DATA        0x04b0 / 0x0530
  Vp9CombinedLine,       // SET_IN_VP9_COMBINEDLINE_BUF         0x04b4 / 0x0534
  Vp9FilterLine,         // SET_IN_VP9_FILTERLINE_BUF           0x04b8 / 0x0538
  Vp9FilterColLine,      // SET_IN_VP9_FILTERCOLLINE_BUF        0x04bc / 0x053c
  Vp9MocompLuma,         // SET_IN_VP9_MOCOMP_PIC_LUMA          0x04c0 / 0x0544
  Vp9MocompChroma,       // SET_IN_VP9_MOCOMP_PIC_CHROMA        0x04c4 / 0x0548
  PerCoreBitstream,      // SET_PER_CORE_SET_OUT_BITSTREAM(i)   0xc9b7
  PerCoreVp9Counter,     // SET_PER_CORE_SET_OUT_VP9_COUNTER_DATA(i) 0xc9b7
  PerCoreTileData,       // SET_PER_CORE_SET_IN_TILE_DATA(i)    0xc9b7
  Vp8RefLastLuma,        // SET_IN_REF_PIC_LAST_LUMA            0xc5b7, 0xc7b7
  Vp8RefGoldenLuma,      // SET_IN_REF_PIC_GOLDEN_LUMA          0xc5b7, 0xc7b7
  Vp8RefAltrefLuma,      // SET_IN_REF_PIC_ALTREF_LUMA          0xc5b7, 0xc7b7
  Vp8RefLastChroma,      // SET_IN_REF_PIC_LAST_CHROMA          0xc5b7, 0xc7b7
  Vp8RefGoldenChroma,    // SET_IN_REF_PIC_GOLDEN_CHROMA        0xc5b7, 0xc7b7
  Vp8RefAltrefChroma,    // SET_IN_REF_PIC_ALTREF_CHROMA        0xc5b7, 0xc7b7
  Vp8EncStatus,          // SET_IO_VP8_ENC_STATUS               0xc5b7, 0xc7b7
  BitstreamResidual,     // SET_OUT_BITSTREAM_RES               0xc5b7, 0xc7b7
  Vp9CounterData,        // SET_OUT_VP9_COUNTER_DATA            0xc5b7, 0xc7b7
  UcodeState,            // SET_UCODE_STATE                     0x0000 on 0xc9b7, 0x050c on 0xc5b7/0xc7b7
  EncryptParams,         // SET_OUT_ENCRYPT_PARAMS              0xc7b7, 0xc9b7
  RcData,                // SET_IN_RCDATA                       all
  PictureSetup,          // SET_IN_DRV_PIC_SETUP                all
  CeaHints,              // SET_IN_CEAHINTS_DATA                all
  EncodeStatus,          // SET_OUT_ENC_STATUS                  all
  Bitstream,             // SET_OUT_BITSTREAM                   all
  History,               // SET_IOHISTORY                       all
  RcProcess,             // SET_IO_RC_PROCESS                   all
  ColocIn,               // SET_IN_COLOC_DATA                   all
  ColocOut,              // SET_OUT_COLOC_DATA                  all
  OutRefLuma,            // SET_OUT_REF_PIC_LUMA                all
  CurrentPicture,        // SET_IN_CUR_PIC                      all
  MepredIn,              // SET_IN_MEPRED_DATA                  all
  MepredOut,             // SET_OUT_MEPRED_DATA                 all
  CurrentChromaU,        // SET_IN_CUR_PIC_CHROMA_U             all
  CurrentChromaV,        // SET_IN_CUR_PIC_CHROMA_V             all
  QpMap,                 // SET_IN_QP_MAP                       all
  OutRefChroma,          // SET_OUT_REF_PIC_CHROMA              all
  PartitionBuffer,       // SET_IN_PARTITION_BUF                all
  CurPic1TaskStatus,     // SET_IN_CUR_PIC1_TASK_STATUS 0x0758  0xc5b7
  CurPic2TaskStatus,     // SET_IN_CUR_PIC2_TASK_STATUS 0x075c  0xc5b7
  CurPicTaskStatus,      // SET_IN_CUR_PIC_TASK_STATUS  0x0758  0xc7b7, 0xc9b7
  RefPicTaskStatus,      // SET_IN_REF_PIC_TASK_STATUS  0x075c  0xc7b7, 0xc9b7
  OutTaskStatus,         // SET_OUT_TASK_STATUS                 all
  MvHintsTaskStatus,     // SET_IN_MV_HINTS_TASK_STATUS         all
  OutScaleRefLuma,       // SET_OUT_SCALE_REF_PIC_LUMA          0xc7b7, 0xc9b7
  OutScaleRefChroma,     // SET_OUT_SCALE_REF_PIC_CHROMA        0xc7b7, 0xc9b7
  OfsErrorPropagation,   // SET_IO_OFS_ERROR_PROPAGATION        0xc7b7, 0xc9b7
  DebugStatus,           // SET_IO_DEBUG_STATUS                 0xc9b7
  LambdaMap,             // SET_IN_LAMBDA_MAP                   0xc9b7
  HybridResult,          // SET_OUT_HYBRID_RES                  0xc9b7
};

inline constexpr uint32_t kNvTuringNvencReferences = 16;
// The per-core arrays of 0xc9b7: four cores, the NVENC instance limit of 13.1 (GB100, GB202).
inline constexpr uint32_t kNvTuringNvencMaxCores = 4;

// The method offset of a buffer on an NVENC class; false when the class (or the index) does not have it.
[[nodiscard]] bool nv_turing_nvenc_buffer_method(uint16_t nvenc_class, NvTuringNvencBuffer buffer, uint32_t index, uint32_t* method);

struct NvTuringNvencBinding {
  NvTuringNvencBuffer buffer = NvTuringNvencBuffer::PictureSetup;
  uint32_t index = 0;
  uint64_t address = 0;   // 256-byte aligned, below 2^40
};
// One method per binding, in the given order, as one group on subchannel 4. False (nothing appended) for a class outside the
// companion, a buffer the class does not have, an address that is not 256-byte aligned or not below 2^40, or no bindings.
[[nodiscard]] bool nv_turing_nvenc_bind(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvenc_class,
                                        ArrayView<const NvTuringNvencBinding> bindings);

// SET_CONTROL_PARAMS. CODEC_TYPE is written for H.264 only (3, the one value the class headers name); H.265 and AV1 are refused
// (status file, Open gaps). `rate_control_mode` is RCMODE (bits 31:24; CONSTQP = 0 is the one named value).
struct NvTuringNvencControl {
  NvTuringNvencCodec codec = NvTuringNvencCodec::H264;
  bool top_level = false;           // TOPLEVEL
  bool force_out_picture = false;   // FORCE_OUT_PIC
  bool force_out_coloc = false;     // FORCE_OUT_COL
  bool motion_estimation_only = false;   // MEONLY
  bool slice_statistics = false;    // SLICE_STAT_ON
  bool gptimer = true;              // GPTIMER_ON: the timeout of the setup structure applies
  bool stop_probability_update = false;  // STOP_PROB_UPDATE
  bool dump_cycle_count = false;    // DUMP_CYCLE_COUNT
  bool mpec_statistics = false;     // MPEC_STAT_ON
  bool debug_mode = false;          // DEBUG_MODE
  uint32_t subframe_mode = 0;       // SUBFRAME_MODE: NONE 0, SLICE_FLUSH 1, SLICE_OFFSETS_WITHOUT_FLUSH 2, SLICE_OFFSETS_WITH_FLUSH 3
  bool rc_statistics_write = false; // RCSTAT_WRITE
  bool rc_statistics_read = false;  // RCSTAT_READ
  bool encrypt = false;             // ENCRYPT_ON
  uint32_t rate_control_mode = 0;   // RCMODE, 0 to 255
};
[[nodiscard]] bool nv_turing_nvenc_control(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvenc_class, const NvTuringNvencControl& control);

// SET_PICTURE_INDEX.
[[nodiscard]] bool nv_turing_nvenc_picture_index(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvenc_class, uint32_t index);

// SET_TOTAL_CORE_NUM = cores.size(), then SET_PER_CORE_SET_CORE_INDEX(i) = cores[i] (0xc9b7 only; 1 to kNvTuringNvencMaxCores cores).
[[nodiscard]] bool nv_turing_nvenc_cores(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvenc_class, ArrayView<const uint32_t> cores);

// `nvenc_pic_stat_s` (128 bytes): the picture's result as the engine reports it.
struct NvTuringNvencPicStatus {
  uint32_t picture_index = 0;
  uint32_t error_status = 0;         // bits 1:0
  uint32_t ucode_error_status = 0;   // bits 31:2: E_NONE 0 or one of the ERROR_CODES (E_GPTMR_TIMEOUT 1 ... E_RECON_OVERFLOW 28)
  uint32_t total_bit_count = 0;
  uint32_t type1_bit_count = 0;
  uint32_t picture_type = 0;
  uint32_t slices = 0;
  uint32_t average_qp = 0;
  uint32_t cycle_count = 0;
  int32_t hrd_fullness = 0;
  uint32_t bitstream_start = 0;      // bitstream_start_pos
  uint32_t last_valid_byte = 0;      // last_valid_byte_offset
  uint32_t intra_macroblocks = 0;
  uint32_t inter_macroblocks = 0;
  uint32_t min_qp = 0;               // actual_min_qp_used
  uint32_t max_qp = 0;               // actual_max_qp_used
  uint64_t distortion_ssd = 0;       // total_dist_ssd
  bool ok() const { return error_status == 0 && ucode_error_status == 0; }
  // A ucode error the ERROR_CODES enumeration names (below TOTAL_ERR_CODES).
  bool known_error() const;
};
// False when the view is shorter than the structure.
[[nodiscard]] bool nv_turing_nvenc_read_pic_status(ArrayView<const uint32_t> words, NvTuringNvencPicStatus* out);

// ---- NVJPG ----

enum class NvTuringNvjpgOperation : uint8_t { Decode, Encode };
// SET_APPLICATION_ID: NVJPG_DECODER 1, NVJPG_ENCODER 2.
[[nodiscard]] uint32_t nv_turing_nvjpg_application(NvTuringNvjpgOperation operation);

inline constexpr uint32_t kNvTuringNvjpgPicParamBytes = 4672;   // nvjpg_drv_pic_param_s
inline constexpr uint32_t kNvTuringNvjpgStatusBytes = 32;       // nvjpg_dec_status, nvjpg_enc_status
// The per-core picture arrays of 0xc9d1 (stride 0x20 from 0x0710): five cores fit before SET_GP_TIMER at 0x07b0.
inline constexpr uint32_t kNvTuringNvjpgMaxCores = 5;

enum class NvTuringNvjpgBuffer : uint8_t {
  PictureSetup,   // SET_IN_DRV_PIC_SETUP 0x0708                   both
  Status,         // SET_OUT_STATUS 0x070c                         both
  Bitstream,      // SET_BITSTREAM 0x0710 (0xe7d0), SET_PER_CORE_SET_BITSTREAM(i) 0x0714 + 0x20 i (0xc9d1)
  Picture,        // SET_CUR_PIC 0x0714, SET_PER_CORE_SET_CUR_PIC(i) 0x0718 + 0x20 i
  ChromaU,        // SET_CUR_PIC_CHROMA_U 0x0718, SET_PER_CORE_SET_CUR_PIC_CHROMA_U(i) 0x071c + 0x20 i
  ChromaV,        // SET_CUR_PIC_CHROMA_V 0x071c, SET_PER_CORE_SET_CUR_PIC_CHROMA_V(i) 0x0720 + 0x20 i
  GpTimer,        // SET_GP_TIMER 0x07b0                           0xc9d1
};
// The method offset of a buffer on an NVJPG class; `index` is the core on 0xc9d1's per-core buffers, 0 otherwise.
[[nodiscard]] bool nv_turing_nvjpg_buffer_method(uint16_t nvjpg_class, NvTuringNvjpgBuffer buffer, uint32_t index, uint32_t* method);

struct NvTuringNvjpgBinding {
  NvTuringNvjpgBuffer buffer = NvTuringNvjpgBuffer::PictureSetup;
  uint32_t index = 0;
  uint64_t address = 0;   // 256-byte aligned, below 2^40
};
[[nodiscard]] bool nv_turing_nvjpg_bind(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvjpg_class,
                                        ArrayView<const NvTuringNvjpgBinding> bindings);

// SET_CONTROL_PARAMS {GPTIMER_ON, DUMP_CYCLE_COUNT, DEBUG_MODE}.
struct NvTuringNvjpgControl {
  bool gptimer = true;
  bool dump_cycle_count = false;
  bool debug_mode = false;
};
[[nodiscard]] bool nv_turing_nvjpg_control(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvjpg_class, const NvTuringNvjpgControl& control);
// SET_PICTURE_INDEX (0xe7d0 only).
[[nodiscard]] bool nv_turing_nvjpg_picture_index(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvjpg_class, uint32_t index);
// SET_TOTAL_CORE_NUM = cores.size(), SET_PER_CORE_SET_CORE_INDEX(i) = cores[i] (0xc9d1 only; 1 to kNvTuringNvjpgMaxCores cores).
[[nodiscard]] bool nv_turing_nvjpg_cores(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvjpg_class, ArrayView<const uint32_t> cores);

// A zeroed `nvjpg_drv_pic_param_s`; false for a view of another size.
[[nodiscard]] bool nv_turing_nvjpg_pic_param_begin(ArrayView<uint32_t> words);

// `nvjpg_dec_status` / `nvjpg_enc_status`: the first word is bytes_offset (decode: bytes of the stream consumed) or bitstream_size
// (encode: bytes written), then the MCU position reached, the cycle count and the error status.
struct NvTuringNvjpgStatus {
  uint32_t bytes = 0;
  uint32_t mcu_x = 0;
  uint32_t mcu_y = 0;
  uint32_t cycle_count = 0;
  uint32_t error_status = 0;
  bool ok() const { return error_status == 0; }
};
// False when the view is shorter than the structure.
[[nodiscard]] bool nv_turing_nvjpg_read_status(ArrayView<const uint32_t> words, NvTuringNvjpgOperation operation, NvTuringNvjpgStatus* out);

}  // namespace hardware::nv_turing
