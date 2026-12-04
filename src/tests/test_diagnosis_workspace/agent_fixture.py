"""Only the paid model is scripted; HTTP, LangGraph, ledger, tools and artifacts are real."""

import asyncio
import json
import sys
import uuid

import uvicorn
from flowsql_diagnosis_agent.config import Configuration
from flowsql_diagnosis_agent.server import create_app
from langchain_core.messages import (
    AIMessage,
    AIMessageChunk,
    HumanMessage,
    SystemMessage,
    ToolMessage,
)


class Model:
    def bind_tools(self, _tools, **_kwargs):
        return self

    def bind(self, **_kwargs):
        return self

    async def astream(self, messages):
        start = max(
            i for i, message in enumerate(messages) if isinstance(message, HumanMessage)
        )
        question = messages[start].content
        if "失败验收" in question:
            raise RuntimeError(
                "deterministic model failure for workspace state acceptance"
            )
        replies = [
            json.loads(message.content)
            for message in messages[start:]
            if isinstance(message, ToolMessage)
        ]
        if replies and "error" in replies[-1]:
            raise AssertionError(replies[-1])
        if not replies and "慢速" in question:
            await asyncio.sleep(10)
        context = next(
            json.loads(message.content.split("AnalysisContext=", 1)[1])
            for message in messages
            if isinstance(message, SystemMessage)
            and "AnalysisContext=" in message.content
        )
        names = {
            call["id"]: call["name"]
            for message in messages[start:]
            if isinstance(message, AIMessage)
            for call in message.tool_calls
        }
        calls = {
            names[m.tool_call_id]: json.loads(m.content)
            for m in messages[start:]
            if isinstance(m, ToolMessage)
        }
        binding = context["source_bindings"][0] if context["source_bindings"] else None
        process_mode = (
            "过程验收" in question or "过程验收" in context["focus"]["question"]
        ) and "生成报告" not in question
        call = None
        if "待输入验收" in question:
            name, arguments = (
                "ask_user",
                {
                    "question": "需要优先核对哪个范围？",
                    "reason": "调查需要用户明确关注点",
                    "kind": "clarification",
                    "options": [
                        "过程验收：核对NULL与全部观测",
                        "过程验收：核对结果分布",
                    ],
                },
            )
        elif not binding and "list_sources" not in calls:
            name, arguments = "list_sources", {}
        elif "describe_source" not in calls:
            source_ref = (
                binding["source_ref"]
                if binding
                else calls["list_sources"]["sources"][0]["source_ref"]
            )
            name, arguments = "describe_source", {"source_ref": source_ref}
        elif process_mode and "adopt_skill" not in calls:
            name, arguments = (
                "adopt_skill",
                {
                    "skill_id": "flowsql-dns-diagnosis",
                    "reason": "已核对DNS字段；先验证结果与缺失值，再提出候选解释。",
                },
            )
        elif process_mode and "publish_activity" not in calls:
            name, arguments = (
                "publish_activity",
                {
                    "kind": "plan",
                    "title": "核对DNS观测事实",
                    "purpose": "保留缺失时延与观测范围",
                    "text": "先保存原始证据，再核对 **NULL** 和结果分布。",
                    "references": [],
                },
            )
        elif context["focus"]["selection_refs"] and "get_selection" not in calls:
            name, arguments = (
                "get_selection",
                {"selection_id": context["focus"]["selection_refs"][-1]},
            )
        elif "get_selection" in calls and "get_evidence" not in calls:
            name, arguments = (
                "get_evidence",
                {"evidence_id": calls["get_selection"]["evidence_id"]},
            )
        elif "query_evidence" not in calls:
            described = calls["describe_source"]
            conditions = []
            if "get_selection" in calls:
                selection, evidence = calls["get_selection"], calls["get_evidence"]
                # This fixture deliberately selects a single raw source row. Validate
                # the actual saved field mapping before using its values in a query.
                assert (
                    evidence["basis"]["source"]["source_ref"] == described["source_ref"]
                )
                raw = {
                    fid
                    for node in evidence["basis"]["effective_workflow"]["workflow"]
                    if node["type"] == "view"
                    for query in node["query"]
                    if query["op"] == "raw"
                    for fid in query["fields"]
                }
                assert len(selection["values"]) == len(selection["fields"])
                for fid, value in zip(
                    selection["fields"], selection["values"], strict=True
                ):
                    assert fid in raw
                    conditions.append(
                        [
                            fid,
                            "is null" if value is None else "eq",
                            None if value is None else value["value"],
                        ]
                    )
            name, arguments = (
                "query_evidence",
                {
                    "request_id": uuid.uuid4().hex,
                    "source_ref": described["source_ref"],
                    **({"binding_id": binding["binding_id"]} if binding else {}),
                    "raw": [
                        field["field_id"]
                        for field in described["description"]["fields"]
                    ],
                    "conditions": conditions,
                },
            )
        elif "save_report" not in calls and not process_mode:
            data = calls["query_evidence"]
            fields = {f["name"]: f["field_id"] for f in data["fields"]}
            eid = data["evidence_id"]
            name, arguments = (
                "save_report",
                {
                    "request_id": uuid.uuid4().hex,
                    "expected_revision": 0,
                    "report": {
                        "title": "DNS 范围调查",
                        "context": {
                            "revision": "agent",
                            "purpose": "核对当前范围事实与缺口",
                            "observation": "historical",
                        },
                        "evidence_ids": [eid],
                        "blocks": [
                            {
                                "block_id": "rows",
                                "kind": "table",
                                "mapping": {},
                                "evidence_id": eid,
                            },
                            {
                                "block_id": "latency",
                                "kind": "bar",
                                "title": "DNS时延原始值",
                                "evidence_id": eid,
                                "mapping": {
                                    "x": fields["dns_id"],
                                    "y": fields["latency_ns"],
                                    "series": fields["__npm_run_id"],
                                },
                            },
                        ],
                        "findings": [],
                        "author": {"kind": "model", "label": "确定性交互夹具"},
                    },
                },
            )
        else:
            name, arguments = None, None
        if name:
            call = {"id": uuid.uuid4().hex, "name": name, "args": arguments}
        await asyncio.sleep(2 if process_mode and not call else 0.15)
        answer = "事实：已保存当前范围的DNS表格和时延图。候选原因尚未验证，缺口：缺少原始报文及服务端日志。"
        if process_mode and not call:
            evidence_id = calls["query_evidence"]["evidence_id"]
            answer = (
                "## 观测结果\n\n已保留 **NULL**，未知时延不补零。\n\n- 候选原因尚未验证\n- 缺少服务端日志\n\n[查看证据](evidence:"
                + evidence_id
                + ")\n\n证据身份：`"
                + evidence_id
                + "`\n\n<script>window.injected=true</script>"
            )
        yield AIMessageChunk(
            content="" if call else answer,
            tool_calls=[call] if call else [],
            usage_metadata={
                "input_tokens": 100,
                "output_tokens": 40,
                "total_tokens": 140,
            },
        )


if __name__ == "__main__":
    config = Configuration.load(sys.argv[1])
    uvicorn.run(
        create_app(config, Model()),
        host="127.0.0.1",
        port=config.port,
        access_log=False,
    )
