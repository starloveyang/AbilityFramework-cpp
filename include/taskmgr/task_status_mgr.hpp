#pragma once
#include "messagebus/messagebus.hpp"
#include "sqlite3.h"
#include "task_status.hpp"
#include "util/sqlite_types.hpp"

namespace httplib {
class Server; // 前向声明
}

class TaskStatusManager : public message_bus::Module {
public:
    static std::filesystem::path default_db_path();
    /// 添加一个新任务项
    /// @throw SqliteError 如果执行失败
    void push_back(const TaskStatus&);
    std::optional<TaskStatus> get(uuids::uuid task_id);
    friend void build_api(std::shared_ptr<TaskStatusManager>, httplib::Server&);

    TaskStatusManager();

    // impl begin message_bus::Module
    std::string module_name() const override { return "TaskStatusMgr"; }
    expected<void, std::string> on_receive(const message_bus::Message&) override;
    // impl end message_bus::Module

private:
    SqlitePtr db;
};
