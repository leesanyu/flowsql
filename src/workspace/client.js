export async function jsonRequest(url, body, signal) {
  const response = await fetch(url, {
    method: body === undefined ? "GET" : "POST",
    headers: { "Content-Type": "application/json", Accept: "application/json" },
    body: body === undefined ? undefined : JSON.stringify(body),
    credentials: "same-origin",
    cache: "no-store",
    signal: signal || AbortSignal.timeout(65000),
  });
  const result = await response.json();
  if (!response.ok || result.error?.code) {
    const error = Error(
      result.error?.message || result.error?.code || `HTTP ${response.status}`,
    );
    error.code = result.error?.code;
    error.status = response.status;
    error.snapshot = result.snapshot;
    throw error;
  }
  return result;
}

export async function loadSourceCatalog(readPage) {
  const sources = [];
  let limit = 100;
  while (true) {
    let page;
    try {
      page = await readPage({ offset: sources.length, limit });
    } catch (error) {
      if (error.code !== "RESULT_PAGE_LIMIT" || limit === 1) throw error;
      limit = Math.max(1, Math.floor(limit / 2));
      continue;
    }
    sources.push(...page.sources);
    if (!page.has_more) return sources;
  }
}
