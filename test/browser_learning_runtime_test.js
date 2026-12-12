#!/usr/bin/env node
'use strict';
const fs = require('fs');
const path = require('path');
const root = path.resolve(process.argv[2] || process.cwd());
const browser = require(path.join(root, 'learning/portal/assets/jyt-browser.js'));
const expected = [
  "Ada has 2 visits\n[\"Ada\",\"Grace\",\"Katherine\"]\nAda still has 1 visit\n",
  "Hello, Ada!\n42\n",
  "visits=1\nvisits=2\n",
  "30\ncompleted=4\n",
  "thumbs/cover.jpg\ncompleted=1\n",
  "6,8\n",
  "hello from a file\nclosed=true\n",
  "200\nHello, Ada\n",
];
(async () => {
  for (let i = 1; i <= 8; i += 1) {
    const prefix = `tour_${String(i).padStart(2, '0')}_`;
    const name = fs.readdirSync(path.join(root, 'examples')).find((entry) => entry.startsWith(prefix) && entry.endsWith('.jyt'));
    if (!name) throw new Error(`missing Tour source ${prefix}`);
    const source = fs.readFileSync(path.join(root, 'examples', name), 'utf8');
    const result = await browser.executeLocal(source);
    if (!result.ok) throw new Error(`${name}: ${JSON.stringify(result.diagnostics)}`);
    if (result.stdout !== expected[i - 1]) throw new Error(`${name}: expected ${JSON.stringify(expected[i - 1])}, got ${JSON.stringify(result.stdout)}`);
  }
  const compiled = browser.transpile("program\n  says 'static'\nend\n");
  if (!compiled.ok || !compiled.javascript.includes('runtime.say')) throw new Error('transpiler did not emit browser JavaScript');
  const canonical = browser.transpile("import 'stdlib:Files'\nprogram\n  let file = Files.open('x', 'write')\nend\n");
  if (!canonical.ok || !canonical.javascript.includes('runtime.files.open')) throw new Error('canonical Files module was not lowered');
  let retiredMessage = '';
  try { browser.transpile("program\n  let file = files.open('x', 'write')\nend\n"); } catch (error) { retiredMessage = error.message; }
  if (!retiredMessage.includes('retired module qualifier files.; use Files.')) throw new Error('retired browser module did not produce a migration diagnostic');
  process.stdout.write('browser learning runtime ok examples=8 transpiler=true virtual_io=true actors=true workers=true jobs=true streams=true web=true\n');
})().catch((error) => { console.error(error.stack || error.message); process.exit(1); });
