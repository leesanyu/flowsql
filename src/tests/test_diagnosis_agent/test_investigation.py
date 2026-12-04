"""Question-driven investigation with real F1/F2 and independently checked SQL values."""

import json
import os
import signal
import sqlite3
import sys
from decimal import Decimal
from pathlib import Path


def scalar(value):
    if value is None:
        return None
    return {
        "int64": int,
        "float64": float,
        "decimal": Decimal,
        "string": str,
        "binary_hex": bytes.fromhex,
    }[value["type"]](value["value"])


def provenance_sources(basis):
    if "correlation" in basis:
        return set().union(
            *(
                provenance_sources(item["basis"])
                for item in basis["correlation"]["inputs"]
            )
        )
    return {basis["source"]["source_ref"]["source_id"]}


class Model:
    def bind_tools(self, _catalog, **_kwargs):
        return self

    def bind(self, **_kwargs):
        return self

    async def astream(self, messages):
        from langchain_core.messages import (
            AIMessage,
            AIMessageChunk,
            HumanMessage,
            SystemMessage,
            ToolMessage,
        )

        context = next(
            json.loads(m.content.split("AnalysisContext=", 1)[1])
            for m in messages
            if isinstance(m, SystemMessage) and "AnalysisContext=" in m.content
        )
        last_user = max(
            i for i, m in enumerate(messages) if isinstance(m, HumanMessage)
        )
        question = messages[last_user].content
        replies = {
            m.tool_call_id: json.loads(m.content)
            for m in messages[last_user:]
            if isinstance(m, ToolMessage)
        }
        for result in replies.values():
            assert "error" not in result, result
        prior_calls = {
            call["id"]: call
            for m in messages[last_user:]
            if isinstance(m, AIMessage)
            for call in m.tool_calls
        }
        calls, answer = [], ""

        def call(identity, name, arguments):
            calls.append({"id": identity, "name": name, "args": arguments})

        def ready(identity, name, arguments, check="get_operation"):
            if identity not in replies:
                call(identity, name, arguments)
                return None
            candidates = [
                replies[key]
                for key in replies
                if key == identity or key.startswith(identity + "-status-")
            ]
            result = candidates[-1]
            if result["status"] in {"queued", "running"}:
                call(
                    identity + "-status-" + str(len(candidates)),
                    check,
                    {"request_id": arguments["request_id"]},
                )
                return None
            assert result["status"] == "completed", result
            return result

        artifacts = next(
            json.loads(m.content.split("=", 1)[1])
            for m in messages
            if isinstance(m, SystemMessage) and m.content.startswith("当前会话产物引用")
        )
        evidence = [item["id"] for item in artifacts if item["kind"] == "evidence_id"]
        if "缺少日期" in question:
            call(
                "ask",
                "ask_user",
                {
                    "question": "要比较哪两个日期？",
                    "reason": "没有时间范围，无法确定观察与对照口径",
                    "options": ["12月1日与12月2日"],
                    "kind": "clarification",
                },
            )
        elif "报告" in question and evidence:
            if "evidence" not in replies:
                call("evidence", "get_evidence", {"evidence_id": evidence[-1]})
            elif "report" not in replies:
                data = replies["evidence"]
                report = {
                    "title": "销售变化：跨客户与地区核对",
                    "author": {"kind": "model"},
                    "context": {
                        "revision": "agent",
                        "purpose": "按用户要求复用已有证据",
                        "observation": "historical",
                    },
                    "evidence_ids": [data["evidence_id"]],
                    "blocks": [
                        {
                            "block_id": "joined",
                            "kind": "table",
                            "mapping": {},
                            "evidence_id": data["evidence_id"],
                        }
                    ],
                    "findings": [
                        {
                            "finding_id": "limits",
                            "observation": "结果保留未匹配客户和未知金额。",
                            "evidence_ids": [data["evidence_id"]],
                            "claims": [],
                            "candidate_causes": [
                                "促销状态可能与变化有关，尚未建立因果关系。"
                            ],
                            "counter_evidence": "对照地区同为未促销，但销售金额没有出现相同幅度的变化。",
                            "gaps": "缺少促销变更时间与更长历史，未知金额不能按零处理。",
                        }
                    ],
                }
                call(
                    "report",
                    "save_report",
                    {"request_id": "report", "expected_revision": 0, "report": report},
                )
            else:
                result = ready(
                    "report",
                    "save_report",
                    prior_calls["report"]["args"],
                    "get_artifact_operation",
                )
                if result:
                    answer = json.dumps(
                        {"report_id": result["report_id"], "basis": evidence[-1]},
                        ensure_ascii=False,
                    )
        elif "sources" not in replies:
            call("sources", "list_sources", {"domain_id": context["domain_id"]})
        else:
            sources = {
                item["locator"]["table"]: item["source_ref"]
                for item in replies["sources"]["sources"]
            }
            assert set(sources) == {"sales", "customers", "regions"}
            for table, source_ref in sources.items():
                if "describe-" + table not in replies:
                    call(
                        "describe-" + table,
                        "describe_source",
                        {"source_ref": source_ref},
                    )
            if not calls:
                fields = {
                    table: {
                        f["name"]: f["field_id"]
                        for f in replies["describe-" + table]["description"]["fields"]
                    }
                    for table in sources
                }
                if "skill" not in replies:
                    call(
                        "skill",
                        "adopt_skill",
                        {
                            "skill_id": "flowsql-source-correlation",
                            "reason": "核对销售变化在客户与地区维度的分布，并保留未匹配记录",
                        },
                    )
                    call(
                        "plan",
                        "publish_activity",
                        {
                            "kind": "plan",
                            "title": "核对销售变化及地区对照",
                            "purpose": "避免把共同的促销状态误判为唯一原因",
                            "text": "按客户和地区关联，保留空值；分别核对日期总体与对照地区。",
                            "references": [],
                        },
                    )
                else:
                    for table, source_ref in sources.items():
                        if "query-" + table not in replies:
                            call(
                                "query-" + table,
                                "query_evidence",
                                {
                                    "request_id": "raw-" + table,
                                    "source_ref": source_ref,
                                    "raw": list(fields[table].values()),
                                },
                            )
                    if "daily" not in replies:
                        call(
                            "daily",
                            "query_evidence",
                            {
                                "request_id": "daily",
                                "source_ref": sources["sales"],
                                "aggregates": [
                                    [fields["sales"]["amount"], "sum", "total"],
                                    [fields["sales"]["sale_id"], "count", "rows"],
                                ],
                                "group_by": [fields["sales"]["day"]],
                            },
                        )
                    if not calls:
                        first_args = {
                            "request_id": "sales-customers",
                            "left_result_ref": replies["query-sales"]["result_ref"],
                            "right_result_ref": replies["query-customers"][
                                "result_ref"
                            ],
                            "operation": "left_join",
                            "keys": [
                                {
                                    "left_field_id": fields["sales"]["customer_id"],
                                    "right_field_id": fields["customers"][
                                        "customer_id"
                                    ],
                                }
                            ],
                            "projection": [
                                {"side": "left", "field_id": identity, "as": name}
                                for name, identity in fields["sales"].items()
                            ]
                            + [
                                {
                                    "side": "right",
                                    "field_id": fields["customers"]["region_id"],
                                    "as": "region_id",
                                }
                            ],
                        }
                        first = ready("join-customers", "correlate_results", first_args)
                        if first and "read-customers" not in replies:
                            call(
                                "read-customers",
                                "read_result",
                                {"result_ref": first["result_ref"]},
                            )
                        elif first:
                            joined_fields = {
                                f["name"]: f["field_id"]
                                for f in replies["read-customers"]["fields"]
                            }
                            second_args = {
                                "request_id": "sales-regions",
                                "left_result_ref": first["result_ref"],
                                "right_result_ref": replies["query-regions"][
                                    "result_ref"
                                ],
                                "operation": "left_join",
                                "keys": [
                                    {
                                        "left_field_id": joined_fields["region_id"],
                                        "right_field_id": fields["regions"][
                                            "region_id"
                                        ],
                                    }
                                ],
                                "projection": [
                                    {"side": "left", "field_id": identity, "as": name}
                                    for name, identity in joined_fields.items()
                                ]
                                + [
                                    {
                                        "side": "right",
                                        "field_id": fields["regions"][name],
                                        "as": name,
                                    }
                                    for name in ("label", "promotion_on")
                                ],
                            }
                            second = ready(
                                "join-regions", "correlate_results", second_args
                            )
                            if second and "read-regions" not in replies:
                                call(
                                    "read-regions",
                                    "read_result",
                                    {"result_ref": second["result_ref"]},
                                )
                            elif second:
                                saved = ready(
                                    "save-joined",
                                    "save_evidence",
                                    {
                                        "request_id": "joined-evidence",
                                        "result_ref": second["result_ref"],
                                    },
                                    "get_artifact_operation",
                                )
                                if saved:
                                    eid = saved["evidence_id"]
                                    if "finding" not in replies:
                                        for category, title, text in (
                                            (
                                                "fact",
                                                "已核对关联结果",
                                                "完整结果保留原始销售、客户与地区依据，包含未匹配记录和空金额。",
                                            ),
                                            (
                                                "candidate",
                                                "促销影响仍是候选解释",
                                                "当前促销状态不能证明变化发生时的状态。",
                                            ),
                                            (
                                                "counterevidence",
                                                "对照地区不支持简单归因",
                                                "两个地区促销状态相同，销售变化并不相同。",
                                            ),
                                            (
                                                "gap",
                                                "仍缺少变更时间与历史",
                                                "需要更长时间窗和促销变更记录，未知金额保留为空。",
                                            ),
                                        ):
                                            call(
                                                "finding"
                                                if category == "fact"
                                                else category,
                                                "publish_activity",
                                                {
                                                    "kind": "finding",
                                                    "category": category,
                                                    "title": title,
                                                    "purpose": "区分事实与尚待验证的解释",
                                                    "text": text,
                                                    "references": [
                                                        {
                                                            "kind": "evidence_id",
                                                            "id": eid,
                                                        }
                                                    ],
                                                },
                                            )
                                    else:
                                        answer = json.dumps(
                                            {
                                                "joined_evidence_id": eid,
                                                "daily_evidence_id": replies["daily"][
                                                    "evidence_id"
                                                ],
                                                "conclusion": "已核对事实与对照；没有足够证据认定促销是原因，仍需变更时间和历史。",
                                            },
                                            ensure_ascii=False,
                                        )
        yield AIMessageChunk(
            content=answer,
            tool_calls=calls,
            usage_metadata={
                "input_tokens": 50,
                "output_tokens": 30,
                "total_tokens": 80,
            },
        )


def main():
    from investigation_fixture import ROOT, InvestigationFixture

    output = Path(sys.argv[1]).resolve()
    evidence = (
        ROOT
        / "evidence/diagnosis-investigation/three-source"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    with InvestigationFixture(output, evidence) as fixture:
        agent_process = fixture.start_agent()
        assert fixture.call("list_sources", principal="bob")["sources"] == []
        baseline = fixture.baseline()
        (evidence / "independent-sql.json").write_text(
            json.dumps(baseline, ensure_ascii=False, indent=2)
        )
        session = fixture.agent(
            "/sessions",
            {
                "request_id": "question",
                "text": "为什么销售额下降？请跨客户与地区核对，并检查反证和缺口。",
            },
        )["session"]
        sid = session["session_id"]
        session = fixture.wait(sid)
        (evidence / "session.json").write_text(
            json.dumps(session, ensure_ascii=False, indent=2)
        )
        assert session["state"] == "completed", session.get("error") or session.get(
            "pending_input"
        )
        assert not any(a["kind"] == "report_id" for a in session["artifacts"])
        answer = json.loads(session["messages"][-1]["answer"])
        joined = fixture.call(
            "get_evidence", {"evidence_id": answer["joined_evidence_id"]}
        )
        daily = fixture.call(
            "get_evidence", {"evidence_id": answer["daily_evidence_id"]}
        )
        rows = sorted(
            [[scalar(value) for value in row] for row in joined["rows"]],
            key=lambda row: row[0],
        )
        assert rows == [list(row) for row in baseline["joined"]], (rows, baseline)
        assert sorted([[scalar(value) for value in row] for row in daily["rows"]]) == [
            list(row) for row in baseline["daily"]
        ]
        assert len(provenance_sources(joined["basis"])) == 3
        assert rows[-1][3:] == [None, None, None, None]
        assert (
            rows[0][-1] == rows[1][-1] == 0 and rows[0][3] == 100 and rows[2][3] == 40
        )
        activities = fixture.agent("/sessions/" + sid + "/activities?limit=100")[
            "items"
        ]
        assert {
            a["details"].get("category") for a in activities if a["kind"] == "finding"
        } >= {"fact", "candidate", "counterevidence", "gap"}
        adopted = session["adopted_skills"]["flowsql-source-correlation"]
        assert any(
            a["kind"] == "skill"
            and a["details"]["content_hash"] == adopted["content_hash"]
            for a in activities
        )
        with sqlite3.connect(fixture.root / "agent.sqlite") as db:
            before = db.execute(
                "SELECT count(*) FROM operations WHERE tool IN ('query','correlate_results')"
            ).fetchone()[0]
            assert before == 6
            calls = db.execute("SELECT tool,arguments,state FROM operations").fetchall()
        assert not any("private_margin" in arguments for _, arguments, _ in calls)
        fixture.agent(
            "/sessions/" + sid + "/messages",
            {
                "request_id": "report",
                "text": "请基于已有证据生成报告",
                "expected_context_revision": session["context_revision"],
            },
        )
        session = fixture.wait(sid)
        assert session["state"] == "completed", session.get("error")
        report_id = json.loads(session["messages"][-1]["answer"])["report_id"]
        report = fixture.call("get_report", {"report_id": report_id})
        assert report["evidence_ids"] == [answer["joined_evidence_id"]]
        with sqlite3.connect(fixture.root / "agent.sqlite") as db:
            assert (
                db.execute(
                    "SELECT count(*) FROM operations WHERE tool IN ('query','correlate_results')"
                ).fetchone()[0]
                == before
            )
        missing = fixture.agent(
            "/sessions", {"request_id": "missing", "text": "缺少日期，想比较销售变化"}
        )["session"]
        missing = fixture.wait(missing["session_id"])
        assert (
            missing["state"] == "waiting_input" and missing["pending_input"]["reason"]
        )
        question = missing["pending_input"]
        fixture.agent(
            "/sessions/" + missing["session_id"] + "/messages",
            {
                "request_id": "dates",
                "text": "比较12月1日与12月2日",
                "reply_to_question_id": question["question_id"],
                "expected_context_revision": missing["context_revision"],
            },
        )
        assert fixture.wait(missing["session_id"])["state"] == "completed"
        os.killpg(agent_process.pid, signal.SIGTERM)
        agent_process.wait(timeout=8)
        assert fixture.call("get_report", {"report_id": report_id})["evidence_ids"] == [
            answer["joined_evidence_id"]
        ]
        (evidence / "checks.json").write_text(
            json.dumps(
                {
                    "sources": 3,
                    "independent_sql_values": True,
                    "ordinary_answer_without_report": True,
                    "report_reuses_evidence": True,
                    "structured_question_answer": True,
                },
                indent=2,
            )
        )
    print(
        "PASS actual three-source discovery/correlation, SQL baseline, Skill/activity, missing input and requested report"
    )


if __name__ == "__main__":
    if sys.argv[1] == "--agent":
        import uvicorn
        from flowsql_diagnosis_agent.config import Configuration
        from flowsql_diagnosis_agent.server import create_app

        config = Configuration.load(sys.argv[2])
        uvicorn.run(
            create_app(config, Model()),
            host="127.0.0.1",
            port=config.port,
            access_log=False,
        )
    else:
        main()
