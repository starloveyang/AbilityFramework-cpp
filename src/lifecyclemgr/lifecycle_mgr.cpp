#include "lifecyclemgr/lifecycle_mgr.hpp"
#include "messagebus/message_client.hpp"
#include "messagebus/messagebus.hpp"
#include "param/ability_storage_info.hpp"
#include "param/process_option.hpp"
#include "param/task_id_wrapper.hpp"
#include "prelude.hpp"
#include "resourcemgr/ability_cr.hpp"
#include "subprocessmgr/process_exit_callback.hpp"
#include "taskmgr/common_tasks.hpp"
#include "util/global_vars.hpp"
#include <glog/logging.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

void LifecycleManager::on_heartbeat(const Heartbeat& heartbeat) {
    VLOG(1) << "receive heartbeat:\n" << nlohmann::json(heartbeat).dump(2);
    std::lock_guard _lk(m);
    auto& entry = heartbeats[heartbeat.id];
    entry.heartbeat = heartbeat;
    entry.last_update = Clock::now();
    if (heartbeat.state == LifecycleState::Running) { entry.last_connect = Clock::now(); }
    if (!entry.client) [[unlikely]] {
        entry.client = AbilityClient::make(
            {.url = strjoin(heartbeat.IPCProtocol, "://localhost:", heartbeat.IPCPort)}
        );
    }
    send(make_message("LifecycleMgr", "ResourceMgr", "HeartbeatEvent", heartbeat));
}

TaskPtr LifecycleManager::task_send_lifecycle_operation(const LifecycleRequest& request) {
    // TODO: 检查生命周期是否合法
    auto& entry = heartbeats.at(request.abilityInstanceId);
    auto client = entry.client;
    return tasks::on_thread_queue("send-lifecycle-operation", [client, request]() {
        auto res = client->execute(request.command);
        if (!res) { throw std::runtime_error(res.error()); }
    });
}
TaskPtr LifecycleManager::task_wait_for_lifecycle_state(
    const uuids::uuid& instance_id, LifecycleState desired
) {
    using namespace std::chrono_literals;
    return tasks::wait_once(
        "wait-task-state",
        [instance_id, desired, this]() {
            std::lock_guard _lk(m);
            auto it = heartbeats.find(instance_id);
            if (it == heartbeats.end()) { return false; }
            auto& entry = it->second;
            bool ok = entry.heartbeat.state == desired;
            LOG_IF(INFO, ok) << "ability " << to_string(instance_id) << " task state wait to be "
                             << to_string(desired) << " complete, corresponding heartbeat is "
                             << nlohmann::json(entry.heartbeat);
            return ok;
        },
        15s,
        [instance_id]() { LOG(ERROR) << "wait ability " << to_string(instance_id) << " timeout "; }
    );
}

TaskPtr LifecycleManager::task_wait_for_heartbeat(const uuids::uuid& instance_id) {
    using namespace std::chrono_literals;
    return tasks::wait_once(
        "wait-task-state",
        [instance_id, this]() -> bool {
            std::lock_guard _lk(m);
            return heartbeats.contains(instance_id);
        },
        15s,
        [instance_id]() { LOG(ERROR) << "wait ability " << to_string(instance_id) << " timeout "; }
    );
}
namespace {
LifecycleState desired_state(const std::string& command) {
    if (command == "start") { return LifecycleState::Standby; }
    if (command == "connect") { return LifecycleState::Running; }
    if (command == "disconnect") { return LifecycleState::Suspend; }
    if (command == "terminate") { return LifecycleState::Terminated; }
    throw std::invalid_argument("unknown comand: " + command);
}

std::string vector_to_string(const std::vector<char>& v) {
    return std::string(v.begin(), v.end());
}

std::string make_redis_url() {
    auto host = global_vars::get_config<std::string>("/database/redis/host", "localhost");
    int port = global_vars::get_config<int>("/database/redis/port", 9090);
    return strjoin("redis://", host, ':', port);
};

nlohmann::json make_framework_address() {
    nlohmann::json res{
        {"port", global_vars::get_config<int>("/http_port")},
        {"protocol", "http"},
        {"redisUrl", make_redis_url()}
    };
    return res;
}

auto make_instance_directory(uuids::uuid instance_id) try {
    auto destinated_path = global_vars::home_path() / "data" / "ability" / to_string(instance_id);
    LOG(INFO) << "making instance directory at " << destinated_path;
    bool newly_created = create_directories(destinated_path);
    return destinated_path;
}
catch (std::filesystem::filesystem_error& e) {
    LOG(ERROR) << "error when making instance directory for " << to_string(instance_id);
    throw;
}

msg_params::ProcessOption gather_process_args(
    msg_params::AbilityStorageInfo& storage, uuids::uuid instance_id, const AbilityCR& cr
) {
    CHECK(!storage.executable_path.empty()) << "why?";
    msg_params::ProcessOption res;
    res.path = storage.executable_path;
    res.args.push_back(to_string(instance_id));
    auto argv2 = make_framework_address();
    argv2["instanceDirectory"] = make_instance_directory(instance_id).string();
    {
        auto assets_path = std::filesystem::path(storage.package_path) / "assets";
        if (exists(assets_path)) { argv2["assetsDirectory"] = assets_path.string(); }
        else { LOG(WARNING) << "assets path " << assets_path << " does not exist"; }
    }
    res.args.push_back(argv2.dump());

    res.labels["ability"] = to_string(instance_id);
    // 尚未添加用户在CR中指定的环境变量,之后加
    return res;
}
template <OstreamPrintable T>
auto prefix_by(T&& v) {
    using U = std::decay_t<T>;
    return [pre = U(std::forward<T>(v))](auto&& x) { return strjoin(pre, x); };
}

template <typename T>
expected<T, std::string> parse_if_is_success(const message_bus::Message& m) {
    if (!m.success()) { return unexpected{m.view()}; }
    return m.try_parse<T>();
}

void send_subability_error(
    int parent_ipc_port, uuids::uuid instance_id, LifecycleState last_state
) {

    httplib::Client cli("localhost", parent_ipc_port);
    nlohmann::json payload{{"abilityInstanceId", instance_id}, {"lifecycleState", last_state}};
    LOG(INFO) << "post ability error to localhost:" << parent_ipc_port
              << " payload = " << payload.dump(2);
    auto post_res = cli.Post("/api/subability-error", payload.dump(2), "application/json");
    if (!post_res) {
        LOG(ERROR) << "post to localhost:" << parent_ipc_port
                   << "failed: " << to_string(post_res.error());
        return;
    }
    else if (post_res->status != 200) {
        LOG(ERROR) << "post to localhost:" << parent_ipc_port << "failed: " << post_res->body;
        return;
    }
}

} // namespace

void LifecycleManager::try_inform_parent_ability(uuids::uuid instance_id) {
    // 询问这个能力是不是谁的子能力
    LifecycleState last_status = [&, this]() {
        auto hb = get_heartbeat(instance_id);
        if (hb) { return hb->state; }
        return LifecycleState::Unknown;
    }();
    auto parent_id
        = send_sync(make_message("LifecycleMgr", "ResourceMgr", "find_parent/id", instance_id))
              .transform_error(prefix_by("send message failed: "))
              .and_then(parse_if_is_success<uuids::uuid>);
    {
        LOG(INFO) << "remove lifecycle entry for ability " << to_string(instance_id);
        std::lock_guard _lk(m);
        heartbeats.erase(instance_id);
    }
    if (!parent_id) {
        LOG(WARNING) << " no parent ability for " << instance_id;
        return;
    }
    auto parent_hb = get_heartbeat(*parent_id);
    if (!parent_hb) {
        LOG(ERROR) << "no parent ability heartbeat for " << instance_id;
        return;
    }
    send_subability_error(parent_hb->IPCPort, instance_id, last_status);
}

void LifecycleManager::on_ability_exit(uuids::uuid instance_id) {
    try_inform_parent_ability(instance_id);
}

bool LifecycleManager::contains_active(uuids::uuid instance_id) const {
    std::lock_guard _lk(m);
    auto it = heartbeats.find(instance_id);
    if (it == heartbeats.end()) { return false; }
    return is_active(it->second.heartbeat.state);
}

std::optional<Heartbeat> LifecycleManager::get_heartbeat(uuids::uuid instance_id) const {
    std::lock_guard _lk(m);
    auto it = heartbeats.find(instance_id);
    if (it == heartbeats.end()) { return {}; }
    return it->second.heartbeat;
}

generator<const Heartbeat&, Heartbeat> LifecycleManager::iterate_running_abilities() const {
    for (const auto& [id, entry] : heartbeats) {
        co_yield entry.heartbeat;
    }
}
std::vector<Heartbeat> LifecycleManager::get_running_abilities() const {
    std::lock_guard _lk(m);
    std::vector<Heartbeat> res;
    res.reserve(heartbeats.size());
    for (const auto& [id, entry] : heartbeats) {
        res.push_back(entry.heartbeat);
    }
    return res;
}
expected<TaskPtr, std::string> LifecycleManager::make_start_ability_request(
    const LifecycleRequest& request
) {
    // 检查能力是否存在
    // 只有start能力时,才去resourcemgr中询问是否有inactive的能力
    if (contains_active(request.abilityInstanceId)) {
        return make_unexpected("ability ", request.abilityInstanceId, " is alreay active");
    }

    auto res = send_sync(make_message(
                             "LifecycleMgr", "ResourceMgr", "find_ability_instance/id",
                             request.abilityInstanceId
                         ))
                   .transform_error(prefix_by("send message find ability instance failed: "))
                   .and_then(parse_if_is_success<AbilityCR>);

    if (!res) { return res.error(); }
    const auto& res_cr = res.value();

    auto res_storage = send_sync(make_message(
                                     "LifecycleMgr", "ResourceMgr", "find_ability_storage_info/id",
                                     request.abilityInstanceId
                                 ))
                           .transform_error(prefix_by("send message find ability storage failed: "))
                           .and_then(parse_if_is_success<msg_params::AbilityStorageInfo>);

    if (!res_storage) { return res_storage.error(); }
    auto& ability_storage_info = *res_storage;

    // 1. subprocessmgr中启动一个能力程序
    auto task_1 = tasks::atomic(
        "start-process",
        [this,
         args_for_process
         = gather_process_args(ability_storage_info, request.abilityInstanceId, res_cr),
         id = request.abilityInstanceId]() {
            // 向SubprocessMgr发送消息,启动该能力
            auto msg
                = make_message("LifecycleMgr", "SubprocessMgr", "start_process", args_for_process);
            msg.set_extra<ProcessExitCallback>([this, id](const uvw::exit_event&) {
                on_ability_exit(id);
            });
            auto res = send_sync(std::move(msg));

            if (!res) {
                LOG(ERROR) << "send_msg failed: " << res.error();
                throw std::runtime_error("send msg failed");
            }
            if (!res->success()) {
                LOG(ERROR) << "start process failed: "
                           << std::string_view(res->content.begin(), res->content.end());
                throw std::runtime_error("start process failed");
            }
            return;
        }
    );
    // 2. 等待直到这个能力发送心跳包
    auto task_2 = task_wait_for_heartbeat(request.abilityInstanceId);
    auto total_task = tasks::sequence("lifecycle-adjust", task_1, task_2);
    return total_task;
}

expected<TaskPtr, std::string> LifecycleManager::make_lifecycle_adjust_request(
    const LifecycleRequest& request
) {
    // 如果是其他调节任务,那么包括
    // 1. 向能力发送对应的生命周期操作
    if (!contains_active(request.abilityInstanceId)) {
        return make_unexpected("no such abilty of id ", request.abilityInstanceId);
    }

    auto task_1 = task_send_lifecycle_operation(request);
    // 2. 等待能力发送的心跳包显示自身到达了目标状态
    auto task_2
        = task_wait_for_lifecycle_state(request.abilityInstanceId, desired_state(request.command));
    auto total_task = tasks::sequence("lifecycle-adjust", task_1, task_2);
    return total_task;
}

namespace {
expected<uuids::uuid, std::string> submit_task_local(TaskPtr task) {
    auto msg = make_message("LifecycleMgr", "TaskMgr", "add_task/raw");
    msg.set_extra(task);

    if (auto res = send_sync(std::move(msg)); !res) {
        return unexpected{"send message failed" + res.error()};
    }
    return task->id();
}
} // namespace

expected<uuids::uuid, std::string> LifecycleManager::on_lifecycle_request(
    const LifecycleRequest& request
) {

    if (request.command == "start") {
        return make_start_ability_request(request)
            .transform_error(prefix_by("make start task failed: "))
            .and_then(submit_task_as{"LifecycleMgr"});
    }
    if (request.command != "start") {
        return make_lifecycle_adjust_request(request)
            .transform_error(prefix_by("make adjust task failed: "))
            .and_then(submit_task_as{"LifecycleMgr"});
    }
    throw std::logic_error("unreachable");
}

// 实验内容,尚未测试稳定性
//  using MessageHandler
//      = std::function<expected<void, std::string>(LifecycleManager&, const
//      message_bus::Message&)>;
//
//  template <typename R, typename T, typename U>
//  using MemberPtr = R (T::*)(U);
//
//  template <typename T, typename U>
//  auto parse_and_delegate_to(MemberPtr<void, T, U> mptr) {
//      return
//          [mptr](T& the_module, const message_bus::Message& message) -> expected<void,
//          std::string> {
//              using U_Value = std::remove_cvref_t<U>;
//              auto data = message.parse_as<U_Value>();
//              (the_module.*mptr)(data);
//              return {};
//          };
//  }
//
//  template <typename T, typename U>
//  auto get_extra_and_delegate_to(MemberPtr<void, T, U> mptr) {
//      return
//          [mptr](T& the_module, const message_bus::Message& message) -> expected<void,
//          std::string> {
//              using U_Value = std::remove_cvref_t<U>;
//              const U_Value* extra_p = message.get_extra<U_Value>();
//              if (!extra_p) { return unexpected{"invalid extra data"}; }
//              (the_module.*mptr)(*extra_p);
//              return {};
//          };
//  }
//
//  const std::unordered_map<std::string, MessageHandler> MessageHandlerMap{
//      {"HeartbeatEvent", parse_and_delegate_to(&LifecycleManager::on_heartbeat)},
//      {"HeartbeatEvent/raw", get_extra_and_delegate_to(&LifecycleManager::on_heartbeat)}
//  };

namespace {
template <typename T>
constexpr auto into = []<class U>(U&& x) { return static_cast<T>(std::forward<U>(x)); };

nlohmann::json to_json_array(auto&& r) {
    auto res = nlohmann::json::array();
    for (auto&& x : r) {
        res.push_back(x);
    }
    return res;
}
} // namespace

using namespace std::views;

namespace {
constexpr std::chrono::minutes MAX_HEARTBEAT_VALID_TIME{1};
};

void LifecycleManager::clear_stale_heartbeats() {
    std ::lock_guard _lk(m);
    auto now = Clock::now();
    std::erase_if(heartbeats, [now](const auto& p) {
        auto& [id, entry] = p;
        if (now - entry.last_update > MAX_HEARTBEAT_VALID_TIME) {
            LOG(INFO) << "herartbeat " << to_string(id) << " is stale, clear it";
            return true;
        }
        return false;
    });
}

namespace {

nlohmann::json read_json_by_content_type(const std::string& content_type, const std::string& data) {
    if (content_type == "application/json") { return nlohmann::json::parse(data); } // 解析json
    if (content_type == "application/cbor") { return nlohmann::json::from_cbor(data); } // 解析cbor
    throw std::invalid_argument("invalid content-type: " + content_type); // 抛出异常
}

std::string get_content_type(const httplib::Request& req) {
    return req.has_header("content-type") ? req.get_header_value("content-type")
                                          : "application/json";
}

void delegate_to_ability(
    LifecycleManager& mgr,
    uuids::uuid ability_instance_id,
    std::string_view method,
    const std::string& path,
    const httplib::Request& request,
    httplib::Response& response
) {
    using namespace std::literals;
    auto hb = mgr.get_heartbeat(ability_instance_id);
    if (!hb) {
        response.status = 404;
        return;
    }

    if (hb->abilityPort <= 0) {
        throw std::runtime_error(strjoin(
            "ability ", to_string(ability_instance_id), " has invalid ability_port ",
            hb->abilityPort
        ));
    }

    httplib::Client cli("localhost", hb->abilityPort);
    httplib::Result res;
    if (method == "get"sv) { res = cli.Get('/' + path); }
    else if (method == "post"sv) {
        res = cli.Post('/' + path, request.body, request.get_header_value("Content-Type"));
    }
    else if (method == "put"sv) {
        res = cli.Put('/' + path, request.body, request.get_header_value("Content-Type"));
    }
    else if (method == "delete"sv) {
        res = cli.Delete('/' + path, request.body, request.get_header_value("Content-Type"));
    }
    else { throw std::invalid_argument("invalid method type "s + std::string(method)); }
    if (!res) { throw std::runtime_error("connect to subability failed" + to_string(res.error())); }
    response.body = res->body;
    response.status = res->status;
    response.set_header("Content-Type", res->get_header_value("Content-Type"));
}

} // namespace
void build_api(std::shared_ptr<LifecycleManager> mgr, httplib::Server& server) {
    using httplib::Request, httplib::Response;
    CHECK_NOTNULL(mgr);
    server.Post("/api/ability-heartbeat", [mgr](const Request& req, Response& res) {
        auto content_type = get_content_type(req);                  // 获取请求的content-type
        auto j = read_json_by_content_type(content_type, req.body); // 解析请求的json
        auto hb = j.get<Heartbeat>();                               // 转换为Heartbeat
        mgr->on_heartbeat(hb);                                      // 调用on_receive
        res.set_content("OK", "text/plain");
    });
    server.Get("/api/ability-heartbeat", [mgr](const Request& req, Response& res) {
        nlohmann::json payload = nlohmann::json::array();
        {
            std ::lock_guard _lk(mgr->m);
            for (const auto& [k, v] : mgr->heartbeats) {
                payload.push_back(v.heartbeat);
            }
        }
        res.set_content(payload.dump(2), "application/json");
    });
    server.Get("/api/ability-heartbeat/:id", [mgr](const Request& req, Response& res) {
        const std::string& id_str = req.path_params.at("id");
        auto id = uuids::uuid::from_string(id_str);
        if (!id) { throw std::invalid_argument("invalid id: " + id_str); }

        nlohmann::json payload;
        {
            std ::lock_guard _lk(mgr->m);
            auto it = mgr->heartbeats.find(*id);
            if (it == mgr->heartbeats.end()) {
                res.status = 404;
                res.set_content("null", "application/json");
                return;
            }
            payload = it->second.heartbeat;
        }
        res.set_content(payload.dump(2), "application/json");
    });
    server.Post("/api/lifecycle-request", [mgr](const Request& req, Response& res) {
        auto content_type = get_content_type(req);
        if (content_type != "application/json") {
            throw std::invalid_argument("unsupported content type");
        }
        LifecycleRequest request = nlohmann::json::parse(req.body).get<LifecycleRequest>();

        auto result = mgr->on_lifecycle_request(request);
        if (result) {
            res.set_content(nlohmann::json{{"taskId", *result}}.dump(), "application/json");
            return;
        }
        res.set_content(result.error(), "text/plain");
        res.status = 404;
        return;
    });
    server.Get(R"(/api/ability/:id/(.*))", [mgr](const Request& req, Response& res) {
        const std::string& id_str = req.path_params.at("id");
        auto id = uuids::uuid::from_string(id_str);
        if (!id) { throw std::invalid_argument("invalid id: " + id_str); }

        std::string subitem = req.matches[1];
        delegate_to_ability(*mgr, *id, "get", subitem, req, res);
    });
    server.Post(R"(/api/ability/:id/(.*))", [mgr](const Request& req, Response& res) {
        const std::string& id_str = req.path_params.at("id");
        auto id = uuids::uuid::from_string(id_str);
        if (!id) { throw std::invalid_argument("invalid id: " + id_str); }

        std::string subitem = req.matches[1];
        delegate_to_ability(*mgr, *id, "post", subitem, req, res);
    });
    server.Put(R"(/api/ability/:id/(.*))", [mgr](const Request& req, Response& res) {
        const std::string& id_str = req.path_params.at("id");
        auto id = uuids::uuid::from_string(id_str);
        if (!id) { throw std::invalid_argument("invalid id: " + id_str); }

        std::string subitem = req.matches[1];
        delegate_to_ability(*mgr, *id, "post", subitem, req, res);
    });
    server.Delete(R"(/api/ability/:id/(.*))", [mgr](const Request& req, Response& res) {
        const std::string& id_str = req.path_params.at("id");
        auto id = uuids::uuid::from_string(id_str);
        if (!id) { throw std::invalid_argument("invalid id: " + id_str); }

        std::string subitem = req.matches[1];
        delegate_to_ability(*mgr, *id, "post", subitem, req, res);
    });
}
