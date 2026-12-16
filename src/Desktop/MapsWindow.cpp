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

#include "Desktop/MapsWindow.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using maps::MapOrigin;
using maps::MapPhase;
using maps::MapService;

namespace {

constexpr int32_t kGap = 6, kRow = Painter::kControlHeight, kLabel = 20, kMenuBar = 22, kResultsWidth = 250;
constexpr uint32_t kRefreshPauseUs = 100000;      // between two looks at the service while it is busy
constexpr uint64_t kWorldBytes = 45ull << 20;     // about what the overview of the world is
constexpr StringView kWorldTitle = "World overview";
constexpr StringView kNoMapsHint = "There is no map on this computer yet. Choose one on the Offline Maps page.";

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) { return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)}; }
int32_t width_of(const Button& b) { return Button::standard_size_for(b.text()).width; }

// "350 m", "12.5 km", "840 km"
bool append_distance(double metres, String* out) {
  if (!(metres >= 0 && metres < 1e9)) return true;
  const uint64_t m = static_cast<uint64_t>(metres);
  if (m < 1000) return out->append_uint(m) && out->append(" m");
  if (m < 100000) return out->append_uint(m / 1000) && out->push_back('.') && out->append_uint(m % 1000 / 100) && out->append(" km");
  return out->append_uint(m / 1000) && out->append(" km");
}

bool contains_folded(StringView text, StringView wanted) {
  if (wanted.size() > text.size()) return false;
  for (uint64_t i = 0; i + wanted.size() <= text.size(); ++i)
    if (text.substr(i, wanted.size()).equals_ignore_case(wanted)) return true;
  return false;
}

// The smallest area around both. Areas that cross the 180th meridian widen it to the whole way round.
maps::GeoBounds around(const maps::GeoBounds& a, const maps::GeoBounds& b) {
  const bool across = a.west > a.east || b.west > b.east;
  return {across ? -180 : a.west < b.west ? a.west : b.west, a.south < b.south ? a.south : b.south, across ? 180 : a.east > b.east ? a.east : b.east, a.north > b.north ? a.north : b.north};
}

StringView origin_text(MapOrigin origin) {
  static constexpr StringView kTexts[] = {"Imported file", "Region", "Area of your choice", "Overview"};
  const uint32_t i = static_cast<uint32_t>(origin);
  return i < sizeof(kTexts) / sizeof(kTexts[0]) ? kTexts[i] : StringView();
}

MapsWindow& window_of(void* self) { return *static_cast<MapsWindow*>(self); }

}  // namespace

MapsWindow::MapsWindow(allocators::IAllocator& allocator)
    : Frame(allocator), allocator_(allocator), menu_(allocator), tabs_(allocator), map_page_(allocator, *this, &MapsWindow::arrange_map), offline_page_(allocator, *this, &MapsWindow::arrange_offline), status_(allocator),
      search_label_(allocator), search_(allocator, *this), find_(allocator), clear_(allocator), in_(allocator), out_(allocator), everything_(allocator), results_(allocator), map_(allocator), map_menu_(allocator),
      filter_label_(allocator), filter_(allocator), list_(allocator), list_menu_(allocator), details_(allocator), show_(allocator), download_(allocator), delete_(allocator), import_(allocator), area_button_(allocator),
      stop_(allocator), progress_(allocator), ask_(allocator), area_(allocator), asked_(allocator), shown_(allocator), rows_(allocator), places_(allocator), worker_(allocator) {
  set_title("Maps");
  set_bounds({80, 36, 860, 600});
  set_padding(Insets::all(6));
  set_minimize_enabled(true);

  if (Menu* file = menu_.add_menu("File")) {
    area_item_ = file->add_item("Download Visible Area...", {&MapsWindow::on_area, this}, "Ctrl+D");
    import_item_ = file->add_item("Import File...", {&MapsWindow::on_import, this}, "Ctrl+O");
    file->add_separator();
    file->add_item("Exit", {&MapsWindow::on_exit, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    edit->add_item("Find Place", {&MapsWindow::on_find, this}, "Ctrl+F");
    clear_item_ = edit->add_item("Clear Search", {&MapsWindow::on_clear, this});
    edit->add_separator();
    copy_item_ = edit->add_item("Copy Position", {&MapsWindow::on_copy_middle, this});
    pin_item_ = edit->add_item("Remove Pin", {&MapsWindow::on_remove_pin, this});
  }
  if (Menu* view = menu_.add_menu("View")) {
    in_item_ = view->add_item("Zoom In", {&MapsWindow::on_zoom_in, this}, "+");
    out_item_ = view->add_item("Zoom Out", {&MapsWindow::on_zoom_out, this}, "-");
    everything_item_ = view->add_item("Show Everything", {&MapsWindow::on_everything, this}, "Home");
  }
  if (Menu* maps = menu_.add_menu("Maps")) {
    show_item_ = maps->add_item("Show", {&MapsWindow::on_show, this});
    download_item_ = maps->add_item("Download", {&MapsWindow::on_download, this});
    stop_item_ = maps->add_item("Stop Download", {&MapsWindow::on_stop, this});
    delete_item_ = maps->add_item("Delete...", {&MapsWindow::on_delete, this}, "Del");
    maps->add_separator();
    refresh_item_ = maps->add_item("Refresh List", {&MapsWindow::on_refresh_list, this}, "F5");
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Maps", {&MapsWindow::on_about, this});

  // Map
  search_label_.set_text("Find:");
  search_.set_max_length(200);
  find_.set_text("Find");
  find_.on_click({&MapsWindow::on_search, this});
  clear_.set_text("Clear");
  clear_.on_click({&MapsWindow::on_clear, this});
  in_.set_text("Zoom In");
  in_.on_click({&MapsWindow::on_zoom_in, this});
  out_.set_text("Zoom Out");
  out_.on_click({&MapsWindow::on_zoom_out, this});
  everything_.set_text("Show Everything");
  everything_.on_click({&MapsWindow::on_everything, this});
  (void)results_.add_column("Place", 120);
  (void)results_.add_column("Kind", 60);
  (void)results_.add_column("Away", 64, Align::Right);
  results_.set_view_mode(ViewMode::Details);
  results_.set_visible(false);
  results_.on_selection_changed({&MapsWindow::on_found, this});
  results_.on_item_activated({&MapsWindow::on_found, this});
  map_.set_hint(kNoMapsHint);
  map_.on_view_changed({&MapsWindow::on_view, this});
  map_.on_home({&MapsWindow::on_everything, this});
  here_pin_item_ = map_menu_.add_item("Place Pin Here", {&MapsWindow::on_pin_here, this});
  here_unpin_item_ = map_menu_.add_item("Remove Pin", {&MapsWindow::on_remove_pin, this});
  here_copy_item_ = map_menu_.add_item("Copy Position", {&MapsWindow::on_copy_here, this});
  map_menu_.add_separator();
  here_area_item_ = map_menu_.add_item("Download Visible Area...", {&MapsWindow::on_area, this});
  map_.set_context_menu(&map_menu_);
  Control* const on_map[] = {&search_label_, &search_, &find_, &clear_, &out_, &in_, &everything_, &results_, &map_};
  for (Control* c : on_map) map_page_.add(c);      // (in reading order, which is the order Tab takes)

  // Offline Maps
  filter_label_.set_text("Search:");
  filter_.set_max_length(100);
  filter_.on_changed({&MapsWindow::on_filter, this});
  (void)list_.add_column("Map", 230);
  (void)list_.add_column("Size", 120, Align::Right);
  (void)list_.add_column("Region", 210);
  (void)list_.add_column("Status", 170);
  list_.set_view_mode(ViewMode::Details);
  list_.set_extended_selection(true);
  list_.on_selection_changed({&MapsWindow::on_row, this});
  list_.on_item_activated({&MapsWindow::on_row_activated, this});
  list_show_item_ = list_menu_.add_item("Show", {&MapsWindow::on_show, this});
  list_download_item_ = list_menu_.add_item("Download", {&MapsWindow::on_download, this});
  list_delete_item_ = list_menu_.add_item("Delete...", {&MapsWindow::on_delete, this});
  list_.set_context_menu(&list_menu_);
  details_.set_lines(2);
  show_.set_text("Show");
  show_.set_access_key('s');      // (not for the search box, which is ahead of it)
  show_.on_click({&MapsWindow::on_show, this});
  download_.set_text("Download");
  download_.on_click({&MapsWindow::on_download, this});
  delete_.set_text("Delete...");
  delete_.on_click({&MapsWindow::on_delete, this});
  import_.set_text("Import File...");
  import_.on_click({&MapsWindow::on_import, this});
  area_button_.set_text("Visible Area...");
  area_button_.on_click({&MapsWindow::on_area, this});
  stop_.set_text("Stop Download");
  stop_.on_click({&MapsWindow::on_stop, this});
  progress_.set_maximum(1000);
  Control* const on_offline[] = {&filter_label_, &filter_, &list_, &details_, &show_, &download_, &delete_, &import_, &area_button_, &stop_, &progress_};
  for (Control* c : on_offline) offline_page_.add(c);

  (void)tabs_.add_page("Map", &map_page_);
  (void)tabs_.add_page("Offline Maps", &offline_page_);
  add(&menu_);
  add(&tabs_);
  add(&status_);
  ask_.on_result({&MapsWindow::on_delete_answer, this});
  show_status();
  update_controls();
}

MapsWindow::~MapsWindow() { shut_down(); }

void MapsWindow::shut_down() {
  worker_.stop();      // (no refresh any more, and none can be queued)
  service_.reset();
}

void MapsWindow::set_clock(const uint64_t* now_us) {
  results_.set_clock(now_us);
  list_.set_clock(now_us);
  map_.set_clock(now_us);
}

void MapsWindow::set_host(const maps::MapHost& host) {
  if (service_ || !host.files) return;
  maps::MapHost mine = host;
  mine.changed = &MapsWindow::on_service_changed;
  mine.context = this;
  UniquePointer<MapService> made = UniquePointer<MapService>::make(allocator_, allocator_, mine);
  if (!made) [[unlikely]] return;
  made->start();
  maps::MapCamera camera;
  const bool seen = made->load_view(&camera);
  {
    UiGuard lock(this);
    network_ = host.network != nullptr;
    service_ = util::move(made);
    if (seen) map_.set_camera(camera);
    placed_ = seen;
  }
  refresh();
}

// --- Showing ----------------------------------------------------------------

void MapsWindow::on_service_changed(void* self) {
  MapsWindow& w = window_of(self);
  w.worker_.post({&MapsWindow::run_refresh, &w}, w, true);
}

void MapsWindow::run_refresh(void* self, Control&) {
  window_of(self).refresh();
  if (kernel::running()) kernel::sleep_us(kRefreshPauseUs);      // (what changes meanwhile is shown all at once)
}

void MapsWindow::refresh() {
  if (!service_) return;
  maps::MapStatus now(allocator_);
  if (!service_->status(&now)) [[unlikely]] return;
  UiGuard lock(this);
  const bool first = first_;
  first_ = false;
  const bool archives = first || now.maps_serial != shown_.maps_serial, offers = archives || now.offers_serial != shown_.offers_serial || now.job_file != shown_.job_file.view() || now.waiting != shown_.waiting;
  const bool found = !first && now.found_serial != shown_.found_serial, sizes = now.sizes_serial != shown_.sizes_serial;
  shown_ = util::move(now);
  if (archives) show_maps();
  if (offers) show_list();
  if (found) show_results();
  if (sizes && !shown_.measuring) area_.set_sizes(service_->sizes());
  show_status();
  update_controls();
}

void MapsWindow::show_maps() {
  List<SharedPointer<maps::MapArchive>> archives(allocator_);
  if (!service_->open_maps(&archives)) [[unlikely]] return;
  any_area_ = false;
  for (const SharedPointer<maps::MapArchive>& a : archives.view()) {
    const maps::GeoBounds area = a->header().bounds;
    everything_area_ = any_area_ ? around(everything_area_, area) : area;
    any_area_ = true;
  }
  map_.set_maps(static_cast<const List<SharedPointer<maps::MapArchive>>&>(archives).view());
  // The first map that arrives is shown as a whole, when there is room to show it in.
  if (!any_area_) placed_ = false;
  else if (!placed_ && map_.bounds().width) show_everything();
}

void MapsWindow::show_everything() {
  UiGuard lock(this);
  if (!any_area_) return;
  placed_ = true;
  map_.show_area(everything_area_);
}

void MapsWindow::show_list() {
  // (what was chosen stays chosen, also when an offer has become a map)
  List<String> chosen_titles(allocator_);
  for_chosen([&](const Row& r) {
    String title(allocator_);
    if (title.assign(r.title)) (void)chosen_titles.push_back(util::move(title));
  });
  list_.clear_items();
  rows_.clear();
  int32_t select = -1;
  const StringView wanted = filter_.text().trimmed();
  const auto put = [&](Row::Kind kind, StringView name, StringView title, uint64_t bytes, bool about, StringView region, StringView status) -> Row* {
    if (!wanted.empty() && !contains_folded(title, wanted) && !contains_folded(region, wanted)) return nullptr;
    UniquePointer<Row> row = UniquePointer<Row>::make(allocator_, allocator_);
    String size(allocator_), whole(allocator_);
    if (bytes) (void)(format_size(bytes, &size) && format_message(&whole, about ? "about %1" : "%1", size));
    if (!row || !row->name.assign(name) || !row->title.assign(title)) [[unlikely]] return nullptr;
    row->kind = kind;
    const StringView cells[] = {title, whole, region, status};
    if (list_.add_item(cells, 4, ItemIcon::File) < 0 || !rows_.push_back(util::move(row))) [[unlikely]] return nullptr;
    for (const String& t : chosen_titles.view())
      if (t == title && select < 0) select = static_cast<int32_t>(rows_.count()) - 1;
    return rows_[rows_.count() - 1].get();
  };
  bool world = false;
  service_->with_maps_and_offers([&](ArrayView<const UniquePointer<maps::MapRecord>> all, ArrayView<const UniquePointer<maps::MapOffer>> offers) {
    const auto offer_of = [&](const maps::MapRecord& r) -> const maps::MapOffer* {
      for (const UniquePointer<maps::MapOffer>& o : offers)
        if (!r.offer.empty() && o->id == r.offer.view()) return o.get();
      return nullptr;
    };
    // First what is here, then what is on its way, then what there is to get.
    List<String> here(allocator_);      // the offers that are no news
    for (uint32_t pass = 0; pass < 2; ++pass)
      for (const UniquePointer<maps::MapRecord>& r : all) {
        const bool finished = pass == 0;
        if (r->finished != finished) continue;
        world = world || r->origin == MapOrigin::World;
        const maps::MapOffer* offer = offer_of(*r);
        const StringView region = offer ? offer->group.view() : origin_text(r->origin);
        if (offer) {
          String id(allocator_);
          if (id.assign(offer->id)) (void)here.push_back(util::move(id));
        }
        const bool newer = finished && offer && offer->version != r->version.view();
        const bool now = shown_.job_file == r->file.view();
        Row* row = put(finished ? Row::Kind::Here : Row::Kind::Stopped, r->file, r->title.empty() ? r->file.view() : r->title.view(), finished || !r->bytes ? r->have : r->bytes, false, region,
                       newer ? "Update available" : finished ? "On this computer" : now ? "Downloading" : "Stopped");
        if (!row) continue;
        if (newer) (void)row->newer.assign(offer->id);
        row->area = r->area;
      }
    if (!world && network_) (void)put(Row::Kind::World, "world", kWorldTitle, kWorldBytes, true, origin_text(MapOrigin::World), {});
    for (const UniquePointer<maps::MapOffer>& o : offers) {
      bool known = false;
      for (const String& id : here.view()) known = known || id == o->id.view();
      const bool now = !shown_.job_file.empty() && shown_.job_file.view().starts_with(o->id.view()) && shown_.job == o->title.view();
      if (!known) (void)put(Row::Kind::Offered, o->id, o->title, o->megabytes * 1000000, true, o->group, now ? StringView("Downloading") : StringView());
    }
  });
  list_.select_item(select);
}

void MapsWindow::show_results() {
  results_.clear_items();
  places_.clear();
  service_->with_found([&](ArrayView<const UniquePointer<maps::FoundPlace>> found) {
    for (const UniquePointer<maps::FoundPlace>& p : found) {
      String away(allocator_);
      (void)append_distance(p->metres, &away);
      const StringView cells[] = {p->name, p->kind, p->kind == "Position" ? StringView() : away.view()};
      if (!places_.push_back(Place{p->at, p->zoom}) || results_.add_item(cells, 3, ItemIcon::File) < 0) [[unlikely]] break;
    }
  });
  const bool shown = searched_ && places_.count() != 0;
  if (results_.visible() != shown) {
    results_.set_visible(shown);
    if (map_page_.bounds().width) map_page_.layout();
  }
  if (shown) {
    results_.select_item(0);      // (the best match is shown at once)
    (void)show_found(0);
  }
}

bool MapsWindow::show_found(int32_t index) {
  UiGuard lock(this);
  if (index < 0 || static_cast<uint64_t>(index) >= places_.count()) return false;
  const Place place = places_[static_cast<uint64_t>(index)];
  String name(allocator_);
  (void)results_.item_text(static_cast<uint32_t>(index), 0, &name);
  placed_ = true;
  map_.set_pin(place.at, name);
  map_.go_to(place.at, place.zoom);
  update_controls();
  return true;
}

void MapsWindow::show_status() {
  const maps::MapStatus& s = shown_;
  String text(allocator_), a(allocator_), b(allocator_);
  if (!service_) {
    (void)text.assign("Maps needs a disk to keep the maps on.");
  } else if (!s.job.empty()) {
    switch (s.phase) {
      case MapPhase::Checking: (void)format_message(&text, "%1: checking what is already here...", s.job); break;
      case MapPhase::Copying:
      case MapPhase::Downloading:
        (void)(format_size(s.done, &a) && format_size(s.total, &b));
        (void)format_message(&text, s.phase == MapPhase::Copying ? "%1: %2 of %3 copied" : "%1: %2 of %3 downloaded", s.job, a, b);
        if (s.speed && s.total > s.done) {
          const uint64_t seconds = (s.total - s.done) / s.speed, minutes = seconds / 60;
          String more(allocator_);
          b.clear();
          (void)(format_size(s.speed, &a) && b.append_uint(minutes ? minutes : seconds));
          (void)(format_message(&more, minutes ? ", %1 a second, about %2 min left" : ", %1 a second, about %2 s left", a, b) && text.append(more));
        }
        break;
      default: (void)format_message(&text, "%1: asking the server...", s.job); break;
    }
    if (s.waiting) {
      a.clear();
      (void)(a.append_uint(s.waiting) && format_message(&b, " (%1 more waiting)", a) && text.append(b));
    }
  } else if (s.searching) {
    (void)text.assign("Searching the maps on this computer...");
  } else if (searched_ && tabs_.selected_page() == kMap) {
    if (places_.count() == 0) (void)text.assign("Nothing of that name is on the maps here. Streets are only found near what the map shows.");
    else (void)(a.append_uint(places_.count()) && format_message(&text, places_.count() == 1 ? "%1 place found." : "%1 places found.", a));
  } else if (!s.result.empty()) {
    (void)text.assign(s.result);
    if (!s.detail.empty()) (void)(text.append(" (") && text.append(s.detail) && text.push_back(')'));
  } else if (!map_.has_maps()) {
    (void)text.assign("No map on this computer yet.");
  } else {
    (void)text.assign("The maps on this computer work without a network.");
  }
  status_.set_text(text);
  const bool counts = !s.job.empty() && s.total && (s.phase == MapPhase::Downloading || s.phase == MapPhase::Copying || s.phase == MapPhase::Checking);
  progress_.set_value(counts ? (s.done >= s.total ? 1000 : s.done / (s.total / 1000 + 1)) : 0);

  // About the chosen map.
  uint32_t many = 0;
  for_chosen([&](const Row&) { ++many; });
  const Row* row = chosen();
  text.clear(), a.clear();
  if (many > 1) {
    (void)(a.append_uint(many) && format_message(&text, "%1 maps are selected.", a));
  } else if (!row) {
    (void)text.assign(network_ ? "Choose a map to keep on this computer. Start with the overview of the world, then get the regions you need in detail." : "There is no network here: maps can be imported from .pmtiles files.");
  } else {
    switch (row->kind) {
      case Row::Kind::Here:
        (void)format_message(&text, row->newer.empty() ? "%1 is on this computer and works without a network." : "%1 is on this computer. There is a newer map of it: Download gets that one and then removes this one.", row->title);
        break;
      case Row::Kind::Stopped: (void)format_message(&text, shown_.job_file == row->name.view() ? "%1 is being downloaded. It can be used when all of it is here." : "The download of %1 stopped. Download goes on where it was.", row->title); break;
      case Row::Kind::World: (void)text.assign("Countries, cities and the main roads of the whole world: what is around the detailed maps of regions."); break;
      case Row::Kind::Offered: (void)format_message(&text, "Streets, buildings and places of %1, in all detail.", row->title); break;
    }
  }
  details_.set_text(text);
}

const MapsWindow::Row* MapsWindow::chosen() const {
  const int32_t i = list_.selected_item();
  return list_.selection_count() == 1 && i >= 0 && static_cast<uint64_t>(i) < rows_.count() && list_.is_selected(static_cast<uint32_t>(i)) ? rows_[static_cast<uint64_t>(i)].get() : nullptr;
}

template <class F>
void MapsWindow::for_chosen(F&& use) const {
  for (uint64_t i = 0; i < rows_.count() && i < list_.item_count(); ++i)
    if (list_.is_selected(static_cast<uint32_t>(i))) use(*rows_[i]);
}

void MapsWindow::update_controls() {
  const auto both = [](Button* b, MenuItem* item, MenuItem* other, bool on) {
    if (b && b->enabled() != on) b->set_enabled(on);
    if (item && item->enabled() != on) item->set_enabled(on);
    if (other && other->enabled() != on) other->set_enabled(on);
  };
  const bool there = service_.get() != nullptr, shown = there && map_.has_maps();
  bool any = false, get = false;
  for_chosen([&](const Row& r) {
    any = any || r.kind == Row::Kind::Here || r.kind == Row::Kind::Stopped;
    get = get || (downloadable(r) && !(r.kind == Row::Kind::Stopped && shown_.job_file == r.name.view()));
  });
  const Row* row = chosen();
  both(&find_, nullptr, nullptr, shown);
  if (search_.enabled() != shown) search_.set_enabled(shown);
  both(&clear_, clear_item_, nullptr, searched_);
  both(&in_, in_item_, nullptr, shown && map_.can_zoom_in());
  both(&out_, out_item_, nullptr, shown && map_.can_zoom_out());
  both(&everything_, everything_item_, nullptr, shown);
  both(nullptr, copy_item_, here_copy_item_, shown);
  both(nullptr, here_pin_item_, nullptr, shown);
  both(nullptr, pin_item_, here_unpin_item_, map_.has_pin());
  both(&area_button_, area_item_, here_area_item_, shown && network_);
  both(&import_, import_item_, nullptr, there && file_dialog_ != nullptr);
  both(&show_, show_item_, list_show_item_, row && row->kind == Row::Kind::Here);
  both(&download_, download_item_, list_download_item_, there && network_ && get);
  both(&delete_, delete_item_, list_delete_item_, any);
  both(&stop_, stop_item_, nullptr, there && !shown_.job.empty());
  both(nullptr, refresh_item_, nullptr, there && network_);
}

// --- Commands ---------------------------------------------------------------

bool MapsWindow::search() {
  UiGuard lock(this);
  const StringView text = search_.text().trimmed();
  if (!service_ || text.empty()) return false;
  searched_ = true;
  tabs_.select_page(kMap);
  return service_->search(text, map_.camera().center);
}

void MapsWindow::clear_search() {
  UiGuard lock(this);
  searched_ = false;
  (void)search_.set_text({});
  map_.clear_pin();
  if (service_) (void)service_->search({}, map_.camera().center);
  results_.clear_items();
  places_.clear();
  if (results_.visible()) {
    results_.set_visible(false);
    map_page_.layout();
  }
  show_status();
  update_controls();
}

bool MapsWindow::show_selected() {
  UiGuard lock(this);
  const Row* row = chosen();
  if (!service_ || !row || row->kind != Row::Kind::Here) return false;
  maps::GeoBounds area = row->area;
  // (what the file itself says is more exact than what was asked for)
  service_->area_of(row->name, &area);
  tabs_.select_page(kMap);
  if (map_page_.bounds().width) map_page_.layout();
  placed_ = true;
  map_.show_area(area);
  if (window()) window()->set_focus(&map_);
  return true;
}

bool MapsWindow::download_selected() {
  List<UniquePointer<Row>> wanted(allocator_);
  {
    UiGuard lock(this);
    if (!service_ || !network_) return false;
    for_chosen([&](const Row& r) {
      UniquePointer<Row> copy = downloadable(r) ? UniquePointer<Row>::make(allocator_, allocator_) : UniquePointer<Row>();
      if (!copy || !copy->name.assign(r.kind == Row::Kind::Here ? r.newer : r.name)) return;
      copy->kind = r.kind;
      (void)wanted.push_back(util::move(copy));
    });
  }
  bool any = false;
  for (const UniquePointer<Row>& r : wanted.view()) {
    switch (r->kind) {
      case Row::Kind::World: any = service_->download_world() || any; break;
      case Row::Kind::Stopped: any = service_->resume(r->name) || any; break;
      default: any = service_->download_offer(r->name) || any; break;
    }
  }
  return any;
}

bool MapsWindow::ask_delete() {
  UiGuard lock(this);
  if (!service_ || !manager() || ask_.showing()) return false;
  asked_.clear();
  String title(allocator_), line(allocator_), count(allocator_);
  for_chosen([&](const Row& r) {
    String name(allocator_);
    if ((r.kind != Row::Kind::Here && r.kind != Row::Kind::Stopped) || !name.assign(r.name) || !asked_.push_back(util::move(name))) return;
    (void)title.assign(r.title);
  });
  if (asked_.count() == 0) return false;
  if (asked_.count() == 1) (void)format_message(&line, "Delete the map \"%1\" from this computer?", title);
  else (void)(count.append_uint(asked_.count()) && format_message(&line, "Delete %1 maps from this computer?", count));
  ask_.set_texts("Maps", line, "To use it again, it must be downloaded or imported again.", "Delete", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  return ask_.show(*manager());
}

bool MapsWindow::ask_area() {
  UiGuard lock(this);
  if (!service_ || !network_ || !map_.has_maps() || !manager() || area_.showing()) return false;
  const maps::GeoBounds area = map_.visible_area();
  // The most important name in sight is as good a name for the map as any.
  String names(allocator_);
  (void)map_.names(&names);
  StringView rest = names, first;
  (void)rest.next_token('\n', &first);
  if (first.empty() || first.size() > MapAreaDialog::kMaxTitle) first = "My area";
  if (!area_.show(*manager(), first, area, {&MapsWindow::on_area_answer, this})) return false;
  return service_->measure(area);
}

bool MapsWindow::import_map() {
  static constexpr FileDialog::Filter kFilters[] = {{"Maps (*.pmtiles)", "pmtiles"}, {"All files", ""}};
  return service_ && file_dialog_ && manager() && file_dialog_->show(*manager(), FileDialog::Mode::Open, "Import File", kFilters, 2, StringView(), {&MapsWindow::on_import_chosen, this});
}

bool MapsWindow::refresh_list() { return service_ && network_ && service_->refresh_offers(); }
void MapsWindow::stop_download() {
  if (service_) service_->cancel();
}

bool MapsWindow::copy_position(const maps::WorldPoint& place) {
  String text(allocator_);
  return clipboard() && maps::write_position(maps::to_geo(place), &text) && clipboard()->set_text(text);
}

// --- Handlers ---------------------------------------------------------------

void MapsWindow::on_search(void* self, Control&) { (void)window_of(self).search(); }
void MapsWindow::on_clear(void* self, Control&) {
  MapsWindow& w = window_of(self);
  w.clear_search();
  if (w.window()) w.window()->set_focus(&w.search_);
}
void MapsWindow::on_found(void* self, Control&) { (void)window_of(self).show_found(window_of(self).results_.selected_item()); }
void MapsWindow::on_view(void* self, Control&) {
  UiGuard lock(&window_of(self));
  window_of(self).update_controls();
}
void MapsWindow::on_everything(void* self, Control&) { window_of(self).show_everything(); }
void MapsWindow::on_zoom_in(void* self, Control&) { window_of(self).map_.zoom_by(maps::kZoomSteps); }
void MapsWindow::on_zoom_out(void* self, Control&) { window_of(self).map_.zoom_by(-maps::kZoomSteps); }
void MapsWindow::on_area(void* self, Control&) { (void)window_of(self).ask_area(); }
void MapsWindow::on_area_answer(void* self, Control&) {
  MapsWindow& w = window_of(self);
  if (!w.area_.accepted() || !w.service_) return;
  if (w.service_->download_area(w.area_.area_title(), w.area_.area(), w.area_.max_zoom())) w.tabs_.select_page(kOffline);
  else (void)NoticeDialog::post(w.notices_, w.manager(), NoticeKind::Warning, "The map cannot be downloaded: too many downloads are waiting already.", "Maps");
}
void MapsWindow::on_pin_here(void* self, Control&) {
  MapsWindow& w = window_of(self);
  UiGuard lock(&w);
  String text(w.allocator_);
  const maps::WorldPoint place = w.map_.menu_place();
  if (maps::write_position(maps::to_geo(place), &text)) w.map_.set_pin(place, text);
  w.update_controls();
}
void MapsWindow::on_remove_pin(void* self, Control&) {
  MapsWindow& w = window_of(self);
  UiGuard lock(&w);
  w.map_.clear_pin();
  w.update_controls();
}
void MapsWindow::on_copy_here(void* self, Control&) { (void)window_of(self).copy_position(window_of(self).map_.menu_place()); }
void MapsWindow::on_copy_middle(void* self, Control&) { (void)window_of(self).copy_position(window_of(self).map_.camera().center); }
void MapsWindow::on_find(void* self, Control&) {
  MapsWindow& w = window_of(self);
  const bool map = w.map_.has_maps() && w.tabs_.selected_page() == kMap;
  TextBox& box = map ? static_cast<TextBox&>(w.search_) : w.filter_;
  if (!w.window()) return;
  w.window()->set_focus(&box);
  box.select_all();
}
void MapsWindow::on_filter(void* self, Control&) {
  MapsWindow& w = window_of(self);
  UiGuard lock(&w);
  if (!w.service_) return;
  w.show_list();
  w.show_status();
  w.update_controls();
}
void MapsWindow::on_row(void* self, Control&) {
  MapsWindow& w = window_of(self);
  UiGuard lock(&w);
  w.show_status();
  w.update_controls();
}
void MapsWindow::on_row_activated(void* self, Control&) {
  MapsWindow& w = window_of(self);
  if (w.show_.enabled()) (void)w.show_selected();
  else if (w.download_.enabled()) (void)w.download_selected();
}
void MapsWindow::on_show(void* self, Control&) { (void)window_of(self).show_selected(); }
void MapsWindow::on_download(void* self, Control&) { (void)window_of(self).download_selected(); }
void MapsWindow::on_delete(void* self, Control&) { (void)window_of(self).ask_delete(); }
void MapsWindow::on_delete_answer(void* self, Control&) {
  MapsWindow& w = window_of(self);
  if (!w.ask_.accepted() || !w.service_) return;
  for (const String& file : w.asked_.view()) (void)w.service_->remove(file);
}
void MapsWindow::on_import(void* self, Control&) { (void)window_of(self).import_map(); }
void MapsWindow::on_import_chosen(void* self, Control&) {
  MapsWindow& w = window_of(self);
  if (!w.file_dialog_->accepted() || !w.service_) return;
  w.tabs_.select_page(kOffline);
  (void)w.service_->import_file(w.file_dialog_->selected_path());
}
void MapsWindow::on_refresh_list(void* self, Control&) { (void)window_of(self).refresh_list(); }
void MapsWindow::on_stop(void* self, Control&) { window_of(self).stop_download(); }
void MapsWindow::on_exit(void* self, Control&) { window_of(self).close(); }
void MapsWindow::on_about(void* self, Control&) {
  MapsWindow& w = window_of(self);
  (void)NoticeDialog::post(w.notices_, w.manager(), NoticeKind::Information,
                           "Maps shows maps that are kept on this computer. They are made of the data of OpenStreetMap (openstreetmap.org/copyright) by Protomaps and Project N.O.M.A.D.", "About Maps");
}

// --- Keys, focus and files --------------------------------------------------

bool MapsWindow::SearchBox::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    if (owner_.find_.enabled()) fire({&MapsWindow::on_search, &owner_});
    return true;
  }
  return TextBox::on_key(args);
}

bool MapsWindow::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (args.modifiers & modifier::kControl) {
    const auto is = [&](char letter) { return args.usage == key::kA + (letter - 'a'); };
    if (is('f')) return fire({&MapsWindow::on_find, this}), true;
    if (is('o') && import_.enabled()) return fire({&MapsWindow::on_import, this}), true;
    if (is('d') && area_button_.enabled()) return fire({&MapsWindow::on_area, this}), true;
  }
  if (args.usage == key::kDelete && list_.focused()) return fire({&MapsWindow::on_delete, this}), true;
  if (args.usage == (key::kF1 + 4) && refresh_item_ && refresh_item_->enabled()) return fire({&MapsWindow::on_refresh_list, this}), true;
  return Frame::on_key(args);
}

Control* MapsWindow::initial_focus() {
  if (tabs_.selected_page() == kOffline) return &list_;
  return map_.has_maps() ? static_cast<Control*>(&map_) : &tabs_;
}

void MapsWindow::window_closed(Window*) {
  if (service_ && placed_) (void)service_->save_view(map_.camera());
}

bool MapsWindow::accepts_drop(StringView text, int32_t, int32_t, const Control*) const {
  bool any = false;
  for (StringView line; text.next_token('\n', &line);) any |= line.starts_with('/') && line.ends_with(".pmtiles");
  return any && service_;
}

void MapsWindow::on_drop(StringView text, int32_t, int32_t, const Control*) {
  if (!service_) return;
  for (StringView line; text.next_token('\n', &line);)
    if (line.starts_with('/') && line.ends_with(".pmtiles")) (void)service_->import_file(line);
  tabs_.select_page(kOffline);
}

// --- Layout -----------------------------------------------------------------

void MapsWindow::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width), height = static_cast<int32_t>(area.height);
  place(menu_, rect(area.x, area.y, width, kMenuBar));
  menu_.layout();
  place(status_, rect(area.x, area.y + height - kLabel, width, kLabel));
  place(tabs_, rect(area.x, area.y + kMenuBar + kGap, width, height - kMenuBar - kLabel - 2 * kGap));
  const Rect2D inside = tabs_.page_rect();
  PagePanel* const pages[] = {&map_page_, &offline_page_};
  for (PagePanel* p : pages) {
    place(*p, inside);
    if (p->visible()) p->layout();
  }
}

void MapsWindow::arrange_map(const Rect2D& all) {
  const int32_t left = all.x + kGap, right = all.x + static_cast<int32_t>(all.width) - kGap, top = all.y + kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  int32_t x = right;
  Button* const above[] = {&everything_, &in_, &out_, &clear_, &find_};
  for (Button* b : above) {      // (from the right)
    const int32_t w = width_of(*b);
    x -= w;
    place(*b, rect(x, top, w, kRow));
    x -= b == &out_ ? 3 * kGap : kGap;
  }
  const int32_t label = Painter::text_width(search_label_.text()) + kGap;
  place(search_label_, rect(left, top, label, kRow));
  place(search_, rect(left + label, top, x - left - label, kRow));
  const int32_t y = top + kRow + kGap;
  int32_t from = left;
  if (results_.visible()) {
    const int32_t most = (right - left) / 2, side = most < kResultsWidth + kGap ? most : kResultsWidth + kGap;
    place(results_, rect(left, y, side, bottom - y));
    results_.layout();
    from += side + kGap;
  }
  place(map_, rect(from, y, right - from, bottom - y));
  map_.layout();
  if (!placed_ && any_area_ && map_.bounds().width) show_everything();
}

void MapsWindow::arrange_offline(const Rect2D& all) {
  const int32_t left = all.x + kGap, top = all.y + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  const int32_t label = Painter::text_width(filter_label_.text()) + kGap;
  place(filter_label_, rect(left, top, label, kRow));
  place(filter_, rect(left + label, top, width - label, kRow));
  int32_t x = left, y = bottom - kRow;
  Button* const below[] = {&show_, &download_, &delete_, &import_, &area_button_, &stop_};
  for (Button* b : below) {
    const int32_t w = width_of(*b);
    place(*b, rect(x, y, w, kRow));
    x += w + kGap;
  }
  place(progress_, rect(x, y, left + width - x, kRow));
  y -= kGap + 2 * kLabel;
  place(details_, rect(left, y, width, 2 * kLabel));
  place(list_, rect(left, top + kRow + kGap, width, y - top - kRow - 2 * kGap));
  list_.layout();
}

}  // namespace desktop
