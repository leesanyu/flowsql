import { readFile, writeFile } from "node:fs/promises";
import assert from "node:assert/strict";
import path from "node:path";
import { login, workspaceRequest } from "./auth_browser.mjs";
import { reportChecks } from "./report_browser.mjs";
import { Browser, wait, pause } from "./cdp.mjs";
const [privateFile, evidence] = process.argv.slice(2),
  settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start(),
  checks = [];
const root = "document";
async function connect(
  document = root,
  principal = "alice",
  checkLoading = false,
) {
  if (!checkLoading) return login(browser, settings, document, principal);
  let paused;
  browser.onEvent = (method, params) => {
    if (method === "Fetch.requestPaused") paused = params;
  };
  await browser.send("Fetch.enable", {
    patterns: [
      { urlPattern: "*/workspace/bootstrap", requestStage: "Request" },
    ],
  });
  const connecting = login(browser, settings, document, principal);
  await wait(() => paused, "登录后bootstrap请求已发出");
  for (const selector of [
    "#connect button.primary",
    "#source-connect",
    "#settings",
  ]) {
    assert.equal(
      await browser.evaluate(
        `(${document}).querySelector('${selector}').disabled`,
      ),
      true,
    );
  }
  await browser.send("Fetch.continueRequest", { requestId: paused.requestId });
  await browser.send("Fetch.disable");
  browser.onEvent = undefined;
  await connecting;
}
try {
  await browser.navigate(settings.direct + "/diagnosis/");
  await wait(
    () => browser.evaluate('!!document.querySelector("#settings")'),
    "独立静态包",
  );
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings").disabled===false'),
    "工作台初始化",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#source").disabled'),
    true,
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#run").disabled'),
    true,
  );
  assert.match(
    await browser.evaluate(
      'document.querySelector("#source-status").textContent',
    ),
    /登录/,
  );
  await browser.click("#new");
  assert.equal(
    await browser.evaluate('document.querySelector("#source").disabled'),
    true,
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#run").disabled'),
    true,
  );
  await browser.click("#settings");
  await browser.fill("[name=principal]", "alice");
  await browser.fill("[name=secret]", "invalid-login-secret");
  await browser.click("#connect button.primary");
  await wait(
    () =>
      browser.evaluate(
        '!!document.querySelector("#connect-error").textContent',
      ),
    "错误登录被拒绝",
  );
  assert.equal(
    await browser.evaluate("document.body.dataset.principal"),
    undefined,
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#source").disabled'),
    true,
  );
  await browser.click("#close-connect");
  await connect(root, "bob");
  assert.match(
    await browser.evaluate(
      'document.querySelector("#source-status").textContent',
    ),
    /没有.*来源/,
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#source").disabled'),
    true,
  );
  await connect(root, "alice", true);
  await browser.click("#scope-button");
  await browser.click("#source-options summary");
  await wait(
    () =>
      browser.evaluate('document.querySelector("#source").options.length===2'),
    "按需加载来源",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#source").options.length'),
    2,
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#source").disabled'),
    false,
  );
  checks.push(
    "inline_connect_disconnected_auth_failure_empty_catalog_and_retry",
  );
  await browser.select("#source", 1);
  await wait(
    () => browser.evaluate('document.querySelector("#run").options.length===2'),
    "真实运行批次",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#run").disabled'),
    false,
  );
  assert.match(
    await browser.evaluate(
      'document.querySelector("#scope-description").textContent',
    ),
    /run-a/,
  );
  assert.match(
    await browser.evaluate('document.querySelector("#connection").textContent'),
    /Agent 不可用/,
  );
  for (const [route, body] of [
    ["/skills", undefined],
    ["/sessions/unavailable/activities", undefined],
    [
      "/sessions/unavailable/pause",
      { request_id: "pause", expected_context_revision: 1 },
    ],
  ]) {
    const response = await (
      await workspaceRequest(settings)
    )("/agent" + route, body);
    assert.equal(
      response.status,
      503,
      "当前 Agent 路由应转发到不可用上游，而非静态 404：" + route,
    );
  }
  checks.push("skill_activity_and_pause_proxy_routes");
  assert.equal(
    await browser.evaluate('document.querySelector("[name=secret]").value'),
    "",
  );
  assert.equal(await browser.evaluate("localStorage.length"), 0);
  await browser.click("#scope-close");
  checks.push("standalone_config_auth_scope_and_partial_outage");
  await wait(
    () =>
      browser.evaluate('document.querySelectorAll("#reports button").length>0'),
    "历史报告列表",
  );
  await browser.click("#reports button");
  await wait(
    () =>
      browser.evaluate('!!document.querySelector("#report-view tbody button")'),
    "实际保存表格",
  );
  await browser.click("#report-view tbody button");
  await wait(
    () => browser.evaluate('!document.querySelector("#selected").hidden'),
    "保存选区绑定",
  );
  assert.match(
    await browser.evaluate('document.querySelector("#selected p").textContent'),
    /关注点/,
  );
  await browser.click("#reports button");
  await wait(
    () => browser.evaluate('document.querySelector("#report-dialog").open'),
    "重新打开所选报告",
  );
  await browser.click("[data-explore-evidence]");
  await wait(
    () =>
      browser.evaluate(
        '!!document.querySelector(".evidence-explorer section table")',
      ),
    "已存证据探索",
  );
  await browser.select('[aria-label="证据排序字段"]', 2);
  await browser.select('[aria-label="证据排序方向"]', 1);
  await browser.click("[data-snapshot-apply]");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector(".evidence-explorer tbody tr td:nth-child(3)")?.textContent==="2"',
      ),
    "已有计算引擎排序",
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelector(".evidence-explorer section").dataset.inputEvidence',
    ),
    settings.evidence_id,
  );
  await browser.select('[aria-label="证据横轴字段"]', 1);
  await browser.select('[aria-label="证据系列字段"]', 1);
  await browser.select('[aria-label="证据图形"]', 1);
  await browser.click("[data-snapshot-apply]");
  await wait(
    () =>
      browser.evaluate(
        '!!document.querySelector(".evidence-explorer .artifact-chart svg")',
      ),
    "证据探索图形",
  );
  await browser.screenshot(path.join(evidence, "evidence-explorer.png"));
  await browser.click("[data-snapshot-close]");
  checks.push("saved_evidence_selection_and_readonly_sort_chart");
  await reportChecks(browser, settings, evidence);
  checks.push("human_edit_revision_conflict_draft_copy_and_real_downloads");

  await browser.screenshot(path.join(evidence, "standalone.png"));
  await browser.navigate(settings.host + "/explore");
  const explore =
    'document.querySelector("iframe[title=数据探索]").contentDocument';
  await wait(
    () =>
      browser.evaluate(
        `!!(${explore})?.querySelector('[aria-label="数据来源"]')`,
      ),
    "嵌入探索",
  );
  await wait(
    () =>
      browser.evaluate(
        `[...(${explore}).querySelector('[aria-label="数据来源"]').options].some(o=>o.textContent.endsWith('.dns_transaction_ipv4_final'))`,
      ),
    "探索目录完成加载",
  );
  const index = await browser.evaluate(
    `[...(${explore}).querySelector('[aria-label="数据来源"]').options].findIndex(o=>o.textContent.endsWith('.dns_transaction_ipv4_final'))`,
  );
  assert.ok(index > 0);
  await browser.select('[aria-label="数据来源"]', index, explore);
  await wait(
    () => browser.evaluate(`!!(${explore}).querySelector('.quick-controls')`),
    "公开DNS视图",
  );
  await wait(
    () =>
      browser.evaluate(
        `(${explore}).querySelector('[aria-label="结果范围"]').textContent.includes('全量计算结果')`,
      ),
    "实际探索绘图",
  );
  const label = await browser.evaluate(
    `(${explore}).querySelector('.table-editor').dataset.kind`,
  );
  assert.equal(label, "database");
  const buttons = await browser.evaluate(
    `[...(${explore}).querySelectorAll('button')].findIndex(b=>b.textContent==='诊断当前数据')`,
  );
  assert.ok(buttons >= 0);
  await browser.click('[aria-label="选择诊断对象"]', explore);
  await browser.click(
    "button:nth-of-type(1)",
    `(${explore}).querySelector('[aria-label="图形对象选区"]')`,
  );
  const diagnoseSelector = await browser.evaluate(
    `(()=>{const b=[...(${explore}).querySelectorAll('button')].find(b=>b.textContent==='诊断当前数据');b.dataset.entry='diagnose';return '[data-entry="diagnose"]'})()`,
  );
  await browser.click(diagnoseSelector, explore);
  const diagnosis =
    'document.querySelector("iframe[title=智能诊断]").contentDocument';
  await wait(
    () => browser.evaluate(`!!(${diagnosis})?.querySelector('#settings')`),
    "嵌入同包工作台",
  );
  await connect(diagnosis);
  await wait(
    () =>
      browser.evaluate(
        `(${diagnosis}).querySelector('#handoff').textContent.includes('确认范围')`,
      ),
    "探索范围交接",
  );
  await browser.click("#handoff button", diagnosis);
  assert.match(
    await browser.evaluate(
      `(${diagnosis}).querySelector('#scope-description').textContent`,
    ),
    /固定筛选/,
  );
  const exact = await browser.evaluate(
    `({actual:JSON.parse((${diagnosis}).querySelector('#scope-details').textContent)[0].filters,expected:JSON.parse((${diagnosis}).querySelector('#handoff pre').textContent).filter(s=>s.type==='filter').flatMap(s=>s.filters)})`,
  );
  assert.deepEqual(
    exact.actual,
    exact.expected,
    "探索交接不得额外添加默认批次",
  );
  await browser.click("#return", diagnosis);
  await wait(
    () => browser.evaluate('location.pathname==="/explore"'),
    "回到原探索",
  );
  assert.equal(
    await browser.evaluate(
      `(${explore}).querySelector('[aria-label="数据来源"]').selectedIndex`,
    ),
    index,
  );
  checks.push("real_mouse_keyboard_public_view_selection_handoff_and_return");
  await browser.screenshot(path.join(evidence, "embedded.png"));
  await browser.send("Emulation.setDeviceMetricsOverride", {
    width: 390,
    height: 844,
    deviceScaleFactor: 1,
    mobile: false,
  });
  await browser.navigate(settings.direct + "/diagnosis/");
  await wait(
    () => browser.evaluate('!!document.querySelector("#question")'),
    "窄屏工作台",
  );
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings")?.disabled===false'),
    "窄屏来源连接入口",
  );
  await browser.click("#settings");
  assert.equal(
    await browser.evaluate('document.querySelector("#connect-dialog").open'),
    true,
  );
  await browser.click("#close-connect");
  assert.equal(
    await browser.evaluate(
      "document.documentElement.scrollWidth<=window.innerWidth",
    ),
    true,
  );
  await browser.screenshot(path.join(evidence, "narrow.png"));
  checks.push("narrow_layout");
  assert.deepEqual(browser.errors, []);
  await writeFile(
    path.join(evidence, "browser.json"),
    JSON.stringify({ status: "passed", checks }, null, 2),
  );
} catch (error) {
  await writeFile(
    path.join(evidence, "last-click.json"),
    JSON.stringify(browser.lastClick ?? null),
  );
  await browser.screenshot(path.join(evidence, "failure.png"));
  await writeFile(
    path.join(evidence, "failure.txt"),
    String(await browser.evaluate("document.body.innerText")),
  );
  await writeFile(
    path.join(evidence, "failure-frames.txt"),
    String(
      await browser.evaluate(
        `[...document.querySelectorAll('iframe')].map(f=>f.contentDocument?.body.innerText).join(String.fromCharCode(10))`,
      ),
    ),
  );
  throw error;
} finally {
  browser.close();
}
