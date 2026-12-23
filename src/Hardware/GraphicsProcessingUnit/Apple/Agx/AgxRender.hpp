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

// Render commands (Agx.md 10.14, 10.11, 10.13, 10.16, 17.4; Agx.Firmware.md 3.7 to 3.10, 7, 8, 13.2 to 13.4 and 14.1, 14.2).
//
// agx_decode_render_command() reads the 240-byte drm_asahi_cmd_render (shorter payloads are zero-extended, 10.2) and
// agx_validate_render_command() applies 10.14's checks and computes the tiling geometry. agx_render_derived() gives the per-render constants
// of 10.14 (tile_config, utile_config, the tilebuffer blocks, isp_ctl, the chip's tiling control and so on).
//
// AgxRenderJob turns one validated render into its two firmware work items:
//   fragment work queue: a Barrier waiting for the vertex work queue's stamp to reach the value its RunVertex completes with (uuid 0, type 0),
//                        then RunFragment (GPU read-only heap) with its microsequence;
//   vertex work queue:   InitBuffer when the tiler heap's slot or size changed (10.13), then RunVertex (GPU read-only heap) with its
//                        microsequence.
// RunFragment carries the fragment JobParameters 1 to 3 (G13, G14) or the 67-entry register list (G14X); RunVertex the vertex JobParameters 1
// and 2 and TilingParameters (G13, G14) or the 57-entry list (G14X). The microsequences are Start, the Timestamp pair when the pass names user
// timestamp objects, WaitForIdle on the pass's pipe (WaitForIdle2 on G14X), Finalize with the restart branch back to Start, RetireStamp
// (private heap). RenderTimestamps go into the shared heap. The scene (AgxScene) and the tiler heap binding come from the caller, which
// prepared them in step 1 of 10.14; the Barrier and the InitBuffer are ring entries that precede their Run command (AgxQueuedCommand::prefix)
// and complete with it.
//
// Everything stays allocated until release(), which the owner calls once both passes completed or were failed. OutOfMemory or a layout
// failure leaves nothing allocated. Not thread-safe: one job per render.
#pragma once
#include <stdint.h>
#include "AgxChipConfig.hpp"
#include "AgxFirmwareSpace.hpp"
#include "AgxJob.hpp"
#include "AgxMicrosequence.hpp"
#include "AgxTilerHeap.hpp"
#include "AgxTiling.hpp"
#include "AgxWorkQueue.hpp"

namespace hardware::agx {

namespace render {
inline constexpr uint32_t kUserCommandBytes = 240;            // drm_asahi_cmd_render (17.4)
inline constexpr uint32_t kTileConfig = 0x280, kTileConfigLayers = 1, kTileConfigEmptyTiles = 0x10000;
inline constexpr uint32_t kIspCtl = 0xc000;
inline constexpr uint32_t kG13BgObjVals = 0x400;              // OR'd into load_bgobjvals on G13
inline constexpr uint32_t kG14Unk = 0x04040404;
inline constexpr uint64_t kIogpuUnk54 = 0x003a0012006b0003ull, kIogpuUnk56 = 1;
inline constexpr uint32_t kTilingControlNoClustering = 1;
inline constexpr uint32_t kG14xTilingControl2 = 4;
inline constexpr uint32_t kUnk1C = 0x1c;                      // vtx_unk_118, frg_unk_158, the G14X vtx_unk_f0, the base of the G13 one
inline constexpr uint64_t kUnk8c60 = 0x8c60;                  // frg_unk_140, vertex unk_f8
inline constexpr uint32_t kVertexUnk0 = 0x200;                // vertex JobParameters1 unk_0 (unk1 false)
inline constexpr uint32_t kFloat1e20 = 0x1e3ce508;            // 1e-20 as IEEE single: vertex JobParameters1 unk_8 and unk_c
inline constexpr uint64_t kHeapMetaFlag = 0x8000000000000000ull;
inline constexpr uint64_t kPreempt3Flag = 0x0004000000000000ull;
inline constexpr uint64_t kMeta4Flag = 0x3000000000000000ull;
inline constexpr uint32_t kMeta1StrideShift = 50;
inline constexpr uint64_t kAuxFbUnk3 = 0x100000;
inline constexpr uint64_t kLayerMetaOffset = 0x200;           // the layer metadata follows the heap metadata (10.13)
inline constexpr uint32_t kVertexRegisters = 57, kFragmentRegisters = 67;
}  // namespace render

// drm_asahi_zls_buffer, drm_asahi_bg_eot (17.4).
struct AgxZlsBuffer {
  uint64_t base = 0, comp_base = 0;
  uint32_t stride = 0, comp_stride = 0;
};
struct AgxBgEot {
  uint32_t usc = 0, rsrc_spec = 0;
};

// drm_asahi_cmd_render (17.4).
struct AgxRenderCommand {
  uint32_t flags = 0;
  uint32_t isp_zls_pixels = 0;
  uint64_t vdm_ctrl_stream_base = 0;
  AgxHelperProgram vertex_helper, fragment_helper;
  uint64_t isp_scissor_base = 0, isp_dbias_base = 0, isp_oclqry_base = 0;
  AgxZlsBuffer depth, stencil;
  uint64_t zls_ctrl = 0, ppp_multisamplectl = 0, sampler_heap = 0;
  uint32_t ppp_ctrl = 0;
  uint16_t width = 0, height = 0, layers = 0, sampler_count = 0;
  uint8_t utile_width = 0, utile_height = 0, samples = 0, sample_size = 0;
  uint32_t isp_merge_upper_x = 0, isp_merge_upper_y = 0;   // fp32 bits
  AgxBgEot bg, eot, partial_bg, partial_eot;
  uint32_t isp_bgobjdepth = 0, isp_bgobjvals = 0;
  // ts_vtx and ts_frag {start {handle, offset}, end {handle, offset}}: resolved by the caller (AgxRenderInputs::*_timestamps).
  uint32_t ts_vertex[4] = {}, ts_fragment[4] = {};
};
AgxRenderCommand agx_decode_render_command(ConstByteView payload);
// 10.14: Invalid for flags other than bits 0, 1, 2 and 18, and for the geometry agx_tile_info() refuses. On Ok `info` holds the geometry.
[[nodiscard]] Status agx_validate_render_command(const AgxRenderCommand& command, uint32_t chip_clusters, bool g14x, AgxTileInfo* info);

// The derived values of 10.14.
struct AgxRenderDerived {
  bool clustering = false;
  uint32_t tile_config = 0, utile_config = 0, blocks_per_utile = 0, isp_mtile_size = 0, isp_ctl = 0, load_bgobjvals = 0, g14_unk = 0;
  uint32_t tiling_control = 0, tiling_control_2 = 0;
  uint64_t vtx_unk_f0 = 0;
  uint64_t frg_tilecfg = 0;   // G14X
};
AgxRenderDerived agx_render_derived(const AgxRenderCommand& command, const AgxTileInfo& info, const ChipConfig& chip, fw::Combination combination);

struct AgxRenderInputs {
  const AgxRenderCommand* command = nullptr;
  const AgxTileInfo* tiling = nullptr;          // from agx_validate_render_command
  const ChipConfig* chip = nullptr;
  AgxTilerHeap* heap = nullptr;                 // prepare_render() done
  AgxScene* scene = nullptr;                    // created for this render
  AgxRenderBinding binding;                     // what prepare_render() gave
  const AgxAttachments* vertex_attachments = nullptr;     // nullptr: none
  const AgxAttachments* fragment_attachments = nullptr;
  AgxUserTimestamps vertex_timestamps, fragment_timestamps;
  AgxEventInfo vertex_event, fragment_event;    // the two work queues' events for this render
  uint32_t queue_id = 0;                        // event_generation; client_sequence is its low byte
  uint64_t usc_exec_base = 0;
  uint32_t vm_slot = 0;
  uint64_t notifier_gpu = 0, notifier_buf_gpu = 0;
  uint64_t vertex_stats_gpu = 0, fragment_stats_gpu = 0;   // GpuGlobalStatsVtx / GpuGlobalStatsFrag `stats`
  uint64_t counter = 0;                         // AgxQueueContext::take_counter(2): the fragment pass's, the vertex pass gets + 1
  bool flush_stamps = false;                    // the last render command of the submit (10.12)
  uint32_t core_masks[2] = {};                  // the first two clusters' core masks (G13 vertex JobParameters1)
};

class AgxRenderJob {
 public:
  AgxRenderJob(AgxFirmwareSpace& space, fw::Combination combination) : space_(space), combination_(combination) {}
  ~AgxRenderJob() { release(); }
  AgxRenderJob(const AgxRenderJob&) = delete;
  AgxRenderJob& operator=(const AgxRenderJob&) = delete;

  // Allocates and writes everything. Invalid for missing inputs, a binding without a slot, a scene that was not created, or a field the
  // layout cannot hold; OutOfMemory. Either leaves nothing allocated.
  [[nodiscard]] Status build(const AgxRenderInputs& inputs);
  void release();
  bool built() const { return run_vertex_.valid(); }

  uint64_t vertex_command_gpu() const { return run_vertex_.gpu; }
  uint64_t fragment_command_gpu() const { return run_fragment_.gpu; }
  uint64_t barrier_gpu() const { return barrier_.gpu; }
  uint64_t init_buffer_gpu() const { return init_buffer_.gpu; }   // 0 when the heap needed none
  uint64_t vertex_microsequence_gpu() const { return vertex_sequence_.gpu; }
  uint64_t fragment_microsequence_gpu() const { return fragment_sequence_.gpu; }
  uint32_t vertex_microsequence_bytes() const { return vertex_sequence_bytes_; }
  uint32_t fragment_microsequence_bytes() const { return fragment_sequence_bytes_; }
  uint64_t timestamps_gpu() const { return timestamps_.gpu; }
  // The ring entries of the two passes: the vertex one after its user barriers (up to `barriers` of them, from the submit) and InitBuffer,
  // the fragment one after the internal Barrier. Each completes with its event's value.
  AgxQueuedCommand vertex_queued(uint64_t cookie, ArrayView<const uint64_t> barriers) const;
  AgxQueuedCommand fragment_queued(uint64_t cookie) const;
  // What the firmware wrote into RenderTimestamps (GPU ticks).
  uint64_t time(bool fragment, bool end) const;

 private:
  [[nodiscard]] Status build_vertex_sequence(const AgxRenderInputs& in, const AgxRenderDerived& d, AgxMicrosequenceBuilder& builder) const;
  [[nodiscard]] Status build_fragment_sequence(const AgxRenderInputs& in, AgxMicrosequenceBuilder& builder) const;
  [[nodiscard]] Status write_vertex(const AgxRenderInputs& in, const AgxRenderDerived& d);
  [[nodiscard]] Status write_fragment(const AgxRenderInputs& in, const AgxRenderDerived& d);
  [[nodiscard]] Status write_barrier(const AgxRenderInputs& in);

  AgxFirmwareSpace& space_;
  fw::Combination combination_;
  AgxAllocation timestamps_, vertex_sequence_, fragment_sequence_, run_vertex_, run_fragment_, barrier_, init_buffer_;
  uint32_t vertex_sequence_bytes_ = 0, fragment_sequence_bytes_ = 0;
};

// A workqueue::Barrier (10.10; Agx.Firmware.md 4.1, 13.1, 13.3): wait until the firmware stamp at `wait_stamp_gpu` reaches `wait_value`
// on `wait_slot`, then set this work queue's stamp to `stamp_self`. Invalid when the view cannot hold it.
[[nodiscard]] Status agx_write_barrier(AgxFwView& barrier, uint64_t wait_stamp_gpu, uint32_t wait_value, uint32_t wait_slot, uint32_t stamp_self,
                                       uint32_t uuid, uint32_t internal_type);

}  // namespace hardware::agx
