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

// The 3D device of a PowerVR Rogue core (graphics::IGraphicsDevice, docs/Hardware/DriverArchitecture.md 4.3) over the render-pass pieces of
// docs/Hardware/Imagination/PowerVrRogue.md section 11 (the VDM control stream, the PPP state block, the PDS programs, the USC programs of
// PvrRogueShaderBackend, the GEOM and FRAG command streams of PvrRogueRenderState) and the submission of section 10:
//
//   memory     one user VM context. Buffers and images are buffer objects (PvrRogueBuffer, physically contiguous 64 KiB pieces) mapped in the GENERAL
//              heap; a buffer keeps a CPU copy that unmap() / write() copy into the pieces and read_back() refreshes. Shader code is mapped in the
//              USC_CODE heap, PDS programs in the PDS_CODE_DATA heap. Every address is used once: a destroyed object's range is not handed out again
//              (the heaps are 4 to 128 GiB). The static data areas of section 9 are respected: the end-of-tile PDS code is written at PDS heap
//              offset 128 (EOT area), and nothing else is placed below 64 KiB of any heap.
//   objects    one render context (STATIC_RENDER_CONTEXT stream written with every value 0: the context store / resume programs are not in the
//              document, status file), one free list, and an HWRT data set for the size of the last render pass (made again when the size changes).
//   shaders    a module keeps its TGSI text (parsed once to check it); a pipeline compiles the fragment program with compile_for_targets() (every
//              colour target U8888), then the vertex program with compile_vertex() (its attributes' formats, a point size of one pixel, the
//              outputs the fragment program reads flat laid out last), links the varyings and maps the code.
//   submit     submit_start() turns the recording into, per render pass, a geometry job (a VDM control stream: per draw a PPP state block, a VDM
//              state update, a PDS state update for the vertex shader's shared registers, an index list; then STREAM_TERMINATE) and a fragment job
//              (the colour targets' PBE words, the depth target, the background program that clears, the end-of-tile program), paired in one
//              COMBINED_GEOM_FRAG_KICK through PvrRogueDevice::submit. submit_finish() waits for the fragment job's fence. submit() is the two.
//              The descriptors of one submit live in two arenas (GENERAL and PDS heap), reused by the next submit.
//
// What it takes (info()): triangle, line and point lists (VDM topologies TRI_LIST / LINE_LIST / POINT_LIST, ISPA objtype TRIANGLE / LINE /
// SPRITE_01UV; lines one pixel wide, points one pixel: a vertex program without PSIZE is compiled a second time with a point size of 1 for point
// draws, named by OUTPUT_SEL psprite_size_pres), indexed (16- and 32-bit) or not, instanced (per-instance attributes with any step rate), first
// vertex, base vertex and first instance folded into the attribute addresses (the VDM's preloaded indices then count from 0); up to four colour
// targets of B8G8R8A8Unorm or R8G8B8A8Unorm (linear, one level, one layer, one sample) and a D32Float depth target, with or without a stencil
// plane (U8, after the depth plane: ISP_STENCIL_LOAD_BASE); depth test (LessEqual) and write, a fragment program writing its depth (ISPA PASSTYPE
// DEPTH_FEEDBACK), the stencil test with its three operations, masks and reference, front and back apart (ISPA sref, ISPB; two-sided when they
// differ and nothing is culled), culling and winding, filling as wireframe or points (objtype LINE_FILLED_TRIANGLE / POINT_FILLED_TRIANGLE),
// depth bias, Direct3D's and glPolygonOffset's by fill mode (a per-pass table of {constant, slope, clamp} entries at ISP_DBIAS_BASE, STATE_ISPDBSC
// dbindex, ISPCTL dbenable), depth clip, one
// viewport and one scissor; every vertex format (UscVertexFormat: the vertex program converts what the PDS fetched) at any byte offsets and
// strides from eight vertex buffers; push constants of up to 256 bytes, read by both programs through their shared registers (a DOUTD of the
// uniform words the device lays out per draw); occlusion queries, any number open at once (each run of draws with the same set of open queries
// gets a visibility register of the pass, ISPCTL vistest / visreg; ISP_OCLQRY_BASE names the pass's counters in the VIS_TEST heap, zeroed before
// the submit; after the fragment job the counters of each register are added into every query that was open for it); multisampling
// (kFeatureMultisample: 2, 4 and, where the core's max_multisample allows, 8 samples a pixel; the HWRT data set, TE_AA, PPP_MULTISAMPLECTL and
// ISP_AA of the pass's count, the pixel programs run per sample (DOUTU sample_rate FULL), PPP_CTRL prim_msaa for lines, points and the triangles
// of a pipeline without multisample; a multisampled colour image keeps one pixel of memory per pixel, written by the PBE with downscale (the
// average of the samples) at the end of each tile, and resolve_image copies it out; a multisampled depth image is cleared and never stored);
// resolve_image (the average) and copy_image between colour images of one sample in the same format, done by the CPU in their place among the
// commands after the jobs before them (the transfer queue's job layout is not in the document); varyings (up to kGdVaryings vec4 values: each
// fragment input linked by semantic and index to a vertex output, perspective-correct or flat as its TGSI declaration says, flat ones from the
// first vertex or, with provoking_last or a tgsi_gl module, the last; per draw a coefficient-loading PDS program at STATE_PDS_VARYINGBASE with
// one DOUTI per input and one for W, OUTPUT_SEL rhw_pres, STATE_VARYING0's counts, the vertex program's flat outputs laid out after the others).
// The background object always runs (ISP_BGOBJVALS enablebgtag): a pass clears its colour targets with the clear program, or keeps their
// contents (RenderPassBegin::clear_color false, one sample a pixel) with the load program, which samples each target's own memory as a STRIDE
// texture at the pixel's position (x_p / y_p); the load program is also every pass's partial-render resume (PDS_PR_BGRND). Fragment programs
// may read their position (IN[POSITION]: x / y from x_p / y_p, z iterated from the TSP's unclamped z, w from its 1 / w).
// Refused (Unsupported, the feature bits clear): the interpolation words of kFeature3InterpolationModes (no perspective, centroid, sample),
// blending (how a fragment program reads the destination colour is not in the document), multisampled passes that keep the targets' contents
// (their memory holds each pixel's average), the other query kinds, alpha to coverage, depth resolves and the other resolve modes, compute
// (the shared TGSI dialect has no compute programs: status file);
// present() (the SoC's display controller scans out). The facts taken from Mesa where the document is silent are in the status file (open gaps,
// "Graphics device").
//
// Not thread-safe (the caller serialises the calls, contract 4.3). The interface header has float members that the AArch64 kernel
// (-mgeneral-regs-only) cannot compile: on AArch64 this file is empty and the instance offers no graphics_device(). Nothing here computes with
// floating-point registers: floats are read as their bit patterns (PvrRogueFloat does the viewport arithmetic in integers).
#pragma once

#if !defined(__aarch64__)
#define PVR_ROGUE_GRAPHICS_DEVICE 1

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/CommandRecorder.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePds.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueShaderBackend.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePppState.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint32_t kGdMaxDimension = 4096;
inline constexpr uint32_t kGdPushConstantBytes = 256;         // CONST[0..15]
// Four: a U8888 target is one pixel-output register, and the PBE reads registers 4..7 only on 8_OUTPUT_REGISTERS cores (not in the device information).
inline constexpr uint32_t kGdColourTargets = 4;
inline constexpr uint32_t kGdVertexAttributes = 16;
// Varyings: vec4 values from the vertex to the fragment program (graphics::kMaxVaryings), each iterated by one DOUTI of the draw's
// coefficient-loading program (STATE_PDS_VARYINGBASE), W first for the perspective-correct ones.
inline constexpr uint32_t kGdVaryings = graphics::kMaxVaryings;
inline constexpr uint32_t kGdVertexBuffers = graphics::kMaxVertexBuffers;
inline constexpr uint64_t kGdFetchSlack = 3;   // bytes a buffer's mapping has past its end: a dword fetch from an unaligned attribute address
inline constexpr uint64_t kGdGeneralArenaBytes = uint64_t{1} << 20;   // a submit's control streams, PPP blocks, uniforms and tables
inline constexpr uint64_t kGdPdsArenaBytes = uint64_t{256} << 10;     // a submit's PDS programs
inline constexpr uint64_t kGdWaitUs = 2'000'000;                       // what submit_finish() waits for the fragment job
inline constexpr uint64_t kGdHeapStart = 64 * 1024;                    // nothing below this in any heap (the static data areas)
// Live mappings per heap: GENERAL (buffers, images, arenas, free list, HWRT memory); PDS_CODE_DATA, USC_CODE and RGNHDR (programs, regions).
inline constexpr uint32_t kGdGeneralMappings = 4096, kGdCodeMappings = 1024;
inline constexpr uint64_t kGdEotOffset = 128;                          // section 9: the EOT area of the PDS_CODE_DATA heap
inline constexpr uint32_t kGdEotBytes = 128;
// The free list (section 10): pages of 4 KiB.
inline constexpr uint32_t kGdFreeListInitialPages = 256, kGdFreeListMaxPages = 4096, kGdFreeListGrowPages = 256;
// A PDS pixel program (STATE_PDS_SHADERBASE, PDS_BGRND0 shader_addr): its data segment at the address, its code CODE_OFFSET bytes after it.
inline constexpr uint32_t kGdPixelProgramCodeOffset = 32;
// Occlusion queries: the counters of one submit (u32 each, a pass's run 16-byte aligned) in the VIS_TEST heap, and the visibility registers of a pass.
inline constexpr uint64_t kGdVisArenaBytes = 64 * 1024;
inline constexpr uint32_t kGdVisRegistersPerPass = 256;
// The depth-bias table of a pass: {constant, slope, clamp} as binary32 (Mesa's pvr_depth_bias_state), the entries a pass holds.
inline constexpr uint32_t kGdDepthBiasEntryBytes = 12, kGdDepthBiasEntries = 256;
// ISPA pointlinewidth of a one-pixel line: the width in 4.4 fixed point minus one (Mesa's reading; the document gives the field only).
inline constexpr uint32_t kGdLineWidthOnePixel = 15;

// Why the last call failed: failure(); last_submit_failure() gives the source line that gave up, for the log.
enum class GdFailure : uint32_t {
  None = 0,
  NotRecorded,      // the command buffer is not one of this device's, or its recording failed
  BadPass,          // no target image of this device, images of different sizes, a pass never ended or nested, a target bound twice
  BadDraw,          // a draw outside a pass or without a pipeline, a vertex buffer the pipeline reads is missing, an index range past its buffer
  StateRefused,     // the shader compiler or an encoder refused a state
  TooLarge,         // the submit does not fit an arena
  OutOfMemory,
  SubmitRefused,    // PvrRogueDevice::submit did not take the jobs
  JobFailed,        // the job failed (hard reset, lost device) or its wait timed out
  Busy,             // submit_start() while an earlier submit has not been finished
  Unsupported,      // a command or a state the device does not offer
  NotReady,         // initialize() has not succeeded
  BadCopy,          // a resolve or a copy the interface does not allow (images of another device, sizes, formats, samples, a region outside an image)
};
const char* gd_failure_name(GdFailure failure);

// Sampled images (bind_texture): linear 2D images of one level whose rows are `stride_pixels` apart, described to the TPU as TEXTYPE STRIDE
// (PowerVrRogue.ControlStream.md texstate: IMAGE_WORD0 and STRIDE_IMAGE_WORD1; the twiddled layouts of TEXTYPE 2D are not defined by the
// document, status file "Texture memory layouts"). Rows are kept kGdRowAlignPixels apart: the PBE line stride counts 2-pixel units, so every
// colour image (drawn into or sampled) has rows of an even number of pixels.
inline constexpr uint32_t kGdTextureUnits = graphics::kMaxTextureUnits;
inline constexpr uint32_t kGdRowAlignPixels = 2;
struct GdTextureImage {
  uint64_t address = 0;   // 4-byte aligned GPU address of row 0
  uint32_t width = 0, height = 0, stride_pixels = 0;
  graphics::Format format = graphics::Format::R8G8B8A8Unorm;
};
// The eight state words of a texture unit in the order the shader backend reads them (usc_uniform: IMAGE_WORD0 bits 31:0 and 63:32,
// STRIDE_IMAGE_WORD1 bits 31:0 and 63:32, SAMPLER_WORD0, SAMPLER_WORD1). The image: U8U8U8U8 with the swizzle of its format (B8G8R8A8 reads
// its channels 2, 1, 0, 3), width and height minus one, one level, the stride in pixels minus one (Mesa's reading, status file). The sampler:
// POINT or LINEAR for both filters (separate filters, kFeature2SeparateFilters, are not offered), mipfilter for a linear mip filter, REPEAT or
// CLAMP_TO_EDGE in u and v (CLAMP_TO_EDGE in w), min_lod and max_lod as 4.6 fixed point clamped to 0 .. 959 / 64, lod_bias as DADJUST
// (4095 + 256 * bias, clamped to 0 .. 8191). The comparison is not encoded: the backend compiles no comparison lookup. Unsupported: other
// address modes (kFeatureAddressModes: MirrorRepeat, MirrorOnce and ClampToBorder, whose border-colour table layout is not in the document),
// anisotropy (kFeature2SamplerState), min / max reductions, unnormalised coordinates, another format. BadArgument-like refusals (a size of 0,
// rows shorter than the width, an unaligned address, `words` not 8 long) are StateRefused.
[[nodiscard]] GdFailure gd_texture_state(const GdTextureImage& image, const graphics::SamplerDesc& sampler, ArrayView<uint32_t> words);

// A buffer object mapped in the device's VM context.
struct PvrRogueGdMemory {
  SharedPointer<PvrRogueBuffer> bo;
  uint64_t address = 0;
  uint64_t bytes = 0;
  int8_t heap = -1;   // the heap whose address ranges handed the address out (map_memory), -1 for a fixed address (map_memory_at)
  bool valid() const { return bo.get() != nullptr; }
  // The heap offset of the address (PDS and USC programs are named by their offset in their heap).
  uint64_t offset_in(HeapId heap) const { return address - kHeaps[static_cast<uint32_t>(heap)].base; }
};

class PvrRogueGdBuffer;
class PvrRogueGdImage;
class PvrRogueGdShaderModule;
class PvrRogueGdPipeline;
// What the last submit encoded, for the tests' decoding (GPU addresses; PDS programs as PDS-heap addresses, not offsets).
struct GdDrawRecord {
  uint64_t ppp_block = 0;
  uint32_t ppp_words = 0;
  uint64_t vertex_data = 0, vertex_code = 0;        // the vertex PDS program (VDM_STATE2..5)
  uint64_t vs_upload_data = 0, vs_upload_code = 0;  // the vertex shader's shared registers (PDS_STATE_UPDATE), 0 when it has none
  uint64_t vs_uniforms = 0;                         // their words
  uint64_t pixel_program = 0;                       // the linked kick of the fragment shader (STATE_PDS_SHADERBASE)
  PppState ppp;                                     // the PPP state the block was encoded from (ISP words, DBSC, OUTPUT_SEL, ...)
  csb::vdmctrl::PrimitiveTopology topology = csb::vdmctrl::PrimitiveTopology::kTriList;
  uint32_t fetch_dwords[kPdsMaxAttributes] = {};    // the dwords the vertex PDS program fetches per attribute
  uint64_t fs_upload_data = 0, fs_upload_code = 0;  // the fragment shader's shared registers, 0 when it has none
  uint64_t fs_uniforms = 0;
  uint32_t scissor_index = 0;
  uint64_t coefficient_program = 0;                 // the coefficient-loading program (STATE_PDS_VARYINGBASE: data, then the code), 0 without varyings
  uint32_t coefficient_data_words = 0, coefficient_code_words = 0;
};
struct GdPassRecord {
  uint64_t vdm_stream = 0;
  uint64_t scissor_table = 0;
  uint64_t background_pixel = 0, background_upload_code = 0, background_upload_data = 0;
  // The partial render's resume (PDS_PR_BGRND words): the load program, also the pass's own background when it keeps its colour contents.
  uint64_t partial_background_pixel = 0, partial_background_upload_code = 0, partial_background_upload_data = 0;
  uint64_t partial_background_uniforms = 0;         // its shared registers' words (GENERAL heap), DMAed by its upload program
  uint32_t partial_background_shared = 0;           // how many
  uint64_t end_of_tile_data = 0;
  uint64_t depth_bias_table = 0;                    // the pass's table (entry 0 zero, used by the draws that are not biased)
  uint32_t depth_bias_entries = 0;
  uint64_t occlusion_results = 0;                   // the pass's visibility counters, 0 when no query was open for a draw
  uint32_t visibility_registers = 0;
  uint32_t job_flags = 0;                           // the fragment job's
  uint32_t width = 0, height = 0, targets = 0, draws = 0;
  uint32_t samples = 1;                             // per pixel
  uint32_t stride_pixels[kGdColourTargets] = {};    // each colour target's row stride in the PBE words
};

// The recording of a command buffer (final, so that its container can destroy it without a virtual destructor).
class PvrRogueGdCommands final : public graphics::CommandRecorder {
 public:
  using graphics::CommandRecorder::CommandRecorder;
};

class PvrRogueGraphicsDevice final : public graphics::IGraphicsDevice {
 public:
  PvrRogueGraphicsDevice(allocators::IAllocator& allocator, PvrRogueDevice& device);
  ~PvrRogueGraphicsDevice();
  PvrRogueGraphicsDevice(const PvrRogueGraphicsDevice&) = delete;
  PvrRogueGraphicsDevice& operator=(const PvrRogueGraphicsDevice&) = delete;

  // The VM context, the render context, the free list, the arenas, the static PDS memory with the end-of-tile code and the end-of-tile USC
  // programs. False (failure() says why) when the device is not started or something could not be made; nothing stays allocated then.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  // Gives everything back (also done by the destructor). A submit that was started and not finished is waited for first.
  void shutdown();

  graphics::DeviceInfo info() const override;
  uint32_t max_image_dimension() const override { return kGdMaxDimension; }

  graphics::IBuffer* create_buffer(uint64_t size, uint32_t usage) override;
  void destroy_buffer(graphics::IBuffer* buffer) override;
  graphics::IImage* create_image(const graphics::ImageDesc& desc) override;
  void destroy_image(graphics::IImage* image) override;
  graphics::IShaderModule* create_shader_module(const graphics::ShaderModuleDesc& desc) override;
  void destroy_shader_module(graphics::IShaderModule* module) override;
  graphics::IPipeline* create_graphics_pipeline(const graphics::GraphicsPipelineDesc& desc) override;
  void destroy_pipeline(graphics::IPipeline* pipeline) override;
  graphics::ICommandBuffer* create_command_buffer() override;
  void destroy_command_buffer(graphics::ICommandBuffer* commands) override;

  bool submit(graphics::ICommandBuffer* commands) override;
  [[nodiscard]] bool submit_start(graphics::ICommandBuffer* commands) override;
  [[nodiscard]] bool submit_finish(graphics::ICommandBuffer* commands) override;
  uint32_t last_submit_failure() const override { return failure_line_; }
  bool present(graphics::IImage* image) override;

  // --- For the tests and the log.
  GdFailure failure() const { return failure_; }
  const char* last_shader_message() const { return shader_message_; }
  uint64_t jobs_submitted() const { return jobs_; }
  uint32_t last_passes() const { return last_passes_; }
  uint32_t last_draws() const { return last_draws_; }
  uint32_t last_copies() const { return last_copies_; }   // the resolves and copies of the last submit
  // The sample counts the device's images and passes take (DeviceInfo::sample_counts: bit n for n samples).
  uint32_t sample_counts() const { return sample_counts_; }
  // An image of this device (nullptr for any other).
  const PvrRogueGdImage* own_image(const graphics::IImage* image) const;
  uint64_t gpu_address(const graphics::IBuffer* buffer) const;
  uint64_t gpu_address(const graphics::IImage* image) const;
  // A pipeline's programs: the USC-heap offsets of its vertex and fragment code.
  bool pipeline_code(const graphics::IPipeline* pipeline, uint64_t* vertex, uint64_t* fragment) const;
  PvrRogueVmContext* vm() const { return vm_.get(); }
  PvrRogueContext* render_context() const { return context_.get(); }
  PvrRogueHwrtSet* hwrt() const { return hwrt_.get(); }
  const ByteBuffer& eot_pds_code() const { return eot_code_; }
  // The USC-heap offset of the end-of-tile program for `targets` colour targets (1..8).
  uint64_t eot_usc_offset(uint32_t targets) const;
  // A background program compiled so far (load false: the clear program, true: the load program) for `targets` colour targets: its binary and
  // USC-heap offset. False when it has not been made.
  [[nodiscard]] bool background_binary(bool load, uint32_t targets, const gpu::ShaderBinary** binary, uint64_t* usc_offset) const;
  const GdDrawRecord& last_draw() const { return last_draw_; }
  const GdPassRecord& last_pass() const { return last_pass_; }
  // The CPU view of a GPU address range the device mapped (an arena, a buffer, an image, code): for the tests' decoding. False outside them.
  [[nodiscard]] bool read_gpu(uint64_t address, ByteView out);
  // ... and the same for writing (the tests play the ISP's visibility counters).
  [[nodiscard]] bool write_gpu(uint64_t address, ConstByteView bytes);
  // Waits for the submit started and not finished (map(), read_pixels() and the destroy calls wait for it). False when it failed.
  [[nodiscard]] bool wait_idle();

 private:
  struct Pass;
  struct DrawState;
  struct Arena;
  class Segments;
  class Encoder;
  struct ClearProgram;
  struct VisGroup;

  bool fail(GdFailure failure, uint32_t line = __builtin_LINE()) {
    if (failure_ == GdFailure::None) {
      failure_ = failure;
      failure_line_ = line;
    }
    return false;
  }
  void begin_call() {
    failure_ = GdFailure::None;
    failure_line_ = 0;
  }
  // A buffer object of `bytes` (page-rounded) mapped at the next free address of `heap`.
  [[nodiscard]] bool map_memory(HeapId heap, uint64_t bytes, uint64_t flags, PvrRogueGdMemory* out);
  // At a fixed heap offset (the static PDS memory).
  [[nodiscard]] bool map_memory_at(uint64_t address, uint64_t bytes, uint64_t flags, PvrRogueGdMemory* out);
  void unmap_memory(PvrRogueGdMemory& memory);
  [[nodiscard]] bool make_hwrt(uint32_t width, uint32_t height, uint32_t samples);
  void release_hwrt();
  // The background program that clears `targets` colour targets (load false) or loads them from their memory (load true), compiled on first use.
  [[nodiscard]] bool clear_program(uint32_t targets, const ClearProgram** out, bool load = false);
  void release_all();
  // Adds the visibility counters of the submit just finished into its queries (the recording's results).
  [[nodiscard]] bool collect_queries();
  [[nodiscard]] bool bind_texture(DrawState& state, const graphics::RecordedCommand& command);

  allocators::IAllocator& allocator_;
  PvrRogueDevice& device_;
  PvrRogueShaderBackend backend_;
  RenderCore core_;
  PdsTarget pds_target_;
  uint32_t vdm_cam_size_ = 0;
  uint32_t sample_counts_ = 1u << 1;
  bool degenerate_culling_ = false;
  bool ready_ = false;

  SharedPointer<PvrRogueVmContext> vm_;
  SharedPointer<PvrRogueContext> context_;
  SharedPointer<PvrRogueFreeList> free_list_;
  PvrRogueGdMemory free_list_memory_;
  SharedPointer<PvrRogueHwrtSet> hwrt_;
  uint32_t hwrt_width_ = 0, hwrt_height_ = 0, hwrt_samples_ = 0;
  uint64_t hwrt_region_header_stride_ = 0;
  // The HWRT data set's user memory: vheap table + RTC, tail-pointer cache, per RT data the MMU list, the macrotile array, the region headers.
  PvrRogueGdMemory hwrt_memory_[2 + 3 * PvrRogueHwrtSet::kRtData];
  // The free address ranges of the heaps the device maps into (from kGdHeapStart up), so that an address freed by unmap_memory is used
  // again: buffers, images, pipelines and HWRT memory come and go for the device's whole life.
  [[nodiscard]] Optional<uint64_t> va_allocate(HeapId heap, uint64_t bytes);
  void va_release(HeapId heap, uint64_t address);
  void va_reset();
  RangeAllocator<kGdGeneralMappings> va_general_;
  RangeAllocator<kGdCodeMappings> va_pds_, va_usc_, va_rgnhdr_;
  bool va_ready_[static_cast<uint32_t>(HeapId::Count)] = {};

  PvrRogueGdMemory static_pds_;      // PDS heap offset 0: VDM_SYNC (unused, zero) and the EOT code
  PvrRogueGdMemory eot_usc_;         // the end-of-tile USC programs for 1..8 targets, one after another
  uint64_t eot_usc_offsets_[kGdColourTargets] = {};
  uint32_t eot_data_words_ = 0;
  ByteBuffer eot_code_;              // the pixel_event code written to the EOT area (8 emit words)
  PvrRogueGdMemory general_arena_, pds_arena_, vis_arena_;
  // The clear programs for 1..kGdColourTargets targets (compiled on first use).
  ClearProgram* clear_[8] = {};
  // The load programs for 1..kGdColourTargets targets (a pass that keeps its colour contents, a partial render's resume).
  ClearProgram* load_[kGdColourTargets] = {};

  Hive<PvrRogueGdBuffer> buffers_;
  Hive<PvrRogueGdImage> images_;
  Hive<PvrRogueGdShaderModule> modules_;
  Hive<PvrRogueGdPipeline> pipelines_;
  Hive<PvrRogueGdCommands> recorders_;
  Hive<ClearProgram> clear_programs_;

  // The submit started and not finished: its fragment job's queue and sequence number.
  PvrRogueQueue* pending_queue_ = nullptr;
  uint64_t pending_sequence_ = 0;
  const graphics::ICommandBuffer* pending_commands_ = nullptr;
  PvrRogueGdCommands* pending_recording_ = nullptr;
  // The visibility registers of the submit started: their counters and the queries open for each (collected by wait_idle()).
  List<VisGroup> vis_groups_;
  // The query slots begun in the submit (results set to their sums, 0 when no draw counted).
  uint64_t queries_begun_[graphics::kMaxOcclusionQueries / 64] = {};

  GdFailure failure_ = GdFailure::None;
  uint32_t failure_line_ = 0;
  const char* shader_message_ = "";
  uint64_t jobs_ = 0;
  uint32_t last_passes_ = 0, last_draws_ = 0, last_copies_ = 0;
  GdDrawRecord last_draw_;
  GdPassRecord last_pass_;
};

}  // namespace hardware::pvr_rogue

#endif  // !defined(__aarch64__)
