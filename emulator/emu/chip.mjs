// An RP2040 with both cores, on top of rp2040js. What rp2040js lacks and this adds:
//  - second core, SIO FIFO, spinlocks shared, divider and NVIC per core
//  - NVIC with latched pending bits, SEV/WFE between the cores
//  - SSI + W25Q16 flash chip driven by the real boot ROM, with busy times; code or data
//    fetched from flash while it is busy or not in XIP mode is an error
//  - XIP cache (cost of a miss only)
//  - BOOTSEL button through IO_QSPI
//  - USB device controller: see usb.mjs
// Everything that would be a HardFault on the chip throws a Fault here.
import fs from 'node:fs';
import { RP2040 } from '../node_modules/rp2040js/dist/esm/rp2040.js';
import { CortexM0Core } from '../node_modules/rp2040js/dist/esm/cortex-m0-core.js';
import { RPPPB } from '../node_modules/rp2040js/dist/esm/peripherals/ppb.js';
import { RPSIO } from '../node_modules/rp2040js/dist/esm/sio.js';
import { RPReset } from '../node_modules/rp2040js/dist/esm/peripherals/reset.js';
import { BasePeripheral } from '../node_modules/rp2040js/dist/esm/peripherals/peripheral.js';
import { SimulationClock } from '../node_modules/rp2040js/dist/esm/clock/simulation-clock.js';
import { UsbDevice } from './usb.mjs';
import { World } from './world.mjs';

export class Fault extends Error {}
const hex = (v, n = 8) => (v >>> 0).toString(16).padStart(n, '0');
const FLASH_SIZE = 2 * 1024 * 1024;

// ---------------------------------------------------------------- CPU

class Core extends CortexM0Core {
	constructor(chip, id) {
		super(chip);
		this.chip = chip; this.id = id;
		this.time = 0;      // ns, local
		this.line = 0;      // level of the interrupt inputs
		this.minSP = 0xffffffff;
		this.irqOffSince = -1; this.irqOffMax = 0; this.irqOffAt = 0;
	}
	wake() {
		if (!this.waiting) return;
		this.waiting = false;
		if (this.time < this.chip.clock.nanosCounter) this.time = this.chip.clock.nanosCounter;
	}
	setLine(irq, value) {
		const bit = 1 << irq;
		if (value) {
			if (this.line & bit) return;
			this.line |= bit;
			if (this.pendingInterrupts & bit) return;
			this.pendingInterrupts |= bit;
			this.interruptsUpdated = true;
			if (this.enabledInterrupts & bit) this.wake();
		} else this.line &= ~bit;
	}
	setInterrupt(irq, value) { this.setLine(irq, value); }
	checkForInterrupts() {
		const cur = this.PM ? Math.min(0, this.exceptionPriority(this.IPSR)) : this.exceptionPriority(this.IPSR);
		const set = this.pendingInterrupts & this.enabledInterrupts;
		if (set || this.pendingSVCall || this.pendingPendSV || this.pendingSystick)
			for (let p = 0; p < cur; p++) {
				if (this.pendingSVCall && p === this.svCallPriority) { this.pendingSVCall = false; this.exceptionEntry(11); return true; }
				if (this.pendingPendSV && p === this.pendSVPriority) { this.pendingPendSV = false; this.exceptionEntry(14); return true; }
				if (this.pendingSystick && p === this.systickPriority) { this.pendingSystick = false; this.exceptionEntry(15); return true; }
				const l = set & this.interruptPriorities[p];
				if (l) {
					const n = 31 - Math.clz32(l & -l);
					this.pendingInterrupts &= ~(1 << n);
					if (this.chip.onIrq) this.chip.onIrq(this, n);
					this.exceptionEntry(16 + n);
					this.time += 15 * this.chip.nsPerCycle;
					return true;
				}
			}
		this.interruptsUpdated = false;
		return false;
	}
	exceptionReturn(r) {
		const n = this.IPSR - 16;
		super.exceptionReturn(r);
		if (n >= 0 && this.line & (1 << n)) this.pendingInterrupts |= 1 << n; // still asserted
		this.time += 13 * this.chip.nsPerCycle;
	}
	readUint16(a) {
		a >>>= 0;
		if (a & 1) throw new Fault(`core ${this.id}: halfword read at odd address ${hex(a)}`);
		if (a >= 0x20000000 && a < 0x20042000) return this.chip.sramView.getUint16(a - 0x20000000, true);
		if (a >= 0x10000000 && a < 0x14000000) { const o = this.chip.xip(this, a); return this.chip.flashView.getUint16(o, true); }
		return this.chip.readUint16(a);
	}
	readUint32(a) {
		a >>>= 0;
		if (a & 3) throw new Fault(`core ${this.id}: word read at unaligned address ${hex(a)}`);
		if (a >= 0x20000000 && a < 0x20042000) return this.chip.sramView.getUint32(a - 0x20000000, true);
		if (a >= 0x10000000 && a < 0x14000000) { const o = this.chip.xip(this, a); return this.chip.flashView.getUint32(o, true); }
		this.chip.cur = this;
		return this.chip.readUint32(a);
	}
	readUint8(a) {
		a >>>= 0;
		if (a >= 0x20000000 && a < 0x20042000) return this.chip.sram[a - 0x20000000];
		if (a >= 0x10000000 && a < 0x14000000) return this.chip.flash[this.chip.xip(this, a)];
		this.chip.cur = this;
		return this.chip.readUint8(a);
	}
	writeUint32(a, v) {
		a >>>= 0;
		if (a & 3) throw new Fault(`core ${this.id}: word write at unaligned address ${hex(a)}`);
		if (a >= 0x20000000 && a < 0x20042000) { this.chip.sramView.setUint32(a - 0x20000000, v, true); if (this.chip.watch) this.chip.watched(this, a, v); return; }
		this.chip.cur = this;
		this.chip.writeUint32(a, v);
	}
	writeUint16(a, v) {
		a >>>= 0;
		if (a & 1) throw new Fault(`core ${this.id}: halfword write at odd address ${hex(a)}`);
		if (a >= 0x20000000 && a < 0x20042000) { this.chip.sramView.setUint16(a - 0x20000000, v, true); return; }
		this.chip.cur = this;
		this.chip.writeUint16(a, v);
	}
	writeUint8(a, v) {
		a >>>= 0;
		if (a >= 0x20000000 && a < 0x20042000) { this.chip.sram[a - 0x20000000] = v; return; }
		this.chip.cur = this;
		this.chip.writeUint8(a, v);
	}
}

// Registers of one core: NVIC and SysTick. ICPR has to respect the latch.
class Ppb extends RPPPB {
	writeUint32(offset, value) {
		const core = this.rp2040.core;
		if (offset === 0x280) { core.pendingInterrupts = (core.pendingInterrupts & ~value) | (core.line & value); return; }
		if (offset === 0xd0c) throw new Fault(`core ${core.id}: AIRCR write ${hex(value)} (reset request)`);
		if (offset === 0xd10 || offset === 0xd14) return; // SCR: no deep sleep
		super.writeUint32(offset, value);
	}
	readUint32(offset) {
		if (offset === 0xd10 || offset === 0xd14) return 0;
		return super.readUint32(offset);
	}
}

// ---------------------------------------------------------------- SIO

class Sio {
	constructor(chip) {
		this.chip = chip;
		this.shared = new RPSIO(chip);  // GPIO
		this.own = [new RPSIO(chip), new RPSIO(chip)]; // divider, interpolators
		this.locks = 0;
		this.fifo = [[], []]; // to core n
		this.err = [0, 0];
	}
	get gpioOutputEnable() { return this.shared.gpioOutputEnable; }
	get gpioValue() { return this.shared.gpioValue; }
	irq(n) {
		const st = this.fifo[n].length > 0 || this.err[n];
		this.chip.cores[n].setLine(15 + n, !!st);
	}
	readUint32(o) {
		const id = this.chip.cur.id;
		if (o === 0) return id;
		if (o === 0x08) return this.chip.qspiInputs();
		if (o >= 0x100 && o <= 0x17c) {
			const bit = 1 << ((o - 0x100) >> 2);
			if (this.locks & bit) return 0;
			this.locks |= bit;
			return bit >>> 0;
		}
		if (o === 0x5c) return this.locks >>> 0;
		if (o === 0x50) return (this.fifo[id].length ? 1 : 0) | (this.fifo[1 - id].length < 8 ? 2 : 0) | this.err[id];
		if (o === 0x58) {
			if (!this.fifo[id].length) { this.err[id] |= 8; this.irq(id); return 0; }
			const v = this.fifo[id].shift();
			this.irq(id);
			return v;
		}
		if ((o >= 0x60 && o <= 0x7c) || (o >= 0x80 && o < 0x100)) return this.own[id].readUint32(o);
		return this.shared.readUint32(o);
	}
	writeUint32(o, v) {
		const id = this.chip.cur.id;
		if (o >= 0x100 && o <= 0x17c) { this.locks &= ~(1 << ((o - 0x100) >> 2)); return; }
		if (o === 0x50) { this.err[id] &= ~(v & 0xc); this.irq(id); return; }
		if (o === 0x54) {
			if (this.fifo[1 - id].length >= 8) { this.err[id] |= 4; this.irq(id); return; }
			this.fifo[1 - id].push(v >>> 0);
			this.irq(1 - id);
			return;
		}
		if ((o >= 0x60 && o <= 0x7c) || (o >= 0x80 && o < 0x100)) return this.own[id].writeUint32(o, v);
		this.shared.writeUint32(o, v);
		if (this.chip.onGpio) this.chip.onGpio(this.shared.gpioValue & this.shared.gpioOutputEnable);
	}
}

// ---------------------------------------------------------------- flash chip and SSI

// W25Q16JV. Times from its datasheet, typical: page 0.4 ms (max 3), sector 45 ms (400),
// 32K 120 ms, 64K 150 ms (2000).
class FlashChip {
	constructor(chip) {
		this.chip = chip;
		this.uid = [0xe6, 0x61, 0x38, 0x52, 0x83, 0x4a, 0x5b, 0x2c];
		this.pageNs = 0.4e6; this.sectorNs = 45e6; this.blockNs = 150e6;
		this.busyUntil = 0; this.wel = false;
		this.buf = null;
		this.programs = 0; this.erases = 0; this.badBits = 0;
	}
	get busy() { return this.chip.now < this.busyUntil; }
	select() { if (!this.buf) this.buf = []; }
	exchange(b) {
		if (!this.buf) this.buf = [];
		const n = this.buf.push(b) - 1, c = this.buf[0], f = this.chip.flash;
		if (n === 0) return 0xff;
		if (c === 0x05) return (this.busy ? 1 : 0) | (this.wel ? 2 : 0);
		if (c === 0x35) return 2; // quad enable
		if (c === 0x15) return 0;
		if (this.busy) return 0xff;
		if (c === 0x9f) return [0xef, 0x40, 0x15][(n - 1) % 3];
		if (c === 0x4b) return n < 5 ? 0xff : this.uid[(n - 5) % 8];
		if (c === 0x03 && n >= 4) return f[((this.buf[1] << 16 | this.buf[2] << 8 | this.buf[3]) + n - 4) % FLASH_SIZE];
		return 0xff;
	}
	deselect() {
		const b = this.buf;
		this.buf = null;
		if (!b || !b.length) return;
		if (this.busy && b[0] !== 0x05 && b[0] !== 0x35 && b[0] !== 0xff && b[0] !== 0) throw new Fault(`flash command ${hex(b[0], 2)} while busy`);
		const f = this.chip.flash, a = b.length >= 4 ? (b[1] << 16 | b[2] << 8 | b[3]) % FLASH_SIZE : 0;
		const erase = (size, ns) => {
			if (!this.wel) return;
			const s = a - a % size;
			f.fill(0xff, s, s + size);
			this.busyUntil = this.chip.now + ns; this.wel = false; this.erases++;
			this.chip.event('flash', `erase ${hex(s, 6)} +${size}`);
		};
		switch (b[0]) {
		case 0x06: this.wel = true; break;
		case 0x04: this.wel = false; break;
		case 0x02: {
			if (!this.wel) return;
			const page = a - a % 256;
			for (let i = 4; i < b.length; i++) {
				const at = page + (a + i - 4) % 256;
				if (b[i] !== 0xff && b[i] & ~f[at]) this.badBits++; // a 0 can not become a 1, 0xff means leave it
				f[at] &= b[i];
			}
			this.busyUntil = this.chip.now + this.pageNs; this.wel = false; this.programs++;
			this.chip.event('flash', `program ${hex(a, 6)}`);
			break;
		}
		case 0x20: erase(4096, this.sectorNs); break;
		case 0x52: erase(32768, 120e6); break;
		case 0xd8: erase(65536, this.blockNs); break;
		}
	}
}

class Ssi extends BasePeripheral {
	constructor(chip) { super(chip, 'SSI'); this.chip = chip; this.r = new Uint32Array(64); this.rx = []; this.r[1] = 0; this.open = false; }
	get xipMode() { return !!(this.r[2] & 1) && (this.r[0] >> 8 & 3) === 3 && !this.busyDirect; }
	csHigh() { if (this.open) { this.open = false; this.chip.chipFlash.deselect(); } }
	readUint32(o) {
		switch (o) {
		case 0x20: return 0;
		case 0x24: return this.rx.length;
		case 0x28:
			if (this.chip.csForce === 0) this.csHigh();
			return 2 | 4 | (this.rx.length ? 8 : 0);
		case 0x58: return 0x51535049;
		case 0x5c: return 0x3430312a;
		}
		if (o >= 0x60 && o < 0xf0) return this.rx.length ? this.rx.shift() : 0;
		return this.r[o >> 2];
	}
	writeUint32(o, v) {
		if (o >= 0x60 && o < 0xf0) {
			if (!(this.r[2] & 1)) throw new Fault('SSI data written while disabled');
			if (this.r[0] >> 21 & 3) return; // quad: the command that starts continuous reading
			if (this.chip.csForce === 3) { this.rx.push(0xff); return; } // CS held high: the exit from continuous mode
			this.open = true;
			this.chip.cur.time += 8 * Math.max(2, this.r[5]) * this.chip.nsPerCycle;
			const x = this.chip.chipFlash.exchange(v & 0xff);
			if ((this.r[0] >> 8 & 3) === 0) this.rx.push(x);
			return;
		}
		if (o === 0x08) { this.csHigh(); this.rx = []; }
		this.r[o >> 2] = v;
	}
}

class Registers extends BasePeripheral { // remembers, nothing else
	constructor(chip, name, init = {}) { super(chip, name); this.r = new Uint32Array(1024); for (const k in init) this.r[k >> 2] = init[k]; }
	readUint32(o) { return this.r[o >> 2]; }
	writeUint32(o, v) { this.r[o >> 2] = v; }
}
class IoQspi extends Registers {
	writeUint32(o, v) { super.writeUint32(o, v); if (o === 0x0c) this.rp2040.csChanged(v); }
}
class XipCtrl extends BasePeripheral {
	readUint32(o) { return o === 0 ? 3 : o === 8 ? 3 : 0; }
	writeUint32(o) { if (o === 4) this.rp2040.xipTags.fill(-1); }
}
class SysInfo extends BasePeripheral {
	readUint32(o) { return o === 0 ? 0x20002927 : o === 4 ? 2 : 0; } // B2
}
class Resets extends RPReset {
	writeUint32(o, v) {
		if (o === 0) { if (v & ~this.reset & (1 << 24)) this.rp2040.usb.hardReset(); this.reset_done = ~v & 0x1ffffff; }
		super.writeUint32(o, v);
	}
}

// ---------------------------------------------------------------- the chip

export class Chip extends RP2040 {
	constructor(options = {}) {
		super(new SimulationClock());
		this.options = options;
		this.slow = 1;             // >1: the CPU does less per second, for boring phases
		this.nsPerCycle = 1e9 / this.clkSys;
		this.addClockListener((hz) => { this.world?.rebase(); this.nsPerCycle = this.slow * 1e9 / hz; });
		this.trace = null; this.events = [];
		this.logger = {
			debug() {},
			info: (name, m) => { if (m === 'SEV') this.sev(); },
			warn: (name, m) => { this.warned(name, m); },
			error: (name, m) => { throw new Fault(`${name}: ${m}`); },
		};
		this.onBreak = (code) => { throw new Fault(`core ${this.cur.id}: breakpoint or undefined instruction ${code}`); };
		this.warnings = new Map();

		this.cores = [new Core(this, 0), new Core(this, 1)];
		this.cur = this.cores[0];
		this.ppbs = this.cores.map((core) => new Ppb(Object.create(this, { core: { value: core } }), 'PPB'));
		this.sio = new Sio(this);
		this.usb = new UsbDevice(this);
		this.chipFlash = new FlashChip(this);
		this.ssi = new Ssi(this);
		this.csForce = 0; this.csOff = false; this.button = false;
		this.xipTags = new Int32Array(4096).fill(-1); this.xipLru = new Uint8Array(1024); this.misses = 0;
		Object.assign(this.peripherals, {
			0x18000: this.ssi,
			0x14000: new XipCtrl(this, 'XIP_CTRL'),
			0x40000: new SysInfo(this, 'SYSINFO'),
			0x4000c: new Resets(this, 'RESETS'),
			0x40018: new IoQspi(this, 'IO_QSPI'),
			0x40060: new Registers(this, 'ROSC', { 0x18: 0x80001000, 0x1c: 1 }),
			0x40064: new Registers(this, 'VREG', { 0: 0x10b1 }),
			0x50110: this.usb,
		});
		this.world = new World(this);
		this.watchdog = this.peripherals[0x40058];
		this.watchdog.onWatchdogTrigger = () => { this.rebooted = this.watchdog.reason; };
		this.fixTimer(this.peripherals[0x40054]);
		this.stop = null;
		this.loadBootrom(new Uint32Array(new Uint8Array(fs.readFileSync(new URL('../rom/bootrom-b2.bin', import.meta.url))).buffer));
	}
	reset() { if (this.cores) super.reset(); }
	get core() { return this.cur ?? this._core; }
	set core(c) { this._core = c; }
	get now() { return this.clock.nanosCounter; }

	// rp2040js fires up to 1 us early
	fixTimer(timer) {
		const write = timer.writeUint32.bind(timer), clock = this.clock;
		timer.writeUint32 = (o, v) => {
			if (o < 0x10 || o > 0x1c) return write(o, v);
			const alarm = timer.alarms[(o - 0x10) >> 2], now = Math.floor(clock.nanos / 1000);
			const delta = (v - now) >>> 0;
			alarm.armed = true; alarm.targetMicros = v;
			alarm.clockAlarm.schedule((now + delta) * 1000 - clock.nanos);
		};
	}
	warned(name, m) {
		const k = `${name}: ${m}`;
		if (/not implemented yet|Opcode:/.test(m)) throw new Fault(k);
		if (/invalid memory|undefined address/.test(m)) throw new Fault(`core ${this.cur.id}: ${m}`);
		this.warnings.set(k, (this.warnings.get(k) ?? 0) + 1);
	}
	event(kind, text) { if (this.trace) this.trace(this.now, kind, text); }
	sev() { for (const c of this.cores) { c.eventRegistered = true; if (c.waiting) { c.wake(); c.eventRegistered = c === this.cur; } } }
	setInterrupt(irq, value) { if (this.cores) for (const c of this.cores) c.setLine(irq, value); }

	csChanged(v) {
		const force = v >> 8 & 3, oe = v >> 12 & 3; // outover: 2 low, 3 high; oeover: 2 disable
		if (force !== this.csForce) { if (this.csForce === 2 || this.ssi.open) this.ssi.csHigh(); this.csForce = force; }
		this.csOff = oe === 2;
	}
	qspiInputs() { return this.csOff ? (this.button ? 0 : 2) | 0x3d : 0x3f; }

	xip(core, a) {
		const o = a & 0xffffff;
		if (o >= FLASH_SIZE) throw new Fault(`core ${core.id}: read beyond the flash at ${hex(a)}`);
		if (this.csOff || this.csForce || !this.ssi.xipMode || this.chipFlash.busy)
			throw new Fault(`core ${core.id}: flash at ${hex(a)} used while it is not readable (busy ${this.chipFlash.busy}, cs ${this.csForce}${this.csOff ? ' button' : ''}, xip ${this.ssi.xipMode})`);
		const line = o >> 3, set = line & 1023, t = this.xipTags;
		if (t[set] === line) this.xipLru[set] = 1;
		else if (t[set + 1024] === line) this.xipLru[set] = 0;
		else {
			t[set + (this.xipLru[set] ? 1024 : 0)] = line; this.xipLru[set] ^= 1;
			this.misses++;
			core.time += 60 * this.nsPerCycle; // 28 clocks of the flash at half the speed, and a few more
		}
		return o;
	}

	readUint32(a) {
		a >>>= 0;
		if (a < 0x4000) return this.bootrom[a >> 2];
		if (a >= 0x50100000 && a < 0x50101000) return this.usbDPRAMView.getUint32(a & 0xffc, true);
		if (a >>> 12 === 0xe000e) return this.ppbs[this.cur.id].readUint32(a & 0xfff);
		if (a >>> 28 === 0xd) return this.sio.readUint32(a & 0xfffffff);
		const p = this.peripherals[(a >>> 14) << 2];
		if (!p) throw new Fault(`core ${this.cur.id}: read from ${hex(a)}, nothing is there`);
		return p.readUint32(a & 0xfff) >>> 0;
	}
	readUint16(a) { const v = this.readUint32(a & ~3); return a & 2 ? v >>> 16 : v & 0xffff; }
	readUint8(a) { return this.readUint32(a & ~3) >>> 8 * (a & 3) & 0xff; }
	writeUint32(a, v) {
		a >>>= 0;
		if (a >= 0x50100000 && a < 0x50101000) { this.usb.dpram(a & 0xffc, v, 4); return; }
		if (a >>> 12 === 0xe000e) { this.ppbs[this.cur.id].writeUint32(a & 0xfff, v); return; }
		if (a >>> 28 === 0xd) { this.sio.writeUint32(a & 0xfffffff, v >>> 0); return; }
		// TinyUSB does this for endpoint 0, on every RP2040 in the world: the ROM ignores it
		if (a < 0x4000) { this.romWrites = (this.romWrites ?? 0) + 1; if (a) throw new Fault(`core ${this.cur.id}: write to the ROM at ${hex(a)}`); return; }
		const p = this.peripherals[(a >>> 14) << 2];
		if (!p) throw new Fault(`core ${this.cur.id}: write of ${hex(v)} to ${hex(a)}, nothing is there`);
		p.writeUint32Atomic(a & 0xfff, v, a >> 12 & 3);
	}
	writeUint16(a, v) {
		if (a >= 0x50100000 && a < 0x50101000) { this.usb.dpram(a & 0xffe, v & 0xffff, 2); return; }
		if (a >>> 28 > 5) throw new Fault(`core ${this.cur.id}: halfword write to ${hex(a)}`);
		this.writeUint32(a & ~3, (v & 0xffff) * 0x10001);
	}
	writeUint8(a, v) {
		if (a >= 0x50100000 && a < 0x50101000) { this.usb.dpram(a & 0xfff, v & 0xff, 1); return; }
		if (a >>> 28 === 0xe) { // NVIC priorities may be written as bytes
			const w = a & ~3, s = 8 * (a & 3);
			this.writeUint32(w, (this.readUint32(w) & ~(0xff << s)) | (v & 0xff) << s);
			return;
		}
		this.writeUint32(a & ~3, (v & 0xff) * 0x1010101);
	}

	// Core 0 starts with the second stage in flash, as after the boot ROM; core 1 in the ROM.
	boot(cause = 0) {
		const [c0, c1] = this.cores;
		for (const c of this.cores) {
			c.VTOR = 0; c.PM = false; c.IPSR = 0; c.currentMode = 0; c.SPSEL = 0; c.waiting = false; c.eventRegistered = false;
			c.pendingInterrupts = c.enabledInterrupts = 0; c.line = 0; c.interruptPriorities = [0xffffffff, 0, 0, 0];
			c.pendingSystick = c.pendingPendSV = c.pendingSVCall = false; c.registers.fill(0); c.SP = 0x20041f00; c.time = this.now;
		}
		this.sio = new Sio(this);
		{ const w = this.world, n = new World(this); n.idleLine = w.idleLine; this.world = n; }
		this.usb.hardReset();
		this.usbDPRAM.fill(0);
		this.csForce = 0; this.csOff = false;
		this.ssi.r.fill(0); this.ssi.rx = [];
		this.ssi.r[0] = 3 << 8; this.ssi.r[2] = 1; // readable, as the ROM leaves it
		this.xipTags.fill(-1);
		this.watchdog.reason = cause; this.watchdog.enable = false; this.watchdog.timer.enable = false; this.watchdog.alarm.enable = false;
		const t = this.peripherals[0x40054];
		for (const a of t.alarms) t.disarmAlarm(a);
		t.intRaw = t.intEnable = t.intForce = 0;
		this.rebooted = null;
		this.sram.set(this.flash.subarray(0, 256), 0x41f00); // the ROM runs the second stage from there
		c0.LR = 0; c0.PC = 0x20041f00;
		c1.SP = this.bootrom[0]; c1.PC = this.bootrom[1] & ~1;
	}

	loadUf2(file) {
		const b = fs.readFileSync(file), v = new DataView(b.buffer, b.byteOffset, b.length);
		let n = 0;
		for (let o = 0; o < b.length; o += 512) {
			if (v.getUint32(o, true) !== 0x0a324655) throw new Error('not a UF2 file');
			if (v.getUint32(o + 28, true) !== 0xe48bff56) continue; // family RP2040
			const at = v.getUint32(o + 12, true) - 0x10000000, len = v.getUint32(o + 16, true);
			this.flash.set(b.subarray(o + 32, o + 32 + len), at); n += len;
		}
		return n;
	}

	setSlow(n) { this.world.sync(); for (const c of this.cores) c.irqOffMax = 0; this.nsPerCycle = this.nsPerCycle / this.slow * n; this.slow = n; }

	// Runs until the given time, or until something sets this.stop.
	run(until) {
		const [a, b] = this.cores, clock = this.clock, hooks = this.hooks, world = this.world;
		while (!this.stop && this.rebooted == null) {
			const c = a.waiting ? (b.waiting ? null : b) : b.waiting || a.time <= b.time ? a : b;
			const next = clock.nextAlarm;
			if (c === null || (next !== null && next.nanos <= c.time)) {
				if (world.dma.list?.length) { // may wake a core
					const t = next === null || next.nanos > until ? until : next.nanos;
					world.advance(world.cycle(t), true);
					if (world.raised && c === null) { clock.nanosCounter = Math.max(clock.nanosCounter, world.time(world.T)); for (const x of [a, b]) if (!x.waiting && x.time < clock.nanosCounter) x.time = clock.nanosCounter; world.raised = false; continue; }
				}
				if (next === null || next.nanos > until) { clock.nanosCounter = until; return; }
				if (next.nanos > clock.nanosCounter) clock.nanosCounter = next.nanos;
				clock.nextAlarm = next.next;
				next.scheduled = false;
				next.callback();
				continue;
			}
			if (c.time >= until) { if (until > clock.nanosCounter) clock.nanosCounter = until; return; }
			if (c.time > clock.nanosCounter) clock.nanosCounter = c.time;
			this.cur = c;
			if (c.time >= world.due) { world.advance(world.cycle(c.time)); world.rest(); }
			if (hooks !== undefined && c.interruptsUpdated === false) { const h = hooks.get(c.registers[15]); if (h !== undefined) h(c); }
			const pm = c.PM;
			const t0 = c.time;
			const n = c.executeInstruction(); // may add to c.time by itself: cache, interrupt, flash
			c.time += n * this.nsPerCycle;
			if (this.probe !== undefined) this.probe(c, t0);
			const sp = c.registers[13];
			if (sp < c.minSP) { c.minSP = sp; c.minSPat = c.registers[15]; }
			if (c.PM !== pm) {
				if (c.PM) { c.irqOffSince = c.time; c.irqOffPC = c.registers[15]; }
				else if (c.time - c.irqOffSince > c.irqOffMax) { c.irqOffMax = c.time - c.irqOffSince; c.irqOffAt = c.irqOffPC; }
			}
		}
	}
}

// ---------------------------------------------------------------- symbols

export class Symbols {
	constructor(file) {
		const b = fs.readFileSync(file), v = new DataView(b.buffer, b.byteOffset, b.length);
		const shoff = v.getUint32(32, true), shnum = v.getUint16(48, true);
		this.list = [];
		for (let i = 0; i < shnum; i++) {
			const s = shoff + i * 40;
			if (v.getUint32(s + 4, true) !== 2) continue;
			const off = v.getUint32(s + 16, true), size = v.getUint32(s + 20, true), str = v.getUint32(shoff + v.getUint32(s + 24, true) * 40 + 16, true);
			for (let o = off; o < off + size; o += 16) {
				const n = str + v.getUint32(o, true), type = b[o + 12] & 15;
				if (type !== 1 && type !== 2) continue;
				this.list.push({ name: b.toString('latin1', n, b.indexOf(0, n)), at: v.getUint32(o + 4, true) & (type === 2 ? ~1 : ~0), size: v.getUint32(o + 8, true), func: type === 2 });
			}
		}
		this.list.sort((x, y) => x.at - y.at);
	}
	get(name, size) {
		const l = this.list.filter((s) => s.name === name && (!size || s.size === size));
		if (l.length < 1) throw new Error(`no symbol ${name}`);
		return l[0].at;
	}
	has(name) { return this.list.some((s) => s.name === name); }
	at(pc) {
		pc &= ~1;
		let best = null;
		for (const s of this.list) { if (s.at > pc) break; if (s.func && (pc < s.at + Math.max(s.size, 2) || !best || s.at > best.at)) best = s; }
		if (pc < 0x4000) return `rom:${pc.toString(16)}`;
		return best ? `${best.name}+${(pc - best.at).toString(16)}` : pc.toString(16);
	}
}
