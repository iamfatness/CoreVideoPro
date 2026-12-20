// The organisation switcher in the header (/org): opens another of your organisations (R8). Opening
// one of your own ends acting.
import { api, busy, commonError, el, flash } from "/console.js";

const form = document.getElementById("org-switch");

if (form) {
  const select = form.querySelector("select");
  const button = form.querySelector("button");
  const slot = el("div", { class: "flash switch-msg" });
  form.after(slot);
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    if (!select.value) {
      select.focus();
      return;
    }
    busy(button, async () => {
      const r = await api("/api/session/org", { org_id: select.value });
      if (r.ok) {
        location.assign("/org");
        return;
      }
      flash(slot, "error", r.status === 404 ? "That organisation isn't available any more. Reload the page." : commonError(r.data.error, r.status) || "Couldn't switch. Try again in a moment.");
      select.focus();
    });
  });
}
