'use strict';
const $ = selector => document.querySelector(selector);
const api = '/burn3/api/accounts';
const params = new URLSearchParams(location.search);
const onAccount = ['/account/', '/burn3/account/'].includes(location.pathname);
const onHome = location.pathname === '/';
const onBurnout = location.pathname.startsWith('/burn3/');
const onNews = location.pathname === '/burn3/news/';
const onMods = location.pathname === '/burn3/mods/';
const onProfile = /^\/(?:burn3\/)?profiles?\/[^/]+\/$/.test(location.pathname);
const onReview = location.pathname === '/burn3/mods/review/';
const onOwner = ['/owner/', '/burn3/owner/'].includes(location.pathname);
const onEngine = location.pathname.startsWith('/cammie-engine/');
const deviceCode = /^[A-Fa-f0-9]{4}-[A-Fa-f0-9]{4}$/.test(params.get('device') || '') ? params.get('device').toUpperCase() : null;
let deviceApproved = false;
if (deviceCode && onAccount) {
  $('#game-signin').hidden = false;
  $('#game-signin-code').textContent = deviceCode;
}
let mode = params.get('mode') === 'register' ? 'register' : 'login';
let action = ['verify', 'reset'].includes(params.get('action')) ? params.get('action') : null;
let actionToken = new URLSearchParams(location.hash.slice(1)).get('token');
if (actionToken) history.replaceState(null, '', location.pathname + location.search);
let gameList = [];
let available = false;

function notice(message) { $('#notice-text').textContent = message; $('#notice').hidden = false; }
$('#notice-close').addEventListener('click', () => { $('#notice').hidden = true; });
async function fetchJson(url, options) {
  let response;
  try { response = await fetch(url, options); }
  catch { throw new Error('Could not reach the service. Check your connection and try again.'); }
  let result;
  try { result = await response.json(); } catch { /* Proxies may return an HTML error page. */ }
  const valid = result && typeof result === 'object' && !Array.isArray(result);
  if (!response.ok || !valid) {
    const messages = {
      429: 'Too many requests. Please wait a moment and try again.',
      413: 'The request is too large. Reduce its size and try again.',
      502: 'The service is temporarily unavailable. Please try again shortly.',
      503: 'The service is temporarily unavailable. Please try again shortly.',
      504: 'The service is temporarily unavailable. Please try again shortly.',
      401: 'Please sign in and try again.', 403: 'You do not have permission to do that.',
      404: 'This page or item could not be found.', 409: 'This item changed. Refresh the page and try again.',
    };
    const detail = valid && typeof result.error === 'string' && result.error.trim() && !result.error.trim().startsWith('<') ? result.error : null;
    const error = new Error(detail || messages[response.status] || (response.ok ?
      'The server returned a response that could not be read. Reload the page and try again.' : 'The request could not be completed. Please try again.'));
    error.status = response.status; throw error;
  }
  return result;
}
async function request(path, data) {
  return fetchJson(api + path, { method: data === undefined ? 'GET' : 'POST',
    credentials: 'same-origin', headers: data === undefined ? {} : { 'Content-Type': 'application/json' },
    body: data === undefined ? undefined : JSON.stringify(data) });
}
function setMode(next) {
  mode = next;
  if (deviceCode && !deviceApproved) {
    $('#game-signin-approve').hidden = true;
    $('#game-signin-help').textContent = 'Sign in below, then approve this game connection.';
  }
  for (const id of ['login-form', 'register-form', 'request-form', 'confirm-form', 'profile-view']) $('#' + id).hidden = true;
  $('#auth-tabs').hidden = false;
  document.querySelectorAll('[data-mode]').forEach(button => button.classList.toggle('active', button.dataset.mode === mode));
  if (mode === 'login' || mode === 'register') $('#' + mode + '-form').hidden = false;
  else if (mode === 'confirm') {
    $('#auth-tabs').hidden = true;
    $('#confirm-form').hidden = false;
    $('#confirm-heading').textContent = action === 'reset' ? 'SET A NEW PASSWORD' : 'VERIFY EMAIL';
    $('#confirm-description').textContent = action === 'reset' ? 'Choose a new password for your shared uwucammie.com account.' : 'Confirm your address to activate your shared account.';
    $('#new-password-label').hidden = action !== 'reset';
    $('#new-password-label input').required = action === 'reset';
    $('#new-password-label input').disabled = action !== 'reset';
    $('#confirm-button').textContent = action === 'reset' ? 'CHANGE PASSWORD →' : 'VERIFY EMAIL →';
  } else {
    $('#request-form').hidden = false;
    $('#request-heading').textContent = mode === 'verify' ? 'RESEND VERIFICATION' : 'RESET PASSWORD';
    $('#request-description').textContent = mode === 'verify' ? 'Another link to verify your address will be sent.' : 'A link will be sent to your registered email address.';
  }
}
document.querySelectorAll('[data-mode]').forEach(button => button.addEventListener('click', () => setMode(button.dataset.mode)));
function showProfile(account) {
  for (const id of ['auth-tabs', 'login-form', 'register-form', 'request-form', 'confirm-form']) $('#' + id).hidden = true;
  $('#profile-view').hidden = false;
  $('#profile-name').textContent = account.name;
  $('#profile-email').textContent = account.email;
  $('#profile-form [name=name]').value = account.name;
  siteNav.setAccount(account);
  const publicLink = /^[A-Za-z0-9_-]{1,128}$/.test(account.id || '') ? '/profiles/' + encodeURIComponent(account.id) + '/' : null;
  $('#account-public-profile').hidden = !publicLink;
  if (publicLink) $('#account-public-profile').href = publicLink;
  $('#account-badges').replaceChildren();
  for (const role of ['owner', 'moderator']) if (account.badges?.includes(role)) {
    const badge = document.createElement('span'); badge.className = 'badge badge-' + role;
    badge.textContent = role === 'owner' ? 'Owner' : 'Moderator'; $('#account-badges').append(badge);
  }
  if (deviceCode && !deviceApproved) {
    $('#game-signin-help').textContent = 'Continue as ' + account.name + '?';
    $('#game-signin-approve').hidden = false;
  }
}
$('#game-signin-approve').addEventListener('click', async () => {
  const button = $('#game-signin-approve'); button.disabled = true;
  try {
    const result = await fetchJson('/burn3/api/game-auth/approve', { method: 'POST', credentials: 'same-origin',
      headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ code: deviceCode }) });
    $('#game-signin-help').textContent = result.message;
    deviceApproved = true;
    button.hidden = true;
    history.replaceState(null, '', location.pathname);
    notice(result.message);
  } catch (error) { notice(error.message); }
  finally { button.disabled = false; }
});
function bindForm(id, handler) {
  $(id).addEventListener('submit', async event => {
    event.preventDefault();
    const form = event.currentTarget;
    const button = form.querySelector('[type=submit]');
    button.disabled = true;
    try { await handler(Object.fromEntries(new FormData(form)), form); }
    catch (error) { notice(error.message); }
    finally { button.disabled = false; }
  });
}
bindForm('#login-form', async (data, form) => { const result = await request('/login', data); form.reset(); showProfile(result.account); });
bindForm('#register-form', async (data, form) => { const result = await request('/register', data); form.reset(); notice(result.message); setMode('login'); });
bindForm('#request-form', async (data, form) => { const result = await request('/request/' + mode, data); form.reset(); notice(result.message); });
bindForm('#confirm-form', async (data, form) => {
  if (!actionToken) throw new Error('No valid email link found. Request a new email.');
  const result = await request('/confirm/' + action, { ...data, token: actionToken });
  actionToken = null; form.reset(); history.replaceState(null, '', location.pathname); setMode('login'); notice(result.message);
});
bindForm('#profile-form', async data => { const result = await request('/profile', data); showProfile(result.account); notice(result.message); });
function clearIdentity() { siteNav.setAccount(null); $('#account-public-profile').hidden = true; $('#account-badges').replaceChildren(); $('#session-list').replaceChildren(); $('#sessions-details').open = false; }
bindForm('#password-form', async (data, form) => { const result = await request('/password', data); form.reset(); setMode('login'); clearIdentity(); notice(result.message); });
$('#logout').addEventListener('click', async () => { try { await request('/logout', {}); setMode('login'); clearIdentity(); } catch (error) { notice(error.message); } });
const projectNames = { burn3: 'Burn 3', 'cammie-engine': 'Cammie Engine', 'comet-crash': 'Comet Crash', 'metroid-fusion': 'Metroid Fusion PC' };
function relativeTime(seconds) {
  const elapsed = Math.max(0, Date.now() / 1000 - seconds);
  if (elapsed < 120) return 'just now';
  const [unit, size] = [['day', 86400], ['hour', 3600], ['minute', 60]].find(([, size]) => elapsed >= size);
  return new Intl.RelativeTimeFormat(undefined, { numeric: 'auto' }).format(-Math.floor(elapsed / size), unit);
}
function drawSessions(list) {
  const rows = $('#session-list'); rows.replaceChildren();
  for (const session of list) {
    const item = document.createElement('li'); item.className = 'session';
    const info = document.createElement('div'); info.className = 'session-info';
    const name = document.createElement('strong'); name.textContent = session.label; info.append(name);
    if (session.current) { const mark = document.createElement('span'); mark.className = 'badge'; mark.textContent = 'This browser'; info.append(mark); }
    const lines = [session.kind === 'game' ? 'Game: ' + (projectNames[session.project] || session.project) : 'Website',
      'Signed in ' + new Date(session.created * 1000).toLocaleDateString(undefined, { dateStyle: 'medium' }),
      'Last active ' + (session.current ? 'now' : relativeTime(session.last_seen))];
    for (const line of lines) { const small = document.createElement('small'); small.textContent = line; info.append(small); }
    const revoke = document.createElement('button'); revoke.type = 'button'; revoke.className = 'quiet session-revoke'; revoke.textContent = 'Revoke';
    revoke.setAttribute('aria-label', 'Revoke ' + session.label + (session.current ? ' (this browser)' : ''));
    revoke.addEventListener('click', () => revokeSession(session, revoke));
    item.append(info, revoke); rows.append(item);
  }
  $('#sessions-revoke-others').hidden = list.length < 2;
}
async function loadSessions() {
  $('#sessions-status').textContent = 'Loading sessions...';
  try { drawSessions((await request('/sessions')).sessions); $('#sessions-status').textContent = ''; }
  catch (error) { $('#sessions-status').textContent = error.message; }
}
async function revokeSession(session, button) {
  button.disabled = true;
  try {
    const result = await request('/sessions/revoke', { id: session.id });
    if (result.current) { setMode('login'); clearIdentity(); notice(result.message); return; }
    notice(result.message); await loadSessions();
  } catch (error) { notice(error.message); }
  finally { button.disabled = false; }
}
$('#sessions-details').addEventListener('toggle', () => { if ($('#sessions-details').open) loadSessions(); });
$('#sessions-revoke-others').addEventListener('click', async event => {
  if (!confirm('Sign out every other session, including games? You will stay signed in here.')) return;
  const button = event.currentTarget; button.disabled = true;
  try { const result = await request('/sessions/revoke-others', {}); notice(result.message); await loadSessions(); }
  catch (error) { notice(error.message); }
  finally { button.disabled = false; }
});

function gameParticipants(game) {
  return game.participant_count ?? game.players + (game.ai_count ?? 0);
}
function drawGames() {
  const rows = $('#game-rows');
  rows.replaceChildren();
  const visible = gameList.filter(game => !$('#open-only').checked || (!game.started && gameParticipants(game) < game.capacity));
  for (const game of visible) {
    const tr = document.createElement('tr');
    const name = document.createElement('td'); name.textContent = game.name;
    const tag = document.createElement('small'); tag.textContent = game.locked ? 'Password protected' : 'Public game'; name.append(tag);
    const mods = document.createElement('small'); mods.textContent = game.mod_manifest?.length ? game.mod_manifest.length + ' installed mods' : 'Unmodded or legacy client'; name.append(mods);
    if (game.mod_manifest?.length) {
      const list = document.createElement('details'); const summary = document.createElement('summary'); summary.textContent = 'Mod configuration'; list.append(summary);
      for (const mod of game.mod_manifest) { const line = document.createElement('p'); line.textContent = mod.id + (mod.enabled ? ' · enabled' : ' · disabled') + (mod.revision ? ' · ' + mod.revision.slice(0, 12) : ' · local mod'); list.append(line); }
      name.append(list);
    }
    const details = document.createElement('td'); details.textContent = game.mode === 'original' ? 'Chosen in game' : game.mode.replaceAll('_', ' ');
    const track = document.createElement('small'); track.textContent = game.track || 'Selected in game'; details.append(track);
    const players = document.createElement('td'); players.textContent = gameParticipants(game) + ' / ' + game.capacity;
    if (game.ai_count) {
      const composition = document.createElement('small');
      composition.textContent = game.players + (game.players === 1 ? ' player' : ' players') + ' · ' + game.ai_count + ' AI';
      players.append(composition);
    }
    const status = document.createElement('td'); const label = document.createElement('span'); label.className = 'game-state' + (game.started ? ' started' : ''); label.textContent = game.started ? 'Playing' : gameParticipants(game) >= game.capacity ? 'Full' : 'In lobby'; status.append(label);
    tr.append(name, details, players, status); rows.append(tr);
  }
  $('#empty-games').hidden = visible.length > 0;
  $('#empty-games h3').textContent = !available ? 'Temporarily unavailable' : gameList.length ? 'No open games' : 'No games right now';
  $('#empty-games p').textContent = !available ? 'The game directory is temporarily unavailable. Try again shortly.' : gameList.length ? 'Uncheck “Open games only” to see all rooms.' : 'No games are being hosted right now. Start one from the Online menu in game.';
}
async function refreshGames() {
  const button = $('#refresh'); button.disabled = true;
  try {
    const result = await fetchJson('/burn3/api/games', { cache: 'no-store' }); available = result.online; gameList = result.games;
    $('#player-count').textContent = available ? result.players : '-';
    $('#game-count').textContent = available ? gameList.length : '-';
    $('#service-status').textContent = available ? 'Online' : 'Temporarily unavailable';
    $('#service-detail').textContent = available ? '' : 'Trying again shortly';
  } catch (error) {
    available = false; gameList = []; $('#player-count').textContent = '-'; $('#game-count').textContent = '-';
    $('#service-status').textContent = 'Temporarily unavailable'; $('#service-detail').textContent = error.message;
  } finally {
    $('#service-light').className = 'status-light ' + (available ? 'online' : 'offline');
    drawGames(); button.disabled = false;
  }
}
$('#refresh').addEventListener('click', refreshGames);
$('#open-only').addEventListener('change', drawGames);
$('#home-view').hidden = !onHome;
$('#engine-view').hidden = !onEngine;
$('#games-view').hidden = onAccount || onHome || onEngine || onNews || onMods || onProfile || onReview || onOwner;
$('#mods-view').hidden = !onMods;
$('#public-profile-view').hidden = !onProfile;
$('#mod-review-view').hidden = !onReview;
$('#owner-view').hidden = !onOwner;
$('#news-view').hidden = !onNews;
$('#account-view').hidden = !onAccount;
document.title = onHome ? 'Cammie / uwucammie' : onOwner ? 'Owner dashboard • Cammie' : onAccount ? 'Your account • Cammie' : onEngine ? 'Cammie Engine • Cammie' : 'Burn 3: Burnout 3 Takedown (PS2) PC Recomp';
if (onNews) {
  document.title = 'Burn 3 news: Burnout 3 Takedown PC Recomp releases';
  fetchJson('/burn3/api/news', { cache: 'no-store' }).then(result => {
    const notes = $('#release-notes'); notes.replaceChildren();
    for (const release of result.releases) {
      const article = document.createElement('article'); article.className = 'release-note';
      const heading = document.createElement('h2'); heading.textContent = 'v' + release.version;
      const text = document.createElement('p'); text.textContent = release.text;
      article.append(heading, text); notes.append(article);
    }
  }).catch(error => { $('#release-notes').textContent = error.message; });
}
setMode(action && actionToken ? 'confirm' : mode);
if (!actionToken) siteNav.me.then(account => { if (account) showProfile(account); });
if (!onAccount && !onHome && !onEngine && !onNews && !onMods && !onProfile && !onReview && !onOwner) { refreshGames(); setInterval(() => { if (!document.hidden) refreshGames(); }, 15000); }

// "How native is it?": how much of the game is native PC code, from /burn3/assets/progress.json (counts only).
const progressKinds = [['native', 'Native'], ['recompiled', 'Recompiled'], ['interpreted', 'Interpreted']];
const progressMeasures = [
  ['run', 'While playing', 'How much of the game’s work each kind of code does during play.', n => (n / 1e9).toFixed(1) + ' billion instructions'],
  ['functions', 'Functions', 'The game’s code is made of functions. This is how many have been rewritten.', n => n.toLocaleString('en-US') + ' functions'],
];
function progressShare(part, total, digits) {
  const share = 100 * part / total;
  if (digits === 0) return (share > 99 && part < total ? 99 : share < 1 && part > 0 ? 1 : Math.round(share)) + '%';
  return share.toFixed(1) + '%';
}
function progressDate(text, year) {
  const date = new Date(text + 'T00:00:00Z');
  return date.toLocaleDateString('en-GB', { day: 'numeric', month: year ? 'long' : 'short', year: year ? 'numeric' : undefined, timeZone: 'UTC' });
}
function progressElement(tag, className, text) {
  const element = document.createElement(tag);
  if (className) element.className = className;
  if (text !== undefined) element.textContent = text;
  return element;
}
function drawProgress(data) {
  const rows = $('#progress-rows');
  rows.replaceChildren();
  for (const [key, title, note, amount] of progressMeasures) {
    const measure = data[key];
    if (!measure || !measure.total) continue;
    const row = progressElement('div', 'progress-row');
    const head = progressElement('h3', '', title);
    const bar = progressElement('div', 'progress-bar'); bar.setAttribute('role', 'list'); bar.setAttribute('aria-label', title);
    const tip = progressElement('div', 'progress-tip'); tip.hidden = true;
    const key_line = progressElement('ul', 'progress-key');
    for (const [kind, name] of progressKinds) {
      const value = measure[kind] || 0;
      if (!value) continue;
      const text = name + ': ' + progressShare(value, measure.total) + ', ' + amount(value);
      const segment = progressElement('span', 'progress-segment ' + kind);
      segment.style.flexGrow = String(value / measure.total); segment.tabIndex = 0;
      segment.setAttribute('role', 'listitem'); segment.setAttribute('aria-label', text);
      const show = () => {
        tip.replaceChildren(progressElement('i', 'progress-dot ' + kind), progressElement('strong', '', name + ' ' + progressShare(value, measure.total)), progressElement('span', '', amount(value)));
        tip.hidden = false;
        const middle = segment.offsetLeft + segment.offsetWidth / 2, half = tip.offsetWidth / 2;
        tip.style.left = Math.min(Math.max(middle, half), Math.max(half, bar.offsetWidth - half)) + 'px';
      };
      const hide = () => { tip.hidden = true; };
      segment.addEventListener('pointerenter', show); segment.addEventListener('focus', show);
      segment.addEventListener('pointerleave', hide); segment.addEventListener('blur', hide);
      bar.append(segment);
      const item = progressElement('li');
      item.append(progressElement('i', 'progress-dot ' + kind), name + ' ', progressElement('b', '', progressShare(value, measure.total)));
      key_line.append(item);
    }
    const plot = progressElement('div', 'progress-plot'); plot.append(bar, tip);
    row.append(head, plot, key_line, progressElement('p', 'progress-note', note));
    rows.append(row);
  }
  if (!rows.children.length) return;
  const functions = data.functions, run = data.run;
  // The figures themselves are in the rows below; this line only says what they add up to, when it is true.
  const summary = $('#progress-summary');
  summary.textContent = 'The rewritten functions are a small part of the code, but they already do most of the work while you play.';
  summary.hidden = !(functions && run && run.native * 2 > run.total && functions.native * 4 < functions.total);
  $('#progress-build').textContent = data.label + (data.date ? ', ' + progressDate(data.date, true) : '');
  const history = (data.history || []).filter(point => point.natives > 0);
  const list = $('#progress-history-list'); list.replaceChildren();
  const most = Math.max(1, ...history.map(point => point.natives));
  for (const point of history) {
    const item = progressElement('li');
    const column = progressElement('span', 'progress-column'); column.style.height = Math.max(4, Math.round(56 * point.natives / most)) + 'px';
    item.append(progressElement('strong', '', point.natives.toLocaleString('en-US')), column, progressElement('time', '', progressDate(point.date, false)));
    item.lastChild.dateTime = point.date;
    list.append(item);
  }
  $('#progress-history').hidden = history.length < 2;
  $('#progress-method').textContent = '“While playing” counts the PS2 instructions each kind of code accounts for over an automated run through every event type, '
    + (run ? (run.total / 1e9).toFixed(0) + ' billion in all. ' : '')
    + 'Every function has a recompiled version; the interpreted share is the work the game still hands to the interpreter as it runs. '
    + (data.registered_natives ? data.registered_natives.toLocaleString('en-US') + ' native routines are in this build'
      + (functions ? ': ' + functions.native.toLocaleString('en-US') + ' replace a whole function and the rest replace part of one.' : '.') : '');
  $('#native-progress').hidden = false;
}
if (!$('#games-view').hidden) fetchJson('/burn3/assets/progress.json', { cache: 'no-cache' }).then(drawProgress).catch(() => {});
