import fs from 'node:fs';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const project = path.resolve(here, '..', '..');
const calendars = [
  ['HU', 'hu', 'Magyar'],
  ['PL', 'pl', 'Polski'],
  ['CZ', 'cs', 'Čeština'],
  ['DE', 'de', 'Deutsch'],
  ['NL', 'nl', 'Nederlands'],
];

for (const [sourceCode, code, name] of calendars) {
  const sourcePath = path.join(
    project, 'src', 'app', 'Namedays', `namedays_${sourceCode}.h`);
  const source = fs.readFileSync(sourcePath, 'utf8');
  const match = source.match(
    /namedays\[\](?:\s+PROGMEM)?\s*=\s*\{([\s\S]*?)\n\};/);
  if (!match) throw new Error(`Calendar array not found: ${sourcePath}`);
  const literals = match[1].match(/"(?:[^"\\\r\n]|\\.)*"/g) ?? [];
  const days = literals.map(value => JSON.parse(value));
  if (days.length !== 366) {
    throw new Error(`${sourceCode} contains ${days.length} entries instead of 366`);
  }
  const output = {schema: 1, code, name, days};
  const target = path.join(here, `fusionbeat_namedays_${code}.json`);
  fs.writeFileSync(target, `${JSON.stringify(output, null, 2)}\n`, 'utf8');
  console.log(`${path.basename(target)}: ${days.length} days`);
}
