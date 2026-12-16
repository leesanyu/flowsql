// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#pragma once
#include <arrow/api.h>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace flowsql::npm {
enum class DatabaseBackend { kSqlite, kMysql, kPostgres, kClickHouse };

inline bool ParseBackend(std::string_view category, DatabaseBackend* backend) {
    if (category == "sqlite")
        *backend = DatabaseBackend::kSqlite;
    else if (category == "mysql")
        *backend = DatabaseBackend::kMysql;
    else if (category == "postgres" || category == "postgresql")
        *backend = DatabaseBackend::kPostgres;
    else if (category == "clickhouse")
        *backend = DatabaseBackend::kClickHouse;
    else
        return false;
    return true;
}

inline std::string QuoteIdentifier(std::string_view identifier) {
    std::string quoted = "\"";
    for (const char character : identifier) {
        quoted += character;
        if (character == '"') quoted += '"';
    }
    quoted += '"';
    return quoted;
}

inline std::string QuoteIdentifier(DatabaseBackend backend, std::string_view identifier) {
    if (backend != DatabaseBackend::kMysql && backend != DatabaseBackend::kClickHouse) {
        return QuoteIdentifier(identifier);
    }
    std::string quoted = "`";
    for (const char character : identifier) {
        quoted += character;
        if (character == '`') quoted += '`';
    }
    quoted += '`';
    return quoted;
}

inline bool IsEntityId(std::string_view value) {
    if (value.empty() || value.size() > 32 || value.front() < 'a' || value.front() > 'z') return false;
    return std::all_of(value.begin() + 1, value.end(), [](char character) {
        return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '_';
    });
}

inline std::string Fingerprint(std::string_view canonical) {
    uint64_t value = 1469598103934665603ULL;
    for (const unsigned char byte : canonical) {
        value ^= byte;
        value *= 1099511628211ULL;
    }
    std::ostringstream result;
    result << std::hex << std::setfill('0') << std::setw(16) << value;
    return result.str();
}

inline const char* SqliteType(const arrow::DataType& type) {
    switch (type.id()) {
        case arrow::Type::BOOL:
        case arrow::Type::INT8:
        case arrow::Type::INT16:
        case arrow::Type::INT32:
        case arrow::Type::INT64:
        case arrow::Type::UINT8:
        case arrow::Type::UINT16:
        case arrow::Type::UINT32:
            return "INTEGER";
        case arrow::Type::UINT64:
            return "TEXT";
        case arrow::Type::FLOAT:
        case arrow::Type::DOUBLE:
            return "REAL";
        case arrow::Type::STRING:
            return "TEXT";
        case arrow::Type::BINARY:
        case arrow::Type::FIXED_SIZE_BINARY:
            return "BLOB";
        default:
            return nullptr;
    }
}

inline std::string DatabaseType(DatabaseBackend backend, const arrow::DataType& type, bool nullable) {
    if (backend == DatabaseBackend::kSqlite) {
        const char* mapped = SqliteType(type);
        return mapped ? mapped : "";
    }
    std::string mapped;
    switch (type.id()) {
        case arrow::Type::BOOL:
            mapped = backend == DatabaseBackend::kMysql      ? "TINYINT(1)"
                     : backend == DatabaseBackend::kPostgres ? "BOOLEAN"
                                                             : "Bool";
            break;
        case arrow::Type::INT8:
            mapped = backend == DatabaseBackend::kMysql      ? "TINYINT"
                     : backend == DatabaseBackend::kPostgres ? "SMALLINT"
                                                             : "Int8";
            break;
        case arrow::Type::INT16:
            mapped = backend == DatabaseBackend::kMysql      ? "SMALLINT"
                     : backend == DatabaseBackend::kPostgres ? "SMALLINT"
                                                             : "Int16";
            break;
        case arrow::Type::INT32:
            mapped = backend == DatabaseBackend::kMysql      ? "INT"
                     : backend == DatabaseBackend::kPostgres ? "INTEGER"
                                                             : "Int32";
            break;
        case arrow::Type::INT64:
            mapped = backend == DatabaseBackend::kClickHouse ? "Int64" : "BIGINT";
            break;
        case arrow::Type::UINT8:
            mapped = backend == DatabaseBackend::kMysql      ? "TINYINT UNSIGNED"
                     : backend == DatabaseBackend::kPostgres ? "SMALLINT"
                                                             : "UInt8";
            break;
        case arrow::Type::UINT16:
            mapped = backend == DatabaseBackend::kMysql      ? "SMALLINT UNSIGNED"
                     : backend == DatabaseBackend::kPostgres ? "INTEGER"
                                                             : "UInt16";
            break;
        case arrow::Type::UINT32:
            mapped = backend == DatabaseBackend::kMysql      ? "INT UNSIGNED"
                     : backend == DatabaseBackend::kPostgres ? "BIGINT"
                                                             : "UInt32";
            break;
        case arrow::Type::UINT64:
            mapped = backend == DatabaseBackend::kMysql      ? "BIGINT UNSIGNED"
                     : backend == DatabaseBackend::kPostgres ? "NUMERIC(20,0)"
                                                             : "UInt64";
            break;
        case arrow::Type::FLOAT:
            mapped = backend == DatabaseBackend::kMysql      ? "FLOAT"
                     : backend == DatabaseBackend::kPostgres ? "REAL"
                                                             : "Float32";
            break;
        case arrow::Type::DOUBLE:
            mapped = backend == DatabaseBackend::kMysql      ? "DOUBLE"
                     : backend == DatabaseBackend::kPostgres ? "DOUBLE PRECISION"
                                                             : "Float64";
            break;
        case arrow::Type::STRING:
            mapped = backend == DatabaseBackend::kClickHouse ? "String" : "TEXT";
            break;
        case arrow::Type::BINARY:
            mapped = backend == DatabaseBackend::kMysql      ? "BLOB"
                     : backend == DatabaseBackend::kPostgres ? "BYTEA"
                                                             : "String";
            break;
        case arrow::Type::FIXED_SIZE_BINARY: {
            const auto width = static_cast<const arrow::FixedSizeBinaryType&>(type).byte_width();
            mapped = backend == DatabaseBackend::kMysql      ? "BINARY(" + std::to_string(width) + ')'
                     : backend == DatabaseBackend::kPostgres ? "BYTEA"
                                                             : "FixedString(" + std::to_string(width) + ')';
            break;
        }
        default:
            return {};
    }
    if (backend == DatabaseBackend::kClickHouse && nullable) return "Nullable(" + mapped + ')';
    return mapped;
}

inline std::string NormalizeType(std::string value) {
    value.erase(
        std::remove_if(value.begin(), value.end(), [](unsigned char character) { return std::isspace(character); }),
        value.end());
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::toupper(character)); });
    return value;
}

}  // namespace flowsql::npm
