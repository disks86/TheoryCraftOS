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

// The computer manager: a window with five tabs. "Processes" is a table of the running kernel threads with their state,
// core and share of the processor; "Usermode" is the same for the user-mode programs (state, threads, share of the processor, memory); "Performance" shows the processor load (overall and per core) and memory use; "Hardware" is a tree of the
// devices of the machine grouped by kind (processors, memory, display adapters, displays, disk drives, ...), with a line of detail for the selected one.
// "Preferences" is the same kind of searchable tree for the user and system preferences, grouped by category (Appearance: Color mode, ...): a
// preference shows its value beside its name, and Enter, a double click or the item's menu picks another value.
// Right-clicking a program in the Programs table offers Copy Row and End (with a question first, Cancel as the default answer; see MessageDialog).
// The Search box above the hardware tree filters it (case-insensitive fuzzy match on device and group names).
// It reads the machine through an ISystemMonitor and an IHardwareInventory and refreshes itself when update() is called (the desktop does so once
// a second while the window is open). Right-clicking the Displays group of the hardware tree offers Display Settings, and right-clicking a network
// adapter offers Properties (its address, gateway, DNS server, link state and speed - another window, see NetworkProperties); a Wi-Fi adapter also offers Wi-Fi Properties (the network it is joined to, the networks in range and joining one - see WirelessProperties). The File menu
// closes the window; the View menu picks the tab. Every other device has a Properties item too (a display's also Display Settings): the same window for
// every device of a kind, whatever its driver - see DeviceProperties and IDeviceDetails.
//
// The menu bar is File (Exit), Edit (Copy Row), View (the tabs), Device and Help. The Device menu has every command of the context menus of the
// hardware tree (nothing is only in a context menu): Display Settings, Wi-Fi Networks, Bluetooth Devices and, last, Properties (Alt+Enter); what
// does not apply to the selected device is unavailable. A context menu holds the commands of its device, Properties last. A battery's menu
// has Battery Settings (its charge and charge limit, see BatterySettings), the same menu as the battery's icon in the taskbar.
#pragma once
#include "Gui/NoticeDialog.hpp"
#include "Gui/Controls/DataGrid.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/LevelMeter.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/ScrollPanel.hpp"
#include "Desktop/BatteryStatus.hpp"
#include "Desktop/HardwareInventory.hpp"
#include "Desktop/Preferences.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/TreeView.hpp"
#include "Utility/UniquePointer.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/Windows/Frame.hpp"

namespace desktop {

enum class TaskState : uint8_t { Ready, Running, Blocked };

struct TaskThread {
  uint64_t id = 0;
  char name[24] = {};
  TaskState state = TaskState::Ready;
  bool idle = false;       // a core's idle thread
  int32_t core = -1;       // the core it runs on right now, or -1
  uint64_t cpu_ticks = 0;  // cumulative
};

// One user-mode program (a process, with all its threads).
struct TaskProcess {
  uint64_t id = 0;
  char name[24] = {};
  bool windows = false;        // otherwise Linux
  TaskState state = TaskState::Blocked;
  uint32_t threads = 0;
  uint64_t cpu_ticks = 0;      // cumulative, all threads
  uint64_t memory_bytes = 0;
  uint64_t gpu_time_ns = 0;    // cumulative: the time its GPU work took, on every adapter (the GPU scheduler's count)
};

struct TaskCore {
  bool online = false;
  bool efficiency = false;
  uint64_t busy_ticks = 0, idle_ticks = 0;  // cumulative
};

struct TaskMemory {
  uint64_t total_bytes = 0, free_bytes = 0;
};

// The graphics adapter's figures; a field the adapter cannot tell is left at "unknown".
struct TaskGpu {
  int32_t usage_percent = -1;          // 0-100, -1 unknown
  bool memory_known = false;           // memory_total_bytes 0: the used figure is known, the total is not
  uint64_t memory_total_bytes = 0, memory_used_bytes = 0;
  int32_t temperature_millicelsius = -1;   // -1 unknown
};

// The neural processing unit, if the machine has a hardware one. busy_us only grows: the time it has spent computing.
struct TaskNpu {
  bool present = false;
  uint64_t busy_us = 0;
};


// Where the computer manager gets its numbers (the kernel's, in the real system). All counters only grow.
class ISystemMonitor {
 public:
  // How many ticks a core counts per second (the unit of cpu_ticks, busy_ticks and idle_ticks).
  virtual uint32_t ticks_per_second() const = 0;
  virtual uint32_t core_count() const = 0;
  virtual bool core(uint32_t index, TaskCore* out) = 0;
  // Writes up to `capacity` threads; returns how many.
  virtual uint32_t threads(TaskThread* out, uint32_t capacity) = 0;
  // Writes up to `capacity` user-mode programs; returns how many.
  virtual uint32_t processes(TaskProcess* out, uint32_t capacity) { (void)out; (void)capacity; return 0; }
  // Ends the program with this id (the Programs tab's End). False if no such program runs.
  virtual bool terminate_process(uint64_t pid) { (void)pid; return false; }
  virtual TaskMemory memory() = 0;
  // The processor's temperature in thousandths of a degree Celsius, or -1 if the machine cannot tell.
  virtual int32_t cpu_temperature_millicelsius() { return -1; }
  // The CPU fan's speed in revolutions per minute (or the fastest fan's when the board does not say which is the CPU's), -1 if the machine
  // cannot tell.
  virtual int32_t fan_rpm() { return -1; }
  virtual TaskGpu gpu() { return TaskGpu(); }
  virtual TaskNpu npu() { return TaskNpu(); }
  virtual TaskBattery battery() { return TaskBattery(); }

 protected:
  constexpr ISystemMonitor() = default;
  ~ISystemMonitor() = default;
};

class ComputerManager : public gui::Frame {
 public:
  static constexpr uint32_t kMaxThreads = 256;
  static constexpr uint32_t kMaxProcesses = 128;
  static constexpr uint32_t kMaxCoresShown = 256;

  explicit ComputerManager(allocators::IAllocator& allocator);
  ~ComputerManager();

  // The source of the numbers (nullptr: none); it must outlive the computer manager.
  void set_monitor(ISystemMonitor* monitor);
  // The list of devices the Hardware tab shows (nullptr: none); it must outlive the computer manager.
  void set_hardware_inventory(IHardwareInventory* inventory);
  // The user and system preferences the Preferences tab shows (nullptr: none); it must outlive the computer manager.
  void set_preferences(Preferences* preferences);
  // Reads the preferences again (their values changed): the tree shows the new values.
  void refresh_preferences();
  // Fired when Display Settings is chosen from the menu of the Displays group.
  void on_open_display_settings(gui::Handler handler) { open_display_settings_ = handler; }
  // Fired when Properties is chosen for a network adapter; network_adapter() is the adapter's number (HardwareEntry::id).
  void on_open_network_properties(gui::Handler handler) { open_network_properties_ = handler; }
  uint32_t network_adapter() const { return properties_adapter_; }
  // Fired when Wi-Fi Properties is chosen for a wireless adapter; wireless_adapter() is the adapter's number (HardwareEntry::id).
  void on_open_wireless_properties(gui::Handler handler) { open_wireless_properties_ = handler; }
  uint32_t wireless_adapter() const { return properties_adapter_; }
  // Fired when Properties is chosen for any other device; device_group() and device_id() say which (HardwareEntry::group and ::id).
  void on_open_device_properties(gui::Handler handler) { open_device_properties_ = handler; }
  HardwareGroup device_group() const { return device_group_; }
  uint32_t device_id() const { return properties_adapter_; }
  // Fired when Bluetooth Settings is chosen for a Bluetooth adapter; bluetooth_adapter() is the adapter's number (HardwareEntry::id).
  void on_open_bluetooth_properties(gui::Handler handler) { open_bluetooth_properties_ = handler; }
  // Fired when Battery Settings is chosen for a battery.
  void on_open_battery_settings(gui::Handler handler) { open_battery_settings_ = handler; }
  uint32_t bluetooth_adapter() const { return properties_adapter_; }
  // Where About Computer Manager is shown (nullptr: the command is unavailable). It must outlive the computer manager.
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; update_commands(); }
  // Where "end this program?" is asked (nullptr: a program ends without asking). It must outlive the computer manager.
  void set_confirm_dialog(gui::MessageDialog* dialog) { confirm_ = dialog; }
  // Reads the monitor and refreshes everything. `now_us` is the uptime; load figures are over the time since
  // the previous call.
  void update(uint64_t now_us);

  gui::DataGrid& grid() { return grid_; }
  // The table of the Usermode tab.
  gui::DataGrid& process_grid() { return process_grid_; }
  // The CPU share (tenths of a percent of one core) of the program with this id, or -1 if it is not listed.
  int32_t process_load_tenths(uint64_t id) const;
  // The text of a cell of the Usermode table (PID, Program, Type, State, Thr, CPU %, Memory).
  bool process_cell(uint32_t row, uint32_t column, String* out) const { return process_model_.cell_text(row, column, out); }
  gui::LevelMeter& cpu_meter() { return cpu_meter_; }
  gui::LevelMeter& memory_meter() { return memory_meter_; }
  gui::Label& cpu_label() { return cpu_value_; }
  gui::Label& memory_label() { return memory_value_; }
  gui::Label& info_label() { return info_; }
  gui::TabControl& tabs() { return tabs_; }
  gui::TreeView& hardware_tree() { return tree_; }
  // The Search box of the Hardware tab.
  gui::TextBox& hardware_search() { return hardware_search_; }
  // The tree, Search box and line of the Preferences tab, and the menu of a preference (its values).
  gui::TreeView& preference_tree() { return preference_tree_; }
  gui::TextBox& preference_search() { return preference_search_; }
  gui::Label& preference_info() { return preference_info_; }
  gui::ContextMenu& preference_menu() { return preference_menu_; }
  // The tree node of a preference category (-1 if none of its preferences is listed).
  int32_t preference_group_node(PreferenceCategory category) const;
  // The context menu of the Programs table (Copy Row).
  gui::ContextMenu& process_grid_menu() { return process_grid_menu_; }

  bool on_key(const gui::KeyArgs& args) override;
  gui::ContextMenu& display_menu() { return display_menu_; }
  gui::ContextMenu& adapter_menu() { return adapter_menu_; }
  // The menu of a device that has no menu of its own (a sound card, a disk, ...): Properties. A display's also has Display Settings.
  gui::ContextMenu& device_menu() { return device_menu_; }
  gui::ContextMenu& monitor_menu() { return monitor_menu_; }
  // The menu of a Wi-Fi adapter: Properties and Wi-Fi Properties.
  gui::ContextMenu& wireless_menu() { return wireless_menu_; }
  gui::ContextMenu& bluetooth_menu() { return bluetooth_menu_; }
  // A battery's context menu: Battery Settings, Properties.
  gui::ContextMenu& battery_menu() { return battery_menu_; }
  gui::Label& hardware_info() { return hardware_info_; }
  // The tree node of a group (-1 if no device of the group is listed).
  int32_t hardware_group_node(HardwareGroup group) const;
  gui::MenuBar& menu_bar() { return menu_; }
  // The table's context menu (Copy Row).
  gui::ContextMenu& grid_menu() { return grid_menu_; }
  // The meter and label of core `index` (one per online core up to kMaxCoresShown; nullptr for others).
  gui::LevelMeter* core_meter(uint32_t index);
  // The GPU, video memory and temperature rows of the Performance tab.
  gui::LevelMeter& gpu_meter() { return gpu_row_.meter; }
  gui::Label& gpu_label() { return gpu_row_.value; }
  // The NPU row of the Performance tab; it shows only while the machine has an NPU.
  gui::LevelMeter& npu_meter() { return npu_row_.meter; }
  gui::Label& npu_label() { return npu_row_.value; }
  bool npu_row_visible() const { return npu_row_.row.visible(); }
  gui::LevelMeter& vram_meter() { return vram_row_.meter; }
  gui::Label& vram_label() { return vram_row_.value; }
  gui::LevelMeter& cpu_temp_meter() { return cpu_temp_row_.meter; }
  gui::Label& cpu_temp_label() { return cpu_temp_row_.value; }
  gui::LevelMeter& gpu_temp_meter() { return gpu_temp_row_.meter; }
  gui::Label& gpu_temp_label() { return gpu_temp_row_.value; }
  // The fan row; it shows only while the machine reports a fan speed.
  gui::LevelMeter& fan_meter() { return fan_row_.meter; }
  gui::Label& fan_label() { return fan_row_.value; }
  bool fan_row_visible() const { return fan_row_.row.visible(); }
  // The battery row: charge level (meter) and "85% - Charging" (label).
  // The scrolling area that holds the core rows.
  gui::ScrollPanel& core_scroll() { return core_scroll_; }
  gui::LevelMeter& battery_meter() { return battery_row_.meter; }
  gui::Label& battery_label() { return battery_row_.value; }
  gui::Label* core_label(uint32_t index);
  // The CPU share (tenths of a percent of one core) of the thread with this id, or -1 if it is not listed.
  int32_t thread_load_tenths(uint64_t id) const;

 private:
  struct Row {
    uint64_t id = 0;
    char name[24] = {};
    TaskState state = TaskState::Ready;
    bool idle = false;
    int32_t core = -1;
    uint32_t tenths = 0;  // share of one core, in tenths of a percent
    uint64_t ticks = 0;
  };
  struct Previous {
    uint64_t id, ticks;
    uint64_t gpu_ns = 0;   // (programs only)
  };

  class Model final : public gui::IGridModel {
   public:
    explicit Model(allocators::IAllocator& allocator) : rows(allocator) {}
    uint32_t row_count() const override { return static_cast<uint32_t>(rows.count()); }
    bool cell_text(uint32_t row, uint32_t column, String* out) const override;
    List<Row> rows;
    uint32_t ticks_per_second = 1000;
  };

  struct ProcessRow {
    uint64_t id = 0;
    char name[24] = {};
    bool windows = false;
    TaskState state = TaskState::Blocked;
    uint32_t threads = 0;
    uint32_t tenths = 0;
    uint32_t gpu_tenths = 0;   // its share of the GPU's time since the last update, in tenths of a percent
    uint64_t memory = 0;
  };

  class ProcessModel final : public gui::IGridModel {
   public:
    explicit ProcessModel(allocators::IAllocator& allocator) : rows(allocator) {}
    uint32_t row_count() const override { return static_cast<uint32_t>(rows.count()); }
    bool cell_text(uint32_t row, uint32_t column, String* out) const override;
    List<ProcessRow> rows;
  };

  // The row of one core on the Performance tab.
  struct CoreRow {
    explicit CoreRow(allocators::IAllocator& allocator) : row(allocator), title(allocator), value(allocator), meter(allocator) {}
    gui::Panel row;
    gui::Label title, value;
    gui::LevelMeter meter;
  };

  // Fills `row`'s three parts and docks it at the top of the Performance tab.
  void setup_stat_row(CoreRow& row, const char* title);

  static void on_show_processes(void* self, gui::Control&);
  static void on_show_performance(void* self, gui::Control&);
  static void on_close_window(void* self, gui::Control&);
  static void on_copy_row(void* self, gui::Control&);
  static void on_grid_menu_opening(void* self, gui::Control&);
  static void on_tab_changed(void* self, gui::Control&);
  static void on_show_hardware(void* self, gui::Control&);
  static void on_hardware_search(void* self, gui::Control&);
  static void on_show_usermode(void* self, gui::Control&);
  static void on_hardware_selection(void* self, gui::Control&);
  static void on_show_preferences(void* self, gui::Control&);
  static void on_preference_search(void* self, gui::Control&);
  static void on_preference_selection(void* self, gui::Control&);
  static void on_preference_activate(void* self, gui::Control&);
  static void on_preference_menu_opening(void* self, gui::Control&);
  static void on_preference_choice(void* self, gui::Control&);
  static void on_display_settings_item(void* self, gui::Control&);
  static void on_properties_item(void* self, gui::Control&);
  static void on_wireless_item(void* self, gui::Control&);
  static void on_device_item(void* self, gui::Control&);
  static void on_bluetooth_item(void* self, gui::Control&);
  static void on_battery_item(void* self, gui::Control&);
  static void on_copy_process_row(void* self, gui::Control&);
  static void on_process_menu_opening(void* self, gui::Control&);
  static void on_end_process(void* self, gui::Control&);
  static void on_end_result(void* self, gui::Control&);
  void end_process();      // (after the answer): asks the monitor to end end_pid_
  static void on_edit_copy(void* self, gui::Control&);
  static void on_any_properties(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);
  static void on_grid_selection(void* self, gui::Control&);
  void update_commands();      // the items of the menu bar, for the tab that is up and what is selected in it
  gui::DataGrid* shown_grid(); // the table of the tab that is up (nullptr: it has none)
  bool selected_adapter(uint32_t* id) const;
  bool selected_entry(HardwareEntry* out) const;
  void rebuild_hardware();
  void rebuild_preferences();

  // The value a context menu item of a preference picks (one per choice of the menu that is open).
  struct PreferenceOption {
    ComputerManager* self = nullptr;
    PreferenceId id = PreferenceId::ColorMode;
    uint32_t choice = 0;
  };

  // The hardware tree gives Enter to the frame when Alt is held: Alt+Enter is Properties, not "open the node".
  class DeviceTree final : public gui::TreeView {
   public:
    explicit DeviceTree(allocators::IAllocator& allocator) : TreeView(allocator) {}
    bool on_key(const gui::KeyArgs& args) override;
  };

  gui::MenuBar menu_;
  gui::NoticeDialog* notices_ = nullptr;
  gui::ContextMenu grid_menu_, process_grid_menu_;
  gui::MenuItem *copy_row_item_ = nullptr, *copy_process_row_item_ = nullptr, *end_process_item_ = nullptr;
  gui::MenuItem *edit_copy_item_ = nullptr, *about_item_ = nullptr;
  gui::MenuItem *menu_display_item_ = nullptr, *menu_wireless_item_ = nullptr, *menu_bluetooth_item_ = nullptr, *menu_battery_item_ = nullptr, *menu_properties_item_ = nullptr;
  gui::MenuItem *processes_item_ = nullptr, *performance_item_ = nullptr, *hardware_item_ = nullptr, *usermode_item_ = nullptr, *preferences_item_ = nullptr;
  gui::TabControl tabs_;
  gui::ScrollPanel core_scroll_;
  gui::Panel processes_page_, performance_page_, hardware_page_, usermode_page_, preferences_page_, cpu_row_, memory_row_;
  gui::Panel hardware_search_row_, preference_search_row_;
  gui::Label hardware_search_label_, preference_search_label_;
  gui::TextBox hardware_search_, preference_search_;
  DeviceTree tree_;
  gui::TreeView preference_tree_;
  gui::ContextMenu display_menu_, adapter_menu_, wireless_menu_, device_menu_, monitor_menu_, bluetooth_menu_, battery_menu_, preference_menu_;
  gui::MenuItem *device_properties_item_ = nullptr, *monitor_properties_item_ = nullptr, *monitor_settings_item_ = nullptr, *bluetooth_properties_item_ = nullptr, *bluetooth_settings_item_ = nullptr;
  gui::MenuItem *battery_settings_item_ = nullptr, *battery_properties_item_ = nullptr;
  gui::MenuItem *display_settings_item_ = nullptr, *properties_item_ = nullptr, *wireless_properties_item_ = nullptr, *wireless_adapter_item_ = nullptr;
  gui::Label hardware_info_, preference_info_;
  IHardwareInventory* inventory_ = nullptr;
  Preferences* preferences_ = nullptr;
  gui::Handler open_display_settings_, open_network_properties_, open_wireless_properties_, open_device_properties_, open_bluetooth_properties_, open_battery_settings_;
  HardwareGroup device_group_ = HardwareGroup::System;
  uint32_t properties_adapter_ = 0;
  int32_t group_nodes_[kHardwareGroupCount] = {};
  int32_t preference_group_nodes_[kPreferenceCategoryCount] = {};
  PreferenceOption preference_options_[kMaxPreferenceOptions];
  gui::Label cpu_title_, cpu_value_, memory_title_, memory_value_, info_;
  gui::LevelMeter cpu_meter_, memory_meter_;
  gui::DataGrid grid_, process_grid_;
  CoreRow gpu_row_, npu_row_, vram_row_, cpu_temp_row_, gpu_temp_row_, fan_row_, battery_row_;
  List<UniquePointer<CoreRow>> core_rows_;
  Model model_;
  ProcessModel process_model_;
  String hardware_filter_, preference_filter_, end_name_;      // end_name_: the program the open question is about, as it is named in it
  uint32_t group_open_mask_ = 0, group_had_mask_ = 0;   // the groups that were open, and those that were there at all (unfiltered)
  uint32_t preference_open_mask_ = 0, preference_had_mask_ = 0;
  bool tree_filtered_ = false;
  bool preference_tree_filtered_ = false;
  ISystemMonitor* monitor_ = nullptr;
  gui::MessageDialog* confirm_ = nullptr;
  uint64_t end_pid_ = 0;      // the program the open question is about
  List<TaskCore> previous_cores_;
  List<Previous> previous_threads_, previous_processes_;
  ArrayView<TaskThread> buffer_;
  ArrayView<TaskProcess> process_buffer_;
  uint64_t last_us_ = 0;
  uint64_t previous_npu_busy_us_ = 0;
  bool had_npu_ = false;
  bool have_previous_ = false;
};

}  // namespace desktop
