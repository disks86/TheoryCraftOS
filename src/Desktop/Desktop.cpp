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

#include "Desktop/Desktop.hpp"
#include "Desktop/Format.hpp"
#include "Executable/ExecutableKind.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

Desktop::Desktop(allocators::IAllocator& allocator, graphics::IRenderer2D& renderer, hardware::IKeyboard* keyboard,
                 hardware::IMouse* mouse)
    : allocator_(allocator),
      window_(allocator, renderer, theme_, renderer.extent()),
      input_(window_, keyboard, mouse),
      render_loop_(window_),
      surface_(allocator),
      taskbar_(allocator),
      start_(allocator),
      gap_left_(allocator),
      gap_right_(allocator),
      windows_(allocator),
      switcher_(allocator, windows_),
      tray_(allocator),
      clock_(allocator),
      notify_button_(allocator),
      shutdown_dialog_(allocator),
      notice_dialog_(allocator),
      toasts_(allocator),
      file_dialog_(allocator),
      copy_progress_(allocator),
      color_dialog_(allocator),
      print_dialog_(allocator),
      explorer_(allocator),
      computer_manager_(allocator),
      computer_manager_confirm_dialog_(allocator),
      system_installer_(allocator),
      video_viewer_(allocator),
      win32_windows_(allocator),
      x11_windows_(allocator),
      wayland_windows_(allocator),
      remote_apps_(allocator),
      notepad_(allocator),
      paint_(allocator),
      model_editor_(allocator),
      audio_editor_(allocator),
      spreadsheet_(allocator),
      word_processor_(allocator),
      presenter_(allocator),
      video_editor_(allocator),
      pdf_viewer_(allocator),
      database_query_(allocator),
      cookie_jar_(allocator),
      local_storage_(allocator),
      page_hub_(allocator),
      cache_store_(allocator),
      service_workers_(allocator),
      web_browser_(allocator),
      permission_dialog_(allocator),
      web_notifications_(allocator, toasts_, permission_dialog_, windows_, service_workers_),
      rtc_audio_(allocator, web_notifications_),
      terminal_(allocator),
      calculator_(allocator),
      calendar_store_(UniquePointer<CalendarStore>::make(allocator, allocator, nullptr)),
      calendar_(allocator),
      todo_store_(UniquePointer<TodoStore>::make(allocator, allocator, nullptr)),
      todo_(allocator),
      email_store_(UniquePointer<EmailStore>::make(allocator, allocator, nullptr)),
      email_(allocator),
      transfer_sites_(UniquePointer<TransferSites>::make(allocator, allocator, nullptr)),
      transfer_(allocator),
      remote_(allocator),
      app_manager_(allocator),
      assistant_(allocator),
      maps_(allocator),
      bible_(allocator),
      knowledge_(allocator),
      education_(allocator),
      file_properties_(allocator),
      media_player_(allocator),
      graphics_test_(allocator),
      display_confirm_dialog_(allocator),
      display_settings_(allocator),
      network_properties_(allocator),
      wireless_properties_(allocator),
      device_properties_(allocator),
      bluetooth_properties_(allocator),
      about_(allocator),
      about_lines_{Label(allocator), Label(allocator), Label(allocator)},
      about_buttons_(allocator),
      about_ok_(allocator),
      notification_log_(allocator),
      vpn_connections_(allocator),
      tray_tip_(allocator),
      battery_icon_(allocator),
      battery_menu_(allocator),
      battery_settings_(allocator),
      battery_confirm_dialog_(allocator),
      extra_explorers_(allocator),
      extra_notepads_(allocator),
      extra_paints_(allocator),
      extra_model_editors_(allocator),
      extra_audio_editors_(allocator),
      extra_sheets_(allocator),
      extra_writers_(allocator),
      extra_presenters_(allocator),
      extra_video_editors_(allocator),
      extra_pdfs_(allocator),
      extra_queries_(allocator),
      extra_browsers_(allocator),
      extra_terminals_(allocator),
      extra_calculators_(allocator),
      extra_calendars_(allocator),
      extra_todos_(allocator),
      extra_emails_(allocator),
      extra_transfers_(allocator),
      extra_remotes_(allocator),
      hosts_(allocator),
      installed_apps_(allocator),
      listed_apps_(allocator),
      scanned_apps_(allocator) {
  // Taskbar: Start at the left, the clock in a sunken tray at the right, the window switcher in between.
  taskbar_.set_style(PanelStyle::Raised);
  taskbar_.set_dock(DockStyle::Bottom);
  taskbar_.set_size(0, kTaskbarHeight);
  taskbar_.set_padding(Insets::all(4));

  start_.set_text("Start");
  start_.set_dock(DockStyle::Left);
  start_.set_size(76, 0);
  start_.set_direction(MenuButton::Direction::Up);
  start_.set_menu_min_width(200);
  start_.set_searchable(true);
  start_.menu().add_item("File Explorer", {&Desktop::on_explorer, this});
  start_.menu().add_item("Computer Manager", {&Desktop::on_computer_manager, this});
  start_.menu().add_item("Text Editor", {&Desktop::on_text_editor, this});
  start_.menu().add_item("Word Processor", {&Desktop::on_word_processor, this});
  start_.menu().add_item("Presenter", {&Desktop::on_presenter, this});
  start_.menu().add_item("Video Editor", {&Desktop::on_video_editor, this});
  start_.menu().add_item("Audio Editor", {&Desktop::on_audio_editor, this});
  start_.menu().add_item("PDF Viewer", {&Desktop::on_pdf_viewer, this});
  start_.menu().add_item("Spreadsheet", {&Desktop::on_spreadsheet, this});
  start_.menu().add_item("Database", {&Desktop::on_database_query, this});
  start_.menu().add_item("Web Browser", {&Desktop::on_web_browser, this});
  start_.menu().add_item("Terminal", {&Desktop::on_terminal, this});
  start_.menu().add_item("Calculator", {&Desktop::on_calculator, this});
  start_.menu().add_item("Email", {&Desktop::on_email, this});
  start_.menu().add_item("Calendar", {&Desktop::on_calendar, this});
  start_.menu().add_item("To-Do", {&Desktop::on_todo, this});
  start_.menu().add_item("File Transfer", {&Desktop::on_transfer_client, this});
  start_.menu().add_item("Remote Desktop", {&Desktop::on_remote_desktop, this});
  start_.menu().add_item("VPN Connections", {&Desktop::on_vpn_connections, this});
  start_.menu().add_item("App Manager", {&Desktop::on_app_manager, this});
  start_.menu().add_item("Assistant", {&Desktop::on_assistant, this});
  start_.menu().add_item("Maps", {&Desktop::on_maps, this});
  start_.menu().add_item("Bible", {&Desktop::on_bible, this});
  start_.menu().add_item("Knowledge Base", {&Desktop::on_knowledge, this});
  start_.menu().add_item("Education", {&Desktop::on_education, this});
  start_.menu().add_item("Paint", {&Desktop::on_paint, this});
  start_.menu().add_item("3D Editor", {&Desktop::on_model_editor, this});
  start_.menu().add_item("Media Player", {&Desktop::on_media_player, this});
  start_.menu().add_item("Video Viewer", {&Desktop::on_video_viewer, this});
  start_.menu().add_item("3D Test", {&Desktop::on_graphics_test, this});
  system_item_ = start_.menu().add_item("Notifications", {&Desktop::on_notifications, this});   // (the installed applications go before it)
  start_.menu().add_item("Install TheoryCraftOS...", {&Desktop::on_system_installer, this});
  start_.menu().add_item("About TheoryCraftOS", {&Desktop::on_about, this});   // (no ellipsis: it asks for nothing)
  start_.on_opening({&Desktop::on_start_opening, this});
  start_.on_closed({&Desktop::on_start_closed, this});
  start_.menu().add_separator();
  start_.menu().add_item("Shut Down...", {&Desktop::on_shut_down, this});

  gap_left_.set_style(PanelStyle::Transparent);
  gap_left_.set_dock(DockStyle::Left);
  gap_left_.set_size(6, 0);
  gap_right_.set_style(PanelStyle::Transparent);
  gap_right_.set_dock(DockStyle::Right);
  gap_right_.set_size(6, 0);

  tray_.set_style(PanelStyle::Sunken);
  tray_.set_dock(DockStyle::Right);
  tray_.set_size(180, 0);
  clock_.set_dock(DockStyle::Fill);
  clock_.set_text("--/--/---- --:-- --");
  // Missed notifications: a button with its name and their number, there only while there is something to look at (see update_notifications_button()).
  notify_button_.set_dock(DockStyle::Left);
  notify_button_.set_visible(false);
  notify_button_.on_click({&Desktop::on_notifications, this});
  tray_.add(&notify_button_);
  // The VPN's padlock, left of the clock (hidden until there is a VPN: set_vpn()).
  VpnTrayIcon& padlock = vpn_connections_.tray_icon();
  padlock.set_dock(DockStyle::Left);
  padlock.set_size(VpnTrayIcon::kWidth, 0);
  padlock.set_visible(false);
  padlock.on_hint_changed(Handler::immediate(&Desktop::on_vpn_hint, this));
  tray_.add(&padlock);
  // The battery, right of the padlock (hidden until there is one: set_battery()). Its menu is the battery's menu in the computer manager.
  battery_icon_.set_dock(DockStyle::Left);
  battery_icon_.set_size(BatteryTrayIcon::kWidth, 0);
  battery_icon_.set_visible(false);
  battery_icon_.on_hint_changed(Handler::immediate(&Desktop::on_battery_hint, this));
  battery_icon_.on_click({&Desktop::on_battery_settings, this});
  battery_menu_.add_item("Battery Settings", {&Desktop::on_battery_settings, this});
  battery_menu_.add_separator();
  battery_menu_.add_item("Properties", {&Desktop::on_battery_properties, this});
  battery_icon_.set_context_menu(&battery_menu_);
  tray_.add(&battery_icon_);
  // RemoteApp programs' notification icons, left of the padlock (each connection's hidden while it has none).
  remote_apps_.add_to_tray(tray_, Handler::immediate(&Desktop::on_remote_tray_hint, this));
  tray_.add(&clock_);   // Fill goes last

  switcher_.set_dock(DockStyle::Fill);

  taskbar_.add(&start_);
  taskbar_.add(&gap_left_);
  taskbar_.add(&tray_);
  taskbar_.add(&gap_right_);
  taskbar_.add(&switcher_);  // Fill goes last

  // The window manager fills the desktop surface: windows are stacked above the desktop, below the taskbar.
  windows_.set_dock(DockStyle::Fill);
  surface_.set_dock(DockStyle::Fill);
  surface_.add(&windows_);
  surface_.add(&toasts_);   // over the windows
  surface_.add(&tray_tip_);   // over everything
  vpn_connections_.set_window_manager(&windows_);
  remote_apps_.set_manager(&windows_, &toasts_);
  vpn_connections_.set_notices(&notice_dialog_);
  vpn_connections_.set_toasts(&toasts_);
  vpn_connections_.set_sign_in_browser(&Desktop::setup_sign_in_browser, &Desktop::unix_ms, this);

  // The title names what the question is about. Shutting down cannot be taken back (every running program ends), so the button that leaves everything
  // as it was is the default one: Enter and Escape both cancel, and Shut Down takes a deliberate choice (its access key, or Tab and Enter).
  shutdown_dialog_.set_texts("Shut Down TheoryCraftOS", "Shut down the computer now?", "Programs that are still running will be closed.", "Shut Down", "Cancel");
  shutdown_dialog_.set_default_choice(MessageDialog::Choice::Decline);
  shutdown_dialog_.on_result({&Desktop::on_shutdown_answer, this});

  media_player_.set_app_kind(kAppMedia);
  media_player_.set_notices(&notice_dialog_);
  media_player_.set_file_dialog(&file_dialog_);
  file_dialog_.set_notices(&notice_dialog_);
  file_dialog_.set_clock(&now_us_);
  setup_notepad(notepad_);
  setup_paint(paint_);
  setup_model_editor(model_editor_);
  setup_audio_editor(audio_editor_);
  setup_spreadsheet(spreadsheet_);
  setup_word_processor(word_processor_);
  setup_presenter(presenter_);
  setup_video_editor(video_editor_);
  setup_pdf_viewer(pdf_viewer_);
  setup_database_query(database_query_);
  setup_web_browser(web_browser_);
  service_workers_.set_host(&web_browser_.environment());
  setup_terminal(terminal_);
  setup_calculator(calculator_);
  setup_calendar(calendar_);
  setup_todo(todo_);
  setup_email(email_);
  setup_transfer_client(transfer_);
  setup_remote_desktop(remote_);
  app_manager_.set_app_kind(kAppAppManager);
  // (its questions too: what the assistant's tools must keep away from)
  for (Frame* f : {static_cast<Frame*>(&assistant_), static_cast<Frame*>(&assistant_.question()), static_cast<Frame*>(&assistant_.tool_question())}) f->set_app_kind(kAppAssistant);
  assistant_.set_applications(&assistant_applications_);
  maps_.set_app_kind(kAppMaps);
  maps_.question().set_app_kind(kAppMaps);
  maps_.area_dialog().set_app_kind(kAppMaps);
  maps_.set_clock(&now_us_);
  bible_.set_app_kind(kAppBible);
  bible_.set_clock(&now_us_);
  bible_.set_time_source(&Desktop::calendar_time, this);
  bible_.set_notices(&notice_dialog_);
  bible_.set_file_dialog(&file_dialog_);
  knowledge_.set_app_kind(kAppKnowledge);
  knowledge_.question().set_app_kind(kAppKnowledge);
  knowledge_.set_clock(&now_us_);
  knowledge_.set_notices(&notice_dialog_);
  knowledge_.set_file_dialog(&file_dialog_);
  knowledge_.set_can_open(&Desktop::can_show);
  knowledge_.on_open_file({&Desktop::on_knowledge_file, this});
  knowledge_.on_open_web({&Desktop::on_knowledge_web, this});
  knowledge_.reader().set_clock(&Desktop::unix_ms, this);
  education_.set_app_kind(kAppEducation);
  education_.question().set_app_kind(kAppEducation);
  education_.set_clock(&now_us_);
  education_.set_notices(&notice_dialog_);
  education_.set_file_dialog(&file_dialog_);
  education_.on_open_web({&Desktop::on_education_web, this});
  education_.reader().set_clock(&Desktop::unix_ms, this);
  setup_explorer(explorer_);
  copy_progress_.on_finished({&Desktop::on_copy_finished, this});
  file_properties_.set_notices(&notice_dialog_);
  file_properties_.on_changed({&Desktop::on_files_changed, this});   // (a rename applied in the property sheet: the explorers read the folder again)

  about_.set_title("About TheoryCraftOS");
  about_.set_bounds({140, 90, 400, 170});
  about_.set_padding(Insets::all(12));
  // A secondary frame: no task-bar entry, no minimize or maximize, a fixed size; OK is its default button, Escape closes it too.
  about_.set_minimize_enabled(false);
  about_.set_maximize_enabled(false);
  about_.set_resizable(false);
  about_.set_in_taskbar(false);
  about_.set_escape_closes(true);
  static const char* const kAbout[3] = {"TheoryCraftOS", "A minimal UEFI x86_64 operating system.",
                                        "Move, resize, minimize or maximize windows."};
  about_buttons_.set_style(PanelStyle::Transparent);
  about_buttons_.set_dock(DockStyle::Bottom);
  about_buttons_.set_size(0, 28);
  about_ok_.set_text("OK");
  about_ok_.set_dock(DockStyle::Right);
  about_ok_.set_size(90, 0);
  about_ok_.set_default(true);
  about_ok_.on_click(Handler::immediate(&Desktop::on_about_ok, this));
  about_buttons_.add(&about_ok_);
  about_.add(&about_buttons_);
  for (int i = 0; i < 3; ++i) {
    about_lines_[i].set_text(kAbout[i]);
    about_lines_[i].set_dock(DockStyle::Top);
    about_lines_[i].set_size(0, 22);
    about_.add(&about_lines_[i]);
  }

  // Docking order: the strip first, then what fills the rest.
  surface_.set_dock(DockStyle::Fill);
  window_.add(&taskbar_);
  window_.add(&surface_);
  window_.show_cursor(mouse != nullptr);
  display_settings_.set_applier(&Desktop::apply_changes_thunk, this);
  display_settings_.set_kept_handler([](void* self) { (void)static_cast<Desktop*>(self)->save_monitor_layout(); }, this);
  display_settings_.set_confirm_dialog(&display_confirm_dialog_);
  display_settings_.set_pauser(&Desktop::pause_drawing_thunk, this);
  display_settings_.set_notice_dialog(&notice_dialog_);
  preferences_.set_applier(&Desktop::on_preference_changed, this);
  computer_manager_.set_preferences(&preferences_);
  computer_manager_.on_open_display_settings({&Desktop::on_display_settings, this});
  computer_manager_.on_open_network_properties({&Desktop::on_network_properties, this});
  computer_manager_.on_open_wireless_properties({&Desktop::on_wireless_properties, this});
  computer_manager_.on_open_device_properties({&Desktop::on_device_properties, this});
  computer_manager_.on_open_bluetooth_properties({&Desktop::on_bluetooth_properties, this});
  computer_manager_.on_open_battery_settings({&Desktop::on_battery_settings, this});
  battery_settings_.set_confirm_dialog(&battery_confirm_dialog_);
  computer_manager_.set_notices(&notice_dialog_);   // (About Computer Manager)
  computer_manager_.set_confirm_dialog(&computer_manager_confirm_dialog_);   // (End a program)
  app_manager_.set_notices(&notice_dialog_);        // (About App Manager, and a job that failed)
  assistant_.set_notices(&notice_dialog_);          // (About Assistant)
  assistant_.set_file_dialog(&file_dialog_);        // (a model file of the user's own)
  maps_.set_notices(&notice_dialog_);
  maps_.set_file_dialog(&file_dialog_);             // (a map file of the user's own)
  // Properties in the print dialog: the property sheet of the printer chosen there. The print dialog is modal, so the sheet is shown modal on top of
  // it (a dialog may open one further dialog); a sheet that was open already is brought there.
  print_dialog_.on_printer_properties({[](void* self, Control&) {
                                         auto* d = static_cast<Desktop*>(self);
                                         d->window_.locked([&] {
                                           d->device_properties_.show_device(HardwareGroup::Printers, d->print_dialog_.printer_index());
                                           if (d->device_properties_.manager()) d->windows_.remove_window(&d->device_properties_);
                                           d->windows_.add_window(&d->device_properties_, /*modal=*/true);
                                         });
                                       },
                                       this});
  input_.set_confine(&Desktop::confine_pointer, this);
  input_.set_taps(&Desktop::tap_key, &Desktop::tap_mouse, this);
  window_.set_key_filter(&Desktop::on_shortcut, this);
  window_.layout();
}

bool Desktop::on_shortcut(void* self, const KeyArgs& args) {
  namespace key = hardware::key;
  auto* d = static_cast<Desktop*>(self);
  if (d->on_media_key(args.usage)) return true;   // (these work while a dialog is up, too)
  const bool alt = (args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) != 0;
  const bool control = (args.modifiers & hardware::modifier::kControl) != 0;
  const bool forward = !(args.modifiers & hardware::modifier::kShift);
  // Alt+F4 closes the active frame, a dialog too, the way its close button does: through Frame::close(), so a document with unsaved changes asks first.
  // With no frame left to close it is the desktop's turn: the Shut Down question.
  if (alt && !control && args.usage == key::kF1 + 3) {
    d->window_.close_popup();
    Frame* active = d->windows_.active();
    if (!active) d->ask_shut_down();
    else if (active->close_enabled()) active->close();
    return true;
  }
  if (d->windows_.has_modal()) return false;   // a dialog wants an answer first
  // Alt+Tab and Alt+Esc go to the next frame (Shift: the previous one).
  if (alt && !control && (args.usage == key::kTab || args.usage == key::kEscape)) {
    d->window_.close_popup();
    d->windows_.cycle(forward);
    return true;
  }
  // Alt+F6: the next frame of the same program.
  if (alt && !control && args.usage == key::kF1 + 5) {
    d->window_.close_popup();
    d->cycle_same_program(forward);
    return true;
  }
  // Ctrl+Esc opens the launcher menu (as the Super key does, for keyboards without one).
  if (control && !alt && args.usage == key::kEscape) {
    d->start_.toggle_menu();
    return true;
  }
  if (args.usage == key::kTab && (args.modifiers & hardware::modifier::kControl)) {   // Ctrl+Tab: the next tab, whatever the focused program does with it
    if (Frame* active = d->windows_.active())
      if (TabFrame* tabs = active->as_tabs()) {
        tabs->select_next(!(args.modifiers & hardware::modifier::kShift));
        return true;
      }
    return false;
  }
  if (args.usage == key::kLeftGui || args.usage == key::kRightGui) {
    d->start_.toggle_menu();
    return true;
  }
  return false;
}

namespace {
constexpr int kBrightnessStep = 10, kVolumeStep = 6;

// "Brightness 70%" as a toast: one at a time, replacing the last so that holding the key does not stack them.
void show_level(Desktop& d, uint32_t* toast, StringView title, uint32_t percent) {
  if (*toast) d.toasts().dismiss(*toast);
  char text[8];
  uint32_t n = 0;
  if (percent >= 100) text[n++] = '1';
  if (percent >= 10) text[n++] = static_cast<char>('0' + (percent / 10) % 10);
  text[n++] = static_cast<char>('0' + percent % 10);
  text[n++] = '%';
  *toast = d.notify(title, StringView(text, n), gui::NoticeKind::Information, 1200);
  if (*toast) d.toasts().set_transient(*toast);   // (feedback for the key, not a notification: it is not kept in the record of missed ones)
}
}  // namespace

void Desktop::set_display_blanked(bool blanked) {
  if (!backlight_) return;
  if (blanked && !blanked_) {
    uint8_t now = 50;
    backlight_->percent(&now);
    level_before_blank_ = now;
    if (backlight_->set_percent(0)) blanked_ = true;
  } else if (!blanked && blanked_) {
    blanked_ = false;
    backlight_->set_percent(level_before_blank_);
  }
}

bool Desktop::adjust_brightness(int delta_percent) {
  if (!backlight_ || blanked_) return false;
  uint8_t now = 50;
  backlight_->percent(&now);
  int next = static_cast<int>(now) + delta_percent;
  next = next < 0 ? 0 : next > 100 ? 100 : next;
  if (!backlight_->set_percent(static_cast<uint8_t>(next))) return false;
  backlight_->percent(&now);
  show_level(*this, &osd_toast_, "Brightness", now);
  return true;
}

bool Desktop::adjust_volume(int delta_percent) {
  if (!media_mixer_) return false;
  const int maximum = hardware::kAudioMaxVolume;
  int next = static_cast<int>(media_mixer_->master_volume()) + delta_percent * maximum / 100;
  next = next < 0 ? 0 : next > maximum ? maximum : next;
  media_mixer_->set_master_volume(static_cast<uint8_t>(next));
  if (media_mixer_->master_muted() && delta_percent > 0) media_mixer_->set_master_muted(false);
  show_level(*this, &osd_toast_, "Volume", static_cast<uint32_t>(media_mixer_->master_volume()) * 100 / maximum);
  return true;
}

bool Desktop::toggle_mute() {
  if (!media_mixer_) return false;
  const bool muted = !media_mixer_->master_muted();
  media_mixer_->set_master_muted(muted);
  if (osd_toast_) toasts_.dismiss(osd_toast_);
  osd_toast_ = notify("Volume", muted ? "Muted" : "Sound on", gui::NoticeKind::Information, 1200);
  if (osd_toast_) toasts_.set_transient(osd_toast_);
  return true;
}

bool Desktop::on_media_key(uint8_t usage) {
  namespace key = hardware::key;
  switch (usage) {
    case key::kBrightnessUp: adjust_brightness(kBrightnessStep); return true;      // (consumed even without a backlight: the key is the desktop's)
    case key::kBrightnessDown: adjust_brightness(-kBrightnessStep); return true;
    case key::kVolumeUp: adjust_volume(kVolumeStep); return true;
    case key::kVolumeDown: adjust_volume(-kVolumeStep); return true;
    case key::kMute: toggle_mute(); return true;
    case key::kMediaPlayPause:
      if (audio::AudioPlayer* player = media_player_.audio_player()) {
        if (player->playing()) player->pause(); else player->play();
      }
      return true;
    case key::kMediaNext:
      if (media_player_.manager()) media_player_.next_track();       // (only with the player open: the key is not for a window that is not there)
      return media_player_.manager() != nullptr;
    case key::kMediaPrevious:
      if (media_player_.manager()) media_player_.previous_track();
      return media_player_.manager() != nullptr;
    case key::kMediaStop:
      if (audio::AudioPlayer* player = media_player_.audio_player()) player->stop();
      return true;
    default: return false;
  }
}

void Desktop::set_file_system(filesystem::IFileSystem* fs) {
  window_.locked([&] {
    fs_ = fs;
    file_properties_.set_file_system(fs);
    explorer_.set_file_system(fs);
    vpn_connections_.set_file_system(fs);
    notepad_.set_file_system(fs);
    paint_.set_file_system(fs);
    model_editor_.set_file_system(fs);
    audio_editor_.set_file_system(fs);
    spreadsheet_.set_file_system(fs);
    word_processor_.set_file_system(fs);
    presenter_.set_file_system(fs);
    video_editor_.set_file_system(fs);
    pdf_viewer_.set_file_system(fs);
    database_query_.set_file_system(fs);
    web_browser_.set_file_system(fs);
    terminal_.set_file_system(fs);
    for (auto& e : extra_explorers_) e->set_file_system(fs);
    for (auto& n : extra_notepads_) n->set_file_system(fs);
    for (auto& p : extra_paints_) p->set_file_system(fs);
    for (auto& e : extra_model_editors_) e->set_file_system(fs);
    for (auto& e : extra_audio_editors_) e->set_file_system(fs);
    for (auto& s : extra_sheets_) s->set_file_system(fs);
    for (auto& w : extra_writers_) w->set_file_system(fs);
    for (auto& p : extra_presenters_) p->set_file_system(fs);
    for (auto& e : extra_video_editors_) e->set_file_system(fs);
    for (auto& p : extra_pdfs_) p->set_file_system(fs);
    for (auto& q : extra_queries_) q->set_file_system(fs);
    for (auto& b : extra_browsers_) b->set_file_system(fs);
    for (auto& t : extra_terminals_) t->set_file_system(fs);
    remote_.set_file_system(fs);
    for (auto& r : extra_remotes_) r->set_file_system(fs);
    // The calendar's appointments live on this filesystem (/AppStore/Calendar). The windows are pointed at the new store first, so none is left with the old one.
    UniquePointer<CalendarStore> store = UniquePointer<CalendarStore>::make(allocator_, allocator_, fs);
    if (store) {
      calendar_.set_store(store.get());
      for (auto& c : extra_calendars_) c->set_store(store.get());
      calendar_store_ = util::move(store);
    }
    // The to-do items live on it too (/AppStore/Todo), switched over the same way.
    UniquePointer<TodoStore> items = UniquePointer<TodoStore>::make(allocator_, allocator_, fs);
    if (items) {
      todo_.set_store(items.get());
      for (auto& t : extra_todos_) t->set_store(items.get());
      todo_store_ = util::move(items);
    }
    // And the email messages (/AppStore/Email); the email windows also make tasks and appointments in the two stores above.
    UniquePointer<EmailStore> mail = UniquePointer<EmailStore>::make(allocator_, allocator_, fs);
    if (mail) {
      email_.set_store(mail.get());
      for (auto& e : extra_emails_) e->set_store(mail.get());
      email_store_ = util::move(mail);
      email_.set_todo_store(todo_store_.get());
      email_.set_calendar_store(calendar_store_.get());
      for (auto& e : extra_emails_) {
        e->set_todo_store(todo_store_.get());
        e->set_calendar_store(calendar_store_.get());
      }
    }
    // And the servers File Transfer knows by name, with the identities accepted for them (/AppStore/FileTransfer).
    UniquePointer<TransferSites> sites = UniquePointer<TransferSites>::make(allocator_, allocator_, fs);
    if (sites) {
      sites->set_random(transfer_random_);
      transfer_.set_sites(sites.get());
      for (auto& t : extra_transfers_) t->set_sites(sites.get());
      transfer_sites_ = util::move(sites);
      if (transfer_access_ && transfer_access_->trust()) transfer_sites_->load_known_hosts(*transfer_access_->trust());
    }
  });
  media_player_.set_file_system(fs);
  bible_.set_file_system(fs);   // (not under the lock: it waits for its thread)
  file_dialog_.set_file_system(fs);
  transfer_.set_file_system(fs);
  for (auto& t : extra_transfers_) t->set_file_system(fs);
  app_manager_.set_services(fs, appman_network_, appman_setup_);      // (the programs it installs go in /Linux and /Windows of this file system)
  if (fs) {
    ai::AssistantHost host = assistant_host_;
    host.files = host.tools.files = fs;
    host.tools.applications = &assistant_applications_;
    assistant_.set_host(host);
    maps::MapHost maps_host = maps_host_;
    maps_host.files = fs;
    maps_.set_host(maps_host);
    knowledge::KnowledgeHost knowledge_host = knowledge_host_;
    knowledge_host.files = fs;
    knowledge_.set_host(knowledge_host);
    education::EducationHost education_host = education_host_;
    education_host.files = fs;
    education_.set_host(education_host);
  }
  request_app_scan();   // the installed applications of this filesystem, for the Start menu
}

// --- the installed applications ----------------------------------------------------------------------------------------------------------

void Desktop::request_app_scan() {
  bool start = false;
  window_.locked([&] {
    if (!fs_) return;
    if (scan_running_) {
      scan_again_ = true;
      return;
    }
    scan_running_ = true;
    scan_fs_ = fs_;
    start = true;
  });
  if (start && !window_.run_async(&Desktop::scan_apps_work, this, {&Desktop::on_apps_scanned, this})) window_.locked([&] { scan_running_ = false; });
}

void Desktop::scan_apps_work(void* self) {
  auto* d = static_cast<Desktop*>(self);
  d->scanned_apps_.clear();
  (void)find_installed_apps(*d->scan_fs_, d->allocator_, &d->scanned_apps_);   // (out of memory: what was found is listed)
}

void Desktop::on_apps_scanned(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  bool again = false;
  d->window_.locked([&] {
    d->scan_running_ = false;
    d->scan_ready_ = true;
    d->apply_scanned_apps();
    again = d->scan_again_;
    d->scan_again_ = false;
  });
  if (again) d->request_app_scan();
}

void Desktop::apply_scanned_apps() {
  if (!scan_ready_ || scan_running_ || start_.open()) return;
  scan_ready_ = false;
  gui::Menu& menu = start_.menu();
  // Nothing to do if the menu already lists exactly these, in this order.
  bool same = listed_apps_.count() == scanned_apps_.count();
  for (uint64_t i = 0; same && i < listed_apps_.count(); ++i) same = same_installed_app(listed_apps_[i]->app, scanned_apps_[i]);
  if (same) {
    scanned_apps_.clear();
    return;
  }
  for (InstalledEntry* e : listed_apps_.view()) {
    if (e->item) menu.remove_item(e->item);
    e->item = nullptr;
  }
  listed_apps_.clear();
  if (scanned_apps_.count() == 0 && apps_separator_) {
    menu.remove_item(apps_separator_);
    apps_separator_ = nullptr;
  }
  if (scanned_apps_.count() > 0 && !apps_separator_) {
    const int32_t at = menu.index_of(system_item_);
    apps_separator_ = menu.insert_separator(at < 0 ? menu.item_count() : static_cast<uint32_t>(at));
  }
  for (InstalledApp& app : scanned_apps_.view()) {
    InstalledEntry* entry = nullptr;
    for (auto& e : installed_apps_)
      if (!e->item && same_installed_app(e->app, app)) { entry = e.get(); break; }
    if (!entry) {
      UniquePointer<InstalledEntry> made = UniquePointer<InstalledEntry>::make(allocator_, allocator_, this);
      if (!made) break;
      made->app = static_cast<InstalledApp&&>(app);
      entry = made.get();
      if (!installed_apps_.push_back(util::move(made))) break;
    }
    const int32_t at = menu.index_of(system_item_);
    entry->item = menu.insert_item(at < 0 ? menu.item_count() : static_cast<uint32_t>(at), entry->app.label.view(), {&Desktop::on_installed_app, entry});
    if (entry->item && !listed_apps_.push_back(entry)) {
      menu.remove_item(entry->item);
      entry->item = nullptr;
    }
  }
  scanned_apps_.clear();
}

void Desktop::on_start_opening(void* self, Control&) { static_cast<Desktop*>(self)->request_app_scan(); }

void Desktop::on_start_closed(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  d->window_.locked([&] { d->apply_scanned_apps(); });
}

// Opens a terminal in the application's folder and starts it there (the terminal shows what a console program prints and hosts its
// dialogs; a window it opens is a window of the desktop).
void Desktop::on_installed_app(void* self, Control&) {
  auto* entry = static_cast<InstalledEntry*>(self);
  Desktop* d = entry->desktop;
  String folder(d->allocator_), line(d->allocator_), name(d->allocator_);
  bool listed = false;
  d->window_.locked([&] {
    listed = entry->item && folder.assign(entry->app.working_directory.view()) && installed_app_command_line(entry->app, &line);
    name.assign(entry->app.label.view());
  });
  if (!listed) return;
  Terminal* terminal = d->open_terminal();
  if (terminal && !terminal->start_command(folder.view(), line.view())) {   // (the message is about the application, so its name is the title)
    String message(d->allocator_);
    format_message(&message, "\"%1\" could not be started because there is not enough memory. Close something you do not need and try again.", name.view());
    gui::NoticeDialog::post(&d->notice_dialog_, &d->windows_, gui::NoticeKind::Error, message.view(), name.view());
  }
}

void Desktop::set_program_launcher(IProgramLauncher* launcher) {
  window_.locked([&] {
    program_launcher_ = launcher;
    terminal_.set_program_launcher(launcher);
    for (auto& t : extra_terminals_) t->set_program_launcher(launcher);
  });
}

void Desktop::setup_explorer(FileExplorer& explorer) {
  explorer.set_app_kind(kAppExplorer);
  explorer.set_notices(&notice_dialog_);
  explorer.set_clock(&now_us_);
  explorer.on_file_opened({&Desktop::on_explorer_file, this});
  explorer.on_files_changed({&Desktop::on_files_changed, this});
  explorer.on_properties({&Desktop::on_explorer_properties, this});
  explorer.set_transfer_dialog(&copy_progress_);
  explorer.set_file_system(fs_);
}

void Desktop::setup_notepad(Notepad& notepad) {
  notepad.set_app_kind(kAppEditor);
  notepad.set_notices(&notice_dialog_);
  notepad.set_file_dialog(&file_dialog_);
  notepad.set_print_dialog(&print_dialog_);
  notepad.set_file_system(fs_);
}

void Desktop::setup_spreadsheet(Spreadsheet& sheet) {
  sheet.set_app_kind(kAppSheet);
  sheet.set_notices(&notice_dialog_);
  sheet.set_file_dialog(&file_dialog_);
  sheet.set_file_system(fs_);
}

void Desktop::setup_word_processor(WordProcessor& writer) {
  writer.set_app_kind(kAppWriter);
  writer.set_notices(&notice_dialog_);
  writer.set_file_dialog(&file_dialog_);
  writer.set_print_dialog(&print_dialog_);
  writer.set_color_dialog(&color_dialog_);
  writer.set_clock(&now_us_);
  writer.set_file_system(fs_);
}

void Desktop::setup_presenter(Presenter& presenter) {
  presenter.set_app_kind(kAppPresenter);
  presenter.set_notices(&notice_dialog_);
  presenter.set_file_dialog(&file_dialog_);
  presenter.set_print_dialog(&print_dialog_);
  presenter.set_color_dialog(&color_dialog_);
  presenter.set_clock(&now_us_);
  presenter.set_file_system(fs_);
}

void Desktop::setup_video_editor(VideoEditor& editor) {
  editor.set_app_kind(kAppVideoEditor);
  editor.set_notices(&notice_dialog_);
  editor.set_file_dialog(&file_dialog_);
  editor.set_color_dialog(&color_dialog_);
  editor.set_clock(&now_us_);
  editor.set_media_services(media_mixer_, media_codecs_, media_clock_);
  editor.set_file_system(fs_);
}

void Desktop::setup_pdf_viewer(PdfViewer& viewer) {
  viewer.set_app_kind(kAppPdf);
  viewer.question().set_app_kind(kAppPdf);
  viewer.password_dialog().set_app_kind(kAppPdf);
  viewer.set_notices(&notice_dialog_);
  viewer.set_file_dialog(&file_dialog_);
  viewer.set_print_dialog(&print_dialog_);
  viewer.set_clock(&now_us_);
  viewer.on_open_web({&Desktop::on_pdf_web, this});
  viewer.on_open_file({&Desktop::on_pdf_file, this});
  viewer.set_file_system(fs_);
}

void Desktop::setup_database_query(DatabaseQuery& query) {
  query.set_app_kind(kAppDatabase);
  query.set_notices(&notice_dialog_);
  query.set_file_dialog(&file_dialog_);
  query.set_file_system(fs_);
  query.set_databases(databases_);
  query.set_sources(database_sources_.get());
  query.set_settings(settings_);
  query.set_clock(&now_us_);
}

void Desktop::setup_web_browser(WebBrowser& web) {
  web.set_app_kind(kAppBrowser);
  web.set_notices(&notice_dialog_);
  web.set_file_dialog(&file_dialog_);
  web.set_file_system(fs_);
  web.set_page_loader(page_loader_);
  web.set_cookie_jar(&cookie_jar_);
  web.set_shared_hubs(&local_storage_, &page_hub_);
  web.set_service_workers(&service_workers_, &cache_store_);
  web.set_clock(&Desktop::unix_ms, this);
  web.set_media_services(media_mixer_, media_codecs_, media_clock_);
  web.set_open_window_handler(&Desktop::open_script_window, this);
  web.set_notification_sink(&web_notifications_);
  web.set_rtc_audio(&rtc_audio_);
}

// The window a VPN's single sign-on is done in: a web browser like the others, but with cookies and storage of its own (none of the user's
// browsing goes along to the sign-in page, and the sign-in leaves nothing behind), no service workers and no windows of its own.
void Desktop::setup_sign_in_browser(void* self, WebBrowser& web) {
  auto* d = static_cast<Desktop*>(self);
  web.set_app_kind(kAppBrowser);
  web.set_notices(&d->notice_dialog_);
  web.set_page_loader(d->page_loader_);
  web.set_cookie_jar(nullptr);
  web.set_clock(&Desktop::unix_ms, d);
  web.set_block_third_party_cookies(false);
}

// window.open() of a page: another browser tab next to the page's (or a window of its own), showing the address. It may close itself with window.close().
bool Desktop::open_script_window(void* self, WebBrowser& from, StringView address, StringView target, StringView content_type, StringView body) {
  auto* d = static_cast<Desktop*>(self);
  const bool named = !target.empty() && !target.equals_ignore_case("_blank");
  WebBrowser* opened = nullptr;
  if (named) {   // a window that was opened under that name before (and is still open) shows the page
    auto look = [&](WebBrowser& w) {
      if (!opened && w.manager() && &w != &from && w.window_name().equals(target)) opened = &w;
    };
    look(d->web_browser_);
    for (auto& b : d->extra_browsers_) look(*b);
    if (opened) opened->activate();
  }
  if (!opened) {
    Frame* host = from.host();
    opened = d->open_web_browser(host ? host->as_tabs() : nullptr);
    if (!opened) return false;
    opened->set_opened_by_script(true);
    if (named) opened->set_window_name(target);
  }
  return content_type.empty() ? opened->navigate(address) : opened->navigate_post(address, content_type, body);
}

// The local time of the taskbar clock as milliseconds since 1970 (what a script's Date.now() says; 0 without a clock).
uint64_t Desktop::unix_ms(void* self) {
  auto* d = static_cast<Desktop*>(self);
  DateTime t;
  if (!d->clock_source_ || !d->clock_source_(d->clock_context_, &t)) return 0;
  int64_t y = t.year, m = t.month;
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t.day - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = era * 146097 + doe - 719468;
  return static_cast<uint64_t>(days * 86400 + t.hour * 3600 + t.minute * 60) * 1000;
}

void Desktop::set_page_loader(browser::IPageLoader* loader) {
  window_.locked([&] {
    page_loader_ = loader;
    web_browser_.set_page_loader(loader);
    for (auto& b : extra_browsers_) b->set_page_loader(loader);
    if (WebBrowser* sign_in = vpn_connections_.sign_in_browser()) sign_in->set_page_loader(loader);
  });
}

void Desktop::set_databases(database::DatabaseManager* databases) {
  window_.locked([&] {
    databases_ = databases;
    database_query_.set_databases(databases);
    for (auto& q : extra_queries_) q->set_databases(databases);
  });
}

void Desktop::set_settings(database::local::SystemSettings* settings, StringView database_url) {
  window_.locked([&] {
    settings_ = settings;
    preferences_.load(settings);
    sessions_ = settings ? UniquePointer<SessionStore>::make(allocator_, allocator_, settings->database()) : UniquePointer<SessionStore>();
    browser_store_ = settings ? UniquePointer<BrowserStore>::make(allocator_, allocator_, settings->database()) : UniquePointer<BrowserStore>();
    // The saved database connections: one list, shared by all Database windows. (The windows let go of the old one before it is gone.)
    auto sources = UniquePointer<DatabaseSources>::make(allocator_, allocator_, settings ? &settings->database() : nullptr);
    if (sources) {
      if (!database_url.empty()) sources->set_system_database(database_url);
      if (settings) sources->take_over(*settings);
    }
    database_query_.set_sources(sources.get());
    database_query_.set_settings(settings);
    for (auto& q : extra_queries_) {
      q->set_sources(sources.get());
      q->set_settings(settings);
    }
    database_sources_ = util::move(sources);
  });
}

void Desktop::setup_terminal(Terminal& terminal) {
  terminal.set_app_kind(kAppTerminal);
  terminal.set_notices(&notice_dialog_);
  terminal.set_file_dialog(&file_dialog_);
  terminal.set_color_dialog(&color_dialog_);
  terminal.on_new_terminal({&Desktop::on_new_terminal, this});
  terminal.on_open_path({&Desktop::on_terminal_path, this});
  terminal.set_program_launcher(program_launcher_);
  terminal.set_file_system(fs_);
}

void Desktop::setup_calculator(Calculator& calculator) { calculator.set_app_kind(kAppCalculator); }

void Desktop::setup_transfer_client(TransferClient& client) {
  client.set_app_kind(kAppTransfer);
  client.set_notices(&notice_dialog_);
  client.set_clock(&now_us_);
  client.set_sites(transfer_sites_.get());
  client.set_opener([](void* self, StringView path) { return static_cast<Desktop*>(self)->open_path(path); }, this);
  client.on_properties({[](void* self, Control& sender) {
                          auto* d = static_cast<Desktop*>(self);
                          String path(d->allocator_);
                          if (path.assign(static_cast<TransferClient&>(sender).properties_path())) d->open_file_properties(path.view());
                        },
                        this});
  client.set_access(transfer_access_);
  client.set_file_system(fs_);
}

void Desktop::set_transfer_access(ITransferAccess* access) {
  window_.locked([&] {
    transfer_access_ = access;
    transfer_.set_access(access);
    for (auto& t : extra_transfers_) t->set_access(access);
    if (access && access->trust() && transfer_sites_) transfer_sites_->load_known_hosts(*access->trust());
  });
}

void Desktop::set_transfer_random(crypto::IRandom* random) {
  window_.locked([&] {
    transfer_random_ = random;
    if (transfer_sites_) transfer_sites_->set_random(random);
  });
}

void Desktop::set_mail_environment(network::IServerNetwork* network, const network::mail::MailEnvironment& environment) {
  window_.locked([&] {
    if (!network) {
      mail_transport_ = UniquePointer<network::mail::MailTransport>();
    } else {
      UniquePointer<network::mail::MailTransport> transport =
          UniquePointer<network::mail::MailTransport>::make(allocator_, *network, allocator_, environment);
      if (transport) mail_transport_ = util::move(transport);
    }
    email_.set_transport(mail_transport_.get());
    for (auto& e : extra_emails_) e->set_transport(mail_transport_.get());
  });
}

TransferClient* Desktop::open_transfer_client(TabFrame* into) { return open_instance(transfer_, extra_transfers_, &Desktop::setup_transfer_client, into); }

uint32_t Desktop::transfer_client_count() const {
  uint32_t n = transfer_.manager() ? 1 : 0;
  for (const auto& e : extra_transfers_) n += e->manager() ? 1 : 0;
  return n;
}

void Desktop::on_transfer_client(void* self, Control&) { static_cast<Desktop*>(self)->open_transfer_client(); }

void Desktop::setup_remote_desktop(RemoteDesktop& remote) {
  remote.set_app_kind(kAppRemote);
  remote.set_environment(remote_environment_);
  remote.set_notices(&notice_dialog_);
  remote.set_remote_app_desktop(&remote_apps_);
  remote.set_file_system(fs_);      // (its recent connections and view, in /AppStore/RemoteDesktop)
}

void Desktop::set_remote_environment(const network::remote::SessionEnvironment* environment) {
  window_.locked([&] {
    remote_environment_ = environment;
    remote_.set_environment(environment);
    for (auto& r : extra_remotes_) r->set_environment(environment);
  });
}

RemoteDesktop* Desktop::open_remote_desktop(TabFrame* into) { return open_instance(remote_, extra_remotes_, &Desktop::setup_remote_desktop, into); }

void Desktop::on_remote_desktop(void* self, Control&) { static_cast<Desktop*>(self)->open_remote_desktop(); }

void Desktop::setup_todo(Todo& todo) {
  todo.set_app_kind(kAppTodo);
  todo.set_store(todo_store_.get());
}

void Desktop::setup_email(Email& email) {
  email.set_app_kind(kAppEmail);
  email.set_store(email_store_.get());
  email.set_todo_store(todo_store_.get());
  email.set_calendar_store(calendar_store_.get());
  email.set_transport(mail_transport_.get());
  email.set_time_source(&Desktop::calendar_time, this);
}

void Desktop::setup_calendar(Calendar& calendar) {
  calendar.set_app_kind(kAppCalendar);
  calendar.set_store(calendar_store_.get());
  calendar.set_time_source(&Desktop::calendar_time, this);
}

void Desktop::setup_paint(Paint& paint) {
  paint.set_app_kind(kAppPaint);
  paint.set_notices(&notice_dialog_);
  paint.set_file_dialog(&file_dialog_);
  paint.set_print_dialog(&print_dialog_);
  paint.set_color_dialog(&color_dialog_);
  paint.set_file_system(fs_);
}

void Desktop::setup_model_editor(ModelEditor& editor) {
  editor.set_app_kind(kAppModelEditor);
  editor.set_notices(&notice_dialog_);
  editor.set_file_dialog(&file_dialog_);
  editor.set_file_system(fs_);
}

void Desktop::setup_audio_editor(AudioEditor& editor) {
  editor.set_app_kind(kAppAudioEditor);
  editor.set_notices(&notice_dialog_);
  editor.set_file_dialog(&file_dialog_);
  editor.set_file_system(fs_);
  editor.set_media_services(media_mixer_);
}

// The first window of a kind is a member of the desktop; when it is already open the next ones are made on the heap, each a little
// lower and to the right of the last so that they do not hide each other, and are destroyed (reap_closed) after they are closed.
template <class T>
T* Desktop::open_instance(T& first, List<UniquePointer<T>>& extras, void (Desktop::*setup)(T&), TabFrame* into) {
  T* target = nullptr;
  window_.locked([&] {
    if (!first.manager()) {
      target = &first;
    } else {
      uint32_t open = 1;
      for (auto& e : extras) open += e->manager() ? 1 : 0;
      UniquePointer<T> fresh = UniquePointer<T>::make(allocator_, allocator_);
      if (!fresh) return;
      target = fresh.get();
      (this->*setup)(*target);
      const Rect2D at = first.home_bounds().width ? first.home_bounds() : first.bounds();
      const int32_t step = static_cast<int32_t>(open % 8) * 24;
      target->set_bounds({at.x + step, at.y + step, at.width, at.height});
      target->on_closed({&Desktop::on_extra_closed, this});
      if (!extras.push_back(util::move(fresh))) {
        target = nullptr;
        return;
      }
    }
    if (!place(target, into)) target = nullptr;
  });
  return target;
}

TabFrame* Desktop::new_host() {
  UniquePointer<TabFrame> fresh = UniquePointer<TabFrame>::make(allocator_, allocator_);
  if (!fresh) [[unlikely]] return nullptr;
  TabFrame* host = fresh.get();
  host->on_new_tab({&Desktop::on_new_tab, this});
  host->on_tab_torn_off({&Desktop::on_tab_torn_off, this});
  host->on_closed({&Desktop::on_extra_closed, this});
  if (!hosts_.push_back(util::move(fresh))) [[unlikely]] return nullptr;
  return host;
}

bool Desktop::place(Frame* tab, TabFrame* into) {
  bool placed = false;
  window_.locked([&] {
    if (into) {
      placed = into->add_tab(tab);
      return;
    }
    TabFrame* host = new_host();
    if (!host) return;
    const Rect2D b = tab->home_bounds().width ? tab->home_bounds() : tab->bounds();
    Rect2D where{0, 0, 0, 0};
    if (windows_.area_count() > 0) where = windows_.dialog_area();   // several monitors: it opens on the one in use
    host->set_bounds({b.x + where.x, b.y + where.y, b.width, b.height + static_cast<uint32_t>(TabFrame::kStripHeight)});
    if (!host->add_tab(tab)) return;
    placed = windows_.add_window(host);
    if (!placed) host->remove_tab(tab);
  });
  return placed;
}

// The "+" of a tab strip: another tab of the program the window shows.
void Desktop::on_new_tab(void* self, Control& sender) {
  auto* d = static_cast<Desktop*>(self);
  TabFrame* host = static_cast<TabFrame*>(&sender);
  const uint8_t kind = host->selected() ? host->selected()->app_kind() : static_cast<uint8_t>(kAppExplorer);
  switch (kind) {
    case kAppEditor: d->open_text_editor(host); break;
    case kAppPaint: d->open_paint(host); break;
    case kAppModelEditor: d->open_model_editor(host); break;
    case kAppAudioEditor: d->open_audio_editor(host); break;
    case kAppSheet: d->open_spreadsheet(host); break;
    case kAppWriter: d->open_word_processor(host); break;
    case kAppPresenter: d->open_presenter(host); break;
    case kAppVideoEditor: d->open_video_editor(host); break;
    case kAppPdf: d->open_pdf_viewer(host); break;
    case kAppDatabase: d->open_database_query(host); break;
    case kAppBrowser: d->open_web_browser(host); break;
    case kAppTerminal: d->open_terminal(host); break;
    case kAppCalculator: d->open_calculator(host); break;
    case kAppCalendar: d->open_calendar(host); break;
    case kAppTodo: d->open_todo(host); break;
    case kAppEmail: d->open_email(host); break;
    case kAppTransfer: d->open_transfer_client(host); break;
    case kAppRemote: d->open_remote_desktop(host); break;
    case kAppAppManager: d->open_app_manager(host); break;
    case kAppAssistant: d->open_assistant(host); break;
    case kAppMaps: d->open_maps(host); break;
    case kAppBible: d->open_bible(host); break;
    case kAppKnowledge: d->open_knowledge(host); break;
    case kAppEducation: d->open_education(host); break;
    case kAppMedia: d->open_media_player(host); break;
    default: d->open_explorer(host); break;
  }
}

// A tab was dragged out of its window onto the desktop: it gets a window of its own where the pointer was let go.
void Desktop::on_tab_torn_off(void* self, Control& sender) {
  auto* d = static_cast<Desktop*>(self);
  TabFrame* host = static_cast<TabFrame*>(&sender);
  d->window_.locked([&] {
    Frame* tab = host->torn_tab();
    if (!tab || tab->host() != host || host->tab_count() < 2) return;
    const Point at = host->torn_point();
    const Rect2D size = host->bounds();
    host->remove_tab(tab);
    TabFrame* fresh = d->new_host();
    if (fresh) {
      fresh->set_bounds({at.x - 60, at.y - 12, size.width, size.height});
      if (fresh->add_tab(tab) && d->windows_.add_window(fresh)) return;
      fresh->remove_tab(tab);
    }
    host->add_tab(tab);   // (no memory: it stays where it was)
  });
}

void Desktop::on_extra_closed(void* self, Control&) { __atomic_store_n(&static_cast<Desktop*>(self)->reap_needed_, true, __ATOMIC_RELEASE); }

void Desktop::reap_closed() {
  window_.locked([&] {
    auto sweep = [](auto& pool) {
      for (uint64_t i = pool.count(); i > 0; --i)
        if (!pool[i - 1]->manager()) pool.remove_at(i - 1);
    };
    sweep(extra_explorers_);
    sweep(extra_notepads_);
    sweep(extra_paints_);
    sweep(extra_model_editors_);
    sweep(extra_audio_editors_);
    sweep(extra_sheets_);
    sweep(extra_writers_);
    sweep(extra_presenters_);
    sweep(extra_video_editors_);
    // (a PDF Viewer may still be drawing a page: the same)
    for (uint64_t i = extra_pdfs_.count(); i > 0; --i) {
      if (extra_pdfs_[i - 1]->manager()) continue;
      if (extra_pdfs_[i - 1]->idle()) extra_pdfs_.remove_at(i - 1);
      else __atomic_store_n(&reap_needed_, true, __ATOMIC_RELEASE);
    }
    // (a Database window may still wait for a server: it goes as soon as that has ended, so that nobody waits here)
    for (uint64_t i = extra_queries_.count(); i > 0; --i) {
      if (extra_queries_[i - 1]->manager()) continue;
      if (extra_queries_[i - 1]->idle()) extra_queries_.remove_at(i - 1);
      else __atomic_store_n(&reap_needed_, true, __ATOMIC_RELEASE);
    }
    sweep(extra_browsers_);
    sweep(extra_terminals_);
    sweep(extra_calculators_);
    sweep(extra_calendars_);
    sweep(extra_todos_);
    sweep(extra_emails_);
    sweep(extra_transfers_);
    sweep(extra_remotes_);
    sweep(hosts_);
  });
}

FileExplorer* Desktop::open_explorer(TabFrame* into) { return open_instance(explorer_, extra_explorers_, &Desktop::setup_explorer, into); }

void Desktop::refresh_explorers() {
  window_.locked([&] {
    if (explorer_.manager()) explorer_.refresh();
    for (auto& e : extra_explorers_)
      if (e->manager()) e->refresh();
  });
}

uint32_t Desktop::explorer_count() const {
  uint32_t n = explorer_.manager() ? 1 : 0;
  for (const auto& e : extra_explorers_) n += e->manager() ? 1 : 0;
  return n;
}
uint32_t Desktop::text_editor_count() const {
  uint32_t n = notepad_.manager() ? 1 : 0;
  for (const auto& e : extra_notepads_) n += e->manager() ? 1 : 0;
  return n;
}
uint32_t Desktop::paint_count() const {
  uint32_t n = paint_.manager() ? 1 : 0;
  for (const auto& e : extra_paints_) n += e->manager() ? 1 : 0;
  return n;
}
uint32_t Desktop::model_editor_count() const {
  uint32_t n = model_editor_.manager() ? 1 : 0;
  for (const auto& e : extra_model_editors_) n += e->manager() ? 1 : 0;
  return n;
}

uint32_t Desktop::audio_editor_count() const {
  uint32_t n = audio_editor_.manager() ? 1 : 0;
  for (const auto& e : extra_audio_editors_) n += e->manager() ? 1 : 0;
  return n;
}

void Desktop::on_preference_changed(void* self, PreferenceId id, uint32_t value) {
  auto* d = static_cast<Desktop*>(self);
  if (id == PreferenceId::ColorMode) d->apply_color_mode(value);
}

void Desktop::apply_color_mode(uint32_t option) {
  window_.locked([&] {
    theme_ = option == 1 ? gui::dark_theme() : gui::Theme();
    computer_manager_.refresh_preferences();
    window_.mark_dirty();
  });
}

void Desktop::set_dark_mode(bool dark) { preferences_.choose(PreferenceId::ColorMode, dark ? 1 : 0); }

void Desktop::open_computer_manager() {
  if (computer_manager_.manager()) {
    computer_manager_.activate();
  } else {
    computer_manager_.update(now_us_);
    windows_.add_window(&computer_manager_);
  }
}

void Desktop::open_system_installer() { system_installer_.open(windows_); }

void Desktop::begin_restart() {
  if (shutdown_pending() || shutdown_requested()) return;
  __atomic_store_n(&restart_requested_, true, __ATOMIC_RELEASE);
  window_.locked([&] { shutdown_asked_ = nullptr; });
  __atomic_store_n(&shutdown_pending_, true, __ATOMIC_RELEASE);
  continue_shutdown();   // (as a confirmed shutdown: windows with unsaved changes are asked first)
}

Notepad* Desktop::open_text_editor(TabFrame* into) { return open_instance(notepad_, extra_notepads_, &Desktop::setup_notepad, into); }

Terminal* Desktop::open_terminal(TabFrame* into) { return open_instance(terminal_, extra_terminals_, &Desktop::setup_terminal, into); }

uint32_t Desktop::terminal_count() const {
  uint32_t n = terminal_.manager() ? 1 : 0;
  for (const auto& e : extra_terminals_) n += e->manager() ? 1 : 0;
  return n;
}

Calculator* Desktop::open_calculator(TabFrame* into) { return open_instance(calculator_, extra_calculators_, &Desktop::setup_calculator, into); }

uint32_t Desktop::calculator_count() const {
  uint32_t n = calculator_.manager() ? 1 : 0;
  for (const auto& e : extra_calculators_) n += e->manager() ? 1 : 0;
  return n;
}

void Desktop::on_calculator(void* self, Control&) { static_cast<Desktop*>(self)->open_calculator(); }

// The raw device events go to the Windows programs first (they are handed over when they are theirs), then on as usual. (The input pump's thread.)
// (each kind of foreign window takes the keys while one of its windows is the active one, the mouse while the pointer is over one of them)
void Desktop::tap_key(void* self, const hardware::KeyEvent& event, uint8_t modifiers) {
  Desktop& d = *static_cast<Desktop*>(self);
  d.win32_windows_.tap_key(event, modifiers);
  d.x11_windows_.tap_key(event, modifiers);
  d.remote_apps_.tap_key(event, modifiers);
  d.wayland_windows_.tap_key(event, modifiers);
}
void Desktop::tap_mouse(void* self, const hardware::MouseEvent& event, int32_t* x, int32_t* y) {
  Desktop& d = *static_cast<Desktop*>(self);
  d.win32_windows_.tap_mouse(event, x, y);
  d.x11_windows_.tap_mouse(event, x, y);
  d.remote_apps_.tap_mouse(event, x, y);
  d.wayland_windows_.tap_mouse(event, x, y);
}
// A touch goes to the programs' windows that take touches (Wayland clients with wl_touch); else the input pump moves the pointer with it.
bool Desktop::tap_touch(void* self, const hardware::TouchEvent& event, int32_t x, int32_t y) {
  Desktop& d = *static_cast<Desktop*>(self);
  return d.wayland_windows_.tap_touch(event, x, y) || d.win32_windows_.tap_touch(event, x, y) || d.x11_windows_.tap_touch(event, x, y);
}

// A pen goes to the programs' windows that read pens (Wayland clients with a tablet seat); else the input pump moves the pointer with it.
bool Desktop::tap_pen(void* self, const hardware::PenEvent& event, int32_t x, int32_t y) {
  Desktop& d = *static_cast<Desktop*>(self);
  return d.wayland_windows_.tap_pen(event, x, y) || d.win32_windows_.tap_pen(event, x, y) || d.x11_windows_.tap_pen(event, x, y);
}

void Desktop::set_pens(hardware::IPen* pens, hardware::PenMouse* emulation) {
  input_.set_pen(pens, &Desktop::tap_pen, this);
  if (emulation) emulation->set_enabled(false);
}

void Desktop::set_touch(hardware::ITouch* touch) {
  input_.set_touch(touch, &Desktop::tap_touch, this);
  if (touch) touch->set_pointer_emulation(false);      // (the desktop moves the pointer with the fingers nobody takes, itself)
}

Calendar* Desktop::open_calendar(TabFrame* into) {
  Calendar* calendar = open_instance(calendar_, extra_calendars_, &Desktop::setup_calendar, into);
  if (calendar) calendar->go_to_today();   // (the clock may have become known since the window was made)
  return calendar;
}

uint32_t Desktop::calendar_count() const {
  uint32_t n = calendar_.manager() ? 1 : 0;
  for (const auto& e : extra_calendars_) n += e->manager() ? 1 : 0;
  return n;
}

Todo* Desktop::open_todo(TabFrame* into) {
  Todo* todo = open_instance(todo_, extra_todos_, &Desktop::setup_todo, into);
  if (todo) todo->refresh();   // (another window may have changed the list)
  return todo;
}

uint32_t Desktop::todo_count() const {
  uint32_t n = todo_.manager() ? 1 : 0;
  for (const auto& e : extra_todos_) n += e->manager() ? 1 : 0;
  return n;
}

Email* Desktop::open_email(TabFrame* into) {
  Email* email = open_instance(email_, extra_emails_, &Desktop::setup_email, into);
  if (email) email->refresh();
  return email;
}

uint32_t Desktop::email_count() const {
  uint32_t n = email_.manager() ? 1 : 0;
  for (const auto& e : extra_emails_) n += e->manager() ? 1 : 0;
  return n;
}

void Desktop::on_todo(void* self, Control&) { static_cast<Desktop*>(self)->open_todo(); }
void Desktop::on_email(void* self, Control&) { static_cast<Desktop*>(self)->open_email(); }

AppManager* Desktop::open_app_manager(TabFrame* into) {
  AppManager* opened = nullptr;
  window_.locked([&] {
    if (app_manager_.manager()) {      // (already open: one window installs at a time)
      opened = &app_manager_;
      return;
    }
    if (place(&app_manager_, into)) opened = &app_manager_;
  });
  return opened;
}

void Desktop::on_app_manager(void* self, Control&) { static_cast<Desktop*>(self)->open_app_manager(); }

AssistantWindow* Desktop::open_assistant(TabFrame* into) {
  AssistantWindow* opened = nullptr;
  window_.locked([&] {
    if (assistant_.manager()) {
      if (!into) assistant_.activate();
      opened = &assistant_;
      return;
    }
    if (place(&assistant_, into)) opened = &assistant_;
  });
  return opened;
}

void Desktop::on_assistant(void* self, Control&) { static_cast<Desktop*>(self)->open_assistant(); }

MapsWindow* Desktop::open_maps(TabFrame* into) {
  MapsWindow* opened = nullptr;
  window_.locked([&] {
    if (maps_.manager()) {
      if (!into) maps_.activate();
      opened = &maps_;
      return;
    }
    if (place(&maps_, into)) opened = &maps_;
  });
  return opened;
}

void Desktop::on_maps(void* self, Control&) { static_cast<Desktop*>(self)->open_maps(); }

BibleReader* Desktop::open_bible(TabFrame* into) {
  BibleReader* opened = nullptr;
  window_.locked([&] {
    if (bible_.manager()) {
      if (!into) bible_.activate();
      opened = &bible_;
      return;
    }
    if (place(&bible_, into)) opened = &bible_;
  });
  if (opened) opened->start();
  return opened;
}

void Desktop::on_bible(void* self, Control&) { static_cast<Desktop*>(self)->open_bible(); }

KnowledgeWindow* Desktop::open_knowledge(TabFrame* into) {
  KnowledgeWindow* opened = nullptr;
  window_.locked([&] {
    if (knowledge_.manager()) {
      if (!into) knowledge_.activate();
      opened = &knowledge_;
      return;
    }
    if (place(&knowledge_, into)) opened = &knowledge_;
  });
  return opened;
}

void Desktop::on_knowledge(void* self, Control&) { static_cast<Desktop*>(self)->open_knowledge(); }
void Desktop::on_knowledge_file(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  String path(d->allocator_);
  d->window_.locked([&] { (void)path.assign(d->knowledge_.file_to_open()); });
  if (!path.empty()) d->open_file(path);
}
void Desktop::on_knowledge_web(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  String address(d->allocator_);
  d->window_.locked([&] { (void)address.assign(d->knowledge_.address_to_open()); });
  if (WebBrowser* web = address.empty() ? nullptr : d->open_web_browser()) (void)web->navigate(address);
}

EducationWindow* Desktop::open_education(TabFrame* into) {
  EducationWindow* opened = nullptr;
  window_.locked([&] {
    if (education_.manager()) {
      if (!into) education_.activate();
      opened = &education_;
      return;
    }
    if (place(&education_, into)) opened = &education_;
    if (opened) education_.refresh_soon();
  });
  return opened;
}

void Desktop::on_education(void* self, Control&) { static_cast<Desktop*>(self)->open_education(); }
void Desktop::on_education_web(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  String address(d->allocator_);
  d->window_.locked([&] { (void)address.assign(d->education_.address_to_open()); });
  if (WebBrowser* web = address.empty() ? nullptr : d->open_web_browser()) (void)web->navigate(address);
}

void Desktop::set_appman_network(appman::INetwork* network) {
  appman_network_ = network;
  app_manager_.set_services(fs_, network, appman_setup_);
}

void Desktop::on_calendar(void* self, Control&) { static_cast<Desktop*>(self)->open_calendar(); }
void Desktop::on_calendar_toast(void* self, Control&) { static_cast<Desktop*>(self)->open_calendar(); }

// A time of the clock as local minutes (see local_minutes()); -1 for a date that does not exist.
static int64_t calendar_minutes(const DateTime& t) {
  const gui::Date date{t.year, t.month, t.day};
  return gui::is_valid(date) ? local_minutes(date, t.hour, t.minute) : -1;
}

// The taskbar clock as local minutes; -1 without a clock.
int64_t Desktop::calendar_time(void* self) {
  auto* d = static_cast<Desktop*>(self);
  DateTime t;
  if (!d->clock_source_ || !d->clock_source_(d->clock_context_, &t)) return -1;
  return calendar_minutes(t);
}

uint32_t Desktop::announce_calendar(int64_t now_minutes) {
  List<CalendarStore::Due> due(allocator_);
  calendar_store_->take_due(now_minutes, &due);
  uint32_t posted = 0;
  for (const CalendarStore::Due& announcement : due) {
    const int64_t start = announcement.start;   // (this occurrence: a repeating appointment's own start is only its first)
    // "Today 14:30, in 10 minutes" / "Today 14:30, now" / "Today 14:30, started 3 minutes ago" (an appointment on another day also says which).
    String text(allocator_);
    const int64_t away = start - now_minutes;
    const int32_t m = minute_of_day(start);
    char clock[6] = {static_cast<char>('0' + m / 600), static_cast<char>('0' + m / 60 % 10), ':', static_cast<char>('0' + m % 60 / 10), static_cast<char>('0' + m % 10), 0};
    // One whole sentence per case (never pieces glued together: the words come in another order in other languages). %1 is the day, %2 the time.
    char date[11];
    StringView day = "Today";
    if (day_of(start) != day_of(now_minutes)) {
      gui::format_date(gui::date_from_days(day_of(start)), date);
      day = StringView(date, 10);
    }
    const StringView time(clock, 5);
    String number(allocator_);
    if (announcement.all_day()) {   // (nothing about minutes: the day itself is the appointment)
      format_message(&text, "%1 (all day)", day);
    } else if (away >= 120) {
      number.append_uint(static_cast<uint64_t>(away / 60));
      format_message(&text, "%1 %2, in %3 hours", day, time, number.view());
    } else if (away > 1) {
      number.append_uint(static_cast<uint64_t>(away));
      format_message(&text, "%1 %2, in %3 minutes", day, time, number.view());
    } else if (away == 1) {
      format_message(&text, "%1 %2, in 1 minute", day, time);
    } else if (away == 0) {
      format_message(&text, "%1 %2, now", day, time);
    } else if (away == -1) {
      format_message(&text, "%1 %2, started 1 minute ago", day, time);
    } else {
      number.append_uint(static_cast<uint64_t>(-away));
      format_message(&text, "%1 %2, started %3 minutes ago", day, time, number.view());
    }
    // (it stays until it is clicked or for a minute, whichever: a reminder must not be missed by looking away for a few seconds)
    if (notify(announcement.title.view(), text.view(), gui::NoticeKind::Information, 60000, {&Desktop::on_calendar_toast, this})) ++posted;
  }
  return posted;
}

void Desktop::on_terminal(void* self, Control&) { static_cast<Desktop*>(self)->open_terminal(); }
void Desktop::on_new_terminal(void* self, Control&) { static_cast<Desktop*>(self)->open_terminal(); }

Paint* Desktop::open_paint(TabFrame* into) { return open_instance(paint_, extra_paints_, &Desktop::setup_paint, into); }

ModelEditor* Desktop::open_model_editor(TabFrame* into) { return open_instance(model_editor_, extra_model_editors_, &Desktop::setup_model_editor, into); }

AudioEditor* Desktop::open_audio_editor(TabFrame* into) { return open_instance(audio_editor_, extra_audio_editors_, &Desktop::setup_audio_editor, into); }

Spreadsheet* Desktop::open_spreadsheet(TabFrame* into) { return open_instance(spreadsheet_, extra_sheets_, &Desktop::setup_spreadsheet, into); }

WordProcessor* Desktop::open_word_processor(TabFrame* into) { return open_instance(word_processor_, extra_writers_, &Desktop::setup_word_processor, into); }

Presenter* Desktop::open_presenter(TabFrame* into) { return open_instance(presenter_, extra_presenters_, &Desktop::setup_presenter, into); }

VideoEditor* Desktop::open_video_editor(TabFrame* into) { return open_instance(video_editor_, extra_video_editors_, &Desktop::setup_video_editor, into); }

PdfViewer* Desktop::open_pdf_viewer(TabFrame* into) { return open_instance(pdf_viewer_, extra_pdfs_, &Desktop::setup_pdf_viewer, into); }

DatabaseQuery* Desktop::open_database_query(TabFrame* into) { return open_instance(database_query_, extra_queries_, &Desktop::setup_database_query, into); }

WebBrowser* Desktop::open_web_browser(TabFrame* into) { return open_instance(web_browser_, extra_browsers_, &Desktop::setup_web_browser, into); }

uint32_t Desktop::web_browser_count() const {
  uint32_t n = web_browser_.manager() ? 1 : 0;
  for (const auto& e : extra_browsers_) n += e->manager() ? 1 : 0;
  return n;
}

uint32_t Desktop::database_query_count() const {
  uint32_t n = database_query_.manager() ? 1 : 0;
  for (const auto& e : extra_queries_) n += e->manager() ? 1 : 0;
  return n;
}

// The Database window to open a SQL file in: the one that already shows it, any other that is open (it gets a tab there), or a new one.
DatabaseQuery* Desktop::database_query_for(StringView path) {
  DatabaseQuery* found = nullptr;
  window_.locked([&] {
    DatabaseQuery* open = nullptr;
    auto look = [&](DatabaseQuery& q) {
      if (!q.manager()) return;
      if (q.query_of(path) >= 0) found = &q;
      else if (!open) open = &q;
    };
    look(database_query_);
    for (auto& e : extra_queries_) look(*e);
    if (!found) found = open ? open : open_database_query();
    if (found) found->activate();
  });
  return found;
}

uint32_t Desktop::spreadsheet_count() const {
  uint32_t n = spreadsheet_.manager() ? 1 : 0;
  for (const auto& e : extra_sheets_) n += e->manager() ? 1 : 0;
  return n;
}

uint32_t Desktop::word_processor_count() const {
  uint32_t n = word_processor_.manager() ? 1 : 0;
  for (const auto& e : extra_writers_) n += e->manager() ? 1 : 0;
  return n;
}

// The word processor window to open a file in: the one that already shows it, an open empty one, or a new one.
WordProcessor* Desktop::word_processor_for(StringView path) {
  WordProcessor* found = nullptr;
  window_.locked([&] {
    WordProcessor* blank = nullptr;
    auto look = [&](WordProcessor& w) {
      if (!w.manager()) return;
      if (w.path().equals(path)) found = &w;
      else if (!blank && w.path().empty() && !w.view().modified() && w.view().document().byte_count() == 0) blank = &w;
    };
    look(word_processor_);
    for (auto& e : extra_writers_) look(*e);
    if (!found) found = blank ? blank : open_word_processor();
    if (found) found->activate();
  });
  return found;
}

uint32_t Desktop::presenter_count() const {
  uint32_t n = presenter_.manager() ? 1 : 0;
  for (const auto& e : extra_presenters_) n += e->manager() ? 1 : 0;
  return n;
}

// The Presenter window to open a file in: the one that already shows it, an open one with a new presentation nobody touched, or a new one.
Presenter* Desktop::presenter_for(StringView path) {
  Presenter* found = nullptr;
  window_.locked([&] {
    Presenter* blank = nullptr;
    auto look = [&](Presenter& p) {
      if (!p.manager() || p.showing_slides()) return;
      if (p.path().equals(path)) found = &p;
      else if (!blank && p.path().empty() && !p.modified() && !p.deck().can_undo() && !p.deck().can_redo()) blank = &p;
    };
    look(presenter_);
    for (auto& e : extra_presenters_) look(*e);
    if (!found) found = blank ? blank : open_presenter();
    if (found) found->activate();
  });
  return found;
}

uint32_t Desktop::video_editor_count() const {
  uint32_t n = video_editor_.manager() ? 1 : 0;
  for (const auto& e : extra_video_editors_) n += e->manager() ? 1 : 0;
  return n;
}

// The Video Editor window to open a project in: the one that already shows it, an open one with a new project nobody touched, or a new one.
// (A media file goes into the bin of the editor in front, or of a new one.)
VideoEditor* Desktop::video_editor_for(StringView path) {
  VideoEditor* found = nullptr;
  window_.locked([&] {
    VideoEditor* blank = nullptr;
    VideoEditor* any = nullptr;
    auto look = [&](VideoEditor& e) {
      if (!e.manager()) return;
      if (!any) any = &e;
      if (!path.empty() && e.path().equals(path)) found = &e;
      else if (!blank && e.path().empty() && !e.modified() && !e.project().can_undo() && !e.project().can_redo()) blank = &e;
    };
    look(video_editor_);
    for (auto& e : extra_video_editors_) look(*e);
    if (!found && VideoEditor::is_media_name(path) && !VideoEditor::is_project_name(path)) found = any;
    if (!found) found = blank ? blank : open_video_editor();
    if (found) found->activate();
  });
  return found;
}

uint32_t Desktop::pdf_viewer_count() const {
  uint32_t n = pdf_viewer_.manager() ? 1 : 0;
  for (const auto& e : extra_pdfs_) n += e->manager() ? 1 : 0;
  return n;
}

// The PDF Viewer window to open a file in: the one that already shows it, an open one without a document, or a new one.
PdfViewer* Desktop::pdf_viewer_for(StringView path) {
  PdfViewer* found = nullptr;
  window_.locked([&] {
    PdfViewer* blank = nullptr;
    auto look = [&](PdfViewer& p) {
      if (!p.manager()) return;
      if (p.path().equals(path)) found = &p;
      else if (!blank && p.path().empty()) blank = &p;
    };
    look(pdf_viewer_);
    for (auto& e : extra_pdfs_) look(*e);
    if (!found) found = blank ? blank : open_pdf_viewer();
    if (found) found->activate();
  });
  return found;
}

// The spreadsheet window to open a file in: the one that already shows it, an open empty one, or a new one.
Spreadsheet* Desktop::spreadsheet_for(StringView path) {
  Spreadsheet* found = nullptr;
  window_.locked([&] {
    Spreadsheet* blank = nullptr;
    auto look = [&](Spreadsheet& s) {
      if (!s.manager()) return;
      uint32_t columns, rows;
      s.sheet().used_extent(&columns, &rows);
      if (s.path().equals(path)) found = &s;
      else if (!blank && s.path().empty() && !s.modified() && columns == 0 && s.sheet_count() <= 1) blank = &s;
    };
    look(spreadsheet_);
    for (auto& e : extra_sheets_) look(*e);
    if (!found) found = blank ? blank : open_spreadsheet();
    if (found) found->activate();
  });
  return found;
}

Notepad* Desktop::editor_for(StringView path) {
  Notepad* found = nullptr;
  window_.locked([&] {
    Notepad* empty = nullptr;
    auto look = [&](Notepad& n) {
      if (!n.manager()) return;
      if (n.path().equals(path)) found = &n;
      else if (!empty && n.path().empty() && !n.editor().modified() && n.editor().text().empty()) empty = &n;
    };
    look(notepad_);
    for (auto& e : extra_notepads_) look(*e);
    if (!found) found = empty ? empty : open_text_editor();
    if (found) found->activate();
  });
  return found;
}

Paint* Desktop::paint_for(StringView path) {
  Paint* found = nullptr;
  window_.locked([&] {
    Paint* blank = nullptr;
    auto look = [&](Paint& p) {
      if (!p.manager()) return;
      if (p.path().equals(path)) found = &p;
      else if (!blank && p.path().empty() && !p.canvas().modified()) blank = &p;
    };
    look(paint_);
    for (auto& e : extra_paints_) look(*e);
    if (!found) found = blank ? blank : open_paint();
    if (found) found->activate();
  });
  return found;
}

ModelEditor* Desktop::model_editor_for(StringView path) {
  ModelEditor* found = nullptr;
  window_.locked([&] {
    ModelEditor* blank = nullptr;
    auto look = [&](ModelEditor& e) {
      if (!e.manager()) return;
      if (e.path().equals(path)) found = &e;
      else if (!blank && e.path().empty() && !e.modified()) blank = &e;
    };
    look(model_editor_);
    for (auto& e : extra_model_editors_) look(*e);
    if (!found) found = blank ? blank : open_model_editor();
    if (found) found->activate();
  });
  return found;
}

AudioEditor* Desktop::audio_editor_for(StringView path) {
  AudioEditor* found = nullptr;
  window_.locked([&] {
    AudioEditor* blank = nullptr;
    auto look = [&](AudioEditor& e) {
      if (!e.manager()) return;
      if (e.path().equals(path)) found = &e;
      else if (!blank && e.path().empty() && !e.modified() && !e.document().can_undo() && !e.document().can_redo()) blank = &e;
    };
    look(audio_editor_);
    for (auto& e : extra_audio_editors_) look(*e);
    if (!found) found = blank ? blank : open_audio_editor();
    if (found) found->activate();
  });
  return found;
}

void Desktop::open_media_player(TabFrame* into) {
  window_.locked([&] {
    if (media_player_.manager()) media_player_.activate();
    else place(&media_player_, into);
  });
}

void Desktop::open_graphics_test() {
  window_.locked([&] {
    if (graphics_test_.manager()) graphics_test_.activate();
    else windows_.add_window(&graphics_test_);
  });
}

void Desktop::open_display_settings() {
  window_.locked([&] {
    display_settings_.refresh();
    if (display_settings_.manager()) display_settings_.activate();
    else windows_.add_window(&display_settings_);
  });
}

void Desktop::open_network_properties(uint32_t adapter) {
  window_.locked([&] {
    network_properties_.show_adapter(adapter);
    if (network_properties_.manager()) network_properties_.activate();
    else windows_.add_window(&network_properties_);
  });
}

void Desktop::on_network_properties(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  d->open_network_properties(d->computer_manager_.network_adapter());
}

void Desktop::open_wireless_properties(uint32_t adapter) {
  window_.locked([&] {
    wireless_properties_.show_adapter(adapter);
    if (wireless_properties_.manager()) wireless_properties_.activate();
    else windows_.add_window(&wireless_properties_);
  });
}

void Desktop::on_wireless_properties(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  d->open_wireless_properties(d->computer_manager_.wireless_adapter());
}

void Desktop::open_device_properties(HardwareGroup group, uint32_t id) {
  window_.locked([&] {
    device_properties_.show_device(group, id);
    if (device_properties_.manager()) device_properties_.activate();
    else windows_.add_window(&device_properties_);
  });
}

void Desktop::on_device_properties(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  d->open_device_properties(d->computer_manager_.device_group(), d->computer_manager_.device_id());
}

void Desktop::open_bluetooth_properties(uint32_t adapter) {
  window_.locked([&] {
    bluetooth_properties_.show_adapter(adapter);
    if (bluetooth_properties_.manager()) bluetooth_properties_.activate();
    else windows_.add_window(&bluetooth_properties_);
  });
}

void Desktop::on_bluetooth_properties(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  d->open_bluetooth_properties(d->computer_manager_.bluetooth_adapter());
}

void Desktop::open_file_properties(StringView path) {
  window_.locked([&] {
    file_properties_.show(path);
    if (file_properties_.manager()) file_properties_.activate();
    else windows_.add_window(&file_properties_);
  });
}

void Desktop::on_explorer_properties(void* self, Control& sender) {
  auto* d = static_cast<Desktop*>(self);
  String path(d->allocator_);
  path.assign(static_cast<FileExplorer&>(sender).properties_path());
  d->open_file_properties(path.view());
}

void Desktop::on_display_settings(void* self, Control&) { static_cast<Desktop*>(self)->open_display_settings(); }
bool Desktop::apply_changes_thunk(void* self) { return static_cast<Desktop*>(self)->apply_monitor_changes(); }

void Desktop::pause_drawing_thunk(void* self, bool stop) {
  auto* d = static_cast<Desktop*>(self);
  if (stop) {
    d->drawing_paused_ = d->render_loop_.running();
    if (d->drawing_paused_) d->render_loop_.stop();
  } else if (d->drawing_paused_) {
    d->drawing_paused_ = false;
    d->render_loop_.start();
  }
}

// --- Monitors ---------------------------------------------------------------------------------------

void Desktop::set_monitors(hardware::SystemMonitors* monitors) {
  monitors_ = monitors;
  display_settings_.set_monitors(monitors);
  monitors_changed();
}

bool Desktop::apply_monitor_changes() {
  if (!monitors_) return false;
  bool ok = true;
  if (changer_) {
    const bool rendering = render_loop_.running();
    if (rendering) render_loop_.stop();   // (nothing may draw while the renderer is replaced)
    graphics::IRenderer2D* renderer = changer_(changer_context_);
    ok = renderer != nullptr;
    if (ok) window_.set_renderer(*renderer);
    if (rendering) render_loop_.start();
  } else {
    monitors_->reapply();
  }
  monitors_changed();
  if (ok && !display_settings_.unconfirmed()) (void)save_monitor_layout();   // (settled: kept for the next start)
  // The pointer goes to the middle of the primary monitor if it was left outside the new desktop.
  const hardware::MonitorSlot* primary = monitors_->layout().primary();
  const gui::Point at = input_.cursor();
  if (primary && monitors_->layout().monitor_at(at.x, at.y) < 0)
    input_.set_cursor(primary->rect.x + static_cast<int32_t>(primary->rect.width / 2), primary->rect.y + static_cast<int32_t>(primary->rect.height / 2));
  else
    input_.set_cursor(at.x, at.y);   // (kept inside what is there now)
  window_.mark_dirty();
  return ok;
}

bool Desktop::save_monitor_layout() {
  if (!monitors_ || !settings_ || !monitor_layout_restored_) return false;
  String text(allocator_);
  if (!hardware::encode_monitor_layout(*monitors_, &text)) [[unlikely]] return false;
  String before(allocator_);
  if (settings_->get_text("display", "layout", &before) && before.view() == text.view()) return true;   // (unchanged: no write)
  return settings_->set_text("display", "layout", text.view());
}

hardware::LayoutRestore Desktop::restore_monitor_layout(bool use_saved) {
  hardware::LayoutRestore result;
  if (!monitors_ || !settings_) return result;
  monitor_layout_restored_ = true;
  if (!use_saved) {   // (the layout at start wins, and is what is kept)
    (void)save_monitor_layout();
    return result;
  }
  String text(allocator_);
  if (!settings_->get_bool("display", "restore_layout", true) || !settings_->get_text("display", "layout", &text)) return result;
  hardware::SystemMonitors::State before;
  monitors_->save(&before);
  result = hardware::restore_monitor_layout(*monitors_, text.view());
  if (result.status == hardware::LayoutRestore::Status::Restored || result.status == hardware::LayoutRestore::Status::Partial) {
    if (!apply_monitor_changes()) [[unlikely]] {   // (the device would not show it: back to what it showed at start)
      (void)monitors_->restore(before);
      (void)apply_monitor_changes();
      result.status = hardware::LayoutRestore::Status::NoMatch;
    }
    display_settings_.refresh();
  }
  return result;
}

void Desktop::monitors_changed() {
  if (!monitors_) return;
  window_.locked([&] {
    using hardware::MonitorRect;
    const hardware::MonitorLayout& layout = monitors_->layout();
    const bool several = layout.count() > 1;
    // The pointer may be on any monitor that is there.
    {
      kernel::ScopedMutex guard(pointer_lock_);
      monitor_rect_count_ = 0;
      for (uint32_t i = 0; i < layout.count(); ++i)
        if (layout.at(i).enabled) monitor_rects_[monitor_rect_count_++] = layout.at(i).rect;
    }
    if (!several) {
      win32_windows_.set_monitors({}, {});
      x11_windows_.set_monitors({}, {});
      remote_apps_.set_monitors({}, {});
      wayland_windows_.set_monitors({}, {});
      toasts_.clear_area();
      display_settings_.refresh();
      return;
    }
    if (!taskbar_in_surface_) {   // the taskbar is placed by hand, above the windows (the docked arrangement is for one screen)
      window_.remove(&taskbar_);
      taskbar_.set_dock(DockStyle::None);
      surface_.add(&taskbar_);
      taskbar_in_surface_ = true;
    }
    const hardware::MonitorSlot* primary = layout.primary();
    gui::Rect2D regions[hardware::MonitorLayout::kMaxMonitors], areas[hardware::MonitorLayout::kMaxMonitors];
    uint32_t count = 0;
    auto to_rect = [](const MonitorRect& r) { return gui::Rect2D{r.x, r.y, r.width, r.height}; };
    if (primary) {
      regions[count] = to_rect(primary->rect);
      areas[count] = regions[count];
      areas[count].height = areas[count].height > static_cast<uint32_t>(kTaskbarHeight) ? areas[count].height - static_cast<uint32_t>(kTaskbarHeight) : 0;
      taskbar_.set_bounds({primary->rect.x, primary->rect.bottom() - kTaskbarHeight, primary->rect.width, static_cast<uint32_t>(kTaskbarHeight)});
      ++count;
    }
    for (uint32_t i = 0; i < layout.count(); ++i) {
      const hardware::MonitorSlot& s = layout.at(i);
      if (!s.enabled || &s == primary) continue;
      regions[count] = to_rect(s.rect);
      areas[count] = regions[count];
      ++count;
    }
    surface_.set_regions(regions, count);
    windows_.set_areas(areas, count);
    win32_windows_.set_monitors(ArrayView<const gui::Rect2D>(regions, count), ArrayView<const gui::Rect2D>(areas, count));
    x11_windows_.set_monitors(ArrayView<const gui::Rect2D>(regions, count), ArrayView<const gui::Rect2D>(areas, count));
    remote_apps_.set_monitors(ArrayView<const gui::Rect2D>(regions, count), ArrayView<const gui::Rect2D>(areas, count));
    wayland_windows_.set_monitors(ArrayView<const gui::Rect2D>(regions, count), ArrayView<const gui::Rect2D>(areas, count));
    if (count) toasts_.set_area(areas[0]);   // the primary monitor above its taskbar
    display_settings_.refresh();
  });
}

// Keeps the pointer on a monitor. (Runs on the thread that delivers input.)
void Desktop::confine_pointer(void* self, int32_t* x, int32_t* y) {
  auto* d = static_cast<Desktop*>(self);
  kernel::ScopedMutex guard(d->pointer_lock_);
  const uint32_t n = d->monitor_rect_count_;
  if (n == 0) return;
  int32_t best = -1;
  uint64_t best_distance = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const hardware::MonitorRect& r = d->monitor_rects_[i];
    if (r.contains(*x, *y)) return;
    const int32_t cx = *x < r.x ? r.x : *x >= r.right() ? r.right() - 1 : *x;
    const int32_t cy = *y < r.y ? r.y : *y >= r.bottom() ? r.bottom() - 1 : *y;
    const int64_t dx = int64_t{*x} - cx, dy = int64_t{*y} - cy;
    const uint64_t distance = static_cast<uint64_t>(dx * dx + dy * dy);
    if (best < 0 || distance < best_distance) {
      best = static_cast<int32_t>(i);
      best_distance = distance;
    }
  }
  const hardware::MonitorRect& r = d->monitor_rects_[best];
  *x = *x < r.x ? r.x : *x >= r.right() ? r.right() - 1 : *x;
  *y = *y < r.y ? r.y : *y >= r.bottom() ? r.bottom() - 1 : *y;
}

void Desktop::open_about() {
  window_.locked([&] {
    if (about_.manager()) about_.activate();
    else windows_.add_window(&about_);
  });
}
void Desktop::on_about_ok(void* self, Control&) { static_cast<Desktop*>(self)->about_.close(); }

void Desktop::open_notifications() {
  window_.locked([&] {
    notification_log_.refresh(toasts_);
    if (notification_log_.manager()) notification_log_.activate();
    else windows_.add_window(&notification_log_);
    window_.set_focus(&notification_log_.close_button());   // (the default button: Enter closes, the arrow keys are a Tab away)
    update_notifications_button();   // (they have been looked at now: the button goes)
  });
}
void Desktop::on_notifications(void* self, Control&) { static_cast<Desktop*>(self)->open_notifications(); }

int32_t Desktop::tray_width() const {
  return 180 + notify_width_ + (vpn_connections_.vpn() ? VpnTrayIcon::kWidth : 0) + (battery_shown_ ? BatteryTrayIcon::kWidth : 0) + remote_apps_.tray_width();
}

void Desktop::set_vpn(network::vpn::IVpnControl* vpn) {
  window_.locked([&] {
    vpn_connections_.set_vpn(vpn);
    tray_.set_size(tray_width(), 0);
    window_.layout();
  });
}

void Desktop::set_battery(IBatterySettings* battery) {
  battery_settings_.set_battery(battery);   // (reads the firmware: not under the window's lock)
  battery_ = battery;
  battery_limit_second_ = polled_battery_second_ = ~0ull;
  poll_battery();
}

// The icon follows the battery: shown while one is present, filled as far as it is charged. The charge limit (for the tooltip) is read
// less often, and at once while Battery Settings is open (it may just have been changed there).
void Desktop::poll_battery() {
  IBatterySettings* battery = battery_;
  const TaskBattery status = battery ? battery->status() : TaskBattery();
  const uint64_t second = polled_battery_second_ == ~0ull ? 0 : polled_battery_second_;
  const bool settings_open = battery_settings_.manager() != nullptr;
  if (battery && (battery_limit_second_ == ~0ull || settings_open || battery_settings_were_open_ || second - battery_limit_second_ >= 60)) {
    battery_limit_ = battery->charge_limit();   // (once more after the window closed: OK may have just applied a limit)
    battery_limit_second_ = second;
  }
  battery_settings_were_open_ = settings_open;
  if (!battery) battery_limit_ = BatteryChargeLimit();
  battery_icon_.set_status(status, battery_limit_);
  if (status.present == battery_shown_) return;
  window_.locked([&] {
    battery_shown_ = status.present;
    battery_icon_.set_visible(status.present);
    if (!status.present) tray_tip_.hide();
    tray_.set_size(tray_width(), 0);
    window_.layout();
  });
}

void Desktop::open_battery_settings() {
  if (!battery_settings_.manager()) battery_settings_.reload();   // (one that is open keeps what was chosen in it)
  window_.locked([&] {
    if (battery_settings_.manager()) battery_settings_.activate();
    else windows_.add_window(&battery_settings_);
  });
}
void Desktop::on_battery_settings(void* self, Control&) { static_cast<Desktop*>(self)->open_battery_settings(); }
void Desktop::on_battery_properties(void* self, Control&) { static_cast<Desktop*>(self)->open_device_properties(HardwareGroup::Batteries, 0); }

// The battery's tooltip: above its icon while the pointer is on it or it has the keyboard, following what it says.
void Desktop::on_battery_hint(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  BatteryTrayIcon& icon = d->battery_icon_;
  if (!icon.wants_hint() || !icon.visible() || icon.hint().empty() || !d->tray_tip_.set_text(icon.hint())) {
    d->tray_tip_.hide();
    return;
  }
  const int32_t x = d->taskbar_.bounds().x + d->tray_.bounds().x + icon.bounds().x - d->surface_.bounds().x;
  d->tray_tip_.show_at(x, static_cast<int32_t>(d->surface_.bounds().height));
}

void Desktop::open_vpn_connections() {
  window_.locked([&] { static_cast<void>(vpn_connections_.open()); });
}
void Desktop::on_vpn_connections(void* self, Control&) { static_cast<Desktop*>(self)->open_vpn_connections(); }

// The padlock's tooltip: shown above it while the pointer is on it or it has the keyboard, and following what it says.
void Desktop::on_vpn_hint(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  VpnTrayIcon& padlock = d->vpn_connections_.tray_icon();
  if (!padlock.wants_hint() || !padlock.visible() || padlock.hint().empty() || !d->tray_tip_.set_text(padlock.hint())) {
    d->tray_tip_.hide();
    return;
  }
  // (the surface is above the taskbar: a point at its bottom edge puts the tip above the padlock)
  const int32_t x = d->taskbar_.bounds().x + d->tray_.bounds().x + padlock.bounds().x - d->surface_.bounds().x;
  d->tray_tip_.show_at(x, static_cast<int32_t>(d->surface_.bounds().height));
}

// A RemoteApp notification icon's tooltip, above the icon under the pointer or with the keyboard.
void Desktop::on_remote_tray_hint(void* self, Control& control) {
  auto* d = static_cast<Desktop*>(self);
  auto& icons = static_cast<RemoteTrayIcons&>(control);
  if (!icons.wants_hint() || !icons.visible() || icons.hint().empty() || !d->tray_tip_.set_text(icons.hint())) {
    d->tray_tip_.hide();
    return;
  }
  const int32_t x = d->taskbar_.bounds().x + d->tray_.bounds().x + icons.bounds().x + icons.hint_x() - d->surface_.bounds().x;
  d->tray_tip_.show_at(x, static_cast<int32_t>(d->surface_.bounds().height));
}

void Desktop::update_notifications_button() {
  const uint32_t serial = toasts_.missed_serial();
  if (notification_log_.manager()) {   // open: it shows them as they come, and none is unseen
    if (notification_log_.shown_serial() != serial) notification_log_.refresh(toasts_);
    seen_missed_ = serial;
  }
  uint32_t unseen = serial - seen_missed_;
  if (unseen > toasts_.missed_count()) unseen = toasts_.missed_count();   // (only the newest are kept)
  if (unseen == indicated_missed_) return;
  indicated_missed_ = unseen;
  int32_t width = 0;
  if (unseen) {
    String number(allocator_), text(allocator_);
    number.append_uint(unseen);
    format_message(&text, "Notifications: %1", number.view());
    width = Painter::text_width(text.view()) + 16;
    notify_button_.set_text(text.view());
    notify_button_.set_size(width, 0);
  }
  notify_button_.set_visible(unseen != 0);
  notify_width_ = width;
  tray_.set_size(tray_width(), 0);
  window_.layout();
}

void Desktop::cycle_same_program(bool forward) {
  window_.locked([&] {
    // The program of a window is that of the tab it shows.
    auto kind_of = [](Frame* f) {
      TabFrame* tabs = f->as_tabs();
      Frame* shown = tabs ? tabs->selected() : f;
      return shown ? shown->app_kind() : static_cast<uint8_t>(kAppNone);
    };
    Frame* active = windows_.active();
    if (!active || kind_of(active) == kAppNone) return;
    const uint32_t count = windows_.window_count();
    uint32_t at = count;
    for (uint32_t i = 0; i < count; ++i)
      if (windows_.window_at(i) == active) at = i;
    if (at == count) return;
    for (uint32_t step = 1; step < count; ++step) {
      Frame* f = windows_.window_at(forward ? (at + step) % count : (at + count - step) % count);
      if (!f->in_taskbar() || kind_of(f) != kind_of(active)) continue;
      windows_.activate(f);
      return;
    }
  });
}

void Desktop::ask_shut_down() { shutdown_dialog_.show(windows_); }

Frame* Desktop::unsaved_frame() {
  Frame* found = nullptr;
  auto look = [&](Frame& f, bool modified) {
    if (!found && f.manager() && modified) found = &f;
  };
  look(notepad_, notepad_.editor().modified());
  for (auto& n : extra_notepads_) look(*n, n->editor().modified());
  look(paint_, paint_.canvas().modified());
  for (auto& p : extra_paints_) look(*p, p->canvas().modified());
  look(model_editor_, model_editor_.modified());
  for (auto& e : extra_model_editors_) look(*e, e->modified());
  look(audio_editor_, audio_editor_.modified());
  for (auto& e : extra_audio_editors_) look(*e, e->modified());
  look(spreadsheet_, spreadsheet_.modified());
  for (auto& s : extra_sheets_) look(*s, s->modified());
  look(word_processor_, word_processor_.view().modified());
  for (auto& w : extra_writers_) look(*w, w->view().modified());
  look(presenter_, presenter_.modified());
  for (auto& p : extra_presenters_) look(*p, p->modified());
  look(video_editor_, video_editor_.modified());
  for (auto& e : extra_video_editors_) look(*e, e->modified());
  look(database_query_, database_query_.any_modified());
  look(bible_, bible_.note_modified());
  for (auto& q : extra_queries_) look(*q, q->any_modified());
  return found;
}

// A confirmed shutdown goes on here, a step at a time (from pump(), and once straight from the answer): while a question, a Save As dialog or a save is
// still under way nothing happens; then the next window with unsaved changes is brought forward and closed the ordinary way, which makes it ask. A window
// that was asked and is still there with its changes means the user chose Cancel (or the save failed): the shutdown is off, and what is still open stays
// exactly as it is.
void Desktop::continue_shutdown() {
  if (!shutdown_pending()) return;
  if (!window_.wait_for_handlers(0)) return;   // (an answer is still being carried out)
  window_.locked([&] {
    if (!shutdown_pending() || windows_.has_modal()) return;
    Frame* next = unsaved_frame();
    if (!next) {
      __atomic_store_n(&shutdown_pending_, false, __ATOMIC_RELEASE);
      shutdown_asked_ = nullptr;
      request_shutdown();
      return;
    }
    if (next == shutdown_asked_) {
      __atomic_store_n(&shutdown_pending_, false, __ATOMIC_RELEASE);
      __atomic_store_n(&restart_requested_, false, __ATOMIC_RELEASE);   // (called off: a later shutdown is not a restart)
      shutdown_asked_ = nullptr;
      return;
    }
    shutdown_asked_ = next;
    if (Frame* host = next->host())
      if (TabFrame* tabs = host->as_tabs()) tabs->select_tab(next);
    next->activate();
    next->close();   // (asks Save / Don't Save / Cancel; a window that does not ask just closes, and the next step looks again)
  });
}

void Desktop::on_computer_manager(void* self, Control&) { static_cast<Desktop*>(self)->open_computer_manager(); }
void Desktop::on_video_viewer(void* self, Control&) { static_cast<Desktop*>(self)->open_video_viewer(); }

void Desktop::open_video_viewer() {
  if (video_viewer_.manager()) {
    video_viewer_.activate();
  } else {
    video_viewer_.update(now_us_);
    windows_.add_window(&video_viewer_);
  }
}
void Desktop::on_paint(void* self, Control&) { static_cast<Desktop*>(self)->open_paint(); }
void Desktop::on_model_editor(void* self, Control&) { static_cast<Desktop*>(self)->open_model_editor(); }
void Desktop::on_audio_editor(void* self, Control&) { static_cast<Desktop*>(self)->open_audio_editor(); }
void Desktop::on_media_player(void* self, Control&) { static_cast<Desktop*>(self)->open_media_player(); }
void Desktop::on_graphics_test(void* self, Control&) { static_cast<Desktop*>(self)->open_graphics_test(); }
void Desktop::on_text_editor(void* self, Control&) { static_cast<Desktop*>(self)->open_text_editor(); }
void Desktop::on_spreadsheet(void* self, Control&) { static_cast<Desktop*>(self)->open_spreadsheet(); }
void Desktop::on_word_processor(void* self, Control&) { static_cast<Desktop*>(self)->open_word_processor(); }
void Desktop::on_presenter(void* self, Control&) { static_cast<Desktop*>(self)->open_presenter(); }
void Desktop::on_video_editor(void* self, Control&) { static_cast<Desktop*>(self)->open_video_editor(); }
void Desktop::on_pdf_viewer(void* self, Control&) { static_cast<Desktop*>(self)->open_pdf_viewer(); }
void Desktop::on_pdf_web(void* self, Control& sender) {      // (only PDF Viewers fire this and the next one)
  auto* d = static_cast<Desktop*>(self);
  String address(d->allocator_);
  d->window_.locked([&] { (void)address.assign(static_cast<PdfViewer&>(sender).address_to_open()); });
  if (WebBrowser* web = address.empty() ? nullptr : d->open_web_browser()) (void)web->navigate(address);
}
void Desktop::on_pdf_file(void* self, Control& sender) {
  auto* d = static_cast<Desktop*>(self);
  String path(d->allocator_);
  uint32_t page = 0;
  d->window_.locked([&] {
    (void)path.assign(static_cast<PdfViewer&>(sender).file_to_open());
    page = static_cast<PdfViewer&>(sender).page_to_open();
  });
  if (path.empty()) return;
  if (!PdfViewer::is_pdf_name(path)) (void)d->open_path(path);
  else if (PdfViewer* viewer = d->pdf_viewer_for(path)) (void)viewer->open_file(path, page);
}
void Desktop::on_database_query(void* self, Control&) { static_cast<Desktop*>(self)->open_database_query(); }
void Desktop::on_web_browser(void* self, Control&) { static_cast<Desktop*>(self)->open_web_browser(); }
void Desktop::on_explorer_file(void* self, Control& sender) {
  auto* d = static_cast<Desktop*>(self);
  d->open_file(static_cast<FileExplorer&>(sender).opened_file());   // (only explorers fire this)
}

bool Desktop::can_show(StringView name) {
  if (Paint::is_picture_name(name) || Spreadsheet::is_sheet_name(name) || WordProcessor::is_document_name(name) || Presenter::is_presentation_name(name) || VideoEditor::is_project_name(name) || ModelEditor::is_model_name(name) || AudioEditor::is_project_name(name) || PdfViewer::is_pdf_name(name) || MediaPlayer::is_media_name(name)) return true;
  constexpr StringView kTexts[] = {".txt", ".md", ".sql", ".ini", ".log", ".xml", ".json", ".c", ".h", ".cpp", ".py", ".js", ".css"};
  for (const StringView ending : kTexts)
    if (name.size() > ending.size() && name.last(ending.size()).equals_ignore_case(ending)) return true;
  return false;
}

void Desktop::open_file(StringView file) {
  if (fs_) {   // programs cannot be run yet: say so instead of showing the bytes as text
    const exe::ExecutableKind kind = exe::identify_executable_file(*fs_, file);
    if (kind != exe::ExecutableKind::None) {
      // (nothing to decide and nothing went wrong with the file: information, titled with the file it is about)
      const uint64_t slash = file.rfind('/');
      const StringView name = slash == StringView::npos ? file : file.substr(slash + 1);
      String message(allocator_);
      if (format_message(&message, "\"%1\" is a program. Programs cannot be started by opening them yet. Start it from a terminal instead.", name))
        gui::NoticeDialog::post(&notice_dialog_, &windows_, gui::NoticeKind::Information, message.view(), name);
      return;
    }
  }
  if (Paint::is_picture_name(file)) {  // pictures open in Paint, everything else as text
    if (Paint* paint = paint_for(file)) paint->open_file(file);
    return;
  }
  if (DatabaseQuery::is_sql_name(file)) {   // SQL files open in the database query window
    if (DatabaseQuery* query = database_query_for(file)) query->open_file(file);
    return;
  }
  if (Spreadsheet::is_sheet_name(file)) {   // Excel, OpenDocument, CSV and other sheets open in the spreadsheet
    if (Spreadsheet* sheet = spreadsheet_for(file)) sheet->open_file(file);
    return;
  }
  if (WordProcessor::is_document_name(file)) {   // Word, OpenDocument, Works and Rich Text documents open in the word processor
    if (WordProcessor* writer = word_processor_for(file)) writer->open_file(file);
    return;
  }
  if (Presenter::is_presentation_name(file)) {   // PowerPoint presentations open in Presenter
    if (Presenter* presenter = presenter_for(file)) presenter->open_file(file);
    return;
  }
  if (VideoEditor::is_project_name(file)) {   // video projects open in the Video Editor
    if (VideoEditor* editor = video_editor_for(file)) editor->open_file(file);
    return;
  }
  if (ModelEditor::is_model_name(file)) {   // 3D models open in the 3D Editor
    if (ModelEditor* editor = model_editor_for(file)) editor->open_file(file);
    return;
  }
  if (AudioEditor::is_project_name(file)) {   // audio projects open in the Audio Editor
    if (AudioEditor* editor = audio_editor_for(file)) editor->open_file(file);
    return;
  }
  if (PdfViewer::is_pdf_name(file)) {
    if (PdfViewer* viewer = pdf_viewer_for(file)) (void)viewer->open_file(file);
    return;
  }
  if (bible::is_module_name(file)) {   // e-Sword modules are added to the Bible program
    if (BibleReader* reader = open_bible()) reader->add_module(file);
    return;
  }
  if (KnowledgeWindow::is_library_name(file)) {   // ZIM archives are added to the Knowledge Base
    if (KnowledgeWindow* base = open_knowledge()) base->import_file(file);
    return;
  }
  if (MediaPlayer::is_media_name(file)) {   // sound and video open in the media player
    open_media_player();
    media_player_.open_file(file);
    return;
  }
  if (Notepad* editor = editor_for(file)) editor->open_file(file);
}

bool Desktop::open_path(StringView path) {
  if (!fs_) return false;
  filesystem::DirectoryEntry entry;
  const bool root = path.equals("/");
  if (!root && fs_->stat(path, &entry) != filesystem::Status::Ok) return false;
  if (!root && entry.type != filesystem::NodeType::Directory) {
    open_file(path);
    return true;
  }
  FileExplorer* target = nullptr;
  window_.locked([&] {
    if (explorer_.manager()) target = &explorer_;
    for (auto& e : extra_explorers_)
      if (!target && e->manager()) target = e.get();
    if (!target) target = open_explorer();
    if (target) target->activate();
  });
  return target && target->open_folder(path);
}

void Desktop::on_terminal_path(void* self, Control& sender) {
  static_cast<Desktop*>(self)->open_path(static_cast<Terminal&>(sender).opened_path());
}
Desktop::~Desktop() {
  bible_.shut_down();
  assistant_.shut_down();      // (its thread opens applications through this object)
  maps_.shut_down();
  knowledge_.shut_down();
  education_.shut_down();
  pdf_viewer_.shut_down();
  for (const UniquePointer<PdfViewer>& viewer : extra_pdfs_) viewer->shut_down();
  copy_progress_.cancel();
  copy_progress_.wait_until_idle(30000000);
  window_.wait_for_background(30000000);
  service_workers_.stop_all();   // (the workers borrow the main browser's network: they go before it)
  service_workers_.set_host(nullptr);
  vpn_connections_.set_vpn(nullptr);   // (the VPN's questions go unanswered from here on)
  // (they are members that go before the panels holding them)
  static_cast<void>(tray_.remove(&vpn_connections_.tray_icon()));
  static_cast<void>(tray_.remove(&battery_icon_));
  remote_apps_.remove_from_tray(tray_);
  static_cast<void>(surface_.remove(&tray_tip_));
  // The tabbed windows go before the applications in them, some of which still change their title then (a media player closes its file).
  for (const UniquePointer<TabFrame>& host : hosts_)
    while (Frame* tab = host->tab_at(0)) static_cast<void>(host->remove_tab(tab));
}

void Desktop::on_copy_finished(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  d->refresh_explorers();
  if (!d->copy_progress_.message().empty()) d->notice_dialog_.show(d->windows_, NoticeKind::Error, d->copy_progress_.message(), d->copy_progress_.title());   // (titled like the window that showed the copy)
}
void Desktop::on_files_changed(void* self, Control&) { static_cast<Desktop*>(self)->refresh_explorers(); }
void Desktop::on_explorer(void* self, Control&) { static_cast<Desktop*>(self)->open_explorer(); }
void Desktop::on_about(void* self, Control&) { static_cast<Desktop*>(self)->open_about(); }
void Desktop::on_shut_down(void* self, Control&) { static_cast<Desktop*>(self)->ask_shut_down(); }

void Desktop::on_system_installer(void* self, Control&) { static_cast<Desktop*>(self)->open_system_installer(); }

void Desktop::on_shutdown_answer(void* self, Control&) {
  auto* d = static_cast<Desktop*>(self);
  if (!d->shutdown_dialog_.accepted()) return;
  __atomic_store_n(&d->restart_requested_, false, __ATOMIC_RELEASE);   // (Shut Down turns the machine off, whatever a restart asked for before)
  d->window_.locked([&] { d->shutdown_asked_ = nullptr; });
  __atomic_store_n(&d->shutdown_pending_, true, __ATOMIC_RELEASE);
  d->continue_shutdown();   // (with nothing unsaved and nothing else going on, this is the shutdown; otherwise pump() goes on with it)
}

uint32_t format_date_time(const DateTime& t, char* out) {
  auto two = [&](uint32_t at, uint32_t v) {
    out[at] = static_cast<char>('0' + (v / 10) % 10);
    out[at + 1] = static_cast<char>('0' + v % 10);
  };
  uint32_t hour12 = t.hour % 12;
  if (hour12 == 0) hour12 = 12;
  two(0, t.month);
  out[2] = '/';
  two(3, t.day);
  out[5] = '/';
  two(6, t.year / 100);
  two(8, t.year % 100);
  out[10] = ' ';
  two(11, hour12);
  out[13] = ':';
  two(14, t.minute);
  out[16] = ' ';
  out[17] = t.hour < 12 ? 'A' : 'P';
  out[18] = 'M';
  out[19] = 0;
  return 19;
}

bool Desktop::start() {
  const bool handlers = window_.start_handler_thread();
  const bool rendering = render_loop_.start();
  if (handlers && rendering) return true;
  stop();
  return false;
}

void Desktop::stop() {
  render_loop_.stop();
  window_.stop_handler_thread();
  // The threads of the windows that use the network and the files: those are the caller's, made after the desktop, so they go before it does. (The App
  // Manager's fetched its lists on a first start while the root certificates under its connection were freed.)
  app_manager_.stop_work();
  web_browser_.stop_work();
  for (const UniquePointer<WebBrowser>& browser : extra_browsers_) browser->stop_work();
  email_.stop_work();
  for (const UniquePointer<Email>& email : extra_emails_) email->stop_work();
  knowledge_.shut_down();
  education_.shut_down();
  pdf_viewer_.shut_down();
  for (const UniquePointer<PdfViewer>& viewer : extra_pdfs_) viewer->shut_down();
}

bool Desktop::step(uint64_t uptime_us) {
  pump(uptime_us);
  if (!window_.dirty()) return false;
  window_.render();
  return true;
}

void Desktop::pump(uint64_t uptime_us) {
  __atomic_store_n(&now_us_, uptime_us, __ATOMIC_RELAXED);
  window_.tick(uptime_us);
  input_.pump();
  continue_shutdown();
  win32_windows_.pump(windows_);
  x11_windows_.pump(windows_);
  wayland_windows_.pump(windows_);
  if (remote_apps_.pump()) {   // (a RemoteApp program's notification icons came or went)
    window_.locked([&] {
      tray_.set_size(tray_width(), 0);
      window_.layout();
    });
  }
  {
    // The program the user is working with gets a larger share of the GPU (docs/GpuScheduling.md): the process of the active window, if it is a program's.
    uint64_t foreground = win32_windows_.foreground_process();
    if (!foreground) foreground = x11_windows_.foreground_process();
    if (!foreground) foreground = wayland_windows_.foreground_process();
    if (foreground != gpu_foreground_ && gpu_foreground_hook_) gpu_foreground_hook_(gpu_foreground_context_, foreground);
    gpu_foreground_ = foreground;
  }
  web_browser_.tick(uptime_us);
  if (knowledge_.manager()) knowledge_.tick(uptime_us);
  if (education_.manager()) education_.tick(uptime_us);
  toasts_.tick(uptime_us);
  window_.locked([&] { update_notifications_button(); });
  if (media_player_.manager()) window_.locked([&] { media_player_.pump(); });
  web_notifications_.pump();
  if (browser_store_ && browser_data_restored_ && uptime_us - last_browser_save_us_ > 30000000ull) {   // (the data of the browser is saved when it changed, at most every half minute)
    last_browser_save_us_ = uptime_us;
    if (cookie_jar_.version() != saved_cookie_version_ || local_storage_.version() != saved_storage_version_ || cache_store_.version() != saved_cache_version_ ||
        service_workers_.version() != saved_worker_version_)
      save_browser_data();
  }
  for (uint64_t i = 0; i < extra_browsers_.count(); ++i) extra_browsers_[i]->tick(uptime_us);
  if (transfer_.manager()) transfer_.tick(uptime_us);
  for (uint64_t i = 0; i < extra_transfers_.count(); ++i)
    if (extra_transfers_[i]->manager()) extra_transfers_[i]->tick(uptime_us);
  if (remote_.manager()) remote_.tick();
  for (uint64_t i = 0; i < extra_remotes_.count(); ++i)
    if (extra_remotes_[i]->manager()) extra_remotes_[i]->tick();
  if (__atomic_exchange_n(&reap_needed_, false, __ATOMIC_ACQ_REL)) reap_closed();
  // Watchdog: a changed window that the render thread has not redrawn for seconds means that thread (or
  // whatever it is waiting for - the GPU, the UI lock) is stuck. Say so where it can be read afterwards.
  if (render_loop_.running() && diagnostic_) {
    const uint32_t frames = render_loop_.frames();
    if (!watching_ || frames != last_frames_ || !window_.dirty()) {
      watching_ = true;
      last_frames_ = frames;
      stall_since_us_ = uptime_us;
    } else if (uptime_us - stall_since_us_ > 3000000 && uptime_us - stall_reported_us_ > 5000000) {
      stall_reported_us_ = uptime_us;
      char text[64] = "desktop: no frame drawn for    s although the window changed\n";
      const uint64_t seconds = (uptime_us - stall_since_us_) / 1000000;
      text[27] = seconds >= 100 ? static_cast<char>('0' + (seconds / 100) % 10) : ' ';
      text[28] = seconds >= 10 ? static_cast<char>('0' + (seconds / 10) % 10) : ' ';
      text[29] = static_cast<char>('0' + seconds % 10);
      diagnostic_(text);
    }
  }
  const uint64_t second = uptime_us / 1000000;
  if (monitors_ && second != polled_monitors_second_) {
    polled_monitors_second_ = second;
    if (monitors_->poll()) apply_monitor_changes();
  }
  const uint64_t quarter = uptime_us / 250000;
  if (quarter != polled_quarter_) {
    polled_quarter_ = quarter;
    if (bluetooth_properties_.manager()) bluetooth_properties_.update();
    vpn_connections_.tick();   // (the padlock, and a question the VPN waits on)
  }
  // the Video Viewer shows the newest picture while it is open, and watches nothing once closed
  if (video_viewer_.manager()) video_viewer_.update(uptime_us);
  else video_viewer_.stop_watching();
  if (second != polled_second_) {
    polled_second_ = second;
    if (network_properties_.manager()) network_properties_.update();
    if (wireless_properties_.manager()) wireless_properties_.update();
    if (device_properties_.manager()) device_properties_.update();
    if (battery_settings_.manager()) battery_settings_.update();
    if (battery_ && (polled_battery_second_ == ~0ull || second - polled_battery_second_ >= 5)) {   // (a few reads of the embedded controller)
      polled_battery_second_ = second;
      poll_battery();
    }
    display_settings_.tick();
    if (computer_manager_.manager()) computer_manager_.update(uptime_us);
    DateTime now;
    const bool ok = clock_source_ && clock_source_(clock_context_, &now);
    if (ok) {   // the appointments whose reminder time has come (looked at when the minute changes)
      const int64_t minutes = calendar_minutes(now);
      if (minutes >= 0 && minutes != calendar_checked_) {
        calendar_checked_ = minutes;
        announce_calendar(minutes);
      }
    }
    // The label only changes when the minute does; ~0 stands for "no time".
    const uint64_t packed = ok ? ((((uint64_t{now.year} * 13 + now.month) * 32 + now.day) * 24 + now.hour) * 60 + now.minute) : ~0ull - 1;
    if (packed != shown_) {
      shown_ = packed;
      char text[24];
      if (ok) {
        clock_.set_text(StringView(text, format_date_time(now, text)));
      } else {
        clock_.set_text("--/--/---- --:-- --");
      }
    }
  }
}

}  // namespace desktop
