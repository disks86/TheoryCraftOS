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

// The desktop shell: a full-screen root window holding the desktop surface - where the window manager
// stacks application windows - and a taskbar along the bottom with the Start button (its menu opens
// upwards), the window switcher in the space in between, and the clock. The Start menu offers "File Explorer", "Computer Manager", "Text Editor", "Terminal", "Calculator", "Calendar", "To-Do", "Maps", "Paint", "3D Editor", "Media Player", "3D Test",
// then the Windows and Linux applications installed on the system as "Name (Windows)" / "Name (Linux)" (InstalledApps.hpp: their Start menu
// shortcuts and desktop entries, looked for again each time the menu opens; one starts in a new Terminal window),
// "Notifications" (what the toasts said, for whoever missed one) and "About TheoryCraftOS" (ordinary windows; a second File Explorer, Text Editor or Paint opens a new window next to the first, as many as wanted,
// and files can be dragged from one explorer to another or onto an editor) and "Shut Down...", which asks for confirmation in a modal dialog and then only
// requests the shutdown (shutdown_requested()): the boot code owns the hardware and does the orderly
// power-off once the desktop loop returns.
#pragma once
#include "Desktop/DesktopSurface.hpp"
#include "Desktop/DisplaySettings.hpp"
#include "Desktop/DeviceProperties.hpp"
#include "Desktop/NetworkProperties.hpp"
#include "Desktop/BatterySettings.hpp"
#include "Desktop/BatteryTrayIcon.hpp"
#include "Desktop/BluetoothProperties.hpp"
#include "Desktop/WirelessProperties.hpp"
#include "Desktop/ColorDialog.hpp"
#include "Desktop/CopyProgressDialog.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/PrintDialog.hpp"
#include "Desktop/FileExplorer.hpp"
#include "Desktop/FileProperties.hpp"
#include "Desktop/Graphics3DTest.hpp"
#include "Desktop/MediaPlayer.hpp"
#include "Desktop/Calculator.hpp"
#include "Desktop/VideoViewer.hpp"
#include "Desktop/Calendar.hpp"
#include "Desktop/CalendarStore.hpp"
#include "Desktop/AppManager.hpp"
#include "Desktop/AssistantWindow.hpp"
#include "Desktop/EducationWindow.hpp"
#include "Desktop/KnowledgeWindow.hpp"
#include "Desktop/MapsWindow.hpp"
#include "Desktop/BibleReader.hpp"
#include "Desktop/Todo.hpp"
#include "Desktop/TodoStore.hpp"
#include "Desktop/Email.hpp"
#include "Desktop/EmailStore.hpp"
#include "Network/Mail/MailTransport.hpp"
#include "Desktop/TransferClient.hpp"
#include "Desktop/RemoteDesktop.hpp"
#include "Desktop/Notepad.hpp"
#include "Desktop/NotificationLog.hpp"
#include "Desktop/VpnConnections.hpp"
#include "Gui/Controls/Tooltip.hpp"
#include "Database/DatabaseManager.hpp"
#include "Desktop/DatabaseQuery.hpp"
#include "Desktop/DatabaseSources.hpp"
#include "Desktop/WebBrowser.hpp"
#include "Desktop/WebAudio.hpp"
#include "Desktop/WebNotifications.hpp"
#include "Browser/CacheStore.hpp"
#include "Browser/ServiceWorker.hpp"
#include "Desktop/BrowserStore.hpp"
#include "Desktop/SessionStore.hpp"
#include "Hardware/Monitor/MonitorLayoutStore.hpp"
#include "Desktop/Spreadsheet.hpp"
#include "Desktop/WordProcessor.hpp"
#include "Desktop/PdfViewer.hpp"
#include "Desktop/Presenter.hpp"
#include "Desktop/VideoEditor.hpp"
#include "Desktop/AudioEditor.hpp"
#include "Desktop/Paint.hpp"
#include "Desktop/ModelEditor.hpp"
#include "Desktop/InstalledApps.hpp"
#include "Desktop/ProgramLauncher.hpp"
#include "Desktop/Terminal.hpp"
#include "Desktop/ComputerManager.hpp"
#include "Desktop/Preferences.hpp"
#include "Desktop/SystemInstaller.hpp"
#include "Desktop/RemoteApps.hpp"
#include "Desktop/Win32Windows.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/MenuButton.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ToastCenter.hpp"
#include "Gui/InputPump.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/RenderLoop.hpp"
#include "Gui/Window.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Windows/TabFrame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Gui/Windows/WindowSwitcher.hpp"
#include "Hardware/Backlight/IBacklight.hpp"
#include "Hardware/Pen/PenMouse.hpp"
#include "Hardware/Monitor/SystemMonitors.hpp"

namespace desktop {

struct DateTime {
  uint16_t year = 0;
  uint8_t month = 0, day = 0;  // 1-based
  uint8_t hour = 0, minute = 0;  // 24-hour clock
};

// Where the taskbar clock gets the local time from; false if it cannot be read right now.
using ClockSource = bool (*)(void* context, DateTime* out);

// "MM/dd/yyyy hh:mm AM" - 12-hour clock, always 19 characters. `out` needs room for 20. Returns the length.
uint32_t format_date_time(const DateTime& time, char* out);

class Desktop {
 public:
  static constexpr int32_t kTaskbarHeight = 32;
  // What gui::Frame::app_kind() says about a program's windows.
  enum AppKind : uint8_t { kAppNone, kAppExplorer, kAppEditor, kAppPaint, kAppTerminal, kAppMedia, kAppSheet, kAppDatabase, kAppBrowser, kAppCalculator, kAppCalendar, kAppTodo, kAppAppManager, kAppWriter, kAppPresenter, kAppTransfer, kAppRemote, kAppAssistant, kAppMaps, kAppBible, kAppKnowledge, kAppPdf, kAppEducation, kAppVideoEditor, kAppEmail, kAppModelEditor, kAppAudioEditor };

  // The devices may be null (a machine without a mouse still shows the desktop).
  Desktop(allocators::IAllocator& allocator, graphics::IRenderer2D& renderer, hardware::IKeyboard* keyboard,
          hardware::IMouse* mouse);
  Desktop(const Desktop&) = delete;
  Desktop& operator=(const Desktop&) = delete;
  // Stops a copy that is still running.
  ~Desktop();

  gui::Window& window() { return window_; }
  // The system clipboard that copy and paste in every window of the desktop use (nullptr: none).
  void set_clipboard(kernel::Clipboard* clipboard) { window_.set_clipboard(clipboard); }
  gui::MenuButton& start_button() { return start_; }
  gui::WindowManager& windows() { return windows_; }
  gui::WindowSwitcher& switcher() { return switcher_; }
  gui::MessageDialog& shutdown_dialog() { return shutdown_dialog_; }
  // The dialog the programs show warnings, information and errors in.
  gui::NoticeDialog& notice_dialog() { return notice_dialog_; }
  // The toasts: short notices in the bottom right corner that go away by themselves, for a program to tell the user something without stopping them.
  // Thread-safe, like every control; see gui::ToastCenter.
  gui::ToastCenter& toasts() { return toasts_; }
  gui::Label& clock() { return clock_; }
  // Shows a toast (see ToastCenter::post). Returns its number, 0 if it could not be shown.
  uint32_t notify(StringView title, StringView message, gui::NoticeKind kind = gui::NoticeKind::Information,
                  uint32_t duration_ms = gui::ToastCenter::kDefaultDurationMs, gui::Handler on_click = gui::Handler()) {
    return toasts_.post(title, message, kind, duration_ms, on_click);
  }
  // The Notifications window: the toasts that went away before they were clicked (see NotificationLog.hpp). It is opened from the Start menu and from the
  // button that appears next to the clock when something was missed (notifications_button(), hidden otherwise).
  void open_notifications();
  NotificationLog& notifications_window() { return notification_log_; }
  gui::Button& notifications_button() { return notify_button_; }
  // The system's VPN (docs/Vpn.md; nullptr: none, and the padlock next to the clock is hidden). It must outlive the desktop, or be set back
  // to null. The padlock is closed while a VPN connection is up and open otherwise; clicking it opens VPN Connections, and its menu
  // connects to a connection, disconnects, or makes a new one.
  void set_vpn(network::vpn::IVpnControl* vpn);
  VpnConnections& vpn_connections() { return vpn_connections_; }
  // Opens VPN Connections, or brings it forward.
  void open_vpn_connections();
  gui::Tooltip& tray_tooltip() { return tray_tip_; }
  // The battery and its charge limit (nullptr: none). It must outlive the desktop, or be set back to null. While a battery is present its icon
  // shows right of the padlock, filled as far as it is charged; clicking it opens Battery Settings, and its menu (Battery Settings, Properties)
  // is the same as the battery's in the computer manager's hardware tree.
  void set_battery(IBatterySettings* battery);
  // Opens Battery Settings, or brings it forward (keeping what was chosen and not applied).
  void open_battery_settings();
  BatterySettings& battery_settings() { return battery_settings_; }
  BatteryTrayIcon& battery_icon() { return battery_icon_; }
  gui::ContextMenu& battery_menu() { return battery_menu_; }
  gui::MessageDialog& battery_confirm_dialog() { return battery_confirm_dialog_; }
  // Reads the battery again for its icon (the desktop's pump does so every few seconds).
  void poll_battery();
  // The window that shows files being moved between volumes and remote shares.
  CopyProgressDialog& copy_progress() { return copy_progress_; }
  gui::Frame& about_window() { return about_; }
  gui::Frame& explorer_window() { return explorer_; }
  FileExplorer& explorer() { return explorer_; }
  // The filesystem the file explorer browses (nullptr: none). It must outlive the desktop.
  void set_file_system(filesystem::IFileSystem* fs);
  // What the terminals run programs with (nullptr: they cannot). It must outlive the desktop.
  void set_program_launcher(IProgramLauncher* launcher);
  Paint& paint() { return paint_; }
  ModelEditor& model_editor() { return model_editor_; }
  // Opens an Audio Editor window: the first one is audio_editor() (when that is closed), further ones are made as needed and go away when closed.
  AudioEditor* open_audio_editor(gui::TabFrame* into = nullptr);
  AudioEditor& audio_editor() { return audio_editor_; }
  uint32_t audio_editor_count() const;
  MediaPlayer& media_player() { return media_player_; }
  // The backlight the brightness keys change (nullptr: none, the keys do nothing). It must outlive the desktop.
  void set_backlight(hardware::IBacklight* backlight) { backlight_ = backlight; }
  // Changes the brightness by `delta_percent` (negative: darker) and shows the level. False without a backlight that takes it.
  bool adjust_brightness(int delta_percent);
  // Puts the backlight out (the lid was closed) and gives it back at the level it had. While it is out the brightness keys do nothing.
  void set_display_blanked(bool blanked);
  bool display_blanked() const { return blanked_; }
  // The same for the master volume and the mute.
  bool adjust_volume(int delta_percent);
  bool toggle_mute();
  // Key presses of the function row as the desktop acts on them: true if the key was one of those (and so is not for the focused program).
  bool handle_media_key(uint8_t usage) { return on_media_key(usage); }
  Graphics3DTest& graphics_test() { return graphics_test_; }
  // The machine's graphics for the 3D test window (nullptr: it says there is none). They must outlive the desktop.
  // The 3D test's APIs: the kernel-mode Direct3D driver (Direct3D, Vulkan) and the kernel's OpenGL (nullptr: the test cannot use it).
  void set_graphics(dxgk::Kernel* kernel, graphics::SystemGraphics* graphics, opengl::GlService* gl = nullptr) { graphics_test_.set_graphics(kernel, graphics, gl); }
  // Opens the 3D test window (a spinning cube with the frame rate and whether the GPU draws it), or brings it forward.
  void open_graphics_test();
  // The machine's sound mixer, video codecs and clock for the media player (any may be nullptr). They must outlive the desktop.
  // The machine's microphone, for WebRTC (getUserMedia).
  void set_capture_hub(audio::AudioCaptureHub* hub) { rtc_audio_.set_capture_hub(hub); }
  void set_media_services(audio::AudioMixer* mixer, hardware::SystemVideoCodecs* codecs, const hardware::IClock* clock) {
    rtc_audio_.set_mixer(mixer);
    media_player_.set_services(mixer, codecs, clock);
    media_mixer_ = mixer;
    media_codecs_ = codecs;
    media_clock_ = clock;
    audio_editor_.set_media_services(mixer);
    for (auto& e : extra_audio_editors_) e->set_media_services(mixer);
    video_editor_.set_media_services(mixer, codecs, clock);
    for (auto& e : extra_video_editors_) e->set_media_services(mixer, codecs, clock);
    web_browser_.set_media_services(mixer, codecs, clock);
    for (uint64_t i = 0; i < extra_browsers_.count(); ++i) extra_browsers_[i]->set_media_services(mixer, codecs, clock);
    knowledge_.reader().set_media_services(mixer, codecs, clock);
    education_.reader().set_media_services(mixer, codecs, clock);
  }
  // The machine's MIDI output hardware for the media player to play MIDI files on (nullptr: none, they are synthesized in software).
  void set_midi_output(midi::IMidiOutput* output) { media_player_.set_midi_output(output); }
  // Opens the media player, or brings it forward (restoring it if minimized).
  void open_media_player(gui::TabFrame* into = nullptr);
  // The Open and Save As dialog that the text editor and Paint share.
  FileDialog& file_dialog() { return file_dialog_; }
  // The color and print dialogs the programs share.
  ColorDialog& color_dialog() { return color_dialog_; }
  PrintDialog& print_dialog() { return print_dialog_; }
  // The printers the print dialog offers and sends jobs to (nullptr: none). It must outlive the desktop.
  void set_print_service(IPrintService* service) { print_dialog_.set_print_service(service); }
  // Opens a paint window: the first one is paint() (when that is closed), further ones are made as needed and go away when closed.
  // Returns the window (nullptr if memory ran out).
  Paint* open_paint(gui::TabFrame* into = nullptr);
  // Opens a 3D Editor window: the first one is model_editor() (when that is closed), further ones are made as needed and go away when closed.
  // Returns the window (nullptr if memory ran out).
  ModelEditor* open_model_editor(gui::TabFrame* into = nullptr);
  uint32_t model_editor_count() const;
  Notepad& notepad() { return notepad_; }
  FileProperties& file_properties() { return file_properties_; }
  // Opens the properties window of the file or folder at `path`, or brings it forward showing that one. It is reached from the file explorer's
  // context menu.
  void open_file_properties(StringView path);
  // The databases programs may connect to (nullptr: none). It must outlive the desktop.
  void set_databases(database::DatabaseManager* databases);
  database::DatabaseManager* databases() const { return databases_; }
  // The system settings, where programs keep what they should remember (nullptr: nothing is kept). `database_url` is the
  // system's own database, which the Database window offers besides the connections the user has saved. It must outlive the desktop.
  void set_settings(database::local::SystemSettings* settings, StringView database_url = StringView());
  database::local::SystemSettings* settings() const { return settings_; }
  // --- Session. save_session() records the windows that are open - their places and states, the tabs of the tabbed ones, the files and folders they
  // show - in the system database (it needs the settings: set_settings()); call it as the system shuts down. restore_session() opens them again, the
  // same way; a file that has gone is skipped, the window opens empty. Call it once at start-up, after the file system and the settings are set and
  // before the desktop runs. Both return how many windows they dealt with. The setting "desktop"/"restore_session" (true by default) switches it off.
  uint32_t save_session();
  // --- The web browser's data. save_browser_data() writes the cookies that outlive a session and localStorage to the system database; restore_browser_data() reads
  // them back (call it before the first page is opened). The desktop also saves by itself every half minute when something changed. Both return how many items.
  uint32_t save_browser_data();
  uint32_t restore_browser_data();
  uint32_t restore_session();
  // Opens a database query window: the first one is database_query() (when that is closed), further ones are made as needed and go away when closed.
  DatabaseQuery* open_database_query(gui::TabFrame* into = nullptr);
  DatabaseQuery& database_query() { return database_query_; }
  uint32_t database_query_count() const;
  // Where the web browser gets web pages from (nullptr: none, web addresses then say so). It must outlive the desktop.
  void set_page_loader(browser::IPageLoader* loader);
  // How the App Manager reaches the network (main gives it the kernel's HTTP client, AppMan/HttpNetwork.hpp; nullptr: nothing can be installed). Must
  // outlive the desktop.
  void set_appman_network(appman::INetwork* network);
  // How the App Manager runs the setup programs of Windows packages (nullptr: such packages are refused). Set it before the network and the file system.
  void set_appman_setup_host(appman::ISetupHost* host) { appman_setup_ = host; }
  browser::IPageLoader* page_loader() const { return page_loader_; }
  // Opens a web browser window: the first one is web_browser() (when that is closed), further ones are made as needed and go away when closed.
  WebBrowser* open_web_browser(gui::TabFrame* into = nullptr);
  WebBrowser& web_browser() { return web_browser_; }
  uint32_t web_browser_count() const;
  // Opens a spreadsheet window: the first one is spreadsheet() (when that is closed), further ones are made as needed and go away when closed.
  Spreadsheet* open_spreadsheet(gui::TabFrame* into = nullptr);
  Spreadsheet& spreadsheet() { return spreadsheet_; }
  uint32_t spreadsheet_count() const;
  // Opens a word processor window: the first one is word_processor() (when that is closed), further ones are made as needed and go away when closed.
  WordProcessor* open_word_processor(gui::TabFrame* into = nullptr);
  WordProcessor& word_processor() { return word_processor_; }
  uint32_t word_processor_count() const;
  // Opens a Presenter window: the first one is presenter() (when that is closed), further ones are made as needed and go away when closed.
  Presenter* open_presenter(gui::TabFrame* into = nullptr);
  Presenter& presenter() { return presenter_; }
  uint32_t presenter_count() const;
  // Opens a Video Editor window: the first one is video_editor() (when that is closed), further ones are made as needed and go away when closed.
  VideoEditor* open_video_editor(gui::TabFrame* into = nullptr);
  VideoEditor& video_editor() { return video_editor_; }
  uint32_t video_editor_count() const;
  // Opens a PDF Viewer window: the first one is pdf_viewer() (when that is closed), further ones are made as needed and go away when closed.
  PdfViewer* open_pdf_viewer(gui::TabFrame* into = nullptr);
  PdfViewer& pdf_viewer() { return pdf_viewer_; }
  uint32_t pdf_viewer_count() const;
  // Opens a terminal window: the first one is terminal() (when that is closed), further ones are made as needed and go away when closed.
  Terminal* open_terminal(gui::TabFrame* into = nullptr);
  Terminal& terminal() { return terminal_; }
  uint32_t terminal_count() const;
  // Opens a text editor window: the first one is notepad() (when that is closed), further ones are made as needed and go away when closed.
  Notepad* open_text_editor(gui::TabFrame* into = nullptr);
  // Opens a calculator window: the first one is calculator() (when that is closed), further ones are made as needed and go away when closed.
  Calculator* open_calculator(gui::TabFrame* into = nullptr);
  // The Video Viewer (its sources the kernel's: set_video_sources, which must outlive the desktop or be set back to null).
  void open_video_viewer();
  void set_video_sources(IVideoSources* sources) { video_viewer_.set_sources(sources); }
  VideoViewer& video_viewer() { return video_viewer_; }
  Calculator& calculator() { return calculator_; }
  uint32_t calculator_count() const;
  // Opens a calendar window: the first one is calendar() (when that is closed), further ones are made as needed and go away when closed.
  Calendar* open_calendar(gui::TabFrame* into = nullptr);
  Calendar& calendar() { return calendar_; }
  uint32_t calendar_count() const;
  // The appointments of the calendar, kept in /AppStore/Calendar once set_file_system() has been called (before that, in memory only).
  CalendarStore& calendar_store() { return *calendar_store_; }
  // Shows a toast for each appointment whose reminder is due at `now_minutes` (local minutes since 1970-01-01 00:00; see local_minutes()), once each. The desktop does
  // this by itself every minute while its clock is known; returns how many toasts were posted.
  uint32_t announce_calendar(int64_t now_minutes);
  // Opens a to-do window: the first one is todo() (when that is closed), further ones are made as needed and go away when closed.
  Todo* open_todo(gui::TabFrame* into = nullptr);
  Todo& todo() { return todo_; }
  // Opens an email window: the first one is email() (when that is closed), further ones are made as needed and go away when closed.
  Email* open_email(gui::TabFrame* into = nullptr);
  Email& email() { return email_; }
  uint32_t email_count() const;
  // The messages of the email application, kept in /AppStore/Email once set_file_system() has been called (before that, in memory only).
  EmailStore& email_store() { return *email_store_; }
  // Opens the App Manager (the AppImage package manager; one window: a second call shows the one that is open).
  AppManager* open_app_manager(gui::TabFrame* into = nullptr);
  AppManager& app_manager() { return app_manager_; }
  // What the assistant computes with and reaches the network through (docs/Assistant.md); the desktop adds the file system and the applications it may open.
  // Set it before the file system. Everything in it must outlive the desktop.
  void set_assistant_host(const ai::AssistantHost& host) { assistant_host_ = host; }
  // Opens the assistant (there is one: a model fills the memory of most machines), or brings it to the front.
  AssistantWindow* open_assistant(gui::TabFrame* into = nullptr);
  AssistantWindow& assistant() { return assistant_; }
  // What Maps fetches maps through and its clock (docs/Maps.md); the desktop adds the file system. Set it before set_file_system().
  void set_maps_host(const maps::MapHost& host) { maps_host_ = host; }
  // Opens Maps (there is one), or brings it to the front.
  MapsWindow* open_maps(gui::TabFrame* into = nullptr);
  MapsWindow& maps() { return maps_; }
  // Opens the Bible program (docs/Bible.md; there is one: its modules and notes are open in one place), or brings it to the front.
  BibleReader* open_bible(gui::TabFrame* into = nullptr);
  BibleReader& bible() { return bible_; }
  // Where the Bible program downloads SWORD modules from (docs/Bible.md). It must outlive the desktop. Set it before set_file_system().
  void set_bible_network(maps::IMapNetwork* network) { bible_.set_network(network); }
  // What the Knowledge Base fetches libraries through and its clock (docs/KnowledgeBase.md); the desktop adds the file system. Set it before set_file_system().
  void set_knowledge_host(const knowledge::KnowledgeHost& host) { knowledge_host_ = host; }
  // Opens the Knowledge Base (there is one), or brings it to the front.
  KnowledgeWindow* open_knowledge(gui::TabFrame* into = nullptr);
  KnowledgeWindow& knowledge_base() { return knowledge_; }
  // What Education fetches courses through and its clock (docs/Education.md); the desktop adds the file system. Set it before set_file_system().
  void set_education_host(const education::EducationHost& host) { education_host_ = host; }
  // Opens Education (there is one), or brings it to the front.
  EducationWindow* open_education(gui::TabFrame* into = nullptr);
  EducationWindow& education_window() { return education_; }
  AssistantApplications& assistant_applications() { return assistant_applications_; }      // (what its tools do with the other windows)
  uint32_t todo_count() const;
  // Opens a File Transfer window (docs/FileTransfer.md): the first one is transfer_client() (when that is closed), further ones are made as needed.
  TransferClient* open_transfer_client(gui::TabFrame* into = nullptr);
  TransferClient& transfer_client() { return transfer_; }
  uint32_t transfer_client_count() const;
  // The servers saved by name and the identities of the servers accepted, kept in /AppStore/FileTransfer once set_file_system() has been called.
  TransferSites& transfer_sites() { return *transfer_sites_; }
  // The way to the settings of the network file systems behind /SFTP and /FTPS (nullptr: File Transfer cannot connect). It must outlive the desktop.
  // The identities kept in transfer_sites() are given to it.
  void set_transfer_access(ITransferAccess* access);
  // Opens a Remote Desktop window (docs/RemoteDesktop.md): the first one is remote_desktop() (when that is closed), further ones are made as needed.
  RemoteDesktop* open_remote_desktop(gui::TabFrame* into = nullptr);
  RemoteDesktop& remote_desktop() { return remote_; }
  // What Remote Desktop sessions are made with (the network, random numbers, root certificates, accepted identities, the time). Must outlive
  // the desktop.
  void set_remote_environment(const network::remote::SessionEnvironment* environment);
  // Where File Transfer's password vault gets its random bytes (salts and nonces). Without one, passwords cannot be saved.
  void set_transfer_random(crypto::IRandom* random);
  // The to-do items, kept in /AppStore/Todo once set_file_system() has been called (before that, in memory only).
  TodoStore& todo_store() { return *todo_store_; }
  ComputerManager& computer_manager() { return computer_manager_; }
  SystemInstaller& system_installer() { return system_installer_; }
  // The network, random numbers, certificates and clock for the Email application's SMTP and IMAP transport. Must outlive the desktop.
  void set_mail_environment(network::IServerNetwork* network, const network::mail::MailEnvironment& environment);
  // What "Install TheoryCraftOS..." installs with (src/SystemInstall.cpp); must outlive the desktop. Null: the wizard says it cannot install here.
  void set_install_host(IInstallHost* host) { system_installer_.set_host(host); }
  void open_system_installer();
  // The Windows programs' windows and input (the kernel's win32k, src/Process/Win32k/Win32kDesktopBridge.cpp): each of their windows is one of the desktop's
  // (Win32Windows.hpp). Null: none.
  void set_windows_session(IWindowsSession* session) { win32_windows_.set_session(session, &windows_); }
  Win32Windows& win32_windows() { return win32_windows_; }
  // Who is told which process the user is working with - the process of the active window, 0 when that is one of the desktop's own - each time it changes (the
  // GPU scheduler raises that process's share: dxgk::Kernel::set_foreground_process). Called from pump().
  void set_gpu_foreground_hook(void (*hook)(void* context, uint64_t process), void* context) {
    gpu_foreground_hook_ = hook;
    gpu_foreground_context_ = context;
  }
  // The X programs' windows and input (the kernel's X server, src/X11/X11Server.hpp): shown, framed and handled by the same code as the Windows programs'
  // windows (Win32Windows speaks desktop::IWindowsSession, which the X server implements too), so both look and behave alike. Null: none.
  void set_x11_session(IWindowsSession* session) { x11_windows_.set_session(session, &windows_); }
  Win32Windows& x11_windows() { return x11_windows_; }
  // RemoteApp programs' windows (started from Remote Desktop: File > Start Remote Program...).
  RemoteAppDesktop& remote_apps() { return remote_apps_; }
  // The Wayland programs' windows and input (the kernel's compositor, src/Wayland/WaylandServer.hpp): the same frames and handling again. Null: none.
  void set_wayland_session(IWindowsSession* session) { wayland_windows_.set_session(session, &windows_); }
  // The touchscreens: touches go to the programs' windows that take them (Wayland clients), the others move the pointer (the first finger the left button).
  // Call before the input runs; the devices stop emulating a mouse themselves.
  void set_touch(hardware::ITouch* touch);
  // The pens: a pen over a program's window that reads pens (a Wayland client with a tablet seat) goes to it, else it moves the pointer. `emulation`, if
  // given, is the mouse made of the same pens (hardware::PenMouse), which is turned off: the desktop does that itself. Call before the input runs.
  void set_pens(hardware::IPen* pens, hardware::PenMouse* emulation);
  // Where an absolute position (tablet, touchscreen, pen) is on the desktop, when the monitors' pixels are not the desktop as it is (a monitor
  // turned or scaled): see gui::InputPump::set_absolute_map. Null: scaled to the desktop.
  void set_absolute_map(gui::InputPump::AbsoluteMap map, void* context) { input_.set_absolute_map(map, context); }
  Win32Windows& wayland_windows() { return wayland_windows_; }
  // The machine's figures for the computer manager (nullptr: none). It must outlive the desktop.
  void set_system_monitor(ISystemMonitor* monitor) { computer_manager_.set_monitor(monitor); }
  // Opens the computer manager, or brings it forward (restoring it if minimized); it refreshes once a second meanwhile.
  void open_computer_manager();
  // Opens a file explorer window: the first one is explorer() (when that is closed), further ones are made as needed and go away when closed.
  FileExplorer* open_explorer(gui::TabFrame* into = nullptr);
  // Whether open_file() has a program that shows files of that name as what they are.
  static bool can_show(StringView name);
  // Opens what `path` names the way a double click in a file explorer would: a folder in a file explorer (an open one, else a new one), a
  // picture in Paint, a sound or video in the media player, anything else in a text editor. False if it does not exist.
  bool open_path(StringView path);
  // Reads the folder of every open file explorer again (files moved in one show up in the other).
  void refresh_explorers();
  // How many windows of each kind are open right now.
  uint32_t explorer_count() const;
  uint32_t text_editor_count() const;
  uint32_t paint_count() const;
  // Opens the About window, or brings it forward (restoring it if minimized).
  void open_about();
  // --- Monitors. Tells the desktop about the monitors it is shown on (nullptr: one screen, the default). The display must already show the layout
  // (SystemMonitors::apply()), so that the surface the desktop draws on is the size of the layout's bounds. `monitors` must outlive the desktop.
  void set_monitors(hardware::SystemMonitors* monitors);
  // How the desktop gets the screen changed: applies the monitors' layout to the display hardware and builds the renderer for the desktop's new
  // size, which it returns (nullptr: it failed and the old renderer stays). Without one, a change of the layout only moves the windows around.
  using DisplayChanger = graphics::IRenderer2D* (*)(void* context);
  void set_display_changer(DisplayChanger changer, void* context) { changer_ = changer; changer_context_ = context; }
  // Makes what was changed in the monitors (their places, resolutions, scales) real: drawing stops for a moment, the display changer runs, the window
  // takes the new renderer and its size, drawing goes on, and the taskbar and the work areas are redone. False if the changer failed.
  bool apply_monitor_changes();
  // --- The monitor layout across a restart (hardware::MonitorLayoutStore): every resolution, refresh rate, scale, rotation, place and the primary,
  // kept in the settings as "display"/"layout" (it needs set_settings() and set_monitors()). save_monitor_layout() writes it, which the desktop
  // does whenever the monitors settle (a change made real and not waiting for "Keep these display settings?", a change kept, a hot plug), but
  // never before restore_monitor_layout() ran. restore_monitor_layout() puts the saved layout back on the monitors that are there and shows it
  // (through the display changer): call it once at start, before the desktop runs. The setting "display"/"restore_layout" (true by default)
  // switches the restoring off. `use_saved` false: the layout at start is kept as it is and saved (a build that forces a rotation).
  bool save_monitor_layout();
  hardware::LayoutRestore restore_monitor_layout(bool use_saved = true);
  // The layout of `monitors` changed (a monitor came or went, or the order was changed): the taskbar, work areas and pointer limits are redone.
  void monitors_changed();
  DisplaySettings& display_settings() { return display_settings_; }
  // A laptop's display switch for its built-in screen (nullptr: none), shown in Display Settings' Graphics group. It must outlive the desktop (or be
  // set back to nullptr first).
  void set_graphics_switch(hardware::IBuiltInScreenSwitch* graphics) { display_settings_.set_graphics_switch(graphics); }
  // Where the pointer is (window coordinates).
  gui::Point pointer() const { return input_.cursor(); }
  // The devices of the machine for the computer manager's Hardware tab (nullptr: none). It must outlive the desktop.
  void set_hardware_inventory(IHardwareInventory* inventory) { computer_manager_.set_hardware_inventory(inventory); }
  // The desktop's colors: light (the default) or dark. Kept in the settings ("appearance"/"dark_mode") once set_settings() was called.
  void set_dark_mode(bool dark);
  bool dark_mode() const { return preferences_.dark_mode(); }
  const gui::Theme& theme() const { return theme_; }
  Preferences& preferences() { return preferences_; }
  // What the generic Properties window of a device tells (nullptr: none). It must outlive the desktop.
  void set_device_details(IDeviceDetails* details) { device_properties_.set_details(details); }
  // Opens the Properties window of a device (its kind and number: HardwareEntry::group and ::id), or brings it forward showing that device. It is
  // reached from the Properties item in the computer manager's menu of any device that has no window of its own (a sound card, a disk, ...).
  void open_device_properties(HardwareGroup group, uint32_t id);
  DeviceProperties& device_properties() { return device_properties_; }
  // The network adapters' details for the properties window (nullptr: none). It must outlive the desktop.
  void set_network_details(INetworkDetails* details) { network_properties_.set_details(details); }
  // Opens the properties window of a network adapter (its number: HardwareEntry::id), or brings it forward showing that adapter. It is reached from
  // the menu of an adapter in the computer manager's hardware tree.
  void open_network_properties(uint32_t adapter);
  NetworkProperties& network_properties() { return network_properties_; }
  // The Wi-Fi adapters, for the Wi-Fi properties window (nullptr: none). It must outlive the desktop.
  void set_wireless_details(IWirelessDetails* details) { wireless_properties_.set_details(details); }
  // Opens the Wi-Fi properties window of a wireless adapter (its number: HardwareEntry::id), or brings it forward showing that adapter. It is reached
  // from the Wi-Fi Properties item in the computer manager's menu of a wireless adapter.
  void open_wireless_properties(uint32_t adapter);
  WirelessProperties& wireless_properties() { return wireless_properties_; }
  // The Bluetooth adapters, for the Bluetooth window (nullptr: none). It must outlive the desktop.
  void set_bluetooth_details(IBluetoothDetails* details) { bluetooth_properties_.set_details(details); }
  // Opens the Bluetooth window of an adapter (its number: HardwareEntry::id) and starts the search for devices, or brings it forward showing that adapter. It is reached from the
  // Bluetooth Settings item in the computer manager's menu of a Bluetooth adapter.
  void open_bluetooth_properties(uint32_t adapter);
  BluetoothProperties& bluetooth_properties() { return bluetooth_properties_; }
  // Opens the display settings window, or brings it forward. It is reached from the Displays group of the computer manager's hardware tree.
  void open_display_settings();
  // Asks "shut down?" in a modal dialog. Cancel is its default button (shutting down ends every running program and cannot be taken back), and Escape and the
  // close button cancel too. Choosing Shut Down then asks every window with unsaved changes, one after the other, the way closing it does (Save / Don't Save /
  // Cancel); a Cancel there, or a save that fails, calls the shutdown off and leaves the remaining windows as they are. Only when nothing unsaved is left does
  // shutdown_requested() become true. shutdown_pending() is true while those questions are being asked.
  void ask_shut_down();
  bool shutdown_pending() const { return __atomic_load_n(&shutdown_pending_, __ATOMIC_ACQUIRE); }
  StringView clock_text() const { return clock_.text(); }
  bool shutdown_requested() const { return __atomic_load_n(&shutdown_requested_, __ATOMIC_ACQUIRE); }
  void request_shutdown() { __atomic_store_n(&shutdown_requested_, true, __ATOMIC_RELEASE); }
  // A restart: the same steps as a confirmed shutdown (windows with unsaved changes are asked first), after which restart_requested() says the
  // machine is to start again rather than turn off.
  void begin_restart();
  bool restart_requested() const { return __atomic_load_n(&restart_requested_, __ATOMIC_ACQUIRE); }
  // The clock shows "--/--/---- --:-- --" until a source is set (and while it fails).
  void set_clock_source(ClockSource source, void* context) { clock_source_ = source; clock_context_ = context; shown_ = ~0ull; }

  // --- Running. The desktop uses three threads: the caller's loop (input and the clock: pump()), a render
  // thread (redraws whenever something changed) and the handler thread that runs what controls fire
  // (menu items, button clicks, dialog answers). A slow handler therefore cannot stop the screen
  // from updating or the mouse from moving; handlers and other threads may change controls freely
  // (every setter is thread-safe, see UiGuard).
  // Starts the render and handler threads; false if threads are unavailable (then use step()).
  bool start();
  // Ends both threads (what was queued still runs), and those of the App Manager and the browsers. Before anything the desktop was given goes away.
  void stop();
  // Where the desktop reports trouble it can see but not fix (no screen output: the screen may be what is stuck).
  void set_diagnostic_output(void (*write)(StringView text)) { diagnostic_ = write; }
  // Frames the render thread has drawn.
  uint32_t frames_drawn() const { return render_loop_.frames(); }
  // Delivers pending input and refreshes the clock (reads the source at most once per second of
  // `uptime_us`). Call in a loop from the thread that owns the input devices.
  void pump(uint64_t uptime_us);
  // Single-threaded alternative to start(): pump(), then draw if anything changed. Returns whether it drew.
  bool step(uint64_t uptime_us);

 private:
  static void on_paint(void* self, gui::Control&);
  static void on_model_editor(void* self, gui::Control&);
  static void on_audio_editor(void* self, gui::Control&);
  static void on_preference_changed(void* self, PreferenceId id, uint32_t value);
  void apply_color_mode(uint32_t option);
  static void on_media_player(void* self, gui::Control&);
  static void on_graphics_test(void* self, gui::Control&);
  static void on_text_editor(void* self, gui::Control&);
  static void on_spreadsheet(void* self, gui::Control&);
  static void on_word_processor(void* self, gui::Control&);
  static void on_presenter(void* self, gui::Control&);
  static void on_video_editor(void* self, gui::Control&);
  static void on_pdf_viewer(void* self, gui::Control&);
  static void on_pdf_web(void* self, gui::Control& sender);
  static void on_pdf_file(void* self, gui::Control& sender);
  static void on_database_query(void* self, gui::Control&);
  static void on_web_browser(void* self, gui::Control&);
  static bool on_shortcut(void* self, const gui::KeyArgs& args);
  // The keys of the keyboard's function row (volume, mute, brightness, play/pause) and the same from other places (a button of the firmware's video extensions).
  bool on_media_key(uint8_t usage);
  static void on_terminal(void* self, gui::Control&);
  static void on_calculator(void* self, gui::Control&);
  static void on_calendar(void* self, gui::Control&);
  static void on_calendar_toast(void* self, gui::Control&);
  static void on_todo(void* self, gui::Control&);
  static void on_email(void* self, gui::Control&);
  static void on_transfer_client(void* self, gui::Control&);
  static void on_remote_desktop(void* self, gui::Control&);
  static void on_app_manager(void* self, gui::Control&);
  static void on_assistant(void* self, gui::Control&);
  static void on_maps(void* self, gui::Control&);
  static void on_bible(void* self, gui::Control&);
  static void on_knowledge(void* self, gui::Control&);
  static void on_knowledge_file(void* self, gui::Control&);
  static void on_knowledge_web(void* self, gui::Control&);
  static void on_education(void* self, gui::Control&);
  static void on_education_web(void* self, gui::Control&);
  static int64_t calendar_time(void* self);
  static void on_explorer_properties(void* self, gui::Control&);
  static void on_new_terminal(void* self, gui::Control&);
  static void on_explorer_file(void* self, gui::Control&);
  static void on_files_changed(void* self, gui::Control&);
  static void on_terminal_path(void* self, gui::Control&);
  void open_file(StringView file);
  static void on_copy_finished(void* self, gui::Control&);
  static void on_extra_closed(void* self, gui::Control&);
  static void on_computer_manager(void* self, gui::Control&);
  static void on_system_installer(void* self, gui::Control&);
  static void on_video_viewer(void* self, gui::Control&);
  static void tap_key(void* self, const hardware::KeyEvent& event, uint8_t modifiers);
  static void tap_mouse(void* self, const hardware::MouseEvent& event, int32_t* x, int32_t* y);
  static bool tap_touch(void* self, const hardware::TouchEvent& event, int32_t x, int32_t y);
  static bool tap_pen(void* self, const hardware::PenEvent& event, int32_t x, int32_t y);
  static void on_explorer(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);
  static void on_display_settings(void* self, gui::Control&);
  static void on_network_properties(void* self, gui::Control&);
  static void on_wireless_properties(void* self, gui::Control&);
  static void on_device_properties(void* self, gui::Control&);
  static void on_bluetooth_properties(void* self, gui::Control&);
  static bool apply_changes_thunk(void* self);
  static void pause_drawing_thunk(void* self, bool stop);   // (Display Settings, while the built-in screen changes GPU)
  static void confine_pointer(void* self, int32_t* x, int32_t* y);
  static void on_shut_down(void* self, gui::Control&);
  static void on_shutdown_answer(void* self, gui::Control&);
  static void on_notifications(void* self, gui::Control&);
  static void on_vpn_connections(void* self, gui::Control&);
  static void on_vpn_hint(void* self, gui::Control&);
  static void on_battery_hint(void* self, gui::Control&);
  static void on_battery_settings(void* self, gui::Control&);
  static void on_battery_properties(void* self, gui::Control&);
  static void on_remote_tray_hint(void* self, gui::Control& icons);
  int32_t tray_width() const;
  static void on_about_ok(void* self, gui::Control&);
  // The next step of a shutdown the user confirmed: asks the next window with unsaved changes, or requests the shutdown when there is none (see ask_shut_down).
  void continue_shutdown();
  // An open program window whose document has changes that are not saved (nullptr: none).
  gui::Frame* unsaved_frame();
  // Alt+F6: the next window of the program the active window belongs to.
  void cycle_same_program(bool forward);
  // Shows the button next to the clock while there are notifications the Notifications window has not shown yet. Under the window lock.
  void update_notifications_button();

  // --- the installed Windows and Linux applications in the Start menu
  // One per application listed since the desktop started. An entry is never freed or reused while the desktop lives (an application that
  // goes away only loses its menu item), so a click on it that is still queued when the menu changes finds valid memory and does nothing.
  struct InstalledEntry {
    InstalledEntry(allocators::IAllocator& allocator, Desktop* owner) : desktop(owner), app(allocator) {}
    Desktop* desktop;
    InstalledApp app;
    gui::MenuItem* item = nullptr;   // nullptr while it is not in the menu
  };
  // Looks for the installed applications on a thread of its own (again once it is done, if asked while it runs).
  void request_app_scan();
  // Puts the last scan into the menu, if there is one and the menu is closed. Under the window lock.
  void apply_scanned_apps();
  static void scan_apps_work(void* self);
  static void on_apps_scanned(void* self, gui::Control&);
  static void on_start_opening(void* self, gui::Control&);
  static void on_start_closed(void* self, gui::Control&);
  static void on_installed_app(void* self, gui::Control&);   // self: the InstalledEntry

  // Windows beyond the first of their kind (the members below): made when asked for, destroyed from pump() once they are closed.
  template <class T>
  T* open_instance(T& first, List<UniquePointer<T>>& extras, void (Desktop::*setup)(T&), gui::TabFrame* into);
  gui::TabFrame* new_host();
  // Puts the program window `tab` in a tab of `into`, or of a new window.
  bool place(gui::Frame* tab, gui::TabFrame* into);
  static void on_new_tab(void* self, gui::Control& sender);
  static void on_tab_torn_off(void* self, gui::Control& sender);
  void setup_explorer(FileExplorer& explorer);
  void setup_notepad(Notepad& notepad);
  void setup_spreadsheet(Spreadsheet& sheet);
  void setup_word_processor(WordProcessor& writer);
  void setup_presenter(Presenter& presenter);
  void setup_video_editor(VideoEditor& editor);
  void setup_pdf_viewer(PdfViewer& viewer);
  void setup_database_query(DatabaseQuery& query);
  void setup_web_browser(WebBrowser& web);
  static void setup_sign_in_browser(void* self, WebBrowser& web);
  static bool open_script_window(void* self, WebBrowser& from, StringView address, StringView target, StringView content_type, StringView body);
  static uint64_t unix_ms(void* self);
  void setup_paint(Paint& paint);
  void setup_model_editor(ModelEditor& editor);
  void setup_audio_editor(AudioEditor& editor);
  void setup_terminal(Terminal& terminal);
  void setup_calculator(Calculator& calculator);
  void setup_calendar(Calendar& calendar);
  void setup_todo(Todo& todo);
  void setup_email(Email& email);
  void setup_transfer_client(TransferClient& client);
  void setup_remote_desktop(RemoteDesktop& remote);
  void reap_closed();
  // Opens a program window of kind `app` (a kApp... value) in `into` or a window of its own, showing `path` if that still exists.
  gui::Frame* open_app(uint8_t app, gui::TabFrame* into, StringView path);
  // The text editor / paint window to open a file in: the one that already shows it, an open empty one, or a new one.
  Notepad* editor_for(StringView path);
  Paint* paint_for(StringView path);
  ModelEditor* model_editor_for(StringView path);
  AudioEditor* audio_editor_for(StringView path);
  Spreadsheet* spreadsheet_for(StringView path);
  WordProcessor* word_processor_for(StringView path);
  Presenter* presenter_for(StringView path);
  VideoEditor* video_editor_for(StringView path);
  PdfViewer* pdf_viewer_for(StringView path);
  DatabaseQuery* database_query_for(StringView path);

  allocators::IAllocator& allocator_;
  gui::Theme theme_;
  Preferences preferences_;
  gui::Window window_;
  gui::InputPump input_;
  gui::RenderLoop render_loop_;
  DesktopSurface surface_;
  gui::Panel taskbar_;
  gui::MenuButton start_;
  gui::Panel gap_left_, gap_right_;
  gui::WindowManager windows_;
  gui::WindowSwitcher switcher_;
  gui::Panel tray_;
  gui::Label clock_;
  gui::Button notify_button_;   // "Notifications: 2", left of the clock while some were missed
  gui::MessageDialog shutdown_dialog_;
  gui::NoticeDialog notice_dialog_;
  gui::ToastCenter toasts_;
  FileDialog file_dialog_;
  CopyProgressDialog copy_progress_;
  ColorDialog color_dialog_;
  PrintDialog print_dialog_;
  FileExplorer explorer_;
  ComputerManager computer_manager_;
  gui::MessageDialog computer_manager_confirm_dialog_;   // "end this program?"
  SystemInstaller system_installer_;
  VideoViewer video_viewer_;
  Win32Windows win32_windows_;
  uint64_t gpu_foreground_ = 0;                                  // (the process last reported to gpu_foreground_hook_)
  void (*gpu_foreground_hook_)(void*, uint64_t) = nullptr;
  void* gpu_foreground_context_ = nullptr;
  Win32Windows x11_windows_;      // (the X server's windows: see set_x11_session)
  Win32Windows wayland_windows_;  // (the Wayland compositor's windows: see set_wayland_session)
  RemoteAppDesktop remote_apps_;  // (RemoteApp programs' windows: before the Remote Desktop windows, which hand theirs to it)
  Notepad notepad_;
  FileProperties file_properties_;
  Paint paint_;
  ModelEditor model_editor_;
  AudioEditor audio_editor_;
  Spreadsheet spreadsheet_;
  WordProcessor word_processor_;
  Presenter presenter_;
  VideoEditor video_editor_;
  PdfViewer pdf_viewer_;
  UniquePointer<DatabaseSources> database_sources_;   // the saved database connections (declared before the windows that use it: it goes after them)
  DatabaseQuery database_query_;
  browser::CookieJar cookie_jar_;   // the web browser's cookies, shared by all its windows
  browser::StorageHub local_storage_;   // and its localStorage (of every origin),
  browser::PageHub page_hub_;            // and what its pages tell each other (storage changes, broadcasts)
  browser::CacheStore cache_store_;       // the Cache API's caches, of every origin
  browser::ServiceWorkerHub service_workers_;   // and its service workers (before the browsers: their pages are clients of it to the end)
  WebBrowser web_browser_;
  gui::MessageDialog permission_dialog_;   // "may this site show notifications?"
  WebNotifications web_notifications_;   // the toasts and the question for the notifications of its pages
  DesktopRtcAudio rtc_audio_;   // the microphone and speaker for its pages' WebRTC (after the notifications: it asks its questions through them)
  Terminal terminal_;
  Calculator calculator_;
  UniquePointer<CalendarStore> calendar_store_;   // (before the calendar windows, which show it)
  Calendar calendar_;
  UniquePointer<TodoStore> todo_store_;   // (before the to-do windows, which show it)
  Todo todo_;
  UniquePointer<EmailStore> email_store_;   // (before the email windows, which show it)
  UniquePointer<network::mail::MailTransport> mail_transport_;
  Email email_;
  UniquePointer<TransferSites> transfer_sites_;   // (before the File Transfer windows, which show it)
  ITransferAccess* transfer_access_ = nullptr;
  crypto::IRandom* transfer_random_ = nullptr;
  TransferClient transfer_;
  const network::remote::SessionEnvironment* remote_environment_ = nullptr;
  RemoteDesktop remote_;
  appman::INetwork* appman_network_ = nullptr;
  appman::ISetupHost* appman_setup_ = nullptr;
  AppManager app_manager_;
  ai::AssistantHost assistant_host_;
  AssistantApplications assistant_applications_{allocator_, window_, windows_, start_.menu(), start_};      // (before the window whose thread uses it)
  AssistantWindow assistant_;
  maps::MapHost maps_host_;
  MapsWindow maps_;
  BibleReader bible_;
  KnowledgeWindow knowledge_;
  knowledge::KnowledgeHost knowledge_host_;
  EducationWindow education_;
  education::EducationHost education_host_;
  MediaPlayer media_player_;
  Graphics3DTest graphics_test_;
  gui::MessageDialog display_confirm_dialog_;   // "keep these display settings?"
  DisplaySettings display_settings_;
  NetworkProperties network_properties_;
  WirelessProperties wireless_properties_;
  DeviceProperties device_properties_;
  BluetoothProperties bluetooth_properties_;
  gui::Frame about_;
  gui::Label about_lines_[3];
  gui::Panel about_buttons_;
  gui::Button about_ok_;
  NotificationLog notification_log_;
  VpnConnections vpn_connections_;   // (its padlock is in tray_)
  gui::Tooltip tray_tip_;            // what the padlock is, while the pointer or the keyboard is on it
  BatteryTrayIcon battery_icon_;     // (in tray_, right of the padlock)
  gui::ContextMenu battery_menu_;    // Battery Settings, Properties
  BatterySettings battery_settings_;
  gui::MessageDialog battery_confirm_dialog_;   // "apply the new charge limit?"
  IBatterySettings* battery_ = nullptr;
  BatteryChargeLimit battery_limit_;            // (read again now and then: the firmware calls are not free)
  bool battery_shown_ = false, battery_settings_were_open_ = false;
  uint64_t polled_battery_second_ = ~0ull, battery_limit_second_ = ~0ull;
  int32_t notify_width_ = 0;         // the notifications button's width while it shows
  uint32_t seen_missed_ = 0;        // ToastCenter::missed_serial() when the Notifications window was last opened
  uint32_t indicated_missed_ = 0;   // how many the button says
  bool shutdown_pending_ = false;   // the user confirmed the shutdown; windows with unsaved changes are being asked
  gui::Frame* shutdown_asked_ = nullptr;   // the one asked last
  filesystem::IFileSystem* fs_ = nullptr;
  IProgramLauncher* program_launcher_ = nullptr;
  database::DatabaseManager* databases_ = nullptr;
  browser::IPageLoader* page_loader_ = nullptr;
  audio::AudioMixer* media_mixer_ = nullptr;
  hardware::IBacklight* backlight_ = nullptr;
  uint32_t osd_toast_ = 0;
  bool blanked_ = false;
  uint8_t level_before_blank_ = 50;
  hardware::SystemVideoCodecs* media_codecs_ = nullptr;
  const hardware::IClock* media_clock_ = nullptr;
  database::local::SystemSettings* settings_ = nullptr;
  bool monitor_layout_restored_ = false;      // (saving waits for it: the layout at start is the default one)
  UniquePointer<SessionStore> sessions_;
  UniquePointer<BrowserStore> browser_store_;
  uint64_t saved_cookie_version_ = 0, saved_storage_version_ = 0, saved_cache_version_ = 0, saved_worker_version_ = 0, last_browser_save_us_ = 0;
  bool browser_data_restored_ = false;
  int64_t calendar_checked_ = -1;   // the minute the reminders were last looked at
  List<UniquePointer<FileExplorer>> extra_explorers_;
  List<UniquePointer<Notepad>> extra_notepads_;
  List<UniquePointer<Paint>> extra_paints_;
  List<UniquePointer<ModelEditor>> extra_model_editors_;
  List<UniquePointer<AudioEditor>> extra_audio_editors_;
  List<UniquePointer<Spreadsheet>> extra_sheets_;
  List<UniquePointer<WordProcessor>> extra_writers_;
  List<UniquePointer<Presenter>> extra_presenters_;
  List<UniquePointer<VideoEditor>> extra_video_editors_;
  List<UniquePointer<PdfViewer>> extra_pdfs_;
  List<UniquePointer<DatabaseQuery>> extra_queries_;
  List<UniquePointer<WebBrowser>> extra_browsers_;
  List<UniquePointer<Terminal>> extra_terminals_;
  List<UniquePointer<Calculator>> extra_calculators_;
  List<UniquePointer<Calendar>> extra_calendars_;
  List<UniquePointer<Todo>> extra_todos_;
  List<UniquePointer<Email>> extra_emails_;
  List<UniquePointer<TransferClient>> extra_transfers_;
  List<UniquePointer<RemoteDesktop>> extra_remotes_;
  List<UniquePointer<gui::TabFrame>> hosts_;   // the tabbed windows
  List<UniquePointer<InstalledEntry>> installed_apps_;
  List<InstalledEntry*> listed_apps_;        // the ones in the menu now, in menu order
  List<InstalledApp> scanned_apps_;          // what the last scan found, until it is in the menu (only the scan thread touches it while one runs)
  filesystem::IFileSystem* scan_fs_ = nullptr;
  gui::MenuItem* system_item_ = nullptr;     // the first item of the desktop's own (Notifications, About): the installed applications go just before it,
  gui::MenuItem* apps_separator_ = nullptr;  // after a separator of their own
  bool scan_running_ = false, scan_again_ = false, scan_ready_ = false;
  bool reap_needed_ = false;
  hardware::SystemMonitors* monitors_ = nullptr;
  bool drawing_paused_ = false;   // pause_drawing_thunk stopped the render loop (and starts it again)
  DisplayChanger changer_ = nullptr;
  void* changer_context_ = nullptr;
  bool taskbar_in_surface_ = false;
  kernel::Mutex pointer_lock_;
  hardware::MonitorRect monitor_rects_[hardware::MonitorLayout::kMaxMonitors];   // the monitors the pointer may be on (enabled ones)
  uint32_t monitor_rect_count_ = 0;
  uint64_t polled_monitors_second_ = ~0ull;
  ClockSource clock_source_ = nullptr;
  void* clock_context_ = nullptr;
  void (*diagnostic_)(StringView) = nullptr;
  bool watching_ = false;  // the watchdog has its first sample
  uint32_t last_frames_ = 0;
  uint64_t stall_since_us_ = 0, stall_reported_us_ = 0;
  uint64_t polled_quarter_ = ~0ull;  // the quarter second the Bluetooth window was last read in (pairing questions should not wait a whole second)
  uint64_t polled_second_ = ~0ull;  // the uptime second the source was last read in
  uint64_t shown_ = ~0ull;          // what the label shows, packed (see step())
  uint64_t now_us_ = 0;             // the latest uptime pump() was given (the explorer measures double clicks with it)
  bool shutdown_requested_ = false;
  bool restart_requested_ = false;
};

}  // namespace desktop
