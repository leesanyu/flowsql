import { readFile, writeFile } from "node:fs/promises";
import assert from "node:assert/strict";
import path from "node:path";
import { login, chooseSource, openLatestReport } from "./auth_browser.mjs";
import { Browser, wait, pause } from "./cdp.mjs";
const [privateFile, evidence] = process.argv.slice(2),
  settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start();
try {
  await browser.navigate(settings.direct + "/diagnosis/");
  await login(browser, settings);
  await chooseSource(browser);
  await wait(
    () => browser.evaluate('document.querySelector("#run").options.length===2'),
    "实际DNS批次",
  );
  await browser.fill("#prompt", "请检查当前运行的DNS事实、时延和缺口。");
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="completed"',
      ),
    "真实Agent完成",
    45000,
  );
  await openLatestReport(browser);
  await wait(
    () =>
      browser.evaluate(
        '!!document.querySelector("[data-block-id=latency] .artifact-chart svg")',
      ),
    "真实表图呈现",
  );
  const session = await browser.evaluate(
    'sessionStorage.getItem("diagnosis:alice:session")',
  );
  const point = await browser.evaluate(
    `(()=>{const section=document.querySelector('[data-block-id=latency]'), c=section.querySelector('.artifact-chart');c.scrollIntoView({block:'center'});const p=section.artifactView.model.projections.find(p=>p.value.every(v=>v!==null));const [x,y]=section.artifactView.chart.convertToPixel({seriesIndex:p.seriesIndex},p.value),r=c.getBoundingClientRect();return {x:r.x+x,y:r.y+y}})()`,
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
    "真实图形点击保存选区",
  );
  await browser.fill(
    "#prompt",
    "仅继续核对这个选区，保留原范围，说明证据和缺口。",
  );
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#messages .user").length===2 && document.querySelector("#run-status").dataset.state==="completed"',
      ),
    "同会话选区追问",
    45000,
  );
  assert.equal(
    await browser.evaluate('sessionStorage.getItem("diagnosis:alice:session")'),
    session,
  );
  await openLatestReport(browser);
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#report-view [data-block-id=rows] tbody tr").length===1',
      ),
    "后续表格仅包含所选对象",
  );
  await browser.screenshot(path.join(evidence, "follow-up.png"));
  await browser.navigate(settings.direct + "/diagnosis/");
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings")?.disabled===false'),
    "刷新入口",
  );
  await login(browser, settings);
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#messages .user").length===2',
      ),
    "刷新恢复会话",
  );
  await openLatestReport(browser);
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#report-view [data-block-id=rows]").length===1',
      ),
    "刷新恢复唯一报告画布",
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelectorAll("#report-view [data-block-id=rows]").length',
    ),
    1,
  );
  await browser.navigate(settings.host + "/explore");
  const explore =
    'document.querySelector("iframe[title=数据探索]").contentDocument';
  await wait(
    () =>
      browser.evaluate(
        `[...(${explore})?.querySelector('[aria-label="数据来源"]').options||[]].some(o=>o.textContent.endsWith('.dns_transaction_ipv4_final'))`,
      ),
    "内嵌实际来源",
  );
  const index = await browser.evaluate(
    `[...(${explore}).querySelector('[aria-label="数据来源"]').options].findIndex(o=>o.textContent.endsWith('.dns_transaction_ipv4_final'))`,
  );
  await browser.select('[aria-label="数据来源"]', index, explore);
  await wait(
    () =>
      browser.evaluate(
        `(${explore}).querySelector('[aria-label="结果范围"]')?.textContent.includes('全量计算结果')`,
      ),
    "内嵌绘图完成",
  );
  await browser.evaluate(
    `(()=>{const b=[...(${explore}).querySelectorAll('button')].find(b=>b.textContent==='诊断当前数据');b.dataset.diagnoseEntry='';})()`,
  );
  await browser.click("[data-diagnose-entry]", explore);
  const diagnosis =
    'document.querySelector("iframe[title=智能诊断]").contentDocument';
  await wait(
    () =>
      browser.evaluate(
        `(${diagnosis})?.querySelector('#settings')?.disabled===false`,
      ),
    "内嵌工作台就绪",
  );
  await login(browser, settings, diagnosis);
  await wait(
    () => browser.evaluate(`!!(${diagnosis}).querySelector('#handoff button')`),
    "内嵌范围核对",
  );
  await browser.click("#handoff button", diagnosis);
  await browser.fill("#prompt", "检查当前探索范围的DNS事实和缺口。", diagnosis);
  await browser.click("#send", diagnosis);
  await wait(
    () =>
      browser.evaluate(
        `(${diagnosis}).querySelector('#run-status').dataset.state==='completed'`,
      ),
    "内嵌真实Agent调查",
    45000,
  );
  const embeddedSession = await browser.evaluate(
    'document.querySelector("iframe[title=智能诊断]").contentWindow.sessionStorage.getItem("diagnosis:alice:session")',
  );
  assert.notEqual(embeddedSession, session);
  await browser.click("#return", diagnosis);
  await wait(
    () => browser.evaluate('location.pathname==="/explore"'),
    "会话返回原探索",
  );
  await browser.evaluate(
    `(()=>{[...document.querySelectorAll('[role=menuitem]')].find(e=>e.textContent.trim()==='智能诊断').dataset.reopenDiagnosis='';})()`,
  );
  await browser.click("[data-reopen-diagnosis]");
  await wait(
    () => browser.evaluate('location.pathname==="/diagnose"'),
    "展开同一工作台",
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelector("iframe[title=智能诊断]").contentWindow.sessionStorage.getItem("diagnosis:alice:session")',
    ),
    embeddedSession,
  );
  assert.equal(
    await browser.evaluate(
      `(${diagnosis}).querySelectorAll('#messages .user').length`,
    ),
    1,
  );
  await browser.screenshot(path.join(evidence, "embedded-session.png"));
  assert.deepEqual(browser.errors, []);
  await writeFile(
    path.join(evidence, "browser.json"),
    JSON.stringify(
      {
        status: "passed",
        session_id: session,
        checks: [
          "real_graph_click",
          "same_session_narrowed_followup",
          "refresh_replay_no_duplicate_blocks",
          "embedded_handoff_session_return_reopen",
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
