import { zipSync, strToU8 } from "fflate";
import { buildDocument } from "./document.js";
import { printPdf } from "./chromium.mjs";
let text = "";
process.stdin.setEncoding("utf8");
try {
  for await (const chunk of process.stdin) {
    text += chunk;
    if (Buffer.byteLength(text) > 67108864)
      throw Error("EXPORT_LIMIT: input exceeds 64 MiB");
  }
  const input = JSON.parse(text),
    document = buildDocument(input);
  let bytes;
  if (input.format === "pdf")
    bytes = await printPdf(
      document.html,
      input.chromium_executable,
      input.render_profile,
    );
  else {
    const files = {
      "report.md": strToU8(document.markdown),
      "report.html": strToU8(document.html),
      "report.json": strToU8(JSON.stringify(input.report, null, 2)),
    };
    for (const file of [...document.images, ...document.attachments])
      files[file.name] = strToU8(file.content);
    bytes = zipSync(files, { level: 6 });
  }
  if (bytes.length > 33554432)
    throw Error("EXPORT_LIMIT: output exceeds 32 MiB");
  process.stdout.write(
    JSON.stringify({ data_base64: Buffer.from(bytes).toString("base64") }),
  );
} catch (error) {
  const code =
    error.message.startsWith("RENDER_UNAVAILABLE") || error.code === "ENOENT"
      ? "RENDER_UNAVAILABLE"
      : error.message.includes("budget") ||
          error.message.startsWith("EXPORT_LIMIT")
        ? "EXPORT_LIMIT"
        : error.message.startsWith("RENDER_TIMEOUT")
          ? "RENDER_TIMEOUT"
          : "RENDER_FAILED";
  process.stdout.write(JSON.stringify({ error: { code, message: code } }));
  process.exitCode = 1;
}
