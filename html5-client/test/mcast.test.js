/* What the Multicast view makes of the server's messages */
'use strict';
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const file = path.join(__dirname, '../src/js/jittertrap-mcast.js');
const ctx = vm.createContext({ JT: {}, $: () => ({ ready() {} }), document: {} });
vm.runInContext(fs.readFileSync(file, 'utf8'), ctx, { filename: file });
const { formatTime, formatHosts, formatSources, formatQueriers, createModel } = ctx.JT.mcast.internals;

const message = (time_ms, bytes, senders, since_ms = 500) => ({
  capturing: true, queriers: [], time_ms, since_ms,
  groups: [{ addr: '239.1.1.1', bytes, total_senders: senders.length, senders, members: [] }],
});
const sender = (addr, bytes) => ({ addr, bytes, packets: 1, idle_s: 0 });

test('rates are from the last two messages', () => {
  const model = createModel();
  assert.strictEqual(model(message(1000, 5000, [sender('a', 5000)])).groups[0].bps, null);
  /* The group's includes senders that aren't in the message */
  const g = model(message(2000, 255000, [sender('a', 130000), sender('b', 999)])).groups[0];
  assert.strictEqual(g.bps, 2e6);
  assert.strictEqual(g.senders[0].bps, 1e6);
  assert.strictEqual(g.senders[1].bps, null); /* new: nothing to compare with */
});

test('no rate from a count that starts again, or without senders', () => {
  const model = createModel();
  model(message(1000, 5000, [sender('a', 5000)]));
  const g = model(message(2000, 100, [sender('a', 100)])).groups[0];
  assert.strictEqual(g.bps, null);
  assert.strictEqual(g.senders[0].bps, null);
  assert.strictEqual(model(message(3000, 100, [])).groups[0].bps, null);
});

test('no rate across captures', () => {
  const model = createModel();
  model(message(1000, 5000, [sender('a', 5000)]));
  assert.strictEqual(model(message(2000, 9000, [sender('a', 9000)], 1500)).groups[0].bps, null);
});

test('text', () => {
  assert.strictEqual(formatTime(59), '59 s');
  assert.strictEqual(formatTime(260), '4 min 20 s');

  assert.strictEqual(formatHosts([], 0), 'none');
  assert.strictEqual(formatHosts([{ addr: 'a' }], 1), 'a');
  assert.strictEqual(formatHosts([], 1), '1 host'); /* not in the message */
  assert.strictEqual(formatHosts([{ addr: 'a' }], 7), '7 hosts');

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
