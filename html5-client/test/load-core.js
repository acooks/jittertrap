/* Load the browser client's core module into a node vm context, the way
 * the concatenated bundle loads it in the page (minus jQuery/d3). */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const ROOT = path.join(__dirname, '..');
const FILES = ['deps/js/cbuffer.js', 'src/js/jittertrap-coreconfig.js',
               'src/js/jittertrap-core.js'];

module.exports = function loadCore() {
  const warnings = [];
  const ctx = vm.createContext({
    console: { ...console, warn: (...args) => warnings.push(args) },
    performance, Float64Array, Float32Array, Uint32Array, Math, Date,
  });
  for (const f of FILES) {
    vm.runInContext(fs.readFileSync(path.join(ROOT, f), 'utf8'), ctx, { filename: f });
  }
  /* Chart module stub: core only asks it for a period and series arrays */
  vm.runInContext(`JT.charts = new Proxy({}, {
    get: (t, k) => k === 'getChartPeriod' ? () => 100 : () => [] });`, ctx);
  return { JT: ctx.JT, warnings };
};
