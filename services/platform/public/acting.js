// The "Acting as <org>" bar (every page while a platform admin acts for an organisation): Stop
// acting ends it (R46) and goes to the platform console.
import { api, busy, commonError, flash } from "/console.js";

const form = document.getElementById("stop-acting");
const slot = document.getElementById("acting-msg");

if (form) {
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const button = form.querySelector("button");
    busy(button, async () => {
      const r = await api("/api/platform/act-as/stop", {});
      if (r.ok) {
        location.assign("/platform");
        return;
      }
      flash(slot, "error", commonError(r.data.error, r.status) || "Couldn't stop acting. Reload the page and try again.");
      button.focus();
    });
  });
}
