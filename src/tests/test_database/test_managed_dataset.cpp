// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <services/database/database_plugin.h>
#include <tests/test_config_channel/managed_catalog_fixture.h>
#include <common/loader.hpp>

#include <cassert>
#include <filesystem>
#include <fstream>

using namespace flowsql;
namespace {
class Probe final : public IManagedDatasetProvider {
 public:
    explicit Probe(const char* id) : id_(id) {}
    const char* Producer() const override { return id_; }
    bool Candidate(const ManagedRelation& r) const override { return r.name == "facts"; }
    int Inspect(const ManagedRelation& r, const ManagedCatalogQuery&, ManagedDatasetMetadata* out,
                DataSemanticsError* error) const override {
        assert(r.instance == "sample" && r.database == "main" && r.schema == "main");
        if (broken) {
            *error = {"SOURCE_UNAVAILABLE", "catalog denied", ""};
            return -1;
        }
        if (match)
            *out = {id_,       "facts",
                    "history", "/resources/probe",
                    "sample",  arrow::schema({arrow::field("amount", arrow::uint32(), false)})};
        return 0;
    }
    bool match = true;
    bool broken = false;

 private:
    const char* id_;
};

std::shared_ptr<arrow::Schema> Schema(IDatabaseChannel* db, const char* sql) {
    IBatchReader* raw = nullptr;
    if (db->CreateReader(sql, &raw)) {
        fprintf(stderr, "%s\n", db->GetLastError());
        return nullptr;
    }
    std::unique_ptr<IBatchReader, void (*)(IBatchReader*)> reader(raw, [](IBatchReader* p) { p->Release(); });
    const uint8_t* data;
    size_t size;
    assert(!reader->GetSchema(&data, &size));
    auto input = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::Wrap(data, size));
    return arrow::ipc::RecordBatchStreamReader::Open(input).ValueOrDie()->schema();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 7) {
        const bool missing = std::string(argv[1]) == "missing";
        const bool defaults = std::string(argv[1]) == "readonly";
        auto* loader = PluginLoader::Single();
        test::StaticContractCatalog catalog;
        database::DatabasePlugin database;
        struct Owner {
            ~Owner() {
                PluginLoader::Single()->StopAll();
                PluginLoader::Single()->Unload();
            }
        } owner;
        assert(!database.Option(argv[2]) && !database.Load(loader));
        const char* libraries[] = {NPM_METADATA_PATH, argv[3]};
        const char* options[] = {nullptr, argv[4]};
        if (!missing) assert(!loader->Load(".", libraries, options, defaults ? 2 : 1));
        if (defaults) {
            auto& component = catalog.component;
            component.category = "npm";
            component.name = "basic";
            component.contract_state = "declared";
            component.contract_ref = argv[5];
            component.component_revision = argv[6];
            loader->Regist(IID_CHANNEL_DATASET_DESCRIPTOR, static_cast<IChannelDatasetDescriptor*>(&database));
            loader->Regist(IID_OPERATOR_CONTRACT_CATALOG, &catalog);
        }
        assert(!database.Start() && !loader->StartAll());
        assert(!loader->First(IID_BLOCK_TRANSFORM_OPERATOR));
        dataset::Json empty(rapidjson::kObjectType), before;
        if (defaults) before = test::Call(loader, "list", empty);
        auto db = database.AcquireChannel("sqlite", "static");
        assert(db);
        auto inspect = [&](const std::string& table) {
            DataSemanticsError error;
            ChannelDatasetSnapshot snapshot;
            int rc = database.Describe(
                {R"({"kind":"database_table","type":"sqlite","name":"static","table":")" + table + "\"}"}, &snapshot,
                &error);
            auto schema = Schema(db.get(), ("SELECT * FROM " + table).c_str());
            if (missing) {
                assert(rc && error.message.find("missing") != std::string::npos && !schema);
                assert(std::string(db->GetLastError()).find("missing") != std::string::npos);
                return;
            }
            assert(!rc && schema && schema->metadata());
            dataset::Json doc;
            doc.Parse(snapshot.document_json->c_str());
            if (defaults) {
                const auto value = test::Describe(loader, doc["locator"]);
                const auto& description = value["data"]["description"];
                assert(dataset::Get(description, "origin") == "producer_default");
                assert(description["document"]["fields"].Size() == doc["fields"].Size());
                assert(value["data"]["basis"]["binding_ref"].IsNull());
            }
            auto& metadata = doc["producer_metadata"];
            assert(schema->metadata()->Get("flowsql.producer").ValueOrDie() == "npm.basic");
            assert(schema->metadata()->Get("flowsql.entity").ValueOrDie() == dataset::Get(metadata, "entity"));
            assert(schema->metadata()->Get("flowsql.role").ValueOrDie() == dataset::Get(metadata, "role"));
            assert(schema->metadata()->Get("flowsql.dictionary_resource").ValueOrDie() ==
                   dataset::Get(metadata["dictionary_source"], "resource"));
            assert(schema->num_fields() == static_cast<int>(doc["fields"].Size()));
            for (int i = 0; i < schema->num_fields(); ++i)
                assert(schema->field(i)->name() == dataset::Get(doc["fields"][i], "name"));
        };
        inspect("npm_result_runs");
        inspect("npm_result_entities");
        for (const char* kind :
             {"basic", "session", "dns_transaction", "http1_transaction", "tls_handshake", "icmp_event"})
            for (const char* family : {"ipv4", "ipv6"})
                for (const char* role : {"history", "latest", "final", "data"})
                    inspect(std::string("npm_") + kind + "_" + family + "_" + role);
        if (!missing) {
            auto direct = Schema(db.get(), "SELECT session_id AS id, revision FROM main.npm_basic_ipv4_history");
            assert(direct && direct->field(0)->name() == "id" && !direct->field(0)->nullable());
            assert(direct->field(0)->type()->Equals(arrow::uint64()));
        }
        if (defaults) assert(test::Call(loader, "list", empty) == before);
        db.reset();
        database.Stop();
        return 0;
    }
    const auto root = std::filesystem::temp_directory_path() / ("managed-" + std::to_string(getpid()));
    const auto option = "type=sqlite;name=scope;dataset_instance_id=sample;path=" + root.string();
    auto loader = PluginLoader::Single();
    DataSemanticsError error;
    {
        database::DatabasePlugin writer;
        assert(!writer.Option(option.c_str()) && !writer.Load(loader) && !writer.Start());
        auto db = writer.AcquireChannel("sqlite", "scope");
        assert(db->ExecuteSql("CREATE TABLE facts(amount INTEGER NOT NULL)") >= 0);
        assert(db->ExecuteSql("INSERT INTO facts VALUES(42)") >= 0);
        assert(db->ExecuteSql("CREATE TABLE npm_other_history(amount INTEGER)") >= 0);
        auto* registry = dynamic_cast<IManagedDatasetRegistry*>(db.get());
        assert(registry && !registry->DeclareManaged("sample.reader", {"facts"}, &error));
        assert(registry->DeclareManaged("other.reader", {"facts"}, &error));
        db.reset();
        writer.Stop();
    }
    database::DatabasePlugin reader;
    assert(!reader.Option((option + ";readonly=true").c_str()) && !reader.Load(loader) && !reader.Start());
    auto db = reader.AcquireChannel("sqlite", "scope");
    assert(db);
    auto describe = [&] {
        ChannelDatasetSnapshot result;
        return reader.Describe({R"({"kind":"database_table","type":"sqlite","name":"scope","table":"facts"})"}, &result,
                               &error);
    };
    auto refuse = [&](const std::string& reason) {
        assert(describe() && error.message.find(reason) != std::string::npos);
        assert(!Schema(db.get(), "SELECT * FROM facts"));
        assert(std::string(db->GetLastError()).find(reason) != std::string::npos);
    };
    refuse("missing");
    assert(!Schema(db.get(), "SELECT AMOUNT FROM MAIN.FACTS"));
    assert(std::string(db->GetLastError()).find("missing") != std::string::npos);
    assert(Schema(db.get(), "SELECT * FROM npm_other_history")->field(0)->type()->Equals(arrow::int64()));
    Probe one("sample.reader"), other("other.reader");
    loader->Regist(IID_MANAGED_DATASET_PROVIDER, &one);
    assert(!describe());
    auto s = Schema(db.get(), "SELECT f.*, amount AS units, amount+1 AS amount FROM main.facts AS f");
    assert(s && s->num_fields() == 3 && !s->field(0)->nullable());
    assert(s->field(0)->type()->Equals(arrow::uint32()) && s->field(1)->type()->Equals(arrow::uint32()));
    assert(s->field(1)->name() == "units" && !s->field(2)->type()->Equals(arrow::uint32()));
    auto upper = Schema(db.get(), "SELECT AMOUNT AS total FROM MAIN.FACTS");
    assert(upper && upper->field(0)->type()->Equals(arrow::uint32()));
    one.match = false;
    refuse("mismatch");
    one.match = true;
    one.broken = true;
    refuse("catalog denied");
    one.broken = false;
    loader->Regist(IID_MANAGED_DATASET_PROVIDER, &other);
    refuse("conflict");
    loader->Unload();
    loader->Regist(IID_MANAGED_DATASET_PROVIDER, &other);
    loader->Regist(IID_MANAGED_DATASET_PROVIDER, &one);
    refuse("conflict");
    loader->Unload();
    loader->Regist(IID_MANAGED_DATASET_PROVIDER, &one);
    loader->Regist(IID_MANAGED_DATASET_PROVIDER, &one);
    refuse("duplicate");
    loader->Unload();
    loader->Regist(IID_MANAGED_DATASET_PROVIDER, &one);
    {
        database::DatabasePlugin alternate;
        assert(!alternate.Option(("type=sqlite;name=other;dataset_instance_id=other;path=" + root.string()).c_str()));
        assert(!alternate.Load(nullptr) && !alternate.Start());
        auto plain = alternate.AcquireChannel("sqlite", "other");
        assert(Schema(plain.get(), "SELECT amount FROM facts")->field(0)->type()->Equals(arrow::int64()));
        assert(plain->ExecuteSql("ALTER TABLE facts ADD COLUMN note TEXT") >= 0);
        plain.reset();
        alternate.Stop();
    }
    refuse("structure changed");
    std::ofstream(root.string() + ".managed.sqlite", std::ios::trunc) << "damaged";
    refuse("unreadable");
    db.reset();
    reader.Stop();
    loader->Unload();
    std::filesystem::remove(root);
    std::filesystem::remove(root.string() + ".managed.sqlite");
}
