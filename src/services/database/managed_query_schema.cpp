// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "managed_query_schema.h"

#include "db_session.h"

#include <arrow/util/key_value_metadata.h>
#include <arrow/util/string.h>
#include <algorithm>
#include <cctype>
#include "managed_dataset.h"
#include "metadata_deadline.h"

namespace flowsql::database {
namespace {
struct Token {
    std::string text;
    bool identifier = false;
    bool Keyword(std::string_view keyword) const {
        if (identifier || text.size() != keyword.size()) return false;
        for (size_t i = 0; i < text.size(); ++i)
            if (std::toupper(static_cast<unsigned char>(text[i])) != keyword[i]) return false;
        return true;
    }
};

// Only inspect the existing single-relation SELECT shape. SQL execution remains owned by the driver.
std::vector<Token> Tokens(std::string_view sql) {
    std::vector<Token> output;
    for (size_t i = 0; i < sql.size();) {
        const auto ch = static_cast<unsigned char>(sql[i]);
        if (std::isspace(ch)) {
            ++i;
            continue;
        }
        if (sql.substr(i, 2) == "--") {
            i = sql.find_first_of("\r\n", i + 2);
            continue;
        }
        if (sql.substr(i, 2) == "/*") {
            auto end = sql.find("*/", i + 2);
            if (end == sql.npos) return {};
            i = end + 2;
            continue;
        }
        if (sql[i] == '"' || sql[i] == '`' || sql[i] == '\'') {
            const char quote = sql[i++];
            std::string value;
            bool closed = false;
            while (i < sql.size()) {
                const char next = sql[i++];
                if (next == quote) {
                    if (i < sql.size() && sql[i] == quote) {
                        value += quote;
                        ++i;
                    } else {
                        closed = true;
                        break;
                    }
                } else
                    value += next;
            }
            if (!closed) return {};
            output.push_back({quote == '\'' ? "'" : value, quote != '\''});
        } else if (std::isalnum(ch) || sql[i] == '_') {
            const size_t start = i++;
            while (i < sql.size() && (std::isalnum(static_cast<unsigned char>(sql[i])) || sql[i] == '_')) ++i;
            output.push_back({std::string(sql.substr(start, i - start)), false});
        } else {
            output.push_back({std::string(1, sql[i++]), false});
        }
    }
    return output;
}
}  // namespace

arrow::Result<ManagedProjection> ResolveProjection(IDbSession& session, std::string_view query) {
    ManagedProjection result;
    if (!session.managed_source) return result;
    auto tokens = Tokens(query);
    if (tokens.empty() || !tokens[0].Keyword("SELECT")) return result;
    size_t from = 1;
    int depth = 0;
    for (; from < tokens.size(); ++from) {
        if (tokens[from].text == "(") ++depth;
        if (tokens[from].text == ")") --depth;
        if (!depth && tokens[from].Keyword("FROM")) break;
    }
    if (from + 1 >= tokens.size() || tokens[from + 1].text == "(") return result;
    auto& source = *session.managed_source;
    PhysicalRelation object;
    auto& r = object.relation;
    r = source.base;
    auto name = [&](const Token& token) {
        auto value = token.text;
        if (!token.identifier && r.dialect == "postgres")
            for (char& c : value) c = std::tolower(static_cast<unsigned char>(c));
        return value;
    };
    size_t pos = from + 1;
    if (pos + 2 < tokens.size() && tokens[pos + 1].text == ".") {
        r.schema = name(tokens[pos]);
        if (r.dialect == "sqlite") {
            if (!arrow::internal::AsciiEqualsCaseInsensitive(r.schema, "main")) return result;
            r.schema = "main";
        }
        if (r.dialect != "postgres") r.database = r.schema;
        pos += 2;
    }
    r.name = name(tokens[pos]);
    if (r.dialect == "sqlite") r.name = arrow::internal::AsciiToLower(r.name);
    // Joining, set operations and table functions have no single physical column lineage.
    if (pos + 1 < tokens.size() && tokens[pos + 1].text == "(") return result;
    bool in_source = true;
    for (size_t i = pos + 1; i < tokens.size(); ++i) {
        const auto& t = tokens[i];
        if (t.text == "(") ++depth;
        if (t.text == ")") --depth;
        if (depth) continue;
        if (t.Keyword("WHERE") || t.Keyword("GROUP") || t.Keyword("ORDER") || t.Keyword("LIMIT")) in_source = false;
        if ((in_source && t.text == ",") || t.Keyword("JOIN") || t.Keyword("UNION") || t.Keyword("EXCEPT") ||
            t.Keyword("INTERSECT"))
            return result;
    }
    DataSemanticsError error;
    if (source.Resolve(session, &object, &result.info, &error, MetadataIoNow() + 5000, false))
        return arrow::Status::Invalid(error.code, ": ", error.message);
    if (result.info.producer.empty()) return result;
    size_t begin = 1;
    if (tokens[begin].Keyword("DISTINCT") || tokens[begin].Keyword("ALL")) ++begin;
    while (begin < from) {
        size_t end = begin;
        int nested = 0;
        for (; end < from; ++end) {
            if (tokens[end].text == "(") ++nested;
            if (tokens[end].text == ")") --nested;
            if (!nested && tokens[end].text == ",") break;
        }
        size_t field = begin;
        while (field + 2 < end && tokens[field + 1].text == ".") field += 2;
        auto identifier = [](const Token& t) {
            return t.identifier || (!t.text.empty() && (std::isalpha(static_cast<unsigned char>(t.text.front())) ||
                                                        t.text.front() == '_'));
        };
        if (field + 1 == end && tokens[field].text == "*" && !tokens[field].identifier) {
            for (const auto& col : r.fields) result.columns.push_back(col.name);
        } else {
            const bool direct =
                identifier(tokens[field]) &&
                (field + 1 == end || (field + 2 == end && identifier(tokens[field + 1])) ||
                 (field + 3 == end && tokens[field + 1].Keyword("AS") && identifier(tokens[field + 2])));
            auto column = direct ? name(tokens[field]) : "";
            if (direct && (r.dialect == "sqlite" || r.dialect == "mysql")) {
                for (const auto& col : r.fields) {
                    if (arrow::internal::AsciiEqualsCaseInsensitive(column, col.name)) {
                        column = col.name;
                        break;
                    }
                }
            }
            result.columns.push_back(std::move(column));
        }
        begin = end + 1;
    }
    return result;
}

arrow::Result<std::shared_ptr<arrow::Schema>> ManagedProjection::Bind(
    const std::shared_ptr<arrow::Schema>& physical) const {
    if (info.producer.empty()) return physical;
    auto fields = physical->fields();
    if (fields.size() != columns.size()) return arrow::Status::Invalid("managed projection width mismatch");
    if (info.schema) {
        for (size_t i = 0; i < fields.size(); ++i) {
            if (columns[i].empty()) continue;
            auto field = info.schema->GetFieldByName(columns[i]);
            if (field) fields[i] = field->WithName(fields[i]->name());
        }
    }
    auto original = info.schema ? info.schema->metadata() : physical->metadata();
    auto meta = original ? original->Copy() : std::make_shared<arrow::KeyValueMetadata>();
    ARROW_RETURN_NOT_OK(meta->Set("flowsql.producer", info.producer));
    ARROW_RETURN_NOT_OK(meta->Set("flowsql.entity", info.entity));
    ARROW_RETURN_NOT_OK(meta->Set("flowsql.role", info.role));
    ARROW_RETURN_NOT_OK(meta->Set("flowsql.dictionary_resource", info.resource));
    return arrow::schema(std::move(fields), std::move(meta));
}
}  // namespace flowsql::database
