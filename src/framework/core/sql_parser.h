// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef _FLOWSQL_FRAMEWORK_CORE_SQL_PARSER_H_
#define _FLOWSQL_FRAMEWORK_CORE_SQL_PARSER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace flowsql {

struct AggregateQuery;

struct StageFilterClause {
    uint32_t after_stage = 0;
    std::string filter_text;
};

struct OperatorRef {
    std::string category;
    std::string name;
};

// Half-open byte offsets into the owning statement. Copies and moves keep the same bindings.
struct SqlRange {
    size_t begin = 0;
    size_t end = 0;
};

// SQL 解析结果
struct SqlStatement {
    std::vector<std::string> sources;                                                // FROM 后的全部源通道名
    std::vector<OperatorRef> operators;                                              // USING/THEN 算子链
    std::vector<std::unordered_map<std::string, std::string>> operator_with_params;  // 与 operators 等长并按索引对应
    std::string dest;                         // INTO 后的目标通道名（可选，空表示直接返回结果）
    std::vector<std::string> columns;         // SELECT 后的列名（空表示 *）
    std::vector<std::string> column_aliases;  // 与 columns 等长；无别名为空
    std::string where_clause;                 // WHERE 后的过滤条件（可选，空表示无过滤）
    std::vector<StageFilterClause> stage_filters;  // source stage 0，operator stage 1..N
    std::string text;
    SqlRange query, source, target;
    std::vector<SqlRange> channel_prefixes;  // Bound category.channel. prefixes, in original order
    std::vector<SqlRange> stages;            // USING/THEN through the end of the stage filter
    bool grouped = false;
    bool having = false;
    bool transfer_summary = false;           // INTO <database table> WITH result='summary'
    bool compound_source = false;            // A join, set operation or nested SELECT precludes field attribution
    std::string SqlPart() const { return text.substr(query.begin, query.end - query.begin); }
    std::string DatabaseQuery() const;

    std::string error;  // 解析错误信息（空表示成功）

    std::shared_ptr<const AggregateQuery> aggregation;

    // 是否有算子
    bool HasOperator() const { return !operators.empty(); }
};

// 递归下降 SQL 解析器
// 语法：SELECT [* | col1, col2, ...] FROM <source> [WHERE <condition>]
//       [USING <category.name> [WITH key=val,...] (THEN <category.name> [WITH ...])*] [INTO <dest>]
class SqlParser {
 public:
    SqlStatement Parse(const std::string& sql);

    // 验证 WHERE 子句安全性（拒绝 SQL 注入关键字）
    static bool ValidateWhereClause(const std::string& clause);

 private:
    struct SourceClauses;
    void ParseAggregation(const SourceClauses& clauses, SqlStatement* stmt);

    // 词法辅助
    void SkipWhitespace();
    bool MatchKeyword(const char* keyword);
    std::string ReadIdentifier();
    std::string ReadChannelRef(std::string* err);
    bool ReadValue(std::string* value, std::string* error);

    const char* pos_ = nullptr;
    const char* end_ = nullptr;
};

}  // namespace flowsql

#endif  // _FLOWSQL_FRAMEWORK_CORE_SQL_PARSER_H_
