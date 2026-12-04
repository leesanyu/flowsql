import { readFile, writeFile } from "node:fs/promises";
import assert from "node:assert/strict";
import path from "node:path";
import { openLatestReport } from "./auth_browser.mjs";
import { Browser, wait } from "./cdp.mjs";

const [privateFile, evidence] = process.argv.slice(2);
const settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start();
const requests = [];
browser.onEvent = (name, payload) => {
  if (name === "Network.requestWillBeSent") requests.push(payload.request);
};
await browser.send("Network.enable");
async function login(name) {
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings").disabled===false'),
    "连接状态可操作",
  );
  await browser.click("#settings");
  await wait(
    () => browser.evaluate('document.querySelector("#connect-dialog").open'),
    "登录窗口",
  );
  await browser.fill("[name=principal]", name);
  await browser.fill("[name=secret]", settings.logins[name]);
  await browser.click("#connect button.primary");
  await wait(
    () =>
      browser.evaluate(
        `document.body.dataset.principal===${JSON.stringify(name)} && !document.querySelector('#connect-dialog').open`,
      ),
    "登录成功并加载本人数据",
  );
}
async function logout() {
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings").disabled===false'),
    "会话恢复完成",
  );
  await browser.click("#settings");
  await browser.click("#logout");
  await wait(
    () => browser.evaluate("!document.body.dataset.principal"),
    "注销立即清理显示投影",
  );
  if (await browser.evaluate('document.querySelector("#connect-dialog").open'))
    await browser.click("#close-connect");
}
try {
  await browser.navigate(settings.direct + "/diagnosis/");
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings")?.disabled===false'),
    "初始登录状态",
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelectorAll("[name=dataToken],[name=agentToken],[name=data],[name=agent]").length',
    ),
    0,
  );
  await login("alice");
  assert.equal(
    await browser.evaluate('document.querySelector("[name=secret]").value'),
    "",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#source").value'),
    "",
  );
  await browser.fill(
    "#prompt",
    "请生成一份DNS事实、候选解释和缺口的调查报告。",
  );
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="completed"',
      ),
    "仅问题启动真实Agent并保存报告",
    45000,
  );
  await openLatestReport(browser);
  await browser.click("[data-edit-report]");
  await browser.fill(
    '[aria-label="人工结论"]',
    "只属于 Alice 的未保存报告草稿",
  );
  await browser.navigate(settings.direct + "/diagnosis/");
  await wait(
    () =>
      browser.evaluate(
        'document.body.dataset.principal==="alice" && document.querySelector("[aria-label=人工结论]")?.value.includes("只属于 Alice")',
      ),
    "Cookie及本人报告草稿自动恢复",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#connect-dialog").open'),
    false,
  );
  assert.equal(
    await browser.evaluate(
      'document.cookie.includes("flowsql_diagnosis_session")',
    ),
    false,
  );
  if (await browser.evaluate('document.querySelector("#report-dialog").open'))
    await browser.click("#report-close");
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings").disabled===false'),
    "初始恢复完成后再延迟历史切换",
  );
  const currentId = await browser.evaluate(
    'sessionStorage.getItem("diagnosis:alice:session")',
  );
  let held;
  const capture = browser.onEvent;
  browser.onEvent = (name, event) => {
    capture(name, event);
    if (name === "Fetch.requestPaused") held = event;
  };
  await browser.send("Fetch.enable", {
    patterns: [
      {
        urlPattern: settings.direct + "/agent/sessions/" + currentId,
        requestStage: "Request",
      },
    ],
  });
  await browser.click(`#sessions [data-session-id="${currentId}"]`);
  await wait(() => held, "Alice调查读取尚未返回");
  assert.equal(
    await browser.evaluate('document.querySelector("#scope-button").disabled'),
    true,
  );
  await logout();
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#report-view").children.length + document.querySelector("#report-editor").children.length + document.querySelector("#messages").children.length',
    ),
    0,
  );
  await login("bob");
  assert.equal(
    await browser.evaluate('document.querySelector("#scope-button").disabled'),
    false,
  );
  await browser.click("#scope-button");
  assert.equal(
    await browser.evaluate('document.querySelector("#scope-dialog").open'),
    true,
  );
  await browser.click("#scope-close");
  await browser.send("Fetch.continueRequest", { requestId: held.requestId });
  await browser.send("Fetch.disable");
  browser.onEvent = capture;
  assert.equal(
    await browser.evaluate("document.body.dataset.principal"),
    "bob",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("[aria-label=人工结论]")'),
    null,
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#reports").querySelectorAll("button").length',
    ),
    0,
  );
  assert.match(
    await browser.evaluate(
      'document.querySelector("#source-status").textContent',
    ),
    /没有.*来源/,
  );
  if (await browser.evaluate('document.querySelector("#report-dialog").open'))
    await browser.click("#report-close");
  await logout();
  await login("alice");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("[aria-label=人工结论]")?.value.includes("只属于 Alice")',
      ),
    "重新登录本人保留未保存草稿",
  );
  const storage = await browser.evaluate(
    "JSON.stringify({local:{...localStorage},session:{...sessionStorage},html:document.documentElement.outerHTML})",
  );
  for (const secret of [
    ...settings.upstream_tokens,
    ...Object.values(settings.logins),
  ])
    assert.equal(storage.includes(secret), false);
  for (const request of requests) {
    if (
      !request.url.startsWith(settings.direct) &&
      !request.url.startsWith(settings.host)
    )
      continue;
    assert.equal(
      Object.keys(request.headers).some(
        (key) => key.toLowerCase() === "authorization",
      ),
      false,
    );
    for (const secret of settings.upstream_tokens)
      assert.equal(JSON.stringify(request).includes(secret), false);
  }
  await browser.click("#resume-draft");
  assert.equal(
    await browser.evaluate('document.querySelector("#report-dialog").open'),
    true,
  );
  await browser.screenshot(path.join(evidence, "authenticated-draft.png"));
  assert.deepEqual(browser.errors, []);
  await writeFile(
    path.join(evidence, "checks.json"),
    JSON.stringify(
      {
        status: "passed",
        checks: [
          "single_login",
          "no_table_required",
          "cookie_refresh",
          "logout_invalidates_projection",
          "principal_isolation",
          "owner_draft_restore",
          "no_upstream_credentials",
          "logout_during_history_read_resets_new_owner_controls",
        ],
      },
      null,
      2,
    ),
  );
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
