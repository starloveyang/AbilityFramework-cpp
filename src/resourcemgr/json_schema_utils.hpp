#pragma once
#include "resourcemgr/ability_cr.hpp"
#include "util/expected.hpp"
#include <filesystem>
#include <yaml-cpp/yaml.h>

bool extension_is_yaml(const std::filesystem::path& p);
expected<YAML::Node, std::string> read_yaml_from_path(const std::filesystem::path& p);
expected<std::filesystem::path, ErrorMsg> get_ability_crd_path(const AbilityCR& cr);
expected<void, ErrorMsg> validate_with_expanded_crd(
    const AbilityCR& cr, const nlohmann::json& crd_json
);
expected<void, ErrorMsg> validate_to_expected(
    const nlohmann::json& target, const nlohmann::json& schema
);