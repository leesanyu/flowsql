import assert from "node:assert/strict";
import { mkdir, readdir } from "node:fs/promises";
import path from "node:path";
import { workspaceRequest } from "./auth_browser.mjs";
import { wait } from "./cdp.mjs";
export async function reportChecks(browser, settings, evidence) {
  const request = await workspaceRequest(settings);
  const call = async (name, args) => {
    const { status, result } = await request("/data-access/call", {
      name,
      arguments: args,
    });
    assert.equal(status, 200, JSON.stringify(result));
    return result;
  };
  await browser.click("[data-pin-block=latency]");
  await browser.click('[aria-label="上移 latency"]');
  await browser.fill('[aria-label="编辑报告标题"]', "人工核对的DNS诊断报告");
  await browser.fill(
    '[aria-label="人工结论"]',
    "需进一步核对服务端日志；当前保存证据不支持认定根因。",
  );
  let delayedList;
  browser.onEvent = (name, event) => {
    if (name !== "Fetch.requestPaused") return;
    if (JSON.parse(event.request.postData || "{}").name === "list_artifacts")
      delayedList = event;
    else browser.send("Fetch.continueRequest", { requestId: event.requestId });
  };
  await browser.send("Fetch.enable", {
    patterns: [{ urlPattern: "*/data-access/call", requestStage: "Response" }],
  });
  await browser.click("[data-draft-save]");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#report-status").textContent.includes("修订 2")',
      ),
    "保存人工修订",
  );
  const saved = await call("get_report", {
    report_id: settings.report_id,
    revision: 2,
  });
  assert.equal(saved.title, "人工核对的DNS诊断报告");
  assert.equal(saved.author.kind, "human");
  assert.match(saved.author.label, /修订 1/);
  assert.equal(saved.blocks[0].block_id, "latency");
  assert.match(saved.blocks.at(-1).text, /人工结论/);
  await wait(() => delayedList, "保存完成后的报告列表刷新仍未返回");
  await browser.click("[data-edit-report]");
  assert.equal(
    await browser.evaluate(
      'document.querySelector("[aria-label=人工结论]").disabled',
    ),
    false,
    "列表刷新不阻塞新草稿输入",
  );
  await browser.fill('[aria-label="人工结论"]', "冲突时必须保留的本地草稿");
  await browser.send("Fetch.continueRequest", {
    requestId: delayedList.requestId,
  });
  await browser.send("Fetch.disable");
  browser.onEvent = null;
  assert.equal(
    await browser.evaluate(
      'document.querySelector("[aria-label=人工结论]").value',
    ),
    "冲突时必须保留的本地草稿",
  );
  const current = structuredClone(saved);
  for (const key of ["report_id", "revision", "owner", "saved_at_ms"])
    delete current[key];
  current.title = "另一个编辑者的修订";
  await call("save_report", {
    request_id: crypto.randomUUID(),
    report_id: settings.report_id,
    expected_revision: 2,
    report: current,
  });
  await browser.click("[data-draft-save]");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#report-editor").textContent.includes("修订冲突")',
      ),
    "并发冲突明确呈现",
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelector("[aria-label=人工结论]").value',
    ),
    "冲突时必须保留的本地草稿",
  );
  assert.match(
    await browser.evaluate('sessionStorage.getItem("diagnosis:alice:draft")'),
    /冲突时必须保留/,
  );
  await browser.screenshot(path.join(evidence, "draft-conflict.png"));
  await browser.click("[data-draft-copy]");
  await wait(
    () =>
      browser.evaluate(
        '!document.querySelector("[data-draft-save]") && document.querySelector("#report-status").textContent.includes("修订 1")',
      ),
    "另存草稿副本",
  );
  const download = path.join(evidence, "downloads");
  await mkdir(download, { recursive: true });
  await browser.send("Page.setDownloadBehavior", {
    behavior: "allow",
    downloadPath: download,
  });
  for (const [format, extension] of [
    ["markdown", ".zip"],
    ["pdf", ".pdf"],
  ]) {
    await browser.click(`[data-export-format=${format}]`);
    await wait(
      () =>
        browser.evaluate(
          'document.querySelector("[data-export-status]").textContent.includes("已开始下载")',
        ),
      "实际导出 " + format,
      65000,
    );
    await wait(
      async () =>
        (await readdir(download)).some((file) => file.endsWith(extension)),
      "下载完成 " + format,
    );
  }
  const listing = await call("list_artifacts", { kind: "report", limit: 100 });
  assert.equal(listing.items.length, 4);
  assert.equal(
    (await call("get_report", { report_id: settings.report_id, revision: 1 }))
      .author.kind,
    "program",
  );
  await browser.screenshot(path.join(evidence, "human-report.png"));
}
