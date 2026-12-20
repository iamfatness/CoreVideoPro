// /: open one of your organisations (R8), or stop acting for one (R46, platform admins).
import { announce, api, busy, commonError } from "/console.js";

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
      announce("error", r.status === 404 ? "That organisation isn't available any more. Reload the page." : commonError(r.data.error, r.status) || "Something went wrong. Try again in a moment.");
    });
  });
}

const stop = document.getElementById("stop-acting");
if (stop) {
  stop.addEventListener("submit", (ev) => {
    ev.preventDefault();
    busy(stop.querySelector("button"), async () => {
      const r = await api("/api/platform/act-as/stop", {});
      if (r.ok) {
        location.reload();
        return;
      }
      announce("error", commonError(r.data.error, r.status) || "Something went wrong. Try again in a moment.");
    });
  });
}
