// Redraws assets/app.icns and assets/app.ico (both committed). macOS only: uses iconutil.
// SPDX-License-Identifier: GPL-2.0-or-later
import {execFileSync} from 'node:child_process';
import {mkdirSync, rmSync, writeFileSync} from 'node:fs';
import {crc32, deflateSync} from 'node:zlib';

const mix = (a, b, t) => a.map((v, i) => v + (b[i] - v) * t);
const cover = distance => Math.min(1, Math.max(0, 0.5 - distance)); // Pixels to opacity.

// Two chain links on a rounded square. `margin` is the transparent border macOS icons have.
function png(size, margin) {
  const rows = Buffer.alloc(size * (size * 4 + 1));
  const unit = size * (1 - 2 * margin);
  for (let y = 0; y < size; y++) {
    for (let x = 0; x < size; x++) {
      const px = (x + 0.5 - size / 2) / unit, py = (y + 0.5 - size / 2) / unit;
      const qx = Math.abs(px) - 0.28, qy = Math.abs(py) - 0.28;
      const square = Math.hypot(Math.max(qx, 0), Math.max(qy, 0)) + Math.min(Math.max(qx, qy), 0) - 0.22;
      const u = (px - py) * Math.SQRT1_2, v = (px + py) * Math.SQRT1_2; // Along and across the chain.
      const link = centre => Math.abs(Math.hypot(Math.max(Math.abs(u - centre) - 0.1, 0), v) - 0.115) - 0.036;
      let colour = mix([99, 102, 241], [67, 56, 202], py + 0.5);
      colour = mix(colour, [199, 210, 254], cover(link(-0.14) * unit));
      colour = mix(colour, [255, 255, 255], cover(link(0.14) * unit));
      const at = y * (size * 4 + 1) + 1 + x * 4;
      colour.forEach((value, i) => (rows[at + i] = Math.round(value)));
      rows[at + 3] = Math.round(255 * cover(square * unit));
    }
  }
  const chunk = (type, data) => {
    const body = Buffer.concat([Buffer.from(type), data]);
    const out = Buffer.alloc(body.length + 8);
    out.writeUInt32BE(data.length, 0);
    body.copy(out, 4);
    out.writeUInt32BE(crc32(body), body.length + 4);
    return out;
  };
  const header = Buffer.alloc(13);
  header.writeUInt32BE(size, 0);
  header.writeUInt32BE(size, 4);
  header.set([8, 6, 0, 0, 0], 8);
  return Buffer.concat([
    Buffer.from('\x89PNG\r\n\x1a\n', 'latin1'),
    chunk('IHDR', header), chunk('IDAT', deflateSync(rows, {level: 9})), chunk('IEND', Buffer.alloc(0)),
  ]);
}

const set = 'build/app.iconset';
rmSync(set, {recursive: true, force: true});
mkdirSync(set, {recursive: true});
for (const size of [16, 32, 128, 256, 512]) {
  writeFileSync(`${set}/icon_${size}x${size}.png`, png(size, 0.09));
  writeFileSync(`${set}/icon_${size}x${size}@2x.png`, png(size * 2, 0.09));
}
execFileSync('iconutil', ['-c', 'icns', set, '-o', 'assets/app.icns']);

const images = [16, 20, 24, 32, 40, 48, 64, 256].map(size => ({size, data: png(size, 0)}));
const directory = Buffer.alloc(6 + 16 * images.length);
directory.writeUInt16LE(1, 2);
directory.writeUInt16LE(images.length, 4);
let offset = directory.length;
images.forEach(({size, data}, i) => {
  const at = 6 + 16 * i;
  directory.set([size & 255, size & 255, 0, 0], at); // 256 is stored as 0.
  directory.writeUInt16LE(1, at + 4);
  directory.writeUInt16LE(32, at + 6);
  directory.writeUInt32LE(data.length, at + 8);
  directory.writeUInt32LE(offset, at + 12);
  offset += data.length;
});
writeFileSync('assets/app.ico', Buffer.concat([directory, ...images.map(image => image.data)]));
