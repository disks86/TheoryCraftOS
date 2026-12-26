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

// The email application: a folder list on the left (Inbox, Drafts, Sent, Archive, Trash, Junk), the messages of the chosen folder above, and the
// message under them with the form to write a new one: From, To, Cc, Subject and the message itself. "New" starts a message, "Reply" and "Forward"
// fill the form from the message chosen in the list, "Send" passes it to the SMTP server (or Exchange EWS for an Exchange account) on a background
// thread and only then keeps it in Sent, and "Save Draft" keeps it in Drafts until it is finished. "Receive" reads INBOX through IMAP, POP3 or
// Exchange EWS on a background thread and adds the messages that are not there yet; the window stays usable while the server answers. "Account" sets
// the mail account (address, SMTP server, incoming protocol and server, login). Selecting a message shows it and marks it read; Drafts open in the form for editing. "Delete"
// moves a message to Trash (or deletes one there for good) after asking first, with Cancel as the default. The menu of a message (right click, the
// Menu key, Shift+F10) marks it read or unread, stars it, makes a task or an appointment of it, restores it from Trash or deletes it.
//
// Like Outlook, the message and the to-do list and the calendar work together: "Add Task" puts the message's subject on the to-do list in the chosen
// bucket (TodoStore, /AppStore/Todo/todo.db), and "Add to Calendar" makes an appointment for it on the chosen day and time with its length and
// reminder (CalendarStore, /AppStore/Calendar/calendar.db), so the desktop announces it and the Calendar and To-Do windows show it. The message
// remembers the number of the task and the appointment made from it, so it says so and does not make another one by mistake. The messages are
// kept in EmailStore (/AppStore/Email/email.db), so they are still there after a restart. Like every program window it can be a tab of a tabbed
// window, dragged out into its own window and back.
#pragma once
#include "Desktop/CalendarStore.hpp"
#include "Desktop/EmailAccountDialog.hpp"
#include "Desktop/EmailStore.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Desktop/TodoStore.hpp"
#include "Network/Mail/MailTransport.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DatePicker.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/SpinBox.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/TextEditor.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/Windows/Frame.hpp"

namespace desktop {

class Email : public gui::Frame {
 public:
  // The local time as minutes since 1970-01-01 00:00 (-1: not known).
  using TimeSource = int64_t (*)(void* context);

  explicit Email(allocators::IAllocator& allocator);

  // The messages (nullptr: none; the window then shows nothing). The store must outlive the window.
  void set_store(EmailStore* store);
  // The to-do list and the calendar that "Add Task" and "Add to Calendar" add to (nullptr: those commands are disabled). They must outlive the window.
  void set_todo_store(TodoStore* store);
  void set_calendar_store(CalendarStore* store);
  // Where "today" and the time a message is sent come from. The new appointment's date goes to today.
  void set_time_source(TimeSource source, void* context);
  // The transport through which Send and Receive go (nullptr: the window says the mail account is not ready). It must outlive the window.
  void set_transport(network::mail::IMailTransport* transport);
  // Ends a background Send or Receive and waits for its thread. Before the transport and the stores go.
  void stop_work();
  ~Email();
  // The mail account settings. The non-secret parts are also stored in EmailStore.
  void set_account(const network::mail::MailAccount& account);
  const network::mail::MailAccount& account() const { return mail_account_; }
  bool receive_mail();
  // Stops the Send or Receive that is waiting for the server. False when none runs. The window shows the result when the worker stops.
  bool cancel_work();
  bool configure_account();

  // The commands behind the buttons. They return false (and say why in status()) when they cannot work.
  // Send and Receive talk to the server on the window's worker thread: they return true when the work starts, or with the server's
  // refusal when it has already answered (tests run without threads), and the final status and Sent message come when it ends.
  bool new_message();
  bool reply();
  bool forward();
  bool send_message();
  bool save_draft();
  // Moves the chosen message to Trash, or deletes it for good when it is in Trash already.
  bool delete_message();
  // What the Delete button, the Delete key and the menu do: they ask first ("Delete" / "Cancel", Cancel being the default) and delete when the
  // answer is Delete. False when no message is chosen or the question could not be shown.
  bool ask_delete();
  bool restore_message();
  bool toggle_read();
  bool toggle_star();
  // Makes a to-do item and a calendar appointment of the chosen message and links the message to it. False when no message is chosen, one was
  // made before, the store is not set or the store refuses (the status says which).
  bool create_task();
  bool add_to_calendar();
  // Shows the messages of a folder and clears the chosen message.
  void select_folder(MailFolder folder);
  // Chooses the message at `index` in the list (-1: none) and shows it in the form.
  void select_message(int32_t index);
  // Shows the messages of the chosen folder again (after the store changed).
  void refresh();

  MailFolder folder() const;
  uint32_t message_count() const { return static_cast<uint32_t>(messages_.count()); }
  // The number of the message chosen in the list, 0 if none.
  uint32_t selected_id() const;
  bool composing() const { return composing_; }
  bool dirty() const { return dirty_; }
  bool sending() const { return __atomic_load_n(&sending_, __ATOMIC_ACQUIRE); }
  bool receiving() const { return __atomic_load_n(&receiving_, __ATOMIC_ACQUIRE); }
  bool busy() const { return sending() || receiving(); }
  StringView status() const { return status_.text(); }

  gui::ListView& folder_list() { return folders_; }
  gui::ListView& list() { return list_; }
  gui::TextBox& from_box() { return from_; }
  gui::TextBox& to_box() { return to_; }
  gui::TextBox& cc_box() { return cc_; }
  gui::TextBox& subject_box() { return subject_; }
  gui::TextEditor& body_editor() { return body_; }
  gui::DropDown& task_bucket_box() { return task_bucket_; }
  gui::DatePicker& meeting_date_box() { return meeting_date_; }
  gui::SpinBox& hour_box() { return hour_; }
  gui::SpinBox& minute_box() { return minute_; }
  gui::SpinBox& length_box() { return length_; }
  gui::SpinBox& remind_box() { return remind_; }
  gui::Button& new_button() { return new_; }
  gui::Button& reply_button() { return reply_; }
  gui::Button& forward_button() { return forward_; }
  gui::Button& send_button() { return send_; }
  gui::Button& receive_button() { return receive_; }
  gui::Button& cancel_button() { return cancel_; }
  gui::Button& account_button() { return account_; }
  gui::Button& save_button() { return save_; }
  gui::Button& delete_button() { return delete_; }
  gui::Button& task_button() { return task_button_; }
  gui::Button& event_button() { return event_button_; }
  gui::ContextMenu& message_menu() { return menu_; }
  gui::MessageDialog& question() { return ask_; }
  EmailAccountDialog& account_dialog() { return account_dialog_; }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;

 private:
  static void on_folder(void* self, gui::Control&);
  static void on_pick(void* self, gui::Control&);
  static void on_new(void* self, gui::Control&);
  static void on_reply(void* self, gui::Control&);
  static void on_forward(void* self, gui::Control&);
  static void on_send(void* self, gui::Control&);
  static void on_receive(void* self, gui::Control&);
  static void on_cancel(void* self, gui::Control&);
  static void on_account(void* self, gui::Control&);
  static void on_account_result(void* self, gui::Control&);
  static void on_save(void* self, gui::Control&);
  static void on_delete(void* self, gui::Control&);
  static void on_restore(void* self, gui::Control&);
  static void on_read(void* self, gui::Control&);
  static void on_star(void* self, gui::Control&);
  static void on_task(void* self, gui::Control&);
  static void on_event(void* self, gui::Control&);
  static void on_message_changed(void* self, gui::Control&);
  static void on_menu_opening(void* self, gui::Control&);
  static void on_answer(void* self, gui::Control&);
  static void run_send(void* self, gui::Control&);
  static void run_receive(void* self, gui::Control&);
  static bool job_cancelled(void* self);
  void finish_send(bool ok, const String& error);
  void finish_receive(bool ok, const List<network::mail::IncomingMail>& incoming, const String& error);
  void set_sending_fields(bool locked);
  void say(StringView text) { status_.set_text(text); }
  void load_form(const EmailStore::Message* message);
  void clear_form();
  void update_buttons();
  bool make_title(const EmailStore::Message& message, String* out) const;
  bool build_quote(const EmailStore::Message& message, bool forward, String* out) const;
  int64_t now_minutes() const;
  void go_to_today();

  gui::Label folder_label_, list_label_, from_label_, to_label_, cc_label_, subject_label_, body_label_, task_label_, meeting_label_, at_label_, colon_label_,
      length_label_, remind_label_, status_;
  gui::ListView folders_, list_;
  gui::TextBox from_, to_, cc_, subject_;
  gui::TextEditor body_;
  gui::DropDown task_bucket_;
  gui::DatePicker meeting_date_;
  gui::SpinBox hour_, minute_, length_, remind_;
  gui::Button new_, reply_, forward_, send_, receive_, cancel_, account_, save_, delete_, task_button_, event_button_;
  EmailAccountDialog account_dialog_;
  gui::ContextMenu menu_;
  gui::MenuItem *menu_read_ = nullptr, *menu_star_ = nullptr, *menu_task_ = nullptr, *menu_event_ = nullptr, *menu_restore_ = nullptr, *menu_delete_ = nullptr;
  gui::MessageDialog ask_;
  EmailStore* store_ = nullptr;
  TodoStore* todo_ = nullptr;
  CalendarStore* calendar_ = nullptr;
  network::mail::IMailTransport* transport_ = nullptr;
  network::mail::MailAccount mail_account_;
  network::mail::IMailTransport* job_transport_ = nullptr;
  network::mail::MailAccount job_account_;
  network::mail::OutgoingMail job_outgoing_;
  uint32_t job_draft_id_ = 0;
  bool sending_ = false;      // (atomic) a background Send runs
  bool receiving_ = false;    // (atomic) a background Receive runs
  bool cancel_requested_ = false;  // (atomic) Cancel was chosen for the job that runs
  uint32_t send_result_ = 0;  // (atomic) 0 running, 1 sent, 2 refused
  uint32_t receive_result_ = 0;  // (atomic) 0 running, 1 received, 2 failed
  TimeSource time_ = nullptr;
  void* time_context_ = nullptr;
  List<EmailStore::Message> messages_;   // the messages on show, in list order
  bool composing_ = false;               // the form writes a new message or a draft
  bool dirty_ = false;                   // the form has changes that were not saved
  uint32_t draft_id_ = 0;                // the draft the form writes (0: not saved yet)
  bool quiet_ = false;                   // loading the form: field changes are not edits
  HandlerThread worker_;                 // (last: stopped first when the window goes)
};

}  // namespace desktop
