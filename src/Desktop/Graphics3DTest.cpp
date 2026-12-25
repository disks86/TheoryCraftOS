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

#include "Desktop/Graphics3DTest.hpp"
#include "Gui/Window.hpp"
#include <initializer_list>
#include "Kernel/Delay.hpp"
#include "Utility/AllocatedView.hpp"
#include "console.hpp"

namespace desktop {

using namespace graphics;

namespace {
constexpr float kTwoPi = 6.2831853f;
// What the scene is cleared to before the cube is drawn: part of the picture (content), like the cube's own colours. Everything around the
// picture - the status lines, the controls - is interface and takes its colours from the theme.
constexpr uint32_t kBackground = 0xFF10101A;
constexpr int32_t kLineHeight = 18, kStatusLines = 9, kStatusPad = 4;

template <uint64_t N>
void append_ms(FixedString<N>& line, uint64_t us) {
  line.append_uint(us / 1000);
  line.push_back('.');
  line.append_uint((us % 1000) / 100);
}

int channel(uint32_t pixel, int shift) { return static_cast<int>((pixel >> shift) & 0xFF); }

// The mean difference between the middle of the cube's front face and the logo, with the logo optionally mirrored (as in tests/CubeRendererTest.cpp).
double face_error(const ICubeRenderer& r, const ArrayView<uint32_t>& logo, bool mirror_x, bool mirror_y) {
  const double height = r.height(), half = height * 0.5 / (0.4831 * 3.5);
  const double cx = r.width() * 0.5, cy = height * 0.5;
  double sum = 0;
  uint32_t n = 0;
  for (int dy = -static_cast<int>(half * 0.7); dy <= static_cast<int>(half * 0.7); dy += 2) {
    for (int dx = -static_cast<int>(half * 0.7); dx <= static_cast<int>(half * 0.7); dx += 2) {
      const double fx = 0.5 + dx / (2 * half), fy = 0.5 + dy / (2 * half);
      const uint32_t lx = static_cast<uint32_t>((mirror_x ? 1 - fx : fx) * 256), ly = static_cast<uint32_t>((mirror_y ? 1 - fy : fy) * 256);
      const uint32_t got = r.picture().pixels[uint64_t{static_cast<uint32_t>(cy + dy)} * r.picture().pitch + static_cast<uint32_t>(cx + dx)];
      const uint32_t want = logo[ly * 256 + lx];
      for (int shift : {0, 8, 16}) {
        const int d = channel(want, shift) - channel(got, shift);
        sum += d < 0 ? -d : d;
      }
      n += 3;
    }
  }
  return n ? sum / n : 1e9;
}
}  // namespace

void CubeView::set_graphics(dxgk::Kernel* kernel, SystemGraphics* graphics, opengl::GlService* gl) {
  gui::UiGuard lock(this);
  active_ = nullptr;
  renderer_.reset();
  gl_renderer_.reset();
  kernel_ = kernel;
  graphics_ = graphics;
  gl_ = gl;
  if (api_ == CubeApi::OpenGL) samples_ = 1;
  checks_done_ = false;
  checks_.clear();
  caps_ = CubeCapabilities();
  reset_benchmark_result();
  invalidate();
}

void CubeView::set_api(CubeApi api) {
  gui::UiGuard lock(this);
  if (api == api_) return;
  api_ = api;
  samples_ = samples_ <= max_samples() ? samples_ : 1;
  // (the other API's renderer lets go of what it holds in the kernel; the next frame opens the new one)
  active_ = nullptr;
  renderer_.reset();
  gl_renderer_.reset();
  checks_done_ = false;
  checks_.clear();
  caps_ = CubeCapabilities();
  reset_benchmark_result();
  second_start_us_ = 0;
  invalidate();
}

void CubeView::set_use_gpu(bool use_gpu) {
  gui::UiGuard lock(this);
  use_gpu_ = use_gpu;
  if (samples_ > max_samples()) samples_ = 1;
  reset_benchmark_result();
  second_start_us_ = 0;   // the frame rate starts over
  invalidate();
}

void CubeView::set_use_texture(bool use_texture) {
  gui::UiGuard lock(this);
  use_texture_ = use_texture;
  reset_benchmark_result();
  invalidate();
}

void CubeView::set_cube_count(uint32_t count) {
  gui::UiGuard lock(this);
  if (!count) count = 1;
  if (count > kMaxCubes) count = kMaxCubes;
  if (count == cube_count_) return;
  cube_count_ = count;
  if (active_) active_->set_cube_count(cube_count_);
  reset_benchmark_result();
  invalidate();
}

uint32_t CubeView::max_samples() const {
  if (api_ == CubeApi::OpenGL || !kernel_) return 1;
  const graphics::IGraphicsDevice* preferred = graphics_ ? &graphics_->device() : nullptr;
  uint32_t adapter = CubeRenderer::find_adapter(*kernel_, use_gpu_, preferred);
  if (adapter == dxgk::kInvalidIndex) adapter = CubeRenderer::find_adapter(*kernel_, !use_gpu_, preferred);
  const dxgk::Adapter* chosen = adapter != dxgk::kInvalidIndex ? kernel_->adapter(adapter) : nullptr;
  return chosen ? CubeRenderer::max_samples(chosen->caps()) : 1;
}

void CubeView::set_samples(uint32_t samples) {
  gui::UiGuard lock(this);
  if (!samples) samples = 1;
  if (samples == samples_) return;
  if (samples > max_samples()) return;
  samples_ = samples;
  // (the target's sample count is fixed when the renderer opens: open it again)
  active_ = nullptr;
  renderer_.reset();
  gl_renderer_.reset();
  checks_done_ = false;
  checks_.clear();
  caps_ = CubeCapabilities();
  reset_benchmark_result();
  invalidate();
}

void CubeView::restart_benchmark() {
  bench_frames_ = bench_total_us_ = bench_best_us_ = bench_worst_us_ = 0;
}

void CubeView::reset_benchmark_result() {
  bm_running_ = false;
  bm_report_.clear();
  bm_gpu_seen_ = false;
  bm_frames_ = 0;
  restart_benchmark();
}

void CubeView::start_benchmark() {
  gui::UiGuard lock(this);
  bm_running_ = true;
  bm_report_.clear();
  bm_frames_ = 0;
  bm_start_us_ = 0;
  bm_sum_submit_ = bm_sum_gpu_ = bm_sum_readback_ = 0;
  bm_gpu_seen_ = false;
  restart_benchmark();
  second_start_us_ = 0;
  if (gui::Window* w = window()) w->request_frame_interval(0);
  invalidate();
}

void CubeView::finish_benchmark(bool ok, uint64_t elapsed_us) {
  bm_running_ = false;
  if (!ok || !bm_frames_ || !elapsed_us) {
    bm_report_.assign("Benchmark failed: 3D drawing failed");
  } else {
    bm_report_.assign("Benchmark: ");
    bm_report_.append_uint(bm_frames_);
    bm_report_.append(" frames, ");
    bm_report_.append_uint(uint64_t{bm_frames_} * 1000000 / elapsed_us);
    bm_report_.append(" FPS, submit ");
    append_ms(bm_report_, bm_sum_submit_ / bm_frames_);
    bm_report_.append(" ms, GPU ");
    if (bm_gpu_seen_) {
      append_ms(bm_report_, bm_sum_gpu_ / bm_frames_);
    } else {
      bm_report_.append("n/a");
    }
    bm_report_.append(" ms, readback ");
    append_ms(bm_report_, bm_sum_readback_ / bm_frames_);
    bm_report_.append(" ms");
  }
  console::debug_puts("3D Test ");
  console::debug_puts(bm_report_.view());
  console::debug_puts("\n");
}

// The renderer checks itself once after it opens (and after a new API, adapter or sample count): clear color, the depth-tested and culled faces, the logo's
// orientation, and the resolve of the multisampled target. The result is on the status line.
void CubeView::run_checks() {
  checks_done_ = true;
  checks_.clear();
  if (!active_ || !active_->is_open()) return;
  ICubeRenderer& r = *active_;
  const uint32_t saved = cube_count_;
  r.set_cube_count(1);
  FixedString<96> names, bad;
  const auto add = [&](const char* name, bool ok) {
    if (names.view().size()) names.append(", ");
    names.append(name);
    if (!ok) {
      if (bad.view().size()) bad.append(", ");
      bad.append(name);
    }
  };
  const uint32_t W = r.width(), H = r.height();
  const auto px = [&](uint32_t x, uint32_t y) { return r.picture().pixels[uint64_t{y} * r.picture().pitch + x]; };
  const bool valid = W > 0 && H > 0;
  CubeFrameTimes t;
  if (valid && r.render(0.0f, false, &t, true)) {
    const uint32_t mid = px(W / 2, H / 2);
    add("clear", px(0, 0) == kCubeBackground && px(W - 1, H - 1) == kCubeBackground);
    add("front face", channel(mid, 16) > 200 && channel(mid, 8) < 120 && channel(mid, 0) < 120);
  } else {
    add("clear", false);
    add("front face", false);
  }
  if (valid && r.render(3.14159265f, false, &t, true)) {
    const uint32_t mid = px(W / 2, H / 2);
    add("back face", channel(mid, 8) > 150 && channel(mid, 16) < 140 && channel(mid, 0) < 140);
  } else {
    add("back face", false);
  }
  if (r.texture_available()) {
    ArrayView<uint32_t> logo = allocate_view<uint32_t>(allocator(), uint64_t{256} * 256);
    bool ok = false;
    if (!logo.empty() && render_cube_logo(allocator(), logo) && r.render(0.0f, true, &t, true) && r.last_textured()) {
      const double right = face_error(r, logo, false, false), mx = face_error(r, logo, true, false), my = face_error(r, logo, false, true);
      ok = right < 45.0 && right * 1.4 < mx && right * 1.4 < my;
    }
    release_view(allocator(), logo);
    add("logo", ok);
  } else {
    add("logo (n/a)", true);
  }
  if (samples_ > 1) {
    bool ok = false;
    if (valid && r.render(0.0f, false, &t, true)) {
      const uint32_t mid = px(W / 2, H / 2);
      ok = px(0, 0) == kCubeBackground && px(W - 1, H - 1) == kCubeBackground && channel(mid, 16) > 200;
    }
    add("MSAA", ok);
  }
  r.set_cube_count(saved);
  if (bad.view().size()) {
    checks_.assign("Checks FAILED: ");
    checks_.append(names.view());
    checks_.append(" - failed: ");
    checks_.append(bad.view());
  } else {
    checks_.assign("Checks OK: ");
    checks_.append(names.view());
  }
  console::debug_puts("3D Test ");
  console::debug_puts(checks_.view());
  console::debug_puts("\n");
  restart_benchmark();   // (the checks' own frames are not part of the frame statistics)
  second_start_us_ = 0;
}

// The OpenGL renderer for this size.
bool CubeView::ensure_gl_renderer(uint32_t width, uint32_t height) {
  if (!gl_) return false;
  if (gl_renderer_ && gl_renderer_->is_open() && gl_renderer_->width() == width && gl_renderer_->height() == height) {
    active_ = gl_renderer_.get();
    active_->set_cube_count(cube_count_);
    return true;
  }
  if (!gl_renderer_) {
    gl_renderer_ = UniquePointer<GlCubeRenderer>::make(allocator(), allocator(), *gl_, kGlProcessId, kernel_);
    if (!gl_renderer_) return false;
  }
  const bool fresh = !gl_renderer_->is_open();
  if (!gl_renderer_->open(width, height)) {
    if (gl_renderer_->build_log().size() && !gl_log_shown_) {   // (once: the view tries again every frame)
      gl_log_shown_ = true;
      console::debug_puts("3D Test: OpenGL refused the cube's shaders: ");
      console::debug_puts(gl_renderer_->build_log());
      console::debug_puts("\n");
    }
    return false;
  }
  texture_available_ = gl_renderer_->texture_available();
  share_refused_ = false;
  active_ = gl_renderer_.get();
  active_->set_cube_count(cube_count_);
  gl_renderer_->capabilities(&caps_);
  checks_done_ = false;
  if (fresh) restart_benchmark();
  return true;
}

// The renderer for this size on the adapter the check box chooses (the GPU's when there is one and it is asked for, the CPU renderer's otherwise), for the API chosen.
bool CubeView::ensure_renderer(uint32_t width, uint32_t height) {
  if (api_ == CubeApi::OpenGL) return ensure_gl_renderer(width, height);
  if (!kernel_) return false;
  // (the display GPU's adapter first: the desktop draws on that device, so the frame can be shown from where it is)
  const graphics::IGraphicsDevice* desktop_device = graphics_ ? &graphics_->device() : nullptr;
  uint32_t adapter = CubeRenderer::find_adapter(*kernel_, use_gpu_, desktop_device);
  if (adapter == dxgk::kInvalidIndex) adapter = CubeRenderer::find_adapter(*kernel_, !use_gpu_, desktop_device);   // (the machine has only the other kind)
  if (adapter == dxgk::kInvalidIndex) return false;
  if (renderer_ && renderer_->is_open() && renderer_->adapter_index() == adapter && renderer_->width() == width && renderer_->height() == height &&
      renderer_->samples() == samples_) {
    active_ = renderer_.get();
    active_->set_cube_count(cube_count_);
    return true;
  }
  if (!renderer_) {
    renderer_ = UniquePointer<CubeRenderer>::make(allocator(), allocator(), *kernel_, kProcessId, api_);
    if (!renderer_) return false;
  }
  const bool switched = renderer_->adapter_index() != adapter;
  // (on a GPU the picture stays there when the desktop's renderer draws on that very device: only then is the color target made one it can sample)
  const dxgk::Adapter* chosen = kernel_->adapter(adapter);
  if (!renderer_->open(adapter, width, height, chosen && chosen->caps().accelerated, samples_)) return false;
  texture_available_ = renderer_->texture_available();
  share_refused_ = false;
  active_ = renderer_.get();
  active_->set_cube_count(cube_count_);
  renderer_->capabilities(&caps_);
  checks_done_ = false;
  if (switched || renderer_->samples() != samples_) restart_benchmark();   // (a new size alone keeps the average going: the frames are not the same work)
  return true;
}

void CubeView::paint(gui::Painter& painter) {
  const gui::Theme& theme = painter.theme();
  const gui::Rect2D all{0, 0, bounds().width, bounds().height};
  if (!api_available(api_)) {   // (nothing to draw with: a message in the interface's colours, where the picture would be)
    painter.fill(all, theme.face);
    painter.text_centered(all, api_ == CubeApi::OpenGL ? "OpenGL is not available on this machine." : "Direct3D and Vulkan need a 3D driver, and none is loaded.", theme.text);
    return;
  }
  // The picture takes the area above the status lines.
  const uint32_t status_height = static_cast<uint32_t>(kStatusLines * kLineHeight + 2 * kStatusPad);
  const gui::Rect2D area{0, 0, all.width, all.height > status_height ? all.height - status_height : 0};
  const gui::Rect2D status{0, static_cast<int32_t>(area.height), all.width, all.height - area.height};
  painter.fill(area, kBackground);
  painter.fill(status, theme.face);

  uint32_t width = static_cast<uint32_t>(area.width > 0 ? area.width : 0), height = static_cast<uint32_t>(area.height > 0 ? area.height : 0);
  if (width > kMaxWidth) width = kMaxWidth;
  if (height > kMaxHeight) height = kMaxHeight;
  const bool ready = width >= 32 && height >= 32 && ensure_renderer(width, height);
  if (ready && !checks_done_) run_checks();
  const uint64_t frame_start = hardware::uptime_us();
  if (!start_us_) start_us_ = frame_start;
  bool drawn = false;
  if (ready) {
    const float angle = static_cast<float>((frame_start - start_us_) % 6000000) * (kTwoPi / 6000000.0f);   // one turn in 6 seconds
    CubeFrameTimes times;
    // A frame that stays on the GPU is composed from there; if the renderer cannot take it (another device, a CPU renderer) it is read back and drawn from memory as before.
    ICubeRenderer& renderer = *active_;
    const bool shared = renderer.shareable() && !share_refused_;
    drawn = renderer.render(angle, use_texture_, &times, !shared);
    if (drawn) {
      const int32_t px = (static_cast<int32_t>(area.width) - static_cast<int32_t>(width)) / 2, py = (static_cast<int32_t>(area.height) - static_cast<int32_t>(height)) / 2;
      bool shown = false;
      if (shared) {
        graphics::IGraphicsDevice* device = nullptr;
        graphics::IImage* image = nullptr;
        if (renderer.acquire_target(&device, &image)) {
          shown = painter.device_image(*device, *image, {0, 0, width, height}, px, py);
          renderer.release_target();
        }
        if (!shown) {
          share_refused_ = true;   // (until the renderer is made again)
          const uint64_t start = hardware::uptime_us();
          drawn = renderer.fetch_picture();
          times.readback_us = hardware::uptime_us() - start;
        }
      }
      if (drawn && !shown) painter.image(renderer.picture(), {0, 0, width, height}, px, py);
    }
    if (drawn) {
      renderer.capabilities(&caps_);
      active_accelerated_ = renderer.accelerated();
      active_textured_ = renderer.last_textured();
      active_api_ = renderer.api();
      device_name_.assign(renderer.device_name());
      submit_us_ = times.submit_us;
      readback_us_ = times.readback_us;
      gpu_us_ = active_accelerated_ ? times.gpu_us : 0;
      const uint64_t total = times.total_us();
      bench_total_us_ += total;
      if (!bench_frames_ || total < bench_best_us_) bench_best_us_ = total;
      if (total > bench_worst_us_) bench_worst_us_ = total;
      ++bench_frames_;
    }
  }
  failed_ = !drawn;
  if (failed_) {
    active_accelerated_ = false;
    active_textured_ = false;
    submit_us_ = readback_us_ = gpu_us_ = 0;
    checks_.clear();
    checks_done_ = false;
    caps_ = CubeCapabilities();
  }
  const uint64_t now = hardware::uptime_us();
  frame_us_ = now - frame_start;
  ++total_frames_;
  ++frames_in_second_;
  if (!second_start_us_) second_start_us_ = now;
  if (now - second_start_us_ >= 1000000) {
    fps_ = static_cast<uint32_t>(uint64_t{frames_in_second_} * 1000000 / (now - second_start_us_));
    frames_in_second_ = 0;
    second_start_us_ = now;
    if (++seconds_ % 5 == 1) {   // now and then, on the debug console too
      FixedString<128> report;
      report.assign("3D Test: ");
      report.append_uint(fps_);
      report.append(" FPS, avg ");
      report.append_uint(bench_average_us());
      report.append(" us/frame, ");
      report.append(failed_ ? "FAILED" : active_accelerated_ ? "GPU accelerated" : "software");
      report.append(" (");
      report.append(device_name_.view());
      report.append(", ");
      report.append(cube_api_name(failed_ ? api_ : active_api_));
      report.append((failed_ ? api_ : active_api_) == CubeApi::OpenGL ? " kernel GL)\\n" : " over the kernel-mode driver)\\n");
      console::debug_puts(report.view());
    }
  }
  // The uncapped benchmark: frames are counted until it has run long enough (or drawn the most frames it may).
  if (bm_running_) {
    if (failed_ || !ready) {
      finish_benchmark(false, 0);
    } else {
      if (!bm_frames_) bm_start_us_ = frame_start;
      bm_sum_submit_ += submit_us_;
      bm_sum_gpu_ += gpu_us_;
      bm_sum_readback_ += readback_us_;
      if (gpu_us_) bm_gpu_seen_ = true;
      ++bm_frames_;
      const uint64_t elapsed = now - bm_start_us_;
      if ((elapsed >= uint64_t{kBenchmarkSeconds} * 1000000 && bm_frames_ >= kBenchmarkMinFrames) || bm_frames_ >= kBenchmarkMaxFrames) finish_benchmark(true, elapsed);
    }
  }

  // The status, under the picture, in the theme's text colour on its face colour. What is drawn where is said in words (no coloured lamp:
  // colour alone must not carry the meaning).
  int32_t y = status.y + kStatusPad;
  const auto put = [&](StringView text) {
    painter.text(8, y, text, theme.text);
    y += kLineHeight;
  };
  const bool gpu = active_accelerated_ && !failed_;
  FixedString<96> mode;
  mode.assign(cube_api_name(api_));
  mode.append(": ");
  mode.append(failed_ ? "3D drawing failed" : gpu ? "GPU accelerated" : "Software (CPU)");
  if (!failed_ && device_name_.view().size()) {
    mode.append(" - ");
    mode.append(device_name_.view());
  }
  put(mode.view());

  // What the device can do: adapter limits and feature bits (Direct3D/Vulkan) or the GL's version, limits and extension count (OpenGL).
  FixedString<128> line2, line3;
  if (!failed_) {
    if (active_api_ == CubeApi::OpenGL || caps_.gl_major) {
      line2.assign("GL ");
      line2.append_uint(caps_.gl_major);
      line2.push_back('.');
      line2.append_uint(caps_.gl_minor);
      line2.append(", ");
      line2.append_uint(caps_.gl_extensions);
      line2.append(" extensions");
      if (caps_.max_texture_dimension) {
        line2.append(", ");
        line2.append_uint(caps_.max_texture_dimension);
        line2.append(" px textures");
      }
      line3.assign("Max: ");
      line3.append_uint(caps_.max_texture_units);
      line3.append(" texture units, ");
      line3.append_uint(caps_.max_color_targets);
      line3.append(" draw buffers, ");
      line3.append_uint(caps_.max_vertex_attributes);
      line3.append(" attributes");
    } else {
      if (!gpu_available() && software_reason()[0]) {
        line2.assign("No GPU: ");
        line2.append(software_reason());
      } else {
        line2.assign("Limits: ");
        line2.append_uint(caps_.max_color_targets);
        line2.append(" targets, ");
        line2.append_uint(caps_.max_texture_units);
        line2.append(" texture units, ");
        line2.append_uint(caps_.max_vertex_attributes);
        line2.append(" attributes, ");
        line2.append_uint(caps_.max_texture_dimension);
        line2.append(" px");
      }
      line3.assign("Features: ");
      bool any = false;
      const auto feature = [&](StringView name, bool on) {
        if (!on) return;
        if (any) line3.append(", ");
        line3.append(name);
        any = true;
      };
      feature("instancing", (caps_.features & graphics::kFeatureInstancing) != 0);
      if (caps_.features & graphics::kFeatureMultisample) {
        FixedString<24> msaa;
        msaa.assign("MSAA ");
        msaa.append_uint(caps_.gl_max_samples);
        msaa.push_back('x');
        feature(StringView(msaa.view()), true);
      }
      feature("compute", (caps_.features & graphics::kFeatureCompute) != 0);
      feature("geometry", (caps_.features & graphics::kFeatureGeometryShaders) != 0);
      feature("tessellation", (caps_.features & graphics::kFeatureTessellation) != 0);
      feature("timestamps", (caps_.features & graphics::kFeatureTimestampQueries) != 0);
      feature("stream out", (caps_.features & graphics::kFeatureStreamOutput) != 0);
      if (!any) line3.append("base drawing");
    }
  }
  put(line2.view());
  put(line3.view());

  put(checks_.view());

  FixedString<96> line;
  line.assign("FPS: ");
  line.append_uint(fps_);
  line.append("   render: ");
  append_ms(line, frame_us_);
  line.append(" ms");
  put(line.view());

  // The benchmark: where a frame's time goes, and how it has varied since the adapter, API, load or faces were switched.
  if (bench_frames_) {
    FixedString<128> split;
    split.assign("submit: ");
    append_ms(split, submit_us_);
    split.append("  GPU: ");
    if (gpu_us_) {
      append_ms(split, gpu_us_);
    } else {
      split.append("n/a");
    }
    split.append("  readback: ");
    append_ms(split, readback_us_);
    split.append(" ms");
    put(split.view());
    FixedString<96> spread;
    spread.assign("avg ");
    append_ms(spread, bench_average_us());
    spread.append("  min ");
    append_ms(spread, bench_best_us_);
    spread.append("  max ");
    append_ms(spread, bench_worst_us_);
    spread.append(" ms");
    put(spread.view());
  } else {
    put(StringView());
    put(StringView());
  }

  FixedString<96> load;
  if (!failed_) {
    load.assign(active_textured_ ? "Faces: logo texture" : texture_available_ ? "Faces: flat colors" : "Faces: flat colors (no texture support)");
    load.append("  Cubes: ");
    load.append_uint(cube_count_);
    load.append("  MSAA: ");
    if (samples_ > 1) {
      load.append_uint(samples_);
      load.push_back('x');
    } else {
      load.append("off");
    }
  }
  put(load.view());

  if (bm_running_) {
    FixedString<128> running;
    const uint64_t elapsed = bm_start_us_ ? now - bm_start_us_ : 0;
    running.assign("Benchmark: running - ");
    running.append_uint(bm_frames_);
    running.append(" frames");
    if (elapsed) {
      running.append(", ");
      running.append_uint(uint64_t{bm_frames_} * 1000000 / elapsed);
      running.append(" FPS");
    }
    put(running.view());
  } else if (bm_report_.view().size()) {
    put(bm_report_.view());
  } else {
    put(StringView());
  }
  if (gui::Window* w = window()) w->request_frame_interval(bm_running_ ? 0 : kFrameIntervalUs);
  invalidate();   // the next frame, as soon as the render loop is ready (at the display's pace)
}

// --- The window ------------------------------------------------------------------------------------

Graphics3DTest::Graphics3DTest(allocators::IAllocator& allocator)
    : Frame(allocator), view_(allocator), controls_(allocator), api_bar_(allocator), load_bar_(allocator), samples_bar_(allocator), bar_(allocator), gpu_box_(allocator),
      texture_box_(allocator), api_label_(allocator), load_label_(allocator), samples_label_(allocator), direct3d_button_(allocator), vulkan_button_(allocator),
      opengl_button_(allocator), cubes1_button_(allocator), cubes16_button_(allocator), cubes64_button_(allocator), cubes256_button_(allocator), samples1_button_(allocator),
      samples2_button_(allocator), samples4_button_(allocator), samples8_button_(allocator), bench_button_(allocator) {
  set_title("3D Test");
  set_bounds({100, 60, 440, 406 + 52 + kStatusLines * kLineHeight + 2 * kStatusPad});   // (the picture, the status lines under it, the four rows of controls)
  set_padding(gui::Insets::all(4));
  set_minimize_enabled(true);

  // The controls: one panel along the bottom with the API row, the load row and the sample row above the check boxes and the button, added in that order, so that
  // Tab goes through them in reading order (panels docked to the bottom would be in the tree the other way round).
  controls_.set_style(gui::PanelStyle::Transparent);
  controls_.set_dock(gui::DockStyle::Bottom);
  controls_.set_size(0, 104);
  bar_.set_style(gui::PanelStyle::Sunken);
  bar_.set_dock(gui::DockStyle::Fill);
  gpu_box_.set_text("Use GPU acceleration");
  gpu_box_.set_dock(gui::DockStyle::Fill);
  gpu_box_.set_checked(true);
  gpu_box_.set_enabled(false);   // until a GPU device is known
  gpu_box_.on_changed({&Graphics3DTest::on_gpu_changed, this});
  texture_box_.set_text("Logo texture");
  texture_box_.set_dock(gui::DockStyle::Left);
  texture_box_.set_size(130, 0);
  texture_box_.set_checked(true);
  texture_box_.on_changed({&Graphics3DTest::on_texture_changed, this});
  bench_button_.set_text("Run benchmark");
  bench_button_.set_dock(gui::DockStyle::Right);
  bench_button_.set_size(120, 0);
  bench_button_.on_click({&Graphics3DTest::on_benchmark_clicked, this});
  bar_.add(&texture_box_);
  bar_.add(&bench_button_);
  bar_.add(&gpu_box_);
  // The API: one row of radio buttons above the other rows, behind the label that names the group.
  api_bar_.set_style(gui::PanelStyle::Sunken);
  api_bar_.set_dock(gui::DockStyle::Top);
  api_bar_.set_size(0, 26);
  api_label_.set_text("Draw with:");
  api_label_.set_dock(gui::DockStyle::Left);
  api_label_.set_size(92, 0);
  api_bar_.add(&api_label_);
  for (uint32_t i = 0; i < kCubeApiCount; ++i) {
    gui::RadioButton& b = api_button(static_cast<CubeApi>(i));
    b.set_text(cube_api_name(static_cast<CubeApi>(i)));
    b.set_group(&api_group_);
    b.set_dock(gui::DockStyle::Left);
    b.set_size(104, 0);
    b.on_changed({&Graphics3DTest::on_api_changed, this});
    api_bar_.add(&b);
  }
  direct3d_button_.set_checked(true);
  // The load: how many cubes each frame draws.
  load_bar_.set_style(gui::PanelStyle::Sunken);
  load_bar_.set_dock(gui::DockStyle::Top);
  load_bar_.set_size(0, 26);
  load_label_.set_text("Cubes:");
  load_label_.set_dock(gui::DockStyle::Left);
  load_label_.set_size(76, 0);
  load_bar_.add(&load_label_);
  const uint32_t cube_counts[4] = {1, 16, 64, 256};
  const char* cube_texts[4] = {"1 cube", "16 cubes", "64 cubes", "256 cubes"};
  for (uint32_t i = 0; i < 4; ++i) {
    gui::RadioButton& b = cube_button(cube_counts[i]);
    b.set_text(cube_texts[i]);
    b.set_group(&load_group_);
    b.set_dock(gui::DockStyle::Left);
    b.set_size(88, 0);
    b.on_changed({&Graphics3DTest::on_cubes_changed, this});
    load_bar_.add(&b);
  }
  cubes1_button_.set_checked(true);
  // The samples per pixel of the Direct3D/Vulkan target (OpenGL's default framebuffer has one).
  samples_bar_.set_style(gui::PanelStyle::Sunken);
  samples_bar_.set_dock(gui::DockStyle::Top);
  samples_bar_.set_size(0, 26);
  samples_label_.set_text("Samples:");
  samples_label_.set_dock(gui::DockStyle::Left);
  samples_label_.set_size(76, 0);
  samples_bar_.add(&samples_label_);
  const uint32_t sample_counts[4] = {1, 2, 4, 8};
  const char* sample_texts[4] = {"Off", "2x", "4x", "8x"};
  for (uint32_t i = 0; i < 4; ++i) {
    gui::RadioButton& b = sample_button(sample_counts[i]);
    b.set_text(sample_texts[i]);
    b.set_group(&samples_group_);
    b.set_dock(gui::DockStyle::Left);
    b.set_size(88, 0);
    b.on_changed({&Graphics3DTest::on_samples_changed, this});
    samples_bar_.add(&b);
  }
  samples1_button_.set_checked(true);
  view_.set_dock(gui::DockStyle::Fill);
  controls_.add(&api_bar_);
  controls_.add(&load_bar_);
  controls_.add(&samples_bar_);
  controls_.add(&bar_);
  add(&controls_);
  add(&view_);
  update_sample_buttons();
}

void Graphics3DTest::set_graphics(dxgk::Kernel* kernel, SystemGraphics* graphics, opengl::GlService* gl) {
  view_.set_graphics(kernel, graphics, gl);
  for (uint32_t i = 0; i < kCubeApiCount; ++i) api_button(static_cast<CubeApi>(i)).set_enabled(view_.api_available(static_cast<CubeApi>(i)));
  update_gpu_box();
  update_sample_buttons();
}

uint32_t Graphics3DTest::checked_cubes() const {
  if (cubes256_button_.checked()) return 256;
  if (cubes64_button_.checked()) return 64;
  if (cubes16_button_.checked()) return 16;
  return 1;
}

uint32_t Graphics3DTest::checked_samples() const {
  if (samples8_button_.checked()) return 8;
  if (samples4_button_.checked()) return 4;
  if (samples2_button_.checked()) return 2;
  return 1;
}

void Graphics3DTest::update_gpu_box() {
  gpu_box_.set_enabled(view_.gpu_available());
  gpu_box_.set_text(view_.gpu_available() ? "Use GPU acceleration" : view_.api() == CubeApi::OpenGL ? "Use GPU acceleration (GL chooses for itself)" : "Use GPU acceleration (none here)");
  bench_button_.set_enabled(view_.api_available(view_.api()));
}

void Graphics3DTest::update_sample_buttons() {
  const uint32_t maxs = view_.max_samples();
  for (uint32_t s : {2u, 4u, 8u}) sample_button(s).set_enabled(maxs >= s);
  if (view_.samples() > maxs) view_.set_samples(1);
  sample_button(view_.samples()).set_checked(true);
}

void Graphics3DTest::on_api_changed(void* self, gui::Control& control) {
  auto* t = static_cast<Graphics3DTest*>(self);
  auto& button = static_cast<gui::RadioButton&>(control);
  if (!button.checked()) return;   // (the button that was unchecked fires too)
  for (uint32_t i = 0; i < kCubeApiCount; ++i)
    if (&t->api_button(static_cast<CubeApi>(i)) == &button) t->view_.set_api(static_cast<CubeApi>(i));
  t->update_gpu_box();
  t->update_sample_buttons();
}

void Graphics3DTest::on_texture_changed(void* self, gui::Control&) {
  auto* t = static_cast<Graphics3DTest*>(self);
  t->view_.set_use_texture(t->texture_box_.checked());
}

void Graphics3DTest::on_gpu_changed(void* self, gui::Control&) {
  auto* t = static_cast<Graphics3DTest*>(self);
  t->view_.set_use_gpu(t->gpu_box_.checked());
  t->update_sample_buttons();
}

void Graphics3DTest::on_cubes_changed(void* self, gui::Control& control) {
  auto* t = static_cast<Graphics3DTest*>(self);
  if (!static_cast<gui::RadioButton&>(control).checked()) return;
  t->view_.set_cube_count(t->checked_cubes());
}

void Graphics3DTest::on_samples_changed(void* self, gui::Control& control) {
  auto* t = static_cast<Graphics3DTest*>(self);
  if (!static_cast<gui::RadioButton&>(control).checked()) return;
  t->view_.set_samples(t->checked_samples());
}

void Graphics3DTest::on_benchmark_clicked(void* self, gui::Control&) {
  auto* t = static_cast<Graphics3DTest*>(self);
  t->view_.start_benchmark();
}

void CubeView::describe(gui::ControlDescription* out) const {
  out->is("3D picture");
  String rate(allocator());
  if (rate.append_uint(fps_) && rate.append(" frames a second")) out->holds(rate);
}

}  // namespace desktop
