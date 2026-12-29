// How long does the software adapter need for a reply, while the host polls it as densely as given?
//   node slow-adapter.mjs <bits between two transactions> [<dir>] [<seed>]
import { Chip } from './emu/chip.mjs'; import { WireHost, Bench } from './emu/host.mjs'; import { Car, Hub, bytes } from './emu/car.mjs';
const gap = +(process.argv[2] ?? 14), dir = process.argv[3] ?? 'firmware';
const chip = new Chip(); chip.loadUf2(`${dir}/emu-blueme.uf2`); const b = new Bench(chip, `${dir}/emu-blueme.elf`); chip.boot(); b.quiet = true;
const h = new WireHost(chip, { between: gap, seed: +(process.argv[4] ?? 1) }); const c1 = chip.cores[1];
const handler = b.sym.list.find((s) => s.name === 'handler' && s.size > 300 && s.at >= 0x20000000);
let inside = 0, from = 0, start = 0;
const prof = new Map(); let sample = 0;
chip.probe = (c, t0) => { if (c !== c1 || !from) return; const d = c.time - t0; if (c.IPSR === 23) inside += d; else if (++sample % 7 === 0) { const n = b.sym.at(c.registers[15]).split('+')[0]; prof.set(n, (prof.get(n) ?? 0) + 1); } };
const say = (t) => console.log(`gap ${gap}: ${t}`);
await b.play((async () => {
	const hub = new Hub(b, h); await hub.start(1); const a = new Car(b, hub.device(1)); await a.enumerate(undefined, 2); await a.usbserAttach(); await h.sleep(50); await a.openPort(); await h.sleep(20);
	for (const q of ['55 02 22 04 04 D3', '55 02 22 31 80 2A']) {
		a.rx = []; const t = h.now; from = t; inside = 0; start = c1.time; prof.clear();
		await a.h.write(a.epOut, bytes(q)); const acked = h.now;
		const n = q.includes('31 80') ? 133 : 9;
		while (a.rx.length < n && h.now - t < 1.2e9) await h.sleep(1);
		say(`${q}: accepted after ${((acked - t) / 1e6).toFixed(1)} ms, ${a.rx.length} bytes back after ${((h.now - t) / 1e6).toFixed(1)} ms; core 1 in the wire interrupt ${(100 * inside / (c1.time - start)).toFixed(1)} %`);
		console.log('   the rest of the time:', [...prof].sort((x, y) => y[1] - x[1]).slice(0, 9).map(([k, v]) => `${k} ${v}`).join(', '));
	}
})(), 30000).catch((e) => console.log(e.message));
const st = b.sym.get('softwire_stats') - 0x20000000; console.log('   ', ['packets', 'tokens', 'answers', 'naks', 'acks', 'lost', 'bad', 'slow'].map((k, i) => `${k} ${chip.sramView.getUint32(st + 4 * i, true)}`).join(' '), '| host none', h.stats.noAnswer);
if (process.env.LOG) console.log(b.log.split('\n').slice(-16).join('\n'));
