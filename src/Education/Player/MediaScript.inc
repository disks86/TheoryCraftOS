R"PLAYER(
// Plays a video or a recording, or shows slides, and tells how far the learner is: /progress gets {seconds, place, seen, length}, where `seconds` is what was played since
// the last time. <script id="state"> has {kind, title, source, type, subtitles: [{address, code, name}], slides: [{address, text}], place, part, complete}.
(() => {
  'use strict';
  const state = JSON.parse(document.getElementById('state').textContent), box = document.getElementById('media'), said = document.getElementById('said');
  const bar = document.getElementById('bar'), part = document.getElementById('part');
  document.title = state.title;
  document.getElementById('title').textContent = state.title;
  function show(answer) {
    const now = Math.round(100 * answer.progress);
    bar.style.width = now + '%';
    part.textContent = answer.complete ? 'Done' : now + ' %';
  }
  function send(what) {
    return fetch('progress', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(what) }).then((r) => (r.ok ? r.json() : Promise.reject(new Error('refused')))).then(show, () => {
      said.textContent = 'Your progress could not be saved.';
    });
  }
  show(state);

  if (state.kind === 'slides') {
    const picture = document.createElement('img'), text = document.createElement('p'), row = document.createElement('div'), back = document.createElement('button'), on = document.createElement('button'), where = document.createElement('span');
    let at = Math.min(state.place, state.slides.length - 1);
    const step = (by) => {
      at = Math.max(0, Math.min(state.slides.length - 1, at + by));
      picture.src = state.slides[at].address;
      picture.alt = text.textContent = state.slides[at].text;
      where.textContent = 'Slide ' + (at + 1) + ' of ' + state.slides.length;
      back.disabled = at === 0;
      on.disabled = at === state.slides.length - 1;
      send({ place: at, seen: at + 1, length: state.slides.length });
    };
    back.type = on.type = 'button';
    back.textContent = 'Back';
    on.textContent = 'Next';
    on.className = 'main';
    back.onclick = () => step(-1);
    on.onclick = () => step(1);
    row.className = 'slide-row';
    row.append(back, where, on);
    box.append(picture, text, row);
    document.addEventListener('keydown', (e) => {
      const by = { ArrowRight: 1, PageDown: 1, ArrowLeft: -1, PageUp: -1 }[e.key];
      if (by) {
        step(by);
        e.preventDefault();
      }
    });
    step(0);
    return;
  }

  const media = document.createElement(state.kind === 'audio' ? 'audio' : 'video');
  let last = null, played = 0;
  media.controls = true;
  media.preload = 'metadata';
  for (const s of state.subtitles) {
    const track = document.createElement('track');
    track.kind = 'subtitles';
    track.src = s.address;
    track.srclang = s.code;
    track.label = s.name;
    media.append(track);
  }
  const tell = () => {
    const whole = Math.floor(played);
    if (whole < 1) return;
    played -= whole;
    send({ seconds: whole, place: media.ended ? 0 : Math.floor(media.currentTime), length: Number.isFinite(media.duration) ? Math.round(media.duration) : 0 });
  };
  // What counts is what was played, not where the slider was moved to.
  media.addEventListener('timeupdate', () => {
    const now = media.currentTime;
    if (last !== null && !media.seeking && now > last && now - last < 5) played += now - last;
    last = now;
    if (played >= 5) tell();
  });
  media.addEventListener('seeking', () => { last = null; });
  media.addEventListener('pause', tell);
  media.addEventListener('ended', tell);
  media.addEventListener('loadedmetadata', () => {
    if (state.place > 5 && state.place < media.duration - 5) media.currentTime = state.place;
  });
  media.addEventListener('error', () => { said.textContent = 'This cannot be played. The file may be damaged: delete it and download it again.'; });
  // Space plays and pauses, the arrow keys go 10 seconds back and on.
  document.addEventListener('keydown', (e) => {
    if (e.ctrlKey || e.altKey || e.metaKey) return;
    const by = { ArrowRight: 10, ArrowLeft: -10 }[e.key];
    if (by && Number.isFinite(media.duration)) media.currentTime = Math.max(0, Math.min(media.duration, media.currentTime + by));
    else if (e.key !== ' ') return;
    else if (media.paused) Promise.resolve(media.play()).catch(() => {});
    else media.pause();
    e.preventDefault();
  });
  media.src = state.source;
  box.append(media);
})();
)PLAYER"
