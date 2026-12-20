// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#pragma once
#include <sqlite3.h>
#include <common/channel_dataset.hpp>
#include <memory>

namespace flowsql::scheduler {
// Immutable blobs in the scheduler's private result directory. The digest binds the
// exact generation, receipt and positions (manifest) to the aggregation state.
class WindowCheckpointStore {
 public:
    explicit WindowCheckpointStore(const std::string& directory);
    int Put(const std::string& manifest, const std::string& state, std::string* digest);
    int Read(const std::string& manifest, const std::string& digest, std::string* state);
    int Retire(const std::string& digest);
    static constexpr size_t kMaxBytes = 64 * 1024 * 1024;

 private:
    using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
    Statement Prepare(const char* sql, const std::string& digest);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};
};
inline WindowCheckpointStore::WindowCheckpointStore(const std::string& directory) {
    sqlite3* db = nullptr;
    int rc = sqlite3_open((directory + "/window-checkpoints.sqlite").c_str(), &db);
    db_.reset(db);
    if (rc != SQLITE_OK || sqlite3_busy_timeout(db, 5000) != SQLITE_OK ||
        sqlite3_exec(
            db, "PRAGMA synchronous=FULL; CREATE TABLE IF NOT EXISTS states(id TEXT PRIMARY KEY, body BLOB NOT NULL)",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        db_.reset();
}
inline WindowCheckpointStore::Statement WindowCheckpointStore::Prepare(const char* sql, const std::string& digest) {
    sqlite3_stmt* stmt = nullptr;
    if (db_) sqlite3_prepare_v2(db_.get(), sql, -1, &stmt, nullptr);
    Statement query(stmt, sqlite3_finalize);
    if (stmt && sqlite3_bind_text(stmt, 1, digest.data(), digest.size(), SQLITE_TRANSIENT) != SQLITE_OK) query.reset();
    return query;
}
inline int WindowCheckpointStore::Put(const std::string& manifest, const std::string& state, std::string* digest) {
    if (state.size() > kMaxBytes) return ENOSPC;
    auto id = dataset::Hash(manifest + "\n" + state);
    auto stmt = Prepare("INSERT INTO states VALUES(?,?)", id);
    if (!stmt || sqlite3_bind_blob(stmt.get(), 2, state.data(), state.size(), SQLITE_STATIC) != SQLITE_OK ||
        sqlite3_step(stmt.get()) != SQLITE_DONE)
        return EIO;
    *digest = id;
    return 0;
}
inline int WindowCheckpointStore::Read(const std::string& manifest, const std::string& digest, std::string* state) {
    auto stmt = Prepare("SELECT body FROM states WHERE id=?", digest);
    if (!stmt || sqlite3_step(stmt.get()) != SQLITE_ROW) return EIO;
    int n = sqlite3_column_bytes(stmt.get(), 0);
    if (n <= 0 || size_t(n) > kMaxBytes) return EILSEQ;
    std::string body(static_cast<const char*>(sqlite3_column_blob(stmt.get(), 0)), n);
    if (dataset::Hash(manifest + "\n" + body) != digest) return EILSEQ;
    *state = std::move(body);
    return 0;
}
inline int WindowCheckpointStore::Retire(const std::string& digest) {
    auto stmt = Prepare("DELETE FROM states WHERE id=?", digest);
    return stmt && sqlite3_step(stmt.get()) == SQLITE_DONE ? 0 : EIO;
}
}  // namespace flowsql::scheduler
