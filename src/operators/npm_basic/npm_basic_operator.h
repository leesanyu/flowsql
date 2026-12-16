// Copyright (C) 2026 LIHUO. All rights reserved.
// Licensed under the MIT License.

#ifndef _FLOWSQL_OPERATORS_NPM_BASIC_NPM_BASIC_OPERATOR_H_
#define _FLOWSQL_OPERATORS_NPM_BASIC_NPM_BASIC_OPERATOR_H_

#include <common/iplugin.h>
#include <framework/core/capture_progress_tracker.h>
#include <framework/interfaces/iblock_transform_execution_policy.h>
#include <framework/interfaces/iblock_transform_operator.h>
#include <framework/interfaces/iisolated_run_recovery.h>
#include <framework/interfaces/ioperator_contract_catalog.h>
#include <framework/interfaces/ioperator_data_contract.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>

namespace flowsql::npm {

class NpmBasicOperator;
class NpmBasicTaskRuntime;

class NpmBasicTask final : public IBlockTransformTask,
                           public IBlockTransformTimeDrivenTask,
                           public IBlockTransformCaptureFactTask,
                           public IBlockTransformManagedSinkTask,
                           public IBlockTransformInputSourceTask,
                           public IOperatorConfigAdapter {
 public:
    NpmBasicTask(const NpmBasicTask&) = delete;
    NpmBasicTask& operator=(const NpmBasicTask&) = delete;
    NpmBasicTask(NpmBasicTask&&) = delete;
    NpmBasicTask& operator=(NpmBasicTask&&) = delete;

    int Open(std::shared_ptr<arrow::Schema> input_schema, std::shared_ptr<arrow::Schema>* output_schema) override;
    int ProcessBlock(const std::shared_ptr<arrow::RecordBatch>& input, int64_t ts_ms,
                     std::vector<BlockTransformOutput>* outputs) override;
    int Flush(std::vector<BlockTransformOutput>* outputs) override;
    void Cancel() override;
    std::string LastError() const override;
    int BindInputSource(const char* source) override;
    int ResolveInvocation(const char* request_json, std::string* result_json, DataSemanticsError* error) override;
    int BindManagedSink(const BlockTransformManagedSinkBinding& binding) override;
    std::string ManagedSinkResultJson() const override;
    int BindCaptureSources(const CaptureSourceSet& sources) override;
    int AcceptCaptureFacts(const std::vector<CaptureProgress>& facts) override;
    int GetTimeDriveState(BlockTransformTimeDriveState* state) override;
    int OnTime(const BlockTransformTimeEvent& event, std::vector<BlockTransformOutput>* outputs) override;

    const std::string& TaskId() const noexcept;
    const std::string& WithParamsJson() const noexcept;
    const std::string& PushedFilterPlanJson() const noexcept;

 private:
    enum class State : uint8_t {
        kCreated = 0,
        kOpening,
        kOpened,
        kFlushed,
        kFailed,
        kCancelled,
    };

    friend class NpmBasicOperator;

    NpmBasicTask(const BlockTransformTaskConfig& config, IQuerier* querier, NpmBasicOperator* owner);
    ~NpmBasicTask() override;

    static int ErrorCodeForState(State state) noexcept;
    State Fail(State expected, const char* error) noexcept;
    void SetLastErrorOnce(const char* error) noexcept;
    std::shared_ptr<NpmBasicTaskRuntime> Runtime() const noexcept;

    std::string task_id_;
    std::string with_params_json_;
    std::string pushed_filter_plan_json_;
    std::string config_error_;
    std::string input_source_;
    std::string managed_target_;
    std::string managed_category_;
    std::string managed_name_;
    IChannel* managed_channel_ = nullptr;
    IQuerier* querier_ = nullptr;
    NpmBasicOperator* owner_ = nullptr;
    OperatorComponentContract component_;
    std::string semantics_context_;
    bool capture_bound_ = false;
    CaptureSourceSet capture_sources_;
    std::vector<std::string> capture_source_names_;
    std::unique_ptr<MultiInputCaptureProgressTracker> capture_tracker_;
    std::deque<CaptureProgress> pending_capture_facts_;
    bool realtime_origin_initialized_ = false;
    std::shared_ptr<NpmBasicTaskRuntime> runtime_;
    std::atomic<State> state_{State::kCreated};
    std::atomic<const char*> last_error_{nullptr};
    int64_t last_output_ts_ms_ = 0;
    int64_t last_observed_at_ns_ = 0;
    bool has_observed_at_ = false;
};

class NpmBasicOperator final : public IPlugin,
                               public IBlockTransformOperator,
                               public IBlockTransformExecutionPolicyProvider,
                               public IIsolatedRunRecovery,
                               public IOperatorConfigAdapter {
 public:
    NpmBasicOperator() noexcept = default;
    /** Creates an already-started in-process provider for focused unit tests. */
    explicit NpmBasicOperator(IQuerier* querier) noexcept;

    int Option(const char* option) override;
    int Load(IQuerier* querier) override;
    int Unload() override;
    int Start() override;
    int Stop() override;

    std::string Category() const override;
    std::string Name() const override;
    std::string Description() const override;
    int ResolveInvocation(const char* request_json, std::string* result_json, DataSemanticsError* error) override;
    IsolatedRunDecision InspectRun(const IsolatedRunRequest& request) const override;
    int DescribeExecution(const BlockTransformExecutionRequest& request,
                          BlockTransformExecutionPolicy* output) const override;
    int CreateTask(const BlockTransformTaskConfig& config, IBlockTransformTask** task) override;
    void ReleaseTask(IBlockTransformTask* task) override;

 private:
    IQuerier* querier_ = nullptr;
    bool loaded_ = false;
    bool started_ = false;
};

}  // namespace flowsql::npm

#endif  // _FLOWSQL_OPERATORS_NPM_BASIC_NPM_BASIC_OPERATOR_H_
