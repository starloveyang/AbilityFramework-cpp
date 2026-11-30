#pragma once

#include "resourcemgr/ability_crd.hpp"
#include "resourcemgr/device_crd.hpp"
#include "util/semver.hpp"
#include <filesystem>
#include <string>
#include <unordered_map>
#include <uuid.h>
#include <vector>

// 能力包格式
struct AbilityPackage {
    using Path = std::filesystem::path;
    std::string name;
    semver::version version;                               // 包版本
    std::unordered_map<uuids::uuid, AbilityCRD> abilities; // 包中含有的能力,每次一个名称
    std::unordered_map<uuids::uuid, DeviceCRD> devices;    // 包中含有的设备,一次一个名称
    Path path;                                             // 包的根目录地址
    // 如果该能力存在,则返回它的地址,否则返回空path
    Path ability_path(std::string_view ability_name) const;
};
