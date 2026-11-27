import * as api from "./api.js";
import {
  state, on, emit, loadCharts, ensureReferences, normalizeIcao,
  sampleAircraft, uvFromCalibration, formatNm, formatCoord, escapeHtml,
  saveConfig, debounce
} from "./store.js";
import {
  t, categoryLabel, categoryHint, CATEGORY_ORDER, CATEGORY_ICONS, onLangChange
} from "./i18n.js";
import { toast, toastError, confirmDialog } from "./ui.js";

const $ = (id) => document.getElementById(id);

let currentIcao = "";
let currentData = null;
let renderToken = 0;
let hooks = {};

const viewer = {
  open: false,
  chart: null,
  icao: "",
  page: 1,
  pageCount: 1,
  imgW: 0,
  imgH: 0,
  entry: null,
  view: { scale: 1, x: 0, y: 0 },
  fitScale: 1,
  outside: false,
  reqToken: 0
};

const calib = {
  active: false,
  points: [],
  selected: -1,
  refs: null,
  refsLoading: false,
  saving: false
};

const imageCache = new Map();
const IMAGE_CACHE_LIMIT = 6;
const pointers = new Map();
let pinch = null;
let pinchHappened = false;

/* ------------------------------------------------------------------ */
/* chart grid                                                          */
/* ------------------------------------------------------------------ */

export function initCharts(options = {}) {
  hooks = options || {};
  bindStaticUi();
  bindViewerUi();
  onLangChange(() => {
    if (currentData) renderData(currentData, { keepScroll: true });
    refreshViewerTexts();
    if (viewer.open) updateOwnship(sampleAircraft());
  });
  on("airportData", ({ icao }) => {
    if (currentIcao && icao === currentIcao && currentData) {
      renderHero(currentIcao, currentData);
    }
  });
  document.addEventListener("keydown", onViewerKey);
  window.addEventListener("resize", debounce(onViewerResize, 160));
}

function chartGroups(charts) {
  const byCategory = new Map();
  for (const chart of charts) {
    const category = chart.category || "other";
    if (!byCategory.has(category)) byCategory.set(category, new Map());
    const folders = byCategory.get(category);
    const folder = chart.folder || "";
    if (!folders.has(folder)) folders.set(folder, []);
    folders.get(folder).push(chart);
  }
  const categories = [...byCategory.keys()].sort((a, b) => {
    const ia = CATEGORY_ORDER.indexOf(a);
    const ib = CATEGORY_ORDER.indexOf(b);
    return (ia < 0 ? 99 : ia) - (ib < 0 ? 99 : ib);
  });
  return categories.map((category) => ({
    category,
    folders: [...byCategory.get(category).entries()].map(([folder, items]) => ({ folder, items }))
  }));
}

function folderLabel(folder, icao) {
  if (!folder) return icao || t("charts.folder");
  const parts = folder.split("/").filter(Boolean);
  if (parts.length === 1) return parts[0];
  return parts.slice(-2).join(" / ");
}

function cardHtml(chart) {
  const badges = [];
  if (chart.pdf) badges.push(`<span class="thumb-badge pdf">PDF</span>`);
  if (chart.calibrated && chart.category === "taxi") {
    const title = chart.calibrationSource
      ? ` title="${escapeHtml(t("charts.sharedFrom", { title: chart.calibrationSource }))}"`
      : "";
    badges.push(`<span class="thumb-badge cal"${title}>${escapeHtml(t("charts.calibrated"))}</span>`);
  } else if (chart.calibrated && chart.category === "airport") {
    badges.push(`<span class="thumb-badge cal">${escapeHtml(t("charts.auto"))}</span>`);
  }
  const calibrate = chart.category === "taxi"
    ? `<button type="button" data-act="calibrate" data-chart-id="${chart.id}" class="accent">${escapeHtml(t("charts.calibrate"))}</button>`
    : "";
  return `
    <article class="chart-card" data-chart="${chart.id}">
      <button type="button" class="card-open" data-open="${chart.id}" aria-label="${escapeHtml(t("charts.open"))} ${escapeHtml(chart.title)}">
        <div class="thumb">
          ${badges.join("")}
          <img loading="lazy" decoding="async" fetchpriority="low" alt="" src="${api.chartUrl(chart.id, { width: 640 })}">
        </div>
        <div class="card-body">
          <div class="card-title">${escapeHtml(chart.title)}</div>
          <div class="card-meta"><span>${escapeHtml(chart.file || "")}</span></div>
        </div>
      </button>
      <div class="card-actions">
        <button type="button" data-act="open" data-chart-id="${chart.id}">${escapeHtml(t("charts.open"))}</button>
        ${calibrate}
      </div>
    </article>`;
}

function folderHeadHtml(category, group) {
  const states = [];
  if (category === "taxi") {
    const calibrated = group.items.some((chart) => chart.calibrated);
    const first = group.items[0];
    if (calibrated) {
      const source = group.items.find((chart) => chart.calibrationSource);
      const title = source ? ` title="${escapeHtml(t("charts.sharedFrom", { title: source.calibrationSource }))}"` : "";
      states.push(`<span class="calib-state ok"${title}>${escapeHtml(t("charts.calibrated"))}</span>`);
      if (first) {
        states.push(`<button type="button" class="ghost-btn small" data-calibrate="${first.id}">${escapeHtml(t("charts.calibrate"))}</button>`);
      }
    } else {
      states.push(`<span class="calib-state todo">${escapeHtml(t("charts.uncalibrated"))}</span>`);
      if (first) {
        states.push(`<button type="button" class="ghost-btn small accent" data-calibrate="${first.id}">${escapeHtml(t("charts.calibrate"))}</button>`);
      }
    }
  } else if (category === "airport") {
    const calibrated = group.items.some((chart) => chart.calibrated);
    states.push(`<span class="calib-state${calibrated ? " ok" : ""}">${escapeHtml(t("charts.auto"))}</span>`);
  }
  return `
    <div class="folder-head">
      <strong>${escapeHtml(folderLabel(group.folder, currentIcao))}</strong>
      <span>${escapeHtml(t("charts.openFolder", { n: group.items.length }))}</span>
      ${category === "taxi" ? `<span class="section-hint">${escapeHtml(t("charts.groupHint"))}</span>` : ""}
      <span class="section-spacer"></span>
      ${states.join("")}
    </div>`;
}

function sectionHtml(group) {
  const total = group.folders.reduce((sum, folder) => sum + folder.items.length, 0);
  const hint = categoryHint(group.category);
  const blocks = group.folders.map((folder) => `
    <div class="folder-block">
      ${folderHeadHtml(group.category, folder)}
      <div class="card-grid">${folder.items.map(cardHtml).join("")}</div>
    </div>`).join("");
  return `
    <section class="section" id="cat-${group.category}" data-category="${group.category}">
      <div class="section-head">
        <span class="section-ico">${CATEGORY_ICONS[group.category] || "◇"}</span>
        <h2>${escapeHtml(categoryLabel(group.category))}</h2>
        <span class="section-count">${escapeHtml(t("charts.count", { n: total }))}</span>
        ${hint ? `<span class="section-hint">${escapeHtml(hint)}</span>` : ""}
      </div>
      ${blocks}
    </section>`;
}

function renderHero(icao, data) {
  const hero = $("airportHero");
  if (!icao) {
    hero.classList.add("hidden");
    return;
  }
  hero.classList.remove("hidden");
  $("heroIcao").textContent = icao;
  const airport = state.airportData.get(icao);
  const known = airport && airport.ready && !airport.error;
  $("heroName").textContent = known && airport.name ? airport.name : icao;
  const meta = [`<span><b>${escapeHtml(t("charts.count", { n: data.total || 0 }))}</b></span>`];
  if (known) {
    if (Number.isFinite(airport.elevationFt)) {
      meta.push(`<span>ELEV <b>${Math.round(airport.elevationFt)} ft</b></span>`);
    }
    if (airport.ref) {
      meta.push(`<span>ARP <b>${escapeHtml(formatCoord(airport.ref.lat, airport.ref.lon))}</b></span>`);
    }
    if (Array.isArray(airport.runways) && airport.runways.length) {
      meta.push(`<span>RWY <b>${airport.runways.length}</b></span>`);
    }
  }
  if (state.fmsDestination) {
    meta.push(`<span>FMS <b>${escapeHtml(state.fmsDestination)}</b></span>`);
  }
  $("heroMeta").innerHTML = meta.join("");
}

function renderNotices(data) {
  const host = $("chartsNotices");
  host.innerHTML = "";
  if (data && data.pdfAvailable === false) {
    const div = document.createElement("div");
    div.className = "notice warn";
    div.textContent = t("charts.pdfMissing");
    host.appendChild(div);
  }
  if (state.airportIndex && !state.airportIndex.ready) {
    const div = document.createElement("div");
    div.className = "notice info";
    div.textContent = t("charts.indexBuilding", { status: state.airportIndex.status || "" });
    host.appendChild(div);
  }
}

function showEmpty(kind) {
  const empty = $("chartsEmpty");
  empty.classList.remove("hidden");
  const title = empty.querySelector("h2");
  const text = $("chartsEmptyText");
  const settingsBtn = $("emptySettings");
  if (kind === "noAirport") {
    title.textContent = t("charts.noAirport");
    text.textContent = t("charts.noAirportDesc");
    settingsBtn.classList.remove("hidden");
  } else if (kind === "notFound") {
    title.textContent = t("charts.notFound", { icao: currentIcao });
    const root = state.server && state.server.chartsRoot ? state.server.chartsRoot : "Charts";
    text.textContent = t("charts.notFoundDesc", { path: root, icao: currentIcao });
    settingsBtn.classList.remove("hidden");
  } else {
    title.textContent = t("charts.emptyTitle");
    text.textContent = t("charts.emptyDesc");
    settingsBtn.classList.add("hidden");
  }
}

function renderData(data, { keepScroll = false } = {}) {
  currentData = data;
  const heroWasHidden = $("airportHero").classList.contains("hidden");
  renderHero(currentIcao, data);
  renderNotices(data);
  $("chartsLoading").classList.add("hidden");
  const charts = Array.isArray(data.charts) ? data.charts : [];
  if (!charts.length) {
    $("chartSections").innerHTML = "";
    showEmpty("notFound");
    return;
  }
  $("chartsEmpty").classList.add("hidden");
  $("chartSections").innerHTML = chartGroups(charts).map(sectionHtml).join("");
  for (const img of $("chartSections").querySelectorAll(".thumb img")) {
    img.addEventListener("error", () => { img.style.display = "none"; }, { once: true });
  }
  emit("charts-rendered", { icao: currentIcao, data });
  const view = $("view-charts");
  if (heroWasHidden && !keepScroll && view && view.scrollTop < 40) {
    view.scrollTo({ top: 0, behavior: "auto" });
  }
}

export async function renderAirportCharts(icao, { force = false, keepScroll = false } = {}) {
  const key = normalizeIcao(icao);
  currentIcao = key;
  const token = ++renderToken;
  if (!key) {
    currentData = null;
    $("airportHero").classList.add("hidden");
    $("chartSections").innerHTML = "";
    $("chartsLoading").classList.add("hidden");
    renderNotices(null);
    showEmpty("noAirport");
    emit("charts-rendered", { icao: "", data: null });
    return;
  }
  const cached = state.chartsByIcao.get(key);
  if (cached && !force) {
    $("chartsEmpty").classList.add("hidden");
    renderData(cached, { keepScroll });
    return;
  }
  if (!cached) {
    $("chartsEmpty").classList.add("hidden");
    $("chartsLoading").classList.remove("hidden");
    $("chartSections").innerHTML = "";
  }
  try {
    const data = await loadCharts(key, { force });
    if (token !== renderToken) return;
    renderData(data, { keepScroll });
  } catch (err) {
    if (token !== renderToken) return;
    $("chartsLoading").classList.add("hidden");
    $("chartSections").innerHTML = "";
    showEmpty("notFound");
    toastError(err);
  }
  emit("charts-rendered", { icao: key, data: state.chartsByIcao.get(key) || null });
}

export function scrollToCategory(category) {
  if (!category || category === "all") {
    const view = $("view-charts");
    if (view) view.scrollTo({ top: 0, behavior: "smooth" });
    return;
  }
  const el = document.getElementById("cat-" + category);
  if (el) el.scrollIntoView({ behavior: "smooth", block: "start" });
}

function openChartById(id, calibrate) {
  if (!currentData) return;
  const chart = (currentData.charts || []).find((item) => item.id === id);
  if (chart) openChart(chart, { calibrate });
}

/* ------------------------------------------------------------------ */
/* viewer                                                             */
/* ------------------------------------------------------------------ */

function bindStaticUi() {
  $("emptySettings").addEventListener("click", () => hooks.openSettings && hooks.openSettings());
  $("heroAirportMap").addEventListener("click", () => hooks.showAirport && hooks.showAirport());
  $("chartSections").addEventListener("click", (event) => {
    const calBtn = event.target.closest("[data-calibrate]");
    if (calBtn) { openChartById(calBtn.dataset.calibrate, true); return; }
    const act = event.target.closest("[data-act]");
    if (act) { openChartById(act.dataset.chartId, act.dataset.act === "calibrate"); return; }
    const open = event.target.closest("[data-open]");
    if (open) openChartById(open.dataset.open, false);
  });
}

function bindViewerUi() {
  $("viewerClose").addEventListener("click", closeViewer);
  $("viewerCalibrate").addEventListener("click", () => {
    if (calib.active) stopCalibration();
    else startCalibration();
  });
  $("viewerPrev").addEventListener("click", () => gotoPage(viewer.page - 1));
  $("viewerNext").addEventListener("click", () => gotoPage(viewer.page + 1));
  $("viewerZoomIn").addEventListener("click", () => {
    const stage = $("viewerStage");
    const rect = stage.getBoundingClientRect();
    zoomAt(rect.left + rect.width / 2, rect.top + rect.height / 2, 1.4);
  });
  $("viewerZoomOut").addEventListener("click", () => {
    const stage = $("viewerStage");
    const rect = stage.getBoundingClientRect();
    zoomAt(rect.left + rect.width / 2, rect.top + rect.height / 2, 1 / 1.4);
  });
  $("viewerFit").addEventListener("click", () => fitViewer());
  $("viewerOwnship").addEventListener("click", () => {
    const next = !state.config.showOwnship;
    saveConfig({ showOwnship: next });
    $("viewerOwnship").classList.toggle("active", next);
    viewer.outside = false;
    updateOwnship(sampleAircraft());
    refreshHint();
  });

  const stage = $("viewerStage");
  stage.addEventListener("pointerdown", onPointerDown);
  stage.addEventListener("pointermove", onPointerMove);
  stage.addEventListener("pointerup", (event) => onPointerUp(event, false));
  stage.addEventListener("pointercancel", (event) => onPointerUp(event, true));
  stage.addEventListener("wheel", (event) => {
    if (!viewer.open) return;
    event.preventDefault();
    const factor = Math.exp(-event.deltaY * (event.deltaMode === 1 ? 0.05 : 0.0016));
    zoomAt(event.clientX, event.clientY, factor);
  }, { passive: false });
  stage.addEventListener("dblclick", (event) => {
    if (!viewer.open || calib.active) return;
    zoomAt(event.clientX, event.clientY, 1.9);
  });

  $("calibClose").addEventListener("click", () => stopCalibration());
  $("calibUndo").addEventListener("click", () => {
    calib.points.pop();
    calib.selected = nextPendingIndex();
    updateCalibUi();
    renderCalibMarkers();
  });
  $("calibClear").addEventListener("click", () => {
    calib.points = [];
    calib.selected = -1;
    updateCalibUi();
    renderCalibMarkers();
  });
  $("calibSave").addEventListener("click", saveCalibrationPoints);
  $("calibClearSaved").addEventListener("click", clearSavedCalibration);
  $("calibUseAircraft").addEventListener("click", useAircraftPosition);
  $("calibRefList").addEventListener("click", (event) => {
    const chip = event.target.closest("[data-ref]");
    if (!chip) return;
    const ref = calib.refs && calib.refs[Number(chip.dataset.ref)];
    if (ref) assignReference(ref);
  });
  $("calibPoints").addEventListener("click", (event) => {
    const row = event.target.closest("[data-point]");
    if (!row) return;
    const index = Number(row.dataset.point);
    if (calib.points[index] && !hasGeo(calib.points[index])) {
      calib.selected = index;
      updateCalibUi();
    }
  });
}

function viewerImageWidth() {
  const base = Math.max(window.innerWidth || 360, 360);
  const dpr = Math.min(window.devicePixelRatio || 1, 3);
  return Math.min(3000, Math.max(1600, Math.round(base * dpr * 1.4)));
}

export function openChart(chart, { calibrate = false } = {}) {
  if (!chart) return;
  if (viewer.open) stopCalibration();
  viewer.open = true;
  viewer.chart = chart;
  viewer.icao = currentIcao || state.activeIcao || "";
  viewer.page = 1;
  viewer.pageCount = 1;
  viewer.imgW = 0;
  viewer.imgH = 0;
  viewer.entry = null;
  viewer.outside = false;
  viewer.view = { scale: 1, x: 0, y: 0 };
  const root = $("viewer");
  root.classList.remove("hidden");
  root.setAttribute("aria-hidden", "false");
  document.body.style.overflow = "hidden";
  $("viewerImage").removeAttribute("src");
  $("viewerOverlay").innerHTML = "";
  $("viewerError").classList.add("hidden");
  $("viewerError").innerHTML = "";
  $("viewerLoading").classList.remove("hidden");
  $("calibPanel").classList.add("hidden");
  $("calibHint").classList.add("hidden");
  $("viewerStage").classList.remove("calibrating");
  applyChrome();
  loadViewerImage(1).then(() => {
    if (viewer.open && calibrate && chart.category === "taxi") startCalibration();
  });
}

export function closeViewer() {
  if (!viewer.open) return;
  stopCalibration(true);
  viewer.open = false;
  viewer.chart = null;
  viewer.entry = null;
  viewer.reqToken += 1;
  $("viewer").classList.add("hidden");
  $("viewer").setAttribute("aria-hidden", "true");
  document.body.style.overflow = "";
  $("viewerOverlay").innerHTML = "";
  $("viewerImage").removeAttribute("src");
  $("calibPanel").classList.add("hidden");
  $("calibHint").classList.add("hidden");
  $("viewerLoading").classList.add("hidden");
  $("viewerError").classList.add("hidden");
  viewer.outside = false;
}

export function isViewerOpen() {
  return viewer.open;
}

function applyChrome() {
  const chart = viewer.chart;
  if (!chart) return;
  $("viewerTitle").textContent = chart.title;
  const bits = [chart.file || "", chart.pdf ? "PDF" : String(chart.ext || "").replace(".", "").toUpperCase()];
  $("viewerSub").textContent = bits.filter(Boolean).join(" · ");
  $("viewerCalibrate").classList.toggle("hidden", chart.category !== "taxi");
  $("viewerOwnship").classList.toggle("hidden", !(chart.groundPlan && chart.calibration));
  $("viewerOwnship").classList.toggle("active", state.config.showOwnship !== false);
  updatePager();
}

function refreshViewerTexts() {
  if (!viewer.open) return;
  applyChrome();
  updateCalibUi();
}

function updatePager() {
  const multi = viewer.pageCount > 1;
  $("viewerPageSep").classList.toggle("hidden", !multi);
  $("viewerPrev").classList.toggle("hidden", !multi);
  $("viewerNext").classList.toggle("hidden", !multi);
  $("viewerPage").classList.toggle("hidden", !multi);
  if (multi) {
    $("viewerPage").textContent = t("viewer.page", { i: viewer.page, n: viewer.pageCount });
    $("viewerPrev").disabled = viewer.page <= 1;
    $("viewerNext").disabled = viewer.page >= viewer.pageCount;
  }
}

async function loadViewerImage(page, { force = false } = {}) {
  const chart = viewer.chart;
  if (!chart) return;
  const token = ++viewer.reqToken;
  const width = viewerImageWidth();
  const key = `${chart.id}|${width}|${page}`;
  const cached = !force ? imageCache.get(key) : null;
  $("viewerLoading").classList.remove("hidden");
  $("viewerError").classList.add("hidden");
  try {
    const headers = {};
    if (cached && cached.etag) headers["If-None-Match"] = cached.etag;
    const res = await fetch(api.chartUrl(chart.id, { width, page }), { headers, cache: "no-store" });
    let entry = null;
    if (res.status === 304 && cached) {
      entry = cached;
    } else {
      if (!res.ok) {
        let message = `HTTP ${res.status}`;
        try {
          const body = await res.json();
          if (body && body.error) message = body.error;
        } catch { /* html error page */ }
        throw new Error(message);
      }
      const blob = await res.blob();
      if (cached && cached.url) URL.revokeObjectURL(cached.url);
      entry = {
        url: URL.createObjectURL(blob),
        etag: res.headers.get("ETag") || "",
        pages: Math.max(1, Number(res.headers.get("X-Chart-Pages")) || 1),
        width: Number(res.headers.get("X-Chart-Width")) || 0,
        height: Number(res.headers.get("X-Chart-Height")) || 0,
        bytes: blob.size
      };
      imageCache.set(key, entry);
      pruneImageCache();
    }
    imageCache.delete(key);
    imageCache.set(key, entry);
    if (token !== viewer.reqToken || !viewer.open || viewer.chart !== chart) return;
    viewer.entry = entry;
    viewer.page = page;
    viewer.pageCount = entry.pages || 1;
    const img = $("viewerImage");
    if (img.src !== entry.url) {
      img.src = entry.url;
      await img.decode().catch(() => {});
    }
    if (token !== viewer.reqToken) return;
    viewer.imgW = entry.width || img.naturalWidth || 1;
    viewer.imgH = entry.height || img.naturalHeight || 1;
    $("viewerContent").style.width = viewer.imgW + "px";
    $("viewerContent").style.height = viewer.imgH + "px";
    $("viewerOverlay").setAttribute("viewBox", `0 0 ${viewer.imgW} ${viewer.imgH}`);
    $("viewerLoading").classList.add("hidden");
    updatePager();
    fitViewer();
    updateOwnship(sampleAircraft());
    updateCalibUi();
  } catch (err) {
    if (token !== viewer.reqToken) return;
    $("viewerLoading").classList.add("hidden");
    showViewerError(err);
  }
}

function showViewerError(err) {
  const box = $("viewerError");
  box.innerHTML = "";
  const strong = document.createElement("strong");
  strong.textContent = t("viewer.error");
  const detail = document.createElement("div");
  detail.textContent = err && err.message ? err.message : String(err);
  const retry = document.createElement("button");
  retry.type = "button";
  retry.className = "ghost-btn small";
  retry.textContent = t("common.retry");
  retry.addEventListener("click", () => loadViewerImage(viewer.page, { force: true }));
  box.append(strong, detail, retry);
  box.classList.remove("hidden");
}

function pruneImageCache() {
  while (imageCache.size > IMAGE_CACHE_LIMIT) {
    let oldestKey = null;
    for (const [key, entry] of imageCache) {
      if (entry === viewer.entry) continue;
      oldestKey = key;
      break;
    }
    if (!oldestKey) break;
    const entry = imageCache.get(oldestKey);
    imageCache.delete(oldestKey);
    if (entry && entry.url) URL.revokeObjectURL(entry.url);
  }
}

function gotoPage(page) {
  if (!viewer.open || page < 1 || page > viewer.pageCount || page === viewer.page) return;
  loadViewerImage(page);
}

function fitViewer() {
  if (!viewer.open || !viewer.imgW) return;
  const stage = $("viewerStage");
  const rect = stage.getBoundingClientRect();
  if (!rect.width || !rect.height) return;
  const pad = window.innerWidth < 700 ? 10 : 24;
  const scale = Math.min((rect.width - pad * 2) / viewer.imgW, (rect.height - pad * 2) / viewer.imgH);
  viewer.fitScale = Math.max(0.02, scale);
  viewer.view.scale = viewer.fitScale;
  viewer.view.x = (rect.width - viewer.imgW * viewer.view.scale) / 2;
  viewer.view.y = (rect.height - viewer.imgH * viewer.view.scale) / 2;
  applyViewerTransform();
}

function zoomAt(clientX, clientY, factor) {
  if (!viewer.open || !viewer.imgW) return;
  const stage = $("viewerStage");
  const rect = stage.getBoundingClientRect();
  const sx = clientX - rect.left;
  const sy = clientY - rect.top;
  const before = viewer.view;
  const imgX = (sx - before.x) / before.scale;
  const imgY = (sy - before.y) / before.scale;
  const min = viewer.fitScale * 0.5;
  const max = Math.max(4, viewer.fitScale * 14);
  const scale = Math.min(max, Math.max(min, before.scale * factor));
  if (Math.abs(scale - before.scale) < 1e-5) return;
  viewer.view.scale = scale;
  viewer.view.x = sx - imgX * scale;
  viewer.view.y = sy - imgY * scale;
  applyViewerTransform();
}

function applyViewerTransform() {
  const content = $("viewerContent");
  const { x, y, scale } = viewer.view;
  content.style.transform = `translate(${x}px, ${y}px) scale(${scale})`;
  renderCalibMarkers();
  drawOwnship();
}

function onPointerDown(event) {
  if (!viewer.open) return;
  if (event.pointerType === "mouse" && event.button !== 0) return;
  const stage = $("viewerStage");
  if (stage.setPointerCapture) {
    try { stage.setPointerCapture(event.pointerId); } catch { /* already captured */ }
  }
  pointers.set(event.pointerId, {
    x: event.clientX, y: event.clientY,
    lastX: event.clientX, lastY: event.clientY,
    startX: event.clientX, startY: event.clientY,
    moved: false
  });
  if (pointers.size === 1) {
    pinch = null;
    pinchHappened = false;
    stage.classList.add("dragging");
  } else if (pointers.size === 2) {
    pinchHappened = true;
    stage.classList.remove("dragging");
    const [a, b] = [...pointers.values()];
    pinch = {
      dist: Math.hypot(a.x - b.x, a.y - b.y) || 1,
      start: { ...viewer.view }
    };
  }
}

function onPointerMove(event) {
  const entry = pointers.get(event.pointerId);
  if (!entry) return;
  entry.x = event.clientX;
  entry.y = event.clientY;
  if (!entry.moved && Math.hypot(entry.x - entry.startX, entry.y - entry.startY) > 6) {
    entry.moved = true;
  }
  if (pointers.size >= 2 && pinch) {
    const stage = $("viewerStage");
    const rect = stage.getBoundingClientRect();
    const [a, b] = [...pointers.values()];
    const dist = Math.hypot(a.x - b.x, a.y - b.y) || 1;
    const midX = (a.x + b.x) / 2;
    const midY = (a.y + b.y) / 2;
    const start = pinch.start;
    const min = viewer.fitScale * 0.5;
    const max = Math.max(4, viewer.fitScale * 14);
    const scale = Math.min(max, Math.max(min, start.scale * (dist / pinch.dist)));
    const imgX = (midX - rect.left - start.x) / start.scale;
    const imgY = (midY - rect.top - start.y) / start.scale;
    viewer.view.scale = scale;
    viewer.view.x = (midX - rect.left) - imgX * scale;
    viewer.view.y = (midY - rect.top) - imgY * scale;
    applyViewerTransform();
    return;
  }
  if (pointers.size === 1) {
    const dx = entry.x - entry.lastX;
    const dy = entry.y - entry.lastY;
    entry.lastX = entry.x;
    entry.lastY = entry.y;
    if (dx || dy) {
      viewer.view.x += dx;
      viewer.view.y += dy;
      applyViewerTransform();
    }
  }
}

function onPointerUp(event, cancelled) {
  const entry = pointers.get(event.pointerId);
  const wasTap = !!entry && !entry.moved && !pinchHappened && !cancelled;
  pointers.delete(event.pointerId);
  const stage = $("viewerStage");
  if (pointers.size < 2) pinch = null;
  if (pointers.size === 1) {
    const rest = [...pointers.values()][0];
    rest.lastX = rest.x;
    rest.lastY = rest.y;
    stage.classList.add("dragging");
  } else if (pointers.size === 0) {
    stage.classList.remove("dragging");
    pinchHappened = false;
  }
  if (wasTap && calib.active && pointers.size === 0) {
    addCalibrationPoint(event.clientX, event.clientY);
  }
}

function onViewerKey(event) {
  if (!viewer.open || event.defaultPrevented) return;
  if (event.key === "Escape") {
    event.preventDefault();
    if (calib.active) stopCalibration();
    else closeViewer();
    return;
  }
  if (calib.active) return;
  if (event.key === "ArrowLeft") { event.preventDefault(); gotoPage(viewer.page - 1); }
  else if (event.key === "ArrowRight") { event.preventDefault(); gotoPage(viewer.page + 1); }
  else if (event.key === "+" || event.key === "=") {
    const rect = $("viewerStage").getBoundingClientRect();
    zoomAt(rect.left + rect.width / 2, rect.top + rect.height / 2, 1.3);
  } else if (event.key === "-") {
    const rect = $("viewerStage").getBoundingClientRect();
    zoomAt(rect.left + rect.width / 2, rect.top + rect.height / 2, 1 / 1.3);
  } else if (event.key === "f" || event.key === "F") {
    fitViewer();
  }
}

function onViewerResize() {
  if (viewer.open && viewer.imgW) fitViewer();
}

/* ------------------------------------------------------------------ */
/* overlay: calibration markers and ownship                           */
/* ------------------------------------------------------------------ */

function overlayScale() {
  return 1 / Math.max(1e-6, viewer.view.scale);
}

function calibrationAspectOk(calibration) {
  if (!calibration || !calibration.aspect || !viewer.imgW || !viewer.imgH) return false;
  const aspect = viewer.imgW / viewer.imgH;
  return Math.abs(aspect - calibration.aspect) / calibration.aspect < 0.03;
}

export function updateOwnship(aircraft) {
  viewer.outside = false;
  if (!viewer.open || !viewer.chart || !viewer.imgW) { clearOwnship(); refreshHint(); return; }
  if (!viewer.chart.groundPlan || state.config.showOwnship === false) { clearOwnship(); refreshHint(); return; }
  const calibration = viewer.chart.calibration;
  if (!calibration || !calibrationAspectOk(calibration)) { clearOwnship(); refreshHint(); return; }
  if (!aircraft || !aircraft.valid) { clearOwnship(); refreshHint(); return; }
  const uv = uvFromCalibration(calibration, aircraft.lat, aircraft.lon);
  if (!uv || !Number.isFinite(uv.u) || !Number.isFinite(uv.v) ||
      uv.u < 0 || uv.u > 1 || uv.v < 0 || uv.v > 1) {
    clearOwnship();
    viewer.outside = true;
    refreshHint();
    return;
  }
  drawOwnshipAt(uv.u * viewer.imgW, uv.v * viewer.imgH, aircraft.heading || 0);
  refreshHint();
}

function overlaySvg() {
  return $("viewerOverlay");
}

function clearOwnship() {
  const group = document.getElementById("ovOwnship");
  if (group) group.innerHTML = "";
}

function drawOwnship() {
  if (!viewer.open || !viewer.chart || !viewer.chart.calibration) return;
  if (state.config.showOwnship === false) return;
  const group = document.getElementById("ovOwnship");
  if (!group || !group.firstChild) {
    updateOwnship(sampleAircraft());
    return;
  }
  const svg = overlaySvg();
  const point = group.dataset.u && group.dataset.v
    ? { x: Number(group.dataset.u) * viewer.imgW, y: Number(group.dataset.v) * viewer.imgH }
    : null;
  if (!point) return;
  drawOwnshipAt(point.x, point.y, Number(group.dataset.heading) || 0);
}

function drawOwnshipAt(x, y, heading) {
  const svg = overlaySvg();
  if (!svg) return;
  let group = document.getElementById("ovOwnship");
  if (!group) {
    group = document.createElementNS("http://www.w3.org/2000/svg", "g");
    group.setAttribute("id", "ovOwnship");
    svg.appendChild(group);
  }
  group.dataset.u = x / viewer.imgW;
  group.dataset.v = y / viewer.imgH;
  group.dataset.heading = heading;
  const k = overlayScale();
  const size = 13 * k;
  group.innerHTML = "";
  group.setAttribute("transform", `translate(${x} ${y}) rotate(${heading})`);
  const ring = document.createElementNS("http://www.w3.org/2000/svg", "circle");
  ring.setAttribute("class", "ownship-ring");
  ring.setAttribute("r", String(size * 1.9));
  ring.setAttribute("stroke-width", String(1.6 * k));
  const path = document.createElementNS("http://www.w3.org/2000/svg", "path");
  path.setAttribute("class", "ownship-tri");
  path.setAttribute("d", `M0 ${-size} L ${size * 0.72} ${size * 0.92} L 0 ${size * 0.4} L ${-size * 0.72} ${size * 0.92} Z`);
  path.setAttribute("stroke-width", String(1.4 * k));
  group.append(ring, path);
}

function renderCalibMarkers() {
  const svg = overlaySvg();
  if (!svg || !viewer.open) return;
  let group = document.getElementById("ovCalib");
  if (!group) {
    group = document.createElementNS("http://www.w3.org/2000/svg", "g");
    group.setAttribute("id", "ovCalib");
    svg.appendChild(group);
  }
  group.innerHTML = "";
  if (!calib.active || !viewer.imgW) return;
  const k = overlayScale();
  const points = calib.points.map((point) => ({ x: point.u * viewer.imgW, y: point.v * viewer.imgH }));
  if (points.length > 1) {
    const line = document.createElementNS("http://www.w3.org/2000/svg", "polyline");
    line.setAttribute("class", "calib-line");
    line.setAttribute("points", points.map((point) => `${point.x},${point.y}`).join(" "));
    line.setAttribute("stroke-width", String(1.8 * k));
    line.setAttribute("stroke-dasharray", `${8 * k} ${6 * k}`);
    group.appendChild(line);
  }
  points.forEach((point, index) => {
    const marker = document.createElementNS("http://www.w3.org/2000/svg", "g");
    marker.setAttribute("class", "calib-marker");
    marker.setAttribute("transform", `translate(${point.x} ${point.y})`);
    const circle = document.createElementNS("http://www.w3.org/2000/svg", "circle");
    circle.setAttribute("class", "fill");
    circle.setAttribute("r", String(12 * k));
    circle.setAttribute("stroke-width", String(2 * k));
    const text = document.createElementNS("http://www.w3.org/2000/svg", "text");
    text.setAttribute("font-size", String(13 * k));
    text.textContent = String(index + 1);
    marker.append(circle, text);
    group.appendChild(marker);
  });
  const own = document.getElementById("ovOwnship");
  if (own && group.nextSibling !== own) svg.appendChild(own);
}

/* ------------------------------------------------------------------ */
/* calibration flow                                                   */
/* ------------------------------------------------------------------ */

function hasGeo(point) {
  return !!point && Number.isFinite(point.lat) && Number.isFinite(point.lon);
}

function nextPendingIndex() {
  return calib.points.findIndex((point) => !hasGeo(point));
}

function startCalibration() {
  const chart = viewer.chart;
  if (!chart) return;
  if (chart.category !== "taxi") {
    toast(t("calib.onlyTaxi"), "warn");
    return;
  }
  if (!viewer.imgW) {
    toast(t("viewer.loading"), "info", 1500);
    return;
  }
  calib.active = true;
  calib.points = [];
  calib.selected = -1;
  calib.refs = null;
  calib.refsLoading = true;
  calib.saving = false;
  $("viewerStage").classList.add("calibrating");
  $("calibPanel").classList.remove("hidden");
  $("viewerCalibrate").classList.add("active");
  updateCalibUi();
  renderCalibMarkers();
  ensureReferences(viewer.icao)
    .then((data) => {
      if (!calib.active) return;
      calib.refs = Array.isArray(data.items) ? data.items : [];
      calib.refsLoading = false;
      updateCalibUi();
    })
    .catch(() => {
      if (!calib.active) return;
      calib.refs = [];
      calib.refsLoading = false;
      updateCalibUi();
    });
}

function stopCalibration(silent = false) {
  const wasActive = calib.active;
  calib.active = false;
  calib.points = [];
  calib.selected = -1;
  calib.refs = null;
  calib.refsLoading = false;
  calib.saving = false;
  $("viewerStage").classList.remove("calibrating");
  $("calibPanel").classList.add("hidden");
  $("viewerCalibrate").classList.remove("active");
  if (viewer.open) $("viewerCalibrate").classList.toggle("hidden", !viewer.chart || viewer.chart.category !== "taxi");
  $("calibHint").classList.add("hidden");
  renderCalibMarkers();
  if (wasActive && !silent) refreshHint();
}

function addCalibrationPoint(clientX, clientY) {
  if (!calib.active || !viewer.imgW || calib.points.length >= 12) return;
  const stage = $("viewerStage");
  const rect = stage.getBoundingClientRect();
  const x = (clientX - rect.left - viewer.view.x) / viewer.view.scale;
  const y = (clientY - rect.top - viewer.view.y) / viewer.view.scale;
  const u = x / viewer.imgW;
  const v = y / viewer.imgH;
  if (u < 0 || u > 1 || v < 0 || v > 1) return;
  calib.points.push({ u, v, lat: null, lon: null, label: "" });
  calib.selected = calib.points.length - 1;
  updateCalibUi();
  renderCalibMarkers();
}

function assignReference(ref) {
  const index = calib.selected >= 0 && !hasGeo(calib.points[calib.selected])
    ? calib.selected
    : calib.points.findIndex((point) => !hasGeo(point));
  if (index < 0) return;
  const point = calib.points[index];
  point.lat = Number(ref.lat);
  point.lon = Number(ref.lon);
  point.label = String(ref.label || "");
  calib.selected = nextPendingIndex();
  updateCalibUi();
  renderCalibMarkers();
}

function useAircraftPosition() {
  const aircraft = state.aircraft;
  if (!calib.active) return;
  if (!aircraft || !aircraft.valid || !aircraft.onGround) {
    toast(t("calib.aircraftUnavailable"), "warn");
    return;
  }
  assignReference({
    label: t("calib.refAircraft"),
    lat: aircraft.lat,
    lon: aircraft.lon
  });
}

function updateCalibUi() {
  if (!viewer.open) return;
  const chart = viewer.chart;
  const panel = $("calibPanel");
  if (!calib.active) {
    panel.classList.add("hidden");
    return;
  }
  panel.classList.remove("hidden");
  const intro = panel.querySelector(".calib-intro");
  if (intro) intro.textContent = chart && chart.calibrated ? t("calib.introExisting") : t("calib.intro");

  const pointsHost = $("calibPoints");
  pointsHost.innerHTML = calib.points.map((point, index) => {
    const label = hasGeo(point)
      ? (point.label || `${point.lat.toFixed(4)}, ${point.lon.toFixed(4)}`)
      : t("calib.pending");
    const coord = hasGeo(point)
      ? `${point.lat.toFixed(4)} ${point.lon.toFixed(4)}`
      : `u ${point.u.toFixed(3)} v ${point.v.toFixed(3)}`;
    const active = index === calib.selected ? ' style="border-color:#2cc6e5;background:rgba(44,198,229,.06)"' : "";
    return `<div class="calib-point${hasGeo(point) ? "" : " pending"}" data-point="${index}"${active}>
      <span class="num">${index + 1}</span>
      <span class="label">${escapeHtml(label)}</span>
      <span class="coord">${escapeHtml(coord)}</span>
    </div>`;
  }).join("");

  const pending = nextPendingIndex();
  const refsBox = $("calibRefs");
  const showRefs = calib.points.length > 0;
  refsBox.classList.toggle("hidden", !showRefs);
  if (showRefs) {
    const list = $("calibRefList");
    if (calib.refsLoading) {
      list.innerHTML = `<span class="modal-hint">${escapeHtml(t("calib.refLoading"))}</span>`;
    } else if (!calib.refs || !calib.refs.length) {
      list.innerHTML = `<span class="modal-hint">${escapeHtml(t("calib.refNone"))}</span>`;
    } else {
      list.innerHTML = calib.refs.map((ref, index) => `
        <button type="button" class="ref-chip" data-ref="${index}" title="${escapeHtml(formatCoord(ref.lat, ref.lon))}">${escapeHtml(ref.label)}</button>`).join("");
    }
  }
  const aircraftBtn = $("calibUseAircraft");
  const canUseAircraft = !!(state.aircraft && state.aircraft.valid && state.aircraft.onGround && pending >= 0);
  aircraftBtn.disabled = !canUseAircraft;
  aircraftBtn.classList.toggle("hidden", pending < 0);

  const assigned = calib.points.filter(hasGeo).length;
  const save = $("calibSave");
  save.disabled = calib.saving || calib.points.length < 2 || assigned !== calib.points.length;
  save.textContent = calib.saving ? t("calib.saving") : t("calib.save");
  $("calibUndo").disabled = calib.saving || calib.points.length === 0;
  $("calibClear").disabled = calib.saving || calib.points.length === 0;
  $("calibClearSaved").classList.toggle("hidden", !(chart && chart.calibrated));
  $("calibClearSaved").disabled = calib.saving;
  refreshHint();
}

function refreshHint() {
  const hint = $("calibHint");
  if (!hint) return;
  if (calib.active) {
    hint.classList.remove("hidden");
    if (!calib.points.length) hint.textContent = t("calib.tapChart");
    else if (nextPendingIndex() >= 0) {
      hint.textContent = t("calib.pointPlaced", { i: nextPendingIndex() + 1 });
    } else if (calib.points.length < 2) {
      hint.textContent = t("calib.step2");
    } else {
      hint.textContent = t("calib.stepMore");
    }
    return;
  }
  if (viewer.open && viewer.outside) {
    hint.textContent = t("viewer.outside");
    hint.classList.remove("hidden");
  } else {
    hint.classList.add("hidden");
  }
}

async function saveCalibrationPoints() {
  const chart = viewer.chart;
  if (!chart || !viewer.imgW || !viewer.imgH) return;
  if (calib.points.length < 2) { toast(t("calib.needTwo"), "warn"); return; }
  if (calib.points.some((point) => !hasGeo(point))) { toast(t("calib.needRefs"), "warn"); return; }
  calib.saving = true;
  updateCalibUi();
  try {
    const out = await api.saveCalibration({
      chartId: chart.id,
      aspect: viewer.imgW / viewer.imgH,
      points: calib.points.map((point, index) => ({
        u: point.u,
        v: point.v,
        lat: point.lat,
        lon: point.lon,
        label: point.label || t("calib.point", { i: index + 1 })
      }))
    });
    toast(out.warning
      ? t("calib.savedLocal")
      : calib.points.length >= 3
        ? t("calib.savedWarp", { n: out.siblings })
        : t("calib.saved", { rms: out.rms, n: out.siblings }),
      out.warning ? "warn" : "ok");
    await refreshAfterCalibration();
    stopCalibration(true);
    if (viewer.open) updateOwnship(sampleAircraft());
  } catch (err) {
    toastError(err);
  } finally {
    calib.saving = false;
    updateCalibUi();
  }
}

async function clearSavedCalibration() {
  const chart = viewer.chart;
  if (!chart || !chart.calibrated) return;
  const ok = await confirmDialog(t("calib.removeSaved"), {
    okLabel: t("calib.removeSaved"),
    danger: true
  });
  if (!ok) return;
  try {
    await api.clearCalibration(chart.id);
    toast(t("calib.cleared"), "ok");
    calib.points = [];
    calib.selected = -1;
    await refreshAfterCalibration();
    updateCalibUi();
    renderCalibMarkers();
    updateOwnship(sampleAircraft());
  } catch (err) {
    toastError(err);
  }
}

async function refreshAfterCalibration() {
  const icao = viewer.icao || currentIcao;
  if (!icao) return;
  try {
    const data = await loadCharts(icao, { force: true });
    if (currentIcao === icao) renderData(data, { keepScroll: true });
    if (viewer.open && viewer.chart) {
      const fresh = (data.charts || []).find((chart) => chart.id === viewer.chart.id);
      if (fresh) {
        viewer.chart = fresh;
        applyChrome();
      }
    }
    emit("calibration", { icao });
  } catch (err) {
    toastError(err);
  }
}