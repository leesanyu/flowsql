// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#include "npm_http1_result_encoder.h"
#include <operators/npm_basic/output/npm_family_address_builder.h>

#include <arrow/api.h>
#include <arrow/util/utf8.h>

#include <array>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <limits>
#include <new>

namespace flowsql::npm {
namespace {

std::optional<uint8_t> DirectionValue(std::optional<NpmPacketDirection> direction) {
    if (!direction) return std::nullopt;
    return static_cast<uint8_t>(*direction);
}

bool ValidDirection(std::optional<NpmPacketDirection> direction) {
    return !direction || *direction == NpmPacketDirection::kAToB || *direction == NpmPacketDirection::kBToA;
}

bool ValidText(const std::optional<std::string>* value, size_t max_bytes) {
    return !value || !*value || (value->value().size() <= max_bytes && arrow::util::ValidateUTF8(value->value()));
}

bool ValidRow(const NpmHttp1TransactionResult& row) {
    if (row.entity_instance_id == 0 || row.session_id == 0 || !ValidDirection(row.request_direction) ||
        !ValidDirection(row.response_direction) || !ValidText(row.request ? &row.request->method : nullptr, 1024))
        return false;
    for (const auto* head : {row.request ? &*row.request : nullptr, row.response ? &*row.response : nullptr}) {
        if (head)
            for (auto member : kNpmHttp1TextMembers)
                if (!ValidText(&(head->*member), 65536)) return false;
    }
    if (row.request && (row.request->is_response || !row.request->method ||
                        (!row.request->uri && row.request->fields[static_cast<size_t>(NpmHttp1Field::kUri)].status !=
                                                  NpmHttp1FieldStatus::kTooLong) ||
                        row.request->status_code))
        return false;
    if (row.response && (!row.response->is_response || !row.response->status_code || *row.response->status_code < 100 ||
                         *row.response->status_code > 599))
        return false;
    switch (row.outcome) {
        case NpmHttp1Outcome::kMatched:
            return row.request && row.response && row.request_direction && row.response_direction &&
                   *row.request_direction != *row.response_direction &&
                   row.incomplete_reason == NpmHttp1IncompleteReason::kNone && row.request->metrics.complete &&
                   row.response->metrics.complete;
        case NpmHttp1Outcome::kIncomplete:
            return row.request && row.response && row.request_direction && row.response_direction &&
                   *row.request_direction != *row.response_direction &&
                   row.incomplete_reason != NpmHttp1IncompleteReason::kNone && !row.latency_ns;
        case NpmHttp1Outcome::kRequestOnly:
            return row.request && !row.response && row.request_direction && !row.response_direction &&
                   row.incomplete_reason != NpmHttp1IncompleteReason::kNone &&
                   row.incomplete_reason != NpmHttp1IncompleteReason::kNoPendingRequest && !row.latency_ns;
        case NpmHttp1Outcome::kResponseOnly:
            return !row.request && row.response && !row.request_direction && row.response_direction &&
                   row.incomplete_reason == NpmHttp1IncompleteReason::kNoPendingRequest && !row.latency_ns;
    }
    return false;
}

std::optional<std::string_view> Text(const std::optional<std::string>& value) {
    return value ? std::optional<std::string_view>(*value) : std::nullopt;
}

std::optional<std::string_view> Version(const NpmHttp1MessageHead* head) {
    if (!head) return std::nullopt;
    return head->version == NpmHttp1Version::k10 ? "HTTP/1.0" : "HTTP/1.1";
}

std::optional<std::string_view> Framing(const NpmHttp1MessageHead* head) {
    if (!head) return std::nullopt;
    constexpr std::string_view names[] = {"no_body", "content_length", "chunked", "close_delimited"};
    return names[static_cast<size_t>(head->framing)];
}

std::optional<int64_t> Difference(std::optional<int64_t> start, std::optional<int64_t> end) {
    if (!start || !end || *end < *start) return std::nullopt;
    const uint64_t delta = static_cast<uint64_t>(*end) - static_cast<uint64_t>(*start);
    if (delta > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return std::nullopt;
    return static_cast<int64_t>(delta);
}

// The row's fixed Schema lets all Arrow data share one allocation. Buffer views alias Storage,
// so even a single retained column owns the data after the source transaction and RecordBatch die.
struct Slot {
    bool present = false;
    uint64_t number = 0;
    std::string_view bytes;
};
struct Storage {
    explicit Storage(std::shared_ptr<arrow::Buffer> data) : data(std::move(data)) {}
    std::shared_ptr<arrow::Buffer> data;
    std::array<std::optional<arrow::Buffer>, 3 * kNpmHttp1ColumnCount> views;
};
constexpr int64_t Align(int64_t bytes) { return (bytes + 63) & ~int64_t{63}; }
class Row final {
 public:
    template <typename Value>
    void Add(const std::optional<Value>& value) {
        if (value)
            Add(*value);
        else
            AddNull();
    }
    template <typename Value>
    void Add(Value value) {
        Next() = {true, static_cast<uint64_t>(value), {}};
    }
    void Add(std::string_view value) { Next() = {true, 0, value}; }
    void Add(network::IPv4Address value) { Add(value.ToUInt32()); }
    void Add(const network::IPv6Address& value) {
        Add(std::string_view(reinterpret_cast<const char*>(value.bytes), 16));
    }
    void AddNull() { Next() = {}; }
    arrow::Result<std::shared_ptr<arrow::RecordBatch>> Finish(const std::shared_ptr<arrow::Schema>& schema,
                                                              arrow::MemoryPool* pool) {
        assert(size_ == kNpmHttp1ColumnCount && schema->num_fields() == int(size_));
        int64_t total = 0;
        for (size_t i = 0; i < size_; ++i) {
            const auto& type = schema->field(i)->type();
            if (!slots_[i].present) total += 64;
            if (type->id() == arrow::Type::STRING)
                total += 64 + Align(slots_[i].bytes.size());
            else
                total += Align(ValueBytes(*type));
        }
        ARROW_ASSIGN_OR_RAISE(auto allocation, arrow::AllocateBuffer(total, pool));
        std::memset(allocation->mutable_data(), 0, total);
        auto storage = std::make_shared<Storage>(std::move(allocation));
        size_t view = 0;
        int64_t offset = 0;
        auto take = [&](int64_t bytes) {
            auto& buffer = storage->views[view++];
            buffer.emplace(storage->data->data() + offset, bytes);
            offset += Align(bytes);
            return std::shared_ptr<arrow::Buffer>(storage, &*buffer);
        };
        auto write = [&](const void* data, int64_t bytes) {
            if (bytes) std::memcpy(storage->data->mutable_data() + offset, data, bytes);
            return take(bytes);
        };
        std::vector<std::shared_ptr<arrow::Array>> columns;
        columns.reserve(size_);
        for (size_t i = 0; i < size_; ++i) {
            const auto& type = schema->field(i)->type();
            const auto& value = slots_[i];
            std::vector<std::shared_ptr<arrow::Buffer>> buffers;
            buffers.reserve(type->id() == arrow::Type::STRING ? 3 : 2);
            buffers.push_back(value.present ? nullptr : take(1));
            if (type->id() == arrow::Type::STRING) {
                const int32_t positions[2]{0, static_cast<int32_t>(value.bytes.size())};
                buffers.push_back(write(positions, sizeof(positions)));
                buffers.push_back(write(value.bytes.data(), value.bytes.size()));
            } else if (type->id() == arrow::Type::FIXED_SIZE_BINARY) {
                const auto bytes = ValueBytes(*type);
                buffers.push_back(value.present ? write(value.bytes.data(), bytes) : take(bytes));
            } else {
                const auto bytes = ValueBytes(*type);
                const uint8_t n8 = value.number;
                const uint16_t n16 = value.number;
                const uint32_t n32 = value.number;
                const void* number = bytes == 1   ? static_cast<const void*>(&n8)
                                     : bytes == 2 ? static_cast<const void*>(&n16)
                                     : bytes == 4 ? static_cast<const void*>(&n32)
                                                  : static_cast<const void*>(&value.number);
                buffers.push_back(write(number, bytes));
            }
            columns.push_back(
                arrow::MakeArray(arrow::ArrayData::Make(type, 1, std::move(buffers), value.present ? 0 : 1)));
        }
        assert(offset == total);
        return arrow::RecordBatch::Make(schema, 1, std::move(columns));
    }

 private:
    static int64_t ValueBytes(const arrow::DataType& type) {
        return (static_cast<const arrow::FixedWidthType&>(type).bit_width() + 7) / 8;
    }
    Slot& Next() {
        assert(size_ < slots_.size());
        return slots_[size_++];
    }
    std::array<Slot, kNpmHttp1ColumnCount> slots_{};
    size_t size_ = 0;
};
void AddText(Row& row, const NpmHttp1MessageHead* head, NpmHttp1Field field) {
    const size_t index = static_cast<size_t>(field);
    const auto state = head ? head->fields[index].status : NpmHttp1FieldStatus::kUnavailable;
    const bool length_known = head && state != NpmHttp1FieldStatus::kIncomplete &&
                              state != NpmHttp1FieldStatus::kUnavailable && state != NpmHttp1FieldStatus::kInvalid &&
                              state != NpmHttp1FieldStatus::kAmbiguous &&
                              !(field == NpmHttp1Field::kRequestHost && state == NpmHttp1FieldStatus::kTooLong);
    row.Add(head ? Text(head->*kNpmHttp1TextMembers[index]) : std::nullopt);
    row.Add(std::string_view(NpmHttp1FieldStatusName(state)));
    row.Add(length_known ? std::optional<uint64_t>(head->fields[index].length) : std::nullopt);
}
void AddMetrics(Row& row, const NpmHttp1MessageHead* head) {
    const auto* m = head ? &head->metrics : nullptr;
    const bool valid_time = m && m->times_known;
    row.Add(m ? std::optional<uint64_t>(m->header_bytes) : std::nullopt);
    row.Add(m ? std::optional<uint64_t>(m->body_bytes) : std::nullopt);
    row.Add(m ? std::optional<uint64_t>(m->message_bytes) : std::nullopt);
    row.Add(m ? std::optional<bool>(m->complete) : std::nullopt);
    row.Add(m ? std::optional<bool>(m->times_known) : std::nullopt);
    row.Add(valid_time ? m->start_at_ns : std::nullopt);
    row.Add(valid_time ? m->last_at_ns : std::nullopt);
    row.Add(valid_time && m->complete ? m->end_at_ns : std::nullopt);
    row.Add(valid_time && m->complete ? Difference(m->start_at_ns, m->end_at_ns) : std::nullopt);
}

class BuildCharge final {
 public:
    BuildCharge(const std::shared_ptr<INpmTaskBudget>& budget, uint64_t bytes) : budget_(budget), bytes_(bytes) {}
    bool Reserve() {
        reserved_ = budget_->Reserve(NpmBudgetCategory::kModuleState, bytes_) == NpmBudgetError::kNone;
        return reserved_;
    }
    ~BuildCharge() {
        if (reserved_) budget_->Release(NpmBudgetCategory::kModuleState, bytes_);
    }

 private:
    const std::shared_ptr<INpmTaskBudget>& budget_;
    uint64_t bytes_;
    bool reserved_ = false;
};

}  // namespace

template <typename Address>
int EmitNpmHttp1Transaction(const NpmHttp1FamilyResult<Address>& family_result,
                            const std::shared_ptr<INpmTaskBudget>& budget, INpmResultEmitter& emitter,
                            arrow::MemoryPool* pool) {
    const auto& result = family_result.transaction;
    const auto& session = family_result;
    if (!budget || !ValidRow(result)) return EINVAL;
    const auto* req = result.request ? &*result.request : nullptr;
    const auto* resp = result.response ? &*result.response : nullptr;
    uint64_t text_bytes = req ? req->method->size() : 0;
    for (const auto* head : {req, resp})
        if (head)
            for (auto member : kNpmHttp1TextMembers)
                if (head->*member) text_bytes += (head->*member)->size();
    BuildCharge charge(budget, 128 * 1024 + 2 * text_bytes);
    if (!charge.Reserve()) return ENOSPC;
    try {
        if (!pool) pool = arrow::default_memory_pool();
        Row row;
        const char* reason_name = NpmHttp1IncompleteReasonName(result.incomplete_reason);
        const std::optional<std::string_view> reason_value =
            reason_name ? std::optional<std::string_view>(reason_name) : std::nullopt;
        const std::string_view label_state = !req                     ? "unavailable"
                                             : !req->labeling_enabled ? "disabled"
                                             : req->labeling_complete ? "complete"
                                                                      : "incomplete";
        row.Add(result.entity_instance_id);
        row.Add(uint64_t{1});
        row.Add(result.observed_at_ns);
        row.Add(true);
        row.Add(result.session_id);
        row.Add(session.observation_domain_id);
        row.Add(session.a_ip);
        row.Add(session.b_ip);
        row.Add(session.a_port);
        row.Add(session.b_port);
        row.Add(std::string_view(NpmHttp1OutcomeName(result.outcome)));
        row.Add(result.informational_count);
        row.Add(result.informational_bytes);
        row.Add(result.primary_label_id ? std::optional<uint32_t>(result.primary_label_id) : std::nullopt);
        row.Add(req ? req->request_label_id : std::nullopt);
        row.Add(label_state);
        row.Add(DirectionValue(result.request_direction));
        row.Add(DirectionValue(result.response_direction));
        row.Add(req ? Text(req->method) : std::nullopt);
        row.Add(resp ? resp->status_code : std::nullopt);
        row.Add(req ? Text(req->target_form) : std::nullopt);
        row.Add(req ? Text(req->authority_source) : std::nullopt);
        row.Add(req ? req->request_port : std::nullopt);
        row.Add(Version(req));
        row.Add(Version(resp));
        row.Add(req ? req->content_length : std::nullopt);
        row.Add(resp ? resp->content_length : std::nullopt);
        row.Add(Framing(req));
        row.Add(Framing(resp));
        row.Add(req ? req->complete_at_ns : std::nullopt);
        row.Add(resp ? resp->complete_at_ns : std::nullopt);
        row.Add(result.latency_ns);
        row.Add(reason_value);
        for (const auto& text : kNpmHttp1TextColumns) AddText(row, text.response ? resp : req, text.field);
        AddMetrics(row, req);
        AddMetrics(row, resp);
        const bool valid = req && resp && req->metrics.times_known && resp->metrics.times_known;
        row.Add(valid && req->metrics.complete && resp->metrics.complete
                    ? Difference(req->metrics.start_at_ns, resp->metrics.end_at_ns)
                    : std::nullopt);
        row.Add(valid && req->metrics.complete ? Difference(req->metrics.end_at_ns, resp->metrics.start_at_ns)
                                               : std::nullopt);
        const auto descriptor = NpmHttp1TransactionEntityDescriptor(NpmAddressArrowBuilder<Address>::family);
        auto batch = row.Finish(descriptor.schema, pool);
        if (!batch.ok()) return batch.status().IsOutOfMemory() ? ENOMEM : EIO;
        return emitter.Emit(descriptor.entity_id, *batch.ValueOrDie());
    } catch (const std::bad_alloc&) {
        return ENOMEM;
    }
}

template int EmitNpmHttp1Transaction(const NpmHttp1Result4&, const std::shared_ptr<INpmTaskBudget>&, INpmResultEmitter&,
                                     arrow::MemoryPool*);
template int EmitNpmHttp1Transaction(const NpmHttp1Result6&, const std::shared_ptr<INpmTaskBudget>&, INpmResultEmitter&,
                                     arrow::MemoryPool*);

}  // namespace flowsql::npm
