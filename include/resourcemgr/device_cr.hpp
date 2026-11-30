#pragma once
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <string>
#include <span>
#include <uuid.h>
#include <vector>
// LifecycleState在此定义
#include "cr_crd_common.hpp"
#include "util/uuid_json_convert.hpp"
#include "util/semver.hpp"

struct Metadata {
    std::string name;      //设备实例名称
    std::unordered_map<std::string, std::string> labels;
    friend void from_json(const nlohmann::json&, Metadata&);
    friend void to_json(nlohmann::json&, const Metadata&);
};

struct DeviceSpec {
    std::string position; // 设备所在的主机位置
    OwnershipMode ownership;
    BindMode bind;
    //一种设备的其他信息存储在此
    std::unordered_map<std::string, nlohmann::json> someDevice;

    friend void from_json(const nlohmann::json&, DeviceSpec&);
    friend void to_json(nlohmann::json&, const DeviceSpec&);
};

struct DeviceCR {
    std::string package;
    semver::version version;
    std::string kind;
    std::string description;
    Metadata metadata;
    uuids::uuid id; 
    nlohmann::json status;
    DeviceSpec spec;

    // id, position
    std::unordered_map<uuids::uuid, std::string> sharers;
    struct OwnerEntry {
        uuids::uuid abilityInstanceId;
        std::string position;
        NLOHMANN_DEFINE_TYPE_INTRUSIVE(DeviceCR::OwnerEntry, abilityInstanceId, position);
    };
    OwnerEntry owner;

    friend void from_json(const nlohmann::json&, DeviceCR&);
    friend void to_json(nlohmann::json&, const DeviceCR&);
};
