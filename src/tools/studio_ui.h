#pragma once
// The Halcyon Studio page, served by `engine studio`. Self-contained: no CDN or
// external files, so it works offline. It polls /api/state and draws everything.

namespace eng::studio::ui {

inline constexpr const char* Html = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Halcyon Studio</title>
<style>
:root{--bg:#f6f5f1;--panel:#fff;--fg:#1d1d1b;--muted:#6b6a66;--line:#e3e1da;--accent:#2f6fde;--ok:#1f8a4c;--warn:#b7791f;--bad:#c53030;--track:#ecebe6}
@media (prefers-color-scheme:dark){:root{--bg:#161615;--panel:#21211f;--fg:#eceae4;--muted:#a3a19a;--line:#34332f;--accent:#6a9bf0;--ok:#4cc17e;--warn:#e0a84a;--bad:#f07070;--track:#2c2b28}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}
header{display:flex;flex-wrap:wrap;gap:12px;align-items:center;padding:16px 24px;border-bottom:1px solid var(--line);background:var(--panel);position:sticky;top:0;z-index:5}
header h1{font-size:18px;margin:0 12px 0 0;font-weight:650}
.pill{padding:2px 10px;border-radius:99px;font-size:12px;font-weight:600;border:1px solid currentColor}
.pill.running{color:var(--accent)}.pill.finished{color:var(--ok)}.pill.error{color:var(--bad)}.pill.idle,.pill.stopping{color:var(--muted)}
.spacer{flex:1}
button{font:inherit;padding:7px 14px;border-radius:8px;border:1px solid var(--line);background:var(--panel);color:var(--fg);cursor:pointer}
button.primary{background:var(--accent);border-color:var(--accent);color:#fff;font-weight:600}
button:disabled{opacity:.45;cursor:default}
main{max-width:1240px;margin:0 auto;padding:20px 24px 60px;display:flex;flex-direction:column;gap:18px}
.card{background:var(--panel);border:1px solid var(--line);border-radius:12px;padding:16px 18px;min-width:0}
.card h2{font-size:15px;margin:0 0 10px;font-weight:650}
.muted{color:var(--muted)}.small{font-size:12px}
.grid2{display:grid;grid-template-columns:repeat(auto-fit,minmax(340px,1fr));gap:18px}
.tiles{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:12px}
.tile .v{font-size:24px;font-weight:650;font-variant-numeric:tabular-nums;white-space:nowrap}
.steps{display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:12px}
.step{border:1px solid var(--line);border-radius:10px;padding:12px;position:relative;border-top:4px solid var(--line)}
.step.running{border-top-color:var(--accent)}.step.done{border-top-color:var(--ok)}.step.failed{border-top-color:var(--bad)}.step.skipped{opacity:.6}
.step h3{margin:0;font-size:14px}.step .st{font-size:12px;font-weight:600;text-transform:uppercase;letter-spacing:.04em}
.step.running .st{color:var(--accent)}.step.done .st{color:var(--ok)}.step.failed .st{color:var(--bad)}.step.pending .st,.step.skipped .st{color:var(--muted)}
.bar{height:8px;background:var(--track);border-radius:99px;overflow:hidden;margin:8px 0 6px}.bar>i{display:block;height:100%;background:var(--accent);transition:width .6s}
.step.done .bar>i{background:var(--ok)}
.wdl{display:flex;height:22px;border-radius:6px;overflow:hidden;margin:8px 0;background:var(--track)}
.wdl>i{display:block;height:100%}
.legend{display:flex;gap:14px;font-size:12px;color:var(--muted)}.sw{display:inline-block;width:10px;height:10px;border-radius:2px;margin-right:4px;vertical-align:-1px}
table{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}
th,td{text-align:left;padding:6px 8px;border-bottom:1px solid var(--line);white-space:nowrap}
th{font-size:12px;color:var(--muted);font-weight:600}td.n,th.n{text-align:right}
.tablewrap{overflow-x:auto}
.kept{color:var(--ok);font-weight:600}.disc{color:var(--muted)}
pre.log{margin:0;max-height:300px;overflow:auto;font:12px/1.5 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;background:var(--bg);border:1px solid var(--line);border-radius:8px;padding:10px;white-space:pre-wrap;word-break:break-all}
form .fields{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:12px 18px}
label{display:flex;flex-direction:column;gap:4px;font-size:12px;color:var(--muted)}
label.chk{flex-direction:row;align-items:center;gap:8px;color:var(--fg);font-size:13px}
input,select{font:inherit;color:var(--fg);background:var(--bg);border:1px solid var(--line);border-radius:7px;padding:6px 8px}
fieldset{border:none;padding:0;margin:0 0 16px}legend{font-weight:650;font-size:13px;margin-bottom:8px;padding:0}
svg text{fill:var(--muted);font-size:11px}
.toasts{position:fixed;right:18px;bottom:18px;display:flex;flex-direction:column;gap:8px;z-index:9}
.toast{background:var(--panel);border:1px solid var(--line);border-left:4px solid var(--accent);border-radius:8px;padding:10px 14px;box-shadow:0 6px 24px rgba(0,0,0,.15);max-width:380px}
.toast.done{border-left-color:var(--ok)}.toast.warn{border-left-color:var(--warn)}.toast.error{border-left-color:var(--bad)}
.how ol{margin:6px 0 0;padding-left:20px}.how li{margin:3px 0}
details summary{cursor:pointer;font-weight:650}
</style>
</head>
<body>
<header>
  <h1>Halcyon Studio</h1>
  <span id="status" class="pill idle">idle</span>
  <span id="roundLabel" class="muted"></span>
  <span class="spacer"></span>
  <button id="notifyBtn" title="Get a desktop notification when a step or round finishes">Enable notifications</button>
  <button id="stopBtn">Stop</button>
  <button id="startBtn" class="primary">Start training</button>
</header>
<main>
  <section class="tiles" id="tiles"></section>

  <section class="card">
    <h2>Current round</h2>
    <div class="steps" id="steps"></div>
    <p class="small muted" id="stepNote" style="margin:10px 0 0"></p>
  </section>

  <div class="grid2">
    <section class="card">
      <h2>Training loss <span class="muted small" id="trainSub"></span></h2>
      <div class="legend"><span><i class="sw" style="background:var(--muted)"></i>training</span><span><i class="sw" style="background:var(--accent)"></i>validation</span></div>
      <div id="lossChart"></div>
      <p class="small muted" style="margin:6px 0 0">Lower is better. If validation loss rises while training loss falls, the net is memorising: more data helps more than more epochs.</p>
    </section>
    <section class="card">
      <h2>Match: new net vs current best</h2>
      <div id="matchBox"></div>
    </section>
  </div>

  <section class="card">
    <h2>Progress across rounds</h2>
    <div id="eloChart"></div>
    <div class="tablewrap"><table id="histTable"></table></div>
  </section>

  <section class="card">
    <form id="settings">
    <details id="settingsBox">
      <summary>Settings</summary>
      <p class="small muted">Saved in the run directory. Change them while training is stopped; they apply from the next step.</p>
      <fieldset><legend>Machine</legend><div class="fields">
        <label>CPU threads to use<input name="threads" type="number" min="1"></label>
        <label>Rounds to run (0 = until stopped)<input name="rounds" type="number" min="0"></label>
      </div></fieldset>
      <fieldset><legend>Base data (optional, strongly recommended)</legend><div class="fields">
        <label>Existing data file (.bin)<input name="baseData" placeholder="e.g. /data/lichess.bin"></label>
        <label class="chk"><input name="fetchLichess" type="checkbox"> Download lichess evaluations if no file is set (one time, about 30-60 min)</label>
        <label>Minimum Stockfish depth<input name="minDepth" type="number" min="1"></label>
      </div></fieldset>
      <fieldset><legend>1. Self-play</legend><div class="fields">
        <label>Games per round<input name="games" type="number" min="10"></label>
        <label>Nodes per move<input name="nodes" type="number" min="100"></label>
      </div></fieldset>
      <fieldset><legend>2. Training</legend><div class="fields">
        <label>Epochs<input name="epochs" type="number" min="1"></label>
        <label>Learning rate<input name="lr"></label>
        <label>Game-result weight (0-1)<input name="wdl"></label>
        <label>King buckets<select name="buckets"><option>16</option><option>4</option><option>1</option></select></label>
        <label>Batch size<input name="batch" type="number"></label>
        <label>Max positions (0 = all)<input name="maxPositions" type="number" min="0"></label>
      </div></fieldset>
      <fieldset><legend>3. Match</legend><div class="fields">
        <label>Time control (seconds + increment)<input name="tc"></label>
        <label>Max games<input name="maxGames" type="number" min="2"></label>
        <label>Gain to detect (Elo)<input name="elo1"></label>
        <label>If undecided at max games<select name="undecided"><option value="keep-if-ahead">keep the net if it is ahead</option><option value="discard">discard it</option></select></label>
        <label>Opening book<input name="book"></label>
      </div></fieldset>
      <button type="submit">Save settings</button> <span class="small muted" id="saved"></span>
    </details>
    </form>
  </section>

  <section class="card how">
    <details>
      <summary>How the loop works</summary>
      <ol>
        <li><b>Base data</b>: optional positions scored by Stockfish (for example the lichess database) that every round trains on.</li>
        <li><b>Self-play</b>: the current best net plays itself; every quiet position is saved with its score and the game result.</li>
        <li><b>Train</b>: a new net learns from the base data plus all self-play so far.</li>
        <li><b>Match</b>: the new net plays the current best in pairs of games from the same opening, colours swapped. An SPRT stops as soon as the result is statistically clear.</li>
        <li><b>Decide</b>: if the new net is stronger it becomes the best net (<code>best.nnue</code> in the run directory) and the next round's self-play uses it; otherwise it is discarded.</li>
      </ol>
      <p class="small muted">Stopping is safe: finished steps are kept and pressing Start resumes the same round. To build the engine with the best net, copy <code>best.nnue</code> to <code>nets/default.nnue</code> and rebuild.</p>
    </details>
  </section>

  <section class="card">
    <h2>Log</h2>
    <pre class="log" id="log"></pre>
  </section>
</main>
<div class="toasts" id="toasts"></div>
<script>
const $ = (id) => document.getElementById(id);
const escH = (s) => String(s).replace(/[&<>"]/g, (c) => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
const fmtInt = (n) => Math.round(n).toLocaleString();
const fmtPos = (n) => n >= 1e6 ? (n / 1e6).toFixed(2) + "M" : n >= 1e3 ? (n / 1e3).toFixed(1) + "k" : String(Math.round(n));
const fmtSigned = (v, d = 1) => (v > 0 ? '+' : '') + v.toFixed(d);
function dur(s) {
  if (!isFinite(s) || s < 0) return '';
  s = Math.round(s);
  const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), x = s % 60;
  return h ? `${h}h ${m}m` : m ? `${m}m ${x}s` : `${x}s`;
}
const STEP_NAMES = {base: 'Base data', data: '1. Self-play', train: '2. Train', match: '3. Match', decide: '4. Keep or discard'};
let S = null, formFilled = false, lastEvent = Number(localStorage.getItem('halcyonLastEvent') || 0), firstPoll = true;

async function api(path, body) {
  const opt = body === undefined ? {} : {method: 'POST', headers: {'Content-Type': 'application/json', 'X-Studio': '1'}, body: JSON.stringify(body)};
  const r = await fetch(path, opt);
  if (!r.ok) throw new Error(r.status);
  return r.json();
}

function readForm() {
  const f = $('settings'), o = {};
  for (const el of f.elements) {
    if (!el.name) continue;
    if (el.type === 'checkbox') o[el.name] = el.checked;
    else if (el.type === 'number') o[el.name] = Number(el.value);
    else o[el.name] = el.value;
  }
  return o;
}
function fillForm(st) {
  const f = $('settings');
  for (const el of f.elements) {
    if (!el.name || !(el.name in st)) continue;
    if (el.type === 'checkbox') el.checked = !!st[el.name];
    else el.value = st[el.name];
  }
  formFilled = true;
}

function toast(level, text) {
  const t = document.createElement('div');
  t.className = 'toast ' + level;
  t.textContent = text;
  $('toasts').appendChild(t);
  setTimeout(() => t.remove(), 9000);
}
function notify(ev) {
  toast(ev.level, ev.text);
  if (ev.level === 'info') return;
  if ('Notification' in window && Notification.permission === 'granted') new Notification('Halcyon Studio', {body: ev.text});
}

function tiles() {
  const h = S.history, kept = h.filter((r) => r.accepted);
  const gain = kept.reduce((a, r) => a + r.elo, 0);
  const totalPos = h.length ? h[h.length - 1].totalPositions : 0;
  const items = [
    ['Rounds finished', fmtInt(h.length), `${kept.length} kept, ${h.length - kept.length} discarded`],
    ['Estimated gain', kept.length ? fmtSigned(gain) + ' Elo' : '—', 'sum of kept rounds vs the starting net'],
    ['Training positions', totalPos ? fmtPos(totalPos) : '—', 'used by the latest round'],
    ['Running for', S.status === 'running' ? dur(S.now - S.loopStartedAt) : '—', S.status === 'running' ? 'since Start was pressed' : 'not running'],
    ['Machine', S.machine.cores + ' threads', S.machine.simd + ' kernels'],
    ['Current best net', S.machine.hasBest ? 'best.nnue' : 'built-in net', S.machine.hasBest ? 'from a kept round' : 'no round kept yet'],
  ];
  $('tiles').innerHTML = items.map(([l, v, s]) => `<div class="card tile"><div class="small muted">${l}</div><div class="v">${escH(v)}</div><div class="small muted">${escH(s)}</div></div>`).join('');
}

function steps() {
  const show = S.steps.filter((s) => s.key !== 'base' || s.status !== 'pending' || S.settings.baseData || S.settings.fetchLichess);
  $('steps').innerHTML = show.map((s) => {
    let time = '';
    if (s.status === 'running' && s.startedAt) {
      const el = S.now - s.startedAt;
      const eta = s.progress > 0.02 ? el / s.progress - el : NaN;
      time = `${dur(el)} elapsed` + (isFinite(eta) ? ` · about ${dur(eta)} left` : '');
    } else if (s.status === 'done' && s.startedAt && s.finishedAt) time = `took ${dur(s.finishedAt - s.startedAt)}`;
    const label = s.status === 'running' ? `running · ${Math.round(s.progress * 100)}%` : s.status;
    return `<div class="step ${s.status}"><div class="st">${label}</div><h3>${STEP_NAMES[s.key]}</h3>
      <div class="bar"><i style="width:${(s.progress * 100).toFixed(1)}%"></i></div>
      <div class="small">${escH(s.detail || '')}</div><div class="small muted">${time}</div></div>`;
  }).join('');
  const notes = {
    idle: S.history.length ? 'Stopped. Press Start training to continue from where it left off.' : 'Press Start training to begin. Check the settings first: base data makes the first rounds far more useful.',
    running: 'Training is running. You can close this page; the work continues in the terminal window.',
    stopping: 'Stopping the current step...',
    finished: 'All requested rounds are done.',
    error: 'A step failed. See the log below, fix the cause, then press Start training to retry.',
  };
  $('stepNote').textContent = notes[S.status] || '';
}

function lineChart(el, series, opts) {
  const W = Math.max(300, el.clientWidth || 500), H = 220, m = {t: 10, r: 14, b: 28, l: 58};
  const pts = series.flatMap((s) => s.points);
  if (!pts.length) { el.innerHTML = `<p class="small muted">${opts.empty}</p>`; return; }
  const xs = pts.map((p) => p[0]), ys = pts.map((p) => p[1]);
  let x0 = Math.min(...xs), x1 = Math.max(...xs); if (x0 === x1) { x0 -= 1; x1 += 1; }
  let y0 = Math.min(...ys), y1 = Math.max(...ys);
  if (opts.zero) { y0 = Math.min(0, y0); y1 = Math.max(0, y1); }
  if (opts.minSpan && y1 - y0 < opts.minSpan) { const c = (y0 + y1) / 2; y0 = c - opts.minSpan / 2; y1 = c + opts.minSpan / 2; }
  else { const pad = (y1 - y0) * 0.08 || Math.abs(y1) * 0.05 || 1; y0 -= pad; y1 += pad; }
  const X = (v) => m.l + (v - x0) / (x1 - x0) * (W - m.l - m.r), Y = (v) => H - m.b - (v - y0) / (y1 - y0) * (H - m.t - m.b);
  let g = '';
  for (let i = 0; i <= 4; i++) {
    const v = y0 + (y1 - y0) * i / 4;
    g += `<line x1="${m.l}" x2="${W - m.r}" y1="${Y(v)}" y2="${Y(v)}" stroke="var(--line)"/><text x="${m.l - 6}" y="${Y(v) + 4}" text-anchor="end">${opts.fy(v)}</text>`;
  }
  const xt = [...new Set(xs)].sort((a, b) => a - b), step = Math.ceil(xt.length / 10);
  xt.forEach((v, i) => { if (i % step === 0) g += `<text x="${X(v)}" y="${H - 8}" text-anchor="middle">${v}</text>`; });
  if (opts.zero) g += `<line x1="${m.l}" x2="${W - m.r}" y1="${Y(0)}" y2="${Y(0)}" stroke="var(--muted)" stroke-dasharray="3 3"/>`;
  for (const s of series) {
    if (!s.points.length) continue;
    g += `<polyline fill="none" stroke="${s.color}" stroke-width="2" points="${s.points.map((p) => X(p[0]) + ',' + Y(p[1])).join(' ')}"/>`;
    g += s.points.map((p) => `<circle cx="${X(p[0])}" cy="${Y(p[1])}" r="3.5" fill="${s.color}"><title>${escH(s.name)} ${opts.xl} ${p[0]}: ${opts.fy(p[1])}</title></circle>`).join('');
  }
  el.innerHTML = `<svg width="100%" viewBox="0 0 ${W} ${H}" role="img" aria-label="${escH(opts.label)}">${g}</svg>`;
}

function lossChart() {
  const h = S.train.history.filter((e) => e.epoch > 0);
  $('trainSub').textContent = S.train.epochs ? `round ${S.round} · epoch ${S.train.epoch || 0} of ${S.train.epochs}` + (S.train.rate ? ` · ${fmtInt(S.train.rate)} positions/s` : '') : '';
  lineChart($('lossChart'), [
    {name: 'training', color: 'var(--muted)', points: h.map((e) => [e.epoch, e.train])},
    {name: 'validation', color: 'var(--accent)', points: h.map((e) => [e.epoch, e.val])},
  ], {empty: 'No epochs finished yet in this round.', fy: (v) => v.toFixed(4), xl: 'epoch', label: 'Training and validation loss per epoch'});
}

function matchBox() {
  const m = S.match;
  if (!m.games) { $('matchBox').innerHTML = '<p class="small muted">No games played yet in this round.</p>'; return; }
  const g = m.games, pw = m.wins / g * 100, pd = m.draws / g * 100, pl = m.losses / g * 100;
  const span = m.upper - m.lower, pos = Math.min(100, Math.max(0, (m.llr - m.lower) / span * 100));
  const verdicts = {running: 'still playing', H1: 'stronger: will be kept', H0: 'not stronger: will be discarded', undecided: 'no clear result at max games', stopped: 'stopped', error: 'error'};
  $('matchBox').innerHTML = `
    <div class="tiles">
      <div><div class="small muted">Games</div><div class="v" style="font-size:22px;font-weight:650">${fmtInt(g)}</div></div>
      <div><div class="small muted">Elo difference</div><div style="font-size:22px;font-weight:650">${fmtSigned(m.elo)} <span class="small muted">± ${m.eloError.toFixed(1)}</span></div></div>
      <div><div class="small muted">Result</div><div style="font-size:15px;font-weight:650;margin-top:4px">${verdicts[m.verdict] || m.verdict}</div></div>
    </div>
    <div class="wdl" title="Wins ${m.wins}, draws ${m.draws}, losses ${m.losses}"><i style="width:${pw}%;background:var(--ok)"></i><i style="width:${pd}%;background:var(--muted);opacity:.5"></i><i style="width:${pl}%;background:var(--bad)"></i></div>
    <div class="legend"><span><i class="sw" style="background:var(--ok)"></i>${m.wins} wins</span><span><i class="sw" style="background:var(--muted);opacity:.5"></i>${m.draws} draws</span><span><i class="sw" style="background:var(--bad)"></i>${m.losses} losses</span>${m.timeLosses ? `<span>${m.timeLosses} on time</span>` : ''}</div>
    <div style="margin-top:14px" class="small muted">SPRT confidence (LLR ${m.llr.toFixed(2)}): reject at ${m.lower.toFixed(2)}, accept at ${m.upper.toFixed(2)}</div>
    <div style="position:relative;height:14px;margin-top:6px;border-radius:99px;background:linear-gradient(90deg,color-mix(in srgb,var(--bad) 35%,transparent),var(--track) 50%,color-mix(in srgb,var(--ok) 35%,transparent))">
      <div style="position:absolute;left:calc(${pos}% - 2px);top:-3px;width:4px;height:20px;border-radius:2px;background:var(--fg)"></div></div>
    <div class="legend" style="justify-content:space-between;margin-top:4px"><span>not stronger</span><span>stronger</span></div>`;
}

function history() {
  const h = S.history;
  let acc = 0;
  const pts = [[0, 0]];
  for (const r of h) { if (r.accepted) acc += r.elo; pts.push([r.round, acc]); }
  lineChart($('eloChart'), [{name: 'estimated gain', color: 'var(--accent)', points: h.length ? pts : []}],
    {empty: 'No rounds finished yet. Each finished round adds a point here.', fy: (v) => fmtSigned(v, 0), xl: 'round', zero: true, minSpan: 40, label: 'Estimated Elo gained over the starting net, by round'});
  if (!h.length) { $('histTable').innerHTML = ''; return; }
  $('histTable').innerHTML = '<tr><th>Round</th><th class="n">New positions</th><th class="n">Trained on</th><th class="n">Val. loss</th><th class="n">Games</th><th class="n">W / D / L</th><th class="n">Elo</th><th>Outcome</th><th>Finished</th></tr>' +
    h.slice().reverse().map((r) => `<tr><td>${r.round}</td><td class="n">${fmtInt(r.positions)}</td><td class="n">${fmtPos(r.totalPositions)}</td><td class="n">${r.valLoss ? r.valLoss.toFixed(6) : '—'}</td><td class="n">${fmtInt(r.games)}</td><td class="n">${r.wins} / ${r.draws} / ${r.losses}</td><td class="n">${fmtSigned(r.elo)} ± ${r.eloError.toFixed(1)}</td><td class="${r.accepted ? 'kept' : 'disc'}">${r.accepted ? 'kept' : 'discarded'} (${escH(r.verdict)})</td><td class="muted">${new Date(r.finishedAt * 1000).toLocaleString()}</td></tr>`).join('');
}

function render() {
  const busy = S.status === 'running' || S.status === 'stopping';
  const st = $('status');
  st.className = 'pill ' + S.status;
  st.textContent = S.status;
  $('roundLabel').textContent = busy ? `Round ${S.round}` : S.history.length ? `${S.history.length} round${S.history.length > 1 ? 's' : ''} done` : '';
  $('startBtn').disabled = busy;
  $('stopBtn').disabled = S.status !== 'running';
  $('startBtn').textContent = S.history.length || S.round ? 'Resume training' : 'Start training';
  for (const el of $('settings').elements) if (el.name) el.disabled = busy;
  if (!formFilled) fillForm(S.settings);
  document.title = (S.status === 'running' ? `▶ R${S.round} ` : '') + 'Halcyon Studio';
  tiles(); steps(); lossChart(); matchBox(); history();
  const log = $('log'), atBottom = log.scrollTop + log.clientHeight >= log.scrollHeight - 10;
  log.textContent = S.log.join('\n');
  if (atBottom) log.scrollTop = log.scrollHeight;
  for (const ev of S.events) {
    if (ev.id <= lastEvent) continue;
    if (!firstPoll) notify(ev);
    lastEvent = ev.id;
  }
  if (S.events.length && S.events[S.events.length - 1].id < lastEvent) lastEvent = S.events[S.events.length - 1].id; // studio restarted
  localStorage.setItem('halcyonLastEvent', lastEvent);
  firstPoll = false;
}

async function poll() {
  try { S = await api('/api/state'); render(); }
  catch (e) { $('status').className = 'pill error'; $('status').textContent = 'disconnected'; }
  setTimeout(poll, 1500);
}

$('startBtn').onclick = async () => { S = await api('/api/start', readForm()); render(); };
$('stopBtn').onclick = async () => { if (confirm('Stop training? The current step stops now; finished steps are kept and Start resumes this round.')) { S = await api('/api/stop', {}); render(); } };
$('settings').onsubmit = async (e) => { e.preventDefault(); S = await api('/api/settings', readForm()); fillForm(S.settings); $('saved').textContent = 'Saved.'; setTimeout(() => $('saved').textContent = '', 3000); };
const nb = $('notifyBtn');
if (!('Notification' in window) || !window.isSecureContext) nb.style.display = 'none';
else if (Notification.permission === 'granted') nb.style.display = 'none';
nb.onclick = async () => { const p = await Notification.requestPermission(); if (p === 'granted') { nb.style.display = 'none'; toast('done', 'Notifications on: you will be told when steps and rounds finish.'); } };
window.addEventListener('resize', () => S && render());
poll();
</script>
</body>
</html>
)HTML";

}  // namespace eng::studio::ui
