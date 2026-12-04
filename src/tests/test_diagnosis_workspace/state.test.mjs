import test from "node:test";
import assert from "node:assert/strict";
import { InvestigationDrafts } from "../../workspace/state.js";
const storage = () => {
  const data = new Map();
  return {
    getItem: (k) => data.get(k) || null,
    setItem: (k, v) => data.set(k, v),
    removeItem: (k) => data.delete(k),
  };
};
test("principals and investigations retain distinct unsent drafts and requests", () => {
  const memory = storage(),
    alice = new InvestigationDrafts(memory, "alice"),
    bob = new InvestigationDrafts(memory, "bob");
  alice.update("a", { draft: "客户 A" });
  alice.update("b", { draft: "客户 B" });
  bob.update("a", { draft: "Bob" });
  assert.equal(alice.read("a").draft, "客户 A");
  assert.equal(alice.read("b").draft, "客户 B");
  assert.equal(bob.read("a").draft, "Bob");
  assert.equal(
    new InvestigationDrafts(memory, "alice").read("a").draft,
    "客户 A",
  );
});
test("creation acknowledgement preserves text typed while sending and moves only the originating slot", () => {
  const drafts = new InvestigationDrafts(storage(), "alice");
  const request = {
    path: "/sessions",
    body: { request_id: "one", text: "初始问题" },
    inputText: "初始问题",
    contextDraft: null,
  };
  drafts.update(null, { draft: "初始问题", pending: request });
  drafts.update(null, { draft: "正在输入的补充" });
  drafts.update("other", { draft: "其他调查" });
  const accepted = drafts.acknowledge(null, request, "created");
  assert.equal(accepted.draft, "正在输入的补充");
  assert.equal(accepted.pending, null);
  assert.equal(drafts.read("created").draft, "正在输入的补充");
  assert.equal(drafts.read(null).draft, "");
  assert.equal(drafts.read("other").draft, "其他调查");
});
test("a late duplicate cannot erase a newer pending request; retry keeps its exact identity", () => {
  const drafts = new InvestigationDrafts(storage(), "alice"),
    one = {
      body: { request_id: "one", text: "one" },
      inputText: "one",
      contextDraft: null,
    };
  drafts.update("a", { draft: "one", pending: one });
  drafts.acknowledge("a", one, "a");
  const two = {
    body: { request_id: "two", text: "two" },
    inputText: "two",
    contextDraft: null,
  };
  drafts.update("a", { draft: "two", pending: two });
  assert.equal(drafts.acknowledge("a", one, "a"), null);
  assert.deepEqual(drafts.read("a").pending, two);
  assert.equal(drafts.acknowledge("a", two, "a").draft, "");
});
