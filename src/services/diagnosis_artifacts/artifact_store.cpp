// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include "artifact_store.h"
#include <fcntl.h>
#include <openssl/evp.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cassert>
#include <map>
#include <set>
#include "display_validation.h"

namespace flowsql::artifacts {
using namespace dataset;
namespace {
void Check(int rc) {
    if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE)
        throw AccessError("ARTIFACT_STATE_ERROR", "artifact storage failed", 500);
}
void Exec(sqlite3* db, const char* sql) { Check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr)); }
bool ContainsSource(const Value& basis, const Value& reference) {
    if (basis.HasMember("correlation")) {
        for (const auto& input : basis["correlation"]["inputs"].GetArray())
            if (ContainsSource(input["basis"], reference)) return true;
        return false;
    }
    return basis.HasMember("source") && basis["source"].HasMember("source_ref") &&
           basis["source"]["source_ref"] == reference;
}
class Statement {
 public:
    Statement(sqlite3* db, const char* sql) { Check(sqlite3_prepare_v2(db, sql, -1, &s_, nullptr)); }
    ~Statement() { sqlite3_finalize(s_); }
    Statement& Bind(int n, const std::string& value) {
        Check(sqlite3_bind_text(s_, n, value.data(), value.size(), SQLITE_TRANSIENT));
        return *this;
    }
    Statement& Bind(int n, int64_t value) {
        Check(sqlite3_bind_int64(s_, n, value));
        return *this;
    }
    Statement& Blob(int n, const std::string& value) {
        Check(sqlite3_bind_blob(s_, n, value.data(), value.size(), SQLITE_TRANSIENT));
        return *this;
    }
    bool Step() {
        const int rc = sqlite3_step(s_);
        Check(rc);
        return rc == SQLITE_ROW;
    }
    std::string Text(int n) const {
        return {reinterpret_cast<const char*>(sqlite3_column_text(s_, n)),
                static_cast<size_t>(sqlite3_column_bytes(s_, n))};
    }
    int64_t Integer(int n) const { return sqlite3_column_int64(s_, n); }

 private:
    sqlite3_stmt* s_ = nullptr;
};
class Transaction {
 public:
    explicit Transaction(sqlite3* db) : db_(db) { Exec(db_, "BEGIN IMMEDIATE"); }
    ~Transaction() {
        if (!committed_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    void Commit() {
        Exec(db_, "COMMIT");
        committed_ = true;
    }

 private:
    sqlite3* db_;
    bool committed_ = false;
};
Json Stored(const std::string& text) {
    Json value;
    value.Parse(text.data(), text.size());
    if (value.HasParseError() || !value.IsObject())
        throw AccessError("ARTIFACT_STATE_CORRUPT", "invalid stored artifact", 500);
    return value;
}
Json ExportRecord(sqlite3* db, const std::string& owner, const std::string& id) {
    Statement s(db, "SELECT document FROM exports WHERE owner=? AND id=?");
    if (!s.Bind(1, owner).Bind(2, id).Step()) throw AccessError("NOT_FOUND", "export is unavailable", 404);
    return Stored(s.Text(0));
}
void ExportState(sqlite3* db, const Value& document) {
    Statement s(db, "UPDATE exports SET document=?,status=? WHERE id=?");
    s.Bind(1, Canonical(document)).Bind(2, Get(document, "status")).Bind(3, Get(document, "operation_id")).Step();
}
bool Active(const std::string& status) { return status == "queued" || status == "running" || status == "cancelling"; }
}  // namespace

ArtifactStore::ArtifactStore(const std::string& path) {
    lock_ = open((path + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock_ < 0 || flock(lock_, LOCK_EX | LOCK_NB)) {
        if (lock_ >= 0) close(lock_);
        throw AccessError("ARTIFACT_STATE_LOCKED", "artifact state is unavailable or already in use", 500);
    }
    const int file = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (file < 0) {
        close(lock_);
        throw AccessError("ARTIFACT_STATE_ERROR", "cannot open artifact state", 500);
    }
    fchmod(file, 0600);
    close(file);
    try {
        Check(sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr));
        sqlite3_busy_timeout(db_, 5000);
        Exec(db_,
             "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;"
             "CREATE TABLE IF NOT EXISTS artifacts(id TEXT NOT NULL,owner TEXT NOT NULL,kind TEXT NOT NULL,"
             "revision INTEGER NOT NULL,document TEXT NOT NULL,bytes INTEGER NOT NULL,PRIMARY KEY(id,revision));"
             "CREATE INDEX IF NOT EXISTS artifact_owner ON artifacts(owner,kind);"
             "CREATE TABLE IF NOT EXISTS receipts(owner TEXT NOT NULL,request TEXT NOT NULL,digest TEXT NOT NULL,"
             "document TEXT NOT NULL,PRIMARY KEY(owner,request));"
             "CREATE TABLE IF NOT EXISTS exports(id TEXT PRIMARY KEY,owner TEXT NOT NULL,request TEXT NOT NULL,"
             "document TEXT NOT NULL,data BLOB,expires INTEGER NOT NULL,status TEXT NOT NULL);"
             "CREATE UNIQUE INDEX IF NOT EXISTS export_request ON exports(owner,request);");
        Transaction recover(db_);
        Statement pending(db_, "SELECT document FROM exports WHERE status IN ('queued','running','cancelling')");
        std::vector<Json> interrupted;
        while (pending.Step()) interrupted.push_back(Stored(pending.Text(0)));
        for (auto& item : interrupted) {
            Set(item, "status", "interrupted", item.GetAllocator());
            Set(item, "error_code", "EXPORT_INTERRUPTED", item.GetAllocator());
            item.AddMember("finished_at_ms", Now(), item.GetAllocator());
            ExportState(db_, item);
        }
        Exec(db_,
             "UPDATE exports SET data=NULL WHERE expires>0 AND expires<=CAST(strftime('%s','now') AS INTEGER)*1000");
        recover.Commit();
    } catch (...) {
        if (db_) sqlite3_close(db_);
        close(lock_);
        throw;
    }
}
ArtifactStore::~ArtifactStore() {
    sqlite3_close(db_);
    close(lock_);
}
Json ArtifactStore::RetryLocked(const std::string& owner, const std::string& request, const std::string& digest) {
    Statement s(db_, "SELECT digest,document FROM receipts WHERE owner=? AND request=?");
    if (!s.Bind(1, owner).Bind(2, request).Step()) return Json(rapidjson::kNullType);
    if (!digest.empty() && s.Text(0) != digest)
        throw AccessError("REQUEST_CONFLICT", "request identity has different arguments", 409);
    auto receipt = Stored(s.Text(1));
    return Get(receipt, "kind") == "export" ? ExportRecord(db_, owner, Get(receipt, "operation_id"))
                                            : std::move(receipt);
}
Json ArtifactStore::Retry(const std::string& owner, const std::string& request, const std::string& digest) {
    std::lock_guard<std::mutex> lock(mutex_);
    return RetryLocked(owner, request, digest);
}
Json ArtifactStore::Operation(const std::string& owner, const std::string& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto result = RetryLocked(owner, request, "");
    if (result.IsNull()) throw AccessError("NOT_FOUND", "artifact operation is unavailable", 404);
    return result;
}
Json ArtifactStore::ReadLocked(const std::string& owner, const std::string& kind, const std::string& id,
                               uint64_t revision) {
    Statement s(db_,
                "SELECT document FROM artifacts WHERE owner=? AND kind=? AND id=? AND (?=0 OR revision=?) "
                "ORDER BY revision DESC LIMIT 1");
    if (!s.Bind(1, owner).Bind(2, kind).Bind(3, id).Bind(4, revision).Bind(5, revision).Step())
        throw AccessError("NOT_FOUND", "artifact is unavailable to this subject", 404);
    return Stored(s.Text(0));
}
Json ArtifactStore::Evidence(const std::string& owner, const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return ReadLocked(owner, "evidence", id, 1);
}
Json ArtifactStore::Report(const std::string& owner, const std::string& id, uint64_t revision) {
    std::lock_guard<std::mutex> lock(mutex_);
    return ReadLocked(owner, "report", id, revision);
}
Json ArtifactStore::Selection(const std::string& owner, const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return ReadLocked(owner, "selection", id, 1);
}
Json ArtifactStore::SaveSelection(const std::string& owner, const Value& args, const Quota& quota) {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    auto retry = RetryLocked(owner, Get(args, "request_id"), Hash(Canonical(args)));
    if (!retry.IsNull()) return retry;
    const bool direct = args.HasMember("evidence_id");
    Json report, evidence;
    const Value* block = nullptr;
    std::set<std::string> fields;
    if (direct) {
        evidence = ReadLocked(owner, "evidence", Get(args, "evidence_id"), 1);
        if (args.HasMember("fields"))
            for (const auto& id : args["fields"].GetArray()) fields.insert(Text(id));
    } else {
        report = ReadLocked(owner, "report", Get(args, "report_id"), args["report_revision"].GetUint64());
        for (const auto& b : report["blocks"].GetArray())
            if (Get(b, "block_id") == Get(args, "block_id")) block = &b;
        if (!block || Get(*block, "kind") == "text")
            throw AccessError("INVALID_SELECTION", "select a saved table or chart block");
        evidence = ReadLocked(owner, "evidence", Get(*block, "evidence_id"), 1);
        for (const auto& m : (*block)["mapping"].GetObject()) fields.insert(Text(m.value));
        if (block->HasMember("fields"))
            for (const auto& id : (*block)["fields"].GetArray()) fields.insert(Text(id));
    }
    if (Get(evidence, "evidence_kind") != "data")
        throw AccessError("MANIFEST_NOT_DATA", "select rows from saved business data");
    if (fields.empty())
        for (const auto& f : evidence["fields"].GetArray()) fields.insert(Get(f, "field_id"));
    if (fields.size() > 128) throw AccessError("ARTIFACT_LIMIT", "selection exceeds 128 fields", 413);
    Json selection(rapidjson::kObjectType);
    auto& a = selection.GetAllocator();
    selection.AddMember("rows", Copy(args["rows"], a), a);
    Set(selection, "evidence_id", Get(evidence, "evidence_id"), a);
    if (!direct) {
        for (const auto* key : {"report_id", "report_revision", "block_id"})
            selection.AddMember(Value(key, a), Copy(args[key], a), a);
        Set(selection, "context_revision", Get(report["context"], "revision"), a);
        if (report["context"].HasMember("time_window"))
            selection.AddMember("time_window", Copy(report["context"]["time_window"], a), a);
    }
    Value ids(rapidjson::kArrayType), values(rapidjson::kArrayType), series(rapidjson::kArrayType);
    std::vector<size_t> columns;
    for (const auto& id : fields)
        for (size_t i = 0; i < evidence["fields"].Size(); ++i)
            if (Get(evidence["fields"][i], "field_id") == id) {
                ids.PushBack(Value(id.c_str(), a), a);
                columns.push_back(i);
            }
    if (columns.size() != fields.size()) throw AccessError("INVALID_FIELD", "field is absent from saved evidence");
    std::set<std::string> seen, selected_series;
    for (const auto& row_id : args["rows"].GetArray()) {
        const auto n = row_id.GetUint64();
        if (n >= evidence["rows"].Size() || !seen.insert(std::to_string(n)).second)
            throw AccessError("INVALID_SELECTION", "row is outside saved evidence or repeated");
        for (const auto i : columns) values.PushBack(Copy(evidence["rows"][n][i], a), a);
        if (block && (*block)["mapping"].HasMember("series"))
            for (size_t i = 0; i < evidence["fields"].Size(); ++i)
                if (Get(evidence["fields"][i], "field_id") == Get((*block)["mapping"], "series"))
                    if (selected_series.insert(Canonical(evidence["rows"][n][i])).second) {
                        if (selected_series.size() > 128)
                            throw AccessError("ARTIFACT_LIMIT", "selection exceeds 128 series", 413);
                        series.PushBack(Copy(evidence["rows"][n][i], a), a);
                    }
    }
    selection.AddMember("fields", ids, a).AddMember("values", values, a).AddMember("series", series, a);
    if (evidence["basis"].HasMember("field_lineage")) {
        Value lineage(rapidjson::kArrayType);
        for (const auto& origin : evidence["basis"]["field_lineage"].GetArray())
            if (fields.count(Get(origin, "field_id"))) lineage.PushBack(Copy(origin, a), a);
        selection.AddMember("field_lineage", lineage, a);
    }
    std::string limitation = "Selection addresses saved evidence rows only; it is not a source query filter.";
    if (block && block->HasMember("options")) {
        const auto note = Get((*block)["options"], "selection_limitation");
        if (!note.empty()) limitation += " " + note;
    }
    Set(selection, "limitation", limitation, a);
    if (block && Get(*block, "kind") == "histogram" && args["rows"].Size() == 1) {
        const auto& row = evidence["rows"][args["rows"][0].GetUint64()];
        Value range(rapidjson::kObjectType);
        Set(range, "field_id", Get(evidence["basis"]["calculation"]["parameters"], "field_id"), a);
        Set(range, "input_result_ref", Get(evidence["basis"]["calculation"], "input_result_ref"), a);
        for (const auto* role : {"lower", "upper"})
            for (size_t i = 0; i < evidence["fields"].Size(); ++i)
                if (Get(evidence["fields"][i], "field_id") == Get((*block)["mapping"], role))
                    range.AddMember(Value(role, a), Copy(row[i], a), a);
        bool final = false;
        const auto& boundaries = evidence["basis"]["calculation"]["parameters"]["boundaries"];
        final = std::stod(Get(range["upper"], "value")) == boundaries[boundaries.Size() - 1].GetDouble();
        range.AddMember("lower_inclusive", true, a).AddMember("upper_inclusive", final, a);
        if (block->HasMember("options") && (*block)["options"].HasMember("timezone"))
            Set(range, "timezone", Get((*block)["options"], "timezone"), a);
        selection.AddMember("range", range, a);
    }
    if (Canonical(selection).size() > 524288) throw AccessError("ARTIFACT_LIMIT", "selection exceeds 512 KiB", 413);
    auto receipt = Publish(owner, args, "selection", std::move(selection), Token(), 1, quota);
    transaction.Commit();
    return receipt;
}
Json ArtifactStore::Publish(const std::string& owner, const Value& args, const std::string& kind, Json document,
                            const std::string& id, uint64_t revision, const Quota& quota) {
    auto& a = document.GetAllocator();
    Set(document, kind == "evidence" ? "evidence_id" : kind == "selection" ? "selection_id" : "report_id", id, a);
    document.AddMember("revision", revision, a).AddMember("saved_at_ms", Now(), a);
    Set(document, "owner", owner, a);
    const auto content = Canonical(document);
    Json receipt(rapidjson::kObjectType);
    auto& ra = receipt.GetAllocator();
    Set(receipt, "request_id", Get(args, "request_id"), ra);
    Set(receipt, "operation_id", Token(), ra);
    Set(receipt, "kind", kind, ra);
    Set(receipt, "status", "completed", ra);
    Set(receipt, "arguments_sha256", Hash(Canonical(args)), ra);
    Set(receipt, kind == "evidence" ? "evidence_id" : kind == "selection" ? "selection_id" : "report_id", id, ra);
    receipt.AddMember("revision", revision, ra);
    receipt.AddMember("saved_at_ms", document["saved_at_ms"].GetInt64(), ra);
    const auto reply = Canonical(receipt);
    CheckQuota(owner, content.size() + reply.size(), 1, quota);
    Statement insert(db_, "INSERT INTO artifacts VALUES(?,?,?,?,?,?)");
    insert.Bind(1, id).Bind(2, owner).Bind(3, kind).Bind(4, revision).Bind(5, content).Bind(6, content.size()).Step();
    Statement remember(db_, "INSERT INTO receipts VALUES(?,?,?,?)");
    remember.Bind(1, owner).Bind(2, Get(args, "request_id")).Bind(3, Hash(Canonical(args))).Bind(4, reply).Step();
    return receipt;
}
void ArtifactStore::CheckQuota(const std::string& owner, uint64_t bytes, uint64_t objects, const Quota& quota) {
    Statement expire(db_, "UPDATE exports SET data=NULL WHERE expires>0 AND expires<=?");
    expire.Bind(1, Now()).Step();
    Statement used(db_, "SELECT coalesce(sum(bytes),0),count(*) FROM artifacts WHERE owner=?");
    used.Bind(1, owner).Step();
    Statement requests(db_, "SELECT coalesce(sum(length(document)),0),count(*) FROM receipts WHERE owner=?");
    requests.Bind(1, owner).Step();
    Statement exports(db_, "SELECT coalesce(sum(4096+coalesce(length(data),0)),0),count(*) FROM exports WHERE owner=?");
    exports.Bind(1, owner).Step();
    if (uint64_t(used.Integer(0) + requests.Integer(0) + exports.Integer(0)) + bytes > quota.bytes ||
        uint64_t(used.Integer(1) + exports.Integer(1)) + objects > quota.objects ||
        (objects && requests.Integer(1) >= 10000))
        throw AccessError("ARTIFACT_QUOTA", "subject artifact quota reached; existing records are retained", 429);
}
Json ArtifactStore::BeginExport(const std::string& owner, const Value& args, const Quota& quota) {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    auto retry = RetryLocked(owner, Get(args, "request_id"), Hash(Canonical(args)));
    if (!retry.IsNull()) return retry;
    ReadLocked(owner, "report", Get(args, "report_id"), args["revision"].GetUint64());
    Statement pending(
        db_, "SELECT count(*),coalesce(sum(owner=?),0) FROM exports WHERE status IN ('queued','running','cancelling')");
    pending.Bind(1, owner).Step();
    if (pending.Integer(0) >= 8 || pending.Integer(1) >= 2)
        throw AccessError("BUSY", "export queue budget reached", 429);
    Json operation;
    operation.CopyFrom(args, operation.GetAllocator());
    auto& a = operation.GetAllocator();
    Set(operation, "operation_id", Token(), a);
    Set(operation, "arguments_sha256", Hash(Canonical(args)), a);
    Set(operation, "kind", "export", a);
    Set(operation, "status", "queued", a);
    operation.AddMember("created_at_ms", Now(), a);
    const auto text = Canonical(operation);
    CheckQuota(owner, 4096 + text.size(), 1, quota);
    Statement insert(db_, "INSERT INTO exports VALUES(?,?,?,?,NULL,0,'queued')");
    insert.Bind(1, Get(operation, "operation_id")).Bind(2, owner).Bind(3, Get(args, "request_id")).Bind(4, text).Step();
    Statement receipt(db_, "INSERT INTO receipts VALUES(?,?,?,?)");
    receipt.Bind(1, owner).Bind(2, Get(args, "request_id")).Bind(3, Hash(Canonical(args))).Bind(4, text).Step();
    transaction.Commit();
    return operation;
}
Json ArtifactStore::ClaimExport() {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    Statement next(db_, "SELECT owner,document FROM exports WHERE status='queued' ORDER BY rowid LIMIT 1");
    if (!next.Step()) return Json(rapidjson::kNullType);
    auto operation = Stored(next.Text(1));
    Set(operation, "status", "running", operation.GetAllocator());
    ExportState(db_, operation);
    transaction.Commit();
    Set(operation, "owner", next.Text(0), operation.GetAllocator());
    return operation;
}
Json ArtifactStore::ExportContent(const std::string& owner, const Value& operation) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto report = ReadLocked(owner, "report", Get(operation, "report_id"), operation["revision"].GetUint64());
    Json content(rapidjson::kObjectType);
    auto& a = content.GetAllocator();
    Value evidence(rapidjson::kArrayType);
    uint64_t bytes = Canonical(report).size();
    for (const auto& id : report["evidence_ids"].GetArray()) {
        auto saved = ReadLocked(owner, "evidence", Text(id), 1);
        bytes += Canonical(saved).size();
        if (bytes > 67108864) throw AccessError("EXPORT_LIMIT", "export input exceeds 64 MiB", 413);
        evidence.PushBack(Copy(saved, a), a);
    }
    content.AddMember("report", Copy(report, a), a).AddMember("evidence", evidence, a);
    Set(content, "format", Get(operation, "format"), a);
    return content;
}
Json ArtifactStore::CancelExport(const std::string& owner, const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    auto operation = ExportRecord(db_, owner, id);
    const auto status = Get(operation, "status");
    if (status == "queued" || status == "running") {
        Set(operation, "status", status == "queued" ? "cancelled" : "cancelling", operation.GetAllocator());
        if (status == "queued") operation.AddMember("finished_at_ms", Now(), operation.GetAllocator());
        ExportState(db_, operation);
    }
    transaction.Commit();
    return operation;
}
void ArtifactStore::CompleteExport(const std::string& owner, const std::string& id, const std::string& bytes,
                                   const Quota& quota) {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    auto operation = ExportRecord(db_, owner, id);
    const bool cancelled = Get(operation, "status") == "cancelling";
    assert(cancelled || Get(operation, "status") == "running");
    auto& a = operation.GetAllocator();
    Set(operation, "status", cancelled ? "cancelled" : "completed", a);
    operation.AddMember("finished_at_ms", Now(), a);
    if (!cancelled) {
        if (bytes.size() > 33554432) throw AccessError("EXPORT_LIMIT", "export output exceeds 32 MiB", 413);
        CheckQuota(owner, bytes.size(), 0, quota);
        Statement used(db_, "SELECT coalesce(sum(length(data)),0) FROM exports WHERE owner=?");
        used.Bind(1, owner).Step();
        if (uint64_t(used.Integer(0)) + bytes.size() > 67108864)
            throw AccessError("ARTIFACT_QUOTA", "unexpired export output exceeds 64 MiB", 429);
        const auto expires = Now() + 3600000;
        operation.AddMember("expires_at_ms", expires, a).AddMember("byte_size", uint64_t(bytes.size()), a);
        Set(operation, "content_sha256", Hash(bytes), a);
        const bool pdf = Get(operation, "format") == "pdf";
        Set(operation, "mime_type", pdf ? "application/pdf" : "application/zip", a);
        Set(operation, "file_name",
            "report-" + Get(operation, "report_id") + "-r" + std::to_string(operation["revision"].GetUint64()) +
                (pdf ? ".pdf" : ".zip"),
            a);
        Statement save(db_, "UPDATE exports SET data=?,expires=? WHERE id=?");
        save.Blob(1, bytes).Bind(2, expires).Bind(3, id).Step();
    }
    ExportState(db_, operation);
    transaction.Commit();
}
void ArtifactStore::FailExport(const std::string& owner, const std::string& id, const std::string& code) {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    auto operation = ExportRecord(db_, owner, id);
    assert(Active(Get(operation, "status")));
    const bool cancelled = Get(operation, "status") == "cancelling" || code == "EXPORT_CANCELLED";
    auto& a = operation.GetAllocator();
    Set(operation, "status", cancelled ? "cancelled" : code == "EXPORT_INTERRUPTED" ? "interrupted" : "failed", a);
    if (!cancelled) Set(operation, "error_code", code, a);
    operation.AddMember("finished_at_ms", Now(), a);
    ExportState(db_, operation);
    transaction.Commit();
}
Json ArtifactStore::ReadExport(const std::string& owner, const std::string& id, uint64_t offset, uint64_t limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto operation = ExportRecord(db_, owner, id);
    if (Get(operation, "status") != "completed")
        throw AccessError("EXPORT_NOT_READY", "export has no completed output", 409);
    Statement chunk(db_, "SELECT expires,substr(data,?,?) FROM exports WHERE id=? AND owner=?");
    chunk.Bind(1, offset + 1).Bind(2, limit).Bind(3, id).Bind(4, owner).Step();
    if (chunk.Integer(0) <= Now()) {
        Statement expire(db_, "UPDATE exports SET data=NULL WHERE id=?");
        expire.Bind(1, id).Step();
        throw AccessError("EXPORT_EXPIRED", "export download expired; submit a new request identity", 410);
    }
    const auto size = operation["byte_size"].GetUint64();
    if (!limit || limit > 65536 || offset > size) throw AccessError("INVALID_REQUEST", "invalid export byte range");
    const auto bytes = offset == size ? std::string() : chunk.Text(1);
    std::string encoded(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const auto n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),
                                   reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
    encoded.resize(n);
    Json output(rapidjson::kObjectType);
    auto& a = output.GetAllocator();
    for (const auto* key : {"operation_id", "byte_size", "content_sha256", "mime_type", "file_name", "expires_at_ms"})
        output.AddMember(Value(key, a), Copy(operation[key], a), a);
    output.AddMember("offset", offset, a)
        .AddMember("next_offset", offset + bytes.size(), a)
        .AddMember("has_more", offset + bytes.size() < size, a);
    Set(output, "data_base64", encoded, a);
    return output;
}
Json ArtifactStore::SaveEvidence(const std::string& owner, const Value& args, const Value& snapshot,
                                 const Quota& quota) {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    auto retry = RetryLocked(owner, Get(args, "request_id"), Hash(Canonical(args)));
    if (!retry.IsNull()) return retry;
    Json document;
    document.CopyFrom(snapshot, document.GetAllocator());
    Value links(rapidjson::kArrayType);
    if (args.HasMember("input_evidence_ids"))
        for (const auto& reference : args["input_evidence_ids"].GetArray()) {
            const auto input = ReadLocked(owner, "evidence", Text(reference), 1);
            if (Get(input, "evidence_kind") == "analysis_manifest" && Get(snapshot, "evidence_kind") == "data") {
                bool matched = false;
                const auto& basis = input["basis"];
                if (basis.HasMember("derived_sources"))
                    for (const auto& output : basis["derived_sources"].GetArray())
                        if (output.HasMember("source_ref") && ContainsSource(snapshot["basis"], output["source_ref"]))
                            matched = true;
                if (!matched) throw AccessError("LINEAGE_MISMATCH", "manifest does not declare this data source");
            }
            links.PushBack(Copy(reference, document.GetAllocator()), document.GetAllocator());
        }
    document.AddMember("input_evidence_ids", links, document.GetAllocator());
    auto receipt = Publish(owner, args, "evidence", std::move(document), Token(), 1, quota);
    transaction.Commit();
    return receipt;
}
void ArtifactStore::ValidateReport(const std::string& owner, const Value& report) {
    std::map<std::string, Json> evidence;
    for (const auto& id : report["evidence_ids"].GetArray())
        evidence.emplace(Text(id), ReadLocked(owner, "evidence", Text(id), 1));
    const auto lookup = [&](const std::string& id, bool data) -> const Json& {
        auto found = evidence.find(id);
        if (found == evidence.end()) throw AccessError("INVALID_EVIDENCE", "reference is absent from report evidence");
        if (data && Get(found->second, "evidence_kind") != "data")
            throw AccessError("MANIFEST_NOT_DATA", "execution manifest cannot replace saved business data");
        return found->second;
    };
    const auto field = [&](const Json& e, const std::string& id) -> size_t {
        for (size_t i = 0; i < e["fields"].Size(); ++i)
            if (Get(e["fields"][i], "field_id") == id) return i;
        throw AccessError("INVALID_FIELD", "field is absent from saved evidence");
    };
    std::set<std::string> blocks;
    std::map<std::string, const Value*> blocks_by_id;
    for (const auto& block : report["blocks"].GetArray()) {
        if (!blocks.insert(Get(block, "block_id")).second)
            throw AccessError("INVALID_REPORT", "duplicate block identity");
        blocks_by_id.emplace(Get(block, "block_id"), &block);
        if (Get(block, "kind") == "text") {
            for (const auto& id : block["evidence_ids"].GetArray()) lookup(Text(id), false);
            continue;
        }
        const auto& e = lookup(Get(block, "evidence_id"), true);
        for (const auto& item : block["mapping"].GetObject()) field(e, Text(item.value));
        if (block.HasMember("fields"))
            for (const auto& id : block["fields"].GetArray()) field(e, Text(id));
        ValidateDisplay(block, e);
        if (block.HasMember("selection")) {
            const auto& selection = block["selection"];
            const auto& target = lookup(Get(selection, "evidence_id"), true);
            const auto match = [&](const Json& source, const Json& destination, const Value& pair) {
                const auto a = field(source, Get(pair, "source_field"));
                const auto b = field(destination, Get(pair, "target_field"));
                if (Get(source["fields"][a], "native_type") != Get(destination["fields"][b], "native_type"))
                    throw AccessError("INVALID_FIELD", "member selection field types differ");
            };
            match(e, target, selection);
            if (selection.HasMember("additional_matches"))
                for (const auto& pair : selection["additional_matches"].GetArray()) match(e, target, pair);
            if (selection.HasMember("lookup")) {
                const auto& join = selection["lookup"];
                match(target, lookup(Get(join, "evidence_id"), true), join);
            }
        }
        if (block.HasMember("formats"))
            for (const auto& item : block["formats"].GetObject()) field(e, Text(item.name));
    }
    for (const auto& block : report["blocks"].GetArray()) {
        if (!block.HasMember("drilldown")) continue;
        const auto& drilldown = block["drilldown"];
        const auto target = blocks_by_id.find(Get(drilldown, "view_id"));
        if (Get(block, "kind") != "heatmap" || target == blocks_by_id.end() ||
            Get(*target->second, "kind") != "scatter")
            throw AccessError("INVALID_REPORT", "drilldown must target a scatter block in this report");
        const auto& source = lookup(Get(block, "evidence_id"), true);
        const auto& destination = lookup(Get(*target->second, "evidence_id"), true);
        const auto& a = source["basis"];
        const auto& b = destination["basis"];
        if (!a.HasMember("operator_execution") || !b.HasMember("operator_execution") ||
            Get(a["operator_execution"], "content_sha256").empty() ||
            Get(a["operator_execution"], "content_sha256") != Get(b["operator_execution"], "content_sha256"))
            throw AccessError("INVALID_REPORT", "drilldown must stay within the same saved analysis");
        for (const auto* key : {"x_field", "y_field"}) {
            const auto column = field(source, Get(drilldown, key));
            for (const auto& row : source["rows"].GetArray()) {
                if (row[column].IsNull() || Get(row[column], "type") != "string")
                    throw AccessError("INVALID_FIELD", "drilldown source must contain field identities");
                field(destination, Get(row[column], "value"));
            }
        }
    }
    std::set<std::string> findings;
    for (const auto& finding : report["findings"].GetArray()) {
        if (!findings.insert(Get(finding, "finding_id")).second)
            throw AccessError("INVALID_REPORT", "duplicate finding identity");
        for (const auto& id : finding["evidence_ids"].GetArray()) lookup(Text(id), false);
        for (const auto& claim : finding["claims"].GetArray()) {
            const auto& e = lookup(Get(claim, "evidence_id"), true);
            const auto row = claim["row"].GetUint64(), column = field(e, Get(claim, "field_id"));
            if (row >= e["rows"].Size() || Canonical(e["rows"][row][column]) != Canonical(claim["value"]))
                throw AccessError("CLAIM_MISMATCH", "structured numeric claim differs from its evidence cell");
        }
    }
}
Json ArtifactStore::SaveReport(const std::string& owner, const Value& args, const Quota& quota) {
    return SaveCapturedReport(owner, args, args["report"], quota);
}
Json ArtifactStore::SaveCapturedReport(const std::string& owner, const Value& args, const Value& report,
                                       const Quota& quota) {
    std::lock_guard<std::mutex> lock(mutex_);
    Transaction transaction(db_);
    auto retry = RetryLocked(owner, Get(args, "request_id"), Hash(Canonical(args)));
    if (!retry.IsNull()) return retry;
    const uint64_t expected = args.HasMember("expected_revision") ? args["expected_revision"].GetUint64() : 0;
    auto id = Get(args, "report_id");
    if (id.empty()) {
        if (expected) throw AccessError("REVISION_CONFLICT", "new reports require expected_revision=0", 409);
        id = Token();
    } else {
        auto current = ReadLocked(owner, "report", id, 0);
        if (current["revision"].GetUint64() != expected)
            throw AccessError("REVISION_CONFLICT", "report changed; saved revision is retained", 409);
    }
    if (Encode(report).size() > 524288) throw AccessError("REPORT_LIMIT", "report exceeds 512 KiB", 413);
    ValidateReport(owner, report);
    Json document;
    document.CopyFrom(report, document.GetAllocator());
    auto receipt = Publish(owner, args, "report", std::move(document), id, expected + 1, quota);
    transaction.Commit();
    return receipt;
}
Json ArtifactStore::List(const std::string& owner, const std::string& kind, uint64_t offset, uint64_t limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string sql = "SELECT id,revision,bytes," + std::string(kind == "report" ? "document" : "''") +
                            " FROM artifacts WHERE owner=? AND kind=? ORDER BY id,revision LIMIT ? OFFSET ?";
    Statement s(db_, sql.c_str());
    s.Bind(1, owner).Bind(2, kind).Bind(3, limit + 1).Bind(4, offset);
    Json output(rapidjson::kObjectType);
    auto& a = output.GetAllocator();
    Value items(rapidjson::kArrayType);
    bool more = false;
    while (s.Step()) {
        if (items.Size() == limit) {
            more = true;
            break;
        }
        Value item(rapidjson::kObjectType);
        Set(item,
            kind == "evidence"    ? "evidence_id"
            : kind == "selection" ? "selection_id"
                                  : "report_id",
            s.Text(0), a);
        item.AddMember("revision", s.Integer(1), a).AddMember("bytes", s.Integer(2), a);
        if (kind == "report") {
            const auto summary = Stored(s.Text(3));
            Set(item, "title", Get(summary, "title"), a);
            item.AddMember("saved_at_ms", summary["saved_at_ms"].GetInt64(), a);
        }
        items.PushBack(item, a);
    }
    output.AddMember("items", items, a).AddMember("offset", offset, a).AddMember("has_more", more, a);
    return output;
}
}  // namespace flowsql::artifacts
