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

// Maps: looks at maps that are kept on this computer, so that they work without a network (docs/Maps.md). Two pages:
//
//   Map            the map, dragged with the mouse or moved with the arrow keys, and a box to look for a place, a street or a position. What was found is listed
//                  at the left; choosing it shows it.
//   Offline Maps   the maps that are here and those there are to get: an overview of the world, and maps of regions. Others can be cut out of the map of the
//                  whole world (Download Visible Area) or imported as .pmtiles files. A download can be stopped and goes on later.
//
// The work is done by maps::MapService (src/Maps/MapService.hpp) on threads of its own; this window shows its state. Every command is in the menu bar too.
#pragma once
#include "Desktop/FileDialog.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Desktop/MapAreaDialog.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/MapView.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/ProgressBar.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Maps/MapService.hpp"

namespace desktop {

class MapsWindow : public gui::Frame {
 public:
  enum Page : int32_t { kMap, kOffline };

  explicit MapsWindow(allocators::IAllocator& allocator);
  ~MapsWindow();

  // What the maps are kept in and fetched with (its `changed` is taken by the window). Everything in it must outlive the window. Without files the window does
  // nothing.
  void set_host(const maps::MapHost& host);
  void set_file_dialog(FileDialog* dialog) { file_dialog_ = dialog; }
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; }
  void set_clock(const uint64_t* now_us);
  // Ends everything that is going on, for good; before what the host points to goes away.
  void shut_down();

  // The commands behind the controls. False: not possible now.
  bool search();                     // what is in the search box
  void clear_search();
  bool show_found(int32_t index);
  bool show_selected();              // the chosen map, on the Map page
  void show_everything();            // all that the maps here cover
  bool download_selected();
  bool ask_delete();
  bool ask_area();                   // "Download Visible Area..."
  bool import_map();                 // asks for the file
  bool refresh_list();
  void stop_download();
  bool copy_position(const maps::WorldPoint& place);
  void show_page(Page page) { tabs_.select_page(page); }

  maps::MapService* service() { return service_.get(); }
  // Shows what is new. The window does so by itself.
  void refresh();

  gui::TabControl& tabs() { return tabs_; }
  gui::MapView& map() { return map_; }
  gui::TextBox& search_box() { return search_; }
  gui::ListView& results() { return results_; }
  gui::TextBox& filter_box() { return filter_; }
  gui::ListView& list() { return list_; }
  gui::Button& show_button() { return show_; }
  gui::Button& download_button() { return download_; }
  gui::Button& delete_button() { return delete_; }
  gui::Button& stop_button() { return stop_; }
  gui::Button& area_button() { return area_button_; }
  gui::ProgressBar& progress_bar() { return progress_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::MessageDialog& question() { return ask_; }
  MapAreaDialog& area_dialog() { return area_; }
  StringView status() const { return status_.text(); }
  StringView details() const { return details_.text(); }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  gui::Control* initial_focus() override;
  void window_closed(gui::Window* window) override;
  // .pmtiles files from a file explorer.
  bool accepts_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) const override;
  void on_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) override;

 private:
  // One page: it asks the window to place what is on it.
  class PagePanel final : public gui::Panel {
   public:
    PagePanel(allocators::IAllocator& allocator, MapsWindow& owner, void (MapsWindow::*arrange)(const gui::Rect2D&)) : Panel(allocator), owner_(owner), arrange_(arrange) { set_style(gui::PanelStyle::Transparent); }
    void layout() override { (owner_.*arrange_)(client_rect()); }

   private:
    MapsWindow& owner_;
    void (MapsWindow::*arrange_)(const gui::Rect2D&);
  };
  // The search box: Enter searches.
  class SearchBox final : public gui::TextBox {
   public:
    SearchBox(allocators::IAllocator& allocator, MapsWindow& owner) : TextBox(allocator), owner_(owner) {}
    bool on_key(const gui::KeyArgs& args) override;

   private:
    MapsWindow& owner_;
  };
  // A row of the list of maps.
  struct Row {
    enum class Kind : uint8_t { Here, Stopped, World, Offered };
    explicit Row(allocators::IAllocator& a) : name(a), title(a), newer(a) {}
    Kind kind = Kind::Offered;
    String name;                 // the file of a map that is here (Here, Stopped), the MapOffer::id otherwise
    String title;
    String newer;                // Here: the offer that is newer, "": none
    maps::GeoBounds area;        // Here
  };
  struct Place {
    maps::WorldPoint at;
    uint32_t zoom = 0;
  };

  void arrange_map(const gui::Rect2D& area);
  void arrange_offline(const gui::Rect2D& area);
  void show_maps();          // the service's maps in the view
  void show_list();
  void show_results();
  void show_status();
  void update_controls();
  const Row* chosen() const;                                  // the one row that is selected; null: none or several
  template <class F>
  void for_chosen(F&& use) const;                             // every selected row
  bool downloadable(const Row& row) const { return row.kind != Row::Kind::Here || !row.newer.empty(); }

  static void on_service_changed(void* self);
  static void run_refresh(void* self, gui::Control&);
  static void on_search(void* self, gui::Control&);
  static void on_clear(void* self, gui::Control&);
  static void on_found(void* self, gui::Control&);
  static void on_view(void* self, gui::Control&);
  static void on_everything(void* self, gui::Control&);
  static void on_zoom_in(void* self, gui::Control&);
  static void on_zoom_out(void* self, gui::Control&);
  static void on_area(void* self, gui::Control&);
  static void on_area_answer(void* self, gui::Control&);
  static void on_pin_here(void* self, gui::Control&);
  static void on_remove_pin(void* self, gui::Control&);
  static void on_copy_here(void* self, gui::Control&);
  static void on_copy_middle(void* self, gui::Control&);
  static void on_find(void* self, gui::Control&);
  static void on_filter(void* self, gui::Control&);
  static void on_row(void* self, gui::Control&);
  static void on_row_activated(void* self, gui::Control&);
  static void on_show(void* self, gui::Control&);
  static void on_download(void* self, gui::Control&);
  static void on_delete(void* self, gui::Control&);
  static void on_delete_answer(void* self, gui::Control&);
  static void on_import(void* self, gui::Control&);
  static void on_import_chosen(void* self, gui::Control&);
  static void on_refresh_list(void* self, gui::Control&);
  static void on_stop(void* self, gui::Control&);
  static void on_exit(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);

  allocators::IAllocator& allocator_;
  gui::MenuBar menu_;
  gui::MenuItem *area_item_ = nullptr, *import_item_ = nullptr, *in_item_ = nullptr, *out_item_ = nullptr, *everything_item_ = nullptr, *clear_item_ = nullptr, *pin_item_ = nullptr, *copy_item_ = nullptr, *show_item_ = nullptr,
                *download_item_ = nullptr, *stop_item_ = nullptr, *delete_item_ = nullptr, *refresh_item_ = nullptr, *here_pin_item_ = nullptr, *here_unpin_item_ = nullptr, *here_copy_item_ = nullptr, *here_area_item_ = nullptr,
                *list_show_item_ = nullptr, *list_download_item_ = nullptr, *list_delete_item_ = nullptr;
  gui::TabControl tabs_;
  PagePanel map_page_, offline_page_;
  gui::Label status_;
  // Map
  gui::Label search_label_;
  SearchBox search_;
  gui::Button find_, clear_, in_, out_, everything_;
  gui::ListView results_;
  gui::MapView map_;
  gui::ContextMenu map_menu_;
  // Offline Maps
  gui::Label filter_label_;
  gui::TextBox filter_;
  gui::ListView list_;
  gui::ContextMenu list_menu_;
  gui::Paragraph details_;
  gui::Button show_, download_, delete_, import_, area_button_, stop_;
  gui::ProgressBar progress_;

  gui::MessageDialog ask_;
  MapAreaDialog area_;
  List<String> asked_;                      // the files a question is about
  FileDialog* file_dialog_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;

  // What is shown (guarded by the UI lock).
  maps::MapStatus shown_;
  List<UniquePointer<Row>> rows_;           // of list_
  List<Place> places_;                      // of results_
  maps::GeoBounds everything_area_;
  bool any_area_ = false, searched_ = false, first_ = true, placed_ = false, network_ = false;
  HandlerThread worker_;                    // refreshes
  UniquePointer<maps::MapService> service_;
};

}  // namespace desktop
