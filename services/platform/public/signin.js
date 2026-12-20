// `/` signed out, arriving from a machine's link (/?next=/activate?code=...): keeps the code in
// this tab, so a first-time person who goes through /welcome comes back to /activate with it.
import { pageStore, savePendingCode } from "/activate-store.js";

const code = document.getElementById("main").dataset.code;
if (code) savePendingCode(pageStore(), code);
