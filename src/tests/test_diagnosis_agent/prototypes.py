"""T1 bounded real-model runtime comparison; fixture tools are not F1 acceptance."""

import asyncio
import importlib.metadata
import json
import sys
import time
from pathlib import Path
from typing import Annotated, TypedDict

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from diagnosis_models import ModelConfiguration
from test_environment.config import Config

QUESTION = "有人说所有DNS均慢且未见响应说明服务端故障。先调用dns_observations，基于结果简短反驳并说明缺口。"
INSTRUCTIONS = "你是诊断Agent。必须使用工具，区分事实、候选原因和缺口，不推测确定根因。只写公开结论。"
DATA = {
    "fixture": "F3 canonical counterevidence subset, not live F1",
    "complete_latency_ns": [10000000, 10000000],
    "query_only": 2,
    "response_only": 1,
    "capture_completeness": "unknown",
}


async def run(name, selected, key, output):
    calls = []

    async def dns_observations() -> str:
        """Read bounded DNS observation fixture, including counterevidence and gaps."""
        calls.append("dns_observations")
        return json.dumps(DATA)

    started = time.monotonic()
    record = {
        "runtime": name,
        "model": selected["model"],
        "bill": "unknown",
        "fixture": DATA["fixture"],
    }
    try:
        if name == "langgraph":
            from langchain_core.messages import HumanMessage, SystemMessage, ToolMessage
            from langchain_core.tools import tool
            from langchain_openai import ChatOpenAI
            from langgraph.checkpoint.sqlite.aio import AsyncSqliteSaver
            from langgraph.graph import END, START, StateGraph
            from langgraph.graph.message import add_messages

            class State(TypedDict):
                messages: Annotated[list, add_messages]

            model = ChatOpenAI(
                model=selected["model"],
                base_url=selected["base_url"],
                api_key=key,
                use_responses_api=True,
                reasoning={"effort": selected["reasoning_effort"]},
                store=False,
                streaming=True,
                max_retries=0,
                timeout=30,
            ).bind_tools([tool(dns_observations)])

            async def agent(state):
                message = await model.ainvoke(
                    [SystemMessage(INSTRUCTIONS), *state["messages"]]
                )
                record.setdefault("usage", []).append(message.usage_metadata)
                return {"messages": [message]}

            async def tools(state):
                return {
                    "messages": [
                        ToolMessage(await dns_observations(), tool_call_id=call["id"])
                        for call in state["messages"][-1].tool_calls
                    ]
                }

            builder = StateGraph(State)
            builder.add_node("agent", agent)
            builder.add_node("tools", tools)
            builder.add_edge(START, "agent")
            builder.add_conditional_edges(
                "agent", lambda s: "tools" if s["messages"][-1].tool_calls else END
            )
            builder.add_edge("tools", "agent")
            path = str(output / "langgraph.sqlite")
            async with AsyncSqliteSaver.from_conn_string(path) as saver:
                graph = builder.compile(checkpointer=saver)
                state = await graph.ainvoke(
                    {"messages": [HumanMessage(QUESTION)]},
                    {
                        "configurable": {"thread_id": "alice-fixture"},
                        "recursion_limit": 8,
                    },
                )
                record["answer"] = state["messages"][-1].text
            async with AsyncSqliteSaver.from_conn_string(path) as saver:
                restored = await builder.compile(checkpointer=saver).aget_state(
                    {"configurable": {"thread_id": "alice-fixture"}}
                )
                assert restored.values["messages"][-1].text == record["answer"]
                record["disk_reopen"] = True
        elif name == "openai-agents":
            from agents import (
                Agent,
                ModelSettings,
                OpenAIResponsesModel,
                RunConfig,
                Runner,
                SQLiteSession,
                function_tool,
            )
            from openai import AsyncOpenAI
            from openai.types.shared import Reasoning

            async with AsyncOpenAI(
                base_url=selected["base_url"], api_key=key, max_retries=0, timeout=30
            ) as client:
                agent = Agent(
                    name="diagnosis-probe",
                    instructions=INSTRUCTIONS,
                    model=OpenAIResponsesModel(
                        model=selected["model"], openai_client=client
                    ),
                    tools=[function_tool(dns_observations)],
                    model_settings=ModelSettings(
                        store=False,
                        reasoning=Reasoning(effort=selected["reasoning_effort"]),
                    ),
                )
                session = SQLiteSession(
                    "alice-fixture", db_path=str(output / "agents.sqlite")
                )
                result = Runner.run_streamed(
                    agent,
                    QUESTION,
                    session=session,
                    max_turns=4,
                    run_config=RunConfig(tracing_disabled=True),
                )
                async for _ in result.stream_events():
                    pass
                record["answer"] = result.final_output
                record["usage"] = str(result.context_wrapper.usage)
                session.close()
                restored = SQLiteSession(
                    "alice-fixture", db_path=str(output / "agents.sqlite")
                )
                record["disk_reopen"] = bool(await restored.get_items())
                restored.close()
        else:
            from pydantic_ai import Agent, UsageLimits
            from pydantic_ai.models.openai import OpenAIResponsesModel
            from pydantic_ai.providers.openai import OpenAIProvider

            agent = Agent(
                OpenAIResponsesModel(
                    selected["model"],
                    provider=OpenAIProvider(base_url=selected["base_url"], api_key=key),
                ),
                instructions=INSTRUCTIONS,
                tools=[dns_observations],
                model_settings={
                    "openai_store": False,
                    "openai_reasoning_effort": selected["reasoning_effort"],
                },
            )
            async with agent.run_stream_events(
                QUESTION, usage_limits=UsageLimits(request_limit=4)
            ) as events:
                async for event in events:
                    pass
                result = events.result
                record["answer"] = result.output
                record["usage"] = str(result.usage)
                from pydantic_ai.messages import ModelMessagesTypeAdapter

                path = output / "pydantic-messages.json"
                path.write_bytes(
                    ModelMessagesTypeAdapter.dump_json(result.all_messages())
                )
                record["disk_reopen"] = bool(
                    ModelMessagesTypeAdapter.validate_json(path.read_bytes())
                )
        assert calls and record["answer"] and "10" in record["answer"], (
            "must receive conclusion after actual tool result"
        )
        record["status"] = "passed"
    except Exception as error:  # noqa: BLE001 -- prototype records a failed candidate and compares the next
        record.update(
            status="failed",
            error_type=type(error).__name__,
            detail=str(error).replace(key, "<redacted>")[:1800],
        )
    record.update(
        elapsed_seconds=round(time.monotonic() - started, 3),
        tool_calls=len(calls),
        version=importlib.metadata.version(name),
    )
    (output / (name + ".json")).write_text(
        json.dumps(record, ensure_ascii=False, indent=2)
    )
    print(json.dumps(record, ensure_ascii=False), flush=True)
    return record


async def main():
    config = Config()
    models = config.models
    assert isinstance(models, ModelConfiguration)
    selected = models.data["codex"]
    output = ROOT / "evidence/diagnosis-agent/t1"
    output.mkdir(parents=True, exist_ok=True)
    results = []
    for name in sys.argv[1:] or ["langgraph", "openai-agents", "pydantic-ai-slim"]:
        results.append(
            await asyncio.wait_for(run(name, selected, models.secret(), output), 90)
        )
    (output / "comparison.json").write_text(
        json.dumps(results, ensure_ascii=False, indent=2)
    )


if __name__ == "__main__":
    asyncio.run(main())
