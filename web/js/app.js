import * as api from "./api.js";
import {
  state, on, saveConfig, setActiveAirport, roleIcao, activeRole,
  normalizeIcao, isValidIcao, ingestState, pushSnapshot, sampleAircraft,
  computePhase, categoryForPhase, formatCoord, formatDuration, formatNm,
  escapeHtml, ensureAirportData, loadAirportList
} from "./store.js";
import {
  t, setLang, phaseLabel, categoryLabel, CATEGORY_ORDER, CATEGORY_ICONS, onLangChange
} from "./i18n.js";
import {
  initCharts, renderAirportCharts, scrollToCategory, updateOwnship,
  isViewerOpen
} from "./charts.js";
import {
  initMaps, setView as setMapView, setAirport as setMapAirport,
  update as updateMaps, refreshFlightMarkers
} from "./maps.js";
import { openModal, toast, toastError } from "./ui.js";

const $ = (id) => document.getElementById(id);

let currentView = "charts";
let setupDialog = null;
let statsTimer = 0;
let lastUiAt = 0;
let lastStatusAt = 0;
let lastStatsAt = 0;
let lastAutoAirportAt = 0;
let lastPhase = "";
let autoPhaseTarget = "";
let autoPhaseDone = "";
let autoPhaseIcao = "";
let airportsPromise = null;
let menuOpen = false;
let libraryCheck = null;
let libraryPollTimer = 0;
let autoRescanAt = 0;

/* ------------------------------------------------------------------ */
/* boot                                                               */
/* ------------------------------------------------------------------ */

async function boot() {
  initCharts({
    openSettings: () => openSetup(),
    showAirport: () => switchView("airport")
  });
  initMaps({
    switchAirport: (icao) => {
      const value = normalizeIcao(icao);
      if (!value) return;
      switchView("charts");
      if (value === state.config.dep || value === state.config.arr) {
        setActiveAirport(value);
      } else {
        setActiveAirport(value);
      }
    }
  });

  setLang(state.config.lang);
  updateLangButton();
  bindUi();
  bindMenuActions();
  buildMenu();
  updateSideVersion();
  updateFlightUi();
  setConnection(state.connected);

  on("airport", (icao) => {
    state.activeIcao = icao || "";
    updateFlightUi();
    if (!icao) {
      renderAirportCharts("");
      return;
    }
    renderAirportCharts(icao);
    setMapAirport(icao);
    ensureAirportData(icao).catch(() => {});
  });
  on("charts-rendered", ({ data }) => {
    buildCategoryNav(data);
    updateAvailabilityUi();
    maybeAutoPhase();
    if (data && data.icao && Array.isArray(data.charts) && data.charts.length === 0) {
      maybeAutoRescanEmptyAirport();
    }
  });
  on("calibration", () => {
    updateAvailabilityUi();
  });
  onLangChange(() => {
    updateLangButton();
    buildMenu();
    buildCategoryNav();
    updateFlightUi();
    updateStatusNow();
    updateSideVersion();
    if (document.body.classList.contains("lib-blocked")) updateLibraryBlockText(libraryCheck);
    if (!state.activeIcao) renderAirportCharts("");
  });

  connectSse();
  requestAnimationFrame(loop);
  setInterval(refreshStatsQuiet, 15000);

  let initial = null;
  try {
    initial = await api.getState();
    ingestState(initial);
  } catch (err) {
    setConnection(false);
  }
  updateSideVersion();
  updateStatusNow();

  // 启动即自检：服务端重新扫描航图目录，一张航图都没有时阻断整个页面。
  libraryCheck = await runLibraryCheck();
  if (libraryCheck && libraryCheck.charts === 0) {
    hideBoot();
    showLibraryBlocked(libraryCheck);
    return;
  }
  reportLibraryIssues(libraryCheck);

  await refreshAirportListQuiet();
  hideBoot();
  await enterApp();
}

async function runLibraryCheck() {
  try {
    const out = await api.rescanCharts();
    if (out.library) state.library = out.library;
  } catch (err) {
    // Fall back to the summary /api/state already returned.
  }
  return state.library || null;
}

async function enterApp() {
  if (!state.config.dep || !state.config.arr) {
    const browseIcao = firstChartAirport();
    if (browseIcao && state.server && !state.server.xplaneRoot) {
      setActiveAirport(browseIcao);
      toast(t("toast.browseAirport", { icao: browseIcao }), "info", 6000);
      return;
    }
    const fallback = state.config.dep || state.config.arr || state.activeIcao;
    if (fallback) setActiveAirport(fallback);
    else renderAirportCharts("");
    openSetup({ welcome: true });
  } else {
    await applyInitialFlight();
  }
}

function firstChartAirport() {
  const airports = Array.isArray(state.airportsList) ? state.airportsList : [];
  const codes = airports.map((item) => normalizeIcao(item.icao)).filter(Boolean).sort();
  return codes[0] || "";
}

function showLibraryBlocked(library) {
  const block = $("libBlock");
  if (!block) return;
  updateLibraryBlockText(library);
  block.classList.remove("hidden");
  document.body.classList.add("lib-blocked");
  if (!libraryPollTimer) {
    pollLibrary();
    libraryPollTimer = setInterval(pollLibrary, 4000);
  }
}

function updateLibraryBlockText(library) {
  const title = $("libBlockTitle");
  const desc = $("libBlockDesc");
  const status = $("libBlockStatus");
  const root = $("libBlockRoot");
  if (title) title.textContent = t("library.blockTitle");
  if (desc) desc.textContent = t("library.blockDesc");
  if (status) status.lastElementChild.textContent = t("library.checking");
  if (root) {
    root.textContent = (library && library.root) ||
      (state.server && state.server.chartsRoot) || "Charts";
  }
}

async function pollLibrary() {
  try {
    const out = await api.rescanCharts();
    if (out.library) {
      libraryCheck = out.library;
      state.library = out.library;
    }
    if (!libraryCheck || Number(libraryCheck.charts) <= 0) return;
    clearInterval(libraryPollTimer);
    libraryPollTimer = 0;
    hideLibraryBlocked();
    toast(t("library.found", { charts: libraryCheck.charts }), "ok", 5000);
    reportLibraryIssues(libraryCheck);
    await refreshAirportListQuiet();
    await enterApp();
  } catch (err) {
    // Still unreachable; the next poll retries.
  }
}

function hideLibraryBlocked() {
  $("libBlock")?.classList.add("hidden");
  document.body.classList.remove("lib-blocked");
}

function reportLibraryIssues(library) {
  if (!library || !Array.isArray(library.issues) || !library.issues.length) return;
  toast(t("library.partial", { charts: library.charts, missing: library.issues.length }), "warn", 7000);
}

async function maybeAutoRescanEmptyAirport() {
  if (document.body.classList.contains("lib-blocked")) return;
  const now = performance.now();
  if (now - autoRescanAt < 8000) return;
  autoRescanAt = now;
  try {
    const previous = libraryCheck ? Number(libraryCheck.charts) || 0 : 0;
    const out = await api.rescanCharts();
    if (out.library) {
      libraryCheck = out.library;
      state.library = out.library;
    }
    if (!libraryCheck || Number(libraryCheck.charts) === previous) return;
    state.airportsList = null;
    state.chartsByIcao.clear();
    state.chartPromises.clear();
    await refreshAirportListQuiet();
    if (state.activeIcao) await renderAirportCharts(state.activeIcao, { force: true });
    toast(t("library.found", { charts: libraryCheck.charts }), "ok", 5000);
    reportLibraryIssues(libraryCheck);
  } catch (err) {
    // Retried on the next empty render.
  }
}

async function applyInitialFlight() {
  let depCount = countFor(state.config.dep);
  let arrCount = countFor(state.config.arr);
  if (depCount === null || arrCount === null) {
    await refreshAirportListQuiet();
    depCount = countFor(state.config.dep);
    arrCount = countFor(state.config.arr);
  }
  if (activeRole() === "dep" && depCount === 0 && arrCount > 0) {
    saveConfig({ active: "arr" }, { silent: true });
  } else if (activeRole() === "arr" && arrCount === 0 && depCount > 0) {
    saveConfig({ active: "dep" }, { silent: true });
  }
  updateFlightUi();
  const icao = roleIcao(activeRole()) || state.config.dep || state.config.arr;
  if (icao) setActiveAirport(icao);
  else renderAirportCharts("");
  if (state.config.dep) ensureAirportData(state.config.dep).catch(() => {});
  if (state.config.arr) ensureAirportData(state.config.arr).catch(() => {});
}

function hideBoot() {
  const boot = $("boot");
  if (!boot) return;
  boot.classList.add("done");
  setTimeout(() => boot.remove(), 300);
}

/* ------------------------------------------------------------------ */
/* SSE / data                                                         */
/* ------------------------------------------------------------------ */

function connectSse() {
  const source = api.openEventStream((data) => {
    pushSnapshot(data);
    setConnection(true);
    maybeAutoAirport();
  }, (online) => setConnection(online));
  window.addEventListener("beforeunload", () => source.close());
}

function setConnection(online) {
  state.connected = !!online;
  const conn = $("conn");
  if (conn) {
    conn.classList.toggle("online", !!online);
    conn.classList.toggle("offline", !online);
  }
  const text = $("connText");
  if (text) text.textContent = online ? t("status.online") : t("status.offline");
  const statusConn = $("stConn");
  if (statusConn) {
    statusConn.classList.toggle("online", !!online);
    statusConn.classList.toggle("offline", !online);
    const label = statusConn.querySelector("span");
    if (label) label.textContent = online ? t("status.online") : t("status.offline");
  }
  updateStatusNow();
}

function maybeAutoAirport() {
  if (!state.config.autoAirport || isViewerOpen() || setupDialog) return;
  const aircraft = state.aircraft;
  if (!aircraft || !aircraft.valid) return;
  const now = performance.now();
  if (now - lastAutoAirportAt < 3500) return;
  lastAutoAirportAt = now;
  const nearest = state.nearest || {};
  const nm = Number(nearest.distanceNm) || 0;
  const dep = state.config.dep;
  const arr = state.config.arr;
  let target = "";
  if (dep && nearest.icao === dep && aircraft.onGround && nm < 4) target = dep;
  else if (arr && nearest.icao === arr && nm < 28 && (aircraft.onGround || aircraft.agl < 9000)) target = arr;
  else if (dep && nearest.icao === dep && aircraft.agl < 7000 && nm < 18) target = dep;
  if (!target || target === state.activeIcao) return;
  if ((countFor(target) || 0) <= 0) return;
  setActiveAirport(target);
  toast(t("toast.autoAirport", { icao: target }), "info", 2800);
}

/* ------------------------------------------------------------------ */
/* frame loop                                                         */
/* ------------------------------------------------------------------ */

function loop(ts) {
  const now = performance.now();
  const aircraft = sampleAircraft(now);
  updateMaps(aircraft, now);
  if (isViewerOpen()) updateOwnship(aircraft);
  if (now - lastUiAt > 200) {
    lastUiAt = now;
    updatePhaseBadge();
    maybeAutoPhase();
  }
  if (now - lastStatusAt > 400) {
    lastStatusAt = now;
    updateStatusNow(aircraft);
  }
  if (now - lastStatsAt > 15000) {
    lastStatsAt = now;
    refreshStatsQuiet();
  }
  requestAnimationFrame(loop);
}

function maybeAutoPhase() {
  const phase = computePhase();
  if (phase !== lastPhase) {
    lastPhase = phase;
    autoPhaseTarget = categoryForPhase(phase) || "";
    autoPhaseDone = "";
    updatePhaseBadge();
  }
  if (!state.config.autoPhase) {
    autoPhaseTarget = "";
    return;
  }
  if (state.activeIcao !== autoPhaseIcao) {
    autoPhaseIcao = state.activeIcao;
    autoPhaseTarget = categoryForPhase(phase) || "";
    autoPhaseDone = "";
  }
  if (!autoPhaseTarget || autoPhaseDone === phase + "@" + state.activeIcao) return;
  if (currentView !== "charts" || isViewerOpen()) return;
  const data = state.chartsByIcao.get(state.activeIcao);
  if (!data || !data.counts || !data.counts[autoPhaseTarget]) return;
  if (!document.getElementById("cat-" + autoPhaseTarget)) return;
  scrollToCategory(autoPhaseTarget);
  setNavActive(autoPhaseTarget);
  autoPhaseDone = phase + "@" + state.activeIcao;
}

function updatePhaseBadge() {
  const phase = computePhase();
  const badge = $("phaseBadge");
  if (!badge) return;
  badge.textContent = phaseLabel(phase);
  badge.dataset.phase = phase;
}

/* ------------------------------------------------------------------ */
/* status / header                                                    */
/* ------------------------------------------------------------------ */

function updateAvailabilityUi() {
  for (const [role, chip, side] of [["dep", "chipDep", "sideDep"], ["arr", "chipArr", "sideArr"]]) {
    const icao = state.config[role];
    const count = icao ? countFor(icao) : null;
    const chipCount = $(chip) && $(chip).querySelector(".chip-count");
    if (chipCount) chipCount.textContent = count === null ? "—" : String(count);
    if (chip) {
      const chipEl = $(chip);
      if (chipEl) {
        chipEl.title = icao
          ? (count === null ? icao : `${icao} · ${t("charts.count", { n: count })}`)
          : t("menu.settings");
      }
    }
    const sideCount = $(side) && $(side).querySelector(".side-count");
    if (sideCount) sideCount.textContent = count === null ? "—" : (count > 0 ? t("charts.availability", { n: count }) : "");
  }
}

function updateFlightUi() {
  const dep = state.config.dep;
  const arr = state.config.arr;
  $("chipDepIcao").textContent = dep || "----";
  $("chipArrIcao").textContent = arr || "----";
  for (const [role, id] of [["dep", "sideDep"], ["arr", "sideArr"]]) {
    const button = $(id);
    if (!button) continue;
    const icao = role === "dep" ? dep : arr;
    button.querySelector("strong").textContent = icao || "----";
    button.classList.toggle("active", !!icao && icao === state.activeIcao);
  }
  updateAvailabilityUi();
  document.title = state.activeIcao ? `ChartNav Web · ${state.activeIcao}` : "ChartNav Web";
}

function updateSideVersion() {
  const el = $("sideVersion");
  if (!el) return;
  const version = state.server && state.server.version ? state.server.version : "";
  el.textContent = version ? t("about.version", { version }) : "ChartNav Web";
}

function updateStatusNow(aircraft) {
  const ac = aircraft || state.aircraft;
  const valid = ac && ac.valid;
  const pos = $("stPos");
  if (pos) pos.textContent = valid ? formatCoord(ac.lat, ac.lon) : t("status.aircraft");
  const gs = $("stGs");
  if (gs) gs.textContent = valid ? t("status.gs", { gs: Math.round((ac.gs || 0) * 1.943844) }) : "—";
  const alt = $("stAlt");
  if (alt) alt.textContent = valid ? t("status.alt", { alt: Math.round(ac.agl || 0) }) : "—";
  const nearest = state.nearest || {};
  const nearestEl = $("stNearest");
  if (nearestEl) {
    nearestEl.textContent = nearest.icao
      ? t("status.nearest", { icao: nearest.icao, nm: formatNm(nearest.distanceNm) })
      : "—";
  }
  const dest = $("stDest");
  if (dest) dest.textContent = state.fmsDestination ? t("status.dest", { icao: state.fmsDestination }) : "—";
  const server = $("stServer");
  if (server) {
    const version = state.server && state.server.version ? state.server.version : "—";
    const port = state.server && state.server.port ? state.server.port : (location.port || "80");
    const cache = statsCacheMb();
    server.textContent = t("status.server", { version, port, cache });
  }
}

function statsCacheMb() {
  const stats = state.stats;
  if (!stats) return 0;
  if (stats.render && Number.isFinite(stats.render.cacheMb)) return stats.render.cacheMb;
  if (Number.isFinite(stats.cacheMb)) return stats.cacheMb;
  return 0;
}

async function refreshStatsQuiet() {
  if (document.hidden) return;
  try {
    const stats = await api.getStats();
    state.stats = stats;
    lastStatsAt = performance.now();
    updateStatusNow();
  } catch { /* server restarting */ }
}

function countFor(icao) {
  if (!icao) return null;
  const list = state.airportsList;
  if (!list) return null;
  const item = list.find((entry) => entry.icao === normalizeIcao(icao));
  return item ? Number(item.total) || 0 : 0;
}

async function refreshAirportListQuiet() {
  if (airportsPromise) return airportsPromise;
  airportsPromise = api.getAirports()
    .then((data) => {
      state.airportsList = data.airports || [];
      updateAvailabilityUi();
      return state.airportsList;
    })
    .catch(() => null)
    .finally(() => { airportsPromise = null; });
  return airportsPromise;
}

/* ------------------------------------------------------------------ */
/* category navigation                                                */
/* ------------------------------------------------------------------ */

function buildCategoryNav(data = null) {
  const nav = $("categoryNav");
  if (!nav) return;
  const charts = data || state.chartsByIcao.get(state.activeIcao) || null;
  const counts = charts && charts.counts ? charts.counts : {};
  const total = charts ? charts.total || 0 : 0;
  const items = [
    `<button type="button" class="cat-btn active" data-cat="all">
      <span class="cat-ico">▦</span><span class="cat-name">${escapeHtml(t("cat.all"))}</span>
      <span class="cat-count">${total}</span>
    </button>`
  ];
  for (const category of CATEGORY_ORDER) {
    const count = counts[category] || 0;
    if (!count) continue;
    items.push(`<button type="button" class="cat-btn" data-cat="${category}">
      <span class="cat-ico">${CATEGORY_ICONS[category] || "◇"}</span>
      <span class="cat-name">${escapeHtml(categoryLabel(category))}</span>
      <span class="cat-count">${count}</span>
    </button>`);
  }
  nav.innerHTML = items.join("");
}

function setNavActive(category) {
  for (const button of document.querySelectorAll("#categoryNav .cat-btn")) {
    button.classList.toggle("active", button.dataset.cat === category);
  }
}

let spyThrottle = 0;
function bindCategorySpy() {
  const scroller = $("view-charts");
  if (!scroller) return;
  scroller.addEventListener("scroll", () => {
    const now = performance.now();
    if (now - spyThrottle < 120 || currentView !== "charts") return;
    spyThrottle = now;
    if (scroller.scrollTop < 80) { setNavActive("all"); return; }
    const sections = [...scroller.querySelectorAll(".section[data-category]")];
    if (sections.length && scroller.scrollTop + scroller.clientHeight >= scroller.scrollHeight - 4) {
      setNavActive(sections[sections.length - 1].dataset.category);
      return;
    }
    const top = scroller.getBoundingClientRect().top + 90;
    let active = "all";
    for (const section of sections) {
      if (section.getBoundingClientRect().top <= top) active = section.dataset.category;
    }
    setNavActive(active);
  }, { passive: true });
}

/* ------------------------------------------------------------------ */
/* views                                                              */
/* ------------------------------------------------------------------ */

function switchView(view) {
  if (!["charts", "airport", "cruise"].includes(view)) return;
  currentView = view;
  for (const section of document.querySelectorAll("#main > .view")) {
    section.classList.toggle("active", section.id === "view-" + view);
  }
  for (const button of document.querySelectorAll("#mobileTabs button")) {
    button.classList.toggle("active", button.dataset.view === view);
  }
  setMapView(view);
  if (view === "airport" && state.activeIcao) setMapAirport(state.activeIcao);
  if (view === "charts") {
    buildCategoryNav();
    if (window.innerWidth <= 760) window.scrollTo({ top: 0 });
  }
}

/* ------------------------------------------------------------------ */
/* UI bindings                                                        */
/* ------------------------------------------------------------------ */

function bindUi() {
  $("btnLang").addEventListener("click", () => {
    const lang = state.config.lang === "en" ? "zh" : "en";
    saveConfig({ lang });
    setLang(lang);
    updateLangButton();
  });
  $("btnMenu").addEventListener("click", (event) => {
    event.stopPropagation();
    toggleMenu();
  });
  $("menu").addEventListener("click", (event) => {
    const toggle = event.target.closest("[data-toggle]");
    if (toggle) {
      const key = toggle.dataset.toggle;
      saveConfig({ [key]: !state.config[key] });
      buildMenu();
      if (key === "showOwnship" && isViewerOpen()) updateOwnship(sampleAircraft());
      if (key === "autoPhase") lastPhase = "";
      return;
    }
    const action = event.target.closest("[data-action]");
    if (action) {
      closeMenu();
      runMenuAction(action.dataset.action);
    }
  });
  document.addEventListener("pointerdown", (event) => {
    if (!menuOpen) return;
    if (event.target.closest("#menu") || event.target.closest("#btnMenu")) return;
    closeMenu();
  });
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && menuOpen) closeMenu();
  });

  $("sideDep").addEventListener("click", () => pickAirport("dep"));
  $("sideArr").addEventListener("click", () => pickAirport("arr"));
  $("chipDep").addEventListener("click", () => pickAirport("dep"));
  $("chipArr").addEventListener("click", () => pickAirport("arr"));
  $("sideSwap").addEventListener("click", swapAirports);
  $("sideSettings").addEventListener("click", () => openSetup());
  $("mobileTabs").addEventListener("click", (event) => {
    const button = event.target.closest("button[data-view]");
    if (button) switchView(button.dataset.view);
  });
  $("categoryNav").addEventListener("click", (event) => {
    const button = event.target.closest(".cat-btn");
    if (!button) return;
    setNavActive(button.dataset.cat);
    switchView("charts");
    scrollToCategory(button.dataset.cat);
  });
  document.querySelector(".brand").addEventListener("click", () => {
    switchView("charts");
    const scroller = $("view-charts");
    if (scroller) scroller.scrollTo({ top: 0, behavior: "smooth" });
  });
  bindCategorySpy();
}

function pickAirport(role) {
  const icao = role === "dep" ? state.config.dep : state.config.arr;
  if (!icao) {
    openSetup();
    return;
  }
  switchView("charts");
  setActiveAirport(icao, role);
}

function swapAirports() {
  const dep = state.config.dep;
  const arr = state.config.arr;
  if (!dep && !arr) {
    openSetup();
    return;
  }
  const current = state.activeIcao;
  saveConfig({ dep: arr, arr: dep });
  refreshCruiseContext();
  if (current && current === dep) setActiveAirport(current, "arr");
  else if (current && current === arr) setActiveAirport(current, "dep");
  else setActiveAirport(dep || arr);
  updateFlightUi();
  refreshAirportListQuiet();
}

function refreshCruiseContext() {
  if (typeof refreshFlightMarkers === "function") refreshFlightMarkers();
}

function updateLangButton() {
  const button = $("btnLang");
  if (button) button.textContent = state.config.lang === "en" ? "中文" : "EN";
}

/* ------------------------------------------------------------------ */
/* menu                                                               */
/* ------------------------------------------------------------------ */

function toggleMenu(force = null) {
  const menu = $("menu");
  const button = $("btnMenu");
  menuOpen = force === null ? !menuOpen : force;
  menu.classList.toggle("hidden", !menuOpen);
  button.setAttribute("aria-expanded", menuOpen ? "true" : "false");
}

function closeMenu() {
  toggleMenu(false);
}

function buildMenu() {
  const menu = $("menu");
  if (!menu) return;
  const toggle = (key, label) => `
    <button type="button" class="menu-item" data-toggle="${key}">
      <span>${escapeHtml(label)}</span><span class="check">${state.config[key] ? "✓" : ""}</span>
    </button>`;
  menu.innerHTML = `
    <div class="menu-label">${escapeHtml(t("menu.settingsGroup"))}</div>
    <button type="button" class="menu-item" data-action="settings"><span>${escapeHtml(t("menu.settings"))}</span></button>
    <button type="button" class="menu-item" data-action="swap"><span>${escapeHtml(t("menu.swap"))}</span></button>
    ${toggle("autoAirport", t("menu.autoAirport"))}
    ${toggle("autoPhase", t("menu.autoPhase"))}
    ${toggle("showOwnship", t("menu.showOwnship"))}
    <div class="menu-sep"></div>
    <div class="menu-label">${escapeHtml(t("menu.actionsGroup"))}</div>
    <button type="button" class="menu-item" data-action="security"><span>${escapeHtml(t("menu.security"))}</span></button>
    <button type="button" class="menu-item" data-action="stats"><span>${escapeHtml(t("menu.stats"))}</span></button>
    <button type="button" class="menu-item" data-action="about"><span>${escapeHtml(t("menu.about"))}</span></button>`;
}

function bindMenuActions() {
  // Actions are handled by the delegated #menu listener.
}

function runMenuAction(action) {
  if (action === "settings") openSetup();
  else if (action === "swap") swapAirports();
  else if (action === "security") openSecurity();
  else if (action === "stats") openStats();
  else if (action === "about") openAbout();
}

/* ------------------------------------------------------------------ */
/* setup / onboarding                                                 */
/* ------------------------------------------------------------------ */

function openSetup({ welcome = false } = {}) {
  if (setupDialog) return;
  closeMenu();
  const dep = state.config.dep || "";
  const arr = state.config.arr || "";
  const wrap = document.createElement("div");
  wrap.innerHTML = `
    <h2>${escapeHtml(t("onboard.title"))}</h2>
    <p class="lede">${escapeHtml(t("onboard.lede"))}</p>
    <div class="onboard-grid">
      <label class="field">${escapeHtml(t("onboard.dep"))}
        <input id="setupDep" type="text" autocomplete="off" spellcheck="false" maxlength="6" placeholder="ZBAD" value="${escapeHtml(dep)}">
      </label>
      <label class="field">${escapeHtml(t("onboard.arr"))}
        <input id="setupArr" type="text" autocomplete="off" spellcheck="false" maxlength="6" placeholder="ZBAA" value="${escapeHtml(arr)}">
      </label>
    </div>
    <div id="setupResults" class="onboard-results"></div>
    <div id="setupHint" class="modal-hint"></div>
    <div class="modal-actions">
      <button type="button" class="ghost-btn" id="setupLater">${escapeHtml(t(welcome ? "onboard.cancel" : "common.cancel"))}</button>
      <button type="button" class="ghost-btn" id="setupCheck">${escapeHtml(t("onboard.check"))}</button>
      <button type="button" class="primary-btn" id="setupStart">${escapeHtml(t("onboard.start"))}</button>
    </div>`;
  const dialog = openModal(wrap, {
    onClose: () => { setupDialog = null; },
    className: "wide"
  });
  setupDialog = dialog;
  const depInput = wrap.querySelector("#setupDep");
  const arrInput = wrap.querySelector("#setupArr");
  const checkBtn = wrap.querySelector("#setupCheck");
  const startBtn = wrap.querySelector("#setupStart");
  const laterBtn = wrap.querySelector("#setupLater");
  const hint = wrap.querySelector("#setupHint");
  const results = wrap.querySelector("#setupResults");

  const demo = state.server && /chartnav-demo/i.test(state.server.xplaneRoot || "");
  hint.textContent = demo ? t("onboard.demoHint") : "";
  if (dep && arr) renderSetupResults(results, dep, arr);
  else if (state.airportsList) {
    const d = normalizeIcao(depInput.value);
    const a = normalizeIcao(arrInput.value);
    if (isValidIcao(d) && isValidIcao(a)) renderSetupResults(results, d, a);
  }

  const normalizeInput = (input) => {
    input.value = input.value.toUpperCase().replace(/[^A-Z0-9]/g, "").slice(0, 6);
  };
  depInput.addEventListener("input", () => normalizeInput(depInput));
  arrInput.addEventListener("input", () => normalizeInput(arrInput));
  for (const input of [depInput, arrInput]) {
    input.addEventListener("keydown", (event) => {
      if (event.key === "Enter") { event.preventDefault(); checkBtn.click(); }
    });
  }

  async function check() {
    const d = normalizeIcao(depInput.value);
    const a = normalizeIcao(arrInput.value);
    if (!isValidIcao(d) || !isValidIcao(a)) {
      hint.textContent = t("onboard.required");
      return;
    }
    if (d === a) hint.textContent = t("onboard.same");
    else hint.textContent = "";
    checkBtn.disabled = true;
    const original = checkBtn.textContent;
    checkBtn.textContent = t("onboard.searching");
    try {
      await refreshAirportListQuiet();
      renderSetupResults(results, d, a);
    } finally {
      checkBtn.disabled = false;
      checkBtn.textContent = original;
    }
  }

  checkBtn.addEventListener("click", check);
  laterBtn.addEventListener("click", () => dialog.close());
  startBtn.addEventListener("click", async () => {
    const d = normalizeIcao(depInput.value);
    const a = normalizeIcao(arrInput.value);
    if (!isValidIcao(d) || !isValidIcao(a)) {
      hint.textContent = t("onboard.required");
      return;
    }
    startBtn.disabled = true;
    dialog.close();
    await applyFlightSetup(d, a);
  });
}

function renderSetupResults(host, dep, arr) {
  if (!host) return;
  const roles = [["dep", dep], ["arr", arr]];
  host.innerHTML = roles.map(([role, icao]) => {
    const count = countFor(icao);
    const total = count === null ? null : count;
    const data = state.airportsList ? state.airportsList.find((item) => item.icao === icao) : null;
    const cats = data && data.counts
      ? CATEGORY_ORDER.filter((category) => data.counts[category] > 0)
          .map((category) => `<span>${escapeHtml(categoryLabel(category))} ${data.counts[category]}</span>`).join("")
      : "";
    const status = total === null
      ? t("onboard.searching")
      : total > 0
        ? t("onboard.found", { n: total })
        : t("onboard.missing");
    return `<div class="availability ${total === null ? "" : total > 0 ? "ok" : "none"}">
      <div class="icao">${escapeHtml(t(role === "dep" ? "role.dep" : "role.arr"))} · ${escapeHtml(icao)}</div>
      <div class="status">${escapeHtml(status)}</div>
      ${cats ? `<div class="cats">${cats}</div>` : ""}
    </div>`;
  }).join("");
}

async function applyFlightSetup(dep, arr) {
  saveConfig({ dep, arr }, { silent: true });
  await refreshAirportListQuiet();
  const depCount = countFor(dep);
  const arrCount = countFor(arr);
  const active = depCount && depCount > 0 ? "dep" : arrCount && arrCount > 0 ? "arr" : "dep";
  saveConfig({ active }, { silent: true });
  updateFlightUi();
  buildMenu();
  if (state.config.dep) ensureAirportData(dep).catch(() => {});
  if (state.config.arr) ensureAirportData(arr).catch(() => {});
  refreshCruiseContext();
  switchView("charts");
  setActiveAirport(active === "arr" ? arr : dep);
  const depTotal = countFor(dep) || 0;
  const arrTotal = countFor(arr) || 0;
  if (depTotal === 0 && arrTotal === 0) {
    toast(t("onboard.missingHint", { icao: dep }), "warn", 6000);
  }
}

/* ------------------------------------------------------------------ */
/* stats / about                                                      */
/* ------------------------------------------------------------------ */

function openStats() {
  const wrap = document.createElement("div");
  wrap.innerHTML = `
    <h2>${escapeHtml(t("stats.title"))}</h2>
    <div id="statsBody" class="stats-grid"><div class="stat-cell"><span>${escapeHtml(t("common.loading"))}</span><b>…</b></div></div>
    <div class="stats-note">${escapeHtml(t("stats.note"))}</div>
    <div class="modal-actions">
      <button type="button" class="ghost-btn" id="statsClose">${escapeHtml(t("common.close"))}</button>
    </div>`;
  let localTimer = 0;
  const dialog = openModal(wrap, { className: "wide", onClose: () => clearInterval(localTimer) });
  wrap.querySelector("#statsClose").addEventListener("click", () => dialog.close());
  const body = wrap.querySelector("#statsBody");
  const refresh = async () => {
    try {
      const stats = await api.getStats();
      state.stats = stats;
      body.innerHTML = statsHtml(stats);
      updateStatusNow();
    } catch (err) {
      body.innerHTML = `<div class="stat-cell"><span>${escapeHtml(t("common.retry"))}</span><b>${escapeHtml(err.message || "HTTP")}</b></div>`;
    }
  };
  refresh();
  localTimer = setInterval(refresh, 2500);
}

function statsHtml(stats) {
  const render = stats.render || {};
  const library = stats.library || {};
  const issues = Array.isArray(library.issues) ? library.issues : [];
  const rows = [
    [t("stats.version"), state.server && state.server.version ? state.server.version : "—"],
    [t("stats.uptime"), formatDuration(stats.uptimeSec)],
    [t("stats.port"), String(stats.port)],
    [t("stats.memory"), `${stats.workingSetMb} MB / ${stats.privateMb} MB`],
    [t("stats.handles"), String(stats.handles)],
    [t("stats.cache"), `${render.cacheMb ?? 0} MB · ${render.cacheEntries ?? 0}`],
    [t("stats.render"), String(render.renders ?? 0)],
    [t("stats.renderMs"), `${render.lastRenderMs ?? 0} ms`],
    [t("stats.sse"), String(stats.sseClients ?? 0)],
    [t("stats.charts"), `${stats.charts ?? 0} / ${stats.aptAirports ?? 0}`],
    [t("stats.library"), `${library.charts ?? 0} / ${library.files ?? 0}`],
    [t("stats.pdf"), render.pdf ? "OK" : "—"]
  ];
  let html = rows.map(([label, value]) => `
    <div class="stat-cell"><span>${escapeHtml(label)}</span><b>${escapeHtml(String(value))}</b></div>`).join("");
  if (issues.length) {
    html += `<div class="stats-issues">
      <h3>${escapeHtml(t("stats.issues", { n: issues.length }))}</h3>
      <ul>${issues.map((issue) => `<li><code>${escapeHtml(issue.path || "")}</code><span>${escapeHtml(issue.reason || "")}</span></li>`).join("")}</ul>
    </div>`;
  }
  return html;
}

async function openSecurity() {
  closeMenu();
  const wrap = document.createElement("div");
  wrap.innerHTML = `
    <h2>${escapeHtml(t("security.title"))}</h2>
    <p class="lede">${escapeHtml(t("security.lede"))}</p>
    <div id="securityBody"><div class="security-note">${escapeHtml(t("security.pending"))}</div></div>
    <div class="modal-actions">
      <button type="button" class="ghost-btn" id="securityClose">${escapeHtml(t("common.close"))}</button>
    </div>`;
  const dialog = openModal(wrap, { className: "wide" });
  wrap.querySelector("#securityClose").addEventListener("click", () => dialog.close());
  const body = wrap.querySelector("#securityBody");
  try {
    const info = await api.getSecurity();
    if (!info.https) {
      const lede = wrap.querySelector(".lede");
      if (lede) lede.textContent = t("security.httpLede");
    }
    body.innerHTML = securityHtml(info);
    for (const btn of body.querySelectorAll("[data-copy-url]")) {
      btn.addEventListener("click", async () => {
        const value = btn.dataset.copyUrl === "http" ? info.httpLanUrl : info.url;
        const ok = await copyText(value || "");
        toast(t(ok ? "toast.copied" : "toast.error", ok ? undefined : { message: "clipboard" }),
              ok ? "ok" : "warn");
      });
    }
  } catch (err) {
    body.innerHTML = `<div class="security-note">${escapeHtml(err.message || "HTTP")}</div>`;
  }
}

function securityHtml(info) {
  const ports = Array.isArray(info.firewallPorts) && info.firewallPorts.length
    ? info.firewallPorts.join(" / ")
    : `${info.httpPort || ""} / ${info.httpsPort || ""}`;
  const https = !!info.https;
  const status = https ? t("security.ready") : t("security.httpOnly");
  const caLink = https && info.caUrl
    ? `<a class="ghost-btn small" href="${escapeHtml(info.caUrl)}" download>${escapeHtml(t("security.ca"))}</a>`
    : "";
  const fallback = https && info.caHttpUrl
    ? `<div class="security-note">${escapeHtml(t("security.caFallback"))}<br><code>${escapeHtml(info.caHttpUrl)}</code></div>`
    : "";
  const sans = https && Array.isArray(info.sans) && info.sans.length
    ? `<div class="security-note">SAN: <code>${escapeHtml(info.sans.join(", "))}</code></div>`
    : "";
  const httpRow = https && info.httpLanUrl
    ? `<div class="sec-row">
      <span>${escapeHtml(t("security.http"))}</span>
      <code class="sec-url">${escapeHtml(info.httpLanUrl)}</code>
      <button type="button" class="ghost-btn small" data-copy-url="http">${escapeHtml(t("security.copy"))}</button>
    </div>`
    : "";
  const certificate = https
    ? `${caLink ? `<div class="sec-row"><span>${escapeHtml(t("security.ca"))}</span>${caLink}</div>` : ""}
    ${fallback}
    <div class="sec-fp">
      <span>${escapeHtml(t("security.fingerprint"))}</span>
      <code>${escapeHtml(info.caSha256 || "—")}</code>
    </div>
    <ol class="sec-steps">
      <li>${escapeHtml(t("security.trustIos"))}</li>
      <li>${escapeHtml(t("security.trustAndroid"))}</li>
    </ol>`
    : "";
  return `
    <div class="sec-status ok">${escapeHtml(status)}</div>
    <div class="sec-row">
      <span>${escapeHtml(https ? t("security.https") : t("security.http"))}</span>
      <code class="sec-url">${escapeHtml(info.url || "—")}</code>
      <button type="button" class="ghost-btn small" data-copy-url>${escapeHtml(t("security.copy"))}</button>
    </div>
    ${httpRow}
    <div class="sec-row">
      <span>${escapeHtml(t("security.local"))}</span>
      <code>${escapeHtml(info.localUrl || "—")}</code>
    </div>
    ${certificate}
    ${https ? `<div class="security-note">${escapeHtml(t("security.httpNote"))}</div>` : ""}
    <div class="security-note">${escapeHtml(t("security.firewall", { ports }))}</div>
    ${sans}`;
}

async function copyText(text) {
  if (!text) return false;
  try {
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(text);
      return true;
    }
  } catch { /* fall through */ }
  const area = document.createElement("textarea");
  area.value = text;
  area.setAttribute("readonly", "");
  area.style.position = "fixed";
  area.style.opacity = "0";
  document.body.appendChild(area);
  area.select();
  let ok = false;
  try { ok = document.execCommand("copy"); } catch { ok = false; }
  area.remove();
  return ok;
}

function openAbout() {
  const version = state.server && state.server.version ? state.server.version : "";
  const wrap = document.createElement("div");
  wrap.innerHTML = `
    <h2>${escapeHtml(t("about.title"))}</h2>
    <p class="lede">${escapeHtml(t("about.body"))}</p>
    <div class="stats-note">${escapeHtml(t("about.version", { version: version || "—" }))}</div>
    <div class="modal-actions">
      <button type="button" class="ghost-btn" id="aboutClose">${escapeHtml(t("common.close"))}</button>
    </div>`;
  const dialog = openModal(wrap);
  wrap.querySelector("#aboutClose").addEventListener("click", () => dialog.close());
}

/* ------------------------------------------------------------------ */

boot();