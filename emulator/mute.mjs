// Prints what happened on the lines and in core 1 when the software leaves a question without an answer.
//   node mute.mjs [<dir>] [<seed>] [<between>] [<seconds>]
import { Chip } from './emu/chip.mjs'; import { WireHost, Bench } from './emu/host.mjs'; import { Owner } from './emu/car.mjs';
const dir = process.argv[2] ?? 'firmware', chip = new Chip(); chip.loadUf2(`${dir}/emu-blueme.uf2`); const b = new Bench(chip, `${dir}/emu-blueme.elf`); chip.boot();
const h = new WireHost(chip, { seed: +(process.argv[3] ?? 1), between: +(process.argv[4] ?? 17) }), c1 = chip.cores[1];
const ev = [], note = (t, x) => { ev.push([t, x]); if (ev.length > 400) ev.splice(0, 200); }; let was = 0, shown = 0;
const send = h.send.bind(h); h.send = function* (p) { note(chip.now, 'HOST ' + p.slice(0, 5).map((x) => x.toString(16)).join(' ')); const e = yield* send(p); note(chip.now, '     end'); return e; };
const hear = h.hear.bind(h); h.hear = function* (e, w) { const r = yield* hear(e, w); note(chip.now, r ? `  <- ${r.slice(0, 4).map((x) => x.toString(16)).join(' ')}` : `  <- NOTHING (${w})`); if (!r && shown < 3 && chip.now > 0.7e9) { shown++; const z = chip.now; console.log(`--- ${(z / 1e6).toFixed(3)} ms`); for (const [t, x] of ev.slice(-34)) console.log(((t - z) / 1000).toFixed(2).padStart(9), x); } return r; };
let parked = 0, open = 0; // core 1 waiting for the flash, with and without the interrupt of the wire
chip.probe = (c, t0) => {
	if (c.id === 0) return;
	const now = c.IPSR; if (now === 32 && was !== 32 && was !== 23) { if (c.enabledInterrupts & 0x80) open++; else parked++; } if (now !== was) { note(c.time, now === 23 ? `  handler in, flags ${chip.world.pio.flags.toString(2)}, from ${was}${c.PM ? ' PM' : ''}` : was === 23 ? `  handler out to ${now}, flags ${chip.world.pio.flags.toString(2)}` : `  irq ${now}`); was = now; }
};
const tr = chip.trace; chip.trace = (t, k, x) => { if (k === 'flash') note(t, `  FLASH ${x}`); tr(t, k, x); };
await b.play((async () => { const o = new Owner(b, h); await o.start(); await h.sleep(+(process.argv[5] ?? 2.5) * 1000); o.stop(); })(), 60000).catch((e) => console.log(e.message));

console.log(`${dir}, seed ${process.argv[3]}, ${process.argv[4]} bits: core 1 stopped for the flash or the button ${open + parked} times, ${parked} of them deaf; unanswered ${h.silent.length}`);
