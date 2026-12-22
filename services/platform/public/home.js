// /: switch to one of your organisations (R8). Stopping acting (R46) is /acting.js, on every page.
import { api, busy, commonError, flash } from "/console.js";

const slot = document.getElementById("orgs-msg");

for (const form of document.querySelectorAll("form.open-org")) {
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const button = form.querySelector("button");
    busy(button, async () => {
      const r = await api("/api/session/org", { org_id: form.dataset.org });
      if (r.ok) {
        location.reload();
        return;
      }
      flash(slot, "error", r.status === 404 ? "That organisation isn't available any more. Reload the page." : commonError(r.data.error, r.status) || "Something went wrong. Try again in a moment.");
      button.focus();
    });
  });
}
