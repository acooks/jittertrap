'use strict';
/* The web client decompresses the server's messages with its own copy of
 * the preset dictionary, which must match the server's byte for byte. */
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');

const ROOT = path.join(__dirname, '..', '..');

/* The string literals concatenated in src, from start to the next end */
function literals(file, start, end, quote) {
  let src = fs.readFileSync(path.join(ROOT, file), 'utf8');
  src = src.slice(src.indexOf(start));
  src = src.slice(0, src.indexOf(end)).replace(/\/\*[\s\S]*?\*\//g, '');
  const re = new RegExp(`${quote}((?:[^${quote}\\\\]|\\\\.)*)${quote}`, 'g');
  /* Both quote styles escape only quotes and backslashes in these strings */
  return [...src.matchAll(re)].map((m) => m[1].replace(/\\(.)/g, '$1')).join('');
}

test('web client dictionary matches the server', () => {
  const c = literals('messages/src/jt_ws_compress.c', 'jt_ws_dictionary[] =', ';', '"');
  const js = literals('html5-client/src/js/jittertrap-websocket.js',
                      'const WS_DICTIONARY', ');', "'");
  assert.ok(c.length > 1000, `C dictionary only ${c.length} bytes`);
  assert.strictEqual(js, c);
});
