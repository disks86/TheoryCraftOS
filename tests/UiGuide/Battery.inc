// The battery: its icon in the taskbar (right of the padlock, filled as far as it is charged), its menu (Battery Settings, Properties: the
// same as the battery's menu in the computer manager's hardware tree), and Battery Settings (the charge limit).

namespace battery_test {

struct FakeBattery final : desktop::IBatterySettings {
  desktop::TaskBattery battery;
  desktop::BatteryChargeLimit limit;
  bool refuse = false;
  int sets = 0;
  int last = -1;
  int status_reads = 0;
  FakeBattery() {
    battery.present = true;
    battery.percent = 85;
    battery.state = desktop::ChargeState::Charging;
    limit.available = true;
    limit.takes_percent = true;
    limit.minimum = 20;
    limit.known = true;
    limit.limited = true;
    limit.percent = 80;
    limit.source = "ThinkPad";
  }
  desktop::TaskBattery status() override { ++status_reads; return battery; }
  desktop::BatteryChargeLimit charge_limit() override { return limit; }
  bool set_charge_limit(uint8_t percent) override {
    ++sets;
    if (refuse) return false;
    last = percent;
    limit.known = true;
    limit.limited = percent < 100;
    limit.percent = percent;
    return true;
  }
};

struct Inventory final : desktop::IHardwareInventory {
  desktop::HardwareEntry entries[2];
  Inventory() {
    entries[0].group = desktop::HardwareGroup::Batteries;
    snprintf(entries[0].name, sizeof entries[0].name, "Battery");
    entries[1].group = desktop::HardwareGroup::Audio;
    snprintf(entries[1].name, sizeof entries[1].name, "USB Headset");
  }
  bool refresh() override { return false; }
  uint32_t count() const override { return 2; }
  bool entry(uint32_t index, desktop::HardwareEntry* out) const override {
    if (index >= 2) return false;
    *out = entries[index];
    return true;
  }
};

struct Details final : desktop::IDeviceDetails {
  desktop::HardwareGroup group = desktop::HardwareGroup::System;
  uint32_t id = 99;
  bool describe(desktop::HardwareGroup g, uint32_t i, desktop::DevicePropertyList* out) override {
    group = g;
    id = i;
    out->clear();
    snprintf(out->title, sizeof out->title, "Battery");
    return out->add("Charge", "85% - Charging");
  }
};

int32_t tree_node(TreeView& tree, const char* text) {
  for (uint32_t n = 0; n < tree.node_count(); ++n)
    if (tree.node_text(static_cast<int32_t>(n)).equals(text)) return static_cast<int32_t>(n);
  return -1;
}

// Battery Settings, Properties: the battery's commands, Properties last, nothing ending in "...".
bool battery_menu_shape(Menu& m) {
  return m.item_count() == 3 && m.item(0)->text.view().equals("Battery Settings") && m.item(1)->separator && m.item(2)->text.view().equals("Properties");
}

uint16_t row(const desktop::BatteryTrayIcon::Picture& p, int32_t y) { return p.rows[y]; }

// With TCOS_UI_SHOTS set to a folder, the screen is written there as <name>.ppm (to look at the result; nothing is checked).
void shot(Screen& screen, Window& w, const char* name) {
  const char* folder = getenv("TCOS_UI_SHOTS");
  if (!folder) return;
  w.render();
  char path[512];
  snprintf(path, sizeof path, "%s/%s.ppm", folder, name);
  FILE* f = fopen(path, "wb");
  if (!f) return;
  fprintf(f, "P6\n%u %u\n255\n", screen.surface.width, screen.surface.height);
  for (uint32_t y = 0; y < screen.surface.height; ++y)
    for (uint32_t x = 0; x < screen.surface.width; ++x) {
      const uint32_t p = screen.px(static_cast<int32_t>(x), static_cast<int32_t>(y));
      const unsigned char rgb[3] = {static_cast<unsigned char>(p >> 16), static_cast<unsigned char>(p >> 8), static_cast<unsigned char>(p)};
      fwrite(rgb, 1, 3, f);
    }
  fclose(f);
}

}  // namespace battery_test

static void ui_guide_battery() {
  namespace bt = battery_test;
  using desktop::BatteryTrayIcon;
  using desktop::ChargeState;
  using desktop::TaskBattery;

  // --- The picture: the outline and knob always, the inside filled from the left as far as it is charged, a bolt while charging, a bar
  // across while the charge is not known. (Shape, not colour, says it.)
  {
    TaskBattery b;
    b.present = true;
    b.percent = 100;
    b.state = ChargeState::Full;
    const BatteryTrayIcon::Picture full = BatteryTrayIcon::picture(b);
    CHECK(bt::row(full, 4) == 0x3FFF && bt::row(full, 11) == 0x3FFF);          // the top and bottom edges
    CHECK(bt::row(full, 6) == (0x2001 | 0xC000 | 0x0FFC));                      // sides, knob, all ten pixels of fill
    b.percent = 50;
    const BatteryTrayIcon::Picture half = BatteryTrayIcon::picture(b);
    CHECK(bt::row(half, 7) == (0x2001 | 0xC000 | 0x007C));                      // five of ten
    b.percent = 1;
    CHECK(bt::row(BatteryTrayIcon::picture(b), 8) == (0x2001 | 0xC000 | 0x0004));   // a sliver: anything left shows
    b.percent = 0;
    CHECK(bt::row(BatteryTrayIcon::picture(b), 8) == (0x2001 | 0xC000));
    b.percent = 50;
    b.state = ChargeState::Charging;
    const BatteryTrayIcon::Picture charging = BatteryTrayIcon::picture(b);
    bool differs = false;
    for (int32_t y = 0; y < 16; ++y) differs |= charging.rows[y] != half.rows[y];
    CHECK(differs && charging.rows[3] != 0 && charging.rows[12] != 0);          // the bolt reaches out of the battery
    b.percent = -1;
    b.state = ChargeState::Unknown;
    const BatteryTrayIcon::Picture unknown = BatteryTrayIcon::picture(b);
    CHECK(bt::row(unknown, 6) != (0x2001 | 0xC000) && bt::row(unknown, 9) != bt::row(unknown, 6));   // a slanted bar
  }

  TestAllocator a;
  {
    Screen screen(a, 1024, 768);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    Window& w = d.window();
    BatteryTrayIcon& icon = d.battery_icon();
    // Without a battery there is no icon.
    CHECK(!icon.visible());
    bt::FakeBattery battery;
    battery.battery.present = false;
    d.set_battery(&battery);
    CHECK(!icon.visible());
    // A battery: the icon shows left of the clock, and its tooltip says the charge and where the limit stops it.
    battery.battery.present = true;
    d.set_battery(&battery);
    w.layout();
    CHECK(icon.visible() && icon.bounds().width > 0);
    CHECK(icon.bounds().x + static_cast<int32_t>(icon.bounds().width) <= d.clock().bounds().x);
    CHECK(icon.hint().equals("Battery: 85% - Charging (charging stops at 80%)"));
    // It follows the battery every few seconds.
    battery.battery.percent = 40;
    battery.battery.state = ChargeState::Discharging;
    battery.limit.limited = false;
    battery.limit.percent = 100;
    d.step(1000000);
    d.step(70000000);
    CHECK(icon.hint().equals("Battery: 40% - Discharging"));
    // Next to the padlock: once there is a VPN, the padlock is directly left of the battery.
    // (the padlock's own tests are in Vpn.inc)
    battery.battery.percent = -1;
    d.step(80000000);
    CHECK(icon.hint().equals("Battery: charge not known"));
    battery.battery.percent = 85;
    battery.battery.state = ChargeState::Charging;
    battery.limit.limited = true;
    battery.limit.percent = 80;
    d.set_battery(&battery);

    // The menu: Battery Settings, Properties; Battery Settings opens the window.
    bt::shot(screen, w, "battery-tray");
    right_click(w, center(icon).x, center(icon).y);
    CHECK(w.popup() && d.battery_menu().open() && bt::battery_menu_shape(d.battery_menu().menu()));
    bt::shot(screen, w, "battery-menu");
    CHECK(click_popup_item(w, &d.battery_menu().menu(), "Battery Settings"));
    desktop::BatterySettings& s = d.battery_settings();
    CHECK(s.manager() && s.title().equals("Battery Settings") && !s.minimize_enabled() && !s.maximize_enabled() && s.ok_button().is_default());
    w.layout();
    // Filled from the firmware: the limit is on, at 80%, nothing to apply yet.
    CHECK(s.limit_check().checked() && s.limit_check().enabled() && s.stop_box().value() == 80 && s.stop_box().enabled());
    CHECK(!s.apply_button().enabled() && s.charge_line().text().equals("85% - Charging") && s.meter().level() == 85);
    CHECK(s.stop_box().minimum() == 20 && s.stop_box().maximum() == 99 && s.percent_shown());
    CHECK(s.note_line().text().size() > 0);
    bt::shot(screen, w, "battery-settings");
    // A new value: Apply becomes available and sets it; then there is nothing to apply again.
    s.stop_box().set_value(70);
    CHECK(s.apply_button().enabled());
    click_center(w, s.apply_button());
    CHECK(battery.last == 70 && battery.sets == 1 && !s.apply_button().enabled() && s.manager());
    // Turning the limit off makes the percentage unavailable; OK applies it (100: no limit) and closes.
    click_center(w, s.limit_check());
    CHECK(!s.limit_check().checked() && !s.stop_box().enabled() && s.apply_button().enabled());
    click_center(w, s.ok_button());
    CHECK(battery.last == 100 && !s.manager());
    // The tooltip follows the limit once the window has closed.
    d.step(90000000);
    d.step(96000000);
    CHECK(icon.hint().equals("Battery: 85% - Charging"));

    // A click on the icon opens it too (and so do Space and Enter on it).
    click_center(w, icon);
    CHECK(s.manager() && !s.limit_check().checked());
    // Escape is Cancel: what was chosen is dropped.
    click_center(w, s.limit_check());
    CHECK(s.limit_check().checked());
    press(w, key::kEscape);
    CHECK(!s.manager() && battery.sets == 2);
    w.set_focus(&icon);
    press(w, key::kSpace);
    CHECK(s.manager() && !s.limit_check().checked());   // (opened again from the firmware: off)

    // A firmware that refuses: the window stays, says why, and the focus goes to the check box.
    battery.refuse = true;
    click_center(w, s.limit_check());
    press(w, key::kEnter);                              // (Enter: OK)
    CHECK(s.manager() && s.status_line().text().size() > 0 && w.focus() == &s.limit_check() && battery.sets == 3);
    // Changing the choice clears the message.
    s.stop_box().set_value(75);
    CHECK(s.status_line().text().empty());
    battery.refuse = false;

    // The close button with a change not applied asks; Don't Apply closes without setting it.
    CHECK(s.pending() && !s.close_requested() && d.battery_confirm_dialog().showing());
    CHECK(d.battery_confirm_dialog().title().equals("Battery Settings") && !s.apply_button().enabled());
    click_center(w, d.battery_confirm_dialog().alternate_button());
    CHECK(!d.battery_confirm_dialog().showing() && !s.manager() && battery.sets == 3);
    // ... and Apply applies it and closes.
    d.open_battery_settings();
    click_center(w, s.limit_check());
    CHECK(s.pending() && !s.close_requested());
    click_center(w, d.battery_confirm_dialog().accept_button());
    CHECK(!s.manager() && battery.last == 80);

    // Properties from the icon's menu: the battery's sheet.
    bt::Details details;
    d.set_device_details(&details);
    right_click(w, center(icon).x, center(icon).y);
    CHECK(click_popup_item(w, &d.battery_menu().menu(), "Properties"));
    CHECK(d.device_properties().manager() && details.group == desktop::HardwareGroup::Batteries && details.id == 0);
    press(w, key::kEscape);
    CHECK(!d.device_properties().manager());

    // An on / off limit (Lenovo's conservation mode): no percentage, the line says the firmware picks the level.
    battery.limit.takes_percent = false;
    battery.limit.limited = false;
    d.open_battery_settings();
    w.layout();
    CHECK(s.manager() && !s.percent_shown() && s.note_line().text().equals("The firmware chooses where charging stops (60 to 80%, depending on the model)."));
    click_center(w, s.limit_check());
    click_center(w, s.ok_button());
    CHECK(!s.manager() && battery.last < 100 && battery.limit.limited);

    // No charge limit: the controls are unavailable and the line says why; OK just closes.
    battery.limit = desktop::BatteryChargeLimit();
    const int sets = battery.sets;
    d.open_battery_settings();
    w.layout();
    CHECK(!s.limit_check().enabled() && !s.stop_box().enabled() && !s.apply_button().enabled() && s.percent_shown());
    CHECK(s.note_line().text().equals("This computer's firmware has no charge limit."));
    press(w, key::kEnter);
    CHECK(!s.manager() && battery.sets == sets);
  }
  CHECK(a.live == 0);

  // --- The hardware tree: the battery under Batteries, with the same menu, and Battery Settings in the Device menu.
  {
    Screen screen(a, 1024, 768);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    Window& w = d.window();
    bt::FakeBattery battery;
    bt::Inventory inventory;
    bt::Details details;
    d.set_battery(&battery);
    d.set_hardware_inventory(&inventory);
    d.set_device_details(&details);
    d.open_computer_manager();
    desktop::ComputerManager& cm = d.computer_manager();
    cm.tabs().select_page(2);
    w.layout();
    TreeView& tree = cm.hardware_tree();
    const int32_t group = cm.hardware_group_node(desktop::HardwareGroup::Batteries);
    CHECK(group >= 0 && tree.node_text(group).equals("Batteries") && tree.child_count(group) == 1);
    CHECK(bt::battery_menu_shape(cm.battery_menu().menu()));
    MenuBar& bar = cm.menu_bar();
    tree.select(bt::tree_node(tree, "USB Headset"));
    CHECK(!bar.find_item("Device", "Battery Settings")->enabled());
    tree.select(bt::tree_node(tree, "Battery"));
    CHECK(bar.find_item("Device", "Battery Settings")->enabled());
    // Shift+F10 on the battery: its menu; Battery Settings opens the same window as the icon.
    w.set_focus(&tree);
    press(w, static_cast<uint8_t>(key::kF1 + 9), modifier::kLeftShift);
    CHECK(cm.battery_menu().open());
    bt::shot(screen, w, "battery-hardware-tree");
    CHECK(click_popup_item(w, &cm.battery_menu().menu(), "Battery Settings"));
    CHECK(d.battery_settings().manager() != nullptr);
    press(w, key::kEscape);
    CHECK(!d.battery_settings().manager());
    // The Device menu has it too, and Properties is the battery's sheet.
    w.set_focus(&tree);
    CHECK(choose(w, bar, "Device", "Battery Settings") && d.battery_settings().manager());
    press(w, key::kEscape);
    w.set_focus(&tree);
    press(w, static_cast<uint8_t>(key::kF1 + 9), modifier::kLeftShift);
    CHECK(click_popup_item(w, &cm.battery_menu().menu(), "Properties"));
    CHECK(d.device_properties().manager() && details.group == desktop::HardwareGroup::Batteries && details.id == 0);
  }
  CHECK(a.live == 0);
}
