import assert from "node:assert/strict";
import { readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import { pathToFileURL } from "node:url";
import { homedir } from "node:os";
import { readdir } from "node:fs/promises";
import { assertModelRequest, selectAppsModel } from "./apps_model.mjs";

const fixture = JSON.parse(await readFile(process.argv[2], "utf8"));
const privateValues = [
  fixture.mcp_token,
  new URL(fixture.url).hash.slice(7),
  fixture.custom_provider?.apiKey,
].filter(Boolean);
const redact = (value) =>
  privateValues.reduce(
    (text, secret) => text.replaceAll(secret, "[REDACTED]"),
    value,
  );
const { chromium } = await import(
  pathToFileURL(path.join(fixture.prefix, "node_modules/playwright/index.mjs"))
);
const cache = path.join(homedir(), ".cache/ms-playwright");
const installed = (await readdir(cache))
  .filter((p) => p.startsWith("chromium_headless_shell-"))
  .sort()
  .at(-1);
const browser = await chromium.launch({
  executablePath:
    process.env.FLOWSQL_TEST_CHROMIUM ||
    path.join(
      cache,
      installed || "missing",
      "chrome-headless-shell-linux64/chrome-headless-shell",
    ),
  args: ["--no-sandbox", "--disable-dev-shm-usage"],
});
const page = await browser.newPage({ viewport: { width: 1600, height: 1000 } });
page.setDefaultTimeout(18000);
const trace = [],
  connections = [],
  models = [],
  errors = [];
let modelFailure = null;
const requestedModels = [];
await page.route("**/api/mcp/chat-v2", async (route) => {
  try {
    requestedModels.push(
      assertModelRequest(route.request().postDataJSON(), fixture.model),
    );
  } catch (error) {
    if (!(error instanceof assert.AssertionError)) throw error;
    modelFailure = error;
    await route.abort("blockedbyclient");
    return;
  }
  await route.continue();
});
if (fixture.custom_provider) {
  await page.addInitScript(
    ({ provider, origin }) => {
      if (window.top === window && location.origin === origin) {
        localStorage.setItem(
          "mcp-inspector-custom-providers",
          JSON.stringify([provider]),
        );
      }
    },
    { provider: fixture.custom_provider, origin: new URL(fixture.url).origin },
  );
}
page.on("response", (response) => {
  if (!new URL(response.url()).pathname.endsWith("/chat-v2")) return;
  const record = { status: response.status(), events: [], complete: false };
  models.push(record);
  response
    .text()
    .then((body) => {
      if (!response.ok()) {
        const error = JSON.parse(body);
        record.error =
          error.message || error.error?.message || "model request failed";
      } else {
        record.events = body
          .split("\n")
          .filter(
            (line) => line.startsWith("data: ") && line !== "data: [DONE]",
          )
          .map((line) => JSON.parse(line.slice(6)));
      }
      record.complete = true;
    })
    .catch((error) => {
      record.error = error.message;
      record.complete = true;
    });
});
page.on("response", async (response) => {
  const pathname = new URL(response.url()).pathname;
  if (!pathname.startsWith("/api/") || !pathname.includes("connect")) return;
  if (!response.headers()["content-type"]?.includes("application/json")) return;
  const body = redact(await response.text());
  const parsed = JSON.parse(body);
  connections.push({
    path: new URL(response.url()).pathname,
    status: response.status(),
    error: parsed.error?.message || parsed.error || parsed.message || null,
  });
});
page.on("pageerror", (error) => errors.push(error.message));
page.on("request", (request) => {
  if (!request.url().includes("/api/mcp/tools/execute")) return;
  const data = request.postDataJSON();
  trace.push({ tool: data.toolName, arguments: data.parameters });
});
await page.addInitScript(() => {
  window.flowSelectionMessages = [];
  window.addEventListener("message", (event) => {
    const message = event.data;
    if (
      ["ui/update-model-context", "ui/message", "tools/call"].includes(
        message?.method,
      )
    ) {
      window.flowSelectionMessages.push(message);
    }
  });
});
await page.addLocatorHandler(
  page.getByText("Set up later", { exact: true }),
  async (target) => target.click(),
);
await page.addLocatorHandler(
  page.getByRole("button", { name: "Close onboarding", exact: true }),
  async (target) => target.click(),
);
try {
  await page.goto(fixture.url);
  const connectDeadline = Date.now() + 30000;
  while (Date.now() < connectDeadline) {
    if (
      await page.getByRole("button", { name: "Connect", exact: true }).count()
    )
      break;
    if (await page.getByText("Set up later", { exact: true }).count()) {
      await page.getByText("Set up later", { exact: true }).click();
    }
    await page.waitForTimeout(250);
  }
  await page
    .getByRole("button", { name: "Connect", exact: true })
    .first()
    .waitFor();
  const onboarding = page.getByRole("button", {
    name: "Close onboarding",
    exact: true,
  });
  if (await onboarding.isVisible()) await onboarding.click();
  const connect = page
    .getByRole("button", { name: "Connect", exact: true })
    .first();
  const add = page.getByRole("button", { name: "Add Server", exact: true });
  const navigationDeadline = Date.now() + 18000;
  while (!(await add.isVisible()) && Date.now() < navigationDeadline) {
    await connect.click();
    await page.waitForTimeout(500);
  }
  await page.getByRole("button", { name: "Add Server", exact: true }).click();
  const dialog = page.getByRole("dialog");
  await dialog.getByPlaceholder("my-mcp-server").fill("flowsql");
  await dialog
    .getByPlaceholder("http://localhost:8080/mcp")
    .fill(fixture.mcp_url);
  await dialog.locator('button[aria-label="Authentication"]').click();
  await page.getByRole("option", { name: "Bearer Token", exact: true }).click();
  await dialog
    .getByPlaceholder("Enter your bearer token")
    .fill(fixture.mcp_token);
  await dialog.getByRole("button", { name: "Add Server", exact: true }).click();
  await page.getByText("Connected", { exact: true }).waitFor();
  await page.getByRole("button", { name: "Playground", exact: true }).click();
  // Guest client profiles arrive after project setup; an earlier tool preview
  // belongs to the temporary client and is torn down when those profiles load.
  await page.getByText("ChatGPT", { exact: true }).first().waitFor();
  await page
    .getByRole("button", {
      name: "Compare panes: Claude, ChatGPT, Cursor",
      exact: true,
    })
    .click();
  await page
    .getByRole("button", { name: "Use only MCPJam", exact: true })
    .click();
  await page.keyboard.press("Escape");
  await selectAppsModel(page, fixture.model);
  await writeFile(
    path.join(fixture.evidence, "host-controls.json"),
    JSON.stringify(
      await page.locator("button").evaluateAll((elements) =>
        elements.map((e) => ({
          name: e.getAttribute("aria-label"),
          title: e.title,
          text: e.textContent,
        })),
      ),
      null,
      2,
    ),
  );
  await page.getByText("get_report", { exact: true }).click();
  const parameter = page.getByPlaceholder("Enter report_id", { exact: true });
  if (!(await parameter.isVisible()))
    await page.getByRole("button", { name: "Parameters", exact: true }).click();
  await parameter.fill(fixture.report_id);
  await page.getByRole("button", { name: "Run", exact: true }).click();
  let appFrame;
  const deadline = Date.now() + 18000;
  while (!appFrame && Date.now() < deadline) {
    for (const frame of page.frames()) {
      if (frame.isDetached()) continue;
      try {
        if (
          await frame.evaluate(
            () =>
              document.querySelector("#continue") &&
              document
                .querySelector("[role=status]")
                ?.textContent.startsWith("报告已加载"),
          )
        ) {
          appFrame = frame;
          break;
        }
      } catch (error) {
        if (
          !/Frame was detached|Execution context was destroyed/.test(
            error.message,
          )
        )
          throw error;
      }
    }
    if (!appFrame) await page.waitForTimeout(100);
  }
  assert(appFrame, "actual MCPJam must render the ui:// resource");
  await appFrame.waitForFunction(() =>
    document
      .querySelector("[role=status]")
      ?.textContent.startsWith("报告已加载"),
  );
  assert(await appFrame.locator(".artifact-chart svg").count());
  assert.equal(
    await appFrame.locator('section[data-block-id="raw"]').count(),
    1,
    "repeated host notifications must not duplicate the report",
  );
  assert.equal(
    await appFrame.locator('section[data-block-id="outcomes"]').count(),
    1,
  );
  assert(
    (await appFrame.locator("main").innerText()).includes(
      "缺少服务端与路径证据",
    ),
  );
  const selectionButton = appFrame
    .locator('section[data-block-id="raw"] tbody button[data-row-index]')
    .first();
  await selectionButton.scrollIntoViewIfNeeded();
  const savedSelection = page.waitForRequest(
    (request) =>
      request.url().includes("/api/mcp/tools/execute") &&
      request.postDataJSON().toolName === "save_selection",
  );
  await appFrame.evaluate(() =>
    document
      .querySelector(
        'section[data-block-id="raw"] tbody button[data-row-index]',
      )
      .click(),
  );
  await savedSelection;
  await appFrame.waitForFunction(
    () =>
      document.querySelector("#selection")?.dataset.selectionId &&
      !document.querySelector("#continue").disabled,
  );
  const selection = JSON.parse(
    await appFrame.locator("#selection").innerText(),
  );
  assert.equal(selection.report_id, fixture.report_id);
  assert.deepEqual(selection.rows, [0]);
  const contextMessages = await page.evaluate(() =>
    window.flowSelectionMessages.filter(
      (message) => message.method === "ui/update-model-context",
    ),
  );
  assert(contextMessages.length);
  const hostSelection = JSON.parse(
    contextMessages.at(-1).params.content[0].text,
  ).selection;
  assert.deepEqual(
    hostSelection,
    selection,
    "actual host must receive the exact structured selection",
  );
  const modelContext = JSON.parse(
    contextMessages.at(-1).params.content[0].text,
  );
  assert.deepEqual(
    modelContext.source_context.source_ref,
    fixture.source.source_ref,
  );
  assert.equal(modelContext.source_context.evidence_id, selection.evidence_id);
  assert(
    new TextEncoder().encode(contextMessages.at(-1).params.content[0].text)
      .length <= 16384,
  );
  const sourceFields = Object.fromEntries(
    modelContext.source_context.source_fields.map((field) => [
      field.name,
      field.field_id,
    ]),
  );
  const chosen = Object.fromEntries(
    selection.fields.map((field, index) => [field, selection.values[index]]),
  );
  const savedFields = Object.fromEntries(
    modelContext.source_context.fields.map((field) => [
      field.name,
      field.field_id,
    ]),
  );
  await writeFile(
    path.join(fixture.evidence, "apps-local.json"),
    JSON.stringify({ selection }, null, 2),
  );
  const started = Date.now();
  await appFrame.locator("#continue").click();
  const modelDeadline = started + 180000;
  while (
    Date.now() < modelDeadline &&
    !modelFailure &&
    !(models.length && models.every((model) => model.complete))
  )
    await page.waitForTimeout(100);
  assert.ifError(modelFailure);
  assert(requestedModels.length, "actual Apps model identity is required");
  assert(
    models.length && models.every((model) => model.complete),
    "actual MCPJam model continuation must finish within 180 seconds",
  );
  assert(
    models.every((model) => model.status === 200 && !model.error),
    "actual Apps model dependency failed; see retained trace",
  );
  const events = models.flatMap((model) => model.events);
  assert(
    events.some((event) => event.type === "finish"),
    "real model finish event is required",
  );
  const calls = events
    .filter((event) => event.type === "tool-input-available")
    .map((event) => ({ tool: event.toolName, arguments: event.input }));
  assert(calls.length <= 80);
  assert(
    calls.some(
      (call) =>
        call.tool.endsWith("get_selection") &&
        call.arguments.selection_id === selection.selection_id,
    ),
  );
  const queries = calls.filter((call) => call.tool.endsWith("query"));
  assert(queries.length);
  for (const call of queries) {
    assert.deepEqual(
      call.arguments.source_ref,
      modelContext.source_context.source_ref,
    );
    const filters = call.arguments.workflow
      .filter((node) => node.type === "filter")
      .flatMap((node) => node.filters);
    for (const name of ["entity_instance_id", "__npm_run_id"])
      assert(
        filters.some(
          (filter) =>
            filter.fid === sourceFields[name] &&
            filter.rule.op === "eq" &&
            String(filter.rule.value) === chosen[savedFields[name]].value,
        ),
        `query must retain exact ${name}`,
      );
  }
  assert(calls.some((call) => call.tool.endsWith("save_report")));
  const sent = await page.evaluate(() =>
    window.flowSelectionMessages.filter(
      (message) => message.method === "ui/message",
    ),
  );
  assert(
    sent.some((message) =>
      JSON.stringify(message.params).includes(selection.selection_id),
    ),
  );
  await writeFile(
    path.join(fixture.evidence, "apps.json"),
    JSON.stringify(
      {
        status: "passed",
        host: "MCPJam Inspector 3.26.0",
        profile: "MCPJam",
        model: fixture.model.model_label,
        model_configuration: fixture.model,
        requested_models: requestedModels,
        selection_id: selection.selection_id,
        context_messages: contextMessages,
        calls,
        elapsed_ms: Date.now() - started,
        cost: { usd: null, kind: "unknown" },
        checks: [
          "actual ui resource and chart",
          "one immutable report rendering",
          "exact saved row and model context",
          "actual ui/message",
          "real model selection/query/report continuation",
        ],
      },
      null,
      2,
    ),
  );
} finally {
  await writeFile(
    path.join(fixture.evidence, "apps-inspection.txt"),
    redact(await page.locator("body").innerText()),
  );
  await page.screenshot({
    path: path.join(fixture.evidence, "apps-host.png"),
    fullPage: true,
  });
  await writeFile(
    path.join(fixture.evidence, "apps-trace.json"),
    redact(
      JSON.stringify(
        {
          trace,
          connections,
          models,
          errors,
          frames: await Promise.all(
            page.frames().map(async (frame) => ({
              messages: await frame.evaluate(
                () => window.flowSelectionMessages || [],
              ),
              text: await frame.locator("body").innerText(),
            })),
          ),
        },
        null,
        2,
      ),
    ),
  );
  await browser.close();
}
