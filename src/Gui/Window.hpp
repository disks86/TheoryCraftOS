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

// The root of a control tree: sized to the screen (or part of it), draws an
// optional title bar, turns raw input (mouse position/buttons, key presses)
// into control events and owns focus, mouse capture and the single popup
// (drop-down list or menu) that is drawn above everything else.
//
// Typical use: build controls, add them to the window, then feed input (InputPump does that from the
// keyboard and mouse drivers) from one thread while a RenderLoop thread calls render() whenever
// dirty() says something changed, and let the handler thread run what controls fire.
//
// Threading: see UiGuard (Control.hpp) for the locking rules. A window must outlive the controls in it
// (declare it first), and render() / the RenderLoop are the only users of the renderer.
#pragma once
#include "Gui/Control.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Utility/String.hpp"

namespace gui {

// Who takes a copy of the frames a window draws (screen sharing: PipeWire's screen source). Called on the render thread, between drawing a frame
// and presenting it.
class IFrameTap {
 public:
  // Whether it wants this frame (width x height pixels): a buffer for it, at least width * height (empty: not this one).
  virtual ArrayView<uint32_t> frame_wanted(uint32_t width, uint32_t height) = 0;
  // The frame is in that buffer (0xAARRGGBB, row after row); 0 x 0 when it could not be read. Follows every frame_wanted() that gave a buffer.
  virtual void frame_read(uint32_t width, uint32_t height) = 0;

 protected:
  ~IFrameTap() = default;
};

class Window final : public Control {
 public:
  Window(allocators::IAllocator& allocator, graphics::IRenderer2D& renderer, const Theme& theme,
         const graphics::Extent2D& size);
  // Waits for background work, stops the handler thread. Do not destroy a window from inside a handler.
  ~Window();

  // Draws from now on with `renderer` (whose extent becomes the window's size): for a screen that changed its size. Nothing may be rendering
  // meanwhile (stop the RenderLoop first), and the old renderer may be destroyed afterwards. The controls are laid out again.
  void set_renderer(graphics::IRenderer2D& renderer);
  uint32_t scale_percent() const { return renderer_ ? renderer_->scale_percent() : 100; }      // the device's scale (HiDPI)
  // What the devices are (their scales and places, as one number): changes when a monitor's scale or place does.
  uint64_t views_signature() const {
    if (!renderer_) return 0;
    const uint32_t n = renderer_->device_views();
    uint64_t sig = n;
    for (uint32_t i = 0; i < n; ++i) {
      graphics::DeviceView v;
      if (!renderer_->device_view(i, &v)) continue;
      sig = sig * 1000003u + v.percent;
      sig = sig * 1000003u + static_cast<uint32_t>(v.origin_x);
      sig = sig * 1000003u + static_cast<uint32_t>(v.origin_y);
    }
    return sig;
  }
  // The scale of the device that shows the point (x, y) of the window (several devices at different scales: each monitor's), 0 when none does.
  uint32_t scale_at(int32_t x, int32_t y) const {
    if (!renderer_) return 0;
    const uint32_t n = renderer_->device_views();
    for (uint32_t i = 0; i < n; ++i) {
      graphics::DeviceView v;
      if (!renderer_->device_view(i, &v) || !v.units) continue;
      const graphics::Extent2D e = v.units->extent();
      if (x >= v.origin_x && y >= v.origin_y && int64_t{x} < int64_t{v.origin_x} + e.width && int64_t{y} < int64_t{v.origin_y} + e.height) return v.percent;
    }
    return 0;
  }
  // its size in device pixels; nothing (0 x 0) when it is drawn on several devices at different scales
  graphics::Extent2D device_extent() const { return renderer_ && renderer_->device_views() == 1 ? renderer_->device().extent() : graphics::Extent2D{}; }
  // The title bar is drawn when the title is not empty.
  void set_title(StringView title);
  static constexpr int32_t kTitleHeight = 20;

  Rect2D client_rect() const override;
  void paint(Painter& painter) override;

  // Lays out, draws everything (children, popup, cursor) and presents. Clears dirty(). The tree is locked
  // only while it is drawn, not while the finished frame is presented. Call from one thread at a time.
  void render();
  // Frames to `tap` too (null: to nobody); when this returns, the old tap is no longer called. Frames are drawn only when something changed, so
  // a tap that needs one now invalidates the window.
  void set_frame_tap(IFrameTap* tap);
  bool dirty() const { return __atomic_load_n(&dirty_, __ATOMIC_ACQUIRE); }
  // The clock of the window, in microseconds of uptime (any origin): makes carets blink. Call often, from any thread (Desktop::pump does). When a
  // control that shows a caret has the focus (or is the popup) and the caret's phase changed since the last call, the window is marked dirty.
  void tick(uint64_t now_us);
  // The last time given to tick(), in microseconds of uptime (0 before the first tick). Safe from any thread.
  uint64_t now_us() const { return __atomic_load_n(&now_us_, __ATOMIC_RELAXED); }
  // Is the caret in the shown half of its blink period? It stays shown for a moment after every key press and click, so it never blinks away
  // while you type. Without ticks it is always shown.
  bool caret_visible() const { return __atomic_load_n(&caret_hidden_, __ATOMIC_ACQUIRE) == 0; }
  // A control that animates (it asks for the next frame as soon as it has been drawn) says, while it paints, how long a frame should take at the most: the render loop then waits for the
  // rest of that time instead of drawing as fast as it can. The request lasts for the frame being drawn; the shortest of several counts. Safe from any thread.
  void request_frame_interval(uint64_t us) {
    uint64_t current = __atomic_load_n(&frame_interval_us_, __ATOMIC_ACQUIRE);
    while ((current == 0 || us < current) && !__atomic_compare_exchange_n(&frame_interval_us_, &current, us, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    }
  }
  uint64_t frame_interval_us() const { return __atomic_load_n(&frame_interval_us_, __ATOMIC_ACQUIRE); }
  // Something changed: wakes whoever waits in wait_for_frame(). Safe from any thread.
  void mark_dirty();
  // Waits until the window was marked dirty (or the timeout passed); true if it was. For render loops.
  bool wait_for_frame(uint64_t timeout_us) { return frame_event_.wait(timeout_us); }

  // --- Threads
  kernel::RecursiveMutex& ui_mutex() { return ui_mutex_; }
  // Runs `function` (any callable) with the UI lock held: the way another thread reads state that has no
  // thread-safe accessor, e.g. window.locked([&]{ copy(label.text()); }).
  template <class F>
  void locked(F&& function) {
    kernel::ScopedRecursiveMutex guard(ui_mutex_);
    function();
  }
  // Starts running fired handlers on threads of the window (see Handler); false if threads are not available (the
  // kernel has not started) or it already runs - handlers then run in the thread that fires them. Handlers are
  // sorted into lanes, one per application window (Control::handler_lane(), a Frame); a lane runs one handler at a
  // time in the order fired, different lanes run at the same time on up to kMaxHandlerThreads threads (started
  // when needed), so a slow handler of one application does not hold up the others.
  bool start_handler_thread();
  // Runs everything still queued, then ends the threads. Must not be called with the UI lock held or from
  // a handler.
  void stop_handler_thread();
  bool has_handler_thread() const { return __atomic_load_n(&handlers_on_, __ATOMIC_ACQUIRE); }
  static constexpr uint32_t kMaxHandlerThreads = 8;
  // Queues the handler (or calls it, see Handler). Safe from any thread.
  void dispatch(const Handler& handler, Control& sender);
  // Waits until no handler is queued or running; false on timeout. For shutdown and tests.
  // `except`: handlers of this lane (an application window's) do not count.
  bool wait_for_handlers(uint64_t timeout_us, const Control* except = nullptr);
  // Runs `work` on a new thread; when it returns `done` is fired with this window as sender. The UI stays
  // live meanwhile and `work` may use any setter. With no threads it simply runs both in the caller.
  bool run_async(void (*work)(void* context), void* context, Handler done = {});
  // Waits for run_async() work to finish; false on timeout.
  bool wait_for_background(uint64_t timeout_us);
  // Draws a small arrow at the mouse position (for relative-mouse setups with no hardware cursor).
  void show_cursor(bool show) {
    UiGuard lock(this);
    cursor_visible_ = show;
    mark_dirty();
  }

  // The clipboard the controls in this window copy to and paste from (nullptr: none; controls with a private fallback
  // then use that). It must outlive the window.
  void set_clipboard(kernel::Clipboard* clipboard) { __atomic_store_n(&clipboard_, clipboard, __ATOMIC_RELEASE); }
  kernel::Clipboard* clipboard() const { return __atomic_load_n(&clipboard_, __ATOMIC_ACQUIRE); }

  // --- Input, in window coordinates.
  void mouse_move(int32_t x, int32_t y);
  void mouse_button(int32_t x, int32_t y, MouseButton button, bool pressed);
  void mouse_wheel(int32_t x, int32_t y, int32_t delta);
  void mouse_wheel_x(int32_t x, int32_t y, int32_t delta);   // sideways: to the right is positive
  // Where the pointer is, whether a button is held down on a control (or a drag runs), and the control a press at (x, y) would go to (null: none). UI lock.
  Point pointer() const { return cursor_; }
  bool pointer_busy() const { return captured_ || drag_source_; }
  Control* control_at(int32_t x, int32_t y) {
    Point origin;
    return target_at(x, y, &origin);
  }
  void key(const KeyArgs& args);  // a key press (or repeat)
  // A key pressed or released, offered first to a focused control that takes raw keys (Control::wants_raw_keys()). True if it was used up -
  // delivered to that control, or a press taken by the key filter - and key() must not be called for it; false: go on as usual (key() for a
  // press, nothing for a release).
  bool raw_key(const KeyArgs& args, bool pressed);
  // A function that sees every key press before anything else does (a popup, the focused control); true means it was used up. For shortcuts
  // of the whole desktop. It runs on the thread that delivers input, with the UI lock held.
  using KeyFilter = bool (*)(void* context, const KeyArgs& args);
  void set_key_filter(KeyFilter filter, void* context) {
    UiGuard lock(this);
    key_filter_ = filter;
    key_filter_context_ = context;
  }

  // --- The modifier keys held (modifier:: bits) as of the last input event. Pointer events carry none of their own, so a control that gives
  // Shift+click or Ctrl+click a meaning (a list with an extended selection) asks here. Whoever feeds the window its input keeps it up to date.
  void set_held_modifiers(uint8_t modifiers) { __atomic_store_n(&held_modifiers_, modifiers, __ATOMIC_RELEASE); }
  uint8_t held_modifiers() const { return __atomic_load_n(&held_modifiers_, __ATOMIC_ACQUIRE); }

  // --- The lock keys (hardware::lock_key:: bits: Num Lock, Caps Lock, Scroll Lock) as the keyboards have them, as of the last key event: what
  // the keyboard's LEDs show. A control that hands the keyboard on as it is (a remote desktop) tells the other end; the input pump also types
  // capitals and keypad digits by it. Whoever feeds the window its input keeps it up to date (InputPump: from the keyboard drivers). Safe from
  // any thread.
  void set_lock_keys(uint8_t locks) { __atomic_store_n(&lock_keys_, static_cast<uint8_t>(locks & hardware::lock_key::kAll), __ATOMIC_RELEASE); }
  uint8_t lock_keys() const { return __atomic_load_n(&lock_keys_, __ATOMIC_ACQUIRE); }
  bool caps_lock() const { return (lock_keys() & hardware::lock_key::kCapsLock) != 0; }
  bool num_lock() const { return (lock_keys() & hardware::lock_key::kNumLock) != 0; }
  bool scroll_lock() const { return (lock_keys() & hardware::lock_key::kScrollLock) != 0; }

  // --- Drag and drop between controls (also in different windows of the manager). A control that sees the mouse move far enough
  // with the button held calls begin_drag() with what it carries (`text`, e.g. a file's full path); the pointer then shows the last
  // part of the text. When the button is released the controls under the pointer are asked accept_drop() (the nearest first) and the
  // first that says yes gets on_drop(). Escape cancels. Only one drag at a time; false if one is running or `source` is not the
  // control that holds the mouse.
  // `label` is what the pointer shows (default: the last part of `text`, after the final '/').
  bool begin_drag(Control* source, StringView text, StringView label = StringView());
  bool dragging() const { return drag_source_ != nullptr; }
  StringView drag_text() const { return drag_text_.view(); }
  void cancel_drag();   // (the source is told, see Control::on_drag_ended)
  // Drops `text` at (x, y) as if a drag of it had been released there, with no source (an item a program dragged out of its window): the controls under
  // the point are asked accepts_drop() and the first that says yes gets on_drop(). False when none took it.
  bool drop_at(int32_t x, int32_t y, StringView text);
  bool drop_pending() const { return drop_target_ != nullptr; }      // a drop waits for the handler thread (drop_at would refuse another)
  // A drag with no source over the window (an item a program drags, before it is let go): shown at the pointer like the window's own drags (`label`, else
  // the last part of the text), the control following drags under (x, y) is told (Control::on_drag_over), and the answer is whether a control there
  // would take it (accepts_drop; nothing is dropped). outside_drag_end() ends it. Refused (false) while the window's own drag runs.
  bool outside_drag_at(int32_t x, int32_t y, StringView text, StringView label = StringView());
  void outside_drag_end();
  bool outside_dragging() const { return outside_drag_; }

  // --- Focus. Tab / Shift+Tab move it through focusable controls in tree order.
  Control* focus() const { return focus_; }
  void set_focus(Control* control);
  void focus_next(bool forward);
  // Restricts Tab/Shift+Tab (and the initial focus) to the controls inside `scope`, e.g. the active
  // window; nullptr = the whole tree. If the focus is outside the new scope it moves to the first
  // focusable control inside it (or to none).
  void set_focus_scope(Control* scope);

  // --- One popup at a time, drawn above the tree and given input first. `owner` is told when it
  // closes. (x, y) is where its top left should go; it is moved to stay inside the window. The popup
  // is not part of the tree and is not owned by the window.
  bool open_popup(Control* popup, Control* owner, int32_t x, int32_t y);
  void close_popup();
  Control* popup() const { return popup_; }
  Control* popup_owner() const { return popup_owner_; }

  // Called by Control::remove so no pointer to a removed control lingers.
  void control_removed(Control* control);
  // Called when a control in this window is destroyed: queued handlers of it are dropped (one already
  // running is waited for, except from the handler thread itself) and no pointer to it lingers.
  void control_destroyed(Control* control);

 private:
  // The pointer at cursor_ (the frame's renderer, clip reset): the shape the control under it asks for.
  void draw_pointer(Painter& painter, CursorShape shape, const Control* under);
  Control* target_at(int32_t x, int32_t y, Point* origin);
  void deliver_move(Control* target, const Point& origin, int32_t x, int32_t y);
  static bool is_inside(const Control* ancestor, const Control* c);
  void finish_drag(int32_t x, int32_t y);
  static void run_drop(void* window, Control& target);
  uint32_t collect_focusable(Control* from, Control** out, uint32_t count, uint32_t capacity);

  struct Pending {
    Handler handler;
    Control* sender;
    const Control* lane;  // only compared, never used
  };
  // One handler thread; `lane` and `sender` are set while it runs a handler.
  struct Worker {
    kernel::Thread* thread = nullptr;
    const Control* lane = nullptr;
    const Control* sender = nullptr;
    bool busy = false;
  };
  static void handler_main(void* window);
  void run_handlers();
  const Control* lane_of(const Control& sender);
  // With queue_mutex_ held.
  bool lane_busy(const Control* lane) const;
  bool any_busy(const Control* except = nullptr) const;
  bool spawn_worker();  // (false: no thread to be had)

  graphics::IRenderer2D* renderer_;
  const Theme& theme_;
  String title_;
  Control* focus_ = nullptr;
  Control* focus_scope_ = nullptr;
  Control* hover_ = nullptr;
  Control* captured_ = nullptr;
  Control* popup_ = nullptr;
  Control* popup_owner_ = nullptr;
  KeyFilter key_filter_ = nullptr;
  void* key_filter_context_ = nullptr;
  void turn_wheel(int32_t x, int32_t y, int32_t delta, bool sideways);
  uint8_t held_modifiers_ = 0;                  // (atomic: set by the input pump, read by controls)
  uint8_t lock_keys_ = hardware::lock_key::kInitial;   // (atomic: set by the input pump, read by controls)
  Control* drag_source_ = nullptr;
  String drag_text_, drag_label_;
  Control* drop_target_ = nullptr;   // the drop waiting for the handler thread
  Control* drag_over_ = nullptr;     // the control following the drag (Control::tracks_drag)
  bool outside_drag_ = false;        // a drag with no source is over the window (drag_text_ / drag_label_ are its)
  bool outside_taken_ = false;       // and a control under the pointer would take it
  void track_drag(int32_t x, int32_t y);
  void leave_drag(const Control* keep);      // drag_over_ is told the drag left (unless it is `keep`)
  Control* offer_drop(int32_t x, int32_t y, StringView text, const Control* source);      // the control that took it (null: none)
  const Control* drop_source_ = nullptr;
  String drop_text_;
  Point drop_point_;
  kernel::Clipboard* clipboard_ = nullptr;
  Point cursor_;
  bool cursor_visible_ = false;
  bool dirty_ = true;
  uint64_t frame_interval_us_ = 0;   // request_frame_interval(), for the frame being drawn
  static constexpr uint64_t kCaretHalfPeriodUs = 530000;
  uint64_t now_us_ = 0, caret_epoch_us_ = 0;   // (under the UI lock)
  void restart_caret();
  uint8_t caret_hidden_ = 0;                    // 1 in the hidden half of the period (atomic: read by the painters)

  kernel::RecursiveMutex ui_mutex_;
  kernel::Event frame_event_{true};  // auto-reset: set when the window becomes dirty
  // The handler queue.
  kernel::Mutex queue_mutex_;
  kernel::Mutex tap_mutex_;       // (the tap is called and changed under it)
  IFrameTap* tap_ = nullptr;
  kernel::Semaphore queue_signal_{0};
  List<Pending> pending_;
  Worker workers_[kMaxHandlerThreads];
  uint32_t worker_count_ = 0;
  bool handlers_on_ = false;
  bool handler_stop_ = false;
  uint32_t background_ = 0;  // run_async() jobs in flight
};

}  // namespace gui
