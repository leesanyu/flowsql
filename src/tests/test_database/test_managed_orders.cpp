// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.
#include <arrow/api.h>
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/ichannel_dataset_descriptor.h>
#include <framework/interfaces/idatabase_factory.h>
#include <framework/interfaces/imanaged_dataset.h>
#include <common/channel_dataset.hpp>
#include <common/loader.hpp>

#include <dlfcn.h>
#include <sqlite3.h>
#include <unistd.h>
#include <cassert>
#include <filesystem>
#include <fstream>

using namespace flowsql;

namespace {
// Attach only to the SQLite library already loaded by this deployment.
struct ReadAudit {
    using Register = decltype(&sqlite3_auto_extension);
    using Cancel = decltype(&sqlite3_cancel_auto_extension);
    inline static decltype(&sqlite3_db_readonly) readonly;
    inline static decltype(&sqlite3_set_authorizer) authorize;
    inline static int opened, writes, progress, directory;
    static int OnOpen(sqlite3* db, char**, const sqlite3_api_routines*) {
        ++opened;
        assert(readonly(db, "main") == 1);
        return authorize(
            db,
            [](void*, int op, const char* name, const char*, const char*, const char*) {
                if (op == SQLITE_INSERT || op == SQLITE_DELETE || op == SQLITE_UPDATE) ++writes;
                if (op == SQLITE_READ && name) {
                    if (std::string_view(name).find("progress") != std::string_view::npos) ++progress;
                    if (std::string_view(name) == "report_index") ++directory;
                }
                return SQLITE_OK;
            },
            nullptr);
    }
    std::unique_ptr<void, int (*)(void*)> library;
    explicit ReadAudit(const char* path) : library(dlopen(path, RTLD_NOW | RTLD_NOLOAD), dlclose) {
        assert(library);
        readonly = reinterpret_cast<decltype(readonly)>(dlsym(library.get(), "sqlite3_db_readonly"));
        authorize = reinterpret_cast<decltype(authorize)>(dlsym(library.get(), "sqlite3_set_authorizer"));
        auto install = reinterpret_cast<Register>(dlsym(library.get(), "sqlite3_auto_extension"));
        assert(readonly && authorize && install);
        opened = writes = progress = directory = 0;
        assert(install(reinterpret_cast<void (*)()>(OnOpen)) == SQLITE_OK);
    }
    ~ReadAudit() {
        auto cancel = reinterpret_cast<Cancel>(dlsym(library.get(), "sqlite3_cancel_auto_extension"));
        assert(cancel && cancel(reinterpret_cast<void (*)()>(OnOpen)));
        fprintf(stderr, "read audit opens=%d writes=%d progress=%d directory=%d\n", opened, writes, progress,
                directory);
        assert(opened > 0 && writes == 0 && progress == 0 && directory > 0);
    }
};
std::string Contents(const std::string& file) {
    std::ifstream stream(file, std::ios::binary);
    assert(stream);
    return {std::istreambuf_iterator<char>(stream), {}};
}
struct Deployment {
    PluginLoader* loader = PluginLoader::Single();
    Deployment(char** paths, const std::string& config, bool read) {
        const char* plugins[] = {paths[1], paths[2]};
        const char* options[] = {config.c_str(), nullptr};
        assert(loader->Load(".", plugins, options, read ? 2 : 1) == 0);
        assert(!loader->StartAll());
        assert(!loader->First(IID_BLOCK_TRANSFORM_OPERATOR));
    }
    ~Deployment() {
        // Release the pool (including the writer's WAL checkpoint) before measuring read-only sessions.
        auto* factory = static_cast<IDatabaseFactory*>(loader->First(IID_DATABASE_FACTORY));
        assert(!factory->Release("sqlite", "warehouse"));
        assert(!loader->Unload());
    }
    IDatabaseChannel* Channel() {
        auto* factory = static_cast<IDatabaseFactory*>(loader->First(IID_DATABASE_FACTORY));
        assert(factory);
        auto* db = factory->Get("sqlite", "warehouse");
        assert(db);
        return db;
    }
};
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 3);
    char temp[] = "/tmp/flowsql-store-XXXXXX";
    int fd = mkstemp(temp);
    assert(fd >= 0);
    close(fd);
    const std::string path = temp;
    const auto connection = "type=sqlite;name=warehouse;path=" + path;
    const auto config = connection + ";dataset_instance_id=market";
    {
        Deployment setup(argv, config, false);
        auto* db = setup.Channel();
        assert(db->ExecuteSql("CREATE TABLE store_totals(store TEXT NOT NULL, units INTEGER NOT NULL)") >= 0);
        assert(db->ExecuteSql("INSERT INTO store_totals VALUES('north',42)") >= 0);
        assert(db->ExecuteSql(
                   "CREATE TABLE report_index(report TEXT PRIMARY KEY,relation TEXT UNIQUE,resource TEXT)") >= 0);
        assert(db->ExecuteSql("INSERT INTO report_index VALUES('sales','store_totals','/resources/daily_sales')") >= 0);
        auto* registry = dynamic_cast<IManagedDatasetRegistry*>(db);
        DataSemanticsError error;
        assert(registry && !registry->DeclareManaged("retail.orders", {"store_totals"}, &error));
    }
    const auto registry = path + ".managed.sqlite";
    const auto content = Contents(path), declarations = Contents(registry);
    const auto source_time = std::filesystem::last_write_time(path);
    const auto registry_time = std::filesystem::last_write_time(registry);
    for (bool declared : {true, false}) {
        Deployment read(argv, (declared ? config : connection + ";dataset_instance_id=copy") + ";readonly=true", true);
        ReadAudit audit(argv[1]);
        auto* db = read.Channel();
        auto* source = static_cast<IChannelDatasetDescriptor*>(read.loader->First(IID_CHANNEL_DATASET_DESCRIPTOR));
        ChannelDatasetSnapshot snapshot;
        DataSemanticsError error;
        assert(source && !source->Describe(
                             {R"({"kind":"database_table","type":"sqlite","name":"warehouse","table":"store_totals"})"},
                             &snapshot, &error));
        dataset::Json doc;
        doc.Parse(snapshot.document_json->c_str());
        auto& meta = doc["producer_metadata"];
        assert(dataset::Get(meta["dictionary_source"], "operator") == "retail.orders");
        assert(dataset::Get(meta["dictionary_source"], "resource") == "/resources/daily_sales");
        assert(dataset::Get(meta, "entity") == "sales" && dataset::Get(meta, "role") == "daily");
        assert(doc["fields"].Size() == 2 && !doc["fields"][1]["nullable"].GetBool());

        IBatchReader* raw = nullptr;
        assert(!db->CreateReader("SELECT store,units AS count_sold,units+1 AS units,t.* FROM store_totals AS t", &raw));
        std::unique_ptr<IBatchReader, void (*)(IBatchReader*)> reader(raw, [](IBatchReader* r) {
            r->Close();
            r->Release();
        });
        const uint8_t* data = nullptr;
        size_t size = 0;
        assert(!reader->Next(&data, &size));
        auto input = std::make_shared<arrow::io::BufferReader>(arrow::Buffer::Wrap(data, size));
        auto stream = arrow::ipc::RecordBatchStreamReader::Open(input).ValueOrDie();
        auto batch = stream->Next().ValueOrDie();
        assert(batch && batch->num_columns() == 5 && batch->num_rows() == 1 && batch->ValidateFull().ok());
        auto schema = batch->schema();
        assert(schema->metadata()->Get("flowsql.producer").ValueOrDie() == "retail.orders");
        assert(schema->metadata()->Get("flowsql.dictionary_resource").ValueOrDie() ==
               dataset::Get(meta["dictionary_source"], "resource"));
        assert(schema->metadata()->Get("flowsql.entity").ValueOrDie() == "sales");
        assert(schema->metadata()->Get("flowsql.role").ValueOrDie() == "daily");
        assert(schema->field(1)->name() == "count_sold" && !schema->field(1)->nullable());
        assert(schema->field(2)->name() == "units" && schema->field(2)->type()->Equals(arrow::int64()));
        assert(batch->column(2)->GetScalar(0).ValueOrDie()->ToString() == "43");
        assert(batch->column(0)->GetScalar(0).ValueOrDie()->ToString() == "north");
        assert(batch->column(0)->Equals(batch->column(3)));
        for (int index : {1, 4}) {
            assert(schema->field(index)->type()->Equals(arrow::uint32()));
            assert(batch->column(index)->GetScalar(0).ValueOrDie()->ToString() == "42");
        }
    }
    assert(Contents(path) == content && Contents(registry) == declarations);
    assert(std::filesystem::last_write_time(path) == source_time);
    assert(std::filesystem::last_write_time(registry) == registry_time);
    {
        Deployment setup(argv, config, false);
        assert(setup.Channel()->ExecuteSql("ALTER TABLE report_index RENAME TO offline") >= 0);
    }
    {
        Deployment read(argv, config + ";readonly=true", true);
        auto* source = static_cast<IChannelDatasetDescriptor*>(read.loader->First(IID_CHANNEL_DATASET_DESCRIPTOR));
        ChannelDatasetSnapshot snapshot;
        DataSemanticsError error;
        assert(
            source->Describe({R"({"kind":"database_table","type":"sqlite","name":"warehouse","table":"store_totals"})"},
                             &snapshot, &error));
        assert(error.code == "SOURCE_UNAVAILABLE" && !snapshot.document_json);
        IBatchReader* raw = nullptr;
        assert(read.Channel()->CreateReader("SELECT * FROM store_totals", &raw) && !raw);
        assert(std::string(read.Channel()->GetLastError()).find(error.code) != std::string::npos);
    }
    std::filesystem::remove(registry);
    std::filesystem::remove(path);
}
