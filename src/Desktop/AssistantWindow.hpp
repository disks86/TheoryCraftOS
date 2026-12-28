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

// The Assistant: talks with a language model that runs on this computer. Four pages:
//
//   Conversation   the conversations kept so far, the one that is open, and the line to say something in (Enter sends, Shift+Enter starts a new line). What
//                  the model does with tools is shown as it happens, and where the user must agree a bar asks "Allow" or "Don't Allow".
//                  Pictures and recordings can be given to models that see or hear: Attach, a file dropped here, or a picture pasted.
//   Models         the models on this computer and well-known ones to get: one list, narrowed as you type. Any model of the Ollama library or of Hugging
//                  Face can be fetched by its name, and a .gguf file of the user's own can be imported. A download can be stopped and goes on later.
//   ComfyUI        the workflows in /Desktop/Documents/ComfyUI and the ComfyUI repository's templates, to browse and to run or download without the chat.
//   Settings       the user's own instructions, how long conversations may be, how much memory a model may take, and which tools it may use.
//
// The work is done by ai::Assistant (src/Ai/Assistant.hpp) on threads of its own; this window shows its state. Every command is in the menu bar too. Closing
// the window frees the model's memory once it is done answering.
#pragma once
#include "Ai/Assistant.hpp"
#include "Ai/ComfyUIService.hpp"
#include "Desktop/AssistantApplications.hpp"
#include "Desktop/AssistantQuestion.hpp"
#include "Desktop/ChatView.hpp"
#include "Desktop/ComfyWorkflowEditor.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/ProgressBar.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"

namespace desktop {

class AssistantWindow : public gui::Frame {
 public:
  enum Page : int32_t { kConversation, kModels, kComfyUI, kSettings };

  explicit AssistantWindow(allocators::IAllocator& allocator);
  ~AssistantWindow();

  // What the assistant works with (its `changed` is taken by the window). Everything in it must outlive the window. Without files the window does nothing.
  void set_host(const ai::AssistantHost& host);
  void set_file_dialog(FileDialog* dialog) { file_dialog_ = dialog; }
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; }
  // Who works the applications for the assistant's tools: whether its questions must be shown in front of another window.
  void set_applications(AssistantApplications* applications) { applications_ = applications; }
  // Ends everything that is going on, for good; before what the host points to goes away.
  void shut_down();

  // The commands behind the controls. False: not possible now.
  bool send();
  void stop();
  bool download_selected();          // the chosen row, or the name in the search box if it is in no list
  bool use_selected();
  bool ask_delete_model();
  bool ask_delete_chat();
  bool import_model();               // asks for the file
  bool attach();                     // asks for a picture or recording
  bool attach_file(StringView path);      // false: none the model in use can take, or there are enough
  bool paste_picture();              // from the clipboard
  void remove_attachment();          // the last one
  void apply_instructions();
  void show_page(Page page) { tabs_.select_page(page); }

  ai::Assistant* assistant() { return assistant_.get(); }
  // Shows what is new. The window does so by itself.
  void refresh();

  gui::TabControl& tabs() { return tabs_; }
  ChatView& chat() { return chat_; }
  gui::TextEditor& input() { return input_; }
  gui::Button& send_button() { return send_; }
  gui::Button& attach_button() { return attach_; }
  gui::Button& remove_button() { return remove_; }
  StringView attached() const { return attached_.text(); }
  const List<String>& attachments() const { return attachments_; }
  gui::Button& stop_button() { return stop_; }
  gui::Button& allow_button() { return allow_; }
  gui::Button& refuse_button() { return refuse_; }
  gui::Button& new_button() { return new_; }
  gui::ListView& chat_list() { return chat_list_; }
  gui::DropDown& model_box() { return model_; }
  gui::TextBox& search_box() { return search_; }
  gui::ListView& model_list() { return model_list_; }
  gui::Button& download_button() { return download_; }
  gui::Button& use_button() { return use_; }
  gui::Button& delete_button() { return delete_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::ProgressBar& progress_bar() { return progress_; }
  gui::CheckBox& web_box() { return tool_web_; }
  gui::CheckBox& comfyui_box() { return tool_comfyui_; }
  gui::CheckBox& files_box() { return tool_files_; }
  gui::CheckBox& processor_box() { return processor_; }
  gui::DropDown& context_box() { return context_; }
  gui::TextEditor& instructions_box() { return instructions_; }
  gui::Button& apply_button() { return apply_; }
  gui::TextBox& comfy_search_box() { return comfy_search_; }
  gui::ListView& comfy_list() { return comfy_list_; }
  gui::Paragraph& comfy_details() { return comfy_details_; }
  gui::TextEditor& comfy_result() { return comfy_result_; }
  gui::Button& comfy_run_button() { return comfy_run_; }
  gui::Button& comfy_edit_button() { return comfy_edit_; }
  ComfyWorkflowEditor& comfy_editor() { return comfy_editor_; }
  gui::Button& comfy_download_button() { return comfy_download_; }
  gui::Button& comfy_stop_button() { return comfy_stop_; }
  gui::Button& comfy_refresh_button() { return comfy_refresh_; }
  gui::ProgressBar& comfy_progress_bar() { return comfy_progress_; }
  gui::ContextMenu& comfy_menu() { return comfy_menu_; }
  StringView comfy_status() const { return comfy_status_.text(); }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::MessageDialog& question() { return ask_; }
  AssistantQuestion& tool_question() { return tool_question_; }
  StringView status() const { return status_.text(); }
  StringView download_status() const { return download_status_.text(); }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  // After a question what had the keyboard before it; else the first thing to do on the page.
  gui::Control* initial_focus() override;
  void window_closed(gui::Window* window) override;
  // Files from a file explorer.
  bool accepts_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) const override;
  void on_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) override;

 private:
  // One page: it asks the window to place what is on it.
  class PagePanel final : public gui::Panel {
   public:
    PagePanel(allocators::IAllocator& allocator, AssistantWindow& owner, void (AssistantWindow::*arrange)(const gui::Rect2D&)) : Panel(allocator), owner_(owner), arrange_(arrange) {
      set_style(gui::PanelStyle::Transparent);
    }
    void layout() override { (owner_.*arrange_)(client_rect()); }

   private:
    AssistantWindow& owner_;
    void (AssistantWindow::*arrange_)(const gui::Rect2D&);
  };
  // The line to say something in: Enter sends.
  class Input final : public gui::TextEditor {
   public:
    Input(allocators::IAllocator& allocator, AssistantWindow& owner) : TextEditor(allocator), owner_(owner) {}
    bool on_key(const gui::KeyArgs& args) override;

   private:
    AssistantWindow& owner_;
  };
  // What a row of the model list is.
  struct ModelRow {
    enum class Kind : uint8_t { Here, Stopped, Offered };
    explicit ModelRow(allocators::IAllocator& a) : name(a) {}
    Kind kind = Kind::Offered;
    String name;
  };
  // What a row of the ComfyUI page is: a workflow file here (in /Desktop/Documents/ComfyUI), or a template of the repository.
  struct ComfyRow {
    enum class Kind : uint8_t { Local, Template };
    explicit ComfyRow(allocators::IAllocator& a) : name(a), path(a), details(a) {}
    Kind kind = Kind::Local;
    String name;      // the file name without ".json" (also the template's name)
    String path;      // the file, for a workflow here
    String details;   // what the ComfyUI page says about it below the list
    bool usable = false;      // a workflow here that can be run
  };
  enum class Question : uint8_t { DeleteChat, DeleteModel, ReplaceWorkflow };

  void arrange_conversation(const gui::Rect2D& area);
  void arrange_models(const gui::Rect2D& area);
  void arrange_comfy(const gui::Rect2D& area);
  void arrange_settings(const gui::Rect2D& area);
  void show_conversation();
  void show_chats();
  void read_models();        // the folder of models, then the list
  void show_models();
  void show_comfy();
  void show_settings();
  void maybe_load_comfy_templates();      // once, when the ComfyUI page is first opened
  bool ask_replace_workflow();
  ComfyRow* selected_comfy_row();
  bool run_selected_workflow();
  bool edit_selected_workflow();
  bool download_selected_workflow();
  bool start_download_template(StringView name);
  bool refresh_comfy();
  void stop_comfy();
  // What the controls for settings say. They report every change, also those show_settings() makes, and (by the window's thread for that) later: a setting is the
  // user's change only where they differ from how they were filled.
  struct Choices {
    int32_t model = -1, context = -1, memory = -1;
    bool think = false, processor = false, files = false, applications = false, web = false, comfyui = false;
  };
  Choices choices() const;
  void show_status();
  const ai::ModelRecord* chosen_model() const;      // in the list of models to talk to; null: none
  bool takes(ai::Attachment::Kind kind) const;      // whether that one does
  void show_attachments();
  StringView not_taken() const;
  bool blocked_ = false;      // it is not ""
  void update_controls();
  bool show_question();
  void change_settings();    // the controls of the settings page -> the assistant
  ModelRow* selected_row();

  static void on_service_changed(void* self);
  static void run_refresh(void* self, gui::Control&);
  static void on_send(void* self, gui::Control&);
  static void on_stop(void* self, gui::Control&);
  static void on_retry(void* self, gui::Control&);
  static void on_tool_answer(void* self, gui::Control&);
  static void on_allow(void* self, gui::Control&);
  static void on_refuse(void* self, gui::Control&);
  static void on_attach(void* self, gui::Control&);
  static void on_attach_chosen(void* self, gui::Control&);
  static void on_remove(void* self, gui::Control&);
  static void on_paste(void* self, gui::Control&);
  static void on_new(void* self, gui::Control&);
  static void on_pick_chat(void* self, gui::Control&);
  static void on_delete_chat(void* self, gui::Control&);
  static void on_pick_model(void* self, gui::Control&);
  static void on_search(void* self, gui::Control&);
  static void on_row(void* self, gui::Control&);
  static void on_row_activated(void* self, gui::Control&);
  static void on_download(void* self, gui::Control&);
  static void on_use(void* self, gui::Control&);
  static void on_import(void* self, gui::Control&);
  static void on_import_chosen(void* self, gui::Control&);
  static void on_delete_model(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_setting(void* self, gui::Control&);
  static void on_instructions(void* self, gui::Control&);
  static void on_apply(void* self, gui::Control&);
  static void on_details(void* self, gui::Control&);
  static void on_copy(void* self, gui::Control&);
  static void on_select_all(void* self, gui::Control&);
  static void on_unload(void* self, gui::Control&);
  static void on_exit(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);
  static void on_answer(void* self, gui::Control&);
  static void on_input(void* self, gui::Control&);
  static void on_page_changed(void* self, gui::Control&);
  static void on_comfy_search(void* self, gui::Control&);
  static void on_comfy_row(void* self, gui::Control&);
  static void on_comfy_row_activated(void* self, gui::Control&);
  static void on_comfy_run(void* self, gui::Control&);
  static void on_comfy_edit(void* self, gui::Control&);
  static void on_comfy_editor_closed(void* self, gui::Control&);
  static void on_comfy_download(void* self, gui::Control&);
  static void on_comfy_stop(void* self, gui::Control&);
  static void on_comfy_refresh(void* self, gui::Control&);

  allocators::IAllocator& allocator_;
  gui::MenuBar menu_;
  gui::MenuItem *new_item_ = nullptr, *delete_chat_item_ = nullptr, *import_item_ = nullptr, *copy_item_ = nullptr, *details_item_ = nullptr, *stop_item_ = nullptr, *retry_item_ = nullptr, *use_item_ = nullptr,
                *download_item_ = nullptr, *cancel_item_ = nullptr, *delete_model_item_ = nullptr, *unload_item_ = nullptr, *list_use_item_ = nullptr, *list_download_item_ = nullptr, *list_delete_item_ = nullptr,
                *chat_delete_item_ = nullptr, *attach_item_ = nullptr, *remove_item_ = nullptr;
  gui::MenuItem *comfy_run_item_ = nullptr, *comfy_edit_item_ = nullptr, *comfy_download_item_ = nullptr, *comfy_stop_item_ = nullptr, *comfy_refresh_item_ = nullptr;
  gui::MenuItem *comfy_menu_run_item_ = nullptr, *comfy_menu_edit_item_ = nullptr, *comfy_menu_download_item_ = nullptr, *comfy_menu_stop_item_ = nullptr, *comfy_menu_refresh_item_ = nullptr;
  gui::TabControl tabs_;
  PagePanel conversation_page_, models_page_, comfy_page_, settings_page_;
  gui::Label status_;
  // Conversation
  gui::Label chats_label_, model_label_, input_label_, attached_;
  gui::ListView chat_list_;
  gui::ContextMenu chat_menu_;
  gui::Button new_, delete_chat_;
  gui::DropDown model_;
  ChatView chat_;
  gui::Paragraph question_text_;
  gui::Button allow_, refuse_;
  Input input_;
  gui::Button attach_, remove_, send_, stop_;
  // Models
  gui::Label search_label_;
  gui::Paragraph details_;      // about the chosen model
  gui::Label download_status_;
  gui::TextBox search_;
  gui::ListView model_list_;
  gui::ContextMenu model_menu_;
  gui::Button use_, download_, import_, delete_, cancel_;
  gui::ProgressBar progress_;
  // ComfyUI
  gui::Label comfy_search_label_, comfy_status_;
  gui::TextBox comfy_search_;
  gui::ListView comfy_list_;
  gui::ContextMenu comfy_menu_;
  gui::Paragraph comfy_details_;
  gui::TextEditor comfy_result_;
  gui::Button comfy_run_, comfy_edit_, comfy_download_, comfy_stop_, comfy_refresh_;
  gui::ProgressBar comfy_progress_;
  // Settings
  gui::Label instructions_label_, context_label_, memory_label_, device_, tools_label_;
  gui::TextEditor instructions_;
  gui::Button apply_;
  gui::DropDown context_, memory_;
  gui::CheckBox think_, processor_, tool_files_, tool_applications_, tool_web_, tool_comfyui_;
  gui::Paragraph privacy_;

  gui::MessageDialog ask_;
  AssistantQuestion tool_question_;      // what is in question_text_, where that cannot be seen or answered
  ComfyWorkflowEditor comfy_editor_;      // the workflow editor, when the user edits a workflow
  uint64_t question_shown_ = 0;          // AssistantStatus::question_serial of the last one shown there
  AssistantApplications* applications_ = nullptr;
  gui::Control* asked_from_ = nullptr;      // what had the keyboard when the question came (a part of this window), on the page
  int32_t asked_page_ = -1;
  Question asked_ = Question::DeleteChat;
  String asked_name_;
  String comfy_edit_name_;      // the workflow the editor has open
  uint64_t asked_number_ = 0;
  FileDialog* file_dialog_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  filesystem::IFileSystem* files_ = nullptr;      // where the workflows are

  // What is shown (guarded by the UI lock).
  ai::AssistantStatus shown_;
  List<uint64_t> chat_numbers_;                          // of each row of chat_list_
  List<UniquePointer<ModelRow>> rows_;                   // of model_list_
  List<String> attachments_;                             // paths, for what is said next
  List<String> model_names_;                             // of model_
  List<ai::ModelRecord> here_;
  List<ai::ModelStore::Unfinished> stopped_;
  List<UniquePointer<ComfyRow>> comfy_rows_;      // of comfy_list_
  ai::ComfyUIServiceStatus comfy_shown_;                         // the last state of the ComfyUI work that is shown
  uint32_t comfy_workflows_serial_ = 0, comfy_templates_serial_ = 0, comfy_status_serial_ = 0;
  bool comfy_templates_asked_ = false;
  Choices filled_;      // how show_settings() left them, or the user's last change that was passed on
  bool first_ = true, filling_ = false, details_shown_ = false;
  HandlerThread worker_;                                 // refreshes
  UniquePointer<ai::ComfyUIService> comfy_;              // the ComfyUI page's work
  UniquePointer<ai::Assistant> assistant_;
};

}  // namespace desktop
