#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace msg_params {
struct AbilityStorageInfo {
    // 能力包所在的路径
    std::string package_path;
    // 能力可执行文件所在的路径
    std::string executable_path;
    // 控制器所在的路径,如果这个能力还没有控制器,那么此项留空
    std::string controller_path;
    NLOHMANN_DEFINE_TYPE_INTRUSIVE(
        AbilityStorageInfo, package_path, executable_path, controller_path
    )
};

} // namespace msg_params
