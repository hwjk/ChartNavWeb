import * as api from "./api.js";

const CONFIG_KEY = "chartnav.config.v1";

const DEFAULTS = {
  dep: "",
  arr: "",
  active: "dep",
  lang: "zh",
  autoAirport: true,
  autoPhase: true,
  showOwnship: true
};

function readConfig() {
  try {
    const raw = localStorage.getItem(CONFIG_KEY);
    if (!raw) return { ...DEFAULTS };
    const parsed = JSON.parse(raw);
    return {
      ...DEFAULTS,
      ...parsed,
      dep: normalizeIcao(parsed.dep || ""),
      arr: normalizeIcao(parsed.arr || ""),
      active: parsed.active === "arr" ? "arr" : "dep",
      lang: parsed.lang === "en" ? "en" : "zh"
    };
  } catch {
    return { ...DEFAULTS };
  }
}

export const state = {
  config: readConfig(),
  view: "charts",
  connected: false,
  activeIcao: "",
  chartsByIcao: new Map(),
  chartPromises: new Map(),
  airportData: new Map(),
  airportPromises: new Map(),
  references: new Map(),
  referencesPromises: new Map(),
  airportsList: null,
  library: null,
  server: null,
  stats: null,
  airportIndex: null,
  aircraft: { valid: false, lat: 0, lon: 0, heading: 0, gs: 0, agl: 0, onGround: false },
  nearest: { icao: "", distanceNm: 0 },
  fmsDestination: "",
  samples: [],
  trail: [],
  lastTrailAt: 0,
  lastSnapshotAt: 0,
  chartsVersion: 0
};

const handlers = new Map();

export function on(event, fn) {
  if (!handlers.has(event)) handlers.set(event, new Set());
  handlers.get(event).add(fn);
  return () => handlers.get(event)?.delete(fn);
}

export function emit(event, payload) {
  const set = handlers.get(event);
  if (!set) return;
  for (const fn of set) {
    try { fn(payload); } catch (err) { console.error(event, err); }
  }
}

export function normalizeIcao(value) {
  return String(value || "").trim().toUpperCase().replace(/[^A-Z0-9]/g, "").slice(0, 6);
}

export function isValidIcao(value) {
  return /^[A-Z0-9]{4,6}$/.test(normalizeIcao(value));
}

export function saveConfig(patch, { silent = false } = {}) {
  state.config = { ...state.config, ...patch };
  try {
    localStorage.setItem(CONFIG_KEY, JSON.stringify(state.config));
  } catch { /* private mode: settings last for the session only */ }
  if (!silent) emit("config", state.config);
  return state.config;
}

export function activeRole() {
  return state.config.active === "arr" ? "arr" : "dep";
}

export function roleIcao(role) {
  return role === "arr" ? state.config.arr : state.config.dep;
}

export function setActiveAirport(icao, role = null) {
  const value = normalizeIcao(icao || "");
  if (!value) return;
  state.activeIcao = value;
  if (role && state.config[role] === value) {
    saveConfig({ active: role }, { silent: true });
  } else if (state.config.dep === value) {
    saveConfig({ active: "dep" }, { silent: true });
  } else if (state.config.arr === value) {
    saveConfig({ active: "arr" }, { silent: true });
  }
  emit("airport", value);
}

export async function loadCharts(icao, { force = false } = {}) {
  const key = normalizeIcao(icao);
  if (!key) return null;
  if (!force && state.chartsByIcao.has(key)) return state.chartsByIcao.get(key);
  if (state.chartPromises.has(key)) return state.chartPromises.get(key);
  const promise = api.getCharts(key)
    .then((data) => {
      state.chartsByIcao.set(key, data);
      state.chartPromises.delete(key);
      state.chartsVersion += 1;
      emit("charts", { icao: key, data });
      return data;
    })
    .catch((err) => {
      state.chartPromises.delete(key);
      throw err;
    });
  state.chartPromises.set(key, promise);
  return promise;
}

export async function ensureAirportData(icao, { force = false } = {}) {
  const key = normalizeIcao(icao);
  if (!key) return null;
  if (!force && state.airportData.has(key)) return state.airportData.get(key);
  if (!force && state.airportPromises.has(key)) return state.airportPromises.get(key);
  const promise = api.getAirport(key)
    .then((data) => {
      state.airportData.set(key, data);
      state.airportPromises.delete(key);
      emit("airportData", { icao: key, data });
      return data;
    })
    .catch((err) => {
      state.airportPromises.delete(key);
      throw err;
    });
  state.airportPromises.set(key, promise);
  return promise;
}

export async function ensureReferences(icao, { force = false } = {}) {
  const key = normalizeIcao(icao);
  if (!key) return null;
  if (!force && state.references.has(key)) return state.references.get(key);
  if (!force && state.referencesPromises.has(key)) return state.referencesPromises.get(key);
  const promise = api.getReferences(key)
    .then((data) => {
      state.references.set(key, data);
      state.referencesPromises.delete(key);
      return data;
    })
    .catch((err) => {
      state.referencesPromises.delete(key);
      throw err;
    });
  state.referencesPromises.set(key, promise);
  return promise;
}

export async function loadAirportList() {
  if (state.airportsList) return state.airportsList;
  const data = await api.getAirports();
  state.airportsList = data.airports || [];
  return state.airportsList;
}

export function ingestState(data) {
  if (!data || typeof data !== "object") return;
  if (data.server) state.server = data.server;
  if (data.stats) state.stats = data.stats;
  if (data.library) state.library = data.library;
  if (data.airportIndex) state.airportIndex = data.airportIndex;
  if (data.aircraft) state.aircraft = data.aircraft;
  if (data.nearest) state.nearest = data.nearest;
  if (typeof data.fmsDestination === "string") state.fmsDestination = data.fmsDestination;
}

export function pushSnapshot(data) {
  if (!data || !data.aircraft) return;
  ingestState(data);
  const at = performance.now();
  state.lastSnapshotAt = at;
  state.samples.push({ at, aircraft: data.aircraft });
  if (state.samples.length > 12) state.samples.shift();

  const aircraft = data.aircraft;
  if (aircraft.valid) {
    const last = state.trail[state.trail.length - 1];
    const moved = last ? distanceNm(last.lat, last.lon, aircraft.lat, aircraft.lon) * 1852 : Infinity;
    if (!last || at - state.lastTrailAt > 1000 || moved > 25) {
      state.trail.push({ lat: aircraft.lat, lon: aircraft.lon, t: Date.now() });
      state.lastTrailAt = at;
      if (state.trail.length > 320) state.trail.shift();
      emit("trail", state.trail);
    }
  }
  emit("snapshot", data);
}

function blendAngle(a, b, f) {
  let diff = ((b - a + 540) % 360) - 180;
  return (a + diff * f + 360) % 360;
}

function blendAircraft(a, b, f) {
  if (!a || !a.valid) return b;
  if (!b || !b.valid) return a;
  return {
    valid: true,
    lat: a.lat + (b.lat - a.lat) * f,
    lon: a.lon + (b.lon - a.lon) * f,
    heading: blendAngle(a.heading || 0, b.heading || 0, f),
    gs: (a.gs || 0) + ((b.gs || 0) - (a.gs || 0)) * f,
    agl: (a.agl || 0) + ((b.agl || 0) - (a.agl || 0)) * f,
    onGround: b.onGround
  };
}

export function sampleAircraft(nowMs = performance.now()) {
  const samples = state.samples;
  if (!samples.length) return state.aircraft && state.aircraft.valid ? state.aircraft : null;
  const target = nowMs - 110;
  let i = samples.length - 1;
  while (i > 0 && samples[i].at > target) i -= 1;
  const a = samples[i];
  const b = samples[Math.min(i + 1, samples.length - 1)];
  if (a === b) return b.aircraft;
  const span = Math.max(1, b.at - a.at);
  const f = Math.min(1, Math.max(0, (target - a.at) / span));
  return blendAircraft(a.aircraft, b.aircraft, f);
}

export function computePhase() {
  const aircraft = state.aircraft;
  if (!aircraft || !aircraft.valid) return "idle";
  if (aircraft.onGround) return "ground";
  const nearest = state.nearest || {};
  const fms = state.fmsDestination;
  const nm = Number(nearest.distanceNm) || 0;
  if (fms && nearest.icao === fms && nm < 30) return "approach";
  if (!fms && aircraft.agl < 2500 && nm < 15) return "approach";
  if (state.config.dep && nearest.icao === state.config.dep && aircraft.agl < 7000) {
    return "departure";
  }
  if (aircraft.agl >= 18000) return "cruise";
  return aircraft.agl < 9000 ? "departure" : "cruise";
}

export function categoryForPhase(phase) {
  switch (phase) {
    case "ground": return "taxi";
    case "departure": return "sid";
    case "approach": return "app";
    default: return null;
  }
}

/* WGS-84 geodetic <-> local ENU. Mirrors core/Geo.cpp exactly so a chart
   calibration solved by the server projects with the same metres in the
   browser; a local-radius approximation drifts several metres at km range. */
const WGS84_A = 6378137.0;
const WGS84_F = 1 / 298.257223563;
const WGS84_E2 = WGS84_F * (2 - WGS84_F);

function toEcef(latDeg, lonDeg) {
  const lat = latDeg * Math.PI / 180;
  const lon = lonDeg * Math.PI / 180;
  const sinLat = Math.sin(lat);
  const cosLat = Math.cos(lat);
  const n = WGS84_A / Math.sqrt(1 - WGS84_E2 * sinLat * sinLat);
  return {
    x: n * cosLat * Math.cos(lon),
    y: n * cosLat * Math.sin(lon),
    z: n * (1 - WGS84_E2) * sinLat
  };
}

export function enuFromLatLon(ref, lat, lon) {
  const origin = toEcef(ref.lat, ref.lon);
  const point = toEcef(lat, lon);
  const dx = point.x - origin.x;
  const dy = point.y - origin.y;
  const dz = point.z - origin.z;
  const latR = ref.lat * Math.PI / 180;
  const lonR = ref.lon * Math.PI / 180;
  const sinLat = Math.sin(latR);
  const cosLat = Math.cos(latR);
  const sinLon = Math.sin(lonR);
  const cosLon = Math.cos(lonR);
  return {
    e: -sinLon * dx + cosLon * dy,
    n: -sinLat * cosLon * dx - sinLat * sinLon * dy + cosLat * dz
  };
}

export function distanceNm(lat1, lon1, lat2, lon2) {
  const rad = Math.PI / 180;
  const dLat = (lat2 - lat1) * rad;
  const dLon = (lon2 - lon1) * rad;
  const sLat = Math.sin(dLat / 2);
  const sLon = Math.sin(dLon / 2);
  const h = sLat * sLat + Math.cos(lat1 * rad) * Math.cos(lat2 * rad) * sLon * sLon;
  return 2 * 3440.065 * Math.asin(Math.min(1, Math.sqrt(Math.max(0, h))));
}

/* Thin-plate spline rubber sheet through the calibration's control points.
   Taxi charts are often schematic: a global affine cannot put the runway ends
   and the aircraft anchor where the user actually clicked them. The spline
   passes exactly through every control point (so the aircraft reference is
   honoured to the pixel) and bends smoothly in between. ENU metres are scaled
   to kilometres for conditioning; v is solved in metric units (v / aspect). */
const tpsCache = new WeakMap();

function solveLinear(matrix, rhs) {
  const n = rhs.length;
  const a = matrix.map((row, i) => row.concat(rhs[i]));
  let largest = 0;
  for (const row of matrix) {
    for (const value of row) largest = Math.max(largest, Math.abs(value));
  }
  if (!(largest > 0) || !Number.isFinite(largest)) return null;
  for (let col = 0; col < n; col++) {
    let pivot = col;
    for (let row = col + 1; row < n; row++) {
      if (Math.abs(a[row][col]) > Math.abs(a[pivot][col])) pivot = row;
    }
    if (Math.abs(a[pivot][col]) <= 1e-12 * largest) return null;
    if (pivot !== col) {
      const swap = a[col];
      a[col] = a[pivot];
      a[pivot] = swap;
    }
    const diagonal = a[col][col];
    for (let row = col + 1; row < n; row++) {
      const factor = a[row][col] / diagonal;
      if (!factor) continue;
      for (let j = col; j <= n; j++) a[row][j] -= factor * a[col][j];
    }
  }
  const x = new Array(n).fill(0);
  for (let row = n - 1; row >= 0; row--) {
    let sum = a[row][n];
    for (let j = row + 1; j < n; j++) sum -= a[row][j] * x[j];
    x[row] = sum / a[row][row];
  }
  return x.every((value) => Number.isFinite(value)) ? x : null;
}

function splineKernel(r2) {
  // r²·ln(r²), with 0 on the kernel's diagonal.
  return r2 > 0 ? r2 * Math.log(r2) : 0;
}

function splineValue(tps, weights, x, y) {
  const n = tps.xs.length;
  let value = weights[n] + weights[n + 1] * x + weights[n + 2] * y;
  for (let i = 0; i < n; i++) {
    const dx = x - tps.xs[i];
    const dy = y - tps.ys[i];
    value += weights[i] * splineKernel(dx * dx + dy * dy);
  }
  return value;
}

function buildSpline(calibration) {
  const control = Array.isArray(calibration.control) ? calibration.control : null;
  const anchor = calibration.anchor;
  const aspect = Number(calibration.aspect) || 0;
  if (!control || !anchor || !(aspect > 0)) return null;
  const xs = [];
  const ys = [];
  const targetU = [];
  const targetV = [];
  for (const point of control) {
    if (!point || !Number.isFinite(point.u) || !Number.isFinite(point.v) ||
        !Number.isFinite(point.lat) || !Number.isFinite(point.lon)) {
      continue;
    }
    const { e, n } = enuFromLatLon(anchor, point.lat, point.lon);
    xs.push(e / 1000);
    ys.push(n / 1000);
    targetU.push(point.u);
    targetV.push(point.v / aspect);
  }
  const n = xs.length;
  if (n < 3) return null;
  const size = n + 3;
  const matrix = Array.from({ length: size }, () => new Array(size).fill(0));
  const rhsU = new Array(size).fill(0);
  const rhsV = new Array(size).fill(0);
  for (let i = 0; i < n; i++) {
    matrix[i][n] = 1;
    matrix[i][n + 1] = xs[i];
    matrix[i][n + 2] = ys[i];
    matrix[n][i] = 1;
    matrix[n + 1][i] = xs[i];
    matrix[n + 2][i] = ys[i];
    rhsU[i] = targetU[i];
    rhsV[i] = targetV[i];
    for (let j = 0; j < n; j++) {
      const dx = xs[i] - xs[j];
      const dy = ys[i] - ys[j];
      matrix[i][j] = splineKernel(dx * dx + dy * dy);
    }
  }
  const weightsU = solveLinear(matrix, rhsU);
  const weightsV = weightsU ? solveLinear(matrix, rhsV) : null;
  if (!weightsU || !weightsV) return null;
  const tps = { xs, ys, weightsU, weightsV, aspect };

  // A spline through contradictory points can fold the sheet. Check the
  // Jacobian's orientation on a coarse grid; if it flips anywhere, keep the
  // affine fit instead of drawing garbage.
  let minX = Infinity;
  let maxX = -Infinity;
  let minY = Infinity;
  let maxY = -Infinity;
  for (let i = 0; i < n; i++) {
    minX = Math.min(minX, xs[i]);
    maxX = Math.max(maxX, xs[i]);
    minY = Math.min(minY, ys[i]);
    maxY = Math.max(maxY, ys[i]);
  }
  const padX = Math.max(0.2, (maxX - minX) * 0.25);
  const padY = Math.max(0.2, (maxY - minY) * 0.25);
  let positive = 0;
  let negative = 0;
  let smallest = Infinity;
  let largest = 0;
  for (let ix = 0; ix <= 8; ix++) {
    for (let iy = 0; iy <= 8; iy++) {
      const x = minX - padX + (maxX - minX + 2 * padX) * ix / 8;
      const y = minY - padY + (maxY - minY + 2 * padY) * iy / 8;
      const h = 0.01;
      const ux = (splineValue(tps, weightsU, x + h, y) - splineValue(tps, weightsU, x - h, y)) / (2 * h);
      const uy = (splineValue(tps, weightsU, x, y + h) - splineValue(tps, weightsU, x, y - h)) / (2 * h);
      const vx = (splineValue(tps, weightsV, x + h, y) - splineValue(tps, weightsV, x - h, y)) / (2 * h);
      const vy = (splineValue(tps, weightsV, x, y + h) - splineValue(tps, weightsV, x, y - h)) / (2 * h);
      const det = ux * vy - uy * vx;
      if (!Number.isFinite(det)) return null;
      if (det > 0) positive += 1;
      else if (det < 0) negative += 1;
      const magnitude = Math.abs(det);
      smallest = Math.min(smallest, magnitude);
      largest = Math.max(largest, magnitude);
    }
  }
  if (positive && negative) return null;
  if (!(largest > 0) || smallest < 1e-9 * largest) return null;
  tps.minX = minX;
  tps.maxX = maxX;
  tps.minY = minY;
  tps.maxY = maxY;
  return tps;
}

function controlSpline(calibration) {
  if (tpsCache.has(calibration)) return tpsCache.get(calibration);
  let spline = null;
  try {
    spline = buildSpline(calibration);
  } catch {
    spline = null;
  }
  tpsCache.set(calibration, spline);
  return spline;
}

export function uvFromCalibration(calibration, lat, lon) {
  if (!calibration || !Array.isArray(calibration.m) || calibration.m.length < 6) return null;
  const ref = calibration.anchor;
  if (!ref) return null;
  const { e, n } = enuFromLatLon(ref, lat, lon);
  const spline = controlSpline(calibration);
  if (spline && Number.isFinite(spline.minX)) {
    // The spline is only trusted around the calibrated airport: far outside the
    // control points it extrapolates wildly, while the affine stays linear.
    const x = e / 1000;
    const y = n / 1000;
    const outsideX = x < spline.minX ? spline.minX - x : x > spline.maxX ? x - spline.maxX : 0;
    const outsideY = y < spline.minY ? spline.minY - y : y > spline.maxY ? y - spline.maxY : 0;
    if (Math.hypot(outsideX, outsideY) <= 2.0) {
      const u = splineValue(spline, spline.weightsU, x, y);
      const v = splineValue(spline, spline.weightsV, x, y) * spline.aspect;
      if (Number.isFinite(u) && Number.isFinite(v)) return { u, v };
    }
  }
  const m = calibration.m;
  return {
    u: m[0] * e + m[1] * n + m[2],
    v: m[3] * e + m[4] * n + m[5]
  };
}

export function formatNm(value) {
  const nm = Number(value) || 0;
  if (nm >= 100) return nm.toFixed(0);
  if (nm >= 10) return nm.toFixed(1);
  return nm.toFixed(2);
}

export function formatDuration(seconds) {
  const total = Math.max(0, Math.floor(Number(seconds) || 0));
  const h = Math.floor(total / 3600);
  const m = Math.floor((total % 3600) / 60);
  const s = total % 60;
  if (h > 0) return `${h}:${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
  return `${m}:${String(s).padStart(2, "0")}`;
}

export function formatCoord(lat, lon) {
  if (!Number.isFinite(lat) || !Number.isFinite(lon)) return "—";
  const ns = lat >= 0 ? "N" : "S";
  const ew = lon >= 0 ? "E" : "W";
  return `${Math.abs(lat).toFixed(4)}°${ns} ${Math.abs(lon).toFixed(4)}°${ew}`;
}

export function escapeHtml(value) {
  return String(value ?? "").replace(/[&<>"']/g, (ch) => ({
    "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
  })[ch]);
}

export function debounce(fn, wait) {
  let timer = 0;
  return (...args) => {
    clearTimeout(timer);
    timer = setTimeout(() => fn(...args), wait);
  };
}

export function throttle(fn, wait) {
  let last = 0;
  let pending = null;
  return (...args) => {
    const now = performance.now();
    if (now - last >= wait) {
      last = now;
      fn(...args);
    } else {
      clearTimeout(pending);
      pending = setTimeout(() => {
        last = performance.now();
        fn(...args);
      }, wait - (now - last));
    }
  };
}

export function hasCharts(icao) {
  const data = state.chartsByIcao.get(normalizeIcao(icao));
  return !!(data && data.charts && data.charts.length > 0);
}