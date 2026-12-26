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

#include "Desktop/Email.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {
constexpr int32_t kGap = 6, kRowHeight = 24, kLabelHeight = 22, kCommandHeight = gui::Painter::kControlHeight;
constexpr int32_t kFolderWidth = 140, kListHeight = 140;
constexpr uint64_t kQuoted = 28;

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) {
  return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)};
}

bool starts_with_ignore_case(StringView text, StringView prefix) {
  return prefix.size() <= text.size() && text.first(prefix.size()).equals_ignore_case(prefix);
}

// "YYYY-MM-DD HH:MM" for a local time in minutes since 1970-01-01 00:00; empty when 0 (unknown).
bool format_minutes(int64_t minutes, String* out) {
  out->clear();
  if (minutes <= 0) return true;
  const Date date = date_from_days(day_of(minutes));
  char text[11];
  format_date(date, text);
  const int32_t m = minute_of_day(minutes);
  const char clock[6] = {static_cast<char>('0' + m / 600), static_cast<char>('0' + m / 60 % 10), ':', static_cast<char>('0' + m % 60 / 10),
                         static_cast<char>('0' + m % 10), 0};
  return out->assign(StringView(text, 10)) && out->push_back(' ') && out->append(StringView(clock, 5));
}

}  // namespace

Email::Email(allocators::IAllocator& allocator)
    : Frame(allocator), folder_label_(allocator), list_label_(allocator), from_label_(allocator), to_label_(allocator), cc_label_(allocator),
      subject_label_(allocator), body_label_(allocator), task_label_(allocator), meeting_label_(allocator), at_label_(allocator),
      colon_label_(allocator), length_label_(allocator), remind_label_(allocator), status_(allocator), folders_(allocator), list_(allocator),
      from_(allocator), to_(allocator), cc_(allocator), subject_(allocator), body_(allocator), task_bucket_(allocator), meeting_date_(allocator),
      hour_(allocator), minute_(allocator), length_(allocator), remind_(allocator), new_(allocator), reply_(allocator), forward_(allocator),
      send_(allocator), receive_(allocator), cancel_(allocator), account_(allocator), save_(allocator), delete_(allocator), task_button_(allocator),
      event_button_(allocator),
      account_dialog_(allocator), menu_(allocator), ask_(allocator), mail_account_(allocator), job_account_(allocator), job_outgoing_(allocator),
      messages_(allocator), worker_(allocator) {
  set_title("Email");
  set_bounds({110, 30, 980, 660});
  set_padding(Insets::all(6));
  set_minimize_enabled(true);

  // (each label ends in a colon and comes directly before its field: it carries the field's access key)
  folder_label_.set_text("Folders:");
  list_label_.set_text("Messages:");
  from_label_.set_text("From:");
  to_label_.set_text("To:");
  cc_label_.set_text("Cc:");
  subject_label_.set_text("Subject:");
  body_label_.set_text("Message:");
  task_label_.set_text("Task bucket:");
  meeting_label_.set_text("Meeting on:");
  at_label_.set_text("At:");
  colon_label_.set_text(":");
  length_label_.set_text("Length:");
  remind_label_.set_text("Remind:");

  folders_.add_column("Folder", kFolderWidth - 8);
  folders_.set_view_mode(ViewMode::Details);
  folders_.set_copy_enabled(false);
  for (uint32_t i = 0; i < kMailFolderCount; ++i) {
    const StringView cell = StringView(folder_name(static_cast<MailFolder>(i)));
    folders_.add_item(&cell, 1, ItemIcon::Folder);
  }
  folders_.select_item(static_cast<int32_t>(MailFolder::Inbox));

  list_.add_column("From", 150);
  list_.add_column("Subject", 300);
  list_.add_column("Date", 110);
  list_.set_view_mode(ViewMode::Details);
  list_.set_copy_enabled(false);

  from_.set_max_length(EmailStore::kMaxAddressBytes);
  to_.set_max_length(EmailStore::kMaxAddressBytes);
  cc_.set_max_length(EmailStore::kMaxAddressBytes);
  subject_.set_max_length(EmailStore::kMaxSubjectBytes);
  body_.set_max_length(EmailStore::kMaxBodyBytes);
  body_.set_read_only(true);

  for (uint32_t b = 0; b < kBucketCount; ++b) task_bucket_.add_item(bucket_name(static_cast<Bucket>(b)));
  task_bucket_.set_selected_index(static_cast<int32_t>(Bucket::Today));
  meeting_date_.set_date({2000, 1, 1});
  hour_.set_range(0, 23);
  hour_.set_value(9);
  minute_.set_range(0, 59);
  minute_.set_step(5);
  minute_.set_value(0);
  length_.set_range(15, 1440);
  length_.set_step(15);
  length_.set_value(60);
  remind_.set_range(0, 1440);
  remind_.set_step(5);
  remind_.set_value(10);

  new_.set_text("New");
  reply_.set_text("Reply");
  forward_.set_text("Forward");
  send_.set_text("Send");
  receive_.set_text("Receive");
  cancel_.set_text("Cancel");
  account_.set_text("Account");
  save_.set_text("Save Draft");
  delete_.set_text("Delete");
  task_button_.set_text("Add Task");
  event_button_.set_text("Add to Calendar");

  folders_.on_selection_changed({&Email::on_folder, this});
  list_.on_selection_changed({&Email::on_pick, this});
  new_.on_click({&Email::on_new, this});
  reply_.on_click({&Email::on_reply, this});
  forward_.on_click({&Email::on_forward, this});
  send_.on_click({&Email::on_send, this});
  receive_.on_click({&Email::on_receive, this});
  cancel_.on_click({&Email::on_cancel, this});
  account_.on_click({&Email::on_account, this});
  account_dialog_.on_result({&Email::on_account_result, this});
  save_.on_click({&Email::on_save, this});
  delete_.on_click({&Email::on_delete, this});
  task_button_.on_click({&Email::on_task, this});
  event_button_.on_click({&Email::on_event, this});
  from_.on_changed({&Email::on_message_changed, this});
  to_.on_changed({&Email::on_message_changed, this});
  cc_.on_changed({&Email::on_message_changed, this});
  subject_.on_changed({&Email::on_message_changed, this});
  body_.on_changed({&Email::on_message_changed, this});
  ask_.on_result({&Email::on_answer, this});

  menu_read_ = menu_.add_item("Mark Read", {&Email::on_read, this});
  menu_star_ = menu_.add_item("Star", {&Email::on_star, this});
  menu_.add_separator();
  menu_task_ = menu_.add_item("Add Task", {&Email::on_task, this});
  menu_event_ = menu_.add_item("Add to Calendar", {&Email::on_event, this});
  menu_.add_separator();
  menu_restore_ = menu_.add_item("Restore", {&Email::on_restore, this});
  menu_delete_ = menu_.add_item("Delete", {&Email::on_delete, this});
  menu_.on_opening(Handler::immediate(&Email::on_menu_opening, this));
  list_.set_context_menu(&menu_);

  Control* const parts[] = {&folder_label_, &folders_, &list_label_, &list_, &from_label_, &from_, &to_label_, &to_, &cc_label_, &cc_,
                            &subject_label_, &subject_, &task_label_, &task_bucket_, &task_button_, &event_button_, &meeting_label_,
                            &meeting_date_, &at_label_, &hour_, &colon_label_, &minute_, &length_label_, &length_, &remind_label_, &remind_,
                            &body_label_, &body_, &new_, &reply_, &forward_, &send_, &receive_, &cancel_, &account_, &save_, &delete_, &status_};
  for (Control* part : parts) add(part);
  clear_form();
  update_buttons();
}

Email::~Email() { stop_work(); }

void Email::stop_work() {
  __atomic_store_n(&cancel_requested_, true, __ATOMIC_RELEASE);
  worker_.stop();
}

void Email::set_store(EmailStore* store) {
  UiGuard lock(this);
  store_ = store;
  if (store_) store_->account(&mail_account_);
  refresh();
}

void Email::set_transport(network::mail::IMailTransport* transport) {
  UiGuard lock(this);
  transport_ = transport;
  update_buttons();
}

void Email::set_account(const network::mail::MailAccount& account) {
  UiGuard lock(this);
  mail_account_.copy_from(account);
  if (store_) store_->set_account(account);
  update_buttons();
}

void Email::set_todo_store(TodoStore* store) {
  UiGuard lock(this);
  todo_ = store;
  update_buttons();
}

void Email::set_calendar_store(CalendarStore* store) {
  UiGuard lock(this);
  calendar_ = store;
  update_buttons();
}

void Email::set_time_source(TimeSource source, void* context) {
  UiGuard lock(this);
  time_ = source;
  time_context_ = context;
  go_to_today();
}

int64_t Email::now_minutes() const { return time_ ? time_(time_context_) : -1; }

void Email::go_to_today() {
  const int64_t now = now_minutes();
  if (now > 0) meeting_date_.set_date(date_from_days(day_of(now)));
}

MailFolder Email::folder() const {
  const int32_t index = folders_.selected_item();
  return index >= 0 && index < static_cast<int32_t>(kMailFolderCount) ? static_cast<MailFolder>(index) : MailFolder::Inbox;
}

uint32_t Email::selected_id() const {
  const int32_t index = list_.selected_item();
  return index >= 0 && static_cast<uint64_t>(index) < messages_.count() ? messages_[static_cast<uint64_t>(index)].id : 0;
}

void Email::clear_form() {
  quiet_ = true;
  from_.set_text("");
  to_.set_text("");
  cc_.set_text("");
  subject_.set_text("");
  body_.set_read_only(true);
  body_.set_text("");
  quiet_ = false;
  composing_ = false;
  dirty_ = false;
  draft_id_ = 0;
}

void Email::load_form(const EmailStore::Message* message) {
  quiet_ = true;
  if (!message) {
    from_.set_text("");
    to_.set_text("");
    cc_.set_text("");
    subject_.set_text("");
    body_.set_text("");
    body_.set_read_only(true);
  } else {
    from_.set_text(message->from.view());
    to_.set_text(message->to.view());
    cc_.set_text(message->cc.view());
    subject_.set_text(message->subject.view());
    body_.set_text(message->body.view());
    body_.set_read_only(!composing_);
    body_.mark_saved();
  }
  quiet_ = false;
  dirty_ = false;
}

void Email::update_buttons() {
  const bool have_store = store_ != nullptr;
  const bool working = busy();
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  const bool chosen = id != 0 && store_ && store_->get(id, &message);
  const bool written = composing_ && (!from_.text().empty() || !to_.text().empty() || !cc_.text().empty() || !subject_.text().empty() || !body_.text().empty());
  const bool can_send = have_store && composing_ && !to_.text().empty() && !working;
  const bool can_save = have_store && composing_ && written && !working;
  new_.set_enabled(have_store && !working);
  reply_.set_enabled(chosen && !composing_ && !working);
  forward_.set_enabled(chosen && !composing_ && !working);
  send_.set_enabled(can_send);
  receive_.set_enabled(have_store && !working);
  cancel_.set_enabled(working && !__atomic_load_n(&cancel_requested_, __ATOMIC_ACQUIRE));
  account_.set_enabled(!working);
  save_.set_enabled(can_save);
  delete_.set_enabled(chosen && !working);
  task_button_.set_enabled(chosen && todo_ != nullptr && message.task_id == 0 && !working);
  event_button_.set_enabled(chosen && calendar_ != nullptr && message.event_id == 0 && !working);
  send_.set_default(can_send);
  save_.set_default(!can_send && can_save);
  new_.set_default(false);
  cancel_.set_default(false);
}

void Email::set_sending_fields(bool locked) {
  from_.set_read_only(locked);
  to_.set_read_only(locked);
  cc_.set_read_only(locked);
  subject_.set_read_only(locked);
  body_.set_read_only(locked || !composing_);
}

void Email::refresh() {
  UiGuard lock(this);
  const uint32_t chosen = selected_id();
  messages_.clear();
  list_.clear_items();
  if (store_) {
    store_->messages(folder(), &messages_);
    for (const EmailStore::Message& message : messages_) {
      String subject(allocator()), date(allocator());
      if (!subject.assign(message.subject.empty() ? StringView("(no subject)") : message.subject.view())) continue;
      format_minutes(message.sent_at, &date);
      const StringView cells[3] = {message.from.view(), subject.view(), date.view()};
      list_.add_item(cells, 3, ItemIcon::File);
    }
  }
  int32_t again = -1;
  for (uint64_t i = 0; i < messages_.count(); ++i)
    if (messages_[i].id == chosen) again = static_cast<int32_t>(i);
  quiet_ = true;
  list_.select_item(again);
  quiet_ = false;
  if (!composing_ && again < 0) clear_form();
  update_buttons();
}

void Email::select_folder(MailFolder target) {
  UiGuard lock(this);
  const int32_t index = static_cast<int32_t>(target);
  if (index < 0 || index >= static_cast<int32_t>(kMailFolderCount)) return;
  if (folders_.selected_item() != index) {
    quiet_ = true;
    folders_.select_item(index);
    quiet_ = false;
  }
  composing_ = false;
  clear_form();
  refresh();
}

void Email::select_message(int32_t index) {
  UiGuard lock(this);
  if (index < 0 || static_cast<uint64_t>(index) >= messages_.count()) {
    if (!composing_) clear_form();
    update_buttons();
    return;
  }
  EmailStore::Message message(allocator());
  if (!store_ || !store_->get(messages_[static_cast<uint64_t>(index)].id, &message)) return;
  if (list_.selected_item() != index) {
    quiet_ = true;
    list_.select_item(index);
    quiet_ = false;
  }
  composing_ = message.folder == MailFolder::Drafts;
  draft_id_ = message.id;
  load_form(&message);
  if (!message.read && message.folder != MailFolder::Drafts) {
    if (store_->set_read(message.id, true)) messages_[static_cast<uint64_t>(index)].read = true;
  }
  update_buttons();
}

bool Email::new_message() {
  UiGuard lock(this);
  if (!store_) {
    say("The mail cannot be used because no disk is ready.");
    return false;
  }
  if (composing_ && dirty_) {
    if (!save_draft()) return false;
  }
  clear_form();
  composing_ = true;
  dirty_ = false;
  draft_id_ = 0;
  body_.set_read_only(false);
  quiet_ = true;
  list_.select_item(-1);
  quiet_ = false;
  update_buttons();
  if (Window* w = window()) w->set_focus(&to_);
  say("Write the message, then choose Send.");
  return true;
}

bool Email::reply() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message)) {
    say("Choose a message to reply to.");
    return false;
  }
  clear_form();
  composing_ = true;
  dirty_ = true;
  draft_id_ = 0;
  quiet_ = true;
  to_.set_text(message.from.view());
  String subject(allocator()), body(allocator());
  if (!starts_with_ignore_case(message.subject.view(), "Re:")) subject.assign("Re: ");
  subject.append(message.subject.view());
  subject_.set_text(subject.view());
  build_quote(message, false, &body);
  body_.set_text(body.view());
  body_.set_read_only(false);
  list_.select_item(-1);
  quiet_ = false;
  update_buttons();
  if (Window* w = window()) w->set_focus(&body_);
  say("Write the reply, then choose Send.");
  return true;
}

bool Email::forward() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message)) {
    say("Choose a message to forward.");
    return false;
  }
  clear_form();
  composing_ = true;
  dirty_ = true;
  draft_id_ = 0;
  quiet_ = true;
  String subject(allocator()), body(allocator());
  if (!starts_with_ignore_case(message.subject.view(), "Fwd:")) subject.assign("Fwd: ");
  subject.append(message.subject.view());
  subject_.set_text(subject.view());
  build_quote(message, true, &body);
  body_.set_text(body.view());
  body_.set_read_only(false);
  list_.select_item(-1);
  quiet_ = false;
  update_buttons();
  if (Window* w = window()) w->set_focus(&to_);
  say("Write who it goes to, then choose Send.");
  return true;
}

bool Email::send_message() {
  {
    UiGuard lock(this);
    if (!store_) {
      say("The mail cannot be used because no disk is ready.");
      return false;
    }
    if (busy()) {
      say("Wait for the mail server to answer.");
      return false;
    }
    if (!composing_) {
      say("Choose New to write a message.");
      return false;
    }
    if (to_.text().empty()) {
      say("Write who the message goes to, then choose Send.");
      return false;
    }
    if (store_) store_->account(&mail_account_);
    if (!transport_ || !mail_account_.has_outgoing()) {
      say(mail_account_.incoming_protocol == network::mail::MailProtocol::Exchange
              ? "Choose Account and set the Exchange server before sending."
              : "Choose Account and set the SMTP server before sending.");
      return false;
    }
    if (!job_account_.copy_from(mail_account_) ||
        !job_outgoing_.from.assign(from_.text().empty() ? mail_account_.address.view() : from_.text()) || !job_outgoing_.to.assign(to_.text()) ||
        !job_outgoing_.cc.assign(cc_.text()) || !job_outgoing_.subject.assign(subject_.text()) || !job_outgoing_.body.assign(body_.text())) {
      say("The message could not be sent: out of memory.");
      return false;
    }
    job_transport_ = transport_;
    job_draft_id_ = draft_id_;
    __atomic_store_n(&cancel_requested_, false, __ATOMIC_RELAXED);
    __atomic_store_n(&send_result_, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&sending_, true, __ATOMIC_RELEASE);
    set_sending_fields(true);
    say("Sending...");
    update_buttons();
  }
  if (!worker_.post({&Email::run_send, this}, *this, false)) {
    UiGuard lock(this);
    __atomic_store_n(&sending_, false, __ATOMIC_RELEASE);
    __atomic_store_n(&send_result_, 2u, __ATOMIC_RELEASE);
    set_sending_fields(false);
    say("The message could not be sent: the mail worker is not ready.");
    update_buttons();
    return false;
  }
  return __atomic_load_n(&send_result_, __ATOMIC_ACQUIRE) != 2;
}

// On the worker thread: the network call, then the store and the window under the UI lock.
bool Email::job_cancelled(void* self) { return __atomic_load_n(&static_cast<Email*>(self)->cancel_requested_, __ATOMIC_ACQUIRE); }

void Email::run_send(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  String error(e->allocator());
  const bool ok = e->job_transport_ && e->job_transport_->send(e->job_account_, e->job_outgoing_, &error, &Email::job_cancelled, e);
  UiGuard lock(e);
  e->finish_send(ok, error);
}

void Email::finish_send(bool ok, const String& error) {
  if (!ok) {
    const bool cancelled = __atomic_load_n(&cancel_requested_, __ATOMIC_ACQUIRE);
    if (cancelled) {
      say("The send was cancelled.");
    } else {
      String line(allocator());
      format_message(&line, "The message was not sent: %1", error.view().empty() ? StringView("the mail server did not take it.") : error.view());
      say(line.view());
    }
    __atomic_store_n(&sending_, false, __ATOMIC_RELEASE);
    __atomic_store_n(&send_result_, 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&cancel_requested_, false, __ATOMIC_RELEASE);
    set_sending_fields(false);
    update_buttons();
    return;
  }
  const int64_t now = now_minutes();
  const int64_t sent_at = now > 0 ? now : 0;
  uint32_t id = job_draft_id_;
  if (id != 0) {
    EmailStore::Message draft(allocator());
    if (!store_ || !store_->get(id, &draft) || draft.folder != MailFolder::Drafts) id = 0;
  }
  bool saved = true;
  if (id != 0) {
    saved = store_->update(id, job_outgoing_.from.view(), job_outgoing_.to.view(), job_outgoing_.cc.view(), job_outgoing_.subject.view(),
                           job_outgoing_.body.view()) &&
            store_->mark_sent(id, sent_at);
  } else if (store_) {
    id = store_->add(MailFolder::Sent, job_outgoing_.from.view(), job_outgoing_.to.view(), job_outgoing_.cc.view(), job_outgoing_.subject.view(),
                     job_outgoing_.body.view(), sent_at, true);
    saved = id != 0;
  } else {
    saved = false;
  }
  composing_ = false;
  dirty_ = false;
  draft_id_ = 0;
  clear_form();
  __atomic_store_n(&sending_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&send_result_, 1u, __ATOMIC_RELEASE);
  __atomic_store_n(&cancel_requested_, false, __ATOMIC_RELEASE);
  set_sending_fields(false);
  refresh();
  say(saved ? "Message sent." : "Message sent, but it could not be saved in Sent.");
}

bool Email::receive_mail() {
  {
    UiGuard lock(this);
    if (!store_) {
      say("The mail cannot be used because no disk is ready.");
      return false;
    }
    if (busy()) {
      say("Wait for the mail server to answer.");
      return false;
    }
    if (store_) store_->account(&mail_account_);
    if (!transport_ || !mail_account_.has_incoming()) {
      say("Choose Account and set the incoming server before receiving.");
      return false;
    }
    if (!job_account_.copy_from(mail_account_)) {
      say("The mail was not received: out of memory.");
      return false;
    }
    job_transport_ = transport_;
    __atomic_store_n(&cancel_requested_, false, __ATOMIC_RELAXED);
    __atomic_store_n(&receive_result_, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&receiving_, true, __ATOMIC_RELEASE);
    say("Receiving...");
    update_buttons();
  }
  if (!worker_.post({&Email::run_receive, this}, *this, false)) {
    UiGuard lock(this);
    __atomic_store_n(&receiving_, false, __ATOMIC_RELEASE);
    __atomic_store_n(&receive_result_, 2u, __ATOMIC_RELEASE);
    say("The mail was not received: the mail worker is not ready.");
    update_buttons();
    return false;
  }
  return __atomic_load_n(&receive_result_, __ATOMIC_ACQUIRE) != 2;
}

void Email::run_receive(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  List<network::mail::IncomingMail> incoming(e->allocator());
  String error(e->allocator());
  const bool ok = e->job_transport_ && e->job_transport_->receive(e->job_account_, &incoming, &error, &Email::job_cancelled, e);
  UiGuard lock(e);
  e->finish_receive(ok, incoming, error);
}

void Email::finish_receive(bool ok, const List<network::mail::IncomingMail>& incoming, const String& error) {
  if (!ok) {
    const bool cancelled = __atomic_load_n(&cancel_requested_, __ATOMIC_ACQUIRE);
    if (cancelled) {
      say("The receive was cancelled.");
    } else {
      String line(allocator());
      format_message(&line, "The mail was not received: %1", error.view().empty() ? StringView("the mail server did not answer.") : error.view());
      say(line.view());
    }
    __atomic_store_n(&receiving_, false, __ATOMIC_RELEASE);
    __atomic_store_n(&receive_result_, 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&cancel_requested_, false, __ATOMIC_RELEASE);
    update_buttons();
    return;
  }
  const int64_t now = now_minutes();
  const int64_t sent_at = now > 0 ? now : 0;
  uint32_t added = 0;
  for (const network::mail::IncomingMail& message : incoming) {
    if (!message.remote_id.empty() && store_->has_remote_id(message.remote_id.view())) continue;
    if (store_->add_received(MailFolder::Inbox, message.from.view(), message.to.view(), message.cc.view(), message.subject.view(),
                             message.body.view(), sent_at, message.read, message.remote_id.view()))
      ++added;
  }
  __atomic_store_n(&receiving_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&receive_result_, 1u, __ATOMIC_RELEASE);
  __atomic_store_n(&cancel_requested_, false, __ATOMIC_RELEASE);
  refresh();
  String line(allocator());
  if (added == 0) say(incoming.count() == 0 ? "No messages to receive." : "No new messages.");
  else {
    line.assign("Received ");
    line.append_uint(added);
    line.append(added == 1 ? " message." : " messages.");
    say(line.view());
  }
}

bool Email::cancel_work() {
  UiGuard lock(this);
  if (!busy()) {
    say("There is nothing to cancel.");
    return false;
  }
  if (__atomic_load_n(&cancel_requested_, __ATOMIC_ACQUIRE)) return true;
  __atomic_store_n(&cancel_requested_, true, __ATOMIC_RELEASE);
  say("Cancelling...");
  update_buttons();
  return true;
}

bool Email::configure_account() {
  UiGuard lock(this);
  if (store_) store_->account(&mail_account_);
  WindowManager* m = manager();
  if (!m) return false;
  if (!account_dialog_.open(*m, mail_account_)) {
    say("The account settings could not be opened.");
    return false;
  }
  return true;
}

bool Email::save_draft() {
  UiGuard lock(this);
  if (!store_) {
    say("The mail cannot be used because no disk is ready.");
    return false;
  }
  if (!composing_) {
    say("Choose New to write a message.");
    return false;
  }
  if (from_.text().empty() && to_.text().empty() && cc_.text().empty() && subject_.text().empty() && body_.text().empty()) {
    say("Write something before saving the draft.");
    return false;
  }
  const int64_t now = now_minutes();
  const int64_t saved_at = now > 0 ? now : 0;
  uint32_t id = draft_id_;
  if (id != 0) {
    EmailStore::Message draft(allocator());
    if (!store_->get(id, &draft) || draft.folder != MailFolder::Drafts) id = 0;
  }
  if (id != 0) {
    if (!store_->update(id, from_.text(), to_.text(), cc_.text(), subject_.text(), body_.text())) {
      say("The draft could not be saved. The disk may be full.");
      return false;
    }
  } else {
    id = store_->add(MailFolder::Drafts, from_.text(), to_.text(), cc_.text(), subject_.text(), body_.text(), saved_at, true);
    if (!id) {
      say("The draft could not be saved. The disk may be full.");
      return false;
    }
    draft_id_ = id;
  }
  dirty_ = false;
  update_buttons();
  say("Saved in Drafts.");
  return true;
}

bool Email::delete_message() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message)) {
    say("Choose a message first.");
    return false;
  }
  const bool forever = message.folder == MailFolder::Trash;
  const bool ok = forever ? store_->remove(id) : store_->set_folder(id, MailFolder::Trash);
  if (!ok) {
    say("The message could not be deleted. The disk may be full.");
    return false;
  }
  if (draft_id_ == id || composing_) {
    composing_ = false;
    clear_form();
  }
  refresh();
  say(forever ? "Deleted." : "Moved to Trash.");
  return true;
}

bool Email::ask_delete() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  WindowManager* m = manager();
  if (!m || !store_ || !id || !store_->get(id, &message)) return false;
  String name(allocator()), line(allocator());
  const StringView title = message.subject.view();
  if (title.size() > kQuoted) {
    uint64_t cut = kQuoted;
    while (cut > 0 && (static_cast<uint8_t>(title[cut]) & 0xC0) == 0x80) --cut;
    if (!name.assign(title.first(cut)) || !name.append("...")) [[unlikely]] return false;
  } else if (!name.assign(title.empty() ? StringView("(no subject)") : title)) [[unlikely]] {
    return false;
  }
  const bool forever = message.folder == MailFolder::Trash;
  const StringView pattern = forever ? StringView("Delete \"%1\"?") : StringView("Move \"%1\" to Trash?");
  if (!format_message(&line, pattern, name.view())) return false;
  ask_.set_texts(this->title(), line.view(), forever ? "A deleted message cannot be brought back." : "It can be brought back from Trash.", "Delete", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  return ask_.show(*m);
}

void Email::on_answer(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  UiGuard lock(e);
  if (e->ask_.accepted()) e->delete_message();
}

bool Email::restore_message() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message) || message.folder != MailFolder::Trash) {
    say("Choose a message in Trash first.");
    return false;
  }
  if (!store_->set_folder(id, MailFolder::Inbox)) {
    say("The message could not be restored. The disk may be full.");
    return false;
  }
  refresh();
  say("Moved back to Inbox.");
  return true;
}

bool Email::toggle_read() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message)) {
    say("Choose a message first.");
    return false;
  }
  const bool read = !message.read;
  if (!store_->set_read(id, read)) {
    say("The change could not be saved. The disk may be full.");
    return false;
  }
  for (EmailStore::Message& shown : messages_)
    if (shown.id == id) shown.read = read;
  update_buttons();
  say(read ? "Marked read." : "Marked unread.");
  return true;
}

bool Email::toggle_star() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message)) {
    say("Choose a message first.");
    return false;
  }
  const bool starred = !message.starred;
  if (!store_->set_starred(id, starred)) {
    say("The change could not be saved. The disk may be full.");
    return false;
  }
  say(starred ? "Starred." : "Not starred.");
  return true;
}

bool Email::make_title(const EmailStore::Message& message, String* out) const {
  out->clear();
  if (!message.subject.empty()) return out->assign(message.subject.view());
  if (!message.body.empty()) {
    const uint64_t end = message.body.view().find('\n');
    return out->assign(end == StringView::npos ? message.body.view() : message.body.view().first(end));
  }
  return out->assign("Email");
}

bool Email::build_quote(const EmailStore::Message& message, bool forward, String* out) const {
  out->clear();
  if (forward) {
    if (!out->append("-------- Forwarded message --------\nFrom: ") || !out->append(message.from.view()) || !out->append("\nTo: ") ||
        !out->append(message.to.view()) || !out->append("\nSubject: ") || !out->append(message.subject.view()) || !out->append("\n\n"))
      return false;
    return out->append(message.body.view());
  }
  const StringView text = message.body.view();
  uint64_t at = 0;
  while (at <= text.size()) {
    const uint64_t end = text.find('\n', at);
    const StringView line = end == StringView::npos ? text.substr(at) : text.substr(at, end - at);
    if (!out->append("> ") || !out->append(line)) return false;
    if (end == StringView::npos) break;
    if (!out->push_back('\n')) return false;
    at = end + 1;
  }
  return true;
}

bool Email::create_task() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message)) {
    say("Choose a message first.");
    return false;
  }
  if (!todo_) {
    say("The to-do list cannot be used.");
    return false;
  }
  if (message.task_id != 0) {
    say("A task was already made from this message.");
    return false;
  }
  String title(allocator());
  if (!make_title(message, &title)) return false;
  const int32_t index = task_bucket_.selected_index();
  const Bucket bucket = index >= 0 && index < static_cast<int32_t>(kBucketCount) ? static_cast<Bucket>(index) : Bucket::Today;
  const uint32_t task = todo_->add(bucket, title.view());
  if (!task) {
    say("The task could not be saved. The disk may be full.");
    return false;
  }
  if (!store_->set_task(id, task)) {
    todo_->remove(task);
    say("The task could not be linked to the message.");
    return false;
  }
  refresh();
  String line(allocator());
  format_message(&line, "Added \"%1\" to %2.", title.view(), StringView(bucket_name(bucket)));
  say(line.view());
  return true;
}

bool Email::add_to_calendar() {
  UiGuard lock(this);
  const uint32_t id = selected_id();
  EmailStore::Message message(allocator());
  if (!store_ || !id || !store_->get(id, &message)) {
    say("Choose a message first.");
    return false;
  }
  if (!calendar_) {
    say("The calendar cannot be used.");
    return false;
  }
  if (message.event_id != 0) {
    say("An appointment was already made from this message.");
    return false;
  }
  String title(allocator());
  if (!make_title(message, &title)) return false;
  const int64_t start = local_minutes(meeting_date_.date(), hour_.value(), minute_.value());
  const uint32_t minutes = length_.value() > 0 ? static_cast<uint32_t>(length_.value()) : 60;
  const uint32_t remind = remind_.value() > 0 ? static_cast<uint32_t>(remind_.value()) : 0;
  const uint32_t event = calendar_->add(start, minutes, remind, title.view(), Recurrence());
  if (!event) {
    say("The appointment could not be saved. Choose a later date.");
    return false;
  }
  if (!store_->set_event(id, event)) {
    calendar_->remove(event);
    say("The appointment could not be linked to the message.");
    return false;
  }
  refresh();
  say("Added to the calendar.");
  return true;
}

void Email::on_folder(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  UiGuard lock(e);
  if (e->quiet_) return;
  e->composing_ = false;
  e->clear_form();
  e->refresh();
}
void Email::on_pick(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  UiGuard lock(e);
  if (e->quiet_) return;
  e->select_message(e->list_.selected_item());
}
void Email::on_new(void* self, Control&) { static_cast<Email*>(self)->new_message(); }
void Email::on_reply(void* self, Control&) { static_cast<Email*>(self)->reply(); }
void Email::on_forward(void* self, Control&) { static_cast<Email*>(self)->forward(); }
void Email::on_send(void* self, Control&) { static_cast<Email*>(self)->send_message(); }
void Email::on_receive(void* self, Control&) { static_cast<Email*>(self)->receive_mail(); }
void Email::on_cancel(void* self, Control&) { static_cast<Email*>(self)->cancel_work(); }
void Email::on_account(void* self, Control&) { static_cast<Email*>(self)->configure_account(); }
void Email::on_account_result(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  UiGuard lock(e);
  if (!e->account_dialog_.accepted()) return;
  const network::mail::MailAccount& chosen = e->account_dialog_.account();
  e->mail_account_.copy_from(chosen);
  if (e->store_ && !e->store_->set_account(chosen)) {
    e->say("The account settings could not be saved.");
    return;
  }
  e->say("Mail account saved.");
  e->update_buttons();
}
void Email::on_save(void* self, Control&) { static_cast<Email*>(self)->save_draft(); }
void Email::on_delete(void* self, Control&) { static_cast<Email*>(self)->ask_delete(); }
void Email::on_restore(void* self, Control&) { static_cast<Email*>(self)->restore_message(); }
void Email::on_read(void* self, Control&) { static_cast<Email*>(self)->toggle_read(); }
void Email::on_star(void* self, Control&) { static_cast<Email*>(self)->toggle_star(); }
void Email::on_task(void* self, Control&) { static_cast<Email*>(self)->create_task(); }
void Email::on_event(void* self, Control&) { static_cast<Email*>(self)->add_to_calendar(); }

void Email::on_message_changed(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  UiGuard lock(e);
  if (e->quiet_) return;
  if (e->composing_) e->dirty_ = true;
  e->update_buttons();
}

void Email::on_menu_opening(void* self, Control&) {
  auto* e = static_cast<Email*>(self);
  const uint32_t id = e->selected_id();
  EmailStore::Message message(e->allocator());
  const bool chosen = id != 0 && e->store_ && e->store_->get(id, &message);
  e->menu_read_->text.assign(chosen && !message.read ? "Mark Read" : "Mark Unread");
  e->menu_read_->set_enabled(chosen);
  e->menu_star_->text.assign(chosen && !message.starred ? "Star" : "Unstar");
  e->menu_star_->set_enabled(chosen);
  e->menu_task_->set_enabled(chosen && e->todo_ != nullptr && message.task_id == 0);
  e->menu_event_->set_enabled(chosen && e->calendar_ != nullptr && message.event_id == 0);
  e->menu_restore_->set_enabled(chosen && message.folder == MailFolder::Trash);
  e->menu_delete_->text.assign(chosen && message.folder == MailFolder::Trash ? "Delete" : "Move to Trash");
  e->menu_delete_->set_enabled(chosen);
}

bool Email::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  const bool plain = !(args.modifiers & (hardware::modifier::kControl | hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt));
  if (plain && args.usage == key::kDelete && list_.focused() && selected_id()) {
    ask_delete();
    return true;
  }
  if (plain && (args.usage == key::kEnter || args.usage == key::kKeypadEnter)) {
    if (send_.is_default()) send_.click();
    else if (save_.is_default()) save_.click();
    else return Frame::on_key(args);
    return true;
  }
  return Frame::on_key(args);
}

void Email::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t left = area.x, top = area.y, width = static_cast<int32_t>(area.width), height = static_cast<int32_t>(area.height);
  place(folder_label_, rect(left, top, kFolderWidth, kLabelHeight));
  const int32_t folder_height = height - kLabelHeight - 2 - kLabelHeight - kGap;
  place(folders_, rect(left, top + kLabelHeight + 2, kFolderWidth, folder_height > 80 ? folder_height : 80));

  const int32_t x = left + kFolderWidth + kGap;
  const int32_t w = width - kFolderWidth - kGap;
  int32_t y = top;
  place(list_label_, rect(x, y, w, kLabelHeight));
  y += kLabelHeight + 2;

  // The buttons are as wide as their texts need, with the same gap between them.
  int32_t bx = x;
  Button* const toolbar[] = {&new_, &reply_, &forward_, &send_, &receive_, &cancel_, &account_, &save_, &delete_};
  for (Button* button : toolbar) {
    const int32_t bw = button == &forward_ ? 76 : button == &receive_ ? 72 : button == &account_ ? 76 : button == &save_ ? 96 : button == &delete_ ? 72 : 64;
    place(*button, rect(bx, y, bw, kCommandHeight));
    bx += bw + kGap;
  }
  y += kCommandHeight + kGap;

  place(list_, rect(x, y, w, kListHeight));
  y += kListHeight + kGap;

  const int32_t label = 64;
  place(from_label_, rect(x, y, label, kRowHeight));
  place(from_, rect(x + label, y, w - label, kRowHeight));
  y += kRowHeight + 4;
  place(to_label_, rect(x, y, label, kRowHeight));
  place(to_, rect(x + label, y, w - label, kRowHeight));
  y += kRowHeight + 4;
  place(cc_label_, rect(x, y, label, kRowHeight));
  place(cc_, rect(x + label, y, w - label, kRowHeight));
  y += kRowHeight + 4;
  place(subject_label_, rect(x, y, label, kRowHeight));
  place(subject_, rect(x + label, y, w - label, kRowHeight));
  y += kRowHeight + 4;

  // The task and the calendar appointment made from the message are set up next to their commands.
  place(task_label_, rect(x, y, 80, kRowHeight));
  place(task_bucket_, rect(x + 80, y, 140, kRowHeight));
  place(task_button_, rect(x + 80 + 140 + kGap, y, 84, kCommandHeight));
  int32_t ex = x + 80 + 140 + kGap + 84 + kGap;
  place(event_button_, rect(ex, y, 128, kCommandHeight));
  y += kRowHeight + 4;

  place(meeting_label_, rect(x, y, 90, kRowHeight));
  place(meeting_date_, rect(x + 90, y, 130, kRowHeight));
  int32_t mx = x + 90 + 130 + kGap;
  place(at_label_, rect(mx, y, 28, kRowHeight));
  place(hour_, rect(mx + 28, y, 56, kRowHeight));
  place(colon_label_, rect(mx + 28 + 56, y, 10, kRowHeight));
  place(minute_, rect(mx + 28 + 56 + 10, y, 56, kRowHeight));
  mx += 28 + 56 + 10 + 56 + kGap;
  place(length_label_, rect(mx, y, 52, kRowHeight));
  place(length_, rect(mx + 52, y, 64, kRowHeight));
  mx += 52 + 64 + kGap;
  place(remind_label_, rect(mx, y, 56, kRowHeight));
  place(remind_, rect(mx + 56, y, 64, kRowHeight));
  y += kRowHeight + 4;

  place(body_label_, rect(x, y, w, kLabelHeight));
  y += kLabelHeight + 2;
  const int32_t body_height = top + height - y - kLabelHeight - kGap;
  place(body_, rect(x, y, w, body_height > 60 ? body_height : 60));
  place(status_, rect(left, top + height - kLabelHeight, width, kLabelHeight));
}

}  // namespace desktop
