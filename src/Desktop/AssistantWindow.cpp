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

#include "Desktop/AssistantWindow.hpp"
#include "Ai/ModelCatalog.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Kernel/Thread.hpp"
#include "Media/ImageCodecs.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using ai::Activity;
using ai::ChatMessage;

namespace {

constexpr int32_t kGap = 6, kRow = Painter::kControlHeight, kLabel = 20, kMenuBar = 22, kChatsWidth = 200, kInputLines = 3;
constexpr uint32_t kRefreshPauseUs = 30000;      // between two looks at the assistant while it is busy: an answer grows by hundreds of words a second

constexpr uint32_t kContexts[] = {2048, 4096, 8192, 16384, 32768, 65536, 131072};
constexpr const char* kContextTexts[] = {"Short (about 3 pages)", "Medium (about 6 pages)", "Long (about 12 pages)", "Very long (about 25 pages)", "Longest (about 50 pages)", "Book (about 100 pages)", "Thick book (about 200 pages)"};
constexpr uint32_t kMemories[] = {0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64};      // GB

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) { return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)}; }

int32_t width_of(const Button& b) { return Button::standard_size_for(b.text()).width; }

bool mentions(StringView text, StringView word) {
  if (word.empty()) return true;
  if (word.size() > text.size()) return false;
  const auto low = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  for (uint64_t i = 0; i + word.size() <= text.size(); ++i) {
    uint64_t j = 0;
    while (j < word.size() && low(text[i + j]) == low(word[j])) ++j;
    if (j == word.size()) return true;
  }
  return false;
}

bool same_settings(const ai::AssistantSettings& a, const ai::AssistantSettings& b) {
  return a.model == b.model.view() && a.instructions == b.instructions.view() && a.context == b.context && a.device_memory == b.device_memory && a.only_processor == b.only_processor && a.think == b.think &&
         a.tools.files == b.tools.files && a.tools.applications == b.tools.applications && a.tools.web == b.tools.web && a.tools.comfyui == b.tools.comfyui;
}

}  // namespace

AssistantWindow::AssistantWindow(allocators::IAllocator& allocator)
    : Frame(allocator), allocator_(allocator), menu_(allocator), tabs_(allocator), conversation_page_(allocator, *this, &AssistantWindow::arrange_conversation),
      models_page_(allocator, *this, &AssistantWindow::arrange_models), comfy_page_(allocator, *this, &AssistantWindow::arrange_comfy), settings_page_(allocator, *this, &AssistantWindow::arrange_settings), status_(allocator), chats_label_(allocator), model_label_(allocator),
      input_label_(allocator), attached_(allocator), chat_list_(allocator), chat_menu_(allocator), new_(allocator), delete_chat_(allocator), model_(allocator), chat_(allocator), question_text_(allocator), allow_(allocator), refuse_(allocator),
      input_(allocator, *this), attach_(allocator), remove_(allocator), send_(allocator), stop_(allocator), search_label_(allocator), details_(allocator), download_status_(allocator), search_(allocator), model_list_(allocator), model_menu_(allocator),
      use_(allocator), download_(allocator), import_(allocator), delete_(allocator), cancel_(allocator), progress_(allocator), comfy_search_label_(allocator), comfy_status_(allocator), comfy_search_(allocator), comfy_list_(allocator), comfy_menu_(allocator),
      comfy_details_(allocator), comfy_result_(allocator), comfy_run_(allocator), comfy_edit_(allocator), comfy_download_(allocator), comfy_stop_(allocator), comfy_refresh_(allocator), comfy_progress_(allocator), instructions_label_(allocator), context_label_(allocator), memory_label_(allocator),
      device_(allocator), tools_label_(allocator), instructions_(allocator), apply_(allocator), context_(allocator), memory_(allocator), think_(allocator), processor_(allocator), tool_files_(allocator),
      tool_applications_(allocator), tool_web_(allocator), tool_comfyui_(allocator), privacy_(allocator), ask_(allocator), tool_question_(allocator), comfy_editor_(allocator), asked_name_(allocator), comfy_edit_name_(allocator), shown_(allocator), chat_numbers_(allocator), rows_(allocator), attachments_(allocator), model_names_(allocator),
      here_(allocator), stopped_(allocator), comfy_rows_(allocator), comfy_shown_(allocator), worker_(allocator) {
  set_title("Assistant");
  set_bounds({90, 40, 820, 580});
  set_padding(Insets::all(6));
  set_minimize_enabled(true);

  if (Menu* file = menu_.add_menu("File")) {
    new_item_ = file->add_item("New Conversation", {&AssistantWindow::on_new, this}, "Ctrl+N");
    delete_chat_item_ = file->add_item("Delete Conversation...", {&AssistantWindow::on_delete_chat, this});
    file->add_separator();
    attach_item_ = file->add_item("Attach Picture or Recording...", {&AssistantWindow::on_attach, this}, "Ctrl+O");
    remove_item_ = file->add_item("Remove Attachment", {&AssistantWindow::on_remove, this});
    file->add_separator();
    file->add_item("Exit", {&AssistantWindow::on_exit, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    copy_item_ = edit->add_item("Copy", {&AssistantWindow::on_copy, this}, "Ctrl+C");
    edit->add_item("Paste", {&AssistantWindow::on_paste, this}, "Ctrl+V");
    edit->add_item("Select All", {&AssistantWindow::on_select_all, this}, "Ctrl+A");
  }
  if (Menu* view = menu_.add_menu("View")) details_item_ = view->add_item("Thoughts and Tool Results", {&AssistantWindow::on_details, this});
  if (Menu* answer = menu_.add_menu("Answer")) {
    stop_item_ = answer->add_item("Stop", {&AssistantWindow::on_stop, this}, "Esc");
    retry_item_ = answer->add_item("Try Again", {&AssistantWindow::on_retry, this});
  }
  if (Menu* model = menu_.add_menu("Model")) {
    use_item_ = model->add_item("Use", {&AssistantWindow::on_use, this});
    download_item_ = model->add_item("Download", {&AssistantWindow::on_download, this});
    cancel_item_ = model->add_item("Stop Download", {&AssistantWindow::on_cancel, this});
    delete_model_item_ = model->add_item("Delete...", {&AssistantWindow::on_delete_model, this}, "Del");
    model->add_separator();
    import_item_ = model->add_item("Import File...", {&AssistantWindow::on_import, this});
    unload_item_ = model->add_item("Free Memory", {&AssistantWindow::on_unload, this});
  }
  if (Menu* comfy = menu_.add_menu("ComfyUI")) {
    comfy_run_item_ = comfy->add_item("Run Workflow", {&AssistantWindow::on_comfy_run, this}, "Ctrl+R");
    comfy_edit_item_ = comfy->add_item("Edit Workflow...", {&AssistantWindow::on_comfy_edit, this}, "Ctrl+E");
    comfy_download_item_ = comfy->add_item("Download Template", {&AssistantWindow::on_comfy_download, this});
    comfy_stop_item_ = comfy->add_item("Stop", {&AssistantWindow::on_comfy_stop, this});
    comfy->add_separator();
    comfy_refresh_item_ = comfy->add_item("Refresh Workflows", {&AssistantWindow::on_comfy_refresh, this}, "F5");
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Assistant", {&AssistantWindow::on_about, this});

  // Conversation
  chats_label_.set_text("Conversations:");
  (void)chat_list_.add_column("Conversation", kChatsWidth - 24);
  chat_list_.set_view_mode(ViewMode::Details);
  chat_list_.on_selection_changed({&AssistantWindow::on_pick_chat, this});
  chat_delete_item_ = chat_menu_.add_item("Delete...", {&AssistantWindow::on_delete_chat, this});
  chat_list_.set_context_menu(&chat_menu_);
  new_.set_text("New");
  new_.on_click({&AssistantWindow::on_new, this});
  delete_chat_.set_text("Delete...");
  delete_chat_.on_click({&AssistantWindow::on_delete_chat, this});
  model_label_.set_text("Model:");
  model_.on_selection_changed({&AssistantWindow::on_pick_model, this});
  allow_.set_text("Allow");
  allow_.on_click({&AssistantWindow::on_allow, this});
  refuse_.set_text("Don't Allow");
  refuse_.on_click({&AssistantWindow::on_refuse, this});
  question_text_.set_lines(3);
  input_label_.set_text("Say something:");
  input_.set_max_length(static_cast<uint32_t>(ai::Assistant::kMaxMessage));
  input_.on_changed({&AssistantWindow::on_input, this});
  attach_.set_text("Attach...");
  attach_.on_click({&AssistantWindow::on_attach, this});
  remove_.set_text("Remove");
  remove_.on_click({&AssistantWindow::on_remove, this});
  remove_.set_visible(false);
  send_.set_text("Send");
  send_.on_click({&AssistantWindow::on_send, this});
  stop_.set_text("Stop");
  stop_.on_click({&AssistantWindow::on_stop, this});
  Control* const conversation[] = {&chats_label_, &chat_list_, &new_, &delete_chat_, &model_label_, &model_, &chat_, &question_text_, &refuse_, &allow_, &input_label_, &attached_, &remove_, &attach_, &input_, &send_, &stop_};
  for (Control* c : conversation) conversation_page_.add(c);      // (in reading order, which is the order Tab takes)

  // Models
  search_label_.set_text("Search, or type a name:");
  search_.set_max_length(400);
  search_.on_changed({&AssistantWindow::on_search, this});
  (void)model_list_.add_column("Model", 210);
  (void)model_list_.add_column("Size", 70, Align::Right);
  (void)model_list_.add_column("Description", 340);
  (void)model_list_.add_column("Status", 110);
  model_list_.set_view_mode(ViewMode::Details);
  model_list_.on_selection_changed({&AssistantWindow::on_row, this});
  model_list_.on_item_activated({&AssistantWindow::on_row_activated, this});
  list_use_item_ = model_menu_.add_item("Use", {&AssistantWindow::on_use, this});
  list_download_item_ = model_menu_.add_item("Download", {&AssistantWindow::on_download, this});
  list_delete_item_ = model_menu_.add_item("Delete...", {&AssistantWindow::on_delete_model, this});
  model_list_.set_context_menu(&model_menu_);
  use_.set_text("Use");
  use_.on_click({&AssistantWindow::on_use, this});
  download_.set_text("Download");
  download_.on_click({&AssistantWindow::on_download, this});
  import_.set_text("Import File...");
  import_.on_click({&AssistantWindow::on_import, this});
  delete_.set_text("Delete...");
  delete_.on_click({&AssistantWindow::on_delete_model, this});
  cancel_.set_text("Stop Download");
  cancel_.on_click({&AssistantWindow::on_cancel, this});
  progress_.set_maximum(1000);
  details_.set_lines(3);
  Control* const models[] = {&search_label_, &search_, &model_list_, &details_, &use_, &download_, &delete_, &import_, &cancel_, &progress_, &download_status_};
  for (Control* c : models) models_page_.add(c);

  // ComfyUI
  comfy_search_label_.set_text("Search workflows:");
  comfy_search_.set_max_length(200);
  comfy_search_.on_changed({&AssistantWindow::on_comfy_search, this});
  (void)comfy_list_.add_column("Workflow", 240);
  (void)comfy_list_.add_column("Source", 100);
  (void)comfy_list_.add_column("Details", 420);
  comfy_list_.set_view_mode(ViewMode::Details);
  comfy_list_.on_selection_changed({&AssistantWindow::on_comfy_row, this});
  comfy_list_.on_item_activated({&AssistantWindow::on_comfy_row_activated, this});
  comfy_menu_run_item_ = comfy_menu_.add_item("Run", {&AssistantWindow::on_comfy_run, this});
  comfy_menu_edit_item_ = comfy_menu_.add_item("Edit...", {&AssistantWindow::on_comfy_edit, this});
  comfy_menu_download_item_ = comfy_menu_.add_item("Download", {&AssistantWindow::on_comfy_download, this});
  comfy_menu_stop_item_ = comfy_menu_.add_item("Stop", {&AssistantWindow::on_comfy_stop, this});
  comfy_menu_.add_separator();
  comfy_menu_refresh_item_ = comfy_menu_.add_item("Refresh Workflows", {&AssistantWindow::on_comfy_refresh, this}, "F5");
  comfy_list_.set_context_menu(&comfy_menu_);
  comfy_run_.set_text("Run");
  comfy_run_.on_click({&AssistantWindow::on_comfy_run, this});
  comfy_edit_.set_text("Edit...");
  comfy_edit_.on_click({&AssistantWindow::on_comfy_edit, this});
  comfy_download_.set_text("Download");
  comfy_download_.on_click({&AssistantWindow::on_comfy_download, this});
  comfy_stop_.set_text("Stop");
  comfy_stop_.on_click({&AssistantWindow::on_comfy_stop, this});
  comfy_refresh_.set_text("Refresh");
  comfy_refresh_.on_click({&AssistantWindow::on_comfy_refresh, this});
  comfy_progress_.set_maximum(1000);
  comfy_details_.set_lines(3);
  comfy_result_.set_max_length(65536);
  comfy_result_.set_read_only(true);
  Control* const comfy[] = {&comfy_search_label_, &comfy_search_, &comfy_list_, &comfy_details_, &comfy_result_, &comfy_refresh_, &comfy_run_, &comfy_edit_, &comfy_download_, &comfy_stop_, &comfy_progress_, &comfy_status_};
  for (Control* c : comfy) comfy_page_.add(c);      // (in reading order, which is the order Tab takes)

  // Settings
  instructions_label_.set_text("Instructions for every conversation (who you are, how to answer):");
  instructions_.set_max_length(16384);
  instructions_.on_changed({&AssistantWindow::on_instructions, this});
  apply_.set_text("Apply");
  apply_.on_click({&AssistantWindow::on_apply, this});
  context_label_.set_text("Conversation length:");
  for (const char* t : kContextTexts) (void)context_.add_item(t);
  context_.on_selection_changed({&AssistantWindow::on_setting, this});
  memory_label_.set_text("Memory a model may take:");
  for (const uint32_t gb : kMemories) {
    String t(allocator_);
    if (gb == 0) (void)t.assign("Automatic");
    else (void)(t.append_uint(gb) && t.append(" GB"));
    (void)memory_.add_item(t);
  }
  memory_.on_selection_changed({&AssistantWindow::on_setting, this});
  think_.set_text("Think before answering, with models that can (slower, better answers)");
  processor_.set_text("Use only the CPU, no graphics or neural processor (slow)");
  tools_label_.set_text("The assistant may, when it is useful for an answer:");
  tool_files_.set_text("Look at your files in /Desktop, and write files after asking you");
  tool_applications_.set_text("Open applications, and use their windows after asking you");
  tool_web_.set_text("Read web pages, after asking you each time");
  tool_comfyui_.set_text("Open and run ComfyUI workflows, and download their models, after asking you");
  for (CheckBox* c : {&think_, &processor_, &tool_files_, &tool_applications_, &tool_web_, &tool_comfyui_}) c->on_changed({&AssistantWindow::on_setting, this});
  privacy_.set_text("Everything you say stays on this computer: the model runs here. The network is only used to download models, and to read web pages or to use ComfyUI if you allow that.");
  privacy_.set_lines(2);
  Control* const settings[] = {&instructions_label_, &instructions_, &apply_, &context_label_, &context_, &memory_label_, &memory_, &device_, &think_, &processor_, &tools_label_, &tool_files_, &tool_applications_, &tool_web_, &tool_comfyui_, &privacy_};
  for (Control* c : settings) settings_page_.add(c);

  (void)tabs_.add_page("Conversation", &conversation_page_);
  (void)tabs_.add_page("Models", &models_page_);
  (void)tabs_.add_page("ComfyUI", &comfy_page_);
  (void)tabs_.add_page("Settings", &settings_page_);
  tabs_.on_selection_changed({&AssistantWindow::on_page_changed, this});
  add(&menu_);
  add(&tabs_);
  add(&status_);
  ask_.on_result({&AssistantWindow::on_answer, this});
  tool_question_.on_answer({&AssistantWindow::on_tool_answer, this});
  question_text_.set_visible(false), allow_.set_visible(false), refuse_.set_visible(false);
  show_conversation();
  show_status();
  update_controls();
}

AssistantWindow::~AssistantWindow() { shut_down(); }

void AssistantWindow::shut_down() {
  worker_.stop();      // (no refresh any more, and none can be queued)
  comfy_.reset();
  assistant_.reset();
}

void AssistantWindow::set_host(const ai::AssistantHost& host) {
  if (assistant_ || !host.files) return;
  ai::AssistantHost mine = host;
  mine.changed = &AssistantWindow::on_service_changed;
  mine.changed_context = this;
  UniquePointer<ai::Assistant> made = UniquePointer<ai::Assistant>::make(allocator_, allocator_, mine);
  if (!made) [[unlikely]] return;
  made->start();
  {
    UiGuard lock(this);
    assistant_ = util::move(made);
  }
  ai::ComfyUIHost comfy;
  comfy.files = host.tools.files ? host.tools.files : host.files;
  files_ = comfy.files;
  comfy.network = host.tools.network;
  comfy.server = host.tools.comfyui_server;
  comfy.folder = host.tools.comfyui_folder;
  comfy.changed = &AssistantWindow::on_service_changed;
  comfy.context = this;
  UniquePointer<ai::ComfyUIService> service = UniquePointer<ai::ComfyUIService>::make(allocator_, allocator_, comfy);
  if (service) {
    service->start();
    UiGuard lock(this);
    comfy_ = util::move(service);
  }
  refresh();
}

// --- Showing ----------------------------------------------------------------

void AssistantWindow::on_service_changed(void* self) {
  AssistantWindow& w = *static_cast<AssistantWindow*>(self);
  w.worker_.post({&AssistantWindow::run_refresh, &w}, w, true);
}

void AssistantWindow::run_refresh(void* self, Control&) {
  static_cast<AssistantWindow*>(self)->refresh();
  if (kernel::running()) kernel::sleep_us(kRefreshPauseUs);      // (what changes meanwhile is shown all at once)
}

void AssistantWindow::refresh() {
  if (assistant_) {
    ai::AssistantStatus now(allocator_);
    if (assistant_->status(&now)) {
      UiGuard lock(this);
      const bool first = first_;
      first_ = false;
      const bool messages = first || now.message_serial != shown_.message_serial || now.activity != shown_.activity || now.error != shown_.error.view(), chats = first || now.chats_serial != shown_.chats_serial || now.chat != shown_.chat;
      const bool models = first || now.models_serial != shown_.models_serial, settings = first || now.settings_serial != shown_.settings_serial || models;
      const bool loaded = now.model != shown_.model.view() || now.download != shown_.download.view();
      shown_.activity = now.activity, shown_.permille = now.permille, shown_.tokens_per_second = now.tokens_per_second, shown_.used = now.used, shown_.context = now.context, shown_.forgotten = now.forgotten;
      shown_.model_has_tools = now.model_has_tools, shown_.model_can_think = now.model_can_think, shown_.model_takes_pictures = now.model_takes_pictures, shown_.model_takes_sounds = now.model_takes_sounds, shown_.weights = now.weights, shown_.chat = now.chat, shown_.messages = now.messages;
      shown_.downloads_waiting = now.downloads_waiting, shown_.copying = now.copying, shown_.phase = now.phase, shown_.done = now.done, shown_.total = now.total, shown_.speed = now.speed;
      shown_.download_failed = now.download_failed, shown_.busy = now.busy;
      shown_.question_serial = now.question_serial, shown_.message_serial = now.message_serial, shown_.chats_serial = now.chats_serial, shown_.models_serial = now.models_serial, shown_.settings_serial = now.settings_serial;
      shown_.model = util::move(now.model), shown_.device = util::move(now.device), shown_.error = util::move(now.error), shown_.question = util::move(now.question), shown_.download = util::move(now.download);
      shown_.download_result = util::move(now.download_result);
      if (models) read_models();
      if (settings) show_settings();
      if (models || loaded) show_models();
      if (chats) show_chats();
      if (messages || models) show_conversation();
      show_status();
      update_controls();
    }
  }
  if (comfy_) {
    ai::ComfyUIServiceStatus now(allocator_);
    if (comfy_->status(&now)) {
      UiGuard lock(this);
      const bool rows = now.workflows_serial != comfy_workflows_serial_ || now.templates_serial != comfy_templates_serial_;
      const bool state = now.status_serial != comfy_status_serial_;
      comfy_workflows_serial_ = now.workflows_serial, comfy_templates_serial_ = now.templates_serial, comfy_status_serial_ = now.status_serial;
      if (rows) show_comfy();
      comfy_shown_.job = now.job, comfy_shown_.failed = now.failed, comfy_shown_.templates_loaded = now.templates_loaded, comfy_shown_.stopping = now.stopping, comfy_shown_.permille = now.permille;
      (void)(comfy_shown_.name.assign(now.name) && comfy_shown_.stage.assign(now.stage) && comfy_shown_.result.assign(now.result));
      if (state && comfy_result_.text() != comfy_shown_.result.view()) (void)comfy_result_.set_text(comfy_shown_.result);
      update_controls();
    }
  }
}

void AssistantWindow::show_conversation() {
  chat_.begin();
  bool any = false;
  if (assistant_)
    assistant_->with_messages([&](ai::ConversationView all) {
      uint64_t calls_at = 0;      // the last answer, whose calls the tool messages behind it answer in order
      for (uint64_t i = 0; i < all.size(); ++i) {
        const ChatMessage& m = *all[i];
        any = true;
        const bool last = i + 1 == all.size();
        switch (m.role) {
          case ChatMessage::Role::User:
            chat_.add_heading("You");
            for (const ai::Attachment& a : m.attachments.view()) {
              String line(allocator_);
              const bool sound = a.kind == ai::Attachment::Kind::Sound;
              (void)format_message(&line, a.failed ? (sound ? "Recording: %1 (it could not be read)" : "Picture: %1 (it could not be read)") : (sound ? "Recording: %1" : "Picture: %1"), a.name);
              chat_.add_note(line);
            }
            chat_.add_text(m.text, false);
            break;
          case ChatMessage::Role::Assistant: {
            calls_at = i;
            // (an answer after a tool belongs to what was said before it)
            if (i == 0 || all[i - 1]->role != ChatMessage::Role::Tool) chat_.add_heading("Assistant");
            if (!m.thinking.empty()) {
              if (details_shown_) chat_.add_note(m.thinking);
              else if (last && shown_.activity == Activity::Answering && m.text.empty()) chat_.add_note("Thinking...");
            }
            chat_.add_text(m.text, true);
            if (m.failed) chat_.add_note("(The answer ends here: it was stopped.)");
            break;
          }
          case ChatMessage::Role::Tool: {
            String line(allocator_), what(allocator_);
            const uint64_t n = i - calls_at - 1;
            const List<ai::ToolCall>& calls = all[calls_at]->calls;
            if (n < calls.count()) (void)ai::ToolBox::describe(calls[n].name, calls[n].arguments, &what);
            if (m.failed) (void)format_message(&line, "> %1: %2", what, m.text);
            else (void)format_message(&line, "> %1", what);
            chat_.add_note(line);
            if (details_shown_ && !m.failed) chat_.add_note(m.text);
            break;
          }
        }
      }
    });
  if (!any) {
    if (!assistant_) chat_.add_note("The assistant is not available.");
    else if (here_.count() == 0) {
      chat_.add_heading("Welcome");
      chat_.add_text("The assistant answers with a language model that runs on this computer. There is none here yet: choose one on the Models page and press Download. Smaller ones are faster, larger ones know more.", false);
    } else {
      chat_.add_note("Say something below to begin.");
    }
  }
  if (!shown_.error.empty()) {
    chat_.add_heading("Something went wrong");
    chat_.add_text(shown_.error, false);
  }
  chat_.end();
}

void AssistantWindow::show_chats() {
  chat_list_.clear_items();
  chat_numbers_.clear();
  int32_t current = -1;
  assistant_->with_chats([&](const List<ai::ChatSummary>& chats) {
    for (const ai::ChatSummary& c : chats.view()) {
      const StringView title = c.title.empty() ? StringView("(no title)") : c.title.view();
      if (chat_list_.add_item(&title, 1, ItemIcon::File) < 0 || !chat_numbers_.push_back(c.number)) break;
      if (c.number == shown_.chat) current = static_cast<int32_t>(chat_numbers_.count()) - 1;
    }
  });
  chat_list_.select_item(current);
}

void AssistantWindow::read_models() {
  here_.clear();
  stopped_.clear();
  (void)assistant_->models(&here_, &stopped_);
}

void AssistantWindow::show_models() {
  String chosen(allocator_);
  if (const ModelRow* row = selected_row()) (void)chosen.assign(row->name);
  model_list_.clear_items();
  rows_.clear();
  int32_t select = -1;
  const auto put = [&](ModelRow::Kind kind, StringView name, uint64_t bytes, StringView about, StringView status) {
    UniquePointer<ModelRow> row = UniquePointer<ModelRow>::make(allocator_, allocator_);
    String size(allocator_);
    if (bytes) (void)format_size(bytes, &size);
    if (!row || !row->name.assign(name)) return;
    row->kind = kind;
    const StringView cells[] = {name, size, about, status};
    if (model_list_.add_item(cells, 4, ItemIcon::File) < 0 || !rows_.push_back(util::move(row))) return;
    if (chosen == name) select = static_cast<int32_t>(rows_.count()) - 1;
  };
  List<const ai::CatalogModel*> found(allocator_);
  const StringView wanted = search_.text().trimmed();
  if (!ai::search_models(wanted, &found)) return;
  // First what is here, then what is on its way, then what there is to get.
  for (const ai::ModelRecord& m : here_.view()) {
    if (!wanted.empty() && !m.name.view().contains(wanted)) continue;
    String about(allocator_);
    const ai::CatalogModel* known = nullptr;
    for (const ai::CatalogModel& c : ai::model_catalog()) known = m.name == c.name ? &c : known;
    if (known) (void)about.assign(known->description);
    else (void)format_message(&about, "%1 %2 %3", m.family, m.parameters, m.quantization);
    put(ModelRow::Kind::Here, m.name, m.bytes + m.media_bytes, about, shown_.model == m.name.view() ? "In use" : "Ready");
  }
  for (const ai::ModelStore::Unfinished& u : stopped_.view()) {
    if (!wanted.empty() && !u.name.view().contains(wanted)) continue;
    put(ModelRow::Kind::Stopped, u.name, u.total, "A download that is not finished", shown_.download == u.name.view() ? "Downloading" : "Stopped");
  }
  for (const ai::CatalogModel* c : found.view()) {
    bool there = false;
    for (const ai::ModelRecord& m : here_.view()) there |= m.name == c->name;
    for (const ai::ModelStore::Unfinished& u : stopped_.view()) there |= u.name == c->name;
    if (!there) put(ModelRow::Kind::Offered, c->name, c->bytes, c->description, shown_.download == c->name ? "Downloading" : "");
  }
  model_list_.select_item(select);
}

AssistantWindow::ComfyRow* AssistantWindow::selected_comfy_row() {
  const int32_t i = comfy_list_.selected_item();
  return i >= 0 && static_cast<uint64_t>(i) < comfy_rows_.count() ? comfy_rows_[static_cast<uint64_t>(i)].get() : nullptr;
}

void AssistantWindow::show_comfy() {
  String chosen(allocator_);
  bool chosen_local = false;
  if (const ComfyRow* row = selected_comfy_row()) {
    chosen_local = row->kind == ComfyRow::Kind::Local;
    (void)chosen.assign(row->name);
  }
  comfy_list_.clear_items();
  comfy_rows_.clear();
  if (!comfy_) return;
  int32_t select = -1;
  const auto put = [&](ComfyRow::Kind kind, StringView name, StringView path, StringView details, StringView brief, bool usable) {
    UniquePointer<ComfyRow> row = UniquePointer<ComfyRow>::make(allocator_, allocator_);
    if (!row || !row->name.assign(name) || !row->path.assign(path) || !row->details.assign(details)) return;
    row->kind = kind, row->usable = usable;
    const StringView cells[] = {name, kind == ComfyRow::Kind::Local ? StringView("Yours") : StringView("Repository"), brief};
    if (comfy_list_.add_item(cells, 3, ItemIcon::File) < 0 || !comfy_rows_.push_back(util::move(row))) return;
    if (!chosen.empty() && chosen == name && chosen_local == (kind == ComfyRow::Kind::Local)) select = static_cast<int32_t>(comfy_rows_.count()) - 1;
  };
  const StringView query = comfy_search_.text().trimmed();
  comfy_->with_workflows([&](ArrayView<const ai::ComfyUILocalWorkflow> list) {
    for (const ai::ComfyUILocalWorkflow& w : list) {
      if (!query.empty() && !mentions(w.name.view(), query) && !mentions(w.brief.view(), query) && !mentions(w.problem.view(), query)) continue;
      put(ComfyRow::Kind::Local, w.name.view(), w.path.view(), w.valid() ? w.details.view() : w.problem.view(), w.valid() ? w.brief.view() : w.problem.view(), w.valid());
    }
  });
  List<const ai::ComfyTemplate*> found(allocator_);
  if (comfy_->search_templates(query, 2000, &found)) {
    for (const ai::ComfyTemplate* t : found.view()) {
      String details(allocator_), brief(allocator_);
      (void)details.assign(t->title.empty() ? t->name.view() : t->title.view());
      if (!t->category.empty()) (void)(details.append("\nCategory: ") && details.append(t->category.view()));
      if (!t->description.empty()) (void)(details.append("\n") && details.append(t->description.view()));
      if (!t->models.empty()) (void)(details.append("\nModels: ") && details.append(t->models.view()));
      (void)brief.assign(!t->title.empty() ? t->title.view() : !t->description.empty() ? t->description.view() : t->category.view());
      put(ComfyRow::Kind::Template, t->name.view(), StringView(), details.view(), brief.view(), false);
    }
  }
  comfy_list_.select_item(select);
}

void AssistantWindow::maybe_load_comfy_templates() {
  bool ask = false;
  {
    UiGuard lock(this);
    ask = comfy_ && !comfy_templates_asked_ && comfy_->has_network() && comfy_shown_.job == ai::ComfyUIJob::None;
  }
  if (ask && comfy_ && comfy_->load_templates()) {
    UiGuard lock(this);
    comfy_templates_asked_ = true;
  }
}

bool AssistantWindow::run_selected_workflow() {
  String path(allocator_);
  {
    UiGuard lock(this);
    const ComfyRow* row = selected_comfy_row();
    if (!comfy_ || !comfy_run_.enabled() || !row || row->kind != ComfyRow::Kind::Local || !row->usable || !path.assign(row->path)) return false;
  }
  return comfy_ && comfy_->run_workflow(path.view());
}

bool AssistantWindow::edit_selected_workflow() {
  String path(allocator_), name(allocator_);
  {
    UiGuard lock(this);
    const ComfyRow* row = selected_comfy_row();
    if (!comfy_ || !comfy_edit_.enabled() || !row || row->kind != ComfyRow::Kind::Local || !row->usable || !files_ || !manager() || comfy_editor_.showing()) return false;
    if (!path.assign(row->path) || !name.assign(row->name)) return false;
    comfy_edit_name_ = util::move(name);
  }
  if (comfy_editor_.show(*manager(), *files_, path.view(), {&AssistantWindow::on_comfy_editor_closed, this})) return true;
  UiGuard lock(this);
  const StringView problem = comfy_editor_.problem();
  if (!problem.empty()) (void)comfy_result_.set_text(problem);
  update_controls();
  return false;
}

bool AssistantWindow::start_download_template(StringView name) {
  String copy(allocator_);
  if (!comfy_ || !copy.assign(name)) return false;
  return comfy_->download_template(copy.view());
}

bool AssistantWindow::ask_replace_workflow() {
  UiGuard lock(this);
  const ComfyRow* row = selected_comfy_row();
  if (!comfy_ || !comfy_download_.enabled() || !row || row->kind != ComfyRow::Kind::Template || ask_.showing() || !manager() || !asked_name_.assign(row->name)) return false;
  asked_ = Question::ReplaceWorkflow;
  String line(allocator_);
  (void)format_message(&line, "Replace the workflow \"%1\"?", asked_name_);
  ask_.set_texts(title(), line, "A workflow with this name is already in /Desktop/Documents/ComfyUI.", "Replace", "Cancel");
  return show_question();
}

bool AssistantWindow::download_selected_workflow() {
  String name(allocator_);
  bool exists = false;
  {
    UiGuard lock(this);
    const ComfyRow* row = selected_comfy_row();
    if (!comfy_ || !comfy_download_.enabled() || !row || row->kind != ComfyRow::Kind::Template || !name.assign(row->name)) return false;
    comfy_->with_workflows([&](ArrayView<const ai::ComfyUILocalWorkflow> list) {
      for (const ai::ComfyUILocalWorkflow& w : list)
        if (w.name == name.view()) exists = true;
    });
  }
  return exists ? ask_replace_workflow() : start_download_template(name.view());
}

bool AssistantWindow::refresh_comfy() {
  ai::ComfyUIService* service = nullptr;
  {
    UiGuard lock(this);
    service = comfy_.get();
  }
  if (!service) return false;
  const bool read = service->refresh_workflows();
  if (service->has_network() && service->load_templates()) {
    UiGuard lock(this);
    comfy_templates_asked_ = true;
  }
  return read;
}

void AssistantWindow::stop_comfy() {
  ai::ComfyUIService* service = nullptr;
  {
    UiGuard lock(this);
    if (!comfy_stop_.enabled()) return;
    service = comfy_.get();
  }
  if (service) service->cancel();
}

AssistantWindow::Choices AssistantWindow::choices() const {
  Choices c;
  c.model = model_.selected_index(), c.context = context_.selected_index(), c.memory = memory_.selected_index();
  c.think = think_.checked(), c.processor = processor_.checked();
  c.files = tool_files_.checked(), c.applications = tool_applications_.checked(), c.web = tool_web_.checked(), c.comfyui = tool_comfyui_.checked();
  return c;
}

void AssistantWindow::show_settings() {
  ai::AssistantSettings s(allocator_);
  if (!assistant_->settings(&s)) [[unlikely]] return;
  filling_ = true;      // (before there are threads the controls report at once, in the midst of this)
  // The models to choose from.
  model_.clear_items();
  model_names_.clear();
  int32_t current = -1;
  for (const ai::ModelRecord& m : here_.view()) {
    String name(allocator_);
    if (!name.assign(m.name) || !model_names_.push_back(util::move(name)) || model_.add_item(m.name) < 0) break;
    if (m.name == s.model.view()) current = static_cast<int32_t>(model_names_.count()) - 1;
  }
  model_.set_selected_index(current);
  int32_t context = 0, memory = 0;
  for (uint32_t i = 0; i < sizeof(kContexts) / sizeof(kContexts[0]); ++i) context = kContexts[i] <= s.context ? static_cast<int32_t>(i) : context;
  for (uint32_t i = 0; i < sizeof(kMemories) / sizeof(kMemories[0]); ++i) memory = (uint64_t{kMemories[i]} << 30) <= s.device_memory ? static_cast<int32_t>(i) : memory;
  context_.set_selected_index(context);
  memory_.set_selected_index(memory);
  think_.set_checked(s.think);
  processor_.set_checked(s.only_processor);
  tool_files_.set_checked(s.tools.files);
  tool_applications_.set_checked(s.tools.applications);
  tool_web_.set_checked(s.tools.web);
  tool_comfyui_.set_checked(s.tools.comfyui);
  filled_ = choices();
  filling_ = false;
  if (instructions_.text() != s.instructions.view() && !instructions_.modified()) (void)instructions_.set_text(s.instructions);
}

void AssistantWindow::show_status() {
  const ai::AssistantStatus& s = shown_;
  String text(allocator_), a(allocator_), b(allocator_);
  switch (s.activity) {
    case Activity::Loading:
      (void)(a.append_uint(s.permille / 10) && format_message(&text, "Loading %1 (%2%)...", s.model, a));
      break;
    case Activity::Reading:
      if (s.permille) (void)(a.append_uint(s.permille / 10) && format_message(&text, "Reading the conversation (%1%)...", a));
      else (void)text.assign("Reading the conversation...");
      break;
    case Activity::Looking:
      if (s.permille) (void)(a.append_uint(s.permille / 10) && format_message(&text, "Looking at the picture (%1%)...", a));
      else (void)text.assign("Looking at the picture...");
      break;
    case Activity::Listening:
      if (s.permille) (void)(a.append_uint(s.permille / 10) && format_message(&text, "Listening to the recording (%1%)...", a));
      else (void)text.assign("Listening to the recording...");
      break;
    case Activity::Answering:
      (void)(a.append_uint(static_cast<uint64_t>(s.tokens_per_second + 0.5)) && format_message(&text, "Answering (%1 words or parts of words a second)...", a));
      break;
    case Activity::UsingTool: (void)text.assign("Using a tool..."); break;
    case Activity::Asking: (void)text.assign("Waiting for your answer."); break;
    case Activity::Idle:
      if (!assistant_) (void)text.assign("The assistant is not available.");
      else if (here_.count() && !not_taken().empty()) (void)text.assign(not_taken());
      else if (here_.count() == 0) (void)text.assign("No model on this computer yet.");
      else if (s.model.empty()) (void)text.assign("Ready. The model is loaded when you say something.");
      else if (s.context) {
        (void)(a.append_uint(uint64_t{s.used} * 100 / s.context) && format_message(&text, "Ready. %1 runs on: %2. The conversation fills %3% of its memory.", s.model, s.device, a));
        if (s.forgotten) (void)text.append(" It no longer remembers the beginning.");
      }
      break;
  }
  status_.set_text(text);

  // The models page's own line.
  text.clear(), a.clear(), b.clear();
  if (!s.download.empty()) {
    switch (s.phase) {
      case ai::ModelPhase::Checking: (void)format_message(&text, "%1: checking what is already here...", s.download); break;
      case ai::ModelPhase::Copying:
      case ai::ModelPhase::Downloading: {
        (void)(format_size(s.done, &a) && format_size(s.total, &b));
        (void)format_message(&text, s.phase == ai::ModelPhase::Copying ? "%1: %2 of %3 copied" : "%1: %2 of %3 downloaded", s.download, a, b);
        if (s.speed && s.total > s.done) {
          const uint64_t seconds = (s.total - s.done) / s.speed, minutes = seconds / 60;
          a.clear(), b.clear();
          String more(allocator_);
          (void)(format_size(s.speed, &a) && b.append_uint(minutes ? minutes : seconds));
          (void)(format_message(&more, minutes ? ", %1 a second, about %2 min left" : ", %1 a second, about %2 s left", a, b) && text.append(more));
        }
        break;
      }
      default: (void)format_message(&text, "%1: asking the server...", s.download); break;
    }
    if (s.downloads_waiting) {
      a.clear(), b.clear();
      (void)(a.append_uint(s.downloads_waiting) && format_message(&b, " (%1 more waiting)", a) && text.append(b));
    }
  } else {
    (void)text.assign(s.download_result);
  }
  download_status_.set_text(text);
  progress_.set_visible(!s.download.empty());
  progress_.set_value(s.total ? s.done * 1000 / s.total : 0);

  text.clear();
  if (s.device.empty()) (void)text.assign("Runs on: shown here once a model is loaded");
  else {
    a.clear(), b.clear();
    (void)(format_size(s.weights.device_bytes, &a) && format_size(s.weights.model_bytes, &b));
    (void)(s.weights.everything_fits() ? format_message(&text, "Runs on: %1. The whole model is in its memory.", s.device)
                                       : format_message(&text, "Runs on: %1. %2 of the model's %3 stay in its memory; the rest is brought when it is needed.", s.device, a, b));
  }
  device_.set_text(text);
}

AssistantWindow::ModelRow* AssistantWindow::selected_row() {
  const int32_t i = model_list_.selected_item();
  return i >= 0 && static_cast<uint64_t>(i) < rows_.count() ? rows_[static_cast<uint64_t>(i)].get() : nullptr;
}

void AssistantWindow::update_controls() {
  const bool there = assistant_ != nullptr, idle = there && !shown_.busy, asking = shown_.activity == Activity::Asking;
  const auto both = [](Button& b, MenuItem* item, bool on) {
    if (b.enabled() != on) b.set_enabled(on);
    if (item && item->enabled() != on) item->set_enabled(on);
  };
  const auto item = [](MenuItem* i, bool on) {
    if (i && i->enabled() != on) i->set_enabled(on);
  };
  const bool working = there && shown_.activity != Activity::Idle;
  show_attachments();
  const bool all_taken = not_taken().empty();
  if (blocked_ == all_taken) blocked_ = !all_taken, show_status();      // (which says why nothing can be sent)
  const bool can_attach = there && (takes(ai::Attachment::Kind::Picture) || takes(ai::Attachment::Kind::Sound)) && attachments_.count() < ai::Assistant::kMaxAttachments;
  both(attach_, attach_item_, can_attach && file_dialog_ != nullptr);
  both(remove_, remove_item_, attachments_.count() > 0);
  send_.set_enabled(idle && model_.selected_index() >= 0 && all_taken && (attachments_.count() > 0 || !input_.text().trimmed().empty()));
  both(stop_, stop_item_, working);
  item(retry_item_, idle && shown_.messages > 0 && model_.selected_index() >= 0);
  both(new_, new_item_, there && (shown_.messages > 0 || working));
  const bool chat = chat_list_.selected_item() >= 0;
  both(delete_chat_, delete_chat_item_, there && chat);
  item(chat_delete_item_, there && chat);
  model_.set_enabled(there && !working && model_names_.count() > 0);
  item(unload_item_, idle && !shown_.model.empty());
  if (question_text_.visible() != asking) {
    question_text_.set_visible(asking), allow_.set_visible(asking), refuse_.set_visible(asking);
    chat_.invalidate();
  }
  if (asking && question_text_.text() != shown_.question.view()) question_text_.set_text(shown_.question);
  // A dialog that is open keeps this window from being used, and another window the assistant works in may hide it: then it asks in a dialog of its own.
  if (!asking) tool_question_.withdraw();
  else if (question_shown_ != shown_.question_serial && manager() && (manager()->has_modal() || (applications_ && applications_->took_front())) && tool_question_.show(*manager(), shown_.question))
    question_shown_ = shown_.question_serial;

  const ModelRow* row = selected_row();
  ai::ModelName typed(allocator_);
  const bool by_name = rows_.count() == 0 && ai::parse_model_name(search_.text(), &typed);
  const bool on_its_way = row && shown_.download == row->name.view();
  const bool can_use = idle && row && row->kind == ModelRow::Kind::Here && shown_.model != row->name.view();
  const ai::CatalogModel* offered = nullptr;
  const ai::ModelRecord* here = nullptr;
  for (const ai::CatalogModel& c : ai::model_catalog()) offered = row && row->name == c.name ? &c : offered;
  for (const ai::ModelRecord& m : here_.view()) here = row && row->kind == ModelRow::Kind::Here && m.name == row->name.view() ? &m : here;
  // (a model that was fetched before its part for pictures could be used)
  const bool incomplete = here && offered && (offered->pictures || offered->sounds) && !here->media_bytes && here->media_problem.empty();
  const bool can_download = there && (row ? (row->kind != ModelRow::Kind::Here || incomplete) && !on_its_way : by_name);
  const bool can_delete = idle && row && row->kind != ModelRow::Kind::Offered && !on_its_way;
  both(use_, use_item_, can_use), item(list_use_item_, can_use);
  both(download_, download_item_, can_download), item(list_download_item_, can_download);
  both(delete_, delete_model_item_, can_delete), item(list_delete_item_, can_delete);
  both(import_, import_item_, there && file_dialog_ != nullptr);
  both(cancel_, cancel_item_, there && !shown_.download.empty());
  String text(allocator_), size(allocator_);
  if (by_name) (void)format_message(&text, "Not in the list. Download gets \"%1\" by its name.", typed.display);
  else if (row && row->kind == ModelRow::Kind::Stopped) (void)text.assign("Download goes on where it stopped.");
  else if (incomplete) (void)text.assign(offered->pictures ? "Download fetches what this model needs to look at pictures." : "Download fetches what this model needs to listen to recordings.");
  else if (row) {
    if (offered && format_size(offered->memory_bytes(), &size)) {
      const ai::CatalogModel& c = *offered;
      (void)(text.assign(c.description) && text.append(" "));
      String needs(allocator_);
      (void)(format_message(&needs, "Runs best with %1 of free memory, and with less more slowly. %2%3", size, c.tools ? "It can use tools. " : "It cannot use tools. ", c.thinking ? "It can think before it answers. " : "") &&
             text.append(needs));
    }
    if (here && here->pictures) (void)text.append("Pictures can be attached to what you say.");
    if (here && here->sounds) (void)text.append("Recordings can be attached to what you say.");
    if (here && !here->media_problem.empty()) (void)(text.append("It only reads text. ") && text.append(here->media_problem));
  } else if (rows_.count() == 0) (void)text.assign("Nothing found. Type the name of a model, such as qwen3:4b or hf.co/<user>/<repository>.");
  else (void)text.assign("Choose a model. Any other can be fetched by its name, such as qwen3:4b or hf.co/<user>/<repository>.");
  details_.set_text(text);
  apply_.set_enabled(there && instructions_.modified());
  if (details_item_) details_item_->set_checked(details_shown_);

  // ComfyUI page
  const ComfyRow* crow = selected_comfy_row();
  const bool have_comfy = comfy_ != nullptr, comfy_network = have_comfy && comfy_->has_network(), comfy_job = comfy_shown_.job != ai::ComfyUIJob::None;
  const bool can_comfy_run = have_comfy && comfy_network && crow && crow->kind == ComfyRow::Kind::Local && crow->usable && !comfy_job && !comfy_shown_.stopping;
  const bool can_comfy_edit = have_comfy && crow && crow->kind == ComfyRow::Kind::Local && crow->usable && !comfy_editor_.showing() && files_ != nullptr;
  const bool can_comfy_download = have_comfy && comfy_network && crow && crow->kind == ComfyRow::Kind::Template && !comfy_job && !comfy_shown_.stopping;
  const bool can_comfy_stop = have_comfy && (comfy_shown_.job == ai::ComfyUIJob::Run || comfy_shown_.job == ai::ComfyUIJob::Download) && !comfy_shown_.stopping;
  both(comfy_run_, comfy_run_item_, can_comfy_run);
  both(comfy_edit_, comfy_edit_item_, can_comfy_edit);
  both(comfy_download_, comfy_download_item_, can_comfy_download);
  both(comfy_stop_, comfy_stop_item_, can_comfy_stop);
  both(comfy_refresh_, comfy_refresh_item_, have_comfy);
  item(comfy_menu_run_item_, can_comfy_run), item(comfy_menu_edit_item_, can_comfy_edit), item(comfy_menu_download_item_, can_comfy_download), item(comfy_menu_stop_item_, can_comfy_stop),
      item(comfy_menu_refresh_item_, have_comfy);
  String ctext(allocator_), cdetails(allocator_);
  if (!have_comfy) (void)ctext.assign("ComfyUI is not available.");
  else if (comfy_job) {
    if (!comfy_shown_.name.empty()) (void)(ctext.assign(comfy_shown_.name) && ctext.append(": "));
    (void)ctext.append(comfy_shown_.stage);
  } else if (!comfy_shown_.result.empty()) {
    const StringView all = comfy_shown_.result.view();
    const uint64_t line_end = all.find('\n') == StringView::npos ? all.size() : all.find('\n');
    (void)ctext.assign(all.first(line_end > 140 ? 140 : line_end));
  } else if (!comfy_network) (void)ctext.assign("There is no network. Only workflows on this computer can be used.");
  else if (comfy_shown_.templates_loaded) (void)ctext.assign("Choose a workflow to run, or download a template.");
  else (void)ctext.assign("Choose Refresh to load the ComfyUI workflow list.");
  comfy_status_.set_text(ctext);
  comfy_progress_.set_value(comfy_shown_.permille);
  if (comfy_progress_.visible() != comfy_job) comfy_progress_.set_visible(comfy_job);
  if (crow) (void)cdetails.assign(crow->details);
  else if (comfy_rows_.count() == 0 && !comfy_search_.text().trimmed().empty()) (void)cdetails.assign("No workflow has this name. Clear the search to see all of them.");
  else (void)cdetails.assign("Choose a workflow. Yours can be run on the ComfyUI server; a template is downloaded first, then run. The result and saved files appear below.");
  if (comfy_details_.text() != cdetails.view()) comfy_details_.set_text(cdetails);
}

// --- Doing ------------------------------------------------------------------

const ai::ModelRecord* AssistantWindow::chosen_model() const {
  const int32_t i = model_.selected_index();
  if (i < 0 || static_cast<uint64_t>(i) >= model_names_.count()) return nullptr;
  for (const ai::ModelRecord& m : here_.view())
    if (m.name == model_names_[static_cast<uint64_t>(i)].view()) return &m;
  return nullptr;
}

bool AssistantWindow::takes(ai::Attachment::Kind kind) const {
  const ai::ModelRecord* m = chosen_model();
  return m && (kind == ai::Attachment::Kind::Picture ? m->pictures : m->sounds);
}

// Why what is attached cannot be sent (the model was changed meanwhile); "": it can.
StringView AssistantWindow::not_taken() const {
  for (const String& path : attachments_.view()) {
    ai::Attachment::Kind kind = ai::Attachment::Kind::Picture;
    (void)ai::Attachment::kind_of(path, &kind);
    if (takes(kind)) continue;
    return kind == ai::Attachment::Kind::Picture ? "This model cannot look at pictures. Remove what is attached, or choose another model."
                                                 : "This model cannot listen to recordings. Remove what is attached, or choose another model.";
  }
  return StringView();
}

// The line above what is being written: what goes with it, or why nothing can.
void AssistantWindow::show_attachments() {
  String text(allocator_);
  const bool pictures = takes(ai::Attachment::Kind::Picture), sounds = takes(ai::Attachment::Kind::Sound);
  for (const String& path : attachments_.view())
    (void)((text.empty() ? text.append("With: ") : text.append(", ")) && text.append(path.view().without_prefix(path.view().rfind('/') + 1)));
  if (attachments_.count() == 0 && chosen_model() && !pictures && !sounds) (void)text.assign("This model only reads text.");
  if (attached_.text() != text.view()) attached_.set_text(text);
  if (remove_.visible() != (attachments_.count() > 0)) {
    remove_.set_visible(attachments_.count() > 0);
    if (conversation_page_.bounds().width) conversation_page_.layout();
  }
}

bool AssistantWindow::attach_file(StringView path) {
  ai::Attachment::Kind kind;
  UiGuard lock(this);
  String copy(allocator_);
  if (!assistant_ || path.find('/') == StringView::npos || !ai::Attachment::kind_of(path, &kind) || !takes(kind) || attachments_.count() >= ai::Assistant::kMaxAttachments) return false;
  if (!copy.assign(path) || !attachments_.push_back(util::move(copy))) [[unlikely]] return false;
  update_controls();
  return true;
}

bool AssistantWindow::attach() {
  static constexpr StringView kPictures = "png;jpg;jpeg;bmp;gif;qoi;tga;tif;tiff;webp;ppm;pnm;ico", kSounds = "wav;mp3;ogg;oga;flac;opus;aac;m4a;aif;aiff;au";
  static constexpr FileDialog::Filter kPictureFilters[] = {{"Pictures", kPictures.data()}}, kSoundFilters[] = {{"Recordings", kSounds.data()}};
  bool pictures;
  {
    UiGuard lock(this);
    if (!attach_.enabled()) return false;
    pictures = takes(ai::Attachment::Kind::Picture);
  }
  return file_dialog_ && manager() && file_dialog_->show(*manager(), FileDialog::Mode::Open, pictures ? "Attach Picture" : "Attach Recording", pictures ? kPictureFilters : kSoundFilters, 1, StringView(), {&AssistantWindow::on_attach_chosen, this});
}

bool AssistantWindow::paste_picture() {
  kernel::Clipboard* board = clipboard();
  uint32_t width = 0, height = 0;
  {
    UiGuard lock(this);
    if (!assistant_ || !takes(ai::Attachment::Kind::Picture) || attachments_.count() >= ai::Assistant::kMaxAttachments) return false;
  }
  if (!board || !board->image_size(&width, &height)) return false;
  media::Image picture(allocator_);
  ByteBuffer png(allocator_);
  String path(allocator_);
  if (!picture.create(width, height)) return false;
  const ArrayView<uint32_t> pixels = picture.frame(0);
  if (!board->get_image(pixels.data(), pixels.size()) || !media::encode_png(picture, 6, &png) || !assistant_->keep_picture(png.view(), &path)) return false;
  if (attach_file(path)) return true;
  assistant_->forget_file(path);
  return false;
}

void AssistantWindow::remove_attachment() {
  String path(allocator_);
  {
    UiGuard lock(this);
    const uint64_t n = attachments_.count();
    if (n == 0) return;
    path = util::move(attachments_[n - 1]);
    (void)attachments_.remove_at(n - 1);
    update_controls();
  }
  if (assistant_) assistant_->forget_file(path);      // (only a pasted one)
}

bool AssistantWindow::send() {
  if (!assistant_) return false;
  String text(allocator_);
  List<String> files(allocator_);
  {
    UiGuard lock(this);
    if (!send_.enabled() || !text.assign(input_.text())) return false;
    for (const String& path : attachments_.view()) {
      String copy(allocator_);
      if (!copy.assign(path) || !files.push_back(util::move(copy))) [[unlikely]] return false;
    }
  }
  if (!assistant_->send(text, files.view())) return false;
  UiGuard lock(this);
  attachments_.clear();
  (void)input_.set_text("");
  chat_.scroll_bar().set_value(chat_.scroll_bar().maximum_value());      // (who says something wants to see the answer)
  update_controls();
  return true;
}

void AssistantWindow::stop() {
  if (assistant_) assistant_->stop();
}

bool AssistantWindow::download_selected() {
  if (!assistant_) return false;
  String name(allocator_);
  {
    UiGuard lock(this);
    const ModelRow* row = selected_row();
    if (row && !download_.enabled()) return false;
    if (!name.assign(row ? row->name.view() : search_.text())) [[unlikely]] return false;
  }
  return assistant_->download(name);
}

bool AssistantWindow::use_selected() {
  if (!assistant_) return false;
  String name(allocator_);
  {
    UiGuard lock(this);
    const ModelRow* row = selected_row();
    if (!row || row->kind != ModelRow::Kind::Here || !name.assign(row->name)) return false;
    tabs_.select_page(kConversation);
  }
  return assistant_->choose_model(name);
}

Control* AssistantWindow::initial_focus() {
  const int32_t page = tabs_.selected_page();
  if (asked_from_ && asked_page_ == page) return asked_from_;
  return page == kModels ? static_cast<Control*>(&search_) : page == kComfyUI ? static_cast<Control*>(&comfy_search_) : page == kSettings ? static_cast<Control*>(&instructions_) : &input_;
}

bool AssistantWindow::show_question() {
  asked_from_ = nullptr, asked_page_ = tabs_.selected_page();
  Control* focused = window() ? window()->focus() : nullptr;
  for (Control* up = focused; up; up = up->parent())
    if (up == this) asked_from_ = focused;
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  return ask_.show(*manager());
}

bool AssistantWindow::ask_delete_model() {
  UiGuard lock(this);
  const ModelRow* row = selected_row();
  if (!assistant_ || !delete_.enabled() || !row || !asked_name_.assign(row->name) || ask_.showing()) return false;
  asked_ = Question::DeleteModel;
  if (!manager()) return false;
  String line(allocator_);
  (void)format_message(&line, "Delete the model \"%1\"?", asked_name_);
  ask_.set_texts(title(), line, "To use it again, it must be downloaded again.", "Delete", "Cancel");
  return show_question();
}

bool AssistantWindow::ask_delete_chat() {
  UiGuard lock(this);
  const int32_t i = chat_list_.selected_item();
  if (!assistant_ || i < 0 || static_cast<uint64_t>(i) >= chat_numbers_.count() || ask_.showing() || !manager()) return false;
  asked_ = Question::DeleteChat;
  asked_number_ = chat_numbers_[static_cast<uint64_t>(i)];
  String name(allocator_), line(allocator_);
  (void)chat_list_.item_text(static_cast<uint32_t>(i), 0, &name);
  if (name.size() > 24) {      // (the question is one line)
    uint64_t n = 24;
    while (n && (static_cast<uint8_t>(name.view()[n]) & 0xC0) == 0x80) --n;
    name.truncate(n);
    (void)name.append("...");
  }
  (void)format_message(&line, "Delete \"%1\"?", name);
  ask_.set_texts(title(), line, "The conversation is gone for good then.", "Delete", "Cancel");
  return show_question();
}

bool AssistantWindow::import_model() {
  static constexpr FileDialog::Filter kFilters[] = {{"Language models (*.gguf)", "gguf"}, {"All files", "*"}};
  return assistant_ && file_dialog_ && manager() && file_dialog_->show(*manager(), FileDialog::Mode::Open, "Import File", kFilters, 2, StringView(), {&AssistantWindow::on_import_chosen, this});
}

void AssistantWindow::change_settings() {
  ai::AssistantSettings old(allocator_), s(allocator_);
  if (!assistant_ || !assistant_->settings(&old) || !s.copy_from(old)) return;
  {
    UiGuard lock(this);
    if (filling_) return;
    const Choices now = choices(), was = filled_;
    filled_ = now;
    filled_.model = was.model;      // (on_pick_model's)
    if (now.context != was.context && now.context >= 0) s.context = kContexts[now.context];
    if (now.memory != was.memory && now.memory >= 0) s.device_memory = uint64_t{kMemories[now.memory]} << 30;
    if (now.think != was.think) s.think = now.think;
    if (now.processor != was.processor) s.only_processor = now.processor;
    if (now.files != was.files) s.tools.files = now.files;
    if (now.applications != was.applications) s.tools.applications = now.applications;
    if (now.web != was.web) s.tools.web = now.web;
    if (now.comfyui != was.comfyui) s.tools.comfyui = now.comfyui;
  }
  if (!same_settings(old, s)) (void)assistant_->change_settings(s);
}

void AssistantWindow::apply_instructions() {
  ai::AssistantSettings s(allocator_);
  if (!assistant_ || !assistant_->settings(&s)) return;
  {
    UiGuard lock(this);
    if (!s.instructions.assign(instructions_.text().trimmed())) [[unlikely]] return;
    instructions_.mark_saved();
    update_controls();
  }
  (void)assistant_->change_settings(s);
}

// --- Handlers ---------------------------------------------------------------

namespace {
AssistantWindow& window_of(void* self) { return *static_cast<AssistantWindow*>(self); }
}  // namespace

void AssistantWindow::on_send(void* self, Control&) { (void)window_of(self).send(); }
void AssistantWindow::on_stop(void* self, Control&) { window_of(self).stop(); }
void AssistantWindow::on_retry(void* self, Control&) {
  if (window_of(self).assistant_) (void)window_of(self).assistant_->retry();
}
void AssistantWindow::on_allow(void* self, Control&) {
  if (window_of(self).assistant_) window_of(self).assistant_->answer_question(true);
}
void AssistantWindow::on_tool_answer(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (w.assistant_) w.assistant_->answer_question(w.tool_question_.allowed());
}
void AssistantWindow::on_refuse(void* self, Control&) {
  if (window_of(self).assistant_) window_of(self).assistant_->answer_question(false);
}
void AssistantWindow::on_attach(void* self, Control&) { (void)window_of(self).attach(); }
void AssistantWindow::on_attach_chosen(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (!w.file_dialog_->accepted()) return;
  if (w.attach_file(w.file_dialog_->selected_path())) {
    if (w.window()) w.window()->set_focus(&w.input_);      // (something is to be said about it)
  } else {
    (void)NoticeDialog::post(w.notices_, w.manager(), NoticeKind::Warning, "This model cannot take this kind of file.", "Attach");
  }
}
void AssistantWindow::on_remove(void* self, Control&) { window_of(self).remove_attachment(); }
void AssistantWindow::on_paste(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (w.tabs_.selected_page() == kSettings) w.instructions_.paste();
  else if (w.tabs_.selected_page() == kComfyUI) w.comfy_search_.paste();
  else if (w.tabs_.selected_page() == kConversation && w.clipboard() && w.clipboard()->has_image()) (void)w.paste_picture();
  else if (w.tabs_.selected_page() == kConversation) w.input_.paste();
}
void AssistantWindow::on_new(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (!w.assistant_) return;
  w.tabs_.select_page(kConversation);
  w.assistant_->new_chat();
  if (w.window()) w.window()->set_focus(&w.input_);      // (the user asked for a place to write)
}
void AssistantWindow::on_pick_chat(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  uint64_t number = 0;
  {
    UiGuard lock(&w);
    const int32_t i = w.chat_list_.selected_item();
    if (i >= 0 && static_cast<uint64_t>(i) < w.chat_numbers_.count()) number = w.chat_numbers_[static_cast<uint64_t>(i)];
    w.update_controls();
    if (number == w.shown_.chat) return;      // (it is open already; also when the list was only filled anew)
  }
  if (number && w.assistant_) w.assistant_->open_chat(number);
}
void AssistantWindow::on_delete_chat(void* self, Control&) { (void)window_of(self).ask_delete_chat(); }
void AssistantWindow::on_pick_model(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  ai::AssistantSettings s(w.allocator_);
  String name(w.allocator_);
  {
    UiGuard lock(&w);
    const int32_t i = w.model_.selected_index();
    if (w.filling_ || i == w.filled_.model) return;      // (not the user's doing)
    w.filled_.model = i;
    if (i < 0 || static_cast<uint64_t>(i) >= w.model_names_.count() || !name.assign(w.model_names_[static_cast<uint64_t>(i)])) return;
  }
  if (w.assistant_ && w.assistant_->settings(&s) && s.model != name.view()) (void)w.assistant_->choose_model(name);
}
void AssistantWindow::on_search(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  UiGuard lock(&w);
  w.show_models();
  w.update_controls();
}
void AssistantWindow::on_row(void* self, Control&) {
  UiGuard lock(&window_of(self));
  window_of(self).update_controls();
}
void AssistantWindow::on_row_activated(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (w.use_.enabled()) (void)w.use_selected();
  else if (w.download_.enabled()) (void)w.download_selected();
}
void AssistantWindow::on_download(void* self, Control&) { (void)window_of(self).download_selected(); }
void AssistantWindow::on_use(void* self, Control&) { (void)window_of(self).use_selected(); }
void AssistantWindow::on_import(void* self, Control&) { (void)window_of(self).import_model(); }
void AssistantWindow::on_import_chosen(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (!w.file_dialog_->accepted() || !w.assistant_) return;
  w.tabs_.select_page(kModels);
  (void)w.assistant_->import_file(w.file_dialog_->selected_path());
}
void AssistantWindow::on_delete_model(void* self, Control&) { (void)window_of(self).ask_delete_model(); }
void AssistantWindow::on_cancel(void* self, Control&) {
  if (window_of(self).assistant_) window_of(self).assistant_->cancel_download();
}
void AssistantWindow::on_setting(void* self, Control&) { window_of(self).change_settings(); }
void AssistantWindow::on_instructions(void* self, Control&) {
  UiGuard lock(&window_of(self));
  window_of(self).update_controls();
}
void AssistantWindow::on_apply(void* self, Control&) { window_of(self).apply_instructions(); }
void AssistantWindow::on_details(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  UiGuard lock(&w);
  w.details_shown_ = !w.details_shown_;
  w.show_conversation();
  w.update_controls();
}
void AssistantWindow::on_copy(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  UiGuard lock(&w);
  if (w.tabs_.selected_page() == kComfyUI) {
    if (w.comfy_result_.has_selection()) (void)w.comfy_result_.copy_selection();
    else if (w.comfy_search_.has_selection()) (void)w.comfy_search_.copy_selection();
  } else if (w.input_.has_selection()) (void)w.input_.copy_selection();
  else if (w.instructions_.has_selection() && w.tabs_.selected_page() == kSettings) (void)w.instructions_.copy_selection();
  else (void)w.chat_.copy_selection();
}
void AssistantWindow::on_select_all(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (w.tabs_.selected_page() == kSettings) w.instructions_.select_all();
  else if (w.tabs_.selected_page() == kComfyUI) w.comfy_result_.select_all();
  else w.chat_.select_all();
}
void AssistantWindow::on_unload(void* self, Control&) {
  if (window_of(self).assistant_) window_of(self).assistant_->unload();
}
void AssistantWindow::on_exit(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  w.close();
}
void AssistantWindow::on_about(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  (void)NoticeDialog::post(w.notices_, w.manager(), NoticeKind::Information,
                           "Assistant talks with language models that run on this computer. What you say is not sent anywhere. Models can be wrong: check what matters.", "About Assistant");
}
void AssistantWindow::on_answer(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (!w.ask_.accepted()) return;
  if (w.asked_ == Question::ReplaceWorkflow) return (void)w.start_download_template(w.asked_name_);
  if (!w.assistant_) return;
  if (w.asked_ == Question::DeleteChat) w.assistant_->delete_chat(w.asked_number_);
  else w.assistant_->delete_model(w.asked_name_);
}
void AssistantWindow::on_input(void* self, Control&) {
  UiGuard lock(&window_of(self));
  window_of(self).update_controls();
}
void AssistantWindow::on_page_changed(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (w.tabs_.selected_page() != kComfyUI) return;
  w.maybe_load_comfy_templates();
  UiGuard lock(&w);
  w.update_controls();
}
void AssistantWindow::on_comfy_search(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  UiGuard lock(&w);
  w.show_comfy();
  w.update_controls();
}
void AssistantWindow::on_comfy_row(void* self, Control&) {
  UiGuard lock(&window_of(self));
  window_of(self).update_controls();
}
void AssistantWindow::on_comfy_row_activated(void* self, Control&) {
  AssistantWindow& w = window_of(self);
  if (w.comfy_run_.enabled()) (void)w.run_selected_workflow();
  else if (w.comfy_download_.enabled()) (void)w.download_selected_workflow();
}
void AssistantWindow::on_comfy_run(void* self, Control&) { (void)window_of(self).run_selected_workflow(); }
void AssistantWindow::on_comfy_edit(void* self, Control&) { (void)window_of(self).edit_selected_workflow(); }
void AssistantWindow::on_comfy_editor_closed(void* self, Control&) {
  AssistantWindow& w = *static_cast<AssistantWindow*>(self);
  if (!w.comfy_editor_.accepted()) return;
  String message(w.allocator_);
  {
    UiGuard lock(&w);
    (void)format_message(&message, "Saved the workflow \"%1\".", w.comfy_edit_name_);
  }
  (void)w.refresh_comfy();
  UiGuard lock(&w);
  (void)w.comfy_result_.set_text(message);
  w.update_controls();
}
void AssistantWindow::on_comfy_download(void* self, Control&) { (void)window_of(self).download_selected_workflow(); }
void AssistantWindow::on_comfy_stop(void* self, Control&) { window_of(self).stop_comfy(); }
void AssistantWindow::on_comfy_refresh(void* self, Control&) { (void)window_of(self).refresh_comfy(); }

bool AssistantWindow::Input::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    if (!(args.modifiers & hardware::modifier::kShift)) {
      if (owner_.send_.enabled()) fire({&AssistantWindow::on_send, &owner_});
      return true;
    }
    KeyArgs plain = args;
    plain.modifiers = 0;
    return TextEditor::on_key(plain);
  }
  if ((args.modifiers & hardware::modifier::kControl) && args.usage == hardware::key::kA + ('v' - 'a') && clipboard() && clipboard()->has_image()) {
    fire({&AssistantWindow::on_paste, &owner_});
    return true;
  }
  if (args.usage == hardware::key::kTab) return false;      // (it goes to the next control, as in a one-line field)
  return TextEditor::on_key(args);
}

bool AssistantWindow::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (args.usage == key::kEscape) {
    if (stop_.enabled()) {
      fire({&AssistantWindow::on_stop, this});
      return true;
    }
    if (tabs_.selected_page() == kComfyUI && comfy_stop_.enabled()) {
      fire({&AssistantWindow::on_comfy_stop, this});
      return true;
    }
  }
  if (tabs_.selected_page() == kComfyUI && (args.modifiers & modifier::kControl) && args.usage == key::kA + ('r' - 'a')) {
    if (comfy_run_.enabled()) fire({&AssistantWindow::on_comfy_run, this});
    return true;
  }
  if (tabs_.selected_page() == kComfyUI && (args.modifiers & modifier::kControl) && args.usage == key::kA + ('e' - 'a')) {
    if (comfy_edit_.enabled()) fire({&AssistantWindow::on_comfy_edit, this});
    return true;
  }
  if (tabs_.selected_page() == kComfyUI && args.usage == key::kF1 + 4) {
    if (comfy_refresh_.enabled()) fire({&AssistantWindow::on_comfy_refresh, this});
    return true;
  }
  if ((args.modifiers & modifier::kControl) && args.usage == key::kA + ('n' - 'a')) {
    if (new_.enabled()) fire({&AssistantWindow::on_new, this});
    return true;
  }
  if ((args.modifiers & modifier::kControl) && args.usage == key::kA + ('o' - 'a')) {
    if (attach_.enabled() && tabs_.selected_page() == kConversation) fire({&AssistantWindow::on_attach, this});
    return true;
  }
  if (args.usage == key::kDelete && model_list_.focused()) return (void)ask_delete_model(), true;
  if (args.usage == key::kDelete && chat_list_.focused()) return (void)ask_delete_chat(), true;
  return Frame::on_key(args);
}

bool AssistantWindow::accepts_drop(StringView text, int32_t, int32_t, const Control*) const {
  bool any = false;
  for (StringView line; text.next_token('\n', &line);) {
    ai::Attachment::Kind kind;
    any |= line.starts_with('/') && ai::Attachment::kind_of(line, &kind) && takes(kind);
  }
  return any && assistant_ && tabs_.selected_page() == kConversation;
}

void AssistantWindow::on_drop(StringView text, int32_t, int32_t, const Control*) {
  for (StringView line; text.next_token('\n', &line);) (void)attach_file(line);      // (those it can take)
}

void AssistantWindow::window_closed(Window*) {
  if (assistant_) assistant_->unload();      // (after the answer that is being written)
}

// --- Layout -----------------------------------------------------------------

void AssistantWindow::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width), height = static_cast<int32_t>(area.height);
  place(menu_, rect(area.x, area.y, width, kMenuBar));
  menu_.layout();
  place(status_, rect(area.x, area.y + height - kLabel, width, kLabel));
  place(tabs_, rect(area.x, area.y + kMenuBar + kGap, width, height - kMenuBar - kLabel - 2 * kGap));
  const Rect2D inside = tabs_.page_rect();
  for (PagePanel* p : {&conversation_page_, &models_page_, &comfy_page_, &settings_page_}) {
    place(*p, inside);
    if (p->visible()) p->layout();
  }
}

void AssistantWindow::arrange_conversation(const Rect2D& all) {
  const int32_t left = all.x + kGap, top = all.y + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  // The conversations on the left, with the buttons that act on them below.
  const int32_t side = width / 3 < kChatsWidth ? width / 3 : kChatsWidth;
  place(chats_label_, rect(left, top, side, kRow));
  place(chat_list_, rect(left, top + kRow + kGap, side, bottom - top - 2 * kRow - 2 * kGap));
  chat_list_.layout();
  place(new_, rect(left, bottom - kRow, (side - kGap) / 2, kRow));
  place(delete_chat_, rect(left + (side + kGap) / 2, bottom - kRow, (side - kGap) / 2, kRow));
  // The one that is open.
  const int32_t x = left + side + 2 * kGap, wide = left + width - x, label = Painter::text_width("Model:") + kGap;
  place(model_label_, rect(x, top, label, kRow));
  place(model_, rect(x + label, top, wide - label < 360 ? wide - label : 360, kRow));
  const int32_t input_height = kInputLines * TextEditor::kLineHeight + 2 * (TextEditor::kBorder + TextEditor::kPad);
  const int32_t buttons = width_of(send_) > width_of(stop_) ? width_of(send_) : width_of(stop_);
  int32_t y = bottom - input_height;
  place(input_, rect(x, y, wide - buttons - kGap, input_height));
  input_.layout();
  place(send_, rect(x + wide - buttons, y, buttons, kRow));
  place(stop_, rect(x + wide - buttons, bottom - kRow, buttons, kRow));
  y -= kRow + 2;
  const int32_t say = Painter::text_width(input_label_.text()) + kGap, attach = width_of(attach_), remove = remove_.visible() ? width_of(remove_) + kGap : 0;
  place(input_label_, rect(x, y, say, kRow));
  place(attached_, rect(x + say, y, wide - say - buttons - kGap - attach - remove - kGap, kRow));
  if (remove_.visible()) place(remove_, rect(x + wide - buttons - kGap - attach - remove, y, remove - kGap, kRow));
  place(attach_, rect(x + wide - buttons - kGap - attach, y, attach, kRow));
  y -= kGap;
  if (question_text_.visible()) {
    const int32_t answer = width_of(refuse_), most = Paragraph::height_of(AssistantQuestion::kMaxLines);
    // (as high as the question needs, so that what is agreed to can be read)
    const int32_t all_of_it = Paragraph::height_for(question_text_.text(), wide - answer - kGap), text = all_of_it < most ? all_of_it : most;
    const int32_t tall = text > 2 * kRow + kGap ? text : 2 * kRow + kGap;
    y -= tall;
    place(question_text_, rect(x, y, wide - answer - kGap, tall));
    place(refuse_, rect(x + wide - answer, y, answer, kRow));
    place(allow_, rect(x + wide - answer, y + kRow + kGap, answer, kRow));
    y -= kGap;
  }
  place(chat_, rect(x, top + kRow + kGap, wide, y - top - kRow - kGap));
  chat_.layout();
}

void AssistantWindow::arrange_models(const Rect2D& all) {
  const int32_t left = all.x + kGap, top = all.y + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  const int32_t label = Painter::text_width(search_label_.text()) + kGap;
  place(search_label_, rect(left, top, label, kRow));
  place(search_, rect(left + label, top, width - label, kRow));
  place(download_status_, rect(left, bottom - kLabel, width, kLabel));
  int32_t y = bottom - kLabel - kGap - kRow;
  Button* const buttons[] = {&use_, &download_, &delete_, &import_, &cancel_};
  int32_t x = left;
  for (Button* b : buttons) {
    place(*b, rect(x, y, width_of(*b), kRow));
    x += width_of(*b) + kGap;
  }
  place(progress_, rect(x + kGap, y, left + width - x - kGap, kRow));
  y -= kGap + 3 * kLabel;
  place(details_, rect(left, y, width, 3 * kLabel));
  place(model_list_, rect(left, top + kRow + kGap, width, y - top - kRow - 2 * kGap));
  model_list_.layout();
}

void AssistantWindow::arrange_comfy(const Rect2D& all) {
  const int32_t left = all.x + kGap, top = all.y + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  const int32_t label = Painter::text_width(comfy_search_label_.text()) + kGap;
  place(comfy_search_label_, rect(left, top, label, kRow));
  place(comfy_search_, rect(left + label, top, width - label, kRow));
  place(comfy_status_, rect(left, bottom - kLabel, width, kLabel));
  int32_t y = bottom - kLabel - kGap - kRow;
  Button* const buttons[] = {&comfy_refresh_, &comfy_run_, &comfy_edit_, &comfy_download_, &comfy_stop_};
  int32_t x = left;
  for (Button* b : buttons) {
    place(*b, rect(x, y, width_of(*b), kRow));
    x += width_of(*b) + kGap;
  }
  place(comfy_progress_, rect(x + kGap, y, left + width - x - kGap, kRow));
  y -= kGap;
  const int32_t result = 5 * TextEditor::kLineHeight + 2 * (TextEditor::kBorder + TextEditor::kPad);
  y -= result;
  place(comfy_result_, rect(left, y, width, result));
  comfy_result_.layout();
  y -= kGap + 3 * kLabel;
  place(comfy_details_, rect(left, y, width, 3 * kLabel));
  place(comfy_list_, rect(left, top + kRow + kGap, width, y - top - kRow - 2 * kGap));
  comfy_list_.layout();
}

void AssistantWindow::arrange_settings(const Rect2D& all) {
  const int32_t left = all.x + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap;
  int32_t y = all.y + kGap;
  place(instructions_label_, rect(left, y, width, kLabel));
  y += kLabel;
  const int32_t lines = 4 * TextEditor::kLineHeight + 2 * (TextEditor::kBorder + TextEditor::kPad), apply = width_of(apply_);
  place(instructions_, rect(left, y, width - apply - kGap, lines));
  instructions_.layout();
  place(apply_, rect(left + width - apply, y, apply, kRow));
  y += lines + 2 * kGap;
  const int32_t label = Painter::text_width(memory_label_.text()) + 2 * kGap, list = Painter::text_width(kContextTexts[3]) + 40;
  place(context_label_, rect(left, y, label, kRow));
  place(context_, rect(left + label, y, list, kRow));
  y += kRow + kGap;
  place(memory_label_, rect(left, y, label, kRow));
  place(memory_, rect(left + label, y, list, kRow));
  y += kRow + kGap;
  place(device_, rect(left, y, width, kLabel));
  y += kLabel + 2 * kGap;
  for (CheckBox* c : {&think_, &processor_}) place(*c, rect(left, y, width, kLabel)), y += kLabel + 2;
  y += kGap;
  place(tools_label_, rect(left, y, width, kLabel));
  y += kLabel + 2;
  for (CheckBox* c : {&tool_files_, &tool_applications_, &tool_web_, &tool_comfyui_}) place(*c, rect(left + 2 * kGap, y, width - 2 * kGap, kLabel)), y += kLabel + 2;
  y += kGap;
  place(privacy_, rect(left, y, width, 2 * kLabel));
}

}  // namespace desktop
