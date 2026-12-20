// /welcome, loaded in <head> as a classic script so it runs before the page paints: a person who
// opened an invite link, signed in for the first time and was sent to /welcome (they had no
// organisation yet) goes straight back to /invite to accept it, instead of the three choices.
// The key and token shape match invite-store.js.
(function () {
  try {
    var t = window.sessionStorage.getItem("cvm.pending-invite");
    if (t && /^[A-Za-z0-9_-]{32}$/.test(t)) location.replace("/invite");
  } catch (e) {
    // Storage blocked: stay on /welcome.
  }
})();
