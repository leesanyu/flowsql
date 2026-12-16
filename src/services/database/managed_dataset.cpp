// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "managed_dataset.h"

#include <arrow/util/string.h>
#include <sqlite3.h>
#include <common/channel_dataset.hpp>

#include <filesystem>
#include <set>

#include "db_session.h"
#include "metadata_deadline.h"
#include "snapshot_read.h"

namespace flowsql::database {
namespace {
using dataset::Fail;
using dataset::Hash;
using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Db Open(const std::string& file, int flags, int timeout) {
    sqlite3* db = nullptr;
    int rc = sqlite3_open_v2(file.c_str(), &db, flags, nullptr);
    Db handle(db, sqlite3_close);
    if (rc != SQLITE_OK || sqlite3_busy_timeout(db, timeout) != SQLITE_OK) handle.reset();
    return handle;
}
Statement Prepare(sqlite3* db, const char* sql, const std::vector<std::string>& values) {
    sqlite3_stmt* raw = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    Statement statement(raw, sqlite3_finalize);
    if (statement) {
        int i = 0;
        for (const auto& value : values)
            if (sqlite3_bind_text(raw, ++i, value.data(), value.size(), SQLITE_TRANSIENT) != SQLITE_OK) {
                statement.reset();
                break;
            }
    }
    return statement;
}
std::string Key(const std::string& target, const ManagedRelation& r) {
    const auto name = r.dialect == "sqlite" ? arrow::internal::AsciiToLower(r.name) : r.name;
    return Hash(target + '\0' + r.instance + '\0' + r.database + '\0' + r.schema + '\0' + name);
}
int Lookup(const std::string& file, const std::string& key, int timeout, std::string* producer, std::string* signature,
           DataSemanticsError* error) {
    std::error_code ec;
    if (!std::filesystem::exists(file, ec) && !ec) return 0;
    auto db = Open(file, SQLITE_OPEN_READONLY, timeout);
    if (db) {
        auto stmt = Prepare(db.get(), "SELECT producer,signature FROM managed_relations WHERE locator=?", {key});
        if (stmt) {
            const int rc = sqlite3_step(stmt.get());
            if (rc == SQLITE_DONE) return 0;
            if (rc == SQLITE_ROW) {
                const auto* owner = sqlite3_column_text(stmt.get(), 0);
                const auto* shape = sqlite3_column_text(stmt.get(), 1);
                if (owner && *owner && shape && *shape) {
                    *producer = reinterpret_cast<const char*>(owner);
                    *signature = reinterpret_cast<const char*>(shape);
                    if (sqlite3_step(stmt.get()) == SQLITE_DONE) return 0;
                }
            }
        }
    }
    return Fail(error, "SOURCE_UNAVAILABLE", "managed declaration unreadable");
}

int Catalog(IDbSession& session, const std::string& dialect, int64_t deadline, ManagedCatalogQuery* query,
            DataSemanticsError* error) {
    auto* snapshot = dynamic_cast<IDbSnapshotSession*>(&session);
    auto* reader = dynamic_cast<IDatabaseExplorationSession*>(&session);
    DatabaseSnapshotOptions options;
    options.consistent_transaction = dialect != "clickhouse";
    const auto remaining = deadline - MetadataIoNow();
    if (remaining <= 0) return Fail(error, "SOURCE_TIMEOUT", "metadata deadline exceeded");
    options.operation_timeout_ms = remaining;
    if (!snapshot || !reader || snapshot->BeginSnapshot(options))
        return Fail(error, "SOURCE_UNAVAILABLE", "read-only metadata session failed");
    *query = [reader, deadline, error](const std::string& sql, const std::vector<std::string>& values,
                                       ExplorationResult* result) {
        std::vector<DatabaseParameter> params;
        for (const auto& value : values) {
            DatabaseParameter p;
            p.kind = DatabaseParameterKind::kString;
            p.data = value.data();
            p.size = value.size();
            params.push_back(p);
        }
        if (MetadataIoNow() >= deadline ||
            reader->Query(sql.c_str(), params.data(), params.size(), 65536, 8 * 1024 * 1024, result)) {
            const auto e = reader->QueryError();
            return Fail(error,
                        MetadataIoNow() >= deadline || e == "TIMEOUT" ? "SOURCE_TIMEOUT"
                        : e == "RESULT_LIMIT"                         ? "LIMIT_EXCEEDED"
                                                                      : "SOURCE_UNAVAILABLE",
                        "metadata catalog query failed");
        }
        return 0;
    };
    return 0;
}
}  // namespace

ManagedSource::ManagedSource(const std::unordered_map<std::string, std::string>& config, const std::string& file,
                             IQuerier* querier)
    : plugins(querier) {
    auto get = [&](const std::string& key) {
        auto it = config.find(key);
        return it == config.end() ? std::string() : it->second;
    };
    base.instance = get("dataset_instance_id");
    base.dialect = get("type");
    path = get("path");
    base.database = base.dialect == "sqlite" ? "main" : get("database");
    if (base.dialect == "clickhouse" && base.database.empty()) base.database = "default";
    base.schema = base.dialect == "postgres" ? "public" : base.database;
    target = Hash(base.dialect + '\0' + get("host") + '\0' + get("port") + '\0' + get("socket") + '\0' + path + '\0' +
                  base.database);
    registry = get("managed_registry");
    if (registry.empty()) registry = (!file.empty() ? file : !path.empty() ? path : "flowsql") + ".managed.sqlite";
}

int ManagedSource::Declare(IDbSession& session, const std::string& producer, const std::vector<std::string>& names,
                           DataSemanticsError* error) const {
    if (producer.empty() || names.empty())
        return Fail(error, "INVALID_REQUEST", "managed declaration requires producer and relations");
    ManagedCatalogQuery query;
    if (Catalog(session, base.dialect, MetadataIoNow() + 30000, &query, error)) return -1;
    std::vector<std::pair<std::string, std::string>> entries;
    for (const auto& name : names) {
        PhysicalRelation object;
        object.relation = base;
        object.relation.name = name;
        if (InspectPhysical(&object, path, query, error)) return -1;
        entries.emplace_back(Key(target, object.relation), object.signature);
    }
    auto db = Open(registry, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, 5000);
    if (!db || sqlite3_exec(db.get(),
                            "CREATE TABLE IF NOT EXISTS managed_relations(locator TEXT PRIMARY KEY,producer TEXT NOT "
                            "NULL,signature TEXT NOT NULL); BEGIN IMMEDIATE",
                            nullptr, nullptr, nullptr) != SQLITE_OK)
        return Fail(error, "STORAGE_ERROR", "cannot open managed registry");
    // Closing without COMMIT rolls the whole declaration back on conflict.
    for (const auto& [key, signature] : entries) {
        auto stmt = Prepare(db.get(),
                            "INSERT INTO managed_relations VALUES(?,?,?) ON CONFLICT(locator) DO UPDATE SET "
                            "signature=excluded.signature WHERE producer=excluded.producer",
                            {key, producer, signature});
        if (!stmt || sqlite3_step(stmt.get()) != SQLITE_DONE)
            return Fail(error, "STORAGE_ERROR", "cannot record managed declaration");
        if (!sqlite3_changes(db.get())) return Fail(error, "SOURCE_CHANGED", "managed producer conflict");
    }
    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
        return Fail(error, "STORAGE_ERROR", "cannot commit managed declaration");
    return 0;
}

int ManagedSource::Resolve(IDbSession& session, PhysicalRelation* physical, ManagedDatasetMetadata* out,
                           DataSemanticsError* error, int64_t deadline, bool discovery) const {
    const auto& r = physical->relation;
    std::string owner, signature;
    if (Lookup(registry, Key(target, r), std::max<int64_t>(0, deadline - MetadataIoNow()), &owner, &signature, error))
        return -1;
    std::vector<IManagedDatasetProvider*> candidates;
    std::set<std::string> ids;
    if (plugins && plugins->Traverse(IID_MANAGED_DATASET_PROVIDER, [&](void* ptr) {
            auto* provider = static_cast<IManagedDatasetProvider*>(ptr);
            if (owner == provider->Producer() || provider->Candidate(r)) {
                candidates.push_back(provider);
                ids.insert(provider->Producer());
            }
            return 0;
        }))
        return Fail(error, "SOURCE_UNAVAILABLE", "managed provider discovery failed");
    if (!owner.empty() && !ids.count(owner))
        return Fail(error, "SOURCE_UNAVAILABLE", "managed provider missing: " + owner);
    if (candidates.size() != ids.size()) return Fail(error, "SOURCE_CHANGED", "duplicate managed provider");
    if (!discovery && candidates.empty()) return 0;
    ManagedCatalogQuery query;
    if (Catalog(session, r.dialect, deadline, &query, error) || InspectPhysical(physical, path, query, error))
        return -1;
    if (!owner.empty() && physical->signature != signature)
        return Fail(error, "SOURCE_CHANGED", "managed object or structure changed");
    for (const auto* provider : candidates) {
        ManagedDatasetMetadata info;
        if (provider->Inspect(r, query, &info, error)) return -1;
        if (info.producer.empty()) continue;
        if (info.producer != provider->Producer() || !out->producer.empty() ||
            (!owner.empty() && owner != info.producer))
            return Fail(error, "SOURCE_CHANGED", "managed producer conflict");
        if (info.schema) {
            if (info.schema->num_fields() != static_cast<int>(r.fields.size()))
                return Fail(error, "SOURCE_CHANGED", "managed field count mismatch");
            for (int i = 0; i < info.schema->num_fields(); ++i)
                if (info.schema->field(i)->name() != r.fields[i].name)
                    return Fail(error, "SOURCE_CHANGED", "managed field order mismatch");
        }
        *out = std::move(info);
    }
    if (!owner.empty() && out->producer.empty()) return Fail(error, "SOURCE_CHANGED", "managed declaration mismatch");
    return 0;
}
}  // namespace flowsql::database
