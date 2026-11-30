#pragma once
#include <string>
#include <nlohmann/json.hpp>
#include "util/uuid_json_convert.hpp"


//控制器心跳
struct ControllerHeartbeat{
    int port; // 控制器基础服务器对应的端口
    std::string controllerInstanceId;//控制器的实例id
    std::string package;//控制器所对应能力的包名称
    std::string version;//控制器所对应能力的版本名
    std::string abilityName;//控制器所对应能力的类型名
    std::string protocol;//控制器所使用的协议

    NLOHMANN_DEFINE_TYPE_INTRUSIVE( //序列化
        ControllerHeartbeat, port, controllerInstanceId, package, version, abilityName, protocol
    )

};