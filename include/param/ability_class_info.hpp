#pragma once
#include "util/uuid_json_convert.hpp"
#include <nlohmann/json.hpp>

namespace msg_params {
struct AbilityClassInfo {
    uuids::uuid abilityId;
    std::string abilityPackageName;
    std::string abilityVersion;
    NLOHMANN_DEFINE_TYPE_INTRUSIVE(AbilityClassInfo, abilityId, abilityPackageName, abilityVersion);
};

} // namespace msg_params
