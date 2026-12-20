// /invite#<token>: accept an invite (R11). The token comes from location.hash (never sent to the
// server by the browser), is kept in sessionStorage across sign-in, is taken out of the address
// bar, and is sent only in the R11 POST body. Cleared once the invite is accepted or refused.
import { announce, api, busy, commonError, notice } from "/console.js";
import { clearPendingInvite, pageStore, readPendingInvite, savePendingInvite, tokenFromHash } from "/invite-store.js";

const main = document.getElementById("main");
const signedIn = main.dataset.signedIn === "1";
const storage = pageStore();

const fromHash = tokenFromHash(location.hash);
if (fromHash) savePendingInvite(storage, fromHash);
if (location.hash) history.replaceState(null, "", "/invite");
const token = fromHash || readPendingInvite(storage);

const missing = document.getElementById("missing");
if (!token) {
  if (missing) missing.hidden = false;
  for (const id of ["accept-actions"]) {
    const n = document.getElementById(id);
    if (n) n.hidden = true;
  }
  for (const a of document.querySelectorAll(".providers")) a.hidden = true;
}

const accept = document.getElementById("accept");
if (signedIn && token && accept) {
  accept.addEventListener("click", () =>
    busy(accept, async () => {
      const r = await api("/api/invites/accept", { token });
      if (r.ok) {
        clearPendingInvite(storage);
        done(`You've joined ${r.data.org.name}`, "You can now use CoreVideo with this organisation.");
        return;
      }
      const code = r.data.error;
      if (code === "invite-invalid") {
        clearPendingInvite(storage);
        announce("error", "This invite link doesn't work. It may have expired, been used, or been revoked. Ask whoever sent it for a new one.");
        document.getElementById("accept-actions").hidden = true;
        return;
      }
      if (code === "already-member") {
        clearPendingInvite(storage);
        done("You're already a member", "This account is already in that organisation.");
        return;
      }
      announce("error", commonError(code, r.status) || "Something went wrong. Try again in a moment.");
    }),
  );
}

function done(title, text) {
  document.getElementById("invite").hidden = true;
  const panel = document.getElementById("done");
  document.getElementById("done-title").textContent = title;
  const body = document.getElementById("done-body");
  body.replaceWith(notice("ok", text));
  panel.hidden = false;
  panel.focus();
}
