// PIO0, DMA and the two USB lines, cycle by cycle of clk_sys. A general interpreter: the
// programs, pins, shifts and dividers are what the firmware has written, nothing is assumed.
// Between packets, when every state machine only repeats itself, time is skipped.
//
// Assumed: a DMA transfer reads at once and writes DMA_LAG cycles later; without pacing one
// transfer every 2 cycles; two cycles of input synchroniser; the lines show in USBPHY_DIRECT
// PHY_LAG cycles after they change. No contention on the bus.
import { BasePeripheral } from '../node_modules/rp2040js/dist/esm/peripherals/peripheral.js';

const DMA_LAG = +(process.env.DMA_LAG ?? 4), PHY_LAG = +(process.env.PHY_LAG ?? 2);
export const J = 1, K = 2, SE0 = 0; // bit 0 D+, bit 1 D-

class Sm {
	constructor(i) {
		this.i = i; this.on = false; this.pc = 0; this.x = 0; this.y = 0; this.isr = 0; this.isrc = 0; this.osr = 0; this.osrc = 32;
		this.delay = 0; this.irqWait = false; this.inject = -1; this.tx = []; this.rx = []; this.div = 1; this.acc = 0; this.regs = [0x10000, 0x1f000, 0xc0000, 0, 0, 0x14000000];
		this.set();
	}
	set() {
		const [clk, ex, sh, , , pin] = this.regs;
		this.div = ((clk >>> 16) || 65536) + (clk >> 8 & 0xff) / 256;
		this.wrapB = ex >> 7 & 31; this.wrapT = ex >> 12 & 31; this.jmp = ex >> 24 & 31;
		this.autopush = sh >> 16 & 1; this.autopull = sh >> 17 & 1; this.inRight = sh >> 18 & 1; this.outRight = sh >> 19 & 1;
		this.pushT = (sh >> 20 & 31) || 32; this.pullT = (sh >> 25 & 31) || 32;
		this.txDepth = sh >>> 30 & 1 ? 8 : sh >>> 31 ? 0 : 4; this.rxDepth = sh >>> 31 ? 8 : sh >>> 30 & 1 ? 0 : 4;
		this.outBase = pin & 31; this.setBase = pin >> 5 & 31; this.inBase = pin >> 15 & 31; this.outCount = pin >> 20 & 63; this.setCount = pin >> 26 & 7; this.side = pin >>> 29;
	}
}

class Pio extends BasePeripheral {
	constructor(chip, world) {
		super(chip, 'PIO0');
		this.w = world; this.mem = new Uint16Array(32); this.sm = [0, 1, 2, 3].map((i) => new Sm(i));
		this.flags = 0; this.fdebug = 0; this.inte = [0, 0]; this.intf = [0, 0]; this.bypass = 0;
		this.pinValues = 0; this.pinDirections = 0; this.machines = []; // the names gpio-pin.js knows
		this.sync1 = 0; this.pins = 0; this.overruns = 0; this.line0 = false; this.line1 = false;
	}
	get raw() { let v = (this.flags & 15) << 8; for (const s of this.sm) v |= (s.rx.length ? 1 : 0) << s.i | (s.tx.length < s.txDepth ? 16 : 0) << s.i; return v; }
	irq() {
		const r = this.raw, a = !!((r & this.inte[0]) | this.intf[0]), b = !!((r & this.inte[1]) | this.intf[1]);
		if (a !== this.line0) { this.line0 = a; this.w.chip.setInterrupt(7, a); if (a) this.w.raised = true; }
		if (b !== this.line1) { this.line1 = b; this.w.chip.setInterrupt(8, b); if (b) this.w.raised = true; }
	}
	readUint32(o) {
		this.w.sync();
		if (o >= 0x20 && o < 0x30) { const s = this.sm[(o - 0x20) >> 2]; if (!s.rx.length) return 0; const v = s.rx.shift(); this.w.stir(); this.irq(); return v; }
		if (o >= 0xc8 && o < 0x128) { const s = this.sm[(o - 0xc8) / 24 | 0], r = (o - 0xc8) % 24 >> 2; return r === 3 ? s.pc : r === 4 ? this.mem[s.pc] : s.regs[r]; }
		switch (o) {
		case 0x00: return this.sm.reduce((v, s) => v | (s.on ? 1 << s.i : 0), 0);
		case 0x04: return this.sm.reduce((v, s) => v | (s.rx.length >= s.rxDepth ? 1 << s.i : 0) | (!s.rx.length ? 0x100 << s.i : 0) | (s.tx.length >= s.txDepth ? 0x10000 << s.i : 0) | (!s.tx.length ? 0x1000000 << s.i : 0), 0);
		case 0x08: return this.fdebug;
		case 0x0c: return this.sm.reduce((v, s) => v | s.tx.length << 8 * s.i | s.rx.length << 8 * s.i + 4, 0);
		case 0x30: return this.flags;
		case 0x38: return this.bypass;
		case 0x3c: return this.pinValues; case 0x40: return this.pinDirections; case 0x44: return 0x200404;
		case 0x128: return this.raw;
		case 0x12c: return this.inte[0]; case 0x130: return this.intf[0]; case 0x134: return (this.raw & this.inte[0]) | this.intf[0];
		case 0x138: return this.inte[1]; case 0x13c: return this.intf[1]; case 0x140: return (this.raw & this.inte[1]) | this.intf[1];
		}
		return 0;
	}
	writeUint32(o, v) {
		this.w.sync(); this.w.stir();
		if (o >= 0x10 && o < 0x20) this.push((o - 0x10) >> 2, v);
		else if (o >= 0x48 && o < 0xc8) this.mem[(o - 0x48) >> 2] = v;
		else if (o >= 0xc8 && o < 0x128) {
			const s = this.sm[(o - 0xc8) / 24 | 0], r = (o - 0xc8) % 24 >> 2;
			if (r === 4) { if (s.on) { if (s.inject >= 0) this.w.problem(`PIO instruction for state machine ${s.i} written before the last one ran`); s.inject = v & 0xffff; } else this.exec(s, v & 0xffff, true); } else if (r !== 3) {
				const join = s.regs[2] >>> 30;
				s.regs[r] = v >>> 0; s.set();
				if (r === 2 && v >>> 30 !== join) s.tx = [], s.rx = [];
			}
		} else switch (o) {
		case 0x00:
			for (const s of this.sm) {
				s.on = !!(v >> s.i & 1);
				if (v >> 4 + s.i & 1) s.isr = 0, s.isrc = 0, s.osrc = 32, s.delay = 0, s.irqWait = false;
				if (v >> 8 + s.i & 1) s.acc = 0;
			}
			break;
		case 0x08: this.fdebug &= ~this.rawWriteValue; break;
		case 0x30: this.flags &= ~this.rawWriteValue; break;
		case 0x34: this.flags |= v; break;
		case 0x38: this.bypass = v; break;
		case 0x12c: this.inte[0] = v; break; case 0x130: this.intf[0] = v; break; case 0x138: this.inte[1] = v; break; case 0x13c: this.intf[1] = v; break;
		}
		this.irq();
	}
	push(i, v) { const s = this.sm[i]; if (s.tx.length >= s.txDepth) { this.fdebug |= 1 << 16 + i; if (s.on) this.overruns++; return; } s.tx.push(v >>> 0); }
	put(base, count, v, what) { for (let i = 0; i < count; i++) { const b = 1 << (base + i & 31); this[what] = v >> i & 1 ? this[what] | b : this[what] & ~b; } }
	// Runs one instruction. false: it has to wait
	exec(s, op, injected) {
		const a = op & 0xff, n = a & 31;
		let next = s.pc === s.wrapT ? s.wrapB : s.pc + 1 & 31, jump = false;
		switch (op >> 13) {
		case 0: switch (a >> 5) {
			case 0: jump = true; break; case 1: jump = s.x === 0; break; case 2: jump = s.x !== 0; s.x = s.x - 1 >>> 0; break;
			case 3: jump = s.y === 0; break; case 4: jump = s.y !== 0; s.y = s.y - 1 >>> 0; break; case 5: jump = s.x !== s.y; break;
			case 6: jump = !!(this.pins >> s.jmp & 1); break; case 7: jump = s.osrc < s.pullT; break; }
			break;
		case 1: {
			const want = a >> 7, src = a >> 5 & 3;
			if (src === 2) { const f = 1 << (n & 7); if (!!(this.flags & f) !== !!want) return false; if (want) { this.flags &= ~f; this.irq(); } } else if ((this.pins >> ((src ? s.inBase : 0) + n & 31) & 1) !== want) return false;
			break;
		}
		case 2: {
			const c = n || 32;
			if (s.autopush && Math.min(32, s.isrc + c) >= s.pushT && s.rx.length >= s.rxDepth) { this.fdebug |= 1 << s.i; return false; }
			const v = this.source(s, a >> 5);
			s.isr = c === 32 ? v >>> 0 : s.inRight ? (s.isr >>> c | v << 32 - c) >>> 0 : (s.isr << c | v & (1 << c) - 1) >>> 0;
			s.isrc = Math.min(32, s.isrc + c);
			if (s.autopush && s.isrc >= s.pushT) { s.rx.push(s.isr); s.isr = 0; s.isrc = 0; this.irq(); }
			break;
		}
		case 3: {
			const c = n || 32;
			if (s.autopull && s.osrc >= s.pullT) { this.fdebug |= 1 << 24 + s.i; return false; } // tick() refills
			const v = c === 32 ? s.osr : s.outRight ? s.osr & (1 << c) - 1 : s.osr >>> 32 - c;
			s.osr = c === 32 ? 0 : s.outRight ? s.osr >>> c : s.osr << c >>> 0;
			s.osrc = Math.min(32, s.osrc + c);
			switch (a >> 5) { case 0: this.put(s.outBase, s.outCount, v, 'pinValues'); break; case 1: s.x = v >>> 0; break; case 2: s.y = v >>> 0; break; case 3: break; case 4: this.put(s.outBase, s.outCount, v, 'pinDirections'); break; case 5: next = v & 31; break; case 6: s.isr = v >>> 0; s.isrc = c; break; default: throw new Error('PIO out exec'); }
			break;
		}
		case 4:
			if (a & 0x80) { if (a & 0x40 && s.osrc < s.pullT) break; if (!s.tx.length) { if (a & 0x20) return false; s.osr = s.x; } else s.osr = s.tx.shift(); s.osrc = 0; } else { if (a & 0x40 && s.isrc < s.pushT) break; if (s.rx.length >= s.rxDepth) { if (a & 0x20) return false; } else s.rx.push(s.isr); s.isr = 0; s.isrc = 0; }
			this.irq();
			break;
		case 5: {
			let v = this.source(s, a & 7);
			if ((a >> 3 & 3) === 1) v = ~v >>> 0; else if ((a >> 3 & 3) === 2) { let r = 0; for (let i = 0; i < 32; i++) r = r << 1 | v >>> i & 1; v = r >>> 0; }
			switch (a >> 5) { case 0: this.put(s.outBase, s.outCount, v, 'pinValues'); break; case 1: s.x = v; break; case 2: s.y = v; break; case 5: next = v & 31; break; case 6: s.isr = v; s.isrc = 0; break; case 7: s.osr = v; s.osrc = 0; break; default: throw new Error('PIO mov'); }
			break;
		}
		case 6: {
			const f = 1 << (n & 7);
			if (n & 16) throw new Error('PIO relative irq');
			if (a & 0x40) this.flags &= ~f;
			else if (a & 0x20) { if (!s.irqWait) { this.flags |= f; s.irqWait = true; this.irq(); return false; } if (this.flags & f) return false; s.irqWait = false; } else this.flags |= f;
			this.irq();
			break;
		}
		case 7: switch (a >> 5) { case 0: this.put(s.setBase, s.setCount, n, 'pinValues'); break; case 1: s.x = n; break; case 2: s.y = n; break; case 4: this.put(s.setBase, s.setCount, n, 'pinDirections'); break; } break;
		}
		if (jump) next = n, s.irqWait = false;
		if (!injected || jump) s.pc = next;
		if (!injected) s.delay = op >> 8 & 31; // no side-set in these programs
		if (s.side) throw new Error('PIO side-set is not modelled');
		return true;
	}
	source(s, k) { switch (k) { case 0: return (this.pins >>> s.inBase | (s.inBase ? this.pins << 32 - s.inBase : 0)) >>> 0; case 1: return s.x; case 2: return s.y; case 3: return 0; case 6: return s.isr; case 7: return s.osr; } throw new Error(`PIO source ${k}`); }
	tick(outside) { // outside: the pads as the synchroniser sees them
		this.pins = this.sync1; this.sync1 = outside;
		for (let i = 3; i >= 0; i--) {
			const s = this.sm[i];
			if (!s.on) continue;
			if (s.div !== 1) { s.acc += 1; if (s.acc < s.div) continue; s.acc -= s.div; }
			if (s.inject >= 0) { const op = s.inject; s.inject = -1; this.exec(s, op, true); continue; }
			if (s.delay) { s.delay--; continue; }
			const refill = s.autopull && s.osrc >= s.pullT && s.tx.length;
			this.exec(s, this.mem[s.pc], false);
			if (refill) { s.osr = s.tx.shift(); s.osrc = 0; }
		}
	}
	state() { let h = this.flags * 31 + this.pins; for (const s of this.sm) if (s.on) h = (h * 1000003 ^ (s.pc | s.delay << 5 | s.rx.length << 10 | s.isrc << 14 | (s.irqWait ? 1 << 20 : 0)) ^ s.x * 7 ^ s.y * 13 ^ s.isr) | 0; return h; }
}

class Dma extends BasePeripheral {
	constructor(chip, world) {
		super(chip, 'DMA'); this.w = world; this.timer = [0, 0, 0, 0]; this.acc = [0, 0, 0, 0]; this.intr = 0; this.inte = [0, 0];
		this.ch = Array.from({ length: 12 }, (_, i) => ({ i, read: 0, write: 0, count: 0, reload: 0, ctrl: i << 11, busy: false, due: 0, wait: 0 }));
		this.running = 0; this.late = [];
	}
	readUint32(o) {
		this.w.sync();
		if (o < 0x300) {
			const c = this.ch[o >> 6], r = [[0, 1, 2, 3], [3, 0, 1, 2], [3, 2, 0, 1], [3, 1, 2, 0]][o >> 4 & 3][o >> 2 & 3];
			return r === 0 ? c.read : r === 1 ? c.write : r === 2 ? c.count : (c.ctrl | (c.busy ? 1 << 24 : 0)) >>> 0;
		}
		if (o === 0x400 || o === 0x40c || o === 0x41c) return this.intr;
		if (o === 0x404 || o === 0x414) return this.inte[o >> 4 & 1];
		if (o >= 0x420 && o < 0x430) return this.timer[o - 0x420 >> 2];
		return o === 0x448 ? 12 : 0;
	}
	writeUint32(o, v) {
		this.w.sync(); this.w.stir();
		if (o < 0x300) {
			const c = this.ch[o >> 6], r = [[0, 1, 2, 3], [3, 0, 1, 2], [3, 2, 0, 1], [3, 1, 2, 0]][o >> 4 & 3][o >> 2 & 3];
			if (r === 0) c.read = v >>> 0; else if (r === 1) c.write = v >>> 0; else if (r === 2) c.reload = v >>> 0; else c.ctrl = v & 0xffffff;
			if ((o >> 2 & 3) === 3) this.start(c);
		} else if (o === 0x400) this.intr &= ~this.rawWriteValue;
		else if (o === 0x404 || o === 0x414) { if (v) throw new Error('DMA interrupts are not modelled'); } else if (o >= 0x420 && o < 0x430) this.timer[o - 0x420 >> 2] = v;
		else if (o === 0x430) { for (const c of this.ch) if (v >> c.i & 1) this.start(c); } else if (o === 0x444) for (const c of this.ch) if (v >> c.i & 1) this.stop(c);
	}
	start(c) {
		if (!(c.ctrl & 1) || c.busy) return;
		if (!c.reload) return;
		c.busy = true; c.count = c.reload; c.due = 0; c.wait = 3; c.size = c.ctrl >> 2 & 3; c.treq = c.ctrl >> 15 & 63;
		if (c.size !== 2) throw new Error('DMA: only words are modelled');
		if (c.treq < 0x3b) throw new Error(`DMA request ${c.treq} is not modelled`);
		this.set();
	}
	stop(c) { c.busy = false; this.set(); }
	set() { this.list = this.ch.filter((c) => c.busy); this.other = this.list.some((c) => c.read !== 0x5011007c || c.ctrl & 0x20 || c.count < 0x1000000); }
	tick(T) {
		let pace = 0;
		for (let i = 0; i < 4; i++) { const t = this.timer[i]; if (!t) continue; this.acc[i] += t >>> 16; if (this.acc[i] >= (t & 0xffff)) { this.acc[i] -= t & 0xffff; pace |= 1 << i; } }
		const l = this.late;
		while (l.length && l[0].at <= T) { const x = l.shift(); this.deliver(x.to, x.v); if (x.end) this.finish(x.end); }
		if (this.list) for (const c of this.list) {
			if (!c.count) continue;
			if (c.wait) { c.wait--; if (c.treq !== 0x3f && pace >> c.treq - 0x3b & 1) c.due = 1; continue; }
			if (c.treq === 0x3f) { c.wait = 1; } else { if (pace >> c.treq - 0x3b & 1) c.due = 1; if (!c.due) continue; c.due = 0; }
			const v = c.read === 0x5011007c ? this.w.phyRead() : this.w.chip.sramView.getUint32(c.read - 0x20000000, true);
			if (c.ctrl & 0x10) c.read += 4;
			c.count--;
			l.push({ at: T + DMA_LAG, to: c.write, v, end: c.count ? null : c });
			if (c.ctrl & 0x20) c.write += 4;
		}
	}
	deliver(to, v) {
		if (to >= 0x20000000 && to < 0x20042000) this.w.chip.sramView.setUint32(to - 0x20000000, v, true);
		else if (to >= 0x50200010 && to < 0x50200020) this.w.pio.push((to & 15) >> 2, v);
		else if (to === 0x5011007c) this.w.phyWrite(v);
		else throw new Error(`DMA writes to ${to.toString(16)}`);
	}
	finish(c) { c.busy = false; this.intr |= 1 << c.i; const next = c.ctrl >> 11 & 15; this.set(); if (next !== c.i) this.start(this.ch[next]); }
}

export class World {
	constructor(chip) {
		this.chip = chip; this.T = 0; this.T0 = 0; this.t0 = chip.now; this.pio = new Pio(chip, this); this.dma = new Dma(chip, this);
		this.phy = 0; this.over = 0; this.line = J; this.seen = 0; this.history = new Uint8Array(8).fill(J); this.due = 0;
		this.host = null; this.native = null; this.idleLine = J; // segments: {t0, s: Uint8Array}, 16 cycles a state
		this.changes = []; this.stirred = 0; this.lastChange = 0; this.raised = false; this.problems = []; this.known = 0; this.checkAt = 0; this.cycles = 0; this.selfTalk = 0;
		chip.peripherals[0x50200] = this.pio; chip.peripherals[0x50000] = this.dma; chip.pio[0] = this.pio;
	}
	problem(text) { if (this.problems.length < 200) this.problems.push({ at: this.chip.now, text }); this.chip.event('PROBLEM', text); }
	get ns() { return this.chip.nsPerCycle / this.chip.slow; }
	stir() { this.stirred = this.T; this.due = 0; }
	// ns, until when nothing happens unless somebody does something
	rest() { let t = Infinity; for (const g of [this.host, this.native]) if (g) t = Math.min(t, this.time(g.t0 - 2)); this.due = this.quiet ? t : 0; }
	sync() { this.advance(this.cycle(this.chip.cur.time)); }
	// The clock changes while the program starts: cycles count from the last change
	cycle(t) { return this.T0 + Math.floor((t - this.t0) / this.ns + 0.01); }
	time(T) { return this.t0 + (T - this.T0) * this.ns; }
	rebase() { this.T0 = this.T; this.t0 = this.chip.now; }
	phyRead() { const l = this.history[this.T - PHY_LAG & 7]; return (this.phy & 0xffff) | (l & 3) << 17 | (l === J ? 1 << 16 : 0); }
	phyWrite(v) { this.phy = v; this.stir(); }
	overWrite(v) {
		if (v && (this.host || this.native)) { const g = this.host ?? this.native; if (this.T < g.end) this.problem('the override is switched on while somebody else sends'); }
		this.over = v; this.stir();
	}
	drive(who, atNs, s) { const t0 = this.cycle(atNs); this[who] = { t0, s, end: t0 + s.length * 16 }; this.due = 0; }
	setIdle(l) { this.idleLine = l; this.due = 0; }
	compute() {
		const T = this.T; let l = this.idleLine, n = 0;
		const of = (g) => (g && T >= g.t0 && T < g.end ? g.s[(T - g.t0) >> 4] : -1);
		const h = of(this.host), d = of(this.native);
		const o = this.over, us = (o & 0x60) === 0x60 && (this.phy & 0x300) === 0x300;
		if (h >= 0) l = h, n++;
		if (d >= 0) { l = d; n++; if (o & 0x60) this.problem('the iPod talks while the override is on: nobody hears it'); }
		if (us) {
			if ((o & 0x180) !== 0x180) this.problem('lines enabled without their values');
			const v = (this.phy >> 10 & 1) | (this.phy >> 11 & 1) << 1;
			if (n && v !== l) this.problem('two talk at the same time');
			l = v; this.selfTalk = T;
		}
		if (this.host && T >= this.host.end) this.host = null;
		if (this.native && T >= this.native.end) this.native = null;
		return l;
	}
	pads() { // GP0 and GP1 back into the PIO, with the overrides of the IO bank
		let v = 0;
		for (let i = 0; i < 2; i++) {
			const g = this.chip.gpio[i], c = g.ctrl;
			let p = (c & 31) === 6 && this.pio.pinDirections >> i & 1 ? this.pio.pinValues >> i & 1 : g.pulldownEnabled ? 0 : 1;
			if (!g.inputEnable) p = 0;
			const inv = c >> 16 & 3;
			v |= (inv === 0 ? p : inv === 1 ? p ^ 1 : inv - 2) << i;
		}
		return v;
	}
	get busy() { return this.host || this.native || this.over || this.dma.other || this.dma.late.length > 2; }
	// Up to cycle T, or to the moment an interrupt is raised if stop is set
	advance(to, stop = false) {
		if (to <= this.T) return;
		if (to - this.T > 1e7 && !this.dma.list?.length) { this.T = to; return; }
		if (!this.pio.sm[0].on && !this.dma.list?.length) { this.T = to; this.line = this.compute(); this.history.fill(this.line); return; }
		this.raised = false;
		while (this.T < to) {
			if (this.quiet) {
				let skip = to;
				if (this.stirred >= this.T || this.idleLine !== this.known) this.quiet = false;
				else { for (const g of [this.host, this.native]) if (g) { skip = Math.min(skip, g.t0 - 1); } if (skip > this.T) { this.T = skip; continue; } this.quiet = false; }
			}
			this.T++; this.cycles++;
			const l = this.compute();
			if (l !== this.line) { this.line = l; this.lastChange = this.T; this.changes.push(this.T, l); }
			this.history[this.T & 7] = l;
			this.dma.tick(this.T);
			const m = this.pio.pinValues ^ this.padKnown; if (m || (this.T & 1023) === 0) { this.padValue = this.pads(); this.padKnown = this.pio.pinValues; }
			this.pio.tick(this.padValue);
			if (this.T - this.lastChange > 200 && this.T - this.stirred > 200 && !this.busy && (this.T & 63) === 0) {
				const h = this.pio.state();
				if (h === this.hash) { this.quiet = true; this.known = this.idleLine; this.stirred = this.T - 1; }
				this.hash = h;
			} else if ((this.T & 63) === 0) this.hash = undefined;
			if (stop && this.raised) return;
		}
	}
	// What went over the lines after cycle t0: {bytes, start, end} or null. end is the J after the end of packet
	heard(t0) {
		const c = this.changes; let i = 0;
		while (i < c.length && (c[i] < t0 || c[i + 1] !== K)) i += 2;
		if (i >= c.length) return null;
		const start = c[i];
		let z = i; while (z < c.length && c[z + 1] !== SE0) z += 2;
		if (z >= c.length || z + 2 >= c.length) return { start, end: 0 };
		const bytes = []; let last = J, ones = 0, n = 0, v = 0, at = i;
		for (let t = start + 8; ; t += 16) {
			while (at + 2 < c.length && c[at + 2] <= t) at += 2;
			const s = c[at + 1];
			if (s === SE0) break;
			const one = s === last; last = s;
			if (ones === 6) { if (one) return { start, end: c[z + 2], bytes: [], bad: 'stuffing' }; ones = 0; continue; }
			ones = one ? ones + 1 : 0;
			v = v >> 1 | (one ? 128 : 0);
			if (++n === 8) { bytes.push(v); n = 0; v = 0; }
		}
		return { start, end: c[z + 2], bytes, bad: n ? `${n} bits left over` : '', eop: c[z + 2] - c[z] };
	}
}

export function crc5(v) { let c = 0x1f; for (let i = 0; i < 11; i++) c = (c ^ v >> i) & 1 ? c >> 1 ^ 0x14 : c >> 1; return c ^ 0x1f; }
export function crc16(p) { let c = 0xffff; for (let x of p) { c ^= x; for (let i = 0; i < 8; i++) c = c & 1 ? c >> 1 ^ 0xa001 : c >> 1; } return ~c & 0xffff; }
export function encode(p) { // SYNC to the J after the end
	const out = []; let s = J, ones = 0;
	for (const x of p) for (let i = 0; i < 8; i++) { if (x >> i & 1) ones++; else s ^= 3, ones = 0; out.push(s); if (ones === 6) s ^= 3, out.push(s), ones = 0; }
	out.push(SE0, SE0, J);
	return Uint8Array.from(out);
}
