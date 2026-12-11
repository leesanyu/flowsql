import { build } from "esbuild";
import { mkdir, copyFile, readFile, writeFile } from "node:fs/promises";
import path from "node:path";
const out = process.argv[2];
if (!out) throw Error("output directory required");
await mkdir(out, { recursive: true });
await build({
  entryPoints: ["src/component.js"],
  outfile: path.join(out, "component.js"),
  bundle: true,
  format: "esm",
  platform: "browser",
  minify: true,
  legalComments: "eof",
});
await build({
  entryPoints: ["src/app.js"],
  outfile: path.join(out, "app.js"),
  bundle: true,
  format: "esm",
  platform: "browser",
  external: ["./component.js"],
  minify: true,
});
await build({
  entryPoints: ["src/render.mjs"],
  outfile: path.join(out, "render.mjs"),
  bundle: true,
  format: "esm",
  platform: "node",
  minify: true,
  legalComments: "eof",
});
await build({
  entryPoints: ["src/export.mjs"],
  outfile: path.join(out, "export.mjs"),
  bundle: true,
  format: "esm",
  platform: "node",
  minify: true,
  legalComments: "eof",
});
await copyFile('index.html', path.join(out, 'index.html'));
const style = await readFile('../webui/style.css', 'utf8') + '\n' + await readFile('style.css', 'utf8');
await writeFile(path.join(out, 'style.css'), style);
const apps = await build({
  entryPoints: ["src/apps.js"],
  bundle: true,
  format: "esm",
  platform: "browser",
  minify: true,
  legalComments: "eof",
  write: false,
});
const script = apps.outputFiles[0].text.replace(/<\/script/gi, "<\\/script");
await writeFile(
  path.join(out, "apps.html"),
  `<!doctype html><html lang="zh-CN"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>FlowSQL 报告</title><style>${style}</style></head><body>
<p role="status" aria-live="polite">等待宿主报告…</p><main></main>
<aside id="selection-actions" hidden class="ui-toolbar"><span id="selection-summary">已保存选区</span><span id="selection-entry"></span><button id="continue" disabled>继续调查所选范围</button></aside><pre id="selection" hidden></pre>
<script type="module">${script}</script></body></html>`,
);
