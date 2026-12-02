"""Only the paid model is scripted; HTTP, LangGraph, ledger, tools and artifacts are real."""

import asyncio
import json
import sys
import uuid

import uvicorn
from flowsql_diagnosis_agent.config import Configuration
from flowsql_diagnosis_agent.server import create_app
from langchain_core.messages import (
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
        scope = next(iter(context["scopes"]))
        call = None
        if not replies:
            name, arguments = (
                "describe_source",
                {"source_ref": context["scopes"][scope]["source_ref"]},
            )
        elif len(replies) == 1:
            name, arguments = (
                "query_evidence",
                {
                    "request_id": uuid.uuid4().hex,
                    "scope": scope,
                    "raw": [
                        field["field_id"]
                        for field in replies[0]["description"]["fields"]
                    ],
                },
            )
        elif len(replies) == 2:
            data = replies[1]
            if "error" in data:
                raise AssertionError(data)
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
        await asyncio.sleep(0.15)
        yield AIMessageChunk(
            content=""
            if call
            else "事实：已保存当前范围的DNS表格和时延图。候选原因尚未验证，缺口：缺少原始报文及服务端日志。",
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
