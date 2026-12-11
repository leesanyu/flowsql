import { readFile, writeFile } from "node:fs/promises";
import assert from "node:assert/strict";
import path from "node:path";
import { Browser, wait } from "./cdp.mjs";
import { login, workspaceRequest } from "./auth_browser.mjs";
const [privateFile, evidence] = process.argv.slice(2),
  settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start();
const requests = [];
browser.onEvent = (name, event) => {
  if (name === "Network.requestWillBeSent") requests.push(event.request);
};
await browser.send("Network.enable");
try {
  await browser.navigate(settings.direct + "/diagnosis/");
  await login(browser, settings);
  assert.equal(
    await browser.evaluate('document.querySelector("#source").value'),
    "",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#welcome").hidden'),
    false,
  );
  assert.equal(
    await browser.evaluate('document.querySelector(".canvas")'),
    null,
  );
  assert.equal(
    requests.some((r) => new URL(r.url).pathname === "/workspace/sources"),
    false,
  );
  assert.equal(
    requests.some(
      (r) => r.postData && JSON.parse(r.postData).name === "get_report",
    ),
    false,
  );
  await browser.click("[data-starter]");
  assert.notEqual(
    await browser.evaluate('document.querySelector("#prompt").value'),
    "",
  );
  await browser.fill(
    "#prompt",
    "过程验收：请核对当前DNS事实、缺口并保存原始证据，不需要报告。",
  );
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#messages .user").length===1',
      ),
    "问题已显示",
  );
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll(".evidence-preview tbody tr").length===3 && document.querySelector("#run-status").dataset.state==="running"',
      ),
    "运行中已呈现真实中间证据",
  );
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="completed"',
      ),
    "调查完成",
    45000,
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#messages .agent-answer .markdown h2")!==null',
    ),
    true,
  );
  assert.equal(await browser.evaluate("window.injected"), undefined);
  assert.ok(
    (await browser.evaluate('document.querySelectorAll(".activity").length')) >
      3,
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelectorAll(".evidence-preview tbody tr").length',
    ),
    3,
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#skill-count").textContent',
    ),
    "1",
  );
  const request = await workspaceRequest(settings),
    sid = await browser.evaluate(
      'sessionStorage.getItem("diagnosis:alice:session")',
    );
  const { result: session } = await request("/agent/sessions/" + sid),
    { result: activityPage } = await request(
      "/agent/sessions/" + sid + "/activities?limit=100",
    );
  assert.equal(
    session.artifacts.some((a) => a.kind === "report_id"),
    false,
  );
  const rendered = await browser.evaluate(
    '[...document.querySelectorAll(".activity")].map(a=>({id:a.dataset.activityId,state:a.dataset.state}))',
  );
  for (const item of rendered)
    assert.equal(
      activityPage.items.find((a) => a.activity_id === item.id)?.status,
      item.state,
    );
  assert.ok(
    activityPage.items.find((a) => a.kind === "skill").details.content_hash,
  );
  await browser.click(".skill-chip");
  assert.doesNotMatch(
    await browser.evaluate(
      'document.querySelector("#detail-body .markdown").textContent',
    ),
    /name: flowsql-|description:|license: MIT/,
  );
  assert.match(
    await browser.evaluate(
      'document.querySelector("#detail-body").textContent',
    ),
    /DNS/,
  );
  for (const type of ["keyDown", "keyUp"])
    await browser.send("Input.dispatchKeyEvent", {
      type,
      key: "Escape",
      code: "Escape",
      windowsVirtualKeyCode: 27,
    });
  await wait(
    () => browser.evaluate('!document.querySelector("#detail-dialog").open'),
    "Escape关闭详情",
  );
  assert.equal(
    await browser.evaluate(
      'document.activeElement.classList.contains("skill-chip")',
    ),
    true,
  );
  await browser.click(".activity[data-kind=evidence] .reference-button");
  await wait(
    () => browser.evaluate('!!document.querySelector("#detail-body table")'),
    "按需证据详情",
  );
  await browser.click("#detail-close");
  await browser.screenshot(path.join(evidence, "process-light-1440.png"));
  await browser.click("#theme");
  await browser.screenshot(path.join(evidence, "process-dark-1440.png"));
  assert.equal(
    await browser.evaluate('document.querySelector("#report-dialog").open'),
    false,
  );
  await browser.click("#skills-button");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#detail-dialog").open && document.querySelectorAll(".skill-card").length===3',
      ),
    "打开实际Skill目录",
  );
  assert.equal(
    await browser.evaluate('document.querySelectorAll(".skill-card").length>0'),
    true,
  );
  await browser.click("#detail-close");
  assert.equal(
    await browser.evaluate('document.querySelector("#detail-dialog").open'),
    false,
  );
  // Real persisted revisions exercise report paging without fetching each report.
  const eid = session.artifacts.find((a) => a.kind === "evidence_id").id;
  let reportId;
  for (let revision = 0; revision < 21; revision++) {
    const { status, result } = await request("/data-access/call", {
      name: "save_report",
      arguments: {
        request_id: crypto.randomUUID(),
        expected_revision: revision,
        ...(reportId ? { report_id: reportId } : {}),
        report: {
          title: `分页报告 ${revision + 1}`,
          context: {
            revision: "list-fixture",
            purpose: "分页验收",
            observation: "historical",
          },
          evidence_ids: [eid],
          blocks: [
            { block_id: "rows", kind: "table", evidence_id: eid, mapping: {} },
          ],
          findings: [],
          author: { kind: "program" },
        },
      },
    });
    assert.equal(status, 200, JSON.stringify(result));
    reportId = result.report_id;
  }
  const requestStart = requests.length;
  await browser.click("#refresh");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#reports button").length===20 && !document.querySelector("#more-reports").hidden',
      ),
    "报告第一页摘要",
  );
  await browser.click("#more-reports");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#reports button").length===21 && document.querySelector("#more-reports").hidden',
      ),
    "报告第二页无漏项",
  );
  assert.equal(
    new Set(
      await browser.evaluate(
        '[...document.querySelectorAll("#reports button")].map(b=>b.dataset.reportId+":"+b.dataset.revision)',
      ),
    ).size,
    21,
  );
  assert.equal(
    requests
      .slice(requestStart)
      .some((r) => r.postData && JSON.parse(r.postData).name === "get_report"),
    false,
  );
  assert.equal(
    requests.some((r) => new URL(r.url).pathname === "/workspace/sources"),
    false,
  );
  await browser.click("#scope-button");
  await browser.click("#source-options summary");
  await wait(
    () =>
      browser.evaluate('document.querySelector("#source").options.length>1'),
    "按需加载真实来源目录",
  );
  await browser.click("#scope-close");
  await browser.send("Emulation.setDeviceMetricsOverride", {
    width: 2048,
    height: 1152,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await browser.screenshot(path.join(evidence, "process-dark-2048.png"));
  await browser.click("#theme");
  await browser.screenshot(path.join(evidence, "process-light-2048.png"));
  await browser.send("Emulation.setDeviceMetricsOverride", {
    width: 390,
    height: 844,
    deviceScaleFactor: 1,
    mobile: false,
  });
  assert.equal(
    await browser.evaluate(
      "document.documentElement.scrollWidth<=window.innerWidth",
    ),
    true,
  );
  await browser.screenshot(path.join(evidence, "process-narrow.png"));
  await browser.send("Emulation.setDeviceMetricsOverride", {
    width: 1440,
    height: 1000,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await browser.click("#new");
  await browser.fill("#prompt", "失败验收：核对服务实际失败状态");
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="failed" && !!document.querySelector("#error").textContent',
      ),
    "真实失败就地呈现",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#run-status").textContent'),
    "执行失败",
  );
  assert(await browser.evaluate(`[...document.querySelectorAll('.tool-group')].every(e=>!e.open)`),'failure does not expand process groups');
  await browser.fill('#prompt','保留这个追问草稿');
  const space=await browser.evaluate(`document.querySelector('.conversation-scroll').clientHeight`);
  await browser.evaluate(`Object.defineProperty(navigator,'clipboard',{value:{writeText:async text=>window.__errorCopy=text}})`);
  await browser.click('#error .ui-help-trigger');
  await wait(()=>browser.evaluate(`!!document.querySelector('dialog.ui-dialog[open] .ui-dialog-body')?.textContent.trim()`),'complete failure details');
  await browser.click('dialog.ui-dialog[open] .ui-dialog-header button');
  await wait(()=>browser.evaluate(`!!window.__errorCopy`),'copy full failure');
  await browser.click('dialog.ui-dialog[open] [aria-label^="关闭"]');
  assert.equal(await browser.evaluate(`document.querySelector('#prompt').value`),'保留这个追问草稿');
  assert.equal(await browser.evaluate(`document.querySelector('.conversation-scroll').clientHeight`),space);
  assert(await browser.evaluate(`document.activeElement.matches('#error .ui-help-trigger')`),'failure focus returns');
  await writeFile(
    path.join(evidence, "checks.json"),
    JSON.stringify(
      {
        status: "passed",
        checks: [
          "problem_first",
          "optional_source",
          "no_blank_canvas",
          "actual_answer_markdown",
          "skill_drawer",
          "narrow_no_overflow",
        ],
      },
      null,
      2,
    ),
  );
  assert.deepEqual(browser.errors, []);
} catch (error) {
  await browser.screenshot(path.join(evidence, "failure.png"));
  await writeFile(
    path.join(evidence, "failure.txt"),
    String(await browser.evaluate("document.body.innerText")),
  );
  throw error;
} finally {
  browser.close();
}
