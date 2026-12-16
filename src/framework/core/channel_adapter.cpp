// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "channel_adapter.h"

#include <arrow/api.h>
#include <arrow/compute/api.h>
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <common/log.h>
#include <cstdio>

#include "dataframe.h"

namespace flowsql {

// 从 Arrow Schema 构建 Field 列表的辅助函数
static std::vector<Field> SchemaToFields(const std::shared_ptr<arrow::Schema>& schema) {
    std::vector<Field> fields;
    for (int i = 0; i < schema->num_fields(); ++i) {
        Field f;
        f.name = schema->field(i)->name();
        f.type = FromArrowType(schema->field(i)->type());
        fields.push_back(f);
    }
    return fields;
}

int ChannelAdapter::ReadToDataFrame(IDatabaseChannel* db, const char* query, IDataFrameChannel* df_out,
                                    std::string* error, const std::vector<DatabaseResultColumn>& columns) {
    if (!db || !df_out) return -1;

    // ClickHouse exposes the columnar query contract; execute it once without a row-reader retry.
    if (std::string(db->Category()) == "clickhouse") {
        std::vector<std::shared_ptr<arrow::RecordBatch>> batches;
        if (db->ExecuteQueryArrow(query, &batches) != 0) {
            if (error) *error = db->GetLastError();
            return -1;
        }
        auto combined = arrow::ConcatenateRecordBatches(batches);
        if (!combined.ok()) {
            if (error) *error = combined.status().ToString();
            return -1;
        }
        DataFrame result;
        result.FromArrow(*combined);
        return df_out->Write(&result);
    }
    IBatchReader* reader = nullptr;
    if (db->CreateReader(query, &reader) != 0 || !reader) {
        if (error) {
            const char* detail = db->GetLastError();
            *error =
                (detail && detail[0]) ? detail : "CreateReader failed for query: " + std::string(query ? query : "");
        }
        return -1;
    }

    // 收集所有 RecordBatch，最后一次性合并，避免逐行追加的 O(n²) 问题
    std::vector<std::shared_ptr<arrow::RecordBatch>> batches;
    std::shared_ptr<arrow::Schema> schema;
    const uint8_t* buf = nullptr;
    size_t len = 0;

    auto binding = BindResultColumns(reader, columns);
    if (!binding.ok() || reader->GetSchema(&buf, &len) != 0) {
        if (error) *error = binding.ok() ? reader->GetLastError() : binding.ToString();
        reader->Close();
        reader->Release();
        return -1;
    }
    auto schema_bytes = arrow::Buffer::FromString(std::string(reinterpret_cast<const char*>(buf), len));
    auto schema_reader =
        arrow::ipc::RecordBatchStreamReader::Open(std::make_shared<arrow::io::BufferReader>(schema_bytes));
    if (!schema_reader.ok()) {
        if (error) *error = schema_reader.status().ToString();
        reader->Close();
        reader->Release();
        return -1;
    }
    schema = (*schema_reader)->schema();

    while (true) {
        int rc = reader->Next(&buf, &len);
        if (rc == 1) break;  // 已读完
        if (rc < 0) {
            if (error) *error = std::string(reader->GetLastError());
            reader->Close();
            reader->Release();
            return -1;
        }

        // IBatchReader owns buf only until its next call or destruction. IPC arrays may
        // borrow the stream bytes, so retain an owned copy before advancing the reader.
        auto arrow_buf = arrow::Buffer::FromString(std::string(reinterpret_cast<const char*>(buf), len));
        auto input = std::make_shared<arrow::io::BufferReader>(arrow_buf);
        auto stream_result = arrow::ipc::RecordBatchStreamReader::Open(input);
        if (!stream_result.ok()) {
            if (error) *error = "IPC deserialize failed: " + stream_result.status().ToString();
            reader->Close();
            reader->Release();
            return -1;
        }
        auto stream_reader = *stream_result;
        if (!schema) schema = stream_reader->schema();

        std::shared_ptr<arrow::RecordBatch> batch;
        while (stream_reader->ReadNext(&batch).ok() && batch) {
            batches.push_back(batch);
        }
    }

    reader->Close();
    reader->Release();

    DataFrame result;
    if (!batches.empty()) {
        // 一次性合并所有 batch，避免逐行追加
        auto concat_result = arrow::ConcatenateRecordBatches(batches);
        if (!concat_result.ok()) {
            if (error) *error = "ConcatenateRecordBatches failed: " + concat_result.status().ToString();
            return -1;
        }
        result.SetSchema(SchemaToFields(schema));
        result.FromArrow(*concat_result);
    } else {
        const auto empty = arrow::RecordBatch::MakeEmpty(schema);
        if (!empty.ok()) {
            if (error) *error = empty.status().ToString();
            return -1;
        }
        result.FromArrow(*empty);
    }

    return df_out->Write(&result);
}

int64_t ChannelAdapter::WriteFromDataFrame(IDataFrameChannel* df_in, IDatabaseChannel* db, const char* table,
                                           std::string* error) {
    if (!df_in || !db || !table) return -1;

    // 从 DataFrame 通道读取数据
    DataFrame data;
    if (df_in->Read(&data) != 0 || data.RowCount() == 0) {
        if (error) *error = "no data to write";
        return -1;
    }

    // 创建写入器
    IBatchWriter* writer = nullptr;
    if (db->CreateWriter(table, &writer) != 0 || !writer) {
        if (error) {
            const char* detail = db->GetLastError();
            *error = (detail && detail[0]) ? detail : "CreateWriter failed for table: " + std::string(table);
        }
        return -1;
    }

    // DataFrame → Arrow RecordBatch → IPC 序列化 → Writer
    auto batch = data.ToArrow();
    if (!batch) {
        if (error) *error = "ToArrow conversion failed";
        writer->Close(nullptr);
        writer->Release();
        return -1;
    }

    // 序列化为 IPC stream 格式
    auto sink_stream = arrow::io::BufferOutputStream::Create().ValueOrDie();
    auto ipc_writer = arrow::ipc::MakeStreamWriter(sink_stream, batch->schema()).ValueOrDie();
    auto status = ipc_writer->WriteRecordBatch(*batch);
    if (!status.ok()) {
        if (error) *error = "IPC serialize failed: " + status.ToString();
        writer->Close(nullptr);
        writer->Release();
        return -1;
    }
    (void)ipc_writer->Close();

    auto buffer = sink_stream->Finish().ValueOrDie();
    if (writer->Write(buffer->data(), static_cast<size_t>(buffer->size())) != 0) {
        if (error) *error = std::string(writer->GetLastError());
        writer->Close(nullptr);
        writer->Release();
        return -1;
    }

    writer->Flush();
    BatchWriteStats stats;
    writer->Close(&stats);
    writer->Release();

    LOG_INFO("ChannelAdapter::WriteFromDataFrame: wrote %ld rows, %ld bytes in %ld ms", stats.rows_written,
             stats.bytes_written, stats.elapsed_ms);

    // 返回写入的行数
    return stats.rows_written;
}

int ChannelAdapter::CopyDataFrame(IDataFrameChannel* src, IDataFrameChannel* dst) {
    if (!src || !dst) return -1;

    DataFrame data;
    if (src->Read(&data) != 0) return -1;
    return dst->Write(&data);
}

}  // namespace flowsql