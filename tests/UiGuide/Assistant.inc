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

// The Assistant (src/Desktop/AssistantWindow), with a model whose answers are known beforehand (tests/AiTestModel.hpp) on the CPU: a whole conversation from the
// keyboard, the permissions, the models page, the settings. No threads run here, so every answer is there when the key was pressed.
#include "../AiTestModel.hpp"
#include "Ai/Gguf.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"

namespace assistant_test {

struct Machine {
  uint32_t opened = 0;
  static bool hardware(void*, ai::ComputeHardware* out) {
    out->processors = 1, out->free_memory = uint64_t{1} << 30;
    return true;
  }
  static bool now(void*, ai::TemplateClock* out) { return *out = ai::TemplateClock{2026, 12, 15, 2, 9, 30, 0}, true; }
  static uint64_t seconds(void*) { return 1797327000; }
};

// A network without a server.
struct NoNetwork final : ai::IModelNetwork {
  uint32_t asked = 0;
  std::string last;
  bool fetch(StringView url, StringView, uint64_t, String*, uint32_t* status) override { return ++asked, last = std::string(url.data(), url.size()), *status = 0, false; }
  bool post(StringView, StringView, ConstByteView, uint64_t, String*, uint32_t* status) override { return ++asked, *status = 0, false; }
  bool download(StringView, uint64_t, uint64_t*, Sink, void*, const bool*) override { return ++asked, false; }
  StringView last_error() const override { return "the server could not be found"; }
};

void put(filesystem::RamFileSystem& fs, const char* path, const std::string& bytes) {
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok &&
        f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &done) == filesystem::Status::Ok && done == bytes.size());
}

std::string last_message(ai::Assistant& a) {
  std::string out;
  a.with_messages([&](ai::ConversationView all) {
    if (!all.empty()) out = std::string(all[all.size() - 1]->text.c_str());
  });
  return out;
}

void say(Window& w, desktop::AssistantWindow& m, const char* text) {
  m.activate();      // (as a click in it does)
  w.set_focus(&m.input());
  type_text(w, text);
  CHECK(m.send_button().enabled());
  press(w, hardware::key::kEnter);
}

// A picture file, and the part of the scripted model that sees.
std::string picture(allocators::IAllocator& a) {
  media::Image image(a);
  ByteBuffer file(a);
  CHECK(image.create(40, 30));
  for (uint32_t& p : image.frame(0)) p = 0xFF4080C0;
  CHECK(media::encode_png(image, 1, &file));
  return std::string(reinterpret_cast<const char*>(file.view().data()), file.size());
}
std::string eyes(allocators::IAllocator& a) {
  struct Source final : ai::IModelSource {
    std::string bytes = ai_test::scripted_model();
    uint64_t size() const override { return bytes.size(); }
    bool read(uint64_t offset, ByteView out) override {
      const bool ok = offset <= bytes.size() && out.size() <= bytes.size() - offset;
      if (ok) (void)out.copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()) + offset, out.size()));
      return ok;
    }
  } model;
  ai::GgufFile head(a);
  String error(a);
  CHECK(head.open(model, &error));
  ai_test::EncoderShape s;
  s.layers = 1, s.out = static_cast<uint32_t>(head.integer("llama.embedding_length", 0));
  return ai_test::encoder_model(s);
}

}  // namespace assistant_test

static void ui_guide_assistant() {
  namespace at = assistant_test;
  using namespace hardware;
  TestAllocator a;
  {
    Screen screen(a, 1000, 700);
    filesystem::RamFileSystem fs(a);
    for (const char* folder : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    at::put(fs, "/Desktop/Scripted.gguf", ai_test::scripted_model());
    at::NoNetwork net, pages;
    at::Machine machine;
    kernel::Clipboard clipboard(a);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_clipboard(&clipboard);
    ai::AssistantHost host;
    host.network = &net;
    host.tools.network = &pages;
    host.context = host.tools.context = &machine;
    host.hardware = &at::Machine::hardware;
    host.tools.now = &at::Machine::now;
    host.seconds = &at::Machine::seconds;
    d.set_assistant_host(host);
    d.set_file_system(&fs);
    Window& w = d.window();
    desktop::AssistantWindow* opened = d.open_assistant();
    CHECK(opened && opened == &d.assistant() && d.open_assistant() == opened && opened->assistant());      // (one window)
    if (!opened || !opened->assistant()) return;
    desktop::AssistantWindow& m = *opened;
    MenuBar& bar = m.menu_bar();
    layout_checked(w);
    CHECK(m.title().equals("Assistant") && standard_menu_order(bar) && menus_have_access_keys(m, bar) && help_menu_ends_in_about(bar, "Assistant"));
    CHECK(bar.menu(0)->item(bar.menu(0)->item_count() - 1)->text.view().equals("Exit"));
    battery_test::shot(screen, w, "assistant-welcome");

    // Without a model there is nothing to send to, and the window says what to do about it.
    CHECK(w.focus() == &m.input() && m.status() == StringView("No model on this computer yet."));
    type_text(w, "Hi");
    CHECK(!m.send_button().enabled() && !m.stop_button().enabled() && !bar.find_item("Answer", "Try Again")->enabled() && !m.model_box().enabled());
    press(w, key::kEnter);
    CHECK(m.input().text().equals("Hi") && m.assistant());
    CHECK(m.input().set_text(""));

    // The models page: what there is to get. A name in no list can be typed; a server that is not there is said in plain words.
    m.show_page(desktop::AssistantWindow::kModels);
    layout_checked(w);
    CHECK(m.model_list().item_count() > 10 && !m.use_button().enabled() && !m.download_button().enabled() && !m.delete_button().enabled() && !m.cancel_button().enabled());
    const uint32_t all = m.model_list().item_count();
    alt(w, 's');
    CHECK(w.focus() == &m.search_box());
    type_text(w, "qwen3");
    CHECK(m.model_list().item_count() > 0 && m.model_list().item_count() < all);
    m.model_list().select_item(0);
    CHECK(m.download_button().enabled() && !m.use_button().enabled() && bar.find_item("Model", "Download")->enabled());
    layout_checked(w);
    battery_test::shot(screen, w, "assistant-models");
    CHECK(!m.progress_bar().visible());      // (nothing is on its way)
    CHECK(m.search_box().set_text("somebody/unheard-of:7b") && m.model_list().item_count() == 0 && m.download_button().enabled());
    CHECK(m.download_selected() && net.asked > 0 && net.last == "https://registry.ollama.ai/v2/somebody/unheard-of/manifests/7b");
    CHECK(m.download_status().contains("somebody/unheard-of") && m.download_status().contains("could not be found"));
    CHECK(m.search_box().set_text("not a model name!") && !m.download_button().enabled());
    CHECK(m.search_box().set_text(""));

    // A file of the user's own becomes a model; the first one is the one to use.
    CHECK(m.assistant()->import_file("/Desktop/Scripted.gguf"));
    CHECK(m.model_list().item_count() == all + 1);
    m.model_list().select_item(0);
    String cell(a);
    CHECK(m.model_list().item_text(0, 0, &cell) && cell == "local/Scripted" && m.model_list().item_text(0, 3, &cell) && cell == "In use");
    CHECK(!m.use_button().enabled() && m.delete_button().enabled() && !m.download_button().enabled());      // (it is in use already)
    layout_checked(w);

    // A conversation from the keyboard alone. Shift+Enter starts a new line, Enter sends.
    m.show_page(desktop::AssistantWindow::kConversation);
    layout_checked(w);
    w.set_focus(&m.input());
    type_text(w, "Good");
    press(w, key::kEnter, modifier::kLeftShift);
    type_text(w, "morning");
    CHECK(m.input().text().equals("Good\nmorning"));
    press(w, key::kEnter);
    CHECK(m.input().text().empty() && at::last_message(*m.assistant()) == "Hello there, how are **you**?");
    CHECK(m.status().contains("Scripted") && m.status().contains("CPU") && m.chat_list().item_count() == 1 && m.model_box().selected_index() == 0);
    // Copying from the conversation gives what is shown.
    w.set_focus(&m.chat());
    press(w, key::kA, modifier::kLeftControl);
    press(w, key::kA + 2, modifier::kLeftControl);
    String copied(a);
    CHECK(clipboard.get_text(&copied) && copied.view().contains("Good\nmorning") && copied.view().contains("Hello there, how are you?"));

    // A tool that needs no leave.
    at::say(w, m, "please calc");
    CHECK(at::last_message(*m.assistant()) == "The tool has answered.");
    m.assistant()->with_messages([&](ai::ConversationView c) {
      CHECK(c.size() == 6 && c[3]->calls.count() == 1 && c[3]->text == "Let me see." && c[4]->role == ai::ChatMessage::Role::Tool && c[4]->text.view().contains("42") && !c[4]->failed);
    });
    // Opening an application: the Start menu's own command.
    at::say(w, m, "open it");
    CHECK(at::last_message(*m.assistant()) == "The tool has answered." && d.calculator_count() == 1);

    // Writing a file asks first. "Don't Allow" is where the keyboard is safe; the file is not written then.
    filesystem::DirectoryEntry e;
    at::say(w, m, "write it");
    layout_checked(w);
    battery_test::shot(screen, w, "assistant-question");
    CHECK(m.allow_button().visible() && m.refuse_button().visible() && m.stop_button().enabled() && m.status() == StringView("Waiting for your answer.") && !m.send_button().enabled());
    press(w, key::kEnter);      // (the focus is still in the text: this is no answer)
    CHECK(m.allow_button().visible() && fs.stat("/Desktop/Documents/made.txt", &e) == filesystem::Status::NotFound);
    click_center(w, m.refuse_button());
    CHECK(!m.allow_button().visible() && at::last_message(*m.assistant()) == "The tool has answered." && fs.stat("/Desktop/Documents/made.txt", &e) == filesystem::Status::NotFound);
    at::say(w, m, "write it");
    press(w, key::kEscape);      // stops: not written either, and no more is said
    CHECK(!m.allow_button().visible() && !m.stop_button().enabled() && fs.stat("/Desktop/Documents/made.txt", &e) == filesystem::Status::NotFound);
    at::say(w, m, "write it");
    layout_checked(w);
    click_center(w, m.allow_button());
    CHECK(fs.stat("/Desktop/Documents/made.txt", &e) == filesystem::Status::Ok && e.size == 15);
    // Web pages are off until the user turns them on.
    at::say(w, m, "page");
    CHECK(!m.allow_button().visible() && pages.asked == 0);
    // A call that makes no sense is told to the model, not to the machine.
    at::say(w, m, "broken");
    CHECK(at::last_message(*m.assistant()) == "The tool has answered.");
    at::say(w, m, "think");
    CHECK(at::last_message(*m.assistant()) == "I have thought.");
    w.set_focus(&m.chat());
    press(w, key::kA, modifier::kLeftControl);
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(clipboard.get_text(&copied) && !copied.view().contains("Hmm, hmm."));
    CHECK(choose(w, bar, "View", "Thoughts and Tool Results") && bar.find_item("View", "Thoughts and Tool Results")->checked());
    press(w, key::kA, modifier::kLeftControl);
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(clipboard.get_text(&copied) && copied.view().contains("Hmm, hmm."));
    CHECK(choose(w, bar, "Answer", "Try Again") && at::last_message(*m.assistant()) == "I have thought.");
    layout_checked(w);
    battery_test::shot(screen, w, "assistant-conversation");

    // Another conversation, and back: the first is as it was.
    press(w, key::kA + 13, modifier::kLeftControl);
    CHECK(at::last_message(*m.assistant()).empty() && m.chat_list().selected_item() == -1 && !m.new_button().enabled() && w.focus() == &m.input());
    at::say(w, m, "Second");
    CHECK(m.chat_list().item_count() == 2 && m.chat_list().selected_item() == 0);
    m.chat_list().select_item(1);
    CHECK(at::last_message(*m.assistant()) == "I have thought.");
    // Del asks; Enter is Cancel.
    w.set_focus(&m.chat_list());
    press(w, key::kDelete);
    CHECK(m.question().showing() && m.question().default_choice() == MessageDialog::Choice::Decline && m.question().accept_button().text().equals("Delete"));
    press(w, key::kEnter);
    CHECK(!m.question().showing() && m.chat_list().item_count() == 2);
    press(w, key::kDelete);
    alt(w, 'd');
    CHECK(!m.question().showing() && m.chat_list().item_count() == 1 && at::last_message(*m.assistant()).empty());

    // Settings apply at once; the instructions when the user says so.
    m.show_page(desktop::AssistantWindow::kSettings);
    layout_checked(w);
    battery_test::shot(screen, w, "assistant-settings");
    ai::AssistantSettings s(a);
    CHECK(!m.web_box().checked() && m.files_box().checked());
    {      // filling the controls changes no setting, also none they cannot show exactly (a memory limit between two of the choices)
      CHECK(m.assistant()->settings(&s) && s.think && s.tools.files && s.tools.applications && !s.tools.web && !s.tools.comfyui);
      const uint64_t memory = s.device_memory, serial = [&] { ai::AssistantStatus now(a); (void)m.assistant()->status(&now); return now.settings_serial; }();
      s.device_memory = uint64_t{560} << 20, s.context = 16384, s.think = false;
      CHECK(m.assistant()->change_settings(s));
      ai::AssistantStatus now(a);
      CHECK(m.assistant()->status(&now) && now.settings_serial == serial + 1);      // (that one change, and none of the window's own)
      CHECK(m.assistant()->settings(&s) && s.device_memory == uint64_t{560} << 20 && s.context == 16384 && !s.think && s.tools.files);
      s.device_memory = memory, s.context = 8192, s.think = true;
      CHECK(m.assistant()->change_settings(s));
    }
    click_center(w, m.web_box());
    CHECK(m.assistant()->settings(&s) && s.tools.web && m.web_box().checked());
    CHECK(!m.comfyui_box().checked());
    click_center(w, m.comfyui_box());
    CHECK(m.assistant()->settings(&s) && s.tools.comfyui && m.comfyui_box().checked());
    m.context_box().set_selected_index(1);
    CHECK(m.assistant()->settings(&s) && s.context == 4096);
    CHECK(!m.apply_button().enabled());
    w.set_focus(&m.instructions_box());
    type_text(w, "Be brief.");
    CHECK(m.apply_button().enabled() && m.assistant()->settings(&s) && s.instructions.empty());
    click_center(w, m.apply_button());
    CHECK(!m.apply_button().enabled() && m.assistant()->settings(&s) && s.instructions == "Be brief." && s.tools.web && s.context == 4096);
    // Now a page may be read, if the user agrees to this one.
    m.show_page(desktop::AssistantWindow::kConversation);
    layout_checked(w);
    at::say(w, m, "page");
    CHECK(m.allow_button().visible() && pages.asked == 0);
    layout_checked(w);
    click_center(w, m.allow_button());
    CHECK(pages.asked == 1 && pages.last == "https://example.com/");

    // Deleting the model asks as well; then there is none.
    m.show_page(desktop::AssistantWindow::kModels);
    layout_checked(w);
    m.model_list().select_item(0);
    w.set_focus(&m.model_list());
    press(w, key::kDelete);
    CHECK(m.question().showing() && m.question().default_choice() == MessageDialog::Choice::Decline);
    press(w, key::kEscape);
    CHECK(m.model_list().item_count() == all + 1);
    press(w, key::kDelete);
    alt(w, 'd');
    CHECK(m.model_list().item_count() == all && m.model_box().item_count() == 0);
    CHECK(choose(w, bar, "Help", "About Assistant") && d.notice_dialog().showing() && d.notice_dialog().title().equals("About Assistant"));
    press(w, key::kEnter);
    CHECK(choose(w, bar, "File", "Exit") && !m.manager());
    // Opened again it is where it was: the conversations were kept.
    CHECK(d.open_assistant() == &m && m.chat_list().item_count() == 2);

    // Pictures. A model that only reads takes none, and the window says so.
    m.show_page(desktop::AssistantWindow::kConversation);
    layout_checked(w);
    CHECK(fs.create_directory("/Desktop/Pictures") == filesystem::Status::Ok && fs.create_directory("/Desktop/Documents/seeing") == filesystem::Status::Ok);
    at::put(fs, "/Desktop/Pictures/cat.png", at::picture(a)), at::put(fs, "/Desktop/Pictures/dog.png", at::picture(a)), at::put(fs, "/Desktop/Pictures/notes.txt", "x");
    CHECK(m.assistant()->import_file("/Desktop/Scripted.gguf") && m.attached() == StringView("This model only reads text."));
    CHECK(!m.attach_button().enabled() && !m.remove_button().visible() && !bar.find_item("File", "Attach Picture or Recording...")->enabled() && !bar.find_item("File", "Remove Attachment")->enabled());
    const Point into = center(m.chat());
    CHECK(!w.drop_at(into.x, into.y, "/Desktop/Pictures/cat.png") && m.attachments().count() == 0);
    layout_checked(w);
    // One that sees.
    at::put(fs, "/Desktop/Documents/seeing/Seeing.gguf", ai_test::scripted_model()), at::put(fs, "/Desktop/Documents/seeing/mmproj-Seeing.gguf", at::eyes(a));
    CHECK(m.assistant()->import_file("/Desktop/Documents/seeing/Seeing.gguf") && m.assistant()->choose_model("local/Seeing"));
    layout_checked(w);
    CHECK(m.attach_button().enabled() && m.attached().empty() && !m.remove_button().visible() && !m.send_button().enabled());
    // From the keyboard: Ctrl+O, the name, Enter. What is attached is named, and can be sent without a word.
    w.set_focus(&m.input());
    press(w, key::kA + 14, modifier::kLeftControl);
    CHECK(d.file_dialog().showing());
    layout_checked(w);
    CHECK(d.file_dialog().name_box().set_text("/Desktop/Pictures/cat.png"));
    d.file_dialog().ok_button().click();
    CHECK(!d.file_dialog().showing() && m.attachments().count() == 1 && m.attached().contains("cat.png") && m.remove_button().visible() && m.remove_button().enabled() && m.send_button().enabled());
    layout_checked(w);
    battery_test::shot(screen, w, "assistant-attached");
    CHECK(menus_have_access_keys(m, bar));
    // Dropped: the picture is taken, the text file is not.
    CHECK(!w.drop_at(into.x, into.y, "/Desktop/Pictures/notes.txt") && w.drop_at(into.x, into.y, "/Desktop/Pictures/notes.txt\n/Desktop/Pictures/dog.png") && m.attachments().count() == 2 && m.attached().contains("dog.png"));
    layout_checked(w);
    click_center(w, m.remove_button());
    CHECK(m.attachments().count() == 1 && !m.attached().contains("dog.png"));
    // Pasted: a picture becomes an attachment, words go into the text as ever.
    const uint32_t pixels[6] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFF000000, 0xFFFFFFFF, 0xFF808080};
    CHECK(clipboard.set_image(pixels, 3, 2));
    w.set_focus(&m.input());
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(m.attachments().count() == 2 && m.input().text().empty());
    filesystem::DirectoryEntry pasted;
    const std::string where = m.attachments().count() == 2 ? m.attachments()[1].c_str() : "";
    CHECK(fs.stat(StringView(where.data(), where.size()), &pasted) == filesystem::Status::Ok);
    CHECK(choose(w, bar, "File", "Remove Attachment") && m.attachments().count() == 1 && fs.stat(StringView(where.data(), where.size()), &pasted) == filesystem::Status::NotFound);
    CHECK(clipboard.set_text("Who is this?"));
    press(w, key::kA + 21, modifier::kLeftControl);
    CHECK(m.input().text().equals("Who is this?") && m.attachments().count() == 1);
    press(w, key::kEnter);
    CHECK(at::last_message(*m.assistant()) == "Hello there, how are **you**?" && m.attachments().count() == 0 && m.attached().empty() && !m.remove_button().visible());
    w.set_focus(&m.chat());
    press(w, key::kA, modifier::kLeftControl);
    press(w, key::kA + 2, modifier::kLeftControl);
    CHECK(clipboard.get_text(&copied) && copied.view().contains("cat.png") && copied.view().contains("Who is this?"));
    layout_checked(w);
    battery_test::shot(screen, w, "assistant-picture");
    // With a picture attached and then another model chosen that does not see: nothing is sent, and it is said why.
    CHECK(m.attach_file("/Desktop/Pictures/dog.png") && m.assistant()->choose_model("local/Scripted"));
    CHECK(!m.send_button().enabled() && m.attached().contains("dog.png") && m.status().contains("cannot look at pictures") && m.remove_button().enabled());
    layout_checked(w);
    battery_test::shot(screen, w, "assistant-no-eyes");
    click_center(w, m.remove_button());
    CHECK(m.attached() == StringView("This model only reads text.") && m.attachments().count() == 0 && m.status().starts_with("Ready."));
  }
  CHECK(a.live == 0);
}
