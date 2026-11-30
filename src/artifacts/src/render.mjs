import { renderSvg } from "./svg.js";
let input = "";
for await (const chunk of process.stdin) {
  input += chunk;
  if (Buffer.byteLength(input) > 70 * 1024 * 1024)
    throw Error("Renderer input limit");
}
try {
  const { block, evidence } = JSON.parse(input);
  process.stdout.write(JSON.stringify({ svg: renderSvg(block, evidence) }));
} catch (error) {
  process.stdout.write(
    JSON.stringify({
      error: { code: "INVALID_CHART", message: error.message },
    }),
  );
  process.exitCode = 1;
}
