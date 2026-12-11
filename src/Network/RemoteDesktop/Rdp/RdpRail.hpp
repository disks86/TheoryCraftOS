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

// RemoteApp: the Remote Programs Virtual Channel Extension (MS-RDPERP), client side. A remote program's windows are shown as windows of this
// desktop instead of the whole remote desktop (Desktop/RemoteApps.hpp makes them frames of the window manager). See docs/RemoteDesktop.md.
//
// The pieces:
//  - The static channel "rail" (RailChannel): the server's Handshake or HandshakeEx is answered with this end's Handshake, the Client Information
//    PDU (local move/size, auto-reconnect, z-order sync, resize margins, high-DPI icons, app bars, power display requests, two-way cloaking), the
//    Client System Parameters (high contrast, keyboard cues, keyboard preference, mouse button swap, full-window drag, the work area, the taskbar's
//    place, the display) and the input language (Language/IME Information), then the Client Execute PDU that starts the program (an executable or
//    a file, its working folder, its arguments; environment variables expanded in the folder and the arguments). The server sends the Execute
//    Result (its error codes become exec_result_text()), Server System Parameters (the screen saver), Min Max Info and the Local Move/Size Start
//    and End of a move or size the user begins on the remote title bar or border (this end runs it with the mouse), Get AppId Response (and its
//    extended form with the process), Language Bar Information, Language/IME Information and Compartment Status (the server's input method),
//    Z-Order Sync, Cloak, Power Display Request, Text Scale and Caret Blink; this end sends Activate, System Command, System Menu, Notify Event
//    (a click on a notification icon), Window Move, Snap Arrange, Get AppId Request, Language Bar, Compartment Status, Cloak, Text Scale and Caret
//    Blink Information. A Taskbar Information PDU (tab ordering, for a client with a shell of its own) is not answered.
//  - The windowing alternate secondary drawing orders (MS-RDPERP 2.2.1.3, order type TS_ALTSEC_WINDOW, which Rdp/RdpOrders.hpp hands here):
//    New/Existing Window with every field (owner, style and extended style, show state, title, client area offset and size, resize margins,
//    RemoteApp content, root parent, window offset and size, client delta, the window region, the visible region, the overlay description,
//    taskbar button, enforce server z-order, app bar state and edge), Window Icon (TS_ICON_INFO at 1, 4, 8, 16, 24 and 32 bits per pixel with
//    its AND mask, small and large, and the taskbar overlay icon) and Cached Icon (the icon cache the Window List capability set offers), Deleted
//    Window; Notification Icon (new, existing and deleted: version, tooltip, balloon, state, icon and cached icon); Monitored Desktop (the active
//    window, the z-order, the hooked state and the arc) and Non-Monitored Desktop.
//  - The pictures: without the graphics pipeline the session's framebuffer is the remote desktop, and each window shows its part of it (its
//    visible region); with it the server maps a surface to each window (MapSurfaceToWindow, MapSurfaceToScaledWindow), whose pixels are kept
//    here per window (graphics_window_update()).
//
// RemoteApps is the model the user interface reads: guarded by its own mutex, written by the session's thread (the channel, the orders, the
// graphics pipeline) and read by the interface's, which also queues the PDUs it wants sent (they go at the session's next poll). Lock order: the
// framebuffer's mutex may be held when the model's is taken (the orders are decoded under it), never the other way. The session it is attached
// to (attach(): input, the framebuffer) is guarded by a third mutex, which the interface holds while it uses the framebuffer; the session's
// thread never takes it.
#pragma once
#include "Network/RemoteDesktop/Rdp/RdpChannels.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace rail {

// TS_RAIL_ORDER_* (MS-RDPERP 2.2.2.1.1).
enum Order : uint16_t {
  kExec = 0x0001, kActivate = 0x0002, kSysParam = 0x0003, kSysCommand = 0x0004, kHandshake = 0x0005, kNotifyEvent = 0x0006, kWindowMove = 0x0008,
  kLocalMoveSize = 0x0009, kMinMaxInfo = 0x000A, kClientStatus = 0x000B, kSysMenu = 0x000C, kLangBarInfo = 0x000D, kGetAppIdReq = 0x000E,
  kGetAppIdResp = 0x000F, kTaskbarInfo = 0x0010, kLanguageImeInfo = 0x0011, kCompartmentInfo = 0x0012, kHandshakeEx = 0x0013, kZOrderSync = 0x0014,
  kCloak = 0x0015, kPowerDisplayRequest = 0x0016, kSnapArrange = 0x0017, kGetAppIdRespEx = 0x0018, kTextScaleInfo = 0x0019, kCaretBlinkInfo = 0x001A,
  kExecResult = 0x0080,
};
constexpr uint32_t kHeaderSize = 4;
constexpr uint64_t kMaxPdu = 0xFFFF;

// The capability sets of the Confirm Active PDU: Remote Programs (TS_RAIL_CAPABILITYSET, 2.2.1.1.1) and Window List (TS_WINDOW_CAPABILITYSET, 2.2.1.1.2).
constexpr uint16_t kCapRail = 0x0017, kCapWindow = 0x0018;
constexpr uint32_t kRailLevelSupported = 0x01, kRailLevelDockedLangbar = 0x02, kRailLevelShellIntegration = 0x04, kRailLevelLanguageImeSync = 0x08,
                   kRailLevelServerToClientImeSync = 0x10, kRailLevelHideMinimizedApps = 0x20, kRailLevelWindowCloaking = 0x40, kRailLevelHandshakeEx = 0x80;
// What this end offers: everything but the docked language bar (the desktop has no language bar to dock it to).
constexpr uint32_t kRailLevelOffered = kRailLevelSupported | kRailLevelShellIntegration | kRailLevelLanguageImeSync | kRailLevelServerToClientImeSync |
                                       kRailLevelHideMinimizedApps | kRailLevelWindowCloaking | kRailLevelHandshakeEx;
constexpr uint32_t kWindowLevelNotSupported = 0, kWindowLevelSupported = 1, kWindowLevelSupportedEx = 2;
constexpr uint8_t kIconCaches = 3;
constexpr uint16_t kIconCacheEntries = 12;
// The Client Info PDU's INFO_RAIL (MS-RDPBCGR 2.2.1.11.1.1).
constexpr uint32_t kInfoRail = 0x00008000;

// HandshakeEx flags (2.2.2.2.3), Client Information flags (2.2.2.2.2).
constexpr uint32_t kHandshakeExHidef = 0x01, kHandshakeExExtendedSpi = 0x02, kHandshakeExSnapArrange = 0x04, kHandshakeExTextScale = 0x08,
                   kHandshakeExCaretBlink = 0x10;
constexpr uint32_t kClientAllowLocalMoveSize = 0x01, kClientAutoReconnect = 0x02, kClientZOrderSync = 0x04, kClientResizeMargins = 0x10,
                   kClientHighDpiIcons = 0x20, kClientAppBarRemoting = 0x40, kClientPowerDisplayRequest = 0x80, kClientBidirectionalCloak = 0x200;
constexpr uint32_t kClientStatusOffered = kClientAllowLocalMoveSize | kClientAutoReconnect | kClientZOrderSync | kClientResizeMargins | kClientHighDpiIcons |
                                          kClientAppBarRemoting | kClientPowerDisplayRequest | kClientBidirectionalCloak;
// Client Execute flags (2.2.2.3.1).
constexpr uint16_t kExecExpandWorkingDir = 0x0001, kExecTranslateFiles = 0x0002, kExecFile = 0x0004, kExecExpandArguments = 0x0008, kExecAppUserModelId = 0x0010;
constexpr uint64_t kMaxExeBytes = 520, kMaxWorkingDirBytes = 520, kMaxArgumentsBytes = 16000;   // (UTF-16 bytes, no terminating null)
// Execute Result codes (2.2.2.3.2).
enum ExecResult : uint16_t {
  kExecOk = 0x0000, kExecHookNotLoaded = 0x0001, kExecDecodeFailed = 0x0002, kExecNotInAllowList = 0x0003, kExecFileNotFound = 0x0005, kExecFail = 0x0006,
  kExecSessionLocked = 0x0007,
};
// A sentence for an Execute Result ("The remote computer does not allow this program to be started remotely.").
const char* exec_result_text(uint16_t result);
// System parameters (2.2.2.4.1 and 2.2.2.5.1).
enum SystemParam : uint32_t {
  kSpiSetDragFullWindows = 0x0025, kSpiSetKeyboardCues = 0x100B, kSpiSetKeyboardPref = 0x0045, kSpiSetMouseButtonSwap = 0x0021, kSpiSetWorkArea = 0x002F,
  kSpiDisplayChange = 0xF001, kSpiTaskbarPos = 0xF000, kSpiSetHighContrast = 0x0043, kSpiSetCaretWidth = 0x2007, kSpiSetStickyKeys = 0x003B,
  kSpiSetToggleKeys = 0x0035, kSpiSetFilterKeys = 0x0033, kSpiDisplayAnimations = 0xF002, kSpiDisplayAdvancedEffects = 0xF003,
  kSpiDisplayAutoHideScrollbars = 0xF004, kSpiDisplayMessageDuration = 0xF005, kSpiSetScreenSaveActive = 0x0011, kSpiSetScreenSaveSecure = 0x0077,
};
constexpr uint32_t kHighContrastOn = 0x00000001, kHighContrastAvailable = 0x00000002;
// System Command commands (2.2.2.6.1).
enum SysCommand : uint16_t {
  kScSize = 0xF000, kScMove = 0xF010, kScMinimize = 0xF020, kScMaximize = 0xF030, kScClose = 0xF060, kScKeyMenu = 0xF100, kScRestore = 0xF120, kScDefault = 0xF160,
};
// Notify Event messages (2.2.2.7.1).
constexpr uint32_t kWmLButtonDown = 0x0201, kWmLButtonUp = 0x0202, kWmRButtonDown = 0x0204, kWmRButtonUp = 0x0205, kWmContextMenu = 0x007B,
                   kWmLButtonDblClk = 0x0203, kNinSelect = 0x0400, kNinKeySelect = 0x0401, kNinBalloonShow = 0x0402, kNinBalloonHide = 0x0403,
                   kNinBalloonTimeout = 0x0404, kNinBalloonUserClick = 0x0405;
// Local Move/Size types (2.2.2.7.3): 1 .. 8 the edges (left, right, top, top left, top right, bottom, bottom left, bottom right), 9 a move with the
// mouse, 10 and 11 a move and a size with the keyboard.
constexpr uint16_t kMoveSizeMove = 9, kMoveSizeKeyMove = 0x0A, kMoveSizeKeySize = 0x0B;
// Window styles and show states the desktop looks at.
constexpr uint32_t kWsPopup = 0x80000000u, kWsChild = 0x40000000u, kWsVisible = 0x10000000u, kWsCaption = 0x00C00000u, kWsSysMenu = 0x00080000u,
                   kWsThickFrame = 0x00040000u, kWsMinimizeBox = 0x00020000u, kWsMaximizeBox = 0x00010000u;
constexpr uint32_t kWsExTopmost = 0x00000008u, kWsExToolWindow = 0x00000080u, kWsExAppWindow = 0x00040000u, kWsExLayered = 0x00080000u,
                   kWsExNoActivate = 0x08000000u;
constexpr uint8_t kShowHide = 0, kShowMinimized = 2, kShowMaximized = 3, kShowNormal = 5;
// The balloon's icon (NIIF_*).
constexpr uint32_t kBalloonNone = 0, kBalloonInfo = 1, kBalloonWarning = 2, kBalloonError = 3, kBalloonNoSound = 0x10, kBalloonLargeIcon = 0x20;

// --- The windowing orders (2.2.1.3) ----------------------------------------------------------------------------------------------------------
// TS_ALTSEC_WINDOW: the alternate secondary order type (controlFlags 0x2E).
constexpr uint8_t kAltSecWindow = 0x0B;
// FieldsPresentFlags.
constexpr uint32_t kTypeWindow = 0x01000000, kTypeNotify = 0x02000000, kTypeDesktop = 0x04000000;
constexpr uint32_t kStateNew = 0x10000000, kStateDeleted = 0x20000000, kOrderIcon = 0x40000000, kOrderCachedIcon = 0x80000000u;
constexpr uint32_t kFieldOwner = 0x00000002, kFieldStyle = 0x00000008, kFieldShow = 0x00000010, kFieldTitle = 0x00000004, kFieldClientOffset = 0x00004000,
                   kFieldClientSize = 0x00010000, kFieldResizeMarginX = 0x00000080, kFieldResizeMarginY = 0x08000000, kFieldRpContent = 0x00020000,
                   kFieldRootParent = 0x00040000, kFieldWindowOffset = 0x00000800, kFieldClientDelta = 0x00008000, kFieldWindowSize = 0x00000400,
                   kFieldWindowRects = 0x00000100, kFieldVisibleOffset = 0x00001000, kFieldVisibility = 0x00000200, kFieldOverlayDescription = 0x00400000,
                   kFieldTaskbarButton = 0x00800000, kFieldEnforceServerZOrder = 0x00080000, kFieldAppBarState = 0x00000040, kFieldAppBarEdge = 0x00000001,
                   kFieldIconBig = 0x00002000, kFieldIconOverlay = 0x00100000, kFieldIconOverlayNull = 0x00200000;
constexpr uint32_t kFieldNotifyTip = 0x00000001, kFieldNotifyInfoTip = 0x00000002, kFieldNotifyState = 0x00000004, kFieldNotifyVersion = 0x00000008;
constexpr uint32_t kFieldDesktopNone = 0x00000001, kFieldDesktopHooked = 0x00000002, kFieldDesktopArcCompleted = 0x00000004,
                   kFieldDesktopArcBegan = 0x00000008, kFieldDesktopZOrder = 0x00000010, kFieldDesktopActiveWindow = 0x00000020;
constexpr uint64_t kMaxTitleBytes = 520, kMaxTipBytes = 256, kMaxInfoTextBytes = 512, kMaxInfoTitleBytes = 128;
constexpr uint32_t kMaxIconSide = 256;

// A rectangle (right and bottom exclusive).
struct Rect {
  int32_t left = 0, top = 0, right = 0, bottom = 0;
  bool empty() const { return right <= left || bottom <= top; }
};

// TS_ICON_INFO (2.2.1.2.3): views into the order.
struct IconInfo {
  uint16_t cache_entry = 0xFFFF;
  uint8_t cache_id = 0xFF;
  uint8_t bpp = 0;
  uint16_t width = 0, height = 0;
  ConstByteView mask, color_table, color;
};
// TS_CACHED_ICON_INFO (2.2.1.2.4).
struct CachedIcon {
  uint16_t cache_entry = 0;
  uint8_t cache_id = 0;
};

// One windowing order, parsed (views into the order's bytes).
struct WindowOrder {
  enum class Kind : uint8_t { Window, WindowIcon, WindowCachedIcon, WindowDeleted, Notify, NotifyDeleted, Desktop, NonMonitoredDesktop };
  Kind kind = Kind::Window;
  uint32_t fields = 0;
  uint32_t window_id = 0;
  // Window
  uint32_t owner = 0, style = 0, ex_style = 0;
  uint8_t show_state = 0;
  ConstByteView title;                       // UTF-16LE
  int32_t client_x = 0, client_y = 0;
  uint32_t client_width = 0, client_height = 0;
  uint32_t margin_left = 0, margin_right = 0, margin_top = 0, margin_bottom = 0;
  uint8_t rp_content = 0;
  uint32_t root_parent = 0;
  int32_t window_x = 0, window_y = 0;
  int32_t client_delta_x = 0, client_delta_y = 0;
  uint32_t width = 0, height = 0;
  uint16_t window_rect_count = 0;
  ConstByteView window_rects;                // TS_RECTANGLE_16 each (relative to the window's offset)
  int32_t visible_x = 0, visible_y = 0;
  uint16_t visible_rect_count = 0;
  ConstByteView visible_rects;               // TS_RECTANGLE_16 each (relative to the visible offset)
  ConstByteView overlay_description;         // UTF-16LE
  uint8_t taskbar_button = 0, enforce_server_zorder = 0, appbar_state = 0, appbar_edge = 0;
  // Window Icon, Cached Icon, Notification Icon
  IconInfo icon;
  CachedIcon cached;
  bool has_icon = false, has_cached_icon = false;
  // Notification icon
  uint32_t notify_id = 0, version = 0, state = 0;
  ConstByteView tip;                         // UTF-16LE
  uint32_t info_timeout = 0, info_flags = 0;
  ConstByteView info_text, info_title;       // UTF-16LE
  // Desktop
  uint32_t active_window = 0;
  uint8_t zorder_count = 0;
  ConstByteView zorder;                      // uint32 each, top first
};

enum class ParseStatus : uint8_t { Ok, Corrupt };
// One windowing order: `body` is what follows its OrderSize (FieldsPresentFlags and the rest), exactly OrderSize - 3 bytes.
[[nodiscard]] ParseStatus parse_window_order(ConstByteView body, WindowOrder* out);
// The index'th TS_RECTANGLE_16 of a list (in range: the parser checked the list's size), moved by (dx, dy).
Rect rect_at(ConstByteView rects, uint32_t index, int32_t dx, int32_t dy);
// The icon as 0xAARRGGBB pixels (straight alpha, top row first): its colour bits through the colour table at 1, 4 and 8 bits per pixel, 5-5-5 at 16,
// BGR at 24, BGRA at 32 (with the AND mask for the transparency where the alpha is all zero, and at the other depths). False if the sizes do not
// add up or memory ran out.
[[nodiscard]] bool decode_icon(const IconInfo& icon, List<uint32_t>* argb);

// --- PDU builders (the client's PDUs, header included). Each replaces what `out` held; false if memory ran out or a field is too long.
[[nodiscard]] bool build_pdu(ByteBuffer* out, uint16_t type, ConstByteView body);
[[nodiscard]] bool build_handshake(ByteBuffer* out, uint32_t build_number);
[[nodiscard]] bool build_client_status(ByteBuffer* out, uint32_t flags);
// Client Execute: `exe` (a program or, with kExecFile, a file), `working_dir`, `arguments` (UTF-8). False if one is longer than its limit as UTF-16
// or is not UTF-8.
[[nodiscard]] bool build_exec(ByteBuffer* out, uint16_t flags, StringView exe, StringView working_dir, StringView arguments);
[[nodiscard]] bool build_sysparam_u8(ByteBuffer* out, uint32_t param, uint8_t value);
[[nodiscard]] bool build_sysparam_rect(ByteBuffer* out, uint32_t param, const Rect& rect);
[[nodiscard]] bool build_high_contrast(ByteBuffer* out, uint32_t flags, StringView color_scheme);
[[nodiscard]] bool build_activate(ByteBuffer* out, uint32_t window, bool enabled);
[[nodiscard]] bool build_syscommand(ByteBuffer* out, uint32_t window, uint16_t command);
[[nodiscard]] bool build_sysmenu(ByteBuffer* out, uint32_t window, int16_t x, int16_t y);
[[nodiscard]] bool build_notify_event(ByteBuffer* out, uint32_t window, uint32_t icon, uint32_t message);
[[nodiscard]] bool build_window_move(ByteBuffer* out, uint16_t type, uint32_t window, const Rect& rect);   // (kWindowMove or kSnapArrange)
[[nodiscard]] bool build_get_appid(ByteBuffer* out, uint32_t window);
[[nodiscard]] bool build_u32_order(ByteBuffer* out, uint16_t type, uint32_t value);   // Language Bar, Text Scale, Caret Blink
[[nodiscard]] bool build_language_ime(ByteBuffer* out, uint32_t profile_type, uint32_t language_id, uint32_t keyboard_layout);
[[nodiscard]] bool build_compartment(ByteBuffer* out, uint32_t ime_state, uint32_t conversion, uint32_t sentence, uint32_t kana);
[[nodiscard]] bool build_cloak(ByteBuffer* out, uint32_t window, bool cloak);

}  // namespace rail

// One remote window as the interface reads it (a copy).
struct RemoteWindowInfo {
  uint32_t id = 0, owner = 0, style = 0, ex_style = 0, root_parent = 0;
  uint8_t show_state = rail::kShowNormal, rp_content = 0, taskbar_button = 0, appbar_state = 0, appbar_edge = 0;
  bool enforce_server_zorder = false, cloaked = false, active = false;
  int32_t x = 0, y = 0;                           // the window (the remote desktop's coordinates)
  uint32_t width = 0, height = 0;
  int32_t client_x = 0, client_y = 0;             // the client area
  uint32_t client_width = 0, client_height = 0;
  int32_t client_delta_x = 0, client_delta_y = 0;
  uint32_t margin_left = 0, margin_right = 0, margin_top = 0, margin_bottom = 0;
  uint64_t icon_serial = 0;                       // changes with the icon (0: none)
  bool graphics = false;                          // its picture is a graphics pipeline surface (else the framebuffer's part under it)
  bool has_min_max = false;                       // the server's Min Max Info (max_* the maximized size and place, *_track_* the limits of a size)
  int32_t max_width = 0, max_height = 0, max_x = 0, max_y = 0, min_track_width = 0, min_track_height = 0, max_track_width = 0, max_track_height = 0;
};

// A notification icon (a tray icon of the remote program's).
struct RemoteNotifyIcon {
  uint32_t window = 0, id = 0, version = 0, state = 0;
  uint64_t serial = 0;        // changes with anything about it
};

// What the server said about the program the Client Execute started.
struct RemoteExecResult {
  uint16_t flags = 0, result = 0;
  uint32_t raw = 0;
};

class RemoteApps {
 public:
  explicit RemoteApps(allocators::IAllocator& allocator);
  ~RemoteApps();
  RemoteApps(const RemoteApps&) = delete;
  RemoteApps& operator=(const RemoteApps&) = delete;

  // --- The session (attached when it is made, detached before it goes). `changed` is called (on the session's thread) when something changed.
  void attach(RemoteSession* session, RemoteFramebuffer* framebuffer, void (*changed)(void*), void* context);
  void detach();
  bool attached() const;
  // Everything the server told of the windows is forgotten (a new connection, a Deactivate All); the queued PDUs too.
  void reset();

  // --- What the session's thread reports (the channel, the orders, the graphics pipeline).
  [[nodiscard]] rail::ParseStatus window_order(ConstByteView body);   // a windowing order (see rail::parse_window_order); Corrupt also when memory ran out
  void handshake(uint32_t build_number, uint32_t flags, bool ex);
  void exec_result(const RemoteExecResult& result, ConstByteView exe_utf16);
  void server_sysparam(uint32_t param, uint8_t value);
  void min_max_info(uint32_t window, const int16_t values[8]);
  void local_move_size(uint32_t window, bool start, uint16_t type, int16_t x, int16_t y);
  void app_id(uint32_t window, ConstByteView id_utf16, uint32_t process_id, ConstByteView image_utf16);
  void language_bar(uint32_t status);
  void language_ime(uint32_t profile_type, uint32_t language_id, uint32_t keyboard_layout);
  void compartment(uint32_t ime_state, uint32_t conversion, uint32_t sentence, uint32_t kana);
  void zorder_marker(uint32_t window);
  void cloak(uint32_t window, bool cloaked);
  void power_display(bool active);
  void text_scale(uint32_t scale);
  void caret_blink(uint32_t rate);
  // The graphics pipeline: a mapped surface's picture changed (`pixels` rows of `pitch` pixels, of which the top left width x height is the window's,
  // shown scaled to target_width x target_height; `dirty` in surface pixels). False if memory ran out or the sizes do not fit.
  [[nodiscard]] bool graphics_window_update(uint64_t window, ArrayView<const uint32_t> pixels, uint32_t pitch, uint32_t width, uint32_t height,
                                            uint32_t target_width, uint32_t target_height, const rail::Rect& dirty);
  void graphics_window_unmapped(uint64_t window);
  // The next PDU queued for the server (taken by the channel): false if none.
  bool take_outgoing(ByteBuffer* out);

  // --- What the interface reads (any thread).
  uint64_t serial() const;                                  // goes up with every change
  bool handshake_done() const;
  uint32_t server_build() const;
  uint32_t handshake_flags() const;
  bool exec_answered(RemoteExecResult* result, String* exe) const;
  // The windows, bottom of the stack first (the server's z-order), cloaked and hidden ones left out.
  void windows(List<uint32_t>* out) const;
  bool window(uint32_t id, RemoteWindowInfo* out, String* title) const;
  uint32_t active_window() const;
  // The window's picture on the screen: the rectangles of it that show (the remote desktop's coordinates); with none known, its whole rectangle.
  bool visible_parts(uint32_t id, List<rail::Rect>* out) const;
  bool icon(uint32_t id, bool big, List<uint32_t>* argb, uint32_t* width, uint32_t* height) const;
  bool app_id(uint32_t id, String* out, uint32_t* process_id, String* image) const;
  bool overlay_description(uint32_t id, String* out) const;
  // Which windows changed (their state or place) and which parts of which pictures (window coordinates) since the last call; forgets them.
  struct Repaint {
    uint32_t window = 0;
    rail::Rect dirty;
  };
  void take_changes(List<uint32_t>* changed, List<Repaint>* repainted);
  // Marks the parts of the windows under `damage` (the framebuffer's, remote desktop coordinates) for repainting.
  void framebuffer_damage(const rail::Rect& damage);
  // A local move or size the server asked this end to run (Local Move/Size Start): the window and the edge (1 .. 8, 9 a move), once; 0: none.
  uint32_t take_move_size(uint32_t* edge);
  uint32_t moving() const { return __atomic_load_n(&moving_, __ATOMIC_ACQUIRE); }
  // A picture of the window drawn by the graphics pipeline: `use(pixels, width, height, target_width, target_height)` is called with it under the
  // model's lock (the pixels are the model's: writable only so that they can be drawn from as a graphics::Surface, which nothing writes). False if
  // the window has none.
  template <typename F>
  bool with_graphics(uint32_t id, F&& use);
  // The framebuffer of the attached session, used under the attachment's lock. False if no session is attached.
  template <typename F>
  bool with_framebuffer(F&& use);
  // The attached session, used under the attachment's lock (its pointer picture). False if none is attached.
  template <typename F>
  bool with_session(F&& use);

  void notify_icons(List<RemoteNotifyIcon>* out) const;
  bool notify_icon(uint32_t window, uint32_t id, String* tip, List<uint32_t>* argb, uint32_t* width, uint32_t* height) const;
  // A balloon a notification icon put up since the last call: its icon, title, text, timeout (ms) and flags (NIIF_*); once.
  bool take_balloon(uint32_t* window, uint32_t* id, String* title, String* text, uint32_t* timeout, uint32_t* flags);
  uint32_t language_bar_status() const;
  bool screen_saver(bool* secure) const;
  bool display_required() const;   // the remote program asked that the display stay on (Power Display Request)
  uint32_t server_text_scale() const;
  uint32_t server_caret_blink() const;
  void server_language(uint32_t* profile_type, uint32_t* language_id, uint32_t* keyboard_layout) const;
  void server_compartment(uint32_t out[4]) const;
  uint32_t zorder_marker() const;
  bool monitored(bool* hooked, bool* arc) const;

  // --- Input to the session (from any thread; nothing when no session is attached). Coordinates are the remote desktop's.
  void key(uint8_t usage, bool pressed, uint8_t modifiers);
  void pointer(int32_t x, int32_t y, uint8_t buttons);
  void wheel(int32_t x, int32_t y, uint8_t buttons, int32_t vertical, int32_t horizontal);
  bool request_size(uint32_t width, uint32_t height);

  // --- What the interface asks of the server (queued; false if memory ran out, the handshake has not happened, or the window is not known).
  bool activate(uint32_t window, bool active);
  bool system_command(uint32_t window, uint16_t command);
  bool system_menu(uint32_t window, int32_t x, int32_t y);
  bool notify_event(uint32_t window, uint32_t icon, uint32_t message);
  bool move_window(uint32_t window, const rail::Rect& rect);   // (also ends a local move or size)
  bool snap_window(uint32_t window, const rail::Rect& rect);   // (when the server's HandshakeEx allows snap arrange)
  bool request_app_id(uint32_t window);
  bool set_cloak(uint32_t window, bool cloak);
  bool send_language_bar(uint32_t status);
  bool send_compartment(uint32_t ime_state, uint32_t conversion, uint32_t sentence, uint32_t kana);
  bool send_text_scale(uint32_t scale);   // (when the server's HandshakeEx allows it)
  bool send_caret_blink(uint32_t rate);   // (likewise)
  // The desktop's display, work area and taskbar changed: Client System Parameters for each (also kept for the next handshake).
  bool display_changed(const rail::Rect& display, const rail::Rect& work, const rail::Rect& taskbar);
  // The parameters sent at the handshake.
  struct Parameters {
    bool high_contrast = false;
    bool keyboard_cues = true, keyboard_pref = false, mouse_swap = false, drag_full_windows = true;
    rail::Rect display{0, 0, 1024, 768}, work{0, 0, 1024, 768}, taskbar{0, 768, 1024, 768};
    uint32_t keyboard_layout = 0x409;
  };
  void set_parameters(const Parameters& p);
  Parameters parameters() const;
  // The program the Client Execute starts (UTF-8; `file`: `exe` is a document opened with its program). False if memory ran out.
  [[nodiscard]] bool set_program(StringView exe, StringView working_dir, StringView arguments, bool file);
  // What the handshake answers: the Handshake, the Client Information, the system parameters, the language and the Client Execute, queued in
  // front of anything else. False if memory ran out (or the program's texts are too long: Client Execute).
  [[nodiscard]] bool queue_start();

  // For the tests.
  uint32_t window_count() const;
  uint64_t outgoing_count() const;

 private:
  struct Window;
  struct Notify;
  struct Icon;
  Window* find(uint32_t id) const;
  Notify* find_notify(uint32_t window, uint32_t id) const;
  bool queue_locked(const ByteBuffer& pdu, bool front = false);
  void changed_locked(uint32_t window);
  void repaint_locked(uint32_t window, const rail::Rect& dirty);
  bool apply(const rail::WindowOrder& order);
  bool apply_window(const rail::WindowOrder& o);
  bool apply_notify(const rail::WindowOrder& o);
  bool icon_from(const rail::WindowOrder& o, List<uint32_t>* argb, uint32_t* width, uint32_t* height);
  void wake();

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;          // the model
  mutable kernel::Mutex attach_mutex_;   // session_ and framebuffer_
  RemoteSession* session_ = nullptr;
  RemoteFramebuffer* framebuffer_ = nullptr;
  void (*changed_)(void*) = nullptr;
  void* changed_context_ = nullptr;
  // (mutex_)
  List<UniquePointer<Window>> windows_;
  List<UniquePointer<Notify>> notify_;
  List<UniquePointer<Icon>> icon_cache_;   // kIconCaches x kIconCacheEntries
  List<uint32_t> zorder_;                  // the server's, top first
  List<uint32_t> changed_list_;
  List<Repaint> repaints_;
  List<UniquePointer<ByteBuffer>> outgoing_;
  Parameters parameters_;
  String exe_, working_dir_, arguments_;
  bool file_ = false;
  uint64_t serial_ = 0, icon_serial_ = 0;
  uint32_t active_ = 0, marker_ = 0;
  bool monitored_ = false, hooked_ = false, arc_ = false;
  bool handshake_ = false;
  uint32_t build_ = 0, handshake_flags_ = 0;
  bool exec_answered_ = false;
  RemoteExecResult exec_;
  String exec_exe_;
  uint32_t move_window_ = 0, move_edge_ = 0, moving_ = 0;   // (moving_: atomic)
  bool screen_saver_ = false, screen_saver_secure_ = false, display_required_ = false;
  uint32_t langbar_ = 0, ime_profile_ = 0, ime_language_ = 0, ime_layout_ = 0, ime_state_[4] = {}, text_scale_ = 0, caret_blink_ = 0;
  bool balloon_ = false;
  uint32_t balloon_window_ = 0, balloon_id_ = 0, balloon_timeout_ = 0, balloon_flags_ = 0;
  String balloon_title_, balloon_text_;
};

// The static channel "rail" of one connection.
class RailChannel final : public IStaticChannel {
 public:
  static constexpr const char* kName = "rail";
  static constexpr uint32_t kBuildNumber = 7601;
  static constexpr uint32_t kPollMs = 20;   // how soon the session sends what the interface queued   // (the build this end says it is in its Handshake, as Windows 7 SP1's client does)
  RailChannel(IChannelHost& host, RemoteApps& apps) : host_(host), apps_(apps) {}

  const char* channel_name() const override { return kName; }
  uint32_t channel_options() const override { return kChannelOptionInitialized | kChannelOptionEncryptRdp | kChannelOptionCompressRdp; }
  void channel_joined(uint16_t id) override { id_ = id; }
  bool channel_message(ConstByteView message) override;
  // Sends what the interface queued (after the handshake). False ends the session.
  bool poll();
  bool joined() const { return id_ != 0; }
  bool started() const { return started_; }

 private:
  bool fail(const char* why);
  bool handle(uint16_t type, ByteReader& r);

  IChannelHost& host_;
  RemoteApps& apps_;
  uint16_t id_ = 0;
  bool started_ = false;
};

// --- the templates

struct RemoteApps::Window {
  explicit Window(allocators::IAllocator& allocator)
      : title(allocator), overlay(allocator), app_id(allocator), image(allocator), window_rects(allocator), visible_rects(allocator), icon(allocator),
        big_icon(allocator), pixels(allocator) {}
  RemoteWindowInfo info;
  String title, overlay, app_id, image;
  uint32_t process_id = 0;
  List<rail::Rect> window_rects, visible_rects;   // (relative to the window's offset and to the visible offset)
  int32_t visible_x = 0, visible_y = 0;
  bool has_window_rects = false, has_visibility = false;
  List<uint32_t> icon, big_icon;
  uint32_t icon_w = 0, icon_h = 0, big_w = 0, big_h = 0;
  // the graphics pipeline's picture
  List<uint32_t> pixels;
  uint32_t pixels_w = 0, pixels_h = 0, target_w = 0, target_h = 0;
};

template <typename F>
bool RemoteApps::with_graphics(uint32_t id, F&& use) {
  kernel::ScopedMutex lock(mutex_);
  Window* w = find(id);
  if (!w || !w->info.graphics || w->pixels_w == 0) return false;
  use(w->pixels.view(), w->pixels_w, w->pixels_h, w->target_w, w->target_h);
  return true;
}

template <typename F>
bool RemoteApps::with_framebuffer(F&& use) {
  kernel::ScopedMutex lock(attach_mutex_);
  if (!framebuffer_) return false;
  use(*framebuffer_);
  return true;
}

template <typename F>
bool RemoteApps::with_session(F&& use) {
  kernel::ScopedMutex lock(attach_mutex_);
  if (!session_) return false;
  use(*session_);
  return true;
}

}  // namespace network::remote::rdp
