#include "resourcemgr/ability_cr.hpp"
#include <glog/logging.h>

template <typename T>
inline T& ref_from_value(T& x) {
    return x;
}

template <typename T>
inline T& ref_from_value(std::optional<T>& x) {
    x.reset();
    x.emplace();
    return *x;
}

#define UnImplemented(Name) \
    { throw std::logic_error(#Name + std::string("is not implemented")); }

#define read_with_default(Name, DefaultValue)             \
    {                                                     \
        auto it = j.find(#Name);                          \
        if (it == j.end()) { x.position = DefaultValue; } \
        else { it->get_to(x.Name); }                      \
    }

#define read_required(Name) j.at(#Name).get_to(x.Name)
#define read_optional(Name)                                        \
    {                                                              \
        auto it = j.find(#Name);                                   \
        if (it != j.end()) { it->get_to(ref_from_value(x.Name)); } \
    }
#define read_optional_unless_empty(Name)                             \
    {                                                                \
        auto it = j.find(#Name);                                     \
        if (it != j.end() && (!it->empty())) { it->get_to(x.Name); } \
    }
void from_json(const nlohmann::json& j, AbilityCR::Metadata& x) {
    j.at("name").get_to(x.name);
    read_optional(labels);
    read_optional(annotations);
}

void to_json(nlohmann::json& j, const AbilityCR::Metadata& m) {
    j["name"] = m.name;
    if (!m.labels.empty()) { j["labels"] = m.labels; }
    if (!m.annotations.empty()) { j["annotations"] = m.annotations; }
}

void from_json(const nlohmann::json& j, AbilityCR::RunInfo& r) {
    using TimePoint = AbilityCR::RunInfo::TimePoint;
    using Duration = TimePoint::duration;
    auto make_timepoint = [&j](std::string_view sv) {
        auto x = j.at(sv).get<int64_t>();
        return TimePoint(Duration(x));
    };
    r.lifecycleState = j.at("lifecycleState");
    r.lastUpdate = make_timepoint("lastUpdate");
    r.lastConnect = make_timepoint("lastConnect");
}

void to_json(nlohmann::json& j, const AbilityCR::RunInfo& r) {
    j["lifecycleState"] = r.lifecycleState;
    j["lastUpdate"] = r.lastUpdate.time_since_epoch().count();
    j["lastConnect"] = r.lastConnect.time_since_epoch().count();
}

void from_json(const nlohmann::json& j, AbilitySpec& x) {
    if (j.contains("id")) {
        x.id.emplace();
        j.at("id").get_to(x.id.value());
    }
    if (j.contains("status")) {
        x.status.emplace();
        j.at("status").get_to(x.status.value());
    }
    j.at("package").get_to(x.package);
    x.version = semver::version(j.at("version").get<std::string>());
    j.at("abilityName").get_to(x.abilityName);
    read_with_default(position, "localhost");
    read_optional(config);
    read_optional(activityCondition);
    read_optional(priority);
    // 处理 devices
    read_optional_unless_empty(devices);

    // 处理 subabilities
    if (j.contains("subabilities") && !j.at("subabilities").empty()) {
        for (const auto& sub : j.at("subabilities")) {
            auto subAbility = std::make_shared<AbilitySpec>();
            from_json(sub, *subAbility);
            x.subabilities.push_back(subAbility);
        }
    }

    read_optional(autoStart);
}

void to_json(nlohmann::json& j, const AbilitySpec& cr) {
    if (cr.id.has_value()) { j["id"] = cr.id.value(); }
    if (cr.status.has_value()) { j["status"] = cr.status.value(); }
    if (cr.activityCondition.has_value()) { j["activityCondition"] = cr.activityCondition.value(); }
    if (cr.priority.has_value()) { j["priority"] = cr.priority.value(); }
    if (cr.autoStart.has_value()) { j["autoStart"] = cr.autoStart.value(); }

    j["package"] = cr.package;
    j["version"] = cr.version.to_string();
    j["abilityName"] = cr.abilityName;
    j["position"] = cr.position;
    j["config"] = cr.config;

    // 处理 devices
    if (!cr.devices.empty()) {
        j["devices"] = nlohmann::json::array();
        for (const auto& device : cr.devices) {
            nlohmann::json deviceJson = device;
            j["devices"].push_back(deviceJson);
        }
    }

    // 处理 subabilities
    if (!cr.subabilities.empty()) {
        j["subabilities"] = nlohmann::json::array();
        for (const auto& sub : cr.subabilities) {
            nlohmann::json subJson;
            to_json(subJson, *sub);
            j["subabilities"].push_back(subJson);
        }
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
void from_json(const nlohmann::json& j, AbilityCR& cr) try {
    if (j.contains("tag")) { j.at("tag").get_to(cr.tag); }
    j.at("metadata").get_to(cr.metadata);
    if (j.contains("id")) { j.at("id").get_to(cr.id); }
    j.at("kind").get_to(cr.kind);
    if (j.contains("status")) { j.at("status").get_to(cr.status); }

    if (j.contains("runInfo") && !j.at("runInfo").empty()) {
        cr.runInfo.emplace();
        j.at("runInfo").get_to(cr.runInfo.value());
    }

    if (j.contains("subabilities") && !j.at("subabilities").empty()) {
        cr.subabilities = j.at("subabilities").get<std::vector<AbilityCR::SubAbilityEntry>>();
    }
    if (j.contains("devices") && !j.at("devices").empty()) {
        cr.devices = j.at("devices").get<std::vector<AbilityCR::DeviceEntry>>();
    }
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
    cr.spec = std::make_shared<AbilitySpec>();
    CHECK_NOTNULL(cr.spec);
    j.at("spec").get_to(*cr.spec);
}
catch (nlohmann::json::exception& e) {
    LOG(WARNING) << "when parsing cr:\n" << j.dump(2);
    throw;
}

void to_json(nlohmann::json& j, const AbilityCR& cr) {
    j["tag"] = cr.tag;
    j["metadata"] = cr.metadata;
    j["id"] = cr.id;
    j["kind"] = cr.kind;
    j["status"] = cr.status;

    if (cr.runInfo.has_value()) { j["runInfo"] = cr.runInfo.value(); }

    if (!cr.subabilities.empty()) { j["subabilities"] = cr.subabilities; }
    if (!cr.devices.empty()) { j["devices"] = cr.devices; }
    if (cr.spec) { j["spec"] = *cr.spec; }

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

void from_json(const nlohmann::json& j, AbilitySpec::DeviceEntry& x) {
    read_required(deviceName);
    read_required(instanceName);
    read_optional(ownership);
    read_optional(bind);
}
void to_json(nlohmann::json& j, const AbilitySpec::DeviceEntry& x) {
    j["deviceName"] = x.deviceName;
    j["instanceName"] = x.instanceName;
    j["ownership"] = x.ownership;
    j["bind"] = x.bind;
}
