#pragma once
#include "util/uuid_json_convert.hpp"
#include <nlohmann/json.hpp>
#include <uuid.h>

// 生命周期操作所需的信息
struct LifecycleRequest {
    uuids::uuid abilityInstanceId;
    std::string command;
    friend void from_json(const nlohmann::json&, LifecycleRequest&);
    friend void to_json(nlohmann::json&,const LifecycleRequest&);
};
