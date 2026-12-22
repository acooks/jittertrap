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
const { formatTime, formatHosts, formatPacketRate, formatSources, formatQueriers,
        formatNoMembers, formatQuerierProblems, memberProblems,
        createModel, createChooser, layout, thickness } = ctx.JT.mcast.internals;

const message = (time_ms, bytes, senders, since_ms = 500) => ({
  capturing: true, queriers: [], time_ms, since_ms,
  groups: [{ addr: '239.1.1.1', bytes, packets: bytes / 100, total_senders: senders.length, senders, members: [] }],
});
const sender = (addr, bytes) => ({ addr, bytes, packets: bytes / 100, idle_s: 0 });

test('rates are from the last two messages', () => {
  const model = createModel();
  assert.strictEqual(model(message(1000, 5000, [sender('a', 5000)])).groups[0].bps, null);
  /* The group's includes senders that aren't in the message */
  const g = model(message(3000, 505000, [sender('a', 255000), sender('b', 900)])).groups[0];
  assert.strictEqual(g.bps, 2e6);
  assert.strictEqual(g.pps, 2500);
  assert.strictEqual(g.senders[0].bps, 1e6);
  assert.strictEqual(g.senders[0].pps, 1250);
  assert.strictEqual(g.senders[1].bps, null); /* new: nothing to compare with */
});

test('no rate from a count that starts again, or across captures', () => {
  const model = createModel();
  model(message(1000, 5000, [sender('a', 5000)]));
  const g = model(message(2000, 100, [sender('a', 100)])).groups[0];
  assert.strictEqual(g.bps, null);
  assert.strictEqual(g.senders[0].pps, null);
  assert.strictEqual(model(message(3000, 9000, [sender('a', 9000)], 2500)).groups[0].bps, null);
});

const group = (addr, bps, senders = ['10.0.0.1'], total_members = 1) => ({
  addr, bps, total_members, total_senders: senders.length, members: [],
  senders: senders.map((s) => ({ addr: s, bps: bps / senders.length, bytes: 100, unwanted: !total_members })),
});
const addrs = (groups) => groups.map((g) => g.addr).join(' ');

test('problems and the busiest are drawn, and stay while rates vary a bit', () => {
  const choose = createChooser();
  const all = (b, c) => [group('a', 10), group('b', b), group('c', c), group('d', 5, [])];
  assert.strictEqual(addrs(choose(all(100, 90), 2)), 'b d');
  assert.strictEqual(addrs(choose(all(100, 150), 2)), 'b d');
  assert.strictEqual(addrs(choose(all(100, 300), 2)), 'c d');
  assert.strictEqual(addrs(choose(all(100, 300), Infinity)), 'a b c d');
  assert.strictEqual(addrs(choose([], 2)), '');
  /* Many problems leave room for the busiest, but fill what isn't used */
  const problems = ['p', 'q', 'r', 's', 't'].map((a) => group(a, null, []));
  assert.strictEqual(addrs(choose([...problems, ...all(1, 2)], 4)), 'p a c d');
  assert.strictEqual(addrs(choose(problems, 4)).split(' ').length, 4);
  /* Those that are over come last */
  assert.strictEqual(addrs(createChooser()([group('o', null, [], 0), ...all(100, 90)], 4)), 'a b c d');
  const over = ['v', 'w', 'x', 'y'].map((a) => group(a, null, [], 0));
  assert.strictEqual(addrs(createChooser()([...over, ...problems], 4)), 'p q r s');
  assert.strictEqual(addrs(createChooser()([...over, ...problems.slice(0, 3)], 4, 'x')), 'x p q r');
  assert.strictEqual(addrs(createChooser()([...over, ...problems], 4, 'q')), 'p q r s');
  /* The selected one stays */
  assert.strictEqual(addrs(createChooser()(all(100, 90), 2, 'a')), 'a d');
  /* Subscribers that want other senders are a problem too */
  const filtered = group('f', 1);
  filtered.senders[0].unwanted = true;
  assert.strictEqual(addrs(createChooser()([...all(100, 90).slice(0, 3), filtered], 2)), 'b f');
});

test('the layout keeps its order, whatever the rates', () => {
  const at = (x, y) => layout([
    group('239.1.1.1', x, ['10.0.0.20', '10.0.0.3']), group('239.1.1.2', y, ['10.0.0.3']),
    group('239.1.1.3', 0, []), group('239.1.1.4', y, ['10.0.0.100'])], 1200);
  const order = (l) => addrs(l.rows.map((r) => r.g));
  const l = at(1e6, 1e8);
  /* 10.0.0.3's own, then the one it shares; no sender comes last */
  assert.strictEqual(order(l), '239.1.1.2 239.1.1.1 239.1.1.4 239.1.1.3');
  assert.strictEqual(order(at(1e9, 1e3)), order(l));
  assert.strictEqual(l.senders.map((s) => s.key).join(' '), '10.0.0.3 10.0.0.20 10.0.0.100');

  /* Nothing overlaps, and the streams fill the sender's bar */
  l.rows.slice(1).forEach((r, i) => assert.ok(r.y > l.rows[i].y + l.rows[i].h + 20));
  l.senders.slice(1).forEach((s, i) => assert.ok(s.y >= l.senders[i].y + l.senders[i].h + 14));
  const first = l.senders[0];
  assert.strictEqual(first.h, l.rows[0].streams[0].h + l.rows[1].streams[0].h);
  assert.strictEqual(l.rows[1].streams[0].from, first.y + l.rows[0].streams[0].h);
});

test('a group with many senders has the rest in one', () => {
  const g = group('239.1.1.1', 8000, ['1.1.1.1', '1.1.1.2', '1.1.1.3', '1.1.1.4', '1.1.1.5', '1.1.1.6', '1.1.1.7', '1.1.1.8']);
  g.total_senders = 20;
  const { streams } = layout([g], 1200).rows[0];
  assert.strictEqual(streams.length, 6);
  assert.strictEqual(streams[5].label, '15 more');
  g.senders[7].bytes = 101; /* sent most */
  assert.strictEqual(layout([g], 1200).rows[0].streams[4].key, '1.1.1.8');
  assert.strictEqual(streams[5].bps, 3000);
});

test('the rest has a rate only if it is known, and no rounding errors', () => {
  const g = group('239.1.1.1', 0.3, ['1.1.1.1', '1.1.1.2', '1.1.1.3']);
  g.total_senders = 4;
  g.bps = 0.30000000000000004;
  assert.strictEqual(layout([g], 1200).rows[0].streams[3].bps, 0);
  g.bps = null;
  assert.strictEqual(layout([g], 1200).rows[0].streams[3].bps, null);
  g.senders = [];
  assert.strictEqual(layout([g], 1200).rows[0].streams[0].label, '4 hosts');
});

test('only what is wanted goes on to the subscribers', () => {
  const g = group('239.1.1.1', 2e6, ['1.1.1.1', '1.1.1.2']);
  g.senders[0].unwanted = true;
  const row = layout([g], 1200).rows[0];
  assert.strictEqual(row.streams.map((s) => s.key).join(' '), '1.1.1.2 1.1.1.1');
  assert.strictEqual(row.received, row.streams[0].h);
  assert.strictEqual(layout([group('239.1.1.1', 1, ['1.1.1.1'], 0)], 1200).rows[0].received, 0);
});

test('the rest is unwanted if all of it is', () => {
  const g = group('239.1.1.1', 7, ['1.1.1.1', '1.1.1.2', '1.1.1.3', '1.1.1.4', '1.1.1.5', '1.1.1.6', '1.1.1.7']);
  g.senders.forEach((s) => { s.unwanted = true; });
  assert.strictEqual(layout([g], 1200).rows[0].received, 0);
  g.senders[6].unwanted = false;
  assert.ok(layout([g], 1200).rows[0].received > 0);
});

test('thickness is by the factor', () => {
  assert.strictEqual(thickness(null), 2);
  assert.strictEqual(thickness(1), 2);
  assert.ok(Math.abs(thickness(1e9) - thickness(1e8) - 5) < 1e-9);
});

test('what can make subscriptions run out', () => {
  const g = group('239.1.1.1', 1, ['1.1.1.1'], 3);
  assert.strictEqual(memberProblems(g), '');
  g.overdue = 2;
  assert.strictEqual(memberProblems(g), "2 didn't answer the querier");
  assert.strictEqual(formatNoMembers({ ran_out_s: 0 }), 'no subscribers seen');
  assert.strictEqual(formatNoMembers({ ran_out_s: 120 }), 'last subscription ran out 2 min ago');

  const p = { no_querier: false, several_queriers: false, rare_gap_s: 0, lifetime_s: 260 };
  assert.strictEqual(formatQuerierProblems(p).length, 0);
  assert.match(formatQuerierProblems({ ...p, no_querier: true })[0], /^No router/);
  assert.match(formatQuerierProblems({ ...p, rare_gap_s: 300 })[0], /every 5 min, but .* 4 min 20 s .* run out in between/);
  assert.match(formatQuerierProblems({ ...p, rare_gap_s: 200 })[0], /one lost message/);
});

test('text', () => {
  assert.strictEqual(formatTime(59), '59 s');
  assert.strictEqual(formatTime(260), '4 min 20 s');

  assert.strictEqual(formatPacketRate(0.5), '1 pps');
  assert.strictEqual(formatPacketRate(489.7), '490 pps');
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
