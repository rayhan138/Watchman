// From the project root with Node installed:
// npm install --prefix build/icon-tools --no-audit --no-fund --ignore-scripts --no-package-lock @resvg/resvg-js@2.6.2
// node assets/compile-shell-icon.cjs
// Only needed when the artwork changes. The app ships the compiled ICO alone.
const { Resvg } = require('../build/icon-tools/node_modules/@resvg/resvg-js');
const fs = require('node:fs');
const path = require('node:path');
const svg = fs.readFileSync(path.join(__dirname, 'watchman-logo.svg'), 'utf8');
const sizes = [16, 20, 24, 28, 32, 36, 40, 44, 48, 56, 64, 72, 80, 96, 128, 256];

function render(px) {
  // Square the SVG by adding space above and below. Preserve the full
  // 431.43-unit pulse, including the ends beyond the 371.49-unit ring.
  // Limit stroke compensation at tiny sizes so the peaks stay distinct.
  const small = Math.min(1, Math.max(0, (40 - px) / 24));
  const source = svg
    .replace('0 0 431.43 371.49', '0 -29.97 431.43 431.43')
    .replace('stroke-width: 5px;', 'stroke-width: ' + (5 + 2 * small) + 'px; stroke-linejoin: round;')
    .replace('stroke-width: 3px;', 'stroke-width: ' + (3 + 7 * small) + 'px;')
    .replace('r="9.96"', 'r="' + (9.96 + 4 * small) + '"');
  return new Resvg(source, {fitTo: {mode:'width', value:px}}).render().asPng();
}

const header = Buffer.alloc(6 + 16 * sizes.length);
header.writeUInt16LE(1, 2);
header.writeUInt16LE(sizes.length, 4);
let offset = header.length;
const frames = sizes.map((px, i) => {
  const frame = render(px);
  const pos = 6 + 16 * i;
  header[pos] = header[pos + 1] = px % 256;
  header.writeUInt16LE(1, pos + 4);
  header.writeUInt16LE(32, pos + 6);
  header.writeUInt32LE(frame.length, pos + 8);
  header.writeUInt32LE(offset, pos + 12);
  offset += frame.length;
  return frame;
});
fs.writeFileSync(path.join(__dirname, '../watchman_shell.ico'), Buffer.concat([header, ...frames]));
