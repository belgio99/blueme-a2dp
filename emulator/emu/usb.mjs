// USB device controller of the RP2040, one transaction at a time, written from the
// datasheet (section 4.1.2.7 and 4.1.2.8, tables 415-417, registers in 4.1.4) and not
// from rp2040js, which knows neither NAK, data toggles nor real double buffering.
//
// From the datasheet:
//  - IN needs AVAILABLE and FULL, otherwise NAK, or silence when isochronous
//  - at the end the half of the buffer control register gets length, pid and last, all else 0
//  - double buffered: the selector flips after each buffer, bit 12 puts it back to 0
//  - BUFF_STATUS stays set (is set again) while the second buffer is done, too
//  - EP0 stalls only when armed, SETUP disarms
// Assumptions of mine, not in the datasheet:
//  - the buffer control register is read once, when the token has arrived
//  - a transaction under way when the firmware clears the registers still completes and
//    still raises BUFF_STATUS
//  - suspend after 3 ms without SOF is signalled once
import { BasePeripheral } from '../node_modules/rp2040js/dist/esm/peripherals/peripheral.js';

const AVAIL = 1 << 10, FULL = 1 << 15, LAST = 1 << 14, PID = 1 << 13, SEL = 1 << 12, STALL = 1 << 11, LEN = 0x3ff;
const S = { SETUP: 1 << 17, RESET: 1 << 19, SUSPENDED: 1 << 4, RESUME: 1 << 11, SEQ: 1 << 31, TRANS: 1 << 18, TIMEOUT: 1 << 27, CONNECTED: 1 << 16 };
const I = { SETUP: 1 << 16, RESUME: 1 << 15, SUSPEND: 1 << 14, CONN: 1 << 13, RESET: 1 << 12, SEQ: 1 << 5, TIMEOUT: 1 << 6, BUFF: 1 << 4, TRANS: 1 << 3, SOF: 1 << 17, SN: 1 << 19 };
const h = (v, n = 4) => (v >>> 0).toString(16).padStart(n, '0');

export class UsbDevice extends BasePeripheral {
	constructor(chip) {
		super(chip, 'USB');
		this.chip = chip;
		this.problems = [];
		this.idleAlarm = chip.clock.createAlarm(() => this.idle());
		this.hardReset();
	}
	hardReset() {
		this.addr = 0; this.main = 0; this.sieCtrl = 0; this.status = 0; this.abort = 0; this.abortDone = 0;
		this.stallArm = 0; this.stallNak = 0; this.muxing = 0; this.pwr = 0; this.inte = 0; this.intf = 0; this.frame = 0; this.sofInt = false;
		this.sel = new Uint8Array(32);            // by BUFF_STATUS bit: 2 * ep + out
		this.done = Array.from({ length: 32 }, () => []); // finished buffers nobody has looked at
		this.flight = null;
		this.written = new Float64Array(256).fill(-1e9); // when a half of a buffer control was last changed
		this.ready = new Float64Array(64);
		this.isoReserve = 1e9; this.isoCount = 0; this.isoReserveAt = 0;
		this.suspended = false;
		this.irq();
	}
	problem(text) { this.problems.push({ at: this.chip.now, text }); this.chip.event('PROBLEM', text); }

	// ---- registers

	get buffStatus() { let v = 0; for (let i = 0; i < 32; i++) if (this.done[i].length) v |= 1 << i; return v >>> 0; }
	get intr() {
		const s = this.status;
		return (s & S.SETUP ? I.SETUP : 0) | (s & S.RESET ? I.RESET : 0) | (s & S.SUSPENDED ? I.SUSPEND : 0) | (s & S.RESUME ? I.RESUME : 0) |
			(s & S.SEQ ? I.SEQ : 0) | (s & S.TIMEOUT ? I.TIMEOUT : 0) | (s & S.TRANS ? I.TRANS : 0) | (this.buffStatus ? I.BUFF : 0) | (this.sofInt ? I.SOF : 0) |
			(this.stallNak ? I.SN : 0);
	}
	irq() { this.chip.setInterrupt(5, !!((this.intr & this.inte) | this.intf)); }

	readUint32(o) {
		switch (o) {
		case 0x00: return this.addr;
		case 0x40: return this.main;
		case 0x48: if (this.sofInt) { this.sofInt = false; this.irq(); } return this.frame;
		case 0x4c: return this.sieCtrl;
		case 0x50: return this.status | (this.pwr & 0xc ? 1 : 0);
		case 0x54: return 0;
		case 0x58: return this.buffStatus;
		case 0x5c: { let v = 0; for (let i = 0; i < 32; i++) if (this.done[i].length && this.done[i][0]) v |= 1 << i; return v; }
		case 0x60: return this.abort;
		case 0x64: return this.abortDone;
		case 0x68: return this.stallArm;
		case 0x6c: return 0;
		case 0x70: return this.stallNak;
		case 0x74: return this.muxing;
		case 0x78: return this.pwr;
		case 0x7c: { const w = this.chip.world; w.sync(); return w.phyRead(); }
		case 0x80: return this.chip.world.over;
		case 0x84: return 0;
		case 0x8c: return this.intr;
		case 0x90: return this.inte;
		case 0x94: return this.intf;
		case 0x98: return (this.intr & this.inte) | this.intf;
		}
		if (o < 0x40) return 0;
		throw new Error(`USB register ${h(o)} read`);
	}
	// Write 1 to clear registers look at what was really written, not at the result of the alias.
	writeUint32(o, v) {
		const raw = this.rawWriteValue;
		switch (o) {
		case 0x00: if (v !== this.addr) this.chip.event('usb', `address ${v & 0x7f}`); this.addr = v; break;
		case 0x40: this.main = v; break;
		case 0x4c: {
			const was = this.attached;
			this.sieCtrl = v;
			if (this.attached !== was) {
				this.chip.event('usb', this.attached ? 'pull-up on' : 'pull-up off'); this.armIdle();
				// SE0=1: without a pull-up both lines are low, which the controller may take for a reset. Not documented
				if (process.env.SE0 && !this.attached) this.chip.clock.createAlarm(() => { if (!this.attached) this.busReset(); }).schedule(3000);
			}
			break;
		}
		case 0x50: this.status &= ~raw; break;
		case 0x58:
			for (let i = 0; i < 32; i++) if (raw & (1 << i) && this.done[i].length) {
				this.done[i].shift();
				if (this.done[i].length) this.chip.event('usb', `BUFF_STATUS bit ${i} set again: second buffer`);
			}
			break;
		case 0x60:
			this.abort = v;
			for (let i = 0; i < 32; i++) if (v & (1 << i) && !(this.flight && this.flight.bit === i)) this.abortDone |= 1 << i;
			break;
		case 0x64: this.abortDone &= ~raw; break;
		case 0x68: this.stallArm = v; break;
		case 0x70: this.stallNak &= ~raw; break;
		case 0x74: this.muxing = v; break;
		case 0x78: this.pwr = v; break;
		case 0x7c: this.chip.world.sync(); this.chip.world.phyWrite(v); break;
		case 0x80: this.chip.world.sync(); this.chip.world.overWrite(v); break;
		case 0x90: this.inte = v; break;
		case 0x94: this.intf = v; break;
		default: throw new Error(`USB register ${h(o)} written`);
		}
		this.irq();
	}
	get attached() { return !!(this.main & 1) && !(this.main & 2) && !!(this.muxing & 1) && !!(this.sieCtrl & (1 << 16)); }

	// ---- memory

	dpram(at, v, size) {
		const d = this.chip.usbDPRAMView, now = this.chip.now;
		if (at >= 0x80 && at < 0x100) {
			if (size === 1) this.problem(`byte write to buffer control ${h(at)}`);
			for (let x = at; x < at + size; x += 2) this.control(x, (size === 4 ? v >>> 8 * (x - at) : v) & 0xffff, now);
			return;
		}
		if (size === 4) d.setUint32(at, v, true); else if (size === 2) d.setUint16(at, v, true); else d.setUint8(at, v);
		const f = this.flight;
		if (f && f.isIn && at + size > f.from && at < f.from + f.data.length && f.data.length) this.problem(`buffer ${h(at)} of endpoint ${f.ep} written while it is being sent`);
		// a buffer the controller owns must not be touched either
		if (at >= 0x100) this.touched(at, size);
	}
	touched(at, size) {
		for (let bit = 0; bit < 32; bit++) for (let b = 0; b < 2; b++) {
			const c = this.ctrl(bit, b);
			if (!(c & AVAIL) || !(bit & 1 || c & FULL)) continue;
			if (b && !this.double(bit)) continue;
			if (bit > 1 && !(this.epCtrl(bit) >>> 31)) continue;
			const from = this.buffer(bit, b), len = bit & 1 ? 64 : c & LEN;
			if (at + size > from && at < from + len) this.problem(`buffer ${h(from)} of ${name(bit)} written while the controller owns it`);
		}
	}
	control(at, v, now) {
		const d = this.chip.usbDPRAMView, old = d.getUint16(at, true), high = at & 2;
		d.setUint16(at, v, true);
		if (v & AVAIL && !(old & AVAIL)) this.ready[(at - 0x80) >> 1] = now;
		const mask = AVAIL | (high ? 0 : STALL);
		if ((v & ~mask) !== (old & ~mask)) this.written[(at - 0x80) >> 1] = now;
		// AVAILABLE one cycle of clk_usb (21 ns) after the rest
		// (TinyUSB sets both at once for its second buffer; that one waits for the first, so it is safe)
		const waits = high && d.getUint16(at - 2, true) & SEL;
		if (v & AVAIL && !(old & AVAIL) && !waits && now - this.written[(at - 0x80) >> 1] < 21 && this.chip.slow === 1)
			this.problem(`buffer control ${h(at)}: AVAILABLE ${Math.round(now - this.written[(at - 0x80) >> 1])} ns after the rest (${h(v)})`);
	}
	epCtrl(bit) { return bit < 2 ? 0 : this.chip.usbDPRAMView.getUint32(8 + (bit - 2) * 4, true); }
	ctrl(bit, b) { return this.chip.usbDPRAMView.getUint16(0x80 + bit * 4 + 2 * b, true); }
	double(bit) { return bit < 2 ? !!(this.sieCtrl & (1 << 30)) : !!(this.epCtrl(bit) & (1 << 30)); }
	type(bit) { return bit < 2 ? 0 : this.epCtrl(bit) >> 26 & 3; }
	enabled(bit) { return bit < 2 || !!(this.epCtrl(bit) >>> 31); }
	buffer(bit, b) {
		if (bit < 2) return 0x100 + 0x40 * b;
		const base = this.epCtrl(bit) & 0xffc0;
		if (!b) return base;
		return base + (this.type(bit) === 1 ? 128 << (this.ctrl(bit, 1) >> 11 & 3) : 64);
	}

	// ---- the bus, called by the host

	armIdle() { this.suspended = false; this.idleAlarm.schedule(3e6); }
	idle() { // 3 ms without SOF. Without a pull-up, too: the datasheet says so for a disconnected device
		if (this.suspended || !(this.main & 1)) return;
		this.suspended = true;
		this.status |= S.SUSPENDED;
		this.chip.event('usb', 'suspended');
		this.irq();
	}
	busReset() { // seen after 2.5 us of SE0
		this.idleAlarm.cancel(); this.suspended = false;
		this.flight = null;
		this.status |= S.RESET;
		this.sel.fill(0);
		this.irq();
	}
	sof(frame) {
		if (!this.attached) return;
		if (this.suspended) { this.status |= S.RESUME; this.chip.event('usb', 'resume'); }
		this.armIdle();
		this.frame = frame; this.sofInt = true;
		this.irq();
	}
	mine(addr) { return this.attached && !(this.status & S.RESET) && (this.addr & 0x7f) === addr; }

	setup(addr, bytes) {
		if (!this.mine(addr)) return 'timeout';
		if (this.status & S.SETUP) this.problem('SETUP before the last one was looked at');
		this.chip.usbDPRAM.set(bytes, 0);
		this.status |= S.SETUP;
		this.stallArm = 0;
		this.irq();
		return 'ack';
	}

	select(bit) {
		if (!this.double(bit)) return 0;
		if (this.ctrl(bit, 0) & SEL) this.sel[bit] = 0;
		return this.sel[bit];
	}

	// IN token. The answer: {kind: data | nak | stall | timeout}. After data, inDone().
	inToken(addr, ep) {
		const bit = ep * 2;
		if (!this.mine(addr) || !this.enabled(bit)) return { kind: 'timeout' };
		const c0 = this.ctrl(bit, 0);
		if (c0 & STALL && (ep || this.stallArm & 1)) return { kind: 'stall' };
		const iso = this.type(bit) === 1, b = this.select(bit), c = this.ctrl(bit, b);
		if (this.abort & (1 << bit) || !(c & AVAIL) || !(c & FULL)) return { kind: iso ? 'timeout' : 'nak', b };
		const from = this.buffer(bit, b), len = c & LEN;
		const data = this.chip.usbDPRAM.slice(from, from + len);
		if (from + len > 4096) this.problem(`endpoint ${ep}: buffer beyond the memory`);
		if (iso) { // how long before its use was the packet ready?
			const wait = this.chip.now - this.ready[bit * 2 + b];
			if (this.isoCount++ > 2 && wait < this.isoReserve) { this.isoReserve = wait; this.isoReserveAt = this.chip.now; }
		}
		this.flight = { bit, ep, b, isIn: true, from, data, c };
		return { kind: 'data', pid: iso ? 0 : c & PID ? 1 : 0, data, b, iso };
	}
	inDone(ok = true) {
		const f = this.flight;
		this.flight = null;
		if (!f) return; // reset in between
		if (!ok) { this.status |= S.TIMEOUT; this.irq(); return; }
		this.finish(f.bit, f.b, f.c & (LEN | PID | LAST));
	}
	// OUT token with data
	outToken(addr, ep, pid, data) {
		const bit = ep * 2 + 1;
		if (!this.mine(addr) || !this.enabled(bit)) return 'timeout';
		const c0 = this.ctrl(bit, 0);
		if (c0 & STALL && (ep || this.stallArm & 2)) return 'stall';
		const b = this.select(bit), c = this.ctrl(bit, b);
		if (this.abort & (1 << bit) || !(c & AVAIL) || c & FULL) return 'nak';
		if ((c & PID ? 1 : 0) !== pid) { // for the host this is an answer, the data are lost
			this.problem(`endpoint ${ep} OUT: DATA${pid} came, DATA${c & PID ? 1 : 0} expected`);
			this.status |= S.SEQ; this.irq();
			return 'timeout';
		}
		if (data.length > (c & LEN)) this.problem(`endpoint ${ep} OUT: ${data.length} bytes, room for ${c & LEN}`);
		this.chip.usbDPRAM.set(data.subarray(0, c & LEN), this.buffer(bit, b));
		this.finish(bit, b, FULL | (c & (PID | LAST)) | Math.min(data.length, c & LEN));
		return 'ack';
	}
	finish(bit, b, v) {
		if (this.abort & (1 << bit)) this.abortDone |= 1 << bit;
		const at = 0x80 + bit * 4 + 2 * b;
		if (v & LAST) this.status |= S.TRANS;
		// The firmware may have cleared or rewritten it meanwhile, the controller does not know
		this.chip.usbDPRAMView.setUint16(at, v, true);
		if (this.double(bit)) this.sel[bit] = b ^ 1;
		const each = bit < 2 ? this.sieCtrl & (1 << 29) : this.epCtrl(bit) & (1 << 29);
		const both = bit < 2 ? this.sieCtrl & (1 << 28) : this.epCtrl(bit) & (1 << 28);
		if (each || (both && b === 1) || (bit > 1 && !this.enabled(bit) && this.chip.options.lateBuffStatus !== false)) this.done[bit].push(b);
		if (this.done[bit].length > 2) this.done[bit].shift();
		this.irq();
	}
}
const name = (bit) => `endpoint ${bit >> 1} ${bit & 1 ? 'OUT' : 'IN'}`;
