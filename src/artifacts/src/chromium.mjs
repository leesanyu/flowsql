import { spawn, execFileSync } from "node:child_process";
import { mkdir } from "node:fs/promises";

// Chrome DevTools uses inherited anonymous pipes; there is no debugging listener,
// document URL or externally supplied script. The C++ parent owns the process group.
export async function printPdf(html, executable, profile) {
  const family = execFileSync(
    "fc-match",
    ["-f", "%{family}", "Noto Sans CJK SC"],
    { encoding: "utf8", timeout: 3000 },
  );
  if (!family.includes("Noto Sans CJK SC"))
    throw Error("RENDER_UNAVAILABLE: Noto Sans CJK SC is required");
  await mkdir(profile, { recursive: true, mode: 0o700 });
  const child = spawn(
    executable,
    [
      "--headless",
      "--disable-gpu",
      "--disable-dev-shm-usage",
      "--disable-background-networking",
      "--disable-component-update",
      "--disable-extensions",
      "--no-first-run",
      "--no-default-browser-check",
      "--incognito",
      "--remote-debugging-pipe",
      "--user-data-dir=" + profile,
      ...(process.getuid() === 0 ? ["--no-sandbox"] : []),
      "about:blank",
    ],
    { stdio: ["ignore", "ignore", "ignore", "pipe", "pipe"] },
  );
  let next = 0,
    buffer = "",
    stopped = false;
  const pending = new Map();
  const fail = (error) => {
    stopped = true;
    for (const p of pending.values()) p.reject(error);
    pending.clear();
  };
  const exited = new Promise((resolve) => child.once("exit", resolve));
  child.on("error", (error) =>
    fail(Error("RENDER_UNAVAILABLE: " + error.message)),
  );
  child.on("exit", () => fail(Error("PDF browser exited")));
  child.stdio[3].on("error", fail);
  child.stdio[4].on("error", fail);
  child.stdio[4].setEncoding("utf8");
  child.stdio[4].on("data", (chunk) => {
    buffer += chunk.toString("utf8");
    if (buffer.length > 48 * 1024 * 1024) {
      fail(Error("EXPORT_LIMIT: PDF protocol output exceeded budget"));
      return;
    }
    while (buffer.includes("\0")) {
      const boundary = buffer.indexOf("\0"),
        message = JSON.parse(buffer.slice(0, boundary));
      buffer = buffer.slice(boundary + 1);
      const p = pending.get(message.id);
      if (p) {
        pending.delete(message.id);
        message.error
          ? p.reject(Error(message.error.message))
          : p.resolve(message.result);
      }
    }
  });
  const send = (method, params = {}, sessionId) =>
    new Promise((resolve, reject) => {
      if (stopped) {
        reject(Error("PDF browser is unavailable"));
        return;
      }
      const id = ++next;
      pending.set(id, { resolve, reject });
      child.stdio[3].write(
        JSON.stringify({
          id,
          method,
          params,
          ...(sessionId ? { sessionId } : {}),
        }) + "\0",
      );
    });
  const timeout = setTimeout(() => {
    fail(Error("RENDER_TIMEOUT: PDF exceeded 55 seconds"));
    child.kill("SIGKILL");
  }, 55000);
  try {
    const { targetId } = await send("Target.createTarget", {
      url: "about:blank",
    });
    const { sessionId } = await send("Target.attachToTarget", {
      targetId,
      flatten: true,
    });
    const call = (method, params) => send(method, params, sessionId);
    await call("Page.enable");
    await call("Network.enable");
    await call("Network.setBlockedURLs", { urls: ["*"] });
    await call("Network.emulateNetworkConditions", {
      offline: true,
      latency: 0,
      downloadThroughput: 0,
      uploadThroughput: 0,
    });
    const { frameTree } = await call("Page.getFrameTree");
    await call("Page.setDocumentContent", {
      frameId: frameTree.frame.id,
      html,
    });
    const ready = await call("Runtime.evaluate", {
      expression: "document.fonts.ready.then(()=>true)",
      awaitPromise: true,
      returnByValue: true,
    });
    if (ready.exceptionDetails) throw Error("PDF fonts could not load");
    const result = await call("Page.printToPDF", {
      printBackground: true,
      preferCSSPageSize: true,
      displayHeaderFooter: true,
      headerTemplate: "<span></span>",
      footerTemplate:
        '<div style="font-size:9px;width:100%;text-align:center"><span class="pageNumber"></span> / <span class="totalPages"></span></div>',
    });
    const bytes = Buffer.from(result.data, "base64");
    if (bytes.length > 32 * 1024 * 1024)
      throw Error("EXPORT_LIMIT: PDF exceeds 32 MiB");
    return bytes;
  } finally {
    clearTimeout(timeout);
    child.kill("SIGKILL");
    if (child.pid && child.exitCode === null && child.signalCode === null)
      await exited;
    child.stdio[3].destroy();
    child.stdio[4].destroy();
  }
}
