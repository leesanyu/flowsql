import { readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import assert from "node:assert/strict";
import { login, chooseSource } from "./auth_browser.mjs";
import { Browser, wait } from "./cdp.mjs";
const [privateFile, evidence] = process.argv.slice(2),
  settings = JSON.parse(await readFile(privateFile, "utf8"));
const browser = await new Browser().start();
try {
  await browser.navigate(settings.direct + "/diagnosis/");
  await wait(
    () =>
      browser.evaluate('document.querySelector("#settings")?.disabled===false'),
    "连接入口",
  );
  await login(browser, settings);
  await chooseSource(browser);
  await wait(
    () => browser.evaluate('document.querySelector("#run").options.length===2'),
    "选择真实范围",
  );
  await browser.fill("#prompt", "慢速调查用于取消验证");
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="running"',
      ),
    "真实后台运行",
  );
  await browser.send("Network.enable");
  await browser.fill("#prompt", "断网期间保留的线索草稿");
  await browser.send("Network.emulateNetworkConditions", {
    offline: true,
    latency: 0,
    downloadThroughput: -1,
    uploadThroughput: -1,
  });
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").textContent.includes("连接中断")',
      ),
    "真实断网状态",
  );
  await browser.send("Network.emulateNetworkConditions", {
    offline: false,
    latency: 0,
    downloadThroughput: -1,
    uploadThroughput: -1,
  });
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="running" && document.querySelector("#run-status").textContent==="调查中"',
      ),
    "游标重连",
  );
  assert.equal(
    await browser.evaluate('document.querySelector("#prompt").value'),
    "断网期间保留的线索草稿",
  );
  await browser.click("#cancel");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="cancelled"',
      ),
    "真实取消",
  );
  await browser.fill("#prompt", "慢速调查用于Agent重启验证");
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="running"',
      ),
    "重启前运行",
  );
  await writeFile(path.join(evidence, "phase"), "restart");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="interrupted"',
      ),
    "进程重启恢复中断状态",
    45000,
  );
  assert.match(
    await browser.evaluate('document.querySelector("#send").textContent'),
    /明确继续/,
  );
  await browser.fill("#prompt", "明确继续调查并保存证据报告");
  await browser.click("#send");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="completed"',
      ),
    "明确继续完成",
    45000,
  );
  await browser.click("#new");
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#run-status").dataset.state',
    ),
    undefined,
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelector("#pause").disabled && document.querySelector("#cancel").disabled',
    ),
    true,
  );
  await wait(
    () => browser.evaluate('document.querySelector("#source").value===""'),
    "新调查范围",
  );
  let lost = false;
  browser.onEvent = (method, params) => {
    if (method === "Fetch.requestPaused") {
      if (!lost && params.request.method === "POST") {
        lost = true;
        browser.send("Fetch.failRequest", {
          requestId: params.requestId,
          errorReason: "Aborted",
        });
      } else
        browser.send("Fetch.continueRequest", { requestId: params.requestId });
    }
  };
  await browser.send("Fetch.enable", {
    patterns: [{ urlPattern: "*/agent/sessions", requestStage: "Response" }],
  });
  await browser.fill("#prompt", "响应丢失后按原请求核对");
  await browser.click("#send");
  await wait(
    () => browser.evaluate('!document.querySelector("#retry").hidden'),
    "未知响应保留请求",
  );
  const pending = await browser.evaluate(
    'JSON.parse(sessionStorage.getItem("diagnosis:alice:investigation:new")).pending',
  );
  assert.ok(pending.body.request_id);
  await browser.send("Fetch.disable");
  browser.onEvent = null;
  await browser.click("#retry");
  await wait(
    () =>
      browser.evaluate(
        'document.querySelector("#run-status").dataset.state==="completed"',
      ),
    "原请求幂等重试",
    45000,
  );
  assert.equal(
    await browser.evaluate(
      'document.querySelectorAll("#messages .user").length',
    ),
    1,
  );
  assert.equal(
    await browser.evaluate(
      'sessionStorage.getItem("diagnosis:alice:investigation:new")',
    ),
    null,
  );
  await browser.screenshot(path.join(evidence, "recovery.png"));
  await writeFile(
    path.join(evidence, "browser.json"),
    JSON.stringify(
      {
        status: "passed",
        checks: [
          "real_network_disconnect_reconnect",
          "cancel_actual_running_graph",
          "kill_restart_explicit_continue",
          "lost_response_same_request_retry",
        ],
        request_id: pending.body.request_id,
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
