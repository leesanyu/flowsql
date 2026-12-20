// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "sql_parser.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <set>
#include <string_view>

#include "filter_expression.h"
#include "sql_aggregation.h"

namespace flowsql {

namespace {
bool FinishQuote(const char*& pos, const char* end, char quote) {
    while (pos < end) {
        if (*pos++ != quote) continue;
        if (pos == end || *pos != quote) return true;
        ++pos;
    }
    return false;
}

void SkipTrivia(const char*& pos, const char* end) {
    for (;;) {
        while (pos < end && std::isspace(static_cast<unsigned char>(*pos))) ++pos;
        if (end - pos < 2) return;
        if (pos[0] == '-' && pos[1] == '-') {
            pos = std::find(pos + 2, end, '\n');
        } else if (pos[0] == '/' && pos[1] == '*') {
            auto close = std::string_view(pos + 2, end - pos - 2).find("*/");
            if (close == std::string_view::npos) return;
            pos += close + 4;
        } else
            return;
    }
}

// A quoted relation stays in the source dialect. The channel name itself is a FlowSQL identifier.
bool ReadName(const char*& pos, const char* end) {
    const char* start = pos;
    while (pos < end) {
        if (*pos == '"' || *pos == '`') {
            if (pos != start && pos[-1] != '.') break;
            const char quote = *pos++;
            if (!FinishQuote(pos, end, quote)) return false;
        } else if (*pos == '.') {
            if (pos == start || pos[-1] == '.') return false;
            ++pos;
        } else if (std::isalnum(static_cast<unsigned char>(*pos)) || *pos == '_' ||
                   (*pos == '-' && (end - pos < 2 || pos[1] != '-')))
            ++pos;
        else
            break;
    }
    return start != pos && pos[-1] != '.';
}
}  // namespace

void SqlParser::SkipWhitespace() { SkipTrivia(pos_, end_); }

bool SqlParser::MatchKeyword(const char* keyword) {
    SkipWhitespace();
    size_t len = strlen(keyword);

    // 剩余输入不足以容纳关键字
    if (static_cast<size_t>(end_ - pos_) < len) return false;

    // 大小写不敏感匹配
    for (size_t i = 0; i < len; ++i) {
        if (std::toupper(static_cast<unsigned char>(pos_[i])) != std::toupper(static_cast<unsigned char>(keyword[i])))
            return false;
    }

    // 关键字后必须结束标识符，防止前缀误匹配（如 "SELECT" 匹配 "SELECT_FOO"）
    const char* after = pos_ + len;
    if (after < end_ && (std::isalnum(static_cast<unsigned char>(*after)) || *after == '_')) {
        return false;
    }

    pos_ += len;
    return true;
}

// 读取标识符：字母、数字、下划线、点、连字符
std::string SqlParser::ReadIdentifier() {
    SkipWhitespace();
    const char* start = pos_;
    while (pos_ < end_ &&
           (std::isalnum(static_cast<unsigned char>(*pos_)) || *pos_ == '_' || *pos_ == '.' || *pos_ == '-')) {
        ++pos_;
    }
    return std::string(start, pos_);
}

std::string SqlParser::ReadChannelRef(std::string* err) {
    if (err) err->clear();
    SkipWhitespace();
    const char* start = pos_;
    if (!ReadName(pos_, end_)) return "";
    const std::string base(start, pos_);

    const char* saved = pos_;
    SkipWhitespace();
    if (pos_ >= end_ || *pos_ != '[') {
        pos_ = saved;
        return base;
    }

    ++pos_;  // skip '['
    SkipWhitespace();
    if (pos_ >= end_) {
        if (err) *err = "invalid channel selector: missing ']'";
        return "";
    }

    std::string selector;
    if (*pos_ == '*') {
        selector = "[*]";
        ++pos_;
    } else {
        const char* digits_start = pos_;
        while (pos_ < end_ && std::isdigit(static_cast<unsigned char>(*pos_))) {
            ++pos_;
        }
        if (digits_start == pos_) {
            if (err) *err = "invalid channel selector: expected '*' or index";
            return "";
        }
        selector = "[";
        selector.append(digits_start, pos_);
        selector.push_back(']');
    }

    SkipWhitespace();
    if (pos_ >= end_ || *pos_ != ']') {
        if (err) *err = "invalid channel selector: missing ']'";
        return "";
    }
    ++pos_;  // skip ']'

    SkipWhitespace();
    if (pos_ < end_ && *pos_ == '[') {
        if (err) *err = "invalid channel selector: duplicate selector is not allowed";
        return "";
    }
    return base + selector;
}

// 读取值：带引号值按 SQL 成对引号解码；反斜杠保持普通字符。
bool SqlParser::ReadValue(std::string* value, std::string* error) {
    if (!value || !error) return false;
    value->clear();
    error->clear();
    SkipWhitespace();
    if (pos_ < end_ && (*pos_ == '"' || *pos_ == '\'')) {
        const char quote = *pos_++;
        while (pos_ < end_) {
            if (*pos_ != quote) {
                value->push_back(*pos_++);
                continue;
            }
            if (pos_ + 1 < end_ && pos_[1] == quote) {
                value->push_back(quote);
                pos_ += 2;
                continue;
            }
            ++pos_;
            return true;
        }
        *error = "unterminated quoted value";
        return false;
    }
    // 无引号：读到逗号、空白或结尾
    const char* start = pos_;
    while (pos_ < end_ && !std::isspace(static_cast<unsigned char>(*pos_)) && *pos_ != ',' && *pos_ != ';') ++pos_;
    value->assign(start, pos_);
    return true;
}

static bool IsSqlWordChar(char c) {
    const unsigned char value = static_cast<unsigned char>(c);
    return std::isalnum(value) || c == '_';
}

static const char* SkipAsciiWhitespace(const char* pos, const char* end) {
    while (pos < end && std::isspace(static_cast<unsigned char>(*pos))) ++pos;
    return pos;
}

static bool KeywordAt(const char* pos, const char* begin, const char* end, const char* keyword) {
    const size_t length = std::strlen(keyword);
    if (static_cast<size_t>(end - pos) < length || (pos > begin && IsSqlWordChar(pos[-1]))) return false;
    for (size_t i = 0; i < length; ++i) {
        if (std::toupper(static_cast<unsigned char>(pos[i])) != std::toupper(static_cast<unsigned char>(keyword[i]))) {
            return false;
        }
    }
    return pos + length == end || !IsSqlWordChar(pos[length]);
}

namespace {
bool Word(std::string_view token, std::string_view upper) {
    if (token.size() != upper.size()) return false;
    for (size_t i = 0; i < token.size(); ++i)
        if (std::toupper(static_cast<unsigned char>(token[i])) != upper[i]) return false;
    return true;
}

const char* TrimEnd(const char* start, const char* end) {
    while (end > start && std::isspace(static_cast<unsigned char>(end[-1]))) --end;
    return end;
}

std::string TrimRange(const char* begin, const char* end) {
    begin = SkipAsciiWhitespace(begin, end);
    return std::string(begin, TrimEnd(begin, end));
}

bool HasDatabaseReferenceShape(const std::string& source) { return std::count(source.begin(), source.end(), '.') >= 2; }

// A single forward cursor is shared by the projection, FROM tail and all operator filters.
// Nested SELECTs can contain channel references, but cannot delimit platform stages.
struct BoundaryScanner {
    const char* base;
    const char*& pos;
    const char* end;
    SqlStatement& stmt;
    bool relation_group = false;

    size_t Offset(const char* p) const { return static_cast<size_t>(p - base); }
    SqlRange Range(const char* first, const char* last) const { return {Offset(first), Offset(TrimEnd(first, last))}; }

    void BindPrefix(const char* start, const char* finish) {
        const char* dot = std::find(start, finish, '.');
        if (dot == finish || dot[1] == '"' || dot[1] == '`') return;
        const char* second = std::find(dot + 1, finish, '.');
        if (second == finish) {
            const std::string_view type(start, dot - start);
            if (Word(type, "DATAFRAME") || Word(type, "KAFKA") || Word(type, "MYSQL") || Word(type, "POSTGRES") ||
                Word(type, "CLICKHOUSE") || Word(type, "SQLITE"))
                stmt.error = "unexpected channel in database query";
            return;
        }
        stmt.channel_prefixes.push_back({Offset(start), Offset(second + 1)});
    }

    void Secondary() {
        SkipTrivia(pos, end);
        const char* start = pos;
        if (pos != end && *pos == '(') {
            relation_group = true;
            return;
        }
        if (!ReadName(pos, end)) {
            stmt.error = "invalid relation reference";
            return;
        }
        if (*start != '"' && *start != '`') BindPrefix(start, pos);
    }

    std::string_view Next(bool operator_filter = false) {
        int depth = 0, cases = 0;
        struct RelationScope {
            int depth;
            bool in_from;
        };
        std::vector<RelationScope> scopes;
        while (pos < end) {
            SkipTrivia(pos, end);
            if (pos == end) break;
            if (end - pos >= 2 && pos[0] == '/' && pos[1] == '*') {
                stmt.error = "unterminated comment";
                return {};
            }
            const char* start = pos;
            const char c = *pos++;
            const bool nested = !scopes.empty() && scopes.back().depth == depth;
            if (c == '\'' || c == '"' || c == '`') {
                if (!FinishQuote(pos, end, c)) {
                    stmt.error = "unterminated quote";
                    return {};
                }
            } else if (c == '(') {
                ++depth;
                if (relation_group) {
                    relation_group = false;
                    SkipTrivia(pos, end);
                    // Grouped joins and derived SELECTs share the same nesting stack.
                    if (!KeywordAt(pos, start, end, "SELECT")) {
                        scopes.push_back({depth, true});
                        Secondary();
                    }
                }
            } else if (c == ')') {
                if (!depth) {
                    stmt.error = "unmatched ')'";
                    return {};
                }
                if (nested) scopes.pop_back();
                --depth;
            } else if (c == ',' && nested && scopes.back().in_from) {
                Secondary();
            } else if (c == ';' || c == '\0') {
                stmt.error = "expected a single SELECT";
                return {};
            } else if (IsSqlWordChar(c)) {
                while (pos < end && IsSqlWordChar(*pos)) ++pos;
                std::string_view word(start, pos - start);
                if (Word(word, "CASE"))
                    ++cases;
                else if (cases && Word(word, "END"))
                    --cases;
                else if (Word(word, "SELECT")) {
                    if (operator_filter) {
                        stmt.error = "subqueries are unavailable in operator filters";
                        return {};
                    }
                    stmt.compound_source = true;
                    if (depth && !nested) scopes.push_back({depth, false});
                } else if (nested) {
                    if (Word(word, "FROM") || Word(word, "JOIN")) {
                        scopes.back().in_from = true;
                        Secondary();
                    } else if (Word(word, "WHERE") || Word(word, "GROUP") || Word(word, "ORDER") ||
                               Word(word, "UNION") || Word(word, "LIMIT") || Word(word, "HAVING"))
                        scopes.back().in_from = false;
                }
            }
            if (!stmt.error.empty()) return {};
            if (!depth && !cases) return {start, static_cast<size_t>(pos - start)};
        }
        if (depth || cases) stmt.error = "unterminated parenthesis or CASE";
        return {};
    }
};
}  // namespace

struct SqlParser::SourceClauses {
    const char *begin, *end;
    const char *group = nullptr, *window = nullptr, *where = nullptr;
    bool native = false, watermark = false, tumbling = false;
};

static bool SimpleName(const std::string& name) {
    return !name.empty() && !std::isdigit(static_cast<unsigned char>(name[0])) &&
           std::all_of(name.begin(), name.end(), IsSqlWordChar);
}

static std::string Upper(std::string text) {
    for (auto& c : text) c = std::toupper(static_cast<unsigned char>(c));
    return text;
}

void SqlParser::ParseAggregation(const SourceClauses& clauses, SqlStatement* stmt) {
    const auto* begin = clauses.begin;
    const auto* end = clauses.end;
    const auto* group = clauses.group;
    const auto* window = clauses.window;
    const bool watermark = clauses.watermark;
    const bool native = clauses.native;
    const auto& source = stmt->sources.front();
    const bool db = HasDatabaseReferenceShape(source);
    const bool dataframe = source.rfind("dataframe.", 0) == 0;
    const bool kafka = source.rfind("kafka.", 0) == 0;
    const bool df_output = stmt->dest.empty() || stmt->dest.rfind("dataframe.", 0) == 0;
    auto fail = [&](const std::string& msg) { stmt->error = "aggregate_parse: " + msg; };
    // Only an explicit FlowSQL window opts a database SELECT into the shared aggregate grammar.
    if (db && !dataframe && !kafka && !clauses.tumbling) return;
    if (watermark && !kafka && window) return fail("WATERMARK is unavailable on finite inputs");
    if (kafka && !window && (watermark || group)) return fail("Kafka aggregation requires WINDOW TUMBLING");
    if (!kafka && !window && (stmt->HasOperator() || !df_output || stmt->sources.size() != 1) && !dataframe) return;
    if (native && !window && !dataframe) return;
    auto query = std::make_shared<AggregateQuery>();
    static const std::unordered_map<std::string, AggregateKind> functions = {{"COUNT", AggregateKind::Count},
                                                                             {"SUM", AggregateKind::Sum},
                                                                             {"AVG", AggregateKind::Avg},
                                                                             {"MAX", AggregateKind::Max},
                                                                             {"MIN", AggregateKind::Min}};
    static const std::unordered_map<std::string, AggregateKind> generated = {{"window_start", AggregateKind::Start},
                                                                             {"window_end", AggregateKind::End},
                                                                             {"window_status", AggregateKind::Status}};
    bool aggregate = false;
    bool expression = false;
    for (size_t i = 0; i < stmt->columns.size(); ++i) {
        const auto& raw = stmt->columns[i];
        const auto& alias = stmt->column_aliases[i];
        const auto open = raw.find('(');
        if (open == std::string::npos) {
            const auto it = generated.find(raw);
            if (window && it != generated.end()) {
                if (!alias.empty()) return fail("window columns cannot be renamed");
                query->columns.push_back({it->second, "", raw});
            } else {
                if (!SimpleName(raw)) expression = true;
                query->columns.push_back({AggregateKind::Key, raw, alias.empty() ? raw : alias});
            }
            continue;
        }
        const auto fn = Upper(raw.substr(0, open));
        const auto it = functions.find(fn);
        if (it == functions.end()) {
            expression = true;
            continue;
        }
        aggregate = true;
        if (raw.back() != ')') return fail("incomplete aggregate");
        auto arg = TrimRange(raw.data() + open + 1, raw.data() + raw.size() - 1);
        const bool star = arg == "*" && fn == "COUNT";
        if (!star && !SimpleName(arg)) expression = true;
        query->columns.push_back({it->second, star ? "" : arg, alias.empty() ? fn + "(" + arg + ")" : alias});
    }
    if (!window && !aggregate && !group) {
        if (dataframe && native) return fail("unsupported DataFrame projection or clause");
        return;
    }
    if (kafka && !window) return fail("Kafka aggregation requires WINDOW TUMBLING");
    if (!window && !dataframe && (expression || !aggregate)) return;
    query->streaming = kafka;
    const bool valid_io = kafka ? source.size() > 6 && stmt->dest.rfind("kafka.", 0) == 0 && stmt->dest.size() > 6
                                : (db || dataframe) && df_output;
    if (!aggregate || expression || native || (kafka && stmt->HasOperator()) || !valid_io || stmt->sources.size() != 1)
        return fail("unsupported aggregation source, projection, clause or destination");
    const char* first = std::min(group ? group : end, window ? window : end);
    pos_ = begin;
    end_ = first;
    if (!stmt->stage_filters.empty() && stmt->stage_filters.front().after_stage == 0)
        stmt->stage_filters.erase(stmt->stage_filters.begin());
    if (MatchKeyword("WHERE")) {
        stmt->where_clause = TrimRange(pos_, first);
        std::string reason;
        if (!ParseFilterExpression(stmt->where_clause, &query->filter, &reason)) return fail("WHERE: " + reason);
        if (window) {
            const auto reserved = [&](const auto& visit, const FilterExpr& expr) -> bool {
                if (expr.kind == FilterExprKind::kField && generated.count(expr.field_name)) return true;
                for (const auto& child : expr.operands)
                    if (visit(visit, *child)) return true;
                return false;
            };
            if (reserved(reserved, *query->filter)) return fail("WHERE cannot refer to window output");
        }
    } else if (pos_ != first)
        return fail("unexpected source clause");
    pos_ = first;
    end_ = end;
    std::set<std::string> keys, outputs;
    if (MatchKeyword("GROUP")) {
        if (!MatchKeyword("BY")) return fail("expected GROUP BY");
        for (;;) {
            auto key = ReadIdentifier();
            if (!SimpleName(key) || !keys.insert(key).second) return fail("invalid or repeated key: " + key);
            query->keys.push_back(key);
            SkipWhitespace();
            if (pos_ == end_ || *pos_ != ',') break;
            ++pos_;
        }
    }
    if (window) {
        auto take = [&](char ch) {
            SkipWhitespace();
            if (pos_ == end_ || *pos_ != ch) return false;
            ++pos_;
            return true;
        };
        if (!MatchKeyword("WINDOW") || !MatchKeyword("TUMBLING") || !take('('))
            return fail("expected WINDOW TUMBLING (");
        query->time_field = ReadIdentifier();
        if (!SimpleName(query->time_field) || generated.count(query->time_field)) return fail("invalid time field");
        if (MatchKeyword("UNIT")) {
            query->unit = ReadIdentifier();
            if (query->unit.empty()) return fail("missing UNIT");
        }
        auto interval = [&](int64_t minimum, int64_t* ms) {
            if (!MatchKeyword("INTERVAL")) return false;
            SkipWhitespace();
            int64_t value = 0;
            auto number = std::from_chars(pos_, end_, value);
            if (number.ec != std::errc{} || value < minimum || *pos_ == '-' || number.ptr == end_ ||
                !std::isspace(static_cast<unsigned char>(*number.ptr)))
                return false;
            pos_ = number.ptr;
            const auto scale = Upper(ReadIdentifier());
            const int64_t factor = scale == "SECOND" ? 1000 : scale == "MINUTE" ? 60000 : scale == "HOUR" ? 3600000 : 0;
            if (!factor || value > INT64_MAX / factor) return false;
            *ms = value * factor;
            return true;
        };
        if (!take(',') || !interval(1, &query->width_ms) || !take(')')) return fail("invalid window interval");
        if (kafka && MatchKeyword("WATERMARK") && (!MatchKeyword("DELAY") || !interval(0, &query->delay_ms)))
            return fail("invalid WATERMARK DELAY interval");
    }
    SkipWhitespace();
    if (pos_ != end_) return fail("unexpected aggregation clause");
    for (const auto& col : query->columns) {
        if (!outputs.insert(col.name).second) return fail("duplicate output " + col.name);
        if (col.kind == AggregateKind::Key && !keys.erase(col.field))
            return fail("ungrouped or repeated column " + col.field);
        if (window && (generated.count(col.field) || (generated.count(col.name) && col.kind != generated.at(col.name))))
            return fail("ambiguous window column");
    }
    if (!keys.empty()) return fail("missing group key in SELECT");
    if (window)
        for (const auto& item : generated)
            if (!outputs.count(item.first)) return fail("missing " + item.first);
    stmt->aggregation = std::move(query);
}

std::string SqlStatement::DatabaseQuery() const {
    std::string sql;
    sql.reserve(query.end - query.begin);
    size_t cursor = query.begin;
    for (auto prefix : channel_prefixes) {
        sql.append(text, cursor, prefix.begin - cursor);
        cursor = prefix.end;
    }
    sql.append(text, cursor, query.end - cursor);
    return sql;
}

SqlStatement SqlParser::Parse(const std::string& sql) {
    SqlStatement stmt;
    stmt.text = sql;
    pos_ = sql.data();
    end_ = pos_ + sql.size();
    BoundaryScanner scan{pos_, pos_, end_, stmt};
    auto fail = [&](std::string error) {
        if (stmt.error.empty()) stmt.error = std::move(error);
        return std::move(stmt);
    };
    if (!MatchKeyword("SELECT")) return fail("expected SELECT");
    SkipWhitespace();
    const char* column = pos_;
    const char* alias = nullptr;
    for (;;) {
        const auto token = scan.Next();
        if (token.empty()) return fail("expected FROM");
        if (Word(token, "INTO")) return fail("unexpected INTO before FROM");
        if (Word(token, "AS")) {
            if (alias) return fail("duplicate AS");
            alias = token.data();
        }
        const bool from = Word(token, "FROM");
        if (!from && token != ",") continue;
        auto expression = TrimRange(column, alias ? alias : token.data());
        if (expression.empty()) return fail("expected column name or * after SELECT");
        if (!from || !stmt.columns.empty() || expression != "*" || alias) {
            stmt.columns.push_back(std::move(expression));
            stmt.column_aliases.push_back(alias ? TrimRange(alias + 2, token.data()) : "");
            if (alias && stmt.column_aliases.back().empty()) return fail("expected alias after AS");
        }
        if (from) break;
        SkipWhitespace();
        column = pos_;
        alias = nullptr;
    }

    SkipWhitespace();
    const char* source = pos_;
    auto name = ReadChannelRef(&stmt.error);
    if (name.empty()) return fail("expected source channel name after FROM");
    stmt.source = scan.Range(source, pos_);
    const bool db = HasDatabaseReferenceShape(name);
    if (db) scan.BindPrefix(source, TrimEnd(source, pos_));
    if (!stmt.error.empty()) return stmt;
    stmt.sources.push_back(std::move(name));
    SkipWhitespace();
    while (pos_ < end_ && *pos_ == ',') {
        ++pos_;
        auto other = ReadChannelRef(&stmt.error);
        if (other.empty()) return fail("expected source channel name after ','");
        if (HasDatabaseReferenceShape(other)) return fail("ambiguous database sources");
        stmt.sources.push_back(std::move(other));
        SkipWhitespace();
    }

    SourceClauses clauses{pos_, end_};
    bool join = false, from_list = true, set_branch = false;
    const char* predicate = nullptr;
    while (pos_ < end_) {
        const auto token = scan.Next();
        if (token.empty()) break;
        const char* at = token.data();
        if (Word(token, "USING")) {
            SkipWhitespace();
            if (pos_ < end_ && *pos_ == '(') {
                if (!join) return fail("USING (...) requires JOIN");
                join = false;
                continue;
            }
            pos_ = at;
            break;
        }
        if (Word(token, "INTO") || Word(token, "WITH") || Word(token, "THEN")) {
            pos_ = at;
            break;
        }
        if (Word(token, "WHERE")) {
            clauses.where = at;
            SkipWhitespace();
            predicate = pos_;
            from_list = false;
            join = false;
        } else if (Word(token, "GROUP")) {
            clauses.group = at;
            stmt.grouped = true;
            from_list = false;
        } else if (Word(token, "WINDOW")) {
            clauses.window = at;
            SkipWhitespace();
            clauses.tumbling = KeywordAt(pos_, at, end_, "TUMBLING");
        } else if (Word(token, "WATERMARK")) {
            clauses.watermark = true;
        } else if (Word(token, "JOIN") || Word(token, "FROM") || (token == "," && from_list)) {
            if (Word(token, "FROM")) {
                if (!set_branch) return fail("ambiguous FROM");
                set_branch = false;
                from_list = true;
            }
            stmt.compound_source = true;
            join = Word(token, "JOIN");
            clauses.native = true;
            scan.Secondary();
            if (!stmt.error.empty()) return stmt;
        } else if (Word(token, "UNION") || Word(token, "INTERSECT") || Word(token, "EXCEPT")) {
            set_branch = true;
            stmt.compound_source = true;
            clauses.native = true;
        } else if (Word(token, "HAVING") || Word(token, "ORDER") || Word(token, "LIMIT") || Word(token, "OFFSET") ||
                   Word(token, "FETCH") || Word(token, "FOR")) {
            stmt.having |= Word(token, "HAVING");
            clauses.native = true;
            from_list = false;
        }
    }
    if (!stmt.error.empty()) return stmt;
    clauses.end = pos_;
    stmt.query = scan.Range(SkipAsciiWhitespace(sql.data(), end_), pos_);
    if (db) {
        const auto& ref = stmt.sources.front();
        const std::string_view prefix(ref.data(), ref.find('.', ref.find('.') + 1) + 1);
        for (auto range : stmt.channel_prefixes) {
            if (std::string_view(sql.data() + range.begin, range.end - range.begin) != prefix)
                return fail("cross-channel database reference");
        }
    } else if (!stmt.channel_prefixes.empty())
        return fail("unexpected database reference");
    if (clauses.where == clauses.begin) {
        stmt.where_clause = TrimRange(predicate, clauses.end);
        if (stmt.where_clause.empty()) return fail("source-stage WHERE expression must not be empty");
        if (stmt.sources.size() != 1) return fail("source-stage WHERE does not support multiple sources");
        if (!db) stmt.stage_filters.push_back({0, stmt.where_clause});
    } else if (!db && clauses.begin < clauses.end && !clauses.native && !clauses.group && !clauses.window) {
        return fail("unexpected source SQL tail: " + TrimRange(clauses.begin, clauses.end));
    }
    auto parse_with_params = [this](std::unordered_map<std::string, std::string>* out, std::string* err) -> bool {
        if (!out || !err) return false;
        out->clear();
        if (!MatchKeyword("WITH")) return true;
        bool parsed_any = false;
        while (true) {
            std::string key = ReadIdentifier();
            if (key.empty()) {
                *err = parsed_any ? "expected WITH key after ','" : "expected key after WITH";
                return false;
            }

            SkipWhitespace();
            if (pos_ >= end_ || *pos_ != '=') {
                *err = "expected = after WITH key: " + key;
                return false;
            }
            ++pos_;

            SkipWhitespace();
            if (KeywordAt(pos_, pos_, end_, "INTO") || KeywordAt(pos_, pos_, end_, "THEN") ||
                KeywordAt(pos_, pos_, end_, "WHERE")) {
                *err = "expected value after WITH key: " + key;
                return false;
            }
            std::string val;
            std::string value_error;
            if (!ReadValue(&val, &value_error)) {
                *err = value_error + " after WITH key: " + key;
                return false;
            }
            if (val.empty()) {
                *err = "expected value after WITH key: " + key;
                return false;
            }
            if (out->find(key) != out->end()) {
                *err = "duplicate WITH key: " + key;
                return false;
            }
            out->emplace(std::move(key), std::move(val));
            parsed_any = true;

            SkipWhitespace();
            if (pos_ < end_ && *pos_ == ',') {
                ++pos_;
            } else {
                break;
            }
        }
        return true;
    };

    const char* stage_begin = pos_;
    if (MatchKeyword("USING")) {
        do {
            const auto op = ReadIdentifier();
            const auto dot = op.find('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 == op.size())
                return fail("expected category.name format after USING/THEN, got: " + op);
            stmt.operators.push_back({op.substr(0, dot), op.substr(dot + 1)});
            if (!parse_with_params(&stmt.operator_with_params.emplace_back(), &stmt.error)) return stmt;
            if (MatchKeyword("WHERE")) {
                SkipWhitespace();
                const char* start = pos_;
                while (pos_ < end_) {
                    const auto token = scan.Next(true);
                    if (token.empty()) break;
                    if (Word(token, "THEN") || Word(token, "INTO")) {
                        pos_ = token.data();
                        break;
                    }
                    if (Word(token, "WHERE") || Word(token, "USING") || Word(token, "WITH"))
                        return fail("operator-stage WHERE clause contains unexpected " + std::string(token));
                }
                if (!stmt.error.empty()) return stmt;
                const auto range = scan.Range(start, pos_);
                if (range.begin == range.end) return fail("operator-stage WHERE expression must not be empty");
                stmt.stage_filters.push_back(
                    {static_cast<uint32_t>(stmt.operators.size()), sql.substr(range.begin, range.end - range.begin)});
            }
            stmt.stages.push_back(scan.Range(stage_begin, pos_));
            stage_begin = pos_;
        } while (MatchKeyword("THEN"));
        if (MatchKeyword("WITH")) return fail("global WITH is not supported; use WITH after each operator");
    }
    const char* target = pos_;
    if (MatchKeyword("INTO")) {
        stmt.dest = ReadChannelRef(&stmt.error);
        if (stmt.dest.empty()) return fail("expected destination channel name after INTO");
        std::unordered_map<std::string, std::string> options;
        if (!parse_with_params(&options, &stmt.error)) return stmt;
        if (!options.empty()) {
            if (!db || stmt.HasOperator() || !HasDatabaseReferenceShape(stmt.dest) ||
                stmt.dest.rfind("dataframe.", 0) == 0 || options.size() != 1 || !options.count("result"))
                return fail("WITH result requires direct database transfer to a table");
            const auto& mode = options.at("result");
            if (mode != "summary" && mode != "snapshot") return fail("expected result='summary' or 'snapshot'");
            stmt.transfer_summary = mode == "summary";
        }
        stmt.target = scan.Range(target, pos_);
    }
    SkipWhitespace();
    if (pos_ != end_) return fail("unexpected trailing input: " + TrimRange(pos_, end_));
    ParseAggregation(clauses, &stmt);
    return stmt;
}

bool SqlParser::ValidateWhereClause(const std::string& clause) {
    // 先剥离注释，防止注释内的关键字绕过检查
    std::string stripped;
    stripped.reserve(clause.size());
    size_t i = 0;
    while (i < clause.size()) {
        // 块注释 /* ... */
        if (i + 1 < clause.size() && clause[i] == '/' && clause[i + 1] == '*') {
            i += 2;
            while (i + 1 < clause.size() && !(clause[i] == '*' && clause[i + 1] == '/')) ++i;
            if (i + 1 < clause.size()) i += 2;  // 跳过 */
            stripped += ' ';
            continue;
        }
        // 行注释 -- ...
        if (i + 1 < clause.size() && clause[i] == '-' && clause[i + 1] == '-') {
            while (i < clause.size() && clause[i] != '\n') ++i;
            stripped += ' ';
            continue;
        }
        stripped += clause[i++];
    }

    std::string upper = stripped;
    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);

    static const char* forbidden[] = {
        "DROP",     "DELETE", "INSERT", "UPDATE", "ALTER", "CREATE", "EXEC", "EXECUTE",
        "TRUNCATE", "GRANT",  "REVOKE", "--",     "/*",    "*/",     ";",
    };

    for (const char* kw : forbidden) {
        std::string keyword(kw);
        auto pos = upper.find(keyword);
        if (pos != std::string::npos) {
            if (std::isalpha(keyword[0])) {
                bool word_start = (pos == 0 || !std::isalnum(upper[pos - 1]));
                bool word_end = (pos + keyword.size() >= upper.size() || !std::isalnum(upper[pos + keyword.size()]));
                if (word_start && word_end) return false;
            } else {
                return false;
            }
        }
    }
    return true;
}

}  // namespace flowsql
