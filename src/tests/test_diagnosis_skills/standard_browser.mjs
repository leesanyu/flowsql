import assert from "node:assert/strict";
import { mkdir, readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import { openBrowser } from "../test_visualization/browser_support.mjs";

const [privatePath, evidence] = process.argv.slice(2);
const fixture = JSON.parse(await readFile(privatePath, "utf8"));
const browser = await openBrowser(fixture.base);
const { send, evaluate, wait } = browser;
const value = JSON.stringify;
async function click(selector) {
  const point = await evaluate(
    `(()=>{const e=document.querySelector(${value(selector)});if(!e)throw Error('missing target');e.scrollIntoView({block:'center'});const b=e.getBoundingClientRect();return {x:b.x+b.width/2,y:b.y+b.height/2}})()`,
  );
  await send("Input.dispatchMouseEvent", { type: "mouseMoved", ...point });
  await send("Input.dispatchMouseEvent", {
    type: "mousePressed",
    ...point,
    button: "left",
    clickCount: 1,
  });
  await send("Input.dispatchMouseEvent", {
    type: "mouseReleased",
    ...point,
    button: "left",
    clickCount: 1,
  });
}
try {
  await mkdir(fixture.downloads, { recursive: true });
  await send("Browser.setDownloadBehavior", {
    behavior: "allow",
    downloadPath: fixture.downloads,
  });
  await send("Browser.grantPermissions", {
    origin: fixture.base,
    permissions: ["clipboardReadWrite", "clipboardSanitizedWrite"],
  });
  await send("Page.navigate", {
    url:
      fixture.base +
      "/artifacts/?report_id=" +
      encodeURIComponent(fixture.report.report_id) +
      "&revision=" +
      fixture.report.revision,
  });
  await wait(
    () =>
      evaluate("typeof document.querySelector('form')?.onsubmit==='function'"),
    "reader",
  );
  await evaluate(
    `document.querySelector('input[name=token]').value=${value(fixture.token)}`,
  );
  await click("form button");
  await wait(
    () =>
      evaluate(
        "document.querySelector('[role=status]').textContent.startsWith('报告已加载')",
      ),
    "report",
  );
  assert(
    (await evaluate(
      "document.querySelectorAll('.artifact-chart svg').length",
    )) > 0,
  );
  assert.equal(
    await evaluate("document.querySelector('input[name=token]').value"),
    "",
  );
  assert.equal(await evaluate("localStorage.length+sessionStorage.length"), 0);
  await click(
    `section[data-block-id="${fixture.block_id}"] tbody button[data-row-index]`,
  );
  await wait(
    () =>
      evaluate("!!document.querySelector('#selection').dataset.selectionId"),
    "saved selection",
  );
  const selection = JSON.parse(
    await evaluate("document.querySelector('#selection').textContent"),
  );
  assert.equal(selection.report_id, fixture.report.report_id);
  assert.equal(selection.report_revision, fixture.report.revision);
  assert.equal(selection.context_revision, fixture.report.context.revision);
  assert.deepEqual(selection.rows, [0]);
  await click("#copy");
  await wait(
    () =>
      evaluate(
        "document.querySelector('[role=status]').textContent.startsWith('追问文本已复制')",
      ),
    "copy follow-up",
  );
  const prompt = await evaluate("navigator.clipboard.readText()");
  assert(
    prompt.includes("get_selection") && prompt.includes(selection.selection_id),
  );
  const exports = [];
  for (const format of ["markdown", "pdf"]) {
    await click(`[data-export-format="${format}"]`);
    await wait(
      () =>
        evaluate(
          "document.querySelector('[data-export-status]').textContent.startsWith('已开始下载')",
        ),
      format + " download",
    );
    exports.push({
      format,
      request_id: await evaluate(
        "document.querySelector('[data-export-status]').dataset.requestId",
      ),
    });
  }
  assert.deepEqual(
    await evaluate(
      "[...document.querySelectorAll('[role=alert]')].map(e=>e.textContent)",
    ),
    [],
  );
  assert.deepEqual(browser.exceptions, []);
  const png = await send("Page.captureScreenshot", { format: "png" });
  await writeFile(
    path.join(evidence, "standard-page.png"),
    Buffer.from(png.data, "base64"),
  );
  await writeFile(
    path.join(evidence, "browser.json"),
    JSON.stringify(
      {
        status: "passed",
        selection,
        prompt,
        exports,
        checks: [
          "actual report chart",
          "exact row/context/revision",
          "actual clipboard follow-up",
          "markdown and PDF downloads",
          "no persisted credential",
        ],
      },
      null,
      2,
    ),
  );
} finally {
  await browser.close();
}
