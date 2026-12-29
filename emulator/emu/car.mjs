// What the car does, after docs/usb-requirements.md and docs/serial-adapter.md
import { hx, Gone } from './host.mjs';
const eq = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);
const bytes = (s) => Uint8Array.from(s.trim().split(/\s+/).map((x) => parseInt(x, 16)));
export { eq, bytes };
const hexdoc = {
	ipodDevice: '12 01 00 02 00 00 00 40 AC 05 61 12 01 00 01 02 03 01',
	ipodConfig: `09 02 95 00 03 01 00 C0 32 09 04 00 00 00 01 01 00 00 09 24 01 00 01 1E 00 01 01 0C 24 02 01 01
02 02 02 03 00 00 00 09 24 03 02 01 01 01 01 00 09 04 01 00 00 01 02 00 00 09 04 01 01 01 01 02
00 00 07 24 01 02 01 01 00 23 24 02 01 02 02 10 09 40 1F 00 11 2B 00 E0 2E 00 80 3E 00 22 56 00
C0 5D 00 00 7D 00 44 AC 00 80 BB 00 09 05 81 01 C0 00 01 00 00 07 25 01 01 00 00 00 09 04 02 00
01 03 00 00 00 09 21 01 01 00 01 22 60 00 07 05 82 03 40 00 01`,
	serialDevice: '12 01 10 01 00 00 00 40 7B 06 03 23 00 03 01 02 00 01',
	serialConfig: `09 02 27 00 01 01 00 80 32 09 04 00 00 03 FF 00 00 00 07 05 81 03 0A 00 01 07 05 02 02 40 00 00 07 05 83 02 40 00 00`,
	compositeDevice: '12 01 00 02 00 00 00 40 AC 05 61 12 01 00 01 02 03 01',
	compositeConfig: `09 02 B3 00 04 01 00 C0 32 09 04 00 00 03 FF 00 00 00 07 05 83 03 0A 00 01 07 05 04 02 40 00 00
07 05 85 02 40 00 00 09 04 01 00 00 01 01 00 00 09 24 01 00 01 1E 00 01 02 0C 24 02 01 01 02 02
02 03 00 00 00 09 24 03 02 01 01 01 01 00 09 04 02 00 00 01 02 00 00 09 04 02 01 01 01 02 00 00
07 24 01 02 01 01 00 23 24 02 01 02 02 10 09 40 1F 00 11 2B 00 E0 2E 00 80 3E 00 22 56 00 C0 5D
00 00 7D 00 44 AC 00 80 BB 00 09 05 81 01 C0 00 01 00 00 07 25 01 01 00 00 00 09 04 03 00 01 03
00 00 00 09 21 01 01 00 01 22 60 00 07 05 82 03 40 00 01`,
};
export const doc = Object.fromEntries(Object.entries(hexdoc).map(([k, v]) => [k, bytes(v)]));

export class Car {
	constructor(bench, host) { this.b = bench; this.h = host; }
	ok(c, t) { return this.b.ok(c, t); }

	// Reset, address, descriptors, configuration
	async enumerate(expect, address = 5) {
		const { h } = this;
		await h.connect();
		await h.busReset();
		await h.sleep(h.o.recovery);
		const first = await h.request(0x80, 6, 0x0100, 0, 8);
		this.ok(first.length === 8, `first 8 bytes of the device descriptor: ${hx(first)}`);
		await h.request(0, 5, address);
		await h.sleep(2);
		const device = await h.request(0x80, 6, 0x0100, 0, 18);
		const head = await h.request(0x80, 6, 0x0200, 0, 9);
		const config = await h.request(0x80, 6, 0x0200, 0, head[2] | head[3] << 8);
		const strings = [];
		const langs = device[14] | device[15] | device[16] ? await h.request(0x80, 6, 0x0300, 0, 255) : null;
		for (const i of [device[14], device[15], device[16]]) if (i) {
			const s = await h.request(0x80, 6, 0x0300 | i, langs[2] | langs[3] << 8, 255);
			strings.push(String.fromCharCode(...new Uint16Array(s.slice(2).buffer)));
			if (s[0] !== s.length) this.ok(false, `string ${i}: length ${s[0]}, came ${s.length}`);
		}
		this.device = device; this.config = config; this.strings = strings;
		if (expect) {
			this.ok(eq(device, doc[expect + 'Device']), `device descriptor as in the document (${expect})`);
			this.ok(eq(config, doc[expect + 'Config']), `configuration descriptor as in the document, ${config.length} bytes`);
		}
		this.b.say(`        strings: ${strings.join(' | ')}`);
		h.pipes.clear();
		await h.request(0, 9, config[5]);
		return { device, config, strings };
	}
	// endpoints of an interface/alternate, by position
	endpoints(itf, alt = 0) {
		const c = this.config, out = [];
		let inside = false;
		for (let i = 0; i < c.length; i += c[i]) {
			if (c[i + 1] === 4) inside = c[i + 2] === itf && c[i + 3] === alt;
			else if (c[i + 1] === 5 && inside) out.push({ ep: c[i + 2], type: ['control', 'iso', 'bulk', 'int'][c[i + 3] & 3], mps: c[i + 4] | c[i + 5] << 8, interval: c[i + 6] || 1 });
		}
		return out;
	}
	itf(cls, sub) { const c = this.config; for (let i = 0; i < c.length; i += c[i]) if (c[i + 1] === 4 && c[i + 5] === cls && (sub === undefined || c[i + 6] === sub)) return c[i + 2]; return -1; }

	// ---- USBSER.dll, section 3

	async usbserAttach() {
		const { h } = this;
		const [i, o, n] = this.endpoints(this.itf(0xff));
		this.int = h.open(i.ep, 'int', i.mps, i.interval); this.out = h.open(o.ep, 'bulk', o.mps); this.in = h.open(n.ep, n.type, n.mps, n.interval); // the driver takes what the descriptor says
		this.note?.(`adapter asked ${n.type === 'int' ? 'once per ms' : 'all the time'}`);
		this.epOut = o.ep; this.epIn = n.ep; this.epInt = i.ep;
		this.portOpened = false; this.early = []; this.rx = []; this.com12 = false;
		this.reader = this.readBulk(); this.readerInt = this.readInt();
		const v = [];
		await h.request(0x40, 1, 0x0404, 0);
		v.push(await h.request(0xc0, 1, 0x8383, 0, 1));
		await h.request(0x40, 1, 0x0404, 1);
		v.push(await h.request(0xc0, 1, 0x8383, 0, 1));
		if (!(v[0][0] === 0x7b && v[1][0] === 6)) {
			await h.request(0x40, 1, 0, 1);
			await h.request(0x40, 1, 1, 0);
			await h.request(0x40, 1, 2, 0x44);
		}
		this.ok(v.every((x) => x.length === 1), `vendor reads give one byte each: ${v.map((x) => hx(x)).join(', ')}`);
		await h.sleep(+(process.env.COM12 ?? 25)); // ActivateDevice, COM_Init. Until then every packet, even an empty one, uses a NULL pointer
		this.com12 = true;
	}
	crashed(what) { if (!this.com12) this.ok(false, `the car CRASHES: ${what} before COM12 exists`); }
	async readBulk() { // one request of 64 bytes at a time
		const p = this.h.pipes.get(this.epIn);
		for (;;) {
			const r = await this.h.read(this.epIn, 64);
			if (this.h.pipes.get(this.epIn) !== p) return; // the device was reset meanwhile
			if (r.error) { this.bulkError = r.error; return; }
			this.crashed(`bulk packet of ${r.data.length} bytes`);
			if (!this.dtr) this.early.push(...r.data);
			this.rx.push(...r.data);
			(this.rxPackets ??= []).push(r.data.length);
			this.rxWait?.();
		}
	}
	async readInt() {
		const r = await this.h.read(this.epInt, 10);
		if (!r.error) { this.crashed('interrupt packet'); this.interrupts = (this.interrupts ?? 0) + 1; if (r.data.length !== 10) this.ok(false, `interrupt packet of ${r.data.length} bytes`); if (!this.dtr) this.early.push(...r.data); }
	}
	async flow() { const r = await this.h.request(0xc0, 1, 0x0080, 0, 1); await this.h.request(0x40, 1, 0, r[0] & 0xf); return r; }
	async openPort() {
		const { h } = this;
		await this.flow();
		await h.request(0x21, 0x22, 1, 0); this.dtr = true;
		await h.request(0x21, 0x22, 3, 0);
		this.rx = []; this.rxPackets = []; // the driver starts its counters again
		// SetCommState: one request per changed field
		const dcb = bytes('00 C2 01 00 00 00 08');
		for (let i = 0; i < (this.portOpened ? 1 : 3); i++) await h.request(0x21, 0x20, 0, 0, dcb);
		await this.flow();
		await h.request(0x21, 0x22, 3, 0);
		await h.request(0x21, 0x22, 1, 0);
		this.portOpened = true;
	}
	// ---- IpodLib on COM12: one frame out, one reply within a second, read every 100 ms
	async ask(data, poll = 100) {
		const { h } = this, t = h.now;
		const w = await h.write(this.epOut, data);
		if (w.error) return { error: w.error, data: new Uint8Array(0) };
		const need = () => { const r = this.rx; if (r.length < 3) return 1e9; return r[1] === 0x82 ? (r.length < 4 ? 1e9 : 5 + r[3]) : 4; };
		const start = h.now;
		while (this.rx.length < need()) {
			if (h.now - start > 1e9) return { error: 'no reply within 1 s', data: Uint8Array.from(this.rx.splice(0)) };
			await h.sleep(poll);
		}
		await h.sleep(5); // anything that should not be there
		return { data: Uint8Array.from(this.rx.splice(0)), ms: (h.now - t) / 1e6, packets: this.rxPackets.splice(0) };
	}
	async bridge(name, req, want, poll) {
		const r = await this.ask(bytes(req), poll), w = typeof want === 'string' ? bytes(want) : want;
		this.ok(!r.error && eq(r.data, w), `${name}: ${req.length > 60 ? req.slice(0, 57) + '...' : req} -> ${hx(r.data, 12)}${r.error ? ' ' + r.error : ''}${eq(r.data, w) ? '' : ', expected ' + hx(w, 12)} [packets ${r.packets}]`);
		return r;
	}
	async readChip(poll) {
		await this.bridge('identity', '55 02 22 04 04 D3', 'AA 82 00 04 00 00 02 00 77', poll);
		await this.bridge('major', '55 02 22 02 01 D8', 'AA 82 00 01 02 7A', poll);
		await this.bridge('minor', '55 02 22 03 01 D7', 'AA 82 00 01 00 7C', poll);
		await this.bridge('certificate length', '55 02 22 30 02 A9', 'AA 82 00 02 00 80 FB', poll);
		const r = await this.ask(bytes('55 02 22 31 80 2A'), poll), d = r.data;
		const ck = 0xff - (d.slice(1, -1).reduce((a, x) => a + x, 0) & 0xff);
		this.ok(d.length === 133 && eq(d.slice(0, 4), bytes('AA 82 00 80')) && d[132] === ck, `certificate: ${d.length} bytes, header ${hx(d.slice(0, 4))}, checksum ${d.at(-1)?.toString(16)} (computed ${ck.toString(16)}), packets ${r.packets}`);
		return d;
	}

	// ---- a PC with the disk: bulk only transport

	async scsi(cdb, inLen, out) {
		const { h } = this, tag = this.tag = (this.tag ?? 0x1000) + 1, len = out ? out.length : inLen;
		const cbw = new Uint8Array(31), v = new DataView(cbw.buffer);
		v.setUint32(0, 0x43425355, true); v.setUint32(4, tag, true); v.setUint32(8, len, true);
		cbw[12] = out ? 0 : 0x80; cbw[14] = cdb.length; cbw.set(cdb, 15);
		let r = await h.write(3, cbw);
		if (r.error) return { error: `CBW ${r.error}` };
		let data = new Uint8Array(0), stalled = false;
		if (len) {
			r = out ? await h.write(3, out) : await h.read(0x83, len);
			if (r.error === 'stall') { stalled = true; await h.request(2, 1, 0, out ? 3 : 0x83); h.pipes.get(out ? 3 : 0x83).toggle = 0; } else if (r.error) return { error: r.error };
			data = r.data ?? data;
		}
		r = await h.read(0x83, 13);
		if (r.error === 'stall') { await h.request(2, 1, 0, 0x83); h.pipes.get(0x83).toggle = 0; r = await h.read(0x83, 13); }
		if (r.error) return { error: `CSW ${r.error}` };
		const c = new DataView(r.data.buffer);
		if (r.data.length !== 13 || c.getUint32(0, true) !== 0x53425355 || c.getUint32(4, true) !== tag) return { error: `CSW ${hx(r.data)}` };
		return { data, stalled, status: r.data[12], residue: c.getUint32(8, true) };
	}

	// ---- USBAUDIO and USBHID, sections 4 and 5

	async ipodAttach() {
		const { h } = this;
		this.as = this.itf(1, 2); this.hid = this.itf(3);
		const alt = await h.request(0x01, 0x0b, 0, this.as);
		void alt;
		const [e] = this.endpoints(this.hid);
		this.epHid = e.ep;
		h.open(e.ep, 'int', e.mps, e.interval);
		const c = this.config; let len = 0;
		for (let i = 0; i < c.length; i += c[i]) if (c[i + 1] === 0x21) len = c[i + 7] | c[i + 8] << 8;
		const d = await h.request(0x81, 6, 0x2200, this.hid, len);
		this.ok(d.length === len && len === 96, `HID report descriptor: ${d.length} bytes, announced ${len}`);
		this.reports = parseReports(d);
		this.ok(JSON.stringify(this.reports.out) === '{"5":8,"6":10,"7":14,"8":20,"9":63}', `output reports ${JSON.stringify(this.reports.out)}`);
		await h.request(0x21, 0x0a, 0, this.hid);
		this.stream = []; this.messages = []; this.reader2 = this.readHid();
	}
	async readHid() {
		const p = this.h.pipes.get(this.epHid);
		for (;;) {
			const r = await this.h.read(this.epHid, 64);
			if (this.h.pipes.get(this.epHid) !== p) return;
			if (r.error) { this.hidError = r.error; return; }
			const d = r.data;
			if (this.reports.in[d[0]] + 1 !== d.length) this.ok(false, `input report ${d[0]} with ${d.length} bytes: ${hx(d)}`);
			this.stream.push(...d.slice(2)); // the car drops ID and link without a look
			this.parse();
		}
	}
	parse() { // 0x1000f490: short form only, a bad checksum closes everything
		const s = this.stream;
		for (;;) {
			while (s.length && s[0] !== 0x55) s.shift();
			if (s.length < 2) return;
			const n = s[1];
			if (n === 0) { this.ok(false, `iAP packet in the long form: ${hx(s)}`); s.shift(); continue; }
			if (s.length < n + 3) return;
			const m = s.splice(0, n + 3);
			if (m.slice(1).reduce((a, x) => a + x, 0) & 0xff) { this.ok(false, `iAP checksum wrong: ${hx(m)}`); this.closed = true; return; }
			this.messages.push({ at: this.h.now, d: Uint8Array.from(m.slice(2, -1)) });
			this.got?.();
		}
	}
	async iap(...p) {
		const { h } = this;
		const body = p.length > 252 ? [0, p.length >> 8, p.length & 0xff, ...p] : [p.length, ...p];
		const f = [0x55, ...body, -body.reduce((a, x) => a + x, 0) & 0xff];
		const sizes = Object.entries(this.reports.out).map(([id, n]) => [+id, n]);
		if (f.length <= 61) {
			const [id, n] = sizes.find(([, x]) => x >= f.length + 2);
			const r = new Uint8Array(n); r[0] = id; r[1] = 0; r.set(f, 2);
			await h.request(0x21, 9, 0x200 | id, this.hid, r);
		} else for (let i = 0; i < f.length; i += 61) {
			const r = new Uint8Array(63); r[0] = 9; r[1] = i === 0 ? 2 : i + 61 < f.length ? 3 : 1; r.set(f.slice(i, i + 61), 2);
			await h.request(0x21, 9, 0x209, this.hid, r);
		}
	}
	async message(ms = 1000) { // the next one, or null
		const { h } = this, limit = h.now + ms * 1e6;
		while (!this.messages.length) { if (h.now >= limit) return null; await h.sleep(1); }
		return this.messages.shift().d;
	}
	// One attempt of 0x1000b5a4
	async handshake(verbose = true) {
		const { h } = this, t = h.now, seen = [];
		await h.sleep(100);
		this.messages = [];
		await this.iap(0, 0x13, 0, 0, 4, 0x11, 0, 0, 0, 2, 0, 0, 2, 0);
		let a = false, b = false, asked = false, done = false;
		const versions = {};
		while (!done) {
			const m = await this.message(1000);
			if (!m) break;
			seen.push(hx(m));
			const [l, c, ...d] = m;
			if (l === 0 && c === 2 && d[1] === 0x15 && d[0] === 0) { /* next section */ }
			else if (l === 0 && c === 2 && d[1] === 5 && d[0] === 0) done = true;
			else if (l === 0 && c === 4 && d[0]) await this.iap(0, 5);
			else if (l === 0 && c === 0x14) await this.iap(0, 0x15, 2, 0, 0, 0, ...this.certificate ?? new Array(128).fill(1));
			else if (l === 0 && c === 0x19) { if (d[0]) return { ok: false, seen }; a = true; }
			else if (l === 0 && c === 0x10) { versions[d[0]] = d.slice(1); if (d[0] === 0) await this.iap(0, 0xf, 4); else if (d[0] === 4) await this.iap(0, 0xf, 10); else if (d[0] === 10) done = true; }
			else if (l === 10 && c === 2) { await this.iap(10, 3, 0, 0, 0x1f, 0x40, 0, 0, 0x7d, 0, 0, 0, 0xac, 0x44, 0, 0, 0xbb, 0x80); b = true; }
			else if (l === 10 && c === 4) { this.rate = d[0] << 24 | d[1] << 16 | d[2] << 8 | d[3]; await this.iap(10, 0, 0, 4); }
			if (a && b && !asked) { asked = true; await this.iap(0, 0xf, 0); }
		}
		if (verbose) this.b.say(`        iPod said: ${seen.join(' / ')}`);
		return { ok: done, seen, versions, ms: (h.now - t) / 1e6 };
	}
	audioOn() {
		const { h } = this;
		const [e] = this.endpoints(this.as, 1);
		const p = h.open(e.ep, 'iso', e.mps); p.active = true;
		this.iso = p;
		return p;
	}
	// IpodConnect from step 2 of section 4 on
	async startAudio() {
		const { h } = this;
		await h.request(0x01, 0x0b, 1, this.as);
		await this.iap(0, 5);
		const ack = await this.message(1000);
		this.ok(ack && eq(ack, bytes('00 02 00 05')), `EnterRemoteUIMode acknowledged first: ${ack && hx(ack)}`);
		const p = this.audioOn();
		await h.sleep(3);
		await h.request(0x22, 1, 0x0100, p.ep | 0x80, bytes('44 AC 00'));
		await this.iap(0, 0xf, 4);
		const v = await this.message(1000);
		this.ok(v && eq(v, bytes('00 10 04 01 0D')), `version of lingo 4: ${v && hx(v)}`);
		return p;
	}
}

function parseReports(d) {
	const r = { in: {}, out: {} };
	let id = 0, count = 0;
	for (let i = 0; i < d.length;) {
		const n = [0, 1, 2, 4][d[i] & 3], v = n === 2 ? d[i + 1] | d[i + 2] << 8 : d[i + 1], tag = d[i] & 0xfc;
		if (tag === 0x84) id = v; else if (tag === 0x94) count = v; else if (tag === 0x80) r.in[id] = count; else if (tag === 0x90) r.out[id] = count;
		i += 1 + n;
	}
	return r;
}

// The hub driver of the car, for the hub in soft.c
export class Hub {
	constructor(bench, host) { this.b = bench; this.h = host; this.ports = []; this.waiting = []; }
	async start(address = 1) {
		const { h, b } = this;
		const car = this.car = new Car(b, h);
		await car.enumerate(undefined, address);
		b.ok(car.device[4] === 9 && car.config[14] === 9, `it is a hub: ${hx(car.device)}`);
		const d = await h.request(0xa0, 6, 0x2900, 0, 71);
		this.n = d[2];
		b.ok(d[0] === d.length && d[1] === 0x29 && d[2] === 2, `hub descriptor: ${hx(d)}`);
		const st = await h.request(0xa0, 0, 0, 0, 4);
		b.ok(st.length === 4, `hub status ${hx(st)}`);
		h.open(0x81, 'int', 1, 32); // OHCI polls at least every 32 ms
		for (let p = 1; p <= this.n; p++) await h.request(0x23, 3, 8, p);
		await h.sleep(d[5] * 2);
		this.look();
	}
	async status(p) { const s = await this.h.request(0xa3, 0, 0, p, 4); return { now: s[0] | s[1] << 8, change: s[2] | s[3] << 8 }; }
	async look() { try { await this.look1(); } catch (e) { if (!(e instanceof Gone)) throw e; } }
	async look1() { // the interrupt endpoint tells which port has news
		const pipe = this.h.pipes.get(0x81);
		for (;;) {
			const r = await this.h.read(0x81, 1);
			if (this.h.pipes.get(0x81) !== pipe || r.error) return;
			for (let p = 1; p <= this.n; p++) if (r.data[0] >> p & 1) {
				const s = await this.status(p);
				for (const c of [0, 1, 4]) if (s.change >> c & 1) await this.h.request(0x23, 1, 16 + c, p);
				(this.history ??= []).push([this.h.now / 1e6, p, s.now, s.change]);
				if (s.change & 1) this.on?.(p, !!(s.now & 1));
				if (s.change & 1 && !(s.now & 1)) { const d = this.ports[p]; if (d) { this.h.remove(d); this.ports[p] = null; } }
				for (const w of this.waiting.splice(0)) if (!w(p, s)) this.waiting.push(w);
			}
		}
	}
	event(test) { return new Promise((resolve) => this.waiting.push((p, s) => { if (!test(p, s)) return false; resolve(this.h.now / 1e6); this.h.root.poke(); return true; })); }
	plugged(p) { const o = (this.history ?? []).filter((x) => x[1] === p).at(-1); return o && o[2] & 1 ? Promise.resolve(o[0]) : this.event((q, s) => q === p && s.now & 1); }
	unplugged(p) { return this.event((q, s) => q === p && s.change & 1 && !(s.now & 1)); }
	// A device behind a port: what Car.enumerate wants
	device(p) {
		const v = this.h.device(`port ${p}`, async () => { await this.plugged(p); await this.h.sleep(100); }, async () => {
			const e = this.event((q, s) => q === p && s.change & 16);
			await this.h.request(0x23, 3, 4, p);
			await e;
			const s = await this.status(p);
			if ((s.now & 3) !== 3) this.b.ok(false, `port ${p} after its reset: ${s.now.toString(16)}`);
			v.addr = 0;
		});
		this.ports[p] = v;
		return v;
	}
}

// The whole car, after docs/connection.md: it loads the drivers for what gets plugged
// in, and tries to connect once, at the moment the iPod appears. A single frame without an
// answer and it stops fetching sound, without a word.
export class Owner {
	constructor(bench, host, o = {}) {
		this.b = bench; this.h = host; host.whole = true; this.ignore = o.ignore ?? 0; this.log = [];
		this.arrivals = 0; this.turn = Promise.resolve(); this.next = 2; this.over = false; this.state = 'waiting';
	}
	note(text) { this.log.push(`${(this.h.now / 1e6).toFixed(0)} ms: ${text}`); this.b.tell(`        car ${(this.h.now / 1e6).toFixed(0)} ms: ${text}`); }
	async quietly(f) { const n = process.env.VERBOSE ? 0 : 1; this.b.hush = (this.b.hush ?? 0) + n; try { return await f(); } finally { this.b.hush -= n; } }
	async start() {
		this.hub = new Hub(this.b, this.h);
		this.hub.on = (p, there) => { if (there) this.turn = this.turn.then(() => this.arrive(p)).catch((e) => { if (!(e instanceof Gone)) { this.error = e; } else this.note(`device on port ${p} left: ${e.message}`); }); else this.left(p); };
		await this.quietly(() => this.hub.start(1));
		this.note('hub found');
	}
	left(p) {
		// between the firmware's unplugging and the car's noticing it is quiet, and rightly so
		const d = this.hub.ports[p]; if (d) this.h.silent = this.h.silent.filter((q) => q.addr !== d.addr || this.h.now - q.at > 60e6);
		if (this.adapter?.port === p) { this.adapter = null; this.note('adapter gone'); }
		if (this.ipod?.port === p) { this.ipod = null; this.state = 'waiting'; this.note('iPod gone'); }
	}
	async arrive(p) {
		if (this.over) return;
		const c = new Car(this.b, this.hub.device(p));
		c.port = p;
		await this.quietly(() => c.enumerate(undefined, this.next = this.next % 100 + 1));
		if (c.device[8] === 0x7b) { this.adapter = c; await this.quietly(() => c.usbserAttach()); this.note('adapter found, driver loaded'); return; }
		await this.quietly(() => c.ipodAttach());
		this.ipod = c; this.arrivals++;
		this.note(`iPod found, arrival ${this.arrivals}`);
		if (this.ignore-- > 0) { this.note('... and ignored'); return; }
		this.trying = this.connect(c).catch((e) => { if (!(e instanceof Gone)) this.error = e; else this.note(`connecting ended: ${e.message}`); });
	}
	fail(why) { this.state = 'failed'; this.failures = (this.failures ?? 0) + 1; this.note(`NOT connected: ${why}`); }
	async connect(c) { // IpodConnect, once
		const { h } = this, a = this.adapter, bad = () => this.b.checks.filter((x) => !x.ok).length;
		await c.h.request(0x01, 0x0b, 0, c.as);
		if (!a) return this.fail('no COM12');
		const before = bad();
		a.dtr = true;
		await this.quietly(async () => { await a.openPort(); await a.readChip(); });
		if (bad() !== before) return this.fail('the certificate could not be read');
		let r;
		for (let i = 0; i < 2 && !r?.ok; i++) r = await this.quietly(() => c.handshake());
		if (!r.ok) return this.fail('handshake');
		const p = await this.quietly(() => c.startAudio());
		this.iso = p;
		p.onMiss = () => { p.active = false; this.state = 'sound lost'; this.note('a frame without an answer: iPod lost, the car gives up'); };
		this.state = 'connected'; this.connectedAt = h.now;
		// 4.1: the car wants to read "playing"
		const ask = async (what, want, ...m) => { await c.iap(...m); const d = await c.message(1000); if (!d || !want(d)) { this.fail(`${what}: ${d ? hx(d) : 'no answer'}`); throw new Gone('gave up'); } return d; };
		const is = (cmd) => (d) => d[0] === 4 && d[2] === cmd;
		await ask('status', (d) => is(0x1d)(d) && d[11] > 0, 4, 0, 0x1c);
		await ask('serial number', (d) => d[0] === 0 && d[1] === 0x0c, 0, 0x0b);
		await ask('index', is(0x1f), 4, 0, 0x1e);
		for (const k of [0x20, 0x22, 0x24]) await ask(`text ${k}`, is(k + 1), 4, 0, k, 0, 0, 0, 1);
		await ask('play', (d) => is(1)(d) && d[3] === 0, 4, 0, 0x29, 0x0a);
		await ask('playing', (d) => is(0x1d)(d) && d[11] === 1, 4, 0, 0x1c);
		await ask('repeat', is(0x30), 4, 0, 0x2f); await ask('shuffle', is(0x2d), 4, 0, 0x2c); await ask('repeat all', (d) => is(1)(d) && d[3] === 0, 4, 0, 0x31, 2);
		this.state = 'playing'; this.note('CONNECTED, the song plays');
		for (let i = 0; !this.over && this.ipod === c && this.state === 'playing'; i++) { // every 200 ms the position, every second the index
			await h.sleep(200);
			if (this.ipod !== c || this.over) return;
			await ask('position', is(0x1d), 4, 0, 0x1c);
			if (i % 5 === 4) await ask('index', is(0x1f), 4, 0, 0x1e);
		}
	}
	async until(f, ms, what) { const t = this.h.now; while (!f()) { if (this.error) throw this.error; if (this.h.now - t > ms * 1e6) { this.b.ok(false, `${what}: not within ${ms} ms (${this.state})`); return false; } await this.h.sleep(5); } return true; }
	stop() { this.over = true; }
}

// ---------------------------------------------------------------- is it still the tone?

export function checkSound(car, p, from = 0) {
	const pk = p.packets.slice(from), sizes = pk.map((x) => x.data.length / 4);
	let bad = 0;
	for (let i = 0; i + 10 <= sizes.length; i++) if (sizes.slice(i, i + 10).reduce((a, x) => a + x, 0) !== 441) bad++;
	car.ok(sizes.every((n) => n === 44 || n === 45) && !bad, `${pk.length} packets, sizes ${[...new Set(sizes)].join('/')}, each 10 in a row are 441 frames (${bad} exceptions)`);
	let order = 0;
	for (let i = 1; i < pk.length; i++) if (pk[i].b === pk[i - 1].b) order++;
	car.ok(!order, `the two buffers take turns (${order} exceptions)`);
	const all = new Int16Array(sizes.reduce((a, x) => a + x, 0) * 2);
	let o = 0;
	for (const x of pk) { all.set(new Int16Array(Uint8Array.from(x.data).buffer), o); o += x.data.length / 2; }
	const n = all.length / 2, ch = [0, 1].map((c) => Float64Array.from({ length: n }, (_, i) => all[2 * i + c]));
	// Against what the program should produce, at the offset that fits. at counts 88200 frames,
	// the ramp makes 441 steps at the edges.
	const sine = Array.from({ length: 100 }, (_, i) => { const x = Math.fround(Math.sin(2 * Math.PI * i / 100)) * 5000; return Math.sign(x) * Math.round(Math.abs(x)); });
	const ideal = new Int16Array(88200 * 2); let gain = 0;
	for (let at = 0; at < 88200; at++) {
		const on = at % 44100 < 30870; if (on && gain < 441) gain++; if (!on && gain > 0) gain--;
		ideal[2 * at + (at >= 44100 ? 1 : 0)] = Math.trunc(sine[at % 100] * gain / 441);
	}
	let best = { off: -1, wrong: n + 1 };
	const probe = Math.min(n, 88200);
	for (let off = 0; off < 88200; off++) {
		let wrong = 0;
		for (let i = 0; i < probe && wrong < best.wrong; i += 1) { const k = 2 * ((off + i) % 88200); if (Math.abs(all[2 * i] - ideal[k]) > 1 || Math.abs(all[2 * i + 1] - ideal[k + 1]) > 1) wrong++; if (i === 200 && wrong > 150) { wrong = best.wrong; break; } }
		if (wrong < best.wrong) { best = { off, wrong }; if (!wrong) break; }
	}
	let first = -1, wrong = 0;
	for (let i = 0; i < n; i++) { const k = 2 * ((best.off + i) % 88200); if (Math.abs(all[2 * i] - ideal[k]) > 1 || Math.abs(all[2 * i + 1] - ideal[k + 1]) > 1) { wrong++; if (first < 0) first = i; } }
	car.ok(best.off >= 0 && !wrong, `${(n / 44100).toFixed(3)} s of sound equal the computed tone from its frame ${best.off} on, sample by sample (${wrong} differ${first >= 0 ? `, the first at ${first}` : ''})`);
	// and independently: level and frequency where there is sound
	for (const c of [0, 1]) {
		const x = ch[c]; let peak = 0, runs = [], start = -1;
		for (let i = 0; i < n; i++) { peak = Math.max(peak, Math.abs(x[i])); }
		for (let i = 0; i + 100 <= n; i += 100) { let m = 0; for (let j = 0; j < 100; j++) m = Math.max(m, Math.abs(x[i + j])); if (m > 4900) { if (start < 0) start = i; } else if (start >= 0) { runs.push([start, i]); start = -1; } }
		if (start >= 0) runs.push([start, n - n % 100]);
		const f = runs.filter(([a, b]) => b - a > 4000).map(([a, b]) => { // zero crossings upwards, with interpolation
			let k = 0, z0 = 0, z1 = 0;
			for (let i = a + 1; i < b; i++) if (x[i - 1] < 0 && x[i] >= 0) { const z = i - x[i] / (x[i] - x[i - 1]); if (!k++) z0 = z; z1 = z; }
			return 44100 * (k - 1) / (z1 - z0);
		});
		car.b.say(`        ${c ? 'right' : 'left '}: peak ${peak}, sound ${runs.map(([a, b]) => `${(a / 44100).toFixed(2)}-${(b / 44100).toFixed(2)}`).join(', ')} s, ${f.map((v) => v.toFixed(2)).join(', ')} Hz`);
	}
	return all;
}
