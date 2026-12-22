/* What the Multicast tab makes of the server's messages */
'use strict';
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const file = path.join(__dirname, '../src/js/jittertrap-mcast.js');
const ctx = vm.createContext({ JT: {}, performance, $: () => ({ ready() {} }), document: {} });
vm.runInContext(fs.readFileSync(file, 'utf8'), ctx, { filename: file });
const { formatRate, formatTime, formatSources, formatQueriers, createModel } = ctx.JT.mcast.internals;

const message = (senders, members = []) => ({
  capturing: true, queriers: [],
  groups: [{ addr: '239.1.1.1', senders, members }],
});
const sender = (addr, bytes) => ({ addr, bytes, packets: 1, idle_s: 0 });

test('rates are from the last two messages', () => {
  const model = createModel();
  assert.strictEqual(model(message([sender('a', 5000)]), 1000).groups[0].bps, null);
  const g = model(message([sender('a', 130000), sender('b', 999)]), 2000).groups[0];
  assert.strictEqual(g.senders[0].bps, 1e6);
  assert.strictEqual(g.senders[1].bps, null); /* new: nothing to compare with */
  assert.strictEqual(g.bps, 1e6);
});

test('no rate from a count that starts again', () => {
  const model = createModel();
  model(message([sender('a', 5000)]), 1000);
  assert.strictEqual(model(message([sender('a', 100)]), 2000).groups[0].bps, null);
  assert.strictEqual(model(message([]), 3000).groups[0].bps, null);
});

test('a group lasts as long as its last subscriber', () => {
  const g = createModel()(message([], [{ left_s: 20 }, { left_s: 200 }, { left_s: 3 }]), 0).groups[0];
  assert.strictEqual(g.left_s, 200);
});

test('text', () => {
  assert.strictEqual(formatRate(999.4), '999 bit/s');
  assert.strictEqual(formatRate(1.5e6), '1.50 Mbit/s');
  assert.strictEqual(formatRate(999700), '1.00 Mbit/s');
  assert.strictEqual(formatRate(2.5e13), '25000 Gbit/s');
  assert.strictEqual(formatTime(59), '59 s');
  assert.strictEqual(formatTime(260), '4 min 20 s');

  const wants = (exclude, sources, more_sources) => formatSources({ exclude, sources, more_sources });
  assert.strictEqual(wants(true, [], false), 'any sender');
  assert.strictEqual(wants(true, ['a'], false), 'any sender except a');
  assert.strictEqual(wants(false, ['a', 'b'], true), 'only from a, b and more');

  const q = { addr: 'a', version: 3, interval_s: 125, seen_gap_s: 60, in_charge: false };
  assert.strictEqual(formatQueriers([]), 'none seen');
  assert.strictEqual(formatQueriers([q]), 'a (IGMPv3, asks every 2 min 5 s)');
  assert.strictEqual(formatQueriers([q, { ...q, addr: 'b', version: 2, interval_s: 0, in_charge: true }]),
    'b (IGMPv2, asks every 1 min, in charge); a (IGMPv3, asks every 2 min 5 s)');
});
