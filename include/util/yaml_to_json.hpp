#pragma once
#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>
nlohmann::json yaml_to_json(const YAML::Node& ynode);
YAML::Node json_to_yaml(const nlohmann::json& j);
