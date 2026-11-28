import {
  state, on, ensureAirportData, escapeHtml, formatNm, throttle, enuFromLatLon
} from "./store.js";
import { t } from "./i18n.js";
import { toast } from "./ui.js";

const $ = (id) => document.getElementById(id);
const TAU = Math.PI * 2;
const D2R = Math.PI / 180;
const R2D = 180 / Math.PI;

let activeView = "charts";
let hooks = {};

/* ================================================================== */
/* airport canvas map                                                 */
/* ================================================================== */

const ap = {
  canvas: null,
  ctx: null,
  dpr: 1,
  cssW: 1,
  cssH: 1,
  icao: "",
  loadToken: 0,
  loading: false,
  data: null,
  view: { cx: 0, cy: 0, ppm: 0.2 },
  follow: true,
  fitted: false,
  dirty: true,
  lastDraw: 0,
  drag: null,
  pointers: new Map(),
  pinch: null,
  hintKey: "",
  hintAction: null,
  retryTimer: 0,
  hudAt: 0,
  nearestAt: 0
};

function bindAirportCanvas() {
  ap.canvas = $("airportCanvas");
  ap.ctx = ap.canvas.getContext("2d", { alpha: true, desynchronized: true });
  const stage = $("view-airport");
  const resize = () => resizeAirportCanvas();
  if (window.ResizeObserver) new ResizeObserver(resize).observe(stage);
  else window.addEventListener("resize", resize);
  resizeAirportCanvas();

  $("apFollow").addEventListener("click", () => {
    ap.follow = !ap.follow;
    $("apFollow").classList.toggle("active", ap.follow);
    if (ap.follow) {
      ap.fitted = false;
      ap.dirty = true;
    }
  });
  $("apReset").addEventListener("click", () => {
    setAirportFollow(false);
    fitAirportMap();
    requestAirportDraw();
  });
  $("airportHint").addEventListener("click", () => {
    if (ap.hintAction) ap.hintAction();
  });

  ap.canvas.addEventListener("pointerdown", (event) => {
    if (event.pointerType === "mouse" && event.button !== 0) return;
    if (ap.canvas.setPointerCapture) {
      try { ap.canvas.setPointerCapture(event.pointerId); } catch { /* ignore */ }
    }
    ap.pointers.set(event.pointerId, {
      x: event.clientX, y: event.clientY, lastX: event.clientX, lastY: event.clientY
    });
    if (ap.pointers.size === 1) {
      ap.pinch = null;
      ap.drag = { x: event.clientX, y: event.clientY };
    } else if (ap.pointers.size === 2) {
      ap.drag = null;
      const [a, b] = [...ap.pointers.values()];
      ap.pinch = { dist: Math.hypot(a.x - b.x, a.y - b.y) || 1 };
      setAirportFollow(false);
    }
  });
  ap.canvas.addEventListener("pointermove", (event) => {
    const entry = ap.pointers.get(event.pointerId);
    if (!entry) return;
    entry.x = event.clientX;
    entry.y = event.clientY;
    if (ap.pointers.size >= 2 && ap.pinch) {
      const [a, b] = [...ap.pointers.values()];
      const dist = Math.hypot(a.x - b.x, a.y - b.y) || 1;
      const factor = dist / ap.pinch.dist;
      ap.pinch.dist = dist;
      const midX = (a.x + b.x) / 2;
      const midY = (a.y + b.y) / 2;
      zoomAirportAt(midX, midY, factor);
      return;
    }
    if (ap.drag && ap.pointers.size === 1) {
      const dx = event.clientX - ap.drag.x;
      const dy = event.clientY - ap.drag.y;
      ap.drag = { x: event.clientX, y: event.clientY };
      if (dx || dy) {
        setAirportFollow(false);
        ap.view.cx -= dx / ap.view.ppm;
        ap.view.cy += dy / ap.view.ppm;
        requestAirportDraw();
      }
    }
    entry.lastX = event.clientX;
    entry.lastY = event.clientY;
  });
  const release = (event) => {
    ap.pointers.delete(event.pointerId);
    if (ap.pointers.size < 2) ap.pinch = null;
    if (ap.pointers.size === 0) ap.drag = null;
  };
  ap.canvas.addEventListener("pointerup", release);
  ap.canvas.addEventListener("pointercancel", release);
  ap.canvas.addEventListener("wheel", (event) => {
    if (activeView !== "airport") return;
    event.preventDefault();
    zoomAirportAt(event.clientX, event.clientY, Math.exp(-event.deltaY * 0.0016));
  }, { passive: false });
  ap.canvas.addEventListener("dblclick", (event) => {
    zoomAirportAt(event.clientX, event.clientY, 1.8);
  });
}

function resizeAirportCanvas() {
  const canvas = ap.canvas;
  if (!canvas) return;
  const stage = $("view-airport");
  const rect = stage.getBoundingClientRect();
  const dpr = Math.min(window.devicePixelRatio || 1, 2);
  const width = Math.max(1, Math.round(rect.width));
  const height = Math.max(1, Math.round(rect.height));
  if (canvas.width !== Math.round(width * dpr) || canvas.height !== Math.round(height * dpr)) {
    canvas.width = Math.round(width * dpr);
    canvas.height = Math.round(height * dpr);
  }
  ap.dpr = dpr;
  ap.cssW = width;
  ap.cssH = height;
  ap.dirty = true;
  if (ap.geometry && !ap.fitted) fitAirportMap();
  requestAirportDraw();
}

function setAirportFollow(follow) {
  ap.follow = follow;
  const button = $("apFollow");
  if (button) button.classList.toggle("active", follow);
}

function projectToEnu(lat, lon) {
  const ref = ap.data && ap.data.ref ? ap.data.ref : { lat: 0, lon: 0 };
  return enuFromLatLon(ref, lat, lon);
}

function groupTaxiLabels(segments) {
  const groups = new Map();
  for (const segment of segments) {
    let group = groups.get(segment.name);
    if (!group) {
      group = { name: segment.name, segments: [], totalLength: 0 };
      groups.set(segment.name, group);
    }
    group.segments.push(segment);
    group.totalLength += segment.length;
  }
  const result = [...groups.values()];
  for (const group of result) {
    group.segments.sort((a, b) => b.length - a.length);
  }
  result.sort((a, b) => b.totalLength - a.totalLength);
  return result;
}

function buildAirportGeometry(data) {
  const nodes = data.nodes || [];
  const edges = data.edges || [];
  const count = Math.floor(nodes.length / 3);
  const nodeE = new Float64Array(count);
  const nodeN = new Float64Array(count);
  let minE = Infinity, maxE = -Infinity, minN = Infinity, maxN = -Infinity;
  for (let i = 0; i < count; i += 1) {
    const { e, n } = projectToEnu(nodes[i * 3 + 1], nodes[i * 3 + 2]);
    nodeE[i] = e;
    nodeN[i] = n;
    if (e < minE) minE = e;
    if (e > maxE) maxE = e;
    if (n < minN) minN = n;
    if (n > maxN) maxN = n;
  }
  const taxiPath = new Path2D();
  const runwayPath = new Path2D();
  const edgeNames = data.edgeNames || [];
  const taxiSegments = [];
  for (let i = 0, edgeIndex = 0; i + 2 < edges.length; i += 3, edgeIndex += 1) {
    const from = edges[i];
    const to = edges[i + 1];
    if (from < 0 || from >= count || to < 0 || to >= count) continue;
    const ax = nodeE[from];
    const ay = nodeN[from];
    const bx = nodeE[to];
    const by = nodeN[to];
    if (edges[i + 2]) {
      runwayPath.moveTo(ax, ay);
      runwayPath.lineTo(bx, by);
      continue;
    }
    taxiPath.moveTo(ax, ay);
    taxiPath.lineTo(bx, by);
    const name = String(edgeNames[edgeIndex] || "").trim();
    const length = Math.hypot(bx - ax, by - ay);
    if (name && length >= 12) {
      taxiSegments.push({
        name, ax, ay, bx, by,
        mx: (ax + bx) / 2,
        my: (ay + by) / 2,
        length
      });
    }
  }
  const runways = [];
  for (const runway of data.runways || []) {
    const ends = (runway.ends || []).map((end) => ({
      id: end[0],
      ...projectToEnu(end[1], end[2])
    }));
    for (const end of ends) {
      minE = Math.min(minE, end.e);
      maxE = Math.max(maxE, end.e);
      minN = Math.min(minN, end.n);
      maxN = Math.max(maxN, end.n);
    }
    if (ends.length >= 2) {
      runways.push({ width: runway.width || 40, water: !!runway.water, ends });
    }
  }
  const helipads = (data.helipads || []).map((pad) => {
    const { e, n } = projectToEnu(pad[1], pad[2]);
    minE = Math.min(minE, e);
    maxE = Math.max(maxE, e);
    minN = Math.min(minN, n);
    maxN = Math.max(maxN, n);
    return { id: pad[0], e, n, heading: pad[3] || 0, length: pad[4] || 30, width: pad[5] || 30 };
  });
  const gates = (data.gates || []).map((gate) => {
    const { e, n } = projectToEnu(gate[2], gate[3]);
    minE = Math.min(minE, e);
    maxE = Math.max(maxE, e);
    minN = Math.min(minN, n);
    maxN = Math.max(maxN, n);
    return { name: gate[0], type: gate[1], e, n };
  });
  if (!isFinite(minE)) {
    minE = -600;
    maxE = 600;
    minN = -600;
    maxN = 600;
  }
  if (maxE - minE < 120) {
    const center = (maxE + minE) / 2;
    minE = center - 60;
    maxE = center + 60;
  }
  if (maxN - minN < 120) {
    const center = (maxN + minN) / 2;
    minN = center - 60;
    maxN = center + 60;
  }
  ap.geometry = {
    nodeE, nodeN, taxiPath, runwayPath, runways, helipads, gates,
    taxiLabels: groupTaxiLabels(taxiSegments),
    bounds: { minE, maxE, minN, maxN }
  };
}

function fitAirportMap() {
  if (!ap.geometry) return;
  if (ap.cssW < 64 || ap.cssH < 64) {
    // Stage hidden (display:none gives a 1x1 rect); fit again once it is shown.
    ap.fitted = false;
    return;
  }
  const b = ap.geometry.bounds;
  const spanE = Math.max(200, b.maxE - b.minE);
  const spanN = Math.max(200, b.maxN - b.minN);
  const ppm = Math.min((ap.cssW - 40) / spanE, (ap.cssH - 40) / spanN);
  ap.view.ppm = Math.min(20, Math.max(0.002, ppm));
  ap.view.cx = (b.minE + b.maxE) / 2;
  ap.view.cy = (b.minN + b.maxN) / 2;
  ap.fitted = true;
  ap.dirty = true;
  updateAirportHud();
}

function zoomAirportAt(clientX, clientY, factor) {
  if (!ap.geometry || !ap.view.ppm) return;
  const rect = ap.canvas.getBoundingClientRect();
  const sx = clientX - rect.left;
  const sy = clientY - rect.top;
  const v = ap.view;
  const worldE = v.cx + (sx - ap.cssW / 2) / v.ppm;
  const worldN = v.cy - (sy - ap.cssH / 2) / v.ppm;
  const minPpm = Math.min(0.02, v.ppm);
  const next = Math.min(40, Math.max(minPpm, v.ppm * factor));
  if (Math.abs(next - v.ppm) < 1e-9) return;
  v.ppm = next;
  v.cx = worldE - (sx - ap.cssW / 2) / next;
  v.cy = worldN + (sy - ap.cssH / 2) / next;
  ap.fitted = false;
  requestAirportDraw();
}

function requestAirportDraw() {
  ap.dirty = true;
}

function drawAirport(now, aircraft) {
  const ctx = ap.ctx;
  if (!ctx) return;
  const W = ap.cssW;
  const H = ap.cssH;
  const dpr = ap.dpr;
  const v = ap.view;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, W, H);

  if (!ap.geometry) {
    drawAirportCompass();
    return;
  }
  const g = ap.geometry;
  const tx = W / 2 - v.cx * v.ppm;
  const ty = H / 2 + v.cy * v.ppm;
  ctx.setTransform(dpr * v.ppm, 0, 0, -dpr * v.ppm, dpr * tx, dpr * ty);
  ctx.lineCap = "round";
  ctx.lineJoin = "round";

  ctx.strokeStyle = "rgba(73, 112, 140, .38)";
  ctx.lineWidth = 4.4 / v.ppm;
  ctx.stroke(g.taxiPath);

  ctx.strokeStyle = "#4a6f88";
  ctx.lineWidth = 1.8 / v.ppm;
  ctx.stroke(g.taxiPath);

  ctx.strokeStyle = "#3a5368";
  ctx.lineWidth = 2.2 / v.ppm;
  ctx.stroke(g.runwayPath);

  for (const runway of g.runways) {
    const a = runway.ends[0];
    const b = runway.ends[1];
    ctx.strokeStyle = runway.water ? "#2a5f78" : "#566d80";
    ctx.lineWidth = Math.max(runway.width, 4 / v.ppm);
    ctx.beginPath();
    ctx.moveTo(a.e, a.n);
    ctx.lineTo(b.e, b.n);
    ctx.stroke();
    if (v.ppm > 0.08) {
      ctx.strokeStyle = "rgba(224, 237, 246, .75)";
      ctx.lineWidth = Math.max(1.2, 1.3 / v.ppm);
      ctx.setLineDash([18 / v.ppm, 14 / v.ppm]);
      ctx.beginPath();
      ctx.moveTo(a.e, a.n);
      ctx.lineTo(b.e, b.n);
      ctx.stroke();
      ctx.setLineDash([]);
    }
  }
  ctx.fillStyle = "#69859a";
  for (const pad of g.helipads) {
    const size = Math.max(pad.length, 12 / v.ppm);
    ctx.save();
    ctx.translate(pad.e, pad.n);
    ctx.rotate(pad.heading * D2R);
    ctx.fillRect(-size / 2, -size / 2, size, size);
    ctx.restore();
  }
  ctx.fillStyle = "#57b6d6";
  const gateRadiusPx = 2.4;
  for (const gate of g.gates) {
    ctx.beginPath();
    ctx.arc(gate.e, gate.n, gateRadiusPx / v.ppm, 0, TAU);
    ctx.fill();
  }
  ctx.strokeStyle = "rgba(44, 198, 229, .75)";
  ctx.lineWidth = 1.2 / v.ppm;
  ctx.beginPath();
  ctx.arc(0, 0, 9 / v.ppm, 0, TAU);
  ctx.stroke();

  const trail = state.trail;
  if (trail.length > 1) {
    ctx.strokeStyle = "rgba(44, 198, 229, .55)";
    ctx.lineWidth = 2.2 / v.ppm;
    ctx.beginPath();
    let started = false;
    for (const point of trail) {
      const { e, n } = projectToEnu(point.lat, point.lon);
      if (!started) { ctx.moveTo(e, n); started = true; }
      else ctx.lineTo(e, n);
    }
    ctx.stroke();
  }

  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  drawAirportLabels(ctx, g, v, W, H);
  if (aircraft && aircraft.valid) {
    const { e, n } = projectToEnu(aircraft.lat, aircraft.lon);
    const sx = (e - v.cx) * v.ppm + W / 2;
    const sy = H / 2 - (n - v.cy) * v.ppm;
    if (sx > -40 && sx < W + 40 && sy > -40 && sy < H + 40) {
      drawOwnship(ctx, sx, sy, aircraft.heading || 0, now);
    }
  }
  drawAirportCompass();
  drawAirportScale(ctx, v, W, H);
  if (now - ap.hudAt > 500) {
    ap.hudAt = now;
    updateAirportHud();
  }
}

function drawAirportLabels(ctx, g, v, W, H) {
  if (v.ppm < 0.025) return;
  const placed = [];
  const overlaps = (cx, cy, w, h) => {
    for (const box of placed) {
      if (Math.abs(cx - box.x) < (w + box.w) / 2 &&
          Math.abs(cy - box.y) < (h + box.h) / 2) {
        return true;
      }
    }
    return false;
  };
  const reserve = (cx, cy, w, h) => placed.push({ x: cx, y: cy, w, h });
  const onScreen = (x, y, pad = 24) => x >= -pad && x <= W + pad && y >= -pad && y <= H + pad;

  const showRunways = v.ppm >= 0.1;
  if (showRunways) {
    ctx.font = "600 10px 'Microsoft YaHei UI', 'PingFang SC', sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "middle";
    ctx.fillStyle = "rgba(218, 233, 243, .85)";
    for (const runway of g.runways) {
      for (const end of runway.ends) {
        const sx = (end.e - v.cx) * v.ppm + W / 2;
        const sy = H / 2 - (end.n - v.cy) * v.ppm;
        if (!onScreen(sx, sy, 20)) continue;
        const label = String(end.id || "");
        if (!label) continue;
        const width = ctx.measureText(label).width;
        const cx = sx + 5 + width / 2;
        const cy = sy + 9;
        if (overlaps(cx, cy, width + 4, 13)) continue;
        reserve(cx, cy, width + 4, 13);
        ctx.fillText(label, sx + 5, sy + 9);
      }
    }
  }

  if (v.ppm >= 0.025 && g.taxiLabels && g.taxiLabels.length) {
    ctx.font = "600 10px 'Microsoft YaHei UI', 'PingFang SC', sans-serif";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    for (const group of g.taxiLabels) {
      const text = group.name.length > 24 ? `${group.name.slice(0, 23)}…` : group.name;
      const width = ctx.measureText(text).width;
      const accepted = [];
      const maxLabels = group.totalLength >= 800 ? 2 : 1;
      for (const segment of group.segments) {
        if (segment.length < 16) continue;
        const sx = (segment.mx - v.cx) * v.ppm + W / 2;
        const sy = H / 2 - (segment.my - v.cy) * v.ppm;
        if (!onScreen(sx, sy, 0)) continue;
        if (accepted.some((point) => Math.hypot(sx - point.x, sy - point.y) < 180)) continue;
        let angle = Math.atan2(-(segment.by - segment.ay), segment.bx - segment.ax);
        if (angle > Math.PI / 2) angle -= Math.PI;
        else if (angle < -Math.PI / 2) angle += Math.PI;
        const cos = Math.abs(Math.cos(angle));
        const sin = Math.abs(Math.sin(angle));
        const boxW = width * cos + 13 * sin + 5;
        const boxH = width * sin + 13 * cos + 5;
        if (overlaps(sx, sy, boxW, boxH)) continue;
        reserve(sx, sy, boxW, boxH);
        accepted.push({ x: sx, y: sy });
        ctx.save();
        ctx.translate(sx, sy);
        ctx.rotate(angle);
        ctx.lineWidth = 3;
        ctx.strokeStyle = "rgba(4, 12, 18, .9)";
        ctx.strokeText(text, 0, 0);
        ctx.fillStyle = "rgba(173, 211, 232, .96)";
        ctx.fillText(text, 0, 0);
        ctx.restore();
        if (accepted.length >= maxLabels) break;
      }
    }
  }

  const showGates = v.ppm >= 0.45;
  if (showGates) {
    ctx.font = "10px 'Microsoft YaHei UI', 'PingFang SC', sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "middle";
    ctx.fillStyle = "rgba(150, 197, 220, .8)";
    for (const gate of g.gates) {
      const sx = (gate.e - v.cx) * v.ppm + W / 2;
      const sy = H / 2 - (gate.n - v.cy) * v.ppm;
      if (!onScreen(sx, sy, 0)) continue;
      const label = String(gate.name || "");
      if (!label) continue;
      const width = ctx.measureText(label).width;
      const cx = sx + 4 + width / 2;
      const cy = sy - 6;
      if (overlaps(cx, cy, width + 4, 12)) continue;
      reserve(cx, cy, width + 4, 12);
      ctx.fillText(label, sx + 4, sy - 6);
    }
  }
}

function drawOwnship(ctx, x, y, heading, now) {
  const pulse = 0.55 + 0.25 * Math.sin(now / 420);
  ctx.save();
  ctx.translate(x, y);
  ctx.strokeStyle = `rgba(255, 212, 71, ${pulse.toFixed(3)})`;
  ctx.lineWidth = 1.6;
  ctx.beginPath();
  ctx.arc(0, 0, 14, 0, TAU);
  ctx.stroke();
  ctx.rotate(heading * D2R);
  ctx.fillStyle = "#ffd447";
  ctx.strokeStyle = "#231a00";
  ctx.lineWidth = 1.4;
  ctx.beginPath();
  ctx.moveTo(0, -10);
  ctx.lineTo(7, 8);
  ctx.lineTo(0, 4);
  ctx.lineTo(-7, 8);
  ctx.closePath();
  ctx.fill();
  ctx.stroke();
  ctx.restore();
}

function drawAirportCompass() {
  const ctx = ap.ctx;
  const W = ap.cssW;
  ctx.save();
  ctx.setTransform(ap.dpr, 0, 0, ap.dpr, 0, 0);
  const x = W - 30;
  const y = 30;
  ctx.fillStyle = "rgba(9, 17, 24, .68)";
  ctx.strokeStyle = "rgba(255, 255, 255, .09)";
  ctx.beginPath();
  ctx.arc(x, y, 17, 0, TAU);
  ctx.fill();
  ctx.stroke();
  ctx.fillStyle = "#d8e8f2";
  ctx.beginPath();
  ctx.moveTo(x, y - 10);
  ctx.lineTo(x + 4, y + 3);
  ctx.lineTo(x, y + 1);
  ctx.lineTo(x - 4, y + 3);
  ctx.closePath();
  ctx.fill();
  ctx.font = "9px 'Cascadia Mono', Consolas, monospace";
  ctx.textAlign = "center";
  ctx.fillStyle = "#8fa8bb";
  ctx.fillText("N", x, y - 19);
  ctx.restore();
}

function drawAirportScale(ctx, v, W, H) {
  const target = 110;
  const steps = [50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000];
  let meters = steps[0];
  for (const step of steps) {
    meters = step;
    if (step * v.ppm >= target) break;
  }
  const px = meters * v.ppm;
  const x = 16;
  const y = H - 24;
  ctx.save();
  ctx.setTransform(ap.dpr, 0, 0, ap.dpr, 0, 0);
  ctx.fillStyle = "rgba(9, 17, 24, .66)";
  ctx.fillRect(x - 8, y - 17, Math.max(px + 16, 78), 24);
  ctx.strokeStyle = "#cfe3ef";
  ctx.lineWidth = 1.4;
  ctx.beginPath();
  ctx.moveTo(x, y - 3);
  ctx.lineTo(x, y + 3);
  ctx.lineTo(x + px, y + 3);
  ctx.lineTo(x + px, y - 3);
  ctx.stroke();
  ctx.fillStyle = "#cfe3ef";
  ctx.font = "10px 'Cascadia Mono', Consolas, monospace";
  ctx.textAlign = "left";
  ctx.textBaseline = "alphabetic";
  const label = meters >= 1000 ? `${meters / 1000} km` : `${meters} m`;
  ctx.fillText(label, x, y - 6);
  ctx.restore();
}

function updateAirportHud() {
  const hud = $("airportHud");
  if (!hud) return;
  if (!ap.icao) {
    hud.textContent = t("map.noAirport");
    return;
  }
  const name = ap.data && ap.data.name ? ap.data.name : "";
  const rangeNm = ap.view.ppm ? formatNm(ap.cssW / ap.view.ppm / 1852) : "—";
  const follow = ap.follow ? t("map.follow") : "";
  hud.innerHTML = `<div><b>${escapeHtml(ap.icao)}</b>${name ? " · " + escapeHtml(name) : ""}</div>` +
    `<div>${escapeHtml(t("map.range", { nm: rangeNm }))}${follow ? " · " + escapeHtml(follow) : ""}</div>`;
}

function setAirportHint(key, text, action = null) {
  const hint = $("airportHint");
  if (!hint) return;
  if (key === ap.hintKey && text === hint.textContent) {
    ap.hintAction = action;
    return;
  }
  ap.hintKey = key;
  ap.hintAction = action;
  if (!key) {
    hint.textContent = "";
    hint.classList.add("hidden");
    return;
  }
  hint.textContent = text;
  hint.classList.remove("hidden");
}

async function loadAirportForMap(icao, force = false) {
  if (!icao) return;
  const token = ++ap.loadToken;
  ap.loading = true;
  ap.icao = icao;
  setAirportHint("loading", t("map.loading"));
  try {
    const data = await ensureAirportData(icao, { force });
    if (token !== ap.loadToken) return;
    if (!data || data.ready === false) {
      ap.data = null;
      ap.geometry = null;
      setAirportHint("index", t("map.indexBuilding"), () => scheduleAirportRetry(true));
      scheduleAirportRetry();
      return;
    }
    if (data.error || !data.icao) {
      ap.data = null;
      ap.geometry = null;
      ap.icao = icao;
      setAirportHint("failed", `${t("map.failed")}${data && data.error ? ": " + data.error : ""}`, () => loadAirportForMap(icao, true));
      return;
    }
    ap.data = data;
    buildAirportGeometry(data);
    ap.fitted = false;
    ap.follow = true;
    $("apFollow").classList.add("active");
    fitAirportMap();
    setAirportHint("", "");
    requestAirportDraw();
    if (activeView === "airport") {
      resizeAirportCanvas();
      updateAirportHud();
    }
  } catch (err) {
    if (token !== ap.loadToken) return;
    ap.data = null;
    ap.geometry = null;
    setAirportHint("failed", t("map.failed"), () => loadAirportForMap(icao, true));
  } finally {
    ap.loading = false;
  }
}

function scheduleAirportRetry(immediate = false) {
  clearTimeout(ap.retryTimer);
  if (activeView !== "airport" || !ap.icao) return;
  ap.retryTimer = setTimeout(() => {
    if (activeView === "airport" && ap.icao && !ap.data) loadAirportForMap(ap.icao, true);
  }, immediate ? 150 : 3000);
}

function followAircraft(target, now) {
  const distance = Math.hypot(target.cx - ap.view.cx, target.cy - ap.view.cy);
  if (!ap.fitted || distance > 6000) {
    ap.view.cx = target.cx;
    ap.view.cy = target.cy;
    if (!ap.fitted) fitAirportMap();
  } else {
    const factor = 1 - Math.exp(-now.delta * 0.004);
    ap.view.cx += (target.cx - ap.view.cx) * factor;
    ap.view.cy += (target.cy - ap.view.cy) * factor;
  }
  ap.dirty = true;
}

function airportFrame(aircraft, now) {
  if (activeView !== "airport" || !ap.geometry) return;
  if (ap.follow && aircraft && aircraft.valid) {
    const { e, n } = projectToEnu(aircraft.lat, aircraft.lon);
    const target = { cx: e, cy: n };
    if (!aircraft.onGround) {
      const b = ap.geometry.bounds;
      const center = { e: (b.minE + b.maxE) / 2, n: (b.minN + b.maxN) / 2 };
      const fromField = Math.hypot(target.cx - center.e, target.cy - center.n);
      if (fromField > 3000) {
        /* Airborne away from the field: hold the fitted airport view. */
        if (!ap.fitted) fitAirportMap();
        ap.dirty = true;
      } else {
        followAircraft(target, now);
      }
    } else {
      followAircraft(target, now);
    }
  }
  if (ap.dirty && now.time - ap.lastDraw > 28) {
    ap.lastDraw = now.time;
    ap.dirty = false;
    drawAirport(now.time, aircraft);
  }
  if (now.time - ap.nearestAt > 1500) {
    ap.nearestAt = now.time;
    const nearest = state.nearest;
    if (nearest && nearest.icao && nearest.icao !== ap.icao && Number(nearest.distanceNm) < 12) {
      setAirportHint(
        "switch",
        t("map.switchHint", { icao: nearest.icao, nm: formatNm(nearest.distanceNm) }),
        () => {
          if (hooks.switchAirport) hooks.switchAirport(nearest.icao, true);
        }
      );
    } else if (ap.hintKey === "switch") {
      setAirportHint("", "");
    }
  }
}

/* ================================================================== */
/* AMap cruise map (Leaflet + GCJ-02 tiles)                           */
/* ================================================================== */

const cr = {
  map: null,
  ready: false,
  loading: false,
  initToken: 0,
  ownship: null,
  ownshipEl: null,
  trailLine: null,
  airports: new Map(),
  follow: true,
  lastFollow: 0,
  lastMarker: 0,
  lastHud: 0,
  lastTrailLen: -1,
  tileErrors: 0,
  warned: false,
  centered: false
};

const GCJ = {
  a: 6378245.0,
  ee: 0.00669342162296594323
};

function outOfChina(lat, lon) {
  return lon < 72.004 || lon > 137.8347 || lat < 0.8293 || lat > 55.8271;
}

function transformLat(x, y) {
  let ret = -100.0 + 2.0 * x + 3.0 * y + 0.2 * y * y + 0.1 * x * y + 0.2 * Math.sqrt(Math.abs(x));
  ret += (20.0 * Math.sin(6.0 * x * Math.PI) + 20.0 * Math.sin(2.0 * x * Math.PI)) * 2.0 / 3.0;
  ret += (20.0 * Math.sin(y * Math.PI) + 40.0 * Math.sin(y / 3.0 * Math.PI)) * 2.0 / 3.0;
  ret += (160.0 * Math.sin(y / 12.0 * Math.PI) + 320.0 * Math.sin(y * Math.PI / 30.0)) * 2.0 / 3.0;
  return ret;
}

function transformLon(x, y) {
  let ret = 300.0 + x + 2.0 * y + 0.1 * x * x + 0.1 * x * y + 0.1 * Math.sqrt(Math.abs(x));
  ret += (20.0 * Math.sin(6.0 * x * Math.PI) + 20.0 * Math.sin(2.0 * x * Math.PI)) * 2.0 / 3.0;
  ret += (20.0 * Math.sin(x * Math.PI) + 40.0 * Math.sin(x / 3.0 * Math.PI)) * 2.0 / 3.0;
  ret += (150.0 * Math.sin(x / 12.0 * Math.PI) + 300.0 * Math.sin(x / 30.0 * Math.PI)) * 2.0 / 3.0;
  return ret;
}

export function wgs84ToGcj02(lat, lon) {
  if (outOfChina(lat, lon)) return [lat, lon];
  let dLat = transformLat(lon - 105.0, lat - 35.0);
  let dLon = transformLon(lon - 105.0, lat - 35.0);
  const radLat = lat / 180.0 * Math.PI;
  let magic = Math.sin(radLat);
  magic = 1 - GCJ.ee * magic * magic;
  const sqrtMagic = Math.sqrt(magic);
  dLat = (dLat * 180.0) / ((GCJ.a * (1 - GCJ.ee)) / (magic * sqrtMagic) * Math.PI);
  dLon = (dLon * 180.0) / (GCJ.a / sqrtMagic * Math.cos(radLat) * Math.PI);
  return [lat + dLat, lon + dLon];
}

async function ensureLeaflet() {
  if (window.L) return true;
  if (cr.loading) return false;
  cr.loading = true;
  try {
    await new Promise((resolve, reject) => {
      const script = document.createElement("script");
      script.src = "/vendor/leaflet/leaflet.js";
      script.async = true;
      script.onload = resolve;
      script.onerror = () => reject(new Error("leaflet"));
      document.head.appendChild(script);
    });
    return !!window.L;
  } catch {
    return false;
  } finally {
    cr.loading = false;
  }
}

function tileUrl() {
  return "https://webrd0{s}.is.autonavi.com/appmaptile?lang=zh_cn&size=1&scale=1&style=8&x={x}&y={y}&z={z}";
}

async function ensureCruise() {
  if (cr.map) return cr.map;
  const host = $("cruiseMap");
  if (!host) return null;
  const ok = await ensureLeaflet();
  if (!ok || !window.L) {
    toast(t("cruise.offline"), "warn", 6000);
    return null;
  }
  const L = window.L;
  const map = L.map(host, {
    zoomControl: false,
    attributionControl: true,
    minZoom: 3,
    maxZoom: 18,
    worldCopyJump: true
  });
  L.tileLayer(tileUrl(), {
    subdomains: ["1", "2", "3", "4"],
    maxZoom: 18,
    minZoom: 3,
    attribution: '&copy; <a href="https://www.amap.com/" target="_blank" rel="noreferrer">高德地图</a>'
  }).addTo(map);
  map.attributionControl.setPrefix(false);
  L.control.zoom({ position: "topright" }).addTo(map);
  L.control.scale({ position: "bottomleft", metric: true, imperial: false }).addTo(map);
  map.on("dragstart", () => setCruiseFollow(false));
  cr.map = map;
  cr.ready = true;
  cr.trailLine = L.polyline([], {
    color: "#2cc6e5", weight: 3, opacity: 0.7, interactive: false
  }).addTo(map);
  cr.ownship = L.marker([0, 0], {
    icon: L.divIcon({
      className: "cr-ownship-wrap",
      html: '<div class="cr-ownship"></div>',
      iconSize: [30, 30],
      iconAnchor: [15, 15]
    }),
    interactive: false,
    keyboard: false,
    zIndexOffset: 1000
  });
  refreshCruiseAirports();
  fitCruise(false);
  updateCruiseTrail();
  cr.map.on("tileerror", () => {
    cr.tileErrors += 1;
    if (cr.tileErrors === 8 && !cr.warned) {
      cr.warned = true;
      toast(t("cruise.offline"), "warn", 6000);
    }
  });
  return map;
}

function setCruiseFollow(follow) {
  cr.follow = follow;
  const btn = $("crFollow");
  if (btn) btn.classList.toggle("active", follow);
}

function cruiseAirportPosition(icao) {
  if (!icao) return null;
  const data = state.airportData.get(icao);
  if (!data || !data.ready || data.error) return null;
  if (data.ref && Number.isFinite(data.ref.lat)) return { lat: data.ref.lat, lon: data.ref.lon };
  for (const runway of data.runways || []) {
    if (runway.ends && runway.ends.length) {
      return { lat: runway.ends[0][1], lon: runway.ends[0][2] };
    }
  }
  return null;
}

function refreshCruiseAirports() {
  if (!cr.map || !window.L) return;
  const L = window.L;
  for (const role of ["dep", "arr"]) {
    const icao = role === "dep" ? state.config.dep : state.config.arr;
    const existing = cr.airports.get(role);
    if (!icao) {
      if (existing) {
        cr.map.removeLayer(existing.marker);
        cr.airports.delete(role);
      }
      continue;
    }
    const position = cruiseAirportPosition(icao);
    if (!position) {
      ensureAirportData(icao)
        .then(() => { if (cr.map) refreshCruiseAirports(); })
        .catch(() => {});
      if (existing) {
        cr.map.removeLayer(existing.marker);
        cr.airports.delete(role);
      }
      continue;
    }
    const [lat, lon] = wgs84ToGcj02(position.lat, position.lon);
    const label = `${role === "dep" ? t("role.dep") : t("role.arr")} ${icao}`;
    const html = `<div class="cr-airport ${role}">${escapeHtml(label)}</div>`;
    if (existing) {
      existing.marker.setLatLng([lat, lon]);
      existing.marker.setIcon(L.divIcon({
        className: "cr-airport-wrap", html, iconSize: [96, 24], iconAnchor: [12, 22]
      }));
    } else {
      const marker = L.marker([lat, lon], {
        icon: L.divIcon({ className: "cr-airport-wrap", html, iconSize: [96, 24], iconAnchor: [12, 22] }),
        keyboard: false
      }).addTo(cr.map);
      marker.on("click", () => hooks.switchAirport && hooks.switchAirport(icao, false));
      cr.airports.set(role, { marker, icao });
    }
  }
}

function updateCruiseTrail() {
  if (!cr.map || !cr.trailLine) return;
  const points = state.trail
    .filter((point) => Number.isFinite(point.lat) && Number.isFinite(point.lon))
    .map((point) => wgs84ToGcj02(point.lat, point.lon));
  cr.trailLine.setLatLngs(points);
}

function fitCruise(animate = true) {
  if (!cr.map || !window.L) return;
  const L = window.L;
  const points = [];
  if (state.aircraft && state.aircraft.valid) {
    points.push(wgs84ToGcj02(state.aircraft.lat, state.aircraft.lon));
  }
  for (const role of ["dep", "arr"]) {
    const icao = role === "dep" ? state.config.dep : state.config.arr;
    const position = cruiseAirportPosition(icao);
    if (position) points.push(wgs84ToGcj02(position.lat, position.lon));
  }
  if (points.length >= 2) {
    cr.map.fitBounds(L.latLngBounds(points).pad(0.25), { animate, maxZoom: 11 });
  } else if (points.length === 1) {
    cr.map.setView(points[0], 9, { animate });
  } else {
    cr.map.setView([35.5, 104.5], 4, { animate: false });
  }
  cr.centered = points.length > 0;
}

function cruiseFrame(aircraft, now) {
  if (activeView !== "cruise" || !cr.map) return;
  if (aircraft && aircraft.valid) {
    const [lat, lon] = wgs84ToGcj02(aircraft.lat, aircraft.lon);
    if (now.time - cr.lastMarker > 90) {
      cr.lastMarker = now.time;
      if (!cr.ownship.getElement()) cr.ownship.addTo(cr.map);
      cr.ownship.setLatLng([lat, lon]);
      const el = cr.ownship.getElement();
      const tri = el && el.firstChild;
      if (tri) tri.style.transform = `rotate(${(aircraft.heading || 0).toFixed(1)}deg)`;
    }
    if (cr.follow && now.time - cr.lastFollow > 280) {
      cr.lastFollow = now.time;
      if (!cr.centered) {
        cr.map.setView([lat, lon], 9, { animate: false });
        cr.centered = true;
      } else {
        cr.map.setView([lat, lon], cr.map.getZoom(), { animate: false });
      }
    }
  }
  if (state.trail.length !== cr.lastTrailLen && now.time - cr.lastMarker > 150) {
    cr.lastTrailLen = state.trail.length;
    updateCruiseTrail();
  }
  if (now.time - cr.lastHud > 1000) {
    cr.lastHud = now.time;
    const hud = $("cruiseHud");
    if (hud) {
      const dep = state.config.dep || "----";
      const arr = state.config.arr || "----";
      let text = `<div><b>${escapeHtml(dep)}</b> → <b>${escapeHtml(arr)}</b></div>`;
      if (aircraft && aircraft.valid) {
        text += `<div>${escapeHtml(t("status.gs", { gs: Math.round(aircraft.gs || 0) }))} · ${escapeHtml(t("view.cruise"))}</div>`;
      } else {
        text += `<div>${escapeHtml(t("cruise.loading"))}</div>`;
      }
      hud.innerHTML = text;
    }
  }
}

/* ================================================================== */
/* public API                                                         */
/* ================================================================== */

export function initMaps(options = {}) {
  hooks = options || {};
  bindAirportCanvas();
  $("crFollow").addEventListener("click", () => {
    setCruiseFollow(!cr.follow);
    if (cr.follow && state.aircraft && state.aircraft.valid) {
      cr.lastFollow = 0;
      cr.centered = false;
    }
  });
  $("crFit").addEventListener("click", () => fitCruise(true));
  on("config", () => {
    refreshCruiseAirports();
    updateCruiseTrail();
  });
  on("trail", throttle(() => {
    if (activeView === "cruise") updateCruiseTrail();
  }, 900));
  on("airportData", () => {
    refreshCruiseAirports();
    if (activeView === "cruise" && cr.lastHud) cr.lastHud = 0;
  });
}

export function setView(view) {
  activeView = view;
  if (view === "airport") {
    resizeAirportCanvas();
    if (ap.geometry && !ap.fitted) fitAirportMap();
    if (ap.icao && !ap.data && !ap.loading) loadAirportForMap(ap.icao);
    requestAirportDraw();
  } else if (view === "cruise") {
    ensureCruise().then((map) => {
      if (map) {
        map.invalidateSize();
        refreshCruiseAirports();
        fitCruise(false);
        cr.lastFollow = 0;
        cr.centered = false;
      }
    });
  }
}

export function setAirport(icao) {
  const value = String(icao || "").toUpperCase();
  if (value === ap.icao && ap.data) {
    if (activeView === "airport") resizeAirportCanvas();
    return;
  }
  ap.icao = value;
  ap.data = null;
  ap.geometry = null;
  ap.fitted = false;
  ap.follow = true;
  ap.hintKey = "";
  setAirportFollow(true);
  clearTimeout(ap.retryTimer);
  if (!value) {
    setAirportHint("", "");
    updateAirportHud();
    return;
  }
  loadAirportForMap(value);
}

export function refreshAirport(force = true) {
  if (ap.icao) loadAirportForMap(ap.icao, force);
}

export function update(aircraft, now) {
  const stamp = now || performance.now();
  const frame = {
    time: stamp,
    delta: ap.lastFrame ? Math.min(100, stamp - ap.lastFrame) : 16
  };
  ap.lastFrame = stamp;
  if (activeView === "airport") airportFrame(aircraft, frame);
  else if (activeView === "cruise") cruiseFrame(aircraft, { time: stamp });
}

export function currentAirportIcao() {
  return ap.icao;
}

export function refreshFlightMarkers() {
  refreshCruiseAirports();
  updateCruiseTrail();
}