#pragma once

#include "ability_client.hpp"
#include "heartbeat.hpp"
#include "lifecyclemgr/lifecycle_request.hpp"
#include "messagebus/basic_module.hpp"
#include "param/task_id_wrapper.hpp"
#include "taskmgr/task.hpp"
#include "util/expected.hpp"
#include "util/generator.hpp"
#include <mutex>
#include <unordered_map>

namespace httplib {
class Server;
}

class LifecycleManager : public message_bus::BasicModule<LifecycleManager> {
    using Clock = std::chrono::system_clock;
    using Timepoint = Clock::time_point;
    struct Entry {
        Heartbeat heartbeat;
        Timepoint last_update;
        // 如果该能力没有RUNNING过,该项为空
        std::optional<Timepoint> last_connect;
        AbilityClientPtr client; // 这个能力所对应的client
    };
    mutable std::recursive_mutex m;
    std::unordered_map<uuids::uuid, Entry> heartbeats;

public:
    // 为实现 Module 接口
    std::string module_name() const override { return "LifecycleMgr"; }

    void on_heartbeat(const Heartbeat& heartbeat);
    /// 生成一个lifecycle_request类型的任务并交付执行,
    ///  @return 如果成功,返回这个任务的id
    expected<uuids::uuid, std::string> on_lifecycle_request(const LifecycleRequest& request);
    friend void build_api(std::shared_ptr<LifecycleManager>, httplib::Server&);

    [[nodiscard]]
    bool contains_active(uuids::uuid instance_id) const;
    std::optional<Heartbeat> get_heartbeat(uuids::uuid instance_id) const;

    void clear_stale_heartbeats();

    void add_message_handlers() override {
        ON_EVENT("HeartbeatEvent", on_heartbeat);
        ON_QUERY("lifecycle_request", on_query_lifecycle_request);
        ON_QUERY("get_heartbeat/id", get_heartbeat);
        ON_QUERY("running_abilities", get_running_abilities);
    }

private:
    TaskPtr task_send_lifecycle_operation(const LifecycleRequest&);
    TaskPtr task_wait_for_lifecycle_state(const uuids::uuid& instance_id, LifecycleState desired);
    TaskPtr task_wait_for_heartbeat(const uuids::uuid& instance_id);
    void on_ability_exit(uuids::uuid instance_id);
    /// @param instance_id 故障能力的实例id
    void try_inform_parent_ability(uuids::uuid instance_id);
    expected<TaskPtr, std::string> make_start_ability_request(const LifecycleRequest& request);
    expected<TaskPtr, std::string> make_lifecycle_adjust_request(const LifecycleRequest& request);
    /// 遍历heartbeats 以取得心跳包
    /// 注意,这个生成器不是线程安全的,请先加锁再使用
    generator<const Heartbeat&, Heartbeat> iterate_running_abilities() const;

    expected<msg_params::TaskIdWrapper, ErrorMsg> on_query_lifecycle_request(
        const LifecycleRequest& request
    ) {

        return on_lifecycle_request(request).transform([](uuids::uuid id) {
            return msg_params::TaskIdWrapper(id);
        });
    }
    std::vector<Heartbeat> get_running_abilities() const;
};
