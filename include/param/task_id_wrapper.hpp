#pragma once
#include "util/uuid_json_convert.hpp"
#include <nlohmann/json.hpp>
#include <uuid.h>
namespace msg_params {
// 它只有一项
struct TaskIdWrapper {
    uuids::uuid taskId;
    NLOHMANN_DEFINE_TYPE_INTRUSIVE(TaskIdWrapper, taskId);
};

// 它只有一项
struct ProcessIdWrapper {
    uuids::uuid processId;
    NLOHMANN_DEFINE_TYPE_INTRUSIVE(ProcessIdWrapper, processId);
};
} // namespace msg_params
