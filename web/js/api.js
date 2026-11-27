export class ApiError extends Error {
  constructor(message, status, body) {
    super(message);
    this.name = "ApiError";
    this.status = status;
    this.body = body;
  }
}

async function readJson(res) {
  const type = res.headers.get("content-type") || "";
  if (!type.includes("application/json")) return null;
  try { return await res.json(); } catch { return null; }
}

async function request(path, options = {}) {
  const res = await fetch(path, { cache: "no-store", ...options });
  const body = await readJson(res);
  if (!res.ok) {
    const message = (body && (body.error || body.message)) || `HTTP ${res.status}`;
    throw new ApiError(message, res.status, body);
  }
  return body;
}

export function getState() {
  return request("/api/state");
}

export function getAirports() {
  return request("/api/airports");
}

export function getCharts(icao) {
  return request("/api/charts?icao=" + encodeURIComponent(icao));
}

export async function getAirport(icao) {
  const res = await fetch("/api/airport/" + encodeURIComponent(icao), { cache: "no-store" });
  const body = await readJson(res);
  if (res.status === 404 && body) return body;
  if (!res.ok) {
    throw new ApiError((body && body.error) || `HTTP ${res.status}`, res.status, body);
  }
  return body;
}

export function getReferences(icao) {
  return request("/api/references?icao=" + encodeURIComponent(icao));
}

export function saveCalibration(payload) {
  return request("/api/calibration", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(payload)
  });
}

export function clearCalibration(chartId) {
  return request("/api/calibration/clear", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ chartId })
  });
}

export function rescanCharts() {
  return request("/api/rescan", { method: "POST" });
}

export function getStats() {
  return request("/api/stats");
}

export function getHealth() {
  return request("/api/health");
}

export function getSecurity() {
  return request("/api/security");
}

export function chartUrl(id, { width = 1600, page = 1, cacheBust = null } = {}) {
  let url = "/chart/" + id + "?w=" + width;
  if (page > 1) url += "&page=" + page;
  if (cacheBust) url += "&v=" + cacheBust;
  return url;
}

export function openEventStream(onMessage, onStatus) {
  const source = new EventSource("/api/events");
  source.onopen = () => onStatus && onStatus(true);
  source.onerror = () => onStatus && onStatus(false);
  source.onmessage = (event) => {
    if (!event.data) return;
    try {
      const data = JSON.parse(event.data);
      onMessage(data);
    } catch (err) {
      console.warn("bad SSE payload", err);
    }
  };
  return source;
}