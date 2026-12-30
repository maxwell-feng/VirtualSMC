#!/usr/bin/env node
// Local reference/mock test for Hi10 Max ALS logic.
// Independent implementation in JavaScript (for local Windows runs where no C++
// compiler is installed). It reads the same fixture CSVs as als_regs_test.cpp.
//
// Usage: node als_reference_test.mjs [rounds]

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const fixtureDir = __dirname;
let checks = 0;
let fails = 0;
const failMsgs = [];

function check(cond, label) {
  checks++;
  if (!cond) {
    fails++;
    failMsgs.push(label);
  }
}
function eq(actual, expected, label) {
  checks++;
  if (actual !== expected) {
    fails++;
    failMsgs.push(`${label}: got ${actual} expected ${expected}`);
  }
}

// ---------------------------------------------------------------------------
// Linux cm32181 / stk3310 conversion formulas (reference implementation)
// ---------------------------------------------------------------------------
const CM_IT_BITS = {
  cm3218: { values: { 0: 100000, 1: 200000, 2: 400000, 3: 800000 } },
  cm32181: { values: { 0: 100000, 1: 200000, 2: 400000, 3: 800000, 8: 50000, 12: 25000 } },
};

function cmItFromCmd(id, cmd) {
  const bits = (cmd >> 6) & 0xf;
  const table = id === 0x18 ? CM_IT_BITS.cm3218.values : CM_IT_BITS.cm32181.values;
  return table[bits] ?? null;
}

function cm32181Lux(lpb, baseIt, itUs, raw, calib) {
  let v = Math.floor(lpb * baseIt / itUs);
  v = Math.floor(v * raw * calib / 100000 / 100000);
  return Math.min(v, 65535);
}

const STK_SCALE = [6400000, 1600000, 400000, 100000];
const STK_IT = [185, 370, 741, 1480, 2960, 5920, 11840, 23680,
  47360, 94720, 189440, 378880, 757760, 1515520, 3031040, 6062080];

function stk3310Lux(raw, gainIdx, itIdx) {
  let v = Math.floor(raw * STK_SCALE[gainIdx & 3] * STK_IT[0] / STK_IT[itIdx & 15]);
  v = Math.floor(v / 1000000);
  return Math.min(v, 65535);
}

function smcRoomLux(lux) {
  return (lux << 14) >>> 0;
}

// ---------------------------------------------------------------------------
// Mock CM3218x device + driver model
// ---------------------------------------------------------------------------
class CmMock {
  constructor() {
    this.idLo = 0x18;
    this.idHi = 0x00;
    this.regs = [0, 0, 0, 0];
    this.als = 0;
    this.nack = false;
    this.notReady = false;
    this.writeResult = 'ok';
    this.alsReadFails = false;
    this.overrideCmdReadback = false;
    this.cmdReadback = 0;
    this.writes = 0;
    this.writeLog = [];
  }
  writeRead(addr, w, rlen) {
    if (this.notReady) return 'busNotReady';
    if (addr !== 0x10 || this.nack) return 'noResponse';
    const reg = w[0];
    if (reg === 0x07) return { ok: true, data: Uint8Array.from([this.idLo, this.idHi]) };
    if (reg === 0x04) {
      if (this.alsReadFails) return 'noResponse';
      return { ok: true, data: Uint8Array.from([this.als & 0xff, (this.als >> 8) & 0xff]) };
    }
    if (reg <= 0x03) {
      const v = reg === 0 && this.overrideCmdReadback ? this.cmdReadback : this.regs[reg];
      return { ok: true, data: Uint8Array.from([v & 0xff, (v >> 8) & 0xff]) };
    }
    return 'noResponse';
  }
  write(addr, data) {
    if (this.notReady) return 'busNotReady';
    if (addr !== 0x10 || this.nack) return 'noResponse';
    if (this.writeResult !== 'ok') return this.writeResult;
    if (data.length !== 3 || data[0] > 3) return 'noResponse';
    const reg = data[0];
    const v = data[1] | (data[2] << 8);
    this.regs[reg] = v;
    this.writes++;
    this.writeLog.push([reg, v]);
    return 'ok';
  }
}

class CmDriver {
  constructor(mock, addr = 0x10) {
    this.mock = mock;
    this.addr = addr;
    this.id = 0;
    this.confRegs = [0x0800, 0, 0, 0];
    this.confBitmap = 0x01;
    this.luxPerBit = 500;
    this.calibScale = 100000;
    this.baseItUs = 800000;
    this.cpm1Calib = false;
    this.activeCmd = 0x0800;
    this.activeItUs = 100000;
    this.ready = false;
    this.lastStatus = 'ok';
  }
  probe() {
    this.ready = false;
    const res = this.mock.writeRead(this.addr, [0x07], 2);
    if (!res.ok) {
      this.lastStatus = res;
      return false;
    }
    const low = res.data[0];
    if (![0x18, 0x81, 0x82, 0x83].includes(low)) {
      this.id = low;
      this.lastStatus = 'idMismatch';
      return false;
    }
    this.id = low;
    this.confRegs = [0x0800, 0, 0, 0];
    this.confBitmap = 0x01;
    this.luxPerBit = 500;
    this.calibScale = 100000;
    this.baseItUs = 800000;
    this.cpm1Calib = false;
    this.lastStatus = 'ok';
    return true;
  }
  applyCPM0(values) {
    if (!values || values.length <= 3) return false;
    const n = Math.min(values.length - 3, 4);
    const bitmap = values[2] & ((1 << n) - 1);
    for (let i = 0; i < n; i++) if (bitmap & (1 << i)) this.confRegs[i] = values[3 + i] & 0xffff;
    this.confBitmap = bitmap;
    return true;
  }
  applyCPM1(values) {
    if (!values || values.length !== 3) return false;
    this.luxPerBit = Math.min(values[0], 10000000);
    const cal = Math.min(values[1], 10000000);
    if (cal === 100000) {
      this.calibScale = 100000;
      this.cpm1Calib = false;
      return true;
    }
    this.calibScale = cal;
    this.cpm1Calib = true;
    return true;
  }
  start() {
    this.ready = false;
    const intendedIt = cmItFromCmd(this.id, this.confRegs[0]);
    if (intendedIt === null) {
      this.lastStatus = 'invalidConfig';
      return false;
    }
    for (let i = 0; i < 4; i++) {
      if (!(this.confBitmap & (1 << i))) continue;
      const res = this.mock.write(this.addr, [i, this.confRegs[i] & 0xff, (this.confRegs[i] >> 8) & 0xff]);
      if (res !== 'ok') {
        this.lastStatus = res;
        return false;
      }
    }
    const rb = this.mock.writeRead(this.addr, [0x00], 2);
    if (!rb.ok) {
      this.lastStatus = rb;
      return false;
    }
    this.activeCmd = rb.data[0] | (rb.data[1] << 8);
    const activeIt = cmItFromCmd(this.id, this.activeCmd);
    if (activeIt === null) {
      this.lastStatus = 'invalidConfig';
      return false;
    }
    this.activeItUs = activeIt;
    if (this.cpm1Calib) this.baseItUs = this.activeItUs;
    this.ready = true;
    return true;
  }
  read() {
    if (!this.ready) {
      this.lastStatus = 'invalidConfig';
      return null;
    }
    const res = this.mock.writeRead(this.addr, [0x04], 2);
    if (!res.ok) {
      this.lastStatus = res;
      return null;
    }
    const raw = res.data[0] | (res.data[1] << 8);
    const lux = cm32181Lux(this.luxPerBit, this.baseItUs, this.activeItUs, raw, this.calibScale);
    return { raw, lux };
  }
}

// ---------------------------------------------------------------------------
// Mock STK3311 device + driver model
// ---------------------------------------------------------------------------
const STK_GOOD_IDS = [0x31, 0x13, 0x1d, 0x15, 0x1e, 0x12, 0x5e, 0x51, 0x5f, 0x95];

class StkMock {
  constructor() {
    this.id = 0x1d;
    this.state = 0;
    this.alsCtrl = 0;
    this.als = 0;
    this.nack = false;
    this.notReady = false;
    this.writeResult = 'ok';
    this.alsReadFails = false;
    this.failAlsCtrlRead = false;
    this.overrideStateReadback = false;
    this.stateReadbackOverride = 0;
    this.writes = 0;
  }
  writeRead(addr, w) {
    if (this.notReady) return 'busNotReady';
    if (addr !== 0x48 || this.nack) return 'noResponse';
    const reg = w[0];
    if (reg === 0x3e) return { ok: true, data: Uint8Array.from([this.id]) };
    if (reg === 0x00) {
      const v = this.overrideStateReadback && this.writes > 0 ? this.stateReadbackOverride : this.state;
      return { ok: true, data: Uint8Array.from([v]) };
    }
    if (reg === 0x02) {
      if (this.failAlsCtrlRead) return 'noResponse';
      return { ok: true, data: Uint8Array.from([this.alsCtrl]) };
    }
    if (reg === 0x13) {
      if (this.alsReadFails) return 'noResponse';
      return { ok: true, data: Uint8Array.from([(this.als >> 8) & 0xff, this.als & 0xff]) };
    }
    return 'noResponse';
  }
  write(addr, data) {
    if (this.notReady) return 'busNotReady';
    if (addr !== 0x48 || this.nack) return 'noResponse';
    if (this.writeResult !== 'ok') return this.writeResult;
    if (data.length !== 2 || data[0] !== 0x00) return 'noResponse';
    this.state = data[1];
    this.writes++;
    return 'ok';
  }
}

class StkDriver {
  constructor(mock, addr = 0x48) {
    this.mock = mock;
    this.addr = addr;
    this.id = 0;
    this.state = 0;
    this.alsCtrl = 0;
    this.gainIdx = 0;
    this.itIdx = 0;
    this.ready = false;
    this.lastStatus = 'ok';
  }
  probe() {
    this.ready = false;
    const res = this.mock.writeRead(this.addr, [0x3e]);
    if (!res.ok) {
      this.lastStatus = res;
      return false;
    }
    this.id = res.data[0];
    if (!STK_GOOD_IDS.includes(this.id)) {
      this.lastStatus = 'idMismatch';
      return false;
    }
    this.lastStatus = 'ok';
    return true;
  }
  start() {
    this.ready = false;
    const old = this.mock.writeRead(this.addr, [0x00]);
    if (!old.ok) {
      this.lastStatus = old;
      return false;
    }
    const newState = ((old.data[0] & ~0x07) | 0x03) & 0xff;
    const wr = this.mock.write(this.addr, [0x00, newState]);
    if (wr !== 'ok') {
      this.lastStatus = wr;
      return false;
    }
    const rb = this.mock.writeRead(this.addr, [0x00]);
    if (!rb.ok) {
      this.lastStatus = rb;
      return false;
    }
    this.state = rb.data[0];
    if ((this.state & 0x07) !== 0x03) {
      this.lastStatus = 'invalidConfig';
      return false;
    }
    const ctrl = this.mock.writeRead(this.addr, [0x02]);
    if (!ctrl.ok) {
      this.lastStatus = ctrl;
      return false;
    }
    this.alsCtrl = ctrl.data[0];
    this.gainIdx = (this.alsCtrl >> 4) & 0x03;
    this.itIdx = this.alsCtrl & 0x0f;
    this.ready = true;
    return true;
  }
  read() {
    if (!this.ready) {
      this.lastStatus = 'invalidConfig';
      return null;
    }
    const res = this.mock.writeRead(this.addr, [0x13]);
    if (!res.ok) {
      this.lastStatus = res;
      return null;
    }
    const raw = (res.data[0] << 8) | res.data[1];
    return { raw, lux: stk3310Lux(raw, this.gainIdx, this.itIdx) };
  }
}

// ---------------------------------------------------------------------------
// Fixtures + tests
// ---------------------------------------------------------------------------
function readCsv(file) {
  const rows = [];
  for (const rawLine of fs.readFileSync(path.join(fixtureDir, file), 'utf8').split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line || line.startsWith('#')) continue;
    rows.push(line.split(','));
  }
  return rows;
}

function runRound(round) {
  const beforeChecks = checks;
  const beforeFails = fails;

  // Fixture-based lux conversion tests
  const cmRows = readCsv('cm_lux_fixtures.csv');
  check(cmRows.length >= 14, 'cm fixture row count');
  for (const r of cmRows) {
    const [chip, itUs, baseItUs, lpb, calib, raw, expected] = r.map((x) => Number(x));
    eq(cm32181Lux(lpb, baseItUs, itUs, raw, calib), expected, `cm fixture ${r[7]}`);
  }
  const stkRows = readCsv('stk_lux_fixtures.csv');
  check(stkRows.length >= 15, 'stk fixture row count');
  for (const r of stkRows) {
    const [gain, itIdx, raw, expected] = r.map((x) => Number(x));
    eq(stk3310Lux(raw, gain, itIdx), expected, `stk fixture ${r[4]}`);
  }

  // CM IDs / no writes before ID match
  for (const id of [0x18, 0x81, 0x82, 0x83]) {
    const m = new CmMock();
    m.idLo = id;
    const d = new CmDriver(m);
    check(d.probe(), `cm probe ${id}`);
    check(m.writes === 0, `cm probe ${id} no writes`);
  }
  for (const id of [0x00, 0x17, 0x19, 0x80, 0x84, 0xff]) {
    const m = new CmMock();
    m.idLo = id;
    const d = new CmDriver(m);
    check(!d.probe(), `cm reject ${id}`);
    check(d.lastStatus === 'idMismatch', `cm reject status ${id}`);
    check(m.writes === 0, `cm reject no writes ${id}`);
  }
  {
    const m = new CmMock();
    m.nack = true;
    const d = new CmDriver(m);
    check(!d.probe() && d.lastStatus === 'noResponse' && m.writes === 0, 'cm nack');
  }

  // CM default flow
  {
    const m = new CmMock();
    m.als = 7500;
    const d = new CmDriver(m);
    check(d.probe() && d.start(), 'cm default start');
    eq(d.activeCmd, 0x0800, 'cm default cmd');
    eq(d.activeItUs, 100000, 'cm default it');
    eq(m.regs[0], 0x0800, 'cm cmd written');
    const r = d.read();
    check(r && r.raw === 7500 && r.lux === 300, 'cm default read 300 lux');
    m.als = 65535;
    eq(d.read().lux, 2621, 'cm default clamp 2621');
  }
  // CM CPM case A
  {
    const m = new CmMock();
    m.als = 5000;
    const d = new CmDriver(m);
    check(d.probe(), 'cm cpmA probe');
    check(d.applyCPM0([0x7db5, 0, 0x01, 0x0880, 0, 0, 0]), 'cm cpmA cpm0');
    check(d.applyCPM1([1000, 100000, 100000]), 'cm cpmA cpm1');
    check(d.start(), 'cm cpmA start');
    eq(d.activeItUs, 400000, 'cm cpmA it');
    eq(d.baseItUs, 800000, 'cm cpmA base');
    eq(d.read().lux, 100, 'cm cpmA lux');
  }
  // CM CPM case B (reg2 write + calib)
  {
    const m = new CmMock();
    m.als = 8000;
    const d = new CmDriver(m);
    check(d.probe(), 'cm cpmB probe');
    check(d.applyCPM0([0x7db5, 0, 0x05, 0x0880, 0, 0x1234, 0]), 'cm cpmB cpm0');
    check(d.applyCPM1([1000, 125000, 100000]), 'cm cpmB cpm1');
    check(d.start(), 'cm cpmB start');
    eq(m.regs[2], 0x1234, 'cm cpmB reg2');
    eq(m.writes, 2, 'cm cpmB write count');
    eq(d.baseItUs, 400000, 'cm cpmB base rebased');
    eq(d.read().lux, 100, 'cm cpmB lux');
  }
  // CM CPM shorter packages + bitmap mask + invalid config
  {
    const m = new CmMock();
    const d = new CmDriver(m);
    check(d.probe(), 'cm short probe');
    check(!d.applyCPM0([0x7db5, 0, 0xff]) && !d.applyCPM1([1, 2]), 'cm short ignored');
    eq(d.luxPerBit, 500, 'cm short lpb default');
    check(d.applyCPM0([0x7db5, 0, 0xff, 0x08c0, 0x2222]), 'cm masked cpm0');
    eq(d.confBitmap, 0x03, 'cm masked bitmap');
    check(d.start(), 'cm masked start');
    eq(m.regs[1], 0x2222, 'cm masked reg1');
    eq(m.writes, 2, 'cm masked writes');
  }
  {
    const m = new CmMock();
    const d = new CmDriver(m);
    check(d.probe(), 'cm invalid probe');
    check(d.applyCPM0([0x7db5, 0, 0x01, 0x0fc0, 0, 0, 0]), 'cm invalid cpm0');
    check(!d.start() && d.lastStatus === 'invalidConfig' && m.writes === 0, 'cm invalid no write');
  }
  // CM errors
  {
    const m = new CmMock();
    m.writeResult = 'noResponse';
    const d = new CmDriver(m);
    check(d.probe() && !d.start() && !d.ready && d.lastStatus === 'noResponse', 'cm write fail');
    check(d.read() === null && d.lastStatus === 'invalidConfig', 'cm read after failed start');
  }
  {
    const m = new CmMock();
    m.als = 7500;
    const d = new CmDriver(m);
    check(d.probe() && d.start(), 'cm readfail setup');
    m.alsReadFails = true;
    check(d.read() === null && d.lastStatus === 'noResponse', 'cm als read fail');
  }

  // STK IDs / no writes before match
  for (const id of STK_GOOD_IDS) {
    const m = new StkMock();
    m.id = id;
    const d = new StkDriver(m);
    check(d.probe() && d.id === id && m.writes === 0, `stk probe ${id}`);
  }
  for (const id of [0x00, 0x1c, 0x1f, 0x50, 0xff]) {
    const m = new StkMock();
    m.id = id;
    const d = new StkDriver(m);
    check(!d.probe() && d.lastStatus === 'idMismatch' && m.writes === 0, `stk reject ${id}`);
  }

  // STK flow
  {
    const m = new StkMock();
    m.state = 0x08;
    m.alsCtrl = 0x00;
    m.als = 100;
    const d = new StkDriver(m);
    check(d.probe() && d.start(), 'stk flow start');
    eq(m.writes, 1, 'stk flow writes');
    eq(m.state, 0x0b, 'stk flow preserves reserved bits');
    eq(d.state, 0x0b, 'stk flow readback');
    const r = d.read();
    check(r && r.raw === 100 && r.lux === 640, 'stk flow read');
    m.als = 0x1234;
    eq(d.read().raw, 0x1234, 'stk big-endian raw');
  }
  for (const [ctrl, gain, it, raw, expected] of [
    [0x10, 1, 0, 1000, 1600],
    [0x29, 2, 9, 24000, 18],
    [0x39, 3, 9, 65535, 12],
    [0x09, 0, 9, 24000, 300],
    [0x8d, 0, 13, 60000, 46],
  ]) {
    const m = new StkMock();
    m.alsCtrl = ctrl;
    m.als = raw;
    const d = new StkDriver(m);
    check(d.probe() && d.start(), `stk ctrl 0x${ctrl.toString(16)} start`);
    eq(d.gainIdx, gain, `stk ctrl 0x${ctrl.toString(16)} gain`);
    eq(d.itIdx, it, `stk ctrl 0x${ctrl.toString(16)} it`);
    eq(d.read().lux, expected, `stk ctrl 0x${ctrl.toString(16)} lux`);
  }
  // STK errors
  {
    const m = new StkMock();
    m.id = 0x77;
    const d = new StkDriver(m);
    check(!d.probe() && d.lastStatus === 'idMismatch' && m.writes === 0, 'stk unknown id');
  }
  {
    const m = new StkMock();
    m.writeResult = 'noResponse';
    const d = new StkDriver(m);
    check(d.probe() && !d.start() && d.lastStatus === 'noResponse', 'stk write fail');
  }
  {
    const m = new StkMock();
    m.overrideStateReadback = true;
    m.stateReadbackOverride = 0x01;
    const d = new StkDriver(m);
    check(d.probe() && !d.start() && d.lastStatus === 'invalidConfig', 'stk state readback mismatch');
  }
  {
    const m = new StkMock();
    m.failAlsCtrlRead = true;
    const d = new StkDriver(m);
    check(d.probe() && !d.start() && d.lastStatus === 'noResponse', 'stk alsctrl read fail');
  }

  // SMC ALV0 format fixture (from mac_smc_als_read.txt)
  {
    const lux = 300;
    eq(smcRoomLux(300), 0x004b0000, 'smc roomLux 300');
    eq(smcRoomLux(65535), 0x3fffc000, 'smc roomLux 65535');
    const bytes = [1, 1, (lux >> 8) & 0xff, lux & 0xff, 0, 0,
      (smcRoomLux(lux) >>> 24) & 0xff, (smcRoomLux(lux) >>> 16) & 0xff,
      (smcRoomLux(lux) >>> 8) & 0xff, smcRoomLux(lux) & 0xff];
    eq(bytes.join(','), '1,1,1,44,0,0,0,75,0,0', 'smc ALV0 300 lux bytes');
    eq(cm32181Lux(500, 800000, 100000, 7500, 100000), 300, 'cm 300 lux canary');
    eq(stk3310Lux(24000, 0, 9), 300, 'stk 300 lux canary');
  }

  console.log(`round ${round}: ${checks - beforeChecks} checks, ${fails - beforeFails} failures`);
}

const rounds = Math.max(1, Number(process.argv[2] || '1'));
for (let r = 1; r <= rounds; r++) runRound(r);
if (fails) {
  console.error(`FAILURES (${fails}/${checks}):`);
  for (const f of failMsgs.slice(0, 30)) console.error('  - ' + f);
  process.exit(1);
}
console.log(`PASS: ${checks} checks across ${rounds} round(s), 0 failures`);
