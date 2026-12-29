// A USB host with the habits of an OHCI controller: 1 ms frames, first isochronous,
// then interrupt, then control and bulk until the frame is full. Data toggles are
// checked. Scripts are async functions, time only passes while they wait.
import { Symbols } from './chip.mjs';
import { crc5, crc16, encode, SE0, J } from './world.mjs';

const BIT = 1000 / 12; // ns
const TOKEN = 35 * BIT, GAP = 6 * BIT, SHAKE = 19 * BIT;
const packet = (n) => (35 + n * 8 * 1.03) * BIT; // sync, PID, data, CRC16, EOP, a bit of stuffing
const hx = (d, max = 32) => [...d.slice(0, max)].map((x) => x.toString(16).padStart(2, '0')).join(' ') + (d.length > max ? ` ... (${d.length})` : '');
export { hx };

export class Gone extends Error {} // the device has left while a script was talking to it

export class Host {
	constructor(chip, options = {}) {
		this.chip = chip; this.usb = chip.usb;
		this.o = { debounce: 100, resetMs: 20, recovery: 10, nextFrame: true, controlTimeout: 1000, ...options };
		this.power = true; this.connected = false; this.running = false;
		this.frame = 0; this.debounce = 0; this.pullupBlips = 0;
		this.addr = 0; this.root = this; this.views = [this];
		this.pipes = new Map(); this.controls = [];
		this.problems = []; this.waiters = []; this.resetting = null;
		this.controlLog = [];
		this.alarm = chip.clock.createAlarm(() => this.step());
		this.next = Math.ceil(chip.now / 1e6) * 1e6 + (this.o.phase ?? 0) * 1000; // us
		this.period = 1e6 * (1 + (this.o.ppm ?? 0) * 1e-6);
		this.gen = this.engine();
		this.alarm.schedule(this.next - chip.now);
	}
	get now() { return this.chip.now; }
	problem(text) { this.problems.push({ at: this.now, text }); this.chip.event('PROBLEM', text); }
	step() { const r = this.gen.next(); this.alarm.schedule(Math.max(1, r.value)); }

	// ---- engine

	*until(t) { if (t > this.now) yield t - this.now; }
	*engine() {
		for (;;) {
			yield* this.until(this.next);
			const start = this.next, end = start + this.period;
			this.next = end;
			this.done?.();
			const attached = this.power && this.usb.attached;
			if (this.setLines && !this.resetting) { const l = attached ? J : SE0; if (this.chip.world.idleLine !== l) this.setLines(l); }
			if (!this.connected) {
				if (!attached) { if (this.debounce) this.pullupBlips++; this.debounce = 0; continue; }
				if (++this.debounce < this.o.debounce) continue;
				this.connected = true; this.debounce = 0;
				this.chip.event('host', 'device connected');
				this.signal('connect');
			} else if (!attached) {
				this.connected = false; this.running = false; this.addr = 0;
				this.chip.event('host', 'device disconnected');
				this.dropAll('disconnected');
				this.signal('disconnect');
				continue;
			}
			if (this.resetting) {
				const r = this.resetting;
				if (!r.at) { r.at = start; this.dropAll('reset'); this.addr = 0; this.chip.event('host', 'bus reset'); this.setLines?.(SE0); yield 3000; this.usb.busReset(); }
				if (start < r.at + r.ms * 1e6) continue;
				this.setLines?.(J); yield 5000;
				this.resetting = null; this.running = true;
				r.resolve();
				this.poke();
			}
			if (!this.running) continue;
			this.frame = (this.frame + 1) & 0x7ff;
			yield* this.tSof();
			this.onSof?.(this.frame);
			for (const p of this.allPipes()) if (p.type === 'iso' && p.active) { yield this.between(); yield* this.iso(p); }
			for (const p of this.allPipes()) if (p.type === 'int' && p.queue.length && this.frame % p.interval === 0) { yield this.between(); yield* this.pipe(p); }
			while (this.running && !this.resetting) {
				let busy = false;
				const left = () => end - this.now - 10000;
				if (this.controls.length && left() + 8000 > TOKEN + packet(this.controls[0].stage === 'data' ? 64 : 8) + SHAKE + 4 * GAP) { busy = true; yield this.between(); yield* this.control1(this.controls[0]); }
				for (const p of this.allPipes()) if (p.type === 'bulk' && p.queue.length && left() > TOKEN + packet(64) + SHAKE + 3 * GAP) { busy = true; yield this.between(); yield* this.pipe(p); }
				if (busy) continue;
				if (left() < 12000) break;
				yield 5000; // something new may come in
			}
		}
	}
	allPipes() { const l = []; for (const v of this.views) l.push(...v.pipes.values()); return l; }
	between() { return 2 * GAP; }
	// ---- the transactions
	*tSof() { yield TOKEN; this.usb.sof(this.frame); }
	*tIn(addr, ep, type) {
		yield TOKEN + GAP;
		const r = this.usb.inToken(addr, ep);
		if (r.kind === 'nak') yield SHAKE;
		if (r.kind === 'data') { yield packet(r.data.length) + (type === 'iso' ? 0 : GAP + SHAKE); this.usb.inDone(); }
		return r;
	}
	*tOut(addr, ep, pid, data) {
		yield TOKEN + GAP + packet(data.length);
		const r = this.usb.outToken(addr, ep, pid, data);
		yield GAP + SHAKE;
		return r;
	}
	*tSetup(addr, bytes) {
		yield TOKEN + GAP + packet(8);
		const r = this.usb.setup(addr, bytes);
		yield GAP + SHAKE;
		return r;
	}
	*iso(p) {
		const r = yield* this.tIn(p.view.addr, p.ep, 'iso');
		if (r.kind !== 'data') { p.missed.push({ at: this.now, frame: this.frame, n: p.packets.length, kind: r.kind, b: r.b }); this.chip.event('iso', `NO ANSWER (${r.kind})`); if (p.onMiss) p.onMiss(); return; }
		if (r.data.length > p.mps) this.problem(`isochronous packet of ${r.data.length} bytes`);
		p.packets.push({ at: this.now, data: r.data, b: r.b });
	}
	// one transaction of an interrupt or bulk pipe
	*pipe(p) {
		const q = p.queue[0];
		if (p.dir === 'in') {
			const r = yield* this.tIn(p.view.addr, p.ep, p.type);
			if (r.kind === 'nak') return;
			if (r.kind === 'data') {
				if (r.pid !== p.toggle) { this.problem(`endpoint ${p.ep} IN: DATA${r.pid} came, DATA${p.toggle} expected, packet ignored: ${hx(r.data)}`); return; }
				p.toggle ^= 1; p.errors = 0;
				if (r.data.length > p.mps) this.problem(`endpoint ${p.ep} IN: ${r.data.length} bytes`);
				q.data.push(...r.data);
				q.packets.push({ at: this.now, n: r.data.length });
				if (r.data.length < p.mps || q.data.length >= q.len) this.finish(p, { data: Uint8Array.from(q.data), packets: q.packets });
				return;
			}
			if (r.kind === 'stall') { this.finish(p, { error: 'stall' }); return; }
			if (++p.errors >= 3) { p.errors = 0; this.finish(p, { error: 'no answer' }); }
			return;
		}
		const part = q.data.subarray(q.sent, q.sent + p.mps);
		const r = yield* this.tOut(p.view.addr, p.ep, p.toggle, part);
		if (r === 'nak') { if (this.now - q.at > 1e9 && !q.told) { q.told = true; this.problem(`endpoint ${p.ep} OUT: refused for a second`); } return; }
		if (r === 'ack') { p.toggle ^= 1; p.errors = 0; q.sent += part.length; if (q.sent >= q.data.length) this.finish(p, {}); return; }
		if (r === 'stall') { this.finish(p, { error: 'stall' }); return; }
		if (++p.errors >= 3) { p.errors = 0; this.finish(p, { error: 'no answer' }); }
	}
	finish(p, result) { const q = p.queue.shift(); if (q) this.resolve(q.resolve, result); }

	// one transaction of a control transfer
	*control1(c) {
		const s = c.setup, isIn = !!(s[0] & 0x80), length = s[6] | s[7] << 8;
		const fail = (error) => { if (this.controls[0] === c) this.controls.shift(); c.log.result = error; this.resolve(c.resolve, { error, data: Uint8Array.from(c.data) }); };
		if (this.now - c.at > this.o.controlTimeout * 1e6) { this.problem(`control request ${hx(s)} not answered within ${this.o.controlTimeout} ms (${c.stage})`); fail('timeout'); return; }
		const lost = () => { if (++c.errors >= 3) { fail('no answer'); } };
		if (c.stage === 'setup') {
			const r = yield* this.tSetup(c.view.addr, s);
			if (r !== 'ack') { lost(); return; }
			c.errors = 0; c.toggle = 1;
			c.stage = !length ? 'status' : 'data';
			return;
		}
		const statusIn = c.stage === 'status' && (!isIn || !length);
		if ((c.stage === 'data' && isIn) || statusIn) {
			const r = yield* this.tIn(c.view.addr, 0, 'control');
			if (r.kind === 'nak') { yield 8000; return; }
			if (r.kind === 'stall') { fail('stall'); return; }
			if (r.kind !== 'data') { lost(); return; }
			const want = statusIn ? 1 : c.toggle;
			if (r.pid !== want) { this.problem(`control ${hx(s)} ${c.stage}: DATA${r.pid} came, DATA${want} expected`); lost(); return; }
			c.errors = 0;
			if (statusIn) {
				if (r.data.length) this.problem(`control ${hx(s)}: status stage with ${r.data.length} bytes`);
				this.controls.shift(); c.log.result = 'ok'; c.log.done = this.now;
				if (s[0] === 0 && s[1] === 5) c.view.addr = s[2];
				this.resolve(c.resolve, { data: Uint8Array.from(c.data) });
				return;
			}
			c.toggle ^= 1;
			c.data.push(...r.data);
			if (c.data.length > length) this.problem(`control ${hx(s)}: ${c.data.length} bytes for ${length}`);
			if (r.data.length < this.mps0 || c.data.length >= length) { c.stage = 'status'; c.toggle = 1; }
			return;
		}
		// OUT: data, or the status after data IN
		const out = c.stage === 'data' ? c.out.subarray(c.sent, c.sent + this.mps0) : new Uint8Array(0);
		const r = yield* this.tOut(c.view.addr, 0, c.stage === 'data' ? c.toggle : 1, out);
		if (r === 'nak') { yield 8000; return; }
		if (r === 'stall') { fail('stall'); return; }
		if (r !== 'ack') { lost(); return; }
		c.errors = 0;
		if (c.stage === 'data') { c.toggle ^= 1; c.sent += out.length; if (c.sent >= length) c.stage = 'status'; return; }
		this.controls.shift(); c.log.result = 'ok'; c.log.done = this.now;
		this.resolve(c.resolve, { data: Uint8Array.from(c.data) });
	}
	get mps0() { return 64; }

	// ---- for the scripts

	poke() { this.chip.stop = 'host'; }
	// The driver hears about it in the next frame (done queue), or at once
	resolve(f, v) {
		if (!this.o.nextFrame) { f(v); this.poke(); return; }
		const h = this.root;
		(h.finished ??= []).push([f, v]);
		h.done = () => { const l = h.finished; h.finished = []; h.done = null; for (const [g, w] of l) g(w); h.poke(); };
	}
	dropAll(error) {
		if (this.silent) this.silent = this.silent.filter((q) => this.now - q.at > 1e6); // cut off by a reset
		for (const c of this.controls.splice(0)) { c.log.result = error; this.resolve(c.resolve, { error, data: new Uint8Array(0) }); }
		for (const v of this.views) v.dropPipes(error);
	}
	dropPipes(error) {
		for (const p of this.pipes.values()) { for (const q of p.queue.splice(0)) this.resolve(q.resolve, { error }); p.active = false; }
		this.pipes.clear();
	}
	// Another device on the same bus: its own address and endpoints
	device(name, connect, reset) {
		const v = Object.create(this.root);
		v.name = name; v.addr = 0; v.pipes = new Map(); v.connect = connect; v.busReset = reset;
		this.root.views.push(v);
		return v;
	}
	remove(v) { v.gone = true; v.dropPipes('disconnected'); this.root.views.splice(this.root.views.indexOf(v), 1); }
	signal(what) { for (const w of this.waiters.filter((x) => x.what === what)) { this.waiters.splice(this.waiters.indexOf(w), 1); w.resolve(); this.poke(); } }
	waitFor(what) { return new Promise((resolve) => this.waiters.push({ what, resolve })); }
	sleep(ms) { return new Promise((resolve) => { const a = this.chip.clock.createAlarm(() => { resolve(); this.poke(); }); a.schedule(ms * 1e6); }); }
	async connect() { if (!this.connected) await this.waitFor('connect'); }
	// now: at this very moment, whatever is on the bus
	busReset(ms = this.o.resetMs, now = false) {
		return new Promise((resolve) => {
			this.root.resetting = { ms, resolve };
			if (now) { this.resetting.at = this.now; this.dropAll('reset'); this.addr = 0; this.chip.event('host', 'bus reset in the middle of things'); this.setLines?.(SE0); this.usb.busReset(); }
		});
	}
	async suspend(ms) { this.running = false; await this.sleep(ms); this.running = true; }

	control(type, request, value = 0, index = 0, data = 0) {
		const length = typeof data === 'number' ? data : data.length;
		const setup = Uint8Array.of(type, request, value & 0xff, value >> 8, index & 0xff, index >> 8, length & 0xff, length >> 8);
		const log = { at: this.now, setup, result: 'pending' };
		this.controlLog.push(log);
		this.chip.event('control', `${hx(setup)}${typeof data === 'number' ? '' : ' | ' + hx(data)}`);
		return new Promise((resolve) => this.controls.push({ setup, out: typeof data === 'number' ? new Uint8Array(length) : Uint8Array.from(data), sent: 0, data: [], stage: 'setup', errors: 0, at: this.now, resolve, log, view: this }));
	}
	// The same, but anything other than success is a problem
	async request(...a) {
		const r = await this.control(...a);
		if (r.error && (this.gone || (this.root.whole && /reset|disconnected/.test(r.error)))) throw new Gone(r.error);
		if (r.error) this.problem(`request ${a.slice(0, 4).map((x) => x.toString(16)).join(' ')} failed: ${r.error}`);
		return r.data;
	}
	open(ep, type, mps, interval = 1) {
		const p = { ep: ep & 0xf, dir: ep & 0x80 ? 'in' : 'out', type, mps, interval, toggle: 0, errors: 0, queue: [], active: false, packets: [], missed: [], view: this };
		this.pipes.set(ep, p);
		return p;
	}
	read(ep, len) { const p = this.pipes.get(ep); return new Promise((resolve) => p.queue.push({ len, data: [], packets: [], resolve, at: this.now })); }
	write(ep, data) { const p = this.pipes.get(ep); return new Promise((resolve) => p.queue.push({ data: Uint8Array.from(data), sent: 0, resolve, at: this.now })); }
}

// ---------------------------------------------------------------- the same with real packets on the lines

const PIDS = { out: 0xe1, in: 0x69, sof: 0xa5, setup: 0x2d, data: [0xc3, 0x4b], ack: 0xd2, nak: 0x5a, stall: 0x1e };
const hold = (v) => [v & 0xff, v >> 8];
const token = (pid, v) => [0x80, pid, ...hold(v | crc5(v) << 11)];
const dataPacket = (pid, d) => [0x80, PIDS.data[pid], ...d, ...hold(crc16(d))];
const B16 = 1000 / 12; // one bit

export class WireHost extends Host {
	constructor(chip, options) {
		super(chip, { gapMin: 2.5, gapMax: 7, between: 17, ...options }); // between: bits from one transaction to the next, on average
		this.seed = this.o.seed ?? 1; this.stats = { soft: 0, native: 0, noAnswer: 0, crc: 0, latency: [99, 0], ghosts: 0 }; this.silent = []; // questions nobody answered
	}
	random() { this.seed = Math.imul(this.seed, 1103515245) + 12345 & 0x7fffffff; return this.seed / 0x80000000; }
	between() { return Math.max(2, this.o.between + (this.random() - 0.5) * 4) * B16; }
	gap() { return (this.o.gapMin + (this.o.gapMax - this.o.gapMin) * this.random()) * B16; }
	*send(bytes) { // returns the cycle in which the J after the end begins
		const w = this.chip.world, s = encode(bytes), at = this.now + 20;
		w.changes.length = 0;
		w.drive('host', at, s);
		const end = w.host.t0 + (s.length - 1) * 16;
		yield w.time(end) - this.now + 1;
		return end;
	}
	*nativeSend(bytes) { // the iPod answers after 2 to 6.5 bits
		const w = this.chip.world, s = encode(bytes);
		w.drive('native', this.now + (2 + 4.5 * this.random()) * B16, s);
		this.stats.native++;
		yield w.time(w.native.t0 + (s.length - 1) * 16) - this.now + 1;
	}
	// Whatever the software sends within 18 bit times
	*hear(end, what) {
		const w = this.chip.world, catchUp = () => w.advance(w.cycle(this.now));
		let r = null;
		for (let i = 0; i < 19 && !r; i++) { yield B16; catchUp(); r = w.heard(end); }
		if (!r) { this.stats.noAnswer++; this.silent.push({ at: this.now, addr: +/\d+/.exec(what)[0], what }); return null; }
		for (let i = 0; i < 1500 && !r.end; i++) { yield B16 / 2; catchUp(); r = w.heard(end); }
		if (!r.end) { this.problem(`${what}: an answer without an end`); return null; }
		const late = (r.start - end) / 16, l = this.stats.latency; l[0] = Math.min(l[0], late); l[1] = Math.max(l[1], late);
		this.stats.soft++;
		if (late > 16) this.problem(`${what}: answer after ${late.toFixed(1)} bit times`);
		if (r.bad || r.bytes[0] !== 0x80 || r.eop < 28 || r.eop > 40) { this.stats.crc++; this.problem(`${what}: unreadable answer ${hx(r.bytes)} ${r.bad} end ${r.eop}`); return null; }
		return r.bytes;
	}
	parse(b, what) {
		if (!b) return { kind: 'timeout' };
		if (b[1] === PIDS.nak && b.length === 2) return { kind: 'nak' };
		if (b[1] === PIDS.stall && b.length === 2) return { kind: 'stall' };
		if (b[1] === PIDS.ack && b.length === 2) return { kind: 'ack' };
		const pid = PIDS.data.indexOf(b[1]), d = Uint8Array.from(b.slice(2, -2));
		if (pid < 0 || b.length < 4 || crc16(d) !== (b.at(-2) | b.at(-1) << 8)) { this.stats.crc++; this.problem(`${what}: wrong answer ${hx(b)}`); return { kind: 'timeout' }; }
		return { kind: 'data', pid, data: d };
	}
	*tSof() { yield* this.send(token(PIDS.sof, this.frame)); this.usb.sof(this.frame); }
	*tIn(addr, ep, type) {
		const end = yield* this.send(token(PIDS.in, addr | ep << 7)), n = this.usb.inToken(addr, ep), what = `IN ${addr}.${ep}`;
		let r = n;
		if (n.kind === 'nak') yield* this.nativeSend([0x80, PIDS.nak]);
		else if (n.kind === 'stall') yield* this.nativeSend([0x80, PIDS.stall]);
		else if (n.kind === 'data') yield* this.nativeSend(dataPacket(n.pid, n.data));
		else r = this.parse(yield* this.hear(end, what), what);
		if (r.kind === 'data' && type !== 'iso') { yield this.gap(); yield* this.send([0x80, PIDS.ack]); }
		if (n.kind === 'data') this.usb.inDone();
		return r;
	}
	*answer(end, n, what) {
		let r = n;
		if (n === 'timeout') { r = this.parse(yield* this.hear(end, what), what).kind; if (r === 'data') { this.problem(`${what}: answered with data`); r = 'timeout'; } } else yield* this.nativeSend([0x80, PIDS[n]]);
		return r;
	}
	*tOut(addr, ep, pid, data) {
		yield* this.send(token(PIDS.out, addr | ep << 7)); yield this.gap();
		const end = yield* this.send(dataPacket(pid, data));
		return yield* this.answer(end, this.usb.outToken(addr, ep, pid, data), `OUT ${addr}.${ep}`);
	}
	*tSetup(addr, bytes) {
		yield* this.send(token(PIDS.setup, addr)); yield this.gap();
		const end = yield* this.send(dataPacket(0, bytes));
		return yield* this.answer(end, this.usb.setup(addr, bytes), `SETUP ${addr}`);
	}
	// both lines low for the whole time of a reset
	setLines(l) { this.chip.world.advance(this.chip.world.cycle(this.now)); this.chip.world.setIdle(l); }
}

// ---------------------------------------------------------------- running a script

export class Bench {
	constructor(chip, elf) {
		this.chip = chip; this.sym = new Symbols(elf);
		this.ring = this.sym.get('ring', 16384); this.head = this.sym.get('head', 4);
		this.logAt = 8; this.log = ''; this.checks = []; this.lines = [];
		this.trail = [];
		chip.trace = (t, kind, text) => { this.trail.push(`${(t / 1e6).toFixed(3)} ${kind}: ${text}`); if (this.trail.length > 4000) this.trail.splice(0, 2000); };
		this.quiet = false;
		this.wall = Date.now();
	}
	say(text) { this.lines.push(text); if (!this.quiet && !this.hush) console.log(text); }
	tell(text) { this.lines.push(text); console.log(text); } // even while others are to be quiet
	sure(cond, text) { this.checks.push({ ok: !!cond, text }); this.tell(`${cond ? 'ok     ' : 'FAILED '} ${text}`); return !!cond; }
	ok(cond, text) { this.checks.push({ ok: !!cond, text }); this.say(`${cond ? 'ok     ' : 'FAILED '} ${text}`); return !!cond; }
	pullLog() {
		const v = this.chip.sramView, r = this.ring - 0x20000000;
		let head = v.getUint32(this.head - 0x20000000, true);
		// a line has its place before its text: do what complete() in log.c does
		if (this.sym.has('writing_from')) {
			const w = this.sym.get('writing') - 0x20000000, f = this.sym.get('writing_from') - 0x20000000;
			for (const i of [0, 1]) if (this.chip.sram[w + i]) head = Math.min(head, v.getUint32(f + 4 * i, true));
		}
		if (head < this.logAt) this.logAt = 8;
		if (head - this.logAt > 16384) { this.log += '[...]\n'; this.logAt = head - 16384; }
		let s = '';
		for (; this.logAt < head; this.logAt++) s += String.fromCharCode(this.chip.sram[r + this.logAt % 16384]);
		this.log += s.replace(/\r/g, '');
	}
	where() { return this.chip.cores.map((c) => `core ${c.id}: pc ${this.sym.at(c.registers[15])} lr ${this.sym.at(c.registers[14])} ipsr ${c.IPSR}${c.waiting ? ' sleeping' : ''}`).join('\n  '); }
	callers(core, n = 12) { // return addresses on the stack, roughly
		const out = [];
		for (let a = core.SP; a < 0x20042000 && out.length < n; a += 4) {
			const v = this.chip.sramView.getUint32(a - 0x20000000, true);
			if (v & 1 && ((v > 0x10000100 && v < 0x10020000) || (v > 0x200000c0 && v < 0x20002000))) { const s = this.sym.at(v); if (!/^\d/.test(s)) out.push(s); }
		}
		return out.join(' < ');
	}
	async play(script, limitMs = 60000) {
		const { chip } = this;
		let done = false, error = null;
		script.then(() => { done = true; }, (e) => { error = e; });
		const until = chip.now + limitMs * 1e6;
		for (;;) {
			await new Promise(setImmediate);
			if (done || error) break;
			chip.stop = null;
			try { chip.run(Math.min(until, chip.now + 20e6)); } catch (e) {
				this.pullLog();
				e.message = `${e.message}\n  at ${(chip.now / 1e6).toFixed(3)} ms\n  ${this.where()}\n  stack of core ${chip.cur.id}: ${this.callers(chip.cur)}`;
				throw e;
			}
			this.pullLog();
			if (chip.rebooted != null) {
				const s = chip.watchdog.scratchData;
				throw new Error(`REBOOT through the watchdog at ${(chip.now / 1e6).toFixed(3)} ms (reason ${chip.rebooted})` +
					(s[0] === 0x43525348 ? `, crash() from ${this.sym.at(s[2])} on core ${s[3]}` : '') + `\n  ${this.where()}\n  stack of core ${chip.cur.id}: ${this.callers(chip.cur)}`);
			}
			if (chip.now >= until) throw new Error(`the script did not end within ${limitMs} ms\n  ${this.where()}`);
		}
		if (error) throw error;
	}
}
