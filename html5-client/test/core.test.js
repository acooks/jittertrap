'use strict';
const test = require('node:test');
const assert = require('node:assert');
const loadCore = require('./load-core');

test('ring buffer self-tests', () => {
  const { JT } = loadCore();
  assert.strictEqual(JT.core.runRingBufferSelfTests(), true);
});

const toptalkMsg = (flows) => ({
  interval_ns: 1000000000, timestamp: { tv_sec: 1, tv_nsec: 0 }, flows,
});
const flow = (fields) => ({
  src: '10.0.1.1', sport: 1234, dst: 'fe80::1', dport: 5004,
  proto: 'UDP', tclass: 'EF', bytes: 100, packets: 1, ...fields,
});

test('toptalk flows: numeric fields become numbers', () => {
  const { JT } = loadCore();
  const f = flow({ video_seq_loss: '7', video_ssrc: 'abc', ipg_hist: ['3', '<b>', 2] });
  JT.core.processTopTalkMsg(toptalkMsg([f]));
  assert.strictEqual(f.video_seq_loss, 7);
  assert.strictEqual(f.video_ssrc, 0);
  assert.strictEqual(f.audio_type, 0, 'absent field defaults to 0');
  assert.deepStrictEqual([...f.ipg_hist], [3, 0, 2]);
});

test('toptalk flows: address/label fields must be plain text', () => {
  const { JT, warnings } = loadCore();
  JT.core.processTopTalkMsg(toptalkMsg([
    flow({ src: '<img src=x onerror=alert(1)>' }),
    flow({ dst: '10.0.1.2/7' }),          /* '/' delimits flow keys */
    flow({ proto: 17 }),                   /* not a string */
    flow({}),                              /* valid */
  ]));
  assert.strictEqual(warnings.length, 3);
});
