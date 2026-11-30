import assert from "node:assert/strict";
import { readFile, writeFile } from "node:fs/promises";
import path from "node:path";
import { openBrowser } from "../test_visualization/browser_support.mjs";

const [privatePath, evidence] = process.argv.slice(2);
const fixture = JSON.parse(await readFile(privatePath, "utf8"));
const browser = await openBrowser(fixture.base);
const { send, evaluate, wait } = browser;
const literal = JSON.stringify;
const checks = [];
async function call(principal, name, args) {
  return evaluate(`(async()=>{
    const {createArtifactClient}=await import('/artifacts/component.js');
    const client=createArtifactClient({token:${literal(fixture.tokens[principal])}});
    try {return {value:await client.call(${literal(name)},${literal(args)})}}
    catch(error){return {code:error.code}}
  })()`);
}
async function load(principal, reportId, success) {
  await evaluate(`document.querySelector('form').elements.report.value=${literal(reportId)};
    document.querySelector('form').elements.revision.value='1';
    document.querySelector('form').elements.token.value=${literal(fixture.tokens[principal])};
    document.querySelector('form').requestSubmit()`);
  await wait(
    () =>
      evaluate(
        success
          ? "document.querySelector('[role=status]').textContent.startsWith('报告已加载')"
          : "!document.querySelector('[role=status]').textContent.startsWith('读取保存报告')",
      ),
    "authenticated reader " + principal,
  );
  assert.equal(
    await evaluate("document.querySelectorAll('main .artifact-chart').length"),
    success ? 1 : 0,
  );
  assert.equal(
    await evaluate("document.querySelector('form').elements.token.value"),
    "",
  );
}
try {
  await send("Page.navigate", {
    url:
      fixture.base +
      "/artifacts/?report_id=" +
      encodeURIComponent(fixture.report.report_id) +
      "&revision=1",
  });
  await wait(
    () =>
      evaluate("typeof document.querySelector('form')?.onsubmit==='function'"),
    "installed reader module",
  );
  assert.equal(
    await evaluate("document.querySelector('main').textContent"),
    "",
  );
  assert.equal(
    await evaluate(
      "fetch('/data-access/call',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({name:'get_report',arguments:{report_id:" +
        literal(fixture.report.report_id) +
        "}})}).then(r=>r.status)",
    ),
    401,
  );
  for (const [name, expected, args] of [
    ["get_report", fixture.report, { report_id: fixture.report.report_id }],
    [
      "get_evidence",
      fixture.evidence,
      { evidence_id: fixture.evidence.evidence_id },
    ],
    [
      "get_selection",
      fixture.selection,
      { selection_id: fixture.selection.selection_id },
    ],
  ]) {
    assert.deepEqual((await call("alice", name, args)).value, expected);
  }
  checks.push("same report/evidence/selection as ordinary HTTP and real MCP");
  for (const [name, args] of Object.entries(fixture.owned)) {
    for (const principal of ["bob", "reader"]) {
      assert.deepEqual(await call(principal, name, args), {
        code: "NOT_FOUND",
      });
    }
  }
  for (const principal of ["writer", "source_only"]) {
    assert.deepEqual(
      await call(principal, "get_report", {
        report_id:
          fixture.reports[principal === "writer" ? "writer" : "alice"]
            .report_id,
      }),
      { code: "UNSUPPORTED_OPERATION" },
    );
  }
  assert.deepEqual(await call("reader", "save_report", {}), {
    code: "UNSUPPORTED_OPERATION",
  });
  assert.deepEqual(await call("alice", "list_sources", {}), {
    code: "UNSUPPORTED_OPERATION",
  });
  checks.push(
    "foreign objects and source queries denied; read/write independent",
  );
  for (const [principal, operation] of [
    ["alice", fixture.exported],
    ["reader", fixture.reader_export],
  ]) {
    const downloaded = await evaluate(`(async()=>{
      const {createArtifactClient}=await import('/artifacts/component.js');
      const client=createArtifactClient({token:${literal(fixture.tokens[principal])}});
      const result=await client.downloadExport(${literal(operation)});
      return {file_name:result.file_name,size:result.blob.size}
    })()`);
    assert.deepEqual(downloaded, {
      file_name: operation.file_name,
      size: operation.byte_size,
    });
  }
  checks.push(
    "authorized full ZIP chunks verified for owner and read-only owner",
  );
  await load("alice", fixture.report.report_id, true);
  assert.match(
    await evaluate("document.querySelector('main').textContent"),
    /9007199254740993/,
  );
  await load("bob", fixture.report.report_id, false);
  assert.equal(
    await evaluate(
      "document.querySelector('main').textContent.includes('私有观测报告')",
    ),
    false,
  );
  await load("reader", fixture.reports.reader.report_id, true);
  await load("writer", fixture.reports.writer.report_id, false);
  await evaluate("document.querySelector('#logout').click()");
  await wait(
    () =>
      evaluate(
        "!!document.querySelector('form') && document.querySelector('main').textContent===''",
      ),
    "logout clears private content",
  );
  assert.equal(await evaluate("localStorage.length+sessionStorage.length"), 0);
  assert.equal(await evaluate("document.cookie"), "");
  const url = await evaluate("location.href");
  for (const token of Object.values(fixture.tokens))
    assert(!url.includes(token));
  assert.equal(browser.exceptions.length, 0);
  checks.push(
    "real reader hides unauthorized content and clears credentials on logout",
  );
  await writeFile(
    path.join(evidence, "browser.json"),
    JSON.stringify({ status: "passed", checks }, null, 2) + "\n",
  );
  console.log(
    "PASS browser ownership, permission profiles and verified download",
  );
} finally {
  await browser.close();
}
