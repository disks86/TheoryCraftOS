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

// Threading tests for the GUI: run with real threads (tests/HostThreads.cpp) under ThreadSanitizer.
// They check that a slow button handler cannot stop painting or input, that handlers run in order on
// their own thread, that any thread may change controls while the window is painted and fed input (the
// stress test would trip ThreadSanitizer on any unlocked access), that run_async() works, and that
// destroying a control cancels or waits for its handlers.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <new>
#include <string>
#include <thread>
#include <vector>
#include "Desktop/Desktop.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/RenderLoop.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/AllocatedView.hpp"

using namespace gui;
namespace key = hardware::key;

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::atomic<int> g_failed{0};
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

static uint64_t now_us() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return uint64_t{static_cast<uint64_t>(ts.tv_sec)} * 1000000 + static_cast<uint64_t>(ts.tv_nsec) / 1000;
}
static void sleep_ms(unsigned ms) { kernel::sleep_us(uint64_t{ms} * 1000); }

struct Screen {
  TestAllocator& a;
  graphics::Surface surface;
  graphics::SoftwareRenderer2D renderer;
  Screen(TestAllocator& alloc, uint32_t w, uint32_t h) : a(alloc), surface(make(alloc, w, h)), renderer(surface) {}
  ~Screen() { release_view(a, surface.pixels); }
  static graphics::Surface make(TestAllocator& a, uint32_t w, uint32_t h) {
    graphics::Surface s;
    s.pixels = allocate_view<uint32_t>(a, w * h);
    s.width = w; s.height = h; s.pitch = w;
    for (uint32_t& p : s.pixels) p = 0;
    return s;
  }
};

static void click(Window& w, int32_t x, int32_t y) {
  w.mouse_move(x, y);
  w.mouse_button(x, y, MouseButton::Left, true);
  w.mouse_button(x, y, MouseButton::Left, false);
}
static Point center(Control& c) {
  const Point o = c.window_origin();
  return {o.x + static_cast<int32_t>(c.bounds().width) / 2, o.y + static_cast<int32_t>(c.bounds().height) / 2};
}
static std::string read_text(Window& w, const Label& l) {
  std::string out;
  w.locked([&] { out.assign(l.text().data(), static_cast<size_t>(l.text().size())); });
  return out;
}

// --- 1. A slow handler stops neither painting nor input ---------------------------------

struct SlowState {
  Label* result;
  std::atomic<int> started{0}, finished{0};
  std::atomic<kernel::Thread*> ran_on{nullptr};
};

static void slow_handler(void* context, Control&) {
  auto* s = static_cast<SlowState*>(context);
  s->ran_on = kernel::current_thread();
  ++s->started;
  sleep_ms(400);
  s->result->set_text("handler done");  // a handler may change the UI from its own thread
  ++s->finished;
}

static void test_slow_handler() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    Button button(a);
    Label result(a), ticker(a);
    button.set_dock(DockStyle::Top); result.set_dock(DockStyle::Top); ticker.set_dock(DockStyle::Top);
    button.set_text("Slow");
    w.add(&button); w.add(&result); w.add(&ticker);
    SlowState state{&result};
    button.on_click({slow_handler, &state});
    w.layout();
    CHECK(w.start_handler_thread());
    CHECK(!w.start_handler_thread());  // only once
    RenderLoop loop(w);
    CHECK(loop.start());
    sleep_ms(50);
    const uint32_t frames_before = loop.frames();

    const uint64_t t0 = now_us();
    const Point p = center(button);
    click(w, p.x, p.y);
    const uint64_t click_us = now_us() - t0;
    CHECK(click_us < 100000);  // delivering the click did not wait for the 400 ms handler

    // While the handler sleeps the UI stays alive: input is processed, properties change, frames are drawn.
    while (state.started == 0) sleep_ms(1);
    CHECK(state.ran_on.load() != kernel::current_thread());
    for (int i = 0; i < 20; ++i) {
      char text[16];
      snprintf(text, sizeof(text), "tick %d", i);
      ticker.set_text(text);
      w.mouse_move(10 + i, 10 + i);
      sleep_ms(10);
    }
    CHECK(state.finished == 0);  // the handler is still busy ...
    CHECK(loop.frames() >= frames_before + 5);  // ... yet frames were drawn meanwhile
    CHECK(read_text(w, ticker) == "tick 19");
    CHECK(w.wait_for_handlers(3000000));
    CHECK(state.finished == 1 && read_text(w, result) == "handler done");
    loop.stop();
    CHECK(!loop.running());
    w.stop_handler_thread();
    CHECK(!w.has_handler_thread());
  }
  CHECK(a.live == 0);
}

// --- 1b. A slow handler in one application window does not hold up another -------------------

struct LaneState {
  std::atomic<bool> release{false}, slow_started{false}, slow_done{false}, fast_done{false};
  std::atomic<int> same_lane_order{0};
};
static void lane_slow(void* context, Control&) {
  auto* s = static_cast<LaneState*>(context);
  s->slow_started = true;
  for (int i = 0; i < 600 && !s->release; ++i) sleep_ms(5);
  s->slow_done = true;
}
static void lane_fast(void* context, Control&) { static_cast<LaneState*>(context)->fast_done = true; }
static void lane_second(void* context, Control&) {   // (same lane as the slow one: must come after it)
  auto* s = static_cast<LaneState*>(context);
  s->same_lane_order = s->slow_done ? 1 : -1;
}

static void test_lanes() {
  TestAllocator a;
  {
    Screen screen(a, 400, 300);
    Theme theme;
    Window w(a, screen.renderer, theme, {400, 300});
    Frame one(a), two(a);
    Button slow(a), second(a), fast(a);
    slow.set_dock(DockStyle::Top); second.set_dock(DockStyle::Top); fast.set_dock(DockStyle::Top);
    one.set_bounds({0, 0, 190, 200}); two.set_bounds({200, 0, 190, 200});
    one.add(&slow); one.add(&second); two.add(&fast);
    w.add(&one); w.add(&two);
    LaneState state;
    slow.on_click({lane_slow, &state});
    second.on_click({lane_second, &state});
    fast.on_click({lane_fast, &state});
    CHECK(w.start_handler_thread());
    slow.click();
    for (int i = 0; i < 400 && !state.slow_started; ++i) sleep_ms(5);
    CHECK(state.slow_started);
    second.click();  // queued behind the slow handler of the same window
    fast.click();    // another window: runs at once, on another thread
    for (int i = 0; i < 400 && !state.fast_done; ++i) sleep_ms(5);
    CHECK(state.fast_done);
    CHECK(!state.slow_done);
    CHECK(state.same_lane_order.load() == 0);
    state.release = true;
    CHECK(w.wait_for_handlers(3000000));
    CHECK(state.slow_done);
    CHECK(state.same_lane_order.load() == 1);
    w.stop_handler_thread();
    CHECK(!w.has_handler_thread());
  }
  CHECK(a.live == 0);
}

// --- 2. Handlers run in the order they were fired, one at a time ----------------------------

struct OrderState {
  std::atomic<int> concurrent{0}, max_concurrent{0};
  int seen[64];
  std::atomic<int> count{0};
};

struct Numbered {
  OrderState* state;
  int number;
};

static void order_handler(void* context, Control&) {
  auto* n = static_cast<Numbered*>(context);
  OrderState* s = n->state;
  const int now = ++s->concurrent;
  if (now > s->max_concurrent) s->max_concurrent = now;
  s->seen[s->count++] = n->number;
  if (n->number % 8 == 0) sleep_ms(1);
  --s->concurrent;
}

static void test_handler_order() {
  TestAllocator a;
  {
    Screen screen(a, 200, 100);
    Theme theme;
    Window w(a, screen.renderer, theme, {200, 100});
    OrderState state;
    Numbered numbers[50];
    Button* buttons = static_cast<Button*>(malloc(sizeof(Button) * 50));
    for (int i = 0; i < 50; ++i) {
      new (&buttons[i]) Button(a);
      numbers[i] = {&state, i};
      buttons[i].on_click({order_handler, &numbers[i]});
      w.add(&buttons[i]);
    }
    CHECK(w.start_handler_thread());
    for (int i = 0; i < 50; ++i) buttons[i].click();  // fired from the test thread, queued
    CHECK(w.wait_for_handlers(3000000));
    CHECK(state.count == 50 && state.max_concurrent == 1);
    bool ordered = true;
    for (int i = 0; i < 50; ++i) ordered = ordered && state.seen[i] == i;
    CHECK(ordered);
    // Without a handler thread a handler runs in the firing thread, before click() returns.
    w.stop_handler_thread();
    state.count = 0;
    buttons[7].click();
    CHECK(state.count == 1 && state.seen[0] == 7);
    for (int i = 0; i < 50; ++i) {
      w.remove(&buttons[i]);
      buttons[i].~Button();
    }
    free(buttons);
  }
  CHECK(a.live == 0);
}

// --- 3. Stress: many threads change the UI while it is drawn and fed input --------------------

static void test_stress() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    MenuBar bar(a);
    WindowManager mgr(a);
    Panel side(a);
    Label label(a);
    TextBox box(a);
    DropDown drop(a);
    Panel dynamic(a);
    bar.set_dock(DockStyle::Top);
    side.set_dock(DockStyle::Left); side.set_size(220, 0);
    mgr.set_dock(DockStyle::Fill);
    label.set_dock(DockStyle::Top); box.set_dock(DockStyle::Top); drop.set_dock(DockStyle::Top);
    dynamic.set_dock(DockStyle::Fill);
    Menu* menu = bar.add_menu("File");
    MenuItem* item_a = menu->add_item("Alpha");
    MenuItem* item_b = menu->add_item("Beta");
    side.add(&label); side.add(&box); side.add(&drop); side.add(&dynamic);
    w.add(&bar); w.add(&side); w.add(&mgr);
    w.layout();
    CHECK(w.start_handler_thread());
    RenderLoop loop(w);
    CHECK(loop.start());

    std::atomic<bool> stop{false};
    std::atomic<int> ops{0};
    auto worker = [&](int id) {
      unsigned n = static_cast<unsigned>(id) * 7919u;
      while (!stop) {
        ++n;
        char text[32];
        snprintf(text, sizeof(text), "w%d #%u", id, n);
        switch ((n + static_cast<unsigned>(id)) % 8) {
          case 0: label.set_text(text); break;
          case 1: box.set_text(text); break;
          case 2:
            drop.add_item(text);
            {
              int count = 0;
              w.locked([&] { count = drop.item_count(); });  // plain getters need the lock off the UI thread
              if (count > 6) drop.clear_items();
            }
            break;
          case 3: {  // controls come and go
            Button* b = new Button(a);
            b->set_text(text);
            b->set_dock(DockStyle::Top);
            dynamic.add(b);
            b->set_text("changed");
            dynamic.remove(b);
            delete b;
            break;
          }
          case 4:
            item_a->set_enabled(n % 2);
            item_b->set_checked(n % 3 == 0);
            break;
          case 5: {  // windows come and go
            Frame* f = new Frame(a);
            f->set_title(text);
            f->set_bounds({static_cast<int32_t>(n % 200), static_cast<int32_t>(n % 150), 240, 160});
            mgr.add_window(f);
            f->minimize();
            f->restore();
            f->maximize();
            f->maximize();
            mgr.activate(f);
            mgr.close_window(f);
            delete f;
            break;
          }
          case 6: w.set_title(text); break;
          default:
            side.set_visible(n % 5 != 0);
            side.set_enabled(true);
            break;
        }
        ++ops;
      }
    };
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i) workers.emplace_back(worker, i);

    // Meanwhile this thread is the input thread: moves, clicks (menu, drop-down, text box), keys.
    const uint64_t end = now_us() + 1500000;
    unsigned tick = 0;
    while (now_us() < end) {
      ++tick;
      w.mouse_move(static_cast<int32_t>(tick * 13 % 800), static_cast<int32_t>(tick * 7 % 600));
      if (tick % 9 == 0) click(w, 12, 10);                 // the File menu title
      if (tick % 11 == 0) click(w, 100, 60);
      if (tick % 13 == 0) { KeyArgs k; k.character = 'a'; k.usage = key::kA; w.key(k); }
      if (tick % 17 == 0) { KeyArgs k; k.usage = key::kEscape; w.key(k); }
      if (tick % 19 == 0) w.locked([&] { (void)label.text().size(); (void)drop.item_count(); });
      sleep_ms(1);
    }
    stop = true;
    for (std::thread& t : workers) t.join();
    CHECK(ops > 100);
    CHECK(loop.frames() > 10);
    loop.stop();
    CHECK(w.wait_for_handlers(2000000));
    w.stop_handler_thread();
    // Still consistent: render once more on this thread, no frames or windows left over.
    w.render();
    CHECK(mgr.window_count() == 0 && dynamic.child_count() == 0);
    printf("  stress: %d operations, %u frames\n", ops.load(), loop.frames());
  }
  CHECK(a.live == 0);
}

// --- 4. run_async -------------------------------------------------------------------------------

struct AsyncState {
  Label* progress;
  Label* done_label;
  std::atomic<kernel::Thread*> work_thread{nullptr}, done_thread{nullptr};
  std::atomic<int> works{0}, dones{0};
};

static void async_work(void* context) {
  auto* s = static_cast<AsyncState*>(context);
  s->work_thread = kernel::current_thread();
  for (int i = 0; i < 5; ++i) {
    char text[16];
    snprintf(text, sizeof(text), "step %d", i);
    s->progress->set_text(text);
    sleep_ms(20);
  }
  ++s->works;
}

static void async_done(void* context, Control&) {
  auto* s = static_cast<AsyncState*>(context);
  s->done_thread = kernel::current_thread();
  s->done_label->set_text("finished");
  ++s->dones;
}

static void test_run_async() {
  TestAllocator a;
  {
    Screen screen(a, 200, 100);
    Theme theme;
    Window w(a, screen.renderer, theme, {200, 100});
    Label progress(a), done(a);
    w.add(&progress); w.add(&done);
    CHECK(w.start_handler_thread());
    AsyncState state{&progress, &done};
    const uint64_t t0 = now_us();
    CHECK(w.run_async(async_work, &state, {async_done, &state}));
    CHECK(now_us() - t0 < 50000);  // returned at once, the work takes 100 ms
    CHECK(w.wait_for_background(3000000));
    CHECK(w.wait_for_handlers(3000000));
    CHECK(state.works == 1 && state.dones == 1);
    CHECK(read_text(w, progress) == "step 4" && read_text(w, done) == "finished");
    CHECK(state.work_thread.load() != kernel::current_thread());
    CHECK(state.done_thread.load() != state.work_thread.load());  // the completion runs on the handler thread
    w.stop_handler_thread();
  }
  CHECK(a.live == 0);
}

// --- 5. Destroying controls ------------------------------------------------------------------------

struct PurgeState {
  std::atomic<int> a_runs{0}, b_runs{0};
  std::atomic<int> c_started{0}, c_finished{0};
};

static void purge_a(void* context, Control&) { sleep_ms(250); ++static_cast<PurgeState*>(context)->a_runs; }
static void purge_b(void* context, Control&) { ++static_cast<PurgeState*>(context)->b_runs; }
static void purge_c(void* context, Control&) {
  auto* s = static_cast<PurgeState*>(context);
  ++s->c_started;
  sleep_ms(200);
  ++s->c_finished;
}

static void test_destroying_controls() {
  TestAllocator a;
  {
    Screen screen(a, 300, 200);
    Theme theme;
    Window w(a, screen.renderer, theme, {300, 200});
    Button first(a);
    first.set_dock(DockStyle::Top);
    w.add(&first);
    w.layout();
    CHECK(w.start_handler_thread());
    PurgeState state;
    first.on_click({purge_a, &state});

    // A handler queued for a control that is destroyed before it runs never runs.
    first.click();                       // occupies the handler thread for 250 ms
    {
      Button doomed(a);
      doomed.on_click({purge_b, &state});
      w.add(&doomed);
      doomed.click();                    // queued behind the slow one
      w.remove(&doomed);                 // taken out of the window ... and destroyed here
    }
    CHECK(w.wait_for_handlers(3000000));
    CHECK(state.a_runs == 1 && state.b_runs == 0);

    // A handler that is running right now is waited for.
    {
      Button busy(a);
      busy.on_click({purge_c, &state});
      w.add(&busy);
      busy.click();
      while (state.c_started == 0) sleep_ms(1);
      const uint64_t t0 = now_us();
    } // ~Button waits for the handler to finish before the control disappears
    CHECK(state.c_finished == 1);
    w.stop_handler_thread();
  }
  CHECK(a.live == 0);
}

// --- 6. The desktop with its threads ---------------------------------------------------------------------

struct FakeKeyboard final : hardware::IKeyboard {
  hardware::KeyEvent events[32]; int head = 0, tail = 0;
  const char* name() const override { return "fake keyboard"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  bool poll(hardware::KeyEvent* out) override { if (head == tail) return false; *out = events[head++]; return true; }
  uint8_t modifiers() const override { return 0; }
  void push(uint8_t usage) { events[tail++] = {usage, true}; events[tail++] = {usage, false}; }
};

struct FakeMouse final : hardware::IMouse {
  hardware::MouseEvent events[32]; int head = 0, tail = 0;
  const char* name() const override { return "fake tablet"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  bool poll(hardware::MouseEvent* out) override { if (head == tail) return false; *out = events[head++]; return true; }
  bool is_absolute() const override { return true; }
  uint32_t max_x() const override { return 32767; }
  uint32_t max_y() const override { return 32767; }
  void at(uint32_t x, uint32_t y, uint8_t buttons) { events[tail++] = {0, 0, 0, buttons, true, x, y, 32767, 32767}; }
};

template <typename Condition>
static bool wait_until(desktop::Desktop& d, uint64_t timeout_us, Condition condition) {
  const uint64_t end = now_us() + timeout_us;
  uint64_t uptime = 0;
  while (now_us() < end) {
    d.pump(uptime += 20000);
    if (condition(d)) return true;
    sleep_ms(5);
  }
  return false;
}

// A database that takes its time: "slow" runs until it is stopped, and the list of tables waits for `gate`.
struct SlowConnection final : database::IConnection {
  SlowConnection(TestAllocator& a, int* sessions, int* running, int* gate) : alloc(a), error(a), sessions_(sessions), running_(running), gate_(gate) { __atomic_fetch_add(sessions_, 1, __ATOMIC_ACQ_REL); }
  ~SlowConnection() { __atomic_fetch_sub(sessions_, 1, __ATOMIC_ACQ_REL); }
  TestAllocator& alloc;
  database::DbError error;
  int *sessions_, *running_, *gate_;
  const char* driver_name() const override { return "slow"; }
  bool is_open() const override { return true; }
  StringView server_version() const override { return "1"; }
  bool encrypted() const override { return false; }
  using IConnection::execute;
  database::DbStatus execute(StringView sql, ArrayView<const database::DbParam>, UniquePointer<database::IResultSet>* result) override {
    clear_cancel();
    if (sql.equals("slow")) {
      __atomic_fetch_add(running_, 1, __ATOMIC_ACQ_REL);
      while (!cancel_requested()) sleep_ms(1);
      __atomic_fetch_sub(running_, 1, __ATOMIC_ACQ_REL);
      error.set(database::DbStatus::Cancelled, "stopped");
      return database::DbStatus::Cancelled;
    }
    auto rs = UniquePointer<database::TextResultSet>::make(alloc, alloc);
    rs->add_column("n", database::DbType::Integer);
    rs->begin_row();
    rs->add_cell("1");
    rs->set_command("SELECT 1", 1);
    if (result) *result = UniquePointer<database::IResultSet>(util::move(rs));
    return database::DbStatus::Ok;
  }
  bool can_cancel() const override { return true; }
  database::DbStatus begin() override { return database::DbStatus::Ok; }
  database::DbStatus commit() override { return database::DbStatus::Ok; }
  database::DbStatus rollback() override { return database::DbStatus::Ok; }
  bool in_transaction() const override { return false; }
  database::DbStatus ping() override { return database::DbStatus::Ok; }
  const database::DbError& last_error() const override { return error; }
  void close() override {}
  database::DbCatalogShape catalog_shape() const override {
    static const database::DbObjectKind kObjects[] = {database::DbObjectKind::Table};
    database::DbCatalogShape shape;
    shape.objects = ArrayView<const database::DbObjectKind>(kObjects, 1);
    return shape;
  }
  database::DbStatus list_objects(database::DbObjectKind kind, const database::DbScope&, database::DbObjectList* out) override {
    out->clear();
    while (!__atomic_load_n(gate_, __ATOMIC_ACQUIRE) && !cancel_requested()) sleep_ms(1);
    if (cancel_requested()) return database::DbStatus::Cancelled;
    for (int i = 0; i < 50; ++i) {
      database::DbObject o(alloc);
      o.kind = kind;
      o.name.assign("table");
      out->push_back(util::move(o));
    }
    return database::DbStatus::Ok;
  }
};
struct SlowDriver final : database::IDatabaseDriver {
  explicit SlowDriver(TestAllocator& a) : alloc(a) {}
  TestAllocator& alloc;
  int sessions = 0, running = 0, gate = 0;
  const char* name() const override { return "slow"; }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("slow"); }
  uint16_t default_port() const override { return 1; }
  bool needs_transport() const override { return false; }
  database::DbStatus connect(const database::ConnectionOptions&, database::IDatabaseTransport&, UniquePointer<database::IConnection>* c, database::DbError*) override {
    sleep_ms(5);
    *c = UniquePointer<database::IConnection>(UniquePointer<SlowConnection>::make(alloc, alloc, &sessions, &running, &gate));
    return database::DbStatus::Ok;
  }
};

// The Database window with its worker threads: queries run side by side while the window answers, Stop ends one, and the window closes (and is taken down)
// while servers are still at work.
static void test_database_threads() {
  TestAllocator a;
  {
    SlowDriver driver(a);
    database::DatabaseManager databases(a);
    databases.add_driver(&driver);
    auto count = [](int& v) { return __atomic_load_n(&v, __ATOMIC_ACQUIRE); };
    for (int round = 0; round < 3; ++round) {
      Screen screen(a, 1024, 768);
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_databases(&databases);
      d.set_settings(nullptr, "slow://localhost/x");
      CHECK(d.start());
      __atomic_store_n(&driver.gate, 0, __ATOMIC_RELEASE);
      desktop::DatabaseQuery* q = d.open_database_query();
      desktop::DatabaseQuery* other = d.open_database_query();   // (one that is made and freed with its window)
      d.window().locked([&] {
        q->editor().set_text("slow");
        CHECK(q->run_script());
        q->new_document();
        q->editor().set_text("slow");
        CHECK(q->run_script() && !q->run_script());
        other->editor().set_text("slow");
        CHECK(other->run_script());
        q->navigator().connect_source();
      });
      CHECK(wait_until(d, 5000000, [&](desktop::Desktop&) { return count(driver.running) == 3; }));
      // Stop ends the query in front; the others go on, and the first one answers again.
      d.window().locked([&] { q->stop(); });
      CHECK(wait_until(d, 5000000, [&](desktop::Desktop&) { return count(driver.running) == 2 && !q->active().running(); }));
      d.window().locked([&] {
        q->editor().set_text("SELECT 1");
        CHECK(q->run_script());
      });
      CHECK(wait_until(d, 5000000, [&](desktop::Desktop&) { return !q->active().running(); }));
      d.window().locked([&] { CHECK(q->active().result_count() == 1 && q->query(0).running()); });
      if (round == 0) {   // the tree fills once the server answers
        const int32_t folder = [&] {
          int32_t node = -1;
          wait_until(d, 5000000, [&](desktop::Desktop&) {
            bool there = false;
            d.window().locked([&] {
              gui::TreeView& tree = q->navigator().tree();
              node = tree.child_count(tree.child_at(-1, 0)) ? tree.child_at(tree.child_at(-1, 0), 0) : -1;
              there = node >= 0 && tree.node_text(node).equals("Tables");
            });
            return there;
          });
          return node;
        }();
        CHECK(folder >= 0);
        d.window().locked([&] { q->navigator().tree().set_expanded(folder, true); });
        __atomic_store_n(&driver.gate, 1, __ATOMIC_RELEASE);
        CHECK(wait_until(d, 5000000, [&](desktop::Desktop&) { bool full = false; d.window().locked([&] { full = q->navigator().tree().child_count(folder) == 50; }); return full; }));
      } else {
        d.window().locked([&] {
          gui::TreeView& tree = q->navigator().tree();
          if (tree.child_count(tree.child_at(-1, 0))) tree.set_expanded(tree.child_at(tree.child_at(-1, 0), 0), true);
        });
      }
      if (round < 2) {   // closed with queries that still run: their sessions end, and the second window is freed
        d.window().locked([&] {
          for (uint32_t i = 0; i < q->query_count(); ++i) q->query(i).editor().mark_saved();
          other->editor().mark_saved();
          q->close();
          other->close();
        });
        CHECK(wait_until(d, 5000000, [&](desktop::Desktop&) { return count(driver.running) == 0 && count(driver.sessions) == 0; }));
        CHECK(wait_until(d, 5000000, [&](desktop::Desktop& x) { return x.database_query().idle(); }));
      }
      d.stop();
    }
    CHECK(count(driver.running) == 0 && count(driver.sessions) == 0);
  }
  CHECK(a.live == 0);
}

// An SMTP and IMAP server that waits until the test lets it answer.
struct SlowMailTransport final : network::mail::IMailTransport {
  explicit SlowMailTransport(TestAllocator& allocator) : allocator(allocator) {}
  TestAllocator& allocator;
  std::atomic<bool> release{false};
  std::atomic<int> sends{0}, receives{0};
  std::atomic<kernel::Thread*> send_thread{nullptr}, receive_thread{nullptr};
  bool send(const network::mail::MailAccount& account, const network::mail::OutgoingMail& outgoing, String* error) override {
    return send(account, outgoing, error, nullptr, nullptr);
  }
  bool send(const network::mail::MailAccount&, const network::mail::OutgoingMail&, String* error, network::mail::MailCancelCheck cancelled,
            void* cancel_context) override {
    send_thread.store(kernel::current_thread());
    ++sends;
    while (!release.load()) {
      if (cancelled && cancelled(cancel_context)) {
        if (error) error->assign("cancelled");
        return false;
      }
      kernel::sleep_us(1000);
    }
    return true;
  }
  bool receive(const network::mail::MailAccount& account, List<network::mail::IncomingMail>* out, String* error) override {
    return receive(account, out, error, nullptr, nullptr);
  }
  bool receive(const network::mail::MailAccount&, List<network::mail::IncomingMail>* out, String* error, network::mail::MailCancelCheck cancelled,
               void* cancel_context) override {
    receive_thread.store(kernel::current_thread());
    ++receives;
    while (!release.load()) {
      if (cancelled && cancelled(cancel_context)) {
        if (error) error->assign("cancelled");
        return false;
      }
      kernel::sleep_us(1000);
    }
    network::mail::IncomingMail message(allocator);
    message.from.assign("server@example.com");
    message.to.assign("me@example.com");
    message.subject.assign("Delivered in the background");
    message.body.assign("From IMAP.");
    message.remote_id.assign("77");
    out->push_back(static_cast<network::mail::IncomingMail&&>(message));
    return true;
  }
};

// Send and Receive talk to the server on a thread of their own: the window stays usable and answers while the server is slow.
static void test_email_threads() {
  TestAllocator a;
  {
    Screen screen(a, 800, 600);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    SlowMailTransport mail(a);
    network::mail::MailAccount account(a);
    account.address.assign("me@example.com");
    account.smtp_host.assign("smtp.example.com");
    account.imap_host.assign("imap.example.com");
    desktop::Email* e = d.open_email();
    CHECK(e != nullptr);
    d.window().locked([&] {
      e->set_account(account);
      e->set_transport(&mail);
      CHECK(e->new_message());
      e->from_box().set_text("me@example.com");
      e->to_box().set_text("you@example.com");
      e->subject_box().set_text("Background hello");
      e->body_editor().set_text("Sent off the UI path.");
    });
    CHECK(d.start());
    const uint64_t started = now_us();
    CHECK(e->send_message());
    CHECK(now_us() - started < 100000);      // (did not wait for the server)
    CHECK(e->sending() && e->busy());
    CHECK(wait_until(d, 3000000, [&](desktop::Desktop&) { return mail.sends.load() == 1; }));
    CHECK(mail.send_thread.load() != kernel::current_thread());
    d.window().locked([&] {
      CHECK(e->status().equals("Sending..."));
      CHECK(!e->send_button().enabled() && !e->receive_button().enabled() && !e->new_button().enabled());
    });
    // The window works while the server has not answered: another folder opens at once.
    d.window().locked([&] { e->select_folder(desktop::MailFolder::Sent); });
    CHECK(e->folder() == desktop::MailFolder::Sent && e->message_count() == 0);
    mail.release = true;
    CHECK(wait_until(d, 3000000, [&](desktop::Desktop&) { return !e->busy(); }));
    d.window().locked([&] {
      CHECK(e->status().equals("Message sent."));
      CHECK(d.email_store().count(desktop::MailFolder::Sent) == 1 && e->message_count() == 1);
      CHECK(e->send_button().enabled() == false && e->new_button().enabled());
    });

    // Receive runs the same way: the window answers while IMAP waits, then the message appears in Inbox.
    mail.release = false;
    const uint64_t receive_started = now_us();
    CHECK(e->receive_mail());
    CHECK(now_us() - receive_started < 100000);
    CHECK(e->receiving() && e->busy());
    CHECK(wait_until(d, 3000000, [&](desktop::Desktop&) { return mail.receives.load() == 1; }));
    CHECK(mail.receive_thread.load() != kernel::current_thread());
    d.window().locked([&] {
      CHECK(e->status().equals("Receiving..."));
      CHECK(!e->receive_button().enabled() && !e->send_button().enabled());
      e->select_folder(desktop::MailFolder::Inbox);
    });
    CHECK(e->folder() == desktop::MailFolder::Inbox);
    mail.release = true;
    CHECK(wait_until(d, 3000000, [&](desktop::Desktop&) { return !e->busy(); }));
    d.window().locked([&] {
      CHECK(e->status().equals("Received 1 message."));
      CHECK(d.email_store().count(desktop::MailFolder::Inbox) == 1 && e->message_count() == 1);
      CHECK(!e->cancel_button().enabled() && !e->cancel_work());
    });

    // Cancel a Send that waits on the server: the worker stops, the window is free again, the message stays in the form and nothing goes to Sent.
    mail.release = false;
    d.window().locked([&] {
      CHECK(e->new_message());
      e->to_box().set_text("slow@example.com");
      e->subject_box().set_text("Slow server");
      e->body_editor().set_text("Wait for me.");
    });
    const int sends_before = mail.sends.load();
    CHECK(e->send_message() && e->sending());
    CHECK(wait_until(d, 3000000, [&](desktop::Desktop&) { return mail.sends.load() == sends_before + 1; }));
    d.window().locked([&] {
      CHECK(e->cancel_button().enabled());
      CHECK(e->cancel_work());
      CHECK(!e->cancel_button().enabled() && e->status().equals("Cancelling..."));
    });
    CHECK(wait_until(d, 1000000, [&](desktop::Desktop&) { return !e->busy(); }));
    d.window().locked([&] {
      CHECK(e->status().equals("The send was cancelled."));
      CHECK(e->composing() && e->dirty() && e->to_box().text().equals("slow@example.com"));
      CHECK(d.email_store().count(desktop::MailFolder::Sent) == 1);
      CHECK(e->send_button().enabled() && e->cancel_button().enabled() == false);
    });

    // Cancel a Receive that waits on the server: no message is added and the window is free again.
    mail.release = false;
    const int receives_before = mail.receives.load();
    CHECK(e->receive_mail() && e->receiving());
    CHECK(wait_until(d, 3000000, [&](desktop::Desktop&) { return mail.receives.load() == receives_before + 1; }));
    d.window().locked([&] { CHECK(e->cancel_work()); });
    CHECK(wait_until(d, 1000000, [&](desktop::Desktop&) { return !e->busy(); }));
    d.window().locked([&] {
      CHECK(e->status().equals("The receive was cancelled."));
      CHECK(d.email_store().count(desktop::MailFolder::Inbox) == 1);
      CHECK(e->receive_button().enabled() && !e->cancel_button().enabled());
    });
    d.stop();
  }
  CHECK(a.live == 0);
}

static void test_desktop_threads() {
  TestAllocator a;
  {
    Screen screen(a, 1024, 768);
    FakeKeyboard kb;
    FakeMouse mouse;
    desktop::Desktop d(a, screen.renderer, &kb, &mouse);
    CHECK(d.start());
    CHECK(d.window().has_handler_thread());
    // Start > Shut Down... with the pointer; the menu and the dialog appear while the loop pumps input.
    auto at = [&](int32_t x, int32_t y) { return std::pair<uint32_t, uint32_t>{static_cast<uint32_t>(x * 32768 / 1024), static_cast<uint32_t>(y * 32768 / 768)}; };
    auto press = [&](int32_t x, int32_t y) {
      const auto p = at(x, y);
      mouse.at(p.first, p.second, 0);
      mouse.at(p.first, p.second, hardware::mouse_button::kLeft);
      mouse.at(p.first, p.second, 0);
    };
    press(42, 752);  // Start
    CHECK(wait_until(d, 3000000, [](desktop::Desktop& x) { return x.start_button().open(); }));
    press(40, 696);  // Shut Down... (the last row, above the menu's search box: 736 - 28 - 2 - 20 / 2)
    CHECK(wait_until(d, 3000000, [](desktop::Desktop& x) { return x.shutdown_dialog().showing(); }));
    CHECK(!d.shutdown_requested());
    // The answer comes back from the handler thread. (Cancel is the default button: Tab goes to Shut Down.)
    kb.push(key::kTab);
    kb.push(key::kEnter);
    CHECK(wait_until(d, 3000000, [](desktop::Desktop& x) { return x.shutdown_requested(); }));
    CHECK(d.window().wait_for_handlers(2000000));
    CHECK(!d.shutdown_dialog().showing());
    // The render thread draws what the loop changed.
    for (int i = 0; i < 400 && d.frames_drawn() < 3; ++i) sleep_ms(5);
    CHECK(d.frames_drawn() >= 1);
    d.stop();
    CHECK(!d.window().has_handler_thread());
    // Drawn by the render thread: the desktop surface and the taskbar are on the screen.
    printf("  desktop pixel %08x, frames drawn %u, dirty %d\n", screen.surface.pixels[100 * 1024 + 500], d.frames_drawn(), d.window().dirty());
    CHECK(screen.surface.pixels[100 * 1024 + 500] == gui::Theme().desktop);
  }
  CHECK(a.live == 0);
}

// The assistant's tools work applications from its own thread while the desktop is drawn, its handlers run on theirs, and the user moves the mouse: every click and
// key arrives once and in order, also where one opens a dialog that the next is for.
static void test_desktop_assistant_tools_threads() {
  TestAllocator a;
  {
    Screen screen(a, 1024, 768);
    filesystem::RamFileSystem ram(a);
    for (const char* f : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(ram.create_directory(f) == filesystem::Status::Ok);
    FakeKeyboard kb;
    FakeMouse mouse;
    desktop::Desktop d(a, screen.renderer, &kb, &mouse);
    d.set_file_system(&ram);
    CHECK(d.start());
    struct Job {
      allocators::IAllocator* a;
      desktop::Desktop* d;
      int failed = 0, done = 0;
      void use(ai::ApplicationAction action, const char* wanted) {
        String out(*a);
        const bool works = d->assistant_applications().run(action, 8000, nullptr, &out);
        if (works && out.view().contains(wanted)) return;
        printf("  expected \"%s\", got: %s\n", wanted, out.c_str());
        ++failed;
      }
      static void main(void* self) {
        Job& j = *static_cast<Job*>(self);
        using Kind = ai::ApplicationAction::Kind;
        const auto action = [](Kind kind, const char* window, const char* control, const char* text = "") {
          ai::ApplicationAction x;
          x.kind = kind, x.window = window, x.control = control, x.text = text;
          return x;
        };
        for (int round = 0; round < 5; ++round) {
          String out(*j.a);
          for (const char* name : {"Calculator", "Text Editor"}) j.failed += !j.d->assistant_applications().open(name, &out);
          for (const char* key : {"C", "1", "2", "*", "1", "2", "="}) j.use(action(Kind::Click, "Calculator", key), "Clicked.");
          j.use(action(Kind::Look, "Calculator", ""), "value \"144\"");
          j.use(action(Kind::Type, "Text Editor", "", "The quick brown fox\njumps"), "The quick brown fox jumps");
          j.use(action(Kind::Press, "Text Editor", "", "ctrl+s"), "a dialog that must be answered first");
          j.use(action(Kind::Press, "Save", "", "escape"), "The window is closed now.");
          out.clear();
          j.failed += j.d->assistant_applications().run(action(Kind::Close, "Text Editor", ""), 8000, nullptr, &out) || !out.view().contains("it asks something first");
          const StringView answer = out.view();      // "..., in [123] Document 2."
          const uint64_t from = answer.rfind('['), to = answer.rfind(']');
          String dialog(*j.a);
          if (from == StringView::npos || to == StringView::npos || to < from || !dialog.assign(answer.substr(from, to + 1 - from))) return (void)(++j.failed, __atomic_store_n(&j.done, 1, __ATOMIC_RELEASE));
          j.use(action(Kind::Click, dialog.c_str(), "Don't Save"), "Clicked.");
          j.use(action(Kind::Close, "Calculator", ""), "Closed.");
        }
        __atomic_store_n(&j.done, 1, __ATOMIC_RELEASE);
      }
    } job{&a, &d};
    kernel::Thread* worker = kernel::spawn(&Job::main, &job, "tools");
    CHECK(worker != nullptr);
    uint32_t at = 0;
    CHECK(wait_until(d, 60000000, [&](desktop::Desktop&) {
      if (++at % 4 == 0 && at / 4 < 24) mouse.at(16000 + at * 8, 20000, 0);
      return __atomic_load_n(&job.done, __ATOMIC_ACQUIRE) != 0;
    }));
    kernel::join(worker);
    CHECK(job.failed == 0);
    d.stop();
  }
  CHECK(a.live == 0);
}

// The Start menu's installed applications are looked for on a thread of their own while the desktop runs: opening and closing the menu
// over and over while applications come and go leaves it listing what is on the disk, and choosing one starts it in a terminal.
static void put_file(filesystem::IFileSystem& fs, const char* path, ConstByteView data) {
  UniquePointer<filesystem::IFile> file;
  uint64_t written = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
  if (file) CHECK(file->write(0, data, &written) == filesystem::Status::Ok && written == data.size());
}

static int32_t start_item(desktop::Desktop& d, const char* text) {
  int32_t found = -1;
  d.window().locked([&] {
    const gui::Menu& menu = d.start_button().menu();
    for (uint32_t i = 0; i < menu.item_count(); ++i)
      if (menu.item(i)->text.view().equals(text)) found = static_cast<int32_t>(i);
  });
  return found;
}

static void test_desktop_installed_apps_threads() {
  namespace layout = filesystem::layout;
  TestAllocator a;
  {
    filesystem::RamFileSystem ram(a);
    for (const char* f : layout::kFolders) ram.create_directory(f);
    for (const char* f : layout::kLinuxFolders) ram.create_directory(f);
    ram.create_directory(layout::kLinuxApplications);
    const uint8_t elf[64] = {0x7F, 'E', 'L', 'F', 2, 1, 1};
    put_file(ram, "/Linux/usr/bin/firefox", ConstByteView(elf, sizeof elf));
    const char* entry = "[Desktop Entry]\nType=Application\nName=Firefox\nExec=firefox %u\n";
    const char* other = "[Desktop Entry]\nType=Application\nName=Other\nExec=firefox --other\n";
    put_file(ram, "/Linux/usr/share/applications/firefox.desktop", ConstByteView(reinterpret_cast<const uint8_t*>(entry), strlen(entry)));

    Screen screen(a, 1024, 768);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_file_system(&ram);
    CHECK(d.start());
    CHECK(wait_until(d, 3000000, [](desktop::Desktop& x) { return start_item(x, "Firefox (Linux)") >= 0; }));
    // Applications come and go while the menu is opened and closed (each opening looks again).
    std::atomic<bool> stop{false};
    std::thread installer([&] {
      for (int i = 0; !stop.load(); ++i) {
        if (i % 2 == 0) put_file(ram, "/Linux/usr/share/applications/other.desktop", ConstByteView(reinterpret_cast<const uint8_t*>(other), strlen(other)));
        else ram.remove("/Linux/usr/share/applications/other.desktop");
        sleep_ms(1);
      }
    });
    for (int i = 0; i < 60; ++i) {
      d.start_button().toggle_menu();
      d.pump(1000000 + i * 20000);
      sleep_ms(2);
    }
    stop = true;
    installer.join();
    put_file(ram, "/Linux/usr/share/applications/other.desktop", ConstByteView(reinterpret_cast<const uint8_t*>(other), strlen(other)));
    d.window().locked([&] { if (d.start_button().open()) d.start_button().toggle_menu(); });
    d.start_button().toggle_menu();   // open: looks again
    d.start_button().toggle_menu();   // close: what it found goes in
    CHECK(wait_until(d, 3000000, [](desktop::Desktop& x) { return start_item(x, "Other (Linux)") >= 0 && start_item(x, "Firefox (Linux)") >= 0; }));
    CHECK(start_item(d, "Firefox (Linux)") + 1 == start_item(d, "Other (Linux)"));
    // Choosing one opens a terminal on its own lane, which runs it.
    gui::MenuItem* item = nullptr;
    d.window().locked([&] { item = d.start_button().menu().item(static_cast<uint32_t>(start_item(d, "Firefox (Linux)"))); });
    d.start_button().activate(item);
    CHECK(wait_until(d, 3000000, [](desktop::Desktop& x) {
      bool ran = false;
      x.window().locked([&] {
        for (uint32_t i = 0; i < x.terminal().view().line_count(); ++i)
          if (x.terminal().view().line(i).find(StringView("/Linux/usr/bin/firefox")) != StringView::npos) ran = true;
      });
      return ran;
    }));
    CHECK(d.window().wait_for_handlers(2000000));
    d.stop();
    CHECK(d.window().wait_for_background(2000000));
  }
  CHECK(a.live == 0);
}

int main(int argc, char** argv) {
  const bool only_desktop = argc > 1 && strcmp(argv[1], "desktop") == 0;
  if (!only_desktop) {
    test_slow_handler();
    test_lanes();
    test_handler_order();
    test_stress();
    test_run_async();
    test_destroying_controls();
  }
  test_desktop_threads();
  test_email_threads();
  test_desktop_assistant_tools_threads();
  test_database_threads();
  test_desktop_installed_apps_threads();
  if (g_failed) { printf("%d checks failed\n", g_failed.load()); return 1; }
  printf("gui threads: all checks passed\n");
  return 0;
}
