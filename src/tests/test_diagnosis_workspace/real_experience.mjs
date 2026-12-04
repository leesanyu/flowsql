import assert from "node:assert/strict";
import { readFile, writeFile, mkdir, readdir } from "node:fs/promises";
import path from "node:path";
import { Browser, wait } from "./cdp.mjs";
import { login, workspaceRequest, openLatestReport } from "./auth_browser.mjs";
const [privateFile, evidence] = process.argv.slice(2),
  settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start(),
  request = await workspaceRequest(settings),
  checks = [];
const records = JSON.parse(await readFile(settings.ledger, "utf8"));
const persist = () =>
  writeFile(settings.ledger, JSON.stringify(records, null, 2));
const state = () =>
  browser.evaluate('document.querySelector("#run-status").dataset.state');
const sid = () =>
  browser.evaluate('sessionStorage.getItem("diagnosis:alice:session")');
let session;
async function round(label, text, { steer = false, report = false } = {}) {
  const spent = records.reduce((sum, r) => sum + r.charged_or_reserved_usd, 0);
  assert.ok(
    spent + 1.5 <= 6 && settings.prior_usd + spent + 1.5 <= 50,
    "模型预算耗尽，未发送请求",
  );
  const record = {
    run: settings.run,
    label,
    charged_or_reserved_usd: 1.5,
    state: "reserved",
    actual_bill_usd: null,
  };
  records.push(record);
  await persist();
  const previous = session?.run_id;
  try {
    if (report) await browser.click("#report-button");
    else {
      await browser.fill("#prompt", text);
      await browser.click("#send");
    }
    await wait(async () => {
      const id = await sid();
      if (!id) return false;
      session = (await request("/agent/sessions/" + id)).result;
      return (
        session.run_id !== previous &&
        ["queued", "running", "waiting_input", "completed"].includes(
          session.state,
        )
      );
    }, "真实模型请求已持久受理");
    record.session_id = session.session_id;
    record.run_id = session.run_id;
    await persist();
    if (steer) {
      await wait(
        async () => {
          session = (await request("/agent/sessions/" + session.session_id))
            .result;
          return (
            session.state === "running" && session.usage.model_request_pending
          );
        },
        "模型执行期间补充线索",
        30000,
      );
      await wait(
        () =>
          browser.evaluate('document.querySelector("#send").disabled===false'),
        "运行中输入入口就绪",
      );
      await browser.fill(
        "#prompt",
        "重点比较东区，但保留西区作对照；保留未匹配客户和未知金额。促销字段只是当前快照，不要据此认定因果。先回答，不生成报告。",
      );
      await browser.click("#send");
      await wait(
        () =>
          browser.evaluate(
            '!!document.querySelector(".activity[data-kind=control][data-application-status=accepted]")',
          ),
        "补充待应用",
      );
      await browser.fill("#prompt", "等待结果时继续编写的未发送线索");
      await browser.screenshot(path.join(evidence, "running-steering.png"));
    }
    await wait(
      async () => {
        session = (await request("/agent/sessions/" + session.session_id))
          .result;
        return !["queued", "running", "pausing", "cancelling"].includes(
          session.state,
        );
      },
      "真实模型有界执行结束",
      195000,
    );
    await wait(
      async () => (await state()) === session.state,
      "页面投影实际终态",
    );
    assert.ok(
      ["completed", "waiting_input"].includes(session.state),
      JSON.stringify({
        state: session.state,
        error: session.error,
        pending_input: session.pending_input,
      }),
    );
    if (steer) {
      assert.ok(
        session.messages.some(
          (m) =>
            m.text.startsWith("重点比较东区") &&
            m.application_status === "applied",
        ),
      );
      assert.equal(
        await browser.evaluate('document.querySelector("#prompt").value'),
        "等待结果时继续编写的未发送线索",
      );
    }
    return session;
  } finally {
    if (record.session_id) {
      session = (await request("/agent/sessions/" + record.session_id)).result;
      await writeFile(
        path.join(evidence, label + "-session.json"),
        JSON.stringify(session, null, 2),
      );
      record.state = session.state;
      record.usage = session.usage;
      if (
        !["queued", "running", "pausing", "cancelling"].includes(
          session.state,
        ) &&
        !session.usage.model_request_pending &&
        typeof session.usage.estimated_usd === "number"
      )
        record.charged_or_reserved_usd = session.usage.estimated_usd;
    }
    await persist();
  }
}
try {
  await browser.navigate(settings.direct + "/diagnosis/");
  await login(browser, settings);
  assert.equal(
    await browser.evaluate('document.querySelector("#source").value'),
    "",
  );
  await round(
    "investigate",
    "12月2日销售额为什么比12月1日低？请从当前授权数据域自行发现来源，跨客户和地区核对，寻找反证和信息缺口。保存逐笔关联证据，保留销售ID、客户ID、日期、金额、地区ID、地区标签和促销状态，未匹配客户与未知金额不能丢失；同时给出按日期的服务端销售额汇总。先给简短调查答复，区分事实、候选原因、反证和缺口，不生成报告或额外图表。",
    { steer: true },
  );
  if (session.state === "waiting_input")
    await round(
      "clarify",
      "业务口径确认：比较2026年12月1日与12月2日；销售记录的客户编号指向客户维表同一客户主键，客户的地区编号指向地区维表唯一主键。以销售为左侧保留未匹配记录；金额单位相同，NULL表示未知；促销状态是当前快照，缺少变更时间，不能据此认定因果。请继续并保留对照，不生成报告。",
    );
  assert.equal(session.state, "completed");
  assert.ok(session.adopted_skills["flowsql-source-correlation"]);
  assert.equal(
    session.artifacts.some((a) => a.kind === "report_id"),
    false,
  );
  checks.push(
    "question_only_three_source_investigation",
    "real_running_steering_applied",
    "ordinary_answer_without_report",
  );
  await wait(
    () =>
      browser.evaluate('!!document.querySelector(".evidence-preview table")'),
    "中间证据已就地显示",
  );
  await browser.screenshot(path.join(evidence, "investigation-light.png"));
  await browser.click("#messages .activity[data-kind=skill] .skill-chip");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#detail-dialog").open && document.querySelector("#detail-body").textContent.includes("关联")',
      ),
    "真实已采用Skill内容",
  );
  await browser.screenshot(path.join(evidence, "adopted-skill.png"));
  await browser.click("#detail-close");
  const before = session.artifacts
    .filter((a) => a.kind === "evidence_id")
    .map((a) => a.id);
  await writeFile(
    path.join(evidence, "before-report.json"),
    JSON.stringify(session, null, 2),
  );
  await round("report", null, { report: true });
  assert.equal(session.state, "completed");
  const reports = session.artifacts.filter((a) => a.kind === "report_id");
  assert.ok(reports.length);
  await openLatestReport(browser);
  await browser.screenshot(path.join(evidence, "requested-report.png"));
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
      "真实报告导出" + format,
      65000,
    );
    await wait(
      async () =>
        (await readdir(download)).some((file) => file.endsWith(extension)),
      "下载完成",
    );
  }
  checks.push("explicit_report_and_browser_markdown_pdf_exports");
  await browser.navigate(settings.host + "/diagnose");
  const root =
    'document.querySelector("iframe[title=智能诊断]").contentDocument';
  await wait(
    () => browser.evaluate(`!!(${root})?.querySelector('#settings')`),
    "主站实际内嵌入口",
  );
  await login(browser, settings, root);
  await browser.click(
    `#sessions [data-session-id="${session.session_id}"]`,
    root,
  );
  await wait(
    () =>
      browser.evaluate(
        `(${root}).querySelector('#run-status').dataset.state==='completed'`,
      ),
    "内嵌读取同一真实调查",
  );
  await openLatestReport(browser, root);
  await browser.screenshot(path.join(evidence, "embedded-report.png"));
  assert.deepEqual(browser.errors, []);
  await writeFile(
    path.join(evidence, "browser.json"),
    JSON.stringify(
      {
        checks,
        session_id: session.session_id,
        report_id: reports.at(-1).id,
        before_evidence_ids: before,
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
