# Display scale (HiDPI) and rotation

Display Settings gives each monitor a scale from 100 % to 400 %, in steps of 25 % (`hardware::SystemMonitors::set_scale`). The desktop's layout is in **units**: a monitor's
rectangle is its pixels divided by its scale (`MonitorLayout`), and the desktop, its windows, input and every program's coordinates are in units.

## How a scaled monitor is drawn

- **Device scale.** `SystemMonitors::render_percent()` is the largest scale of the enabled monitors, as a percentage (125, 150, 200, ... up to 400; 100
  when none is scaled). The desktop draws at it.
  - **One mapping.** Units become device pixels through `src/Graphics/DeviceScale.hpp`: up is ceil(v x p / 100), down is floor(v x 100 / p). Every
    part uses it (the renderer, the monitor compositor, the window systems, DPI virtualization), so they agree to the pixel. A value that goes one way
    and back is the value it was, and edges keep their order.
  - **The renderer.** The display device's renderer is that size (`MonitorDisplay::update(..., render_percent)`). The desktop holds a
    `graphics::ScaledRenderer2D` over it (`src/Graphics/Graphics2D/ScaledRenderer2D.hpp`, set up by `DisplayPipeline` in `main.cpp`), whose extent is
    the layout's. When the device is not a whole number of units (400 rows at 150 % are 266 units, which map back to 399), the layout's far edge
    is stretched to the device's (`ScaledRenderer2D::edge`): the last unit takes the spare pixels, so what reaches the edge covers the screen.
    The window systems that work in device pixels are told the device's size (`IWindowsSession::Monitor::device_width` / `device_height`) and do
    the same: win32k's screen and the X root are the device's size, a monitor or work area that reaches the area's far edge reaches the device's,
    and a maximized window fills it. Going back, the spare pixels count as the last unit, so the desktop still sees that window as the whole area.
  - **The desktop's own drawing** goes through it. Rectangles, lines, shapes and the 8x16 font's pixels are mapped by their edges, so what touches still
    touches. At a whole scale a unit is exactly k x k pixels; at 150 % units alternate between one and two pixels. Images and masks are sampled nearest
    at a whole scale and filtered at a fractional one. What is drawn at the device's resolution is sharp.
  - **GPU images.** A picture that lives on the graphics device (`draw_device_image`, e.g. a Wayland dmabuf or a shared 3D frame made at 1x) is
    enlarged on the device by its edges (`draw_device_image_scaled`: nearest at a whole scale, filtered at a fractional one), not read back
    through the CPU.
  - **Text.** The kernel gives the scaling renderer a text face (`graphics::CellTextFace`, `ScaledRenderer2D::set_text_face`). Each character of the
    desktop's text is then drawn with the bundled "TCOS Mono" (Liberation Mono; "TCOS Fallback" for what it lacks) at the device's resolution,
    anti-aliased and sized to fill its 8 x 16-unit cell on the device, so the layout is the same. Box drawing and block characters (U+2500..U+259F) stay
    the 8x16 font's pixels, which join from cell to cell. Without a face (the renderer's default) text is the 8x16 font enlarged.
- **Monitors at one scale.** `MonitorDisplay` maps the device-scale picture onto each monitor (by the same mapping): a 1:1 copy each.
- **Monitors at different scales** are each drawn at their own (`hardware::MonitorRenderers`, chosen by `DisplayPipeline` in `main.cpp` when the
  enabled monitors' scales differ):
  - Every monitor has a view: a renderer of its own pixels under a `ScaledRenderer2D` at the monitor's scale whose origin (`set_origin`) is the
    monitor's place in the layout. With an accelerated 3D device the renderer is a `DeviceRenderer2D` (its frames sampleable), and presenting
    lays each monitor's frame at its place in a display-sized `DeviceRenderer2D` (`draw_device_image`: the pixels stay on the GPU), which is
    presented once. Without one, it is a software renderer presented into its place on the display device.
  - The desktop draws once, in the layout's units, through `graphics::MultiScaleRenderer2D`, which hands every call to each view; each view clips to
    its own pixels. So a 100 % monitor beside a 200 % one gets the desktop drawn at 100 %, and the 200 % one at 200 %, text included (each view has
    the text face), instead of one picture resampled.
  - Results are true only when every view did the thing (a group a view could not begin is closed again on the others). Retained layers and
    `copy_rect` are declined there, so callers draw instead.
  - Sessions are told each monitor's own scale (`IWindowsSession::Monitor::monitor_scale`, from the view that shows the monitor:
    `gui::Window::scale_at`; told again when a monitor's scale or place changes). The Wayland compositor asks each surface to draw at the scale of
    the monitor its window is on (the centre of its toplevel's window geometry; popups and subsurfaces follow their window): the fractional
    `preferred_scale` and `wl_surface.preferred_buffer_scale` are sent when that changes (shown, moved by the desktop to another monitor, the
    monitors changed), so a GTK 4 or Qt 6 window draws at 100 % on a 100 % monitor and at 200 % on a 200 % one.
  - Wayland has a `wl_output` per monitor: the primary's is the fixed global, the others' are globals 1001 .. 1007, added to and removed from the
    registries (`global`, `global_remove`) as monitors come and go. Each says its monitor's place, pixels, whole scale and name (`OUT-1`, ...), and
    a shown window enters the output of the monitor it is on (`wl_surface.enter`) and leaves it when it goes to another.
  - `IRenderer2D::device_views()` / `device_view()` list the views (a `DeviceView`: its units renderer, its device, scale and origin). Program windows
    are drawn on each: 1:1 on the device whose scale is the program's (`draw_window_scaled`), and through that view's units on the others (a picture
    made at 200 % is filtered down for a 100 % monitor).
- **Programs.** Sessions are told the device scale (`IWindowsSession::Monitor::scale_percent`). A window is drawn with `draw_window_scaled` on the device
  renderer (`IRenderer2D::device()`, `scale_percent()`) when its session can: the Wayland compositor draws a buffer made at that scale 1:1 and announces the scale
  (`wl_output.scale`, `preferred_buffer_scale`, fractional `preferred_scale`; see [Wayland.md](Wayland.md)). Windows programs are DPI-virtualized as
  on Windows (below): an aware program's window is drawn 1:1, an unaware one's enlarged. X programs work in device pixels (below) and their windows
  are drawn 1:1 on the device.

## X programs

The kernel X server (`src/X11`) works in device pixels at a scale: the root window, the screen's millimetres (at 96 x the scale dots per inch),
windows, pictures, the pointer and touches. It converts at its side of `IWindowsSession`, as `DesktopBridge` does for Windows: what the desktop gives
(the display and monitors, frame moves, the mouse, touches, drag positions) is multiplied by the scale, and what it reports (window and inside
rectangles, repaints, the pointer, drop positions, strut sizes, the window menu's place) divided. The desktop's frame is the scale's device pixels
around a window (`_NET_FRAME_EXTENTS` says so). Pictures go on the device 1:1 (`draw_window_scaled`), or shrunk on a renderer that cannot draw there.

Clients are told the density through the root's `RESOURCE_MANAGER`: `Xft.dpi` (96 x the scale / 100) and `Xcursor.size` (24 x the scale / 100). A
client's own lines there stay. When the scale changes, each top-level keeps its place in units (its device rectangle times the change; a maximized or
full-screen one fills its area again), clients hear `ConfigureNotify`, and `Xft.dpi` is updated.

## Windows programs on monitors at different scales

As on Windows, win32k's screen is then each monitor's own pixels (`DesktopBridge`'s monitor table): a monitor's top left is its place in units at
the device scale, its size its units at its own scale. So a 200 % monitor A (units 0..800) and a 100 % monitor B beside it (units 800..1600) are
pixels 0..1600 and 1600..2400. The bridge maps rectangles through the monitor at their centre and points through the monitor they are on (one
scale for all monitors: exactly the mapping below). The system DPI is the primary monitor's; `GetDpiForMonitor` gives each monitor's.

- A top-level follows the scale of the monitor its centre is on (`Window::monitor_scale`, `refresh_monitor_scale`, after every change the desktop
  takes): its frame is the desktop's at that scale, and its DPI kind decides its coordinates there - an unaware window is scaled by the monitor, a
  system-aware one by the monitor against its system DPI, a per-monitor aware one works in the monitor's pixels.
- Moved by the desktop (a frame dragged to the other monitor), the window's units are kept, so its pixels are already the new monitor's: a
  per-monitor aware window hears `WM_DPICHANGED` with the new DPI and the rectangle it has. Moved by the program (`SetWindowPos` in its pixels),
  a per-monitor aware one is asked to take the new DPI at the new density (`WM_DPICHANGED` with its size times new / old, which DefWindowProc
  applies) and any other is resized so that its size in its own coordinates stays, as Windows does.
- An unaware or system-aware thread's coordinates follow the monitor of the window a call is about (`caller_scale_for`: its rectangle, placement,
  client area, update region, `SetWindowPos`, DefWindowProc's), so a program with windows on two monitors sees each at its own scale; calls about
  no window use the monitor of its first top-level (`caller_scale`). A new top-level takes the scale of the monitor it lands on, sized there so it
  keeps the size the program asked for.
- The desktop draws a window's surface 1:1 on the monitor whose scale is its pixels per unit there (`draw_window_scaled`), resampled on the others.
- When the monitors change, every top-level goes back to where it was in units.

## Windows programs: DPI virtualization

win32k works in device pixels (`src/Process/Win32k/Win32kUserDpi.cpp`). `DesktopBridge` multiplies what the desktop gives it by the device scale:
the screen, the monitors and work areas, the desktop's frame, window moves, the mouse, touches and drops. It divides what it reports: window and
surface rectangles, and the cursor. It also sets the system DPI to 96 x the scale.

- A window remembers the DPI awareness of the thread that made it (`Window::dpi_virtual`). That is the thread's or process's context, set with
  `SetProcessDpiAwarenessContext` / `SetThreadDpiAwarenessContext`.
- **Aware** programs (system or per-monitor) see device pixels everywhere and 96 x scale DPI (`GetDpiForWindow`, `GetDeviceCaps(LOGPIXELS)`, the
  system metrics). Their window surfaces are in device pixels, and the desktop draws them 1:1 (`draw_window_scaled`): sharp.
- **Unaware** programs (the default) see 96-dpi units: every coordinate crossing between them and win32k is divided by the scale (floor) or
  multiplied. What such a program sets, it reads back unchanged. This covers:
  - **Calls:**
    - Windows: `CreateWindowEx`, `SetWindowPos` / `MoveWindow` / `DeferWindowPos`, `Get/SetWindowPlacement`, `GetWindowRect` / `GetClientRect` /
      `GetWindowInfo`.
    - Points: `ClientToScreen` / `ScreenToClient` / `MapWindowPoints`, `WindowFromPoint` / `ChildWindowFromPoint(Ex)`.
    - The cursor: `Get/SetCursorPos`, `Get/ClipCursor`, `GetCursorInfo`, `GetMessagePos`.
    - Painting: `Invalidate/ValidateRect(Rgn)`, `RedrawWindow`, `GetUpdateRect(Rgn)`.
    - The screen: `MonitorFromRect`, `GetMonitorInfo`, the primary and virtual screen, `SPI_GET/SETWORKAREA`, the screen-size system metrics,
      `GetDeviceCaps` sizes.
    - Also `InjectTouchInput`, and DefWindowProc's `WM_NCCALCSIZE` and `WM_NCHITTEST`.
  - **What the kernel makes for its windows:**
    - Mouse and wheel lParams and `MSG.pt`, `WM_POINTER*` and touch information, `DROPFILES.pt`, `WM_MOVE` / `WM_SIZE`.
    - The `WINDOWPOS`, `NCCALCSIZE`, `MINMAXINFO` and `CREATESTRUCT` payloads. A value the program hands back unchanged keeps its exact device value,
      so rounding never moves a window.
  - **Its surface:** the window surface is in its units (the device scale smaller), and so are its DCs, update regions, `BeginPaint` and GPU
    presents. The desktop enlarges the surface, as Windows' DWM does.
- **Child windows** follow Windows' DPI hosting behaviour (`Set/GetThreadDpiHostingBehavior`, `GetWindowDpiHostingBehavior`):
  - **Default hosting:** a new child takes the awareness of the window tree it is put in, and `SetParent` of a child into a tree of another
    awareness fails with `ERROR_INVALID_OPERATION`.
  - **Mixed hosting:** a thread that asked for it keeps its own awareness for its children. A child of another awareness than its tree is a mixed
    child, scaled on its own:
    - Its tree draws on a surface of the child's own, in the child's coordinates.
    - Whenever that surface, or the top-level's under it, changes, win32k scales its pixels into the top-level's surface where the child shows
      (nearest sampling: an unaware child of an aware window is enlarged, an aware child of an unaware window shrunk).
    - Its messages and calls are in its own coordinates.
    - GPU presents to it (or to a window in its tree) go on its own surface, in its units, and are scaled like its drawing. Its window region, in its
      units, shapes the scaled pixels.
- **A scale change** keeps every top-level window where it was in units:
  - A per-monitor-aware window gets `WM_DPICHANGED`, with the new DPI in both halves of wParam and lParam pointing at the suggested rectangle (its old
    one at the new scale), as on Windows. A program that leaves it to DefWindowProc is moved there, which Windows' DefWindowProc does not do. The
    desktop's thread posts a private `WM_SYSCOMMAND` (`kScTcosDpi`), and the window's own thread sends the message.
  - Other windows are moved through the program as a desktop move would be. An unaware window's units stay the same.
  - A system-aware program keeps the system DPI it was made aware at (its awareness context carries it), as on Windows. After the scale grows, its
    windows are virtualized by the ratio of the new DPI to that one, the way unaware windows are: its coordinates, DPI, screen size and surface stay
    what they were, and the desktop draws its pixels enlarged, or shrunk when the scale fell below its DPI (its units are then finer than device
    pixels). A program that becomes system aware after the change works at the new DPI.
- **The screen DC.** For an unaware program on a scaled screen, `GetDC(NULL)` gives a shadow of the screen in the program's units, filled with what the
  screen shows when the DC is made. Whatever the program draws on it goes straight on to the screen, scaled up (each unit pixel over the device pixels it
  stands for). What changes on the screen afterwards is taken into the shadow before the DC is next drawn on or read. The shadow goes away with the DC.
- **`GetRandomRgn` (`SYSRGN`)** is in screen coordinates, in the caller's units, for a window that draws on a window surface as well as for the screen.
- Messages a program posts or sends itself keep the coordinates it put in them. The `WM_SYSCOMMAND` the desktop uses to place a window carries
  device pixels, which go back to the kernel unread.

## Rotation

A monitor can stand turned: `MonitorSlot::rotation` (`hardware::MonitorRotation`, `src/Hardware/Monitor/MonitorRotation.hpp`) says how far it is
turned clockwise from its natural position. `Rotate90` is a monitor whose top edge is now on the right, Linux's
`DRM_MODE_PANEL_ORIENTATION_RIGHT_UP` (the Steam Deck's 800x1280 panel). DRM shows that with `DRM_MODE_ROTATE_270`, because its rotations are
anticlockwise.

- **The layout.** A slot keeps its mode as the monitor scans it out (`physical_width` x `physical_height`), and its rectangle is that mode turned
  and divided by the scale. A 800x1280 panel turned 90 has a 1280x800 rectangle. `MonitorLayout::set_rotation` turns a monitor and places it next
  to the others again if it now overlaps one, as a mode change does. `SystemMonitors::set_rotation` also drops a scale that no longer leaves
  640x480 the other way up. The surface still holds every monitor's pixels as they scan out (`physical_placements`), so the display device and
  its driver know nothing of rotation.
- **Drawing.** The desktop is drawn upright and turned on its way to the monitor's pixels:
  - `MonitorDisplay` (one scale): a turned monitor always goes through it (`SystemMonitors::needs_compositing`). Its damage is gathered into
    strips of `kRotateBlock` (16) pixel rows. Each strip is filled in 16 x 16 blocks, so the gather walks at most 16 source rows while their lines
    are in L1, and each strip is blitted as one rectangle. Scaling uses the same column and row maps, so a turned and scaled monitor costs one
    pass.
  - `MonitorRenderers` (mixed scales): a turned monitor's view has its turned size, and `Placed` turns what the software renderer presents
    (blits, fills, pixels). While any monitor is turned the views are drawn on the CPU (no GPU compose).
  - `rotate_gather` checks the area, the output and every source row and column it reads once per call against the views it was given, and then
    indexes without a check per pixel.
- **Input.** A tablet, a touchscreen and a pen report positions over the pixels as they are shown (QEMU's window shows the surface; a panel's
  touchscreen is mounted with the panel), not over the desktop. The desktop's input pump asks `SystemMonitors::absolute_to_desktop`
  (`Desktop::set_absolute_map`, set in `main.cpp`): the position is scaled to the display device's surface, the monitor whose pixels hold it is
  found (`MonitorLayout::surface_to_desktop`, the nearest one in a gap), and the pixel is turned back and divided by that monitor's scale. This
  also makes an absolute device correct on several monitors whose layout is not their row of pixels. Relative mice move in desktop units and
  need nothing.
- **Built-in panels mounted turned.** `SystemMonitors::set_panel_orientation(rotation, native width, native height)`. The kernel calls it after
  reading SMBIOS when `valve::identify` knows the machine (the Deck LCD "Jupiter" and OLED "Galileo": `Rotate90`, 800x1280). The built-in
  panel is the monitor on an `Internal` connector, or the only monitor of a display device without connectors (the firmware's framebuffer). It
  is turned whenever it runs at its native portrait scan-out, and shown as it is at that size turned. The Deck's GOP framebuffer is already
  1280x800, so on the firmware framebuffer nothing changes. This is applied at start, when the quirk is set, and on every resolution change.
- **Display Settings** has an Orientation list between the refresh rate and the scale: Landscape, Portrait, Landscape (flipped) and Portrait
  (flipped). Each is named by the shape the desktop gets at the chosen resolution, so on the Deck `Rotate90` is "Landscape". Like the other
  settings it is asked about ("Keep these display settings?", Revert by default), and Restore Previous takes it back (`SystemMonitors::State`
  holds the slots' rotation).
- **Testing in QEMU.** `-DTCOS_DISPLAY_ROTATION=90` (or 0, 180, 270) turns the primary monitor at boot. The QEMU window then shows the desktop on
  its side, as an unrotated panel would scan it out.

## The layout across a restart

The monitor layout is kept in the system settings (`"display"/"layout"`, in `/AppStore/System/system.db`) and put back at the next start
(`src/Hardware/Monitor/MonitorLayoutStore.hpp`). It holds every monitor's resolution, refresh rate, scale, rotation and place, and which
monitor is the primary.

- **Who a monitor is.** A monitor is recognized by its EDID: the maker, the product code, the serial number and a CRC of the serial-number text.
  A monitor without an EDID is recognized by its connector name (`port.VGA-1`). Identical monitors without serial numbers are told apart by
  the connector they are on.
- **The text.** It starts with a header line (`tcos-monitor-layout 1`), then has one `m` line of `name=value` fields per monitor, and ends with
  a CRC-32 of everything before it. A text that is cut short, has a changed byte, or holds a field out of range, missing, repeated or unknown is
  refused whole, and the default layout is used.
- **Saving.** The desktop saves whenever the monitors settle (`Desktop::save_monitor_layout`, which writes only when the text changed):
  - a change made real by Display Settings, but only once it is kept (`DisplaySettings::unconfirmed()` is true while "Keep these display
    settings?" is open; the kept handler saves on Keep);
  - Revert and Restore Previous;
  - a hot plug.
  Nothing is saved before the restore at start has run, so the default layout at boot never overwrites the saved one.
- **Restoring.** `Desktop::restore_monitor_layout`, called in `main.cpp` once the settings and the display changer are set, before the
  desktop runs. Each monitor that is there and was saved gets back its resolution, refresh rate, rotation and scale, through
  `SystemMonitors`' own checks. A setting that the monitor or device no longer offers is left as it is and counted.
  - Places and the primary come back only when every monitor in use was in the saved layout (the same set, as on Windows), every setting was
    taken, and the places still touch without overlapping. Otherwise the monitors are put in the default row (`Partial`).
  - A built-in panel's saved rotation wins over its mounting quirk, so a Deck turned back by the user stays that way.
  - If the device cannot show the restored layout, the layout from start comes back.
  - The setting `"display"/"restore_layout"` (true by default) turns restoring off.
  - The boot log says `Monitors: restored the saved layout`, or that only some monitors were known, or that the saved text was damaged.
- **Builds with `TCOS_DISPLAY_ROTATION`** do not restore: the forced rotation wins and is saved, so the next build without the option starts
  turned. The QEMU test of the layout across a restart uses that.

## The screen size at boot

The boot switches the display GPU to 1024 x 768 before it prints anything (`src/main.cpp`), and a GPU that shows one display keeps the size its screen
has from then on (`SystemMonitors::initialize`); the size is not saved across boots. A virtual display - a virtual machine's window, connector type
`Virtual` (virtio-gpu, VMware SVGA) - is instead started at the size the host gives it (`ConnectorInfo::preferred_width`/`preferred_height`), as a Linux
guest is: QEMU's `xres`/`yres` (`tests/heaven_qemu.sh` asks for 1920 x 1080), or the window's size. virtio-gpu offers that size as a mode after its
fixed list when it is not one of them (`VirtioGpu::host_mode_`, taken when the driver starts so that the mode numbers stay put). A real monitor still
starts at 1024 x 768.

## Not done

- Rotation:
  - Only Valve's machines are in the built-in panel table: Linux's other `drm_panel_orientation_quirks` entries (GPD, OneXPlayer, Lenovo and Asus
    tablets) are not carried over. EDID has no field for the mounting. DisplayID 2.0 can report it, but no panel seen so far does, so nothing
    reads it.
  - Turned monitors are always composed on the CPU, including when a GPU device could compose them. Display planes that rotate in hardware
    (AMD DCN, Intel display rotation, `DRM_MODE_ROTATE_*` for Linux programs) are not used, and Linux programs that read a connector's
    `panel orientation` property are not told it.
  - The console shown when the desktop ends (`show_single_display`) is not turned.
  - A touchscreen on one of several monitors spans the whole surface, not only its own monitor: nothing says which monitor a touch device
    belongs to.

- Monitors at different scales:
  - X programs are not told per monitor (one screen, one `Xft.dpi`: the largest scale); their pictures are filtered down on smaller monitors.
  - Windows: calls about no window in particular (the cursor, `ClipCursor`, `MSG.pt`, `WindowFromPoint`, mapping points) from an unaware or
    system-aware thread with windows on monitors of different scales use the monitor of its first top-level there. Messages between programs
    are not converted.
- With monitors at different scales on a GPU, each monitor's picture is laid into the display-sized one with a textured draw every frame (one
  extra pass over every monitor's pixels on the GPU), and this path has only been run on the software 3D device, not on real hardware or virgl.
- A screen that is not a whole number of units at its scale (400 rows at 150 % are 266 units) is 266 units for Wayland clients too: their logical
  coordinates are the protocol's, so a maximized one's buffer ends a device row short of the edge, where the desktop's background shows.
- Windows DPI virtualization (above) has these gaps:
  - Below the device scale a unit is part of a device pixel: an odd coordinate a system-aware program sets at 50 % reads back one higher.
  - Messages one program sends another with coordinates are not converted between their awarenesses.
  - Window regions are read back as they were set.
- X programs that ignore `Xft.dpi` and the screen size (core-font Xlib programs, the 8x16 core font itself) look small at a scale, as on a Linux
  HiDPI screen. X cursors are drawn as the desktop's pointer size, not at the device's.

## Tests

| What | How |
| --- | --- |
| The scaling renderer: a scene at 200 % and 300 % equal to the 1x scene enlarged pixel for pixel (rectangles, outlines, lines, text, images, masks, clips); at 125, 150 and 175 % every device pixel the unit it maps back to (pictures left out); extent, device, read-back, matrices | `tests/run_host_tests.sh GraphicsTest` (`test_scaled_2d`) |
| A shared 3D frame drawn through the scaling renderer at 200 %: on the device, each pixel 2 x 2, equal to the read-back picture | `tests/run_host_tests.sh CubeRendererTest` (`test_shared`) |
| X at 200 %: the root and windows in device pixels, `Xft.dpi` 192 and `Xcursor.size` 48, window rectangles and frame moves in units both ways, the pointer, the picture 1:1 on the device and shrunk to units, back to 100 % (the place kept, `ConfigureNotify`, 96 dpi), a client's own resources kept | `tests/run_host_tests.sh X11ServerTest` (`test_hidpi`) |
| Windows and X on a 400 x 400 device at 150 % (266 units): the screen and root 400 x 400, a maximized window 400 device pixels across (less X's frame), 266 units for the desktop | `tests/run_host_tests.sh Win32kUserTest` (`test_device_edge`), `X11ServerTest` (`test_hidpi`) |
| Monitors at different scales (`test_multi_scale`): a layout half at 200 %, half at 100 % (origin at unit 32): each view's pixels equal one renderer at its scale for the whole layout; device views, read-back, declined copies and retained layers; matrices with an origin | `tests/run_host_tests.sh GraphicsTest` |
| `MonitorRenderers` on a GPU (`test_monitor_renderers_gpu`, the software 3D device standing in): a 200 % and a 100 % monitor drawn by device renderers and composed on the device, a rectangle across the seam at each one's density, nothing blitted through the CPU | `tests/run_host_tests.sh GraphicsTest` |
| `MonitorRenderers` (`test_monitor_renderers`): a 200 % and a 100 % monitor on one device, a rectangle across the seam on each at its density and place, the frame read back, a refused update keeping the views | `tests/run_host_tests.sh MonitorTest` |
| Wayland on a 200 % and a 100 % monitor: a window told 240 / buffer scale 2 on the first, 120 / 1 when the desktop moves it to the second, back again, nothing for a move on the same monitor; an output per monitor (listed, its mode, scale and name), the window leaving one and entering the other, the global removed and added again | `tests/run_host_tests.sh WaylandServerTest` |
| The desktop on a 200 % and a 100 % monitor (`test_windows_mixed_scales`): a program window across the seam drawn 1:1 on the 200 % device and through units on the 100 % one | `tests/run_host_tests.sh GuiTest` |
| Windows on a 200 % and a 100 % monitor (`test_per_monitor_dpi`): the screen 2400 x 1200, each monitor's DPI; a per-monitor aware window moved by the desktop to the 100 % monitor hears 96 dpi and keeps its rectangle, moved back by itself hears 192 at twice the size; its surface 1:1 on the 200 % device only; an unaware window keeps its size in its coordinates on both; a second window of the same program made on the other monitor, each read back at its own size; the cursor both ways | `tests/run_host_tests.sh Win32kUserTest` |
| A 400-pixel device at 150 %: filling the 266-unit layout covers every device pixel; the last unit takes the spare one | `tests/run_host_tests.sh GraphicsTest` (`test_scaled_far_edge`) |
| The desktop's text at 200, 150 and 125 %: drawn with the bundled mono face inside its cells, anti-aliased, box drawing unchanged | `tests/run_host_tests.sh GraphicsTest` (`test_cell_text_face`) |
| `MonitorDisplay` at 200 % and 150 %: a 200 % monitor 1:1 in one copy, a 100 % monitor beside it halved, a part of the picture, 300 % at 3/2 with its last columns | `tests/run_host_tests.sh MonitorTest` |
| The desktop at scale 2: the session told 2, a window enlarged, then drawn on the device at twice its place when the program draws at the scale | `tests/run_host_tests.sh GuiTest` (`test_windows_hidpi`) |
| Wayland at 200 % and 150 % (`wl_output.scale` 2, fractional 180, a fractional client's viewported buffer drawn 1:1) | `tests/run_host_tests.sh WaylandServerTest` (`test_mapping`) |
| Windows DPI virtualization at 200 % and 150 %, the change from one to the other (`WM_DPICHANGED` with 144 dpi and the suggested rectangle, applied by DefWindowProc; the unaware window's units unchanged), and DPI hosting (a default-hosting child takes the aware tree's awareness, `SetParent` across awarenesses refused, a mixed-hosting unaware child of an aware window drawn on its own surface and scaled into the window's, put back over what the window paints). An unaware program: its rectangles, client size, surface size and drawing, mouse lParam and `MSG.pt`, `GetCursorPos`, DPI and screen metrics, and moves both from the desktop (`WM_SIZE` in units) and from the program. An aware program: device-pixel rectangles, 192 dpi, its mouse, and its surface drawn 1:1. The desktop in units both ways | `tests/run_host_tests.sh Win32kUserTest` (`test_dpi_virtualization`) |
| Rotation: the mappings (every pixel and rectangle of every rotation, inverse, bijective), the blocked gather against a per-pixel reference (random sizes, areas, scales, bases, pitches) and damaged arguments refused (areas past the edge, short outputs and sources, maps out of range, a flipped bit), the layout's turned rectangles and surface-to-desktop mapping, `MonitorDisplay` and `MonitorRenderers` with turned and scaled monitors, the Deck's panel turned at 800x1280 only, absolute input through it, the scale dropped when turning | `tests/run_host_tests.sh MonitorRotationTest` |
| Display Settings' Orientation list (named choices, apply, the keep question, Revert, Keep and the kept handler, not saved while unconfirmed) and the input pump's absolute map | `tests/run_host_tests.sh GuiTest` |
| The layout across a restart: a layout changed every way (mode, scale, rotation, places, primary) written and restored exactly on a fresh start; the text cut at every length and every bit flipped (refused, nothing changed); forged texts with a good checksum (out-of-range and missing, repeated or unknown fields, a monitor twice, too many); another set of monitors (partial, default row), none known, a mode no longer offered; identical monitors without serials and one without EDID; the Deck's panel turned back by the user | `tests/run_host_tests.sh MonitorLayoutStoreTest` |
| No regression at scale 1 in a real run: `tests/windows/user32test.c` in QEMU | `scripts/winetest.sh user32 tcos` |
