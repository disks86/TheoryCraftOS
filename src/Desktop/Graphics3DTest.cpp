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
#include "Kernel/Delay.hpp"
#include "console.hpp"

namespace desktop {

using namespace graphics;

namespace {
constexpr float kTwoPi = 6.2831853f;
// What the scene is cleared to before the cube is drawn: part of the picture (content), like the cube's own colours. Everything around the
// picture - the status lines, the controls - is interface and takes its colours from the theme.
constexpr uint32_t kBackground = 0xFF10101A;
constexpr int32_t kLineHeight = 18, kStatusLines = 6, kStatusPad = 4;

void append_ms(FixedString<96>& line, uint64_t us) {
  line.append_uint(us / 1000);
  line.push_back('.');
  line.append_uint((us % 1000) / 100);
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
  invalidate();
}

void CubeView::set_api(CubeApi api) {
  gui::UiGuard lock(this);
  if (api == api_) return;
  api_ = api;
  // (the other API's renderer lets go of what it holds in the kernel; the next frame opens the new one)
  active_ = nullptr;
  renderer_.reset();
  gl_renderer_.reset();
  restart_benchmark();
  second_start_us_ = 0;
  invalidate();
}

void CubeView::set_use_gpu(bool use_gpu) {
  gui::UiGuard lock(this);
  use_gpu_ = use_gpu;
  second_start_us_ = 0;   // the frame rate starts over
  invalidate();
}

void CubeView::set_use_texture(bool use_texture) {
  gui::UiGuard lock(this);
  use_texture_ = use_texture;
  restart_benchmark();
  invalidate();
}

void CubeView::restart_benchmark() {
  bench_frames_ = bench_total_us_ = bench_best_us_ = bench_worst_us_ = 0;
}

// The OpenGL renderer for this size.
bool CubeView::ensure_gl_renderer(uint32_t width, uint32_t height) {
  if (!gl_) return false;
  if (gl_renderer_ && gl_renderer_->is_open() && gl_renderer_->width() == width && gl_renderer_->height() == height) {
    active_ = gl_renderer_.get();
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
  if (renderer_ && renderer_->is_open() && renderer_->adapter_index() == adapter && renderer_->width() == width && renderer_->height() == height) {
    active_ = renderer_.get();
    return true;
  }
  if (!renderer_) {
    renderer_ = UniquePointer<CubeRenderer>::make(allocator(), allocator(), *kernel_, kProcessId, api_);
    if (!renderer_) return false;
  }
  const bool switched = renderer_->adapter_index() != adapter;
  // (on a GPU the picture stays there when the desktop's renderer draws on that very device: only then is the color target made one it can sample)
  const dxgk::Adapter* chosen = kernel_->adapter(adapter);
  if (!renderer_->open(adapter, width, height, chosen && chosen->caps().accelerated)) return false;
  texture_available_ = renderer_->texture_available();
  share_refused_ = false;
  active_ = renderer_.get();
  if (switched) restart_benchmark();   // (a new size alone keeps the average going: the frames are not the same work, but the check boxes are what the numbers compare)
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

  const uint64_t frame_start = hardware::uptime_us();
  if (!start_us_) start_us_ = frame_start;
  uint32_t width = static_cast<uint32_t>(area.width > 0 ? area.width : 0), height = static_cast<uint32_t>(area.height > 0 ? area.height : 0);
  if (width > kMaxWidth) width = kMaxWidth;
  if (height > kMaxHeight) height = kMaxHeight;
  const bool ready = width >= 32 && height >= 32 && ensure_renderer(width, height);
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
      active_accelerated_ = renderer.accelerated();
      active_textured_ = renderer.last_textured();
      active_api_ = renderer.api();
      device_name_.assign(renderer.device_name());
      submit_us_ = times.submit_us;
      readback_us_ = times.readback_us;
      const uint64_t total = times.total_us();
      bench_total_us_ += total;
      if (!bench_frames_ || total < bench_best_us_) bench_best_us_ = total;
      if (total > bench_worst_us_) bench_worst_us_ = total;
      ++bench_frames_;
    }
  }
  failed_ = !drawn;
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
      report.append((failed_ ? api_ : active_api_) == CubeApi::OpenGL ? " kernel GL)\n" : " over the kernel-mode driver)\n");
      console::debug_puts(report.view());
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
  if (api_ == CubeApi::OpenGL && !failed_) {
    put("The kernel's OpenGL draws on the CPU.");
  } else if (!gpu_available() && !failed_) {   // say why, so the machine's setup can be fixed
    FixedString<128> why;
    why.assign("No GPU: ");
    why.append(software_reason());
    put(why.view());
  } else {
    put(StringView());
  }

  FixedString<96> line;
  line.assign("FPS: ");
  line.append_uint(fps_);
  line.append("   render: ");
  append_ms(line, frame_us_);
  line.append(" ms");
  put(line.view());

  FixedString<64> faces;
  faces.assign(failed_ ? "" : active_textured_ ? "Faces: logo texture" : texture_available_ ? "Faces: flat colors" : "Faces: flat colors (no texture support)");
  put(faces.view());

  // The benchmark: where a frame's time goes, and how it has varied since the adapter or the faces were switched.
  if (bench_frames_) {
    FixedString<96> split;
    split.assign("submit: ");
    append_ms(split, submit_us_);
    split.append("   readback: ");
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
  }
  if (gui::Window* w = window()) w->request_frame_interval(kFrameIntervalUs);
  invalidate();   // the next frame, as soon as the render loop is ready (at the display's pace)
}

// --- The window ------------------------------------------------------------------------------------

Graphics3DTest::Graphics3DTest(allocators::IAllocator& allocator)
    : Frame(allocator), view_(allocator), controls_(allocator), bar_(allocator), gpu_box_(allocator), texture_box_(allocator), api_bar_(allocator), api_label_(allocator),
      direct3d_button_(allocator), vulkan_button_(allocator), opengl_button_(allocator) {
  set_title("3D Test");
  set_bounds({100, 60, 440, 406 + kStatusLines * kLineHeight + 2 * kStatusPad});   // (the picture, the status lines under it, the two rows of controls)
  set_padding(gui::Insets::all(4));
  set_minimize_enabled(true);

  // The controls: one panel along the bottom with the API row above the check boxes, added in that order, so that Tab goes through them in
  // reading order (two panels docked to the bottom would be in the tree the other way round).
  controls_.set_style(gui::PanelStyle::Transparent);
  controls_.set_dock(gui::DockStyle::Bottom);
  controls_.set_size(0, 52);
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
  bar_.add(&texture_box_);
  bar_.add(&gpu_box_);
  // The API: one row of radio buttons above the check boxes, behind the label that names the group.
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
  view_.set_dock(gui::DockStyle::Fill);
  controls_.add(&api_bar_);
  controls_.add(&bar_);
  add(&controls_);
  add(&view_);
}

void Graphics3DTest::set_graphics(dxgk::Kernel* kernel, SystemGraphics* graphics, opengl::GlService* gl) {
  view_.set_graphics(kernel, graphics, gl);
  for (uint32_t i = 0; i < kCubeApiCount; ++i) api_button(static_cast<CubeApi>(i)).set_enabled(view_.api_available(static_cast<CubeApi>(i)));
  update_gpu_box();
}

void Graphics3DTest::update_gpu_box() {
  gpu_box_.set_enabled(view_.gpu_available());
  gpu_box_.set_text(view_.gpu_available() ? "Use GPU acceleration" : view_.api() == CubeApi::OpenGL ? "Use GPU acceleration (GL chooses for itself)" : "Use GPU acceleration (none here)");
}

void Graphics3DTest::on_api_changed(void* self, gui::Control& control) {
  auto* t = static_cast<Graphics3DTest*>(self);
  auto& button = static_cast<gui::RadioButton&>(control);
  if (!button.checked()) return;   // (the button that was unchecked fires too)
  for (uint32_t i = 0; i < kCubeApiCount; ++i)
    if (&t->api_button(static_cast<CubeApi>(i)) == &button) t->view_.set_api(static_cast<CubeApi>(i));
  t->update_gpu_box();
}

void Graphics3DTest::on_texture_changed(void* self, gui::Control&) {
  auto* t = static_cast<Graphics3DTest*>(self);
  t->view_.set_use_texture(t->texture_box_.checked());
}

void Graphics3DTest::on_gpu_changed(void* self, gui::Control&) {
  auto* t = static_cast<Graphics3DTest*>(self);
  t->view_.set_use_gpu(t->gpu_box_.checked());
}

void CubeView::describe(gui::ControlDescription* out) const {
  out->is("3D picture");
  String rate(allocator());
  if (rate.append_uint(fps_) && rate.append(" frames a second")) out->holds(rate);
}

}  // namespace desktop
