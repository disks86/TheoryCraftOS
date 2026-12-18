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
#include "Desktop/BrowserSelfTest.hpp"
#include "Desktop/Desktop.hpp"
#include "Desktop/WebBrowser.hpp"
#include "FileSystem/IFile.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Control.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Thread.hpp"

namespace desktop {

namespace {

// What every page starts its script with: ok() and fail() lines, do() to ask for input, and a log on the page itself (so that each line makes the page
// change, and the browser takes the console in; it shows on the screen too).
constexpr StringView kHarness = R"JS(
const out = document.createElement('pre'); out.id = 'selftest-out'; out.style.cssText = 'font:12px monospace;margin:0;white-space:pre-wrap';
const say = line => { console.log('selftest: ' + line); out.textContent += line + '\n'; if (!out.isConnected) document.body.appendChild(out) };
const check = (name, good, detail) => say((good ? 'ok ' : 'fail ') + name + (good ? '' : ' (' + detail + ')'));
const wait = ms => new Promise(r => setTimeout(r, ms));
const frame = () => new Promise(r => requestAnimationFrame(() => r()));
async function until(test, ms) { for (let t = 0; t < (ms || 20000); t += 50) { if (test()) return true; await wait(50) } return test() }
const ask = what => say('do ' + what);
const finish = () => say('done');
window.addEventListener('unhandledrejection', e => say('fail unhandled ' + e.reason));
)JS";

struct TestPage {
  const char* name;
  StringView html;   // (the harness goes in at "HARNESS")
};

// Event handlers: content attributes and properties, their place among the listeners, return values, window.onerror that handles an error. Real clicks.
constexpr StringView kHandlers = R"HTML(<!doctype html><meta charset=utf-8><title>Event handlers</title>
<style>body{margin:0;font:16px sans-serif;padding-top:180px} .at{position:fixed;left:20px;width:200px;height:50px;display:block}</style>
<button id=b class=at style="top:20px" onclick="log.push('attribute'); return false">Click me</button>
<a id=l class=at style="top:100px;background:#ddd" href="#moved" onclick="log.push('link'); return false">A link that goes nowhere</a>
<script>HARNESS
const log = [];
b.addEventListener('click', () => log.push('listener'));
let handled = 0;
window.onerror = message => { handled += String(message).indexOf('selftest handled error') >= 0; return true };
setTimeout(() => { throw new Error('selftest handled error') }, 0);
addEventListener('load', async () => {
  await wait(300);
  ask('click 120 45');
  ask('click 120 125');
  const got = await until(() => log.length >= 3);
  check('clicks reach the handlers in order', got && log.join() === 'attribute,listener,link', log.join());
  check('a handler that returns false keeps the link from being followed', location.hash === '', location.hash);
  check('window.onerror was called', handled === 1, handled);
  b.onclick = function () { log.push('replaced') };
  log.length = 0; b.click();
  check('a replaced handler keeps its place', log.join() === 'replaced,listener', log.join());
  b.onclick = null; log.length = 0; b.click();
  check('a removed handler is not called', log.join() === 'listener' && b.getAttribute('onclick') !== null, log.join());
  b.setAttribute('onclick', 'log.push(typeof event)'); log.length = 0; b.click();
  check('an attribute set again takes the last place, with event', log.join() === 'listener,object', log.join());
  finish();
});
</script>)HTML";

// Form controls, with the keyboard and the mouse: typing, a checkbox, a text area, Enter submits; FormData and reset.
constexpr StringView kForms = R"HTML(<!doctype html><meta charset=utf-8><title>Form controls</title>
<style>body{margin:0;font:16px sans-serif;padding-top:220px} .at{position:fixed;left:20px;width:200px}</style>
<form id=f><input id=t name=t class=at style="top:20px;height:30px"><input id=c name=c type=checkbox class=at style="top:80px;width:20px;height:20px">
<textarea id=ta name=ta class=at style="top:120px;height:60px"></textarea><select id=s name=s><option>one<option>two</select></form>
<script>HARNESS
let inputs = 0, changes = 0, submits = 0;
t.addEventListener('input', () => inputs++);
c.onchange = () => changes++;
f.onsubmit = e => { submits++; e.preventDefault() };
addEventListener('load', async () => {
  await wait(300);
  ask('click 120 35'); ask('type hi');
  ask('click 30 90');
  ask('click 120 150'); ask('type ok');
  ask('click 120 35'); ask('key enter');
  const got = await until(() => submits > 0);
  check('Enter submits the form', got && submits === 1, submits);
  check('typed into the field', t.value === 'hi' && inputs === 2, t.value + ' ' + inputs);
  check('the checkbox was ticked', c.checked && changes === 1, c.checked + ' ' + changes);
  check('typed into the text area', ta.value === 'ok', ta.value);
  check('the field had the focus last', document.activeElement === t, document.activeElement && document.activeElement.id);
  s.value = 'two';
  const data = Array.from(new FormData(f).entries()).map(e => e.join('=')).join('&');
  check('FormData', data === 't=hi&c=on&ta=ok&s=two', data);
  f.reset();
  check('reset', t.value === '' && !c.checked && ta.value === '' && s.value === 'one', [t.value, c.checked, ta.value, s.value].join());
  finish();
});
</script>)HTML";

// Fixed and sticky boxes, scrolled with the wheel: where they are, and what is under the pointer.
constexpr StringView kBoxes = R"HTML(<!doctype html><meta charset=utf-8><title>Fixed and sticky</title>
<style>body{margin:0;font:16px sans-serif}</style>
<div id=fx style="position:fixed;top:0;left:0;right:0;height:30px;background:#036;z-index:2"></div>
<div style="height:300px"></div><div id=st style="position:sticky;top:30px;height:20px;background:#f80"></div><div style="height:4000px"></div>
<script>HARNESS
addEventListener('load', async () => {
  await wait(300);
  check('sticky before scrolling', st.getBoundingClientRect().top === 300, st.getBoundingClientRect().top);
  ask('wheel 200 200 -10');
  const got = await until(() => scrollY >= 400);
  await frame(); await wait(200);
  check('the wheel scrolled the page', got, scrollY);
  check('fixed stays', fx.getBoundingClientRect().top === 0, fx.getBoundingClientRect().top);
  check('sticky sticks', st.getBoundingClientRect().top === 30, st.getBoundingClientRect().top);
  check('the fixed box is under the pointer', document.elementFromPoint(5, 5) === fx, document.elementFromPoint(5, 5));
  check('the sticky box is under the pointer', document.elementFromPoint(5, 40) === st, document.elementFromPoint(5, 40));
  scrollTo(0, 0); await frame();
  check('sticky after scrolling back', st.getBoundingClientRect().top === 300, st.getBoundingClientRect().top);
  finish();
});
</script>)HTML";

// <foreignObject>: following an animation (geometry and a real click), and in .svg pictures: its own pictures, and HTML larger than 4096 pixels.
constexpr StringView kForeignObject = R"HTML(<!doctype html><meta charset=utf-8><title>foreignObject</title>
<style>body{margin:0;font:16px sans-serif}</style>
<svg id=a width=300 height=40 style="display:block"><g><animateTransform attributeName=transform type=translate from="0 0" to="200 0" dur="1s" fill="freeze"/>
<foreignObject width=60 height=30><p id=p style="margin:0;height:30px;background:#9cf" onclick="clicked++">here</p></foreignObject></g></svg>
<script>HARNESS
let clicked = 0;
const picture = (text, w, h) => new Promise(resolve => {
  const i = new Image(); i.onload = () => { const c = document.createElement('canvas'); c.width = w; c.height = h; const x = c.getContext('2d'); x.drawImage(i, 0, 0);
  resolve(px => Array.from(x.getImageData(px[0], px[1], 1, 1).data).join()) }; i.onerror = () => resolve(null);
  i.src = 'data:image/svg+xml,' + encodeURIComponent(text) });
addEventListener('load', async () => {
  await wait(1500);
  const r = p.getBoundingClientRect(), s = a.getBoundingClientRect();
  check('it follows the animation', r.left - s.left === 200 && r.width === 60, r.left - s.left);
  check('what is under the pointer moved with it', document.elementFromPoint(s.left + 220, s.top + 10) === p && document.elementFromPoint(s.left + 20, s.top + 10) === a,
        document.elementFromPoint(s.left + 220, s.top + 10));
  ask('click ' + Math.round(s.left + 220) + ' ' + Math.round(s.top + 10));
  check('a click there reaches it', await until(() => clicked === 1, 10000), clicked);
  const X = "xmlns='http://www.w3.org/1999/xhtml'", S = "xmlns='http://www.w3.org/2000/svg'";
  const blue = `<svg ${S} width='10' height='10'><rect width='10' height='10' fill='#00f'/></svg>`;
  const own = await picture(`<svg ${S} width='60' height='20'><foreignObject width='60' height='20'><div ${X} style='display:flex'>` +
    `<img src="data:image/svg+xml,${encodeURIComponent(blue)}" style='width:20px;height:20px;display:block'/><div style='width:20px;height:20px;background:#0f0'></div>` +
    `<img src='http://example.com/never.png' style='width:20px;height:20px;display:block'/></div></foreignObject></svg>`, 60, 20);
  check('an .svg picture shows the pictures in its HTML, nothing from elsewhere', own && own([5, 10]) === '0,0,255,255' && own([30, 10]) === '0,255,0,255' && own([50, 10]).endsWith(',0'),
        own && [own([5, 10]), own([30, 10]), own([50, 10])].join(' '));
  const big = await picture(`<svg ${S} width='500' height='20' viewBox='0 0 5000 200'><foreignObject width='5000' height='200'><div ${X} ` +
    `style='width:5000px;height:200px;background:linear-gradient(to right, #f00 50%, #00f 50%)'></div></foreignObject></svg>`, 500, 20);
  check('HTML wider than 4096 pixels is not cut off', big && big([10, 10]) === '255,0,0,255' && big([490, 10]) === '0,0,255,255', big && big([490, 10]));
  finish();
});
</script>)HTML";

// Pictures far from the window give their pixels back and come back from the bytes kept, also when their blob: addresses were revoked.
constexpr StringView kPictures = R"HTML(<!doctype html><meta charset=utf-8><title>Freed pictures</title>
<style>body{margin:0;font:16px sans-serif} img{display:block;width:300px;height:300px;margin-bottom:1600px}</style>
<div id=list></div>
<script>HARNESS
const color = i => [i * 19 + 7, 0, 128];
addEventListener('load', async () => {
  const canvas = document.createElement('canvas'); canvas.width = canvas.height = 1600;
  const cx = canvas.getContext('2d'), images = [], urls = [];
  for (let i = 0; i < 12; i++) {
    cx.fillStyle = 'rgb(' + color(i).join() + ')'; cx.fillRect(0, 0, 1600, 1600);
    const blob = await new Promise(r => canvas.toBlob(r, 'image/png'));
    const img = new Image(); urls.push(img.src = URL.createObjectURL(blob)); list.appendChild(img); images.push(img);
  }
  const loaded = await until(() => images.every(i => i.complete && i.naturalWidth === 1600), 60000);
  check('twelve pictures of 1600 x 1600 loaded', loaded, images.filter(i => i.complete).length);
  urls.forEach(u => URL.revokeObjectURL(u));
  scrollTo(0, document.body.scrollHeight); await frame(); await wait(1000);
  scrollTo(0, 0); await frame(); await wait(1000);
  const one = document.createElement('canvas').getContext('2d');
  const first = () => { one.clearRect(0, 0, 1, 1); one.drawImage(images[0], 0, 0); return Array.from(one.getImageData(0, 0, 1, 1).data).join() };
  const want = color(0).join() + ',255';
  check('the first came back after its address was revoked', await until(() => first() === want, 10000), first());
  check('none changed size', images.every(i => i.naturalWidth === 1600 && i.offsetHeight === 300), '');
  finish();
});
</script>)HTML";

// The origin-clean flag of canvases, in a page of the disk (whose origin is opaque, as in other browsers): a picture of a file taints a canvas, and then
// its pixels do not leave it (getImageData, toDataURL, toBlob, WebGL); data: and blob: pictures the page made stay clean; a CORS request to a file fails.
constexpr StringView kCanvasTaint = R"HTML(<!doctype html><meta charset=utf-8><title>Canvas taint</title>
<body style="margin:0;font:16px sans-serif"><img id=file src="taint-picture.svg" width=40 height=40>
<script>HARNESS
const picture = (src, cors) => new Promise(r => { const i = new Image(); if (cors) i.crossOrigin = cors; i.onload = () => r(i); i.onerror = () => r(null); i.src = src });
const canvasOf = src => { const c = document.createElement('canvas'); c.width = 8; c.height = 8; if (src) c.getContext('2d').drawImage(src, 0, 0); return c };
const error = f => { try { f() } catch (e) { return e.name } return 'none' };
addEventListener('load', async () => {
  const own = canvasOf(); own.getContext('2d').fillStyle = '#0f0'; own.getContext('2d').fillRect(0, 0, 8, 8);
  const data = await picture(own.toDataURL());
  check('a data: picture leaves the canvas clean', data && error(() => canvasOf(data).getContext('2d').getImageData(0, 0, 1, 1)) === 'none', data);
  const blob = await new Promise(r => own.toBlob(r));
  const fromBlob = await picture(URL.createObjectURL(blob));
  const px = fromBlob && Array.from(canvasOf(fromBlob).getContext('2d').getImageData(0, 0, 1, 1).data).join();
  check('a blob: picture of the page leaves the canvas clean', px === '0,255,0,255', px);
  const file = document.getElementById('file');
  check('the picture of a file loaded', await until(() => file.complete && file.naturalWidth > 0, 10000), file.naturalWidth);
  const tainted = canvasOf(file);
  check('getImageData throws SecurityError', error(() => tainted.getContext('2d').getImageData(0, 0, 1, 1)) === 'SecurityError', '');
  check('toDataURL throws SecurityError', error(() => tainted.toDataURL()) === 'SecurityError', '');
  check('toBlob throws SecurityError', error(() => tainted.toBlob(() => {})) === 'SecurityError', '');
  check('a canvas drawn from it is tainted', error(() => canvasOf(tainted).toDataURL()) === 'SecurityError', '');
  tainted.width = 4;
  check('it stays tainted when resized', error(() => tainted.toDataURL()) === 'SecurityError', '');
  const bitmap = await createImageBitmap(file);
  check('an ImageBitmap of it taints', error(() => canvasOf(bitmap).getContext('2d').getImageData(0, 0, 1, 1)) === 'SecurityError', '');
  const pattern = canvasOf(); pattern.getContext('2d').fillStyle = pattern.getContext('2d').createPattern(file, 'repeat');
  check('a pattern of it taints', error(() => pattern.toDataURL()) === 'SecurityError', '');
  const off = new OffscreenCanvas(4, 4); off.getContext('2d').drawImage(file, 0, 0);
  check('convertToBlob rejects', await off.convertToBlob().then(() => 'none', e => e.name) === 'SecurityError', '');
  const gl = document.createElement('canvas').getContext('webgl');
  if (gl) {
    gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
    check('WebGL takes no pixels of it', error(() => gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, file)) === 'SecurityError', '');
  }
  check('a CORS request for a file fails', await picture('taint-picture.svg?cors', 'anonymous') === null, '');
  finish();
});
</script>)HTML";

// The picture kCanvasTaint draws, beside it on the disk.
constexpr StringView kTaintPicture = R"SVG(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="#c00"/></svg>)SVG";

constexpr TestPage kPages[] = {
    {"handlers", kHandlers}, {"forms", kForms}, {"boxes", kBoxes}, {"foreignobject", kForeignObject}, {"pictures", kPictures}, {"canvastaint", kCanvasTaint},
};

SelfTestPrint g_print = nullptr;   // (run_browser_selftest's, for the one run there is)

void say(StringView a, StringView b = StringView(), StringView c = StringView()) {
  if (!g_print) return;
  g_print("browser-selftest: ");
  for (const StringView part : {a, b, c}) g_print(part);
  g_print("\n");
}

bool write_page(filesystem::IFileSystem& files, StringView path, const TestPage& page, allocators::IAllocator& allocator) {
  String text(allocator);
  const StringView html = page.html;
  constexpr StringView kMark = "HARNESS";
  const uint64_t at = html.find(kMark);
  if (at == StringView::npos) [[unlikely]] return false;
  if (!text.append(html.first(at)) || !text.append(kHarness) || !text.append(html.without_prefix(at + kMark.size()))) [[unlikely]] return false;
  UniquePointer<filesystem::IFile> file;
  if (files.open_file(path, filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok) [[unlikely]] return false;
  uint64_t written = 0;
  const ConstByteView bytes = text.view().bytes();
  return file->write(0, bytes, &written) == filesystem::Status::Ok && written == bytes.size();
}

void act(WebBrowser& web, const BrowserSelfTestCommand& command) {
  gui::PageView& view = web.page();
  gui::UiGuard lock(&web);
  switch (command.kind) {
    case BrowserSelfTestCommand::Kind::Click: {
      gui::MouseArgs m;
      m.x = command.x, m.y = command.y;
      view.on_mouse_move(m);
      m.button = gui::MouseButton::Left;
      view.on_mouse_down(m);
      view.on_mouse_up(m);
      break;
    }
    case BrowserSelfTestCommand::Kind::Type:
      for (const char c : command.text) {
        gui::KeyArgs key;
        key.character = c;
        key.usage = c == ' ' ? hardware::key::kSpace : uint32_t(c - 'a') < 26 ? static_cast<uint8_t>(hardware::key::kA + (c - 'a')) : 0;
        (void)view.on_key(key);
      }
      break;
    case BrowserSelfTestCommand::Kind::Enter: {
      gui::KeyArgs key;
      key.usage = hardware::key::kEnter;
      key.character = '\r';
      (void)view.on_key(key);
      break;
    }
    case BrowserSelfTestCommand::Kind::Wheel: {
      gui::MouseArgs m;
      m.x = command.x, m.y = command.y;
      const int32_t step = command.notches < 0 ? -1 : 1;
      for (int32_t i = 0; i != command.notches; i += step) {
        m.wheel = step;
        view.on_mouse_wheel(m);
      }
      break;
    }
  }
}

// Opens a page and runs it to its end: true if all its checks passed.
bool run_page(WebBrowser& web, StringView path, const char* name, allocators::IAllocator& allocator) {
  say("page: ", name);
  if (!web.navigate(path)) return say("not opened: ", name), false;
  String log(allocator);
  uint64_t seen = 0;
  uint32_t passed = 0, failed = 0, errors = 0;
  bool done = false;
  for (uint32_t tick = 0; tick < 1200 && !done; ++tick) {      // (two minutes)
    kernel::sleep_ms(100);
    {
      gui::UiGuard lock(&web);
      if (web.loading() || !web.address().ends_with(path)) continue;   // (it may say file://)
      if (!log.assign(web.script_log())) [[unlikely]] return say("out of memory"), false;
      errors = web.script_errors();
    }
    // the lines that came since the last look (whole lines only)
    while (seen < log.size()) {
      uint64_t end = seen;
      while (end < log.size() && log.view()[end] != '\n') ++end;
      if (end == log.size()) break;
      const StringView line = log.view().substr(seen, end - seen);
      seen = end + 1;
      constexpr StringView kMine = "selftest: ";
      if (!line.starts_with(kMine)) continue;
      const StringView said = line.without_prefix(kMine.size());
      BrowserSelfTestCommand command;
      if (said.starts_with("do ")) {
        if (!parse_browser_selftest_command(said.without_prefix(3), &command)) [[unlikely]] {
          say("cannot do: ", said);
          ++failed;
          continue;
        }
        kernel::sleep_ms(100);
        act(web, command);
        kernel::sleep_ms(150);
      } else if (said.starts_with("ok ")) {
        ++passed;
        say("  ", said);
      } else if (said.starts_with("fail")) {
        ++failed;
        say("  ", said);
      } else if (said == StringView("done")) {
        done = true;
      } else if (said.starts_with("note ")) {   // (what a page says about where it is, for a run that goes wrong)
        say("  ", said);
      }
    }
  }
  if (!done) say("did not end: ", name), ++failed;
  if (errors != 0) {
    say("script errors in ", name, ":");
    say(log.view());
    ++failed;
  }
  if (log.view().find("selftest handled error") != StringView::npos) {      // (window.onerror took it: it must not be reported)
    say("a handled error was reported in ", name);
    ++failed;
  }
  String count(allocator);
  (void)count.append(", checks passed: ");
  (void)count.append_uint(passed);
  say(failed == 0 && passed > 0 ? "passed: " : "failed: ", name, count.view());
  kernel::sleep_ms(1000);      // (for a picture of it)
  return failed == 0 && passed > 0;
}

}  // namespace

bool run_browser_selftest(Desktop& shell, filesystem::IFileSystem& files, allocators::IAllocator& allocator, SelfTestPrint print) {
  g_print = print;
  constexpr StringView kApp = "WebBrowser";
  String folder(allocator);
  if (filesystem::layout::create_app_folder(files, kApp, allocator) != filesystem::Status::Ok || !filesystem::layout::app_store_path(&folder, kApp, "SelfTest")) [[unlikely]]
    return say("no folder for the pages"), false;
  const filesystem::Status made = files.create_directory(folder.view());
  if (made != filesystem::Status::Ok && made != filesystem::Status::AlreadyExists) [[unlikely]] return say("no folder for the pages"), false;
  {   // (the files a page shows, beside the pages)
    String path(allocator);
    UniquePointer<filesystem::IFile> file;
    uint64_t written = 0;
    if (!path.assign(folder.view()) || !path.append("/taint-picture.svg") || files.open_file(path.view(), filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok ||
        file->write(0, kTaintPicture.bytes(), &written) != filesystem::Status::Ok || written != kTaintPicture.size()) [[unlikely]]
      return say("not written: taint-picture.svg"), false;
  }
  WebBrowser* web = shell.open_web_browser();
  if (!web) [[unlikely]] return say("no browser window"), false;
  kernel::sleep_ms(1000);
  bool passed = true;
  for (const TestPage& page : kPages) {
    String path(allocator);
    if (!path.assign(folder.view()) || !path.push_back('/') || !path.append(StringView(page.name)) || !path.append(".html")) [[unlikely]] return false;
    if (!write_page(files, path.view(), page, allocator)) {
      say("not written: ", path.view());
      passed = false;
      continue;
    }
    passed = run_page(*web, path.view(), page.name, allocator) && passed;
  }
  return passed;
}

}  // namespace desktop
