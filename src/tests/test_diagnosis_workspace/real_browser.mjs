import { readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import assert from "node:assert/strict";
import { login, workspaceRequest, openLatestReport } from "./auth_browser.mjs";
import { Browser, wait } from "./cdp.mjs";
const [privateFile, evidence] = process.argv.slice(2),
  settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start(),
  runs = [];
const direct = "document",
  embedded = 'document.querySelector("iframe[title=智能诊断]").contentDocument';
const request = await workspaceRequest(settings);
const connect = (root) => login(browser, settings, root);
async function ask(root, text, label) {
  const previousCount = await browser.evaluate(
    `(${root}).querySelectorAll('#messages .user').length`,
  );
  await browser.fill("#prompt", text, root);
  await browser.click("#send", root);
  await wait(
    () =>
      browser.evaluate(
        `(${root}).querySelectorAll('#messages .user').length>${previousCount}`,
      ),
    "模型请求持久受理",
    20000,
  );
  await wait(
    () =>
      browser.evaluate(
        `/queued|running|completed/.test((${root}).querySelector('#run-status').dataset.state)`,
      ),
    "模型请求已受理",
  );
  const window =
    root === "document"
      ? "window"
      : 'document.querySelector("iframe[title=智能诊断]").contentWindow';
  await wait(
    () =>
      browser.evaluate(
        `${window}.sessionStorage.getItem('diagnosis:analyst:session')!==null`,
      ),
    "持久会话身份",
  );
  const sid = await browser.evaluate(
    `${window}.sessionStorage.getItem('diagnosis:analyst:session')`,
  );
  runs.push({ label, session_id: sid });
  await writeFile(
    path.join(evidence, "runs.json"),
    JSON.stringify(runs, null, 2),
  );
  try {
    await wait(
      () =>
        browser.evaluate(
          `(${root}).querySelector('#send').disabled===false && /completed|failed|waiting_input|interrupted|authorization_required/.test((${root}).querySelector('#run-status').dataset.state)`,
        ),
      "真实模型调查结束",
      210000,
    );
  } finally {
    const { status, result: session } = await request("/agent/sessions/" + sid);
    assert.equal(status, 200);
    await writeFile(
      path.join(evidence, label + "-session.json"),
      JSON.stringify(session, null, 2),
    );
  }
  assert.match(
    await browser.evaluate(
      `(${root}).querySelector('#run-status').dataset.state`,
    ),
    /completed/,
  );
  await openLatestReport(browser, root);
  await wait(
    () =>
      browser.evaluate(
        `!!(${root}).querySelector('#report-view table') && !!(${root}).querySelector('#report-view .artifact-chart svg')`,
      ),
    "真实模型表图可见",
    30000,
  );
  await browser.screenshot(path.join(evidence, label + ".png"));
  return sid;
}
async function openSaved(root, label) {
  const sid = settings.resume_runs.find(
    (run) => run.label === label,
  ).session_id;
  const selector = '#sessions [data-session-id="' + sid + '"]';
  while (
    !(await browser.evaluate(
      `!!(${root}).querySelector(${JSON.stringify(selector)})`,
    ))
  ) {
    assert.equal(
      await browser.evaluate(
        `(${root}).querySelector('#more-sessions').hidden`,
      ),
      false,
    );
    await browser.click("#more-sessions", root);
    await wait(
      () =>
        browser.evaluate(`!(${root}).querySelector('#more-sessions').disabled`),
      "下一页历史",
    );
  }
  await browser.click(selector, root);
  const win =
    root === "document"
      ? "window"
      : 'document.querySelector("iframe[title=智能诊断]").contentWindow';
  await wait(
    () =>
      browser.evaluate(
        `${win}.sessionStorage.getItem('diagnosis:analyst:session')===${JSON.stringify(sid)} && !!(${root}).querySelector('#messages > [data-report-id]')`,
      ),
    "原模型已存调查只读核验",
  );
  await openLatestReport(browser, root);
  await browser.screenshot(path.join(evidence, label + "-final-read.png"));
  return sid;
}
const prompt =
  "核对当前DNS运行的结果分布与观测缺口，保存可核对的原始表格和一张按outcome分组count的柱状图。原始表保留entity_instance_id、__npm_run_id、dns_id、outcome、latency_ns。只查当前范围，保留NULL，不推断未观测时延或根因。计数必须由query_evidence服务端聚合，文字事实须有claims，报告包含候选、反证、缺口和下一步。取得证据后直接保存报告，新报告expected_revision=0，完成后简短回答。";
try {
  let independent;
  if (!settings.resume_runs.length) {
    await browser.navigate(settings.direct + "/diagnosis/");
    await connect(direct);
    await browser.click("#scope-button");
    await browser.click("#source-options summary");
    await wait(
      () =>
        browser.evaluate('document.querySelector("#source").options.length>1'),
      "实际来源目录",
    );
    const index = await browser.evaluate(
      `[...document.querySelector('#source').options].findIndex(o=>o.textContent.includes('dns_transaction_ipv4_final'))`,
    );
    assert.ok(index > 0);
    await browser.select("#source", index);
    await wait(
      () =>
        browser.evaluate(
          'document.querySelector("#run").options.length>0 && document.querySelector("#run").value!==""',
        ),
      "实际NPM运行",
    );
    await browser.click("#scope-close");
    independent = await ask(direct, prompt, "standalone-real");
    const point = await browser.evaluate(
      `(()=>{const section=[...document.querySelectorAll('#report-view [data-block-id]')].find(s=>s.artifactView?.chart&&s.artifactView.model.projections.some(p=>p.value.every(v=>v!==null)));if(!section)throw Error('missing selectable chart');const c=section.querySelector('.artifact-chart');c.scrollIntoView({block:'center'});const p=section.artifactView.model.projections.find(p=>p.value.every(v=>v!==null)),[x,y]=section.artifactView.chart.convertToPixel({seriesIndex:p.seriesIndex},p.value),r=c.getBoundingClientRect();return{x:r.x+x,y:r.y+y};})()`,
    );
    await browser.send("Input.dispatchMouseEvent", {
      type: "mouseMoved",
      ...point,
    });
    await browser.send("Input.dispatchMouseEvent", {
      type: "mousePressed",
      button: "left",
      clickCount: 1,
      ...point,
    });
    await browser.send("Input.dispatchMouseEvent", {
      type: "mouseReleased",
      button: "left",
      clickCount: 1,
      ...point,
    });
    await wait(
      () => browser.evaluate('!document.querySelector("#selected").hidden'),
      "真实模型产物的图形选区",
    );
    assert.equal(
      await ask(
        direct,
        "仅核对当前图形选区中的DNS对象或分组，保留原范围和已保存证据。通过query_evidence验证该选区，保存简短的表图报告，保留NULL与观测缺口；不要推测根因。",
        "selection-real",
      ),
      independent,
    );
  } else {
    runs.push(...settings.resume_runs);
    independent = runs[0].session_id;
  }
  await browser.navigate(settings.host + "/explore");
  const explore =
    'document.querySelector("iframe[title=数据探索]").contentDocument';
  await wait(
    () =>
      browser.evaluate(
        `[...(${explore})?.querySelector('[aria-label="数据来源"]').options||[]].some(o=>o.textContent.endsWith('.npm_dns_transaction_ipv4_final'))`,
      ),
    "真实探索公开DNS视图",
  );
  const sourceIndex = await browser.evaluate(
    `[...(${explore}).querySelector('[aria-label="数据来源"]').options].findIndex(o=>o.textContent.endsWith('.npm_dns_transaction_ipv4_final'))`,
  );
  await browser.select('[aria-label="数据来源"]', sourceIndex, explore);
  await wait(
    () =>
      browser.evaluate(
        `(${explore}).querySelector('[aria-label="横轴"]')?.options.length>1`,
      ),
    "真实探索字段",
  );
  for (const [selector, label] of [
    ["横轴", "outcome"],
    ["聚合", "count"],
    ["纵轴", "entity_instance_id"],
  ]) {
    const option = await browser.evaluate(
      `[...(${explore}).querySelector('[aria-label="${selector}"]').options].findIndex(o=>o.textContent==='${label}')`,
    );
    assert.ok(option >= 0);
    await browser.select(`[aria-label="${selector}"]`, option, explore);
  }
  await browser.evaluate(
    `(()=>{[...(${explore}).querySelectorAll('button')].find(b=>b.textContent==='绘图').dataset.realPlot='';})()`,
  );
  await browser.click("[data-real-plot]", explore);
  await wait(
    () =>
      browser.evaluate(
        `(${explore}).querySelector('[aria-label="结果范围"]')?.textContent.includes('全量计算结果')`,
      ),
    "真实NPM探索绘图",
  );
  await browser.click('[aria-label="选择诊断对象"]', explore);
  await browser.click(
    "button:nth-of-type(1)",
    `(${explore}).querySelector('[aria-label="图形对象选区"]')`,
  );
  await browser.evaluate(
    `(()=>{[...(${explore}).querySelectorAll('button')].find(b=>b.textContent==='诊断当前数据').dataset.realEntry='';})()`,
  );
  await browser.click("[data-real-entry]", explore);
  await connect(embedded);
  await wait(
    () => browser.evaluate(`!!(${embedded}).querySelector('#handoff button')`),
    "探索交接核验",
  );
  await browser.click("#handoff button", embedded);
  const embeddedId = settings.verify_existing
    ? await openSaved(embedded, "embedded-real")
    : await ask(embedded, prompt, "embedded-real");
  assert.notEqual(embeddedId, independent);
  await browser.click("#report-close", embedded);
  await browser.click("#return", embedded);
  await wait(
    () => browser.evaluate('location.pathname==="/explore"'),
    "真实调查返回探索",
  );
  assert.equal(
    await browser.evaluate(
      `(${explore}).querySelector('[aria-label="数据来源"]').selectedIndex`,
    ),
    sourceIndex,
  );
  if (settings.verify_existing) {
    await browser.navigate(settings.direct + "/diagnosis/");
    await connect(direct);
    await openSaved(direct, "selection-real");
  }
  assert.deepEqual(browser.errors, []);
  await writeFile(
    path.join(
      evidence,
      settings.verify_existing ? "browser-final-read.json" : "browser.json",
    ),
    JSON.stringify(
      {
        status: "passed",
        runs,
        checks: settings.verify_existing
          ? [
              "final_exploration_object_popup_real_input",
              "verified_handoff_and_return",
              "existing_real_model_sessions_and_reports_read_without_model_calls",
            ]
          : [
              "standalone_real_dns_model",
              "actual_chart_selection_followup",
              "embedded_exploration_selection_real_dns_model",
              "same_session_and_return",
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
