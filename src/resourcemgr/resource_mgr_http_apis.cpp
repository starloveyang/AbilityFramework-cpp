#include "json_schema_utils.hpp"
#include "lifecyclemgr/lifecycle_request.hpp"
#include "messagebus/message_client.hpp"
#include "resourcemgr/resource_mgr.hpp"
#include "taskmgr/common_tasks.hpp"
#include "util/problem_detail.hpp"
#include <glog/logging.h>
using httplib::Request, httplib::Response;
using namespace std::placeholders;

namespace {
bool filter_cr(const std::unordered_map<std::string, std::string>& params, const AbilityCR& cr) {
    auto abilityName = params.find("abilityName");
    if (abilityName != params.end() && cr.spec->abilityName != abilityName->second) {
        return false;
    }
    auto version = params.find("version");
    if (version != params.end() && to_string(cr.spec->version) != version->second) { return false; }
    auto package = params.find("package");
    if (package != params.end() && cr.spec->package != package->second) { return false; }
    auto nodeId = params.find("nodeId");
    if (nodeId != params.end() && cr.metadata.labels.at("fwk.io/onNode/id") != nodeId->second) {
        return false;
    }
    auto nodeName = params.find("nodeName");
    if (nodeName != params.end() && cr.metadata.labels.contains("fwk.io/onNode/name")
        && cr.metadata.labels.at("fwk.io/onNode/name") != nodeName->second) {
        return false;
    }
    auto nodeAddr = params.find("nodeAddr");
    if (nodeAddr != params.end() && cr.spec->position != nodeAddr->second) { return false; }

    return true;
}

bool is_ability(std::string_view kind) {
    return kind.find("Ability") != kind.npos;
}

// 将json保存为yaml文件
void save_json_as_yaml(const nlohmann::json& j) {
    YAML::Node node = json_to_yaml(j);
    YAML::Emitter out;
    out << node;
    // 生成文件名
    std::string name = j["metadata"].value("name", "unknown");
    std::string filename = "crs/" + name + ".yaml";
    // LOG(ERROR) << "filename: " << filename;
    std::ofstream fout(filename);
    fout << out.c_str();
    fout.close();
}

expected<uuids::uuid, ErrorMsg> add_device_cr(ResourceManager& mgr, const nlohmann::json& cr_json) {
    DeviceCR cr = cr_json;
    uuids::uuid id = make_uuid(cr.package, to_string(cr.version), cr.metadata.name, cr.kind);
    if (mgr.get_device_cr(id)) { return unexpected{"device cr already exists"}; }
    cr.id = id;
    auto val_res = mgr.check_device_cr_validity(cr);
    if (!val_res) { return unexpected("invalid device cr: " + val_res.error()); }
    if (mgr.judge_device_exist(id)) {
        throw std::invalid_argument("add device cr failed: already exist");
    }
    mgr.add_device_cr(cr);
    return id;
}

TaskPtr make_task_download_pkg_and_start_ability(
    std::shared_ptr<ResourceManager> mgr,
    nlohmann::json cr_json,
    const AbilityCR& cr,
    uuids::uuid id,
    bool connect
) {
    using nlohmann::json;
    std::vector<TaskPtr> tasks;
    // 任务1：下载包
    auto task_1
        = mgr->task_download_package(PackageSpec{cr.spec->package, cr.spec->version.to_string()});
    tasks.push_back(task_1);

    auto task_save_json = tasks::atomic("save-cr-to-json", [cr_json, mgr]() {
        save_json_as_yaml(cr_json); // cr保存为yaml
        mgr->update();
    });
    tasks.push_back(task_save_json);
    // 任务2：延迟5秒
    auto task_2 = tasks::delay(std::chrono::seconds(5));
    tasks.push_back(task_2);
    // 任务3：start能力
    auto task_3 = tasks::atomic(
        "start-ability", std::function<nlohmann::json()>([mgr, id]() -> nlohmann::json {
            // 发送start请求
            LifecycleRequest payload{.abilityInstanceId = id, .command = "start"};
            auto res = send_sync(
                make_message("ResourceMgr", "LifecycleMgr", "lifecycle_request", payload)
            );
            on_error(res, [](std::string_view err_msg) {
                LOG(ERROR) << "send lifecycle_request connect failed: " << err_msg;
            });
            return json{{"abilityInstanceId", id, "taskAction", "start能力"}};
        })
    );
    tasks.push_back(task_3);
    // 如果需要连接能力
    if (connect) {
        // 任务4：延迟5秒
        auto task_4 = tasks::delay(std::chrono::seconds(5));
        tasks.push_back(task_4);
        // 任务5：connect能力
        auto task_5 = tasks::atomic(
            "connect-ability", std::function<nlohmann::json()>([id]() -> nlohmann::json {
                LifecycleRequest payload{.abilityInstanceId = id, .command = "connect"};
                auto res = send_sync(
                    make_message("ResourceMgr", "LifecycleMgr", "lifecycle_request", payload)
                );
                on_error(res, [](std::string_view err_msg) {
                    LOG(ERROR) << "send lifecycle_request connect failed: " << err_msg;
                });
                return json{{"abilityInstanceId", id, "taskAction", "connect能力"}};
            })
        );

        tasks.push_back(task_5);
    }
    auto total_task = tasks::sequence("download-start-ability", tasks);
    return total_task;
}

TaskPtr make_task_start_ability(
    std::shared_ptr<ResourceManager> mgr, nlohmann::json cr_json, uuids::uuid id, bool connect
) {
    using nlohmann::json;
    std::vector<TaskPtr> tasks;
    // 已有packages，创建能力实例
    // 任务1：存储CR至文件
    auto task_1 = tasks::atomic(
        "cr-to-file", std::function<nlohmann::json()>([cr_json, mgr, id]() -> nlohmann::json {
            save_json_as_yaml(cr_json); // cr保存为yaml
            mgr->update();
            return json{{"abilityInstanceId", id, "taskAction", "存储CR至文件"}};
        })
    );
    tasks.push_back(task_1);
    // 任务2：延迟5秒
    auto task_2 = tasks::delay(std::chrono::seconds(5));
    tasks.push_back(task_2);
    // 任务3：start能力
    auto task_3 = tasks::atomic(
        "start-ability", std::function<nlohmann::json()>([cr_json, mgr, id]() -> nlohmann::json {
            // 发送start请求
            LifecycleRequest payload{.abilityInstanceId = id, .command = "start"};
            auto res = send_sync(
                make_message("ResourceMgr", "LifecycleMgr", "lifecycle_request", payload)
            );
            on_error(res, [](std::string_view err_msg) {
                LOG(ERROR) << "send lifecycle_request connect failed: " << err_msg;
            });
            return json{{"abilityInstanceId", id, "taskAction", "start能力"}};
        })
    );
    tasks.push_back(task_3);
    // 如果需要连接能力，则执行connect能力
    if (connect) {
        // 任务4：延迟5秒
        auto task_4 = tasks::delay(std::chrono::seconds(5));
        tasks.push_back(task_4);
        // 任务5：connect能力
        auto task_5 = tasks::atomic(
            "connect-ability", std::function<nlohmann::json()>([id]() -> nlohmann::json {
                LifecycleRequest payload{.abilityInstanceId = id, .command = "connect"};
                auto res = send_sync(
                    make_message("ResourceMgr", "LifecycleMgr", "lifecycle_request", payload)
                );
                on_error(res, [](std::string_view err_msg) {
                    LOG(ERROR) << "send lifecycle_request connect failed: " << err_msg;
                });
                return json{{"abilityInstanceId", id, "taskAction", "connect能力"}};
            })
        );
        tasks.push_back(task_5);
    }
    return tasks::sequence("auto-start-ability", tasks);
}

void handle_post_api_cr(std::shared_ptr<ResourceManager> mgr, const Request& req, Response& res) {
    using nlohmann::json;
    auto cr_json = nlohmann::json::parse(req.body);
    if (!cr_json.contains("kind")) { throw std::invalid_argument("need kind"); }
    // 默认启动和连接能力
    auto start = req.get_param_value("start").empty() || req.get_param_value("start") == "true";
    auto connect
        = req.get_param_value("connect").empty() || req.get_param_value("connect") == "true";
    // 添加能力cr
    if (is_ability(cr_json["kind"].get<std::string_view>())) {
        AbilityCR cr;
        try {
            cr = cr_json;
            CHECK_NOTNULL(cr.spec);
        }
        catch (const std::exception& e) {
            LOG(ERROR) << "failed to parse cr: " << e.what();
            throw std::invalid_argument("failed to parse cr");
        }
        // 创建能力实例id
        uuids::uuid id
            = make_uuid(cr.spec->package, to_string(cr.spec->version), cr.metadata.name, cr.kind);

        // 检查能力包是否存在，不存在则下载
        auto crd_path = get_ability_crd_path(cr);
        auto total_task
            = crd_path.has_value()
                ? make_task_start_ability(mgr, cr_json, id, connect)
                : make_task_download_pkg_and_start_ability(mgr, cr_json, cr, id, connect);
        auto task_id = submit_task(total_task, mgr->module_name());
        if (!task_id) {
            throw std::runtime_error(
                "submit download-start-ability task failed: " + task_id.error()
            );
        }
        json payload{{"taskId", *task_id}};
        res.set_content(payload.dump(2), "application/json");
        return;
    } // 添加能力cr

    // 添加设备cr
    auto add_res = add_device_cr(*mgr, cr_json);
    if (!add_res) { throw std::invalid_argument(add_res.error()); }
    json payload{{"instanceId", *add_res}, {"kind", "device"}};
    res.set_content(payload.dump(2), "application/json");
    return;
}
} // namespace

void build_api_cr(std::shared_ptr<ResourceManager> mgr, httplib::Server& server) {
    CHECK_NOTNULL(mgr);
    using httplib::Request, httplib::Response;
    using nlohmann::json;
    using Handler = httplib::Server::Handler;;
    server.Get("/api/cr/:id", [mgr](const Request& req, Response& res) {
        auto uuid = uuids::uuid::from_string(req.path_params.at("id"));
        if (!uuid) { throw std::invalid_argument("invalid uuid"); }
        if (auto result = mgr->get_ability_cr(*uuid); result) {
            res.set_content(json(*result).dump(), "application/json");
            return;
        }
        if (auto result = mgr->get_device_cr(*uuid); result) {
            res.set_content(json(*result).dump(), "application/json");
            return;
        }
        throw ProblemDetail{
            .status = 404,
            .type = "non_exist_cr",
            .title = "cr does not exist",
            .detail = "",
            .instance = to_string(*uuid)
        };
    });

    server.Get("/api/cr", [mgr](const Request& req, Response& res) {
        std::vector<AbilityCR> res_array = mgr->get_all_ability_cr();
        std::vector<AbilityCR> res_cr;
        std::unordered_map<std::string, std::string> params;
        for (const auto& param : req.params) {
            params[param.first] = param.second;
        }
        for (const auto& cr : res_array) {
            if (filter_cr(params, cr)) res_cr.emplace_back(cr);
        }
        res.set_content(json(res_cr).dump(), "application/json");
        return;
    });

    server.Get("/api/device_crs", [mgr](const Request& req, Response& res) {
        std::vector<DeviceCR> res_array = mgr->get_all_device_cr();
        res.set_content(json(res_array).dump(), "application/json");
        return;
    });

    server.Post("/api/cr", Handler(std::bind(handle_post_api_cr,mgr,_1,_2)));

    server.Delete("/api/cr/:id", [mgr](const Request& req, Response& res) {
        auto id = uuids::uuid::from_string(req.path_params.at("id"));
        if (!id) { throw std::invalid_argument("invalid uuid"); }

        bool force = req.get_param_value("force") == "true";

        if (mgr->is_cr_occupied(*id) && (!force)) {
            throw std::runtime_error("required ability or device is still occupied");
        }

        if (auto result = mgr->get_ability_cr(*id); result) {
            auto& ability = *result;
            if (ability.runInfo->lifecycleState == LifecycleState::Running) {
                if (!force) {
                    throw ProblemDetail{
                        .status = 400,
                        .type = "invalid_operation",
                        .title = "trying to delete a running ability",
                        .detail
                        = "can't delete an ability while it is running, if you must do this, "
                          "please add 'force=true' to http params.",
                        .instance = to_string(*id)
                    };
                }
                nlohmann::json payload;
                payload["abilityInstanceId"] = *id;
                payload["command"] = "terminate";
                send_sync(
                    make_message("ResourceMgr", "LifecycleMgr", "lifecycle_request", payload)
                );
            }
            mgr->remove_ability_cr(*id);
            res.set_content("OK", "application/json");
            return;
        }
        if (auto result = mgr->get_device_cr(*id); result) {
            if (mgr->is_cr_occupied(*id)) {
                throw ProblemDetail{
                    .status = 409,
                    .type = "cr_occupied",
                    .title = "cr is occupied",
                    .detail = "can't delete a cr while it is occupied",
                    .instance = to_string(*id)
                };
            }
            mgr->remove_device_cr(*id);
            res.set_content("OK", "application/json");
            return;
        }
        // 既不是能力CR也不是设备CR
        throw ProblemDetail{
            .status = 404,
            .type = "cr_not_found",
            .title = "cr not found",
            .detail = "can't delete a non-exist cr, it is neither ability cr nor device cr",
            .instance = to_string(*id)
        };
    });

    server.Get("/api/crs", [mgr](const Request& req, Response& res) {
        std::vector<std::string> cr_files;
        // 获取crs目录路径
        auto crs_path = global_vars::home_path() / "crs";
        if (!std::filesystem::exists(crs_path)) {
            res.set_content(json{{"error", "crs directory not found"}}.dump(), "application/json");
            return;
        }
        // 扫描crs目录中的所有yaml文件
        for (const auto& entry : std::filesystem::directory_iterator(crs_path)) {
            if (!entry.is_regular_file()) continue;
            if (!extension_is_yaml(entry.path())) continue;
            cr_files.push_back(entry.path().filename().string());
        }
        json result;
        result["files"] = cr_files;
        result["total"] = cr_files.size();
        res.set_content(result.dump(), "application/json");
    });

    server.Post("/api/crs/autostart", [mgr](const Request& req, Response& res) {
        auto body = json::parse(req.body);
        if (!body.contains("filename") || !body["filename"].is_string()) {
            throw std::invalid_argument("request body must contain string 'filename' field");
        }
        if (!body.contains("autoStart") || !body["autoStart"].is_boolean()) {
            throw std::invalid_argument("request body must contain boolean 'autoStart' field");
        }
        std::string filename = body["filename"].get<std::string>();
        bool autoStart = body["autoStart"].get<bool>();
        // 构建完整的文件路径
        auto crs_path = global_vars::home_path() / "crs";
        auto file_path = crs_path / filename;
        if (!std::filesystem::exists(file_path)) {
            throw std::invalid_argument("CR file not found: " + file_path.string());
        }
        try {
            // 使用原子操作：先写入临时文件，再原子性地替换原文件
            auto temp_file_path = file_path;
            temp_file_path += ".tmp";
            auto op_yaml = read_yaml_from_path(file_path);
            if (!op_yaml) { throw std::runtime_error("failed to read yaml file"); }
            YAML::Node yaml_node = *op_yaml;
            // 检查并修改autoStart字段
            if (yaml_node["spec"]["autoStart"]) {
                yaml_node["spec"]["autoStart"] = autoStart;
                LOG(INFO) << "Updated existing autoStart field to "
                          << (autoStart ? "true" : "false");
            }
            else {
                // 如果autoStart字段不存在，添加
                yaml_node["spec"]["autoStart"] = autoStart;
                LOG(INFO) << "Added new autoStart field with value "
                          << (autoStart ? "true" : "false");
            }
            // 先写入临时文件
            std::ofstream temp_file(temp_file_path);
            if (!temp_file.is_open()) {
                throw std::runtime_error("Failed to create temporary file");
            }
            temp_file << yaml_node;
            temp_file.close();
            temp_file.flush();
            if (temp_file.fail()) {
                std::filesystem::remove(temp_file_path);
                throw std::runtime_error("Failed to flush temporary file");
            }
            const int max_retries = 3;
            const auto retry_delay = std::chrono::milliseconds(100);
            std::error_code ec;
            for (int attempt = 1; attempt <= max_retries; ++attempt) {
                ec.clear();
                std::filesystem::rename(temp_file_path, file_path, ec);
                if (!ec) {
                    LOG(INFO) << "Successfully replaced file on attempt " << attempt;
                    break;
                }
                if (attempt == max_retries) {
                    std::filesystem::remove(temp_file_path);
                    throw std::runtime_error(
                        "Failed to replace original file after " + std::to_string(max_retries)
                        + " attempts: " + ec.message()
                    );
                }
                std::this_thread::sleep_for(retry_delay);
            }

            // 返回成功响应
            json result;
            result["success"] = true;
            result["filename"] = filename;
            result["autoStart"] = autoStart;
            res.set_content(result.dump(), "application/json");
        }
        catch (const std::exception& e) {
            throw ProblemDetail{
                .status = 500,
                .type = "file_operation_error",
                .title = "File operation error",
                .detail = std::string("Failed to modify CR file: ") + e.what(),
                .instance = filename
            };
        }
    });

    server.Get("/ability/:id/adjust-status", [mgr](const Request& req, Response& res) {
        std::string instance_id = req.path_params.at("id");
        std::string redis_key = "/ability/" + instance_id + "/adjust-status";
        std::string status = mgr->redis.get(redis_key);

        if (status.empty()) { res.set_content("null", "application/json"); }
        else { res.set_content(status, "application/json"); }
    });
}

namespace {
OwnershipMode parse_ownership_mode(std::string_view sv) {
    using namespace std::string_view_literals;
    std::string s{sv};
    for (auto& c : s) {
        c = tolower(c);
    }
    if (s == "shared"sv) { return OwnershipMode::shared; }
    if (s == "unique"sv) { return OwnershipMode::unique; }
    throw std::invalid_argument(strjoin("invalid ownership mode: ", sv));
}

OwnershipMode parse_ownership_mode(const nlohmann::json& j) {
    return parse_ownership_mode(j.get<std::string_view>());
}
} // namespace

void build_api_occupation(std::shared_ptr<ResourceManager> mgr, httplib::Server& server) {
    using httplib::Request, httplib::Response;
    server.Get("/api/cr/:id/occupation", [mgr](const Request& req, Response& res) {
        auto uuid = uuids::uuid::from_string(req.path_params.at("id"));
        if (!uuid) { throw std::invalid_argument("invalid uuid"); }
        std::unordered_map<uuids::uuid, std::string> sharers;
        std::pair<uuids::uuid, std::string> owner;

        if (mgr->judge_ability_exist(*uuid)) {
            sharers = mgr->get_ability_sharers(*uuid);
            owner = mgr->get_ability_owner(*uuid);
        }
        else if (mgr->judge_device_exist(*uuid)) {
            sharers = mgr->get_device_sharers(*uuid);
            owner = mgr->get_device_owner(*uuid);
        }
        else {
            throw ProblemDetail{
                .status = 404,
                .type = "non_exist_occupyee_cr",
                .title = "Non-exist occupyee cr",
                .detail = "the cr to ocuupy does not exist",
                .instance = to_string(*uuid)
            };
        }

        nlohmann::json result;
        result["sharers"] = nlohmann::json::object();
        result["owner"] = nlohmann::json::object();

        for (const auto& [key, value] : sharers) {
            result["sharers"][to_string(key)] = value;
        }
        if (!owner.second.empty()) {
            result["owner"]["abilityInstanceId"] = to_string(owner.first);
            result["owner"]["position"] = owner.second;
        }
        res.set_content(result.dump(), "application/json");
        return;
    });

    server.Post("/api/cr/:id/occupation", [mgr](const Request& req, Response& res) {
        auto occupied_id = uuids::uuid::from_string(req.path_params.at("id"));
        if (!occupied_id) { throw std::invalid_argument("invalid target uuid"); }
        nlohmann::json body = nlohmann::json::parse(req.body);
        auto occupy_id = uuids::uuid::from_string(body.at("occupy_id").get<std::string>());
        if (!occupy_id) { throw std::invalid_argument("invalid occupier uuid"); }
        OwnershipMode mode = parse_ownership_mode(body.at("mode"));
        std::string position = body.at("position").get<std::string>();
        if (mgr->judge_ability_exist(*occupied_id)) {
            auto it = mgr->occupy_ability(*occupy_id, position, *occupied_id, mode);
            if (!it) {
                throw ProblemDetail{
                    .status = 409,
                    .type = "occupy_ability_failed",
                    .title = "Occupy ability failed",
                    .detail = it.error(),
                    .instance = to_string(*occupied_id)
                };
            }
            res.set_content("OK", "text/plain");
            return;
        }
        else if (mgr->judge_device_exist(*occupied_id)) {
            auto it = mgr->occupy_device(*occupy_id, position, *occupied_id, mode);
            if (!it) {
                throw ProblemDetail{
                    .status = 409,
                    .type = "occupy_device_failed",
                    .title = "Occupy device failed",
                    .detail = it.error(),
                    .instance = to_string(*occupied_id)
                };
            }
            res.set_content("OK", "text/plain");
            return;
        }
        throw ProblemDetail{
            .status = 404,
            .type = "non_exist_occupyee_cr",
            .title = "Non-exist occupyee cr",
            .detail = "the cr to ocuupy does not exist",
            .instance = to_string(*occupied_id)
        };
    });

    server.Delete("/api/cr/:id/occupation", [mgr](const Request& req, Response& res) {
        auto occupied_id = uuids::uuid::from_string(req.path_params.at("id"));
        if (!occupied_id) { throw std::invalid_argument("invalid uuid"); }
        std::string body_str = req.body;
        nlohmann::json body = nlohmann::json::parse(body_str);
        auto occupy_id = uuids::uuid::from_string(body.at("occupy_id").get<std::string>());
        OwnershipMode mode = parse_ownership_mode(body.at("mode"));
        if (mgr->judge_ability_exist(*occupied_id)) {
            mgr->unoccupy_ability(*occupy_id, *occupied_id, mode);
            return;
        }
        else if (mgr->judge_device_exist(*occupied_id)) {
            mgr->unoccupy_device(*occupy_id, *occupied_id, mode);
            return;
        }
        throw ProblemDetail{
            .status = 404,
            .type = "non_exist_cr",
            .title = "cr does not exist",
            .detail = "",
            .instance = to_string(*occupied_id)
        };
    });
}

namespace {
using CrdFilter = std::function<bool(const AbilityCRD&)>;
template <typename T>
struct equal_to {
    T v;
    template <typename U>
    bool operator()(U&& x) {
        return x == v;
    };
};

/// @brief 检查CRD中的限定条件, 如果param_field不为空,则判断crd[crd_path] == param_field
/// 否则返回nullptr
/// @warning 目前只支持CRD中的一级path, (如 /package),更多级的path还未实现
CrdFilter filter_crd_by_item(const std::string& param_field, auto crd_f) {
    if (param_field.empty()) { return nullptr; }

    return [crd_f, field = param_field](const AbilityCRD& crd) {
        return std::invoke(crd_f, crd) == field;
    };
}

std::vector<CrdFilter> make_crd_filters(const httplib::Request& req) {
    std::vector<CrdFilter> res;

    auto f_ability_name = filter_crd_by_item(
        req.get_param_value("abilityName"),
        [](const AbilityCRD& crd) -> decltype(auto) { return crd.metadata.name; }
    );
    if (f_ability_name) { res.push_back(std::move(f_ability_name)); }
    auto f_package_name
        = filter_crd_by_item(req.get_param_value("package"), &AbilityCRD::packageName);
    if (f_package_name) { res.push_back(std::move(f_package_name)); }
    return res;
}

bool test_crd_filters(const std::vector<CrdFilter>& filters, const AbilityCRD& crd) {
    return std::all_of(filters.begin(), filters.end(), [crd](const CrdFilter& f) {
        return f(crd);
    });
}

std::string_view check_package_media_type(std::string_view media_type) {
    using namespace std::string_view_literals;
    using namespace std::string_literals;
    if (media_type == "application/zip"sv) { return "zip"sv; }
    throw ProblemDetail{
        .status = 400,
        .type = "invalid_application_type",
        .title = "invalid application type",
        .detail
        = "currently only application/zip is supported, but found "s + std::string{media_type},
    };
};

bool handle_find_crd_by_id(ResourceManager& mgr, uuids::uuid id, httplib::Response& res) {
    if (auto result = mgr.get_ability_crd(id); result) {
        res.set_content(nlohmann::json(*result).dump(), "application/json");
        return true;
    }
    if (auto result = mgr.get_device_crd(id); result) {
        res.set_content(nlohmann::json(*result).dump(), "application/json");
        return true;
    }
    return false;
}

bool handle_find_crd_by_name(ResourceManager& mgr, std::string_view name, httplib::Response& res) {
    if (auto result = mgr.get_ability_crd_by_name(name); result) {
        res.set_content(nlohmann::json(*result).dump(), "application/json");
        return true;
    }
    if (auto result = mgr.get_device_crd_by_name(name); result) {
        res.set_content(nlohmann::json(*result).dump(), "application/json");
        return true;
    }
    return false;
}
} // namespace

void build_api_crd(std::shared_ptr<ResourceManager> mgr, httplib::Server& server) {
    using httplib::Request, httplib::Response;
    using nlohmann::json;

    server.Get("/api/crd", [mgr](const Request& req, Response& res) {
        std::vector<AbilityCRD> res_array;
        std::vector<CrdFilter> crd_filters = make_crd_filters(req);
        if (crd_filters.empty()) {
            std::lock_guard _lk(mgr->m);
            for (auto& [uuid, ability_crd] : mgr->ability_crds) {
                res_array.push_back(ability_crd);
            }
            res.set_content(nlohmann::json(res_array).dump(), "application/json");
            return;
        }
        for (auto& [uuid, ability_crd] : mgr->ability_crds) {
            if (test_crd_filters(crd_filters, ability_crd)) { res_array.push_back(ability_crd); }
        }
        res.set_content(nlohmann::json(res_array).dump(), "application/json");
    });

    server.Get("/api/crd/:id", [mgr](const Request& req, Response& res) {
        LOG(INFO) << "Get " << req.path << ", id= " << req.path_params.at("id");
        std::string arg = req.path_params.at("id");
        auto uuid = uuids::uuid::from_string(arg);
        if (uuid) {
            bool handled = handle_find_crd_by_id(*mgr, *uuid, res);
            if (handled) { return; }
            throw std::invalid_argument("no such crd");
        }
        bool handled = handle_find_crd_by_name(*mgr, arg, res);
        if (handled) { return; }
        throw ProblemDetail{
            .status = 400,
            .type = "invalid_argument",
            .title = "invalid argument",
            .detail = strjoin("arg ", arg, " is neither a uuid nor an abiility name"),
            .instance = arg
        };
    });

    // 测试下载包
    server.Post("/api/internal/test-download-package", [mgr](const Request& req, Response& res) {
        auto spec = nlohmann::json::parse(req.body).get<PackageSpec>();
        LOG(INFO) << "begin downloading package " << spec.package << " version=" << spec.version;

        auto res_download = mgr->store_mgr.download_package(spec);
        if (res_download.empty()) { throw std::runtime_error("download package failed"); }

        LOG(INFO) << "packaged downloaded, begin extract";
        auto res_extract = mgr->store_mgr.extract_package(spec, res_download);

        if (!res_extract) { throw make_error("extract file failed: ", res_extract.error()); }
        LOG(INFO) << "extract package complete";

        mgr->update();
        res.set_content("OK", "text/plain");
    });

    server.Post("/api/resourcemgr/add_abilityCr", [mgr](const Request& req, Response& res) {
        auto cr_json = json::parse(req.body);
        if (!cr_json.contains("kind")) { throw std::invalid_argument("need kind"); }
        if (is_ability(cr_json["kind"].get<std::string_view>())) {
            AbilityCR cr = cr_json;
            mgr->add_ability_cr(cr);
            json payload{{"result", "success"}};
            res.set_content(payload.dump(2), "application/json");
            return;
        }
    });

    server.Post("/api/resourcemgr/occupy_ability", [mgr](const Request& req, Response& res) {
        auto req_json = json::parse(req.body);
        auto it = mgr->occupy_ability(
            req_json["occupy_ability_id"], req_json["occupy_ability_position"],
            req_json["occupied_ability_id"], req_json["OwnershipMode"]
        );
        json payload;
        if (it) { payload["result"] = "success"; }
        else
            payload["result"] = "fail";
        res.set_content(payload.dump(2), "application/json");
        return;
    });

    server.Post("/api/resourcemgr/occupy_device", [mgr](const Request& req, Response& res) {
        auto req_json = json::parse(req.body);
        auto it = mgr->occupy_device(
            req_json["occupy_device_id"], req_json["occupy_device_position"],
            req_json["occupied_device_id"], req_json["OwnershipMode"]
        );
        json payload;
        if (it) { payload["result"] = "success"; }
        else
            payload["result"] = "fail";
        res.set_content(payload.dump(2), "application/json");
        return;
    });

    server.Post("/api/resourcemgr/unoccupy_ability", [mgr](const Request& req, Response& res) {
        auto req_json = json::parse(req.body);
        auto it = mgr->unoccupy_ability(
            req_json["occupy_ability_id"], req_json["occupied_ability_id"], req_json["mode"]
        );
        json payload;
        if (it) { payload["result"] = "success"; }
        else
            payload["result"] = "fail";
        res.set_content(payload.dump(2), "application/json");
        return;
    });

    server.Post("/api/resourcemgr/unoccupy_device", [mgr](const Request& req, Response& res) {
        auto req_json = json::parse(req.body);
        auto it = mgr->unoccupy_device(
            req_json["occupy_device_id"], req_json["occupied_device_id"], req_json["mode"]
        );
        json payload;
        if (it) { payload["result"] = "success"; }
        else
            payload["result"] = "fail";
        res.set_content(payload.dump(2), "application/json");
        return;
    });

    server.Post("/api/package", [mgr](const Request& req, Response& res) {
        auto media_type = req.get_header_value("content-type");
        auto file_type = check_package_media_type(media_type);
        bool force = req.get_param_value("force") == "true";

        auto add_res = mgr->store_mgr.add_package(file_type, req.body, force);
        if (!add_res) { throw std::runtime_error(add_res.error()); }
        json payload = add_res.value();
        res.set_content(payload.dump(2), "application/json");
    });
}