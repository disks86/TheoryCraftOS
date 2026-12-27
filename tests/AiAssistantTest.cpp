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

// Host-side tests for the assistant's service (src/Ai/Assistant.hpp) with real threads, and for what it is made of: taking answers apart (AnswerReader), writing
// prompts (PromptWriter), the tools and their limits (ToolBox), the files it keeps (ChatStore). The model is a scripted one (tests/AiTestModel.hpp). The window
// on top of it is tested without threads in tests/UiGuide/Assistant.inc. Also run under ThreadSanitizer.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "Ai/Assistant.hpp"
#include "Ai/Gguf.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"
#include "AiTestModel.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"

using namespace ai;
using filesystem::Status;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t left = -1;      // allocations until they fail (-1: never)
  void* allocate(uint64_t size) override { return allocate_aligned(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (left == 0) return nullptr;
    if (left > 0) --left;
    const uint64_t a = alignment < 64 ? 64 : alignment;
    if (size > (uint64_t{1} << 32)) return nullptr;
    void* p = aligned_alloc(a, (size + a - 1) & ~(a - 1));
    if (p) __atomic_fetch_add(&live, 1, __ATOMIC_RELAXED);
    return p;
  }
  void deallocate(void* p) override {
    if (p) __atomic_fetch_sub(&live, 1, __ATOMIC_RELAXED);
    free(p);
  }
};
static TestAllocator g_pool;
// (tests/HostThreads.cpp leaves the records of detached threads behind. What the code under test takes is counted in g_pool.)
extern "C" const char* __lsan_default_suppressions() { return "leak:kernel::spawn"; }

static void put(filesystem::IFileSystem& fs, const char* path, const std::string& bytes) {
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == Status::Ok && f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &done) == Status::Ok &&
        done == bytes.size());
}
static std::string get(filesystem::IFileSystem& fs, const char* path) {
  UniquePointer<filesystem::IFile> f;
  if (fs.open_file(path, filesystem::OpenMode::Read, &f) != Status::Ok) return "(none)";
  std::string out(f->size(), 0);
  uint64_t done = 0;
  if (f->read(0, ByteView(reinterpret_cast<uint8_t*>(out.data()), out.size()), &done) != Status::Ok || done != out.size()) return "(unreadable)";
  return out;
}

// --- AnswerReader -------------------------------------------------------------

struct Answer {
  std::string text, thinking, calls;
};
static Answer take(StringView answer, uint64_t step, bool tools = true, bool thinking = false) {
  ChatMessage m(g_pool);
  AnswerReader reader(g_pool, m, tools, thinking);
  for (uint64_t at = 0; at < answer.size(); at += step) CHECK(reader.add(answer.substr(at, answer.size() - at < step ? answer.size() - at : step)));
  CHECK(reader.finish());
  Answer out{m.text.c_str(), m.thinking.c_str(), ""};
  for (const ToolCall& c : m.calls.view()) {
    String json(g_pool);
    CHECK(write_json(c.arguments, JsonStyle{}, &json));
    out.calls += std::string(c.name.c_str()) + json.c_str() + ";";
  }
  return out;
}
static void expect(int line, StringView answer, const char* text, const char* thinking, const char* calls, bool tools = true, bool in_thought = false) {
  ++g_checks;
  for (uint64_t step = 1; step <= answer.size() + 1; ++step) {      // (however the pieces fall)
    const Answer a = take(answer, step, tools, in_thought);
    if (a.text == text && a.thinking == thinking && a.calls == calls) continue;
    printf("FAILED line %d, in pieces of %llu: text [%s] thinking [%s] calls [%s]\n", line, static_cast<unsigned long long>(step), a.text.c_str(), a.thinking.c_str(), a.calls.c_str());
    ++g_failed;
    return;
  }
}

static void test_answers() {
  expect(__LINE__, "Plain text. \xC3\xA9\xE2\x82\xAC", "Plain text. \xC3\xA9\xE2\x82\xAC", "", "");
  expect(__LINE__, "a < b and <b>bold</b> <tool", "a < b and <b>bold</b> <tool", "", "");
  expect(__LINE__, "<think>\nHm.\n</think>\n\nYes.", "Yes.", "Hm.", "");
  expect(__LINE__, "Hm.</think>Yes.", "Yes.", "Hm.", "", true, true);
  expect(__LINE__, "<think>never ends", "", "never ends", "");
  expect(__LINE__, "<tool_call>\n{\"name\": \"f\", \"arguments\": {\"x\": 1}}\n</tool_call>\n<tool_call>{\"name\": \"g\", \"arguments\": {}}</tool_call>", "", "", "f{\"x\":1};g{};");
  expect(__LINE__, "Wait. <tool_call>{\"name\": \"f\", \"arguments\": {\"s\": \"</tool\"}}</tool_call>", "Wait.", "", "f{\"s\":\"</tool\"};");
  expect(__LINE__, "<|tool_call|>[{\"name\": \"f\", \"arguments\": {\"x\": [1, 2]}}]", "", "", "f{\"x\":[1,2]};");
  expect(__LINE__, "[TOOL_CALLS][{\"name\": \"f\", \"arguments\": {}}, {\"name\": \"g\", \"arguments\": {\"y\": null}}]", "", "", "f{};g{\"y\":null};");
  expect(__LINE__, "{\"name\": \"f\", \"parameters\": {\"x\": \"1\"}}", "", "", "f{\"x\":\"1\"};");
  expect(__LINE__, "{\"name\": \"f\", \"parameters\": {}}", "{\"name\": \"f\", \"parameters\": {}}", "", "", false);      // (no tools were offered)
  expect(__LINE__, "{\"a\": 1}", "{\"a\": 1}", "", "");
  CHECK(AnswerReader::knows("<tool_call>") && AnswerReader::knows("<think>") && !AnswerReader::knows("<|im_end|>"));
  // Anything at all: no crash, no text that is not UTF-8 where it was before, and the same whatever the pieces.
  std::mt19937 random(3);
  const char* parts[] = {"<tool_call>", "</tool_call>", "<think>", "</think>", "{\"name\":", "\"f\"", ",\"arguments\":", "{}", "}", "[", "]", "<|tool_call|>", "[TOOL_CALLS]", " x ", "\n", "<", "\xC3\xA9", "\\"};
  for (int i = 0; i < 3000; ++i) {
    std::string s;
    for (uint32_t n = random() % 9; n > 0; --n) s += parts[random() % (sizeof(parts) / sizeof(parts[0]))];
    const Answer whole = take(StringView(s.data(), s.size()), s.size() + 1), bytes = take(StringView(s.data(), s.size()), 1);
    if (whole.text != bytes.text || whole.thinking != bytes.thinking || whole.calls != bytes.calls) {
      printf("FAILED: pieces matter in [%s]: [%s] [%s]\n", s.c_str(), whole.text.c_str(), bytes.text.c_str());
      ++g_failed;
      break;
    }
  }
}

// --- Tools --------------------------------------------------------------------

struct PageNetwork final : IModelNetwork {
  std::string body = "<html><head><title>T</title><style>p{}</style></head><body><p>One &amp; two</p><script>bad()</script><p>three</p></body></html>";
  uint32_t status = 200;
  bool fetch(StringView, StringView, uint64_t, String* out, uint32_t* s) override { return *s = status, out->assign(StringView(body.data(), body.size())); }
  bool post(StringView, StringView, ConstByteView, uint64_t, String* out, uint32_t* s) override { return *s = 404, out->assign(StringView("{}", 2)); }
  bool download(StringView, uint64_t, uint64_t*, Sink, void*, const bool*) override { return false; }
  StringView last_error() const override { return "gone"; }
};

static void test_tools() {
  const auto value = [](const char* expression) {
    double v = 0;
    return calculate(expression, &v) ? v : NAN;
  };
  CHECK(value("1+2*3") == 7 && value("(1+2)*3") == 9 && value("2^3^2") == 512 && value("-2^2") == -4 && value("10 % 4") == 2 && value("1e3/4") == 250 && value("7-2-1") == 4);
  CHECK(value("floor(-1.5)") == -2 && value("ceil(-1.5)") == -1 && value("ceil(1.2)") == 2 && value("round(2.5)") == 3 && value("floor(3)") == 3 && value("abs(-4)") == 4 && value("sqrt(2)^2") > 1.9999999 && value("sqrt(2)^2") < 2.0000001);
  CHECK(fabs(value("sin(pi/6)") - 0.5) < 1e-9);
  CHECK(fabs(value("ln(e)") - 1) < 1e-9);
  CHECK( fabs(value("log(1000)") - 3) < 1e-9);
  CHECK( value("floor(1e300)") == value("1e300"));
  for (const char* bad : {"", "1+", "(1", "1)", "1/0", "sqrt(-1)", "foo(1)", "1 2", "system('x')", "--", "5 % 0"}) CHECK(isnan(value(bad)));
  std::string deep(100000, '(');
  double v;
  CHECK(!calculate(StringView(deep.data(), deep.size()), &v));
  String path(g_pool);
  CHECK(clean_path("~/notes.txt", &path) && path == "/Desktop/notes.txt" && clean_path("/Desktop//a/./b", &path) && path == "/Desktop/a/b" && !clean_path("/Desktop/../AppStore", &path) && !clean_path("..", &path));
  String text(g_pool);
  const PageNetwork sample;
  CHECK(page_text(StringView(sample.body.data(), sample.body.size()), 1000, &text) && text.view().contains("One & two") && text.view().contains("three") && !text.view().contains("bad") && !text.view().contains("p{}"));

  filesystem::RamFileSystem fs(g_pool);
  for (const char* f : {"/Desktop", "/Desktop/Documents", "/AppStore", "/Windows"}) CHECK(fs.create_directory(f) == Status::Ok);
  put(fs, "/Desktop/Documents/notes.txt", "one\ntwo\nthree\n");
  put(fs, "/AppStore/secret", "keys");
  PageNetwork net;
  ToolHost host;
  host.files = &fs, host.network = &net;
  ToolBox box(g_pool, host);
  ToolChoice everything;
  everything.web = true;
  const Value all = box.definitions(everything), none = box.definitions(ToolChoice{false, false, false});
  CHECK(all.is_array() && all.size() > none.size() && none.size() > 0);
  bool clock = false;
  for (uint64_t i = 0; i < all.size(); ++i) clock |= all.at(i).get("function").get("name").as_text() == "get_time";
  CHECK(!clock);      // (there is no clock here, so the tool is not offered)
  const auto ask = [&](const ToolChoice& c, const char* name, const char* arguments) {
    String q(g_pool);
    const ToolBox::Ask a = box.check(c, name, parse_json(g_pool, arguments), &q);
    CHECK((a == ToolBox::Ask::No) == q.empty());
    return a;
  };
  using Ask = ToolBox::Ask;
  CHECK(ask(everything, "calculate", "{\"expression\": \"1\"}") == Ask::No && ask(everything, "read_file", "{\"path\": \"/Desktop/Documents/notes.txt\"}") == Ask::No);
  CHECK(ask(everything, "write_file", "{\"path\": \"/Desktop/a\", \"content\": \"x\"}") == Ask::Yes && ask(everything, "read_web_page", "{\"url\": \"https://example.com\"}") == Ask::Yes);
  CHECK(ask(ToolChoice{}, "read_web_page", "{\"url\": \"https://example.com\"}") == Ask::Refused && ask(everything, "no_such_tool", "{}") == Ask::Refused);
  CHECK(ask(ToolChoice{false, true, true}, "read_file", "{\"path\": \"/Desktop/Documents/notes.txt\"}") == Ask::Refused);
  // Outside the user's own folder it is never done without asking, and what would break the system or other applications is not done at all.
  CHECK(ask(everything, "read_file", "{\"path\": \"/AppStore/secret\"}") != Ask::No && ask(everything, "write_file", "{\"path\": \"/Windows/x\", \"content\": \"x\"}") != Ask::No);
  CHECK(ask(everything, "read_file", "{\"path\": \"/Desktop/../AppStore/secret\"}") == Ask::Refused && ask(everything, "read_file", "{}") == Ask::Refused && ask(everything, "read_file", "[1]") == Ask::Refused);
  const auto run = [&](const char* name, const char* arguments, bool works = true) {
    String r(g_pool);
    CHECK(box.run(name, parse_json(g_pool, arguments), nullptr, &r) == works && !r.empty());
    return std::string(r.c_str());
  };
  CHECK(run("read_file", "{\"path\": \"/Desktop/Documents/notes.txt\"}").find("one\ntwo\nthree") != std::string::npos);
  CHECK(run("list_folder", "{\"path\": \"/Desktop/Documents\"}").find("notes.txt") != std::string::npos);
  CHECK(run("find_files", "{\"folder\": \"/Desktop\", \"name\": \"NOTE\"}").find("/Desktop/Documents/notes.txt") != std::string::npos);
  (void)run("write_file", "{\"path\": \"/Desktop/new.txt\", \"content\": \"abc\"}");
  CHECK(get(fs, "/Desktop/new.txt") == "abc");
  (void)run("read_file", "{\"path\": \"/Desktop/none\"}", false), (void)run("read_file", "{\"path\": \"/Desktop/Documents\"}", false), (void)run("calculate", "{\"expression\": \"1/0\"}", false);
  CHECK(run("read_web_page", "{\"url\": \"https://example.com\"}").find("One & two") != std::string::npos);
  net.status = 404;
  (void)run("read_web_page", "{\"url\": \"https://example.com\"}", false);
  // A long file does not push everything else out of what the model can remember.
  put(fs, "/Desktop/long.txt", std::string(1 << 20, 'x'));
  box.set_max_result(2000);
  CHECK(run("read_file", "{\"path\": \"/Desktop/long.txt\"}").size() < 2400);
}

// An application whose window "12" is asked about: what is asked can be changed, as a window's title can while the user is still reading the question.
struct TestApplications final : IApplications {
  std::string title = "Calculator", did;
  bool grant = true;
  uint32_t checks = 0;
  bool list_available(String* out) override { return out->append("Calculator\n"); }
  bool list_open(String* out) override { return out->append("[12] Calculator\n"); }
  bool open(StringView name, String* out) override { return did += "open " + std::string(name.data(), name.size()) + ";", out->append("In front now."); }
  Consent check(const ApplicationAction& action, ArrayView<const uint32_t> granted, String* question, uint32_t* grants) override {
    ++checks;
    if (action.window == StringView("Assistant")) return (void)question->append("No."), Consent::Refused;
    for (const uint32_t g : granted)
      if (g == 12) return Consent::NotNeeded;
    *grants = grant ? 12 : 0;
    return question->append("Use ") && question->append(StringView(title.c_str())) ? Consent::Ask : Consent::Refused;
  }
  bool run(const ApplicationAction& a, uint64_t most, const bool*, String* out) override {
    const auto text = [](StringView t) { return std::string(t.data(), t.size()); };
    did += std::to_string(static_cast<int>(a.kind)) + " " + text(a.window) + "/" + text(a.control) + "/" + text(a.item) + "/" + text(a.text) + (a.twice ? " twice" : "") + (a.button == ApplicationAction::Button::Right ? " right" : "") +
           (a.replace ? " replace" : "") + (a.has_point ? " at " + std::to_string(a.x) + "," + std::to_string(a.y) : "") + (a.start > 1 ? " from " + std::to_string(a.start) : "") + ";";
    return most > 0 && out->append("Done.");
  }
};

static void application_tools() {
  TestApplications applications;
  ToolHost host;
  host.applications = &applications;
  const ToolBox box(g_pool, host);
  const Value offered = box.definitions(ToolChoice{});
  uint32_t found = 0;
  for (uint64_t i = 0; i < offered.size(); ++i) {
    const StringView name = offered.at(i).get("function").get("name").as_text();
    for (const char* n : {"list_applications", "list_open_applications", "open_application", "close_application", "list_controls", "click_control", "type_text", "press_keys"}) found += name == n;
  }
  CHECK(found == 8 && box.definitions(ToolChoice{true, false, true}).size() == offered.size() - 8);
  const auto use = [&](const char* name, const char* arguments) {
    String q(g_pool), r(g_pool);
    uint32_t grants = 0;
    const ToolBox::Ask ask = box.check(ToolChoice{}, name, parse_json(g_pool, arguments), &q, {}, &grants);
    applications.did.clear();
    if (ask == ToolBox::Ask::Refused) return "!" + std::string(q.c_str());
    CHECK(box.run(name, parse_json(g_pool, arguments), nullptr, &r) && !r.empty());
    return (ask == ToolBox::Ask::Yes ? "?" : "") + applications.did;
  };
  CHECK(use("open_application", "{\"name\": \"Paint\"}") == "open Paint;" && use("list_applications", "{}").empty() && use("list_open_applications", "{}").empty());
  CHECK(use("list_controls", "{\"window\": 12}") == "?0 12///;" && use("list_controls", "{\"window\": \"12\", \"control\": 14, \"start\": 30}") == "?0 12/14// from 30;");
  CHECK(use("click_control", "{\"window\": \"A\", \"control\": \"List\", \"item\": 3, \"button\": \"right\", \"double\": true, \"x\": 4, \"y\": -9}") == "?1 A/List/3/ twice right at 4,-1;");
  CHECK(use("type_text", "{\"window\": \"A\", \"text\": \"\", \"replace\": true}") == "?2 A/// replace;" && use("press_keys", "{\"window\": \"A\", \"keys\": \"ctrl+s\"}") == "?3 A///ctrl+s;" && use("close_application", "{\"window\": \"A\"}") == "?4 A///;");
  CHECK(use("type_text", "{\"window\": \"A\"}")[0] == '!' && use("press_keys", "{\"window\": \"A\", \"keys\": \"\"}")[0] == '!' && use("click_control", "{\"control\": \"7\"}")[0] == '!' && use("click_control", "{\"window\": \"Assistant\", \"control\": \"Allow\"}") == "!No.");
  String said(g_pool);
  const auto describe = [&](const char* name, const char* arguments) { return ToolBox::describe(name, parse_json(g_pool, arguments), &said) ? std::string(said.c_str()) : std::string(); };
  CHECK(describe("click_control", "{\"window\": \"A\", \"control\": \"Save\"}") == "Click Save" && describe("click_control", "{\"window\": 1, \"control\": 2}") == "Click in a window" && describe("click_control", "{\"window\": 1, \"control\": 2, \"item\": \"File > Save\"}") == "Click File > Save");
  CHECK(describe("list_controls", "{\"window\": \"12\"}") == "Look at a window" && describe("close_application", "{\"window\": \"Paint\"}") == "Close Paint" && describe("type_text", "{\"window\": 1, \"text\": \"hello\"}") == "Type hello");
}

// --- The service ----------------------------------------------------------------

struct Machine {
  filesystem::RamFileSystem files{g_pool};
  PageNetwork pages;
  TestApplications applications;
  uint32_t changes = 0, released = 0;
  static bool hardware(void*, ComputeHardware* out) {
    out->processors = 3, out->free_memory = uint64_t{1} << 30;
    return true;
  }
  AssistantHost host() {
    AssistantHost h;
    h.files = h.tools.files = &files;
    h.tools.network = &pages;
    h.tools.applications = &applications;
    h.context = h.changed_context = this;
    h.hardware = &hardware;
    h.release_hardware = [](void* self) { __atomic_fetch_add(&static_cast<Machine*>(self)->released, 1u, __ATOMIC_RELAXED); };
    h.changed = [](void* self) { __atomic_fetch_add(&static_cast<Machine*>(self)->changes, 1u, __ATOMIC_RELAXED); };
    h.seconds = [](void*) { return uint64_t{1797327000}; };
    return h;
  }
};

template <class F>
static bool wait(Assistant& a, F&& done) {
  for (int i = 0; i < 60000; ++i) {
    AssistantStatus s(g_pool);
    if (!a.status(&s)) return false;
    if (done(s)) return true;
    usleep(5000);
  }
  return false;
}
static bool idle(const AssistantStatus& s) { return !s.busy; }
static std::string last(Assistant& a) {
  std::string out;
  a.with_messages([&](ConversationView all) {
    if (!all.empty()) out = all[all.size() - 1]->text.c_str();
  });
  return out;
}

static void test_service() {
  Machine machine;
  for (const char* f : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(machine.files.create_directory(f) == Status::Ok);
  put(machine.files, "/Desktop/m.gguf", ai_test::scripted_model());
  uint64_t first_chat = 0;
  {
    Assistant a(g_pool, machine.host());
    a.start();
    CHECK(!a.send("Hello") && !a.retry());      // (no model)
    CHECK(a.import_file("/Desktop/m.gguf") && wait(a, [](const AssistantStatus& s) { return s.download.empty() && !s.busy && s.models_serial > 0 && !s.download_result.empty(); }));
    CHECK(wait(a, [](const AssistantStatus& s) { return !s.busy && !s.model.empty(); }));
    CHECK(a.send("Hello") && wait(a, idle) && last(a) == "Hello there, how are **you**?" && !a.send("") && __atomic_load_n(&machine.changes, __ATOMIC_RELAXED) > 3);
    // An answer that would never end: stopped, marked as broken off, and the next one is fine.
    CHECK(a.send("forever") && !a.send("now") && wait(a, [](const AssistantStatus& s) { return s.activity == Activity::Answering; }));
    usleep(30000);
    a.stop();
    CHECK(wait(a, idle));
    a.with_messages([](ConversationView all) { CHECK(!all.empty() && all[all.size() - 1]->failed && all[all.size() - 1]->role == ChatMessage::Role::Assistant); });
    CHECK(a.send("calc") && wait(a, idle) && last(a) == "The tool has answered.");
    {      // a model that says nothing: an error in words, and nothing of it is left in the conversation
      AssistantStatus e(g_pool);
      uint32_t before = 0;
      CHECK(a.status(&e));
      before = e.messages;
      CHECK(a.send("empty") && wait(a, idle) && a.status(&e) && !e.error.empty() && e.messages == before + 1 && a.send("Hello") && wait(a, idle) && a.status(&e) && e.error.empty());
    }
    const auto asking = [](const AssistantStatus& s) { return s.activity == Activity::Asking; };
    CHECK(a.send("write") && wait(a, asking));
    a.answer_question(true), a.answer_question(false);      // (only the first counts)
    CHECK(wait(a, idle) && get(machine.files, "/Desktop/Documents/made.txt") == "made by a model");
    // What the user allows is what they read: when the window is called something else by then, they are asked about that.
    const auto question = [&](const char* text) {
      AssistantStatus q(g_pool);
      return wait(a, asking) && a.status(&q) && q.question == StringView(text);
    };
    CHECK(a.send("click") && question("Use Calculator") && machine.applications.did.empty());
    machine.applications.title = "Paint";
    a.answer_question(true);
    for (int i = 0; i < 2000 && !question("Use Paint"); ++i) usleep(1000);
    CHECK(question("Use Paint") && machine.applications.did.empty());
    a.answer_question(true);
    const char* write_question = "Replace everything in this file?\n/Desktop/Documents/made.txt";
    for (int i = 0; i < 2000 && !question(write_question); ++i) usleep(1000);
    CHECK(question(write_question) && machine.applications.did == "1 Calculator/7//;");
    a.answer_question(false);
    CHECK(wait(a, idle) && get(machine.files, "/Desktop/Documents/made.txt") == "made by a model");
    // Leave for a window ends with the answer.
    CHECK(a.send("click") && question("Use Paint") && machine.applications.did == "1 Calculator/7//;");
    a.answer_question(false);
    for (int i = 0; i < 2000 && !question(write_question); ++i) usleep(1000);
    a.stop();
    CHECK(wait(a, idle) && machine.applications.did == "1 Calculator/7//;" && get(machine.files, "/Desktop/Documents/made.txt") == "made by a model");
    // The answer that does not end by itself ends where the model's memory does.
    AssistantSettings s(g_pool);
    CHECK(a.settings(&s));
    s.context = 1024;
    CHECK(a.change_settings(s) && wait(a, idle) && a.send("forever") && wait(a, idle));
    AssistantStatus now(g_pool);
    CHECK(a.status(&now) && now.context == 1024 && now.used <= 1024);
    // A conversation longer than that: the beginning is forgotten, and it goes on.
    const std::string lines(60, 'w');
    for (int i = 0; i < 12; ++i) CHECK(a.send(StringView(lines.data(), lines.size())) && wait(a, idle));
    CHECK(a.status(&now) && now.forgotten > 0 && now.error.empty());
    CHECK(last(a) == "Hello there, how are **you**?");
    first_chat = now.chat;
    // A message that alone is too long is an error in words, not a crash.
    const std::string huge(5000, 'w');
    CHECK(a.send(StringView(huge.data(), huge.size())) && wait(a, idle) && a.status(&now) && !now.error.empty());
    a.new_chat();
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
    // Everything at once from here, while it answers.
    CHECK(a.send("forever"));
    a.open_chat(first_chat), a.unload(), a.delete_chat(first_chat + 100), a.stop();
    CHECK(a.change_settings(s) && wait(a, [&](const AssistantStatus& t) { return !t.busy && t.chat == first_chat && t.model.empty(); }) && __atomic_load_n(&machine.released, __ATOMIC_RELAXED) > 0);
    CHECK(a.send("Hello") && wait(a, idle) && last(a) == "Hello there, how are **you**?");      // (loads it again)
    (void)a.send("forever");      // (and is ended in the middle of an answer)
  }
  CHECK(g_pool.live > 0);
  {
    // The next session: the settings, the model and the conversations are there.
    Assistant a(g_pool, machine.host());
    a.start();
    AssistantSettings s(g_pool);
    CHECK(a.settings(&s) && s.context == 1024 && s.model == "local/m");
    bool found = false;
    a.with_chats([&](const List<ChatSummary>& chats) {
      for (const ChatSummary& c : chats.view()) found |= c.number == first_chat && c.title == "Hello";
    });
    CHECK(found);
    a.open_chat(first_chat);
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages > 5; }) && a.send("calc") && wait(a, idle) && last(a) == "The tool has answered.");
    a.delete_chat(first_chat), a.delete_model("local/m");
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
    List<ModelRecord> models(g_pool);
    List<ModelStore::Unfinished> unfinished(g_pool);
    CHECK(a.models(&models, &unfinished) && models.count() == 0 && unfinished.count() == 0 && !a.send("Hello"));
  }
}

// --- Pictures and recordings ----------------------------------------------------

struct MemorySource final : IModelSource {
  explicit MemorySource(const std::string& b) : bytes(b) {}
  std::string bytes;
  uint64_t size() const override { return bytes.size(); }
  bool read(uint64_t offset, ByteView out) override {
    if (offset > bytes.size() || out.size() > bytes.size() - offset) return false;
    memcpy(out.data(), bytes.data() + offset, out.size());
    return true;
  }
};

// The part that sees or hears for the scripted model.
static std::string media_part(const char* kind, uint32_t layers = 1) {
  MemorySource model(ai_test::scripted_model());
  GgufFile head(g_pool);
  String error(g_pool);
  CHECK(head.open(model, &error));
  ai_test::EncoderShape s;
  s.kind = kind, s.layers = layers, s.out = static_cast<uint32_t>(head.integer("llama.embedding_length", 0));
  s.positions = 400;
  return ai_test::encoder_model(s);
}
static std::string png(uint32_t width, uint32_t height) {
  media::Image picture(g_pool);
  ByteBuffer file(g_pool);
  CHECK(picture.create(width, height));
  for (uint32_t& p : picture.frame(0)) p = 0xFF2040A0;
  CHECK(media::encode_png(picture, 1, &file));
  return std::string(reinterpret_cast<const char*>(file.view().data()), file.size());
}
static std::string wav(uint32_t samples) {      // 16000 a second, 8 bits
  std::string s = "RIFF....WAVEfmt ";
  const auto number = [&](uint32_t n, int bytes) { for (int i = 0; i < bytes; ++i) s.push_back(static_cast<char>(n >> 8 * i)); };
  number(16, 4), number(1, 2), number(1, 2), number(16000, 4), number(16000, 4), number(1, 2), number(8, 2), s += "data", number(samples, 4);
  for (uint32_t i = 0; i < samples; ++i) s.push_back(static_cast<char>(128 + i * 7 % 50));
  const uint32_t all = static_cast<uint32_t>(s.size()) - 8;
  for (int i = 0; i < 4; ++i) s[4 + static_cast<size_t>(i)] = static_cast<char>(all >> 8 * i);
  return s;
}
static bool send(Assistant& a, const char* text, std::initializer_list<const char*> files) {
  List<String> paths(g_pool);
  for (const char* f : files) {
    String path(g_pool);
    CHECK(path.assign(f) && paths.push_back(util::move(path)));
  }
  return a.send(text, paths.view());
}
static uint64_t kept(filesystem::IFileSystem& fs) {      // attachments in the assistant's folder
  UniquePointer<filesystem::IDirectory> folder;
  if (fs.open_directory(filesystem::layout::kAssistantAttachments, &folder) != Status::Ok) return 0;
  uint64_t n = 0;
  for (filesystem::DirectoryEntry e; folder->next(&e) == Status::Ok;) n += e.type == filesystem::NodeType::File;
  return n;
}
static void import(Assistant& a) {
  a.start();
  CHECK(a.import_file("/Desktop/m.gguf") && wait(a, [](const AssistantStatus& s) { return !s.busy && !s.model.empty() && s.download.empty(); }));
}

static void test_attachments() {
  Attachment::Kind kind;
  CHECK(Attachment::kind_of("/a.b/Cat.PNG", &kind) && kind == Attachment::Kind::Picture && Attachment::kind_of("x.mp3", &kind) && kind == Attachment::Kind::Sound);
  CHECK(!Attachment::kind_of("png", &kind) && !Attachment::kind_of("x.txt", &kind) && !Attachment::kind_of("", &kind) && !Attachment::kind_of("x.", &kind));

  Machine machine;
  auto& fs = machine.files;
  for (const char* f : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(fs.create_directory(f) == Status::Ok);
  put(fs, "/Desktop/m.gguf", ai_test::scripted_model()), put(fs, "/Desktop/mmproj-m.gguf", media_part("idefics3"));
  const std::string cat = png(60, 30);
  put(fs, "/Desktop/cat.png", cat), put(fs, "/Desktop/dog.PNG", png(10, 10)), put(fs, "/Desktop/bad.png", cat.substr(0, 60)), put(fs, "/Desktop/talk.wav", wav(8000)), put(fs, "/Desktop/a.txt", "words");
  uint64_t first = 0;
  AssistantStatus s(g_pool);
  {
    Assistant a(g_pool, machine.host());
    import(a);
    CHECK(!send(a, "Hello", {"/Desktop/a.txt"}) && !send(a, "Hello", {"cat.png"}) && !a.send(""));
    CHECK(!send(a, "x", {"/Desktop/cat.png", "/Desktop/cat.png", "/Desktop/cat.png", "/Desktop/cat.png", "/Desktop/cat.png", "/Desktop/cat.png", "/Desktop/cat.png", "/Desktop/cat.png", "/Desktop/cat.png"}));
    CHECK(a.send("Hello") && wait(a, idle) && a.status(&s) && s.model_takes_pictures && !s.model_takes_sounds);
    a.new_chat();
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
    // The same words with a picture and without: the model has read as much more as the picture has parts.
    CHECK(a.send("Look") && wait(a, idle) && a.status(&s));
    const uint32_t without = s.used;
    a.new_chat();
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
    CHECK(send(a, "Look", {"/Desktop/cat.png"}) && wait(a, idle) && a.status(&s) && s.error.empty() && last(a) == "Hello there, how are **you**?");
    // (three squares of four places each, and what is written around them, a byte a token)
    const std::string around = "<fake_token_around_image><row_1_col_1><fake_token_around_image><row_1_col_2>\n\n<fake_token_around_image><global-img><fake_token_around_image>";
    CHECK(s.used == without + 12 + around.size());
    first = s.chat;
    CHECK(kept(fs) == 1 && get(fs, "/AppStore/Assistant/Attachments/1.png") == cat && get(fs, "/Desktop/cat.png") == cat);
    // It is still there when the user's own file is gone, and two at once, with no words, are fine too.
    CHECK(fs.remove("/Desktop/cat.png") == Status::Ok && a.send("And now?") && wait(a, idle) && a.status(&s) && s.error.empty());
    CHECK(send(a, "", {"/Desktop/dog.PNG", "/AppStore/Assistant/Attachments/1.png"}) && wait(a, idle) && a.status(&s) && s.error.empty() && kept(fs) == 2);
    // Sound is only mentioned to a model that does not hear.
    CHECK(send(a, "Listen", {"/Desktop/talk.wav"}) && wait(a, idle) && a.status(&s) && s.error.empty() && kept(fs) == 3);
    // A damaged one, and one that is not there: said in words, and Try Again goes on without it.
    for (const char* f : {"/Desktop/bad.png", "/Desktop/none.png"}) {
      CHECK(send(a, "What is it?", {f}) && wait(a, idle) && a.status(&s) && !s.error.empty() && s.error.view().contains(StringView(f).without_prefix(9)));
      a.with_messages([](ConversationView all) { CHECK(all[all.size() - 1]->role == ChatMessage::Role::User && all[all.size() - 1]->attachments.count() == 1 && all[all.size() - 1]->attachments[0].failed); });
      CHECK(a.retry() && wait(a, idle) && a.status(&s) && s.error.empty() && last(a) == "The tool has answered.");      // (the model reads that it "cannot be opened", and "open" is one of its words)
    }
    // One from the clipboard, sent or not.
    String path(g_pool), other(g_pool);
    const std::string clip = png(5, 5);
    CHECK(a.keep_picture(StringView(clip.data(), clip.size()).bytes(), &path) && a.keep_picture(StringView(clip.data(), clip.size()).bytes(), &other) && !(path == other.view()) && get(fs, path.c_str()) == clip);
    a.forget_file(other), a.forget_file("/Desktop/dog.PNG"), a.forget_file("/AppStore/Assistant/Attachments/../settings.json");
    CHECK(get(fs, other.c_str()) == "(none)" && get(fs, "/Desktop/dog.PNG") != "(none)" && get(fs, filesystem::layout::kAssistantSettings) != "(none)");
    a.new_chat();
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
    CHECK(send(a, "", {path.c_str()}) && wait(a, idle) && a.status(&s) && s.error.empty() && s.chat != first);
    bool titled = false;
    a.with_chats([&](const List<ChatSummary>& chats) {
      for (const ChatSummary& c : chats.view()) titled |= c.number == s.chat && c.title.view().ends_with(".png");
    });
    CHECK(titled);
    a.delete_chat(s.chat);
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }) && get(fs, path.c_str()) == "(none)");
  }
  {      // The next session remembers them; deleted with the conversation.
    Assistant a(g_pool, machine.host());
    a.start();
    a.open_chat(first);
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages > 5; }));
    a.with_messages([](ConversationView all) {
      CHECK(all[0]->attachments.count() == 1 && all[0]->attachments[0].name == "cat.png" && all[0]->attachments[0].file == "1.png" && !all[0]->attachments[0].failed && all[0]->attachments[0].kind == Attachment::Kind::Picture);
    });
    CHECK(kept(fs) >= 3 && a.send("Again?") && wait(a, idle) && a.status(&s) && s.error.empty());
    // Stopped while it looks or just before or after: never stuck, and the next answer is right.
    put(fs, "/Desktop/large.png", png(400, 400));
    for (const uint32_t us : {0u, 500u, 3000u, 12000u, 40000u}) {
      CHECK(send(a, "Look", {"/Desktop/large.png"}));
      usleep(us);
      a.stop();
      CHECK(wait(a, idle));
    }
    a.new_chat();
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
    bool looked = false;
    CHECK(send(a, "Look", {"/Desktop/large.png"}) && wait(a, [&](const AssistantStatus& t) { return looked |= t.activity == Activity::Looking, !t.busy; }) && a.status(&s) && s.error.empty());
    CHECK(last(a) == "Hello there, how are **you**?");
    a.delete_chat(s.chat), a.delete_chat(first);
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
  }
  CHECK(kept(fs) == 0);
  {      // A model that hears.
    Machine hearing;
    for (const char* f : {"/Desktop", "/AppStore"}) CHECK(hearing.files.create_directory(f) == Status::Ok);
    put(hearing.files, "/Desktop/m.gguf", ai_test::scripted_model()), put(hearing.files, "/Desktop/mmproj-m.gguf", media_part("ultravox"));
    put(hearing.files, "/Desktop/talk.wav", wav(16000 * 3)), put(hearing.files, "/Desktop/dog.png", png(10, 10)), put(hearing.files, "/Desktop/bad.wav", "RIFF");
    Assistant a(g_pool, hearing.host());
    import(a);
    CHECK(a.send("Listen") && wait(a, idle) && a.status(&s) && s.model_takes_sounds && !s.model_takes_pictures);
    const uint32_t without = s.used;
    a.new_chat();
    CHECK(wait(a, [](const AssistantStatus& t) { return !t.busy && t.messages == 0; }));
    CHECK(send(a, "Listen", {"/Desktop/talk.wav"}) && wait(a, idle) && a.status(&s) && s.error.empty() && s.used == without + 50);      // (300 steps, two to a part, three parts to a place)
    CHECK(send(a, "See", {"/Desktop/dog.png"}) && wait(a, idle) && a.status(&s) && s.error.empty());
    CHECK(send(a, "Hear", {"/Desktop/bad.wav"}) && wait(a, idle) && a.status(&s) && !s.error.empty());
  }
}

// Files of an earlier session that were damaged: read as far as they make sense, never a crash.
static void test_damaged_files() {
  Machine machine;
  CHECK(machine.files.create_directory("/Desktop") == Status::Ok && machine.files.create_directory("/AppStore") == Status::Ok);
  put(machine.files, "/Desktop/m.gguf", ai_test::scripted_model()), put(machine.files, "/Desktop/cat.png", png(9, 9));
  uint64_t number = 0;
  {
    Assistant a(g_pool, machine.host());
    a.start();
    CHECK(a.import_file("/Desktop/m.gguf") && wait(a, [](const AssistantStatus& s) { return !s.busy && !s.model.empty(); }) && a.send("calc") && wait(a, idle) && send(a, "Hello", {"/Desktop/cat.png"}) && wait(a, idle));
    AssistantStatus s(g_pool);
    CHECK(a.status(&s));
    number = s.chat;
  }
  // Every file it keeps besides the model.
  std::vector<std::pair<std::string, std::string>> good = {{filesystem::layout::kAssistantSettings, get(machine.files, filesystem::layout::kAssistantSettings)}};
  UniquePointer<filesystem::IDirectory> folder;
  filesystem::DirectoryEntry entry;
  CHECK(machine.files.open_directory(filesystem::layout::kAssistantChats, &folder) == Status::Ok);
  while (folder && folder->next(&entry) == Status::Ok) {
    const std::string path = std::string(filesystem::layout::kAssistantChats) + "/" + entry.name.c_str();
    good.push_back({path, get(machine.files, path.c_str())});
  }
  folder.reset();
  CHECK(good.size() >= 2 && number != 0);
  std::mt19937 random(4);
  uint32_t read_again = 0;
  for (int i = 0; i < 400; ++i) {
    for (const auto& file : good) {
      std::string bytes = file.second;
      CHECK(!bytes.empty());
      const uint32_t how = random() % 3;
      if (how == 0) bytes.resize(random() % bytes.size());
      else if (how == 1)
        for (int flips = 0; flips < 3; ++flips) bytes[random() % bytes.size()] ^= static_cast<char>(1u << (random() % 8));
      put(machine.files, file.first.c_str(), bytes);
    }
    ChatStore store(g_pool, machine.files);
    AssistantSettings settings(g_pool);
    (void)store.load_settings(&settings);
    CHECK(settings.context >= ChatStore::kMinContext && settings.context <= ChatStore::kMaxContext);
    (void)store.load();
    Conversation messages(g_pool);
    read_again += store.read(number, &messages);
  }
  CHECK(read_again > 100 && read_again < 400);
}

int main() {
  test_answers();
  test_tools();
  application_tools();
  test_service();
  test_attachments();
  test_damaged_files();
  CHECK(g_pool.live == 0);
  if (g_failed) return printf("AiAssistantTest: %d of %d checks FAILED\n", g_failed, g_checks), 1;
  printf("AiAssistantTest: all %d checks passed\n", g_checks);
}
