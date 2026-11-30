#include "resourcemgr/resource_mgr.hpp"
#include "json_schema_utils.hpp"
#include "lifecyclemgr/lifecycle_request.hpp"
#include "messagebus/message_client.hpp"
#include "prelude.hpp"
#include "taskmgr/common_tasks.hpp"
#include "util/container_fp.hpp"
#include "util/expected.hpp"
#include "util/global_vars.hpp"
#include "util/parse_addr.hpp"
#include "util/scope.hpp"
#include "util/yaml_to_json.hpp"
#include <glog/logging.h>
#include <nlohmann/json.hpp>
#include <ranges>
#include <yaml-cpp/yaml.h>

namespace {

bool is_local_cr(const std::string& ip) {
    auto ip_list = get_local_ip_addresses();
    return ip == "localhost" || std::find(ip_list.begin(), ip_list.end(), ip) != ip_list.end();
}

} // namespace
#define UnImplemented(Name) \
    { throw std::logic_error(#Name + std::string("is not implemented")); }

using namespace std::views;
using Path = std::filesystem::path;
using std::filesystem::directory_iterator;

namespace {
bool is_semver(const std::string& str) {
    try {
        semver::version v(str);
        return true;
    }
    catch (...) {
        LOG(WARNING) << str << "doesn't look like a semver, ignore it";
        return false;
    }
}

bool is_package(const Path& p) {
    // 目前判别方法是包的根目录中存在一个叫做`package.yaml`的文件
    return exists(p / "package.yaml");
}

expected<std::string, std::string> get_kind(const YAML::Node& crd) {
    if (!crd["kind"]) { return unexpected("needs /kind"); }
    if (!crd["kind"].IsScalar()) { return unexpected("needs /kind be scalar"); }
    return crd["kind"].as<std::string>();
}

expected<std::string, std::string> get_name(const YAML::Node& crd) {
    if (!crd["metadata"]["name"]) { return unexpected("needs /metadata/name"); }
    if (!crd["metadata"]["name"].IsScalar()) {
        return unexpected("needs /metadata/name be string");
    }
    return crd["metadata"]["name"].as<std::string>();
}

expected<std::string, std::string> get_crd_packageName(const YAML::Node& crd) {
    if (!crd["packageName"]) { return unexpected("needs /packageName"); }
    if (!crd["packageName"].IsScalar()) { return unexpected("packageName /kind be scalar"); }
    return crd["packageName"].as<std::string>();
}

expected<std::string, std::string> get_cr_packageName(const YAML::Node& cr) {
    if (!cr["spec"]["package"]) { return unexpected("needs /spec/package"); }
    if (!cr["spec"]["package"].IsScalar()) { return unexpected("needs /spec/package be string"); }
    return cr["spec"]["package"].as<std::string>();
}

bool is_ability(std::string_view kind) {
    return kind.find("Ability") != kind.npos;
}

expected<semver::version, std::string> read_version(const YAML::Node& y) {
    if (!y["version"] || (!y["version"].IsScalar())) { return unexpected{"need /version"}; }
    auto version_str = y["version"].as<std::string>();
    try {
        return semver::version{version_str};
    }
    catch (std::exception& e) {
        return make_unexpected("error parsing version: ", e.what());
    }
}

expected<semver::version, std::string> get_cr_version(const YAML::Node& cr) {
    if (!cr["spec"]["version"] || (!cr["spec"]["version"].IsScalar())) {
        return unexpected{"need /version"};
    }
    auto version_str = cr["spec"]["version"].as<std::string>();
    try {
        return semver::version{version_str};
    }
    catch (std::exception& e) {
        return make_unexpected("error parsing version: ", e.what());
    }
}

expected<std::string, std::string> read_name(const YAML::Node& y) {
    if (!y["name"] || (!y["name"].IsScalar())) { return unexpected{"need /name"}; }
    auto name_str = y["name"].as<std::string>();
    return name_str;
}

bool name_is_semver(const Path& p) {
    return is_semver(p.filename());
}

// 发送post请求，成功则返回res->body，j["result"] == "succcess"表示目标机器执行动作成功
std::optional<std::string> send_post_request(
    const std::string& url, const std::string& endpoint, const nlohmann::json& j
) {
    try {
        const std::string url_ = "http://" + url + ":8080";
        httplib::Client cli(url_);
        cli.set_connection_timeout(5);
        std::string body = j.dump();
        auto res = cli.Post(endpoint, body, "application/json");
        if (!res) {
            LOG(ERROR) << "send_post_request: " << url_ << endpoint << " error: " << res.error();
            return std::nullopt;
        }
        if (res->status == 200) { return res->body; }
        LOG(ERROR) << "send_post_request: " << url_ << endpoint << " error: " << res->status;
        return std::nullopt;
    }
    catch (const std::exception& e) {
        std::cerr << "Exception occurred: " << e.what() << std::endl;
        return std::nullopt;
    }
}

} // namespace

ResourceManager::ResourceManager()
    : framework_home{global_vars::home_path()}
    , framework_id{global_vars::framework_id()} {
    std::string host = global_vars::get_config<std::string>("/database/redis/host", "localhost");
    int port = global_vars::get_config<int>("/database/redis/port", 9090);
    redis.connect(host, port);
}

namespace {
std::optional<AbilityPackage> read_package(const Path& pkg_dir) {
    LOG(INFO) << "read package from " << pkg_dir;
    AbilityPackage pkg;
    auto pkg_desc = read_yaml_from_path(pkg_dir / "package.yaml");
    if (!pkg_desc) {
        LOG(WARNING) << pkg_dir << "doesn't have a package.yaml";
        return {};
    }
    auto name = read_name(*pkg_desc);
    if (!name) {
        LOG(ERROR) << "read name from " << pkg_dir << "failed:" << name.error();
        return {};
    }
    pkg.name = name.value();
    auto version = read_version(*pkg_desc);
    if (!version) {
        LOG(ERROR) << "read version from " << pkg_dir << "failed:" << version.error();
        return {};
    }
    pkg.path = pkg_dir;
    pkg.version = version.value();
    for (const auto& crd_entry : directory_iterator(pkg_dir / "crds")) {
        if (!is_regular_file(crd_entry)) { continue; }
        auto op_yaml = read_yaml_from_path(crd_entry);
        if (!op_yaml) { continue; }
        const auto& crd = *op_yaml;
        nlohmann::json crd_json = yaml_to_json(crd);

        auto name = get_name(crd);
        if (!name) {
            LOG(WARNING) << "invalid crd in " << crd_entry << ", " << name.error();
            continue;
        }
        auto kind = get_kind(crd);
        if (!kind) {
            LOG(WARNING) << "invalid crd in " << crd_entry << ", " << kind.error();
            continue;
        }
        auto version = read_version(crd);
        if (!version) {
            LOG(WARNING) << "invalid crd in " << crd_entry << ", " << version.error();
            continue;
        }
        auto packageName = get_crd_packageName(crd);
        if (!packageName) {
            LOG(WARNING) << "invalid crd in " << crd_entry << ", " << packageName.error();
            continue;
        }
        uuids::uuid id = make_uuid(
            packageName.value(), to_string(version.value()), name.value(), kind.value()
        );
        try {
            if (is_ability(*kind)) {
                crd_json["id"] = id;
                AbilityCRD crd = crd_json;
                auto [it, emplaced] = pkg.abilities.emplace(id, crd);
                if (emplaced) { LOG(INFO) << "add new ability resource " << *name; }
                else { VLOG(1) << "ability resource " << *name << " already exists"; }
            }
            else {
                crd_json["id"] = id;
                DeviceCRD crd = crd_json;
                auto [it, emplaced] = pkg.devices.emplace(id, *name);
                if (emplaced) { LOG(INFO) << "add new device resource " << *name; }
                else { VLOG(1) << "deivce resource " << *name << " already exists"; }
            }
        }
        catch (std::exception& e) {
            LOG(ERROR) << "read package " << crd_entry << " failed: " << e.what();
            return {};
        }
    }
    return pkg;
}

nlohmann::json extract_basic(const AbilityCR& cr) {
    nlohmann::json res = cr;
    res.erase("runInfo");
    res.erase("sharers");
    res.erase("owner");
    return res;
}

} // namespace
// 注意,在g++10,directory_iterator 还不能直接进行range操作
// 为了兼容,先一步一步来
generator<AbilityPackage> recursively_search_packages(const std::filesystem::path& start_path) {
    for (const auto& pkg_name_entry : directory_iterator(start_path)) {
        if (!is_directory(pkg_name_entry)) { continue; }
        for (const auto& v_entry : directory_iterator(pkg_name_entry)) {
            if (!is_directory(v_entry)) { continue; }
            if (!name_is_semver(v_entry)) { continue; }
            if (!is_package(v_entry)) {
                LOG(INFO) << v_entry << " does not seem like a package, skip it";
                continue;
            }
            auto pkg = read_package(v_entry);
            if (pkg.has_value()) { co_yield *pkg; }
        }
    }
}

void ResourceManager::add_ability_cr(const AbilityCR& cr) {
    // 框架只负责写basic和runInfo,status由能力写入,intent由用户或控制器写入
    nlohmann::json cr_basic = extract_basic(cr);
    redis.set("/ability/" + to_string(cr.id) + "/basic", cr_basic.dump());
    // 如果cr的runInfo不为空，则写入runInfo
    if (cr.runInfo && !redis.judge_key_exist("/ability/" + to_string(cr.id) + "/runInfo")) {
        nlohmann::json cr_runInfo = cr.runInfo.value();
        redis.set("/ability/" + to_string(cr.id) + "/runInfo", cr_runInfo.dump());
    }
    // 如果cr的runInfo为空，则写入默认值
    else if (!redis.judge_key_exist("/ability/" + to_string(cr.id) + "/runInfo")) {
        nlohmann::json cr_runInfo
            = {{"lastConnect", 0}, {"lastUpdate", 0}, {"lifecycleState", "Inactive"}};
        redis.set("/ability/" + to_string(cr.id) + "/runInfo", cr_runInfo.dump());
    }
    nlohmann::json cr_sharers;
    for (const auto& pair : cr.sharers) {
        cr_sharers[to_string(pair.first)] = pair.second;
    }
    if (!redis.judge_key_exist("/ability/" + to_string(cr.id) + "/sharers"))
        redis.set("/ability/" + to_string(cr.id) + "/sharers", cr_sharers.dump());
    nlohmann::json cr_owner;
    if (!cr.owner.position.empty()) cr_owner = cr.owner;
    if (!redis.judge_key_exist("/ability/" + to_string(cr.id) + "/owner"))
        redis.set("/ability/" + to_string(cr.id) + "/owner", cr_owner.dump());
}

void ResourceManager::add_device_cr(const DeviceCR& cr) {
    nlohmann::json cr_json = cr;
    redis.set("/device/" + to_string(cr.id) + "/basic", cr_json.dump());
    if (!redis.judge_key_exist("/device/" + to_string(cr.id) + "/sharers"))
        redis.set("/device/" + to_string(cr.id) + "/sharers", "");
    if (!redis.judge_key_exist("/device/" + to_string(cr.id) + "/owner"))
        redis.set("/device/" + to_string(cr.id) + "/owner", "");
}

expected<void, std::string> ResourceManager::add_ability_crd(
    const uuids::uuid& id, const AbilityCRD& crd
) {
    std::lock_guard _lk(m);
    auto res = ability_crds.insert({id, crd});
    if (!res.second) {
        LOG(ERROR) << "add ability crd: " << crd.metadata.name << ", error,the crd of id "
                   << to_string(id) << " already exists";
        return unexpected("add ability crd: " + crd.metadata.name + ", error");
    }
    return {};
}

expected<void, std::string> ResourceManager::add_device_crd(
    const uuids::uuid& id, const DeviceCRD& crd
) {
    std::lock_guard _lk(m);
    auto res = device_crds.insert({id, crd});
    if (!res.second) {
        LOG(ERROR) << "add device crd: " << crd.metadata.name << ", error";
        return unexpected("add device crd: " + crd.metadata.name + ", error");
    }
    return {};
}

void ResourceManager::remove_ability_cr(ID id) {
    redis.remove("/ability/" + to_string(id) + "/basic");
    redis.remove("/ability/" + to_string(id) + "/runInfo");
    redis.remove("/ability/" + to_string(id) + "/sharers");
    redis.remove("/ability/" + to_string(id) + "/owner");
    redis.remove("/ability/" + to_string(id) + "/status");
    redis.remove("/ability/" + to_string(id) + "/intent");
}

void ResourceManager::remove_device_cr(ID id) {
    redis.remove("/device/" + to_string(id) + "/basic");
    redis.remove("/device/" + to_string(id) + "/sharers");
    redis.remove("/device/" + to_string(id) + "/owner");
}

void ResourceManager::remove_ability_crd(ID id) {
    std::lock_guard _lk(m);
    ability_crds.erase(id);
}

void ResourceManager::remove_device_crd(ID id) {
    std::lock_guard _lk(m);
    device_crds.erase(id);
}

// 为组合能力和抽象能力添加子能力 cr 以及子能力入口
expected<void, std::string> ResourceManager::add_subabilities() {
    for (auto& ability : compose_abstract_abilities) {
        ability.subabilities.clear();
        for (const auto& it : ability.spec->subabilities) {
            uuids::uuid id
                = make_uuid(it->package, to_string(it->version), it->abilityName, "AtomAbility");
            nlohmann::json json_cr;
            json_cr["spec"] = *it;
            json_cr["kind"] = "AtomAbility";
            json_cr["metadata"]["name"] = it->abilityName;

            AbilityCR::SubAbilityEntry sub{id, it->position};
            ability.subabilities.emplace_back(sub);
            json_cr["id"] = to_string(id);
            json_cr["metadata"]["labels"]["fwk.io/onNode/id"] = get_framework_id();
            json_cr["metadata"]["labels"]["fwk.io/onNode/name"]
                = global_vars::get_config<std::string>("/framework_name");
            json_cr["tag"]["source"] = ability.kind;
            json_cr["tag"]["parent"] = ability.metadata.name;
            if (json_cr["spec"].contains("status")) {
                json_cr["status"] = json_cr["spec"]["status"];
                json_cr["spec"].erase("status");
            }
            json_cr["runInfo"]["lifecycleState"] = "Inactive";
            json_cr["runInfo"]["lastUpdate"] = 0;
            json_cr["runInfo"]["lastConnect"] = 0;
            AbilityCR cr = json_cr;
            if (is_local_cr(it->position)) {
                abilities.insert(id);
                add_ability_cr(cr);
            }
            else {
                auto res
                    = send_post_request(it->position, "/api/resourcemgr/add_abilityCr", json_cr);
                if (!res.has_value()) { return unexpected("post error"); }
                nlohmann::json json_res = nlohmann::json::parse(res.value());
                if (json_res["result"] == "success") { return {}; }
                return unexpected("remote add subabilities error");
            }
        }
        nlohmann::json cr_basic = extract_basic(ability);
        redis.set("/ability/" + to_string(ability.id) + "/basic", cr_basic.dump());
    }
    return {};
}

namespace {
std::optional<DeviceCR> find_device(
    const std::string& deviceName,
    const std::string& deviceInstance_name,
    const std::vector<DeviceCR>& crs
) {
    for (const auto& cr : crs) {
        if (cr.kind == deviceName && cr.metadata.name == deviceInstance_name) return cr;
    }
    return std::nullopt;
}
} // namespace

// 为能力添加设备入口
expected<void, std::string> ResourceManager::add_device_entry() {
    auto ability_crs = get_local_ability_crs();
    auto device_crs = get_all_device_cr();
    for (auto& cr : ability_crs) {
        if (cr.spec->devices.empty()) continue;
        cr.devices.clear();
        for (const auto& it : cr.spec->devices) {
            auto device = find_device(it.deviceName, it.instanceName, device_crs);
            if (device) {
                AbilityCR::DeviceEntry sub{device.value().id, device.value().spec.position};
                cr.devices.emplace_back(sub);
            }
        }
        nlohmann::json cr_basic = extract_basic(cr);
        redis.set("/ability/" + to_string(cr.id) + "/basic", cr_basic.dump());
    }
    return {};
}

std::optional<uuids::uuid> ResourceManager::find_cr_parent(uuids::uuid instance_id) {
    std::vector<AbilityCR> ability_instances = get_all_ability_cr();
    for (const auto& cr : ability_instances) {
        bool is_parent
            = std::any_of(cr.subabilities.begin(), cr.subabilities.end(), [&](const auto& entry) {
                  return entry.id == instance_id;
              });
        if (is_parent) { return cr.id; }
    }
    return {};
}

bool ResourceManager::judge_ability_exist(const uuids::uuid& abilityInstance_id) const {
    return redis.judge_key_exist("/ability/" + to_string(abilityInstance_id) + "/basic");
}

bool ResourceManager::judge_device_exist(const uuids::uuid& deviceInstance_id) const {
    return redis.judge_key_exist("/device/" + to_string(deviceInstance_id) + "/basic");
}

std::optional<AbilityCR> ResourceManager::get_ability_cr(ID abilityInstance_id) const {
    if (!judge_ability_exist(abilityInstance_id)) { return {}; }
    std::string cr_basic = redis.get("/ability/" + to_string(abilityInstance_id) + "/basic");
    std::string cr_sharers = redis.get("/ability/" + to_string(abilityInstance_id) + "/sharers");
    std::string cr_owner = redis.get("/ability/" + to_string(abilityInstance_id) + "/owner");
    std::string cr_runInfo = redis.get("/ability/" + to_string(abilityInstance_id) + "/runInfo");
    std::string cr_status = redis.get("/ability/" + to_string(abilityInstance_id) + "/status");
    std::string cr_intent = redis.get("/ability/" + to_string(abilityInstance_id) + "/intent");
    nlohmann::json cr;
    try {
        cr = nlohmann::json::parse(cr_basic);
        cr["sharers"] = nlohmann::json::object();
        cr["owner"] = nlohmann::json::object();
        cr["runInfo"] = nlohmann::json::object();
        if (!cr_sharers.empty()) { cr["sharers"] = nlohmann::json::parse(cr_sharers); }
        if (!cr_owner.empty()) { cr["owner"] = nlohmann::json::parse(cr_owner); }
        if (!cr_runInfo.empty()) { cr["runInfo"] = nlohmann::json::parse(cr_runInfo); }
        if (!cr_status.empty()) {
            cr["status"] = nlohmann::json::object();
            nlohmann::json status_json = nlohmann::json::parse(cr_status);
            nlohmann::json intent_json;
            if (!cr_intent.empty()) intent_json = nlohmann::json::parse(cr_intent);
            for (auto& [key, value] : status_json.items()) {
                if (intent_json.contains(key)) {
                    cr["status"][key] = {{"value", value}, {"intent", intent_json[key]}};
                }
                else { cr["status"][key] = {{"value", value}}; }
            }
        }
    }
    catch (const std::exception& e) {
        LOG(ERROR) << "Error parsing JSON: " << e.what();
    }
    if (cr.empty()) return std::nullopt;
    AbilityCR res = cr;
    return res;
}

std::optional<DeviceCR> ResourceManager::get_device_cr(ID deviceInstance_id) {
    if (judge_device_exist(deviceInstance_id)) {
        std::string cr_basic = redis.get("/device/" + to_string(deviceInstance_id) + "/basic");
        std::string cr_sharers = redis.get("/device/" + to_string(deviceInstance_id) + "/sharers");
        std::string cr_owner = redis.get("/device/" + to_string(deviceInstance_id) + "/owner");
        nlohmann::json cr;
        try {
            cr = nlohmann::json::parse(cr_basic);
            cr["sharers"] = nlohmann::json::object();
            cr["owner"] = nlohmann::json::object();
            if (!cr_sharers.empty()) { cr["sharers"] = nlohmann::json::parse(cr_sharers); }
            if (!cr_owner.empty()) { cr["owner"] = nlohmann::json::parse(cr_owner); }
        }
        catch (const std::exception& e) {
            LOG(ERROR) << "Error parsing JSON: " << e.what();
        }
        if (cr.empty()) return std::nullopt;
        DeviceCR res = cr;
        return res;
    }
    return std::nullopt;
}

std::vector<AbilityCR> ResourceManager::get_all_ability_cr() {
    std::vector<AbilityCR> res;
    std::set<uuids::uuid> abilities_id = redis.get_all_ability_id();
    for (const auto& id : abilities_id) {
        auto cr = get_ability_cr(id);
        res.emplace_back(*cr);
    }
    return res;
}

std::vector<AbilityCR> ResourceManager::get_local_ability_crs() {
    std::vector<AbilityCR> res;
    for (const auto& id : abilities) {
        auto cr = get_ability_cr(id);
        res.emplace_back(*cr);
    }
    return res;
}

std::vector<DeviceCR> ResourceManager::get_all_device_cr() {
    std::vector<DeviceCR> res;
    std::set<uuids::uuid> devices_id = redis.get_all_device_id();
    for (const auto& id : devices_id) {
        auto cr = get_device_cr(id);
        res.emplace_back(*cr);
    }
    return res;
}

std::vector<DeviceCR> ResourceManager::get_local_device_crs() {
    std::vector<DeviceCR> res;
    for (const auto& id : devices) {
        auto cr = get_device_cr(id);
        res.emplace_back(*cr);
    }
    return res;
}

void ResourceManager::clear() {
    for (const auto& id : abilities) {
        remove_ability_cr(id);
    }
    for (const auto& id : devices) {
        remove_device_cr(id);
    }
    redis.remove("/framework/" + to_string(framework_id) + "/abilities");
    redis.remove("/framework/" + to_string(framework_id) + "/devices");
    remove_framework_id_from_redis();
}

std::optional<AbilityCRD> ResourceManager::get_ability_crd(const uuids::uuid& ability_id) const {
    std::lock_guard _lk(m);
    auto it = ability_crds.find(ability_id);
    if (it != ability_crds.end()) { return it->second; }
    return std::nullopt;
}

std::optional<DeviceCRD> ResourceManager::get_device_crd(const uuids::uuid& device_id) const {
    std::lock_guard _lk(m);
    auto it = device_crds.find(device_id);
    if (it != device_crds.end()) { return it->second; }
    return std::nullopt;
}

std::optional<AbilityCRD> ResourceManager::get_ability_crd_by_name(
    std::string_view crd_name
) const {
    std::lock_guard _lk(m);
    for (auto& [id, crd] : ability_crds) {
        if (crd.metadata.name == crd_name) { return crd; }
    }
    return std::nullopt;
}

std::optional<DeviceCRD> ResourceManager::get_device_crd_by_name(std::string_view crd_name) const {
    std::lock_guard _lk(m);
    for (auto& [id, crd] : device_crds) {
        if (crd.metadata.name == crd_name) { return crd; }
    }
    return std::nullopt;
}
namespace {
std::variant<std::monostate, AbilityCR, DeviceCR> read_cr_from_yaml(
    const ResourceManager& mgr, const std::filesystem::path& filepath, const YAML::Node& cr_yaml
) {
    auto name = get_name(cr_yaml);
    if (!name) {
        LOG(WARNING) << "invalid cr in " << filepath << ", " << name.error();
        return {};
    }
    auto kind = get_kind(cr_yaml);
    if (!kind) {
        LOG(WARNING) << "invalid cr in " << filepath << ", " << kind.error();
        return {};
    }
    if (is_ability(*kind)) {
        auto packageName = get_cr_packageName(cr_yaml);
        if (!packageName) {
            LOG(WARNING) << "invalid ability cr in " << filepath << ", " << packageName.error();
            return {};
        }
        auto version = get_cr_version(cr_yaml);
        if (!version) {
            LOG(WARNING) << "invalid ability cr in " << filepath << ", " << version.error();
            return {};
        }
        uuids::uuid id = make_uuid(
            packageName.value(), to_string(version.value()), name.value(), kind.value()
        );
        nlohmann::json json_node = yaml_to_json(cr_yaml);
        json_node["id"] = id;
        json_node["tag"]["source"] = "file";
        json_node["tag"]["parent"] = "file";
        json_node["metadata"]["labels"]["fwk.io/onNode/id"] = mgr.get_framework_id();
        json_node["metadata"]["labels"]["fwk.io/onNode/name"]
            = global_vars::get_config<std::string>("/framework_name");
        json_node["runInfo"]["lifecycleState"] = "Inactive";
        json_node["runInfo"]["lastUpdate"] = 0;
        json_node["runInfo"]["lastConnect"] = 0;
        AbilityCR cr = json_node;
        auto val_res = mgr.check_ability_cr_validity(cr);
        if (!val_res) {
            LOG(ERROR) << "ability cr: " << cr.metadata.name << " is invalid: " << val_res.error();
            return {};
        }
        return cr;
    }
    // 是设备CR
    auto packageName = get_crd_packageName(cr_yaml);
    if (!packageName) {
        LOG(WARNING) << "invalid device cr in " << filepath << ", " << packageName.error();
        return {};
    }
    auto version = read_version(cr_yaml);
    if (!version) {
        LOG(WARNING) << "invalid device cr in " << filepath << ", " << version.error();
        return {};
    }
    uuids::uuid id
        = make_uuid(packageName.value(), to_string(version.value()), name.value(), kind.value());
    nlohmann::json json_node = yaml_to_json(cr_yaml);
    json_node["id"] = id;
    json_node["metadata"]["labels"]["fwk.io/onNode/id"] = mgr.get_framework_id();
    json_node["metadata"]["labels"]["fwk.io/onNode/name"]
        = global_vars::get_config<std::string>("/framework_name");
    DeviceCR cr = json_node;
    auto val_res = mgr.check_device_cr_validity(cr);
    if (!val_res) {
        LOG(ERROR) << "device cr: " << cr.metadata.name << " is invalid: " << val_res.error();
        return {};
    }
    LOG(INFO) << "valid device cr: " << cr.metadata.name;
    return cr;
}

} // namespace

void ResourceManager::read_crs_into_redis(const std::filesystem::path& path_crs) {
    std::set<uuids::uuid> abilities_tmp = abilities;
    std::set<uuids::uuid> devices_tmp = devices;
    abilities.clear();
    devices.clear();
    compose_abstract_abilities.clear();
    for (const auto& entry : std::filesystem::directory_iterator(path_crs)) {
        if (!is_regular_file(entry)) { continue; }
        auto op_yaml = read_yaml_from_path(entry);
        if (!op_yaml) { continue; }
        const auto& cr_yaml = *op_yaml;
        auto maybe_cr = read_cr_from_yaml(*this, entry, cr_yaml);
        if (auto ability = std::get_if<AbilityCR>(&maybe_cr)) {
            abilities.insert(ability->id);
            add_ability_cr(*ability);
            if (ability->kind == "ComposeAbility" || ability->kind == "AbstractAbility") {
                compose_abstract_abilities.emplace_back(*ability);
            }
        }
        else if (auto device = std::get_if<DeviceCR>(&maybe_cr)) {
            devices.insert(device->id);
            add_device_cr(*device);
        }
        else {
            LOG(ERROR) << "Failed to parse YAML: entry=" << entry << ", cr_yaml is:\n" << cr_yaml;
        }
    }

    // 将post_cr_abilities中的能力id添加到abilities中，否侧框架退出后，这些能力不会从redis中删除
    for (const auto& it : post_cr_abilities) {
        abilities.insert(it);
        // LOG(ERROR) << "add ability: " << to_string(it);
    }

    add_subabilities();
    set_ids_to_redis();
    set_framework_id_to_redis();
    add_device_entry();
    // 删除移除的cr
    for (const auto& it : abilities_tmp) {
        if (abilities.find(it) == abilities.end()) remove_ability_cr(it);
    }
    for (const auto& it : devices_tmp) {
        if (devices.find(it) == devices.end()) remove_device_cr(it);
    }
}

expected<void, std::string> ResourceManager::read_cr_in_framework_cr_dir(
    const std::filesystem::path& path
) {
    if (!std::filesystem::exists(path)) {
        LOG(ERROR) << path << "does not exists";
        return unexpected{"path does not exists"};
    }
    if (!std::filesystem::is_directory(path)) {
        LOG(ERROR) << path << "is not a directory";
        return unexpected{"path is not a directory"};
    }
    read_crs_into_redis(path);
    return {};
}

expected<void, std::string> ResourceManager::check_local_ability_cr_validity(
    const AbilityCR& cr
) const {
    return get_ability_crd_path(cr)
        .and_then(read_yaml_from_path)
        .transform(yaml_to_json)
        .and_then([cr](const nlohmann::json& crd_json) {
            return validate_with_expanded_crd(cr, crd_json);
        });
}

namespace {
expected<void, std::string> check_remote_ability_cr_validity(const AbilityCR& cr) {
    // 发送post请求
    nlohmann::json payload = cr;
    auto res = send_post_request(
        cr.spec->position, "/api/resourcemgr/check_ability_cr_validity", payload
    );
    if (!res.has_value()) { return unexpected("post error"); }
    nlohmann::json json_res = nlohmann::json::parse(res.value());
    if (json_res.value("result", "") == "success") { return {}; }
    return unexpected("remote check cr validity error");
}
} // namespace

expected<void, std::string> ResourceManager::check_ability_cr_validity(const AbilityCR& cr) const {
    CHECK_NOTNULL(cr.spec);
    if (cr.spec->position.empty() || is_local_cr(cr.spec->position)) {
        return check_local_ability_cr_validity(cr);
    }
    return check_remote_ability_cr_validity(cr);
}

namespace {
expected<void, std::string> check_remote_device_cr_validity(const DeviceCR& cr) {
    // 发送post请求
    nlohmann::json payload = cr;
    auto res
        = send_post_request(cr.spec.position, "/api/resourcemgr/check_device_cr_validity", payload);
    if (!res.has_value()) { return unexpected("post error"); }
    nlohmann::json json_res = nlohmann::json::parse(res.value());
    if (json_res["result"] == "success") { return {}; }
    return unexpected("remote check cr validity error");
}

expected<std::filesystem::path, ErrorMsg> get_device_crd_path(const DeviceCR& cr) {
    std::filesystem::path crd_path = global_vars::home_path() / "packages" / cr.package
                                   / to_string(cr.version) / "crds" / (cr.kind + ".crd.yaml");
    if (!exists(crd_path)) {
        LOG(ERROR) << "device: " << cr.metadata.name << " is not supported";
        return unexpected("device: " + cr.metadata.name + " is not supported");
    }

    return crd_path;
}
} // namespace

expected<void, std::string> ResourceManager::check_local_device_cr_validity(
    const DeviceCR& cr
) const {
    using namespace nlohmann;
    return get_device_crd_path(cr)
        .and_then(read_yaml_from_path)
        .transform(yaml_to_json)
        .and_then([&cr](const json& crd_schema) {
            json cr_json = cr;
            return validate_to_expected(cr_json, crd_schema);
        });
}

expected<void, std::string> ResourceManager::check_device_cr_validity(const DeviceCR& cr) const {
    if (cr.spec.position.empty() || is_local_cr(cr.spec.position)) {
        return check_local_device_cr_validity(cr);
    }
    return check_remote_device_cr_validity(cr);
}

void ResourceManager::show() const {}

template <typename T>
T decay_copy(T&& x) {
    return std::forward<T>(x);
}

void ResourceManager::update() {
    LOG(INFO) << "ResourceManager::update()";
    std::lock_guard _lk(m);
    auto packages_path = framework_home / "packages";
    packages.clear();
    ability_crds.clear();
    device_crds.clear();
    for (auto&& pkg : recursively_search_packages(packages_path)) {
        // 太长了,怕刷屏,先去掉
        // LOG(INFO) << "read package " << pkg.name << ", version=" << pkg.version
        //           << ", containing abilities[" << intercalate(", ", pkg.abilities) << "], "
        //           << "devices:[" << intercalate(", ", pkg.devices) << "], ";
        packages.push_back(pkg);
        ability_crds.merge(decay_copy(pkg.abilities));
        device_crds.merge(decay_copy(pkg.devices));
    }
    read_cr_in_framework_cr_dir(global_vars::home_path() / "crs");
    // 怕刷屏,先去掉
    // show();

    auto_start_ability();
}

template <typename T, typename F>
auto operator>>=(std::optional<T>&& op, F&& f) {
    if (op.has_value()) { return std::invoke(std::forward<F>(f), std::move(op).value()); }
    return std::nullopt;
}

void ResourceManager::set_ids_to_redis() {
    nlohmann::json json_abilities = nlohmann::json::array();
    for (const auto& id : abilities) {
        json_abilities.push_back(to_string(id));
    }
    nlohmann::json json_devices = nlohmann::json::array();
    for (const auto& id : devices) {
        json_devices.push_back(to_string(id));
    }
    redis.set("/framework/" + to_string(framework_id) + "/abilities", json_abilities.dump());
    redis.set("/framework/" + to_string(framework_id) + "/devices", json_devices.dump());
}

void ResourceManager::set_framework_id_to_redis() {
    std::set<uuids::uuid> frameworks;
    if (!redis.judge_key_exist("/frameworks")) redis.set("/frameworks", "");
    std::string frameworks_str = redis.get("/frameworks");
    std::istringstream ss(frameworks_str);
    std::string uuid_str;
    while (std::getline(ss, uuid_str, ',')) {
        auto id = uuids::uuid::from_string(uuid_str);
        frameworks.insert(*id);
    }
    frameworks.insert(framework_id);
    std::string store_value;
    for (const auto& id : frameworks) {
        if (!store_value.empty()) { store_value += ","; }
        store_value += to_string(id);
    }
    redis.set("/frameworks", store_value);
}

void ResourceManager::remove_framework_id_from_redis() {
    std::set<uuids::uuid> frameworks;
    if (!redis.judge_key_exist("/frameworks")) return;
    std::string frameworks_str = redis.get("/frameworks");
    std::istringstream ss(frameworks_str);
    std::string uuid_str;
    while (std::getline(ss, uuid_str, ',')) {
        auto id = uuids::uuid::from_string(uuid_str);
        frameworks.insert(*id);
    }
    frameworks.erase(framework_id);
    std::string store_value;
    for (const auto& id : frameworks) {
        if (!store_value.empty()) { store_value += ","; }
        store_value += to_string(id);
    }
    redis.set("/frameworks", store_value);
}

std::unordered_map<uuids::uuid, std::string> ResourceManager::get_ability_sharers(
    const uuids::uuid& abilityInstance_id
) {
    std::unordered_map<uuids::uuid, std::string> res;
    if (!judge_ability_exist(abilityInstance_id)) return res;
    std::string sharers_str = redis.get("/ability/" + to_string(abilityInstance_id) + "/sharers");
    if (sharers_str.empty()) return res;
    nlohmann::json sharers_json = nlohmann::json::parse(sharers_str);
    for (auto& [uuid_str, position] : sharers_json.items()) {
        auto id = uuids::uuid::from_string(uuid_str);
        res[*id] = position;
    }
    return res;
}

std::unordered_map<uuids::uuid, std::string> ResourceManager::get_device_sharers(
    const uuids::uuid& deviceInstance_id
) {
    std::unordered_map<uuids::uuid, std::string> res;
    if (!judge_device_exist(deviceInstance_id)) return res;
    std::string sharers_str = redis.get("/device/" + to_string(deviceInstance_id) + "/sharers");
    if (sharers_str.empty()) return res;
    nlohmann::json sharers_json = nlohmann::json::parse(sharers_str);
    for (auto& [uuid_str, position] : sharers_json.items()) {
        auto id = uuids::uuid::from_string(uuid_str);
        res[*id] = position;
    }
    return res;
}

std::pair<uuids::uuid, std::string> ResourceManager::get_ability_owner(
    const uuids::uuid& abilityInstance_id
) {
    std::pair<uuids::uuid, std::string> res;
    if (!judge_ability_exist(abilityInstance_id)) return res;
    std::string owner_str = redis.get("/ability/" + to_string(abilityInstance_id) + "/owner");
    if (owner_str.empty()) return res;
    nlohmann::json owner_json = nlohmann::json::parse(owner_str);
    std::string id_str = owner_json.at("abilityInstanceId");
    auto id = uuids::uuid::from_string(id_str);
    res.first = *id;
    res.second = owner_json.at("position");
    return res;
}

std::pair<uuids::uuid, std::string> ResourceManager::get_device_owner(
    const uuids::uuid& deviceInstance_id
) {
    std::pair<uuids::uuid, std::string> res;
    if (!judge_device_exist(deviceInstance_id)) return res;
    std::string owner_str = redis.get("/device/" + to_string(deviceInstance_id) + "/owner");
    if (owner_str.empty()) return res;
    nlohmann::json owner_json = nlohmann::json::parse(owner_str);
    std::string id_str = owner_json.at("abilityInstanceId");
    auto id = uuids::uuid::from_string(id_str);
    res.first = *id;
    res.second = owner_json.at("position");
    return res;
}

bool ResourceManager::add_ability_sharers(
    const uuids::uuid& id, const uuids::uuid& abilityInstance_id, const std::string& position
) {
    std::unordered_map<uuids::uuid, std::string> sharers = get_ability_sharers(id);
    sharers.insert({abilityInstance_id, position});
    nlohmann::json sharers_json;
    for (const auto& [id, position] : sharers) {
        sharers_json[to_string(id)] = position;
    }
    redis.set("/ability/" + to_string(id) + "/sharers", sharers_json.dump());
    return true;
}

bool ResourceManager::add_device_sharers(
    const uuids::uuid& id, const uuids::uuid& deviceInstance_id, const std::string& position
) {
    std::unordered_map<uuids::uuid, std::string> sharers = get_device_sharers(id);
    sharers.insert({deviceInstance_id, position});
    nlohmann::json sharers_json;
    for (const auto& [id, position] : sharers) {
        sharers_json[to_string(id)] = position;
    }
    redis.set("/device/" + to_string(id) + "/sharers", sharers_json.dump());
    return true;
}

bool ResourceManager::add_ability_owner(
    const uuids::uuid& id, const uuids::uuid& abilityInstance_id, const std::string& position
) {
    std::pair<uuids::uuid, std::string> owner = get_ability_owner(id);
    if (!owner.second.empty()) return false;
    nlohmann::json owner_json
        = {{"abilityInstanceId", to_string(abilityInstance_id)}, {"position", position}};
    redis.set("/ability/" + to_string(id) + "/owner", owner_json.dump());
    return true;
}

bool ResourceManager::add_device_owner(
    const uuids::uuid& id, const uuids::uuid& deviceInstance_id, const std::string& position
) {
    std::pair<uuids::uuid, std::string> owner = get_device_owner(id);
    if (!owner.second.empty()) return false;
    nlohmann::json owner_json
        = {{"deviceInstanceId", to_string(deviceInstance_id)}, {"position", position}};
    redis.set("/device/" + to_string(id) + "/owner", owner_json.dump());
    return true;
}

bool ResourceManager::remove_ability_sharer(
    const uuids::uuid& id, const uuids::uuid& abilityInstance_id
) {
    std::unordered_map<uuids::uuid, std::string> sharers = get_ability_sharers(id);
    if (sharers.find(abilityInstance_id) == sharers.end()) return false;
    sharers.erase(abilityInstance_id);
    nlohmann::json sharers_json;
    for (const auto& [id, position] : sharers) {
        sharers_json[to_string(id)] = position;
    }
    redis.set("/ability/" + to_string(id) + "/sharers", sharers_json.dump());
    return true;
}

bool ResourceManager::remove_device_sharer(
    const uuids::uuid& id, const uuids::uuid& deviceInstance_id
) {
    std::unordered_map<uuids::uuid, std::string> sharers = get_device_sharers(id);
    if (sharers.find(deviceInstance_id) == sharers.end()) return false;
    sharers.erase(deviceInstance_id);
    nlohmann::json sharers_json;
    for (const auto& [id, position] : sharers) {
        sharers_json[to_string(id)] = position;
    }
    redis.set("/device/" + to_string(id) + "/sharers", sharers_json.dump());
    return true;
}

bool ResourceManager::remove_ability_owner(
    const uuids::uuid& id, const uuids::uuid& abilityInstance_id
) {
    std::pair<uuids::uuid, std::string> owner = get_ability_owner(id);
    if (owner.second.empty() || abilityInstance_id != owner.first) return false;
    redis.set("/ability/" + to_string(id) + "/owner", "");
    return true;
}

bool ResourceManager::remove_device_owner(
    const uuids::uuid& id, const uuids::uuid& deviceInstance_id
) {
    std::pair<uuids::uuid, std::string> owner = get_device_owner(id);
    if (owner.second.empty() || deviceInstance_id != owner.first) return false;
    redis.set("/device/" + to_string(id) + "/owner", "");
    return true;
}

namespace {
expected<void, std::string> send_http_occupy_request(
    const std::string position,
    uuids::uuid occupy_ability_id,
    std::string occupy_ability_position,
    uuids::uuid occupied_ability_id,
    OwnershipMode mode
) {
    nlohmann::json payload;
    payload["occupy_ability_id"] = occupy_ability_id;
    payload["occupy_ability_position"] = occupy_ability_position;
    payload["occupied_ability_id"] = occupied_ability_id;
    payload["OwnershipMode"] = mode;
    auto res = send_post_request(position, "/api/resourcemgr/occupy_ability", payload);
    if (!res.has_value()) { return unexpected("post error"); }
    nlohmann::json json_res = nlohmann::json::parse(res.value());
    if (json_res["result"] == "success") { return {}; }
    return unexpected("remote occupy ability error");
}
} // namespace

expected<void, std::string> ResourceManager::occupy_ability(
    uuids::uuid occupy_ability_id,
    std::string position,
    uuids::uuid occupied_ability_id,
    OwnershipMode mode
) {
    if (!judge_ability_exist(occupied_ability_id))
        return unexpected{"can't occupy an ability that does not exist"};
    auto cr_res = get_ability_cr(occupied_ability_id);
    auto& cr = cr_res.value();
    if (!is_local_cr(cr.spec->position)) {
        return send_http_occupy_request(
            cr.spec->position, occupy_ability_id, position, occupied_ability_id, mode
        );
    }
    // 是本地能力
    auto it = get_ability_owner(occupied_ability_id);
    if (!it.second.empty() && mode == OwnershipMode::shared) {
        return unexpected{"can't add sharers to unique object"};
    }
    if (mode == OwnershipMode::shared) {
        add_ability_sharers(occupied_ability_id, occupy_ability_id, position);
    }
    else {
        if (!add_ability_owner(occupied_ability_id, occupy_ability_id, position))
            return unexpected{"can't add owner to unique object"};
    }
    return {};
}

expected<void, std::string> ResourceManager::occupy_device(
    uuids::uuid occupy_device_id,
    std::string position,
    uuids::uuid occupied_device_id,
    OwnershipMode mode
) {
    if (!judge_device_exist(occupied_device_id))
        return unexpected{"can't occupy a device that does not exist"};
    auto cr_res = get_device_cr(occupied_device_id);
    auto& cr = cr_res.value();
    if (is_local_cr(cr.spec.position)) {
        auto it = get_device_owner(occupied_device_id);
        if (!it.second.empty() && mode == OwnershipMode::shared) {
            return unexpected{"can't add sharers to unique object"};
        }
        if (mode == OwnershipMode::shared) {
            add_device_sharers(occupied_device_id, occupy_device_id, position);
        }
        else {
            if (!add_device_owner(occupied_device_id, occupy_device_id, position))
                return unexpected{"can't add owner to unique object"};
        }
        return {};
    }
    // 对于远程设备,向对应框架发送请求
    nlohmann::json payload;
    payload["occupy_device_id"] = occupy_device_id;
    payload["occupy_device_position"] = position;
    payload["occupied_device_id"] = occupied_device_id;
    payload["OwnershipMode"] = mode;
    auto res = send_post_request(cr.spec.position, "/api/resourcemgr/occupy_device", payload);
    if (!res.has_value()) { return unexpected("post error"); }
    nlohmann::json json_res = nlohmann::json::parse(res.value());
    if (json_res["result"] == "success") { return {}; }
    return unexpected("remote occupy device error");
}

bool ResourceManager::unoccupy_ability(
    uuids::uuid occupy_ability_id, uuids::uuid occupied_ability_id, OwnershipMode mode
) {
    if (!judge_ability_exist(occupied_ability_id)) return false;
    auto cr_res = get_ability_cr(occupied_ability_id);
    auto& cr = cr_res.value();
    if (is_local_cr(cr.spec->position)) {
        if (mode == OwnershipMode::shared)
            return remove_ability_sharer(occupied_ability_id, occupy_ability_id);
        else
            return remove_ability_owner(occupied_ability_id, occupy_ability_id);
    }
    // 是远程CR
    nlohmann::json payload;
    payload["occupy_ability_id"] = occupy_ability_id;
    payload["occupied_ability_id"] = occupied_ability_id;
    payload["mode"] = mode;
    auto res = send_post_request(cr.spec->position, "/api/resourcemgr/unoccupy_ability", payload);
    if (!res.has_value()) { return false; }
    nlohmann::json json_res = nlohmann::json::parse(res.value());
    return json_res["result"] == "success";
}

bool ResourceManager::unoccupy_device(
    uuids::uuid occupy_device_id, uuids::uuid occupied_device_id, OwnershipMode mode
) {
    if (!judge_device_exist(occupied_device_id)) { return false; }
    auto cr_res = get_device_cr(occupied_device_id);
    auto& cr = cr_res.value();
    if (is_local_cr(cr.spec.position)) {
        if (mode == OwnershipMode::shared)
            return remove_device_sharer(occupied_device_id, occupy_device_id);
        else
            return remove_device_owner(occupied_device_id, occupy_device_id);
    }
    nlohmann::json payload;
    payload["occupy_device_id"] = occupy_device_id;
    payload["occupied_device_id"] = occupied_device_id;
    payload["mode"] = mode;
    auto res = send_post_request(cr.spec.position, "/api/resourcemgr/unoccupy_device", payload);
    if (!res.has_value()) { return false; }
    nlohmann::json json_res = nlohmann::json::parse(res.value());
    return json_res["result"] == "success";
}

std::string ResourceManager::module_name() const {
    return "ResourceMgr";
}

expected<msg_params::AbilityStorageInfo, std::string> ResourceManager::find_ability_storage_info(
    uuids::uuid instance_id
) {
    auto it = get_ability_cr(instance_id);
    if (!it) return unexpected{"no storage info for ability " + to_string(instance_id)};

    const auto& abilityCR = *it;
    auto package_path = framework_home / "packages" / abilityCR.spec->package
                      / to_string(abilityCR.spec->version);
    auto bin_path = package_path / "bin";

    auto executable_path = bin_path / (abilityCR.spec->abilityName + ".ability");
    if (!exists(executable_path)) {
        return unexpected{"ability: " + to_string(instance_id) + " executable file not exists"};
    }
    auto controller_path = bin_path / (abilityCR.spec->abilityName + ".controller");

    return msg_params::AbilityStorageInfo{
        .package_path = package_path,
        .executable_path = executable_path.string(),
        .controller_path = exists(controller_path) ? controller_path.string() : ""
    };
}

std::optional<msg_params::AbilityClassInfo> ResourceManager::find_ability_id(
    ID abilityInstance_id
) {
    auto it = get_ability_cr(abilityInstance_id);
    if (!it) { return {}; }
    std::lock_guard _lk(m);
    for (const auto& [uuid, crd] : ability_crds) {
        if (crd.metadata.name == it->spec->abilityName && crd.packageName == it->spec->package
            && crd.version == it->spec->version) {
            return msg_params::AbilityClassInfo{
                .abilityId = uuid,
                .abilityPackageName = crd.packageName,
                .abilityVersion = crd.version.to_string()
            };
        }
    }
    return {};
}

void ResourceManager::on_event_heartbeat(const Heartbeat& hb) {
    std::set<uuids::uuid> cr_id = redis.get_all_ability_id();
    auto it = cr_id.find(hb.id);
    if (it == cr_id.end()) {
        LOG(WARNING) << "no cr found for abilty " << hb.id;
        return;
    }
    auto cr = get_ability_cr(hb.id).value();
    if (!cr.runInfo) { cr.runInfo.emplace(); }
    cr.runInfo->lifecycleState = hb.state;
    auto now = AbilityCR::RunInfo::Clock::now();
    cr.runInfo->lastUpdate = now;
    if (hb.state == LifecycleState::Running) { cr.runInfo->lastConnect = now; }
}

bool ResourceManager::is_ability_cr_occupied(ID instance_id) {
    auto it = get_ability_owner(instance_id);
    return !it.second.empty();
}

bool ResourceManager::is_device_cr_occupied(ID instance_id) {
    auto it = get_device_owner(instance_id);
    return !it.second.empty();
}

bool ResourceManager::is_cr_occupied(ID instance_id) {
    return is_ability_cr_occupied(instance_id) || is_device_cr_occupied(instance_id);
}

bool is_ability_running(uuids::uuid id) {
    scope_fail _p([id]() {
        LOG(WARNING) << "when checking whether ability " << id << " is running";
    });
    auto res = send_sync(
        make_message("ResourceMgr", "LifecycleMgr", "get_heartbeat/id", nlohmann::json(id))
    );
    if (!res) {
        LOG(ERROR) << "failed to send message to LifecycleMgr: " << res.error();
        return false;
    }
    if (!res->success()) {
        LOG(ERROR) << "error response: " << res->view();
        return false;
    }
    auto j = nlohmann::json::parse(res->view());
    if (j.is_null()) { return false; }
    Heartbeat hb = j.get<Heartbeat>();
    return is_active(hb.state);
};

TaskPtr ResourceManager::task_download_package(PackageSpec pkg_spec) {
    return tasks::atomic("download-package", [this, pkg_spec]() {
        auto res_download = store_mgr.download_package(pkg_spec);
        if (res_download.empty()) { throw std::runtime_error("download package failed"); }
        auto res_extract = store_mgr.extract_package(pkg_spec, res_download);
        if (!res_extract) { throw make_error("extract file failed: ", res_extract.error()); }
        update();
    });
}

void ResourceManager::auto_start_ability() {
    LOG(INFO) << "auto_start_ability";

    auto auto_start_one_ability = [&](ID id) {
        scope_fail _p([id]() { LOG(WARNING) << "when auto starting ability " << id; });
        std::string cr_str = redis.get("/ability/" + to_string(id) + "/basic");
        nlohmann::json cr_json = nlohmann::json::parse(cr_str);
        // 判断是否需要启动

        const bool need_autostart = cr_json.contains("spec")
                                 && cr_json.at("spec").contains("autoStart")
                                 && cr_json.at("spec").at("autoStart") == true;
        if (!need_autostart) {
            // 刷屏, 推荐改为VLOG
            VLOG(1) << "cr don't have autoStart，or autoStart is false";
            return;
        }
        // 判断能力是否在运行中
        if (is_ability_running(id)) {
            VLOG(1) << "ability is already running";
            return;
        }
        // 判断是否可以重试
        auto now = std::chrono::steady_clock::now();
        auto& rec = start_records[id];
        if (rec.retry_count >= 3) {
            LOG(WARNING) << "Ability " << to_string(id) << " reached max retry, skip";
            return;
        }
        if (rec.retry_count > 0 && now - rec.last_start < std::chrono::seconds(20)) {
            LOG(WARNING) << "Ability " << to_string(id) << " retry too soon, skip";
            return;
        }
        // 记录本次启动
        rec.last_start = now;
        rec.retry_count++;

        // 启动能力
        // 任务1：start能力
        auto task_1 = tasks::atomic("start-ability", [id]() {
            LifecycleRequest payload{.abilityInstanceId = id, .command = "start"};
            auto res = send_sync(
                make_message("ResourceMgr", "LifecycleMgr", "lifecycle_request", payload)
            );
            on_error(res, [](std::string_view err_msg) {
                LOG(ERROR) << "send lifecycle_request connect failed: " << err_msg;
            });
        });
        // 任务2:等待能力发送心跳
        auto task_2 = tasks::wait_once(
            "wait-heartbeat",
            [id]() {
                // 获取运行中的能力信息
                return is_ability_running(id);
            },
            std::chrono::seconds(15),
            [id]() { LOG(ERROR) << "wait ability heartbeat " << to_string(id) << " timeout "; }
        );
        // 任务3：connect能力
        auto task_3 = tasks::atomic("connect-ability", [id]() {
            LifecycleRequest payload{.abilityInstanceId = id, .command = "connect"};
            auto res = send_sync(
                make_message("ResourceMgr", "LifecycleMgr", "lifecycle_request", payload)
            );
            on_error(res, [](std::string_view err_msg) {
                LOG(ERROR) << "send lifecycle_request connect failed: " << err_msg;
            });
        });
        // 提交任务
        auto total_task = tasks::sequence("autoStart", task_1, task_2, task_3);
        submit_task(total_task, module_name());
    };

    for (const auto& id : abilities) {
        auto_start_one_ability(id);
    }
}

void build_api(std::shared_ptr<ResourceManager> mgr, httplib::Server& server) {
    CHECK_NOTNULL(mgr);
    build_api_cr(mgr, server);
    build_api_crd(mgr, server);
    build_api_occupation(mgr, server);
}
