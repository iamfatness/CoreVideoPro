// Runs a fake core through the harness and then idles, so core-harness.test.mjs can
// signal THIS process and check that the core and its child die with it.
import { fileURLToPath } from 'node:url';
import { startCore } from '../../qa/core-harness.mjs';
const fake = fileURLToPath(new URL('./fake-core.mjs', import.meta.url));
const core = startCore({ corePath: process.execPath, args: [fake], env: { FAKE_CORE_MODE: 'spawn-grandchild' } });
const wait = async () => { for (let i = 0; i < 100 && !core.handshake; i += 1) await new Promise((r) => setTimeout(r, 50)); };
await wait();
console.log(`READY ${core.child.pid} ${core.handshake?.grandchildPid}`);
setInterval(() => {}, 1000);
