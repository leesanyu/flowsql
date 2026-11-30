import assert from "node:assert/strict";
import { readFile, writeFile, mkdir } from "node:fs/promises";
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import path from "node:path";
import { pathToFileURL } from "node:url";
import {
  unzipSync,
  strFromU8,
} from "../../artifacts/node_modules/fflate/esm/index.mjs";
import { openBrowser } from "../test_visualization/browser_support.mjs";

const [privatePath, evidence] = process.argv.slice(2),
  fixture = JSON.parse(await readFile(privatePath, "utf8"));
const { base, token, reports } = fixture;
const browser = await openBrowser(base),
  { send, evaluate, wait, pause } = browser;
const requests = [];
async function call(name, args, expected = 200, subject = token) {
  const response = await fetch(base + "/data-access/call", {
    method: "POST",
    headers: {
      "Content-Type": "application/json",
      Authorization: "Bearer " + subject,
    },
    body: JSON.stringify({ name, arguments: args }),
  });
  const result = await response.json();
  assert.equal(response.status, expected, JSON.stringify(result));
  return result;
}
async function click(selector) {
  const point = await evaluate(
    `(()=>{const e=document.querySelector(${JSON.stringify(selector)});e.scrollIntoView({block:'center'});const b=e.getBoundingClientRect();return{x:b.x+b.width/2,y:b.y+b.height/2}})()`,
  );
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
async function operation(request) {
  const until = Date.now() + 65000;
  let value;
  do {
    value = await call("get_artifact_operation", { request_id: request });
    if (!["queued", "running", "cancelling"].includes(value.status))
      return value;
    assert(Date.now() < until, "export deadline");
    await pause(50);
  } while (true);
}
async function download(op) {
  const chunks = [];
  let offset = 0;
  do {
    const page = await call("read_artifact_export", {
      operation_id: op.operation_id,
      offset,
      limit: 65536,
    });
    const bytes = Buffer.from(page.data_base64, "base64");
    assert.equal(page.next_offset, offset + bytes.length);
    chunks.push(bytes);
    offset = page.next_offset;
    if (!page.has_more) break;
  } while (true);
  const bytes = Buffer.concat(chunks);
  assert.equal(bytes.length, op.byte_size);
  assert.equal(
    createHash("sha256").update(bytes).digest("hex"),
    op.content_sha256,
  );
  return bytes;
}
try {
  await mkdir(path.join(evidence, "ui"), { recursive: true });
  await send("Browser.setDownloadBehavior", {
    behavior: "allow",
    downloadPath: path.join(evidence, "ui"),
  });
  await send("Emulation.setDeviceMetricsOverride", {
    width: 1280,
    height: 900,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await send("Page.addScriptToEvaluateOnNewDocument", {
    source:
      "window.__exportCalls=[];const original=fetch;window.fetch=(...args)=>{if(args[1]?.body)window.__exportCalls.push(JSON.parse(args[1].body).name);return original(...args)}",
  });
  const first = reports[0];
  await send("Page.navigate", {
    url: base + "/artifacts/?report_id=" + first.id + "&revision=1",
  });
  await wait(
    () =>
      evaluate("typeof document.querySelector('form')?.onsubmit==='function'"),
    "reader",
  );
  await evaluate(
    `document.querySelector('[name=token]').value=${JSON.stringify(token)}`,
  );
  await click("form button");
  await wait(
    () =>
      evaluate(
        "document.querySelector('[role=status]').textContent.startsWith('报告已加载')",
      ),
    "saved report",
  );
  await click('[data-export-format="pdf"]');
  await wait(
    () => evaluate("!document.querySelector('[data-export-cancel]').disabled"),
    "cancellable export",
  );
  await click("[data-export-cancel]");
  await wait(
    () =>
      evaluate(
        "document.querySelector('[data-export-status]').textContent.includes('已取消')",
      ),
    "cancelled export",
  );
  const cancelledRequest = await evaluate(
    "document.querySelector('[data-export-status]').dataset.requestId",
  );
  assert.equal((await operation(cancelledRequest)).status, "cancelled");
  await click('[data-export-format="markdown"]');
  await wait(
    () =>
      evaluate(
        "document.querySelector('[data-export-status]').textContent.includes('已开始下载')",
      ),
    "browser export download",
  );
  const uiRequest = await evaluate(
      "document.querySelector('[data-export-status]').dataset.requestId",
    ),
    uiOperation = await operation(uiRequest);
  const downloaded = await wait(async () => {
    const bytes = await readFile(
      path.join(evidence, "ui", uiOperation.file_name),
    );
    return bytes.length === uiOperation.byte_size ? bytes : null;
  }, "completed browser file");
  assert.equal(
    createHash("sha256").update(downloaded).digest("hex"),
    uiOperation.content_sha256,
  );
  const uiCalls = await evaluate("window.__exportCalls");
  assert(
    uiCalls.includes("export_report") &&
      uiCalls.includes("cancel_artifact_export") &&
      uiCalls.includes("read_artifact_export"),
  );
  assert(
    uiCalls.every((name) =>
      [
        "get_report",
        "get_evidence",
        "export_report",
        "cancel_artifact_export",
        "get_artifact_operation",
        "read_artifact_export",
      ].includes(name),
    ),
  );
  assert.equal(await evaluate("localStorage.length+sessionStorage.length"), 0);
  for (const scenario of reports) {
    const original = await call("get_report", {
      report_id: scenario.id,
      revision: 1,
    });
    const draft = Object.fromEntries(
      ["title", "context", "evidence_ids", "blocks", "findings", "author"].map(
        (k) => [k, original[k]],
      ),
    );
    draft.title = "人工编辑后的修订 · " + scenario.name;
    draft.author = { kind: "human", label: "普通客户端" };
    const updated = await call("save_report", {
      request_id: scenario.name + "-edited",
      report_id: scenario.id,
      expected_revision: 1,
      report: draft,
    });
    assert.equal(updated.revision, 2);
    const conflict = await call(
      "save_report",
      {
        request_id: scenario.name + "-conflict",
        report_id: scenario.id,
        expected_revision: 1,
        report: draft,
      },
      409,
    );
    assert.equal(conflict.error.code, "REVISION_CONFLICT");
    for (const format of ["markdown", "pdf"]) {
      const request_id = scenario.name + "-export-" + format,
        args = { request_id, report_id: scenario.id, revision: 1, format };
      const queued = await call("export_report", args),
        retry = await call("export_report", args);
      assert.equal(retry.operation_id, queued.operation_id);
      const done = await operation(request_id);
      assert.equal(done.status, "completed", JSON.stringify(done));
      assert.equal(done.revision, 1);
      requests.push(request_id);
      await call(
        "read_artifact_export",
        { operation_id: done.operation_id },
        404,
        fixture.other_token,
      );
      const bytes = await download(done),
        filename = path.join(
          evidence,
          scenario.name + (format === "pdf" ? ".pdf" : ".zip"),
        );
      await writeFile(filename, bytes);
      if (format === "markdown") {
        const files = unzipSync(bytes);
        assert.deepEqual(JSON.parse(strFromU8(files["report.json"])), original);
        const images = Object.keys(files).filter((name) =>
          name.startsWith("images/"),
        );
        assert.equal(images.length, 8);
        for (let i = 0; i < original.evidence_ids.length; i++) {
          const saved = await call("get_evidence", {
            evidence_id: original.evidence_ids[i],
            limit: 1000,
          });
          delete saved.offset;
          delete saved.has_more;
          assert.deepEqual(
            JSON.parse(strFromU8(files[`evidence/${i}.json`])),
            saved,
          );
        }
        const folder = path.join(evidence, scenario.name + "-offline");
        for (const [name, content] of Object.entries(files)) {
          const target = path.join(folder, name);
          await mkdir(path.dirname(target), { recursive: true });
          await writeFile(target, content);
        }
        const parsed = spawnSync(
          "python3",
          [
            "-c",
            "import markdown,sys;print(markdown.markdown(sys.stdin.read(),extensions=['tables']))",
          ],
          { input: strFromU8(files["report.md"]), encoding: "utf8" },
        );
        assert.equal(parsed.status, 0, parsed.stderr);
        const viewer = path.join(folder, "viewer.html");
        await writeFile(
          viewer,
          '<!doctype html><meta charset="utf-8">' + parsed.stdout,
        );
        await send("Network.emulateNetworkConditions", {
          offline: true,
          latency: 0,
          downloadThroughput: 0,
          uploadThroughput: 0,
        });
        await send("Page.navigate", { url: pathToFileURL(viewer).href });
        await wait(
          () =>
            evaluate(
              "document.querySelectorAll('img').length===8&&[...document.images].every(i=>i.complete&&i.naturalWidth>0)",
            ),
          "offline Markdown eight images",
        );
        assert.equal(await evaluate("document.scripts.length"), 0);
        assert.match(
          await evaluate("document.body.innerText"),
          /9007199254740993/,
        );
        await send("Page.navigate", {
          url: pathToFileURL(path.join(folder, "report.html")).href,
        });
        await wait(
          () =>
            evaluate(
              "document.querySelectorAll('[data-chart] svg').length===8",
            ),
          "offline eight SVGs",
        );
        assert.match(
          await evaluate("document.body.innerText"),
          /08:00:00\.123456789/,
        );
        const clip = await evaluate(
          "(()=>{const e=document.querySelector('[data-chart]');e.scrollIntoView();const b=e.getBoundingClientRect();return{x:b.x+scrollX,y:b.y+scrollY,width:b.width,height:b.height,scale:1}})()",
        );
        const screenshot = await send("Page.captureScreenshot", {
          format: "png",
          captureBeyondViewport: true,
          clip,
        });
        await writeFile(
          path.join(evidence, scenario.name + "-offline.png"),
          Buffer.from(screenshot.data, "base64"),
        );
        await send("Network.emulateNetworkConditions", {
          offline: false,
          latency: 0,
          downloadThroughput: -1,
          uploadThroughput: -1,
        });
      } else {
        const text = spawnSync("pdftotext", ["-layout", filename, "-"], {
          encoding: "utf8",
        });
        assert.equal(text.status, 0, text.stderr);
        const plain = text.stdout.replace(/\s/g, "");
        assert(plain.includes(scenario.name + "通用报告"));
        assert(!plain.includes("人工编辑后的修订"));
        assert(plain.includes("9007199254740993"));
        for (const kind of [
          "line",
          "bar",
          "pie",
          "histogram",
          "stack",
          "scatter",
          "box",
          "heatmap",
        ])
          assert(plain.includes(kind + "·" + scenario.name), kind);
        const render = spawnSync(
          "pdftoppm",
          [
            "-f",
            "2",
            "-singlefile",
            "-scale-to",
            "1600",
            "-png",
            filename,
            path.join(evidence, scenario.name + "-pdf-page-2"),
          ],
          { encoding: "utf8" },
        );
        assert.equal(render.status, 0, render.stderr);
        await writeFile(
          path.join(evidence, scenario.name + "-pdf.txt"),
          text.stdout,
        );
      }
    }
    assert.equal(
      (await call("get_report", { report_id: scenario.id })).revision,
      2,
    );
    assert.deepEqual(
      await call("get_report", { report_id: scenario.id, revision: 1 }),
      original,
    );
  }
  assert.equal(browser.exceptions.length, 0);
  await writeFile(
    path.join(evidence, "exports.json"),
    JSON.stringify(
      {
        status: "passed",
        requests,
        formats: 2,
        reports: 3,
        charts: 24,
        browser_download_sha256: true,
        cancelled: true,
        revision_isolation: true,
        offline_open: true,
      },
      null,
      2,
    ),
  );
  console.log(
    "PASS actual browser cancel/download, three saved datasets, all eight charts, both offline formats and immutable edits",
  );
} finally {
  await browser.close();
}
