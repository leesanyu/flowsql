import assert from "node:assert/strict";
import { readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import { Browser, wait, pause } from "./cdp.mjs";
import { login, workspaceRequest } from "./auth_browser.mjs";
const [privateFile, evidence] = process.argv.slice(2),
  settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start(),
  checks = [];
const state = () =>
  browser.evaluate('document.querySelector("#run-status").dataset.state');
const sid = () =>
  browser.evaluate('sessionStorage.getItem("diagnosis:alice:session")');
const prompt = () =>
  browser.evaluate('document.querySelector("#prompt").value');
async function completed() {
  await wait(
    async () => (await state()) === "completed",
    "实际调查完成",
    45000,
  );
}
async function ask(text) {
  await browser.fill("#prompt", text);
  await browser.click("#send");
  await wait(
    async () => ["queued", "running"].includes(await state()),
    "调查执行中",
  );
}
async function select(id) {
  await wait(
    () =>
      browser.evaluate(
        `!!document.querySelector('#sessions [data-session-id="${id}"]')`,
      ),
    "历史包含调查",
  );
  await browser.click(`#sessions [data-session-id="${id}"]`);
  await wait(
    async () =>
      (await sid()) === id && ![undefined, ""].includes(await state()),
    "切换到实际会话",
  );
}
try {
  await browser.navigate(settings.direct + "/diagnosis/");
  await login(browser, settings);
  const request = await workspaceRequest(settings);
  await browser.click("#scope-button");
  await browser.fill("#scope-time", "最近七天");
  await browser.fill("#scope-entities", "全部观测");
  await browser.click("#scope-apply");
  await ask("过程验收：初始调查");
  await completed();
  const a = await sid();
  await browser.fill("#prompt", "会话 A 尚未发送的草稿");
  await browser.click("#new");
  await browser.fill("#prompt", "新调查槽的草稿");
  await select(a);
  assert.equal(await prompt(), "会话 A 尚未发送的草稿");
  await browser.click("#scope-button");
  assert.equal(
    await browser.evaluate('document.querySelector("#scope-time").value'),
    "最近七天",
  );
  await browser.click("#scope-close");
  await browser.navigate(settings.direct + "/diagnosis/");
  await login(browser, settings);
  await wait(
    async () =>
      (await sid()) === a && (await prompt()) === "会话 A 尚未发送的草稿",
    "刷新恢复本会话草稿",
  );
  checks.push("per_session_and_refresh_drafts");

  // Hold an accepted create response while the user types and switches away.
  await browser.click("#new");
  assert.equal(await prompt(), "新调查槽的草稿");
  let held;
  browser.onEvent = (name, event) => {
    if (name === "Fetch.requestPaused") held = event;
  };
  await browser.send("Fetch.enable", {
    patterns: [{ urlPattern: "*/agent/sessions", requestStage: "Response" }],
  });
  await browser.fill("#prompt", "过程验收 慢速：新调查保留缺失值");
  await browser.click("#send");
  await wait(() => held, "创建响应已受理但未到达浏览器");
  await browser.fill("#prompt", "创建过程中继续输入的草稿");
  await select(a);
  const reply = await browser.send("Fetch.getResponseBody", {
    requestId: held.requestId,
  });
  const b = JSON.parse(
    reply.base64Encoded
      ? Buffer.from(reply.body, "base64").toString()
      : reply.body,
  ).session.session_id;
  await select(b);
  assert.equal(
    await prompt(),
    "创建过程中继续输入的草稿",
    "从历史识别已经保存的原创建请求",
  );
  await browser.fill("#prompt", "从历史继续输入的草稿");
  await select(a);
  await browser.send("Fetch.continueRequest", { requestId: held.requestId });
  await browser.send("Fetch.disable");
  browser.onEvent = null;
  await wait(
    () =>
      browser.evaluate(
        `!!document.querySelector('#sessions [data-session-id="${b}"]')`,
      ),
    "迟到创建结果仅更新历史",
  );
  assert.equal(await sid(), a);
  assert.equal(await prompt(), "会话 A 尚未发送的草稿");
  await select(b);
  assert.equal(await prompt(), "从历史继续输入的草稿");
  await browser.click("#scope-button");
  assert.equal(
    await browser.evaluate('document.querySelector("#scope-time").value'),
    "",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#scope-entities").value'),
    "",
  );
  await browser.click("#scope-close");
  checks.push("scope_form_follows_current_session");
  checks.push("late_creation_does_not_switch_or_clear_other_session");

  await browser.fill("#prompt", "过程验收：关注 NULL，不要补零");
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        '!!document.querySelector(".activity[data-kind=control][data-application-status=accepted]")',
      ),
    "运行中补充待应用",
  );
  await browser.fill("#prompt", "运行中仍可继续编写的下一条线索");
  await wait(
    () =>
      browser.evaluate(
        '!!document.querySelector(".activity[data-kind=control][data-application-status=applied]")',
      ),
    "补充实际已应用",
    30000,
  );
  await completed();
  assert.equal(await prompt(), "运行中仍可继续编写的下一条线索");
  assert.match(
    await browser.evaluate(
      'document.querySelector(".activity[data-kind=control][data-application-status=applied]").textContent',
    ),
    /关注 NULL/,
  );
  checks.push("accepted_applied_public_control_and_uninterrupted_input");

  await ask("过程验收 慢速：核对暂停与继续");
  await browser.click("#pause");
  await wait(
    async () => ["pausing", "paused"].includes(await state()),
    "暂停请求实际受理",
  );
  await wait(
    async () => (await state()) === "paused",
    "在调度边界实际暂停",
    30000,
  );
  await browser.fill("#prompt", "暂停期间保留的草稿");
  await browser.click("#pause");
  await wait(
    async () => ["queued", "running"].includes(await state()),
    "继续后重新接收状态",
  );
  await completed();
  assert.equal(await prompt(), "暂停期间保留的草稿");
  checks.push("pause_continue_resumes_polling");

  // The response for a previous history choice must not replace the new choice.
  held = null;
  browser.onEvent = (name, event) => {
    if (name === "Fetch.requestPaused") held = event;
  };
  await browser.send("Fetch.enable", {
    patterns: [
      {
        urlPattern: settings.direct + "/agent/sessions/" + a,
        requestStage: "Request",
      },
    ],
  });
  await browser.click(`#sessions [data-session-id="${a}"]`);
  await wait(() => held, "旧会话读取延迟");
  assert.equal(
    await browser.evaluate(
      '["send","pause","cancel","scope-button"].every(id=>document.getElementById(id).disabled)',
    ),
    true,
  );
  await select(b);
  await browser.send("Fetch.continueRequest", { requestId: held.requestId });
  await browser.send("Fetch.disable");
  browser.onEvent = null;
  await pause(100);
  assert.equal(await sid(), b);
  assert.equal(await prompt(), "暂停期间保留的草稿");
  checks.push("late_history_snapshot_isolated");

  await browser.click("#new");
  await ask("待输入验收：需要明确关注范围");
  await wait(async () => (await state()) === "waiting_input", "真实待输入状态");
  const c = await sid(),
    before = (await request("/agent/sessions/" + c)).result;
  const qid = before.pending_input.question_id;
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#pending-question").dataset.question',
    ),
    qid,
  );
  await browser.click("#pending-question button");
  await browser.click("#prompt");
  await browser.send("Input.imeSetComposition", {
    text: "中文组合中",
    selectionStart: 5,
    selectionEnd: 5,
  });
  await browser.key("Enter");
  assert.equal(
    (await request("/agent/sessions/" + c)).result.messages.length,
    1,
    "IME提交候选不会发送调查请求",
  );
  await browser.send("Input.imeSetComposition", {
    text: "",
    selectionStart: 0,
    selectionEnd: 0,
  });
  await browser.click("#pending-question button");
  await browser.send("Input.dispatchKeyEvent", {
    type: "keyDown",
    key: "Enter",
    code: "Enter",
    windowsVirtualKeyCode: 13,
    modifiers: 8,
    text: "\r",
    unmodifiedText: "\r",
  });
  await browser.send("Input.dispatchKeyEvent", {
    type: "keyUp",
    key: "Enter",
    code: "Enter",
    windowsVirtualKeyCode: 13,
    modifiers: 8,
  });
  assert.ok((await prompt()).includes("\n"), "Shift+Enter保留换行");
  await browser.click("#pending-question button");
  await browser.click("#send");
  await wait(
    async () => ["queued", "running"].includes(await state()),
    "携带question_id回答",
  );
  await completed();
  const answered = (await request("/agent/sessions/" + c)).result;
  assert.equal(answered.messages.at(-1).reply_to_question_id, qid);
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#pending-question").hidden',
    ),
    true,
  );
  checks.push("actual_ime_shift_enter_and_question_identity");
  const baseline = (await request("/agent/sessions/" + c)).result;
  assert.equal(
    baseline.artifacts.some((a) => a.kind === "report_id"),
    false,
  );
  await browser.click(
    "#messages .agent-answer:last-of-type [data-evidence-id]",
  );
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("[data-select-evidence-row]").length===3',
      ),
    "中间证据可直接选择",
  );
  await browser.click('[data-select-evidence-row="2"]');
  await wait(
    () =>
      browser.evaluate(
        '!document.querySelector("#selected").hidden && !document.querySelector("#detail-dialog").open',
      ),
    "中间证据关注点已保存",
  );
  const local = await browser.evaluate(
    `JSON.parse(sessionStorage.getItem('diagnosis:alice:investigation:${c}'))`,
  );
  assert.ok(local.selected.selection_id);
  const direct = (
    await request("/data-access/call", {
      name: "get_selection",
      arguments: { selection_id: local.selected.selection_id },
    })
  ).result;
  assert.equal(direct.report_id, undefined);
  assert.equal(direct.values.includes(null), true);
  assert.deepEqual(direct.rows, [2]);
  await browser.navigate(settings.direct + "/diagnosis/");
  await login(browser, settings);
  await wait(
    () => browser.evaluate('!document.querySelector("#selected").hidden'),
    "刷新恢复已选择的证据",
  );
  await ask("过程验收：继续核对所选对象，保留未知时延与全部来源依据");
  await completed();
  const followed = (await request("/agent/sessions/" + c)).result;
  assert.equal(
    followed.context.focus.selection_refs.at(-1),
    direct.selection_id,
  );
  assert.equal(
    followed.artifacts.some((a) => a.kind === "report_id"),
    false,
  );
  const finalId = followed.artifacts
    .filter((a) => a.kind === "evidence_id")
    .at(-1).id;
  const observed = (
    await request("/data-access/call", {
      name: "get_evidence",
      arguments: { evidence_id: finalId },
    })
  ).result;
  assert.equal(observed.total_rows, 1);
  assert.equal(observed.rows[0].includes(null), true);
  checks.push("intermediate_evidence_selection_without_report_and_refresh");

  // Reconnect with a genuinely expired cursor: the server returns its own 409
  // snapshot, and the browser must rebuild activities without replacing drafts.
  held = null;
  browser.onEvent = (name, event) => {
    if (name === "Fetch.requestPaused") held = event;
  };
  await browser.send("Fetch.enable", {
    patterns: [
      {
        urlPattern: settings.direct + "/agent/sessions/" + c + "/events*",
        requestStage: "Request",
      },
    ],
  });
  await ask("过程验收 慢速：核对事件窗口重建");
  await wait(() => held, "事件读取暂缓");
  await browser.fill("#prompt", "窗口重建仍保留的下一条线索");
  await wait(
    async () =>
      (await request("/agent/sessions/" + c)).result.state === "completed",
    "后台完成并超过八条保留事件",
    45000,
  );
  const expired = await request("/agent/sessions/" + c + "/events?after=0");
  assert.equal(expired.status, 409);
  assert.equal(expired.result.error.code, "RESYNC_REQUIRED");
  await browser.send("Fetch.continueRequest", {
    requestId: held.requestId,
    url: settings.direct + "/agent/sessions/" + c + "/events?after=0",
  });
  await browser.send("Fetch.disable");
  browser.onEvent = null;
  await completed();
  assert.equal(await prompt(), "窗口重建仍保留的下一条线索");
  assert.equal(
    await browser.evaluate(
      'JSON.parse(sessionStorage.getItem("diagnosis:alice:investigation:' +
        c +
        '")).selected.selection_id',
    ),
    direct.selection_id,
  );
  const actual = (
    await request("/agent/sessions/" + c + "/activities?limit=100")
  ).result.items;
  const visible = await browser.evaluate(
    '[...document.querySelectorAll(".activity[data-activity-id]")].map(n=>n.dataset.activityId)',
  );
  for (const activity of actual.filter(
    (a) => a.details.category !== "public_output",
  ))
    assert.ok(visible.includes(activity.activity_id), activity.activity_id);
  checks.push("real_resync_rebuild_preserves_draft_and_selection");

  // Use real persisted waiting_input sessions so pagination is tested against
  // the current API, not synthetic rows rendered by the browser.
  for (let index = 0; index < 21; index++) {
    const created = await request("/agent/sessions", {
      request_id: crypto.randomUUID(),
      text: "待输入验收：分页调查" + index,
      context: {},
    });
    assert.equal(created.status, 200);
  }
  await browser.click("#refresh");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelectorAll("#sessions button").length===20 && !document.querySelector("#more-sessions").hidden',
      ),
    "真实历史第一页20条",
  );
  while (
    await browser.evaluate('!document.querySelector("#more-sessions").hidden')
  ) {
    await browser.click("#more-sessions");
    await wait(
      () =>
        browser.evaluate('!document.querySelector("#more-sessions").disabled'),
      "历史下一页",
    );
  }
  const listed = await browser.evaluate(
    '[...document.querySelectorAll("#sessions [data-session-id]")].map(n=>n.dataset.sessionId)',
  );
  const saved = (await request("/agent/sessions?limit=100")).result.items.map(
    (s) => s.session_id,
  );
  assert.equal(new Set(listed).size, listed.length);
  assert.deepEqual(listed.toSorted(), saved.toSorted());
  checks.push(
    "persisted_session_history_pagination_without_duplicates_or_omissions",
  );
  assert.deepEqual(browser.errors, []);
  await browser.screenshot(path.join(evidence, "continuous-investigation.png"));
  await writeFile(
    path.join(evidence, "checks.json"),
    JSON.stringify(
      { status: "passed", checks, sessions: { a, b, c } },
      null,
      2,
    ),
  );
} catch (error) {
  await writeFile(
    path.join(evidence, "last-click.json"),
    JSON.stringify(browser.lastClick),
  );
  await browser.screenshot(path.join(evidence, "failure.png"));
  await writeFile(
    path.join(evidence, "failure.txt"),
    String(await browser.evaluate("document.body.innerText")),
  );
  throw error;
} finally {
  browser.close();
}
