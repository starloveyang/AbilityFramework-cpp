#include "resourcemgr/device_cr.hpp"
#include "glog/logging.h"
#include "util/scope.hpp"
#include "util/uuid_json_convert.hpp"
#define read_optional(TheStruct, Name)                     \
    {                                                      \
        auto it = j.find(#Name);                           \
        if (it != j.end()) { it->get_to(TheStruct.Name); } \
    }
void from_json(const nlohmann::json& j, Metadata& x) {
    j.at("name").get_to(x.name);
    read_optional(x, labels);
}

void to_json(nlohmann::json& j, const Metadata& m) {
    j["name"] = m.name;
    j["labels"] = m.labels;
}

void from_json(const nlohmann::json& j, DeviceSpec& spec) {
    read_optional(spec, position);
    if (j.contains("ownership")) { j.at("ownership").get_to(spec.ownership); }
    if (j.contains("bind")) { j.at("bind").get_to(spec.bind); }

    for (auto it = j.cbegin(); it != j.cend(); ++it) {
        if (it.key() != "position" && it.key() != "ownership" && it.key() != "bind") {
            spec.someDevice[it.key()] = it.value();
        }
    }
}

void to_json(nlohmann::json& j, const DeviceSpec& spec) {
    j["position"] = spec.position;
    j["ownership"] = spec.ownership;
    j["bind"] = spec.bind;

    for (const auto& [key, value] : spec.someDevice) {
        j[key] = value;
    }
}
namespace {
std::unordered_map<uuids::uuid, std::string> parse_sharers(const std::string& input) {
    std::unordered_map<uuids::uuid, std::string> result;
    std::istringstream stream(input);
    std::string token;

    while (std::getline(stream, token, ';')) {
        size_t pos = token.find('@');
        if (pos == std::string::npos) { continue; }
        std::string uuid_str = token.substr(0, pos);
        std::string position = token.substr(pos + 1);
        auto id = uuids::uuid::from_string(uuid_str);
        if (id) { result[*id] = position; }
        else
            continue;
    }
    return result;
}

bool judge_owner_validity(const std::string& str) {
    return str.find(';') == std::string::npos;
}

nlohmann::json parse_owner(const std::string& input) {
    nlohmann::json result;
    size_t pos = input.find('@');
    if (pos == std::string::npos) { return result; }
    std::string uuid_str = input.substr(0, pos);
    std::string position = input.substr(pos + 1);
    result["abilityInstanceId"] = uuid_str;
    result["position"] = position;
    return result;
}
} // namespace
void from_json(const nlohmann::json& j, DeviceCR& cr) {
    scope_fail complain([&j] { LOG(WARNING) << "when parsing device cr\n" << j.dump(2); });

    j.at("packageName").get_to(cr.package);
    cr.version = semver::version(j.at("version").get<std::string>());
    j.at("kind").get_to(cr.kind);
    read_optional(cr, description);
    j.at("metadata").get_to(cr.metadata);
    read_optional(cr, id);
    read_optional(cr, status);
    j.at("spec").get_to(cr.spec);

    if (!cr.metadata.labels.empty()) {
        if (cr.metadata.labels.find("fwk.io/sharers") != cr.metadata.labels.end()) {
            std::string sharers = cr.metadata.labels["fwk.io/sharers"];
            cr.sharers = parse_sharers(sharers);
        }
        if (cr.metadata.labels.find("fwk.io/owner") != cr.metadata.labels.end()) {
            std::string owner = cr.metadata.labels["fwk.io/owner"];
            if (judge_owner_validity(owner)) { cr.owner = parse_owner(owner); }
        }
    }
    if (j.contains("sharers") && !j.at("sharers").empty()) {
        cr.sharers.clear();
        for (auto& [uuid_str, position] : j["sharers"].items()) {
            auto id = uuids::uuid::from_string(uuid_str);
            cr.sharers[*id] = position;
        }
    }
    if (j.contains("owner") && !j.at("owner").empty()) { j.at("owner").get_to(cr.owner); }
}

void to_json(nlohmann::json& j, const DeviceCR& cr) {
    j["packageName"] = cr.package;
    j["version"] = cr.version.to_string();
    j["kind"] = cr.kind;
    j["description"] = cr.description;
    j["metadata"] = cr.metadata;
    j["id"] = cr.id;
    j["status"] = cr.status;
    j["spec"] = cr.spec;

    nlohmann::json j_ = nlohmann::json::object();
    for (const auto& pair : cr.sharers) {
        j_[to_string(pair.first)] = pair.second;
    }
    j["sharers"] = j_;
    if (!cr.owner.position.empty())
        j["owner"] = cr.owner;
    else
        j["owner"] = nlohmann::json::object();
}
