import { build } from '../artifacts/node_modules/esbuild/lib/main.js';
import { mkdir, copyFile } from 'node:fs/promises';
import path from 'node:path';
const out = process.argv[2];
await mkdir(out, { recursive: true });
await build({ entryPoints: ['app.js'], outfile: path.join(out, 'app.js'), bundle: true, format: 'esm', platform: 'browser', minify: true, legalComments: 'eof' });
for (const file of ['index.html', 'style.css', 'config.json']) await copyFile(file, path.join(out, file));
await copyFile('../artifacts/style.css', path.join(out, 'artifacts.css'));
