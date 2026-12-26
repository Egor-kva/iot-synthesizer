'use strict';

const $ = (id) => document.getElementById(id);

const NOTE_NAMES = ['До', 'Ре', 'Ми', 'Фа', 'Соль', 'Ля', 'Си'];
const FREQS = [262, 294, 330, 349, 392, 440, 494];

let tracksList = [];
let trackSig = '';

// Часы ноутбука как "настенное время" (без учёта часового пояса),
// чтобы на ESP32 localtime показывал ровно то, что видит пользователь.
function localEpoch() {
  const d = new Date();
  return Math.floor((d.getTime() - d.getTimezoneOffset() * 60000) / 1000);
}

async function api(path, opts) {
  const r = await fetch(path, opts);
  if (!r.ok) {
    let msg = 'HTTP ' + r.status;
    try {
      const e = await r.json();
      if (e && e.error) msg = e.error;
    } catch (_) {}
    throw new Error(msg);
  }
  return r.json();
}

function postJson(path, obj) {
  return api(path, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(obj)
  });
}

async function syncTime() {
  try {
    await postJson('/api/time', { time: localEpoch() });
  } catch (e) { /* повторим позже */ }
}

function fmt(h, m) {
  return String(h).padStart(2, '0') + ':' + String(m).padStart(2, '0');
}

// ===================== Локальный звук (Web Audio) =====================
let audioCtx = null;
let localOsc = null;

function ensureAudio() {
  if (!audioCtx) {
    const AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return null;
    audioCtx = new AC();
  }
  if (audioCtx.state === 'suspended') {
    audioCtx.resume();
  }
  return audioCtx;
}

function localToneOn(n) {
  const ctx = ensureAudio();
  if (!ctx) return;
  localToneOff();
  localOsc = ctx.createOscillator();
  localOsc.type = 'square';
  localOsc.frequency.value = FREQS[n] || 440;
  const gain = ctx.createGain();
  gain.gain.value = 0.12;
  localOsc.connect(gain).connect(ctx.destination);
  localOsc.start();
}

function localToneOff() {
  if (localOsc) {
    try { localOsc.stop(); } catch (_) {}
    try { localOsc.disconnect(); } catch (_) {}
    localOsc = null;
  }
}

document.addEventListener('pointerdown', () => ensureAudio(), { once: true });

// ===================== Клавиатура и локальная запись =====================
const piano = $('piano');
const keyEls = [];
for (let i = 0; i < 7; i++) {
  const k = document.createElement('div');
  k.className = 'key';

  const kn = document.createElement('span');
  kn.className = 'kn';
  kn.textContent = NOTE_NAMES[i];

  const num = document.createElement('span');
  num.className = 'knum';
  num.textContent = i + 1;

  k.append(kn, num);
  piano.append(k);
  keyEls.push(k);
}

let pressedNote = -1;
let melody = [];
let recordingLocal = false;

// Необязательное дублирование нот на бузер платы (галочка «звук на плате»)
let noteChain = Promise.resolve();
function sendNote(n) {
  noteChain = noteChain.then(() => postJson('/api/note', { note: n }).catch(() => {}));
}

function highlight(n) {
  keyEls.forEach((el, i) => el.classList.toggle('active', i === n));
}

function noteOn(n) {
  if (pressedNote === n) return;
  pressedNote = n;
  highlight(n);
  if (recordingLocal) {
    melody.push(n);
    updateRecUI();
  }
  localToneOn(n);
  if ($('sound-board').checked) sendNote(n);
}

function noteOff() {
  if (pressedNote === -1) return;
  pressedNote = -1;
  highlight(-1);
  localToneOff();
  if ($('sound-board').checked) sendNote(-1);
}

keyEls.forEach((el, i) => {
  el.addEventListener('pointerdown', (e) => {
    e.preventDefault();
    try { el.setPointerCapture(e.pointerId); } catch (_) {}
    noteOn(i);
  });
  el.addEventListener('pointerup', () => noteOff());
  el.addEventListener('pointercancel', () => noteOff());
});

window.addEventListener('keydown', (e) => {
  if (e.repeat || e.target.tagName === 'INPUT') return;
  const n = parseInt(e.key, 10);
  if (n >= 1 && n <= 7) { e.preventDefault(); noteOn(n - 1); }
});
window.addEventListener('keyup', (e) => {
  if (e.target.tagName === 'INPUT') return;
  const n = parseInt(e.key, 10);
  if (n >= 1 && n <= 7) { e.preventDefault(); noteOff(); }
});

window.addEventListener('pagehide', () => {
  localToneOff();
  try {
    if ($('sound-board').checked) {
      navigator.sendBeacon('/api/note', new Blob([JSON.stringify({ note: -1 })], { type: 'application/json' }));
    }
  } catch (_) {}
});

function updateRecUI() {
  const b = $('rec-toggle');
  b.textContent = recordingLocal ? '⏹ Стоп записи' : '⏺ Запись';
  b.classList.toggle('recording', recordingLocal);
  $('rec-state').textContent = recordingLocal
    ? ('● идёт запись, набрано нот: ' + melody.length)
    : ('набрано нот: ' + melody.length);
}

async function saveMelody() {
  if (melody.length === 0) {
    alert('Ни одной ноты не набрано.');
    return;
  }
  const name = ($('track-name').value || '').trim() || 'Мелодия с телефона';
  try {
    const r = await postJson('/api/tracks', { name: name, notes: melody });
    alert('Мелодия сохранена на плату: ' + r.count + ' нот.');
  } catch (e) {
    alert('Не удалось сохранить: ' + e.message);
  }
  refresh();
}

$('rec-toggle').addEventListener('click', async () => {
  if (!recordingLocal) {
    melody = [];
    recordingLocal = true;
    updateRecUI();
  } else {
    recordingLocal = false;
    updateRecUI();
    await saveMelody();
  }
});

$('rec-clear').addEventListener('click', () => {
  melody = [];
  recordingLocal = false;
  updateRecUI();
});

// ===================== Треки =====================
function trackName(id) {
  const t = tracksList.find((x) => x.id === id);
  return t ? t.name : 'запасной писк';
}

function rebuildTrackSelect() {
  const sel = $('new-track');
  const sig = tracksList.map((t) => t.id + ':' + t.name).join('|');
  if (sig === trackSig && sel.options.length) return;
  trackSig = sig;
  const prev = sel.value;
  sel.innerHTML = '';
  for (const t of tracksList) {
    const o = document.createElement('option');
    o.value = t.id;
    o.textContent = t.name;
    sel.append(o);
  }
  const o = document.createElement('option');
  o.value = -1;
  o.textContent = '— запасной писк —';
  sel.append(o);
  if (prev) sel.value = prev;
}

function downloadTrack(id) {
  const a = document.createElement('a');
  a.href = '/api/tracks/' + id;
  a.download = '';
  document.body.append(a);
  a.click();
  a.remove();
}

function renderTracks(tracks) {
  const list = $('tracks');
  list.innerHTML = '';
  $('tracks-empty').style.display = tracks.length ? 'none' : 'block';

  for (const t of tracks) {
    const li = document.createElement('li');
    li.className = 'alarm';

    const name = document.createElement('span');
    name.className = 'trackname';
    name.textContent = t.name;

    const cnt = document.createElement('span');
    cnt.className = 'melody';
    cnt.textContent = t.count + ' нот';

    const play = document.createElement('button');
    play.textContent = '▶';
    play.title = 'Проиграть на плате';
    play.addEventListener('click', async () => {
      try { await postJson('/api/tracks/play', { id: t.id }); } catch (e) { alert(e.message); }
    });

    const dl = document.createElement('button');
    dl.textContent = '⬇';
    dl.title = 'Скачать файл';
    dl.addEventListener('click', () => downloadTrack(t.id));

    const del = document.createElement('button');
    del.className = 'del';
    del.textContent = '✕';
    del.title = 'Удалить';
    del.addEventListener('click', async () => {
      try { await api('/api/tracks/' + t.id, { method: 'DELETE' }); } catch (e) {}
      refresh();
    });

    li.append(name, cnt, play, dl, del);
    list.append(li);
  }
}

// ===================== Будильники =====================
function renderAlarms(alarms) {
  const list = $('list');
  list.innerHTML = '';
  $('empty').style.display = alarms.length ? 'none' : 'block';

  for (const a of alarms) {
    const li = document.createElement('li');
    li.className = 'alarm' + (a.enabled ? '' : ' off');

    const chk = document.createElement('input');
    chk.type = 'checkbox';
    chk.checked = a.enabled;
    chk.addEventListener('change', async () => {
      try {
        await api('/api/alarms/' + a.id, {
          method: 'PATCH',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ enabled: chk.checked })
        });
      } catch (e) {}
      refresh();
    });

    const time = document.createElement('span');
    time.className = 'time';
    time.textContent = fmt(a.hour, a.minute);

    const mel = document.createElement('span');
    mel.className = 'melody';
    mel.textContent = '🔔 ' + trackName(a.track_id);

    const del = document.createElement('button');
    del.className = 'del';
    del.textContent = '✕';
    del.title = 'Удалить';
    del.addEventListener('click', async () => {
      try { await api('/api/alarms/' + a.id, { method: 'DELETE' }); } catch (e) {}
      refresh();
    });

    li.append(chk, time, mel, del);
    list.append(li);
  }
}

// ===================== Состояние =====================
async function refresh() {
  try {
    const s = await api('/api/state');

    $('clock').textContent = s.esp_time;
    const badge = $('sync');
    badge.textContent = s.synced ? 'время синхронизировано' : 'ожидание времени…';
    badge.className = 'badge ' + (s.synced ? 'ok' : 'wait');
    $('ssid').textContent = s.ssid;

    tracksList = s.tracks || [];
    rebuildTrackSelect();
    renderTracks(tracksList);
    renderAlarms(s.alarms || []);
  } catch (e) {
    const badge = $('sync');
    badge.textContent = 'нет связи с будильником';
    badge.className = 'badge err';
  }
}

$('add').addEventListener('click', async () => {
  const t = $('new-time').value || '07:00';
  const [h, m] = t.split(':').map(Number);
  try {
    await postJson('/api/alarms', {
      hour: h,
      minute: m,
      track_id: Number($('new-track').value || -1),
      enabled: true
    });
  } catch (e) { alert(e.message); }
  refresh();
});

$('test').addEventListener('click', async () => {
  try { await api('/api/test', { method: 'POST' }); } catch (e) {}
});

$('stop').addEventListener('click', async () => {
  noteOff();
  try { await api('/api/stop', { method: 'POST' }); } catch (e) {}
});

$('upload').addEventListener('change', async (e) => {
  const file = e.target.files && e.target.files[0];
  if (!file) return;
  try {
    const text = await file.text();
    const data = JSON.parse(text);
    const notes = Array.isArray(data.notes) ? data.notes : null;
    if (!notes) throw new Error('в файле нет поля notes');
    const name = data.name || file.name.replace(/\.json$/i, '');
    const r = await postJson('/api/tracks', { name: name, notes: notes });
    alert('Загружено на плату: ' + r.count + ' нот');
  } catch (err) {
    alert('Ошибка загрузки: ' + err.message);
  }
  e.target.value = '';
  refresh();
});

updateRecUI();
syncTime();
refresh();
setInterval(refresh, 1000);
setInterval(syncTime, 10000);