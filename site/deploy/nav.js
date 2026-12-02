'use strict';
// The one navigation bar for every page on uwucammie.com. A page only needs
//   <header class="topbar" id="site-header"></header>
//   <script src="/burn3/assets/nav.js"></script>
// straight after it. Add or rename a link here and every page follows, including the
// separately hosted Cammie Engine pages. Also owns the colour theme and the signed-in links.
(() => {
  const LINKS = `<a class="site-brand" href="/">UwUCammie</a><nav aria-label="Main navigation"><a href="/" id="home-nav">Home</a><details class="project-nav"><summary>Projects</summary><div class="project-menu"><a href="/burn3/" id="games-nav">Burn3 (Takedown)</a><a href="/cammie-engine/" id="engine-nav">Cammie Engine</a><a href="/cometcrash/" id="comet-nav">Comet Crash</a><a href="/metroid-fusion/" id="fusion-nav">Metroid Fusion PC</a></div></details><a href="/owner/" id="owner-nav" hidden>Dashboard</a><a href="/profiles/" id="my-profile-link" hidden>My profile</a><a href="/account/" class="account-link" id="account-link">Account</a><button id="theme-toggle" class="theme-toggle" type="button" aria-label="Switch colour theme">Light mode</button></nav>`;
  const $ = selector => document.querySelector(selector);
  const path = location.pathname;
  const onEngine = path.startsWith('/cammie-engine/');
  const onBurnout = path.startsWith('/burn3/');
  const onComet = path.startsWith('/cometcrash/');
  const onFusion = path.startsWith('/metroid-fusion/');
  const onAccount = ['/account/', '/burn3/account/'].includes(path);

  $('#site-header').innerHTML = LINKS;

  let preferred;
  try { preferred = localStorage.getItem('theme'); } catch {}
  function applyTheme(theme) {
    const dark = theme === 'dark';
    document.documentElement.dataset.theme = theme;
    const color = $('meta[name=theme-color]');
    if (color) color.setAttribute('content', dark ? '#17121e' : '#faf8fc');
    $('#theme-toggle').textContent = dark ? 'Light mode' : 'Dark mode';
    $('#theme-toggle').setAttribute('aria-label', 'Switch to ' + (dark ? 'light' : 'dark') + ' mode');
  }
  applyTheme(preferred === 'light' || preferred === 'dark' ? preferred : matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light');
  $('#theme-toggle').addEventListener('click', () => {
    const theme = document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark';
    applyTheme(theme); try { localStorage.setItem('theme', theme); } catch {}
  });

  $('#home-nav').classList.toggle('active', path === '/');
  $('#games-nav').classList.toggle('active', onBurnout && !onAccount);
  $('#engine-nav').classList.toggle('active', onEngine);
  $('#comet-nav').classList.toggle('active', onComet);
  $('#fusion-nav').classList.toggle('active', onFusion);
  $('#account-link').classList.toggle('active', onAccount);
  $('#account-link').href = onBurnout ? '/burn3/account/' : '/account/';

  // Shows who is signed in. site.js calls this again after a login, a profile edit or a sign out.
  function setAccount(account) {
    $('#account-link').textContent = account ? account.name : 'Account';
    $('#owner-nav').hidden = !account || !account.badges || !account.badges.includes('owner');
    const publicLink = account && /^[A-Za-z0-9_-]{1,128}$/.test(account.id || '') ? '/profiles/' + encodeURIComponent(account.id) + '/' : null;
    $('#my-profile-link').hidden = !publicLink;
    if (publicLink) $('#my-profile-link').href = publicLink;
  }
  setAccount(null);

  // One lookup per page, shared with site.js, which also needs the account.
  const me = fetch('/burn3/api/accounts/me', { credentials: 'same-origin' })
    .then(response => response.ok ? response.json() : null)
    .then(result => result && result.account ? result.account : null, () => null);
  me.then(account => { if (account) setAccount(account); });
  window.siteNav = { me, setAccount };
})();
