import assert from "node:assert/strict";
import { wait } from "./cdp.mjs";

export async function login(
  browser,
  settings,
  root = "document",
  principal = settings.principal || "alice",
) {
  await wait(
    () =>
      browser.evaluate(
        `(${root})?.querySelector('#settings')?.disabled===false`,
      ),
    "诊断登录状态就绪",
  );
  const current = await browser.evaluate(`(${root}).body.dataset.principal`);
  if (current === principal) return;
  if (current) {
    await browser.click("#settings", root);
    await browser.click("#logout", root);
    await wait(
      () => browser.evaluate(`!(${root}).body.dataset.principal`),
      "退出原账号",
    );
  }
  await browser.click("#settings", root);
  await browser.fill("[name=principal]", principal, root);
  await browser.fill("[name=secret]", settings.logins[principal], root);
  await browser.click("#connect button.primary", root);
  await wait(
    () =>
      browser.evaluate(
        `(${root}).body.dataset.principal===${JSON.stringify(principal)} && !(${root}).querySelector('#connect-dialog').open`,
      ),
    "本人数据加载完成",
  );
}

// An independent HTTP client for checking saved revisions and concurrent edits.
export async function workspaceRequest(settings) {
  const principal = settings.principal || "alice";
  const response = await fetch(settings.direct + "/workspace/login", {
    method: "POST",
    headers: { "Content-Type": "application/json", Origin: settings.direct },
    body: JSON.stringify({ principal, secret: settings.logins[principal] }),
  });
  assert.equal(response.status, 200, "独立验证客户端登录");
  const cookie = response.headers.getSetCookie()[0].split(";")[0];
  return async (path, body) => {
    const response = await fetch(settings.direct + path, {
      method: body === undefined ? "GET" : "POST",
      headers: {
        Cookie: cookie,
        Origin: settings.direct,
        "Content-Type": "application/json",
      },
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    return { status: response.status, result: await response.json() };
  };
}

export async function chooseSource(browser, index = 1, root = "document") {
  await browser.click("#scope-button", root);
  if (
    !(await browser.evaluate(`(${root}).querySelector('#source-options').open`))
  )
    await browser.click("#source-options summary", root);
  await wait(
    () =>
      browser.evaluate(`(${root}).querySelector('#source').options.length>1`),
    "按需来源目录",
  );
  await browser.select("#source", index, root);
  await wait(
    () =>
      browser.evaluate(`(${root}).querySelector('#run').options.length===2`),
    "实际DNS批次",
  );
  await browser.click("#scope-close", root);
}
export async function openLatestReport(browser, root = "document") {
  await wait(
    () =>
      browser.evaluate(
        `!!(${root}).querySelector('#messages > [data-report-id]') && [...(${root}).querySelectorAll('.evidence-preview')].every(p=>!p.textContent.includes('读取已保存证据…'))`,
      ),
    "真实保存报告引用",
  );
  const reference = await browser.evaluate(
    `(()=>{const b=[...(${root}).querySelectorAll('#messages > [data-report-id]')].at(-1);return {id:b.dataset.reportId, revision:b.dataset.revision};})()`,
  );
  await browser.click(`#messages > [data-report-id="${reference.id}"]`, root);
  assert.equal(
    await browser.evaluate(`(${root}).querySelector('#report-dialog').open`),
    true,
    JSON.stringify(browser.lastClick),
  );
  await wait(
    () =>
      browser.evaluate(
        `(${root}).querySelector('#report-view').dataset.reportId===${JSON.stringify(reference.id)} && !!(${root}).querySelector('[data-edit-report]')`,
      ),
    "按需打开完整报告",
  );
}
