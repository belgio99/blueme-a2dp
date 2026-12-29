// node scenarios.mjs [A B C ...] [--log] [--dir=<build>]   see run.sh
import fs from 'node:fs';
import { Chip } from './emu/chip.mjs';
import { Host, WireHost, Bench, hx } from './emu/host.mjs';
import { Car, Hub, Owner, checkSound, bytes, eq } from './emu/car.mjs';

const args = process.argv.slice(2), dir = (args.find((a) => a.startsWith('--dir=')) ?? '--dir=firmware').slice(6);
const showLog = args.includes('--log'), wanted = args.filter((a) => !a.startsWith('--'));

let last;
function start(program, { chipOptions, hostOptions, setup, wire } = {}) {
	const chip = new Chip(chipOptions);
	chip.loadUf2(`${dir}/${program}.uf2`);
	const bench = new Bench(chip, `${dir}/${program}.elf`);
	last = bench;
	setup?.(chip, bench);
	chip.boot();
	const host = new (wire ? WireHost : Host)(chip, { nextFrame: !process.env.FAST, ...hostOptions });
	return { chip, bench, host, car: new Car(bench, host) };
}
// After each scenario: what the host, the USB model and the CPU noticed
function verdict(x, { allow = [] } = {}) {
	const { chip, bench, host } = x;
	bench.pullLog();
	const p = [...host.problems, ...chip.usb.problems, ...chip.world.problems].filter((q) => !allow.some((r) => r.test(q.text)));
	const seen = new Map(); for (const q of p) { const k = q.text; if (!seen.has(k)) seen.set(k, [q.at, 0]); seen.get(k)[1]++; }
	for (const [t, [at, n]] of seen) bench.say(`FAILED  ${(at / 1e6).toFixed(3)} ms: ${t}${n > 1 ? ` (${n} times)` : ''}`);
	bench.ok(!p.length, `no protocol error seen by host or controller`);
	bench.ok(!chip.chipFlash.badBits, `flash pages only written where erased`);
	for (const c of chip.cores) {
		const bottom = c.id ? bench.sym.list.filter((s) => s.name === 'core1_stack' && s.size === 8192)[0].at : 0x20041000, top = c.id ? bottom + 8192 : 0x20042000;
		bench.ok(c.minSP >= bottom, `core ${c.id}: stack ${top - c.minSP} of ${top - bottom} bytes used at most, interrupts off for ${(c.irqOffMax / 1000).toFixed(0)} us at most (${bench.sym.at(c.irqOffAt)})`);
	}
	if (host.silent) bench.ok(!host.silent.length, `no question left without an answer${host.silent.length ? `: ${host.silent.length}, the first ${host.silent[0].what} at ${(host.silent[0].at / 1e6).toFixed(3)} ms` : ''}`);
	const crit = bench.log.split('\n').filter((l) => !(x.expected ?? /^$/).test(l) && /crash|watchdog|reply lost|wrong checksum|out of place|chip: incomplete/.test(l));
	bench.ok(!crit.length, `nothing alarming in the firmware's log${crit.length ? ': ' + crit.slice(0, 3).join(' | ') : ''}`);
	if (showLog || bench.checks.some((c) => !c.ok)) console.log('--- log of the firmware\n' + bench.log.trimEnd() + '\n---');
	return bench.checks.filter((c) => !c.ok).length;
}

const all = {
	async B() {
		const x = start('emu-ipod'), { car, host, bench, chip } = x;
		chip.setSlow(20);
		let attachedAt = 0;
		await bench.play((async () => {
			await host.sleep(4900); chip.setSlow(1);
			while (!chip.usb.attached) await host.sleep(1);
			attachedAt = chip.now / 1e6;
			await car.enumerate('ipod');
			await car.ipodAttach();
			await host.sleep(200);
			await host.request(0x01, 0x0b, 0, car.as);
			await handshakeChecks(car);
			const p = await car.startAudio();
			await host.sleep(2300);
			bench.say(`        streaming for ${p.packets.length} ms, ${p.missed.length} frames without an answer`);
			car.ok(!p.missed.length, 'every isochronous IN was answered');
			checkSound(car, p);
			const logged = bench.log.length;
			await car.iap(4, 0, 0x32, 0, 0, ...new Array(500).fill(0x33)); // a piece of the logo, in 9 reports
			const ack = await car.message(1000);
			car.ok(ack && eq(ack, bytes('04 00 01 00 00 32')), `packet of 505 bytes in several reports, acknowledged once: ${ack && hx(ack)}`);
			const before = p.missed.length;
			chip.button = true; await host.sleep(400); chip.button = false; await host.sleep(700);
			car.ok(/MARK/.test(bench.log.slice(logged)) && p.missed.length === before, 'button pressed briefly while there is sound: a mark in the log, no frame lost');
			car.ok(!car.hidError && !car.messages.length, 'HID endpoint still alive, nothing unasked came');
		})());
		bench.say(`        a packet was ready at least ${reserve(x)} before the car fetched it`);
		bench.say(`        attached ${attachedAt.toFixed(0)} ms after power on, iso_empty ${chip.sramView.getUint32(bench.sym.get('iso_empty') - 0x20000000, true)}`);
		return x;
	},
	async C() {
		const x = start('emu-ipod');
		await x.bench.play((async () => {
			const { car, host, bench, chip } = x;
			await upToConnect(x);
			let p = await ipodSession(car, false);
			for (let i = 0; i < 12; i++) {
				await host.sleep(40 + i * 0.087);
				if (i % 3 === 1) { host.control(0x21, 9, 0x209, car.hid, new Uint8Array(63).fill(9)); await host.sleep(0.05); } // in the middle of a report
				if (p.missed.length) car.ok(false, `round ${i}: ${p.missed.length} frames without an answer`);
				const before = bench.checks.filter((c) => !c.ok).length;
				await host.busReset(15, true);
				p = await ipodSession(car);
				car.ok(bench.checks.filter((c) => !c.ok).length === before, `iPod: reset number ${i + 1} while streaming, then enumeration, handshake and sound again`);
			}
			await host.sleep(1100);
			car.ok(!p.missed.length, 'every isochronous IN was answered');
			checkSound(car, p);
			void chip;
		})());
		return x;
	},
	// The car goes on asking for sound while it switches it off (its own order is unknown),
	// the request at any point of the frame
	async F() {
		const x = start('emu-ipod', { hostOptions: { nextFrame: false } });
		await x.bench.play((async () => {
			const { car, host, chip } = x;
			await upToConnect(x);
			const p = await ipodSession(car, false);
			let missed = 0, inFlight = 0;
			chip.hooks = new Map([[x.bench.sym.get('iso_stop'), () => { if (chip.usb.flight?.ep === 1) inFlight++; }]]);
			for (let i = 0; i < 400; i++) {
				await host.sleep(3 + (i * 0.0137) % 1);
				if (p.missed.length > missed) { car.ok(false, `round ${i}: frame without an answer while the sound is on`); }
				await host.request(0x01, 0x0b, 0, car.as);
				await host.sleep(1.5);
				p.active = false;
				await host.request(0x01, 0x0b, 1, car.as);
				p.active = true;
				missed = p.missed.length;
				x.round = i;
			}
			car.ok(true, `400 times off and on, with IN tokens arriving all the time; ${inFlight} times the sound was switched off while a packet was on its way`);
		})(), 60000);
		return x;
	},
	// Traffic, log to the flash and button while there is sound. How slow may the flash be?
	async G() {
		let last;
		for (const ms of (process.env.PAGE ?? '0.4,0.7,1.0,1.3,1.6,2.0,3.0').split(',')) {
			const x = start('emu-ipod', { setup: (chip) => { chip.chipFlash.pageNs = ms * 1e6; } });
			const { car, host, bench, chip } = x;
			let text;
			try {
				let p;
				await bench.play((async () => {
					await upToConnect(x);
					p = await ipodSession(car);
					const n = chip.chipFlash.programs;
					for (let i = 0; i < 100; i++) { await car.iap(4, 0, 0x20, 0, 0, 0, 1); await host.sleep(9); await car.message(); }
					text = `${p.packets.length} ms, ${chip.chipFlash.programs - n} pages written, ${p.missed.length} frames lost, reserve ${reserve(x)}, core 1 without interrupts for up to ${(chip.cores[1].irqOffMax / 1000).toFixed(0)} us, iso_empty ${chip.sramView.getUint32(bench.sym.get('iso_empty') - 0x20000000, true)}`;
				})());
				bench.ok(!p.missed.length && (ms > 0.9 || chip.chipFlash.programs > 20), `page write ${ms} ms: ${text}`);
			} catch (e) { bench.quiet = false; bench.ok(false, `page write ${ms} ms: ${e.message}`); }
			if (last) { last.bench.checks.push(...bench.checks); } else last = x;
		}
		return last;
	},
	// Three starts, then the button: the disk with the logs of the earlier ones
	async E() {
		const x = start('emu-ipod'), { car, bench, chip } = x;
		const logs = [];
		for (let run = 0; run < 3; run++) {
			const host = x.host = run ? new Host(chip) : x.host;
			car.h = host;
			await bench.play((async () => {
				await upToConnect({ chip, host });
				await ipodSession(car);
				for (let i = 0; i < (run === 1 ? 60 : 5); i++) { await car.iap(4, 0, 0x20, 0, 0, 0, 1); await host.sleep(9); await car.message(); }
				host.pipes.get(car.iso.ep | 0x80).active = false;
				chip.setSlow(20);
				await host.sleep(2500); // the rest of the log goes to the flash
			})());
			logs.push(bench.log); bench.log = ''; bench.logAt = 8;
			host.power = false; host.gen = (function* () { for (;;) yield 1e12; })();
			chip.setSlow(1);
			chip.sram.fill(0x5a, 0, 0x41f00);
			chip.boot(); // power off and on, the flash remains
		}
		const host = x.host = new Host(chip);
		car.h = host;
		let image;
		await bench.play((async () => {
			await upToConnect({ chip, host }, 4.9);
			chip.setSlow(20);
			chip.button = true;
			await host.sleep(3400);
			chip.button = false;
			chip.setSlow(1);
			await host.waitFor('connect');
			await car.enumerate();
			car.ok(car.device[8] === 0x8a && car.device[9] === 0x2e, `button held for 3 s: disk, ${car.strings.join(' | ')}`);
			await host.request(0xa1, 0xfe, 0, 0, 1);
			host.open(3, 'bulk', 64); host.open(0x83, 'bulk', 64);
			const inq = await car.scsi([0x12, 0, 0, 0, 36, 0], 36);
			car.ok(!inq.error && inq.status === 0 && inq.data.length === 36, `INQUIRY: ${String.fromCharCode(...(inq.data ?? []).slice(8))}${inq.error ?? ''}`);
			const tur = await car.scsi([0, 0, 0, 0, 0, 0], 0);
			car.ok(tur.status === 0, `TEST UNIT READY: ${tur.error ?? tur.status}`);
			const cap = await car.scsi([0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0], 8), cv = cap.data && new DataView(cap.data.buffer);
			car.ok(cv?.getUint32(0) === 1023 && cv.getUint32(4) === 512, `READ CAPACITY: last sector ${cv?.getUint32(0)}, ${cv?.getUint32(4)} bytes`);
			const ms = await car.scsi([0x1a, 0, 0x3f, 0, 192, 0], 192);
			car.ok(!ms.error, `MODE SENSE: status ${ms.status}, ${ms.data?.length} bytes${ms.stalled ? ', stalled' : ''} ${ms.error ?? ''}`);
			const odd = await car.scsi([0x23, 0, 0, 0, 0, 0, 0, 0, 252, 0], 252); // READ FORMAT CAPACITIES, Windows asks
			car.ok(!odd.error, `READ FORMAT CAPACITIES: status ${odd.status}${odd.stalled ? ', stalled' : ''} ${odd.error ?? ''}`);
			image = new Uint8Array(1024 * 512);
			for (let lba = 0; lba < 1024; lba += 128) {
				const r = await car.scsi([0x28, 0, 0, 0, lba >> 8, lba & 0xff, 0, 0, 128, 0], 128 * 512);
				if (r.error || r.status || r.data.length !== 65536) { car.ok(false, `READ(10) at ${lba}: ${r.error ?? r.status} ${r.data?.length}`); return; }
				image.set(r.data, lba * 512);
			}
			car.ok(true, 'all 1024 sectors read, 128 at a time');
			chip.setSlow(20);
			chip.button = true; await host.sleep(3400); chip.button = false;
			chip.setSlow(1);
			await host.waitFor('connect');
			await ipodSession(car);
			await host.sleep(100);
			car.ok(car.device[8] === 0xac && !car.iso.missed.length, 'button held again: an iPod with sound');
		})(), 120000);
		fs.writeFileSync(new URL('disk.img', import.meta.url), image);
		const files = fat12(image, car);
		car.ok(files.map((f) => f.name).join(' ') === 'CONFIG.TXT LOG1.TXT LOG2.TXT LOG3.TXT', `files: ${files.map((f) => `${f.name} (${f.data.length})`).join(', ')}`);
		for (let i = 1; i <= 3; i++) {
			const text = Buffer.from(files[i]?.data ?? []).toString('latin1').replace(/\r/g, ''), want = logs[3 - i];
			car.ok(text === want, `LOG${i}.TXT is, byte by byte, what start ${4 - i} logged (${text.length} characters, ${text.split('\n').length - 1} lines)${text === want ? '' : `, it differs from character ${[...want].findIndex((c, k) => c !== text[k])}, expected ${want.length}`}`);
		}
		return x;
	},
	// The worst moment: core 1 stopped for a flash page, a control transfer waits to be handled,
	// and the packet of sound ends just between the handler of iso.c and that of TinyUSB.
	// The time the flash needs is chosen for that, within what its datasheet allows (0.4-3 ms).
	async H() {
		const x = start('emu-ipod', { hostOptions: { nextFrame: false } }), { car, host, bench, chip } = x, usb = chip.usb;
		const h = bench.sym.list.find((s) => s.name === 'handler' && s.at >= 0x20000000).at, tiny = bench.sym.get('dcd_rp2040_irq');
		let isoEnd = 0, late = 0, sweep = 0, tries = 0, between = 0, entered = 0, lockEnd = 0, on = true;
		const done = usb.inDone.bind(usb);
		usb.inDone = (ok) => { if (usb.flight?.ep === 1) { isoEnd = chip.now; if (entered && chip.now - entered < 3000) { between++; bench.lastGap = chip.now - entered; } } done(ok); };
		await bench.play((async () => {
			await upToConnect(x);
			const p = await ipodSession(car, false);
			chip.hooks = new Map([
				[h, (c) => { if (lockEnd && c.time > lockEnd) { if (c.time - lockEnd < 300e3) late = c.time - lockEnd; lockEnd = 0; } entered = c.time; }],
				[tiny + 0x10, () => { entered = 0; }],
			]);
			const program = chip.chipFlash.deselect.bind(chip.chipFlash);
			chip.chipFlash.deselect = () => {
				const isPage = chip.chipFlash.buf?.[0] === 2;
				program();
				if (!isPage) return;
				lockEnd = chip.chipFlash.busyUntil;
				if (!late) return;
				let end = isoEnd + 1e6 - late - sweep;
				while (end < chip.now + 0.4e6) end += 1e6;
				if (end - chip.now > 0.85e6) return; // the firmware stops writing during sound when it takes more than 1 ms
				chip.chipFlash.busyUntil = lockEnd = end; tries++; sweep = (sweep + 30) % 1200;
			};
			// something for the controller to do all the time, so that an interrupt is waiting when core 1 goes on
			const busy = (async () => { while (on) { await host.control(0x80, 6, 0x0100, 0, 18); await host.sleep(0.02); } })();
			for (let i = 0; i < 1500 && tries < 250; i++) { await car.iap(4, 0, 0x20, 0, 0, 0, 1); await host.sleep(2); await car.message(); }
			on = false; await busy;
			// The handler of softwire.c and flashsafe.c keep core 1 going during a flash page, so the moment is rare
			const caught = chip.sramView.getUint32(bench.sym.get('iso_caught') - 0x20000000, true);
			car.ok(tries >= 250 && between + caught > 0 && !p.missed.length, `${tries} flash pages ended just before a packet of sound did; ${between} times the packet ended less than 3 us after the first handler began, ${caught} times TinyUSB found it and was stopped, ${p.missed.length} frames lost`);
			checkSound(car, p);
		})(), 120000);
		return x;
	},
	// Does it get up again by itself after a panic, and after core 1 hangs? What does the log say?
	async W() {
		const x = start('emu-ipod'), { bench, chip } = x, c1 = chip.cores[1];
		let host = x.host;
		const reboot = async (what, act, limit) => {
			const from = chip.now;
			try { await bench.play((async () => { await host.sleep(500); act(); await host.sleep(limit); })(), limit + 2000); } catch (e) {
				if (!/^REBOOT/.test(e.message)) throw e;
				const reason = chip.rebooted, text = e.message.split('\n')[0];
				host.gen = (function* () { for (;;) yield 1e12; })();
				bench.log = ''; bench.logAt = 8;
				chip.sram.fill(0x5a, 0, 0x41f00);
				chip.boot(reason);
				host = x.host = new Host(chip);
				await bench.play(host.sleep(400));
				car(true, `${what}: ${text.replace(/ at .* ms/, '')}, ${((chip.now - from) / 1e6 - 900).toFixed(0)} ms later; then the log says: ${bench.log.split('\n')[1]?.slice(10)}`);
				return bench.log;
			}
			car(false, `${what}: no restart`);
			return '';
		};
		const car = (c, t) => bench.ok(c, t);
		const panic = () => { c1.wake(); c1.registers[15] = bench.sym.get('app_panic'); c1.registers[14] = bench.sym.get('usb_work') | 1; };
		const hang = () => { chip.sramView.setUint16(0x41000, 0xe7fe, true); c1.wake(); c1.PM = true; c1.registers[15] = 0x20041000; };
		chip.setSlow(20);
		car(/restarted by the watchdog/.test(await reboot('core 1 hangs', hang, 10000)), 'the watchdog brings it back, and the log says so');
		car(/crashed at .* on core 1/.test(await reboot('panic on core 1', panic, 1000)), 'the place of the panic is in the log');
		car(/restarted by the watchdog/.test(await reboot('core 1 hangs, less than a minute after a panic', hang, 10000)), 'the log tells this one from the panic before');
		x.expected = /crashed at|restarted by/;
		return x;
	},
	// ---- the single Pico

	// 30 seconds with hardly anything on the bus, twice; then the button, the disk, and back
	async P() {
		const x = start('emu-blueme', { wire: true }), { bench, chip } = x, logs = [];
		let host = x.host;
		const usb = () => chip.usb.addr & 0x7f;
		for (let run = 0; run < 2; run++) {
			await bench.play((async () => {
				await host.connect();
				bench.ok(usb() === 127, `start ${run + 1}: address register ${usb()} before the reset`);
				await host.busReset(15);
				await host.sleep(1);
				bench.ok(usb() === 127, `address register ${usb()} after a bus reset`);
				await host.sleep(1500); // only starts of frames
				chip.setSlow(20);
				host.running = false; // and then nothing at all
				await host.sleep(run ? 3000 : 28000);
				chip.setSlow(1);
				host.running = true;
				await host.sleep(5);
				await host.busReset(15);
				await host.sleep(20);
				bench.ok(usb() === 127, `address register ${usb()} after another one`);
				chip.setSlow(20); host.running = false; await host.sleep(1600); chip.setSlow(1); // log to the flash
			})(), 60000);
			bench.say(`        ${(chip.now / 1e9).toFixed(1)} s, ${chip.chipFlash.programs} log pages written, frames heard ${softStats(x).packets} of ${host.frame}`);
			bench.ok(softStats(x).packets >= host.frame - 3 && !softStats(x).bad, 'the software has heard the starts of frames');
			logs.push(bench.log); bench.log = ''; bench.logAt = 8;
			host.gen = (function* () { for (;;) yield 1e12; })();
			chip.sram.fill(0x5a, 0, 0x41f00); chip.boot(); host = x.host = new WireHost(chip);
		}
		const car = new Car(bench, host);
		await bench.play((async () => {
			await host.connect(); await host.busReset(15); await host.sleep(30);
			const press = async () => { chip.setSlow(20); host.running = false; const gone = host.waitFor('disconnect'); chip.button = true; await host.sleep(3400); chip.button = false; await gone; await host.sleep(300); chip.setSlow(1); };
			await press();
			const image = await readDisk(car, 'button held: disk');
			fs.writeFileSync(new URL('disk-blueme.img', import.meta.url), image);
			const files = fat12(image, car);
			for (let i = 1; i <= 2; i++) {
				const text = Buffer.from(files[i]?.data ?? []).toString('latin1').replace(/\r/g, '');
				car.ok(text === logs[2 - i], `LOG${i}.TXT is, byte by byte, what start ${3 - i} logged (${text.length} characters)`);
			}
			await press();
			const hub = new Hub(bench, host);
			await hub.start();
			car.ok(await hub.plugged(1), 'button held again: the hub is back, and the adapter in it');
		})(), 120000);
		return x;
	},
	// The whole thing on the lines, bit by bit. The car connects once, when the iPod appears
	async U() {
		const x = single(), { bench, host } = x;
		await bench.play((async () => {
			for (let round = 1; round <= 2; round++) {
				bench.tell(`        ---- round ${round}${round > 1 ? ', after a bus reset in the middle of the sound' : ''}`);
				const car = new Owner(bench, host);
				await car.start();
				if (!await car.until(() => car.state === 'playing' || car.failures, 20000, 'connected')) return;
				bench.sure(car.state === 'playing' && car.arrivals === 1, `connected at the first arrival of the iPod (${car.arrivals})`);
				await host.sleep(1500);
				listen(x, car);
				bench.sure(!car.adapter, 'the adapter has gone');
				car.stop();
			}
			// reset while the car is connecting
			for (const ms of [30, 400, 900]) {
				let car = new Owner(bench, host);
				await car.start();
				await car.until(() => car.arrivals, 20000, 'iPod');
				await host.sleep(ms);
				car.stop();
				bench.tell(`        ---- bus reset ${ms} ms after the iPod has come (${car.state})`);
				await host.busReset(20, true);
				car = new Owner(bench, host);
				await car.start();
				await car.until(() => car.state === 'playing' || car.failures, 20000, 'connected');
				bench.sure(car.state === 'playing' && car.arrivals === 1, 'and afterwards connected at the first arrival');
				await host.sleep(300);
				bench.sure(!car.iso.missed.length, 'no frame lost');
				car.stop();
			}
		})(), 120000);
		return x;
	},
	// The car misses the first arrival; later it stops fetching sound and does not say so
	async V() {
		const x = single({ between: +(process.env.BETWEEN ?? 150) }), { bench, host } = x;
		await bench.play((async () => {
			const car = new Owner(bench, host, { ignore: 1 });
			await car.start();
			await car.until(() => car.state === 'playing' || car.failures, 40000, 'connected');
			bench.sure(car.state === 'playing' && car.arrivals === 2, `first arrival ignored, connected at arrival ${car.arrivals}`);
			await host.sleep(1000);
			listen(x, car);
			const t = host.now;
			car.iso.active = false; car.state = 'deaf'; car.arrivals = 0;
			bench.tell(`        car ${(t / 1e6).toFixed(0)} ms: stops fetching sound, silently`);
			await car.until(() => car.state === 'playing' || car.failures, 40000, 'connected again');
			bench.sure(car.state === 'playing' && car.arrivals === 1, `sound given up, connected again ${((host.now - t) / 1e9).toFixed(1)} s later`);
			await host.sleep(1000);
			listen(x, car);
			car.stop();
		})(), 120000);
		return x;
	},
	// No iPod without a phone. This one comes after 6 s, goes after 14 s, is back after 20 s (FAKE_PHONE in tone.c)
	async N() {
		const x = single({ between: +(process.env.BETWEEN ?? 150) }, 'emu-phone'), { bench, host } = x, at = () => host.now / 1e9;
		await bench.play((async () => {
			const car = new Owner(bench, host);
			await car.start();
			await car.until(() => car.hub, 5000, 'hub');
			while (at() < 5.9) { await host.sleep(20); if (car.arrivals || car.adapter) break; }
			bench.sure(!car.arrivals && !car.adapter && !!car.hub, `no phone for ${at().toFixed(1)} s: the car sees the hub and nothing else`);
			await car.until(() => car.state === 'playing' || car.failures, 4000, 'connected');
			bench.sure(car.state === 'playing' && car.arrivals === 1, `phone after 6 s: connected at ${at().toFixed(1)} s, arrival ${car.arrivals}`);
			while (at() < 13.8) await host.sleep(50);
			listen(x, car);
			await car.until(() => !car.ipod, 2000, 'iPod gone');
			bench.sure(at() > 13.9 && at() < 14.6, `phone gone after 14 s: iPod gone at ${at().toFixed(1)} s`);
			while (at() < 19.9) { await host.sleep(20); if (car.arrivals > 1) break; }
			bench.sure(car.arrivals === 1 && !car.adapter, `until ${at().toFixed(1)} s no iPod and no adapter`);
			await car.until(() => car.state === 'playing' || car.failures, 4000, 'connected again');
			bench.sure(car.state === 'playing' && car.arrivals === 2, `phone back after 20 s: connected at ${at().toFixed(1)} s`);
			await host.sleep(1000);
			listen(x, car);
			car.stop();
		})(), 60000);
		return x;
	},
	// How close does it get while the car keeps asking the adapter and the sound is running?
	async Q() {
		let last;
		for (const page of (process.env.PAGE ?? '0.4,1.3').split(',')) for (const between of (process.env.BETWEEN ?? '5,17,40').split(',')) {
			const x = single({ between: +between }), { bench, host, chip } = x, c1 = chip.cores[1];
			chip.chipFlash.pageNs = page * 1e6;
			let wire = 0, all = 0, was = false, with_ = null, without = null;
			await bench.play((async () => {
				const car = new Owner(bench, host);
				bench.quiet = true;
				await car.start();
				await car.until(() => car.iso, 20000, 'sound');
				const p = car.iso, t = host.now;
				chip.probe = (c, t0) => { if (c === c1) { all += c.time - t0; if (c.IPSR === 23 || was) wire += c.time - t0; was = c.IPSR === 23; } };
				await car.until(() => !car.adapter || host.now - t > 4e9, 6000, 'adapter gone');
				with_ = { ms: (host.now - t) / 1e6, reserve: chip.usb.isoReserve / 1000, wire: 100 * wire / all, missed: p.missed.length };
				chip.usb.isoReserve = 1e9; wire = all = 0;
				await host.sleep(1500);
				without = { ms: 1500, reserve: chip.usb.isoReserve / 1000, wire: 100 * wire / all, missed: p.missed.length - with_.missed };
				chip.probe = undefined;
				bench.quiet = false;
				const show = (v) => `${v.ms.toFixed(0)} ms, smallest reserve ${v.reserve.toFixed(0)} us, ${v.missed} frames lost, wire interrupt ${v.wire.toFixed(0)} % of core 1`;
				bench.ok(!p.missed.length && car.state === 'playing', `page ${page} ms, ${between} bits between transactions: from the first packet until the adapter has gone ${show(with_)}; after that ${show(without)}; ${chip.chipFlash.programs} pages, late polls ${softStats(x).slow}`);
				car.stop();
			})(), 60000);
			if (last) { last.bench.checks.push(...bench.checks); last.chip.world.problems.push(...chip.world.problems); last.host.problems.push(...host.problems); last.host.silent.push(...host.silent); } else last = x;
		}
		return last;
	},
	async S() { // suspend, resume without a reset
		const x = start('emu-ipod');
		await x.bench.play((async () => {
			const { car, host } = x;
			await upToConnect(x);
			const p = await ipodSession(car, false);
			p.active = false;
			await host.suspend(20);
			car.messages = [];
			await car.iap(0, 0xf, 4);
			const m = await car.message(1000);
			car.ok(m, `after 20 ms of suspend the iPod still answers: ${m ? hx(m) : 'nothing within 1 s'}`);
		})());
		return x;
	},
};
function single(hostOptions = {}, program = 'emu-blueme') { return start(program, { wire: true, hostOptions: { seed: +(process.env.SEED ?? 1), between: +(process.env.BETWEEN ?? 17), ...hostOptions } }); }
function listen(x, car) {
	const p = car.iso, s = softStats(x), h = x.host.stats;
	x.bench.ok(!p.missed.length && car.state === 'playing', `${p.packets.length} ms of sound, ${p.missed.length} frames without an answer, reserve ${reserve(x)}`);
	checkSound(car.ipod, p);
	x.bench.say(`        polls answered too late or not at all: ${s.slow} + ${s.lost} + ${s.bad} of ${s.tokens}; answers after ${h.latency.map((v) => v.toFixed(1)).join(' to ')} bit times`);
}
function softStats(x) {
	const at = x.bench.sym.get('softwire_stats') - 0x20000000;
	return Object.fromEntries(['packets', 'tokens', 'answers', 'naks', 'acks', 'lost', 'bad', 'slow'].map((k, i) => [k, x.chip.sramView.getUint32(at + 4 * i, true)]));
}
async function readDisk(car, what, sectors = 1024) {
	const host = car.h;
	await car.enumerate();
	car.ok(car.device[8] === 0x8a && car.device[9] === 0x2e, `${what}, ${car.strings.join(' | ')}`);
	host.open(3, 'bulk', 64); host.open(0x83, 'bulk', 64);
	const inq = await car.scsi([0x12, 0, 0, 0, 36, 0], 36);
	car.ok(!inq.error && inq.data.length === 36, `INQUIRY ${inq.error ?? 'answered'}`);
	const image = new Uint8Array(sectors * 512);
	for (let lba = 0; lba < sectors; lba += 16) {
		const r = await car.scsi([0x28, 0, 0, 0, lba >> 8, lba & 0xff, 0, 0, 16, 0], 8192);
		if (r.error || r.status || r.data.length !== 8192) { car.ok(false, `READ(10) at ${lba}: ${r.error ?? r.status}`); break; }
		image.set(r.data, lba * 512);
	}
	return image;
}
function fat12(d, car) {
	const v = new DataView(d.buffer), bps = v.getUint16(11, true), spc = d[13], res = v.getUint16(14, true), nf = d[16], roots = v.getUint16(17, true), spf = v.getUint16(22, true);
	const fat = res * bps, root = fat + nf * spf * bps, data = root + roots * 32, out = [], used = new Set();
	car.ok(d[510] === 0x55 && d[511] === 0xaa && bps === 512 && spc === 1, `boot sector: ${bps} bytes, ${v.getUint16(19, true)} sectors, FAT of ${spf}, ${roots} root entries`);
	const next = (c) => { const x = v.getUint16(fat + (c * 3 >> 1), true); return c & 1 ? x >> 4 : x & 0xfff; };
	for (let i = 0; i < roots; i++) {
		const e = root + i * 32;
		if (!d[e]) break;
		if (d[e + 11] & 8) continue;
		const n = String.fromCharCode(...d.slice(e, e + 11)), size = v.getUint32(e + 28, true), b = [];
		let c = v.getUint16(e + 26, true);
		while (c >= 2 && c < 0xff0) { if (used.has(c)) { car.ok(false, `cluster ${c} used twice`); break; } used.add(c); b.push(...d.slice(data + (c - 2) * 512, data + (c - 1) * 512)); c = next(c); }
		if (b.length !== Math.ceil(size / 512) * 512) car.ok(false, `${n}: chain of ${b.length} bytes for a size of ${size}`);
		out.push({ name: `${n.slice(0, 8).trim()}.${n.slice(8)}`, data: b.slice(0, size) });
	}
	return out;
}
function verdictOf(x, name) { x.bench.say(`        -- ${name}`); return verdict(x); }

// Up to the moment the car wants to connect, the dull seconds at 1/20 of the speed
async function upToConnect(x, seconds = 4.9) {
	const { chip, host } = x;
	chip.setSlow(20);
	await host.sleep(seconds * 1000);
	chip.setSlow(1);
	// The firmware has timed its flash writes with a CPU 20 times too slow, and would not write during sound
	if (last?.sym.has('audio_stats')) chip.sramView.setUint32(last.sym.get('audio_stats') - 0x20000000 + 64, 0, true);
	await host.connect();
}
async function ipodSession(car, quiet = true) {
	const q = car.b.quiet; car.b.quiet = quiet && !process.env.VERBOSE;
	await car.enumerate('ipod');
	await car.ipodAttach();
	await car.h.request(0x01, 0x0b, 0, car.as);
	const r = await car.handshake();
	car.ok(r.ok, 'handshake');
	const p = await car.startAudio();
	car.b.quiet = q;
	return p;
}
function reserve(x) { return `${(x.chip.usb.isoReserve / 1000).toFixed(0)} us`; }

async function handshakeChecks(car) {
	const r = await car.handshake();
	car.ok(r.ok, `iAP handshake ${r.ok ? 'done' : 'NOT done'} at the first attempt, ${r.ms.toFixed(0)} ms`);
	car.ok(car.rate === undefined || car.rate === 44100, `sample rate announced: ${car.rate ?? 'none yet'}`);
	return r;
}

let failed = 0;
for (const name of wanted.length ? wanted : Object.keys(all)) {
	console.log(`\n================ ${name} ================`);
	const t = Date.now();
	let n;
	try {
		const x = await all[name]();
		n = verdict(x);
		console.log(`${name}: ${n ? n + ' CHECKS FAILED' : 'passed'} (${(x.chip.now / 1e9).toFixed(1)} s simulated in ${((Date.now() - t) / 1000).toFixed(0)} s)`);
	} catch (e) { n = 1; console.log(`FAILED  ${e.stack ?? e}`); if (last) { console.log('--- last events\n' + last.trail.slice(-40).join('\n') + '\n--- log\n' + last.log.split('\n').slice(-25).join('\n')); } }
	failed += n;
}
process.exit(failed ? 1 : 0);
void fs; void hx; void eq;
