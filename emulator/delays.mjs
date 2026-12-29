// Which code keeps the interrupt of softwire.c waiting, and for how long?   node delays.mjs <seconds> [<dir>] [gap]
import { Chip } from './emu/chip.mjs'; import { WireHost, Bench } from './emu/host.mjs'; import { Car, Hub, bytes } from './emu/car.mjs';
const dir = process.argv[3] ?? 'firmware', chip = new Chip(); chip.loadUf2(`${dir}/emu-blueme.uf2`); const b = new Bench(chip, `${dir}/emu-blueme.elf`); chip.boot(); b.quiet = true;
const h = new WireHost(chip, { between: +(process.argv[4] ?? 40), seed: +(process.argv[5] ?? 1) }), c1 = chip.cores[1];
const seen = new Map(); let since = 0, path = [], why = '';
const ev = [], note = (t, x) => { ev.push([t, x]); if (ev.length > 60) ev.shift(); }; let was = 0, slow = 0, stat = b.sym.get('softwire_stats') - 0x20000000, shown = 0;
const send = h.send.bind(h); h.send = function* (p) { note(chip.now, 'HOST ' + p.map((x) => x.toString(16)).join(' ')); const e = yield* send(p); note(chip.now, '     end'); return e; };
const nat = h.nativeSend.bind(h); h.nativeSend = function* (p) { note(chip.now, 'IPOD ' + p.slice(0, 4).map((x) => x.toString(16)).join(' ')); yield* nat(p); note(chip.now, '     end'); };
chip.probe = (c, t0) => {
	if (c !== c1) return;
	const now = c.IPSR; if (now !== was) { note(c.time, now === 23 ? `  handler in, flags ${chip.world.pio.flags.toString(2)}, from ${was}` : was === 23 ? `  handler out to ${now}` : `  irq ${now}`); was = now; }
	const s = chip.sramView.getUint32(stat + 28, true); if (s !== slow) { slow = s; if (shown++ < 4) { console.log('--- slow'); const z = c.time; for (const [t, x] of ev.slice(-22)) console.log(((t - z) / 1000).toFixed(2).padStart(9), x); } }
	const waiting = c.pendingInterrupts & 0x80 && c.IPSR !== 23;
	if (waiting && !since) { since = t0; path = []; }
	if (since && waiting) { const n = b.sym.at(c.registers[15]).split('+')[0]; if (path.at(-1) !== n) path.push(n); why = c.PM ? 'interrupts off' : !(c.enabledInterrupts & 0x80) ? 'soft_lock' : ''; }
	if (since && !waiting) { const d = c.time - since; since = 0; if (d > 400) { const k = `${why}: ${path.slice(0, 7).join(' > ')}`, e = seen.get(k) ?? [0, 0, 0]; e[0]++; e[1] = Math.max(e[1], d); if (!e[2]) e[2] = c.time / 1e6; seen.set(k, e); } }
};
await b.play((async () => {
	const hub = new Hub(b, h); await hub.start(1); const a = new Car(b, hub.device(1)); await a.enumerate(undefined, 2); await a.usbserAttach(); await h.sleep(50); await a.openPort();
	await h.sleep(+process.argv[2] * 1000);
})(), 30000).catch((e) => console.log(e.message));
for (const [k, [n, max, at]] of [...seen].sort((x, y) => y[1][1] - x[1][1]).slice(0, 14)) console.log(`${(max / 1000).toFixed(2)} us at most, ${n} times over 0.4 us, first at ${at.toFixed(3)} ms   ${k}`);
const st = b.sym.get('softwire_stats') - 0x20000000; console.log(['packets', 'tokens', 'answers', 'naks', 'acks', 'lost', 'bad', 'slow'].map((k, i) => `${k} ${chip.sramView.getUint32(st + 4 * i, true)}`).join(' '), '| host none', h.stats.noAnswer, 'interrupts off', c1.irqOffMax, b.sym.at(c1.irqOffAt));
