// A stand-in for corevideo-native used ONLY by core-harness.test.mjs. It speaks
// just enough of the stdio JSON-line protocol to exercise the harness's own
// behaviour (timeouts, garbage lines, a core that ignores stdin closing).
// Mode comes from FAKE_CORE_MODE: ok | hang | ignore-stdin-close | die | garbage.
import readline from 'node:readline';
const mode = process.env.FAKE_CORE_MODE ?? 'ok';
const out = (o) => process.stdout.write(`${JSON.stringify(o)}\n`);
if (mode === 'garbage') process.stdout.write('not json\n{"type":"handshake","ok":true,"profile":"fake"}\n');
else out({ type: 'handshake', ok: true, profile: 'fake' });
if (mode === 'ignore-stdin-close') setInterval(() => {}, 1000);
const rl = readline.createInterface({ input: process.stdin });
rl.on('line', (line) => {
  const msg = JSON.parse(line);
  if (mode === 'hang') return;
  if (mode === 'die') process.exit(3);
  if (msg.type === 'snapshot') return out({ id: msg.id, ok: true, snapshot: { programBuffer: { status: 'running' } } });
  if (msg.type === 'bad') return out({ id: msg.id, ok: false, error: { message: 'nope' } });
  out({ id: msg.id, ok: true, echo: msg });
});
rl.on('close', () => { if (mode !== 'ignore-stdin-close') process.exit(0); });
