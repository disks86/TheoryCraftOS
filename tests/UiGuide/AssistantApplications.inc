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

// The assistant's tools for applications (src/Desktop/AssistantApplications, gui::Control::describe), on the real desktop: every application of the Start menu is
// opened and all its controls are looked at, a calculation is clicked and typed, a text is written, a menu chosen, a dialog answered, and everything that must
// not be possible is tried. No threads run here, so what a click sets off has happened when the tool is done.
namespace applications_test {

struct Tools {
  allocators::IAllocator& a;
  ai::ToolBox box;
  List<uint32_t> granted;
  bool shown = getenv("TCOS_SHOW_TOOLS") != nullptr;

  Tools(allocators::IAllocator& allocator, desktop::Desktop& d) : a(allocator), box(allocator, host_of(d)), granted(allocator) {}
  static ai::ToolHost host_of(desktop::Desktop& d) {
    ai::ToolHost host;
    host.applications = &d.assistant_applications();
    return host;
  }
  // What the user would be asked (empty: nothing), or why it is refused ("!...").
  std::string check(const char* name, const std::string& arguments, bool agree = false) {
    String question(a);
    uint32_t grants = 0;
    const ai::ToolBox::Ask ask = box.check(ai::ToolChoice{}, name, ai::parse_json(a, StringView(arguments.data(), arguments.size())), &question, granted.view(), &grants);
    CHECK((ask == ai::ToolBox::Ask::No) == question.empty());
    if (agree && grants) CHECK(granted.push_back(grants));
    return (ask == ai::ToolBox::Ask::Refused ? "!" : "") + std::string(question.c_str());
  }
  // Does it, as if the user agreed. "!..." if it did not work.
  std::string use(const char* name, const std::string& arguments) {
    const std::string question = check(name, arguments, true);
    if (question[0] == '!') return question;
    String result(a);
    const bool done = box.run(name, ai::parse_json(a, StringView(arguments.data(), arguments.size())), nullptr, &result);
    if (shown) printf("--- %s %s%s\n%s\n", name, arguments.c_str(), done ? "" : " (failed)", result.c_str());
    CHECK(!result.empty());
    return (done ? "" : "!") + std::string(result.c_str());
  }
};
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// Every control on show says what it is, and what it tells of its parts is where the mouse finds them.
void all_described(allocators::IAllocator& a, Control& c, const char* where) {
  for (uint32_t i = 0; i < c.child_count(); ++i) {
    Control& child = *c.child(i);
    if (!child.visible() || !child.bounds().width || !child.bounds().height) continue;
    ControlDescription d(a);
    child.describe(&d);
    if (d.kind == "control") printf("in %s a control does not say what it is (%s)\n", where, typeid(child).name());
    CHECK(d.kind != "control" && d.complete() && d.parts.count() == d.part_count);
    for (const ControlDescription::Part& p : d.parts) {
      const bool inside = p.area.x >= 0 && p.area.y >= 0 && p.area.x + static_cast<int32_t>(p.area.width) <= static_cast<int32_t>(child.bounds().width) && p.area.y + static_cast<int32_t>(p.area.height) <= static_cast<int32_t>(child.bounds().height);
      if (!inside) printf("in %s: %s of a %s is at %d,%d %ux%u of %ux%u\n", where, p.text.c_str(), std::string(d.kind.data(), d.kind.size()).c_str(), p.area.x, p.area.y, p.area.width, p.area.height, child.bounds().width, child.bounds().height);
      CHECK(inside && p.name_at + p.name_size <= p.text.size() && (p.from < 0 || static_cast<uint64_t>(p.from) < d.parts.count()));
    }
    all_described(a, child, where);
  }
}

}  // namespace applications_test

static void ui_guide_assistant_applications() {
  namespace at = assistant_test;
  using namespace applications_test;
  using namespace hardware;
  TestAllocator a;
  {
    Screen screen(a, 1200, 800);
    filesystem::RamFileSystem fs(a);
    for (const char* folder : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    at::put(fs, "/Desktop/Documents/letter.txt", "Dear reader");
    at::put(fs, "/Desktop/Scripted.gguf", ai_test::scripted_model());
    at::NoNetwork net, pages;
    at::Machine machine;
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    ai::AssistantHost host;
    host.network = &net;
    host.tools.network = &pages;
    host.context = host.tools.context = &machine;
    host.hardware = &at::Machine::hardware;
    d.set_assistant_host(host);
    d.set_file_system(&fs);
    Window& w = d.window();
    Tools t(a, d);

    // --- What there is, and what is open.
    const std::string available = t.use("list_applications", "{}");
    CHECK(has(available, "Calculator\n") && has(available, "Word Processor\n") && has(available, "Terminal\n") && !has(available, "Shut Down") && !has(available, "Install Theory"));
    CHECK(t.use("list_open_applications", "{}") == "No application is open.");
    CHECK(has(t.use("open_application", "{\"name\": \"Solitaire\"}"), "!There is no application \"Solitaire\""));
    CHECK(has(t.use("list_controls", "{\"window\": \"Calculator\"}"), "!There is no open window"));

    // --- A calculation, with the mouse and then with the keyboard. One question for all of it.
    CHECK(t.check("open_application", "{\"name\": \"calculator\"}").empty() && has(t.use("open_application", "{\"name\": \"calculator\"}"), "] Calculator") && d.calculator_count() == 1);
    CHECK(has(t.use("list_open_applications", "{}"), "] Calculator (in front)"));
    const std::string asked = t.check("list_controls", "{\"window\": \"Calculator\"}");
    CHECK(has(asked, "use it") && has(asked, "\nCalculator"));
    const std::string keypad = t.use("list_controls", "{\"window\": \"Calculator\"}");
    CHECK(has(keypad, "] display, value \"0\"") && has(keypad, "] button \"7\"") && has(keypad, "] button \"=\"") && has(keypad, "] menu bar"));
    for (const char* key : {"7", "*", "6", "="}) {
      const std::string call = std::string("{\"window\": \"Calculator\", \"control\": \"") + key + "\"}";
      CHECK(t.check("click_control", call).empty() && has(t.use("click_control", call), "Clicked."));
    }
    CHECK(has(t.use("list_controls", "{\"window\": \"Calculator\"}"), "] display, value \"42\""));
    CHECK(has(t.use("press_keys", "{\"window\": \"Calculator\", \"keys\": \"escape 8 * 2 enter\"}"), "Pressed."));
    CHECK(has(t.use("list_controls", "{\"window\": \"Calculator\"}"), "] display, value \"16\""));
    CHECK(has(t.use("type_text", "{\"window\": \"Calculator\", \"text\": \"9-4=\"}"), "The display shows now: \"5\"") && has(t.use("list_controls", "{\"window\": \"Calculator\"}"), "] display, value \"5\""));
    // By number, also as a number; and everything about one control.
    uint32_t seven = 0, window = 0;
    {
      const size_t at_seven = keypad.find("] button \"7\""), open = keypad.rfind('[', at_seven);
      seven = static_cast<uint32_t>(strtoul(keypad.c_str() + open + 1, nullptr, 10)), window = static_cast<uint32_t>(strtoul(keypad.c_str() + 1, nullptr, 10));
    }
    const std::string number = "{\"window\": " + std::to_string(window) + ", \"control\": " + std::to_string(seven) + "}";
    const std::string about = t.use("list_controls", number);
    CHECK(has(about, "button \"7\"") && has(about, "enabled: yes") && has(about, "on show: yes") && has(about, "position in the window: ") && has(about, "size: "));
    CHECK(has(t.use("click_control", number), "Clicked. The display shows now: \"7\"") && has(t.use("list_controls", "{\"window\": \"Calculator\"}"), "] display, value \"7\""));
    CHECK(t.use("click_control", "{\"window\": \"Calculator\", \"control\": \"8\", \"x\": 5000, \"y\": 1}") == "!That point is not on the control.");
    CHECK(has(t.use("click_control", "{\"window\": \"Calculator\", \"control\": \"sin\"}"), "!There is no control \"sin\"") && has(t.use("click_control", "{\"window\": \"Calculator\"}"), "!Say which control"));
    CHECK(has(t.use("list_controls", "{}"), "!The argument \"window\" is missing."));
    // The keys of the desktop are not the window's.
    for (const char* keys : {"alt+f4", "alt+tab", "ctrl+escape", "ctrl+tab", "win+r", "hyper", "ctrl+", "f13", ""}) CHECK(t.check("press_keys", std::string("{\"window\": \"Calculator\", \"keys\": \"") + keys + "\"}")[0] == '!');
    CHECK(has(t.check("type_text", "{\"window\": \"Calculator\", \"text\": \"\xC3\xA9\"}"), "!Nothing was typed: the keyboard has no key for \"\xC3\xA9\""));

    // --- A text: typed, changed, and the question before it is thrown away.
    CHECK(has(t.use("open_application", "{\"name\": \"Text Editor\"}"), "] Text Editor"));
    CHECK(has(t.use("type_text", "{\"window\": \"Text Editor\", \"text\": \"Hello, World! (it\xE2\x80\x99s me)\\nsecond\"}"), "It holds now: \"Hello, World! (it's me) second\""));
    CHECK(has(t.use("type_text", "{\"window\": \"Text Editor\", \"control\": \"text editor\", \"text\": \"All new\", \"replace\": true}"), "It holds now: \"All new\""));
    std::string editor = t.use("list_controls", "{\"window\": \"Text Editor\"}");
    CHECK(has(editor, "] text editor, value \"All new\"") && has(editor, "1. File (closed)"));
    CHECK(has(t.use("list_controls", "{\"window\": \"Text Editor\", \"control\": \"menu bar\"}"), "File > Save"));
    CHECK(has(t.use("click_control", "{\"window\": \"Text Editor\", \"item\": \"Edit > Select All\"}"), "Clicked.") && has(t.use("press_keys", "{\"window\": \"Text Editor\", \"keys\": \"delete x\"}"), "It holds now: \"x\""));
    // A space would press the button that has the keyboard.
    CHECK(has(t.use("click_control", "{\"window\": \"Calculator\", \"control\": \"C\"}"), "Clicked.") && has(t.use("type_text", "{\"window\": \"Calculator\", \"text\": \"1 2\"}"), "!The keyboard is on a button now."));
    // A menu that is open is told, and can be chosen from.
    const std::string menu = t.use("click_control", "{\"window\": \"Text Editor\", \"item\": \"Edit\"}");
    CHECK(has(menu, "Open now: [") && has(menu, "Select All") && has(t.use("list_controls", "{\"window\": \"Text Editor\"}"), "] menu"));
    CHECK(has(t.use("click_control", "{\"window\": \"Text Editor\", \"item\": \"Select All\"}"), "Clicked.") && w.popup() == nullptr);
    CHECK(has(t.use("click_control", "{\"window\": \"Text Editor\", \"control\": \"text editor\", \"button\": \"right\"}"), "Open now: [") && w.popup() != nullptr);
    CHECK(has(t.use("press_keys", "{\"window\": \"Text Editor\", \"keys\": \"esc\"}"), "Pressed.") && w.popup() == nullptr);
    // Opening a file: the dialog is another window, where each thing is asked about by itself, and the editor waits for it.
    const std::string dialog = t.use("press_keys", "{\"window\": \"Text Editor\", \"keys\": \"ctrl+s\"}");
    CHECK(has(dialog, "a dialog that must be answered first"));
    CHECK(has(t.use("click_control", "{\"window\": \"Text Editor\", \"control\": \"text editor\"}"), "!Another window must be answered first: ["));
    CHECK(has(t.use("close_application", "{\"window\": \"Text Editor\"}"), "!Another window must be answered first: ["));
    const std::string file_window = dialog.substr(dialog.rfind('[') + 1, dialog.rfind(']') - dialog.rfind('[') - 1);
    const std::string files = t.use("list_controls", "{\"window\": \"" + file_window + "\"}");
    CHECK(has(files, "] text box \"File name\"") && has(files, "] button \"Cancel\""));
    const std::string typed = t.check("type_text", "{\"window\": \"" + file_window + "\", \"control\": \"File name\", \"text\": \"poem.txt\"}");
    CHECK(has(typed, "Type \"poem.txt\" in text box \"File name\" of this window?\n"));
    CHECK(has(t.use("type_text", "{\"window\": \"" + file_window + "\", \"control\": \"File name\", \"text\": \"poem.txt\", \"replace\": true}"), "poem.txt") && !t.check("click_control", "{\"window\": \"" + file_window + "\", \"control\": \"Save\"}").empty());
    CHECK(has(t.use("click_control", "{\"window\": \"" + file_window + "\", \"control\": \"Save\"}"), "The window is closed now."));
    filesystem::DirectoryEntry entry;
    CHECK(fs.stat("/Desktop/Documents/poem.txt", &entry) == filesystem::Status::Ok || fs.stat("/Desktop/poem.txt", &entry) == filesystem::Status::Ok || fs.stat("/poem.txt", &entry) == filesystem::Status::Ok);
    CHECK(has(t.use("type_text", "{\"window\": \"Text Editor\", \"text\": \"more\"}"), "Typed."));
    const std::string unsaved = t.use("close_application", "{\"window\": \"Text Editor\"}");
    CHECK(has(unsaved, "!The window is still open: it asks something first, in ["));
    const std::string question = unsaved.substr(unsaved.rfind('[') + 1, unsaved.rfind(']') - unsaved.rfind('[') - 1);
    CHECK(has(t.use("click_control", "{\"window\": \"" + question + "\", \"control\": \"Don't Save\"}"), "Clicked.") && !has(t.use("list_open_applications", "{}"), "Text Editor"));
    CHECK(t.use("close_application", "{\"window\": \"Calculator\"}") == "Closed." && t.use("list_open_applications", "{}") == "No application is open.");

    // --- A terminal runs what is typed, so every text is shown to the user, and one answer of theirs is for one text.
    CHECK(has(t.use("open_application", "{\"name\": \"Terminal\"}"), "Terminal"));
    (void)t.check("list_controls", "{\"window\": \"Terminal\"}", true);
    for (uint32_t i = 0; i < 2; ++i) CHECK(has(t.check("type_text", "{\"window\": \"Terminal\", \"text\": \"rm -r /\\n\"}", true), "Type \"rm -r / [Enter]\" in what has the keyboard of this window?"));
    CHECK(has(t.check("type_text", "{\"window\": \"Terminal\", \"text\": \"" + std::string(500, 'x') + "\"}"), "!The text is too long"));
    CHECK(has(t.use("type_text", "{\"window\": \"Terminal\", \"text\": \"echo hi\"}"), "echo hi"));
    CHECK(!t.check("close_application", "{\"window\": \"Terminal\"}").empty() && t.use("close_application", "{\"window\": \"Terminal\"}") == "Closed.");

    // --- A spreadsheet: a cell by its name, whether it is on show or not.
    CHECK(has(t.use("open_application", "{\"name\": \"Spreadsheet\"}"), "Spreadsheet"));
    CHECK(has(t.use("click_control", "{\"window\": \"Spreadsheet\", \"item\": \"B3\"}"), "It holds now: \"B3\"") && has(t.use("type_text", "{\"window\": \"Spreadsheet\", \"control\": \"spreadsheet\", \"text\": \"12\\n\"}"), "Typed."));
    CHECK(has(t.use("click_control", "{\"window\": \"Spreadsheet\", \"item\": \"C90\"}"), "It holds now: \"C90\"") && has(t.use("type_text", "{\"window\": \"Spreadsheet\", \"control\": \"spreadsheet\", \"text\": \"=B3*2\\n\"}"), "Typed."));
    const std::string cells = t.use("list_controls", "{\"window\": \"Spreadsheet\", \"control\": \"spreadsheet\"}");
    CHECK(has(cells, "1. B3: 12") && has(cells, "2. C90: 24"));

    // --- Every application of the Start menu: all its controls say what they are. (The assistant's own window is out of bounds.)
    for (size_t from = 0; from < available.size(); from = available.find('\n', from) + 1) {
      const std::string name = available.substr(from, available.find('\n', from) - from);
      const std::string opened = t.use("open_application", "{\"name\": \"" + name + "\"}");
      CHECK(opened[0] != '!');
      layout_checked(w);
      if (Frame* frame = d.windows().active()) all_described(a, *frame, name.c_str());
      if (name == "Assistant") continue;
      const size_t open = opened.find('[');
      if (open == std::string::npos) continue;
      const std::string id = opened.substr(open + 1, opened.find(']') - open - 1);
      CHECK(has(t.use("list_controls", "{\"window\": \"" + id + "\"}"), ("[" + id + "] ").c_str()));
      if (d.windows().has_modal()) (void)t.use("close_application", "{\"window\": \"" + id + "\"}");
    }

    // --- The assistant cannot use itself, however it is asked, nor its questions.
    for (const char* call : {"click_control", "list_controls", "close_application"}) CHECK(has(t.check(call, "{\"window\": \"Assistant\", \"control\": \"Settings\"}"), "!The assistant's own window cannot be used."));
    CHECK(has(t.check("type_text", "{\"window\": \"Assistant\", \"text\": \"x\"}"), "!The assistant's own") && has(t.check("press_keys", "{\"window\": \"Assistant\", \"keys\": \"enter\"}"), "!The assistant's own"));

    // --- The whole way: a model asks for a click and then for a file. The first question is in its window; the second comes to where the user is looking then.
    desktop::AssistantWindow& m = *d.open_assistant();
    CHECK(m.assistant() && m.assistant()->import_file("/Desktop/Scripted.gguf"));
    const uint32_t calculators = d.calculator_count();
    CHECK(has(t.use("click_control", "{\"window\": \"Calculator\", \"control\": \"C\"}"), "Clicked."));
    (void)d.open_assistant();
    m.show_page(desktop::AssistantWindow::kConversation);
    layout_checked(w);
    at::say(w, m, "look");
    CHECK(at::last_message(*m.assistant()) == "The tool has answered." && !m.allow_button().visible() && !m.tool_question().showing() && calculators == 1);
    at::say(w, m, "click");
    layout_checked(w);
    CHECK(m.allow_button().visible() && !m.tool_question().showing());
    // (the whole question is on show: its last line names the window)
    {
      Control* text = nullptr;
      for (uint32_t i = 0; i < m.allow_button().parent()->child_count(); ++i)
        if (auto* p = dynamic_cast<Paragraph*>(m.allow_button().parent()->child(i))) text = p->text().contains("Calculator") ? p : text;
      CHECK(text && static_cast<int32_t>(text->bounds().height) >= Paragraph::height_for(static_cast<Paragraph*>(text)->text(), static_cast<int32_t>(text->bounds().width)));
    }
    battery_test::shot(screen, w, "assistant-use");
    click_center(w, m.allow_button());
    CHECK(has(t.use("list_controls", "{\"window\": \"Calculator\"}"), "] display, value \"7\""));
    layout_checked(w);
    CHECK(m.tool_question().showing() && m.tool_question().question().contains("/Desktop/Documents/made.txt") && w.focus() == &m.tool_question().refuse_button());
    battery_test::shot(screen, w, "assistant-tool-question");
    CHECK(has(t.check("click_control", "{\"window\": \"" + std::to_string(m.tool_question().serial()) + "\", \"control\": \"Allow\"}"), "!The assistant's own window"));
    press(w, key::kEnter);      // (Don't Allow)
    CHECK(!m.tool_question().showing() && fs.stat("/Desktop/Documents/made.txt", &entry) == filesystem::Status::NotFound && at::last_message(*m.assistant()) == "The tool has answered.");
    // Allowed once is allowed for that answer, not for the next.
    (void)d.open_assistant();
    at::say(w, m, "click");
    CHECK(m.allow_button().visible() && !m.tool_question().showing());
    click_center(w, m.allow_button());
    CHECK(m.tool_question().showing());
    click_center(w, m.tool_question().allow_button());
    CHECK(!m.tool_question().showing() && fs.stat("/Desktop/Documents/made.txt", &entry) == filesystem::Status::Ok && entry.size == 4);
  }
  CHECK(a.live == 0);
}
