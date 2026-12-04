import { test } from "node:test";
import assert from "node:assert/strict";
import { ActivityProjection } from "../../workspace/activity.js";
import { markdown } from "../../workspace/markdown.js";
test("activity identity updates preserve chronology and reject stale arrivals", () => {
  const p = new ActivityProjection();
  p.merge([
    {
      activity_id: "b",
      sequence: 2,
      updated_at: "2026-01-01T02:00:00Z",
      status: "completed",
    },
  ]);
  p.merge([
    {
      activity_id: "a",
      sequence: 1,
      updated_at: "2026-01-01T01:00:00Z",
      status: "running",
    },
  ]);
  p.merge([
    {
      activity_id: "b",
      sequence: 2,
      updated_at: "2026-01-01T01:00:00Z",
      status: "running",
    },
  ]);
  assert.deepEqual(
    p.items.map((a) => a.activity_id),
    ["a", "b"],
  );
  assert.equal(p.items[1].status, "completed");
  p.apply([
    {
      type: "ACTIVITY_UPDATED",
      data: {
        activity: {
          activity_id: "a",
          sequence: 1,
          updated_at: "2026-01-01T03:00:00Z",
          status: "failed",
        },
      },
    },
  ]);
  assert.equal(p.items[0].status, "failed");
  p.reset();
  assert.equal(p.items.length, 0);
});
test("markdown supports tables/lists/code without executable HTML, unsafe links or remote images", () => {
  const html = markdown(
    "## 发现\n\n**事实**\n\n- 一\n- 二\n\n|列|值|\n|---|---|\n|a|1|\n\n```sql\nSELECT 1\n```\n\n<script>alert(1)</script>\n\n[x](javascript:alert%281%29) ![tracker](https://untrusted.invalid/pixel) [安全](https://example.com) [证据](evidence:known)",
  );
  assert.match(html, /<h2>/);
  assert.match(html, /<table>/);
  assert.match(html, /<ul>/);
  assert.match(html, /<code class="language-sql">/);
  assert.doesNotMatch(html, /<script|<img|href="javascript:/);
  assert.match(html, /rel="noopener noreferrer"/);
  assert.match(html, /href="evidence:known"/);
  for (const url of [
    "file:///etc/passwd",
    "data:text/html,hello",
    "//untrusted.invalid",
    "/workspace/logout",
  ])
    assert.doesNotMatch(markdown(`[x](${url})`), /<a /);
});
