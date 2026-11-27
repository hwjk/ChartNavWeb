import { t } from "./i18n.js";

export function toast(message, kind = "info", timeout = 4200) {
  const host = document.getElementById("toastHost");
  if (!host) return;
  const el = document.createElement("div");
  el.className = "toast" + (kind === "ok" ? " ok" : kind === "warn" ? " warn" : kind === "err" ? " err" : "");
  el.textContent = message;
  host.appendChild(el);
  setTimeout(() => {
    el.style.opacity = "0";
    el.style.transition = "opacity .25s";
    setTimeout(() => el.remove(), 280);
  }, timeout);
}

export function toastError(err) {
  const message = err && err.message ? err.message : String(err);
  toast(t("toast.error", { message }), "err", 6000);
}

export function openModal(content, { className = "", onClose = null } = {}) {
  const host = document.getElementById("modalHost");
  const backdrop = document.createElement("div");
  backdrop.className = "modal-backdrop";
  const modal = document.createElement("div");
  modal.className = "modal" + (className ? " " + className : "");
  if (typeof content === "string") {
    modal.innerHTML = content;
  } else {
    modal.appendChild(content);
  }
  backdrop.appendChild(modal);
  host.appendChild(backdrop);

  let closed = false;
  const close = () => {
    if (closed) return;
    closed = true;
    backdrop.remove();
    document.removeEventListener("keydown", onKey, true);
    if (onClose) onClose();
  };
  const onKey = (event) => {
    if (event.key === "Escape") {
      event.stopPropagation();
      close();
    }
  };
  backdrop.addEventListener("mousedown", (event) => {
    if (event.target === backdrop) close();
  });
  document.addEventListener("keydown", onKey, true);
  return { root: modal, backdrop, close };
}

export function confirmDialog(message, { okLabel = null, danger = false } = {}) {
  return new Promise((resolve) => {
    const wrap = document.createElement("div");
    wrap.innerHTML = `
      <p class="lede">${escapeText(message)}</p>
      <div class="modal-actions">
        <button type="button" class="ghost-btn" data-role="cancel">${escapeText(t("common.cancel"))}</button>
        <button type="button" class="${danger ? "primary-btn" : "primary-btn"}" data-role="ok">${escapeText(okLabel || t("common.close"))}</button>
      </div>`;
    const dialog = openModal(wrap, { onClose: () => resolve(false) });
    wrap.querySelector('[data-role="cancel"]').addEventListener("click", () => {
      resolve(false);
      dialog.close();
    });
    wrap.querySelector('[data-role="ok"]').addEventListener("click", () => {
      resolve(true);
      dialog.close();
    });
  });
}

function escapeText(value) {
  return String(value ?? "").replace(/[&<>"']/g, (ch) => ({
    "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
  })[ch]);
}