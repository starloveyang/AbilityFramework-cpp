#pragma once
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <string>
#include <span>
#include <uuid.h>
#include <vector>
#include <optional>
#include <span>
// LifecycleState在此定义
#include "cr_crd_common.hpp"
#include "util/uuid_json_convert.hpp"
#include "util/semver.hpp"

struct DeviceCRD {
    struct Metadata {
        std::string name;      //设备类名称
        NLOHMANN_DEFINE_TYPE_INTRUSIVE(Metadata, name);
    };
    std::string package;
    semver::version version;
    std::string kind;
    Metadata metadata;
    uuids::uuid id; 
    std::optional<std::string> description;
    nlohmann::json openAPIV3Schema;

    friend void from_json(const nlohmann::json&, DeviceCRD&);
    friend void to_json(nlohmann::json&, const DeviceCRD&);
};
